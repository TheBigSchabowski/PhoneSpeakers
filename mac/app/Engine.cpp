#include "Engine.h"

#include <CoreAudio/CoreAudio.h>
#include <CoreAudio/HostTime.h>
#include <time.h>
#include <unistd.h>

#include "CoreAudioTools.h"
#include "Receiver.h"

namespace {

constexpr int kMaxBlock = 4096;
constexpr int64_t kSecond = 1000000000;
constexpr int64_t kKeepOpen = 30 * kSecond;  // after the last sound; an open output keeps the Mac awake

/** Plays what the Receiver hands out on whatever output is chosen in macOS. */
class Engine {
public:
    ~Engine() { stop(); }

    void start(uint32_t id, std::string name, Pairing pairing) {
        stop();
        mId = id;
        mName = std::move(name);
        mPairing = std::move(pairing);
        mStop.store(false);
        mThread = std::thread([this] { run(); });
    }

    void stop() {
        if (mThread.joinable()) {
            mStop.store(true);
            mThread.join();
        }
    }

    Receiver& receiver() { return mReceiver; }

private:
    // Opening a Bluetooth speaker can take seconds, so none of this is for the main thread.
    void run() {
        double rate = 0;
        AudioObjectID chosen = 0;
        int64_t looked = 0, sounded = localNs() - kKeepOpen, moved = 0;
        uint32_t calls = 0;
        while (!mStop.load()) {
            const int64_t now = localNs();
            if (now - looked > kSecond / 2) {
                // Headphones plugged in, another output chosen, or its sample rate changed.
                looked = now;
                chosen = get<AudioObjectID>(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultOutputDevice);
                const double wanted = chosen ? get<Float64>(chosen, kAudioDevicePropertyNominalSampleRate) : 0;
                if (wanted > 0 && wanted != rate) {
                    close();
                    rate = mReceiver.start(mId, mName, mPairing, wanted) ? wanted : 0;
                }
            }
            if (calls != mCalls.load()) {
                calls = mCalls.load();
                moved = now;
            }
            if (mReceiver.stats().playing) {
                sounded = now;
            }
            const bool needed = chosen != 0 && rate > 0 && now - sounded < kKeepOpen;
            if (mDevice != 0 && (!needed || mDevice != chosen || now - moved > 4 * kSecond)) {
                close();
            }
            if (mDevice == 0 && needed && now - mTried > kSecond / 2) {
                mTried = now;
                open(chosen, rate);
                moved = localNs();
            }
            usleep(20000);
        }
        close();
        mReceiver.stop();
    }

    void open(AudioObjectID device, double rate) {
        setBuffer(device, 256);
        UInt32 latency = get<UInt32>(device, kAudioDevicePropertyLatency, kAudioObjectPropertyScopeOutput);
        const auto streams = list(device, kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput);
        if (!streams.empty()) {
            latency += get<UInt32>(streams[0], kAudioStreamPropertyLatency);
        }
        mLatencyNs = static_cast<int64_t>(latency / rate * 1e9);
        // An interface with many outputs says which two of them are the speakers. From 1.
        struct Pair { UInt32 left, right; };
        const auto pair = get<Pair>(device, kAudioDevicePropertyPreferredChannelsForStereo, kAudioObjectPropertyScopeOutput);
        mLeft = pair.left > 0 ? pair.left - 1 : 0;
        mRight = pair.right > 0 ? pair.right - 1 : 1;
        const auto callback = [](AudioObjectID, const AudioTimeStamp*, const AudioBufferList*, const AudioTimeStamp*,
                                 AudioBufferList* buffers, const AudioTimeStamp* heard, void* self) -> OSStatus {
            static_cast<Engine*>(self)->play(buffers, heard->mHostTime);
            return noErr;
        };
        if (AudioDeviceCreateIOProcID(device, callback, this, &mProc) != noErr) {
            return;
        }
        mDevice = device;
        if (AudioDeviceStart(device, mProc) != noErr) {
            close();
        }
    }

    void close() {
        if (mDevice != 0) {
            AudioDeviceStop(mDevice, mProc);
            AudioDeviceDestroyIOProcID(mDevice, mProc);
            mDevice = 0;
        }
    }

    // Audio thread. The buffers arrive filled with silence.
    void play(AudioBufferList* buffers, UInt64 heard) {
        mCalls.fetch_add(1, std::memory_order_relaxed);
        UInt32 channels = 0;
        int frames = kMaxBlock;
        for (UInt32 b = 0; b < buffers->mNumberBuffers; ++b) {
            const AudioBuffer& buffer = buffers->mBuffers[b];
            if (buffer.mNumberChannels > 0) {
                channels += buffer.mNumberChannels;
                frames = std::min(frames, static_cast<int>(buffer.mDataByteSize / sizeof(float) / buffer.mNumberChannels));
            }
        }
        if (channels == 0) {
            return;
        }
        // CoreAudio and the Receiver read different clocks.
        const int64_t now = localNs();
        const int64_t ahead = static_cast<int64_t>(AudioConvertHostTimeToNanos(heard)) -
                              static_cast<int64_t>(clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
        mReceiver.render(mMix, frames, now + ahead + mLatencyNs, now);
        UInt32 first = 0;
        for (UInt32 b = 0; b < buffers->mNumberBuffers; ++b) {
            const AudioBuffer& buffer = buffers->mBuffers[b];
            auto* out = static_cast<float*>(buffer.mData);
            for (UInt32 c = 0; out && c < buffer.mNumberChannels; ++c) {
                const UInt32 channel = first + c;
                for (int i = 0; i < frames; ++i) {
                    const float l = mMix[2 * i], r = mMix[2 * i + 1];
                    const float sample = channels == 1       ? 0.5f * (l + r)
                                         : channel == mLeft  ? l
                                         : channel == mRight ? r
                                                             : 0.0f;
                    out[static_cast<UInt32>(i) * buffer.mNumberChannels + c] = std::clamp(sample, -1.0f, 1.0f);
                }
            }
            first += buffer.mNumberChannels;
        }
    }

    Receiver mReceiver;
    uint32_t mId = 0;
    std::string mName;
    Pairing mPairing;
    std::thread mThread;
    std::atomic<bool> mStop{false};

    AudioObjectID mDevice = 0;  // 0: closed
    AudioDeviceIOProcID mProc = nullptr;
    int64_t mTried = 0;
    // Set before the audio thread starts.
    int64_t mLatencyNs = 0;
    UInt32 mLeft = 0, mRight = 1;
    std::atomic<uint32_t> mCalls{0};
    float mMix[kMaxBlock * 2];
};

Engine gEngine;

}  // namespace

void engineNewSecret(uint8_t secret[32]) {
    const secure::KeyPair pair = secure::KeyPair::random();
    std::copy(pair.secret.begin(), pair.secret.end(), secret);
}

void engineStart(uint32_t id, const char* name, const char* hosts, uint16_t port, const uint8_t computer[32],
                 const uint8_t secret[32], const uint8_t* token) {
    Pairing pairing;
    pairing.port = port;
    std::copy_n(computer, 32, pairing.computer.begin());
    std::copy_n(secret, 32, pairing.secret.begin());
    pairing.pairing = token != nullptr;
    if (token) {
        std::copy_n(token, 16, pairing.token.begin());
    }
    const std::string all = hosts;
    for (size_t at = 0; at < all.size() && pairing.hosts.size() < 4;) {
        const size_t end = std::min(all.find(',', at), all.size());
        if (end > at) {
            pairing.hosts.push_back(all.substr(at, end - at));
        }
        at = end + 1;
    }
    gEngine.start(id, name, std::move(pairing));
}

void engineStop(void) { gEngine.stop(); }
void engineSetSide(int side) { gEngine.receiver().setSide(side); }
void engineSetMode(int mode) { gEngine.receiver().setMode(mode); }

EngineState engineState(void) {
    const auto s = gEngine.receiver().stats();
    return {s.connected, s.playing, s.refused, s.blocked, static_cast<float>(s.delayMs), s.lost, s.gaps, s.speakers};
}
