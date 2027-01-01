#include "Speakers.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr int64_t kSecond = 1000000000;
constexpr int64_t kForgetAfter = 6 * kSecond;      // without a Hello
constexpr int64_t kForgetUnconfirmed = 3 * kSecond;
constexpr int64_t kPause = kSecond / 10;           // no audio for longer: a new segment
constexpr size_t kMaxPeers = 8;
constexpr double kInitsPerSecond = 20;             // each one costs four key exchanges

int64_t monotonicNs() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * kSecond + t.tv_nsec;
}

// Ahead of ordinary programs, behind PipeWire itself. Works for members of the group
// "realtime" or with a matching limit; without it everything runs, just less evenly.
void makeRealtime(int priority) {
    sched_param param{};
    param.sched_priority = priority;
    pthread_setschedparam(pthread_self(), SCHED_FIFO | SCHED_RESET_ON_FORK, &param);
}

std::string textOf(const char* chars, size_t size) { return std::string(chars, strnlen(chars, size)); }

// Names come from the phone and end up in a terminal and a file with one line each.
std::string printable(std::string name) {
    for (char& c : name) {
        if (static_cast<unsigned char>(c) < 32 || c == 127) c = ' ';
    }
    return name.empty() ? "Handy" : name;
}

}  // namespace

bool Speakers::start(int rate, const secure::KeyPair& me, const std::string& name, std::vector<Paired> paired,
                     uint16_t port) {
    stop();
    const int s = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (s < 0) {
        return false;
    }
    // No SO_REUSEADDR: a second sender would silently take the phones away.
    const int tos = 0xB8, priority = 6;  // ahead of downloads on the Wi-Fi
    setsockopt(s, IPPROTO_IP, IP_TOS, &tos, sizeof tos);
    setsockopt(s, SOL_SOCKET, SO_PRIORITY, &priority, sizeof priority);
    sockaddr_in here{};
    here.sin_family = AF_INET;
    here.sin_port = htons(port);
    here.sin_addr.s_addr = INADDR_ANY;
    if (bind(s, reinterpret_cast<sockaddr*>(&here), sizeof here) != 0) {
        close(s);
        return false;
    }
    mRate = rate;
    mMe = me;
    mName = name;
    mPaired = std::move(paired);
    mRing.assign(kRing * 2, 0.0f);
    mFrame = 0;
    mLastNs = 0;
    mWritten.store(0);
    mSegment.store(0);
    mClockSeq.store(0);
    mDelayUs.store(0);
    mStop.store(false);
    sem_init(&mReady, 0, 0);
    mSocket = s;
    mSender = std::thread([this] { sendLoop(); });
    mReceiver = std::thread([this] { receiveLoop(); });
    return true;
}

void Speakers::stop() {
    if (mSocket < 0) {
        return;
    }
    mStop.store(true);
    sem_post(&mReady);
    mSender.join();
    mReceiver.join();
    for (Peer& peer : mPeers) {
        uint8_t packet[sizeof net::kBye + secure::kOverhead];
        const size_t size = peer.link.seal(packet, &net::kBye, sizeof net::kBye);
        if (peer.confirmed) {
            sendto(mSocket, packet, size, 0, reinterpret_cast<const sockaddr*>(&peer.address), sizeof peer.address);
        }
    }
    close(mSocket);
    mSocket = -1;
    sem_destroy(&mReady);
    mPeers.clear();
    mDelayUs.store(0);
}

std::vector<Speakers::Phone> Speakers::phones() {
    const std::lock_guard<std::mutex> lock(mMutex);
    std::vector<Phone> list;
    for (const Peer& peer : mPeers) {
        if (peer.confirmed) {
            list.push_back(peer.phone);
        }
    }
    return list;
}

std::vector<Speakers::Paired> Speakers::paired() {
    const std::lock_guard<std::mutex> lock(mMutex);
    return mPaired;
}

secure::Token Speakers::openPairing(double seconds) {
    const std::lock_guard<std::mutex> lock(mMutex);
    secure::randomBytes(mToken.data(), mToken.size());
    mTokenUntil = monotonicNs() + static_cast<int64_t>(seconds * 1e9);
    mTokenUsed = false;
    return mToken;
}

void Speakers::closePairing() {
    const std::lock_guard<std::mutex> lock(mMutex);
    mTokenUntil = 0;
}

Speakers::Pairing Speakers::pairingState() {
    const std::lock_guard<std::mutex> lock(mMutex);
    return mTokenUsed ? Pairing::kUsed : monotonicNs() < mTokenUntil ? Pairing::kOpen : Pairing::kClosed;
}

bool Speakers::tokenValid(const secure::Token& token, int64_t now) const {
    return now < mTokenUntil && crypto_verify16(token.data(), mToken.data()) == 0;
}

void Speakers::forget(const secure::Key& phone) {
    const std::lock_guard<std::mutex> lock(mMutex);
    std::erase_if(mPaired, [&](const Paired& p) { return p.key == phone; });
    std::erase_if(mPeers, [&](const Peer& p) { return p.phone.key == phone; });
}

void Speakers::write(const float* stereo, int frames, int64_t ns) {
    if (mLastNs != 0 && std::llabs(ns - mLastNs) > kPause) {
        // Programs were silent for a while. Half a second of frame numbers apart, so the
        // phone does not repeat the end of what it played before.
        mFrame += mRate / 2;
        mSegment.store(mFrame, std::memory_order_relaxed);
    }
    mLastNs = ns + frames * kSecond / mRate;
    for (int i = 0; i < frames; ++i) {
        const auto at = static_cast<size_t>((mFrame + i) & (kRing - 1)) * 2;
        mRing[at] = stereo[2 * i];
        mRing[at + 1] = stereo[2 * i + 1];
    }
    const uint32_t seq = mClockSeq.load(std::memory_order_relaxed);
    mClockSeq.store(seq + 1);
    mClockFrame.store(mFrame);
    mClockNs.store(ns);
    mClockSeq.store(seq + 2);
    mFrame += frames;
    mWritten.store(mFrame, std::memory_order_release);
    sem_post(&mReady);
}

void Speakers::sendLoop() {
    pthread_setname_np(pthread_self(), "speakers-send");
    makeRealtime(20);
    std::vector<uint8_t> packet(net::kAudioBytes, 0);
    std::vector<std::pair<sockaddr_in, std::array<uint8_t, net::kAudioBytes + secure::kOverhead>>> sealed(kMaxPeers);
    auto* head = reinterpret_cast<net::Audio*>(packet.data());
    auto* current = reinterpret_cast<int16_t*>(packet.data() + sizeof(net::Audio));
    int16_t* previous = current + net::kBlock * 2;
    int64_t next = 0;  // first frame of the next packet
    bool chained = false;
    float envelope = 0.0f;
    const float release = static_cast<float>(std::exp(-1.0 / (0.12 * mRate)));
    while (!mStop.load()) {
        timespec until{};
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_nsec += 100000000;
        until.tv_sec += until.tv_nsec / kSecond;
        until.tv_nsec %= kSecond;
        sem_timedwait(&mReady, &until);
        const int64_t written = mWritten.load(std::memory_order_acquire);
        const int64_t segment = mSegment.load(std::memory_order_relaxed);
        if (next < segment && segment <= written) {
            next = segment;
            chained = false;
        }
        if (written - next > kRing / 2) {
            next = written;
            chained = false;
        }
        while (written - next >= net::kBlock) {
            uint32_t seq;
            int64_t clockFrame, clockNs;
            do {
                seq = mClockSeq.load();
                clockFrame = mClockFrame.load();
                clockNs = mClockNs.load();
            } while ((seq & 1u) != 0 || mClockSeq.load() != seq);

            std::copy_n(current, net::kBlock * 2, previous);
            // Limiter linked over both channels, so the stereo image stays put.
            for (int i = 0; i < net::kBlock; ++i) {
                const auto at = static_cast<size_t>((next + i) & (kRing - 1)) * 2;
                const float l = mRing[at], r = mRing[at + 1];
                envelope = std::max({std::fabs(l), std::fabs(r), envelope * release});
                const float gain = 32767.0f * (envelope > 0.94f ? 0.94f / envelope : 1.0f);
                current[2 * i] = static_cast<int16_t>(std::lrintf(l * gain));
                current[2 * i + 1] = static_cast<int16_t>(std::lrintf(r * gain));
            }
            *head = {net::kAudio, mDelayUs.load(std::memory_order_relaxed), next,
                     clockNs + (next - clockFrame) * kSecond / mRate, static_cast<uint32_t>(mRate), net::kBlock,
                     static_cast<uint16_t>(chained)};
            chained = true;
            next += net::kBlock;
            size_t count = 0, size = 0;
            {
                const std::lock_guard<std::mutex> lock(mMutex);
                for (Peer& peer : mPeers) {
                    if (peer.confirmed && count < sealed.size()) {
                        sealed[count].first = peer.address;
                        size = peer.link.seal(sealed[count].second.data(), packet.data(), packet.size());
                        ++count;
                    }
                }
            }
            for (size_t i = 0; i < count; ++i) {
                sendto(mSocket, sealed[i].second.data(), size, 0, reinterpret_cast<const sockaddr*>(&sealed[i].first),
                       sizeof sealed[i].first);
            }
        }
    }
}

void Speakers::receiveLoop() {
    pthread_setname_np(pthread_self(), "speakers-recv");
    makeRealtime(19);
    std::vector<uint8_t> packet(2048);
    while (!mStop.load()) {
        pollfd waiting{mSocket, POLLIN, 0};
        poll(&waiting, 1, 100);
        for (;;) {
            sockaddr_in from{};
            socklen_t length = sizeof from;
            const ssize_t got =
                    recvfrom(mSocket, packet.data(), packet.size(), 0, reinterpret_cast<sockaddr*>(&from), &length);
            const int64_t now = monotonicNs();
            if (got < 0) {
                break;
            }
            const auto size = static_cast<size_t>(got);
            if (size == secure::kInitBytes && std::memcmp(packet.data(), &secure::kInit, 4) == 0) {
                onInit(packet.data(), from, now);
            } else if (size > secure::kOverhead && std::memcmp(packet.data(), &secure::kData, 4) == 0) {
                onData(packet.data(), size, from, now);
            }
        }
        updateDelay(monotonicNs());
    }
}

void Speakers::onInit(const uint8_t* packet, const sockaddr_in& from, int64_t now) {
    const auto answer = [&](const std::array<uint8_t, secure::kAcceptBytes>& accept) {
        sendto(mSocket, accept.data(), accept.size(), 0, reinterpret_cast<const sockaddr*>(&from), sizeof from);
    };
    {
        // Sent again because the answer got lost, or arrived by broadcast as well.
        const std::lock_guard<std::mutex> lock(mMutex);
        for (const Peer& peer : mPeers) {
            if (!peer.confirmed && std::memcmp(peer.init.data(), packet, peer.init.size()) == 0) {
                answer(peer.accept);
                return;
            }
        }
    }
    mInitBudget = std::min(kInitsPerSecond, mInitBudget + static_cast<double>(now - mInitAt) * 1e-9 * kInitsPerSecond);
    mInitAt = now;
    if (mInitBudget < 1) {
        return;
    }
    mInitBudget -= 1;

    secure::Handshake handshake;
    secure::InitInfo info;
    Peer peer;
    if (!handshake.readFirst(packet + 4, secure::kInitBytes - 4, mMe, peer.phone.key, &info, sizeof info)) {
        return;  // not for us, or not by somebody who knows our key
    }
    peer.phone.name = printable(textOf(info.name, sizeof info.name));
    bool welcome = false;
    {
        const std::lock_guard<std::mutex> lock(mMutex);
        welcome = std::any_of(mPaired.begin(), mPaired.end(), [&](const Paired& p) { return p.key == peer.phone.key; });
        if (info.pairing == 1 && tokenValid(info.token, now)) {
            welcome = peer.pairing = true;
            peer.token = info.token;
        }
    }
    secure::AcceptInfo reply{};
    secure::randomBytes(&reply.session, sizeof reply.session);
    reply.status = welcome ? secure::AcceptInfo::kWelcome : secure::AcceptInfo::kUnknownPhone;
    std::strncpy(reply.name, mName.c_str(), sizeof reply.name - 1);
    std::memcpy(peer.accept.data(), &secure::kAccept, 4);
    if (handshake.writeSecond(peer.accept.data() + 4, &reply, sizeof reply) == 0) {
        return;
    }
    if (welcome) {
        secure::Key fromPhone, toPhone;
        handshake.split(fromPhone, toPhone);
        peer.link = secure::Link(reply.session, toPhone, fromPhone);
        std::memcpy(peer.init.data(), packet, peer.init.size());
        peer.address = from;
        peer.seen = now;
        // A running session stays until the new one is confirmed: this could be a recording.
        const std::lock_guard<std::mutex> lock(mMutex);
        std::erase_if(mPeers, [&](const Peer& p) { return !p.confirmed && p.phone.key == peer.phone.key; });
        if (mPeers.size() >= kMaxPeers) {
            return;
        }
        mPeers.push_back(peer);
    }
    answer(peer.accept);
}

void Speakers::onData(const uint8_t* packet, size_t size, const sockaddr_in& from, int64_t now) {
    uint8_t content[2048];
    uint32_t session;
    std::memcpy(&session, packet + 4, 4);
    Paired added;
    {
        const std::lock_guard<std::mutex> lock(mMutex);
        const auto peer = std::find_if(mPeers.begin(), mPeers.end(), [&](const Peer& p) {
            return p.link.session() == session;
        });
        if (peer == mPeers.end()) {
            return;
        }
        const size_t bytes = peer->link.open(content, packet, size);
        if (bytes < 4) {
            return;
        }
        uint32_t magic;
        std::memcpy(&magic, content, 4);
        if (magic == net::kBye) {
            mPeers.erase(peer);
            return;
        }
        if (magic != net::kHello || bytes != sizeof(net::Hello)) {
            return;
        }
        if (!peer->confirmed) {
            if (peer->pairing) {
                if (!tokenValid(peer->token, now)) {
                    mPeers.erase(peer);  // another phone was faster, or too late
                    return;
                }
                mTokenUntil = 0;
                mTokenUsed = true;
                added = {peer->phone.key, peer->phone.name};
                std::erase_if(mPaired, [&](const Paired& p) { return p.key == added.key; });
                mPaired.push_back(added);
            }
            peer->confirmed = true;
        }
        net::Hello hello;
        std::memcpy(&hello, content, sizeof hello);
        peer->phone.name = printable(textOf(hello.name, sizeof hello.name));
        peer->phone.side = std::min<int>(hello.side, 2);
        peer->phone.needMs = hello.needUs / 1000.0;
        peer->phone.outputMs = hello.outputUs / 1000.0;
        peer->phone.lost = hello.lost;
        peer->phone.gaps = hello.gaps;
        char text[INET_ADDRSTRLEN] = "";
        inet_ntop(AF_INET, &from.sin_addr, text, sizeof text);
        peer->phone.address = text;
        peer->address = from;
        peer->seen = now;
        const secure::Key key = peer->phone.key;
        const auto count = static_cast<uint32_t>(
                std::count_if(mPeers.begin(), mPeers.end(), [&](const Peer& p) { return p.confirmed && p.phone.key != key; }) + 1);
        const net::Pong pong{net::kPong, count, hello.sentNs, now, monotonicNs()};
        uint8_t sealed[sizeof pong + secure::kOverhead];
        const size_t sealedSize = peer->link.seal(sealed, &pong, sizeof pong);
        sendto(mSocket, sealed, sealedSize, 0, reinterpret_cast<const sockaddr*>(&from), sizeof from);
        // The session before this one is over.
        std::erase_if(mPeers, [&](const Peer& p) {
            return p.confirmed && p.phone.key == key && p.link.session() != session;
        });
    }
    if (!added.name.empty() && onPaired) {
        onPaired(added);
    }
}

void Speakers::updateDelay(int64_t now) {
    const std::lock_guard<std::mutex> lock(mMutex);
    std::erase_if(mPeers, [&](const Peer& p) { return now - p.seen > (p.confirmed ? kForgetAfter : kForgetUnconfirmed); });
    double need = 0;
    for (const Peer& peer : mPeers) {
        // A phone that is still measuring starts out with a generous guess.
        if (peer.confirmed) {
            need = std::max(need, peer.phone.needMs > 0 ? peer.phone.needMs : 80.0);
        }
    }
    mDelayUs.store(static_cast<uint32_t>(std::min(need, 250.0) * 1000.0), std::memory_order_relaxed);
}
