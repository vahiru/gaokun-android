// SPDX-License-Identifier: Apache-2.0
// CKDF与keymaster一样用CMAC_*。BoringSSL照常提供；OpenSSL 3（主机上的离线测试）将其标为
// 弃用，这里不让弃用警告在-Werror下中断编译。
#define OPENSSL_SUPPRESS_DEPRECATED
#include "Auth.h"

#include <algorithm>
#include <cstring>
#include <ctime>
#include <memory>
#include <openssl/cmac.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

namespace gaokun3 {
int64_t Lockout::remaining(uint32_t failures, int64_t nowMs) {
    std::lock_guard lock(mutex_);
    if (!failures) { timedCount_ = 0; untilMs_ = 0; return 0; }
    if (failures >= 20) return -1;
    if (failures % 5 == 0 && timedCount_ != failures) {
        timedCount_ = failures; untilMs_ = nowMs + timedDurationMs_;
    }
    return std::max(int64_t(0), untilMs_ - nowMs);
}
int64_t Challenges::generate(int32_t user, int64_t nowMs) {
    std::lock_guard lock(mutex_);
    auto& issued = issued_[user];
    for (auto i = issued.begin(); i != issued.end();)
        i = nowMs - i->second > kLifetimeMs ? issued.erase(i) : std::next(i);
    const int64_t c = randomId();
    if (!c || issued.size() >= kMax || issued.count(c)) return 0;
    issued[c] = nowMs;
    return c;
}
void Challenges::revoke(int32_t user, int64_t challenge) {
    std::lock_guard lock(mutex_);
    const auto it = issued_.find(user);
    if (it != issued_.end()) it->second.erase(challenge);
}
bool Challenges::valid(int32_t user, int64_t challenge, int64_t nowMs) {
    std::lock_guard lock(mutex_);
    const auto it = issued_.find(user);
    if (it == issued_.end()) return false;
    const auto c = it->second.find(challenge);
    return c != it->second.end() && nowMs - c->second <= kLifetimeMs;
}
void Lockout::reset() {
    std::lock_guard lock(mutex_);
    timedCount_ = 0; untilMs_ = 0; unsaved_ = 0;
}
void Lockout::setUnsaved(uint32_t failures) {
    std::lock_guard lock(mutex_);
    unsaved_ = failures;
}
uint32_t Lockout::unsaved() {
    std::lock_guard lock(mutex_);
    return unsaved_;
}

int64_t randomId() {
    int64_t n = 0;
    do {
        if (RAND_bytes(reinterpret_cast<uint8_t*>(&n), sizeof(n)) != 1) return 0;
        n &= INT64_MAX;
    } while (!n);
    return n;
}

bool ckdf(const uint8_t* key, size_t keyLen, const std::string& label,
          const std::vector<uint8_t>& context, uint8_t* out, size_t outLen) {
    const EVP_CIPHER* cipher = keyLen == 16 ? EVP_aes_128_cbc() : keyLen == 32 ? EVP_aes_256_cbc() : nullptr;
    if (!cipher || !key || !out) return false;
    // 第i块对i || label || 0x00 || context || L做CMAC；i和L（输出的位数）为32位网络字节序。
    std::vector<uint8_t> message(4);
    message.insert(message.end(), label.begin(), label.end());
    message.push_back(0);
    message.insert(message.end(), context.begin(), context.end());
    const uint32_t bits = uint32_t(outLen * 8);
    for (int shift = 24; shift >= 0; shift -= 8) message.push_back(uint8_t(bits >> shift));
    std::unique_ptr<CMAC_CTX, decltype(&CMAC_CTX_free)> ctx(CMAC_CTX_new(), CMAC_CTX_free);
    if (!ctx) return false;
    for (size_t pos = 0, i = 1; pos < outLen; pos += 16, ++i) {
        for (int b = 0; b < 4; ++b) message[b] = uint8_t(i >> (24 - 8 * b));
        uint8_t block[16];
        size_t n = 0;
        if (CMAC_Init(ctx.get(), key, keyLen, cipher, nullptr) != 1 ||
            CMAC_Update(ctx.get(), message.data(), message.size()) != 1 ||
            CMAC_Final(ctx.get(), block, &n) != 1 || n != sizeof(block)) return false;
        memcpy(out + pos, block, std::min(sizeof(block), outLen - pos));
    }
    return true;
}

bool deriveAuthKey(std::vector<SharedSecretParams> params, AuthKey* key) {
    if (params.empty() || !key) return false;
    for (const auto& p : params)
        if ((!p.seed.empty() && p.seed.size() != 32) || p.nonce.size() != 32) return false;
    std::sort(params.begin(), params.end(), [](const SharedSecretParams& a, const SharedSecretParams& b) {
        return std::tie(a.seed, a.nonce) < std::tie(b.seed, b.nonce);
    });
    std::vector<uint8_t> context;
    for (const auto& p : params) {
        context.insert(context.end(), p.seed.begin(), p.seed.end());
        context.insert(context.end(), p.nonce.begin(), p.nonce.end());
    }
    static const uint8_t kAgreementKey[32] = {};
    return ckdf(kAgreementKey, sizeof(kAgreementKey), "KeymasterSharedMac", context,
                key->data(), key->size());
}

std::vector<uint8_t> authTokenMacInput(const AuthToken& token) {
    std::vector<uint8_t> b(1, 0);
    auto native = [&b](int64_t v) {
        uint8_t bytes[sizeof(v)];
        memcpy(bytes, &v, sizeof(v));
        b.insert(b.end(), bytes, bytes + sizeof(bytes));
    };
    auto network = [&b](uint64_t v, int bytes) {
        for (int i = bytes - 1; i >= 0; --i) b.push_back(uint8_t(v >> (8 * i)));
    };
    native(token.challenge);
    native(token.userId);
    native(token.authenticatorId);
    network(uint32_t(token.authenticatorType), 4);
    network(uint64_t(token.timestampMs), 8);
    return b;
}
static bool authTokenMac(const AuthKey& key, const AuthToken& token, uint8_t out[32]) {
    const auto input = authTokenMacInput(token);
    unsigned n = 0;
    return HMAC(EVP_sha256(), key.data(), key.size(), input.data(), input.size(), out, &n) && n == 32;
}
bool signAuthToken(const AuthKey& key, AuthToken* token) {
    uint8_t mac[32];
    if (!token || !authTokenMac(key, *token, mac)) return false;
    token->mac.assign(mac, mac + sizeof(mac));
    return true;
}
bool verifyAuthToken(const AuthKey& key, const AuthToken& token) {
    uint8_t mac[32];
    if (token.mac.size() != sizeof(mac) || !authTokenMac(key, token, mac)) return false;
    uint8_t diff = 0;
    for (size_t i = 0; i < sizeof(mac); ++i) diff |= mac[i] ^ token.mac[i];
    return diff == 0;
}
int64_t bootTimeMs() {
#ifdef CLOCK_BOOTTIME
    const clockid_t clock = CLOCK_BOOTTIME;
#else
    const clockid_t clock = CLOCK_MONOTONIC;  // macOS上的离线测试
#endif
    timespec ts{};
    if (clock_gettime(clock, &ts)) return 0;
    return int64_t(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}
}  // namespace gaokun3
