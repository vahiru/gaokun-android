/*
 * vendor.lineage.health-service.gaokun3：仅注册IChargingControl/default。
 * 参照hardware/lineage/interfaces/health/aidl/default/service.cpp实现，
 * 省略IFastCharge（本设备无快充档位节点，不声明以使FastChargeController识别为不支持）。
 */
#define LOG_TAG "gaokun3-health"

#include "ChargingControl.h"

#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include <cstdlib>
#include <string>

using ::aidl::vendor::lineage::health::ChargingControl;

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(0);
    std::shared_ptr<ChargingControl> cc = ndk::SharedRefBase::make<ChargingControl>();

    const std::string instance = std::string() + ChargingControl::descriptor + "/default";
    binder_status_t status = AServiceManager_addService(cc->asBinder().get(), instance.c_str());
    CHECK_EQ(status, STATUS_OK) << "注册 " << instance << " 失败";

    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;  // should not reach
}
