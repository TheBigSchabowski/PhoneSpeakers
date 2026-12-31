// Two devices with different clocks and jittery callbacks, simulated for ten minutes:
// no gaps, constant distance, clean sound.
#include "DriftSink.h"

#include <cstdio>

int main() {
    int failures = 0;
    struct Case { double rate, ppm; int block; } cases[] = {
        {44100, 0, 512}, {44100, 150, 512}, {48000, -150, 128}, {48000, 80, 512}, {44100, -300, 480}, {16000, 60, 320}};
    for (const Case& c : cases) {
        const double input = 44100, delay = 1800, seconds = 600;
        DriftSink sink;
        sink.prepare(input, c.rate);
        std::vector<float> in(128), out(c.block);
        const double w = 2 * M_PI * 1000 / input;
        const double real = c.rate * (1 + c.ppm * 1e-6);
        long written = 0;
        double worst = 0, noise = 0;
        long n = 0;
        unsigned seed = 1;
        for (long k = 0; k * c.block / real < seconds; ++k) {
            const double t = k * c.block / real;  // presentation time of this block
            while (written + 128 <= (t + 0.012) * input) {
                for (int i = 0; i < 128; ++i) in[i] = 0.5f * std::sin(std::fmod(w * (written + i), 2 * M_PI));
                sink.write(in.data(), 128, written);
                written += 128;
            }
            seed = seed * 1103515245u + 12345u;
            const double jitter = ((seed >> 16) % 1000 / 1000.0 - 0.5) * 100e-6 * input;
            const double wanted = t * input - delay;
            if (wanted < 100) continue;
            sink.read(out.data(), c.block, wanted + jitter);
            if (t > 10) {
                const double off = sink.position() - (wanted + c.block / real * input);
                worst = std::max(worst, std::fabs(off));
                // Compare with the ideal sine at the position actually played.
                const double x = sink.position() - input / c.rate;
                noise += std::pow(out[c.block - 1] - 0.5 * std::sin(std::fmod(w * x, 2 * M_PI)), 2);
                ++n;
            }
        }
        const double db = 10 * std::log10(noise / n / 0.125);
        const bool ok = sink.underruns() == 0 && worst < 25 && db < -60;
        std::printf("%s rate %.0f %+.0f ppm: distance off by at most %.1f frames, error %.0f dB, %d gaps\n",
                    ok ? "ok  " : "FAIL", c.rate, c.ppm, worst, db, sink.underruns());
        failures += !ok;
    }
    return failures;
}
