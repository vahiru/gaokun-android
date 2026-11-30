/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

#include <aidl/android/hardware/camera/device/BnCameraDevice.h>
#include <libcamera/libcamera.h>

#include "Metadata.h"

namespace gaokun3 {

class Provider;

class Device : public aidl::android::hardware::camera::device::BnCameraDevice {
public:
	/* provider用于向框架上报手电筒状态；Provider持有所有Device，生命周期更长。 */
	Device(std::shared_ptr<libcamera::Camera> cam, std::string name, Provider *provider);
	~Device() override;

	/* 从libcamera提取传感器参数并预构造characteristics。 */
	bool init();

	::ndk::ScopedAStatus getCameraCharacteristics(
		aidl::android::hardware::camera::device::CameraMetadata *out) override;
	::ndk::ScopedAStatus getPhysicalCameraCharacteristics(
		const std::string &in_physicalCameraId,
		aidl::android::hardware::camera::device::CameraMetadata *out) override;
	::ndk::ScopedAStatus getResourceCost(
		aidl::android::hardware::camera::common::CameraResourceCost *out) override;
	::ndk::ScopedAStatus isStreamCombinationSupported(
		const aidl::android::hardware::camera::device::StreamConfiguration &in_streams,
		bool *out) override;
	::ndk::ScopedAStatus open(
		const std::shared_ptr<aidl::android::hardware::camera::device::
					      ICameraDeviceCallback> &in_callback,
		std::shared_ptr<aidl::android::hardware::camera::device::ICameraDeviceSession>
			*out) override;
	::ndk::ScopedAStatus openInjectionSession(
		const std::shared_ptr<aidl::android::hardware::camera::device::
					      ICameraDeviceCallback> &in_callback,
		std::shared_ptr<aidl::android::hardware::camera::device::ICameraInjectionSession>
			*out) override;
	::ndk::ScopedAStatus setTorchMode(bool in_on) override;
	::ndk::ScopedAStatus turnOnTorchWithStrengthLevel(int32_t in_torchStrength) override;
	::ndk::ScopedAStatus getTorchStrengthLevel(int32_t *out) override;
	::ndk::ScopedAStatus constructDefaultRequestSettings(
		aidl::android::hardware::camera::device::RequestTemplate in_type,
		aidl::android::hardware::camera::device::CameraMetadata *out) override;
	::ndk::ScopedAStatus isStreamCombinationWithSettingsSupported(
		const aidl::android::hardware::camera::device::StreamConfiguration &in_streams,
		bool *out) override;
	::ndk::ScopedAStatus getSessionCharacteristics(
		const aidl::android::hardware::camera::device::StreamConfiguration &in_sessionConfig,
		aidl::android::hardware::camera::device::CameraMetadata *out) override;

	const SensorFacts &facts() const { return facts_; }
	std::shared_ptr<libcamera::Camera> camera() const { return cam_; }

private:
	/* 填充facts_.minFrameDurationsNs和3A控制支持标志，见Device.cpp。 */
	void probeCamera();
	/* 探测时相机被占用的重试次数与间隔（共约1s）。 */
	static constexpr int kAcquireRetries = 5;
	static constexpr unsigned int kAcquireRetryUs = 200000;
	void probe3aControls();
	/* 每种探测过的配置都接受的曝光、增益与帧长范围 */
	struct ManualLimits {
		int64_t expMinUs = 0, expMaxUs = INT64_MAX;
		double gainMin = 0.0, gainMax = 1e9;
		int64_t frameMaxUs = INT64_MAX;
		bool seen = false;
	};
	void accumulateLimits(ManualLimits &l);
	/* 会话关闭时由Session回调，释放相机占用并恢复手电筒可用状态。 */
	void onSessionClosed();
	/* 按手电筒档位（1..kTorchMaxLevel，0表示关闭）写入LED brightness；无闪光灯时返回false。 */
	bool setLedLevel(int32_t level);
	/* 关闭手电筒并将档位复位为默认值（相机打开或会话关闭时调用）。 */
	void resetTorchLocked();

	std::mutex mutex_;
	std::shared_ptr<libcamera::Camera> cam_;
	std::string name_;
	Provider *provider_ = nullptr;
	bool inUse_ = false;
	/* 手电筒开关状态与当前档位；关闭时档位复位为kTorchDefaultLevel（遵循ICameraDevice.aidl约定）。 */
	bool torchOn_ = false;
	int32_t torchLevel_ = kTorchDefaultLevel;
	SensorFacts facts_;
	std::vector<uint8_t> characteristics_;
};

} /* namespace gaokun3 */
