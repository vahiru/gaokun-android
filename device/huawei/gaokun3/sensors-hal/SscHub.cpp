/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "SscHub.h"

#include <android-base/logging.h>
#include <android-base/properties.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <string>
#include <vector>

#include "ssc-sensor-accelerometer.pb.h"

namespace gaokun3 {
namespace {
// 50Hz满足自动旋转与常规体感需求，SSC按实际能力返回采样率。
constexpr float kRateHz = 50.0f;
// The streaming ambient light sensor offers 1, 2, 5 and 10 Hz; 5 Hz is as fast
// as the framework's 200 ms minimum for the light sensor asks for.
constexpr float kLightRateHz = 5.0f;
// SNS_STD_SENSOR_ATTRID_STREAM_TYPE and its STREAMING value.
constexpr int32_t kAttrStreamType = 16;
constexpr int64_t kStreamTypeStreaming = 0;
// Once accel and gyro are found, how many more lookup rounds to give the
// ambient light sensor before going on without it.
constexpr int kLightExtraRounds = 5;
// hexagonrpcd启动后SSC约需20秒就绪，此处预留60秒余量。
constexpr int kServiceWaitMs = 60000;
// 全部流停用后排空socket在途上报，避免下次使能先读到旧样本（SSC约5Hz批量投递，500ms足够）。
constexpr int kDrainMs = 500;
// 缓存样本保鲜期：SSC约每200ms批量投递一次，2秒未刷新即判定断流并上报UNRELIABLE。
constexpr auto kStale = std::chrono::milliseconds(2000);
// 活跃流连续无读数达此时长时，先在同一会话上重新使能一次。
constexpr int kReEnableSec = 15;
// 活跃流连续无读数达此时长时，请求init触发外部恢复流程（见RequestRecovery）。
constexpr int kRecoverSec = 60;
// 会话建立后前30轮每2秒查询一次传感器（共60秒），之后降频至每10秒持续轮询。
constexpr int kFindFastRounds = 30;
// 触发etc/sscrecover.rc的属性；写入pid+递增序号以确保每次均为属性变更事件。
constexpr const char* kRecoverReqProp = "vendor.gaokun3.sscrecover.req";
}  // namespace

SscHub& SscHub::Get() {
    static SscHub instance;
    return instance;
}

void SscHub::EnsureStarted() {
    std::call_once(started_, [this]() {
        thread_ = std::thread([this]() { ReaderLoop(); });
    });
}

Sample SscHub::Fresh(const Sample& s, std::chrono::steady_clock::time_point at) {
    if (s.valid && std::chrono::steady_clock::now() - at > kStale) return Sample();
    return s;
}

Sample SscHub::Accel() {
    EnsureStarted();
    std::lock_guard<std::mutex> lk(m_);
    return Fresh(accel_, accel_at_);
}

Sample SscHub::Gyro() {
    EnsureStarted();
    std::lock_guard<std::mutex> lk(m_);
    return Fresh(gyro_, gyro_at_);
}

Sample SscHub::Light() {
    EnsureStarted();
    std::lock_guard<std::mutex> lk(m_);
    return Fresh(light_, light_at_);
}

void SscHub::RequestRecovery(const char* why) {
    // 仅设置属性触发外部恢复（恢复脚本会停止并重启本HAL进程）；限频与开关控制由脚本负责。
    static std::atomic_int seq{0};
    const std::string v = std::to_string(getpid()) + "-" + std::to_string(++seq);
    const bool ok = android::base::SetProperty(kRecoverReqProp, v);
    LOG(WARNING) << "SscHub: " << why << "，请 init 收拾传感器链（" << kRecoverReqProp << "=" << v
                 << (ok ? "）" : "，设置失败）");
}

void SscHub::SetAccelWanted(bool on) {
    EnsureStarted();
    {
        std::lock_guard<std::mutex> lk(m_);
        want_accel_ = on;
    }
    cv_.notify_all();
}

void SscHub::SetGyroWanted(bool on) {
    EnsureStarted();
    {
        std::lock_guard<std::mutex> lk(m_);
        want_gyro_ = on;
    }
    cv_.notify_all();
}

void SscHub::SetLightWanted(bool on) {
    EnsureStarted();
    {
        std::lock_guard<std::mutex> lk(m_);
        want_light_ = on;
    }
    cv_.notify_all();
}

// The tcs3701 driver registers two ambient_light sensors. The default one
// (on-change, the one registry default_sensors.ambient_light selects) is the
// driver's internal sensor: its set_client_request drops the request and the
// SEE framework then asserts in sns_stream_service.c (req_found), so
// sensor_process crashes and the whole SLPI restarts. The streaming one is the
// sensor that serves clients. Use only a provider that says it streams, and
// never enable the default one.
static bool FindStreamingLight(SscClient* client, SscUid* out, std::string* err) {
    std::vector<SscUid> all;
    if (!client->FindSensors("ambient_light", &all, err)) return false;
    for (const SscUid& uid : all) {
        int64_t type = -1;
        std::string e;
        if (client->GetIntAttribute(uid, kAttrStreamType, &type, &e) &&
            type == kStreamTypeStreaming) {
            *out = uid;
            return true;
        }
    }
    *err = "none of the " + std::to_string(all.size()) +
           " ambient_light providers streams";
    return false;
}

void SscHub::ReaderLoop() {
    while (!stop_) {
        SscClient client;
        std::string err;

        if (!client.Open(&err)) {
            LOG(ERROR) << "SscHub: 打开 SSC 失败: " << err;
            std::this_thread::sleep_for(std::chrono::seconds(5));
            continue;
        }
        if (!client.WaitForService(kServiceWaitMs, &err)) {
            LOG(ERROR) << "SscHub: SSC 未就绪: " << err;
            std::this_thread::sleep_for(std::chrono::seconds(5));
            continue;
        }
        LOG(INFO) << "SscHub: SSC 就绪，服务在 node " << client.service_node()
                  << " port " << client.service_port();

        // 物理传感器晚于registry注册，须在同一SscClient上重试等待其出现。
        // 禁止在进程内反复重建会话：残留客户端会破坏SSC枚举并需重启hexagonrpcd恢复。
        // 若60秒仍无任何传感器注册，通知init走外部恢复链并放慢轮询（SLPI自愈后需重启
        // hexagonrpcd，SEE才会重新注册传感器）。本设备无磁力计（mag）及rotv，
        // ambient_light仅接受流式提供者且最多额外等待kLightExtraRounds轮。
        SscUid accel_uid, gyro_uid, light_uid;
        bool has_accel = false, has_gyro = false, has_light = false;
        bool asked = false;
        int light_rounds = 0;
        for (int round = 0; !stop_; round++) {
            if (!has_accel) has_accel = client.FindSensor("accel", &accel_uid, &err);
            if (!has_gyro) has_gyro = client.FindSensor("gyro", &gyro_uid, &err);
            if (!has_light) has_light = FindStreamingLight(&client, &light_uid, &err);
            if (has_accel && has_gyro &&
                (has_light || ++light_rounds > kLightExtraRounds))
                break;
            // 至少找到accel或gyro之一即可开始服务；均缺失时继续等待。
            if ((has_accel || has_gyro) && round + 1 >= kFindFastRounds) break;
            if (round + 1 == kFindFastRounds && !asked) {
                RequestRecovery("等了 60 秒仍没有任何传感器注册");
                asked = true;
            }
            std::this_thread::sleep_for(
                    std::chrono::seconds(round + 1 < kFindFastRounds ? 2 : 10));
        }
        if (stop_) break;
        LOG(INFO) << "SscHub: accel=" << has_accel << " gyro=" << has_gyro
                  << " light=" << has_light;

        // 按订阅启停各传感器流，无订阅者时停用以允许SLPI休眠；启停均复用当前client。
        // on_*仅由本线程读写，记录SSC侧当前实际使能状态。
        bool on_accel = false, on_gyro = false, on_light = false;
        auto drain = [&client]() {
            const auto until = std::chrono::steady_clock::now() +
                               std::chrono::milliseconds(kDrainMs);
            while (std::chrono::steady_clock::now() < until) {
                std::vector<SscReport> junk;
                std::string ignore;
                client.ReadReports(&junk, 100, &ignore);
            }
        };

        // 活跃流连续无读数时：15秒先在当前client重新使能一次，60秒仍无数据则通过
        // RequestRecovery请求init重启整条链，不在进程内重建会话。
        // 仅在存在活跃流时计时；全部停用期间SLPI异常由etc/sscrecover.rc监听hexagonrpcd处理。
        int idle = 0;
        bool re_enabled = false;
        bool asked_recovery = false;
        while (!stop_) {
            bool want_accel, want_gyro, want_light;
            {
                std::lock_guard<std::mutex> lk(m_);
                want_accel = want_accel_ && has_accel;
                want_gyro = want_gyro_ && has_gyro;
                want_light = want_light_ && has_light;
                // 停用流时清空缓存样本，避免下次使能新数据到达前上报陈旧值（如残留角速度）。
                if (on_accel && !want_accel) accel_ = Sample();
                if (on_gyro && !want_gyro) gyro_ = Sample();
                if (on_light && !want_light) light_ = Sample();
            }
            const bool was_on = on_accel || on_gyro || on_light;
            if (want_accel != on_accel) {
                const bool ok = want_accel
                        ? client.EnableContinuous(accel_uid, kRateHz, &err)
                        : client.Disable(accel_uid, &err);
                LOG(INFO) << "SscHub: accel " << (want_accel ? "使能" : "停用")
                          << (ok ? "" : " 失败: " + err);
                on_accel = want_accel;
                idle = 0;
                re_enabled = false;
                asked_recovery = false;
            }
            if (want_gyro != on_gyro) {
                const bool ok = want_gyro
                        ? client.EnableContinuous(gyro_uid, kRateHz, &err)
                        : client.Disable(gyro_uid, &err);
                LOG(INFO) << "SscHub: gyro " << (want_gyro ? "使能" : "停用")
                          << (ok ? "" : " 失败: " + err);
                on_gyro = want_gyro;
                idle = 0;
                re_enabled = false;
                asked_recovery = false;
            }
            if (want_light != on_light) {
                const bool ok = want_light
                        ? client.EnableContinuous(light_uid, kLightRateHz, &err)
                        : client.Disable(light_uid, &err);
                LOG(INFO) << "SscHub: light " << (want_light ? "使能" : "停用")
                          << (ok ? "" : " 失败: " + err);
                on_light = want_light;
                idle = 0;
                re_enabled = false;
                asked_recovery = false;
            }

            // 无活跃订阅时排空在途上报后阻塞等待，不计空转超时。
            if (!on_accel && !on_gyro && !on_light) {
                if (was_on) drain();
                idle = 0;
                re_enabled = false;
                asked_recovery = false;
                std::unique_lock<std::mutex> lk(m_);
                cv_.wait(lk, [&]() {
                    return stop_ || (want_accel_ && has_accel) ||
                           (want_gyro_ && has_gyro) || (want_light_ && has_light);
                });
                continue;
            }

            std::vector<SscReport> reports;
            std::string ignore;
            if (!client.ReadReports(&reports, 1000, &ignore)) {
                if (++idle == kReEnableSec && !re_enabled) {
                    LOG(WARNING) << "SscHub: 15 秒无读数，在同一会话上重新使能";
                    if (on_accel) client.EnableContinuous(accel_uid, kRateHz, &err);
                    if (on_gyro) client.EnableContinuous(gyro_uid, kRateHz, &err);
                    if (on_light) client.EnableContinuous(light_uid, kLightRateHz, &err);
                    re_enabled = true;
                    continue;
                }
                if (idle >= kRecoverSec && !asked_recovery) {
                    RequestRecovery("流开着却 60 秒没有读数");
                    asked_recovery = true;
                }
                continue;
            }
            idle = 0;
            re_enabled = false;
            asked_recovery = false;
            for (size_t i = 0; i < reports.size(); i++) {
                const SscReport& r = reports[i];
                if (r.msg_id != kMsgReportMeasurement) continue;
                // sns_std_sensor_event: the motion sensors carry x, y, z;
                // the light sensor carries lux and colour temperature.
                SscAccelerometerResponse m;
                if (!m.ParseFromString(r.payload)) continue;
                const bool is_light = on_light && r.uid_low == light_uid.low() &&
                                      r.uid_high == light_uid.high();
                if (m.acceleration_size() < (is_light ? 1 : 3)) continue;

                Sample s;
                for (int k = 0; k < m.acceleration_size() && k < 3; k++)
                    s.v[k] = m.acceleration(k);
                s.accuracy = m.accuracy();
                s.valid = true;

                // 仅更新仍处于使能状态的传感器缓存，忽略刚停用流的在途上报。
                std::lock_guard<std::mutex> lk(m_);
                if (on_accel && r.uid_low == accel_uid.low() &&
                    r.uid_high == accel_uid.high()) {
                    accel_ = s;
                    accel_at_ = std::chrono::steady_clock::now();
                } else if (on_gyro && r.uid_low == gyro_uid.low() &&
                           r.uid_high == gyro_uid.high()) {
                    gyro_ = s;
                    gyro_at_ = std::chrono::steady_clock::now();
                } else if (is_light) {
                    light_ = s;
                    light_at_ = std::chrono::steady_clock::now();
                }
            }
        }
        // 仅在stop_置位退出时执行清理。
        if (on_accel) client.Disable(accel_uid, &err);
        if (on_gyro) client.Disable(gyro_uid, &err);
        if (on_light) client.Disable(light_uid, &err);
    }
}

}  // namespace gaokun3
