// SPDX-License-Identifier: Apache-2.0
// 一帧的处理：检测人脸（依次尝试各旋转方向）、检查姿态与光照、对齐后提取特征。
#pragma once
#include "Npu.h"
#include "Vision.h"

#include <cstdint>
#include <string>
#include <vector>

namespace gaokun3::face {

// 模型文件与模板的对应关系：模板记录生成它的识别模型，换模型后旧模板不再使用。
constexpr const char* kModelId = "scrfd_10g-320-a8w8/w600k_r50-a8w8";
constexpr size_t kEmbeddingSize = 512;
constexpr size_t kCropBytes = size_t(kAlignSize) * kAlignSize * 3;

// kError：NPU推理失败。引擎随即标记为未就绪，下一次操作前重新加载模型（CDSP重启等情况下原有会话失效）。
enum class FrameQuality { kGood, kNoFace, kTooFar, kTooClose, kTooDark, kTooBright, kPan, kTilt, kRoll, kError };

struct Probe {
    Detection face;              // 正立图像坐标
    int rotation = 0;            // 帧顺时针转多少度后人脸正立
    FaceGeometry geometry;
    float brightness = 0;
    std::vector<float> embedding;  // L2归一化；质量不合格时为空
    std::vector<uint8_t> crop;     // 对齐后的112x112 RGB，仅在需要时生成
    // 活体：两个MiniFASNet的softmax之和中“真人”类的一半（0~1），未计算时为-1。
    float live = -1.f;
};

struct ModelPaths {
    std::string detector, recognizer;
    // 活体模型（放大2.7倍与4.0倍取块的两个MiniFASNet）；为空时不做活体判断。
    std::string livenessV2, livenessV1se;
};

class Engine {
  public:
    // 打开NPU并加载检测、识别模型，给出活体模型路径时也加载活体模型（任何一个加载失败即整体失败）；
    // 失败时可稍后重试。
    bool init(const std::string& libDir, const ModelPaths& models, std::string* err);
    bool hasLiveness() const { return live_[0] >= 0 && live_[1] >= 0; }
    bool ready() const { return det_ >= 0 && rec_ >= 0; }
    // 处理一帧。只有kGood的帧带有特征；wantCrop时同时保存对齐后的人脸，wantLive时计算活体分数。
    // enrolling时放宽姿态门槛：录入要采侧脸与抬头、低头的样本。
    FrameQuality process(const YuvFrame& frame, bool wantCrop, bool wantLive, Probe* probe, bool enrolling = false);
    // 由录入时保存的对齐人脸（Probe::crop）重新计算特征，用于更换识别模型之后。
    bool embed(const std::vector<uint8_t>& crop, std::vector<float>* embedding);
    // 操作进行期间提高HTP的性能档。
    void active(bool on) { npu_.vote(on); }
    // 最近一次找到人脸时的旋转方向；还没有找到人脸时为0。
    int lastRotation() const { return lastRotation_; }

  private:
    enum class Found { kNone, kFace, kError };
    Found detect(const YuvFrame& frame, int rotation, Detection* best);
    // NPU推理失败：记录日志并标记为未就绪。
    void fail(const char* what, const std::string& err);

    Npu npu_;
    int det_ = -1, rec_ = -1, live_[2] = {-1, -1};
    // SCRFD输出在图中的位置：按元素个数区分步长与种类。
    int scoreOut_[3] = {-1, -1, -1}, boxOut_[3] = {-1, -1, -1}, kpsOut_[3] = {-1, -1, -1};
    int lastRotation_ = 0;
    std::vector<float> detIn_, recIn_, liveIn_;
    std::vector<std::vector<float>> outs_;
};

}  // namespace gaokun3::face
