/*
 * lights HAL for the Huawei MateBook E Go (gaokun3).
 *
 * 替代AOSP示例实现（android.hardware.lights-service.example仅记录日志不写入硬件），
 * 直接驱动/sys/class/backlight下的面板背光节点（如ae96000.dsi.0，刻度0..4095）。
 * 本设备无通知灯、按键灯或电池指示灯，仅声明BACKLIGHT。
 */
#define LOG_TAG "gaokun3-lights"

#include <aidl/android/hardware/light/BnLights.h>
#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/parseint.h>
#include <android-base/strings.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include <dirent.h>
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <string>
#include <vector>

namespace aidl::android::hardware::light {

namespace {

constexpr char kBacklightDir[] = "/sys/class/backlight";

// 动态探测/sys/class/backlight下的设备名（避免硬编码设备树节点名如ae96000.dsi.0）。
std::string FindBacklight() {
    std::unique_ptr<DIR, decltype(&closedir)> dir(opendir(kBacklightDir), closedir);
    if (!dir) return "";
    std::vector<std::string> found;
    while (struct dirent* e = readdir(dir.get())) {
        std::string n(e->d_name);
        if (n == "." || n == "..") continue;
        found.push_back(n);
    }
    if (found.empty()) return "";
    std::sort(found.begin(), found.end());
    if (found.size() > 1) {
        LOG(WARNING) << "有 " << found.size() << " 个背光设备，用第一个: " << found[0];
    }
    return std::string(kBacklightDir) + "/" + found[0];
}

int ReadInt(const std::string& path, int fallback) {
    std::string s;
    if (!::android::base::ReadFileToString(path, &s)) return fallback;
    int v = fallback;
    if (!::android::base::ParseInt(::android::base::Trim(s), &v)) return fallback;
    return v;
}

// 沿用AOSP标准Rec.601权重将ARGB转换为0..255单通道亮度值。
uint32_t RgbToBrightness(int32_t color) {
    uint32_t c = static_cast<uint32_t>(color);
    return ((77 * ((c >> 16) & 0xff)) + (150 * ((c >> 8) & 0xff)) + (29 * (c & 0xff))) >> 8;
}

}  // namespace

class Lights : public BnLights {
  public:
    Lights() : mPath(FindBacklight()) {
        if (mPath.empty()) {
            LOG(ERROR) << "在 " << kBacklightDir << " 下没找到背光设备 —— 亮度将无法调节";
            return;
        }
        mMax = ReadInt(mPath + "/max_brightness", 255);
        if (mMax <= 0) mMax = 255;
        LOG(INFO) << "背光: " << mPath << "  max_brightness=" << mMax;
    }

    ::ndk::ScopedAStatus setLightState(int32_t id, const HwLightState& state) override {
        if (id != kBacklightId) {
            // 其余类型无对应硬件，返回成功以避免框架反复重试并刷日志。
            return ::ndk::ScopedAStatus::ok();
        }
        // 背光写入失败时仅记日志并始终返回ok()：LightsService.setLightUnchecked未捕获
        // ServiceSpecificException，在DisplayPowerState$PhotonicModulator线程抛出异常会
        // 导致system_server崩溃并触发软重启（亮灭屏过渡期可能出现瞬时-EIO）。
        if (mPath.empty()) {
            return ::ndk::ScopedAStatus::ok();  // 构造时已记录ERROR，此处不重复输出
        }

        uint32_t v = RgbToBrightness(state.color);          // 0..255
        // 线性映射到面板硬件刻度；感知亮度曲线由框架的brightness->nits映射负责。
        int out = static_cast<int>((static_cast<int64_t>(v) * mMax + 127) / 255);
        out = std::max(0, std::min(mMax, out));

        if (!::android::base::WriteStringToFile(std::to_string(out), mPath + "/brightness")) {
            const int err = errno;  // 提前保存errno，避免后续日志调用覆盖
            // 对连续失败做日志限流，保留首次失败的errno与目标亮度值（常见于面板/DSI下电期）。
            ++mFailStreak;
            if (mFailStreak == 1 || mFailStreak % kLogEvery == 0) {
                LOG(ERROR) << "写 " << mPath << "/brightness=" << out << " 失败: "
                           << strerror(err) << " (errno " << err << ")，连续第 " << mFailStreak
                           << " 次；上次成功写入的值 " << mLastOk
                           << "（EACCES 看 init 里的 chown；忽略本次，不向框架报错）";
            }
            return ::ndk::ScopedAStatus::ok();
        }
        if (mFailStreak > 0) {
            LOG(WARNING) << "背光写入恢复（此前连续失败 " << mFailStreak << " 次），当前值 " << out;
            mFailStreak = 0;
        }
        mLastOk = out;
        return ::ndk::ScopedAStatus::ok();
    }

    ::ndk::ScopedAStatus getLights(std::vector<HwLight>* lights) override {
        lights->clear();
        if (!mPath.empty()) {
            HwLight l;
            l.id = kBacklightId;
            l.ordinal = 0;
            l.type = LightType::BACKLIGHT;
            lights->push_back(l);
        }
        return ::ndk::ScopedAStatus::ok();
    }

  private:
    static constexpr int32_t kBacklightId = 0;
    static constexpr int kLogEvery = 100;
    const std::string mPath;
    int mMax = 255;
    // main()中线程池上限为0，仅由主线程单线程处理binder调用，无需加锁。
    int mFailStreak = 0;
    int mLastOk = -1;  // -1表示本次开机尚未写入成功
};

}  // namespace aidl::android::hardware::light

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(0);
    auto lights = ::ndk::SharedRefBase::make<aidl::android::hardware::light::Lights>();

    const std::string name =
            std::string(aidl::android::hardware::light::Lights::descriptor) + "/default";
    binder_status_t st = AServiceManager_addService(lights->asBinder().get(), name.c_str());
    if (st != STATUS_OK) {
        LOG(FATAL) << "注册 " << name << " 失败: " << st;
    }
    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;  // should not reach
}
