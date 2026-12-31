// Plays a quiet test tone to the phones without any input and prints what they
// report. test_tone [seconds] [level]
#include <mach/mach_time.h>
#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "NetSpeakers.h"

int main(int argc, char** argv) {
    const double seconds = argc > 1 ? atof(argv[1]) : 20, level = argc > 2 ? atof(argv[2]) : 0.02;
    mach_timebase_info_data_t info;
    mach_timebase_info(&info);
    const auto now = [&] { return mach_absolute_time() * 1e-9 * info.numer / info.denom; };
    NetSpeakers speakers;
    if (!speakers.start(44100)) {
        puts("port busy, is another sender running?");
        return 1;
    }
    const double start = now();
    float l[64], r[64];
    double report = 2;
    for (int64_t f = 0; f < seconds * 44100; f += 64) {
        for (int i = 0; i < 64; ++i) {
            const double t = (f + i) / 44100.0;
            l[i] = static_cast<float>(level * std::sin(2 * M_PI * 440 * t));
            r[i] = static_cast<float>(level * std::sin(2 * M_PI * 660 * t));
        }
        while (now() < start + (f + 64) / 44100.0) usleep(200);
        speakers.write(l, r, 64, f, start + f / 44100.0);
        if (f / 44100.0 > report) {
            report += 2;
            printf("%4.0f s, delay %.1f ms%s", f / 44100.0, speakers.delaySeconds() * 1000, speakers.blocked() ? ", BLOCKED" : "");
            for (const auto& p : speakers.phones())
                printf(" | %s side %d: needs %.1f, output %.1f, lost %u, gaps %u", p.name.c_str(), p.side, p.needMs, p.outputMs, p.lost, p.gaps);
            puts("");
            fflush(stdout);
        }
    }
}
