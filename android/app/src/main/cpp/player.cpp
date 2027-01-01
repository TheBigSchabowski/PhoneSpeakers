#include <android/log.h>
#include <jni.h>
#include <oboe/Oboe.h>

#include <memory>
#include <optional>

#include "Receiver.h"

#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "PhoneSpeakers", __VA_ARGS__)

namespace {

/** Plays what the Receiver hands out, on the fastest output the phone has. */
class Player : public oboe::AudioStreamDataCallback, public oboe::AudioStreamErrorCallback {
public:
    bool start(uint32_t id, std::string name, std::string host) {
        stop();
        mId = id;
        mName = std::move(name);
        mHost = std::move(host);
        mPairing.reset();
        return open();
    }

    bool start(uint32_t id, std::string name, Pairing pairing) {
        stop();
        mId = id;
        mName = std::move(name);
        mPairing = std::move(pairing);
        return open();
    }

    void stop() {
        const std::lock_guard<std::mutex> lock(mMutex);
        closeStream();
    }

    Receiver& receiver() { return mReceiver; }

    std::string describe() {
        const std::lock_guard<std::mutex> lock(mMutex);
        if (!mStream) {
            return "kein Ton-Ausgang";
        }
        char text[160];
        std::snprintf(text, sizeof text, "%d Hz, %s%s, Puffer %d von %d, Aussetzer %d", mStream->getSampleRate(),
                      mStream->getAudioApi() == oboe::AudioApi::AAudio ? "AAudio" : "OpenSL",
                      mStream->getSharingMode() == oboe::SharingMode::Exclusive ? " exklusiv" : "",
                      mStream->getBufferSizeInFrames(), mStream->getFramesPerBurst(), mXRuns.load());
        return text;
    }

    oboe::DataCallbackResult onAudioReady(oboe::AudioStream* stream, void* data, int32_t frames) override {
        const int64_t now = localNs();
        const double rate = stream->getSampleRate();
        if (mCalls % 8 == 0) {
            int64_t frame = 0, at = 0;
            if (stream->getTimestamp(CLOCK_MONOTONIC, &frame, &at) == oboe::Result::OK && frame > 0) {
                const double zero = static_cast<double>(at) - static_cast<double>(frame) * 1e9 / rate;
                mZero = mTimed && std::fabs(zero - mZero) < 5e6 ? mZero + (zero - mZero) * 0.05 : zero;
                mTimed = true;
            }
            const auto xruns = stream->getXRunCount();
            if (xruns && xruns.value() > mXRuns.load(std::memory_order_relaxed)) {
                mXRuns.store(xruns.value(), std::memory_order_relaxed);
                stream->setBufferSizeInFrames(stream->getBufferSizeInFrames() + stream->getFramesPerBurst());
            }
        }
        ++mCalls;
        auto* out = static_cast<float*>(data);
        const auto written = static_cast<double>(stream->getFramesWritten());
        if (mTimed) {
            mReceiver.render(out, frames, static_cast<int64_t>(mZero + written * 1e9 / rate), now);
        } else if (written > rate) {
            // Old phones cannot tell: assume the full buffer plus 20 ms of hardware.
            const double wait = stream->getBufferSizeInFrames() * 1e9 / rate + 20e6;
            if (mZero == 0) {
                mZero = static_cast<double>(now) + wait - written * 1e9 / rate;
            }
            const double zero = static_cast<double>(now) + wait - written * 1e9 / rate;
            mZero += (zero - mZero) * 0.002;
            mReceiver.render(out, frames, static_cast<int64_t>(mZero + written * 1e9 / rate), now);
        } else {
            std::fill_n(out, frames * 2, 0.0f);
        }
        return oboe::DataCallbackResult::Continue;
    }

    // Headphones plugged in or out: same thing again on the new output.
    void onErrorAfterClose(oboe::AudioStream* stream, oboe::Result error) override {
        LOG("stream closed: %s", oboe::convertToText(error));
        {
            const std::lock_guard<std::mutex> lock(mMutex);
            if (mStream.get() != stream) {
                return;
            }
            mStream.reset();
            mReceiver.stop();
        }
        open();
    }

private:
    bool open() {
        const std::lock_guard<std::mutex> lock(mMutex);
        closeStream();
        mCalls = 0;
        mZero = 0;
        mTimed = false;
        mXRuns.store(0);
        oboe::AudioStreamBuilder builder;
        const auto result = builder.setDirection(oboe::Direction::Output)
                                    ->setPerformanceMode(oboe::PerformanceMode::LowLatency)
                                    ->setSharingMode(oboe::SharingMode::Exclusive)
                                    ->setFormat(oboe::AudioFormat::Float)
                                    ->setFormatConversionAllowed(true)
                                    ->setChannelCount(2)
                                    ->setChannelConversionAllowed(true)
                                    ->setUsage(oboe::Usage::Game)
                                    ->setContentType(oboe::ContentType::Music)
                                    ->setDataCallback(this)
                                    ->setErrorCallback(this)
                                    ->openStream(mStream);
        if (result != oboe::Result::OK) {
            LOG("no output: %s", oboe::convertToText(result));
            mStream.reset();
            return false;
        }
        mStream->setBufferSizeInFrames(mStream->getFramesPerBurst() * 2);
        const double rate = mStream->getSampleRate();
        if (!(mPairing ? mReceiver.start(mId, mName, *mPairing, rate) : mReceiver.start(mId, mName, mHost, rate))) {
            closeStream();
            return false;
        }
        return mStream->requestStart() == oboe::Result::OK;
    }

    void closeStream() {
        if (mStream) {
            mStream->stop();
            mStream->close();
            mStream.reset();
        }
        mReceiver.stop();
    }

    std::mutex mMutex;
    std::shared_ptr<oboe::AudioStream> mStream;
    Receiver mReceiver;
    uint32_t mId = 0;
    std::string mName, mHost;
    std::optional<Pairing> mPairing;
    // Audio thread: local time of the stream's frame 0 at the speaker.
    int64_t mCalls = 0;
    double mZero = 0;
    bool mTimed = false;
    std::atomic<int> mXRuns{0};
};

Player gPlayer;

std::string text(JNIEnv* env, jstring s) {
    const char* chars = env->GetStringUTFChars(s, nullptr);
    std::string result = chars ? chars : "";
    env->ReleaseStringUTFChars(s, chars);
    return result;
}

template <size_t N>
bool bytes(JNIEnv* env, jbyteArray from, std::array<uint8_t, N>& to) {
    if (!from || env->GetArrayLength(from) != static_cast<jsize>(N)) {
        return false;
    }
    env->GetByteArrayRegion(from, 0, N, reinterpret_cast<jbyte*>(to.data()));
    return true;
}

}  // namespace

extern "C" {

JNIEXPORT jboolean JNICALL Java_com_example_phonespeakers_Player_start(JNIEnv* env, jobject, jint id, jstring name,
                                                                 jstring host) {
    return gPlayer.start(static_cast<uint32_t>(id), text(env, name), text(env, host));
}
// hosts: separated by commas. token: null once the phone is paired.
JNIEXPORT jboolean JNICALL Java_com_example_phonespeakers_Player_startPaired(JNIEnv* env, jobject, jint id, jstring name,
                                                                       jstring hosts, jint port, jbyteArray computer,
                                                                       jbyteArray secret, jbyteArray token) {
    Pairing pairing;
    pairing.port = static_cast<uint16_t>(port);
    if (!bytes(env, computer, pairing.computer) || !bytes(env, secret, pairing.secret)) {
        return false;
    }
    pairing.pairing = bytes(env, token, pairing.token);
    const std::string list = text(env, hosts);
    for (size_t at = 0; at < list.size();) {
        const size_t end = std::min(list.find(',', at), list.size());
        if (end > at && pairing.hosts.size() < 4) {
            pairing.hosts.push_back(list.substr(at, end - at));
        }
        at = end + 1;
    }
    return gPlayer.start(static_cast<uint32_t>(id), text(env, name), std::move(pairing));
}
JNIEXPORT jbyteArray JNICALL Java_com_example_phonespeakers_Player_newSecret(JNIEnv* env, jobject) {
    const secure::KeyPair pair = secure::KeyPair::random();
    jbyteArray result = env->NewByteArray(32);
    env->SetByteArrayRegion(result, 0, 32, reinterpret_cast<const jbyte*>(pair.secret.data()));
    return result;
}
JNIEXPORT void JNICALL Java_com_example_phonespeakers_Player_stop(JNIEnv*, jobject) { gPlayer.stop(); }
JNIEXPORT void JNICALL Java_com_example_phonespeakers_Player_setSide(JNIEnv*, jobject, jint side) {
    gPlayer.receiver().setSide(side);
}
JNIEXPORT void JNICALL Java_com_example_phonespeakers_Player_setMode(JNIEnv*, jobject, jint mode) {
    gPlayer.receiver().setMode(mode);
}
// connected, delay, need, output, round trip, lost, gaps, speakers, playing, refused
JNIEXPORT jfloatArray JNICALL Java_com_example_phonespeakers_Player_stats(JNIEnv* env, jobject) {
    const auto s = gPlayer.receiver().stats();
    const jfloat values[] = {s.connected ? 1.0f : 0.0f, static_cast<float>(s.delayMs), static_cast<float>(s.needMs),
                             static_cast<float>(s.outputMs), static_cast<float>(s.roundTripMs),
                             static_cast<float>(s.lost), static_cast<float>(s.gaps), static_cast<float>(s.speakers),
                             s.playing ? 1.0f : 0.0f, s.refused ? 1.0f : 0.0f};
    constexpr jsize count = sizeof values / sizeof values[0];
    jfloatArray result = env->NewFloatArray(count);
    env->SetFloatArrayRegion(result, 0, count, values);
    return result;
}
JNIEXPORT jstring JNICALL Java_com_example_phonespeakers_Player_describe(JNIEnv* env, jobject) {
    return env->NewStringUTF(gPlayer.describe().c_str());
}

}
