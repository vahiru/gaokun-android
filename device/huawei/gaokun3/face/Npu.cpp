// SPDX-License-Identifier: Apache-2.0
// QNN的加载流程与降噪服务相同（denoise/service/dfn3_engine.cpp），这里只保留人脸模型用到的部分：
// 一个上下文一张图，输入输出逐元素在float与量化值之间换算。
#include "Npu.h"

#include <HTP/QnnHtpCommon.h>
#include <HTP/QnnHtpDevice.h>
#include <HTP/QnnHtpPerfInfrastructure.h>
#include <System/QnnSystemInterface.h>
#include <android-base/logging.h>
#include <dlfcn.h>

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace gaokun3::face {

struct Npu::Tensor {
    std::string name;
    std::vector<uint32_t> dims;
    Qnn_Tensor_t qnn{};
    size_t count = 1, elementSize = 4;
    Qnn_DataType_t type = QNN_DATATYPE_FLOAT_32;
    float scale = 1.f;
    int32_t offset = 0;
    int64_t qmin = 0, qmax = 0;
    std::vector<uint8_t> buffer;

    bool init(const Qnn_Tensor_t& src) {
        qnn = src;
        name = src.v1.name ? src.v1.name : "";
        dims.assign(src.v1.dimensions, src.v1.dimensions + src.v1.rank);
        qnn.v1.name = name.c_str();
        qnn.v1.dimensions = dims.data();
        if (qnn.version == QNN_TENSOR_VERSION_2) {
            qnn.v2.isDynamicDimensions = nullptr;
            memset(&qnn.v2.sparseParams, 0, sizeof(qnn.v2.sparseParams));
        }
        type = src.v1.dataType;
        count = 1;
        for (uint32_t d : dims) count *= d;
        switch (type) {
            case QNN_DATATYPE_FLOAT_32: elementSize = 4; break;
            case QNN_DATATYPE_UFIXED_POINT_16: elementSize = 2, qmin = 0, qmax = 65535; break;
            case QNN_DATATYPE_SFIXED_POINT_16: elementSize = 2, qmin = -32768, qmax = 32767; break;
            case QNN_DATATYPE_UFIXED_POINT_8: elementSize = 1, qmin = 0, qmax = 255; break;
            case QNN_DATATYPE_SFIXED_POINT_8: elementSize = 1, qmin = -128, qmax = 127; break;
            default:
                LOG(ERROR) << "Face model tensor " << name << ": unsupported data type " << type;
                return false;
        }
        if (qmax) {
            const Qnn_QuantizeParams_t& q = src.v1.quantizeParams;
            if (q.encodingDefinition != QNN_DEFINITION_DEFINED ||
                q.quantizationEncoding != QNN_QUANTIZATION_ENCODING_SCALE_OFFSET) {
                LOG(ERROR) << "Face model tensor " << name << ": needs a per-tensor scale/offset encoding";
                return false;
            }
            scale = q.scaleOffsetEncoding.scale;
            offset = q.scaleOffsetEncoding.offset;
        }
        buffer.assign(count * elementSize, 0);
        qnn.v1.memType = QNN_TENSORMEMTYPE_RAW;
        qnn.v1.clientBuf.data = buffer.data();
        qnn.v1.clientBuf.dataSize = uint32_t(buffer.size());
        return true;
    }
    void put(const float* x) {
        if (type == QNN_DATATYPE_FLOAT_32) { memcpy(buffer.data(), x, count * 4); return; }
        const float inv = 1.f / scale;
        for (size_t i = 0; i < count; i++) {
            int64_t v = int64_t(lrintf(x[i] * inv)) - offset;
            v = v < qmin ? qmin : v > qmax ? qmax : v;
            switch (type) {
                case QNN_DATATYPE_UFIXED_POINT_16: reinterpret_cast<uint16_t*>(buffer.data())[i] = uint16_t(v); break;
                case QNN_DATATYPE_SFIXED_POINT_16: reinterpret_cast<int16_t*>(buffer.data())[i] = int16_t(v); break;
                case QNN_DATATYPE_UFIXED_POINT_8: buffer[i] = uint8_t(v); break;
                default: reinterpret_cast<int8_t*>(buffer.data())[i] = int8_t(v); break;
            }
        }
    }
    void get(std::vector<float>* y) const {
        y->resize(count);
        if (type == QNN_DATATYPE_FLOAT_32) { memcpy(y->data(), buffer.data(), count * 4); return; }
        for (size_t i = 0; i < count; i++) {
            int32_t q;
            switch (type) {
                case QNN_DATATYPE_UFIXED_POINT_16: q = reinterpret_cast<const uint16_t*>(buffer.data())[i]; break;
                case QNN_DATATYPE_SFIXED_POINT_16: q = reinterpret_cast<const int16_t*>(buffer.data())[i]; break;
                case QNN_DATATYPE_UFIXED_POINT_8: q = buffer[i]; break;
                default: q = reinterpret_cast<const int8_t*>(buffer.data())[i]; break;
            }
            (*y)[i] = scale * float(q + offset);
        }
    }
};

struct Npu::Graph {
    std::string name;
    Qnn_GraphHandle_t handle = nullptr;
    std::vector<Tensor> inputs, outputs;
    std::vector<Qnn_Tensor_t> in, out;
};

namespace {
void qnnLog(const char* fmt, QnnLog_Level_t level, uint64_t, va_list args) {
    char msg[1024];
    vsnprintf(msg, sizeof(msg), fmt, args);
    size_t n = strlen(msg);
    while (n && msg[n - 1] == '\n') msg[--n] = 0;
    if (level == QNN_LOG_LEVEL_ERROR) LOG(ERROR) << "QNN: " << msg;
    else if (level == QNN_LOG_LEVEL_WARN) LOG(WARNING) << "QNN: " << msg;
    else LOG(VERBOSE) << "QNN: " << msg;
}

bool readFile(const std::string& path, std::vector<uint8_t>* b) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    const std::streamoff n = f.tellg();
    if (n <= 0) return false;
    f.seekg(0);
    b->resize(size_t(n));
    return bool(f.read(reinterpret_cast<char*>(b->data()), n));
}
}  // namespace

Npu::Npu() = default;
Npu::~Npu() { close(); }

std::string Npu::errStr(Qnn_ErrorHandle_t e) const {
    const char* msg = nullptr;
    if (qnn_ && qnn_->errorGetMessage && qnn_->errorGetMessage(e, &msg) == QNN_SUCCESS && msg)
        return std::to_string(e) + " (" + msg + ")";
    return std::to_string(e);
}

bool Npu::open(const std::string& libDir, std::string* err) {
    std::lock_guard lock(mutex_);
    // QNN按名字dlopen libcdsprpc.so；预先按路径加载私有的那份，之后按名字的加载即指向它。
    void* rpc = dlopen((libDir + "/libcdsprpc.so").c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!rpc) { *err = std::string("dlopen libcdsprpc.so: ") + dlerror(); return false; }
    preloaded_.push_back(rpc);
    backendLib_ = dlopen((libDir + "/libQnnHtp.so").c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!backendLib_) { *err = std::string("dlopen libQnnHtp.so: ") + dlerror(); return false; }
    systemLib_ = dlopen((libDir + "/libQnnSystem.so").c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!systemLib_) { *err = std::string("dlopen libQnnSystem.so: ") + dlerror(); return false; }
    typedef Qnn_ErrorHandle_t (*GetProviders)(const QnnInterface_t***, uint32_t*);
    auto getProviders = reinterpret_cast<GetProviders>(dlsym(backendLib_, "QnnInterface_getProviders"));
    const QnnInterface_t** providers = nullptr;
    uint32_t count = 0;
    if (!getProviders || getProviders(&providers, &count) != QNN_SUCCESS || !count) {
        *err = "QnnInterface_getProviders";
        return false;
    }
    for (uint32_t i = 0; i < count && !qnn_; i++)
        if (providers[i]->apiVersion.coreApiVersion.major == QNN_API_VERSION_MAJOR &&
            providers[i]->backendId == QNN_BACKEND_ID_HTP)
            qnn_ = &providers[i]->QNN_INTERFACE_VER_NAME;
    if (!qnn_) { *err = "no HTP provider with QNN core API " + std::to_string(QNN_API_VERSION_MAJOR); return false; }
    if (qnn_->logCreate) qnn_->logCreate(qnnLog, QNN_LOG_LEVEL_WARN, &log_);
    Qnn_ErrorHandle_t e = qnn_->backendCreate(log_, nullptr, &backend_);
    if (e != QNN_SUCCESS) { backend_ = nullptr; *err = "backendCreate: " + errStr(e); return false; }
    return createDevice(err);
}

bool Npu::createDevice(std::string* err) {
    if (!qnn_->deviceCreate) return true;
    Qnn_ErrorHandle_t e = qnn_->deviceCreate(log_, nullptr, &device_);
    if (e != QNN_SUCCESS) { device_ = nullptr; *err = "deviceCreate: " + errStr(e); return false; }
    return true;
}

int Npu::load(const std::string& path, std::string* err) {
    std::lock_guard lock(mutex_);
    if (!qnn_) { *err = "QNN not open"; return -1; }
    std::vector<uint8_t> blob;
    if (!readFile(path, &blob)) { *err = "read " + path; return -1; }
    typedef Qnn_ErrorHandle_t (*GetSysProviders)(const QnnSystemInterface_t***, uint32_t*);
    auto getProviders = reinterpret_cast<GetSysProviders>(dlsym(systemLib_, "QnnSystemInterface_getProviders"));
    const QnnSystemInterface_t** providers = nullptr;
    uint32_t count = 0;
    if (!getProviders || getProviders(&providers, &count) != QNN_SUCCESS || !count) {
        *err = "QnnSystemInterface_getProviders";
        return -1;
    }
    const auto& S = providers[0]->QNN_SYSTEM_INTERFACE_VER_NAME;
    QnnSystemContext_Handle_t sys = nullptr;
    if (S.systemContextCreate(&sys) != QNN_SUCCESS) { *err = "systemContextCreate"; return -1; }
    auto graph = std::make_unique<Graph>();
    bool ok = false;
    do {
        const QnnSystemContext_BinaryInfo_t* info = nullptr;
        Qnn_ContextBinarySize_t infoSize = 0;
        if (S.systemContextGetBinaryInfo(sys, blob.data(), blob.size(), &info, &infoSize) != QNN_SUCCESS || !info) {
            *err = "systemContextGetBinaryInfo " + path;
            break;
        }
        uint32_t n = 0;
        QnnSystemContext_GraphInfo_t* graphs = nullptr;
        if (info->version == QNN_SYSTEM_CONTEXT_BINARY_INFO_VERSION_1)
            n = info->contextBinaryInfoV1.numGraphs, graphs = info->contextBinaryInfoV1.graphs;
        else if (info->version == QNN_SYSTEM_CONTEXT_BINARY_INFO_VERSION_2)
            n = info->contextBinaryInfoV2.numGraphs, graphs = info->contextBinaryInfoV2.graphs;
        else if (info->version == QNN_SYSTEM_CONTEXT_BINARY_INFO_VERSION_3)
            n = info->contextBinaryInfoV3.numGraphs, graphs = info->contextBinaryInfoV3.graphs;
        if (n != 1) { *err = path + ": expected one graph, found " + std::to_string(n); break; }
        // GraphInfo V1/V2/V3的前五个字段相同。
        const QnnSystemContext_GraphInfoV1_t& g = graphs[0].graphInfoV1;
        graph->name = g.graphName;
        graph->inputs.resize(g.numGraphInputs);
        graph->outputs.resize(g.numGraphOutputs);
        bool tensors = true;
        for (uint32_t i = 0; i < g.numGraphInputs && tensors; i++) tensors = graph->inputs[i].init(g.graphInputs[i]);
        for (uint32_t i = 0; i < g.numGraphOutputs && tensors; i++) tensors = graph->outputs[i].init(g.graphOutputs[i]);
        if (!tensors) { *err = path + ": unsupported tensors"; break; }
        Qnn_ContextHandle_t ctx = nullptr;
        Qnn_ErrorHandle_t e = qnn_->contextCreateFromBinary(backend_, device_, nullptr, blob.data(), blob.size(), &ctx, nullptr);
        if (e != QNN_SUCCESS) { *err = "contextCreateFromBinary " + path + ": " + errStr(e); break; }
        contexts_.push_back(ctx);
        e = qnn_->graphRetrieve(ctx, graph->name.c_str(), &graph->handle);
        if (e != QNN_SUCCESS) { *err = "graphRetrieve " + graph->name + ": " + errStr(e); break; }
        ok = true;
    } while (false);
    S.systemContextFree(sys);
    if (!ok) return -1;
    for (auto& t : graph->inputs) graph->in.push_back(t.qnn);
    for (auto& t : graph->outputs) graph->out.push_back(t.qnn);
    LOG(INFO) << "Face model " << graph->name << " loaded from " << path << " (" << graph->inputs.size()
              << " input(s), " << graph->outputs.size() << " output(s))";
    graphs_.push_back(std::move(graph));
    return int(graphs_.size() - 1);
}

size_t Npu::inputCount(int g) const { return graphs_.at(size_t(g))->inputs.size(); }
size_t Npu::inputSize(int g, size_t i) const { return graphs_.at(size_t(g))->inputs.at(i).count; }
size_t Npu::outputCount(int g) const { return graphs_.at(size_t(g))->outputs.size(); }
size_t Npu::outputSize(int g, size_t i) const { return graphs_.at(size_t(g))->outputs.at(i).count; }
std::vector<uint32_t> Npu::outputDims(int g, size_t i) const { return graphs_.at(size_t(g))->outputs.at(i).dims; }

bool Npu::run(int index, const std::vector<const float*>& inputs, std::vector<std::vector<float>>* outputs,
              std::string* err) {
    std::lock_guard lock(mutex_);
    if (index < 0 || size_t(index) >= graphs_.size()) { *err = "no such graph"; return false; }
    Graph& g = *graphs_[size_t(index)];
    if (inputs.size() != g.inputs.size()) { *err = "wrong number of inputs"; return false; }
    for (size_t i = 0; i < inputs.size(); i++) g.inputs[i].put(inputs[i]);
    Qnn_ErrorHandle_t e = qnn_->graphExecute(g.handle, g.in.data(), uint32_t(g.in.size()), g.out.data(),
                                             uint32_t(g.out.size()), nullptr, nullptr);
    if (e != QNN_SUCCESS) { *err = "graphExecute " + g.name + ": " + errStr(e); return false; }
    outputs->resize(g.outputs.size());
    for (size_t i = 0; i < g.outputs.size(); i++) g.outputs[i].get(&(*outputs)[i]);
    return true;
}

void Npu::vote(bool active) {
    std::lock_guard lock(mutex_);
    // 撤销时只看是否还有power config id：投票失败时id已创建而voted_为false，同样须销毁。
    if (!qnn_ || (active ? voted_ : !powerId_)) return;
    if (!perf_) {
        QnnDevice_Infrastructure_t infra = nullptr;
        if (!qnn_->deviceGetInfrastructure || qnn_->deviceGetInfrastructure(&infra) != QNN_SUCCESS || !infra) return;
        auto* htp = reinterpret_cast<QnnHtpDevice_Infrastructure_t*>(infra);
        if (htp->infraType != QNN_HTP_DEVICE_INFRASTRUCTURE_TYPE_PERF) return;
        perf_ = &htp->perfInfra;
    }
    auto* perf = static_cast<QnnHtpDevice_PerfInfrastructure_t*>(perf_);
    if (!active) {
        // 销毁power config id即撤销经它投出的全部票（QNN HTP文档“destroyPowerConfigId”）。
        if (powerId_) perf->destroyPowerConfigId(powerId_);
        powerId_ = 0;
        voted_ = false;
        return;
    }
    if (!powerId_ && perf->createPowerConfigId(0, 0, &powerId_) != QNN_SUCCESS) { powerId_ = 0; return; }
    // 与降噪服务的burst档相同：一次认证只持续约1秒，按最高档跑完即撤销。
    QnnHtpPerfInfrastructure_PowerConfig_t p;
    memset(&p, 0, sizeof(p));
    p.option = QNN_HTP_PERF_INFRASTRUCTURE_POWER_CONFIGOPTION_DCVS_V3;
    auto& d = p.dcvsV3Config;
    d.contextId = powerId_;
    d.setDcvsEnable = 1, d.dcvsEnable = 0;
    d.powerMode = QNN_HTP_PERF_INFRASTRUCTURE_POWERMODE_PERFORMANCE_MODE;
    d.setSleepLatency = 1, d.sleepLatency = 40;
    d.setSleepDisable = 1, d.sleepDisable = 1;
    d.setBusParams = 1, d.setCoreParams = 1;
    d.busVoltageCornerMin = d.busVoltageCornerTarget = d.busVoltageCornerMax = DCVS_VOLTAGE_VCORNER_MAX_VOLTAGE_CORNER;
    d.coreVoltageCornerMin = d.coreVoltageCornerTarget = d.coreVoltageCornerMax = DCVS_VOLTAGE_VCORNER_MAX_VOLTAGE_CORNER;
    const QnnHtpPerfInfrastructure_PowerConfig_t* cfgs[] = {&p, nullptr};
    voted_ = perf->setPowerConfig(powerId_, cfgs) == QNN_SUCCESS;
}

void Npu::close() {
    vote(false);
    std::lock_guard lock(mutex_);
    graphs_.clear();
    if (qnn_) {
        for (auto ctx : contexts_) qnn_->contextFree(ctx, nullptr);
        if (device_ && qnn_->deviceFree) qnn_->deviceFree(device_);
        if (backend_) qnn_->backendFree(backend_);
        if (log_ && qnn_->logFree) qnn_->logFree(log_);
    }
    contexts_.clear();
    device_ = nullptr, backend_ = nullptr, log_ = nullptr;
}

}  // namespace gaokun3::face
