#pragma once

#include <stdlib.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <string>

#include "../third_party/monocypher/monocypher.h"

/**
 * Encryption between a computer and its phones: Noise_IK_25519_ChaChaPoly_BLAKE2b
 * (https://noiseprotocol.org), the pattern for "the caller already knows the key of the
 * one it calls". tests/secure_test.cpp checks it against published test vectors.
 *
 *   Init    phone -> computer   proves the phone's key, readable only by the computer
 *   Accept  computer -> phone   proves the computer's key; both now share fresh keys
 *   Data    both ways           session, counter, ciphertext, 16 bytes of checksum
 *
 * The keys of a session are thrown away with it, so a recording cannot be opened later,
 * not even by somebody who gets hold of both devices.
 */
namespace secure {

using Key = std::array<uint8_t, 32>;
using Token = std::array<uint8_t, 16>;

constexpr uint32_t kInit = 0x32495350, kAccept = 0x32415350, kData = 0x32445350;
constexpr size_t kTag = 16;
constexpr size_t kHeader = 16;                    // of Data
constexpr size_t kOverhead = kHeader + kTag;      // of Data
constexpr char kPrologue[] = "PhoneSpeakers 2";

inline void randomBytes(void* out, size_t size) { arc4random_buf(out, size); }

struct KeyPair {
    Key secret{}, open{};

    static KeyPair from(const Key& secret) {
        KeyPair pair;
        pair.secret = secret;
        crypto_x25519_public_key(pair.open.data(), secret.data());
        return pair;
    }
    static KeyPair random() {
        Key secret;
        randomBytes(secret.data(), secret.size());
        return from(secret);
    }
};

// ---- Noise ------------------------------------------------------------------------

inline void nonceFor(uint64_t counter, uint8_t nonce[12]) {
    std::memset(nonce, 0, 4);
    for (int i = 0; i < 8; ++i) {
        nonce[4 + i] = static_cast<uint8_t>(counter >> (8 * i));
    }
}

// out: size + kTag bytes, may be the same memory as in.
inline void lock(uint8_t* out, const Key& key, uint64_t counter, const uint8_t* ad, size_t adSize, const uint8_t* in,
                 size_t size) {
    uint8_t nonce[12], tag[kTag];
    nonceFor(counter, nonce);
    crypto_aead_ctx ctx;
    crypto_aead_init_ietf(&ctx, key.data(), nonce);
    crypto_aead_write(&ctx, out, tag, ad, adSize, in, size);
    std::memcpy(out + size, tag, kTag);
    crypto_wipe(&ctx, sizeof ctx);
}

// size includes the tag. out: size - kTag bytes.
inline bool unlock(uint8_t* out, const Key& key, uint64_t counter, const uint8_t* ad, size_t adSize, const uint8_t* in,
                   size_t size) {
    if (size < kTag) {
        return false;
    }
    uint8_t nonce[12];
    nonceFor(counter, nonce);
    crypto_aead_ctx ctx;
    crypto_aead_init_ietf(&ctx, key.data(), nonce);
    const bool good = crypto_aead_read(&ctx, out, in + size - kTag, ad, adSize, in, size - kTag) == 0;
    crypto_wipe(&ctx, sizeof ctx);
    return good;
}

class Handshake {
public:
    Handshake() = default;
    Handshake(const Handshake&) = delete;
    Handshake& operator=(const Handshake&) = delete;
    ~Handshake() {
        crypto_wipe(mChain, sizeof mChain);
        crypto_wipe(mKey.data(), mKey.size());
        crypto_wipe(mMine.secret.data(), 32);
        crypto_wipe(mEphemeral.secret.data(), 32);
    }

    static constexpr size_t kFirst = 32 + 32 + kTag + kTag;  // bytes around the payload
    static constexpr size_t kSecond = 32 + kTag;

    // ---- phone ----
    // Returns the size of the message: kFirst + size, or 0.
    size_t writeFirst(uint8_t* out, const KeyPair& me, const Key& computer, const void* payload, size_t size,
                      const KeyPair& ephemeral = KeyPair::random(), const std::string& prologue = kPrologue) {
        begin(prologue, computer);
        mMine = me;
        mEphemeral = ephemeral;
        std::memcpy(out, mEphemeral.open.data(), 32);
        mixHash(mEphemeral.open.data(), 32);
        if (!mixDh(mEphemeral.secret, computer)) {
            return 0;
        }
        encrypt(out + 32, me.open.data(), 32);
        if (!mixDh(me.secret, computer)) {
            return 0;
        }
        encrypt(out + 32 + 32 + kTag, static_cast<const uint8_t*>(payload), size);
        return kFirst + size;
    }

    // A false one leaves the state as it was: a forged answer does not spoil the real one.
    bool readSecond(const uint8_t* in, size_t size, void* payload, size_t payloadSize) {
        if (size != kSecond + payloadSize) {
            return false;
        }
        uint8_t chain[64], hash[64];
        std::memcpy(chain, mChain, 64);
        std::memcpy(hash, mHash, 64);
        const Key key = mKey;
        const uint64_t counter = mCounter;
        Key theirs;
        std::memcpy(theirs.data(), in, 32);
        mixHash(in, 32);
        if (mixDh(mEphemeral.secret, theirs) && mixDh(mMine.secret, theirs) &&
            decrypt(static_cast<uint8_t*>(payload), in + 32, payloadSize + kTag)) {
            return true;
        }
        std::memcpy(mChain, chain, 64);
        std::memcpy(mHash, hash, 64);
        mKey = key;
        mCounter = counter;
        return false;
    }

    // ---- computer ----
    bool readFirst(const uint8_t* in, size_t size, const KeyPair& me, Key& phone, void* payload, size_t payloadSize,
                   const std::string& prologue = kPrologue) {
        if (size != kFirst + payloadSize) {
            return false;
        }
        begin(prologue, me.open);
        std::memcpy(mTheirEphemeral.data(), in, 32);
        mixHash(in, 32);
        if (!mixDh(me.secret, mTheirEphemeral) || !decrypt(phone.data(), in + 32, 32 + kTag) ||
            !mixDh(me.secret, phone)) {
            return false;
        }
        mTheirs = phone;
        return decrypt(static_cast<uint8_t*>(payload), in + 32 + 32 + kTag, payloadSize + kTag);
    }

    size_t writeSecond(uint8_t* out, const void* payload, size_t size, const KeyPair& ephemeral = KeyPair::random()) {
        mEphemeral = ephemeral;
        std::memcpy(out, mEphemeral.open.data(), 32);
        mixHash(mEphemeral.open.data(), 32);
        if (!mixDh(mEphemeral.secret, mTheirEphemeral) || !mixDh(mEphemeral.secret, mTheirs)) {
            return 0;
        }
        encrypt(out + 32, static_cast<const uint8_t*>(payload), size);
        return kSecond + size;
    }

    // Afterwards, on both sides.
    void split(Key& phoneToComputer, Key& computerToPhone) const {
        uint8_t one[64], two[64];
        derive(mChain, nullptr, 0, one, two);
        std::memcpy(phoneToComputer.data(), one, 32);
        std::memcpy(computerToPhone.data(), two, 32);
        crypto_wipe(one, 64);
        crypto_wipe(two, 64);
    }

    const uint8_t* hash() const { return mHash; }

private:
    static void hmac(uint8_t out[64], const uint8_t key[64], const uint8_t* a, size_t aSize, const uint8_t* b = nullptr,
                     size_t bSize = 0) {
        uint8_t pad[128] = {}, inner[64];
        std::memcpy(pad, key, 64);
        for (uint8_t& byte : pad) byte ^= 0x36;
        crypto_blake2b_ctx ctx;
        crypto_blake2b_init(&ctx, 64);
        crypto_blake2b_update(&ctx, pad, sizeof pad);
        crypto_blake2b_update(&ctx, a, aSize);
        crypto_blake2b_update(&ctx, b, bSize);
        crypto_blake2b_final(&ctx, inner);
        for (uint8_t& byte : pad) byte ^= 0x36 ^ 0x5c;
        crypto_blake2b_init(&ctx, 64);
        crypto_blake2b_update(&ctx, pad, sizeof pad);
        crypto_blake2b_update(&ctx, inner, 64);
        crypto_blake2b_final(&ctx, out);
        crypto_wipe(pad, sizeof pad);
        crypto_wipe(inner, sizeof inner);
    }

    static void derive(const uint8_t chain[64], const uint8_t* input, size_t size, uint8_t one[64], uint8_t two[64]) {
        uint8_t temp[64];
        const uint8_t first = 1, second = 2;
        hmac(temp, chain, input, size);
        hmac(one, temp, &first, 1);
        hmac(two, temp, one, 64, &second, 1);
        crypto_wipe(temp, sizeof temp);
    }

    void begin(const std::string& prologue, const Key& computer) {
        constexpr char name[] = "Noise_IK_25519_ChaChaPoly_BLAKE2b";
        std::memset(mHash, 0, 64);
        std::memcpy(mHash, name, sizeof name - 1);
        std::memcpy(mChain, mHash, 64);
        mCounter = 0;
        mixHash(reinterpret_cast<const uint8_t*>(prologue.data()), prologue.size());
        mixHash(computer.data(), 32);
    }

    void mixHash(const uint8_t* data, size_t size) {
        crypto_blake2b_ctx ctx;
        crypto_blake2b_init(&ctx, 64);
        crypto_blake2b_update(&ctx, mHash, 64);
        crypto_blake2b_update(&ctx, data, size);
        crypto_blake2b_final(&ctx, mHash);
    }

    bool mixDh(const Key& secret, const Key& open) {
        uint8_t shared[32], chain[64], key[64];
        static constexpr uint8_t zero[32] = {};
        crypto_x25519(shared, secret.data(), open.data());
        const bool good = crypto_verify32(shared, zero) != 0;  // a crafted key gives zeros
        derive(mChain, shared, 32, chain, key);
        std::memcpy(mChain, chain, 64);
        std::memcpy(mKey.data(), key, 32);
        mCounter = 0;
        crypto_wipe(shared, sizeof shared);
        crypto_wipe(chain, sizeof chain);
        crypto_wipe(key, sizeof key);
        return good;
    }

    void encrypt(uint8_t* out, const uint8_t* in, size_t size) {
        lock(out, mKey, mCounter++, mHash, 64, in, size);
        mixHash(out, size + kTag);
    }

    bool decrypt(uint8_t* out, const uint8_t* in, size_t size) {
        uint8_t before[64];
        std::memcpy(before, mHash, 64);
        mixHash(in, size);
        return unlock(out, mKey, mCounter++, before, 64, in, size);
    }

    uint8_t mChain[64] = {}, mHash[64] = {};
    Key mKey{}, mTheirs{}, mTheirEphemeral{};
    uint64_t mCounter = 0;
    KeyPair mMine, mEphemeral;
};

// ---- After the handshake -----------------------------------------------------------

/** One session's packets. Not thread safe. */
class Link {
public:
    Link() = default;
    Link(uint32_t session, const Key& sendKey, const Key& receiveKey)
        : mSession(session), mSendKey(sendKey), mReceiveKey(receiveKey) {
        mSeen.fill(UINT64_MAX);
    }

    uint32_t session() const { return mSession; }

    // out: size + kOverhead bytes. Returns their number.
    size_t seal(uint8_t* out, const void* plain, size_t size) {
        const uint64_t counter = mNext++;  // never the same one twice for a key
        std::memcpy(out, &kData, 4);
        std::memcpy(out + 4, &mSession, 4);
        std::memcpy(out + 8, &counter, 8);
        lock(out + kHeader, mSendKey, counter, out, kHeader, static_cast<const uint8_t*>(plain), size);
        return size + kOverhead;
    }

    // Returns the size of the content, 0 for anything that is not a new packet of this session.
    size_t open(uint8_t* out, const uint8_t* packet, size_t size) {
        if (size <= kOverhead || std::memcmp(packet, &kData, 4) != 0 || std::memcmp(packet + 4, &mSession, 4) != 0) {
            return 0;
        }
        uint64_t counter;
        std::memcpy(&counter, packet + 8, 8);
        uint64_t& slot = mSeen[counter % mSeen.size()];
        if (counter >= 1ULL << 48 || counter + mSeen.size() <= mNewest || slot == counter ||
            !unlock(out, mReceiveKey, counter, packet, kHeader, packet + kHeader, size - kHeader)) {
            return 0;
        }
        slot = counter;
        mNewest = counter > mNewest ? counter : mNewest;
        return size - kOverhead;
    }

private:
    uint32_t mSession = 0;
    Key mSendKey{}, mReceiveKey{};
    uint64_t mNext = 0, mNewest = 0;
    std::array<uint64_t, 1024> mSeen{};
};

// ---- Contents of the handshake, and keys as text ------------------------------------

#pragma pack(push, 1)
struct InitInfo {
    uint32_t id;
    uint8_t pairing;  // 1: token is the one from the QR code
    Token token;
    char name[31];
};
struct AcceptInfo {
    enum Status : uint8_t { kWelcome = 0, kUnknownPhone = 1 };
    uint32_t session;
    uint8_t status;
    char name[31];
};
#pragma pack(pop)

constexpr size_t kInitBytes = 4 + Handshake::kFirst + sizeof(InitInfo);
constexpr size_t kAcceptBytes = 4 + Handshake::kSecond + sizeof(AcceptInfo);
static_assert(kAcceptBytes <= kInitBytes, "a forged sender address must not amplify anything");

// base64url without padding
inline std::string toText(const uint8_t* data, size_t size) {
    static constexpr char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string text;
    uint32_t bits = 0;
    int have = 0;
    for (size_t i = 0; i < size; ++i) {
        bits = bits << 8 | data[i];
        for (have += 8; have >= 6; have -= 6) {
            text += digits[bits >> (have - 6) & 63];
        }
    }
    if (have > 0) {
        text += digits[bits << (6 - have) & 63];
    }
    return text;
}

template <size_t N>
bool fromText(const std::string& text, std::array<uint8_t, N>& out) {
    if (text.size() != (N * 8 + 5) / 6) {
        return false;
    }
    uint32_t bits = 0;
    int have = 0;
    size_t at = 0;
    for (const char c : text) {
        const int value = c >= 'A' && c <= 'Z'   ? c - 'A'
                          : c >= 'a' && c <= 'z' ? c - 'a' + 26
                          : c >= '0' && c <= '9' ? c - '0' + 52
                          : c == '-'             ? 62
                          : c == '_'             ? 63
                                                 : -1;
        if (value < 0) {
            return false;
        }
        bits = bits << 6 | static_cast<uint32_t>(value);
        have += 6;
        if (have >= 8 && at < N) {
            have -= 8;
            out[at++] = static_cast<uint8_t>(bits >> have);
        }
    }
    return at == N;
}

}  // namespace secure
