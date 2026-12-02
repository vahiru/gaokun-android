// SPDX-License-Identifier: Apache-2.0
// 在CDSP的HTP上运行人脸模型：加载QNN运行库与离线生成的v68上下文二进制，按float收发输入输出。
// 运行库与CDSP外壳由降噪服务安装（denoise/README.md）：/vendor/lib64/gk3denoise与
// /vendor/dsp/gk3denoise。QNN不认识本机的soc_id，由socid_override.c在本进程内答为415。
#pragma once
#include <QnnInterface.h>

#include <cstddef>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace gaokun3::face {

class Npu {
  public:
    Npu();
    ~Npu();
    Npu(const Npu&) = delete;
    Npu& operator=(const Npu&) = delete;

    // 加载运行库，创建QNN后端与设备。
    bool open(const std::string& libDir, std::string* err);
    // 加载一个只含一张图的上下文二进制，返回图的编号；失败时返回-1。
    int load(const std::string& contextPath, std::string* err);
    // 输入与输出按图中的顺序，元素个数见inputSize/outputSize。线程安全（串行执行）。
    bool run(int graph, const std::vector<const float*>& inputs, std::vector<std::vector<float>>* outputs,
             std::string* err);
    size_t inputCount(int graph) const;
    size_t inputSize(int graph, size_t i) const;
    size_t outputCount(int graph) const;
    size_t outputSize(int graph, size_t i) const;
    std::vector<uint32_t> outputDims(int graph, size_t i) const;
    // 认证或录入进行时投高性能票，结束后撤销，平时不占用HTP的功耗预算。
    void vote(bool active);
    void close();

    struct Tensor;
    struct Graph;

  private:
    bool createDevice(std::string* err);
    std::string errStr(Qnn_ErrorHandle_t e) const;

    std::mutex mutex_;
    void* backendLib_ = nullptr;
    void* systemLib_ = nullptr;
    std::vector<void*> preloaded_;
    const QNN_INTERFACE_VER_TYPE* qnn_ = nullptr;
    Qnn_LogHandle_t log_ = nullptr;
    Qnn_BackendHandle_t backend_ = nullptr;
    Qnn_DeviceHandle_t device_ = nullptr;
    std::vector<Qnn_ContextHandle_t> contexts_;
    std::vector<std::unique_ptr<Graph>> graphs_;
    void* perf_ = nullptr;  // QnnHtpDevice_PerfInfrastructure_t*
    uint32_t powerId_ = 0;
    bool voted_ = false;
};

}  // namespace gaokun3::face
