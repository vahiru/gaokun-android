// SPDX-License-Identifier: Apache-2.0
// 人脸HAL的图像处理：YUV帧转检测器输入、SCRFD输出解码、5点对齐取识别器输入、特征比对。
// 与Android无关，可在主机上编译测试（test_vision.cpp）。
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace gaokun3::face {

// 相机的一帧YUV_420_888，平面数据已复制出来。色彩按全范围BT.601（JFIF）换算。
struct YuvFrame {
    int width = 0, height = 0;
    int yStride = 0, uvStride = 0, uvPixelStride = 1;
    std::vector<uint8_t> y, u, v;
    int64_t timestampNs = 0;
};

// 检测器输入为320x320：帧先按rotation（顺时针0/90/180/270度）转正，等比缩放后放在左上角，
// 其余部分填黑；RGB，(x-127.5)/128，NCHW。
constexpr int kDetSize = 320;
// 识别器输入：按ArcFace的5点模板对齐到112x112；RGB，(x-127.5)/127.5，NCHW。
constexpr int kAlignSize = 112;

// 转正后的图像（“正立图像”）的尺寸与坐标换算。
struct Upright {
    int rotation = 0;      // 帧顺时针转多少度得到正立图像
    int frameW = 0, frameH = 0;
    int width() const { return rotation % 180 ? frameH : frameW; }
    int height() const { return rotation % 180 ? frameW : frameH; }
    // 正立图像坐标 -> 帧坐标
    void toFrame(float ux, float uy, float* fx, float* fy) const;
};

struct Detection {
    float box[4] = {};          // x1, y1, x2, y2（正立图像坐标）
    float score = 0;
    float kps[5][2] = {};       // 左眼、右眼、鼻尖、左嘴角、右嘴角（正立图像坐标）
};

// 构建检测器输入（kDetSize*kDetSize*3个float）。返回缩放比例：正立图像坐标 = 检测器坐标 / scale。
float makeDetInput(const YuvFrame& frame, const Upright& up, float* out);

// SCRFD的9个输出（3个步长的分数、框、关键点；元素个数分别为N、4N、10N，N = (320/步长)^2*2），
// 按步长8、16、32排列。返回检测器坐标下的人脸，已做NMS，按分数从高到低排序。
struct DetOutputs {
    std::array<const float*, 3> scores{}, boxes{}, kps{};
};
std::vector<Detection> decodeDetections(const DetOutputs& o, float scoreThreshold = 0.5f,
                                        float nmsThreshold = 0.4f);
// 检测器坐标 -> 正立图像坐标
void scaleDetection(Detection* d, float scale);
// 面积最大的人脸的下标，没有时为-1。
int largestFace(const std::vector<Detection>& dets);

// 由5个关键点构建识别器输入（kAlignSize*kAlignSize*3个float）。
void makeAlignedInput(const YuvFrame& frame, const Upright& up, const float kps[5][2], float* out);

// 活体模型（Silent-Face的MiniFASNet）的输入：以人脸框为中心放大scale倍取一块（超出图像时缩小倍数
// 并平移进图像），双线性缩放到kLiveSize x kLiveSize；BGR，0~255，NCHW。人脸框先换算成该模型训练时
// 所用检测器的框（SCRFD的框更窄更高）。
constexpr int kLiveSize = 80;
void makeLivenessInput(const YuvFrame& frame, const Upright& up, const Detection& d, float scale, float* out);

// 录入页的预览：取正立图像中央的正方形，左右镜像（与自拍一致），缩放成width x height写入RGBA缓冲
// （stride以像素计）。录入页的预览框是正方形，相机直接输出4:3的画面会被拉伸。
void renderPreview(const YuvFrame& frame, const Upright& up, uint8_t* rgba, int width, int height, int stride);

// 由关键点估计的姿态与尺寸，用于挑选可用的帧。
struct FaceGeometry {
    float eyeDistance = 0;   // 两眼间距（正立图像像素）
    float roll = 0;          // 两眼连线与水平线的夹角（度）
    float yaw = 0;           // 鼻尖偏离两眼中点的程度，相对两眼间距；0为正脸
    float pitch = 0;         // 鼻尖到两眼连线的距离与到嘴角连线的距离之比的对数；0为平视
};
FaceGeometry faceGeometry(const Detection& d);
// 人脸在这个方向上是否正立：两眼连线与水平线的夹角不超过45度，且嘴角连线中点在两眼连线下方、
// 距离不小于两眼间距的一半。SCRFD对侧转90度或倒置的人脸也常给出0.6以上的分数，关键点随之错乱，
// 只看侧倾角时，倒置的人脸约有一成会被当成正立（LFW 200张，浮点模型）。
bool isUpright(const Detection& d);
// 人脸框内Y的平均值（0~255）。
float faceBrightness(const YuvFrame& frame, const Upright& up, const Detection& d);

void l2Normalize(std::vector<float>* v);
float cosine(const std::vector<float>& a, const std::vector<float>& b);

}  // namespace gaokun3::face
