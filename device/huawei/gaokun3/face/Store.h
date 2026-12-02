// SPDX-License-Identifier: Apache-2.0
// 每个Android用户一份人脸库：/data/vendor_de/<user>/facedata/gaokun3-face.db。
// 整个文件原子替换（临时文件、fsync、rename），末尾为SHA256；目录0700、文件0600。
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace gaokun3::face {

// 每个用户最多录入一张脸；录入时按姿态取kEnrollSamples帧，认证成功时另外学习至多kMaxLearned个特征。
constexpr size_t kMaxFaces = 1;
constexpr size_t kEnrollSamples = 10;
constexpr size_t kMaxLearned = 10;

struct Face {
    int32_t id = 0;
    // 录入时的特征在前，学到的在后（最旧的在前）。
    std::vector<std::vector<float>> enrolled, learned;
    // 录入时对齐后的人脸（112x112 RGB），用于更换识别模型后重新计算特征。
    std::vector<std::vector<uint8_t>> crops;
};

class Store {
  public:
    explicit Store(std::string dir) : dir_(std::move(dir)), path_(dir_ + "/gaokun3-face.db") {}
    const std::string& dir() const { return dir_; }
    // 读取；文件不存在时为空库。文件损坏、格式或权限不对时返回false。
    // 库由另一个识别模型生成时，特征被丢弃（stale为true），录入的人脸图保留。stale为true时save()
    // 仍写入原模型的标识与维度；调用方重新计算出录入特征后将stale置为false再保存。
    bool load(const std::string& modelId, size_t embeddingSize);
    bool save();

    int64_t authenticatorId = 0;  // 录入新脸时更换，删除时不变，没有录入时为0
    int64_t secureUserId = 0;     // 用户的SID，取自录入时校验通过的PIN令牌
    uint32_t failures = 0;        // 连续失败次数（锁定计数）
    bool stale = false;
    std::vector<Face> faces;

  private:
    std::string dir_, path_, modelId_, staleModelId_;
    size_t embeddingSize_ = 0, staleSize_ = 0;
};

}  // namespace gaokun3::face
