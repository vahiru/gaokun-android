/*
 * gaokun3-ssc-test：从Android用户态直接读取SLPI传感器数据。
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * 用于独立验证SUID查找、使能与测量解码，不依赖AIDL与SensorService。
 * 前提：hexagonrpcd正在运行（提供QRTR服务400）：
 *   /vendor/bin/hexagonrpcd -f /dev/fastrpc-sdsp -d sdsp -s -R /vendor/etc/hexagonrpcd-root
 *
 * 用法：
 *   gaokun3-ssc-test                     读取加速度计10Hz、10秒
 *   gaokun3-ssc-test accel 20 5          指定data_type、采样率与秒数
 *   gaokun3-ssc-test gyro
 *   gaokun3-ssc-test ambient_light 5 10  使用连续上报的环境光提供者
 *   gaokun3-ssc-test accel 50 20 toggle  同会话循环开关：50Hz、20轮（第3参数为轮数）
 *
 * 非toggle模式会列出该data_type的全部UID及其属性以区分物理芯片与虚拟传感器。
 * toggle模式仅接受accel/gyro（不与onchange组合），在同一SscClient上循环执行
 * EnableContinuous/Disable并核验结束后SSC枚举状态。
 * 退出码：0通过；1初始化/参数/使能失败；2非toggle模式无读数；
 *        3 toggle某轮无读数；4 toggle结束后SSC枚举异常。
 * 可用data_type参见docs/dev/sensors-ssc-protocol.md。
 *
 * ambient_light说明：tcs3701注册了两个提供者，默认的on-change实例为驱动内部传感器，
 * 使能会触发SLPI sensor_process在sns_stream_service.c中断言并导致SLPI重启。
 * 本工具按请求匹配流类型并拒绝ambient_light使用onchange。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <string>
#include <vector>

#include "ssc_client.h"
#include "ssc-sensor-accelerometer.pb.h"

using gaokun3::SscClient;
using gaokun3::SscReport;

// 接收属性应答（msg_id=128）并打印各属性的字符串与数值，最多等待3秒。
static void PrintAttributes(SscClient* client, const SscUid& uid) {
    for (int t = 0; t < 3; t++) {
        std::vector<SscReport> reports;
        std::string ignore;
        if (!client->ReadReports(&reports, 1000, &ignore)) continue;
        for (size_t i = 0; i < reports.size(); i++) {
            const SscReport& r = reports[i];
            if (r.msg_id != gaokun3::kMsgResponseGetAttributes) continue;
            if (r.uid_low != uid.low() || r.uid_high != uid.high()) continue;
            SscAttrResponse resp;
            if (!resp.ParseFromString(r.payload)) {
                printf("      （属性应答解析失败，%zu 字节）\n", r.payload.size());
                return;
            }
            for (int a = 0; a < resp.attr_size(); a++) {
                const SscAttr& at = resp.attr(a);
                printf("      attr %d:", at.id());
                for (int v = 0; v < at.value_array().v_size(); v++) {
                    const SscAttrValue& x = at.value_array().v(v);
                    if (x.has_s()) printf(" \"%s\"", x.s().c_str());
                    if (x.has_i()) printf(" %lld", static_cast<long long>(x.i()));
                    if (x.has_f()) printf(" %g", x.f());
                    if (x.has_b()) printf(" %s", x.b() ? "true" : "false");
                    if (x.has_a()) printf(" [数组 %d]", x.a().element_size());
                }
                printf("\n");
            }
            return;
        }
    }
    printf("      （3 秒内没收到属性应答）\n");
}

static int64_t NowMs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

// toggle模式：在同一SscClient上反复执行EnableContinuous/Disable，
// 模拟sensors-hal/SscHub.cpp的按订阅启停路径（单次FindSensor复用UID，
// Disable失败仅警告，停用后统计超过HAL drain窗口kHalDrainMs的迟到上报）。
namespace {
constexpr int kToggleOnMs = 2000;    // 每轮使能后采集窗口
constexpr int kToggleOffMs = 2000;   // 每轮停用后静默窗口
constexpr int kHalDrainMs = 500;     // 对应SscHub.cpp的kDrainMs

struct WindowStats {
    int meas = 0;          // 本UID测量（1025）条数
    int meas_late = 0;     // 窗口开始kHalDrainMs之后到达的测量条数
    int other = 0;         // 其它msg_id或其它UID消息数
    bool have_first = false;
    float first[3] = {0.f, 0.f, 0.f};
    int first_accuracy = 0;
};

// 在window_ms内循环调用ReadReports，按UID统计测量条数。
// 单次ReadReports超时不超过窗口剩余时间，避免窗口超时拉长。
void CollectWindow(SscClient* client, const SscUid& uid, int window_ms,
                   WindowStats* st) {
    const int64_t start = NowMs();
    const int64_t deadline = start + window_ms;
    for (int64_t now = start; now < deadline; now = NowMs()) {
        int64_t left = deadline - now;
        if (left > 1000) left = 1000;
        std::vector<SscReport> reports;
        std::string ignore;
        if (!client->ReadReports(&reports, static_cast<int>(left), &ignore)) continue;
        const bool late = (NowMs() - start) >= kHalDrainMs;
        for (size_t i = 0; i < reports.size(); i++) {
            const SscReport& r = reports[i];
            if (r.msg_id != gaokun3::kMsgReportMeasurement ||
                r.uid_low != uid.low() || r.uid_high != uid.high()) {
                st->other++;
                continue;
            }
            st->meas++;
            if (late) st->meas_late++;
            if (st->have_first) continue;
            SscAccelerometerResponse m;
            if (m.ParseFromString(r.payload) && m.acceleration_size() >= 3) {
                st->first[0] = m.acceleration(0);
                st->first[1] = m.acceleration(1);
                st->first[2] = m.acceleration(2);
                st->first_accuracy = m.accuracy();
                st->have_first = true;
            }
        }
    }
}

int RunToggle(const std::string& data_type, float rate_hz, int rounds) {
    SscClient client;
    std::string err;

    if (!client.Open(&err)) {
        fprintf(stderr, "打开失败: %s\n", err.c_str());
        return 1;
    }
    printf("SSC 服务 400 在 node %u port %u\n", client.service_node(),
           client.service_port());
    printf("等 SSC 就绪（最多 40 秒，刚重启过 hexagonrpcd 时确实要等）…\n");
    if (!client.WaitForService(40000, &err)) {
        fprintf(stderr, "SSC 没就绪: %s\n", err.c_str());
        return 1;
    }

    // 与SscHub一致：在同一client上每2秒查询一次，最多30次。
    SscUid uid;
    bool found = false;
    for (int t = 0; t < 30 && !found; t++) {
        found = client.FindSensor(data_type, &uid, &err);
        if (!found) sleep(2);
    }
    if (!found) {
        fprintf(stderr, "60 秒内找不到传感器 %s: %s\n", data_type.c_str(),
                err.c_str());
        return 1;
    }
    printf("传感器 %s 的 UID = %016llx%016llx\n", data_type.c_str(),
           static_cast<unsigned long long>(uid.high()),
           static_cast<unsigned long long>(uid.low()));
    printf("toggle：%.1f Hz，%d 轮；每轮 使能收 %d ms → 停用静默 %d ms，"
           "全程同一个 client、同一个 UID\n",
           rate_hz, rounds, kToggleOnMs, kToggleOffMs);

    int total_meas = 0, min_meas = -1, max_meas = 0;
    int total_resid = 0, total_resid_late = 0;
    for (int n = 1; n <= rounds; n++) {
        if (!client.EnableContinuous(uid, rate_hz, &err)) {
            fprintf(stderr, "第 %d 轮：使能失败: %s\n", n, err.c_str());
            return 1;
        }
        WindowStats on;
        CollectWindow(&client, uid, kToggleOnMs, &on);

        if (!client.Disable(uid, &err))
            fprintf(stderr, "第 %d 轮：停用请求发送失败（照 HAL 继续）: %s\n", n,
                    err.c_str());

        if (on.meas == 0) {
            printf("第 %d 轮：测量 0 条（其它消息 %d 条）\n", n, on.other);
            fprintf(stderr,
                    "第 %d 轮 %d ms 内一条测量都没有 —— 同会话开关【不】无害，"
                    "停止。\n恢复：重启 hexagonrpcd 再等约 20 秒（见 ssc/README.md "
                    "的 toggle 一节）。\n",
                    n, kToggleOnMs);
            return 3;
        }

        WindowStats off;
        CollectWindow(&client, uid, kToggleOffMs, &off);

        printf("第 %d 轮：测量 %d 条，停用后残留 %d 条", n, on.meas, off.meas);
        if (off.meas > 0) printf("（其中 %d ms 后 %d 条）", kHalDrainMs, off.meas_late);
        if (on.have_first) {
            printf("  首条 X=%9.6f Y=%9.6f Z=%9.6f accuracy=%d", on.first[0],
                   on.first[1], on.first[2], on.first_accuracy);
        } else {
            printf("  首条解析失败");
        }
        if (on.other > 0 || off.other > 0)
            printf("  其它消息 %d / %d", on.other, off.other);
        printf("\n");
        fflush(stdout);

        total_meas += on.meas;
        if (min_meas < 0 || on.meas < min_meas) min_meas = on.meas;
        if (on.meas > max_meas) max_meas = on.meas;
        total_resid += off.meas;
        total_resid_late += off.meas_late;
    }

    // 全部轮次结束后在同一会话上重新查询以验证SSC枚举未损坏（仅用于测试核验，HAL本身不执行此步）。
    SscUid again;
    const bool enum_ok = client.FindSensor(data_type, &again, &err);

    printf("\n汇总：%d 轮全部有读数；每轮测量 %d–%d 条、共 %d 条；"
           "停用后残留共 %d 条（其中 %d ms 后 %d 条）\n",
           rounds, min_meas, max_meas, total_meas, total_resid, kHalDrainMs,
           total_resid_late);
    if (!enum_ok) {
        fprintf(stderr, "结束后再查 %s 失败: %s —— SSC 枚举坏了\n",
                data_type.c_str(), err.c_str());
        return 4;
    }
    if (again.low() != uid.low() || again.high() != uid.high())
        printf("⚠️ 结束后查到的 UID 与开头不同: %016llx%016llx\n",
               static_cast<unsigned long long>(again.high()),
               static_cast<unsigned long long>(again.low()));
    printf("结束后 SSC 枚举正常（%s 仍可查到）\n", data_type.c_str());
    if (total_resid_late > 0)
        printf("注意：有 %d 条测量在停用 %d ms 后才到 —— HAL 停用后只读 %d ms，"
               "这些会在下次使能时被当成新样本（见 RunToggle 上方注释）\n",
               total_resid_late, kHalDrainMs, kHalDrainMs);
    // 静止平放时accel的Z轴约为9.8m/s²，gyro各轴接近0。
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
    const std::string data_type = (argc > 1) ? argv[1] : "accel";
    const float rate_hz = (argc > 2) ? strtof(argv[2], nullptr) : 10.0f;
    const int seconds = (argc > 3) ? atoi(argv[3]) : 10;   // toggle模式下表示轮数
    const std::string mode = (argc > 4) ? argv[4] : "";

    if (!mode.empty() && mode != "onchange" && mode != "toggle") {
        fprintf(stderr, "第 4 个参数只认 onchange 或 toggle，收到 \"%s\"\n",
                mode.c_str());
        return 1;
    }
    if (argc > 5) {
        fprintf(stderr, "参数太多：toggle 不与 onchange 组合，第 4 个参数只能二选一\n");
        return 1;
    }
    if (mode == "toggle") {
        // Toggle mode enables the default provider (FindSensor), which for
        // ambient_light is the one that crashes the SLPI (see the file header).
        if (data_type != "accel" && data_type != "gyro") {
            fprintf(stderr, "toggle 模式只接受 accel / gyro（收到 %s）。"
                            "ambient_light 尤其不行：默认的那个光感一使能 SLPI 就崩溃\n",
                    data_type.c_str());
            return 1;
        }
        if (seconds < 1 || rate_hz <= 0.f) {
            fprintf(stderr, "toggle 模式要求 采样率 > 0、轮数 ≥ 1\n");
            return 1;
        }
        return RunToggle(data_type, rate_hz, seconds);
    }

    SscClient client;
    std::string err;

    if (!client.Open(&err)) {
        fprintf(stderr, "打开失败: %s\n", err.c_str());
        return 1;
    }
    printf("SSC 服务 400 在 node %u port %u\n", client.service_node(),
           client.service_port());

    // hexagonrpcd启动后SSC约需20秒就绪，此处预留40秒超时。
    printf("等 SSC 就绪（最多 40 秒，刚重启过 hexagonrpcd 时确实要等）…\n");
    if (!client.WaitForService(40000, &err)) {
        fprintf(stderr, "SSC 没就绪: %s\n", err.c_str());
        return 1;
    }
    printf("SSC 已就绪\n");

    std::vector<SscUid> uids;
    if (!client.FindSensors(data_type, &uids, &err)) {
        fprintf(stderr, "找不到传感器 %s: %s\n", data_type.c_str(), err.c_str());
        return 1;
    }
    printf("data_type=%s 共 %zu 个提供者\n", data_type.c_str(), uids.size());
    for (size_t k = 0; k < uids.size(); k++) {
        printf("  [%zu] UID = %016llx%016llx\n", k,
               static_cast<unsigned long long>(uids[k].high()),
               static_cast<unsigned long long>(uids[k].low()));
        if (client.RequestAttributes(uids[k], &err)) PrintAttributes(&client, uids[k]);
    }
    const bool on_change = (mode == "onchange");
    if (on_change && data_type == "ambient_light") {
        fprintf(stderr, "ambient_light 不能用 onchange：变化时上报的那个光感一使能 SLPI 就崩溃，"
                        "用连续上报（去掉 onchange）\n");
        return 1;
    }
    // Several providers can share a data_type (ambient_light has two); use the
    // first whose stream type (attribute 16) fits the request: 0 (streaming)
    // for 513, 1 (on-change) for 514.
    SscUid uid = uids[0];
    for (const SscUid& u : uids) {
        int64_t type = -1;
        std::string e;
        if (client.GetIntAttribute(u, 16, &type, &e) && type == (on_change ? 1 : 0)) {
            uid = u;
            break;
        }
    }
    printf("传感器 %s 的 UID = %016llx%016llx\n", data_type.c_str(),
           static_cast<unsigned long long>(uid.high()),
           static_cast<unsigned long long>(uid.low()));
    const bool ok = on_change ? client.EnableOnChange(uid, rate_hz, &err)
                              : client.EnableContinuous(uid, rate_hz, &err);
    if (!ok) {
        fprintf(stderr, "使能失败: %s\n", err.c_str());
        return 1;
    }
    printf("已请求 %.1f Hz %s上报，收 %d 秒\n", rate_hz,
           on_change ? "变化时（514）" : "连续（513）", seconds);

    const int64_t deadline = NowMs() + seconds * 1000;
    int n_meas = 0, n_other = 0;
    while (NowMs() < deadline) {
        std::vector<SscReport> reports;
        std::string ignore;
        if (!client.ReadReports(&reports, 1000, &ignore)) continue;
        for (size_t i = 0; i < reports.size(); i++) {
            const SscReport& r = reports[i];
            if (r.msg_id != gaokun3::kMsgReportMeasurement) {
                n_other++;
                printf("  [其它消息] msg_id=%u  %zu 字节:", r.msg_id,
                       r.payload.size());
                // 以十六进制输出前32字节原始载荷。
                for (size_t j = 0; j < r.payload.size() && j < 32; j++)
                    printf(" %02x", static_cast<unsigned char>(r.payload[j]));
                printf("\n");
                continue;
            }
            n_meas++;
            if (data_type == "accel" || data_type == "gyro" ||
                data_type == "mag") {
                // 三类运动传感器载荷布局相同：repeated float与accuracy。
                SscAccelerometerResponse m;
                if (!m.ParseFromString(r.payload)) {
                    printf("  [解析失败，%zu 字节]\n", r.payload.size());
                    continue;
                }
                if (m.acceleration_size() >= 3) {
                    printf("  X=%9.6f Y=%9.6f Z=%9.6f  accuracy=%d\n",
                           m.acceleration(0), m.acceleration(1),
                           m.acceleration(2), m.accuracy());
                } else {
                    printf("  [只有 %d 个分量]\n", m.acceleration_size());
                }
            } else {
                // 其它传感器事件同样采用repeated float（字段1）+accuracy（环境光第0项为lux），原样打印。
                SscAccelerometerResponse m;
                if (!m.ParseFromString(r.payload)) {
                    printf("  msg_id=%u  %zu 字节（解析失败）\n", r.msg_id,
                           r.payload.size());
                    continue;
                }
                printf("  data[%d] =", m.acceleration_size());
                for (int j = 0; j < m.acceleration_size(); j++)
                    printf(" %.3f", m.acceleration(j));
                printf("  accuracy=%d\n", m.accuracy());
            }
        }
    }

    client.Disable(uid, &err);
    printf("\n共 %d 条测量、%d 条其它消息\n", n_meas, n_other);
    if (n_meas == 0) {
        fprintf(stderr,
                "一条读数都没有。排查顺序：\n"
                "  1) gaokun3-qrtr-lookup 400 —— 服务还在吗\n"
                "  2) hexagonrpcd 的日志里 DSP 还在请求文件吗\n"
                "  3) 之前是不是试过 ambient_light？它会污染整个会话，"
                "重启 hexagonrpcd 再等 20 秒\n");
        return 2;
    }
    // 静止平放时加速度计Z轴应接近9.8m/s²。
    return 0;
}
