/* SPDX-License-Identifier: Apache-2.0 */
/*
 * gaokun3相机HAL：亮度锐化与降噪实现，接口见Sharpen.h。
 */
#include "Sharpen.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <thread>

#include <system/camera_metadata.h>

#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

namespace gaokun3 {

SharpenParams sharpenParams(uint8_t edgeMode, double gain, double debugScale)
{
	SharpenParams p;
	if (edgeMode == ANDROID_EDGE_MODE_OFF || debugScale <= 0.0)
		return p;
	const bool hq = edgeMode == ANDROID_EDGE_MODE_HIGH_QUALITY;
	p.radius = hq ? 2 : 1;
	/*
	 * 增益为1时FAST强度2.0、HIGH_QUALITY强度2.4，基础门限2级；增益增加时强度按
	 * 1/(1 + 0.15·(g − 1))衰减、门限每增1倍增益加0.75级（ISO 1550时强度约1/3，门限约13级）。
	 * 主观标定结论：亮处文字场景2.0优于1.5，2.5过冲明显，1.0与关闭差异微弱。
	 */
	const double g = std::max(gain, 1.0);
	const double amount = (hq ? 2.4 : 2.0) * debugScale / (1.0 + 0.15 * (g - 1.0));
	p.amountQ4 = std::min(static_cast<int>(std::lround(amount * 16.0)), 127);
	p.threshold = static_cast<int>(std::lround(2.0 + 0.75 * (g - 1.0)));
	if (p.amountQ4 <= 0)
		p.radius = 0;
	return p;
}

namespace {

/*
 * 单行锐化：输入中心行c与预填充两侧R项的竖直列和v，输出至out。全程16位运算
 * （NEON每次处理8像素）：列和上限16×255，加权和上限65280，差值±255，乘以
 * amountQ4（上限127）后不超过±32385，无溢出风险。
 */
template<int R>
void sharpenRow(const uint8_t *c, const uint16_t *v, uint8_t *out, int w, int16_t amountQ4,
		int16_t t)
{
	int x = 0;
#if defined(__ARM_NEON)
	/* 自动向量化会将乘法提升至32位（每次4像素），显式NEON保持16位宽度 */
	const int16x8_t tv = vdupq_n_s16(t), av = vdupq_n_s16(amountQ4), zero = vdupq_n_s16(0);
	for (; x + 8 <= w; x += 8) {
		uint16x8_t sum;
		if (R == 1) {
			sum = vaddq_u16(vaddq_u16(vld1q_u16(v + x - 1), vld1q_u16(v + x + 1)),
					vshlq_n_u16(vld1q_u16(v + x), 1));
			sum = vrshrq_n_u16(sum, 4);
		} else {
			const uint16x8_t m0 = vld1q_u16(v + x);
			sum = vaddq_u16(vld1q_u16(v + x - 2), vld1q_u16(v + x + 2));
			sum = vaddq_u16(sum, vshlq_n_u16(vaddq_u16(vld1q_u16(v + x - 1),
								   vld1q_u16(v + x + 1)), 2));
			sum = vaddq_u16(sum, vaddq_u16(vshlq_n_u16(m0, 2), vshlq_n_u16(m0, 1)));
			sum = vrshrq_n_u16(sum, 8);
		}
		const int16x8_t cc = vreinterpretq_s16_u16(vmovl_u8(vld1_u8(c + x)));
		const int16x8_t d = vsubq_s16(cc, vreinterpretq_s16_u16(sum));
		const int16x8_t cd = vaddq_s16(vmaxq_s16(vsubq_s16(d, tv), zero),
					       vminq_s16(vaddq_s16(d, tv), zero));
		const int16x8_t o = vaddq_s16(cc, vrshrq_n_s16(vmulq_s16(cd, av), 4));
		vst1_u8(out + x, vqmovun_s16(o));
	}
#endif
	for (; x < w; x++) {
		uint16_t b;
		if (R == 1)
			b = static_cast<uint16_t>(v[x - 1] + 2 * v[x] + v[x + 1] + 8) >> 4;
		else
			b = static_cast<uint16_t>(v[x - 2] + 4 * v[x - 1] + 6 * v[x] + 4 * v[x + 1] +
						  v[x + 2] + 128) >> 8;
		const int16_t d = static_cast<int16_t>(c[x] - b);
		/* coring：|d|≤t置0，其余向0收缩t */
		const int16_t hi = static_cast<int16_t>(d - t), lo = static_cast<int16_t>(d + t);
		const int16_t cd = static_cast<int16_t>((hi > 0 ? hi : 0) + (lo < 0 ? lo : 0));
		const int16_t o = static_cast<int16_t>(c[x] + ((cd * amountQ4 + 8) >> 4));
		out[x] = static_cast<uint8_t>(o < 0 ? 0 : o > 255 ? 255 : o);
	}
}

} /* namespace */

void sharpenLuma(const uint8_t *src, int ss, uint8_t *dst, int ds, int w, int h,
		 const SharpenParams &p, std::vector<uint16_t> &scratch)
{
	if (p.radius <= 0 || w < 8 || h < 8) {
		for (int y = 0; y < h; y++)
			std::copy(src + static_cast<size_t>(y) * ss, src + static_cast<size_t>(y) * ss + w,
				  dst + static_cast<size_t>(y) * ds);
		return;
	}
	const int r = p.radius;
	/*
	 * 门限不低于噪声估计：白噪声σ经y − blur(y)后标准差约为0.80σ（3×3）或
	 * 0.89σ（5×5），门限取其2倍以抑制噪声放大。
	 */
	SharpenParams q = p;
	const double sigma = estimateNoise(src, ss, w, h);
	q.threshold = std::max(p.threshold, static_cast<int>(std::lround(
						    2.0 * (r == 1 ? 0.80 : 0.89) * sigma)));
	scratch.resize(static_cast<size_t>(w) + 2 * r);
	uint16_t *v = scratch.data() + r;
	auto row = [&](int y) { return src + static_cast<size_t>(std::clamp(y, 0, h - 1)) * ss; };

	for (int y = 0; y < h; y++) {
		/* 竖直方向二项式和，边缘重复边界行 */
		if (r == 1) {
			const uint8_t *a = row(y - 1), *b = row(y), *c = row(y + 1);
			for (int x = 0; x < w; x++)
				v[x] = static_cast<uint16_t>(a[x] + 2 * b[x] + c[x]);
		} else {
			const uint8_t *a = row(y - 2), *b = row(y - 1), *c = row(y), *d = row(y + 1),
				      *e = row(y + 2);
			for (int x = 0; x < w; x++)
				v[x] = static_cast<uint16_t>(a[x] + 4 * b[x] + 6 * c[x] + 4 * d[x] + e[x]);
		}
		/* 水平方向边缘重复边界列和 */
		for (int q = 1; q <= r; q++) {
			v[-q] = v[0];
			v[w - 1 + q] = v[w - 1];
		}
		uint8_t *out = dst + static_cast<size_t>(y) * ds;
		if (r == 1)
			sharpenRow<1>(row(y), v, out, w, static_cast<int16_t>(q.amountQ4),
				      static_cast<int16_t>(q.threshold));
		else
			sharpenRow<2>(row(y), v, out, w, static_cast<int16_t>(q.amountQ4),
				      static_cast<int16_t>(q.threshold));
	}
}

double estimateNoise(const uint8_t *y, int stride, int w, int h)
{
	if (w < 8 || h < 8)
		return 0.0;
	/* 采样约4万个像素点 */
	const double area = static_cast<double>(w - 2) * (h - 2);
	const int step = std::max(1, static_cast<int>(std::sqrt(area / 40000.0)));
	/*
	 * |响应|上限为16×255：用直方图求中位数，与nth_element结果一致，
	 * 但无需存储样本或部分排序，可降低每帧预览开销。
	 */
	constexpr int kMax = 16 * 255;
	std::vector<uint32_t> hist(kMax + 1, 0);
	uint32_t n = 0;
	for (int yy = 1; yy < h - 1; yy += step) {
		const uint8_t *a = y + static_cast<size_t>(yy - 1) * stride;
		const uint8_t *b = a + stride, *c = b + stride;
		for (int xx = 1; xx < w - 1; xx += step) {
			const int r = a[xx - 1] - 2 * a[xx] + a[xx + 1] - 2 * b[xx - 1] + 4 * b[xx] -
				      2 * b[xx + 1] + c[xx - 1] - 2 * c[xx] + c[xx + 1];
			hist[std::abs(r)]++;
			n++;
		}
	}
	if (!n)
		return 0.0;
	/* 求第n/2个（从0计数）：累计频次超过n/2的最小索引 */
	uint32_t acc = 0;
	int mid = 0;
	for (; mid < kMax; mid++) {
		acc += hist[mid];
		if (acc > n / 2)
			break;
	}
	/* 掩模范数为6；中位绝对偏差乘1.4826近似高斯标准差 */
	return 1.4826 * mid / 6.0;
}

void denoiseLuma(const uint8_t *src, int ss, uint8_t *dst, int ds, int w, int h, int t)
{
	auto work = [=](int y0, int y1) {
		for (int y = y0; y < y1; y++) {
			const uint8_t *r0 = src + static_cast<size_t>(std::max(y - 1, 0)) * ss;
			const uint8_t *r1 = src + static_cast<size_t>(y) * ss;
			const uint8_t *r2 = src + static_cast<size_t>(std::min(y + 1, h - 1)) * ss;
			uint8_t *out = dst + static_cast<size_t>(y) * ds;
			for (int x = 0; x < w; x++) {
				const int xm = x > 0 ? x - 1 : x, xp = x < w - 1 ? x + 1 : x;
				const int c = r1[x];
				int sum = 0, n = 0;
				for (const uint8_t *r : { r0, r1, r2 })
					for (int xx : { xm, x, xp }) {
						const int d = r[xx] - c;
						if (d <= t && d >= -t) {
							sum += r[xx];
							n++;
						}
					}
				out[x] = static_cast<uint8_t>((sum + n / 2) / n);
			}
		}
	};
	if (t <= 0) {
		for (int y = 0; y < h; y++)
			std::copy(src + static_cast<size_t>(y) * ss, src + static_cast<size_t>(y) * ss + w,
				  dst + static_cast<size_t>(y) * ds);
		return;
	}
	constexpr int kThreads = 4;
	std::thread th[kThreads - 1];
	for (int i = 1; i < kThreads; i++)
		th[i - 1] = std::thread(work, h * i / kThreads, h * (i + 1) / kThreads);
	work(0, h / kThreads);
	for (auto &x : th)
		x.join();
}

} /* namespace gaokun3 */
