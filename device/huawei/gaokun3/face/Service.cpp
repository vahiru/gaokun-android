// SPDX-License-Identifier: Apache-2.0
// android.hardware.biometrics.face V4：会话、令牌与锁定的处理与指纹HAL相同（fingerprint/Service.cpp），
// 采集换成前置相机与NPU上的检测、识别模型（Camera、Engine）。
#include "Auth.h"
#include "Camera.h"
#include "Engine.h"
#include "Store.h"

#include <aidl/android/hardware/biometrics/common/BnCancellationSignal.h>
#include <aidl/android/hardware/biometrics/face/BnFace.h>
#include <aidl/android/hardware/biometrics/face/BnSession.h>
#include <aidl/android/hardware/security/sharedsecret/ISharedSecret.h>
#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <android/hardware_buffer.h>
#include <android/native_window.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

namespace aidl::android::hardware::biometrics::face {
using ndk::ScopedAStatus;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Hat = keymaster::HardwareAuthToken;
using Signal = std::shared_ptr<common::ICancellationSignal>;
using AuthKeySource = std::function<bool(gaokun3::AuthKey*)>;
namespace gf = gaokun3::face;

static ScopedAStatus invalid() { return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT); }
static ScopedAStatus unavailable() { return ScopedAStatus::fromStatus(STATUS_DEAD_OBJECT); }

static gaokun3::AuthToken fromHat(const Hat& hat) {
    gaokun3::AuthToken t;
    t.challenge = hat.challenge;
    t.userId = hat.userId;
    t.authenticatorId = hat.authenticatorId;
    t.authenticatorType = static_cast<int32_t>(hat.authenticatorType);
    t.timestampMs = hat.timestamp.milliSeconds;
    t.mac = hat.mac;
    return t;
}
static Hat toHat(const gaokun3::AuthToken& t) {
    Hat hat{};
    hat.challenge = t.challenge;
    hat.userId = t.userId;
    hat.authenticatorId = t.authenticatorId;
    hat.authenticatorType = static_cast<keymaster::HardwareAuthenticatorType>(t.authenticatorType);
    hat.timestamp.milliSeconds = t.timestampMs;
    hat.mac = t.mac;
    return hat;
}

// 模型与运行库的位置；测试时可由命令行参数改写（main）。
struct Paths {
    std::string qnnLibDir = "/vendor/lib64/gk3denoise";
    std::string detector = "/vendor/etc/gaokun3-face/scrfd_10g_320_a8w8_v68.bin";
    std::string recognizer = "/vendor/etc/gaokun3-face/w600k_r50_a8w8_v68.bin";
    std::string livenessV2 = "/vendor/etc/gaokun3-face/minifas_v2_27_a16w8_v68.bin";
    std::string livenessV1se = "/vendor/etc/gaokun3-face/minifas_v1se_40_a16w8_v68.bin";
};

// 相机与NPU在所有会话间共用，同一时间只有一个操作使用。
struct Hardware {
    Paths paths;
    std::mutex mutex;
    gf::Engine engine;
    gf::Camera camera;
    bool ready(std::string* err) {
        return engine.init(paths.qnnLibDir, {paths.detector, paths.recognizer, paths.livenessV2, paths.livenessV1se}, err);
    }
};

// 判定门槛（余弦相似度）。w600k_r50（a8w8量化）在LFW全集4170万对冒名比对中，误识率1e-6对应约0.47，
// 本机前摄同一人的正脸通常在0.6以上。一次认证须有kMatchFrames帧达到kMatchScore；
// 达到kLearnScore的帧可补充进模板，使模板随发型、光照等变化。
constexpr float kMatchScore = 0.45f;
constexpr int kMatchFrames = 2;
constexpr float kLearnScore = 0.60f;
// 与已有特征相似到这个程度的帧不必再学，也不作为新的录入样本。
constexpr float kRedundantScore = 0.97f;
// 活体：两个MiniFASNet融合后的真人概率。本机前摄拍摄手机屏幕上的本人照片最高约0.49，室内光线下的
// 真人不低于0.88；取0.7，比Silent-Face原仓库的判定（0.5，即真人类在三类中最大）留出更多余量。
constexpr float kLiveScore = 0.7f;
// 录入样本须与第一帧是同一个人（侧脸与正脸的相似度较低，门槛相应放宽）。
constexpr float kEnrollConsistency = 0.35f;
constexpr auto kAuthWindow = 4s;
constexpr auto kEnrollWindow = 60s;
constexpr auto kEnrollSampleGap = 150ms;
// 正面与左右三格采满后，上下两格若这么久没有新样本就结束录入。
constexpr auto kEnrollOptionalWait = 6s;
constexpr auto kEnrollHintDelay = 1s;
// 录入页（Settings的FaceEnrollEnrolling）每条提示只显示约1.8秒，显示期间收到的提示直接丢弃。
// 提示的情况持续时须反复发送，否则提示显示一次就消失，或被前一条挡掉而始终不出现。
constexpr auto kEnrollHintRepeat = 300ms;

static AcquiredInfo acquired(gf::FrameQuality q) {
    switch (q) {
        case gf::FrameQuality::kGood: return AcquiredInfo::GOOD;
        case gf::FrameQuality::kNoFace: return AcquiredInfo::NOT_DETECTED;
        case gf::FrameQuality::kTooFar: return AcquiredInfo::TOO_FAR;
        case gf::FrameQuality::kTooClose: return AcquiredInfo::TOO_CLOSE;
        case gf::FrameQuality::kTooDark: return AcquiredInfo::TOO_DARK;
        case gf::FrameQuality::kTooBright: return AcquiredInfo::TOO_BRIGHT;
        case gf::FrameQuality::kPan: return AcquiredInfo::PAN_TOO_EXTREME;
        case gf::FrameQuality::kTilt: return AcquiredInfo::TILT_TOO_EXTREME;
        case gf::FrameQuality::kRoll: return AcquiredInfo::ROLL_TOO_EXTREME;
        case gf::FrameQuality::kError: break;  // 不作为提示发出，操作以HW_UNAVAILABLE结束
    }
    return AcquiredInfo::UNKNOWN;
}

static float bestScore(const std::vector<float>& probe, const gf::Face& f) {
    float best = -1.f;
    for (const auto* set : {&f.enrolled, &f.learned})
        for (const auto& e : *set) best = std::max(best, gf::cosine(probe, e));
    return best;
}

class Cancellation final : public common::BnCancellationSignal {
  public:
    explicit Cancellation(std::shared_ptr<std::atomic_bool> flag) : flag_(std::move(flag)) {}
    ScopedAStatus cancel() override { *flag_ = true; return ScopedAStatus::ok(); }
  private:
    std::shared_ptr<std::atomic_bool> flag_;
};

class Session final : public BnSession {
  public:
    Session(int32_t user, std::shared_ptr<ISessionCallback> cb, std::shared_ptr<Hardware> hw,
            std::shared_ptr<gaokun3::Lockout> lockout, std::shared_ptr<gaokun3::Challenges> challenges,
            AuthKeySource keys, std::shared_ptr<Session> predecessor)
        : cb_(std::move(cb)), user_(user), store_("/data/vendor_de/" + std::to_string(user) + "/facedata"),
          hw_(std::move(hw)), lockout_(std::move(lockout)), challenges_(std::move(challenges)),
          keys_(std::move(keys)), predecessor_(std::move(predecessor)), worker_([this] { loop(); }) {}
    ~Session() override {
        close();
        { std::lock_guard lock(mutex_); quit_ = true; }
        cv_.notify_all();
        worker_.join();
    }
    bool linkToDeath() {
        if (!AIBinder_isRemote(cb_->asBinder().get())) return true;
        death_ = AIBinder_DeathRecipient_new([](void*) { _exit(1); });
        return AIBinder_linkToDeath(cb_->asBinder().get(), death_, nullptr) == STATUS_OK;
    }
    bool finished() const { return finished_; }
    void retire() { requestClose(false); }
    void waitDrained() {
        std::unique_lock lock(mutex_);
        cv_.wait(lock, [this] { return drained_.load(); });
    }

    ScopedAStatus generateChallenge() override {
        return command([this] {
            const int64_t c = challenges_->generate(user_, monotonicMs());
            if (!c) { error(Error::UNABLE_TO_PROCESS); return; }
            cb_->onChallengeGenerated(c);
        });
    }
    ScopedAStatus revokeChallenge(int64_t c) override {
        return command([this, c] { challenges_->revoke(user_, c); cb_->onChallengeRevoked(c); });
    }
    ScopedAStatus getEnrollmentConfig(EnrollmentType, std::vector<EnrollmentStageConfig>* out) override {
        out->clear();
        return ScopedAStatus::ok();
    }
    ScopedAStatus enroll(const Hat& hat, EnrollmentType, const std::vector<Feature>&,
                         const std::optional<::aidl::android::hardware::common::NativeHandle>&, Signal* out) override {
        return operation(true, hat, 0, out, nullptr);
    }
    // operationId是Keystore操作的句柄（加密认证），锁屏为0；成功时作为令牌的challenge签发。
    ScopedAStatus authenticate(int64_t operationId, Signal* out) override {
        return operation(false, {}, operationId, out, nullptr);
    }
    // 本传感器不支持detectInteraction（SensorProps.supportsDetectInteraction为false）。
    ScopedAStatus detectInteraction(Signal* out) override {
        auto flag = std::make_shared<std::atomic_bool>(false);
        *out = ndk::SharedRefBase::make<Cancellation>(flag);
        return command([this] { error(Error::UNABLE_TO_PROCESS); });
    }
    ScopedAStatus enumerateEnrollments() override {
        return command([this] {
            if (!load()) return;
            std::vector<int32_t> ids;
            for (auto& f : store_.faces) ids.push_back(f.id);
            cb_->onEnrollmentsEnumerated(ids);
        });
    }
    ScopedAStatus removeEnrollments(const std::vector<int32_t>& ids) override {
        if (std::any_of(ids.begin(), ids.end(), [](int32_t id) { return id <= 0; })) return invalid();
        return command([this, ids] {
            if (!load()) return;
            std::vector<int32_t> removed;
            auto& fs = store_.faces;
            fs.erase(std::remove_if(fs.begin(), fs.end(), [&](const gf::Face& f) {
                if (std::find(ids.begin(), ids.end(), f.id) == ids.end()) return false;
                removed.push_back(f.id);
                return true;
            }), fs.end());
            if (!removed.empty() && !save()) return;
            cb_->onEnrollmentsRemoved(removed);
        });
    }
    // 本HAL不支持任何可选功能（需要注视、注视检测等）。
    ScopedAStatus getFeatures() override {
        return command([this] {
            if (!load()) return;
            if (store_.faces.empty()) { error(Error::UNABLE_TO_PROCESS); return; }
            cb_->onFeaturesRetrieved({});
        });
    }
    ScopedAStatus setFeature(const Hat&, Feature feature, bool enabled) override {
        return command([this, feature, enabled] {
            LOG(WARNING) << "Face feature " << toString(feature) << (enabled ? " on" : " off") << " not supported";
            error(Error::UNABLE_TO_PROCESS);
        });
    }
    ScopedAStatus getAuthenticatorId() override {
        return command([this] { if (load()) cb_->onAuthenticatorIdRetrieved(store_.authenticatorId); });
    }
    ScopedAStatus invalidateAuthenticatorId() override {
        return command([this] {
            if (!load()) return;
            if (!store_.faces.empty()) store_.authenticatorId = gaokun3::randomId();
            if (save()) cb_->onAuthenticatorIdInvalidated(store_.authenticatorId);
        });
    }
    ScopedAStatus resetLockout(const Hat& hat) override {
        return command([this, hat] {
            const int64_t now = gaokun3::bootTimeMs(), issued = hat.timestamp.milliSeconds;
            if (issued > now || issued < now - kCredentialTokenMaxAgeMs) {
                LOG(ERROR) << "Face lockout reset rejected: credential token too old";
                error(Error::UNABLE_TO_PROCESS);
                return;
            }
            if (!verifiedCredential(hat, false)) { error(Error::UNABLE_TO_PROCESS); return; }
            if (!load()) return;
            // SID只取自PIN令牌：其他HAL签发的令牌带的是它自己记录的SID，可能已经过时。每次强生物识别
            // 解锁后都会收到这个调用，没有变化时不重写人脸库。
            const bool pin = static_cast<int32_t>(hat.authenticatorType) & gaokun3::kAuthPassword;
            if (store_.failures || (pin && store_.secureUserId != hat.userId)) {
                store_.failures = 0;
                if (pin) store_.secureUserId = hat.userId;
                if (!store_.save()) { error(Error::UNABLE_TO_PROCESS); return; }
            }
            lockout_->reset();
            clearLockoutTimer();
            cb_->onLockoutCleared();
        });
    }
    ScopedAStatus close() override {
        requestClose(true);
        return ScopedAStatus::ok();
    }
    ScopedAStatus authenticateWithContext(int64_t id, const common::OperationContext&, Signal* o) override {
        return authenticate(id, o);
    }
    ScopedAStatus enrollWithContext(const Hat& h, EnrollmentType t, const std::vector<Feature>& f,
                                    const std::optional<::aidl::android::hardware::common::NativeHandle>& s, const common::OperationContext&,
                                    Signal* o) override {
        return enroll(h, t, f, s, o);
    }
    ScopedAStatus detectInteractionWithContext(const common::OperationContext&, Signal* o) override {
        return detectInteraction(o);
    }
    ScopedAStatus onContextChanged(const common::OperationContext&) override { return ScopedAStatus::ok(); }
    ScopedAStatus enrollWithOptions(const FaceEnrollOptions& o, Signal* out) override {
        // 录入页的预览窗口（V4起随录入一起传入）。NDK的Surface包装只能交出所有权，参数对象是
        // binder为本次调用构造的局部对象，这里接管窗口的引用，用完由shared_ptr释放。
        std::shared_ptr<ANativeWindow> preview;
        if (o.surfacePreview) {
            auto& surface = const_cast<FaceEnrollOptions&>(o).surfacePreview;
            if (ANativeWindow* w = surface->release()) preview.reset(w, ANativeWindow_release);
        }
        return operation(true, o.hardwareAuthToken, 0, out, std::move(preview));
    }

  private:
    static constexpr int64_t kCredentialTokenMaxAgeMs = 10 * 60 * 1000;
    static int64_t monotonicMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
    }
    void waitForPredecessor() {
        if (predecessor_) { predecessor_->waitDrained(); predecessor_.reset(); }
    }
    void requestClose(bool notify) {
        std::lock_guard lock(mutex_);
        if (!notify) silent_ = true;
        if (closed_.exchange(true)) return;
        if (cancel_) *cancel_ = true;
        queue_.push_back([this, notify] {
            lockoutDeadline_ = Clock::time_point::max();
            waitForPredecessor();
            if (death_) {
                AIBinder_unlinkToDeath(cb_->asBinder().get(), death_, nullptr);
                AIBinder_DeathRecipient_delete(death_);
                death_ = nullptr;
            }
            { std::lock_guard lock(mutex_); drained_ = true; }
            cv_.notify_all();
            if (notify && !silent_) cb_->onSessionClosed();
            finished_ = true;
        });
        cv_.notify_all();
    }
    void error(Error e) {
        if (silent_) return;
        // 框架在HW_UNAVAILABLE时丢弃会话；这里同样退役，免得重试先于新会话到达。
        if (e == Error::HW_UNAVAILABLE) retire();
        cb_->onError(e, 0);
    }
    bool load() {
        const std::string& dir = store_.dir();
        if (mkdir(dir.c_str(), 0700) && errno != EEXIST) { error(Error::UNABLE_TO_PROCESS); return false; }
        struct stat st{};
        if (lstat(dir.c_str(), &st) || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() ||
            (st.st_mode & 0777) != 0700 || !store_.load(gf::kModelId, gf::kEmbeddingSize)) {
            error(Error::UNABLE_TO_PROCESS);
            return false;
        }
        // 无法写入的失败次数见Lockout::unsaved()。库中没有人脸时清零：下一次录入须先验证PIN。
        if (store_.faces.empty()) lockout_->setUnsaved(0);
        else store_.failures = std::max(store_.failures, lockout_->unsaved());
        updateLockoutTimer();
        return true;
    }
    bool save() {
        if (store_.faces.empty()) {
            store_.authenticatorId = 0;
            store_.failures = 0;
            lockout_->reset();
            clearLockoutTimer();
        }
        if ((!store_.faces.empty() && store_.authenticatorId <= 0) || !store_.save()) {
            error(Error::UNABLE_TO_PROCESS);
            return false;
        }
        return true;
    }
    // 识别模型更换后库中的特征已作废：用录入时保存的对齐人脸重新计算录入特征并写回。认证时学到的
    // 特征没有对应的人脸图，随之丢弃。须在引擎就绪后、持有硬件锁时调用；返回false时已报告错误。
    bool reembed() {
        for (gf::Face& f : store_.faces) {
            if (f.crops.empty()) { error(Error::REENROLL_REQUIRED); return false; }
            f.enrolled.clear();
            for (const auto& c : f.crops) {
                std::vector<float> e;
                if (!hw_->engine.embed(c, &e)) { error(Error::HW_UNAVAILABLE); return false; }
                f.enrolled.push_back(std::move(e));
            }
        }
        store_.stale = false;
        if (store_.save()) LOG(INFO) << "Face features recomputed for model " << gf::kModelId;
        else LOG(ERROR) << "Face store not updated after recomputing features";
        return true;
    }
    bool authKey(gaokun3::AuthKey* key) {
        if (keys_ && keys_(key)) return true;
        LOG(ERROR) << "Face auth token key unavailable";
        return false;
    }
    // 令牌须SID非零、MAC与令牌密钥相符；password时还须是Gatekeeper签发的PIN令牌。录入要求PIN令牌；
    // resetLockout按AIDL只要求令牌真实且较新：框架在一种Class 3生物识别认证成功后，会用它的令牌
    // 清除其他生物识别的锁定（BiometricService#resetLockoutTimeBound，锁屏与BiometricPrompt都会）。
    bool verifiedCredential(const Hat& hat, bool password) {
        if (!hat.userId || (password && !(static_cast<int32_t>(hat.authenticatorType) & gaokun3::kAuthPassword))) {
            LOG(ERROR) << "Face credential token rejected: " << (hat.userId ? "not a password token" : "no SID");
            return false;
        }
        gaokun3::AuthKey key;
        if (!authKey(&key)) return false;
        if (!gaokun3::verifyAuthToken(key, fromHat(hat))) {
            LOG(ERROR) << "Face credential token rejected: MAC mismatch";
            return false;
        }
        return true;
    }
    void clearLockoutTimer() {
        lockoutDeadline_ = Clock::time_point::max();
        notifiedExpiryFailures_ = 0;
    }
    int64_t updateLockoutTimer() {
        const int64_t wait = lockout_->remaining(store_.failures, monotonicMs());
        if (wait > 0) {
            lockoutDeadline_ = Clock::now() + std::chrono::milliseconds(wait);
        } else if (wait == 0 && store_.failures && store_.failures < 20 && store_.failures % 5 == 0 &&
                   store_.failures != notifiedExpiryFailures_) {
            lockoutDeadline_ = Clock::now();
        } else {
            lockoutDeadline_ = Clock::time_point::max();
        }
        return wait;
    }
    void maybeClearTimedLockout() {
        if (lockoutDeadline_ == Clock::time_point::max() || Clock::now() < lockoutDeadline_) return;
        lockoutDeadline_ = Clock::time_point::max();
        if (closed_) return;
        const int64_t wait = lockout_->remaining(store_.failures, monotonicMs());
        if (wait > 0) {
            lockoutDeadline_ = Clock::now() + std::chrono::milliseconds(wait);
        } else if (wait == 0) {
            notifiedExpiryFailures_ = store_.failures;
            cb_->onLockoutCleared();
        }
    }
    bool checkLockout() {
        const int64_t wait = updateLockoutTimer();
        if (wait < 0) { cb_->onLockoutPermanent(); return true; }
        if (wait > 0) { cb_->onLockoutTimed(wait); return true; }
        return false;
    }
    // 计一次失败并开始可能的锁定计时，不发回调。无法写入时返回false，次数记在Lockout中（见load()）。
    bool countFailure() {
        ++store_.failures;
        const bool saved = store_.save();
        lockout_->setUnsaved(saved ? 0 : store_.failures);
        updateLockoutTimer();
        return saved;
    }
    // 认证窗口结束仍未通过。锁定回调与onAuthenticationFailed、onError都会结束本次认证，只能发出
    // 其中一个：之后到达的回调会落到框架接着开始的下一个操作上。达到锁定次数时只报告锁定。
    void failedAttempt() {
        const bool saved = countFailure();
        if (checkLockout()) return;
        if (!saved) { error(Error::UNABLE_TO_PROCESS); return; }
        cb_->onAuthenticationFailed();
    }
    ScopedAStatus command(std::function<void()> fn) {
        std::lock_guard lock(mutex_);
        if (closed_ || queue_.size() >= 8) return unavailable();
        queue_.push_back([this, fn = std::move(fn)] {
            waitForPredecessor();
            if (!closed_) fn();
        });
        cv_.notify_all();
        return ScopedAStatus::ok();
    }
    ScopedAStatus operation(bool enrolling, const Hat& hat, int64_t operationId, Signal* out,
                            std::shared_ptr<ANativeWindow> preview) {
        auto flag = std::make_shared<std::atomic_bool>(false);
        std::lock_guard lock(mutex_);
        if (closed_ || queue_.size() >= 8) return unavailable();
        cancel_ = flag;
        *out = ndk::SharedRefBase::make<Cancellation>(flag);
        queue_.push_back([this, enrolling, hat, operationId, flag, preview] {
            waitForPredecessor();
            std::lock_guard hardwareLock(hw_->mutex);
            capture(enrolling, hat, operationId, *flag, preview.get());
            hw_->camera.stop();
            hw_->engine.active(false);
        });
        cv_.notify_all();
        return ScopedAStatus::ok();
    }
    void acquiredFrame(bool enrolling, AcquiredInfo info, int32_t vendorCode = 0) {
        BaseFrame f;
        f.acquiredInfo = info;
        f.vendorCode = vendorCode;
        f.isCancellable = true;
        if (enrolling) {
            EnrollmentFrame e;
            e.stage = EnrollmentStage::HOLD_STILL_IN_CENTER;
            e.data = f;
            cb_->onEnrollmentFrame(e);
        } else {
            AuthenticationFrame a;
            a.data = f;
            cb_->onAuthenticationFrame(a);
        }
    }
    void capture(bool enrolling, const Hat& hat, int64_t operationId, const std::atomic_bool& cancel,
                 ANativeWindow* preview) {
        if (cancel || closed_) { error(Error::CANCELED); return; }
        if (!load()) return;
        if (enrolling) {
            // 录入须有本HAL生成、仍在有效期内的challenge，以及Gatekeeper为它签发的PIN令牌。
            if (!challenges_->valid(user_, hat.challenge, monotonicMs())) {
                LOG(ERROR) << "Face enrollment rejected: unknown or expired challenge";
                error(Error::UNABLE_TO_PROCESS);
                return;
            }
            if (!verifiedCredential(hat, true)) { error(Error::UNABLE_TO_PROCESS); return; }
            if (store_.faces.size() >= gf::kMaxFaces) { error(Error::NO_SPACE); return; }
        } else {
            if (store_.faces.empty()) { error(Error::UNABLE_TO_PROCESS); return; }
            if (checkLockout()) return;
        }
        gaokun3::AuthKey key{};
        if (!enrolling && !authKey(&key)) { error(Error::UNABLE_TO_PROCESS); return; }
        std::string err;
        if (!hw_->ready(&err)) {
            LOG(ERROR) << "Face engine unavailable: " << err;
            error(Error::HW_UNAVAILABLE);
            return;
        }
        if (!enrolling && store_.stale && !reembed()) return;
        if (!hw_->camera.start(&err)) {
            LOG(ERROR) << "Face camera unavailable: " << err;
            error(Error::HW_UNAVAILABLE);
            return;
        }
        hw_->engine.active(true);
        if (enrolling) enrollLoop(hat, cancel, preview);
        else authenticateLoop(operationId, key, cancel);
    }
    // 录入时用户按录入页的引导缓慢转动头部画圈。按关键点估计的姿态把合格的帧分到正面、左、右、上、
    // 下五格，每格kSamplesPerPose帧；正面先采，它的俯仰作为其余各格的基准。偏转估计稳定，俯仰
    // 估计帧间抖动较大（静止时约±0.12），所以上下两格的门槛更宽。上下两格也会引导，但不是必需的：
    // 正面与左右三格采满后，有人怎么转都采不到俯仰样本时，kEnrollOptionalWait内没有新样本即结束。
    // 左右指用户自己的左右，与镜像预览中的方向一致：前摄画面未经镜像，用户向自己的左侧转头时
    // 鼻尖偏向画面右侧，yaw为正。
    enum Pose { kCenter, kLeft, kRight, kUp, kDown, kPoses };
    static constexpr size_t kSamplesPerPose = 2;
    static constexpr float kCenterYaw = 0.06f, kTurnYaw = 0.12f, kCenterPitch = 0.12f, kTurnPitch = 0.25f;
    static int poseOf(const gf::FaceGeometry& g, bool haveCenter, float pitch0) {
        if (!haveCenter) return std::fabs(g.yaw) <= kCenterYaw ? kCenter : -1;
        if (g.yaw >= kTurnYaw) return kLeft;
        if (g.yaw <= -kTurnYaw) return kRight;
        if (std::fabs(g.yaw) > 2 * kCenterYaw) return -1;
        if (g.pitch <= pitch0 - kTurnPitch) return kUp;
        if (g.pitch >= pitch0 + kTurnPitch) return kDown;
        if (std::fabs(g.yaw) <= kCenterYaw && std::fabs(g.pitch - pitch0) <= kCenterPitch) return kCenter;
        return -1;
    }
    // 头部偏向左右哪一侧（超出正面范围即算），否则为-1。俯仰估计抖动太大，不用来判断偏向。
    static int leaningOf(const gf::FaceGeometry& g) {
        if (g.yaw > kCenterYaw) return kLeft;
        if (g.yaw < -kCenterYaw) return kRight;
        return -1;
    }
    // 录入停滞时的提示。方向提示以AcquiredInfo::VENDOR发出，vendorCode是框架资源face_acquired_vendor
    // 数组的下标（文字见overlay/frameworks/base/core/res/res/values*/face_strings.xml，顺序须一致）。
    enum VendorHint : int32_t { kHintTurnLeft, kHintTurnRight, kHintTiltUp, kHintTiltDown, kHintFaceScreen };
    struct Hint {
        AcquiredInfo info = AcquiredInfo::GOOD;
        int32_t vendorCode = 0;
        bool operator==(const Hint& o) const { return info == o.info && vendorCode == o.vendorCode; }
        bool operator!=(const Hint& o) const { return !(*this == o); }
    };
    // 正面没采满时先引导正对屏幕；之后用户已偏向某个还缺样本的方向时让他继续，否则依次引导左、右、上、下。
    static Hint stalledHint(const size_t filled[], int leaning) {
        int want = -1;
        if (filled[kCenter] < kSamplesPerPose) want = kCenter;
        else if (leaning >= 0 && filled[leaning] < kSamplesPerPose) want = leaning;
        else
            for (int p : {kLeft, kRight, kUp, kDown})
                if (filled[p] < kSamplesPerPose) { want = p; break; }
        switch (want) {
            case kCenter:
                // 已正对屏幕却采不到，是连续的帧太像：TOO_SIMILAR显示为“请略微调整头部的位置”。
                if (leaning < 0) return {AcquiredInfo::TOO_SIMILAR};
                return {AcquiredInfo::VENDOR, kHintFaceScreen};
            case kLeft: return {AcquiredInfo::VENDOR, kHintTurnLeft};
            case kRight: return {AcquiredInfo::VENDOR, kHintTurnRight};
            case kUp: return {AcquiredInfo::VENDOR, kHintTiltUp};
            case kDown: return {AcquiredInfo::VENDOR, kHintTiltDown};
        }
        return {AcquiredInfo::TOO_SIMILAR};
    }
    // 录入页的预览由HAL绘制：按最近一次找到人脸的方向转正，取中央正方形，左右镜像。
    void drawPreview(ANativeWindow* window, const gf::YuvFrame& frame, int rotation) {
        ANativeWindow_Buffer b;
        if (ANativeWindow_lock(window, &b, nullptr) != 0) return;
        if (b.format == AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM || b.format == AHARDWAREBUFFER_FORMAT_R8G8B8X8_UNORM)
            gf::renderPreview(frame, {rotation, frame.width, frame.height}, static_cast<uint8_t*>(b.bits), b.width,
                              b.height, b.stride);
        ANativeWindow_unlockAndPost(window);
    }
    void enrollLoop(const Hat& hat, const std::atomic_bool& cancel, ANativeWindow* preview) {
        // 窗口尺寸由Settings固定（face_preview_width/height），这里只指定像素格式。
        if (preview && ANativeWindow_setBuffersGeometry(preview, 0, 0, AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM) != 0) {
            LOG(WARNING) << "Face enrollment preview unavailable";
            preview = nullptr;
        }
        static_assert(kPoses * kSamplesPerPose == gf::kEnrollSamples);
        gf::Face pending;
        pending.id = 1;
        for (auto& f : store_.faces) pending.id = std::max(pending.id, f.id + 1);
        const auto begin = Clock::now(), deadline = begin + kEnrollWindow;
        auto lastSample = Clock::time_point{};
        size_t filled[kPoses] = {};
        float pitchSum = 0;
        std::optional<Hint> lastHint, turnHint;
        auto lastHintAt = Clock::time_point{};
        gf::YuvFrame frame;
        gf::Probe probe;
        // 五格采满即完成；正面与左右三格采满后，上下两格超过kEnrollOptionalWait没有新样本、或到了
        // 录入期限，也算完成。
        auto complete = [&] {
            const bool required = filled[kCenter] == kSamplesPerPose && filled[kLeft] == kSamplesPerPose &&
                                  filled[kRight] == kSamplesPerPose;
            const auto now = Clock::now();
            return pending.enrolled.size() == gf::kEnrollSamples ||
                   (required && (now - lastSample >= kEnrollOptionalWait || now >= deadline));
        };
        while (!cancel && !closed_) {
            if (complete()) break;
            if (Clock::now() >= deadline) { error(Error::TIMEOUT); return; }
            if (!hw_->camera.next(&frame, 500)) {
                if (hw_->camera.failed()) { error(Error::HW_UNAVAILABLE); return; }
                continue;
            }
            const gf::FrameQuality q = hw_->engine.process(frame, true, false, &probe, true);
            if (q == gf::FrameQuality::kError) { error(Error::HW_UNAVAILABLE); return; }
            if (preview) drawPreview(preview, frame, hw_->engine.lastRotation());
            Hint hint{acquired(q)};
            int pose = -1;
            if (q == gf::FrameQuality::kGood) {
                const bool haveCenter = filled[kCenter] > 0;
                const float pitch0 = haveCenter ? pitchSum / float(filled[kCenter]) : 0.f;
                pose = poseOf(probe.geometry, haveCenter, pitch0);
                if (pose >= 0 && !pending.enrolled.empty() &&
                    gf::cosine(probe.embedding, pending.enrolled.front()) < kEnrollConsistency) {
                    hint.info = AcquiredInfo::TOO_DIFFERENT;
                    pose = -1;
                } else if (pose >= 0 && (filled[pose] >= kSamplesPerPose || Clock::now() - lastSample < kEnrollSampleGap ||
                                         std::any_of(pending.enrolled.begin(), pending.enrolled.end(), [&](const auto& e) {
                                             return gf::cosine(probe.embedding, e) > kRedundantScore;
                                         }))) {
                    pose = -1;
                }
                // 合格的帧用不上（这个方向已经采够，或与已采的样本太像），说明用户该换个角度了，
                // 提示下一个要采的方向。刚采到样本后的一小段时间不提示，免得正常转头时提示来回闪。
                // 方向提示选定后保持到采到下一个样本，免得头部稍有晃动就换一个方向。
                if (pose < 0 && hint.info == AcquiredInfo::GOOD && Clock::now() - lastSample >= kEnrollHintDelay) {
                    if (!turnHint || filled[kCenter] < kSamplesPerPose)
                        turnHint = stalledHint(filled, leaningOf(probe.geometry));
                    hint = *turnHint;
                }
            }
            if (pose < 0) {
                const auto now = Clock::now();
                if (hint != lastHint || (hint.info != AcquiredInfo::GOOD && now - lastHintAt >= kEnrollHintRepeat)) {
                    if (hint != lastHint)
                        LOG(DEBUG) << "Face enrollment hint " << toString(hint.info) << " " << hint.vendorCode
                                   << ", yaw " << probe.geometry.yaw << " pitch " << probe.geometry.pitch;
                    acquiredFrame(true, hint.info, hint.vendorCode);
                    lastHint = hint;
                    lastHintAt = now;
                }
                continue;
            }
            filled[pose]++;
            if (pose == kCenter) pitchSum += probe.geometry.pitch;
            pending.enrolled.push_back(probe.embedding);
            pending.crops.push_back(probe.crop);
            lastSample = lastHintAt = Clock::now();
            lastHint = Hint{};
            turnHint.reset();
            acquiredFrame(true, AcquiredInfo::GOOD);
            LOG(INFO) << "Face enrollment sample " << pending.enrolled.size() << ": pose " << pose << " yaw "
                      << probe.geometry.yaw << " pitch " << probe.geometry.pitch;
            if (!complete()) cb_->onEnrollmentProgress(pending.id, int(gf::kEnrollSamples - pending.enrolled.size()));
        }
        if (cancel || closed_) { error(Error::CANCELED); return; }
        const size_t samples = pending.enrolled.size();
        store_.faces.push_back(std::move(pending));
        // 录入新的脸须更换authenticatorId，绑定生物识别且随录入失效的密钥由此失效。
        store_.authenticatorId = gaokun3::randomId();
        store_.secureUserId = hat.userId;
        if (!save()) { store_.faces.pop_back(); return; }
        LOG(INFO) << "Face enrolled with " << samples << " samples in "
                  << std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - begin).count() << " ms";
        cb_->onEnrollmentProgress(store_.faces.back().id, 0);
    }
    void authenticateLoop(int64_t operationId, const gaokun3::AuthKey& key, const std::atomic_bool& cancel) {
        gf::Face& face = store_.faces.front();
        const auto deadline = Clock::now() + kAuthWindow;
        int hits = 0, usable = 0, spoofed = 0;
        float best = -1.f, bestLive = -1.f, liveMin = 2.f, liveMax = -1.f;
        std::vector<float> bestProbe;
        std::optional<AcquiredInfo> lastInfo;
        gf::YuvFrame frame;
        gf::Probe probe;
        while (!cancel && !closed_) {
            maybeClearTimedLockout();
            if (Clock::now() >= deadline) {
                // 看到过合格的人脸却没有通过才算一次失败；从头到尾没有可用的人脸时只报超时。
                LOG(INFO) << "Face authentication rejected; usable frames " << usable << ", best " << best
                          << ", matched frames judged not live " << spoofed << ", live " << liveMin << ".." << liveMax;
                if (usable) failedAttempt();
                else error(Error::TIMEOUT);
                return;
            }
            if (!hw_->camera.next(&frame, 500)) {
                if (hw_->camera.failed()) { error(Error::HW_UNAVAILABLE); return; }
                continue;
            }
            const gf::FrameQuality q = hw_->engine.process(frame, false, true, &probe);
            if (q == gf::FrameQuality::kError) { error(Error::HW_UNAVAILABLE); return; }
            const AcquiredInfo info = acquired(q);
            if (info != lastInfo) acquiredFrame(false, info), lastInfo = info;
            if (q != gf::FrameQuality::kGood) continue;
            usable++;
            const float s = bestScore(probe.embedding, face);
            best = std::max(best, s);
            if (s < kMatchScore) continue;
            // 相似度达标的帧还须被活体模型判为真人；没有活体结果的帧不接受。
            if (probe.live >= 0) liveMin = std::min(liveMin, probe.live), liveMax = std::max(liveMax, probe.live);
            if (probe.live < kLiveScore) { spoofed++; continue; }
            // 只有判为真人的帧才可能学进模板（手机屏幕上的本人照片与模板也很相似）。
            if (s > bestLive) bestLive = s, bestProbe = probe.embedding;
            if (++hits < kMatchFrames) continue;
            LOG(INFO) << "Face authenticated; usable frames " << usable << ", best " << best << ", live "
                      << liveMin << ".." << liveMax << ", spoofed frames " << spoofed;
            if (store_.failures) {
                store_.failures = 0;
                lockout_->reset();
                clearLockoutTimer();
            }
            // 足够可信、又与已有特征不重复的帧学进模板，替换最旧的学习特征。
            if (bestLive >= kLearnScore && std::none_of(face.learned.begin(), face.learned.end(), [&](const auto& e) {
                    return gf::cosine(bestProbe, e) > kRedundantScore;
                })) {
                if (face.learned.size() >= gf::kMaxLearned) face.learned.erase(face.learned.begin());
                face.learned.push_back(bestProbe);
            }
            if (!store_.save()) LOG(ERROR) << "Face store not updated after authentication";
            gaokun3::AuthToken t;
            t.challenge = operationId;
            t.userId = store_.secureUserId;
            t.authenticatorId = store_.authenticatorId;
            t.authenticatorType = gaokun3::kAuthFingerprint;  // keymaster的“生物识别”类型位
            t.timestampMs = gaokun3::bootTimeMs();
            if (!gaokun3::signAuthToken(key, &t)) { error(Error::UNABLE_TO_PROCESS); return; }
            cb_->onAuthenticationSucceeded(face.id, toHat(t));
            return;
        }
        // 看到过合格的人脸、在通过之前被取消（例如熄屏）同样计一次失败，否则反复唤醒、熄屏就能
        // 不受锁定限制地一直尝试。这里只报告取消；达到的锁定在下一次认证开始时报告。
        if (usable) countFailure();
        error(Error::CANCELED);
    }
    void loop() {
        for (;;) {
            std::function<void()> fn;
            {
                std::unique_lock lock(mutex_);
                while (!quit_ && queue_.empty()) {
                    if (lockoutDeadline_ == Clock::time_point::max()) {
                        cv_.wait(lock, [this] { return quit_ || !queue_.empty(); });
                    } else {
                        cv_.wait_until(lock, lockoutDeadline_, [this] { return quit_ || !queue_.empty(); });
                        if (Clock::now() >= lockoutDeadline_) break;
                    }
                }
                if (queue_.empty() && quit_) return;
                if (!queue_.empty()) { fn = std::move(queue_.front()); queue_.pop_front(); }
            }
            maybeClearTimedLockout();
            if (fn) fn();
        }
    }

    AIBinder_DeathRecipient* death_ = nullptr;
    std::shared_ptr<ISessionCallback> cb_;
    const int32_t user_;
    gf::Store store_;
    std::shared_ptr<Hardware> hw_;
    std::shared_ptr<gaokun3::Lockout> lockout_;
    std::shared_ptr<gaokun3::Challenges> challenges_;
    AuthKeySource keys_;
    std::shared_ptr<Session> predecessor_;
    Clock::time_point lockoutDeadline_ = Clock::time_point::max();
    uint32_t notifiedExpiryFailures_ = 0;
    std::atomic_bool closed_ = false, drained_ = false, finished_ = false, silent_ = false;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> queue_;
    std::shared_ptr<std::atomic_bool> cancel_;
    bool quit_ = false;
    std::thread worker_;
};

// 令牌密钥：向本机全部ISharedSecret参与方读取协商参数，推导出与keystore2协商结果相同的密钥
// （做法与指纹HAL相同，见fingerprint/README.md“令牌”）。推导成功后缓存到进程退出。
class SharedSecretKeySource {
  public:
    bool get(gaokun3::AuthKey* key) {
        std::lock_guard lock(mutex_);
        if (!key_) key_ = derive();
        if (!key_) return false;
        *key = *key_;
        return true;
    }
  private:
    static std::optional<gaokun3::AuthKey> derive() {
        using security::sharedsecret::ISharedSecret;
        using security::sharedsecret::SharedSecretParameters;
        std::vector<std::string> instances;
        AServiceManager_forEachDeclaredInstance(ISharedSecret::descriptor, &instances,
            [](const char* instance, void* context) {
                static_cast<std::vector<std::string>*>(context)->push_back(instance);
            });
        if (instances.empty()) { LOG(ERROR) << "No ISharedSecret instance declared"; return std::nullopt; }
        std::vector<gaokun3::SharedSecretParams> params;
        for (const auto& instance : instances) {
            const std::string name = std::string(ISharedSecret::descriptor) + "/" + instance;
            auto p = ISharedSecret::fromBinder(ndk::SpAIBinder(AServiceManager_checkService(name.c_str())));
            SharedSecretParameters sp;
            if (!p || !p->getSharedSecretParameters(&sp).isOk()) {
                LOG(ERROR) << "Shared secret parameters of " << name << " unavailable";
                return std::nullopt;
            }
            params.push_back({sp.seed, sp.nonce});
        }
        gaokun3::AuthKey key;
        if (!gaokun3::deriveAuthKey(std::move(params), &key)) { LOG(ERROR) << "Auth key derivation failed"; return std::nullopt; }
        return key;
    }
    std::mutex mutex_;
    std::optional<gaokun3::AuthKey> key_;
};

class Face final : public BnFace {
  public:
    // 传感器编号在所有生物识别传感器中须唯一：指纹HAL用0，这里用AOSP默认人脸HAL的4。
    static constexpr int32_t kSensorId = 4;
    Face(std::shared_ptr<Hardware> hw, AuthKeySource keys) : hw_(std::move(hw)), keys_(std::move(keys)) {}
    ScopedAStatus getSensorProps(std::vector<SensorProps>* out) override {
        SensorProps p;
        p.commonProps.sensorId = kSensorId;
        // 与指纹HAL一样报Class 3：签发的令牌可用于Keystore。
        p.commonProps.sensorStrength = common::SensorStrength::STRONG;
        p.commonProps.maxEnrollmentsPerUser = int32_t(gf::kMaxFaces);
        common::ComponentInfo info;
        info.componentId = "gaokun3-face";
        info.hardwareVersion = "front camera";
        info.firmwareVersion = gf::kModelId;
        p.commonProps.componentInfo = {info};
        p.sensorType = FaceSensorType::RGB;
        // 录入时框架随enrollWithOptions传来录入页的预览窗口，相机直接输出到这个窗口。
        p.halControlsPreview = true;
        p.supportsDetectInteraction = false;
        *out = {p};
        return ScopedAStatus::ok();
    }
    ScopedAStatus createSession(int32_t sensor, int32_t user, const std::shared_ptr<ISessionCallback>& cb,
                               std::shared_ptr<ISession>* out) override {
        if (sensor != kSensorId || user < 0 || !cb) return invalid();
        std::lock_guard lock(mutex_);
        retired_.erase(std::remove_if(retired_.begin(), retired_.end(), [](const auto& s) { return s->finished(); }),
                       retired_.end());
        if (retired_.size() >= 8) return unavailable();
        auto predecessor = session_;
        if (session_) {
            session_->retire();
            retired_.push_back(session_);
        }
        auto& lockout = lockouts_[user];
        if (!lockout) lockout = std::make_shared<gaokun3::Lockout>();
        session_ = ndk::SharedRefBase::make<Session>(user, cb, hw_, lockout, challenges_, keys_, std::move(predecessor));
        if (!session_->linkToDeath()) { session_->close(); return unavailable(); }
        *out = session_;
        return ScopedAStatus::ok();
    }
  private:
    std::shared_ptr<Hardware> hw_;
    const AuthKeySource keys_;
    std::mutex mutex_;
    std::shared_ptr<Session> session_;
    std::vector<std::shared_ptr<Session>> retired_;
    std::map<int32_t, std::shared_ptr<gaokun3::Lockout>> lockouts_;
    std::shared_ptr<gaokun3::Challenges> challenges_ = std::make_shared<gaokun3::Challenges>();
};

}  // namespace aidl::android::hardware::biometrics::face

#ifndef GAOKUN3_FACE_NO_MAIN
// 参数（仅供测试）：--qnn DIR、--models DIR（内含两个模型文件，名字与默认路径相同）、--instance NAME。
int main(int argc, char** argv) {
    ::android::base::InitLogging(argv, ::android::base::LogdLogger());
    using namespace aidl::android::hardware::biometrics::face;
    auto hw = std::make_shared<Hardware>();
    std::string instance = "default";
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string k = argv[i], v = argv[i + 1];
        if (k == "--qnn") hw->paths.qnnLibDir = v;
        else if (k == "--models") {
            hw->paths.detector = v + "/scrfd_10g_320_a8w8_v68.bin";
            hw->paths.recognizer = v + "/w600k_r50_a8w8_v68.bin";
            hw->paths.livenessV2 = v + "/minifas_v2_27_a16w8_v68.bin";
            hw->paths.livenessV1se = v + "/minifas_v1se_40_a16w8_v68.bin";
        } else if (k == "--instance") instance = v;
    }
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    auto keys = std::make_shared<SharedSecretKeySource>();
    auto hal = ndk::SharedRefBase::make<Face>(hw, [keys](gaokun3::AuthKey* key) { return keys->get(key); });
    const std::string name = std::string(Face::descriptor) + "/" + instance;
    CHECK(AServiceManager_addService(hal->asBinder().get(), name.c_str()) == STATUS_OK);
    // 先注册再加载模型：FaceService开机时等待本服务。模型随后在后台加载，第一次认证通常不必等待；
    // 加载与操作共用硬件锁，失败时每次操作前重试。
    std::thread([hw] {
        std::lock_guard lock(hw->mutex);
        std::string err;
        if (!hw->ready(&err)) LOG(ERROR) << "Face engine not ready at start: " << err;
    }).detach();
    ABinderProcess_joinThreadPool();
    return 1;
}
#endif
