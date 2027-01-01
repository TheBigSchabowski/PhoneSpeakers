// The encrypted path: Noise against published test vectors, what must be refused, then
// Speakers against two Receivers through a proxy that delays and drops like a busy Wi-Fi.
#include <cstdio>
#include <functional>
#include <random>

#include "../linux/Speakers.h"
#include "Receiver.h"

namespace {

int gFailures = 0;
void check(bool good, const char* what) {
    printf("%s  %s\n", good ? "ok  " : "FAIL", what);
    fflush(stdout);
    gFailures += !good;
}

std::vector<uint8_t> hex(const char* text) {
    std::vector<uint8_t> out;
    for (; text[0] && text[1]; text += 2) {
        const char two[3] = {text[0], text[1], 0};
        out.push_back(static_cast<uint8_t>(strtol(two, nullptr, 16)));
    }
    return out;
}
secure::Key key(const char* text) {
    secure::Key k;
    const auto bytes = hex(text);
    std::copy_n(bytes.begin(), 32, k.begin());
    return k;
}

// Noise_IK_25519_ChaChaPoly_BLAKE2b from cacophony's vectors
// (https://github.com/haskell-cryptography/cacophony/blob/master/vectors/cacophony.txt).
void testVectors() {
    const auto phone = secure::KeyPair::from(key("e61ef9919cde45dd5f82166404bd08e38bceb5dfdfded0a34c8df7ed542214d1"));
    const auto computer = secure::KeyPair::from(key("4a3acbfdb163dec651dfa3194dece676d437029c62a408b4c5ea9114246e4893"));
    const auto phoneOnce = secure::KeyPair::from(key("893e28b9dc6ca8d611ab664754b8ceb7bac5117349a4439a6b0569da977c464a"));
    const auto computerOnce = secure::KeyPair::from(key("bbdb4cdbd309f1a1f2e1456967fe288cadd6f712d65dc7b7793d5e63da6b375b"));
    check(computer.open == key("31e0303fd6418d2f8c0e78b91f22e8caed0fbe48656dcf4767e4834f701b8f62"), "vectors: public key");
    const auto payload1 = hex("4c756477696720766f6e204d69736573"), payload2 = hex("4d757272617920526f746862617264");
    secure::Handshake a, b;
    std::vector<uint8_t> first(secure::Handshake::kFirst + payload1.size());
    a.writeFirst(first.data(), phone, computer.open, payload1.data(), payload1.size(), phoneOnce, "John Galt");
    check(first == hex("ca35def5ae56cec33dc2036731ab14896bc4c75dbb07a61f879f8e3afa4c7944ba83a447b38c83e327ad936929812f62488"
                       "4847b7831e95e197b2f797088efdd2f88f1db7e1fb0e99c64419097af91cee64e470f4b6fcd9298ce0b56fe20f86e13bf7"
                       "0439c538e3602a7127af71a29cc"),
          "vectors: first message");
    secure::Key seen;
    std::vector<uint8_t> read(payload1.size());
    check(b.readFirst(first.data(), first.size(), computer, seen, read.data(), read.size(), "John Galt") &&
                  seen == phone.open && read == payload1,
          "vectors: computer reads it");
    std::vector<uint8_t> second(secure::Handshake::kSecond + payload2.size());
    b.writeSecond(second.data(), payload2.data(), payload2.size(), computerOnce);
    check(second == hex("95ebc60d2b1fa672c1f46a8aa265ef51bfe38e7ccb39ec5be34069f1448088439f069b267a06b3de3ecb1043bcb098e9af91"
                        "d9c64748d998c7b47890871571"),
          "vectors: second message");
    auto forged = second;
    forged[40] ^= 1;
    read.resize(payload2.size());
    check(!a.readSecond(forged.data(), forged.size(), read.data(), read.size()), "a forged answer is refused");
    check(a.readSecond(second.data(), second.size(), read.data(), read.size()) && read == payload2,
          "and the real one still counts");
    const auto hash = hex("1c8fa891cb414fedba6daa7c6f4ae0a6d98e5f9768cc9cecd27e805614943ee9c8a1b27fbfb76dc197255c8aa69f6b4285c42384"
                          "0b8bedf45e652ca64f797d81");
    check(std::memcmp(a.hash(), hash.data(), 64) == 0 && std::memcmp(b.hash(), hash.data(), 64) == 0, "vectors: transcript hash");
    secure::Key up, down, up2, down2;
    a.split(up, down);
    b.split(up2, down2);
    check(up == up2 && down == down2, "both sides have the same keys");
    const auto third = hex("462e20412e20486179656b"), fourth = hex("4361726c204d656e676572");
    std::vector<uint8_t> out(third.size() + secure::kTag);
    secure::lock(out.data(), up, 0, nullptr, 0, third.data(), third.size());
    const bool one = out == hex("cd54383060e7a28434cca27fb1cc524cfbabeb18181589df219d07");
    secure::lock(out.data(), down, 0, nullptr, 0, fourth.data(), fourth.size());
    check(one && out == hex("a856d3bf0246bfc476c655009cd1ed677b8dcc5b349ae8ef2a05f2"), "vectors: packets both ways");
}

void testLink() {
    const auto k1 = secure::KeyPair::random().secret, k2 = secure::KeyPair::random().secret;
    secure::Link a(7, k1, k2), b(7, k2, k1), stranger(7, k2, k2);
    uint8_t packets[3][64], out[64];
    size_t size = 0;
    for (auto& packet : packets) size = a.seal(packet, "hello", 5);
    check(b.open(out, packets[1], size) == 5 && std::memcmp(out, "hello", 5) == 0, "a packet arrives");
    check(b.open(out, packets[1], size) == 0, "not a second time");
    check(b.open(out, packets[0], size) == 5 && b.open(out, packets[2], size) == 5, "an overtaken one still does");
    bool anyBroken = false;
    a.seal(packets[0], "hello", 5);
    for (size_t i = 0; i < size; ++i) {
        packets[0][i] ^= 1;
        anyBroken |= b.open(out, packets[0], size) != 0;
        packets[0][i] ^= 1;
    }
    check(!anyBroken, "one flipped bit anywhere: refused");
    check(stranger.open(out, packets[0], size) == 0, "wrong key: refused");
    check(b.open(out, packets[0], size) == 5, "untouched: accepted");
    for (int i = 0; i < 3000; ++i) b.open(out, packets[1], a.seal(packets[1], "hello", 5));
    check(b.open(out, packets[0], size) == 0, "a very old one: refused");
    std::array<uint8_t, 32> back;
    check(secure::fromText(secure::toText(k1.data(), 32), back) && back == k1 && !secure::fromText("abc", back), "keys as text");
}

double nowSeconds() { return localNs() * 1e-9; }

// Hands packets on in both directions, and remembers them like somebody listening in.
struct Proxy {
    int in, out;
    std::atomic<double> loss;
    std::thread thread;
    std::atomic<bool> stop{false};
    std::mutex mutex;
    std::vector<std::vector<char>> toPhone, toComputer;
    sockaddr_in phone{};
    Proxy(uint16_t port, uint16_t server, double lossRate, double jitterMs, unsigned seed) : loss(lossRate) {
        in = socket(AF_INET, SOCK_DGRAM, 0);
        out = socket(AF_INET, SOCK_DGRAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = htons(port);
        bind(in, (sockaddr*)&a, sizeof a);
        a.sin_port = htons(server);
        connect(out, (sockaddr*)&a, sizeof a);
        fcntl(in, F_SETFL, O_NONBLOCK);
        fcntl(out, F_SETFL, O_NONBLOCK);
        thread = std::thread([=, this] {
            std::mt19937 random(seed);
            std::uniform_real_distribution<double> u(0, 1);
            struct Packet { double due; bool toPhone; std::vector<char> data; };
            std::vector<Packet> queue;
            double last[2] = {0, 0};
            char buffer[2048];
            while (!stop) {
                const double now = nowSeconds();
                for (int k = 0; k < 2; ++k) {
                    for (;;) {
                        sockaddr_in from{};
                        socklen_t n = sizeof from;
                        const ssize_t got = recvfrom(k ? out : in, buffer, sizeof buffer, 0, (sockaddr*)&from, &n);
                        if (got <= 0) break;
                        {
                            const std::lock_guard<std::mutex> lock(mutex);
                            if (!k) phone = from;
                            auto& log = k ? toPhone : toComputer;
                            if (log.size() < 8000) log.emplace_back(buffer, buffer + got);
                        }
                        if (u(random) < loss) continue;
                        const double r = u(random);
                        last[k] = std::max(last[k], now + 0.001 + 0.001 * jitterMs * r * r * r);  // late, but in order
                        queue.push_back({last[k], k == 1, {buffer, buffer + got}});
                    }
                }
                for (size_t i = 0; i < queue.size();) {
                    if (queue[i].due <= now) {
                        if (queue[i].toPhone) sendto(in, queue[i].data.data(), queue[i].data.size(), 0, (sockaddr*)&phone, sizeof phone);
                        else send(out, queue[i].data.data(), queue[i].data.size(), 0);
                        queue.erase(queue.begin() + static_cast<long>(i));
                    } else ++i;
                }
                usleep(200);
            }
        });
    }
    ~Proxy() { stop = true; thread.join(); close(in); close(out); }
    void inject(const void* data, size_t size) {
        const std::lock_guard<std::mutex> lock(mutex);
        sendto(in, data, size, 0, (sockaddr*)&phone, sizeof phone);
    }
};

struct Fit { double amplitude, phase, rest; };
// Exact least squares for a 441 Hz sine whose phase turns slowly within the window.
Fit fit(const std::vector<float>& y, const std::vector<double>& t, double t0, size_t from, size_t to, double turn) {
    double ss = 0, sc = 0, cc = 0, ys = 0, yc = 0, yy = 0;
    const double middle = (from + to) * 0.5;
    for (size_t i = from; i < to; ++i) {
        const double x = 2 * M_PI * 441 * (t[i] - t0) + turn * (i - middle), s = std::sin(x), c = std::cos(x);
        ss += s * s; sc += s * c; cc += c * c; ys += y[i] * s; yc += y[i] * c; yy += y[i] * y[i];
    }
    const double d = ss * cc - sc * sc, a = (ys * cc - yc * sc) / d, b = (yc * ss - ys * sc) / d;
    return {std::hypot(a, b), std::atan2(b, a), std::max(1e-12, yy - a * ys - b * yc) / std::max(1e-12, yy)};
}

bool waitFor(double seconds, const std::function<bool()>& done) {
    for (const double end = nowSeconds() + seconds; nowSeconds() < end; usleep(10000)) {
        if (done()) return true;
    }
    return done();
}

void testNetwork() {
    const auto me = secure::KeyPair::random();
    const auto phoneA = secure::KeyPair::random(), phoneB = secure::KeyPair::random(), other = secure::KeyPair::random();
    auto speakers = std::make_unique<Speakers>();
    std::atomic<int> pairedCalls{0};
    speakers->onPaired = [&](const Speakers::Paired&) { ++pairedCalls; };
    if (!speakers->start(48000, me, "test", {{phoneB.open, "B"}}, 47821)) { check(false, "port 47821"); return; }
    Proxy wifiA(47822, 47821, 0.01, 6, 1), wifiB(47823, 47821, 0.01, 12, 2);
    const auto pairing = [&](const secure::KeyPair& phone, uint16_t port) {
        Pairing p;
        p.hosts = {"127.0.0.1"};
        p.port = port;
        p.computer = me.open;
        p.secret = phone.secret;
        return p;
    };
    Receiver a, b;
    a.setSide(Receiver::kLeft);
    b.setSide(Receiver::kRight);
    a.setMode(Receiver::kSafe);
    b.setMode(Receiver::kSafe);

    // ---- who gets in ----
    a.start(1, "A", pairing(phoneA, 47822), 48000);
    check(waitFor(3, [&] { return a.stats().refused; }) && speakers->phones().empty(), "an unknown phone is refused");
    Pairing withToken = pairing(phoneA, 47822);
    withToken.pairing = true;
    withToken.token = speakers->openPairing(60);
    withToken.token[3] ^= 1;
    a.start(1, "A", withToken, 48000);
    check(waitFor(3, [&] { return a.stats().refused; }) && speakers->phones().empty(), "with a wrong code, too");
    withToken.token[3] ^= 1;
    a.start(1, "A", withToken, 48000);
    check(waitFor(3, [&] { return a.stats().connected; }) && waitFor(1, [&] { return pairedCalls == 1; }), "with the right code it is paired");
    check(speakers->pairingState() == Speakers::Pairing::kUsed && speakers->paired().size() == 2, "the code is used up");
    {
        Receiver c;
        Pairing again = withToken;
        again.secret = other.secret;
        c.start(3, "C", again, 48000);
        check(waitFor(3, [&] { return c.stats().refused; }), "a photo of the code is worth nothing afterwards");
    }
    {
        Receiver c;
        Pairing wrong = pairing(phoneA, 47821);
        wrong.computer = other.open;
        c.start(3, "C", wrong, 48000);
        usleep(1500000);
        check(!c.stats().connected && !c.stats().refused, "a phone ignores any computer but its own");
    }
    a.start(1, "A", pairing(phoneA, 47822), 48000);
    b.start(2, "B", pairing(phoneB, 47823), 48000);
    check(waitFor(3, [&] { return a.stats().connected && b.stats().connected && speakers->phones().size() == 2; }),
          "paired phones come back without a code");
    check(!a.stats().playing, "connected, but silent while nothing plays");

    // ---- sound ----
    std::atomic<bool> stop{false}, pause{false};
    Speakers* sink = speakers.get();
    std::thread input([&] {
        const double start = nowSeconds();
        float block[128];
        for (int64_t n = 0; !stop; n += 64) {
            const double due = start + (n + 64) / 48000.0;
            while (nowSeconds() < due) usleep(100);
            if (pause) continue;
            for (int i = 0; i < 64; ++i) {
                const double x = 2 * M_PI * 441 * n / 48000.0 + 2 * M_PI * 441 * i / 48000.0;
                block[2 * i] = 0.5f * (float)std::sin(x);
                block[2 * i + 1] = 0.25f * (float)std::sin(x);
            }
            sink->write(block, 64, static_cast<int64_t>((due - 64 / 48000.0) * 1e9));
        }
    });
    std::vector<float> heard[2], resumed;
    std::vector<double> times[2];
    std::atomic<bool> record{false}, recordResume{false};
    auto play = [&](Receiver& phone, int k, double ppm) {
        const double rate = 48000 * (1 + ppm * 1e-6);
        const int64_t start = localNs();
        std::vector<float> out(192);
        for (long n = 0; !stop; ++n) {
            const int64_t due = start + (int64_t)(n * 96 / rate * 1e9);
            while (localNs() < due) usleep(100);
            phone.render(out.data(), 96, due + 8000000, due);
            for (int i = 0; i < 96; ++i) {
                if (record) {
                    heard[k].push_back(out[2 * i + (k == 0 ? 1 : 0)]);  // both sides must carry the chosen channel
                    times[k].push_back((due + 8000000) * 1e-9 + i / rate);
                }
                if (k == 0 && recordResume) resumed.push_back(out[2 * i]);
            }
        }
    };
    std::thread pa([&] { play(a, 0, 0); }), pb([&] { play(b, 1, 60); });
    usleep(10000000);
    record = true;
    const auto forgedAudio = [&] {
        // What the open protocol of the Mac would play: loud noise from somebody else.
        uint8_t packet[net::kAudioBytes];
        secure::randomBytes(packet, sizeof packet);
        net::Audio head{net::kAudio, 1000, 1, localNs(), 48000, net::kBlock, 0};
        std::memcpy(packet, &head, sizeof head);
        wifiA.inject(packet, sizeof packet);
        std::vector<char> replay;
        {
            const std::lock_guard<std::mutex> lock(wifiA.mutex);
            replay = wifiA.toPhone[wifiA.toPhone.size() - 5];
        }
        wifiA.inject(replay.data(), replay.size());
    };
    for (int i = 0; i < 400; ++i) { forgedAudio(); usleep(10000); }
    record = false;
    const double delay = speakers->delaySeconds() * 1000;
    const size_t window = 2400, windows = std::min(heard[0].size(), heard[1].size()) / window;
    std::vector<double> phase[2];
    for (int k = 0; k < 2; ++k) {
        double level = 0, worst = -200;
        int bad = 0;
        for (size_t v = 0; v < windows; ++v) {
            const size_t from = v * window, half = from + window / 2, to = from + window;
            const double t0 = times[0][0];
            const double turn = std::remainder(fit(heard[k], times[k], t0, half, to, 0).phase -
                                               fit(heard[k], times[k], t0, from, half, 0).phase, 2 * M_PI) / (window / 2);
            const Fit f = fit(heard[k], times[k], t0, from, to, turn);
            const double rest = 10 * std::log10(f.rest);
            phase[k].push_back(f.phase);
            level += f.amplitude / windows;
            worst = std::max(worst, rest);
            bad += rest > -40;
        }
        const auto st = (k ? b : a).stats();
        printf("      phone %c: level %.3f (want %.2f), worst window %.1f dB, %d of %zu disturbed, need %.1f ms, lost %u, gaps %u\n",
               'A' + k, level, k ? 0.25 : 0.5, worst, bad, windows, st.needMs, st.lost, st.gaps);
        check(windows > 60 && std::fabs(level - (k ? 0.25 : 0.5)) < 0.01 && bad <= 3,
              k ? "phone B: clean sound, right channel" : "phone A: clean sound in spite of forged and repeated packets");
    }
    double apart = 0;
    for (size_t v = 0; v < windows; ++v) {
        apart = std::max(apart, std::fabs(std::remainder(phase[1][v] - phase[0][v], 2 * M_PI)) / (2 * M_PI * 441) * 1000);
    }
    printf("      common delay %.1f ms, phones at most %.2f ms apart\n", delay, apart);
    check(apart < 0.7, "both in sync");

    // ---- nothing readable on the air ----
    {
        const std::lock_guard<std::mutex> lock(wifiA.mutex);
        size_t ones = 0, bits = 0, names = 0, open = 0;
        for (const auto* log : {&wifiA.toPhone, &wifiA.toComputer}) {
            for (const auto& packet : *log) {
                uint32_t magic;
                std::memcpy(&magic, packet.data(), 4);
                open += magic != secure::kInit && magic != secure::kAccept && magic != secure::kData;
                names += std::string(packet.begin(), packet.end()).find("test") != std::string::npos;
                if (magic == secure::kData && log == &wifiA.toPhone) {
                    for (size_t i = secure::kHeader; i < packet.size(); ++i) ones += std::popcount((unsigned char)packet[i]), bits += 8;
                }
            }
        }
        const double share = bits ? (double)ones / bits : 0;
        printf("      %.1f million bits listened in on, %.3f %% ones\n", bits / 1e6, share * 100);
        check(open == 0 && names == 0 && bits > 10000000 && std::fabs(share - 0.5) < 0.001, "on the air it looks like noise");
    }

    // ---- pause and resume ----
    const auto before = a.stats();
    pause = true;
    check(waitFor(2, [&] { return !a.stats().playing; }) && a.stats().connected, "pause: silent, still connected");
    usleep(3000000);
    const auto paused = a.stats();
    recordResume = true;
    pause = false;
    check(waitFor(1, [&] { return a.stats().playing; }), "resume: plays again");
    usleep(1500000);
    recordResume = false;
    const auto after = a.stats();
    printf("      gaps %u -> %u -> %u, lost %u -> %u, delay %.1f -> %.1f ms\n", before.gaps, paused.gaps, after.gaps, before.lost, after.lost, before.delayMs, after.delayMs);
    check(paused.gaps - before.gaps < 50 && after.gaps - paused.gaps < 30, "a pause does not count as gaps");
    check(std::fabs(after.delayMs - before.delayMs) < 8, "and leaves the delay alone");

    // ---- computer gone and back ----
    const auto list = speakers->paired();
    stop = true;
    input.join(); pa.join(); pb.join();
    speakers->stop();
    check(waitFor(1, [&] { return !a.stats().connected; }), "computer says goodbye: noticed at once");
    speakers->start(48000, me, "test", list, 47821);
    check(waitFor(3, [&] { return a.stats().connected && b.stats().connected; }), "computer back: phones reconnect");
    b.stop();
    check(waitFor(1, [&] { return speakers->phones().size() == 1; }), "phone says goodbye: noticed at once");
    wifiA.loss = 1;
    check(waitFor(8, [&] { return speakers->phones().empty() && !a.stats().connected; }), "Wi-Fi gone: both sides notice");
    wifiA.loss = 0.01;
    check(waitFor(4, [&] { return speakers->phones().size() == 1 && a.stats().connected; }), "Wi-Fi back: connected again");
    speakers->forget(phoneA.open);
    check(waitFor(8, [&] { return a.stats().refused; }), "a forgotten phone stays outside");
    a.stop();
    speakers->stop();
}

}  // namespace

int main() {
    testVectors();
    testLink();
    testNetwork();
    puts(gFailures ? "FAILED" : "ok");
    return gFailures != 0;
}
