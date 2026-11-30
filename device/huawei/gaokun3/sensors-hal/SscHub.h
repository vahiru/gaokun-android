/*
 * SscHub：sensors HAL与SLPI之间的唯一通道。
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * 整个SSC会话由单个后台线程独占（SscClient维护txn计数器且FindSensor内部阻塞接收），
 * HAL各传感器的readEventPayload仅读取缓存样本，不直接访问socket。
 * 本设备无AP侧传感器驱动，全部传感器运行于SLPI DSP（详见docs/dev/sensors-ssc-protocol.md）。
 */
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "ssc_client.h"

namespace gaokun3 {

struct Sample {
    float v[3] = {0.f, 0.f, 0.f};
    int accuracy = 0;   // 0=不可信，3=最高
    bool valid = false;
};

class SscHub {
  public:
    static SscHub& Get();

    // 获取最新缓存样本；首次调用时启动后台线程。
    // 无有效数据或SSC侧停用期间返回valid=false，由上层上报UNRELIABLE。
    Sample Accel();
    Sample Gyro();
    // Ambient light: v[0] = lux, v[1] = colour temperature (K).
    Sample Light();

    // 由Sensor::activate调用以更新订阅意向，由读线程在同一SscClient上执行
    // EnableContinuous/Disable；无订阅者时停用流以允许SLPI进入休眠。
    void SetAccelWanted(bool on);
    void SetGyroWanted(bool on);
    void SetLightWanted(bool on);

  private:
    SscHub() = default;
    void EnsureStarted();
    void ReaderLoop();
    // 通知init通过etc/sscrecover.rc重启整条传感器链（停HAL、重启hexagonrpcd、启HAL），
    // 会话异常时不在进程内重建会话，避免遗留客户端破坏SSC枚举。
    void RequestRecovery(const char* why);
    // 超过保鲜期未刷新的缓存样本视为无效，避免SLPI异常后持续上报陈旧值。
    static Sample Fresh(const Sample& s, std::chrono::steady_clock::time_point at);

    std::once_flag started_;
    std::thread thread_;
    std::atomic_bool stop_{false};

    std::mutex m_;
    std::condition_variable cv_;   // want_*变化时唤醒空闲的读线程
    bool want_accel_ = false;      // 以下状态与缓存均由m_保护
    bool want_gyro_ = false;
    bool want_light_ = false;
    Sample accel_;
    Sample gyro_;
    Sample light_;
    std::chrono::steady_clock::time_point accel_at_;   // 对应样本的最近写入时间
    std::chrono::steady_clock::time_point gyro_at_;
    std::chrono::steady_clock::time_point light_at_;
};

}  // namespace gaokun3
