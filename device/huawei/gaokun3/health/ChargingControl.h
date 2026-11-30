/*
 * vendor.lineage.health IChargingControl（gaokun3），说明见ChargingControl.cpp。
 * 接口定义对应hardware/lineage/interfaces/health/aidl V2冻结版本。
 */
#pragma once

#include <aidl/vendor/lineage/health/BnChargingControl.h>
#include <aidl/vendor/lineage/health/ChargingLimitInfo.h>
#include <android/binder_auto_utils.h>
#include <android/binder_status.h>

#include <mutex>

namespace aidl::vendor::lineage::health {

struct ChargingControl : public BnChargingControl {
    ndk::ScopedAStatus getChargingEnabled(bool* _aidl_return) override;
    ndk::ScopedAStatus setChargingEnabled(bool enabled) override;
    ndk::ScopedAStatus setChargingDeadline(int64_t deadline) override;
    ndk::ScopedAStatus getSupportedMode(int* _aidl_return) override;
    ndk::ScopedAStatus getChargingDeadline(int64_t* _aidl_return) override;
    ndk::ScopedAStatus getChargingLimit(ChargingLimitInfo* _aidl_return) override;
    ndk::ScopedAStatus setChargingLimit(const ChargingLimitInfo& limit) override;

    binder_status_t dump(int fd, const char** args, uint32_t numArgs) override;

  private:
    // 串行化多步EC节点写入，避免get/dump读取到中间状态。
    std::mutex mLock;
};

}  // namespace aidl::vendor::lineage::health
