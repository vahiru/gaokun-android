/*
 * Copyright (C) 2022 The Android Open Source Project
 * Copyright 2026 The gaokun-android contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * Based on hardware/interfaces/boot/aidl/default/main.cpp. The AIDL *instance*
 * name must stay "default" even though the service binary is named .gaokun3 —
 * that is the name the framework looks up.
 */

#include "BootControl.h"
#include "Gk3Boot.h"

#include <unistd.h>

#include <string>

#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

using aidl::android::hardware::boot::BootControl;
using aidl::android::hardware::boot::IBootControl;

// libboot_control通过stat()探测misc同目录下的boot_a..boot_d来确定槽位数；
// 未找到有效boot分区时会退回kMaxNumSlots=4，导致update_engine异常切槽。
// 本设备使用真实boot_a/boot_b分区，main()中校验槽位数为2以确认探测正常。

int main(int argc, char* argv[]) {
    android::base::InitLogging(argv, android::base::KernelLogger);

    // 由on shutdown触发器调用以写入clean_poweroff标记，不注册binder服务也不启动后台线程。
    if (argc > 1 && std::string(argv[1]) == "--gk3-mark-poweroff") return gaokun3::MarkPoweroffMain();

    ABinderProcess_setThreadPoolMaxThreadCount(0);
    std::shared_ptr<IBootControl> service = ndk::SharedRefBase::make<BootControl>();

    int32_t slots = 0;
    if (service->getNumberSlots(&slots).isOk() && slots != 2) {
        LOG(ERROR) << "boot control reports " << slots << " slots, expected 2. "
                   << "libboot_control counts slots by stat()ing boot_a..boot_d next to misc, "
                   << "so this means boot_a/boot_b are missing or the bootloader_control block in "
                   << "misc is stale; zero the first 4 KiB of /dev/block/by-name/misc and reboot "
                   << "to let it re-initialise.";
    }

    const std::string instance = std::string(BootControl::descriptor) + "/default";
    auto status = AServiceManager_addService(service->asBinder().get(), instance.c_str());
    CHECK_EQ(status, STATUS_OK) << "Failed to add service " << instance << " " << status;
    LOG(INFO) << "IBootControl AIDL service running with " << slots << " slots";

    // 在服务注册后启动gk3boot后台线程，避免阻塞update_verifier等早期HAL调用方。
    gaokun3::StartBootCompletedWorker();

    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;  // should not reach
}
