/* SPDX-License-Identifier: Apache-2.0 */
/*
 * gaokun3相机HAL：JPEG输出的EXIF（APP1）生成。
 *
 * 精简TIFF/EXIF 2.32写入器（vendor模块不能链接平台libexif），支持IFD0（厂商、
 * 型号、日期）、EXIF IFD（曝光、ISO、闪光、模式、尺寸）、可选GPS IFD及带JPEG
 * 缩略图的IFD1。
 *
 * 方向：像素已按JPEG_ORIENTATION旋转（Session.cpp）。已旋转时写0（未定义），
 * 未旋转时写1；Android约定HAL旋转像素后不设方向标志，CTS将0视为像素已旋转。
 * 焦距与光圈与特性及结果元数据保持一致（Metadata.h的lensParams()）。
 */
#pragma once

#include <cstdint>
#include <ctime>
#include <optional>
#include <string>
#include <vector>

namespace gaokun3 {

struct ExifGps {
	double latitude = 0.0;     /* 度，北纬为正 */
	double longitude = 0.0;    /* 度，东经为正 */
	double altitude = 0.0;     /* 海拔，米 */
	int64_t timestamp = 0;     /* UTC秒 */
	std::string method;        /* 定位方式，如"GPS" */
};

struct ExifInfo {
	std::string make;
	std::string model;
	time_t captureTime = 0;    /* 系统时间 */
	int32_t subsecMs = -1;     /* captureTime的毫秒部分，-1表示无 */
	int32_t width = 0;         /* 旋转后的JPEG尺寸 */
	int32_t height = 0;
	int64_t exposureNs = 0;    /* 0 = unknown */
	int32_t iso = 0;           /* 0 = unknown */
	bool hasFlash = false;
	bool flashFired = false;
	uint8_t flashMode = 0;     /* EXIF闪光模式位：1强制闪光，2强制不闪，3自动 */
	bool manualExposure = false;
	bool manualWhiteBalance = false;
	bool rotated = false;      /* HAL已旋转像素时为true（方向写0） */
	float focalLengthMm = 0.0f;   /* 0 = unknown */
	float fNumber = 0.0f;         /* 0 = unknown */
	std::optional<ExifGps> gps;
	std::vector<uint8_t> thumbnail;   /* 缩略图JPEG，空表示无 */
};

/*
 * 构造供jpeg_write_marker()使用的APP1载荷（"Exif\0\0"后接TIFF数据）。缩略图超出
 * 64KB段上限时自动省略，并通过*withThumbnail返回结果；定位方式截断至kMaxGpsMethod字节。
 */
constexpr size_t kMaxGpsMethod = 64;
std::vector<uint8_t> buildExifApp1(const ExifInfo &info, bool *withThumbnail = nullptr);

} /* namespace gaokun3 */
