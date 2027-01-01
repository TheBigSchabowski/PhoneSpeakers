#pragma once

#include <netinet/in.h>
#include <semaphore.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "NetProtocol.h"
#include "SecureLink.h"

/**
 * Linux side of the phone speakers. The counterpart of mac/NetSpeakers, but encrypted:
 * only phones that were paired once get any sound, or any answer that means something.
 */
class Speakers {
public:
    struct Paired {
        secure::Key key{};
        std::string name;
    };
    struct Phone {
        secure::Key key{};
        std::string name, address;
        int side = 1;
        double needMs = 0, outputMs = 0;
        uint32_t lost = 0, gaps = 0;
    };

    ~Speakers() { stop(); }

    // App thread.
    bool start(int rate, const secure::KeyPair& me, const std::string& name, std::vector<Paired> paired,
               uint16_t port = net::kPort);
    void stop();
    std::vector<Phone> phones();
    std::vector<Paired> paired();
    // From the program to the ear at the phones, 0 while there is none.
    double delaySeconds() const { return mDelayUs.load(std::memory_order_relaxed) * 1e-6; }

    // The next unknown phone that shows this token is let in, once.
    secure::Token openPairing(double seconds);
    void closePairing();
    enum class Pairing { kClosed, kOpen, kUsed };
    Pairing pairingState();
    void forget(const secure::Key& phone);
    // Called from the network thread when a new phone has been let in.
    std::function<void(const Paired&)> onPaired;

    // Audio thread; never blocks. stereo: interleaved. ns: CLOCK_MONOTONIC of the first frame.
    void write(const float* stereo, int frames, int64_t ns);

private:
    struct Peer {
        Phone phone;
        secure::Link link;
        sockaddr_in address{};
        int64_t seen = 0;
        bool confirmed = false;  // has shown that it holds the session's keys
        bool pairing = false;
        secure::Token token{};
        std::array<uint8_t, secure::kInitBytes> init{};
        std::array<uint8_t, secure::kAcceptBytes> accept{};
    };
    static constexpr int kRing = 1 << 14;

    void sendLoop();
    void receiveLoop();
    void onInit(const uint8_t* packet, const sockaddr_in& from, int64_t now);
    void onData(const uint8_t* packet, size_t size, const sockaddr_in& from, int64_t now);
    bool tokenValid(const secure::Token& token, int64_t now) const;  // with mMutex
    void updateDelay(int64_t now);

    int mSocket = -1;
    int mRate = 48000;
    secure::KeyPair mMe;
    std::string mName;
    std::thread mSender, mReceiver;
    std::atomic<bool> mStop{false};
    sem_t mReady{};

    std::vector<float> mRing;  // stereo, by frame number
    int64_t mFrame = 0, mLastNs = 0;  // audio thread
    std::atomic<int64_t> mWritten{0}, mSegment{0};
    std::atomic<uint32_t> mClockSeq{0};
    std::atomic<int64_t> mClockFrame{0}, mClockNs{0};

    std::mutex mMutex;  // everything below; never taken by the audio thread
    std::vector<Peer> mPeers;
    std::vector<Paired> mPaired;
    secure::Token mToken{};
    int64_t mTokenUntil = 0;
    bool mTokenUsed = false;
    std::atomic<uint32_t> mDelayUs{0};
    double mInitBudget = 0;  // network thread
    int64_t mInitAt = 0;
};
