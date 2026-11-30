/* SPDX-License-Identifier: Apache-2.0 */
/*
 * gaokun3相机HAL：CameraCharacteristics与请求/结果元数据构造。
 *
 * 必填标签清单参照AOSP CameraCharacteristics规范及libcamera Android HAL
 * （src/android/camera_capabilities.cpp），缺失必填项会导致框架静默丢弃相机设备。
 */
#include "Metadata.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>

#include <aidl/android/hardware/camera/device/RequestTemplate.h>
#include <log/log.h>
#include <system/graphics.h>

using ::aidl::android::hardware::camera::device::RequestTemplate;
using ::aidl::android::hardware::camera::device::StreamConfiguration;
using ::aidl::android::hardware::camera::device::StreamRotation;
using ::aidl::android::hardware::camera::device::StreamType;
using ::aidl::android::hardware::graphics::common::PixelFormat;

namespace gaokun3 {

std::vector<uint8_t> pack(const camera_metadata_t *m)
{
	size_t n = get_camera_metadata_compact_size(m);
	std::vector<uint8_t> out(n);
	camera_metadata_t *dst = copy_camera_metadata(out.data(), n, m);
	if (!dst) {
		ALOGE("pack: copy_camera_metadata 失败 (size=%zu)", n);
		out.clear();
	}
	return out;
}

namespace {

const camera_metadata_ro_entry_t *findEntry(const std::vector<uint8_t> &requestSettings,
					    uint32_t tag, uint8_t type,
					    camera_metadata_ro_entry_t *e)
{
	if (requestSettings.empty())
		return nullptr;
	const camera_metadata_t *m =
		reinterpret_cast<const camera_metadata_t *>(requestSettings.data());
	if (find_camera_metadata_ro_entry(m, tag, e) != 0 || !e->count || e->type != type)
		return nullptr;
	return e;
}

} /* namespace */

double requestEntryDouble(const std::vector<uint8_t> &requestSettings, uint32_t tag, size_t index)
{
	camera_metadata_ro_entry_t e;
	return findEntry(requestSettings, tag, TYPE_DOUBLE, &e) && e.count > index ? e.data.d[index]
										  : NAN;
}

std::string requestEntryBytes(const std::vector<uint8_t> &requestSettings, uint32_t tag)
{
	camera_metadata_ro_entry_t e;
	if (!findEntry(requestSettings, tag, TYPE_BYTE, &e))
		return {};
	std::string s(reinterpret_cast<const char *>(e.data.u8), e.count);
	s.erase(std::find(s.begin(), s.end(), '\0'), s.end());
	return s;
}

int64_t requestEntryInt64(const std::vector<uint8_t> &requestSettings, uint32_t tag, int64_t def)
{
	camera_metadata_ro_entry_t e;
	return findEntry(requestSettings, tag, TYPE_INT64, &e) ? e.data.i64[0] : def;
}

float requestEntryFloat(const std::vector<uint8_t> &requestSettings, uint32_t tag, float def,
			size_t index)
{
	camera_metadata_ro_entry_t e;
	return findEntry(requestSettings, tag, TYPE_FLOAT, &e) && e.count > index ? e.data.f[index]
										   : def;
}

bool requestEntryRationals(const std::vector<uint8_t> &requestSettings, uint32_t tag, float *out,
			   size_t n)
{
	camera_metadata_ro_entry_t e;
	if (!findEntry(requestSettings, tag, TYPE_RATIONAL, &e) || e.count != n)
		return false;
	for (size_t i = 0; i < n; i++) {
		if (e.data.r[i].denominator == 0)
			return false;
		out[i] = static_cast<float>(e.data.r[i].numerator) /
			 static_cast<float>(e.data.r[i].denominator);
	}
	return true;
}

int32_t requestEntryInt(const std::vector<uint8_t> &requestSettings,
			uint32_t tag, int32_t def, size_t index)
{
	if (requestSettings.empty())
		return def;

	/* AIDL CameraMetadata为camera_metadata_t序列化字节流，可直接按只读视图解析。 */
	const camera_metadata_t *m =
		reinterpret_cast<const camera_metadata_t *>(requestSettings.data());
	camera_metadata_ro_entry_t e;
	if (find_camera_metadata_ro_entry(m, tag, &e) != 0)
		return def;

	if (e.count <= index)
		return def;
	if (e.type == TYPE_INT32)
		return e.data.i32[index];
	if (e.type == TYPE_BYTE)
		return e.data.u8[index];

	ALOGW("请求里的 tag %u 类型是 %d，不是整数类型 —— 用默认值 %d",
	      tag, static_cast<int>(e.type), def);
	return def;
}

namespace {

/*
 * 对外声明支持的像素格式：libcamera输出NV12，本HAL经libyuv裁剪缩放及libjpeg编码
 * 交付以下Android格式。
 */
constexpr int32_t kFormats[] = {
	HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED,
	HAL_PIXEL_FORMAT_YCBCR_420_888,
	HAL_PIXEL_FORMAT_BLOB,          /* JPEG */
};

void addStreamConfigs(camera_metadata_t **m, const SensorFacts &f)
{
	std::vector<int32_t> cfgs;
	for (int32_t fmt : kFormats) {
		for (const auto &s : f.outputSizes) {
			cfgs.push_back(fmt);
			cfgs.push_back(s.first);
			cfgs.push_back(s.second);
			cfgs.push_back(ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT);
		}
	}
	add_camera_metadata_entry(*m, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,
				  cfgs.data(), cfgs.size());

	std::vector<int64_t> dur, st;
	for (int32_t fmt : kFormats) {
		for (const auto &s : f.outputSizes) {
			const size_t i = &s - f.outputSizes.data();
			dur.push_back(fmt);
			dur.push_back(s.first);
			dur.push_back(s.second);
			dur.push_back(i < f.minFrameDurationsNs.size() ? f.minFrameDurationsNs[i]
								       : f.minFrameDurationNs);

			st.push_back(fmt);
			st.push_back(s.first);
			st.push_back(s.second);
			/* 仅BLOB（JPEG）存在阻塞编码停顿，其余流停顿时长必须为0。 */
			st.push_back(fmt == HAL_PIXEL_FORMAT_BLOB ? 200000000LL : 0LL);
		}
	}
	add_camera_metadata_entry(*m, ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS,
				  dur.data(), dur.size());
	add_camera_metadata_entry(*m, ANDROID_SCALER_AVAILABLE_STALL_DURATIONS,
				  st.data(), st.size());
}

} /* namespace */

std::vector<uint8_t> buildCharacteristics(const SensorFacts &f)
{
	/* 预留充足条目与数据空间：add_camera_metadata_entry空间不足时会静默失败。 */
	camera_metadata_t *m = allocate_camera_metadata(128, 16384);
	if (!m) {
		ALOGE("allocate_camera_metadata 失败");
		return {};
	}

	/* 传感器几何 */
	/*
	 * The outputs' shared field of view (SensorFacts::fov*) is all Android
	 * sees of the sensor: pixel array, pre-correction and active array alike,
	 * at (0,0). Without distortion correction the two arrays must be equal,
	 * and CameraX uses the active array's left edge as an offset for its
	 * metering regions. The HAL maps back into the libcamera frame itself.
	 */
	const int32_t activeArray[] = { 0, 0, f.fovW, f.fovH };
	add_camera_metadata_entry(m, ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE,
				  activeArray, 4);
	add_camera_metadata_entry(m, ANDROID_SENSOR_INFO_PRE_CORRECTION_ACTIVE_ARRAY_SIZE,
				  activeArray, 4);
	const int32_t pixelArray[] = { f.fovW, f.fovH };
	add_camera_metadata_entry(m, ANDROID_SENSOR_INFO_PIXEL_ARRAY_SIZE,
				  pixelArray, 2);
	/* The declared pixel array times the pixel size, in mm (see Device::init()). */
	if (f.unitCellW > 0 && f.unitCellH > 0) {
		const float physicalSize[] = { f.fovW * (f.unitCellW / 1e6f),
					       f.fovH * (f.unitCellH / 1e6f) };
		add_camera_metadata_entry(m, ANDROID_SENSOR_INFO_PHYSICAL_SIZE,
					  physicalSize, 2);
	}
	const int32_t orientation = f.orientation;
	add_camera_metadata_entry(m, ANDROID_SENSOR_ORIENTATION, &orientation, 1);

	const uint8_t facing = f.frontFacing ? ANDROID_LENS_FACING_FRONT
					     : ANDROID_LENS_FACING_BACK;
	add_camera_metadata_entry(m, ANDROID_LENS_FACING, &facing, 1);

	/* [raw, processed(非停顿), processedStall]：不提供RAW；避免使用GNU复合字面量扩展。 */
	const int32_t maxOutStreams[] = { 0, 2, 1 };
	add_camera_metadata_entry(m, ANDROID_REQUEST_MAX_NUM_OUTPUT_STREAMS,
				  maxOutStreams, 3);

	/* 流配置 */
	addStreamConfigs(&m, f);

	/* 所有探测配置共同支持的最大帧长 */
	const int64_t maxFrameDuration = f.manualSensor ? f.maxFrameDurationNs : 1000000000LL;
	add_camera_metadata_entry(m, ANDROID_SENSOR_INFO_MAX_FRAME_DURATION,
				  &maxFrameDuration, 1);
	if (f.manualSensor) {
		const int64_t expRange[] = { f.exposureMinNs, f.exposureMaxNs };
		add_camera_metadata_entry(m, ANDROID_SENSOR_INFO_EXPOSURE_TIME_RANGE, expRange, 2);
		const int32_t isoRange[] = { f.isoMin, f.isoMax };
		add_camera_metadata_entry(m, ANDROID_SENSOR_INFO_SENSITIVITY_RANGE, isoRange, 2);
		/* 全部使用模拟增益 */
		add_camera_metadata_entry(m, ANDROID_SENSOR_MAX_ANALOG_SENSITIVITY, &f.isoMax, 1);
	}

	/*
	 * 能力声明与硬件等级（LIMITED，不使用LEGACY以避开旧版兼容路径假设）。
	 * 声明MANUAL_SENSOR时按规范同时声明READ_SENSOR_SETTINGS，每帧上报实际传感器与镜头参数。
	 */
	const uint8_t caps[] = { ANDROID_REQUEST_AVAILABLE_CAPABILITIES_BACKWARD_COMPATIBLE,
				 ANDROID_REQUEST_AVAILABLE_CAPABILITIES_MANUAL_SENSOR,
				 ANDROID_REQUEST_AVAILABLE_CAPABILITIES_READ_SENSOR_SETTINGS };
	add_camera_metadata_entry(m, ANDROID_REQUEST_AVAILABLE_CAPABILITIES, caps,
				  f.manualSensor ? 3 : 1);
	const uint8_t level = ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL_LIMITED;
	add_camera_metadata_entry(m, ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL, &level, 1);

	const int32_t partialCount = 1;
	add_camera_metadata_entry(m, ANDROID_REQUEST_PARTIAL_RESULT_COUNT, &partialCount, 1);
	const uint8_t pipelineDepth = 4;
	add_camera_metadata_entry(m, ANDROID_REQUEST_PIPELINE_MAX_DEPTH, &pipelineDepth, 1);

	/*
	 * 3A能力：AE/AWB由IPA实现，AF仅在探测到VCM（后摄dw9714）时启用。
	 * AF_AVAILABLE_MODES非OFF条目与LENS_INFO_MINIMUM_FOCUS_DISTANCE > 0须成对声明，
	 * 否则框架或CameraX会误判定焦能力。具备闪光灯时须同时声明ON_AUTO_FLASH与ON_ALWAYS_FLASH。
	 */
	const bool hasFlash = !f.flashLed.empty();
	std::vector<uint8_t> aeModes = { ANDROID_CONTROL_AE_MODE_ON };
	if (hasFlash)
		aeModes.insert(aeModes.end(), { ANDROID_CONTROL_AE_MODE_ON_AUTO_FLASH,
						ANDROID_CONTROL_AE_MODE_ON_ALWAYS_FLASH });
	if (f.manualSensor)
		aeModes.push_back(ANDROID_CONTROL_AE_MODE_OFF);
	add_camera_metadata_entry(m, ANDROID_CONTROL_AE_AVAILABLE_MODES, aeModes.data(),
				  aeModes.size());
	std::vector<uint8_t> awbModes = { ANDROID_CONTROL_AWB_MODE_AUTO };
	if (f.awbPresets)
		awbModes.insert(awbModes.end(), { ANDROID_CONTROL_AWB_MODE_INCANDESCENT,
						  ANDROID_CONTROL_AWB_MODE_WARM_FLUORESCENT,
						  ANDROID_CONTROL_AWB_MODE_FLUORESCENT,
						  ANDROID_CONTROL_AWB_MODE_DAYLIGHT,
						  ANDROID_CONTROL_AWB_MODE_CLOUDY_DAYLIGHT,
						  ANDROID_CONTROL_AWB_MODE_SHADE });
	/*
	 * AWB_MODE_OFF使用应用指定的COLOR_CORRECTION_GAINS（见Session::apply3aControls()）；
	 * COLOR_CORRECTION_MODE为TRANSFORM_MATRIX时同时应用色彩矩阵，否则沿用关AWB时色温对应的调优矩阵。
	 */
	if (f.awbLock)
		awbModes.push_back(ANDROID_CONTROL_AWB_MODE_OFF);
	add_camera_metadata_entry(m, ANDROID_CONTROL_AWB_AVAILABLE_MODES, awbModes.data(),
				  awbModes.size());
	/* 仅声明已实现的四种AF模式，不声明MACRO/EDOF。 */
	const uint8_t afModesOn[] = { ANDROID_CONTROL_AF_MODE_OFF,
				      ANDROID_CONTROL_AF_MODE_AUTO,
				      ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE,
				      ANDROID_CONTROL_AF_MODE_CONTINUOUS_VIDEO };
	const uint8_t afModesOff[] = { ANDROID_CONTROL_AF_MODE_OFF };
	add_camera_metadata_entry(m, ANDROID_CONTROL_AF_AVAILABLE_MODES,
				  f.hasAf ? afModesOn : afModesOff, f.hasAf ? 4 : 1);
	/* CONTROL_MODE_OFF配合手动曝光关闭AE与AF，保持AWB（见Session::apply3aControls()） */
	const uint8_t controlModes[] = { ANDROID_CONTROL_MODE_AUTO, ANDROID_CONTROL_MODE_OFF };
	add_camera_metadata_entry(m, ANDROID_CONTROL_AVAILABLE_MODES, controlModes,
				  f.manualSensor ? 2 : 1);
	const uint8_t sceneModes[] = { ANDROID_CONTROL_SCENE_MODE_DISABLED };
	add_camera_metadata_entry(m, ANDROID_CONTROL_AVAILABLE_SCENE_MODES, sceneModes, 1);
	const uint8_t effects[] = { ANDROID_CONTROL_EFFECT_MODE_OFF };
	add_camera_metadata_entry(m, ANDROID_CONTROL_AVAILABLE_EFFECTS, effects, 1);
	/* 防频闪50HZ/60HZ/AUTO：由libcamera AE将曝光取整至闪烁周期（见Session::apply3aControls()） */
	const uint8_t antibanding[] = { ANDROID_CONTROL_AE_ANTIBANDING_MODE_OFF,
					ANDROID_CONTROL_AE_ANTIBANDING_MODE_50HZ,
					ANDROID_CONTROL_AE_ANTIBANDING_MODE_60HZ,
					ANDROID_CONTROL_AE_ANTIBANDING_MODE_AUTO };
	add_camera_metadata_entry(m, ANDROID_CONTROL_AE_AVAILABLE_ANTIBANDING_MODES,
				  antibanding, f.antibanding ? 4 : 1);
	const uint8_t vstabModes[] = { ANDROID_CONTROL_VIDEO_STABILIZATION_MODE_OFF };
	add_camera_metadata_entry(m, ANDROID_CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES,
				  vstabModes, 1);
	/* 曝光补偿步进1/3档，范围±2EV（满足Camera2支持补偿时的最低范围要求）。 */
	const int32_t aeCompRange[] = { f.evCompensation ? -kEvStepsPerStop * 2 : 0,
					f.evCompensation ? kEvStepsPerStop * 2 : 0 };
	add_camera_metadata_entry(m, ANDROID_CONTROL_AE_COMPENSATION_RANGE, aeCompRange, 2);
	const camera_metadata_rational aeCompStep = { 1, f.evCompensation ? kEvStepsPerStop : 1 };
	add_camera_metadata_entry(m, ANDROID_CONTROL_AE_COMPENSATION_STEP, &aeCompStep, 1);
	const uint8_t aeLockAvail = f.aeLock ? ANDROID_CONTROL_AE_LOCK_AVAILABLE_TRUE
					     : ANDROID_CONTROL_AE_LOCK_AVAILABLE_FALSE;
	add_camera_metadata_entry(m, ANDROID_CONTROL_AE_LOCK_AVAILABLE, &aeLockAvail, 1);
	const uint8_t awbLockAvail = f.awbLock ? ANDROID_CONTROL_AWB_LOCK_AVAILABLE_TRUE
					       : ANDROID_CONTROL_AWB_LOCK_AVAILABLE_FALSE;
	add_camera_metadata_entry(m, ANDROID_CONTROL_AWB_LOCK_AVAILABLE, &awbLockAvail, 1);

	/*
	 * 目标帧率范围经FrameDurationLimits下发libcamera控制传感器帧长：后摄合并模式可达
	 * 60fps，全尺寸模式与前摄合并模式最高30fps。仅当存在支持60fps的输出尺寸时声明60fps范围。
	 */
	std::vector<int32_t> fpsRanges = { 15, 30, 30, 30 };
	const bool has60 = std::any_of(f.minFrameDurationsNs.begin(), f.minFrameDurationsNs.end(),
				       [](int64_t d) { return d <= kMinFrameDuration60Ns; });
	if (has60)
		fpsRanges.insert(fpsRanges.end(), { 30, 60, 60, 60 });
	add_camera_metadata_entry(m, ANDROID_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES,
				  fpsRanges.data(), fpsRanges.size());

	/* AE/AWB不支持测光区域；带VCM的后摄支持1个AF区域（AutoFocus::setRegion()）。 */
	const int32_t maxRegions[] = { 0, 0, f.hasAf ? 1 : 0 };
	add_camera_metadata_entry(m, ANDROID_CONTROL_MAX_REGIONS, maxRegions, 3);

	/* 闪光灯与镜头 */
	const uint8_t flashAvailable = hasFlash ? ANDROID_FLASH_INFO_AVAILABLE_TRUE
					       : ANDROID_FLASH_INFO_AVAILABLE_FALSE;
	add_camera_metadata_entry(m, ANDROID_FLASH_INFO_AVAILABLE, &flashAvailable, 1);
	/* 手电筒亮度档位（见Metadata.h）；最大档位大于1时SystemUI手电筒磁贴才提供亮度滑块。 */
	if (hasFlash) {
		const int32_t torchMax = kTorchMaxLevel;
		const int32_t torchDefault = kTorchDefaultLevel;
		add_camera_metadata_entry(m, ANDROID_FLASH_INFO_STRENGTH_MAXIMUM_LEVEL, &torchMax, 1);
		add_camera_metadata_entry(m, ANDROID_FLASH_INFO_STRENGTH_DEFAULT_LEVEL,
					  &torchDefault, 1);
	}
	/* Camera1 rebuilds the view angles from it and SENSOR_INFO_PHYSICAL_SIZE. */
	const LensParams &lens = lensParams(f.frontFacing);
	const float focalLengths[] = { lens.focalLengthMm };
	add_camera_metadata_entry(m, ANDROID_LENS_INFO_AVAILABLE_FOCAL_LENGTHS,
				  focalLengths, 1);
	const float apertures[] = { lens.fNumber };
	add_camera_metadata_entry(m, ANDROID_LENS_INFO_AVAILABLE_APERTURES, apertures, 1);
	const float filterDensities[] = { 0.0f };
	add_camera_metadata_entry(m, ANDROID_LENS_INFO_AVAILABLE_FILTER_DENSITIES,
				  filterDensities, 1);
	const uint8_t opticalStab[] = { ANDROID_LENS_OPTICAL_STABILIZATION_MODE_OFF };
	add_camera_metadata_entry(m, ANDROID_LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION,
				  opticalStab, 1);
	const float hyperfocal = 0.0f;
	add_camera_metadata_entry(m, ANDROID_LENS_INFO_HYPERFOCAL_DISTANCE, &hyperfocal, 1);
	const float minFocus = f.hasAf ? f.minFocusDiopters : 0.0f;   /* 0表示定焦 */
	add_camera_metadata_entry(m, ANDROID_LENS_INFO_MINIMUM_FOCUS_DISTANCE, &minFocus, 1);
	const uint8_t focusCalib = ANDROID_LENS_INFO_FOCUS_DISTANCE_CALIBRATION_UNCALIBRATED;
	add_camera_metadata_entry(m, ANDROID_LENS_INFO_FOCUS_DISTANCE_CALIBRATION,
				  &focusCalib, 1);

	/* 缩放与裁剪 */
	const float maxZoom = static_cast<float>(kMaxDigitalZoom);
	add_camera_metadata_entry(m, ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, &maxZoom, 1);
	const uint8_t croppingType = ANDROID_SCALER_CROPPING_TYPE_CENTER_ONLY;
	add_camera_metadata_entry(m, ANDROID_SCALER_CROPPING_TYPE, &croppingType, 1);

	/* JPEG：声明16:9与4:3缩略图尺寸，写入EXIF（见Exif.h） */
	add_camera_metadata_entry(m, ANDROID_JPEG_AVAILABLE_THUMBNAIL_SIZES, kThumbnailSizes,
				  std::size(kThumbnailSizes));
	const int32_t maxJpegSize = f.fovW * f.fovH * 3 / 2 + 65536;
	add_camera_metadata_entry(m, ANDROID_JPEG_MAX_SIZE, &maxJpegSize, 1);

	/* 统计 */
	const uint8_t faceModes[] = { ANDROID_STATISTICS_FACE_DETECT_MODE_OFF };
	add_camera_metadata_entry(m, ANDROID_STATISTICS_INFO_AVAILABLE_FACE_DETECT_MODES,
				  faceModes, 1);
	const int32_t maxFaces = 0;
	add_camera_metadata_entry(m, ANDROID_STATISTICS_INFO_MAX_FACE_COUNT, &maxFaces, 1);
	const uint8_t hotPixelMapModes[] = { ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE_OFF };
	add_camera_metadata_entry(m, ANDROID_STATISTICS_INFO_AVAILABLE_HOT_PIXEL_MAP_MODES,
				  hotPixelMapModes, 1);
	const uint8_t lensShadingMapModes[] = { ANDROID_STATISTICS_LENS_SHADING_MAP_MODE_OFF };
	add_camera_metadata_entry(m, ANDROID_STATISTICS_INFO_AVAILABLE_LENS_SHADING_MAP_MODES,
				  lensShadingMapModes, 1);

	/*
	 * 时间戳与同步：libcamera使用CLOCK_MONOTONIC而非Android REALTIME要求的CLOCK_BOOTTIME，
	 * 故声明TIMESTAMP_SOURCE_UNKNOWN，避免框架与其他传感器时间戳错误对齐。
	 */
	const uint8_t timestampSource = ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE_UNKNOWN;
	add_camera_metadata_entry(m, ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE, &timestampSource, 1);
	const int32_t syncLatency = ANDROID_SYNC_MAX_LATENCY_UNKNOWN;
	add_camera_metadata_entry(m, ANDROID_SYNC_MAX_LATENCY, &syncLatency, 1);

	/* 其余必填项 */
	const uint8_t noiseModes[] = { ANDROID_NOISE_REDUCTION_MODE_OFF };
	add_camera_metadata_entry(m, ANDROID_NOISE_REDUCTION_AVAILABLE_NOISE_REDUCTION_MODES,
				  noiseModes, 1);
	/* 亮度锐化（见Sharpen.h）：FAST为3×3，HIGH_QUALITY为5×5 */
	const uint8_t edgeModes[] = { ANDROID_EDGE_MODE_OFF, ANDROID_EDGE_MODE_FAST,
				      ANDROID_EDGE_MODE_HIGH_QUALITY };
	add_camera_metadata_entry(m, ANDROID_EDGE_AVAILABLE_EDGE_MODES, edgeModes, 3);
	const uint8_t abModes[] = { ANDROID_COLOR_CORRECTION_ABERRATION_MODE_OFF };
	add_camera_metadata_entry(m, ANDROID_COLOR_CORRECTION_AVAILABLE_ABERRATION_MODES,
				  abModes, 1);
	const uint8_t tonemapModes[] = { ANDROID_TONEMAP_MODE_FAST };
	add_camera_metadata_entry(m, ANDROID_TONEMAP_AVAILABLE_TONE_MAP_MODES, tonemapModes, 1);
	const int32_t maxCurvePoints = 2;
	add_camera_metadata_entry(m, ANDROID_TONEMAP_MAX_CURVE_POINTS, &maxCurvePoints, 1);
	const int32_t testPatternModes[] = { ANDROID_SENSOR_TEST_PATTERN_MODE_OFF };
	add_camera_metadata_entry(m, ANDROID_SENSOR_AVAILABLE_TEST_PATTERN_MODES,
				  testPatternModes, 1);
	const uint8_t shadingModes[] = { ANDROID_SHADING_MODE_OFF };
	add_camera_metadata_entry(m, ANDROID_SHADING_AVAILABLE_MODES, shadingModes, 1);

	/*
	 * 可用键清单（LIMITED必填）：缺失AVAILABLE_CHARACTERISTICS_KEYS会导致cameraserver报错
	 * 且影响应用侧getKeys()。特性键由当前已写入m的条目枚举生成，避免与手动维护列表不一致。
	 */
	std::vector<int32_t> reqKeys = {
		ANDROID_CONTROL_MODE,
		ANDROID_CONTROL_AE_MODE,
		ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER,
		ANDROID_CONTROL_AE_TARGET_FPS_RANGE,
		ANDROID_CONTROL_AWB_MODE,
		ANDROID_CONTROL_CAPTURE_INTENT,
		ANDROID_FLASH_MODE,
		ANDROID_JPEG_ORIENTATION,
		ANDROID_JPEG_QUALITY,
		ANDROID_JPEG_THUMBNAIL_SIZE,
		ANDROID_JPEG_THUMBNAIL_QUALITY,
		ANDROID_JPEG_GPS_COORDINATES,
		ANDROID_JPEG_GPS_PROCESSING_METHOD,
		ANDROID_JPEG_GPS_TIMESTAMP,
		ANDROID_SCALER_CROP_REGION,
		ANDROID_EDGE_MODE,
	};
	if (f.hasAf) {
		reqKeys.push_back(ANDROID_CONTROL_AF_MODE);
		reqKeys.push_back(ANDROID_CONTROL_AF_TRIGGER);
		reqKeys.push_back(ANDROID_CONTROL_AF_REGIONS);
	}
	if (f.evCompensation)
		reqKeys.push_back(ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION);
	if (f.antibanding)
		reqKeys.push_back(ANDROID_CONTROL_AE_ANTIBANDING_MODE);
	if (f.aeLock)
		reqKeys.push_back(ANDROID_CONTROL_AE_LOCK);
	if (f.awbLock) {
		reqKeys.push_back(ANDROID_CONTROL_AWB_LOCK);
		reqKeys.push_back(ANDROID_COLOR_CORRECTION_MODE);
		reqKeys.push_back(ANDROID_COLOR_CORRECTION_GAINS);
		if (f.manualCcm)
			reqKeys.push_back(ANDROID_COLOR_CORRECTION_TRANSFORM);
	}
	/* 手动对焦：配合AF_MODE_OFF下发对焦距离 */
	if (f.hasAf)
		reqKeys.push_back(ANDROID_LENS_FOCUS_DISTANCE);
	if (f.manualSensor) {
		for (int32_t k : { ANDROID_SENSOR_EXPOSURE_TIME, ANDROID_SENSOR_SENSITIVITY,
				   ANDROID_SENSOR_FRAME_DURATION, ANDROID_BLACK_LEVEL_LOCK })
			reqKeys.push_back(k);
	}
	std::vector<int32_t> resKeys = reqKeys;
	for (int32_t k : { ANDROID_SENSOR_TIMESTAMP, ANDROID_REQUEST_PIPELINE_DEPTH,
			   ANDROID_SENSOR_FRAME_DURATION,
			   ANDROID_CONTROL_AE_STATE, ANDROID_CONTROL_AWB_STATE, ANDROID_FLASH_STATE,
			   ANDROID_SENSOR_EXPOSURE_TIME, ANDROID_SENSOR_SENSITIVITY,
			   ANDROID_CONTROL_AF_STATE, ANDROID_LENS_STATE,
			   ANDROID_LENS_APERTURE, ANDROID_LENS_FOCAL_LENGTH,
			   ANDROID_LENS_FILTER_DENSITY, ANDROID_LENS_OPTICAL_STABILIZATION_MODE,
			   ANDROID_LENS_FOCUS_RANGE })
		resKeys.push_back(k);
	if (f.manualSensor)
		resKeys.push_back(ANDROID_BLACK_LEVEL_LOCK);
	/* 声明COLOR_CORRECTION_MODE时，结果上报实际增益与色彩矩阵 */
	if (f.awbLock)
		resKeys.push_back(ANDROID_COLOR_CORRECTION_TRANSFORM);
	/* 无闪烁检测硬件，每帧上报NONE（防频闪CTS要求结果包含该键） */
	resKeys.push_back(ANDROID_STATISTICS_SCENE_FLICKER);
	/* 声明READ_SENSOR_SETTINGS时定焦相机也须上报对焦距离（恒为0） */
	if ((f.hasAf || f.manualSensor) &&
	    std::find(resKeys.begin(), resKeys.end(), ANDROID_LENS_FOCUS_DISTANCE) ==
			       resKeys.end())
		resKeys.push_back(ANDROID_LENS_FOCUS_DISTANCE);
	/* 请求键会在结果中回显，去重保留唯一结果键 */
	std::sort(resKeys.begin(), resKeys.end());
	resKeys.erase(std::unique(resKeys.begin(), resKeys.end()), resKeys.end());
	add_camera_metadata_entry(m, ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS, reqKeys.data(),
				  reqKeys.size());
	add_camera_metadata_entry(m, ANDROID_REQUEST_AVAILABLE_RESULT_KEYS, resKeys.data(),
				  resKeys.size());
	std::vector<int32_t> charKeys;
	for (size_t i = 0; i < get_camera_metadata_entry_count(m); i++) {
		camera_metadata_ro_entry_t e;
		if (get_camera_metadata_ro_entry(m, i, &e) == 0)
			charKeys.push_back(static_cast<int32_t>(e.tag));
	}
	charKeys.push_back(ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS);
	add_camera_metadata_entry(m, ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS,
				  charKeys.data(), charKeys.size());

	std::vector<uint8_t> out = pack(m);
	free_camera_metadata(m);
	ALOGI("characteristics 构造完成：%zu 字节（%zu 个特性键、%zu 个请求键、%zu 个结果键）",
	      out.size(), charKeys.size(), reqKeys.size(), resKeys.size());
	return out;
}

namespace {
/* 更新已有键或新增条目：结果回显请求键并以会话实际状态覆盖。 */
template <typename T>
void setOrAdd(camera_metadata_t *m, uint32_t tag, const T *v, size_t n)
{
	camera_metadata_entry_t e;
	if (find_camera_metadata_entry(m, tag, &e) == 0)
		update_camera_metadata_entry(m, e.index, v, n, nullptr);
	else
		add_camera_metadata_entry(m, tag, v, n);
}
} /* namespace */

std::vector<uint8_t> buildResult(const std::vector<uint8_t> &requestSettings,
				 int64_t timestampNs, uint8_t pipelineDepth,
				 const FrameResultFacts &fr)
{
	/*
	 * 以请求设置为基础构建结果元数据（回显请求键）并补写结果专有字段；
	 * 预留扩容余量，防止add_camera_metadata_entry因空间不足静默丢键。
	 */
	const camera_metadata_t *req =
		reinterpret_cast<const camera_metadata_t *>(requestSettings.data());
	size_t entries = 28, data = 1024;
	if (!requestSettings.empty()) {
		entries += get_camera_metadata_entry_count(req);
		data += get_camera_metadata_data_count(req);
	}
	camera_metadata_t *m = allocate_camera_metadata(entries, data);
	if (!m)
		return {};
	if (!requestSettings.empty())
		append_camera_metadata(m, req);

	add_camera_metadata_entry(m, ANDROID_SENSOR_TIMESTAMP, &timestampNs, 1);
	add_camera_metadata_entry(m, ANDROID_REQUEST_PIPELINE_DEPTH, &pipelineDepth, 1);

	/* 3A状态：AE/AWB由IPA维护，AF由AutoFocus状态机维护，均由会话每帧填充。 */
	add_camera_metadata_entry(m, ANDROID_CONTROL_AE_STATE, &fr.aeState, 1);
	setOrAdd(m, ANDROID_CONTROL_AE_MODE, &fr.aeMode, 1);
	setOrAdd(m, ANDROID_FLASH_MODE, &fr.flashMode, 1);
	add_camera_metadata_entry(m, ANDROID_CONTROL_AWB_STATE, &fr.awbState, 1);
	add_camera_metadata_entry(m, ANDROID_FLASH_STATE, &fr.flashState, 1);
	if (fr.exposureNs > 0)
		setOrAdd(m, ANDROID_SENSOR_EXPOSURE_TIME, &fr.exposureNs, 1);
	if (fr.sensitivity > 0)
		setOrAdd(m, ANDROID_SENSOR_SENSITIVITY, &fr.sensitivity, 1);
	if (fr.frameDurationNs > 0)
		setOrAdd(m, ANDROID_SENSOR_FRAME_DURATION, &fr.frameDurationNs, 1);
	if (fr.cropRegion[2] > 0)
		setOrAdd(m, ANDROID_SCALER_CROP_REGION, fr.cropRegion, 4);
	/* 上报实际生成的缩略图尺寸（随图像旋转，符合CaptureResult规范） */
	if (fr.thumbnailSize[0] >= 0)
		setOrAdd(m, ANDROID_JPEG_THUMBNAIL_SIZE, fr.thumbnailSize, 2);

	add_camera_metadata_entry(m, ANDROID_CONTROL_AF_STATE, &fr.afState, 1);
	add_camera_metadata_entry(m, ANDROID_LENS_STATE, &fr.lensState, 1);
	/*
	 * LENS_FOCUS_DISTANCE与AF_STATE构成对焦结果组，应用在FOCUSED_LOCKED时读取；
	 * 定焦相机仅在声明READ_SENSOR_SETTINGS时上报0。
	 */
	if (fr.hasAf || fr.manualSensor) {
		const float fd = fr.hasAf ? fr.focusDistance : 0.0f;
		setOrAdd(m, ANDROID_LENS_FOCUS_DISTANCE, &fd, 1);
	}

	/* 固定镜头参数（READ_SENSOR_SETTINGS要求每帧上报）；未标定景深时以对焦距离上报 */
	setOrAdd(m, ANDROID_LENS_APERTURE, &fr.lens.fNumber, 1);
	setOrAdd(m, ANDROID_LENS_FOCAL_LENGTH, &fr.lens.focalLengthMm, 1);
	const float filterDensity = 0.0f;
	setOrAdd(m, ANDROID_LENS_FILTER_DENSITY, &filterDensity, 1);
	const uint8_t ois = ANDROID_LENS_OPTICAL_STABILIZATION_MODE_OFF;
	setOrAdd(m, ANDROID_LENS_OPTICAL_STABILIZATION_MODE, &ois, 1);
	const float focusRange[2] = { fr.hasAf ? fr.focusDistance : 0.0f,
				      fr.hasAf ? fr.focusDistance : 0.0f };
	setOrAdd(m, ANDROID_LENS_FOCUS_RANGE, focusRange, 2);
	if (fr.hasCcGains)
		setOrAdd(m, ANDROID_COLOR_CORRECTION_GAINS, fr.ccGains.data(), 4);
	if (fr.ccModeFast) {
		const uint8_t ccMode = ANDROID_COLOR_CORRECTION_MODE_FAST;
		setOrAdd(m, ANDROID_COLOR_CORRECTION_MODE, &ccMode, 1);
	}
	const uint8_t sceneFlicker = ANDROID_STATISTICS_SCENE_FLICKER_NONE;
	setOrAdd(m, ANDROID_STATISTICS_SCENE_FLICKER, &sceneFlicker, 1);
	if (fr.hasCcTransform) {
		camera_metadata_rational_t t[9];
		for (int i = 0; i < 9; i++)
			t[i] = { static_cast<int32_t>(std::lround(fr.ccTransform[i] * 10000.0f)), 10000 };
		setOrAdd(m, ANDROID_COLOR_CORRECTION_TRANSFORM, t, 9);
	}
	/* 黑电平由libcamera调优固定不变：回显请求值，缺省上报OFF */
	if (fr.manualSensor) {
		camera_metadata_entry_t e;
		if (find_camera_metadata_entry(m, ANDROID_BLACK_LEVEL_LOCK, &e) != 0) {
			const uint8_t bll = ANDROID_BLACK_LEVEL_LOCK_OFF;
			add_camera_metadata_entry(m, ANDROID_BLACK_LEVEL_LOCK, &bll, 1);
		}
	}

	std::vector<uint8_t> out = pack(m);
	free_camera_metadata(m);
	return out;
}

bool streamCombinationSupported(const StreamConfiguration &cfg, const SensorFacts &f,
				std::string *why)
{
	auto no = [&](const std::string &r) {
		if (why)
			*why = r;
		return false;
	};
	if (cfg.streams.empty())
		return no("没有流");
	int processed = 0, stalling = 0;
	for (const auto &s : cfg.streams) {
		const std::string id = "流 " + std::to_string(s.id) + ": ";
		if (s.streamType != StreamType::OUTPUT)
			return no(id + "不支持输入流（没有 reprocess）");
		if (s.rotation != StreamRotation::ROTATION_0)
			return no(id + "不支持流旋转");
		if (s.width <= 0 || s.height <= 0 || s.width > f.fovW || s.height > f.fovH)
			return no(id + "尺寸 " + std::to_string(s.width) + "x" +
				  std::to_string(s.height) + " 超出有效阵列");
		switch (s.format) {
		case PixelFormat::BLOB:
			stalling++;
			break;
		case PixelFormat::IMPLEMENTATION_DEFINED:
		case PixelFormat::YCBCR_420_888:
			processed++;
			break;
		default:
			return no(id + "格式 " + std::to_string(static_cast<int>(s.format)) +
				  " 交付不了（只支持 IMPLEMENTATION_DEFINED / YCBCR_420_888 / BLOB）");
		}
	}
	if (processed > 2)
		return no("非停顿流 " + std::to_string(processed) + " 路，上限 2");
	if (stalling > 1)
		return no("JPEG 流 " + std::to_string(stalling) + " 路，上限 1");
	return true;
}

std::vector<uint8_t> stripTriggers(const std::vector<uint8_t> &settings)
{
	if (settings.empty())
		return {};
	const camera_metadata_t *src =
		reinterpret_cast<const camera_metadata_t *>(settings.data());
	std::vector<uint8_t> out(get_camera_metadata_size(src));
	camera_metadata_t *m = copy_camera_metadata(out.data(), out.size(), src);
	if (!m)
		return settings;   /* 拷贝失败时原样回退，避免丢失请求设置 */
	const uint8_t afIdle = ANDROID_CONTROL_AF_TRIGGER_IDLE;
	const uint8_t aeIdle = ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_IDLE;
	camera_metadata_entry_t e;
	/* 同类型同长度原地更新不消耗额外缓冲区空间，不会因容量失败。 */
	if (find_camera_metadata_entry(m, ANDROID_CONTROL_AF_TRIGGER, &e) == 0)
		update_camera_metadata_entry(m, e.index, &afIdle, 1, nullptr);
	if (find_camera_metadata_entry(m, ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER, &e) == 0)
		update_camera_metadata_entry(m, e.index, &aeIdle, 1, nullptr);
	return out;
}

bool templateSupported(int templateId, const SensorFacts &f)
{
	const auto tmpl = static_cast<RequestTemplate>(templateId);

	/* MANUAL模板随MANUAL_SENSOR能力一并提供 */
	return tmpl != RequestTemplate::ZERO_SHUTTER_LAG &&
	       (tmpl != RequestTemplate::MANUAL || f.manualSensor);
}

std::vector<uint8_t> buildDefaultRequest(int templateId, const SensorFacts &f)
{
	camera_metadata_t *m = allocate_camera_metadata(32, 2048);
	if (!m)
		return {};

	const auto tmplId = static_cast<RequestTemplate>(templateId);
	const bool manual = tmplId == RequestTemplate::MANUAL;
	const uint8_t controlMode = manual ? ANDROID_CONTROL_MODE_OFF : ANDROID_CONTROL_MODE_AUTO;
	add_camera_metadata_entry(m, ANDROID_CONTROL_MODE, &controlMode, 1);
	/*
	 * 声明MANUAL_SENSOR时所有模板均须携带手动传感器默认值（CTS CameraDeviceTest逐模板校验），
	 * 仅MANUAL模板关闭AE以启用这些值。
	 */
	if (f.manualSensor) {
		/* 30fps默认10ms曝光、ISO 100，钳位至支持范围 */
		const int64_t exposure = std::clamp<int64_t>(10000000, f.exposureMinNs, f.exposureMaxNs);
		add_camera_metadata_entry(m, ANDROID_SENSOR_EXPOSURE_TIME, &exposure, 1);
		const int32_t iso = std::clamp(100, f.isoMin, f.isoMax);
		add_camera_metadata_entry(m, ANDROID_SENSOR_SENSITIVITY, &iso, 1);
		const int64_t frameDuration = 33333333;
		add_camera_metadata_entry(m, ANDROID_SENSOR_FRAME_DURATION, &frameDuration, 1);
		const uint8_t blackLevelLock = ANDROID_BLACK_LEVEL_LOCK_OFF;
		add_camera_metadata_entry(m, ANDROID_BLACK_LEVEL_LOCK, &blackLevelLock, 1);
		if (f.hasAf) {
			const float focus = 0.0f;
			add_camera_metadata_entry(m, ANDROID_LENS_FOCUS_DISTANCE, &focus, 1);
		}
	}
	/* 按AIDL RequestTemplate枚举名分发，避免硬编码序号错误。 */
	const auto tmpl = static_cast<RequestTemplate>(templateId);
	/*
	 * Every template carries the capture intent that matches it (CameraDevice
	 * template docs). Clients build their requests from these templates, and
	 * the camera service refuses to start a Camera1 (android.hardware.Camera)
	 * preview without it (Camera2-Parameters updateRequest: BAD_VALUE), e.g. in
	 * QQ.
	 */
	uint8_t intent = ANDROID_CONTROL_CAPTURE_INTENT_PREVIEW;
	switch (tmpl) {
	case RequestTemplate::STILL_CAPTURE:
		intent = ANDROID_CONTROL_CAPTURE_INTENT_STILL_CAPTURE;
		break;
	case RequestTemplate::VIDEO_RECORD:
		intent = ANDROID_CONTROL_CAPTURE_INTENT_VIDEO_RECORD;
		break;
	case RequestTemplate::VIDEO_SNAPSHOT:
		intent = ANDROID_CONTROL_CAPTURE_INTENT_VIDEO_SNAPSHOT;
		break;
	case RequestTemplate::MANUAL:
		intent = ANDROID_CONTROL_CAPTURE_INTENT_MANUAL;
		break;
	default:   /* PREVIEW；不支持ZERO_SHUTTER_LAG */
		break;
	}
	add_camera_metadata_entry(m, ANDROID_CONTROL_CAPTURE_INTENT, &intent, 1);
	/* 具备闪光灯时STILL_CAPTURE模板默认ON_AUTO_FLASH，其余模板关闭闪光。 */
	const uint8_t aeMode = manual ? ANDROID_CONTROL_AE_MODE_OFF
			       : (!f.flashLed.empty() && tmpl == RequestTemplate::STILL_CAPTURE)
				       ? ANDROID_CONTROL_AE_MODE_ON_AUTO_FLASH
				       : ANDROID_CONTROL_AE_MODE_ON;
	add_camera_metadata_entry(m, ANDROID_CONTROL_AE_MODE, &aeMode, 1);
	/* MANUAL模板关闭AWB，未指定增益时沿用当前AWB增益（见Session::apply3aControls()） */
	const uint8_t awbMode = manual && f.awbLock ? ANDROID_CONTROL_AWB_MODE_OFF
						    : ANDROID_CONTROL_AWB_MODE_AUTO;
	add_camera_metadata_entry(m, ANDROID_CONTROL_AWB_MODE, &awbMode, 1);
	if (f.awbLock) {
		/* 各模板默认使用调优色彩矩阵（FAST）；需要自定义矩阵时由请求设TRANSFORM_MATRIX并关闭AWB */
		const uint8_t ccMode = ANDROID_COLOR_CORRECTION_MODE_FAST;
		add_camera_metadata_entry(m, ANDROID_COLOR_CORRECTION_MODE, &ccMode, 1);
	}
	const int32_t evComp = 0;
	add_camera_metadata_entry(m, ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION, &evComp, 1);
	/* 支持AUTO时所有模板默认设为AUTO（符合CTS模板校验） */
	if (f.antibanding) {
		const uint8_t ab = ANDROID_CONTROL_AE_ANTIBANDING_MODE_AUTO;
		add_camera_metadata_entry(m, ANDROID_CONTROL_AE_ANTIBANDING_MODE, &ab, 1);
	}
	const uint8_t aeLock = ANDROID_CONTROL_AE_LOCK_OFF;
	add_camera_metadata_entry(m, ANDROID_CONTROL_AE_LOCK, &aeLock, 1);
	const uint8_t awbLock = ANDROID_CONTROL_AWB_LOCK_OFF;
	add_camera_metadata_entry(m, ANDROID_CONTROL_AWB_LOCK, &awbLock, 1);
	/*
	 * 按AOSP模板约定设置AF模式：PREVIEW/STILL_CAPTURE用CONTINUOUS_PICTURE（确保预览持续
	 * 自动对焦），VIDEO_RECORD/VIDEO_SNAPSHOT用CONTINUOUS_VIDEO，MANUAL及定焦相机用OFF。
	 */
	uint8_t afMode = ANDROID_CONTROL_AF_MODE_OFF;
	if (f.hasAf) {
		switch (tmpl) {
		case RequestTemplate::VIDEO_RECORD:
		case RequestTemplate::VIDEO_SNAPSHOT:
			afMode = ANDROID_CONTROL_AF_MODE_CONTINUOUS_VIDEO;
			break;
		case RequestTemplate::MANUAL:
			afMode = ANDROID_CONTROL_AF_MODE_OFF;
			break;
		default:   /* PREVIEW/STILL_CAPTURE */
			afMode = ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE;
			break;
		}
	}
	add_camera_metadata_entry(m, ANDROID_CONTROL_AF_MODE, &afMode, 1);
	/* 默认请求须显式包含AF_TRIGGER=IDLE。 */
	const uint8_t afTrigger = ANDROID_CONTROL_AF_TRIGGER_IDLE;
	add_camera_metadata_entry(m, ANDROID_CONTROL_AF_TRIGGER, &afTrigger, 1);
	/* 静态拍照使用HIGH_QUALITY（5×5），其余使用FAST */
	const uint8_t edgeMode = tmpl == RequestTemplate::STILL_CAPTURE
					 ? ANDROID_EDGE_MODE_HIGH_QUALITY
					 : ANDROID_EDGE_MODE_FAST;
	add_camera_metadata_entry(m, ANDROID_EDGE_MODE, &edgeMode, 1);
	const uint8_t flashMode = ANDROID_FLASH_MODE_OFF;
	add_camera_metadata_entry(m, ANDROID_FLASH_MODE, &flashMode, 1);
	/* Recording templates get a fixed range, the others a variable one. */
	const bool video = tmpl == RequestTemplate::VIDEO_RECORD ||
			   tmpl == RequestTemplate::VIDEO_SNAPSHOT;
	const int32_t fps[] = { video ? 30 : 15, 30 };
	add_camera_metadata_entry(m, ANDROID_CONTROL_AE_TARGET_FPS_RANGE, fps, 2);
	const int32_t cropRegion[] = { 0, 0, f.fovW, f.fovH };
	add_camera_metadata_entry(m, ANDROID_SCALER_CROP_REGION, cropRegion, 4);
	const uint8_t jpegQuality = 90;
	add_camera_metadata_entry(m, ANDROID_JPEG_QUALITY, &jpegQuality, 1);
	const int32_t thumbSize[] = { 160, 120 };
	add_camera_metadata_entry(m, ANDROID_JPEG_THUMBNAIL_SIZE, thumbSize, 2);
	const uint8_t thumbQuality = 85;
	add_camera_metadata_entry(m, ANDROID_JPEG_THUMBNAIL_QUALITY, &thumbQuality, 1);

	std::vector<uint8_t> out = pack(m);
	free_camera_metadata(m);
	return out;
}

} /* namespace gaokun3 */
