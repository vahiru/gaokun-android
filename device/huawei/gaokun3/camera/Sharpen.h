/* SPDX-License-Identifier: Apache-2.0 */
/*
 * gaokun3相机HAL：带门限的反锐化掩模亮度锐化与亮度降噪。
 *
 * 硬件ISP锐化位于IPE（需经ICP使用），IFE输出的NV12未锐化。本模块在缩放至输出
 * 分辨率后仅处理Y平面：out = y + amount × coring(y − blur(y))。blur采用二项式核
 * （FAST为3×3，HIGH_QUALITY为5×5）；coring抑制不超过门限的微幅起伏以防放大噪声。
 * 门限取配置值与噪声估计estimateNoise()约2倍的较大者，随增益提高同步降低amount。
 * 拍照另提供亮度降噪denoiseLuma()（3×3 ε滤波，门限按噪声估计计算）。
 */
#pragma once

#include <cstdint>
#include <vector>

namespace gaokun3 {

struct SharpenParams {
	int radius = 0;        /* 0表示不锐化；1为3×3，2为5×5 */
	int amountQ4 = 0;      /* Q4定点数强度（实际强度乘16） */
	int threshold = 0;     /* 门限，亮度级 */
};

/*
 * 根据ANDROID_EDGE_MODE与当前帧模拟增益选择锐化参数；debugScale乘在强度上
 * （来自调试属性debug.gaokun3.camera.sharpen，0表示关闭）。
 */
SharpenParams sharpenParams(uint8_t edgeMode, double gain, double debugScale);

/*
 * 读取src（行宽ss）的w×h亮度平面，锐化后写入dst（行宽ds）。src与dst不可重叠；
 * dst仅写不读（适用于gralloc映射）；scratch跨帧复用以避免逐帧分配。
 */
void sharpenLuma(const uint8_t *src, int ss, uint8_t *dst, int ds, int w, int h,
		 const SharpenParams &p, std::vector<uint16_t> &scratch);

/*
 * 估计亮度噪声标准差（亮度级）：对采样点计算Immerkær 3×3拉普拉斯差分绝对值的
 * 中位数并按高斯分布换算，以平坦区域为主导抑制纹理干扰。
 */
double estimateNoise(const uint8_t *y, int stride, int w, int h);

/*
 * 3×3 ε滤波：对与中心像素差值不超过t的邻域像素（含自身）求均值，在平滑平坦区域
 * 噪声的同时保留幅度大于t的边缘。按行拆分为4线程并行处理；src与dst不可重叠。
 */
void denoiseLuma(const uint8_t *src, int ss, uint8_t *dst, int ds, int w, int h, int t);

} /* namespace gaokun3 */
