/* SPDX-License-Identifier: Apache-2.0 */
/*
 * gaokun3相机HAL：CameraCharacteristics与请求/结果元数据构造。
 *
 * AIDL的CameraMetadata实质为camera_metadata_t序列化字节流，直接通过AOSP
 * libcamera_metadata构造并拷贝至AIDL结构体。
 */
#pragma once

#include <array>
#include <memory>
#include <string>
#include <vector>

#include <aidl/android/hardware/camera/device/StreamConfiguration.h>
#include <system/camera_metadata.h>

#include "PhaseDetect.h"

namespace gaokun3 {

/* 60 fps */
constexpr int64_t kMinFrameDuration60Ns = 16666667;

/*
 * 数码变焦：裁剪区域（SCALER_CROP_REGION）单边最小缩至视场1/4；
 * 使用CONTROL_ZOOM_RATIO的应用由相机服务自动换算为裁剪区域。
 */
constexpr int32_t kMaxDigitalZoom = 4;

/* 曝光补偿每档步数（ANDROID_CONTROL_AE_COMPENSATION_STEP） */
constexpr int32_t kEvStepsPerStop = 3;

/*
 * 手电筒亮度档位（FLASH_INFO_STRENGTH_*，turnOnTorchWithStrengthLevel）。
 * 内核leds-qcom-flash按brightness/255（LED_FULL）换算总电流（设备树led-max-microamp为
 * 200mA），平分至1、4两路且每路按5mA取整，故硬件共有20个线性电流档（10mA–200mA，步进10mA），
 * 满足ICameraDevice.aidl线性亮度约定。修改设备树最大电流或通道数时须同步调整。
 */
constexpr int32_t kTorchMaxLevel = 20;
/* 默认最亮；关闭手电筒后档位复位至此值（遵循ICameraDevice.aidl契约）。 */
constexpr int32_t kTorchDefaultLevel = kTorchMaxLevel;
/* 镜头光学参数（来源于原厂Windows相机EXIF）。静态特性、帧结果与JPEG EXIF共用此定义以保持一致。 */
struct LensParams {
	float focalLengthMm;
	float fNumber;
};
constexpr LensParams kLensBack = { 4.0f, 1.8f };     /* ov13b10与s5k3l6模组参数相同 */
constexpr LensParams kLensFront = { 3.0f, 2.0f };    /* hi846与s5k4h7模组参数相同 */
constexpr const LensParams &lensParams(bool frontFacing)
{
	return frontFacing ? kLensFront : kLensBack;
}
/* 防频闪AUTO模式默认闪烁周期（微秒）：无硬件闪烁检测，按50Hz电网（10ms周期）处理。 */
constexpr int32_t kAntibandingAutoPeriodUs = 10000;
/* JPEG缩略图尺寸列表（宽、高成对，0x0表示无缩略图） */
constexpr int32_t kThumbnailSizes[] = { 0, 0, 160, 90, 160, 120 };

/* AWB预设模式对应的色温（K），AUTO及无色温模式返回0；libcamera按调优曲线换算为增益。 */
constexpr int32_t awbPresetKelvin(int32_t awbMode)
{
	switch (awbMode) {
	case ANDROID_CONTROL_AWB_MODE_INCANDESCENT:
		return 2856;    /* CIE标准光源A */
	case ANDROID_CONTROL_AWB_MODE_WARM_FLUORESCENT:
		return 3000;
	case ANDROID_CONTROL_AWB_MODE_FLUORESCENT:
		return 4000;
	case ANDROID_CONTROL_AWB_MODE_DAYLIGHT:
		return 5500;
	case ANDROID_CONTROL_AWB_MODE_CLOUDY_DAYLIGHT:
		return 6500;
	case ANDROID_CONTROL_AWB_MODE_SHADE:
		return 7500;
	default:
		return 0;
	}
}

/* 从libcamera采集的传感器硬件参数，用于构造characteristics。 */
struct SensorFacts {
	int32_t pixelArrayW = 0;
	int32_t pixelArrayH = 0;
	int32_t activeW = 0;
	int32_t activeH = 0;
	/*
	 * The field of view all outputs share: a centred part of the libcamera
	 * active area above (Device::init()). Android sees only this, as pixel,
	 * pre-correction and active array at (0,0); fovX/fovY place it in the
	 * libcamera frame.
	 */
	int32_t fovX = 0;
	int32_t fovY = 0;
	int32_t fovW = 0;
	int32_t fovH = 0;
	/* Pixel size in nm (libcamera properties::UnitCellSize); 0 = not reported. */
	int32_t unitCellW = 0;
	int32_t unitCellH = 0;
	int32_t orientation = 0;        /* 0/90/180/270 */
	bool    frontFacing = true;
	/* 闪光灯LED sysfs目录（如/sys/class/leds/white:flash，PM8350C 1+4路）；空表示无闪光灯。 */
	std::string flashLed;
	/*
	 * 对焦马达：仅后摄具备dw9714 VCM（I2C 1-000c，独立V4L2子设备）。Device::init()
	 * 未探测到时保持false，元数据回退为定焦（AF_AVAILABLE_MODES={OFF}且
	 * MINIMUM_FOCUS_DISTANCE=0）；两项声明须成对一致，避免框架等待不会到来的锁定状态。
	 */
	bool hasAf = false;
	/* 传感器全尺寸RAW中PD像素布局（PhaseDetect.h，仅ov13b10/s5k3l6支持）；nullptr表示仅CDAF。 */
	const PdLayout *pdLayout = nullptr;
	/* 最近对焦距离标称值（10屈光度，约10cm），配合FOCUS_DISTANCE_CALIBRATION=UNCALIBRATED声明。 */
	float minFocusDiopters = 10.0f;
	int64_t minFrameDurationNs = 33333333;
	/* 对外声明的输出尺寸列表（详见Device.cpp）。 */
	std::vector<std::pair<int32_t, int32_t>> outputSizes;
	/* 各输出尺寸对应的最短帧长，为空时统一使用minFrameDurationNs。 */
	std::vector<int64_t> minFrameDurationsNs;
	/*
	 * Device::probeCamera()探测到的libcamera 3A控制支持标志：曝光补偿（ExposureValue）、
	 * AE锁定（手动曝光时间与增益）、AWB锁定（AwbEnable与ColourGains）。
	 */
	bool evCompensation = false;
	bool aeLock = false;
	bool awbLock = false;
	/* 手动白平衡时支持下发色彩矩阵（ColourCorrectionMatrix）：COLOR_CORRECTION_TRANSFORM */
	bool manualCcm = false;
	/* 支持按色温设置手动白平衡预设 */
	bool awbPresets = false;
	/* 支持防频闪（AeFlickerMode=Manual与AeFlickerPeriod） */
	bool antibanding = false;
	/* 手动曝光（MANUAL_SENSOR）能力及所有探测配置共同支持的曝光、ISO与最大帧长范围。 */
	bool manualSensor = false;
	int64_t exposureMinNs = 0, exposureMaxNs = 0;
	int32_t isoMin = 0, isoMax = 0;
	int64_t maxFrameDurationNs = 1000000000;
};

/* 构造静态characteristics，返回可直接填入AIDL CameraMetadata.metadata的字节序列。 */
std::vector<uint8_t> buildCharacteristics(const SensorFacts &f);

/*
 * 构造单帧结果元数据。除回显请求设置外，须补齐SENSOR_TIMESTAMP及3A状态，
 * 否则框架会判定该帧无效。
 */
struct FrameResultFacts {
	uint8_t flashState = ANDROID_FLASH_STATE_UNAVAILABLE;
	uint8_t aeState = ANDROID_CONTROL_AE_STATE_CONVERGED;
	uint8_t awbState = ANDROID_CONTROL_AWB_STATE_CONVERGED;
	/* 请求缺省时按会话粘滞值回显。 */
	uint8_t aeMode = ANDROID_CONTROL_AE_MODE_ON;
	uint8_t flashMode = ANDROID_FLASH_MODE_OFF;
	/* libcamera（libipa Agc）每帧上报的实际曝光与模拟增益（0表示未上报）；ISO按100×增益折算。 */
	int64_t exposureNs = 0;
	int32_t sensitivity = 0;
	int64_t frameDurationNs = 0;    /* 0表示未上报 */
	/* 对焦结果：定焦相机恒为INACTIVE/STATIONARY/0。 */
	uint8_t afState = ANDROID_CONTROL_AF_STATE_INACTIVE;
	uint8_t lensState = ANDROID_LENS_STATE_STATIONARY;
	float focusDistance = 0.0f;     /* 屈光度；UNCALIBRATED下仅保证单调 */
	int32_t cropRegion[4] = {};     /* 实际生效的裁剪区域(x, y, w, h)；w为0表示未设 */
	int32_t thumbnailSize[2] = { -1, -1 };  /* 旋转后实际生成的JPEG缩略图尺寸；-1表示无JPEG */
	bool hasAf = false;             /* false时不写入AF动态条目（维持定焦语义） */
	bool manualSensor = false;      /* 声明MANUAL_SENSOR时结果须包含BLACK_LEVEL_LOCK */
	LensParams lens = kLensBack;    /* 当前相机镜头参数（lensParams()） */
	/* libcamera上报的实际白平衡增益（R、G偶、G奇、B）与行优先色彩矩阵 */
	bool hasCcGains = false;
	std::array<float, 4> ccGains{};
	bool hasCcTransform = false;
	std::array<float, 9> ccTransform{};
	/* 请求了TRANSFORM_MATRIX但AWB开启或矩阵无效导致被忽略时，结果回退报FAST */
	bool ccModeFast = false;
};
std::vector<uint8_t> buildResult(const std::vector<uint8_t> &requestSettings,
				 int64_t timestampNs, uint8_t pipelineDepth,
				 const FrameResultFacts &fr);

/*
 * 复制请求设置并将一次性触发键（AF_TRIGGER/AE_PRECAPTURE_TRIGGER）置为IDLE。
 * 用于后续空设置请求沿用上一帧设置时，防止触发状态重复生效。
 */
std::vector<uint8_t> stripTriggers(const std::vector<uint8_t> &settings);

/* 根据RequestTemplate构造默认请求设置。 */
std::vector<uint8_t> buildDefaultRequest(int templateId, const SensorFacts &f);

/*
 * Whether the HAL serves this template. ZERO_SHUTTER_LAG needs the
 * PRIVATE/YUV_REPROCESSING capability, which it doesn't declare, so it must be
 * refused with ILLEGAL_ARGUMENT; MANUAL is served when the camera declares
 * MANUAL_SENSOR (SensorFacts::manualSensor).
 */
bool templateSupported(int templateId, const SensorFacts &f);

/*
 * 从请求设置中读取整型条目的第index个元素，缺失或类型不匹配（仅接受TYPE_INT32/TYPE_BYTE）
 * 时返回默认值def。
 */
int32_t requestEntryInt(const std::vector<uint8_t> &requestSettings,
			uint32_t tag, int32_t def, size_t index = 0);
/* 从请求设置读取double（缺失返回NaN）或字节串条目。 */
double requestEntryDouble(const std::vector<uint8_t> &requestSettings, uint32_t tag, size_t index);
std::string requestEntryBytes(const std::vector<uint8_t> &requestSettings, uint32_t tag);
/* 从请求设置读取int64或float条目。 */
int64_t requestEntryInt64(const std::vector<uint8_t> &requestSettings, uint32_t tag, int64_t def);
float requestEntryFloat(const std::vector<uint8_t> &requestSettings, uint32_t tag, float def,
			size_t index = 0);
/* 将长度为n的有理数条目转换为浮点数组（如色彩矩阵），长度不符或分母为0返回false。 */
bool requestEntryRationals(const std::vector<uint8_t> &requestSettings, uint32_t tag, float *out,
			   size_t n);

/*
 * 流组合校验（Device::isStreamCombinationSupported与Session::configureStreams共用），
 * 与静态元数据MAX_NUM_OUTPUT_STREAMS={0 RAW, 2非停顿流, 1停顿流(BLOB)}保持一致：
 * 仅支持输出流、不旋转、尺寸不超有效阵列且格式限于IMPLEMENTATION_DEFINED/YCBCR_420_888/BLOB。
 * why非空时返回拒绝原因。
 */
bool streamCombinationSupported(
	const aidl::android::hardware::camera::device::StreamConfiguration &cfg,
	const SensorFacts &f, std::string *why);

/* 将camera_metadata_t打包为紧凑字节序列。 */
std::vector<uint8_t> pack(const camera_metadata_t *m);

} /* namespace gaokun3 */
