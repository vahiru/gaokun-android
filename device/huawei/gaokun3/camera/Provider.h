/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <map>
#include <memory>
#include <mutex>
#include <string>

#include <aidl/android/hardware/camera/provider/BnCameraProvider.h>
#include <libcamera/libcamera.h>

#include "Metadata.h"

namespace gaokun3 {

/*
 * 命名与注册约定（对应AOSP框架CameraProviderManager的parseDeviceName()、
 * ExternalCameraDevice及external-service实现）：
 *   设备名："device@<major>.<minor>/<type>/<id>"（内置相机type为"internal"）
 *   版本："1.1"
 *   服务名：<ICameraProvider::descriptor> + "/" + <实例名>
 */
inline constexpr char kDeviceVersion[] = "1.1";
inline constexpr char kInstance[] = "internal/0";

class Provider : public aidl::android::hardware::camera::provider::BnCameraProvider {
public:
	Provider();
	~Provider() override;

	/* 初始化libcamera并枚举相机；失败返回false，此时不应注册服务。 */
	bool init();

	::ndk::ScopedAStatus setCallback(
		const std::shared_ptr<aidl::android::hardware::camera::provider::
					      ICameraProviderCallback> &callback) override;
	::ndk::ScopedAStatus getVendorTags(
		std::vector<aidl::android::hardware::camera::common::VendorTagSection>
			*_aidl_return) override;
	::ndk::ScopedAStatus getCameraIdList(std::vector<std::string> *_aidl_return) override;
	::ndk::ScopedAStatus getCameraDeviceInterface(
		const std::string &in_cameraDeviceName,
		std::shared_ptr<aidl::android::hardware::camera::device::ICameraDevice>
			*_aidl_return) override;
	::ndk::ScopedAStatus notifyDeviceStateChange(int64_t in_deviceState) override;
	::ndk::ScopedAStatus getConcurrentCameraIds(
		std::vector<aidl::android::hardware::camera::provider::
				    ConcurrentCameraIdCombination> *_aidl_return) override;
	::ndk::ScopedAStatus isConcurrentStreamCombinationSupported(
		const std::vector<aidl::android::hardware::camera::provider::
					  CameraIdAndStreamCombination> &in_configs,
		bool *_aidl_return) override;

	/* 将手电筒状态变化上报框架（由Device在setTorchMode/open/close时调用）。 */
	void notifyTorch(const std::string &deviceName,
			 aidl::android::hardware::camera::common::TorchModeStatus status);

private:
	std::mutex mutex_;
	std::unique_ptr<libcamera::CameraManager> cm_;
	std::shared_ptr<aidl::android::hardware::camera::provider::ICameraProviderCallback> cb_;
	/* AIDL设备名到libcamera相机及已创建ICameraDevice的映射 */
	std::map<std::string, std::shared_ptr<libcamera::Camera>> cameras_;
	std::map<std::string,
		 std::shared_ptr<aidl::android::hardware::camera::device::ICameraDevice>> devices_;
};

} /* namespace gaokun3 */
