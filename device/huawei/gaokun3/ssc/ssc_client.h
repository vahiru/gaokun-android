/*
 * SscClient：轻量化SSC客户端（QMI over QRTR+protobuf）。
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * libssc依赖GLib/qmi-glib/libprotobuf-c，无法直接引入Android，因此按协议规格独立实现
 * （详见docs/dev/sensors-ssc-protocol.md）。本类使用源自libssc的.proto文件，遵循GPL-3.0。
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "ssc-common.pb.h"

namespace gaokun3 {

// protobuf层消息ID（libssc/src/libssc-sensor*-private.h）
enum : uint32_t {
    kMsgRequestGetAttributes = 1,
    kMsgRequestDisableReport = 10,
    kMsgResponseGetAttributes = 128,
    kMsgRequestSuid = 512,
    kMsgRequestEnableContinuous = 513,
    kMsgRequestEnableOnChange = 514,
    // SUID应答与使能应答共用768，通过uid区分。
    kMsgResponseSuid = 768,
    kMsgResponseEnableReport = 768,
    kMsgReportMeasurementProximity = 769,
    kMsgReportMeasurement = 1025,
};

// SUID查询哨兵UID，用于按data_type枚举实际传感器提供者。
constexpr uint64_t kSuidSentinel = 0xABABABABABABABABULL;

struct SscReport {
    uint32_t msg_id = 0;
    uint64_t timestamp = 0;   // DSP内部19.2MHz计时器
    uint64_t uid_low = 0;
    uint64_t uid_high = 0;
    std::string payload;      // 传感器专属protobuf载荷
};

class SscClient {
  public:
    ~SscClient();

    // 打开AF_QIPCRTR socket，并通过QRTR lookup定位SSC服务（400）的node/port。
    bool Open(std::string* err);

    // 循环向哨兵查询data_type="registry"直至SSC应答。
    // hexagonrpcd启动后SSC约需20秒就绪，调用方需留足超时余量。
    bool WaitForService(int timeout_ms, std::string* err);

    // 查询指定data_type的默认传感器UID（对应registry中的default_sensors.<data_type>）。
    bool FindSensor(const std::string& data_type, SscUid* out, std::string* err);
    // 查询指定data_type的全部传感器UID（显式设置only_default_values=false，
    // 否则SEE仅返回默认提供者）。
    bool FindSensors(const std::string& data_type, std::vector<SscUid>* out,
                     std::string* err);

    // 发送属性查询（msg_id=1），应答为msg_id=128的SscAttrResponse。
    bool RequestAttributes(const SscUid& uid, std::string* err);

    // 查询uid的属性并返回attr_id的首个整数值（如16=SNS_STD_SENSOR_ATTRID_STREAM_TYPE）。
    // 期间到达的其它传感器上报会被丢弃，应在使能任何流前调用。
    bool GetIntAttribute(const SscUid& uid, int32_t attr_id, int64_t* value,
                         std::string* err);

    // 启用变化时上报（msg_id=514），用于环境光、接近等on-change传感器。
    bool EnableOnChange(const SscUid& uid, float rate_hz, std::string* err);

    // 以指定采样率启用连续上报（msg_id=513）。
    bool EnableContinuous(const SscUid& uid, float rate_hz, std::string* err);

    // 停止上报。
    bool Disable(const SscUid& uid, std::string* err);

    // 读取一批上报（单条QMI指示可能包含多条）；超时返回false且不设置err。
    bool ReadReports(std::vector<SscReport>* out, int timeout_ms, std::string* err);

    uint32_t service_node() const { return node_; }
    uint32_t service_port() const { return port_; }

  private:
    bool Lookup(const std::string& data_type, bool default_only,
                std::vector<SscUid>* out, std::string* err);
    bool SendRequest(uint64_t uid_low, uint64_t uid_high, uint32_t msg_id,
                     const std::string& sub_msg, std::string* err);
    bool RecvSdu(std::vector<uint8_t>* sdu, int timeout_ms);
    static bool FindTlv(const std::vector<uint8_t>& sdu, uint8_t type,
                        const uint8_t** val, uint16_t* len);

    int fd_ = -1;
    uint32_t node_ = 0;
    uint32_t port_ = 0;
    uint16_t txn_ = 1;
};

}  // namespace gaokun3
