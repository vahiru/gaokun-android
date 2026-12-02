// SPDX-License-Identifier: Apache-2.0
// Vision.cpp的主机测试：用合成的帧与检测器输出检查坐标换算、检测器输入、输出解码、对齐、
// 活体取块、预览、姿态估计与正立判断，以及四个旋转方向下结果一致。失败时打印位置并以非零值退出。
#include "Vision.h"

#include <cmath>
#include <cstdio>
#include <functional>
#include <vector>

using namespace gaokun3::face;

namespace {

int failures = 0;

#define EXPECT(cond)                                                           \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "%s:%d: EXPECT(%s) failed\n", __FILE__, __LINE__, #cond); \
            failures++;                                                        \
        }                                                                      \
    } while (0)
#define EXPECT_NEAR(a, b, tol)                                                 \
    do {                                                                       \
        const double va = (a), vb = (b);                                       \
        if (!(std::fabs(va - vb) <= (tol))) {                                  \
            std::fprintf(stderr, "%s:%d: %s = %g, expected %g (+-%g)\n", __FILE__, __LINE__, #a, va, vb, \
                         double(tol));                                         \
            failures++;                                                        \
        }                                                                      \
    } while (0)

// 每个像素的亮度由y(x, y)给出、色度固定为(u, v)的帧，平面紧密排列。
YuvFrame makeFrame(int w, int h, const std::function<uint8_t(int, int)>& y, uint8_t u = 128, uint8_t v = 128) {
    YuvFrame f;
    f.width = w, f.height = h;
    f.yStride = w;
    const int cw = (w + 1) / 2, ch = (h + 1) / 2;
    f.uvStride = cw, f.uvPixelStride = 1;
    f.y.resize(size_t(w) * h);
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) f.y[size_t(j) * w + i] = y(i, j);
    f.u.assign(size_t(cw) * ch, u);
    f.v.assign(size_t(cw) * ch, v);
    return f;
}

void testUpright() {
    // 帧640x480；正立图像的左上角在各旋转方向下对应帧的哪个角。
    const int W = 640, H = 480;
    struct Case { int rotation; float fx, fy; int uw, uh; };
    const Case cases[] = {{0, 0, 0, W, H}, {90, 0, H - 1, H, W}, {180, W - 1, H - 1, W, H}, {270, W - 1, 0, H, W}};
    for (const Case& c : cases) {
        const Upright up{c.rotation, W, H};
        EXPECT(up.width() == c.uw && up.height() == c.uh);
        float fx, fy;
        up.toFrame(0, 0, &fx, &fy);
        EXPECT_NEAR(fx, c.fx, 0);
        EXPECT_NEAR(fy, c.fy, 0);
        // 正立图像的右下角对应对角。
        up.toFrame(float(up.width() - 1), float(up.height() - 1), &fx, &fy);
        EXPECT_NEAR(fx, W - 1 - c.fx, 0);
        EXPECT_NEAR(fy, H - 1 - c.fy, 0);
    }
}

void testDetInput() {
    const YuvFrame f = makeFrame(640, 480, [](int, int) { return uint8_t(200); });
    std::vector<float> in(size_t(kDetSize) * kDetSize * 3);
    const size_t plane = size_t(kDetSize) * kDetSize;
    const float gray = (200 - 127.5f) / 128.f, black = -127.5f / 128.f;
    // 横向帧：缩放0.5，图像占上方320x240，下方填黑。
    EXPECT_NEAR(makeDetInput(f, {0, 640, 480}, in.data()), 0.5, 1e-6);
    EXPECT_NEAR(in[size_t(100) * kDetSize + 100], gray, 1e-4);
    EXPECT_NEAR(in[2 * plane + size_t(239) * kDetSize + 319], gray, 1e-4);
    EXPECT_NEAR(in[size_t(240) * kDetSize + 0], black, 1e-6);
    // 转正为纵向后：图像占左侧240x320，右侧填黑。
    EXPECT_NEAR(makeDetInput(f, {90, 640, 480}, in.data()), 0.5, 1e-6);
    EXPECT_NEAR(in[plane + size_t(319) * kDetSize + 239], gray, 1e-4);
    EXPECT_NEAR(in[size_t(0) * kDetSize + 240], black, 1e-6);
}

void testDecode() {
    std::vector<float> sc[3], bb[3], kp[3];
    DetOutputs o;
    const int strides[3] = {8, 16, 32};
    for (int i = 0; i < 3; i++) {
        const size_t n = size_t(kDetSize / strides[i]) * (kDetSize / strides[i]) * 2;
        sc[i].assign(n, 0.f), bb[i].assign(4 * n, 0.f), kp[i].assign(10 * n, 0.f);
        o.scores[i] = sc[i].data(), o.boxes[i] = bb[i].data(), o.kps[i] = kp[i].data();
    }
    // 步长8、第5行第10列的格子（中心80, 40）：两个锚点给出同一个框，分数低的应被NMS去掉。
    const int cell = 5 * (kDetSize / 8) + 10;
    for (int a = 0; a < 2; a++) {
        const int i = cell * 2 + a;
        sc[0][i] = a ? 0.8f : 0.9f;
        const float d[4] = {2, 3, 4, 5};
        for (int k = 0; k < 4; k++) bb[0][4 * i + k] = d[k];
        for (int k = 0; k < 10; k++) kp[0][10 * i + k] = 0.5f * float(k);
    }
    // 步长32、第1行第2列（中心64, 32）的另一张脸，不与前者重叠。
    const int i32 = (1 * (kDetSize / 32) + 2) * 2;
    sc[2][i32] = 0.7f;
    for (int k = 0; k < 4; k++) bb[2][4 * i32 + k] = 0.25f;
    // 低于阈值的不算。
    sc[1][0] = 0.4f;

    const std::vector<Detection> dets = decodeDetections(o, 0.5f, 0.4f);
    EXPECT(dets.size() == 2);
    if (dets.size() == 2) {
        EXPECT_NEAR(dets[0].score, 0.9, 1e-6);
        EXPECT_NEAR(dets[0].box[0], 80 - 2 * 8, 1e-4);
        EXPECT_NEAR(dets[0].box[1], 40 - 3 * 8, 1e-4);
        EXPECT_NEAR(dets[0].box[2], 80 + 4 * 8, 1e-4);
        EXPECT_NEAR(dets[0].box[3], 40 + 5 * 8, 1e-4);
        EXPECT_NEAR(dets[0].kps[2][0], 80 + 0.5 * 4 * 8, 1e-4);
        EXPECT_NEAR(dets[0].kps[2][1], 40 + 0.5 * 5 * 8, 1e-4);
        EXPECT_NEAR(dets[1].score, 0.7, 1e-6);
        EXPECT_NEAR(dets[1].box[0], 64 - 8, 1e-4);
        EXPECT(largestFace(dets) == 0);
        Detection d = dets[0];
        scaleDetection(&d, 0.5f);
        EXPECT_NEAR(d.box[2], (80 + 4 * 8) * 2, 1e-4);
        EXPECT_NEAR(d.kps[4][1], (40 + 4.5 * 8) * 2, 1e-4);
    }
}

// ArcFace模板（与Vision.cpp相同），用于构造已知的关键点。
constexpr float kTemplate[5][2] = {{38.2946f, 51.6963f}, {73.5318f, 51.5014f}, {56.0252f, 71.7366f},
                                   {41.5493f, 92.3655f}, {70.7299f, 92.2041f}};

void testAlign() {
    // 亮度等于横坐标（取模前不超过255）的帧；关键点是模板放大s倍再平移(ox, oy)，
    // 对齐图像素(x, y)应取自正立图像(s * x + ox, s * y + oy)，亮度即s * x + ox。
    const YuvFrame f = makeFrame(300, 300, [](int x, int) { return uint8_t(x < 255 ? x : 255); });
    std::vector<float> out(size_t(kAlignSize) * kAlignSize * 3);
    const size_t plane = size_t(kAlignSize) * kAlignSize;
    for (float s : {1.f, 2.f}) {
        const float ox = 20, oy = 30;
        float kps[5][2];
        for (int k = 0; k < 5; k++) kps[k][0] = kTemplate[k][0] * s + ox, kps[k][1] = kTemplate[k][1] * s + oy;
        makeAlignedInput(f, {0, 300, 300}, kps, out.data());
        for (int x : {0, 50, 111}) {
            const float y = std::min(255.f, s * float(x) + ox);
            for (int c = 0; c < 3; c++) EXPECT_NEAR(out[c * plane + size_t(60) * kAlignSize + x], (y - 127.5) / 127.5, 2e-3);
        }
    }
}

void testLiveness() {
    // 色度偏红的均匀帧：输出为BGR、0~255。
    const YuvFrame f = makeFrame(640, 480, [](int, int) { return uint8_t(100); }, 128, 178);
    Detection d;
    d.box[0] = 250, d.box[1] = 150, d.box[2] = 390, d.box[3] = 330;
    std::vector<float> out(size_t(kLiveSize) * kLiveSize * 3);
    const size_t plane = size_t(kLiveSize) * kLiveSize;
    makeLivenessInput(f, {0, 640, 480}, d, 2.7f, out.data());
    EXPECT_NEAR(out[0], 100.0, 0.01);                          // B
    EXPECT_NEAR(out[plane], 100 - 0.714136 * 50, 0.01);        // G
    EXPECT_NEAR(out[2 * plane], 100 + 1.402 * 50, 0.01);       // R
    // 人脸在画面角上、放大倍数又大：取块缩小倍数并平移进画面。
    d.box[0] = 0, d.box[1] = 0, d.box[2] = 200, d.box[3] = 240;
    makeLivenessInput(f, {0, 640, 480}, d, 4.0f, out.data());
    EXPECT_NEAR(out[plane - 1], 100.0, 0.01);
}

void testPreview() {
    // 左半边暗、右半边亮的横向帧。预览取中央正方形并左右镜像，所以预览左侧亮、右侧暗。
    const YuvFrame f = makeFrame(640, 480, [](int x, int) { return uint8_t(x < 320 ? 0 : 255); });
    const int w = 100, h = 100, stride = 128;
    std::vector<uint8_t> rgba(size_t(stride) * h * 4, 0);
    renderPreview(f, {0, 640, 480}, rgba.data(), w, h, stride);
    auto px = [&](int x, int y, int c) { return rgba[(size_t(y) * stride + x) * 4 + c]; };
    EXPECT(px(10, 50, 0) == 255 && px(10, 50, 1) == 255 && px(10, 50, 2) == 255);
    EXPECT(px(89, 50, 0) == 0);
    EXPECT(px(50, 0, 3) == 255);
    // 行距以外的像素不写。
    EXPECT(px(w, 50, 3) == 0);
}

void testGeometry() {
    Detection d;
    const float kps[5][2] = {{40, 50}, {80, 50}, {60, 70}, {45, 90}, {75, 90}};
    for (int k = 0; k < 5; k++) d.kps[k][0] = kps[k][0], d.kps[k][1] = kps[k][1];
    FaceGeometry g = faceGeometry(d);
    EXPECT_NEAR(g.eyeDistance, 40, 1e-5);
    EXPECT_NEAR(g.roll, 0, 1e-5);
    EXPECT_NEAR(g.yaw, 0, 1e-6);
    EXPECT_NEAR(g.pitch, 0, 1e-6);
    // 鼻尖偏向画面右侧：yaw为正（用户向自己的左侧转头）。
    d.kps[2][0] = 68;
    EXPECT_NEAR(faceGeometry(d).yaw, 0.2, 1e-6);
    // 鼻尖靠近两眼连线：pitch为负（抬头）。
    d.kps[2][0] = 60, d.kps[2][1] = 60;
    EXPECT(faceGeometry(d).pitch < 0);
    // 两眼连线倾斜。
    d.kps[1][1] = 60;
    EXPECT_NEAR(faceGeometry(d).roll, std::atan2(10.0, 40.0) * 180 / M_PI, 1e-4);
}

Detection kpsDetection(const float k[5][2]) {
    Detection d;
    for (int i = 0; i < 5; i++) d.kps[i][0] = k[i][0], d.kps[i][1] = k[i][1];
    return d;
}

void testIsUpright() {
    const float up[5][2] = {{40, 50}, {80, 50}, {60, 70}, {45, 90}, {75, 90}};
    EXPECT(isUpright(kpsDetection(up)));
    // 绕(60, 70)旋转后的关键点：30度仍算正立（头部歪斜，交给侧倾门槛），50、90、180度不算。
    auto rotated = [&](double deg) {
        const double a = deg * M_PI / 180, c = std::cos(a), s = std::sin(a);
        float k[5][2];
        for (int i = 0; i < 5; i++) {
            const double x = up[i][0] - 60, y = up[i][1] - 70;
            k[i][0] = float(60 + c * x - s * y), k[i][1] = float(70 + s * x + c * y);
        }
        return kpsDetection(k);
    };
    EXPECT(isUpright(rotated(30)) && isUpright(rotated(-30)));
    EXPECT(!isUpright(rotated(50)) && !isUpright(rotated(90)) && !isUpright(rotated(-90)) && !isUpright(rotated(180)));
    // 两眼连线水平、嘴却在眼睛上方：倒置人脸上错乱的关键点。
    const float flipped[5][2] = {{40, 90}, {80, 90}, {60, 70}, {45, 50}, {75, 50}};
    EXPECT(!isUpright(kpsDetection(flipped)));
    // 嘴离两眼连线太近。
    const float flat[5][2] = {{40, 50}, {80, 50}, {60, 55}, {45, 60}, {75, 60}};
    EXPECT(!isUpright(kpsDetection(flat)));
}

// 把正立图像P（宽W、高H）按rotation存成相机帧：Upright{rotation}转正后应得到P。
YuvFrame rotatedFrame(const YuvFrame& p, int rotation) {
    const int fw = rotation % 180 ? p.height : p.width, fh = rotation % 180 ? p.width : p.height;
    YuvFrame f = makeFrame(fw, fh, [](int, int) { return uint8_t(0); });
    const Upright up{rotation, fw, fh};
    for (int y = 0; y < p.height; y++)
        for (int x = 0; x < p.width; x++) {
            float fx, fy;
            up.toFrame(float(x), float(y), &fx, &fy);
            f.y[size_t(fy) * fw + size_t(fx)] = p.y[size_t(y) * p.width + x];
        }
    return f;
}

void testRotationConsistency() {
    // 横向的图案帧；色度取中性，使结果只取决于亮度的双线性采样。
    const YuvFrame p = makeFrame(640, 480, [](int x, int y) { return uint8_t((x * 7 + y * 13 + (x * y) / 97) & 255); });
    std::vector<float> det0(size_t(3) * kDetSize * kDetSize), det(det0.size());
    std::vector<float> al0(size_t(3) * kAlignSize * kAlignSize), al(al0.size());
    std::vector<float> lv0(size_t(3) * kLiveSize * kLiveSize), lv(lv0.size());
    std::vector<uint8_t> pv0(size_t(64) * 64 * 4), pv(pv0.size());
    float kps[5][2];
    for (int k = 0; k < 5; k++) kps[k][0] = kTemplate[k][0] * 1.7f + 250, kps[k][1] = kTemplate[k][1] * 1.7f + 120;
    Detection d;
    d.box[0] = 240, d.box[1] = 110, d.box[2] = 450, d.box[3] = 330;
    makeDetInput(p, {0, 640, 480}, det0.data());
    makeAlignedInput(p, {0, 640, 480}, kps, al0.data());
    makeLivenessInput(p, {0, 640, 480}, d, 2.7f, lv0.data());
    renderPreview(p, {0, 640, 480}, pv0.data(), 64, 64, 64);
    for (int r : {90, 180, 270}) {
        const YuvFrame f = rotatedFrame(p, r);
        const Upright up{r, f.width, f.height};
        EXPECT(up.width() == 640 && up.height() == 480);
        makeDetInput(f, up, det.data());
        makeAlignedInput(f, up, kps, al.data());
        makeLivenessInput(f, up, d, 2.7f, lv.data());
        renderPreview(f, up, pv.data(), 64, 64, 64);
        double e = 0;
        for (size_t i = 0; i < det.size(); i++) e = std::max(e, double(std::fabs(det[i] - det0[i])));
        EXPECT_NEAR(e, 0, 1e-4);
        e = 0;
        for (size_t i = 0; i < al.size(); i++) e = std::max(e, double(std::fabs(al[i] - al0[i])));
        EXPECT_NEAR(e, 0, 1e-3);
        e = 0;
        for (size_t i = 0; i < lv.size(); i++) e = std::max(e, double(std::fabs(lv[i] - lv0[i])));
        EXPECT_NEAR(e, 0, 0.05);
        int pe = 0;
        for (size_t i = 0; i < pv.size(); i++) pe = std::max(pe, std::abs(int(pv[i]) - int(pv0[i])));
        EXPECT(pe <= 1);
    }
}

void testBrightnessAndVectors() {
    const YuvFrame f = makeFrame(64, 64, [](int x, int) { return uint8_t(x < 32 ? 40 : 200); });
    Detection d;
    d.box[0] = 0, d.box[1] = 0, d.box[2] = 64, d.box[3] = 64;
    EXPECT_NEAR(faceBrightness(f, {0, 64, 64}, d), 120, 3);
    std::vector<float> v = {3, 4};
    l2Normalize(&v);
    EXPECT_NEAR(v[0], 0.6, 1e-6);
    EXPECT_NEAR(cosine(v, v), 1, 1e-6);
    EXPECT_NEAR(cosine(v, {1, 0, 0}), -1, 0);
}

}  // namespace

int main() {
    testUpright();
    testDetInput();
    testDecode();
    testAlign();
    testLiveness();
    testPreview();
    testGeometry();
    testIsUpright();
    testRotationConsistency();
    testBrightnessAndVectors();
    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("all checks passed\n");
    return 0;
}
