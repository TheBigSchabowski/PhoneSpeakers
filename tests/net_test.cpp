// NetSpeakers against two Receivers through a proxy that delays and drops
// like a busy Wi-Fi: sound clean, channels right, both phones in sync.
#include <cstdio>
#include <mach/mach_time.h>
#include <random>
#include <deque>

#include "../mac/NetSpeakers.h"
#include "Receiver.h"

static double macNow() {
    mach_timebase_info_data_t i;
    mach_timebase_info(&i);
    return mach_absolute_time() * 1e-9 * i.numer / i.denom;
}

// One direction-agnostic UDP relay per phone.
struct Proxy {
    int in, out;
    std::thread thread;
    std::atomic<bool> stop{false};
    Proxy(uint16_t port, uint16_t server, double loss, double jitterMs, unsigned seed) {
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
            sockaddr_in phone{};
            char buffer[2048];
            while (!stop) {
                const double now = macNow();
                for (int k = 0; k < 2; ++k) {
                    for (;;) {
                        sockaddr_in from{};
                        socklen_t n = sizeof from;
                        const ssize_t got = recvfrom(k ? out : in, buffer, sizeof buffer, 0, (sockaddr*)&from, &n);
                        if (got <= 0) break;
                        if (!k) phone = from;
                        if (u(random) < loss) continue;
                        // mostly quick, sometimes up to jitterMs
                        const double r = u(random);
                        last[k] = std::max(last[k], now + 0.001 + 0.001 * jitterMs * r * r * r);  // late, but in order
                        queue.push_back({last[k], k == 1, {buffer, buffer + got}});
                    }
                }
                for (size_t i = 0; i < queue.size();) {
                    if (queue[i].due <= now) {
                        if (queue[i].toPhone) sendto(in, queue[i].data.data(), queue[i].data.size(), 0, (sockaddr*)&phone, sizeof phone);
                        else send(out, queue[i].data.data(), queue[i].data.size(), 0);
                        queue.erase(queue.begin() + i);
                    } else ++i;
                }
                usleep(200);
            }
        });
    }
    ~Proxy() { stop = true; thread.join(); close(in); close(out); }
};

struct Fit { double amplitude, phase, rest; };
// Exact least squares for a 441 Hz sine whose phase turns slowly within the window.
static Fit fit(const std::vector<float>& y, const std::vector<double>& t, double t0, size_t from, size_t to, double turn) {
    double ss = 0, sc = 0, cc = 0, ys = 0, yc = 0, yy = 0;
    const double middle = (from + to) * 0.5;
    for (size_t i = from; i < to; ++i) {
        const double x = 2 * M_PI * 441 * (t[i] - t0) + turn * (i - middle), s = std::sin(x), c = std::cos(x);
        ss += s * s; sc += s * c; cc += c * c; ys += y[i] * s; yc += y[i] * c; yy += y[i] * y[i];
    }
    const double d = ss * cc - sc * sc, a = (ys * cc - yc * sc) / d, b = (yc * ss - ys * sc) / d;
    return {std::hypot(a, b), std::atan2(b, a), std::max(1e-12, yy - a * ys - b * yc) / std::max(1e-12, yy)};
}

int main() {
    NetSpeakers speakers;
    if (!speakers.start(44100, 47811)) { puts("bind failed"); return 1; }
    Proxy wifiA(47812, 47811, 0.01, 6, 1), wifiB(47813, 47811, 0.01, 12, 2);
    Receiver a, b;
    a.setSide(Receiver::kLeft);
    b.setSide(Receiver::kRight);
    a.setMode(Receiver::kSafe);
    b.setMode(Receiver::kSafe);
    a.start(1, "A", "127.0.0.1", 48000, 47812);
    b.start(2, "B", "127.0.0.1", 48000, 47813);
    const double w = 2 * M_PI * 441 / 44100, seconds = 14;  // period 100 frames
    std::atomic<bool> stop{false};
    std::thread input([&] {
        const double start = macNow();
        float l[64], r[64];
        for (int64_t f = 5000000; !stop; f += 64) {
            for (int i = 0; i < 64; ++i) {
                l[i] = 0.5f * (float)std::sin(w * ((f + i) % 100));
                r[i] = 0.25f * (float)std::sin(w * ((f + i) % 100));
            }
            const double due = start + (f - 5000000 + 64) / 44100.0;
            while (macNow() < due) usleep(100);
            speakers.write(l, r, 64, f, due - 64 / 44100.0);
        }
    });
    // Speaker callbacks: 96 frames, heard 8 ms later. B's clock runs 60 ppm fast.
    std::vector<float> heard[2];
    std::vector<double> times[2];
    auto play = [&](Receiver& phone, int k, double ppm) {
        const double rate = 48000 * (1 + ppm * 1e-6);
        const int64_t start = localNs();
        std::vector<float> out(192);
        for (long n = 0; n * 96 / rate < seconds; ++n) {
            const int64_t due = start + (int64_t)(n * 96 / rate * 1e9);
            while (localNs() < due) usleep(100);
            phone.render(out.data(), 96, due + 8000000, due);
            if (n * 96 / rate > seconds - 4) {
                for (int i = 0; i < 96; ++i) {
                    heard[k].push_back(out[2 * i + (k == 0 ? 1 : 0)]);  // both sides must carry the chosen channel
                    times[k].push_back((due + 8000000) * 1e-9 + i / rate);
                }
            }
        }
    };
    std::thread pa([&] { play(a, 0, 0); }), pb([&] { play(b, 1, 60); });
    pa.join();
    const auto list = speakers.phones();
    const double delay = speakers.delaySeconds() * 1000;
    pb.join();
    int failures = 0;
    // The delay glides on purpose, so the sine is fitted anew every 50 ms.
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
            const double amplitude = f.amplitude, rest = 10 * std::log10(f.rest);
            phase[k].push_back(f.phase);
            level += amplitude / windows;
            worst = std::max(worst, rest);
            bad += rest > -40;
        }
        const auto st = (k ? b : a).stats();
        printf("phone %c: level %.3f (want %.2f), worst window %.1f dB, %d of %zu disturbed, need %.1f ms, lost %u, gaps %u\n", 'A' + k,
               level, k ? 0.25 : 0.5, worst, bad, windows, st.needMs, st.lost, st.gaps);
        if (std::fabs(level - (k ? 0.25 : 0.5)) > 0.01 || bad > 3) ++failures;
    }
    double apart = 0;
    for (size_t v = 0; v < windows; ++v) {
        apart = std::max(apart, std::fabs(std::remainder(phase[1][v] - phase[0][v], 2 * M_PI)) / (2 * M_PI * 441) * 1000);
    }
    printf("common delay %.1f ms, phones at most %.2f ms apart, seen by the Mac: %zu\n", delay, apart, list.size());
    if (apart > 0.7 || list.size() != 2) ++failures;
    stop = true;
    input.join();
    a.stop(); b.stop(); speakers.stop();
    puts(failures ? "FAILED" : "ok");
    return failures;
}
