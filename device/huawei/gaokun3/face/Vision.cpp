// SPDX-License-Identifier: Apache-2.0
#include "Vision.h"

#include <algorithm>
#include <cmath>

namespace gaokun3::face {
namespace {

// ArcFace的5点模板（112x112）。
constexpr float kArcfaceDst[5][2] = {{38.2946f, 51.6963f}, {73.5318f, 51.5014f}, {56.0252f, 71.7366f},
                                     {41.5493f, 92.3655f}, {70.7299f, 92.2041f}};
constexpr int kStrides[3] = {8, 16, 32};
constexpr int kAnchors = 2;

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

// 平面的双线性采样；坐标超出平面时取边缘值。
inline float sample(const uint8_t* p, int stride, int pix, int w, int h, float x, float y) {
    x = clampf(x, 0.f, float(w - 1));
    y = clampf(y, 0.f, float(h - 1));
    const int x0 = int(x), y0 = int(y);
    const int x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
    const float ax = x - float(x0), ay = y - float(y0);
    const float a = p[y0 * stride + x0 * pix], b = p[y0 * stride + x1 * pix];
    const float c = p[y1 * stride + x0 * pix], d = p[y1 * stride + x1 * pix];
    return (a + (b - a) * ax) * (1.f - ay) + (c + (d - c) * ax) * ay;
}

// 帧坐标处的RGB（全范围BT.601）。色度平面的采样点位于两个亮度像素之间。
inline void rgbAt(const YuvFrame& f, float fx, float fy, float rgb[3]) {
    const float Y = sample(f.y.data(), f.yStride, 1, f.width, f.height, fx, fy);
    const int cw = (f.width + 1) / 2, ch = (f.height + 1) / 2;
    const float cx = (fx - 0.5f) * 0.5f, cy = (fy - 0.5f) * 0.5f;
    const float U = sample(f.u.data(), f.uvStride, f.uvPixelStride, cw, ch, cx, cy) - 128.f;
    const float V = sample(f.v.data(), f.uvStride, f.uvPixelStride, cw, ch, cx, cy) - 128.f;
    rgb[0] = clampf(Y + 1.402f * V, 0.f, 255.f);
    rgb[1] = clampf(Y - 0.344136f * U - 0.714136f * V, 0.f, 255.f);
    rgb[2] = clampf(Y + 1.772f * U, 0.f, 255.f);
}

// 最小二乘相似变换（Umeyama）：src -> dst，2x3。
void umeyama(const float src[5][2], const float dst[5][2], double M[2][3]) {
    double ms[2] = {0, 0}, md[2] = {0, 0};
    for (int i = 0; i < 5; i++) {
        ms[0] += src[i][0], ms[1] += src[i][1], md[0] += dst[i][0], md[1] += dst[i][1];
    }
    for (double& v : ms) v /= 5;
    for (double& v : md) v /= 5;
    // 2x2协方差 cov = sum(d0 * s0^T) / n，以及源点方差
    double cov[2][2] = {{0, 0}, {0, 0}}, varS = 0;
    for (int i = 0; i < 5; i++) {
        const double s0[2] = {src[i][0] - ms[0], src[i][1] - ms[1]};
        const double d0[2] = {dst[i][0] - md[0], dst[i][1] - md[1]};
        for (int r = 0; r < 2; r++)
            for (int c = 0; c < 2; c++) cov[r][c] += d0[r] * s0[c] / 5;
        varS += (s0[0] * s0[0] + s0[1] * s0[1]) / 5;
    }
    // 二维情形的闭式解：旋转角取 atan2(c10 - c01, c00 + c11)，缩放为 |(c00 + c11, c10 - c01)| / varS。
    // 镜像（det < 0）不会出现在人脸关键点上，不作处理。
    const double a = cov[0][0] + cov[1][1], b = cov[1][0] - cov[0][1];
    const double norm = std::sqrt(a * a + b * b);
    const double scale = varS > 0 ? norm / varS : 0;
    const double cs = norm > 0 ? a / norm : 1, sn = norm > 0 ? b / norm : 0;
    M[0][0] = scale * cs, M[0][1] = -scale * sn;
    M[1][0] = scale * sn, M[1][1] = scale * cs;
    M[0][2] = md[0] - (M[0][0] * ms[0] + M[0][1] * ms[1]);
    M[1][2] = md[1] - (M[1][0] * ms[0] + M[1][1] * ms[1]);
}

}  // namespace

void Upright::toFrame(float ux, float uy, float* fx, float* fy) const {
    switch (rotation) {
        case 90: *fx = uy, *fy = float(frameH - 1) - ux; break;
        case 180: *fx = float(frameW - 1) - ux, *fy = float(frameH - 1) - uy; break;
        case 270: *fx = float(frameW - 1) - uy, *fy = ux; break;
        default: *fx = ux, *fy = uy; break;
    }
}

float makeDetInput(const YuvFrame& frame, const Upright& up, float* out) {
    const int W = up.width(), H = up.height();
    const float scale = float(kDetSize) / float(std::max(W, H));
    const int nw = int(std::lround(W * scale)), nh = int(std::lround(H * scale));
    // 与双线性缩放相同的像素中心对齐：目标像素x对应源坐标(x + 0.5) * W / nw - 0.5。
    const float rx = float(W) / float(nw), ry = float(H) / float(nh);
    const size_t plane = size_t(kDetSize) * kDetSize;
    const float black = -127.5f / 128.f;
    for (int dy = 0; dy < kDetSize; dy++) {
        for (int dx = 0; dx < kDetSize; dx++) {
            const size_t i = size_t(dy) * kDetSize + dx;
            if (dx >= nw || dy >= nh) {
                out[i] = out[plane + i] = out[2 * plane + i] = black;
                continue;
            }
            float fx, fy, rgb[3];
            up.toFrame((dx + 0.5f) * rx - 0.5f, (dy + 0.5f) * ry - 0.5f, &fx, &fy);
            rgbAt(frame, fx, fy, rgb);
            for (int c = 0; c < 3; c++) out[c * plane + i] = (rgb[c] - 127.5f) / 128.f;
        }
    }
    return scale;
}

std::vector<Detection> decodeDetections(const DetOutputs& o, float scoreThreshold, float nmsThreshold) {
    std::vector<Detection> all;
    for (int si = 0; si < 3; si++) {
        const int s = kStrides[si], n = kDetSize / s;
        const float* sc = o.scores[si];
        const float* bb = o.boxes[si];
        const float* kp = o.kps[si];
        if (!sc || !bb || !kp) continue;
        for (int cell = 0; cell < n * n; cell++) {
            const float cx = float((cell % n) * s), cy = float((cell / n) * s);
            for (int a = 0; a < kAnchors; a++) {
                const int i = cell * kAnchors + a;
                if (sc[i] < scoreThreshold) continue;
                Detection d;
                d.score = sc[i];
                d.box[0] = cx - bb[4 * i + 0] * s;
                d.box[1] = cy - bb[4 * i + 1] * s;
                d.box[2] = cx + bb[4 * i + 2] * s;
                d.box[3] = cy + bb[4 * i + 3] * s;
                for (int k = 0; k < 5; k++) {
                    d.kps[k][0] = cx + kp[10 * i + 2 * k] * s;
                    d.kps[k][1] = cy + kp[10 * i + 2 * k + 1] * s;
                }
                all.push_back(d);
            }
        }
    }
    std::sort(all.begin(), all.end(), [](const Detection& a, const Detection& b) { return a.score > b.score; });
    std::vector<Detection> keep;
    auto area = [](const Detection& d) {
        return std::max(0.f, d.box[2] - d.box[0]) * std::max(0.f, d.box[3] - d.box[1]);
    };
    for (const Detection& d : all) {
        bool suppressed = false;
        for (const Detection& k : keep) {
            const float iw = std::min(d.box[2], k.box[2]) - std::max(d.box[0], k.box[0]);
            const float ih = std::min(d.box[3], k.box[3]) - std::max(d.box[1], k.box[1]);
            const float inter = std::max(0.f, iw) * std::max(0.f, ih);
            if (inter / (area(d) + area(k) - inter + 1e-9f) > nmsThreshold) { suppressed = true; break; }
        }
        if (!suppressed) keep.push_back(d);
    }
    return keep;
}

void scaleDetection(Detection* d, float scale) {
    for (float& v : d->box) v /= scale;
    for (auto& p : d->kps) p[0] /= scale, p[1] /= scale;
}

int largestFace(const std::vector<Detection>& dets) {
    int best = -1;
    float bestArea = -1;
    for (size_t i = 0; i < dets.size(); i++) {
        const float a = (dets[i].box[2] - dets[i].box[0]) * (dets[i].box[3] - dets[i].box[1]);
        if (a > bestArea) bestArea = a, best = int(i);
    }
    return best;
}

void makeAlignedInput(const YuvFrame& frame, const Upright& up, const float kps[5][2], float* out) {
    double M[2][3];
    umeyama(kps, kArcfaceDst, M);
    // 逆变换：对齐图像素 -> 正立图像坐标（与warpAffine一样，不做半像素偏移）。
    const double det = M[0][0] * M[1][1] - M[0][1] * M[1][0];
    const double inv[2][2] = {{M[1][1] / det, -M[0][1] / det}, {-M[1][0] / det, M[0][0] / det}};
    const int W = up.width(), H = up.height();
    const size_t plane = size_t(kAlignSize) * kAlignSize;
    for (int y = 0; y < kAlignSize; y++) {
        for (int x = 0; x < kAlignSize; x++) {
            const double tx = x - M[0][2], ty = y - M[1][2];
            const float ux = float(inv[0][0] * tx + inv[0][1] * ty);
            const float uy = float(inv[1][0] * tx + inv[1][1] * ty);
            float rgb[3] = {0, 0, 0};
            if (ux > -1.f && uy > -1.f && ux < float(W) && uy < float(H)) {
                float fx, fy;
                up.toFrame(ux, uy, &fx, &fy);
                rgbAt(frame, fx, fy, rgb);
            }
            const size_t i = size_t(y) * kAlignSize + x;
            for (int c = 0; c < 3; c++) out[c * plane + i] = (rgb[c] - 127.5f) / 127.5f;
        }
    }
}

void makeLivenessInput(const YuvFrame& frame, const Upright& up, const Detection& d, float scale, float* out) {
    const double W = up.width(), H = up.height();
    // SCRFD框 -> 原仓库检测器（RetinaFace）的框：在LFW上拟合的换算（宽x1.133、高x0.852，中心略移）。
    const double w0 = d.box[2] - d.box[0], h0 = d.box[3] - d.box[1];
    const double cx0 = (d.box[0] + d.box[2]) / 2 - 0.014 * w0, cy0 = (d.box[1] + d.box[3]) / 2 + 0.066 * h0;
    const double x1 = cx0 - 1.133 * w0 / 2, y1 = cy0 - 0.852 * h0 / 2;
    const double x2 = cx0 + 1.133 * w0 / 2, y2 = cy0 + 0.852 * h0 / 2;
    // 以下与原仓库的CropImage相同（框为x、y、宽、高，取整向零截断）。
    const int bx = int(x1), by = int(y1), bw = std::max(1, int(x2 - x1 + 1)), bh = std::max(1, int(y2 - y1 + 1));
    const double s = std::min({double(scale), (H - 1) / bh, (W - 1) / bw});
    const double nw = bw * s, nh = bh * s, cx = bx + bw / 2.0, cy = by + bh / 2.0;
    double l = cx - nw / 2, t = cy - nh / 2, r = cx + nw / 2, b = cy + nh / 2;
    if (l < 0) r -= l, l = 0;
    if (t < 0) b -= t, t = 0;
    if (r > W - 1) l -= r - (W - 1), r = W - 1;
    if (b > H - 1) t -= b - (H - 1), b = H - 1;
    const int X0 = int(l), Y0 = int(t), X1 = int(r), Y1 = int(b);
    const float pw = float(X1 - X0 + 1), ph = float(Y1 - Y0 + 1);
    const size_t plane = size_t(kLiveSize) * kLiveSize;
    for (int y = 0; y < kLiveSize; y++) {
        for (int x = 0; x < kLiveSize; x++) {
            // 半像素中心的双线性缩放，坐标限制在取块范围内（与cv2.resize的INTER_LINEAR相同）。
            const float ux = X0 + clampf((x + 0.5f) * pw / kLiveSize - 0.5f, 0.f, pw - 1);
            const float uy = Y0 + clampf((y + 0.5f) * ph / kLiveSize - 0.5f, 0.f, ph - 1);
            float fx, fy, rgb[3];
            up.toFrame(ux, uy, &fx, &fy);
            rgbAt(frame, fx, fy, rgb);
            const size_t i = size_t(y) * kLiveSize + x;
            out[i] = rgb[2], out[plane + i] = rgb[1], out[2 * plane + i] = rgb[0];
        }
    }
}

void renderPreview(const YuvFrame& frame, const Upright& up, uint8_t* rgba, int width, int height, int stride) {
    const float W = float(up.width()), H = float(up.height()), side = std::min(W, H);
    const float x0 = (W - side) / 2, y0 = (H - side) / 2;
    const float sx = side / float(width), sy = side / float(height);
    for (int y = 0; y < height; y++) {
        uint8_t* row = rgba + size_t(y) * size_t(stride) * 4;
        const float uy = y0 + (y + 0.5f) * sy - 0.5f;
        for (int x = 0; x < width; x++) {
            const float ux = x0 + side - 1 - ((x + 0.5f) * sx - 0.5f);
            float fx, fy, rgb[3];
            up.toFrame(ux, uy, &fx, &fy);
            rgbAt(frame, fx, fy, rgb);
            row[4 * x + 0] = uint8_t(rgb[0] + 0.5f);
            row[4 * x + 1] = uint8_t(rgb[1] + 0.5f);
            row[4 * x + 2] = uint8_t(rgb[2] + 0.5f);
            row[4 * x + 3] = 255;
        }
    }
}

FaceGeometry faceGeometry(const Detection& d) {
    FaceGeometry g;
    const float ex = d.kps[1][0] - d.kps[0][0], ey = d.kps[1][1] - d.kps[0][1];
    g.eyeDistance = std::hypot(ex, ey);
    if (g.eyeDistance <= 0) return g;
    g.roll = float(std::atan2(ey, ex) * 180.0 / M_PI);
    const float ux = ex / g.eyeDistance, uy = ey / g.eyeDistance;  // 两眼方向
    const float mx = (d.kps[0][0] + d.kps[1][0]) / 2, my = (d.kps[0][1] + d.kps[1][1]) / 2;
    const float nx = d.kps[2][0] - mx, ny = d.kps[2][1] - my;
    g.yaw = (nx * ux + ny * uy) / g.eyeDistance;
    // 鼻尖到两眼连线、到两嘴角连线的垂直距离
    const float toEyes = std::fabs(-nx * uy + ny * ux);
    const float qx = (d.kps[3][0] + d.kps[4][0]) / 2 - d.kps[2][0], qy = (d.kps[3][1] + d.kps[4][1]) / 2 - d.kps[2][1];
    const float toMouth = std::fabs(-qx * uy + qy * ux);
    if (toEyes > 0 && toMouth > 0) g.pitch = std::log(toEyes / toMouth);
    return g;
}

bool isUpright(const Detection& d) {
    const float ex = d.kps[1][0] - d.kps[0][0], ey = d.kps[1][1] - d.kps[0][1];
    const float dist = std::hypot(ex, ey);
    if (dist <= 0 || std::fabs(std::atan2(ey, ex)) > float(M_PI / 4)) return false;
    // 两眼方向顺时针转90度即正立时的“向下”；嘴角连线中点相对两眼中点在这个方向上的距离。
    // LFW上正立人脸的这个比值最小约0.8，关键点错乱的倒置人脸不超过0.21。
    const float ux = ex / dist, uy = ey / dist;
    const float dx = (d.kps[3][0] + d.kps[4][0] - d.kps[0][0] - d.kps[1][0]) / 2;
    const float dy = (d.kps[3][1] + d.kps[4][1] - d.kps[0][1] - d.kps[1][1]) / 2;
    return -uy * dx + ux * dy >= 0.5f * dist;
}

float faceBrightness(const YuvFrame& frame, const Upright& up, const Detection& d) {
    constexpr int kGrid = 16;
    double sum = 0;
    for (int j = 0; j < kGrid; j++) {
        for (int i = 0; i < kGrid; i++) {
            const float ux = d.box[0] + (d.box[2] - d.box[0]) * (i + 0.5f) / kGrid;
            const float uy = d.box[1] + (d.box[3] - d.box[1]) * (j + 0.5f) / kGrid;
            float fx, fy;
            up.toFrame(ux, uy, &fx, &fy);
            sum += sample(frame.y.data(), frame.yStride, 1, frame.width, frame.height, fx, fy);
        }
    }
    return float(sum / (kGrid * kGrid));
}

void l2Normalize(std::vector<float>* v) {
    double n = 0;
    for (float x : *v) n += double(x) * x;
    n = std::sqrt(n);
    if (n > 0)
        for (float& x : *v) x = float(x / n);
}

float cosine(const std::vector<float>& a, const std::vector<float>& b) {
    if (a.size() != b.size() || a.empty()) return -1.f;
    double s = 0;
    for (size_t i = 0; i < a.size(); i++) s += double(a[i]) * b[i];
    return float(s);
}

}  // namespace gaokun3::face
