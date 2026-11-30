/* SPDX-License-Identifier: Apache-2.0 */
#include "Provider.h"
#include "Device.h"

#include <algorithm>

#include <aidl/android/hardware/camera/common/CameraDeviceStatus.h>
#include <aidl/android/hardware/camera/common/Status.h>
#include <aidl/android/hardware/camera/common/TorchModeStatus.h>
#include <aidl/android/hardware/camera/common/VendorTagSection.h>
#include <aidl/android/hardware/camera/device/ICameraDevice.h>
#include <aidl/android/hardware/camera/provider/ICameraProviderCallback.h>
#include <log/log.h>

#include <libcamera/property_ids.h>

using ::aidl::android::hardware::camera::common::Status;
using ::aidl::android::hardware::camera::common::TorchModeStatus;
using ::aidl::android::hardware::camera::common::VendorTagSection;
using ::aidl::android::hardware::camera::device::ICameraDevice;
using ::aidl::android::hardware::camera::provider::CameraIdAndStreamCombination;
using ::aidl::android::hardware::camera::provider::ConcurrentCameraIdCombination;
using ::aidl::android::hardware::camera::provider::ICameraProviderCallback;

namespace gaokun3 {

namespace {
ndk::ScopedAStatus err(Status s)
{
	return ndk::ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(s));
}
} /* namespace */

Provider::Provider() = default;

Provider::~Provider()
{
	if (cm_)
		cm_->stop();
}

bool Provider::init()
{
	cm_ = std::make_unique<libcamera::CameraManager>();
	int ret = cm_->start();
	if (ret) {
		ALOGE("libcamera CameraManager::start 失败: %d", ret);
		return false;
	}

	auto cams = cm_->cameras();
	ALOGI("libcamera 发现 %zu 个相机", cams.size());
	/*
	 * 固定相机ID顺序：libcamera枚举顺序随media设备探测顺序变化，而Android约定
	 * ID 0为后摄（部分应用直接open("0")且框架按ID保存配置）。按Location排序使Back
	 * 恒在首位，其余按libcamera id字典序排列。
	 */
	std::sort(cams.begin(), cams.end(),
		  [](const std::shared_ptr<libcamera::Camera> &a,
		     const std::shared_ptr<libcamera::Camera> &b) {
			  auto loc = [](const std::shared_ptr<libcamera::Camera> &c) {
				  auto l = c->properties().get(libcamera::properties::Location);
				  return l && *l == libcamera::properties::CameraLocationBack ? 0 : 1;
			  };
			  const int la = loc(a), lb = loc(b);
			  if (la != lb)
				  return la < lb;
			  return a->id() < b->id();
		  });
	int idx = 0;
	for (const auto &c : cams) {
		std::string name = std::string("device@") + kDeviceVersion +
				   "/internal/" + std::to_string(idx);
		cameras_[name] = c;
		ALOGI("  %s  ←  %s", name.c_str(), c->id().c_str());
		idx++;
	}
	/*
	 * 注册服务前预创建各相机的Device：Device::init()需按输出尺寸遍历配置libcamera
	 * 以探测最短帧长。前后摄共用同一流水线、同一时刻仅能acquire一个相机，若延至注册
	 * 后探测可能与其他会话或进程冲突而回退至30fps，且会阻塞binder调用；失败项留待
	 * getCameraDeviceInterface()重试。
	 */
	for (const auto &kv : cameras_) {
		auto dev = ndk::SharedRefBase::make<Device>(kv.second, kv.first, this);
		if (dev->init())
			devices_[kv.first] = dev;
		else
			ALOGW("Device init failed for %s, will retry on first use", kv.first.c_str());
	}
	/* 未发现任何相机时返回失败，避免注册空provider掩盖camss未探测或DTB缺失问题。 */
	return !cameras_.empty();
}

ndk::ScopedAStatus Provider::setCallback(
	const std::shared_ptr<ICameraProviderCallback> &callback)
{
	std::lock_guard<std::mutex> lk(mutex_);
	cb_ = callback;
	if (cb_) {
		/* 内置相机常驻，注册回调时立即上报PRESENT状态。 */
		for (const auto &kv : cameras_)
			cb_->cameraDeviceStatusChange(
				kv.first,
				aidl::android::hardware::camera::common::CameraDeviceStatus::PRESENT);
	}
	return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Provider::getVendorTags(std::vector<VendorTagSection> *out)
{
	out->clear();      /* 无厂商私有tag */
	return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Provider::getCameraIdList(std::vector<std::string> *out)
{
	std::lock_guard<std::mutex> lk(mutex_);
	out->clear();
	for (const auto &kv : cameras_)
		out->push_back(kv.first);
	return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Provider::getCameraDeviceInterface(
	const std::string &name, std::shared_ptr<ICameraDevice> *out)
{
	std::lock_guard<std::mutex> lk(mutex_);

	auto it = devices_.find(name);
	if (it != devices_.end()) {
		*out = it->second;
		return ndk::ScopedAStatus::ok();
	}

	auto cit = cameras_.find(name);
	if (cit == cameras_.end()) {
		ALOGE("getCameraDeviceInterface: 未知设备名 %s", name.c_str());
		return err(Status::ILLEGAL_ARGUMENT);
	}

	auto dev = ndk::SharedRefBase::make<Device>(cit->second, name, this);
	if (!dev->init()) {
		ALOGE("Device::init 失败: %s", name.c_str());
		return err(Status::INTERNAL_ERROR);
	}
	devices_[name] = dev;
	*out = dev;
	return ndk::ScopedAStatus::ok();
}

void Provider::notifyTorch(const std::string &deviceName, TorchModeStatus status)
{
	std::shared_ptr<ICameraProviderCallback> cb;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		cb = cb_;
	}
	if (cb)
		cb->torchModeStatusChange(deviceName, status);
}

ndk::ScopedAStatus Provider::notifyDeviceStateChange(int64_t state)
{
	/* 本机无折叠/展开等设备形态变化，直接忽略。 */
	ALOGD("notifyDeviceStateChange(%lld) —— 忽略", (long long)state);
	return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Provider::getConcurrentCameraIds(
	std::vector<ConcurrentCameraIdCombination> *out)
{
	out->clear();      /* 前后摄共用同一管线，不支持并发开启 */
	return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Provider::isConcurrentStreamCombinationSupported(
	const std::vector<CameraIdAndStreamCombination> &, bool *out)
{
	*out = false;
	return ndk::ScopedAStatus::ok();
}

} /* namespace gaokun3 */
