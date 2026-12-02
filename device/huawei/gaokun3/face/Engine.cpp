// SPDX-License-Identifier: Apache-2.0
#include "Engine.h"

#include <android-base/logging.h>

#include <algorithm>
#include <cmath>

namespace gaokun3::face {
namespace {
// 帧为640x480时的门槛。两眼间距：平板前30~60 cm约为50~110像素。
constexpr float kMinEyeDistance = 28.f, kMaxEyeDistance = 220.f;
constexpr float kMinBrightness = 25.f, kMaxBrightness = 235.f;
constexpr float kMaxYaw = 0.35f, kMaxPitch = 0.75f, kMaxRoll = 35.f;
constexpr float kMaxEnrollYaw = 0.45f, kMaxEnrollPitch = 1.0f;
// 检测分数：低于它的候选不算人脸。
constexpr float kMinDetectScore = 0.6f;
}  // namespace

bool Engine::init(const std::string& libDir, const ModelPaths& models, std::string* err) {
    if (ready()) return true;
    npu_.close();
    live_[0] = live_[1] = -1;
    if (!npu_.open(libDir, err)) return false;
    det_ = npu_.load(models.detector, err);
    if (det_ < 0) return false;
    rec_ = npu_.load(models.recognizer, err);
    if (rec_ < 0) { det_ = -1; return false; }
    if (!models.livenessV2.empty() && !models.livenessV1se.empty()) {
        const std::string* paths[2] = {&models.livenessV2, &models.livenessV1se};
        for (int i = 0; i < 2; i++) {
            live_[i] = npu_.load(*paths[i], err);
            if (live_[i] < 0 || npu_.inputCount(live_[i]) != 1 ||
                npu_.inputSize(live_[i], 0) != size_t(3) * kLiveSize * kLiveSize || npu_.outputCount(live_[i]) != 1 ||
                npu_.outputSize(live_[i], 0) != 3) {
                if (err->empty()) *err = "unexpected liveness model shape";
                det_ = rec_ = live_[0] = live_[1] = -1;
                return false;
            }
        }
        liveIn_.resize(size_t(3) * kLiveSize * kLiveSize);
    }
    // 检测器：1个输入（3x320x320），9个输出；识别器：1个输入（3x112x112），1个输出（512）。
    if (npu_.inputCount(det_) != 1 || npu_.inputSize(det_, 0) != size_t(3) * kDetSize * kDetSize ||
        npu_.outputCount(det_) != 9 || npu_.inputCount(rec_) != 1 ||
        npu_.inputSize(rec_, 0) != size_t(3) * kAlignSize * kAlignSize || npu_.outputCount(rec_) != 1 ||
        npu_.outputSize(rec_, 0) != kEmbeddingSize) {
        *err = "unexpected model shapes";
        det_ = rec_ = -1;
        return false;
    }
    // 输出形状为[N, 1]（分数）、[N, 4]（框）、[N, 10]（关键点），N由步长决定。只看元素个数会
    // 混淆：步长8的分数与步长16的框都是3200个元素。
    for (int i = 0; i < 9; i++) {
        const std::vector<uint32_t> d = npu_.outputDims(det_, size_t(i));
        if (d.size() < 2) continue;
        const size_t rows = npu_.outputSize(det_, size_t(i)) / d.back();
        for (int s = 0; s < 3; s++) {
            const size_t anchors = size_t(kDetSize / (8 << s)) * (kDetSize / (8 << s)) * 2;
            if (rows != anchors) continue;
            if (d.back() == 1) scoreOut_[s] = i;
            else if (d.back() == 4) boxOut_[s] = i;
            else if (d.back() == 10) kpsOut_[s] = i;
        }
    }
    for (int s = 0; s < 3; s++)
        if (scoreOut_[s] < 0 || boxOut_[s] < 0 || kpsOut_[s] < 0) {
            *err = "detector outputs do not match SCRFD";
            det_ = rec_ = -1;
            return false;
        }
    detIn_.resize(size_t(3) * kDetSize * kDetSize);
    recIn_.resize(size_t(3) * kAlignSize * kAlignSize);
    return true;
}

void Engine::fail(const char* what, const std::string& err) {
    LOG(ERROR) << "Face " << what << ": " << err << "; models will be reloaded";
    det_ = rec_ = live_[0] = live_[1] = -1;
}

Engine::Found Engine::detect(const YuvFrame& frame, int rotation, Detection* best) {
    const Upright up{rotation, frame.width, frame.height};
    const float scale = makeDetInput(frame, up, detIn_.data());
    std::string err;
    if (!npu_.run(det_, {detIn_.data()}, &outs_, &err)) {
        fail("detector", err);
        return Found::kError;
    }
    DetOutputs o;
    for (int s = 0; s < 3; s++) {
        o.scores[s] = outs_[size_t(scoreOut_[s])].data();
        o.boxes[s] = outs_[size_t(boxOut_[s])].data();
        o.kps[s] = outs_[size_t(kpsOut_[s])].data();
    }
    std::vector<Detection> dets = decodeDetections(o, kMinDetectScore);
    const int i = largestFace(dets);
    if (i < 0) return Found::kNone;
    *best = dets[size_t(i)];
    scaleDetection(best, scale);
    return Found::kFace;
}

FrameQuality Engine::process(const YuvFrame& frame, bool wantCrop, bool wantLive, Probe* p, bool enrolling) {
    p->embedding.clear();
    p->crop.clear();
    p->live = -1.f;
    // 平板横竖都会用，帧里的人脸可能转了90度的整数倍。先试上次找到人脸的方向；侧转或倒置的人脸
    // 也常被检出，所以只接受在该方向上正立的人脸，否则继续试下一个方向。
    if (!ready()) return FrameQuality::kError;
    bool found = false;
    for (int k = 0; k < 4 && !found; k++) {
        const int rotation = (lastRotation_ + 90 * k) % 360;
        Detection d;
        const Found r = detect(frame, rotation, &d);
        if (r == Found::kError) return FrameQuality::kError;
        if (r == Found::kNone || !isUpright(d)) continue;
        p->face = d;
        found = true;
        p->rotation = lastRotation_ = rotation;
    }
    if (!found) return FrameQuality::kNoFace;
    const Upright up{p->rotation, frame.width, frame.height};
    p->geometry = faceGeometry(p->face);
    p->brightness = faceBrightness(frame, up, p->face);
    const FaceGeometry& g = p->geometry;
    if (g.eyeDistance < kMinEyeDistance) return FrameQuality::kTooFar;
    if (g.eyeDistance > kMaxEyeDistance) return FrameQuality::kTooClose;
    if (p->brightness < kMinBrightness) return FrameQuality::kTooDark;
    if (p->brightness > kMaxBrightness) return FrameQuality::kTooBright;
    if (std::fabs(g.yaw) > (enrolling ? kMaxEnrollYaw : kMaxYaw)) return FrameQuality::kPan;
    if (std::fabs(g.pitch) > (enrolling ? kMaxEnrollPitch : kMaxPitch)) return FrameQuality::kTilt;
    if (std::fabs(g.roll) > kMaxRoll) return FrameQuality::kRoll;
    makeAlignedInput(frame, up, p->face.kps, recIn_.data());
    std::string err;
    if (!npu_.run(rec_, {recIn_.data()}, &outs_, &err)) {
        fail("recognizer", err);
        return FrameQuality::kError;
    }
    p->embedding = outs_[0];
    l2Normalize(&p->embedding);
    if (wantLive && hasLiveness()) {
        // 原仓库的融合：两个模型的softmax相加；第1类为真人，第0、2类为两类攻击。
        static constexpr float kScales[2] = {2.7f, 4.0f};
        float sum[3] = {0, 0, 0};
        bool ok = true;
        for (int i = 0; i < 2 && ok; i++) {
            makeLivenessInput(frame, up, p->face, kScales[i], liveIn_.data());
            ok = npu_.run(live_[i], {liveIn_.data()}, &outs_, &err);
            if (!ok) break;
            const std::vector<float>& l = outs_[0];
            const float m = std::max({l[0], l[1], l[2]});
            const float e[3] = {std::exp(l[0] - m), std::exp(l[1] - m), std::exp(l[2] - m)};
            for (int c = 0; c < 3; c++) sum[c] += e[c] / (e[0] + e[1] + e[2]);
        }
        // 活体推理失败不能当作“没有活体模型”处理，否则这一帧只凭相似度就会被接受。
        if (!ok) {
            fail("liveness", err);
            return FrameQuality::kError;
        }
        p->live = sum[1] / 2;
    }
    if (wantCrop) {
        p->crop.resize(kCropBytes);
        const size_t plane = size_t(kAlignSize) * kAlignSize;
        for (size_t i = 0; i < plane; i++)
            for (size_t c = 0; c < 3; c++)
                p->crop[i * 3 + c] = uint8_t(std::lround(std::fmin(255.f, std::fmax(0.f, recIn_[c * plane + i] * 127.5f + 127.5f))));
    }
    return FrameQuality::kGood;
}

bool Engine::embed(const std::vector<uint8_t>& crop, std::vector<float>* embedding) {
    if (rec_ < 0 || crop.size() != kCropBytes) return false;
    const size_t plane = size_t(kAlignSize) * kAlignSize;
    for (size_t i = 0; i < plane; i++)
        for (size_t c = 0; c < 3; c++) recIn_[c * plane + i] = (float(crop[i * 3 + c]) - 127.5f) / 127.5f;
    std::string err;
    if (!npu_.run(rec_, {recIn_.data()}, &outs_, &err)) {
        fail("recognizer", err);
        return false;
    }
    *embedding = outs_[0];
    l2Normalize(embedding);
    return true;
}

}  // namespace gaokun3::face
