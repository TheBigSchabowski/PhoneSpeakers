#pragma once

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "DriftSink.h"
#include "NetProtocol.h"
#include "SecureLink.h"

inline int64_t localNs() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000LL + t.tv_nsec;
}

/** The computer a phone is paired with, and what it needs to prove itself there. */
struct Pairing {
    std::vector<std::string> hosts;  // last known addresses; a broadcast finds new ones
    uint16_t port = net::kPort;
    secure::Key computer{};  // its public key, from the QR code
    secure::Key secret{};    // this phone's own
    bool pairing = false;    // token not used yet
    secure::Token token{};
};

/**
 * Phone side: finds the computer, keeps both clocks aligned, collects the blocks and hands
 * out each sample exactly delayUs after the input delivered it. No Android in here;
 * tests/net_test.cpp runs it against NetSpeakers on the Mac, tests/secure_test.cpp
 * against Speakers on Linux.
 *
 * Started with a Pairing it listens to that one computer only and never to anything
 * unencrypted. Without one it speaks the open protocol of the Mac.
 */
class Receiver {
public:
    enum Side { kLeft = 0, kStereo = 1, kRight = 2 };

    ~Receiver() { stop(); }

    // host: the Mac's address, or empty to look for it by broadcast.
    bool start(uint32_t id, const std::string& name, const std::string& host, double deviceRate,
               uint16_t port = net::kPort) {
        stop();
        mSecure = false;
        mSearch.assign(1, address(host, port));
        return open(id, name, deviceRate);
    }

    bool start(uint32_t id, const std::string& name, const Pairing& pairing, double deviceRate) {
        stop();
        mSecure = true;
        mPairing = pairing;
        mSearch.clear();
        for (const std::string& host : pairing.hosts) {
            mSearch.push_back(address(host, pairing.port));
        }
        mSearch.push_back(address("", pairing.port));
        return open(id, name, deviceRate);
    }

    void stop() {
        if (mSocket < 0) {
            return;
        }
        mStop.store(true);
        mThread.join();
        close(mSocket);
        mSocket = -1;
        mReady.store(false);
        mConnected.store(false);
        mPlaying.store(false);
        mRefused.store(false);
        mBlocked.store(false);
    }

private:
    // Empty or not an address: everybody in this network.
    static sockaddr_in address(const std::string& host, uint16_t port) {
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_port = htons(port);
        if (host.empty() || inet_pton(AF_INET, host.c_str(), &to.sin_addr) != 1) {
            to.sin_addr.s_addr = INADDR_BROADCAST;
        }
        return to;
    }

    bool open(uint32_t id, const std::string& name, double deviceRate) {
        mSocket = socket(AF_INET, SOCK_DGRAM, 0);
        if (mSocket < 0) {
            return false;
        }
        const int on = 1, tos = 0xB8;
        setsockopt(mSocket, SOL_SOCKET, SO_BROADCAST, &on, sizeof on);
        setsockopt(mSocket, IPPROTO_IP, IP_TOS, &tos, sizeof tos);
#ifdef __APPLE__
        const int voice = NET_SERVICE_TYPE_VO;
        setsockopt(mSocket, SOL_SOCKET, SO_NET_SERVICE_TYPE, &voice, sizeof voice);
#endif
        fcntl(mSocket, F_SETFL, O_NONBLOCK);
        mId = id;
        mName = name;
        mDeviceRate = deviceRate;
        mStop.store(false);
        mThread = std::thread([this] { run(); });
        return true;
    }

public:
    void setSide(int side) { mSide.store(std::clamp(side, 0, 2)); }
    // Fast ignores short disturbances of the Wi-Fi (they are heard once and over), safe
    // keeps enough distance for them. Music is for listening only: always far enough away
    // for a Wi-Fi card that looks at other channels for a moment.
    enum Mode { kFast = 0, kSafe = 1, kMusic = 2 };
    void setMode(int mode) { mMode.store(std::clamp(mode, 0, 2)); }

    // Audio thread. out: stereo. heardNs: local time at which out[0] leaves the
    // speaker; nowNs: local time of the callback.
    void render(float* out, int frames, int64_t heardNs, int64_t nowNs) {
        std::fill_n(out, frames * 2, 0.0f);
        // How long before being heard the last frame of a block has to exist.
        const float ahead = static_cast<float>((heardNs - nowNs) * 1e-6 + frames * 1000.0 / mDeviceRate);
        const float known = mAheadMs.load(std::memory_order_relaxed);
        mAheadMs.store(ahead > known ? ahead : known + (ahead - known) * 0.002f, std::memory_order_relaxed);
        if (!mReady.load(std::memory_order_acquire) || mIdle.load(std::memory_order_relaxed)) {
            return;
        }
        int64_t frame, captured;
        uint32_t seq;
        int attempts = 0;
        do {
            seq = mClockSeq.load();
            frame = mClockFrame.load();
            captured = mClockNs.load();
            if (++attempts > 50) {
                return;
            }
        } while ((seq & 1u) != 0 || mClockSeq.load() != seq);
        const int64_t onMac = heardNs + mOffsetNs.load(std::memory_order_relaxed);
        const double wanted = static_cast<double>(frame) +
                              static_cast<double>(onMac - captured - mDelayUs.load(std::memory_order_relaxed) * 1000LL) *
                                      1e-9 * mRate;
        const int side = mSide.load(std::memory_order_relaxed);
        bool complete = true;
        for (int done = 0; done < frames;) {
            const int n = std::min(frames - done, kChunk);
            const double at = wanted + done * mRate / mDeviceRate;
            complete &= mLeft.read(mOutLeft, n, at);
            complete &= mRight.read(mOutRight, n, at);
            for (int i = 0; i < n; ++i) {
                out[2 * (done + i)] = side == kRight ? mOutRight[i] : mOutLeft[i];
                out[2 * (done + i) + 1] = side == kLeft ? mOutLeft[i] : mOutRight[i];
            }
            done += n;
        }
        if (!complete) {
            mOpenGaps.fetch_add(1, std::memory_order_relaxed);
        }
    }

    struct Stats {
        bool connected = false;
        bool playing = false;  // sound is arriving; a connected computer may be silent
        bool refused = false;  // the computer does not know this phone (any more)
        bool blocked = false;  // macOS does not let this app into the local network
        double delayMs = 0, needMs = 0, outputMs = 0, roundTripMs = 0;
        uint32_t lost = 0, gaps = 0, speakers = 0;
        std::string mac;
    };
    Stats stats() {
        Stats s;
        s.connected = mConnected.load();
        s.playing = mPlaying.load();
        s.refused = mRefused.load();
        s.blocked = mBlocked.load();
        s.delayMs = mDelayUs.load() / 1000.0;
        s.needMs = mNeedMs.load();
        s.outputMs = mAheadMs.load();
        s.roundTripMs = mRoundTripMs.load();
        s.lost = mLost.load();
        s.gaps = mGaps.load();
        s.speakers = mSpeakers.load();
        const std::lock_guard<std::mutex> lock(mMutex);
        s.mac = mMac;
        return s;
    }

private:
    static constexpr int kChunk = 512;
    static constexpr double kMusicMs = 150;
    static constexpr size_t kSeconds = 12;            // history for the delay
    static constexpr int64_t kHelloEvery = 50000000;  // ns
    static constexpr int64_t kLostAfter = 1500000000;
    // With encryption finding each other again takes longer, so it is worth waiting.
    static constexpr int64_t kSecureLostAfter = 4000000000;
    static constexpr int64_t kIdleAfter = 500000000;        // no sound: the computer plays nothing
    static constexpr int64_t kHelloIdle = 250000000;        // then the radio may rest, too
    static constexpr int64_t kInitEvery = 250000000;
    static constexpr int64_t kInitRefused = 2000000000;
    static constexpr int kInitsPerHandshake = 20;

    void run() {
#ifdef __ANDROID__
        setpriority(PRIO_PROCESS, 0, -19);
#elif defined(__APPLE__)
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
        std::vector<uint8_t> packet(2048), content(2048);
        sockaddr_in mac{};
        bool found = false;
        int64_t lastHello = 0, lastAudio = 0, lastNeed = 0, lastHeard = 0;
        mNext = -1;
        mIdle.store(false);
        forgetLateness();
        mTimes.clear();
        mInits = 0;
        while (!mStop.load()) {
            int64_t now = localNs();
            const bool resting = mSecure && found && now - lastAudio > 2000000000;
            const int64_t every = !mSecure ? kHelloEvery
                                  : !found ? (mRefused.load() ? kInitRefused : kInitEvery)
                                  : resting ? kHelloIdle
                                            : kHelloEvery;
            if (now - lastHello >= every) {
                lastHello = now;
                if (mSecure && !found) {
                    sendInit();
                } else {
                    sendHello(found ? mac : mSearch[0], now);
                }
            }
            pollfd waiting{mSocket, POLLIN, 0};
            const int64_t left = every - (localNs() - lastHello);
            poll(&waiting, 1, static_cast<int>(std::clamp<int64_t>(left / 1000000 + 1, 1, 50)));
            for (;;) {
                sockaddr_in from{};
                socklen_t size = sizeof from;
                const ssize_t got = recvfrom(mSocket, packet.data(), packet.size(), 0,
                                             reinterpret_cast<sockaddr*>(&from), &size);
                now = localNs();
                if (got < 0) {
                    break;
                }
                const uint8_t* data = packet.data();
                size_t bytes = static_cast<size_t>(got);
                if (mSecure) {
                    if (!found) {
                        if (readAccept(data, bytes)) {
                            found = true;
                            mac = from;
                            lastHeard = now;
                            lastHello = 0;  // the computer waits for proof that this is no replay
                            remember(from);
                        }
                        continue;
                    }
                    bytes = mLink.open(content.data(), data, bytes);
                    data = content.data();
                }
                if (bytes < 4) {
                    continue;
                }
                uint32_t magic;
                std::memcpy(&magic, data, 4);
                if (magic == net::kPong && bytes == sizeof(net::Pong)) {
                    net::Pong pong;
                    std::memcpy(&pong, data, sizeof pong);
                    if (!found) {
                        found = true;
                        mac = from;
                        remember(from);
                    }
                    if (mSecure || from.sin_addr.s_addr == mac.sin_addr.s_addr) {
                        lastHeard = now;
                        mSpeakers.store(pong.receivers);
                        alignClock(pong, now);
                    }
                } else if (magic == net::kAudio && found &&
                           (mSecure || from.sin_addr.s_addr == mac.sin_addr.s_addr)) {
                    if (take(data, bytes, now)) {
                        lastAudio = now;
                    }
                } else if (magic == net::kBye && mSecure) {
                    lastHeard = now - kSecureLostAfter - 1;
                }
            }
            if (now - lastNeed > 250000000) {
                lastNeed = now;
                updateNeed();
            }
            const bool playing = found && now - lastAudio < kIdleAfter;
            if (mSecure && !playing) {
                mIdle.store(true);
            }
            mPlaying.store(playing);
            mConnected.store(mSecure ? found : playing);
            if (found && now - lastHeard > (mSecure ? kSecureLostAfter : kLostAfter)) {
                // Sender closed or network changed: look again, with fresh clocks.
                found = false;
                mConnected.store(false);
                mPlaying.store(false);
                mReady.store(false);
                mTimes.clear();
                forgetLateness();
                mNeedMs.store(0);
                mNext = -1;
                mInits = 0;
            }
        }
        if (mSecure && found) {
            sendSealed(&net::kBye, sizeof net::kBye, mac);
        }
    }

    void remember(const sockaddr_in& from) {
        char text[INET_ADDRSTRLEN] = "";
        inet_ntop(AF_INET, &from.sin_addr, text, sizeof text);
        const std::lock_guard<std::mutex> lock(mMutex);
        mMac = text;
    }

    void sendHello(const sockaddr_in& to, int64_t now) {
        net::Hello hello{net::kHello, mId, now, static_cast<uint32_t>(mNeedMs.load() * 1000),
                         static_cast<uint32_t>(std::max(0.0f, mAheadMs.load()) * 1000), mLost.load(),
                         mGaps.load(), static_cast<uint8_t>(mSide.load()), {}};
        std::strncpy(hello.name, mName.c_str(), sizeof hello.name - 1);
        if (mSecure) {
            sendSealed(&hello, sizeof hello, to);
        } else {
            sendto(mSocket, &hello, sizeof hello, 0, reinterpret_cast<const sockaddr*>(&to), sizeof to);
        }
    }

    void sendSealed(const void* plain, size_t size, const sockaddr_in& to) {
        uint8_t sealed[256];
        const size_t bytes = mLink.seal(sealed, plain, size);
        sendto(mSocket, sealed, bytes, 0, reinterpret_cast<const sockaddr*>(&to), sizeof to);
    }

    // The same message again until an answer comes, a new one every few seconds.
    void sendInit() {
        if (mInits++ % kInitsPerHandshake == 0) {
            secure::InitInfo info{mId, static_cast<uint8_t>(mPairing.pairing), mPairing.token, {}};
            std::strncpy(info.name, mName.c_str(), sizeof info.name - 1);
            std::memcpy(mInit, &secure::kInit, 4);
            mHandshake.writeFirst(mInit + 4, secure::KeyPair::from(mPairing.secret), mPairing.computer, &info,
                                  sizeof info);
        }
        for (const sockaddr_in& to : mSearch) {
            const bool sent =
                    sendto(mSocket, mInit, sizeof mInit, 0, reinterpret_cast<const sockaddr*>(&to), sizeof to) >= 0;
            // The last one is the broadcast, which needs nobody to be there.
            mBlocked.store(!sent && (errno == EHOSTUNREACH || errno == EPERM));
        }
    }

    // Only the computer from the QR code can write this, and only as an answer to mInit.
    bool readAccept(const uint8_t* data, size_t size) {
        secure::AcceptInfo info;
        if (mInits == 0 || size != secure::kAcceptBytes || std::memcmp(data, &secure::kAccept, 4) != 0 ||
            !mHandshake.readSecond(data + 4, size - 4, &info, sizeof info)) {
            return false;
        }
        mRefused.store(info.status != secure::AcceptInfo::kWelcome);
        if (info.status != secure::AcceptInfo::kWelcome) {
            mInits = 0;  // that handshake is used up
            return false;
        }
        secure::Key send, receive;
        mHandshake.split(send, receive);
        mLink = secure::Link(info.session, send, receive);
        return true;
    }

    // The exchange with the shortest round trip in the last seconds is the least
    // disturbed one, its two ways are the most alike.
    void alignClock(const net::Pong& pong, int64_t now) {
        const int64_t trip = (now - pong.sentNs) - (pong.repliedNs - pong.receivedNs);
        const int64_t offset = ((pong.receivedNs - pong.sentNs) + (pong.repliedNs - now)) / 2;
        mTimes.push_back({now, trip, offset});
        while (mTimes.front().at < now - 10000000000LL) {
            mTimes.erase(mTimes.begin());
        }
        const auto best = std::min_element(mTimes.begin(), mTimes.end(),
                                           [](const Time& a, const Time& b) { return a.trip < b.trip; });
        mOffsetNs.store(best->offset, std::memory_order_relaxed);
        mRoundTripMs.store(static_cast<float>(best->trip * 1e-6));
    }

    bool take(const uint8_t* data, size_t size, int64_t now) {
        net::Audio head;
        if (size < sizeof head) {
            return false;
        }
        std::memcpy(&head, data, sizeof head);
        const size_t block = static_cast<size_t>(head.frames) * 4;
        if (head.frames == 0 || head.frames > kChunk || head.rate < 8000 || head.rate > 192000 ||
            size < sizeof head + 2 * block || mTimes.empty()) {
            return false;
        }
        if (!mReady.load(std::memory_order_relaxed) || head.rate != static_cast<uint32_t>(mRate) ||
            std::llabs(head.frame - mNext) > head.rate) {
            // First block, or the sender was restarted.
            mReady.store(false);
            usleep(20000);  // the audio thread has let go of the sinks
            mRate = head.rate;
            for (DriftSink* sink : {&mLeft, &mRight}) {
                sink->setJumpFrames(mRate * 0.006);
                sink->prepare(mRate, mDeviceRate);
            }
            mNext = head.frame;
            forgetLateness();
        }
        const bool resumed = mIdle.load(std::memory_order_relaxed);
        // Whether silence was a gap or the end of the music is known once it goes on.
        const uint32_t gaps = mOpenGaps.exchange(0, std::memory_order_relaxed);
        if (resumed) {
            forgetLateness();  // the first packets wake the Wi-Fi up and are no measure
        } else {
            mGaps.fetch_add(gaps, std::memory_order_relaxed);
        }
        if (head.frame < mNext) {
            return true;  // overtaken, its content came with the packet after it
        }
        const int16_t* current = reinterpret_cast<const int16_t*>(data + sizeof head);
        const bool rescued = head.previous != 0 && head.frame - head.frames == mNext;
        if (rescued) {
            write(current + 2 * head.frames, head.frames, mNext);
            mNext += head.frames;
        }
        while (mNext < head.frame) {
            // Lost for good. Fades the last sample out instead of cutting it off.
            int16_t fade[2 * kChunk];
            const int n = static_cast<int>(std::min<int64_t>(head.frame - mNext, kChunk));
            for (int i = 0; i < n; ++i) {
                mLast[0] *= 0.97f;
                mLast[1] *= 0.97f;
                fade[2 * i] = static_cast<int16_t>(mLast[0]);
                fade[2 * i + 1] = static_cast<int16_t>(mLast[1]);
            }
            write(fade, n, mNext);
            mNext += n;
            if (!resumed) {
                mLost.fetch_add(1, std::memory_order_relaxed);
            }
        }
        write(current, head.frames, head.frame);
        mNext = head.frame + head.frames;

        const uint32_t seq = mClockSeq.load(std::memory_order_relaxed);
        mClockSeq.store(seq + 1);
        mClockFrame.store(head.frame);
        mClockNs.store(head.captureNs);
        mClockSeq.store(seq + 2);
        mDelayUs.store(head.delayUs, std::memory_order_relaxed);

        // From the input delivering a block's first frame to having it here.
        const double late = (now + mOffsetNs.load(std::memory_order_relaxed) - head.captureNs) * 1e-6;
        if (rescued) {
            note(late + head.frames * 1000.0 / mRate);
        }
        note(late);
        mIdle.store(false, std::memory_order_relaxed);
        mReady.store(true, std::memory_order_release);
        return true;
    }

    void write(const int16_t* stereo, int frames, int64_t frame) {
        for (int i = 0; i < frames; ++i) {
            mInLeft[i] = stereo[2 * i] / 32768.0f;
            mInRight[i] = stereo[2 * i + 1] / 32768.0f;
        }
        mLast[0] = stereo[2 * frames - 2];
        mLast[1] = stereo[2 * frames - 1];
        mLeft.write(mInLeft, frames, frame);
        mRight.write(mInRight, frames, frame);
    }

    void forgetLateness() {
        mSecond.clear();
        mSeconds.clear();
        mWarmUp = 100;
        mSettled = 0;
    }

    void note(double lateMs) {
        if (mWarmUp > 0) {
            --mWarmUp;  // clocks not aligned yet
            return;
        }
        mSecond.push_back(static_cast<float>(lateMs));
        if (static_cast<double>(mSecond.size()) * net::kBlock < mRate) {
            return;
        }
        std::sort(mSecond.begin(), mSecond.end());
        mSeconds.push_back({mSecond[mSecond.size() * 99 / 100], mSecond.back()});
        mSecond.clear();
        if (mSeconds.size() > kSeconds) {
            mSeconds.erase(mSeconds.begin());
        }
    }

    // Four times a second.
    void updateNeed() {
        if (mSeconds.empty()) {
            return;
        }
        const int mode = mMode.load();
        const bool safe = mode != kFast;
        std::vector<float> late;
        for (const Second& second : mSeconds) {
            late.push_back(safe ? second.all : second.most);
        }
        std::sort(late.begin(), late.end());
        const size_t ignored = safe ? 0 : late.size() / 6;
        const double measured = late[late.size() - 1 - ignored] + mAheadMs.load() +
                                DriftSink::kTaps / 2 * 1000.0 / mRate + 1.0;
        const double need = mode == kMusic ? std::max(measured, kMusicMs) : measured;
        const double now = mNeedMs.load();
        mSettled = now - need > 8.0 ? mSettled + 1 : 0;
        // Up at once. Down so slowly that the pitch does not move audibly, unless there
        // is a lot to gain: then in one step.
        double next = now;
        if (now <= 0 || need > now || mSettled >= 8) {
            next = need;
            mSettled = 0;
        } else if (need < now - 1.0) {
            next = std::max(need + 0.5, now - 0.7);
        }
        mNeedMs.store(static_cast<float>(std::clamp(next, 1.0, safe ? 200.0 : 100.0)));
    }

    struct Second {
        float most, all;  // 99 % of the blocks were here after this many ms, all of them
    };
    struct Time {
        int64_t at, trip, offset;
    };

    int mSocket = -1;
    uint32_t mId = 0;
    std::string mName, mMac;
    std::mutex mMutex;
    std::vector<sockaddr_in> mSearch;
    double mDeviceRate = 48000, mRate = 44100;
    std::thread mThread;
    std::atomic<bool> mStop{false}, mReady{false}, mConnected{false};
    std::atomic<int> mMode{kFast};
    std::atomic<bool> mPlaying{false}, mRefused{false}, mBlocked{false}, mIdle{false};
    std::atomic<int> mSide{kStereo};

    // Set before the threads start.
    bool mSecure = false;
    Pairing mPairing;

    // Network thread.
    secure::Handshake mHandshake;
    secure::Link mLink;
    uint8_t mInit[secure::kInitBytes] = {};
    int mInits = 0;
    std::vector<Time> mTimes;
    std::vector<float> mSecond;
    std::vector<Second> mSeconds;
    int mWarmUp = 0, mSettled = 0;
    int64_t mNext = -1;
    float mLast[2] = {0, 0};
    float mInLeft[kChunk], mInRight[kChunk];

    DriftSink mLeft, mRight;
    std::atomic<uint32_t> mClockSeq{0};
    std::atomic<int64_t> mClockFrame{0}, mClockNs{0}, mOffsetNs{0};
    std::atomic<uint32_t> mDelayUs{0}, mLost{0}, mGaps{0}, mOpenGaps{0}, mSpeakers{0};
    std::atomic<float> mAheadMs{0}, mNeedMs{0}, mRoundTripMs{0};

    float mOutLeft[kChunk], mOutRight[kChunk];  // audio thread
};
