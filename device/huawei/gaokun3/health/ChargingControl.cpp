/*
 * vendor.lineage.health IChargingControl（gaokun3）。
 *
 * 仅声明LIMIT模式，对接LineageOS充电控制（ChargingControlController -> Limit）：
 *   - 禁用或拔电时框架调用setChargingLimit({0, 100})；
 *   - 启用时框架按目标上限与回充余量（config_chargingControlBatteryRechargeMargin）
 *     调用setChargingLimit({min, max})，并先经getChargingLimit()查重。
 *
 * 未使用通用实现的原因：huawei-gaokun-battery驱动导出4个节点（起止阈值、
 * battery_adaptive_charge、smart_charge_delay），且EC仅在battery_adaptive_charge=1时
 * 生效（关机并断电后EC不保留设置）：
 *   - 设限：按smart_charge_delay=0 -> end -> start -> battery_adaptive_charge=1顺序写入并读回校验；
 *   - 解除（max>=100）：仅写battery_adaptive_charge=0；
 *   - 读取：使能位为0时返回{0, 100}，否则返回起止阈值。
 * EC约束：end!=0、start<=end<=100，且驱动中start==end不可靠，因此强制start<end；
 * 先写end再写start以避免驱动自动顶高end。
 *
 * 进程启动时不探测EC节点（class hal可能早于vendor on boot的chown启动），每次调用按需开关节点，
 * 相同值跳过写入。
 */
#define LOG_TAG "gaokun3-health"

#include "ChargingControl.h"

#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/parseint.h>
#include <android-base/strings.h>

#include <aidl/vendor/lineage/health/ChargingControlSupportedMode.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

namespace aidl::vendor::lineage::health {

namespace {

constexpr char kBatDir[] = "/sys/class/power_supply/gaokun-ec-battery/";

std::string Node(const char* name) {
    return std::string(kBatDir) + name;
}

const std::string kStart = Node("charge_control_start_threshold");
const std::string kEnd = Node("charge_control_end_threshold");
const std::string kEnable = Node("battery_adaptive_charge");
const std::string kDelay = Node("smart_charge_delay");

bool ReadInt(const std::string& path, int* out) {
    std::string s;
    if (!::android::base::ReadFileToString(path, &s, /*follow_symlinks=*/true)) {
        PLOG(ERROR) << "读 " << path << " 失败";
        return false;
    }
    s = ::android::base::Trim(s);
    if (!::android::base::ParseInt(s, out)) {
        LOG(ERROR) << path << " 的内容不是整数: '" << s << "'";
        return false;
    }
    return true;
}

bool WriteInt(const std::string& path, int v) {
    if (!::android::base::WriteStringToFile(std::to_string(v), path, /*follow_symlinks=*/true)) {
        // libbase在失败路径上会保留原始errno，且对sysfs节点尝试unlink无副作用。
        PLOG(ERROR) << "写 " << path << " = " << v << " 失败";
        return false;
    }
    return true;
}

ndk::ScopedAStatus Unsupported() {
    return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ndk::ScopedAStatus IllegalState() {
    return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
}

}  // namespace

ndk::ScopedAStatus ChargingControl::getChargingEnabled(bool* /* _aidl_return */) {
    return Unsupported();
}

ndk::ScopedAStatus ChargingControl::setChargingEnabled(bool /* enabled */) {
    return Unsupported();
}

ndk::ScopedAStatus ChargingControl::setChargingDeadline(int64_t /* deadline */) {
    return Unsupported();
}

ndk::ScopedAStatus ChargingControl::getChargingDeadline(int64_t* /* _aidl_return */) {
    return Unsupported();
}

ndk::ScopedAStatus ChargingControl::getSupportedMode(int* _aidl_return) {
    // 仅声明LIMIT：EC不支持即时停充（TOGGLE）及旁路供电（BYPASS），不声明BYPASS以便框架保留回充余量。
    *_aidl_return = static_cast<int>(ChargingControlSupportedMode::LIMIT);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus ChargingControl::getChargingLimit(ChargingLimitInfo* _aidl_return) {
    std::lock_guard<std::mutex> lock(mLock);
    int enabled = 0;
    if (!ReadInt(kEnable, &enabled)) return IllegalState();
    if (enabled == 0) {
        _aidl_return->min = 0;
        _aidl_return->max = 100;
        return ndk::ScopedAStatus::ok();
    }
    int start = 0, end = 0;
    if (!ReadInt(kStart, &start) || !ReadInt(kEnd, &end)) return IllegalState();
    _aidl_return->min = start;
    _aidl_return->max = end;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus ChargingControl::setChargingLimit(const ChargingLimitInfo& limit) {
    std::lock_guard<std::mutex> lock(mLock);
    int enabled = 0;
    if (!ReadInt(kEnable, &enabled)) return IllegalState();

    // 框架reset时传入{0, 100}以解除充电上限。
    if (limit.max >= 100) {
        if (enabled != 0) {
            LOG(INFO) << "解除充电上限（battery_adaptive_charge 1 → 0）";
            if (!WriteInt(kEnable, 0)) return IllegalState();
        }
        return ndk::ScopedAStatus::ok();
    }

    // EC要求end在[1, 100]、start<=end且start==end不可靠，钳位至end∈[1, 99]、start∈[0, end-1]。
    const int end = std::clamp(limit.max, 1, 99);
    const int start = std::clamp(limit.min, 0, end - 1);
    if (end != limit.max || start != limit.min) {
        LOG(WARNING) << "请求 {" << limit.min << ", " << limit.max << "} 超出 EC 能接受的范围，改为 {"
                     << start << ", " << end << "}";
    }

    int curStart = -1, curEnd = -1, curDelay = -1;
    // 读取失败非致命，继续执行写入。
    ReadInt(kStart, &curStart);
    ReadInt(kEnd, &curEnd);
    ReadInt(kDelay, &curDelay);

    // smart_charge_delay=0对应NO_DELAY_MODE，插入电源后立即生效。
    if (curDelay != 0 && !WriteInt(kDelay, 0)) return IllegalState();
    if (curEnd != end && !WriteInt(kEnd, end)) return IllegalState();
    if (curStart != start && !WriteInt(kStart, start)) return IllegalState();
    if (enabled != 1 && !WriteInt(kEnable, 1)) return IllegalState();

    // 读回校验：驱动可能调整单侧阈值，EC也可能拒绝写入。
    int gotStart = -1, gotEnd = -1, gotEnable = -1;
    if (!ReadInt(kStart, &gotStart) || !ReadInt(kEnd, &gotEnd) || !ReadInt(kEnable, &gotEnable) ||
        gotStart != start || gotEnd != end || gotEnable != 1) {
        LOG(ERROR) << "设充电上限后读回不一致：请求 {" << start << ", " << end << ", 使能 1}，读回 {"
                   << gotStart << ", " << gotEnd << ", 使能 " << gotEnable << "}";
        return IllegalState();
    }
    LOG(INFO) << "充电上限 = " << start << "–" << end << "%";
    return ndk::ScopedAStatus::ok();
}

binder_status_t ChargingControl::dump(int fd, const char** /* args */, uint32_t /* numArgs */) {
    std::lock_guard<std::mutex> lock(mLock);
    int s = -1, e = -1, en = -1, d = -1;
    ReadInt(kStart, &s);
    ReadInt(kEnd, &e);
    ReadInt(kEnable, &en);
    ReadInt(kDelay, &d);
    dprintf(fd, "gaokun3 charging control (EC smart charge), mode LIMIT\n");
    dprintf(fd, "  %s = %d\n", kEnable.c_str(), en);
    dprintf(fd, "  %s = %d\n", kStart.c_str(), s);
    dprintf(fd, "  %s = %d\n", kEnd.c_str(), e);
    dprintf(fd, "  %s = %d\n", kDelay.c_str(), d);
    return STATUS_OK;
}

}  // namespace aidl::vendor::lineage::health
