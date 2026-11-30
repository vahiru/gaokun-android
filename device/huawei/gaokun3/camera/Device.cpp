/* SPDX-License-Identifier: Apache-2.0 */
#include "Device.h"
#include "Provider.h"
#include "Session.h"

#include <algorithm>
#include <cstdint>
#include <cmath>
#include <cstdlib>
#include <fcntl.h>
#include <map>
#include <unistd.h>

#include <aidl/android/hardware/camera/common/CameraResourceCost.h>
#include <aidl/android/hardware/camera/common/Status.h>
#include <aidl/android/hardware/camera/common/TorchModeStatus.h>
#include <aidl/android/hardware/camera/device/ICameraDeviceCallback.h>
#include <aidl/android/hardware/camera/device/ICameraDeviceSession.h>
#include <aidl/android/hardware/camera/device/ICameraInjectionSession.h>
#include <log/log.h>

#include <libcamera/control_ids.h>
#include <libcamera/formats.h>
#include <libcamera/property_ids.h>
#include <libcamera/stream.h>

using ::aidl::android::hardware::camera::common::CameraResourceCost;
using ::aidl::android::hardware::camera::common::Status;
using ::aidl::android::hardware::camera::common::TorchModeStatus;
using ::aidl::android::hardware::camera::device::CameraMetadata;
using ::aidl::android::hardware::camera::device::ICameraDeviceCallback;
using ::aidl::android::hardware::camera::device::ICameraDeviceSession;
using ::aidl::android::hardware::camera::device::ICameraInjectionSession;
using ::aidl::android::hardware::camera::device::RequestTemplate;
using ::aidl::android::hardware::camera::device::StreamConfiguration;

namespace gaokun3 {

namespace {
ndk::ScopedAStatus err(Status s)
{
	return ndk::ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(s));
}

/* 后摄闪光灯sysfs路径（PM8350C闪光模块1+4路合并为单个LED）。 */
constexpr char kRearFlashLed[] = "/sys/class/leds/white:flash";
/* 驱动换算电流所用的满量程常量（对应include/linux/leds.h的LED_FULL）。 */
constexpr int32_t kLedFull = 255;

bool writeSysfs(const std::string &path, const std::string &value)
{
	int fd = open(path.c_str(), O_WRONLY | O_CLOEXEC);
	if (fd < 0) {
		ALOGE("打不开 %s: %s", path.c_str(), strerror(errno));
		return false;
	}
	ssize_t n = write(fd, value.c_str(), value.size());
	close(fd);
	if (n != static_cast<ssize_t>(value.size())) {
		ALOGE("写 %s 失败: %s", path.c_str(), strerror(errno));
		return false;
	}
	return true;
}

} /* namespace */

Device::Device(std::shared_ptr<libcamera::Camera> cam, std::string name, Provider *provider)
	: cam_(std::move(cam)), name_(std::move(name)), provider_(provider)
{
}

Device::~Device() = default;

bool Device::init()
{
	const libcamera::ControlList &props = cam_->properties();

	/* 传感器阵列尺寸 */
	auto pixelArray = props.get(libcamera::properties::PixelArraySize);
	if (pixelArray) {
		facts_.pixelArrayW = pixelArray->width;
		facts_.pixelArrayH = pixelArray->height;
	} else {
		ALOGW("相机没有报 PixelArraySize");
	}

	/* 有效区优先使用PixelArrayActiveAreas，缺失时回退至全阵列。 */
	auto active = props.get(libcamera::properties::PixelArrayActiveAreas);
	if (active && !active->empty()) {
		facts_.activeW = (*active)[0].width;
		facts_.activeH = (*active)[0].height;
	} else {
		facts_.activeW = facts_.pixelArrayW;
		facts_.activeH = facts_.pixelArrayH;
	}
	if (facts_.activeW <= 0 || facts_.activeH <= 0) {
		ALOGE("拿不到有效的传感器尺寸（%dx%d）", facts_.activeW, facts_.activeH);
		return false;
	}

	/*
	 * Android's active array: the largest centred 4:3 part of the active
	 * area when that is within 2% of 4:3, all of it otherwise. Each output is
	 * the largest centred crop of the active array with its own aspect ratio
	 * (Session::cropFor()), and CameraX assumes the same when it lines up the
	 * streams of a session. With the ov13b10's 4208x3120 it took the 4:3
	 * preview to cover 4160 columns and the 16:9 video all 4208, and cropped
	 * the video to the 4160x2367 they share: 1080p recorded at 1898x1080.
	 * On an exact 4:3 array the 16:9 streams cover its full width.
	 */
	facts_.fovW = facts_.activeW;
	facts_.fovH = facts_.activeH;
	const int64_t w3 = static_cast<int64_t>(facts_.activeW) * 3;
	const int64_t h4 = static_cast<int64_t>(facts_.activeH) * 4;
	if (std::abs(w3 - h4) * 50 <= h4) {
		if (w3 > h4)
			facts_.fovW = static_cast<int32_t>(h4 / 3) & ~1;
		else
			facts_.fovH = static_cast<int32_t>(w3 / 4) & ~1;
	}
	facts_.fovX = (facts_.activeW - facts_.fovW) / 2 & ~1;
	facts_.fovY = (facts_.activeH - facts_.fovH) / 2 & ~1;

	/*
	 * Pixel size, for SENSOR_INFO_PHYSICAL_SIZE: the camera service builds
	 * the Camera1 (android.hardware.Camera) parameters with a field of view
	 * computed from it and refuses those clients without it ("unable to build
	 * defaults"), e.g. QQ.
	 */
	auto cell = props.get(libcamera::properties::UnitCellSize);
	if (cell) {
		facts_.unitCellW = cell->width;
		facts_.unitCellH = cell->height;
	} else {
		ALOGW("相机没有报 UnitCellSize：不声明物理尺寸，用 Camera1 的应用打不开它");
	}

	/* 朝向 */
	auto loc = props.get(libcamera::properties::Location);
	facts_.frontFacing = !loc || *loc == libcamera::properties::CameraLocationFront;

	/*
	 * 方向约定换算：
	 * - libcamera的properties::Rotation（来自内核V4L2_CID_CAMERA_SENSOR_ROTATION与设备树
	 *   rotation属性）表示传感器相对机身的物理安装角，方向为逆时针。
	 * - ANDROID_SENSOR_ORIENTATION表示将输出图像转正所需的顺时针角度，换算为(360 - x) % 360。
	 * - 参照系：设备树按横屏方向标注（后摄180°、前摄0°），与本机横屏自然方向（面板rotation，
	 *   接键盘横放为ROTATION_0）一致，无需额外加减90°/270°。
	 * - 扣除libcamera翻转：会话默认请求Rotate0，libcamera对支持翻转的后摄（ov13b10/s5k3l6）
	 *   会以hvflip消去180°（90°/270°需转置无法消去；前摄hi846/s5k4h7安装角为0°无需翻转）。
	 *   因此本机前后摄最终SENSOR_ORIENTATION均为0°。
	 */
	auto rot = props.get(libcamera::properties::Rotation);
	const int32_t rawRotation = rot ? *rot : 0;
	if (!rot)
		ALOGW("libcamera 没报 Rotation 属性，按 0° 处理"
		      "（到 /dev/v4l-subdev* 上查 camera_sensor_rotation 控件）");
	int32_t ccw = ((rawRotation % 360) + 360) % 360;
	if (ccw % 90 != 0) {
		ALOGW("Rotation=%d 不是 90 的整数倍，按 0° 处理（Android 只认 0/90/180/270）",
		      rawRotation);
		ccw = 0;
	}

	/*
	 * 探测libcamera通过翻转消去的角度：生成与Session::configureStreams()一致的默认配置
	 * （不指定orientation），管线在检查格式前即确定orientation（与validate()返回值无关）。
	 * 若结果为Rotate0，说明设备树安装角已由翻转完全消去。
	 */
	int32_t undone = 0;
	auto probe = cam_->generateConfiguration({ libcamera::StreamRole::Viewfinder });
	if (!probe || probe->empty()) {
		ALOGW("%s 生成不了配置，按 libcamera 不翻转处理", name_.c_str());
	} else {
		probe->validate();
		if (probe->orientation == libcamera::Orientation::Rotate0)
			undone = ccw;
	}

	/* 设备树安装角与系统横屏自然方向同参照系，扣除libcamera翻转后按(360 - ccw)换算为顺时针。 */
	const int32_t natural = (ccw - undone + 360) % 360;
	facts_.orientation = (360 - natural) % 360;
	ALOGI("%s orientation: mounted %d deg CCW (landscape frame), %d deg undone by libcamera "
	      "flips, %d deg in the natural orientation => SENSOR_ORIENTATION %d",
	      name_.c_str(), ccw, undone, natural, facts_.orientation);

	/*
	 * 闪光灯：仅后摄具备，由内核暴露为/sys/class/leds/white:flash（PM8350C 1+4路），
	 * 写权限来自ueventd.gaokun3.rc（brightness 0664 root camera）。节点不可写时按无闪光灯声明。
	 */
	if (!facts_.frontFacing && access((std::string(kRearFlashLed) + "/brightness").c_str(),
					  W_OK) == 0)
		facts_.flashLed = kRearFlashLed;

	/*
	 * 对焦马达：仅后摄具备dw9714 VCM（I2C 1-000c，独立V4L2子设备）。此处仅查找节点而不打开，
	 * 避免提前触发pm_runtime上电（见Lens.h），实际open推迟至Session::init()。
	 * 前摄（hi846/s5k4h7）无马达，hasAf保持false并按定焦声明。
	 */
	if (!facts_.frontFacing && !Lens::findNode().empty()) {
		facts_.hasAf = true;
		ALOGI("%s 检测到对焦马达（VCM），将声明 AF", name_.c_str());
	}
	auto model = props.get(libcamera::properties::Model);
	facts_.pdLayout = !facts_.frontFacing && model ? pdLayoutFor(*model) : nullptr;

	/*
	 * 输出尺寸列表：会话按最大流尺寸向管线请求画面（Session::hwIspFrameSize()），流尺寸不超
	 * 半阵列时可选合并模式（后摄60fps），否则使用全尺寸模式（30fps）。同时提供降采样尺寸与全分辨率。
	 */
	auto ratio = [&](int w) {
		return std::make_pair(w, static_cast<int>(
			static_cast<int64_t>(w) * facts_.fovH / facts_.fovW) & ~1);
	};
	/*
	 * Besides the sensor's own aspect ratio, offer the standard sizes (and
	 * 320x240, which camera2 requires for JPEG on every camera): CameraX's
	 * video qualities and the camcorder profiles in
	 * etc/media_profiles_V1_0.xml map onto 640x480, 1280x720, 1920x1080
	 * and so on, and without them a camera gets no video at all (the rear
	 * one had only 640x474 and 1280x948). deliver() crops to each stream's
	 * aspect ratio.
	 *
	 * Also exact 4:3 and 16:9 sizes at full resolution: CameraX takes the
	 * largest size that matches its aspect ratio within a few pixels. With
	 * 1280x960 on the list and no full-size 4:3, Aperture took photos at
	 * 1280x960.
	 */
	const int w43 = facts_.fovH * 4 / 3 & ~1;
	const std::pair<int, int> candidates[] = {
		{ 320, 240 }, ratio(640), { 640, 480 }, { 1280, 720 }, ratio(1280), { 1280, 960 },
		{ 1920, 1080 }, { w43, w43 * 9 / 16 & ~1 }, { w43, facts_.fovH },
		{ facts_.fovW, facts_.fovH },
	};
	facts_.outputSizes.clear();
	for (const auto &s : candidates) {
		if (s.first > facts_.fovW || s.second > facts_.fovH ||
		    std::find(facts_.outputSizes.begin(), facts_.outputSizes.end(), s) !=
			    facts_.outputSizes.end())
			continue;
		facts_.outputSizes.push_back(s);
	}

	/*
	 * 30 fps unless probed: the full-size modes of both sensors run at 30 fps;
	 * probeCamera() takes the minimum frame duration of each output size from
	 * the sensor mode libcamera picks for it (the rear binned mode reaches
	 * 60 fps). Aperture crashes when switching to video if no range reaches
	 * 24 or 30 fps.
	 */
	facts_.minFrameDurationNs = 33333333;   /* 30 fps */
	probeCamera();

	characteristics_ = buildCharacteristics(facts_);
	if (characteristics_.empty()) {
		ALOGE("characteristics 构造失败");
		return false;
	}

	ALOGI("%s 就绪：阵列 %dx%d 有效 %dx%d 视野 %dx%d+%d+%d 朝向 %d（libcamera rotation=%d，逆时针） %s%s%s",
	      name_.c_str(), facts_.pixelArrayW, facts_.pixelArrayH,
	      facts_.activeW, facts_.activeH, facts_.fovW, facts_.fovH, facts_.fovX,
	      facts_.fovY, facts_.orientation, rawRotation,
	      facts_.frontFacing ? "前摄" : "后摄",
	      facts_.flashLed.empty() ? "" : "（带闪光灯）",
	      facts_.hasAf ? "（带自动对焦）" : "");
	return true;
}

/*
 * 通过配置libcamera（不开流）探测相机能力：
 * - 帧率：按每种去重后的hwIspFrameSize()配置一次相机并读取最短帧长（后摄ov13b10合并模式
 *   可达60fps，全尺寸模式30fps），失败时回退至30fps。
 * - 3A控制：IPA在configure后暴露可用控制项；无NV12输出（非qcom-ife管线）或acquire失败时不声明。
 */
void Device::probeCamera()
{
	facts_.minFrameDurationsNs.clear();
	facts_.evCompensation = facts_.aeLock = facts_.awbLock = facts_.awbPresets = false;
	facts_.manualCcm = false;
	facts_.manualSensor = false;
	ManualLimits limits;

	auto probe = cam_->generateConfiguration({ libcamera::StreamRole::Viewfinder });
	if (!probe || probe->empty())
		return;
	const auto fmts = probe->at(0).formats().pixelformats();
	if (std::find(fmts.begin(), fmts.end(), libcamera::formats::NV12) == fmts.end()) {
		ALOGW("%s: no NV12 output (the qcom-ife pipeline is required), nothing probed",
		      name_.c_str());
		return;
	}

	/*
	 * 探测仅在provider启动时执行一次，cameraserver读取特性后不会再更新；若相机暂时被其他
	 * 进程占用，短时重试以避免能力缺失。
	 */
	int busy = cam_->acquire();
	for (int i = 0; busy && i < kAcquireRetries; i++) {
		usleep(kAcquireRetryUs);
		busy = cam_->acquire();
	}
	if (busy) {
		ALOGE("%s: camera busy, frame rates and 3A controls not probed until the provider "
		      "restarts",
		      name_.c_str());
		return;
	}

	auto finish = [&]() {
		/* 手动曝光复用AE锁定的手动模式，范围取所有探测配置的交集；ISO 100对应单位模拟增益。 */
		if (facts_.aeLock && limits.seen && limits.expMaxUs > limits.expMinUs &&
		    limits.gainMax >= limits.gainMin && limits.frameMaxUs < INT64_MAX) {
			facts_.maxFrameDurationNs = limits.frameMaxUs * 1000;
			facts_.exposureMinNs = std::max<int64_t>(limits.expMinUs, 1) * 1000;
			facts_.exposureMaxNs =
				std::min(limits.expMaxUs * 1000, facts_.maxFrameDurationNs);
			facts_.isoMin = static_cast<int32_t>(std::ceil(limits.gainMin * 100.0));
			facts_.isoMax = static_cast<int32_t>(std::floor(limits.gainMax * 100.0));
			facts_.manualSensor = facts_.exposureMaxNs > facts_.exposureMinNs &&
					      facts_.isoMax >= facts_.isoMin;
		}
		ALOGI("%s: manual sensor %d: exposure %lld-%lld ns, ISO %d-%d, frame up to %lld ns",
		      name_.c_str(), facts_.manualSensor, (long long)facts_.exposureMinNs,
		      (long long)facts_.exposureMaxNs, facts_.isoMin, facts_.isoMax,
		      (long long)facts_.maxFrameDurationNs);
		cam_->release();
	};

	std::map<std::pair<unsigned int, unsigned int>, int64_t> byFrame;
	for (const auto &s : facts_.outputSizes) {
		const libcamera::Size frame = Session::hwIspFrameSize(facts_, s.first, s.second);
		const auto key = std::make_pair(frame.width, frame.height);
		auto it = byFrame.find(key);
		if (it == byFrame.end()) {
			int64_t ns = facts_.minFrameDurationNs;
			auto cfg = cam_->generateConfiguration({ libcamera::StreamRole::Viewfinder });
			if (cfg && !cfg->empty()) {
				cfg->at(0).size = frame;
				cfg->at(0).pixelFormat = libcamera::formats::NV12;
				cfg->at(0).bufferCount = 4;
				if (cfg->validate() != libcamera::CameraConfiguration::Invalid &&
				    !cam_->configure(cfg.get())) {
					accumulateLimits(limits);
					const auto &ctrls = cam_->controls();
					auto ci = ctrls.find(&libcamera::controls::FrameDurationLimits);
					if (ci != ctrls.end()) {
						/*
						 * 单位微秒；上限按60fps，误差在1%以内即视为60fps
						 * （如ov13b10合并模式最短帧长16.78ms）。
						 */
						const int64_t us = ci->second.min().get<int64_t>();
						ns = us * 1000 <= kMinFrameDuration60Ns * 101 / 100
							     ? kMinFrameDuration60Ns
							     : std::min(us * 1000, facts_.minFrameDurationNs);
					}
				}
			}
			it = byFrame.emplace(key, ns).first;
			ALOGI("%s: frame %ux%u: shortest frame %.2f ms", name_.c_str(), frame.width,
			      frame.height, ns / 1e6);
		}
		facts_.minFrameDurationsNs.push_back(it->second);
	}
	probe3aControls();
	finish();
}

void Device::accumulateLimits(ManualLimits &l)
{
	const auto &ctrls = cam_->controls();
	auto e = ctrls.find(&libcamera::controls::ExposureTime);
	auto g = ctrls.find(&libcamera::controls::AnalogueGain);
	auto f = ctrls.find(&libcamera::controls::FrameDurationLimits);
	if (e == ctrls.end() || g == ctrls.end() || f == ctrls.end())
		return;
	l.expMinUs = std::max<int64_t>(l.expMinUs, e->second.min().get<int32_t>());
	l.expMaxUs = std::min<int64_t>(l.expMaxUs, e->second.max().get<int32_t>());
	l.gainMin = std::max<double>(l.gainMin, g->second.min().get<float>());
	l.gainMax = std::min<double>(l.gainMax, g->second.max().get<float>());
	l.frameMaxUs = std::min(l.frameMaxUs, f->second.max().get<int64_t>());
	l.seen = true;
}

/* 在已配置状态下探测libcamera支持的3A控制项 */
void Device::probe3aControls()
{
	const auto &ctrls = cam_->controls();
	auto takes = [&](const libcamera::ControlId &id, int32_t value) {
		auto it = ctrls.find(&id);
		if (it == ctrls.end())
			return false;
		for (const auto &v : it->second.values())
			if (v.get<int32_t>() == value)
				return true;
		return false;
	};

	facts_.evCompensation = ctrls.count(&libcamera::controls::ExposureValue);
	facts_.aeLock = takes(libcamera::controls::ExposureTimeMode,
			      libcamera::controls::ExposureTimeModeManual) &&
			takes(libcamera::controls::AnalogueGainMode,
			      libcamera::controls::AnalogueGainModeManual);
	facts_.awbLock = ctrls.count(&libcamera::controls::AwbEnable) &&
			 ctrls.count(&libcamera::controls::ColourGains);
	facts_.manualCcm = facts_.awbLock &&
			   ctrls.count(&libcamera::controls::ColourCorrectionMatrix);
	facts_.awbPresets = ctrls.count(&libcamera::controls::AwbEnable) &&
			    ctrls.count(&libcamera::controls::ColourTemperature);
	facts_.antibanding = takes(libcamera::controls::AeFlickerMode,
				   libcamera::controls::FlickerManual) &&
			     ctrls.count(&libcamera::controls::AeFlickerPeriod);
	ALOGI("%s: 3A controls: exposure compensation %d, AE lock %d, AWB lock %d, AWB presets %d, "
	      "antibanding %d",
	      name_.c_str(), facts_.evCompensation, facts_.aeLock, facts_.awbLock,
	      facts_.awbPresets, facts_.antibanding);
}

ndk::ScopedAStatus Device::getCameraCharacteristics(CameraMetadata *out)
{
	std::lock_guard<std::mutex> lk(mutex_);
	out->metadata = characteristics_;
	return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Device::getPhysicalCameraCharacteristics(const std::string &,
							    CameraMetadata *)
{
	/* 非逻辑多摄，无物理子相机。 */
	return err(Status::ILLEGAL_ARGUMENT);
}

ndk::ScopedAStatus Device::getResourceCost(CameraResourceCost *out)
{
	out->resourceCost = 100;     /* 前后摄共用同一libcamera管线，同时仅可打开一个 */
	out->conflictingDevices.clear();
	return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Device::isStreamCombinationSupported(const StreamConfiguration &cfg,
							bool *out)
{
	/* 与Session::configureStreams()共用同一判据（Metadata.h），与MAX_NUM_OUTPUT_STREAMS一致。 */
	std::string why;
	*out = streamCombinationSupported(cfg, facts_, &why);
	if (!*out)
		ALOGI("isStreamCombinationSupported: 否（%s）", why.c_str());
	return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Device::open(const std::shared_ptr<ICameraDeviceCallback> &cb,
				std::shared_ptr<ICameraDeviceSession> *out)
{
	std::lock_guard<std::mutex> lk(mutex_);
	if (!cb)
		return err(Status::ILLEGAL_ARGUMENT);

	auto session = ndk::SharedRefBase::make<Session>(cam_, facts_, cb);
	if (!session->init()) {
		ALOGE("Session::init 失败");
		return err(Status::INTERNAL_ERROR);
	}
	/* 相机占用期间手电筒不可用（框架约定），闪光灯改由会话按请求控制。 */
	inUse_ = true;
	if (!facts_.flashLed.empty()) {
		resetTorchLocked();
		provider_->notifyTorch(name_, TorchModeStatus::NOT_AVAILABLE);
	}
	session->setOnClosed([this] { onSessionClosed(); });
	*out = session;
	ALOGI("%s 已打开", name_.c_str());
	return ndk::ScopedAStatus::ok();
}

void Device::onSessionClosed()
{
	std::lock_guard<std::mutex> lk(mutex_);
	inUse_ = false;
	if (!facts_.flashLed.empty()) {
		resetTorchLocked();
		provider_->notifyTorch(name_, TorchModeStatus::AVAILABLE_OFF);
	}
}

void Device::resetTorchLocked()
{
	setLedLevel(0);
	torchOn_ = false;
	torchLevel_ = kTorchDefaultLevel;
}

bool Device::setLedLevel(int32_t level)
{
	if (facts_.flashLed.empty())
		return false;
	/*
	 * 第level档取不小于level/kTorchMaxLevel×255的最小brightness：驱动按
	 * brightness×最大电流/LED_FULL(255)向下取整，结果精确对应目标档位电流（见Metadata.h）。
	 * 设备树未设max-brightness，max_brightness默认为255，不会被LED core截断。
	 */
	const int32_t brightness = (level * kLedFull + kTorchMaxLevel - 1) / kTorchMaxLevel;
	return writeSysfs(facts_.flashLed + "/brightness", std::to_string(brightness));
}

ndk::ScopedAStatus Device::openInjectionSession(
	const std::shared_ptr<ICameraDeviceCallback> &,
	std::shared_ptr<ICameraInjectionSession> *out)
{
	*out = nullptr;
	return err(Status::OPERATION_NOT_SUPPORTED);
}

ndk::ScopedAStatus Device::setTorchMode(bool on)
{
	/*
	 * 手电筒控制契约（ICameraDevice.aidl）：无闪光灯返回OPERATION_NOT_SUPPORTED，
	 * 相机被占用返回CAMERA_IN_USE，成功后需经provider回调上报状态。
	 */
	std::lock_guard<std::mutex> lk(mutex_);
	if (facts_.flashLed.empty())
		return err(Status::OPERATION_NOT_SUPPORTED);
	if (inUse_)
		return err(Status::CAMERA_IN_USE);
	/* 开启时使用当前档位（亮起时为turnOnTorchWithStrengthLevel所设档位，关闭后复位为默认档）。 */
	if (!setLedLevel(on ? torchLevel_ : 0))
		return err(Status::INTERNAL_ERROR);
	torchOn_ = on;
	if (!on)
		torchLevel_ = kTorchDefaultLevel;
	provider_->notifyTorch(name_, on ? TorchModeStatus::AVAILABLE_ON
					 : TorchModeStatus::AVAILABLE_OFF);
	ALOGI("%s torch %s, level %d/%d", name_.c_str(), on ? "on" : "off", torchLevel_,
	      kTorchMaxLevel);
	return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Device::turnOnTorchWithStrengthLevel(int32_t level)
{
	/*
	 * 设定手电筒档位并在关闭时同时点亮（ICameraDevice.aidl）。cameraserver原样转发档位，
	 * 越界由HAL返回ILLEGAL_ARGUMENT。仅灭→亮时上报状态，亮起状态下调档由cameraserver自行广播。
	 */
	std::lock_guard<std::mutex> lk(mutex_);
	if (facts_.flashLed.empty())
		return err(Status::OPERATION_NOT_SUPPORTED);
	if (level < 1 || level > kTorchMaxLevel)
		return err(Status::ILLEGAL_ARGUMENT);
	if (inUse_)
		return err(Status::CAMERA_IN_USE);
	if (!setLedLevel(level))
		return err(Status::INTERNAL_ERROR);
	torchLevel_ = level;
	if (!torchOn_) {
		torchOn_ = true;
		provider_->notifyTorch(name_, TorchModeStatus::AVAILABLE_ON);
	}
	ALOGI("%s torch level %d/%d", name_.c_str(), level, kTorchMaxLevel);
	return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Device::getTorchStrengthLevel(int32_t *out)
{
	std::lock_guard<std::mutex> lk(mutex_);
	if (facts_.flashLed.empty())
		return err(Status::OPERATION_NOT_SUPPORTED);
	*out = torchLevel_;
	return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Device::constructDefaultRequestSettings(RequestTemplate type,
							   CameraMetadata *out)
{
	if (!templateSupported(static_cast<int>(type), facts_))
		return err(Status::ILLEGAL_ARGUMENT);
	out->metadata = buildDefaultRequest(static_cast<int>(type), facts_);
	if (out->metadata.empty())
		return err(Status::INTERNAL_ERROR);
	return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Device::isStreamCombinationWithSettingsSupported(
	const StreamConfiguration &cfg, bool *out)
{
	return isStreamCombinationSupported(cfg, out);
}

ndk::ScopedAStatus Device::getSessionCharacteristics(const StreamConfiguration &,
						     CameraMetadata *out)
{
	/* 会话特性与静态特性一致（无随流配置变化的特性）。 */
	std::lock_guard<std::mutex> lk(mutex_);
	out->metadata = characteristics_;
	return ndk::ScopedAStatus::ok();
}

} /* namespace gaokun3 */
