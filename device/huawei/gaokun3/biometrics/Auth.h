// SPDX-License-Identifier: Apache-2.0
// 生物识别HAL共用的认证部分：challenge、硬件认证令牌（HAT）的密钥推导、签发与校验、失败锁定计时。
// 指纹与人脸HAL都静态链接本库（libgaokun3-biometrics-auth）。
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace gaokun3 {
// 非零的随机正数（authenticatorId、challenge）；随机数失败时返回0。
int64_t randomId();

// 录入用的challenge按用户保存在服务里，不随会话销毁：传感器出错时HAL会退役当前会话，
// 框架新建会话后，设置用原来的授权令牌重试录入，新会话须能识别这个challenge。
// 每个用户最多kMax个，生成后kLifetimeMs内有效；时间由调用方给出（单调时钟毫秒）。
class Challenges {
  public:
    static constexpr size_t kMax = 16;
    static constexpr int64_t kLifetimeMs = 10 * 60 * 1000;
    // 返回0表示无法生成：随机数失败，或该用户未过期的challenge已满。
    int64_t generate(int32_t user, int64_t nowMs);
    void revoke(int32_t user, int64_t challenge);
    bool valid(int32_t user, int64_t challenge, int64_t nowMs);
  private:
    std::mutex mutex_;
    // 用户 -> (challenge -> 生成时间)
    std::map<int32_t, std::map<int64_t, int64_t>> issued_;
};

// 硬件认证令牌（HardwareAuthToken，HAT）。签名密钥与KeyMint、Gatekeeper的相同：本机这两者
// 都是软件实现（device.mk），keystore2启动时主持共享密钥协商，各方用公开的全零协商密钥和全体
// 参与方的参数做CKDF，得到同一把HMAC-SHA256密钥。HAL读取各方的参数，用同样的算法推导出这把
// 密钥，自己不参与协商（理由见README“令牌”一节）。
using AuthKey = std::array<uint8_t, 32>;
// ISharedSecret::getSharedSecretParameters的结果。seed为空或32字节，nonce为32字节。
struct SharedSecretParams {
    std::vector<uint8_t> seed, nonce;
};
// keymaster::ckdf：NIST SP 800-108计数器模式，PRF为AES-CMAC，key为16或32字节。
bool ckdf(const uint8_t* key, size_t keyLen, const std::string& label,
          const std::vector<uint8_t>& context, uint8_t* out, size_t outLen);
// 与keystore2相同：参数按(seed, nonce)字典序排序后逐个拼接seed和nonce作为上下文，
// 以全零协商密钥和标签"KeymasterSharedMac"做CKDF。
bool deriveAuthKey(std::vector<SharedSecretParams> params, AuthKey* key);
// HardwareAuthToken的字段。authenticatorType是位掩码：1为密码，2为指纹。
struct AuthToken {
    int64_t challenge = 0, userId = 0, authenticatorId = 0;
    int32_t authenticatorType = 0;
    int64_t timestampMs = 0;
    std::vector<uint8_t> mac;
};
constexpr int32_t kAuthPassword = 1, kAuthFingerprint = 2;
// MAC覆盖的字节与hw_auth_token_t相同：版本0、challenge、userId、authenticatorId（本机字节序），
// authenticatorType、时间戳（网络字节序）。
std::vector<uint8_t> authTokenMacInput(const AuthToken& token);
bool signAuthToken(const AuthKey& key, AuthToken* token);
bool verifyAuthToken(const AuthKey& key, const AuthToken& token);
// 令牌时间戳的时钟：开机以来的毫秒数，含休眠（CLOCK_BOOTTIME），与KeyMint、Gatekeeper相同。
int64_t bootTimeMs();

// Failure count is persisted in Store. Runtime deadlines use a monotonic clock.
// Restarting the HAL at a timed boundary imposes another 30 seconds, never less.
class Lockout {
  public:
    explicit Lockout(int64_t timedDurationMs = 30000)
        : timedDurationMs_(timedDurationMs > 0 ? timedDurationMs : 30000) {}
    int64_t remaining(uint32_t failures, int64_t nowMs);
    void reset();
    // 无法写入存储（例如存储已满）的失败次数，写入成功时记0。Lockout按用户在会话之间共享，会话重建、
    // 重新读取存储后HAL仍按它计数，否则无法写入期间可以不受锁定限制地一直尝试。reset()时清零。
    void setUnsaved(uint32_t failures);
    uint32_t unsaved();
  private:
    std::mutex mutex_;
    const int64_t timedDurationMs_;
    uint32_t timedCount_ = 0;
    int64_t untilMs_ = 0;
    uint32_t unsaved_ = 0;
};
}  // namespace gaokun3
