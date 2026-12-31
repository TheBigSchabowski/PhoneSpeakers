// Routes one audio input to any mix of outputs at the lowest delay each can do:
//   phones on the Wi-Fi (UDP), Bluetooth speakers, wired or built-in speakers.
//
//   router --list
//   router --in "YOUR_AUDIO_INPUT" --phones --out "YOUR_SPEAKER" [--fast] [--gain 0.5]
//
// --fast: a Bluetooth speaker with a microphone also has a connection for calls, which
// is much faster but mono and 16 kHz. macOS uses it as long as that microphone is open.
#include <CoreAudio/CoreAudio.h>
#include <mach/mach_time.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <list>
#include <string>
#include <vector>

#include "DriftSink.h"
#include "NetSpeakers.h"

namespace {

constexpr int kMaxBlock = 4096;
std::atomic<bool> gStop{false};

double seconds(uint64_t host) {
    static const double scale = [] {
        mach_timebase_info_data_t info;
        mach_timebase_info(&info);
        return 1e-9 * info.numer / info.denom;
    }();
    return static_cast<double>(host) * scale;
}

template <typename T>
T get(AudioObjectID object, AudioObjectPropertySelector selector,
      AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal) {
    T value{};
    UInt32 size = sizeof value;
    const AudioObjectPropertyAddress a{selector, scope, 0};
    AudioObjectGetPropertyData(object, &a, 0, nullptr, &size, &value);
    return value;
}

std::vector<AudioObjectID> list(AudioObjectID object, AudioObjectPropertySelector selector,
                                AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal) {
    const AudioObjectPropertyAddress a{selector, scope, 0};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(object, &a, 0, nullptr, &size) != noErr) {
        return {};
    }
    std::vector<AudioObjectID> ids(size / sizeof(AudioObjectID));
    AudioObjectGetPropertyData(object, &a, 0, nullptr, &size, ids.data());
    return ids;
}

std::string name(AudioObjectID device) {
    char text[256] = "";
    if (auto string = get<CFStringRef>(device, kAudioObjectPropertyName)) {
        CFStringGetCString(string, text, sizeof text, kCFStringEncodingUTF8);
        CFRelease(string);
    }
    return text;
}

AudioObjectID find(const std::string& wanted, AudioObjectPropertyScope scope) {
    for (AudioObjectID id : list(kAudioObjectSystemObject, kAudioHardwarePropertyDevices)) {
        if (name(id) == wanted && !list(id, kAudioDevicePropertyStreams, scope).empty()) {
            return id;
        }
    }
    return 0;
}

bool isBluetooth(AudioObjectID device) {
    return get<UInt32>(device, kAudioDevicePropertyTransportType) == kAudioDeviceTransportTypeBluetooth;
}

void setBuffer(AudioObjectID device, UInt32 frames) {
    const auto range = get<AudioValueRange>(device, kAudioDevicePropertyBufferFrameSizeRange);
    if (range.mMaximum > 0) {
        frames = static_cast<UInt32>(std::clamp<double>(frames, range.mMinimum, range.mMaximum));
    }
    const AudioObjectPropertyAddress a{kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal, 0};
    AudioObjectSetPropertyData(device, &a, 0, nullptr, sizeof frames, &frames);
}

struct Output {
    std::string label;
    double inputRate = 0, rate = 0, cushion = 0;
    DriftSink left, right;
    std::vector<float> l = std::vector<float>(kMaxBlock), r = std::vector<float>(kMaxBlock);
    std::atomic<bool> active{false};
    std::atomic<double> delay{0};  // input frames between capture and output time
    int calls = 0;
};

struct Router {
    double rate = 0;
    float gain = 1;
    int64_t frame = 0;
    std::vector<float> l = std::vector<float>(kMaxBlock), r = std::vector<float>(kMaxBlock);
    std::list<Output> outputs;
    NetSpeakers phones;
    bool usePhones = false;
    std::atomic<double> lag{0};  // from capture to the input callback
    std::atomic<uint32_t> clockSeq{0};
    std::atomic<int64_t> clockFrame{0};
    std::atomic<double> clockSeconds{0};
} gRouter;

// The input is the master clock.
OSStatus onInput(AudioObjectID, const AudioTimeStamp* now, const AudioBufferList* in, const AudioTimeStamp* captured,
                 AudioBufferList*, const AudioTimeStamp*, void*) {
    Router& g = gRouter;
    if (in == nullptr || in->mNumberBuffers == 0 || in->mBuffers[0].mData == nullptr) {
        return noErr;
    }
    const int channels = std::max(1, static_cast<int>(in->mBuffers[0].mNumberChannels));
    const int frames = std::min(kMaxBlock, static_cast<int>(in->mBuffers[0].mDataByteSize / sizeof(float)) / channels);
    const auto* data = static_cast<const float*>(in->mBuffers[0].mData);
    for (int i = 0; i < frames; ++i) {
        // ---- Put your own effects here ----
        g.l[i] = g.gain * data[i * channels];
        g.r[i] = g.gain * data[i * channels + (channels > 1 ? 1 : 0)];
    }
    const double at = seconds(captured->mHostTime);
    for (Output& out : g.outputs) {
        if (out.active.load(std::memory_order_acquire)) {
            out.left.write(g.l.data(), frames, g.frame);
            out.right.write(g.r.data(), frames, g.frame);
        }
    }
    if (g.usePhones) {
        g.phones.write(g.l.data(), g.r.data(), frames, g.frame, at);
    }
    const uint32_t seq = g.clockSeq.load(std::memory_order_relaxed);
    g.clockSeq.store(seq + 1);
    g.clockFrame.store(g.frame);
    g.clockSeconds.store(at);
    g.clockSeq.store(seq + 2);
    g.lag.store(seconds(now->mHostTime) - at, std::memory_order_relaxed);
    g.frame += frames;
    return noErr;
}

// Every output reads at its own clock and at a constant distance behind the input.
OSStatus onOutput(AudioObjectID, const AudioTimeStamp* now, const AudioBufferList*, const AudioTimeStamp*,
                  AudioBufferList* buffers, const AudioTimeStamp* heard, void* context) {
    Router& g = gRouter;
    Output& out = *static_cast<Output*>(context);
    AudioBuffer& buffer = buffers->mBuffers[0];
    const int channels = std::max(1, static_cast<int>(buffer.mNumberChannels));
    const int frames = std::min(kMaxBlock, static_cast<int>(buffer.mDataByteSize / sizeof(float)) / channels);
    auto* data = static_cast<float*>(buffer.mData);
    uint32_t seq;
    int64_t frame;
    double clock;
    do {
        seq = g.clockSeq.load();
        frame = g.clockFrame.load();
        clock = g.clockSeconds.load();
    } while ((seq & 1u) != 0 || g.clockSeq.load() != seq);
    if (seq == 0) {
        return noErr;
    }
    const double at = seconds(heard->mHostTime);
    double delay = out.delay.load(std::memory_order_relaxed);
    if (delay <= 0) {
        delay = (g.lag.load() + at - seconds(now->mHostTime)) * out.inputRate + frames * out.inputRate / out.rate + 64 +
                DriftSink::kTaps / 2 + out.cushion;
    }
    const double wanted = static_cast<double>(frame) + (at - clock) * out.inputRate - delay;
    const bool complete = out.left.read(out.l.data(), frames, wanted);
    out.right.read(out.r.data(), frames, wanted);  // same position, same result
    if (!complete && ++out.calls > 20 && delay < out.inputRate * 0.4) {
        delay += 64;  // too close to the input, give way a little
    }
    out.delay.store(delay, std::memory_order_relaxed);
    for (int i = 0; i < frames; ++i) {
        if (channels == 1) {
            data[i] = 0.5f * (out.l[i] + out.r[i]);
            continue;
        }
        data[i * channels] = std::clamp(out.l[i], -1.0f, 1.0f);
        data[i * channels + 1] = std::clamp(out.r[i], -1.0f, 1.0f);
    }
    return noErr;
}

OSStatus ignore(AudioObjectID, const AudioTimeStamp*, const AudioBufferList*, const AudioTimeStamp*, AudioBufferList*,
                const AudioTimeStamp*, void*) {
    return noErr;
}

struct Running {
    AudioObjectID device;
    AudioDeviceIOProcID proc;
};
std::vector<Running> gRunning;

bool start(AudioObjectID device, AudioDeviceIOProc callback, void* context) {
    AudioDeviceIOProcID proc = nullptr;
    if (AudioDeviceCreateIOProcID(device, callback, context, &proc) != noErr) {
        return false;
    }
    gRunning.push_back({device, proc});
    return AudioDeviceStart(device, proc) == noErr;
}

}  // namespace

int main(int argc, char** argv) {
    std::string input;
    std::vector<std::string> outs;
    bool fast = false;
    double limit = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string option = argv[i];
        const auto value = [&] { return std::string(i + 1 < argc ? argv[++i] : ""); };
        if (option == "--list") {
            for (AudioObjectID id : list(kAudioObjectSystemObject, kAudioHardwarePropertyDevices)) {
                printf("%s%s  %s%s\n", list(id, kAudioDevicePropertyStreams, kAudioObjectPropertyScopeInput).empty() ? "   " : "in ",
                       list(id, kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput).empty() ? "   " : "out",
                       name(id).c_str(), isBluetooth(id) ? "  (Bluetooth)" : "");
            }
            return 0;
        }
        if (option == "--in") input = value();
        else if (option == "--out") outs.push_back(value());
        else if (option == "--phones") gRouter.usePhones = true;
        else if (option == "--fast") fast = true;
        else if (option == "--gain") gRouter.gain = static_cast<float>(atof(value().c_str()));
        else if (option == "--seconds") limit = atof(value().c_str());
        else { fprintf(stderr, "unknown option %s\n", option.c_str()); return 2; }
    }
    const AudioObjectID in = input.empty() ? 0 : find(input, kAudioObjectPropertyScopeInput);
    if (in == 0 || (outs.empty() && !gRouter.usePhones)) {
        fprintf(stderr, "usage: router --in \"YOUR_AUDIO_INPUT\" [--phones] [--out \"YOUR_SPEAKER\"]... [--fast]\n"
                        "       router --list\n");
        return 2;
    }
    signal(SIGINT, [](int) { gStop.store(true); });
    gRouter.rate = get<Float64>(in, kAudioDevicePropertyNominalSampleRate);
    setBuffer(in, 64);
    if (gRouter.usePhones && !gRouter.phones.start(static_cast<int>(gRouter.rate))) {
        fprintf(stderr, "UDP port %d is busy\n", net::kPort);
        return 1;
    }
    for (const std::string& wanted : outs) {
        const AudioObjectID device = find(wanted, kAudioObjectPropertyScopeOutput);
        if (device == 0) {
            fprintf(stderr, "no output called %s\n", wanted.c_str());
            continue;
        }
        if (fast && isBluetooth(device)) {
            const AudioObjectID microphone = find(wanted, kAudioObjectPropertyScopeInput);
            if (microphone != 0 && start(microphone, ignore, nullptr)) {
                sleep(2);  // the switch changes the output's sample rate
            }
        }
        Output& out = gRouter.outputs.emplace_back();
        out.label = wanted;
        out.inputRate = gRouter.rate;
        out.rate = get<Float64>(device, kAudioDevicePropertyNominalSampleRate);
        out.cushion = isBluetooth(device) ? 64 : 16;
        out.left.prepare(out.inputRate, out.rate);
        out.right.prepare(out.inputRate, out.rate);
        setBuffer(device, isBluetooth(device) ? 128 : 32);
        out.active.store(start(device, onOutput, &out));
    }
    if (!start(in, onInput, nullptr)) {
        fprintf(stderr, "cannot open %s\n", input.c_str());
        gStop.store(true);
    }
    for (int tick = 1; !gStop.load() && (limit <= 0 || tick <= limit); ++tick) {
        sleep(1);
        if (tick % 5 != 0) {
            continue;
        }
        for (Output& out : gRouter.outputs) {
            // Bluetooth adds the time of the radio link, which macOS does not report.
            printf("%s: %.1f ms + device, %d gaps\n", out.label.c_str(), out.delay.load() / out.inputRate * 1000, out.left.underruns());
        }
        for (const auto& phone : gRouter.phones.phones()) {
            printf("%s: %.1f ms, %u gaps, %u lost\n", phone.name.c_str(), gRouter.phones.delaySeconds() * 1000, phone.gaps, phone.lost);
        }
        if (gRouter.phones.blocked()) {
            puts("macOS blocks the local network for this terminal (System Settings > Privacy > Local Network)");
        }
        fflush(stdout);
    }
    for (const Running& r : gRunning) {
        AudioDeviceStop(r.device, r.proc);
        AudioDeviceDestroyIOProcID(r.device, r.proc);
    }
    usleep(50000);
    gRouter.phones.stop();
}
