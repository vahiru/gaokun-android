/* SPDX-License-Identifier: Apache-2.0 */
/*
 * gaokun3相机HAL：会话管理、流配置、请求调度，以及将libcamera（qcom-ife管线）
 * 输出的NV12帧裁剪缩放并交付至Android gralloc缓冲与JPEG编码。
 */
#include "Session.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <pthread.h>
#include <fcntl.h>
#include <span>
#include <thread>
#include <sys/system_properties.h>
#include <unistd.h>

#include <aidl/android/hardware/camera/common/Status.h>
#include <aidl/android/hardware/camera/device/ConfigureStreamsRet.h>
#include <aidl/android/hardware/camera/device/ErrorCode.h>
#include <aidl/android/hardware/camera/device/ErrorMsg.h>
#include <aidl/android/hardware/camera/device/ICameraDeviceCallback.h>
#include <aidl/android/hardware/camera/device/ICameraOfflineSession.h>
#include <aidl/android/hardware/camera/device/NotifyMsg.h>
#include <aidl/android/hardware/camera/device/ShutterMsg.h>
#include <aidl/android/hardware/camera/device/CameraBlob.h>
#include <aidl/android/hardware/camera/device/CameraBlobId.h>
#include <aidlcommonsupport/NativeHandle.h>
#include <jpeglib.h>
#include <hardware/gralloc.h>
#include <libyuv.h>
#include <linux/dma-buf.h>
#include <log/log.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
/* 不可直接包含<system/camera_metadata_tags.h>：该头文件无include guard且已由
 * <system/camera_metadata.h>（经Metadata.h）引入，重复包含会引发枚举重定义错误。 */
#include <system/graphics.h>
#include <ui/GraphicBufferMapper.h>
#include <ui/Rect.h>
#include <utils/Errors.h>

#include <libcamera/control_ids.h>
#include <libcamera/formats.h>
#include <libcamera/orientation.h>
#include <libcamera/property_ids.h>
#include <libcamera/transform.h>

using ::aidl::android::hardware::camera::common::Status;
using ::aidl::android::hardware::camera::device::BufferCache;
using ::aidl::android::hardware::camera::device::BufferStatus;
using ::aidl::android::hardware::camera::device::CameraBlob;
using ::aidl::android::hardware::camera::device::CameraBlobId;
using ::aidl::android::hardware::camera::device::CameraMetadata;
using ::aidl::android::hardware::camera::device::CaptureRequest;
using ::aidl::android::hardware::camera::device::CaptureResult;
using ::aidl::android::hardware::camera::device::ErrorCode;
using ::aidl::android::hardware::camera::device::ErrorMsg;
using ::aidl::android::hardware::camera::device::HalStream;
using ::aidl::android::hardware::camera::device::ICameraDeviceCallback;
using ::aidl::android::hardware::camera::device::NotifyMsg;
using ::aidl::android::hardware::camera::device::RequestTemplate;
using ::aidl::android::hardware::camera::device::ShutterMsg;
using ::aidl::android::hardware::camera::device::StreamBuffer;
using ::aidl::android::hardware::camera::device::StreamConfiguration;

namespace gaokun3 {

namespace {
ndk::ScopedAStatus err(Status s)
{
	return ndk::ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(s));
}

/*
 * 将jpeg_mem_dest生成的JPEG数据写入BLOB缓冲raw（长度blobSize），并在末尾附加CameraBlob。
 * 当输出超出预分配空间时jpeg_mem_dest会重新malloc缓冲（out != raw），须拷回后释放。
 */
bool finishJpegBlob(void *raw, int32_t blobSize, unsigned char *out, size_t jpegLen)
{
	const size_t maxJpeg = static_cast<size_t>(blobSize) - sizeof(CameraBlob);
	bool ok = false;
	if (jpegLen > 0 && jpegLen <= maxJpeg) {
		if (out != raw)
			memcpy(raw, out, jpegLen);
		CameraBlob blob;
		blob.blobId = CameraBlobId::JPEG;
		blob.blobSizeBytes = static_cast<int32_t>(jpegLen);
		memcpy(static_cast<uint8_t *>(raw) + blobSize - sizeof(CameraBlob),
		       &blob, sizeof(CameraBlob));
		ok = true;
	} else {
		ALOGE("JPEG of %zu bytes is empty or larger than the BLOB buffer (%zu bytes)",
		      jpegLen, maxJpeg);
	}
	if (out != raw)
		free(out);
	return ok;
}

/*
 * 将Android顺时针JPEG旋转角（ANDROID_JPEG_ORIENTATION）映射为libyuv::RotationMode。
 * libyuv旋转定义同样为顺时针（kRotate90/kRotate270），直接一一对应，不可取反。
 * 非法角度回退为不旋转并告警。
 */
libyuv::RotationMode toLibyuvRotation(int32_t deg)
{
	switch (deg) {
	case 90:
		return libyuv::kRotate90;
	case 180:
		return libyuv::kRotate180;
	case 270:
		return libyuv::kRotate270;
	case 0:
		return libyuv::kRotate0;
	default:
		ALOGW("JPEG_ORIENTATION=%d 不是 0/90/180/270，按不旋转处理", deg);
		return libyuv::kRotate0;
	}
}
} /* namespace */

Session::Session(std::shared_ptr<libcamera::Camera> cam, SensorFacts facts,
		 std::shared_ptr<ICameraDeviceCallback> cb)
	: flashLed_(facts.flashLed), cam_(std::move(cam)), facts_(std::move(facts)),
	  cb_(std::move(cb))
{
	if (!flashLed_.empty()) {
		char buf[32] = {};
		int fd = open((flashLed_ + "/max_brightness").c_str(), O_RDONLY | O_CLOEXEC);
		if (fd >= 0) {
			ssize_t n = read(fd, buf, sizeof(buf) - 1);
			::close(fd);   /* 调用POSIX close而非Session::close() */
			if (n > 0) {
				std::string v(buf, static_cast<size_t>(n));
				while (!v.empty() && (v.back() == '\n' || v.back() == ' '))
					v.pop_back();
				if (!v.empty())
					ledMax_ = v;
			}
		}
	}
}

void Session::setLed(bool on)
{
	if (flashLed_.empty() || on == ledOn_)
		return;
	int fd = open((flashLed_ + "/brightness").c_str(), O_WRONLY | O_CLOEXEC);
	if (fd < 0) {
		ALOGE("闪光灯：打不开 %s/brightness: %s", flashLed_.c_str(), strerror(errno));
		return;
	}
	const std::string v = on ? ledMax_ : "0";
	if (write(fd, v.c_str(), v.size()) != static_cast<ssize_t>(v.size()))
		ALOGE("闪光灯：写 brightness 失败: %s", strerror(errno));
	else
		ledOn_ = on;
	::close(fd);
}

void Session::parseFlashControls(const std::vector<uint8_t> &settings, uint8_t *trigger,
				 uint8_t *intent)
{
	/* 请求设置为空表示沿用上一帧（CaptureRequest.aidl契约），保持粘滞状态不变。 */
	if (settings.empty())
		return;
	const camera_metadata_t *m =
		reinterpret_cast<const camera_metadata_t *>(settings.data());
	camera_metadata_ro_entry_t e;
	if (find_camera_metadata_ro_entry(m, ANDROID_CONTROL_AE_MODE, &e) == 0 && e.count)
		aeMode_ = e.data.u8[0];
	if (find_camera_metadata_ro_entry(m, ANDROID_FLASH_MODE, &e) == 0 && e.count)
		flashMode_ = e.data.u8[0];
	if (trigger &&
	    find_camera_metadata_ro_entry(m, ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER, &e) == 0 &&
	    e.count)
		*trigger = e.data.u8[0];
	if (intent &&
	    find_camera_metadata_ro_entry(m, ANDROID_CONTROL_CAPTURE_INTENT, &e) == 0 && e.count)
		*intent = e.data.u8[0];
}

Session::~Session()
{
	close();
}

bool Session::init()
{
	/* 从vendor只读属性获取EXIF厂商与型号 */
	{
		char v[PROP_VALUE_MAX] = {};
		exifMake_ = __system_property_get("ro.product.vendor.manufacturer", v) > 0 ? v : "HUAWEI";
		exifModel_ = __system_property_get("ro.product.vendor.model", v) > 0 ? v : "gaokun3";
	}
	if (cam_->acquire()) {
		ALOGE("libcamera Camera::acquire 失败（是不是已经被别人占了）");
		return false;
	}
	cam_->requestCompleted.connect(this, &Session::onRequestCompleted);
	/* 框架建立会话时会获取两个FMQ描述符；本HAL不使用FMQ回传结果（fmqResultSize恒为0），
	 * 但须提供有效队列（容量参照AOSP ExternalCameraDeviceSession）。 */
	requestQueue_ = std::make_shared<MetadataQueue>(1 << 20, false);
	resultQueue_ = std::make_shared<MetadataQueue>(1 << 20, false);
	if (!requestQueue_->isValid() || !resultQueue_->isValid()) {
		ALOGE("建 FMQ 元数据队列失败");
		return false;
	}

	/*
	 * 对焦马达在会话初始化时打开并上电（见Lens.h）；打开失败时降级为定焦而不阻塞会话启动，
	 * AutoFocus在无可用马达时固定上报INACTIVE/STATIONARY。
	 */
	if (facts_.hasAf) {
		lens_ = std::make_unique<Lens>();
		if (lens_->open())
			af_.attach(lens_.get());
		else {
			ALOGW("声明了 AF 但打不开 VCM —— 本次会话退化为定焦");
			lens_.reset();
		}
	}
	stillThread_ = std::thread([this] { stillWorker(); });
	return true;
}

ndk::ScopedAStatus Session::close()
{
	{
		std::unique_lock<std::mutex> lk(mutex_);
		if (closed_)
			return ndk::ScopedAStatus::ok();
		closed_ = true;

		if (streaming_) {
			streaming_ = false;
			/* 同configureStreams()：持mutex_调用stop()会与完成回调产生死锁，须先解锁。 */
			lk.unlock();
			cam_->stop();
			lk.lock();
		}
		cam_->requestCompleted.disconnect(this, &Session::onRequestCompleted);
		/* 等待在途JPEG任务完成（其仍在读取FULL映射并写入缓存中的JPEG缓冲） */
		waitStillJobs(lk);
		freeRequests_.clear();
		configRequests_.clear();
		reqBuffers_.clear();
		fullFree_.clear();
		fullHeld_.clear();
		pending_.clear();
		dropAllCaches();
		unmapFrames();
		allocator_.reset();
		config_.reset();
		cam_->release();
		setLed(false);   /* 会话关闭时强制熄灭闪光灯 */
		/* 先解除AutoFocus绑定再关闭VCM fd（顺序见Session.h）。 */
		af_.attach(nullptr);
		if (lens_) {
			lens_->close();
			lens_.reset();
		}
		ALOGI("会话已关闭");
	}
	/* 在途任务已排空，锁外停止JPEG工作线程 */
	{
		std::lock_guard<std::mutex> g(stillMutex_);
		stillStop_ = true;
	}
	stillCv_.notify_all();
	if (stillThread_.joinable())
		stillThread_.join();
	/* 在锁外通知Device，避免锁序冲突。 */
	if (onClosed_)
		onClosed_();
	return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::configureStreams(const StreamConfiguration &cfg,
					     std::vector<HalStream> *out)
{
	std::unique_lock<std::mutex> lk(mutex_);
	out->clear();

	{
		std::string why;
		if (!streamCombinationSupported(cfg, facts_, &why)) {
			ALOGE("configureStreams: 不支持的流组合（%s）", why.c_str());
			return err(Status::ILLEGAL_ARGUMENT);
		}
	}

	/* libcamera产出单路（或双路含FULL）NV12，本层经libyuv裁剪缩放分发至全部Android输出流。 */
	int32_t maxW = 0, maxH = 0;
	for (const auto &s2 : cfg.streams) {
		ALOGI("  请求流 id=%d %dx%d fmt=0x%x", s2.id, s2.width, s2.height,
		      static_cast<int>(s2.format));
		maxW = std::max(maxW, s2.width);
		maxH = std::max(maxH, s2.height);
	}

	if (streaming_) {
		/*
		 * 不可持mutex_调用cam_->stop()：stop()撤销在途请求并同步触发onRequestCompleted()，
		 * 而回调需要获取mutex_，持锁调用会导致死锁。
		 */
		streaming_ = false;
		lk.unlock();
		cam_->stop();
		lk.lock();
		/* 等待libcamera将全部在途请求以RequestCancelled回调归还后再清理状态，防止UAF。 */
		if (!pending_.empty()) {
			ALOGI("stop 后等待 %zu 个在途请求完成...", pending_.size());
			bool drained = drainCv_.wait_for(lk, std::chrono::milliseconds(3000),
							 [&] { return pending_.empty(); });
			if (!drained)
				ALOGW("stop 后 %zu 个在途请求仍未完成，强制清理", pending_.size());
		}
		waitStillJobs(lk);
		freeRequests_.clear();
		configRequests_.clear();
		reqBuffers_.clear();
		fullFree_.clear();
		fullHeld_.clear();
		pending_.clear();
		unmapFrames();
		allocator_.reset();
	}
	lastSettings_.clear();
	lastAfState_ = 0xff;

	/* 要求qcom-ife管线提供全范围BT.601 NV12输出（可选配RDI RAW流）。 */
	{
		auto probe = cam_->generateConfiguration({ libcamera::StreamRole::Viewfinder });
		std::vector<libcamera::PixelFormat> fmts;
		if (probe && !probe->empty())
			fmts = probe->at(0).formats().pixelformats();
		if (std::find(fmts.begin(), fmts.end(), libcamera::formats::NV12) == fmts.end()) {
			ALOGE("libcamera offers no NV12 output: the qcom-ife pipeline is required");
			return err(Status::INTERNAL_ERROR);
		}
	}

	const int32_t halfW = (facts_.activeW / 2 - 8) & ~7;
	const int32_t halfH = facts_.activeH / 2;
	const bool fullSize = !(maxW <= halfW && maxH <= halfH);
	/*
	 * 相位对焦依赖全尺寸传感器RAW帧中的PD像素（见PhaseDetect.h），由像素通路旁的RDI
	 * 同步输出；PD布局未知的传感器不请求RAW流，仅使用反差对焦。
	 */
	bool withRaw = fullSize && facts_.hasAf && facts_.pdLayout;

	/*
	 * 硬件ISP双路NV12输出：FULL路径输出全尺寸供JPEG编码，显示路径由IFE硬件缩放器直接缩小
	 * 供预览/录像/YUV流，避免非拍照帧映射与CPU降采样全尺寸画面。仅当显示路径面积不超过FULL
	 * 一半时启用，管线不支持时按下方回退顺序降级。
	 */
	int32_t dispW = 0, dispH = 0;
	bool anyBlob = false;
	for (const auto &s2 : cfg.streams) {
		if (s2.format == aidl::android::hardware::graphics::common::PixelFormat::BLOB) {
			anyBlob = true;
			continue;
		}
		dispW = std::max(dispW, s2.width);
		dispH = std::max(dispH, s2.height);
	}
	/*
	 * 显示路径尺寸按宽度向下取整高度：validate()由高度反推宽度并16字节对齐，高度向上取整
	 * 会多出16像素宽度（如1296x962变为1312x972），导致裁剪超出1%容差而额外触发缩放。
	 */
	auto dispSize = [&]() {
		libcamera::Size sz = hwIspFrameSize(facts_, dispW, dispH);
		const int64_t hf = static_cast<int64_t>(sz.width) * facts_.activeH / facts_.activeW;
		sz.height = static_cast<unsigned int>(std::max<int64_t>(dispH, hf) & ~1);
		return sz;
	};
	bool twoYuv = false;
	if (anyBlob && dispW > 0) {
		const libcamera::Size f = hwIspFrameSize(facts_, maxW, maxH);
		const libcamera::Size d = dispSize();
		twoYuv = static_cast<uint64_t>(d.width) * d.height * 2 <=
			 static_cast<uint64_t>(f.width) * f.height;
	}

	/* 按hwIspFrameSize()请求画面，由管线据此选择传感器模式并经IFE缩放至目标尺寸 */
	auto setUp = [&](bool two, bool raw) {
		libcamera::StreamConfiguration &vc = config_->at(0);
		vc.size = two ? dispSize() : hwIspFrameSize(facts_, maxW, maxH);
		vc.pixelFormat = libcamera::formats::NV12;
		vc.bufferCount = 4;
		size_t next = 1;
		if (two) {
			libcamera::StreamConfiguration &fc = config_->at(next++);
			fc.size = hwIspFrameSize(facts_, maxW, maxH);
			fc.pixelFormat = libcamera::formats::NV12;
			fc.bufferCount = vc.bufferCount;
		}
		if (raw) {
			libcamera::StreamConfiguration &rc = config_->at(next);
			rc.size = libcamera::Size(facts_.activeW, facts_.activeH);
			rc.bufferCount = vc.bufferCount;
		}
	};

	/*
	 * 配置回退顺序：双路+RAW → 双路 → 单路+RAW → 单路。双路与RAW均为可选优化，
	 * 某项被拒时保留另一项；若validate()删减了流同样视为不接受以防流角色错位。
	 */
	std::vector<std::pair<bool, bool>> tries;
	for (const bool two : { true, false })
		for (const bool raw : { true, false })
			if ((!two || twoYuv) && (!raw || withRaw))
				tries.emplace_back(two, raw);
	libcamera::CameraConfiguration::Status st = libcamera::CameraConfiguration::Invalid;
	bool configured = false;
	for (const auto &[two, raw] : tries) {
		std::vector<libcamera::StreamRole> roles = { libcamera::StreamRole::Viewfinder };
		if (two)
			roles.push_back(libcamera::StreamRole::StillCapture);
		if (raw)
			roles.push_back(libcamera::StreamRole::Raw);
		config_ = cam_->generateConfiguration(roles);
		if (!config_ || config_->size() != roles.size()) {
			ALOGW("generateConfiguration gave %zu of %zu streams (%s%s)",
			      config_ ? config_->size() : 0, roles.size(), two ? "two NV12" : "one NV12",
			      raw ? " + RAW" : "");
			continue;
		}
		setUp(two, raw);
		std::string asked;
		for (const libcamera::StreamConfiguration &c : *config_)
			asked += " " + c.toString();
		st = config_->validate();
		if (st != libcamera::CameraConfiguration::Invalid && config_->size() == roles.size() &&
		    !cam_->configure(config_.get())) {
			configured = true;
			twoYuv = two;
			break;
		}
		const char *what = "could not configure";
		if (st == libcamera::CameraConfiguration::Invalid)
			what = "rejected";
		else if (config_->size() != roles.size())
			what = "dropped streams from";
		ALOGW("libcamera %s:%s", what, asked.c_str());
	}
	if (!configured) {
		ALOGE("libcamera took none of the stream configurations");
		return err(Status::INTERNAL_ERROR);
	}
	/* 按配置结果识别各流：双NV12中较大者为FULL、较小者为显示路径，非NV12为RAW。 */
	const libcamera::PixelFormat procFmt = libcamera::formats::NV12;
	const libcamera::StreamConfiguration *yuvCfg[2] = {};
	const libcamera::StreamConfiguration *rawCfg = nullptr;
	size_t nYuv = 0;
	for (const libcamera::StreamConfiguration &c : *config_) {
		if (c.pixelFormat == procFmt && nYuv < 2)
			yuvCfg[nYuv++] = &c;
		else if (c.pixelFormat != procFmt)
			rawCfg = &c;
	}
	/* 缺少NV12输出（如IPA加载失败）时立即报错，避免误解析其他像素格式 */
	if (nYuv == 0) {
		ALOGE("libcamera configured %s instead of %s: see libcamera.log for the IPA",
		      config_->at(0).pixelFormat.toString().c_str(), procFmt.toString().c_str());
		return err(Status::INTERNAL_ERROR);
	}
	const libcamera::StreamConfiguration *fullCfg = nullptr;
	if (nYuv == 2) {
		const auto area = [](const libcamera::StreamConfiguration *c) {
			return static_cast<uint64_t>(c->size.width) * c->size.height;
		};
		if (area(yuvCfg[0]) > area(yuvCfg[1]))
			std::swap(yuvCfg[0], yuvCfg[1]);
		fullCfg = yuvCfg[1];
	}
	withRaw = rawCfg != nullptr;
	const libcamera::StreamConfiguration &sc = *yuvCfg[0];
	if (st == libcamera::CameraConfiguration::Adjusted)
		ALOGW("Configuration adjusted to %s%s%s", sc.toString().c_str(),
		      fullCfg ? " + " : "", fullCfg ? fullCfg->toString().c_str() : "");

	/* 管线支持硬件对焦统计时，记录视场用于下发AF窗口 */
	afFov_.reset();
	if (facts_.hasAf && cam_->controls().count(&libcamera::controls::AfWindows) &&
	    cam_->controls().count(&libcamera::controls::AfMetering)) {
		if (auto fov = cam_->properties().get(libcamera::properties::ScalerCropMaximum);
		    fov && !fov->isNull())
			afFov_ = *fov;
	}


	/* NV12色度2×2取样要求宽高均为偶数，且行宽不小于画面宽度。 */
	for (const libcamera::StreamConfiguration *c : { &sc, fullCfg }) {
		if (c &&
		    (c->stride < c->size.width || (c->size.width | c->size.height) & 1)) {
			ALOGE("NV12 stream %s with stride %u is not supported",
			      c->size.toString().c_str(), c->stride);
			return err(Status::INTERNAL_ERROR);
		}
	}

	stream_ = sc.stream();
	srcWidth_ = sc.size.width;
	srcHeight_ = sc.size.height;
	srcStride_ = static_cast<int32_t>(sc.stride);
	fullStream_ = fullCfg ? fullCfg->stream() : nullptr;
	fullWidth_ = fullCfg ? static_cast<int32_t>(fullCfg->size.width) : 0;
	fullHeight_ = fullCfg ? static_cast<int32_t>(fullCfg->size.height) : 0;
	fullStride_ = fullCfg ? static_cast<int32_t>(fullCfg->stride) : 0;
	ifeZoom_ = false;
	zoomMetaWarned_ = false;
	scalerCropMax_ = {};
	if (fullStream_ && cam_->controls().count(&libcamera::controls::ScalerCrop)) {
		if (auto m = cam_->properties().get(libcamera::properties::ScalerCropMaximum);
		    m && !m->isNull()) {
			scalerCropMax_ = *m;
			ifeZoom_ = true;
		}
	}
	rawStream_ = nullptr;
	rawForPhase_ = false;
	if (withRaw) {
		const libcamera::StreamConfiguration &rc = *rawCfg;
		rawStream_ = rc.stream();
		rawStride_ = rc.stride;
		rawWidth_ = rc.size.width;
		rawHeight_ = rc.size.height;
		/*
		 * PhaseDetect reads CSI-2 packed 10-bit Bayer at full size, with the PD
		 * positions given on a readout that libcamera flipped H+V (DT rotation
		 * 180), in the layout's Bayer order. The ov13b10 driver keeps GRBG
		 * under flips (the s5k3l6's order follows them), so the format alone
		 * does not show them: compare the configured orientation with the
		 * mounting one (libcamera falls back to no flips when it can't do the
		 * transform, and then reports the mounting orientation).
		 */
		const auto rot = cam_->properties().get(libcamera::properties::Rotation);
		const libcamera::Transform readout =
			config_->orientation / libcamera::orientationFromRotation(rot ? *rot : 0);
		const libcamera::PixelFormat pdFmt = facts_.pdLayout && facts_.pdLayout->gbrg
							   ? libcamera::formats::SGBRG10_CSI2P
							   : libcamera::formats::SGRBG10_CSI2P;
		rawForPhase_ = facts_.pdLayout && rc.pixelFormat == pdFmt &&
			       rawWidth_ == facts_.activeW && rawHeight_ == facts_.activeH &&
			       readout == libcamera::Transform::HVFlip;
		ALOGI("RAW 流 %s stride %u 读出 %s%s", rc.toString().c_str(), rc.stride,
		      libcamera::transformToString(readout),
		      rawForPhase_ ? "，用于相位对焦" : "，格式或读出方向不符，不做相位对焦");
	}
	af_.setPhaseLayout(rawForPhase_ ? facts_.pdLayout : nullptr);

	/* 重建allocator前清理残留请求池（防止上次start失败遗留指向旧缓冲的Request）。 */
	freeRequests_.clear();
	configRequests_.clear();
	reqBuffers_.clear();
	fullFree_.clear();

	/* 记录当前配置支持的曝光与模拟增益范围，供AE锁定与手动曝光使用 */
	{
		const auto &ctrls = cam_->controls();
		auto e = ctrls.find(&libcamera::controls::ExposureTime);
		auto g = ctrls.find(&libcamera::controls::AnalogueGain);
		if (e != ctrls.end()) {
			expMinUs_ = e->second.min().get<int32_t>();
			expMaxUs_ = e->second.max().get<int32_t>();
		}
		if (g != ctrls.end()) {
			gainMin_ = g->second.min().get<float>();
			gainMax_ = g->second.max().get<float>();
		}
	}
	/* AE/AWB锁定状态跨重配置保留：锁定期间每个请求均重新下发锁定值，使新配置后的IPA持续生效。 */

	allocator_ = std::make_unique<libcamera::FrameBufferAllocator>(cam_);
	std::vector<libcamera::Stream *> streams = { stream_ };
	if (fullStream_)
		streams.push_back(fullStream_);
	if (rawStream_)
		streams.push_back(rawStream_);
	size_t nbufs = SIZE_MAX;
	for (libcamera::Stream *s2 : streams) {
		if (allocator_->allocate(s2) < 0) {
			ALOGE("Allocating libcamera buffers failed");
			return err(Status::INTERNAL_ERROR);
		}
		nbufs = std::min(nbufs, allocator_->buffers(s2).size());
	}
	/*
	 * 每个Request固定绑定显示/单路流与RAW流缓冲；FULL缓冲存入fullFree_，
	 * 仅在带JPEG或previewFromFull的请求中按需挂载。
	 */
	for (size_t i = 0; i < nbufs; i++) {
		auto r = cam_->createRequest();
		if (!r) {
			ALOGE("建 libcamera 请求失败");
			return err(Status::INTERNAL_ERROR);
		}
		auto &fixed = reqBuffers_[r.get()];
		for (libcamera::Stream *s2 : streams)
			if (s2 != fullStream_)
				fixed.emplace_back(s2, allocator_->buffers(s2)[i].get());
		configRequests_.insert(r.get());
		freeRequests_.push_back(std::move(r));
	}
	if (fullStream_)
		for (const auto &b : allocator_->buffers(fullStream_))
			fullFree_.push_back(b.get());

	ALOGI("空闲请求池已建：%zu 个（bufferCount=%d，allocator 缓冲=%zu 个）",
	      freeRequests_.size(), sc.bufferCount, allocator_->buffers(stream_).size());
	if (freeRequests_.empty())
		ALOGE("★★ 池子为空：allocator 没给出任何缓冲 —— 预览必然冻结，这就是池枯竭根因");

	if (cam_->start()) {
		ALOGE("Camera::start 失败");
		return err(Status::INTERNAL_ERROR);
	}
	streaming_ = true;

	halStreams_.clear();
	for (const auto &s2 : cfg.streams) {
		const bool isBlob =
			s2.format == aidl::android::hardware::graphics::common::PixelFormat::BLOB;
		/* BLOB流的bufferSize由框架提供，单位为字节而非像素宽高。 */
		halStreams_.push_back({ s2.id, s2.width, s2.height, isBlob,
					isBlob ? s2.bufferSize : 0 });

		HalStream hs;
		hs.id = s2.id;
		/* IMPLEMENTATION_DEFINED须由HAL覆盖为具体格式，此处统一交付YCBCR_420_888。 */
		hs.overrideFormat =
			(s2.format == aidl::android::hardware::graphics::common::PixelFormat::
					      IMPLEMENTATION_DEFINED)
				? aidl::android::hardware::graphics::common::PixelFormat::YCBCR_420_888
				: s2.format;
		hs.producerUsage =
			aidl::android::hardware::graphics::common::BufferUsage::CPU_WRITE_OFTEN;
		hs.consumerUsage =
			static_cast<aidl::android::hardware::graphics::common::BufferUsage>(0);
		hs.maxBuffers = 4;
		hs.overrideDataSpace = s2.dataSpace;
		hs.physicalCameraId = "";
		hs.supportOffline = false;
		hs.enableHalBufferManager = false;
		out->push_back(hs);
	}

	if (fullStream_)
		ALOGI("Streams configured: %zu, libcamera display path %dx%d + full %dx%d %s",
		      halStreams_.size(), srcWidth_, srcHeight_, fullWidth_, fullHeight_,
		      sc.pixelFormat.toString().c_str());
	else
		ALOGI("Streams configured: %zu, libcamera frame %dx%d %s", halStreams_.size(),
		      srcWidth_, srcHeight_, sc.pixelFormat.toString().c_str());
	return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::configureStreamsV2(
	const StreamConfiguration &cfg,
	aidl::android::hardware::camera::device::ConfigureStreamsRet *out)
{
	return configureStreams(cfg, &out->halStreams);
}

ndk::ScopedAStatus Session::constructDefaultRequestSettings(RequestTemplate type,
							    CameraMetadata *out)
{
	if (!templateSupported(static_cast<int>(type), facts_))
		return err(Status::ILLEGAL_ARGUMENT);
	out->metadata = buildDefaultRequest(static_cast<int>(type), facts_);
	return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::flush()
{
	/* 不在HAL层积压请求，在途请求由libcamera自行排空。 */
	return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::isReconfigurationRequired(const CameraMetadata &,
						      const CameraMetadata &, bool *out)
{
	*out = false;
	return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::processCaptureRequest(const std::vector<CaptureRequest> &reqs,
						  const std::vector<BufferCache> &cachesToRemove,
						  int32_t *out)
{
	std::unique_lock<std::mutex> lk(mutex_);
	dropCaches(cachesToRemove);
	*out = 0;

	/*
	 * 契约约束：返回OK时*out必须等于reqs.size()。框架（AidlCamera3Device/Camera3Device）
	 * 收到部分接收的OK响应会丢失整批在途缓冲簿记，导致后续waitUntilDrained超时。
	 * 因此仅允许全部接收或直接返回错误码。
	 */
	if (closed_ || !streaming_) {
		ALOGE("processCaptureRequest：会话%s，拒绝 %zu 个请求",
		      closed_ ? "已关闭" : "还没配置流", reqs.size());
		return err(Status::ILLEGAL_ARGUMENT);
	}

	for (const auto &r : reqs) {
		/* 优先从顺序队列FMQ读取请求设置（fmqSettingsSize > 0时settings字段为空），避免错位。 */
		std::vector<uint8_t> explicitSettings;
		if (r.fmqSettingsSize > 0) {
			explicitSettings.resize(static_cast<size_t>(r.fmqSettingsSize));
			if (!requestQueue_->read(reinterpret_cast<int8_t *>(explicitSettings.data()),
						 static_cast<size_t>(r.fmqSettingsSize))) {
				ALOGE("从 FMQ 读请求设置失败（frame=%d，%lld 字节）", r.frameNumber,
				      (long long)r.fmqSettingsSize);
				return err(Status::INTERNAL_ERROR);
			}
		} else {
			explicitSettings = r.settings.metadata;
		}

		if (r.outputBuffers.empty()) {
			ALOGE("frame=%d 没有输出缓冲（请求不合法）", r.frameNumber);
			return err(Status::ILLEGAL_ARGUMENT);
		}

		/*
		 * 框架单流在途数不超过maxBuffers(4)，且完成回调在交付结果前即归还Request，正常不会耗尽；
		 * 偶发短暂为空时有界等待，超时则返回错误而非部分接收。
		 */
		if (freeRequests_.empty()) {
			const bool got = freeCv_.wait_for(lk, std::chrono::milliseconds(kPoolWaitMs), [&] {
				return !freeRequests_.empty() || !streaming_;
			});
			if (!got || !streaming_) {
				ALOGE("frame=%d：等了 %d ms 仍没有空闲请求（在途 %zu）", r.frameNumber,
				      kPoolWaitMs, pending_.size());
				return err(Status::INTERNAL_ERROR);
			}
		}
		auto lreq = std::move(freeRequests_.front());
		freeRequests_.pop_front();

		/* 清空上次挂载的缓冲（含可选FULL），重新绑定本请求固定流缓冲 */
		lreq->reuse();
		for (const auto &[st2, fb2] : reqBuffers_[lreq.get()])
			lreq->addBuffer(st2, fb2);
		libcamera::Request *key = lreq.get();
		Pending p;
		p.frameNumber = r.frameNumber;
		/*
		 * 空设置沿用上一帧设置（CaptureRequest.aidl契约），用于维持JPEG方向/质量及结果回显；
		 * 缓存前经stripTriggers()清除一次性触发，防止AF/AE触发在后续帧重复生效。
		 */
		if (!explicitSettings.empty()) {
			lastSettings_ = stripTriggers(explicitSettings);
			p.settings = std::move(explicitSettings);
		} else {
			p.settings = lastSettings_;
		}

		/* 立即导入并缓存各输出流缓冲句柄（AIDL StreamBuffer不可拷贝，见Session.h）。 */
		for (const auto &ob : r.outputBuffers) {
			const HalStreamInfo *hs = nullptr;
			for (const auto &h : halStreams_)
				if (h.id == ob.streamId)
					hs = &h;
			if (!hs) {
				ALOGE("frame=%d 用了未配置的流 id=%d", r.frameNumber, ob.streamId);
				freeRequests_.push_front(std::move(lreq));
				return err(Status::ILLEGAL_ARGUMENT);
			}
			buffer_handle_t hnd = getBuffer(ob);
			if (!hnd) {
				/* 句柄由bufferCache_管理，此处不可释放。 */
				freeRequests_.push_front(std::move(lreq));
				return err(Status::INTERNAL_ERROR);
			}
			p.buffers.push_back({ ob.streamId, ob.bufferId, hnd, hs->width, hs->height,
					      hs->isBlob, hs->blobSize });
		}

		/* 闪光灯控制（详见Session.h） */
		{
			uint8_t trigger = ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_IDLE;
			uint8_t intent = ANDROID_CONTROL_CAPTURE_INTENT_PREVIEW;
			parseFlashControls(p.settings, &trigger, &intent);
			if (!flashLed_.empty()) {
				bool hasBlob = false;
				for (const auto &b : p.buffers)
					hasBlob = hasBlob || b.isBlob;
				const bool torch = flashMode_ == ANDROID_FLASH_MODE_TORCH;
				/* 暗光判据：画面均值偏低或AGC已将模拟增益推至kDarkGain以上。 */
				const bool dark = lastLuma_ < kDarkLuma || lastGain_ >= kDarkGain;
				/* CONTROL_MODE_OFF时关闭AE，闪光按AE_MODE_OFF处理 */
				const bool ctrlOff = facts_.manualSensor &&
						     requestEntryInt(p.settings, ANDROID_CONTROL_MODE,
								     ANDROID_CONTROL_MODE_AUTO) ==
							     ANDROID_CONTROL_MODE_OFF;
				const uint8_t aeMode = ctrlOff ? ANDROID_CONTROL_AE_MODE_OFF : aeMode_;
				const bool flashAe =
					aeMode == ANDROID_CONTROL_AE_MODE_ON_ALWAYS_FLASH ||
					(aeMode == ANDROID_CONTROL_AE_MODE_ON_AUTO_FLASH && dark);
				if (trigger == ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_START) {
					flashArmed_ = flashAe;
					precaptureActive_ = true;
					precaptureLocked_ = aeLocked_;
					precaptureFrames_ = 0;
					lumaStable_ = 0;
				} else if (trigger == ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_CANCEL) {
					flashArmed_ = false;
					precaptureActive_ = false;
				}
				const bool still = hasBlob ||
						   intent == ANDROID_CONTROL_CAPTURE_INTENT_STILL_CAPTURE ||
						   flashMode_ == ANDROID_FLASH_MODE_SINGLE;
				/* FLASH_MODE_SINGLE仅在AE为ON或OFF时单独触发，带闪光AE模式下不重复触发 */
				const bool single = flashMode_ == ANDROID_FLASH_MODE_SINGLE &&
						    (aeMode == ANDROID_CONTROL_AE_MODE_ON ||
						     aeMode == ANDROID_CONTROL_AE_MODE_OFF);
				const bool fire = torch || single || (flashAe && (flashArmed_ || still));
				if (fire) {
					setLed(true);
					firedPending_++;
				} else if (firedPending_ == 0) {
					setLed(false);
				}
				p.flashFired = fire;
				p.endsFlash = flashArmed_ && still && !torch;
				/*
				 * 预闪收敛：等待在途未点灯帧排空且AGC在灯光下稳定（连续2帧亮度差<kLumaStableDelta）
				 * 后上报CONVERGED，受[kPrecaptureMin, kPrecaptureMax]帧数窗口约束。
				 */
				if (precaptureActive_) {
					precaptureFrames_++;
					if ((precaptureFrames_ >= kPrecaptureMin && lumaStable_ >= 2) ||
					    precaptureFrames_ >= kPrecaptureMax)
						precaptureActive_ = false;
				}
				if (precaptureActive_) {
					p.aeState = ANDROID_CONTROL_AE_STATE_PRECAPTURE;
				} else if (aeMode_ == ANDROID_CONTROL_AE_MODE_ON_AUTO_FLASH && dark &&
					   !fire) {
					p.aeState = ANDROID_CONTROL_AE_STATE_FLASH_REQUIRED;
				} else {
					p.aeState = ANDROID_CONTROL_AE_STATE_CONVERGED;
				}
			}
			p.aeMode = aeMode_;
			p.flashMode = flashMode_;
		}

		/* 数码变焦裁剪区域：尺寸钳位在视场1/4至全视场间并居中（SCALER_CROPPING_TYPE_CENTER_ONLY）。 */
		{
			const int32_t w = std::clamp(
				requestEntryInt(p.settings, ANDROID_SCALER_CROP_REGION, facts_.fovW, 2),
				facts_.fovW / kMaxDigitalZoom, facts_.fovW) & ~1;
			const int32_t h = std::clamp(
				requestEntryInt(p.settings, ANDROID_SCALER_CROP_REGION, facts_.fovH, 3),
				facts_.fovH / kMaxDigitalZoom, facts_.fovH) & ~1;
			p.crop[0] = ((facts_.fovW - w) / 2) & ~1;
			p.crop[1] = ((facts_.fovH - h) / 2) & ~1;
			p.crop[2] = w;
			p.crop[3] = h;
		}
		/* 双路输出且无IFE硬件变焦时，若裁剪区在显示路径上小于非JPEG流尺寸，则改由FULL降采样。 */
		if (fullStream_ && !ifeZoom_) {
			SrcFrame disp;
			disp.w = srcWidth_;
			disp.h = srcHeight_;
			for (const auto &b : p.buffers) {
				if (b.isBlob)
					continue;
				const Crop c = cropIn(disp, p.crop, b.width, b.height);
				if (c.w < b.width || c.h < b.height) {
					p.previewFromFull = true;
					break;
				}
			}
		}

		/* 对焦控制（仅后摄）：AF_MODE与AF_TRIGGER仅在请求显式携带时更新（哨兵-1，因0为合法枚举值）。 */
		if (facts_.hasAf) {
			/* CONTROL_MODE_OFF时强制关闭AF */
			const bool controlOff =
				facts_.manualSensor &&
				requestEntryInt(p.settings, ANDROID_CONTROL_MODE,
						ANDROID_CONTROL_MODE_AUTO) == ANDROID_CONTROL_MODE_OFF;
			const int32_t afMode = controlOff
						       ? ANDROID_CONTROL_AF_MODE_OFF
						       : requestEntryInt(p.settings, ANDROID_CONTROL_AF_MODE, -1);
			if (afMode >= 0)
				af_.setMode(static_cast<uint8_t>(afMode));
			/* 手动对焦 */
			if (afMode == ANDROID_CONTROL_AF_MODE_OFF) {
				const float d = requestEntryFloat(p.settings, ANDROID_LENS_FOCUS_DISTANCE, -1.0f);
				if (d >= 0.0f)
					af_.setManualFocus(d);
			}
			const int32_t afTrig = requestEntryInt(p.settings, ANDROID_CONTROL_AF_TRIGGER, -1);
			/*
			 * AF region (at most one, see Metadata.cpp): active array
			 * coordinates, with (0,0) at its top left. libcamera delivers the
			 * whole area around it, so map by fraction of that. Weight 0 means
			 * no region. Set before the trigger, which searches it.
			 */
			const int32_t rx0 = requestEntryInt(p.settings, ANDROID_CONTROL_AF_REGIONS, -1, 0);
			if (rx0 >= 0) {
				const int32_t ry0 = requestEntryInt(p.settings, ANDROID_CONTROL_AF_REGIONS, -1, 1);
				const int32_t rx1 = requestEntryInt(p.settings, ANDROID_CONTROL_AF_REGIONS, -1, 2);
				const int32_t ry1 = requestEntryInt(p.settings, ANDROID_CONTROL_AF_REGIONS, -1, 3);
				const int32_t rw = requestEntryInt(p.settings, ANDROID_CONTROL_AF_REGIONS, 0, 4);
				afAppRegion_ = rw > 0 && rx1 > rx0 && ry1 > ry0;
				afAppRect_[0] = rx0;
				afAppRect_[1] = ry0;
				afAppRect_[2] = rx1;
				afAppRect_[3] = ry1;
			}
			/*
			 * 按Android规范忽略落在SCALER_CROP_REGION之外的AF区域：取应用区域与本帧
			 * 裁剪区域的交集（相位、FocusFoM与对比度共用），交集为空时回退至默认区域。
			 */
			const int32_t ax0 = std::max(afAppRect_[0], p.crop[0]);
			const int32_t ay0 = std::max(afAppRect_[1], p.crop[1]);
			const int32_t ax1 = std::min(afAppRect_[2], p.crop[0] + p.crop[2]);
			const int32_t ay1 = std::min(afAppRect_[3], p.crop[1] + p.crop[3]);
			const bool appRegion = afAppRegion_ && ax1 > ax0 && ay1 > ay0;
			if (appRegion)
				af_.setRegion(static_cast<float>(facts_.fovX + ax0) / facts_.activeW,
					      static_cast<float>(facts_.fovY + ay0) / facts_.activeH,
					      static_cast<float>(facts_.fovX + ax1) / facts_.activeW,
					      static_cast<float>(facts_.fovY + ay1) / facts_.activeH);
			/* 应用未指定区域或区域在可见范围外时，使用当前可见区域 */
			if (!appRegion)
				af_.clearRegion(
					static_cast<float>(facts_.fovX + p.crop[0]) / facts_.activeW,
					static_cast<float>(facts_.fovY + p.crop[1]) / facts_.activeH,
					static_cast<float>(facts_.fovX + p.crop[0] + p.crop[2]) / facts_.activeW,
					static_cast<float>(facts_.fovY + p.crop[1] + p.crop[3]) / facts_.activeH);
			if (afTrig > 0)   /* 1为START、2为CANCEL；0(IDLE)无需下发 */
				af_.trigger(static_cast<uint8_t>(afTrig));
		}

		/*
		 * Frame rate: pass the requested AE target FPS range to libcamera
		 * as FrameDurationLimits. The qcom-ife IPA sets the sensor's
		 * VBLANK from it, and its AGC may expose up to the maximum frame
		 * duration, so a {15, 30} range slows down to 15 fps in the dark. reuse()
		 * clears the controls; p.settings holds the full settings of this
		 * request or the last one, which include the range from the
		 * request template.
		 */
		const int32_t fpsMin =
			requestEntryInt(p.settings, ANDROID_CONTROL_AE_TARGET_FPS_RANGE, 0, 0);
		const int32_t fpsMax =
			requestEntryInt(p.settings, ANDROID_CONTROL_AE_TARGET_FPS_RANGE, 0, 1);
		if (fpsMin > 0 && fpsMax >= fpsMin)
			lreq->controls().set(libcamera::controls::FrameDurationLimits,
					     { static_cast<int64_t>(1000000 / fpsMax),
					       static_cast<int64_t>(1000000 / fpsMin) });

		/* 将AF区域（全视场比例）换算为像素阵列坐标下发硬件对焦统计 */
		if (afFov_) {
			float rg[4];
			af_.region(rg);
			const libcamera::Rectangle win(
				afFov_->x + static_cast<int>(rg[0] * afFov_->width),
				afFov_->y + static_cast<int>(rg[1] * afFov_->height),
				static_cast<unsigned int>((rg[2] - rg[0]) * afFov_->width),
				static_cast<unsigned int>((rg[3] - rg[1]) * afFov_->height));
			lreq->controls().set(libcamera::controls::AfMetering,
					     libcamera::controls::AfMeteringWindows);
			lreq->controls().set(libcamera::controls::AfWindows,
					     std::span<const libcamera::Rectangle>(&win, 1));
		}

		/* IFE硬件变焦：每帧将视场裁剪区域换算为像素阵列坐标经ScalerCrop下发（缺省时管线沿用上次值）。 */
		if (ifeZoom_)
			lreq->controls().set(libcamera::controls::ScalerCrop, scalerCropFor(p.crop));

		apply3aControls(p, lreq->controls());

		/*
		 * 为带JPEG或previewFromFull的请求挂载FULL缓冲：JPEG请求有界等待空闲缓冲，
		 * 仅用于预览变焦的请求不阻塞（取不到时回退至显示路径）。
		 */
		libcamera::FrameBuffer *fullBuf = nullptr;
		const bool wantsBlob = std::any_of(p.buffers.begin(), p.buffers.end(),
						   [](const PendingBuffer &b) { return b.isBlob; });
		if (fullStream_ && (p.previewFromFull || wantsBlob)) {
			if (fullFree_.empty() && wantsBlob &&
			    !freeCv_.wait_for(lk, std::chrono::milliseconds(kPoolWaitMs),
					      [&] { return !fullFree_.empty() || !streaming_; })) {
				ALOGE("frame=%d: no free full-size buffer within %d ms", r.frameNumber,
				      kPoolWaitMs);
			}
			if (!fullFree_.empty() && streaming_) {
				fullBuf = fullFree_.back();
				fullFree_.pop_back();
				lreq->addBuffer(fullStream_, fullBuf);
			}
		}

		const bool fired = p.flashFired;
		pending_[key] = std::move(p);

		if (cam_->queueRequest(key)) {
			ALOGE("queueRequest 失败 frame=%d", r.frameNumber);
			pending_.erase(key);   /* 句柄归bufferCache_所有，此处不释放 */
			if (fired && --firedPending_ == 0 && !flashArmed_ &&
			    flashMode_ != ANDROID_FLASH_MODE_TORCH)
				setLed(false);
			if (fullBuf)
				fullFree_.push_back(fullBuf);
			freeRequests_.push_front(std::move(lreq));
			return err(Status::INTERNAL_ERROR);
		}
		/*
		 * Request所有权约束：queueRequest后交由libcamera持有裸指针，完成回调时再封装回
		 * unique_ptr归还池；pending_仅保存簿记而不拥有Request，防止清理时析构在途对象。
		 */
		lreq.release();
		(*out)++;
	}
	return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::switchToOffline(
	const std::vector<int32_t> &,
	aidl::android::hardware::camera::device::CameraOfflineSessionInfo *,
	std::shared_ptr<aidl::android::hardware::camera::device::ICameraOfflineSession> *out)
{
	*out = nullptr;
	return err(Status::OPERATION_NOT_SUPPORTED);
}

ndk::ScopedAStatus Session::repeatingRequestEnd(int32_t, const std::vector<int32_t> &)
{
	return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::getCaptureRequestMetadataQueue(
	::aidl::android::hardware::common::fmq::MQDescriptor<
		int8_t, ::aidl::android::hardware::common::fmq::SynchronizedReadWrite> *out)
{
	*out = requestQueue_->dupeDesc();
	return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::getCaptureResultMetadataQueue(
	::aidl::android::hardware::common::fmq::MQDescriptor<
		int8_t, ::aidl::android::hardware::common::fmq::SynchronizedReadWrite> *out)
{
	*out = resultQueue_->dupeDesc();
	return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::signalStreamFlush(const std::vector<int32_t> &, int32_t)
{
	/* 未启用HAL buffer manager（enableHalBufferManager=false），无需处理。 */
	return ndk::ScopedAStatus::ok();
}

} /* namespace gaokun3 */

/* 帧交付 */

namespace gaokun3 {

buffer_handle_t Session::getBuffer(const StreamBuffer &sb)
{
	const auto key = std::make_pair(sb.streamId, sb.bufferId);
	auto it = bufferCache_.find(key);
	if (it != bufferCache_.end())
		return it->second;

	/* 首次出现该bufferId时框架提供有效句柄，导入后缓存供后续空句柄请求复用（StreamBuffer.aidl）。 */
	const native_handle_t *raw = ::android::makeFromAidl(sb.buffer);
	if (!raw) {
		ALOGE("makeFromAidl 失败 stream=%d buffer=%lld", sb.streamId,
		      (long long)sb.bufferId);
		return nullptr;
	}

	/*
	 * 使用importBufferNoValidate()：gralloc4带参重载会校验实际分配时的完整usage标志
	 * （含框架附加位），不匹配将返回BAD_BUFFER(2)。
	 */
	auto &mapper = android::GraphicBufferMapper::get();
	buffer_handle_t imported = nullptr;
	android::status_t st = mapper.importBufferNoValidate(raw, &imported);
	/*
	 * 成功导入后gralloc已接管fd，仅需delete结构体外壳（再调native_handle_close会导致EBADF）；
	 * 失败时则须显式关闭fd以防泄漏。
	 */
	if (st != android::OK || !imported)
		native_handle_close(const_cast<native_handle_t *>(raw));
	native_handle_delete(const_cast<native_handle_t *>(raw));
	if (st != android::OK || !imported) {
		ALOGE("importBuffer 失败: %d (stream=%d buffer=%lld)", st,
		      sb.streamId, (long long)sb.bufferId);
		return nullptr;
	}

	bufferCache_[key] = imported;
	return imported;
}

void Session::dropCaches(const std::vector<BufferCache> &caches)
{
	for (const auto &c : caches) {
		auto it = bufferCache_.find(std::make_pair(c.streamId, c.bufferId));
		if (it == bufferCache_.end())
			continue;
		android::GraphicBufferMapper::get().freeBuffer(it->second);
		bufferCache_.erase(it);
	}
}

void Session::dropAllCaches()
{
	for (auto &kv : bufferCache_)
		android::GraphicBufferMapper::get().freeBuffer(kv.second);
	bufferCache_.clear();
}

libcamera::Size Session::hwIspFrameSize(const SensorFacts &f, int64_t maxW, int64_t maxH)
{
	/*
	 * 硬件ISP NV12请求尺寸：
	 * - 具备VCM时至少请求1280x960，保证低增益梯度能量对焦精度（Device帧率探测共用此计算）。
	 * - 按传感器宽高比缩放使有效视场（fovW×fovH）以1:1覆盖最大输出流，避免deliver()重复缩放；
	 *   宽度按16对齐（IFE写出对齐要求），高度按2对齐。
	 */
	if (f.hasAf) {
		maxW = std::max<int64_t>(maxW, 1280);
		maxH = std::max<int64_t>(maxH, 960);
	}
	const int64_t fw = f.fovW > 0 ? f.fovW : f.activeW, fh = f.fovH > 0 ? f.fovH : f.activeH;
	int64_t w = maxW * fh >= maxH * fw ? (maxW * f.activeW + fw - 1) / fw
					   : (maxH * f.activeW + fh - 1) / fh;
	w = (std::max<int64_t>(w, maxW) + 15) & ~15;
	int64_t h = std::max<int64_t>(maxH, (w * f.activeH + f.activeW - 1) / f.activeW);
	h = (h + 1) & ~1;
	return libcamera::Size(static_cast<unsigned int>(w), static_cast<unsigned int>(h));
}

Session::Crop Session::cropFor(const SrcFrame &src, int32_t dstW, int32_t dstH) const
{
	return cropIn(src, cropRegion_, dstW, dstH);
}

libcamera::Rectangle Session::scalerCropFor(const int32_t crop[4]) const
{
	/* 视场坐标→有效区比例→ScalerCropMaximum（像素阵列坐标），与AF区域换算一致 */
	const int32_t cw = crop[2] > 0 ? crop[2] : facts_.fovW;
	const int32_t ch = crop[3] > 0 ? crop[3] : facts_.fovH;
	const double fx0 = static_cast<double>(facts_.fovX + crop[0]) / facts_.activeW;
	const double fy0 = static_cast<double>(facts_.fovY + crop[1]) / facts_.activeH;
	const double fw = static_cast<double>(cw) / facts_.activeW;
	const double fh = static_cast<double>(ch) / facts_.activeH;
	const auto &m = scalerCropMax_;
	return libcamera::Rectangle(m.x + static_cast<int>(std::lround(fx0 * m.width)),
				    m.y + static_cast<int>(std::lround(fy0 * m.height)),
				    static_cast<unsigned int>(std::lround(fw * m.width)),
				    static_cast<unsigned int>(std::lround(fh * m.height)));
}

Session::Crop Session::cropIn(const SrcFrame &src, const int32_t region[4], int32_t dstW,
			      int32_t dstH) const
{
	/*
	 * The largest centred crop with the output's aspect ratio of the active
	 * array declared to Android (SensorFacts::fovW/fovH), which can be
	 * narrower than the frame. The frame is the active area scaled by the IFE
	 * to the size asked for (hwIspFrameSize(): the array's aspect ratio, the
	 * width rounded up to 16), so its height gives the scale.
	 */
	/* IFE变焦时以实际显示矩形换算出的SrcFrame::win为裁剪窗口；否则按请求裁剪区域居中计算。 */
	double cx = src.w / 2.0, cy = src.h / 2.0;
	int w, h;
	if (src.hasWin) {
		cx = src.win[0] + src.win[2] / 2.0;
		cy = src.win[1] + src.win[3] / 2.0;
		w = static_cast<int>(std::min<double>(src.w, src.win[2])) & ~1;
		h = static_cast<int>(std::min<double>(src.h, src.win[3])) & ~1;
	} else {
		const int64_t cw = region[2] > 0 ? region[2] : facts_.fovW;
		const int64_t ch = region[3] > 0 ? region[3] : facts_.fovH;
		w = static_cast<int>(std::min<int64_t>(src.w, cw * src.h / facts_.activeH)) & ~1;
		h = static_cast<int>(std::min<int64_t>(src.h, ch * src.h / facts_.activeH)) & ~1;
	}
	w = std::max(w, 2);
	h = std::max(h, 2);
	if (static_cast<int64_t>(w) * dstH > static_cast<int64_t>(h) * dstW)
		w = static_cast<int>(static_cast<int64_t>(h) * dstW / dstH) & ~1;
	else
		h = static_cast<int>(static_cast<int64_t>(w) * dstH / dstW) & ~1;
	/* 裁剪尺寸超出目标流不超过1%时直接按目标尺寸裁剪，以纯复制避免微幅整帧重采样。 */
	if (w >= dstW && h >= dstH && w * 100 <= dstW * 101 && h * 100 <= dstH * 101) {
		w = dstW;
		h = dstH;
	}
	/* IFE变焦时因缩放取整可能导致窗口略小于目标流，偏差≤1%且源帧可容纳时同样直接按目标尺寸裁剪。 */
	if (src.hasWin && dstW <= src.w && dstH <= src.h && w * 100 >= dstW * 99 &&
	    h * 100 >= dstH * 99 && w * 100 <= dstW * 101 && h * 100 <= dstH * 101) {
		w = dstW;
		h = dstH;
	}
	/* 以目标窗口中心对齐，并钳位在源帧范围内（偶数对齐） */
	const int x = std::clamp(static_cast<int>(std::lround(cx - w / 2.0)) & ~1, 0, (src.w - w) & ~1);
	const int y = std::clamp(static_cast<int>(std::lround(cy - h / 2.0)) & ~1, 0, (src.h - h) & ~1);
	return { x, y, w, h };
}

int Session::toJ420(const SrcFrame &src, const int32_t crop[4], int32_t dstW, int32_t dstH,
		    uint8_t *dy, int ys, uint8_t *du, uint8_t *dv, int cs, Scratch &s) const
{
	const Crop c = cropIn(src, crop, dstW, dstH);
	const int cw = (dstW + 1) / 2, chh = (dstH + 1) / 2;

	/*
	 * IFE输出全范围BT.601 NV12，与J420色彩空间一致：仅执行偶数对齐裁剪、必要缩放
	 * 及交错CbCr拆平面，不做色彩空间转换。
	 */
	const uint8_t *sy = src.data + static_cast<size_t>(c.y) * src.stride + c.x;
	const uint8_t *suv = src.uv + static_cast<size_t>(c.y / 2) * src.stride + c.x;
	if (dstW == c.w && dstH == c.h)
		return libyuv::NV12ToI420(sy, src.stride, suv, src.stride, dy, ys, du, cs, dv, cs,
					  dstW, dstH);
	/* 先缩放NV12（单色度平面），再拆分为J420三平面。 */
	s.scale.resize(static_cast<size_t>(dstW) * dstH + static_cast<size_t>(cw) * 2 * chh);
	uint8_t *ty = s.scale.data();
	uint8_t *tuv = ty + static_cast<size_t>(dstW) * dstH;
	int rc = scaleNv12(sy, src.stride, suv, src.stride, c.w, c.h, ty, dstW, tuv, cw * 2, dstW,
			   dstH, s);
	if (rc == 0)
		rc = libyuv::NV12ToI420(ty, dstW, tuv, cw * 2, dy, ys, du, cs, dv, cs, dstW, dstH);
	return rc;
}

int Session::toNv12(const SrcFrame &src, int32_t dstW, int32_t dstH,
		    uint8_t *dy, int ys, uint8_t *duv, int cs) const
{
	const Crop c = cropFor(src, dstW, dstH);
	const uint8_t *sy = src.data + static_cast<size_t>(c.y) * src.stride + c.x;
	const uint8_t *suv = src.uv + static_cast<size_t>(c.y / 2) * src.stride + c.x;

	if (dstW == c.w && dstH == c.h) {
		libyuv::CopyPlane(sy, src.stride, dy, ys, dstW, dstH);
		libyuv::CopyPlane(suv, src.stride, duv, cs, (dstW + 1) / 2 * 2, (dstH + 1) / 2);
		return 0;
	}
	return scaleNv12(sy, src.stride, suv, src.stride, c.w, c.h, dy, ys, duv, cs, dstW, dstH,
			 scratch_);
}

int Session::scaleNv12(const uint8_t *sy, int ss, const uint8_t *suv, int suvs, int sw, int sh,
		       uint8_t *dy, int ds, uint8_t *duv, int duvs, int dw, int dh, Scratch &s) const
{
	/*
	 * libyuv缩小倍率超过2倍时盒式滤波回退至C实现；宽高均剩余≥2倍且为4的倍数时，
	 * 先用NEON 2x2盒式逐级精确减半，末级再缩至目标尺寸。
	 */
	for (int pass = 0; sw >= 2 * dw && sh >= 2 * dh && sw % 4 == 0 && sh % 4 == 0; pass++) {
		const int hw = sw / 2, hh = sh / 2;
		std::vector<uint8_t> &t = s.half[pass & 1];
		t.resize(static_cast<size_t>(hw) * hh * 3 / 2);
		uint8_t *ty = t.data();
		uint8_t *tuv = ty + static_cast<size_t>(hw) * hh;
		const int rc = libyuv::NV12Scale(sy, ss, suv, suvs, sw, sh, ty, hw, tuv, hw, hw, hh,
						 libyuv::kFilterBox);
		if (rc != 0)
			return rc;
		sy = ty;
		suv = tuv;
		ss = suvs = hw;
		sw = hw;
		sh = hh;
	}
	return libyuv::NV12Scale(sy, ss, suv, suvs, sw, sh, dy, ds, duv, duvs, dw, dh,
				 libyuv::kFilterBox);
}

const uint8_t *Session::renderNv12(const SrcFrame &src, int32_t dstW, int32_t dstH,
				   int chromaBlur)
{
	const bool sharpen = sharpen_.radius > 0;
	for (const RenderedNv12 &r : rendered_)
		if (r.frame == renderFrame_ && r.w == dstW && r.h == dstH && r.blur == chromaBlur &&
		    r.sharpened == sharpen)
			return r.data.data();

	/* 选择非本帧占用的缓存槽位 */
	RenderedNv12 &r = rendered_[0].frame == renderFrame_ ? rendered_[1] : rendered_[0];
	const int cw = (dstW + 1) / 2, chh = (dstH + 1) / 2;
	r.data.resize(static_cast<size_t>(dstW) * dstH + static_cast<size_t>(cw) * 2 * chh);
	uint8_t *uv = r.data.data() + static_cast<size_t>(dstW) * dstH;
	/* 启用锐化时亮度先输出至暂存区，再锐化写入缓存 */
	if (sharpen)
		lumaScratch_.resize(static_cast<size_t>(dstW) * dstH);
	uint8_t *y = sharpen ? lumaScratch_.data() : r.data.data();
	if (toNv12(src, dstW, dstH, y, dstW, uv, cw * 2) != 0) {
		r.frame = 0;
		return nullptr;
	}
	if (chromaBlur > 0)
		boxBlur(uv, cw * 2, chh, cw * 2, 2, chromaBlur, scratch_);
	if (sharpen)
		sharpenLuma(y, dstW, r.data.data(), dstW, dstW, dstH, sharpen_, scratch_.sharpen);
	r.frame = renderFrame_;
	r.w = dstW;
	r.h = dstH;
	r.blur = chromaBlur;
	r.sharpened = sharpen;
	return r.data.data();
}

bool Session::deliver(const SrcFrame &src, buffer_handle_t dst,
		      int32_t dstW, int32_t dstH, int chromaBlur, bool shared)
{
	auto &mapper = android::GraphicBufferMapper::get();
	android_ycbcr ycbcr = {};
	android::status_t st = mapper.lockYCbCr(dst, GRALLOC_USAGE_SW_WRITE_OFTEN,
						android::Rect(dstW, dstH), &ycbcr);
	if (st != android::OK || !ycbcr.y) {
		ALOGE("deliver: lockYCbCr 失败: %d", st);
		return false;
	}

	uint8_t *oy = static_cast<uint8_t *>(ycbcr.y);
	uint8_t *ocb = static_cast<uint8_t *>(ycbcr.cb);
	uint8_t *ocr = static_cast<uint8_t *>(ycbcr.cr);
	const int ys = static_cast<int>(ycbcr.ystride), cs = static_cast<int>(ycbcr.cstride);
	const int cw = (dstW + 1) / 2, chh = (dstH + 1) / 2;
	/* 半平面布局：CbCr（NV12）或CrCb（NV21）交错存放于同一色度平面 */
	const bool nv12 = ycbcr.chroma_step == 2 && ocr == ocb + 1;
	const bool nv21 = ycbcr.chroma_step == 2 && ocb == ocr + 1;
	const bool planar = ycbcr.chroma_step == 1;
	int rc;

	/*
	 * gralloc映射对CPU可能无缓存，仅顺序写入不回读；滤波、锐化与UV换序均在暂存区完成。
	 * 无降噪、无锐化、非共享且目标为NV12时直接写入，否则经renderNv12()渲染一次后复制。
	 */
	if (nv12 || nv21) {
		uint8_t *ouv = nv12 ? ocb : ocr;
		if (nv12 && chromaBlur <= 0 && !shared && sharpen_.radius == 0) {
			rc = toNv12(src, dstW, dstH, oy, ys, ouv, cs);
		} else if (const uint8_t *r = renderNv12(src, dstW, dstH, chromaBlur)) {
			const uint8_t *uv = r + static_cast<size_t>(dstW) * dstH;
			libyuv::CopyPlane(r, dstW, oy, ys, dstW, dstH);
			if (nv12)
				libyuv::CopyPlane(uv, cw * 2, ouv, cs, cw * 2, chh);
			else
				libyuv::SwapUVPlane(uv, cw * 2, ouv, cs, cw, chh);
			rc = 0;
		} else {
			rc = -1;
		}
	} else if (planar && chromaBlur <= 0 && sharpen_.radius == 0) {
		rc = toJ420(src, cropRegion_, dstW, dstH, oy, ys, ocb, ocr, cs, scratch_);
	} else {
		/* 平面布局或其他色度步长且需降噪/锐化时，经平面暂存区处理 */
		planeScratch_.resize(static_cast<size_t>(cw) * chh * 2);
		uint8_t *du = planeScratch_.data();
		uint8_t *dv = du + static_cast<size_t>(cw) * chh;
		const bool sharpen = sharpen_.radius > 0;
		if (sharpen)
			lumaScratch_.resize(static_cast<size_t>(dstW) * dstH);
		rc = toJ420(src, cropRegion_, dstW, dstH, sharpen ? lumaScratch_.data() : oy,
			    sharpen ? dstW : ys, du, dv, cw, scratch_);
		if (rc == 0 && sharpen)
			sharpenLuma(lumaScratch_.data(), dstW, oy, ys, dstW, dstH, sharpen_,
				    scratch_.sharpen);
		if (rc == 0 && chromaBlur > 0) {
			/* 1/4分辨率色度平面盒式模糊，抑制高增益彩色噪点 */
			boxBlur(du, cw, chh, cw, 1, chromaBlur, scratch_);
			boxBlur(dv, cw, chh, cw, 1, chromaBlur, scratch_);
		}
		if (rc == 0 && planar) {
			libyuv::CopyPlane(du, cw, ocb, cs, cw, chh);
			libyuv::CopyPlane(dv, cw, ocr, cs, cw, chh);
		} else if (rc == 0 && nv12) {
			libyuv::MergeUVPlane(du, cw, dv, cw, ocb, cs, cw, chh);
		} else if (rc == 0 && nv21) {
			libyuv::MergeUVPlane(dv, cw, du, cw, ocr, cs, cw, chh);
		} else if (rc == 0) {
			/* 通用色度步长回退路径 */
			for (int y = 0; y < chh; y++) {
				uint8_t *cb = ocb + static_cast<size_t>(y) * cs;
				uint8_t *cr = ocr + static_cast<size_t>(y) * cs;
				const uint8_t *su = du + static_cast<size_t>(y) * cw;
				const uint8_t *sv = dv + static_cast<size_t>(y) * cw;
				for (int x = 0; x < cw; x++) {
					cb[x * ycbcr.chroma_step] = su[x];
					cr[x * ycbcr.chroma_step] = sv[x];
				}
			}
		}
	}

	if (rc != 0)
		ALOGE("deliver: colour conversion/scaling failed, rc=%d", rc);

	mapper.unlock(dst);
	return rc == 0;
}

/*
 * JPEG BLOB写入约定（CameraBlob.aidl/CameraBlobId.aidl）：
 * JPEG字节流自缓冲区首部写入，缓冲区末尾8字节存放CameraBlob{JPEG, blobSizeBytes}
 * 供框架读取真实文件长度。
 */
namespace {

/* 从w×h画面居中裁出tw×th宽高比矩形 */
void thumbCrop(int w, int h, int tw, int th, int *cx, int *cy, int *cw, int *ch)
{
	*cw = w;
	*ch = h;
	if (static_cast<int64_t>(w) * th > static_cast<int64_t>(h) * tw)
		*cw = static_cast<int>(static_cast<int64_t>(h) * tw / th) & ~1;
	else
		*ch = static_cast<int>(static_cast<int64_t>(w) * th / tw) & ~1;
	*cx = ((w - *cw) / 2) & ~1;
	*cy = ((h - *ch) / 2) & ~1;
}

/* 从全范围4:2:0平面生成tw×th BGRA缩略图 */
std::vector<uint8_t> thumbFromJ420(const uint8_t *y, int ys, const uint8_t *u, const uint8_t *v,
				   int cs, int w, int h, int tw, int th)
{
	int cx, cy, cw, ch;
	thumbCrop(w, h, tw, th, &cx, &cy, &cw, &ch);
	const int tcw = (tw + 1) / 2, tch = (th + 1) / 2;
	std::vector<uint8_t> j(static_cast<size_t>(tw) * th + static_cast<size_t>(tcw) * tch * 2);
	uint8_t *ty = j.data(), *tu = ty + static_cast<size_t>(tw) * th, *tv = tu + tcw * tch;
	std::vector<uint8_t> out(static_cast<size_t>(tw) * th * 4);
	if (libyuv::I420Scale(y + static_cast<size_t>(cy) * ys + cx, ys,
			      u + static_cast<size_t>(cy / 2) * cs + cx / 2, cs,
			      v + static_cast<size_t>(cy / 2) * cs + cx / 2, cs, cw, ch,
			      ty, tw, tu, tcw, tv, tcw, tw, th, libyuv::kFilterBox) != 0 ||
	    libyuv::J420ToARGB(ty, tw, tu, tcw, tv, tcw, out.data(), tw * 4, tw, th) != 0)
		return {};
	return out;
}

/* 将BGRA缩略图编码为JPEG */
std::vector<uint8_t> encodeThumbnail(const std::vector<uint8_t> &bgra, int w, int h, int quality)
{
	if (bgra.empty())
		return {};
	struct jpeg_compress_struct cinfo;
	struct jpeg_error_mgr jerr;
	cinfo.err = jpeg_std_error(&jerr);
	jpeg_create_compress(&cinfo);
	unsigned char *out = nullptr;
	unsigned long outSize = 0;
	jpeg_mem_dest(&cinfo, &out, &outSize);
	cinfo.image_width = w;
	cinfo.image_height = h;
	cinfo.input_components = 4;
	cinfo.in_color_space = JCS_EXT_BGRA;
	jpeg_set_defaults(&cinfo);
	jpeg_set_quality(&cinfo, std::clamp(quality, 1, 100), TRUE);
	/* 缩略图不写JFIF头（EXIF 2.32规范4.5.8） */
	cinfo.write_JFIF_header = FALSE;
	jpeg_start_compress(&cinfo, TRUE);
	while (cinfo.next_scanline < cinfo.image_height) {
		JSAMPROW row = const_cast<JSAMPROW>(
			bgra.data() + static_cast<size_t>(cinfo.next_scanline) * w * 4);
		jpeg_write_scanlines(&cinfo, &row, 1);
	}
	jpeg_finish_compress(&cinfo);
	jpeg_destroy_compress(&cinfo);
	std::vector<uint8_t> jpeg(out, out + outSize);
	free(out);
	return jpeg;
}

} /* namespace */

void Session::thumbnailSize(const StillParams &sp, int32_t rotation, int32_t *tw, int32_t *th)
{
	const bool swap = rotation == 90 || rotation == 270;
	*tw = swap ? sp.thumbH : sp.thumbW;
	*th = swap ? sp.thumbW : sp.thumbH;
}

std::vector<uint8_t> Session::exifApp1(StillParams &sp, int32_t outW, int32_t outH, bool rotated,
				       const std::vector<uint8_t> &thumb, int32_t tw, int32_t th)
{
	ExifInfo info = sp.exif;
	info.width = outW;
	info.height = outH;
	info.rotated = rotated;
	info.thumbnail = encodeThumbnail(thumb, tw, th, sp.thumbQuality);
	bool withThumb = false;
	std::vector<uint8_t> app1 = buildExifApp1(info, &withThumb);
	/* 结果上报实际嵌入的缩略图尺寸；超出64KB被省略时报0x0 */
	sp.thumbMade[0] = withThumb ? tw : 0;
	sp.thumbMade[1] = withThumb ? th : 0;
	return app1;
}

bool Session::deliverJpeg(const SrcFrame &src, buffer_handle_t dst,
			  int32_t dstW, int32_t dstH, int32_t blobSize,
			  int quality, int32_t jpegOrientation, StillParams &sp, Scratch &s)
{
	/*
	 * 按ANDROID_JPEG_ORIENTATION（顺时针）直接旋转像素而非仅写EXIF标志：已旋转时EXIF方向
	 * 写0（未定义），0度时写1（见Exif.cpp）。90/270度时实际JPEG宽高互换。
	 */
	const libyuv::RotationMode rotMode = toLibyuvRotation(jpegOrientation);
	const bool swapDims = rotMode == libyuv::kRotate90 || rotMode == libyuv::kRotate270;
	const int32_t outW = swapDims ? dstH : dstW;
	const int32_t outH = swapDims ? dstW : dstH;

	/*
	 * JPEG YCbCr与J420同为全范围BT.601，直接以raw_data_in输入libjpeg，避免经RGB往返。
	 * 原始数据输入要求行宽按MCU边界补齐至16（亮度）与8（色度）。
	 */
	const int cw = (dstW + 1) / 2, chh = (dstH + 1) / 2;
	const int ocw = (outW + 1) / 2, och = (outH + 1) / 2;
	const int ys = (outW + 15) & ~15, cs = (ocw + 7) & ~7;
	std::vector<uint8_t> img(static_cast<size_t>(ys) * outH + static_cast<size_t>(cs) * och * 2);
	uint8_t *oy = img.data();
	uint8_t *ou = oy + static_cast<size_t>(ys) * outH;
	uint8_t *ov = ou + static_cast<size_t>(cs) * och;

	int rc;
	if (rotMode == libyuv::kRotate0) {
		rc = toJ420(src, sp.crop, dstW, dstH, oy, ys, ou, ov, cs, s);
	} else {
		std::vector<uint8_t> t(static_cast<size_t>(dstW) * dstH +
				       static_cast<size_t>(cw) * chh * 2);
		uint8_t *ty = t.data();
		uint8_t *tu = ty + static_cast<size_t>(dstW) * dstH;
		uint8_t *tv = tu + static_cast<size_t>(cw) * chh;
		rc = toJ420(src, sp.crop, dstW, dstH, ty, dstW, tu, tv, cw, s);
		if (rc == 0)
			rc = libyuv::I420Rotate(ty, dstW, tu, cw, tv, cw, oy, ys, ou, cs, ov, cs,
						dstW, dstH, rotMode);
	}
	if (rc != 0) {
		ALOGE("deliverJpeg: crop, scale or rotation failed: %d", rc);
		return false;
	}
	/*
	 * 静态拍照降噪（硬件ISP无降噪）：亮度采用3×3 ε滤波（门限取噪声估计的3.2倍以平衡
	 * 平坦区颗粒抑制与小字细节保留），色度采用5×5盒式模糊抑制色斑；13MP约增耗0.1–0.2s。
	 * 可通过debug.gaokun3.camera.denoise调整门限倍率（0表示关闭）。
	 */
	std::vector<uint8_t> denY;
	{
		char v[PROP_VALUE_MAX] = {};
		const double dn = __system_property_get("debug.gaokun3.camera.denoise", v) > 0
					  ? atof(v)
					  : 1.0;
		if (dn > 0.0) {
			const double sigma = estimateNoise(oy, ys, outW, outH);
			const int t = std::max(1, static_cast<int>(std::lround(3.2 * dn * sigma)));
			denY.resize(static_cast<size_t>(ys) * outH);
			denoiseLuma(oy, ys, denY.data(), ys, outW, outH, t);
			oy = denY.data();
			boxBlur(ou, ocw, och, cs, 1, 2, s);
			boxBlur(ov, ocw, och, cs, 1, 2, s);
			ALOGI("JPEG denoise: luma noise %.2f, epsilon threshold %d, chroma box 5x5", sigma, t);
		}
	}
	/* 锐化位于缩放、旋转与降噪之后（对称卷积核与旋转顺序无关） */
	std::vector<uint8_t> sharpY;
	if (sp.sharpen.radius > 0) {
		sharpY.resize(static_cast<size_t>(ys) * outH);
		sharpenLuma(oy, ys, sharpY.data(), ys, outW, outH, sp.sharpen, s.sharpen);
		oy = sharpY.data();
	}

	/* 填充列复制行末像素，避免补0导致右边缘8×8 DCT块变暗 */
	auto padRows = [](uint8_t *p, int stride, int w, int h) {
		for (int y = 0; y < h && stride > w; y++) {
			uint8_t *row = p + static_cast<size_t>(y) * stride;
			memset(row + w, row[w - 1], stride - w);
		}
	};
	padRows(oy, ys, outW, outH);
	padRows(ou, cs, ocw, och);
	padRows(ov, cs, ocw, och);

	auto &mapper = android::GraphicBufferMapper::get();
	void *raw = nullptr;
	android::status_t st = mapper.lock(dst, GRALLOC_USAGE_SW_WRITE_OFTEN,
					   android::Rect(blobSize, 1), &raw);
	if (st != android::OK || !raw) {
		ALOGE("deliverJpeg: lock failed: %d", st);
		return false;
	}

	struct jpeg_compress_struct cinfo;
	struct jpeg_error_mgr jerr;
	cinfo.err = jpeg_std_error(&jerr);
	jpeg_create_compress(&cinfo);

	/* 直接写入gralloc缓冲，末尾预留8字节CameraBlob */
	unsigned char *out = static_cast<unsigned char *>(raw);
	unsigned long outSize = static_cast<size_t>(blobSize) - sizeof(CameraBlob);
	jpeg_mem_dest(&cinfo, &out, &outSize);

	cinfo.image_width = outW;
	cinfo.image_height = outH;
	cinfo.input_components = 3;
	cinfo.in_color_space = JCS_YCbCr;
	jpeg_set_defaults(&cinfo);
	jpeg_set_colorspace(&cinfo, JCS_YCbCr);
	cinfo.raw_data_in = TRUE;
	cinfo.comp_info[0].h_samp_factor = 2;
	cinfo.comp_info[0].v_samp_factor = 2;
	for (int i = 1; i < 3; i++) {
		cinfo.comp_info[i].h_samp_factor = 1;
		cinfo.comp_info[i].v_samp_factor = 1;
	}
	jpeg_set_quality(&cinfo, quality, TRUE);
	/* 使用EXIF替代JFIF头（jpeg_set_colorspace()会重新启用JFIF，须在其后关闭） */
	cinfo.write_JFIF_header = FALSE;
	jpeg_start_compress(&cinfo, TRUE);
	{
		int32_t tw, th;
		thumbnailSize(sp, jpegOrientation, &tw, &th);
		const std::vector<uint8_t> thumb =
			tw > 0 && th > 0 ? thumbFromJ420(oy, ys, ou, ov, cs, outW, outH, tw, th)
					 : std::vector<uint8_t>();
		const std::vector<uint8_t> app1 =
			exifApp1(sp, outW, outH, rotMode != libyuv::kRotate0, thumb, tw, th);
		/* 超出APP1单段上限时libjpeg默认错误处理会调用exit()，超限时跳过EXIF */
		if (app1.size() <= 65533)
			jpeg_write_marker(&cinfo, JPEG_APP0 + 1, app1.data(), app1.size());
	}

	/* 逐iMCU行写入（亮度16行、色度8行），底部不足行重复末行 */
	JSAMPROW yRows[16], uRows[8], vRows[8];
	JSAMPARRAY planes[3] = { yRows, uRows, vRows };
	while (cinfo.next_scanline < cinfo.image_height) {
		const int y0 = static_cast<int>(cinfo.next_scanline);
		for (int i = 0; i < 16; i++)
			yRows[i] = oy + static_cast<size_t>(std::min(y0 + i, outH - 1)) * ys;
		for (int i = 0; i < 8; i++) {
			const int r = std::min(y0 / 2 + i, och - 1);
			uRows[i] = ou + static_cast<size_t>(r) * cs;
			vRows[i] = ov + static_cast<size_t>(r) * cs;
		}
		if (jpeg_write_raw_data(&cinfo, planes, 16) != 16)
			break;
	}
	jpeg_finish_compress(&cinfo);
	const size_t jpegLen = outSize;
	jpeg_destroy_compress(&cinfo);

	const bool ok = finishJpegBlob(raw, blobSize, out, jpegLen);
	if (ok)
		ALOGD("JPEG %dx%d from NV12 (stream %dx%d, rotation %d), quality %d: %zu bytes",
		      outW, outH, dstW, dstH, jpegOrientation, quality, jpegLen);

	mapper.unlock(dst);
	return ok;
}

int Session::chromaBlurRadius() const
{
	/* 无需加锁：lastGain_为标量，偶发读到前一帧值仅相差一帧降噪强度。 */
	if (lastGain_ < kDenoiseGain)
		return 0;
	return lastGain_ < 5.0 ? 1 : 2;
}

namespace {

/*
 * 半径R、通道步长S的盒式模糊单行实现：输入预填充两侧R*S边缘项的列和，
 * 输出2R+1窗口均值；无分支循环便于编译器自动向量化。
 */
template<int R, int S>
void boxBlurRow(const uint16_t *col, uint8_t *out, int n, uint32_t recip)
{
	for (int i = 0; i < n; i++) {
		uint32_t sum = 0;
		for (int k = -R; k <= R; k++)
			sum += col[i + k * S];
		out[i] = static_cast<uint8_t>((sum * recip + 32768) >> 16);
	}
}

template<int R>
void columnSums(const uint8_t *const *rows, uint16_t *col, int n)
{
	for (int i = 0; i < n; i++) {
		uint16_t sum = 0;
		for (int k = 0; k <= 2 * R; k++)
			sum += rows[k][i];
		col[i] = sum;
	}
}

} /* namespace */

/* 可分离盒式模糊（边缘重复边界值）：先求列和再沿行滑动，用于1/4分辨率色度平面降噪。 */
void Session::boxBlur(uint8_t *p, int n, int h, int stride, int step, int radius, Scratch &s)
{
	if (radius <= 0 || n <= 0 || h <= 0 || (step != 1 && step != 2))
		return;
	radius = std::min(radius, 2);
	const int win = 2 * radius + 1;
	/* 窗口面积的Q16倒数（窗口和上限为255*25，无溢出） */
	const uint32_t recip = (65536u + win * win / 2) / (win * win);
	const int pad = radius * step;

	s.blurSrc.resize(static_cast<size_t>(n) * h);
	libyuv::CopyPlane(p, stride, s.blurSrc.data(), n, n, h);
	s.blurCols.resize(static_cast<size_t>(n) + 2 * pad);
	uint16_t *col = s.blurCols.data() + pad;

	for (int y = 0; y < h; y++) {
		const uint8_t *rows[5];
		for (int k = 0; k < win; k++)
			rows[k] = s.blurSrc.data() +
				  static_cast<size_t>(std::clamp(y + k - radius, 0, h - 1)) * n;
		if (radius == 1)
			columnSums<1>(rows, col, n);
		else
			columnSums<2>(rows, col, n);

		/* 向预留边界区填充各通道边缘列和 */
		for (int q = 1; q <= radius; q++) {
			for (int c = 0; c < step; c++) {
				col[-q * step + c] = col[c];
				col[n - step + c + q * step] = col[n - step + c];
			}
		}

		uint8_t *out = p + static_cast<size_t>(y) * stride;
		if (radius == 1 && step == 1)
			boxBlurRow<1, 1>(col, out, n, recip);
		else if (radius == 1)
			boxBlurRow<1, 2>(col, out, n, recip);
		else if (step == 1)
			boxBlurRow<2, 1>(col, out, n, recip);
		else
			boxBlurRow<2, 2>(col, out, n, recip);
	}
}

void Session::reportRequestError(const Pending &p)
{
	/*
	 * ERROR_REQUEST契约（ErrorCode.aidl）：不输出元数据与shutter（避免破坏shutter帧号单调性），
	 * 但须将全部缓冲标记ERROR归还以移出框架在途表。仅在完成回调中调用以保证帧序；双路输出时
	 * JPEG缓冲同样经stillJobs_排队归还，确保单流帧序单调且不阻塞CameraManager线程。
	 */
	NotifyMsg msg;
	ErrorMsg e;
	e.frameNumber = p.frameNumber;
	e.errorStreamId = -1;
	e.errorCode = ErrorCode::ERROR_REQUEST;
	msg.set<NotifyMsg::Tag::error>(e);
	std::vector<NotifyMsg> msgs;
	msgs.push_back(std::move(msg));
	cb_->notify(msgs);

	CaptureResult result;
	result.frameNumber = p.frameNumber;
	result.fmqResultSize = 0;
	result.partialResult = 0;   /* 仅归还缓冲，不含元数据 */
	std::optional<StillJob> job;
	for (const auto &b : p.buffers) {
		if (b.isBlob && fullStream_ && !job) {
			job.emplace();
			job->requestError = true;
			job->frameNumber = p.frameNumber;
			job->streamId = b.streamId;
			job->bufferId = b.bufferId;
			continue;
		}
		StreamBuffer sb;
		sb.streamId = b.streamId;
		sb.bufferId = b.bufferId;
		sb.status = BufferStatus::ERROR;
		result.outputBuffers.push_back(std::move(sb));
	}
	result.inputBuffer.streamId = -1;
	result.inputBuffer.bufferId = 0;
	/* 空结果（无缓冲且无元数据）不合法；仅含JPEG流时缓冲已交由工作线程归还 */
	if (!result.outputBuffers.empty()) {
		std::vector<CaptureResult> results;
		results.push_back(std::move(result));
		sendResults(results);
	}
	if (job) {
		{
			std::lock_guard<std::mutex> lk(mutex_);
			stillInFlight_++;
		}
		{
			std::lock_guard<std::mutex> g(stillMutex_);
			stillJobs_.push_back(std::move(*job));
		}
		stillCv_.notify_one();
	}
}

void Session::sendResults(std::vector<CaptureResult> &results)
{
	std::lock_guard<std::mutex> g(resultMutex_);
	cb_->processCaptureResult(results);
}

/* 调用者须持有mutex_；更新点亮闪光灯请求的在途计数并在必要时熄灭LED。 */
void Session::flashRequestDone(const Pending &p)
{
	if (p.endsFlash)
		flashArmed_ = false;
	if (p.flashFired && --firedPending_ == 0 && !flashArmed_ &&
	    flashMode_ != ANDROID_FLASH_MODE_TORCH)
		setLed(false);
}

void Session::waitStillJobs(std::unique_lock<std::mutex> &lk)
{
	if (stillInFlight_ == 0)
		return;
	/* 编码仅依赖本地内存且耗时<1s，不设超时，确保解除frameMaps_映射前全部任务已退出 */
	ALOGI("Waiting for %d JPEG encode(s)", stillInFlight_);
	drainCv_.wait(lk, [&] { return stillInFlight_ == 0; });
}

void Session::stillWorker()
{
	pthread_setname_np(pthread_self(), "gk3cam-jpeg");
	Scratch s;
	std::unique_lock<std::mutex> lk(stillMutex_);
	for (;;) {
		stillCv_.wait(lk, [&] { return stillStop_ || !stillJobs_.empty(); });
		if (stillJobs_.empty())
			return;   /* 收到停止信号且任务队列已空 */
		StillJob job = std::move(stillJobs_.front());
		stillJobs_.pop_front();
		lk.unlock();

		/* src.data为空表示本帧无可用FULL或整帧报错，仅按帧序将JPEG缓冲标记ERROR归还 */
		bool ok = false;
		if (job.src.data) {
			int32_t tw = 0, th = 0;
			thumbnailSize(job.params, job.orientation, &tw, &th);
			ok = deliverJpeg(job.src, job.handle, job.width, job.height, job.blobSize,
					     job.quality, job.orientation, job.params, s);
			if (ok && tw > 0 && th > 0 && job.params.thumbMade[0] == 0)
				ALOGW("frame=%d: the thumbnail did not fit into the EXIF segment, but the "
				      "result already reported %dx%d", job.frameNumber, tw, th);
		}
		if (job.fullBuf) {
			struct dma_buf_sync sync = { DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ };
			ioctl(job.fullFd, DMA_BUF_IOCTL_SYNC, &sync);
			/* 先归还FULL缓冲，避免框架收回JPEG缓冲后立即提交的新请求缺缓冲 */
			std::lock_guard<std::mutex> g(mutex_);
			if (fullHeld_.erase(job.fullBuf))
				fullFree_.push_back(job.fullBuf);
			freeCv_.notify_all();
		}

		/* 整帧已上报ERROR_REQUEST，不再重复发送单流ERROR_BUFFER */
		if (!ok && !job.requestError) {
			NotifyMsg emsg;
			ErrorMsg e;
			e.frameNumber = job.frameNumber;
			e.errorStreamId = job.streamId;
			e.errorCode = ErrorCode::ERROR_BUFFER;
			emsg.set<NotifyMsg::Tag::error>(e);
			std::vector<NotifyMsg> emsgs;
			emsgs.push_back(std::move(emsg));
			cb_->notify(emsgs);
		}
		/* 发送仅含JPEG缓冲的结果（partialResult=0）；同一帧元数据与缓冲交付不限先后顺序。 */
		CaptureResult result;
		result.frameNumber = job.frameNumber;
		result.fmqResultSize = 0;
		result.partialResult = 0;
		StreamBuffer sb;
		sb.streamId = job.streamId;
		sb.bufferId = job.bufferId;
		sb.status = ok ? BufferStatus::OK : BufferStatus::ERROR;
		result.outputBuffers.push_back(std::move(sb));
		result.inputBuffer.streamId = -1;
		result.inputBuffer.bufferId = 0;
		std::vector<CaptureResult> results;
		results.push_back(std::move(result));
		sendResults(results);

		{
			std::lock_guard<std::mutex> g(mutex_);
			if (--stillInFlight_ == 0)
				drainCv_.notify_all();
		}
		lk.lock();
	}
}

/* 调用者须持有mutex_；仅回收当前配置的Request，重配置后迟到的旧代Request直接释放。 */
void Session::returnToPool(std::unique_ptr<libcamera::Request> r)
{
	if (configRequests_.count(r.get())) {
		/* 归还本请求携带的FULL缓冲；已转交JPEG任务的缓冲由工作线程编码结束后归还。 */
		if (fullStream_)
			if (libcamera::FrameBuffer *fb = r->findBuffer(fullStream_))
				if (!fullHeld_.count(fb))
					fullFree_.push_back(fb);
		freeRequests_.push_back(std::move(r));
		/* 等待空闲Request与等待空闲FULL缓冲的可能分属不同线程 */
		freeCv_.notify_all();
	}
}

void Session::apply3aControls(Pending &p, libcamera::ControlList &ctrls)
{
	const int32_t ev =
		facts_.evCompensation
			? std::clamp(requestEntryInt(p.settings, ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION, 0),
				     -kEvStepsPerStop * 2, kEvStepsPerStop * 2)
			: 0;
	const bool aeLock = facts_.aeLock &&
			    requestEntryInt(p.settings, ANDROID_CONTROL_AE_LOCK,
					    ANDROID_CONTROL_AE_LOCK_OFF) == ANDROID_CONTROL_AE_LOCK_ON;
	const bool awbLock = facts_.awbLock &&
			     requestEntryInt(p.settings, ANDROID_CONTROL_AWB_LOCK,
					     ANDROID_CONTROL_AWB_LOCK_OFF) == ANDROID_CONTROL_AWB_LOCK_ON;

	if (facts_.evCompensation)
		ctrls.set(libcamera::controls::ExposureValue,
			  static_cast<float>(ev) / kEvStepsPerStop);

	/*
	 * 防频闪：50Hz/60Hz模式下libcamera AE将不短于单周期的曝光向下取整至10ms/8.333ms整数倍
	 * 并以增益补足；AUTO无检测硬件，按kAntibandingAutoPeriodUs处理。手动曝光不取整；
	 * AE锁定叠加曝光补偿时由下方逻辑自行取整（libipa不处理手动曝光频闪对齐）。
	 */
	int32_t periodUs = 0;
	if (facts_.antibanding) {
		switch (requestEntryInt(p.settings, ANDROID_CONTROL_AE_ANTIBANDING_MODE,
					ANDROID_CONTROL_AE_ANTIBANDING_MODE_AUTO)) {
		case ANDROID_CONTROL_AE_ANTIBANDING_MODE_50HZ:
			periodUs = 10000;
			break;
		case ANDROID_CONTROL_AE_ANTIBANDING_MODE_60HZ:
			periodUs = 8333;
			break;
		case ANDROID_CONTROL_AE_ANTIBANDING_MODE_AUTO:
			periodUs = kAntibandingAutoPeriodUs;
			break;
		default:
			break;
		}
		ctrls.set(libcamera::controls::AeFlickerMode,
			  periodUs > 0 ? libcamera::controls::FlickerManual
				       : libcamera::controls::FlickerOff);
		if (periodUs > 0)
			ctrls.set(libcamera::controls::AeFlickerPeriod, periodUs);
	}

	/* 手动曝光：AE_MODE_OFF或CONTROL_MODE_OFF */
	const bool controlOff = facts_.manualSensor &&
				requestEntryInt(p.settings, ANDROID_CONTROL_MODE,
						ANDROID_CONTROL_MODE_AUTO) == ANDROID_CONTROL_MODE_OFF;
	const bool manualAe =
		facts_.manualSensor && (controlOff || aeMode_ == ANDROID_CONTROL_AE_MODE_OFF);

	if (manualAe) {
		const int64_t expNs = requestEntryInt64(p.settings, ANDROID_SENSOR_EXPOSURE_TIME,
							static_cast<int64_t>(lastExposureUs_) * 1000);
		const int32_t iso = requestEntryInt(p.settings, ANDROID_SENSOR_SENSITIVITY,
						    static_cast<int32_t>(std::lround(lastGain_ * 100.0)));
		const int64_t frameNs = requestEntryInt64(p.settings, ANDROID_SENSOR_FRAME_DURATION, 0);
		const int64_t expUs = std::clamp<int64_t>(expNs / 1000, std::max(expMinUs_, 1),
							  std::max(expMaxUs_, std::max(expMinUs_, 1)));
		ctrls.set(libcamera::controls::ExposureTimeMode,
			  libcamera::controls::ExposureTimeModeManual);
		ctrls.set(libcamera::controls::ExposureTime, static_cast<int32_t>(expUs));
		ctrls.set(libcamera::controls::AnalogueGainMode,
			  libcamera::controls::AnalogueGainModeManual);
		ctrls.set(libcamera::controls::AnalogueGain,
			  std::clamp(iso / 100.0f, gainMin_, std::max(gainMax_, gainMin_)));
		/* 按请求帧长下发，且不短于曝光时间 */
		const int64_t frameUs = std::max<int64_t>(frameNs / 1000, expUs);
		ctrls.set(libcamera::controls::FrameDurationLimits, { frameUs, frameUs });
		aeLocked_ = false;
		p.aeState = ANDROID_CONTROL_AE_STATE_INACTIVE;
	} else if (facts_.aeLock) {
		/*
		 * 延迟加锁条件：首帧尚未上报曝光（避免手动模式停留在默认曝光）或未锁状态下预闪
		 * 正在进行（避免锁住未开灯前的曝光导致闪光过曝）时暂不锁定，待条件就绪后再锁。
		 */
		const bool lockNow =
			aeLock && (aeLocked_ || (lastExposureUs_ > 0 && lastGain_ > 0 &&
						 !(precaptureActive_ && !precaptureLocked_)));
		if (lockNow && !aeLocked_) {
			/* 记录上一完成帧对应的补偿步数作为锁定补偿基准 */
			lockEvSteps_ = lastEvSteps_;
			lockedExposureUs_ = lastExposureUs_;
			lockedGain_ = lastGain_;
			ALOGI("AE locked: exposure %d us, gain %.2f, EV %d/%d", lockedExposureUs_,
			      lockedGain_, lockEvSteps_, kEvStepsPerStop);
		}
		aeLocked_ = lockNow;
		ctrls.set(libcamera::controls::ExposureTimeMode,
			  lockNow ? libcamera::controls::ExposureTimeModeManual
				  : libcamera::controls::ExposureTimeModeAuto);
		ctrls.set(libcamera::controls::AnalogueGainMode,
			  lockNow ? libcamera::controls::AnalogueGainModeManual
				  : libcamera::controls::AnalogueGainModeAuto);
		if (lockNow) {
			/* 锁定期间按锁定后的曝光补偿变化量缩放：优先调整曝光时间（受帧率上限约束），不足由增益补足。 */
			const double scale = std::exp2(static_cast<double>(ev - lockEvSteps_) /
						       kEvStepsPerStop);
			const int32_t fpsMin =
				requestEntryInt(p.settings, ANDROID_CONTROL_AE_TARGET_FPS_RANGE, 0, 0);
			double maxUs = expMaxUs_ > 0 ? expMaxUs_ : lockedExposureUs_ * 4.0;
			if (fpsMin > 0)
				maxUs = std::min(maxUs, 1e6 / fpsMin);
			const double total = lockedExposureUs_ * lockedGain_ * scale;
			double exposure = std::clamp(lockedExposureUs_ * scale,
						     static_cast<double>(std::max(expMinUs_, 1)),
						     std::max(maxUs, 1.0));
			/*
			 * 防频闪对齐：按补偿缩放后的曝光向下取整至闪烁周期整数倍并由增益补足；
			 * 留1%余量以补偿上报曝光值截断至微秒（如29997us）引入的舍入误差。
			 */
			if (periodUs > 0 && exposure >= periodUs) {
				const double n = std::floor(exposure / periodUs + 0.01);
				exposure = std::max(n, 1.0) * periodUs;
			}
			const double gain = std::clamp(total / exposure, static_cast<double>(gainMin_),
						       static_cast<double>(std::max(gainMax_, gainMin_)));
			/*
			 * libcamera上报曝光截断至整数微秒，libipa转回传感器行数时再次截断，原样回写
			 * 会少1行（极短曝光时误差可达10%以上）；加1us（小于单行时长）以还原原行数。
			 */
			const int32_t expUs = std::min<int32_t>(
				static_cast<int32_t>(exposure) + 1,
				expMaxUs_ > 0 ? expMaxUs_ : std::numeric_limits<int32_t>::max());
			ctrls.set(libcamera::controls::ExposureTime, expUs);
			ctrls.set(libcamera::controls::AnalogueGain, static_cast<float>(gain));
		}
	}

	const int32_t awbMode =
		requestEntryInt(p.settings, ANDROID_CONTROL_AWB_MODE, ANDROID_CONTROL_AWB_MODE_AUTO);
	/* AWB预设模式：按对应色温下发手动白平衡 */
	const int32_t presetK = facts_.awbPresets && !controlOff ? awbPresetKelvin(awbMode) : 0;
	/* AWB关闭或CONTROL_MODE_OFF时使用请求指定的COLOR_CORRECTION_GAINS，缺省则保持当前增益。 */
	const bool manualWb = facts_.awbLock && (controlOff || awbMode == ANDROID_CONTROL_AWB_MODE_OFF);
	const float cgR = requestEntryFloat(p.settings, ANDROID_COLOR_CORRECTION_GAINS, -1.0f, 0);
	const float cgGe = requestEntryFloat(p.settings, ANDROID_COLOR_CORRECTION_GAINS, -1.0f, 1);
	const float cgGo = requestEntryFloat(p.settings, ANDROID_COLOR_CORRECTION_GAINS, -1.0f, 2);
	const float cgB = requestEntryFloat(p.settings, ANDROID_COLOR_CORRECTION_GAINS, -1.0f, 3);
	const float cgG = (cgGe + cgGo) / 2.0f;
	if (manualWb && cgR > 0.0f && cgB > 0.0f && cgG > 0.0f) {
		const std::array<float, 2> gains = { cgR / cgG, cgB / cgG };
		if (!awbLocked_)
			lockedColourTemp_ = lastColourTemp_;
		ctrls.set(libcamera::controls::AwbEnable, false);
		ctrls.set(libcamera::controls::ColourGains, std::span<const float, 2>(gains));
		p.sentGains = true;
		if (lockedColourTemp_ > 0)
			ctrls.set(libcamera::controls::ColourTemperature, lockedColourTemp_);
		/* 后续请求不再提供增益时保持此值 */
		lockedColourGains_ = gains;
		awbLocked_ = true;
	} else if (presetK) {
		ctrls.set(libcamera::controls::AwbEnable, false);
		ctrls.set(libcamera::controls::ColourTemperature, presetK);
		awbLocked_ = false;
	} else if (facts_.awbLock) {
		/* 收到有效增益后再锁定；AWB关闭或CONTROL_MODE_OFF时同样保持 */
		if ((awbLock || manualWb) && !awbLocked_ && lastColourGains_) {
			lockedColourGains_ = *lastColourGains_;
			lockedColourTemp_ = lastColourTemp_;
			awbLocked_ = true;
			ALOGI("AWB locked: gains R %.3f B %.3f, %d K", lockedColourGains_[0],
			      lockedColourGains_[1], lockedColourTemp_);
		} else if (!awbLock && !manualWb) {
			awbLocked_ = false;
		}
		ctrls.set(libcamera::controls::AwbEnable, !awbLocked_);
		if (awbLocked_) {
			ctrls.set(libcamera::controls::ColourGains,
				  std::span<const float, 2>(lockedColourGains_));
			p.sentGains = true;
			if (lockedColourTemp_ > 0)
				ctrls.set(libcamera::controls::ColourTemperature, lockedColourTemp_);
		}
	}

	/*
	 * COLOR_CORRECTION_MODE_TRANSFORM_MATRIX仅在手动白平衡（AWB关闭）时下发应用提供的
	 * 行优先色彩矩阵（qcom-ife IPA要求）；AWB开启时按规范忽略并上报FAST。后续不带矩阵的
	 * 手动AWB请求通过下发锁定色温恢复调优矩阵。
	 */
	if (facts_.awbLock &&
	    requestEntryInt(p.settings, ANDROID_COLOR_CORRECTION_MODE,
			    ANDROID_COLOR_CORRECTION_MODE_FAST) ==
		    ANDROID_COLOR_CORRECTION_MODE_TRANSFORM_MATRIX) {
		float m[9];
		if (facts_.manualCcm && manualWb && awbLocked_ &&
		    requestEntryRationals(p.settings, ANDROID_COLOR_CORRECTION_TRANSFORM, m, 9))
			ctrls.set(libcamera::controls::ColourCorrectionMatrix,
				  std::span<const float, 9>(m));
		else
			p.ccModeFast = true;
	}

	/* 曝光补偿变更、AE解锁或退出手动曝光时记录起始帧号，结果上报SEARCHING直至收敛。 */
	const bool autoAe = !manualAe && !aeLocked_;
	if (autoAe && (!reqAutoAe_ || ev != reqEvSteps_)) {
		if (aeSearchFrom_ < 0)
			aeSearchFrom_ = p.frameNumber;
		aeSearchLast_ = p.frameNumber;
	}
	reqAutoAe_ = autoAe;
	reqEvSteps_ = ev;
	/* AE锁定后上报LOCKED；已锁状态下预拍触发被忽略（保持LOCKED），未锁预拍期间报PRECAPTURE。 */
	if (aeLocked_ && (precaptureLocked_ || p.aeState != ANDROID_CONTROL_AE_STATE_PRECAPTURE))
		p.aeState = ANDROID_CONTROL_AE_STATE_LOCKED;
	p.evSteps = ev;
	/* 非AUTO模式上报AWB_STATE_INACTIVE */
	p.awbState = manualWb || presetK ? ANDROID_CONTROL_AWB_STATE_INACTIVE
		     : awbLocked_		 ? ANDROID_CONTROL_AWB_STATE_LOCKED
						 : ANDROID_CONTROL_AWB_STATE_CONVERGED;
}

const uint8_t *Session::mapFrame(int fd, size_t len)
{
	auto it = frameMaps_.find(fd);
	if (it != frameMaps_.end() && it->second.second >= len)
		return static_cast<const uint8_t *>(it->second.first);
	if (it != frameMaps_.end()) {
		munmap(it->second.first, it->second.second);
		frameMaps_.erase(it);
	}
	void *p = mmap(nullptr, len, PROT_READ, MAP_SHARED, fd, 0);
	if (p == MAP_FAILED) {
		ALOGE("mmap of a libcamera frame failed: %s", strerror(errno));
		return nullptr;
	}
	frameMaps_[fd] = { p, len };
	return static_cast<const uint8_t *>(p);
}

void Session::unmapFrames()
{
	std::lock_guard<std::mutex> lk(frameMapMutex_);
	for (auto &[fd, m] : frameMaps_)
		munmap(m.first, m.second);
	frameMaps_.clear();
}

void Session::onRequestCompleted(libcamera::Request *req)
{
	/*
	 * Request所有权回收：回调收到时libcamera已交还裸指针，立即封装回unique_ptr并确保
	 * 每条返回路径均经returnToPool()归还池（或随作用域释放旧代Request）。
	 */
	std::unique_ptr<libcamera::Request> owned(req);

	Pending pend;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		auto it = pending_.find(req);
		if (it == pending_.end()) {
			/* 仅在configureStreams()排空超时强制清理后可能收到未知Request；直接丢弃，
			 * 防止无效帧号上报shutter或访问已随旧allocator释放的FrameBuffer。 */
			ALOGW("完成了一个不认识的请求 %p（status=%d），丢弃", (void *)req,
			      static_cast<int>(req->status()));
			returnToPool(std::move(owned));
			return;
		}
		pend = std::move(it->second);
		pending_.erase(it);
		if (pending_.empty())
			drainCv_.notify_all();
	}

	/* 被libcamera撤销或无缓冲的请求须上报ERROR_REQUEST，避免框架无限等待该帧。 */
	if (req->status() == libcamera::Request::RequestCancelled || req->buffers().empty()) {
		if (req->status() != libcamera::Request::RequestCancelled)
			ALOGE("frame=%d 完成的请求里没有 buffer", pend.frameNumber);
		reportRequestError(pend);
		std::lock_guard<std::mutex> lk(mutex_);
		flashRequestDone(pend);
		returnToPool(std::move(owned));
		return;
	}

	const libcamera::FrameBuffer *fb = req->findBuffer(stream_);
	if (!fb) {
		ALOGE("frame=%d 完成的请求里没有处理过的帧", pend.frameNumber);
		reportRequestError(pend);
		std::lock_guard<std::mutex> lk(mutex_);
		flashRequestDone(pend);
		returnToPool(std::move(owned));
		return;
	}
	/* 驱动标记出错的帧（如硬件ISP写坏或未写完）不可交付或用于AF/曝光，按整帧失败上报。 */
	if (fb->metadata().status != libcamera::FrameMetadata::FrameSuccess) {
		ALOGW("frame=%d: libcamera frame status %d, request reported as failed",
		      pend.frameNumber, static_cast<int>(fb->metadata().status));
		reportRequestError(pend);
		std::lock_guard<std::mutex> lk(mutex_);
		flashRequestDone(pend);
		returnToPool(std::move(owned));
		return;
	}
	const int64_t timestamp = fb->metadata().timestamp;

	/* 映射一次供全流复用；libcamera将同一dmabuf上的NV12描述为同fd的两个平面。 */
	std::unique_lock<std::mutex> mapLock(frameMapMutex_);
	const auto &planes = fb->planes();
	SrcFrame src;
	const uint8_t *srcMap = nullptr;
	size_t srcLen = 0;
	int srcFd = -1;
	if (!planes.empty()) {
		srcFd = planes[0].fd.get();
		for (const auto &p : planes) {
			if (p.fd.get() == srcFd)
				srcLen = std::max<size_t>(srcLen, p.offset + p.length);
		}
		srcMap = mapFrame(srcFd, srcLen);
		if (srcMap) {
			/* IFE经DMA写入帧数据，CPU读取前须执行缓存失效，避免读到残留64字节脏缓存行。 */
			struct dma_buf_sync sync = { DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ };
			if (ioctl(srcFd, DMA_BUF_IOCTL_SYNC, &sync) < 0 && !syncWarned_) {
				ALOGW("DMA_BUF_IOCTL_SYNC failed: %s", strerror(errno));
				syncWarned_ = true;
			}
			src.data = srcMap + planes[0].offset;
			src.stride = srcStride_;
			src.w = srcWidth_;
			src.h = srcHeight_;
			/*
			 * IFE硬件变焦：依据元数据ScalerCrop（本帧实际显示的像素阵列矩形）将请求区域
			 * 换算为画面像素窗口，统一处理取整误差、宽高比差异与硬件缩放上限。
			 */
			if (ifeZoom_ && !scalerCropMax_.isNull()) {
				const auto shown = req->metadata().get(libcamera::controls::ScalerCrop);
				if (!shown && !zoomMetaWarned_) {
					ALOGW("No ScalerCrop in the metadata: zoom falls back to a centred crop");
					zoomMetaWarned_ = true;
				}
				if (shown && shown->width > 0 && shown->height > 0) {
					const libcamera::Rectangle want = scalerCropFor(pend.crop);
					const double sx = static_cast<double>(src.w) / shown->width;
					const double sy = static_cast<double>(src.h) / shown->height;
					src.hasWin = true;
					src.win[0] = (want.x - shown->x) * sx;
					src.win[1] = (want.y - shown->y) * sy;
					src.win[2] = want.width * sx;
					src.win[3] = want.height * sy;
					const auto &m = scalerCropMax_;
					src.view[0] = static_cast<float>(shown->x - m.x) / m.width;
					src.view[1] = static_cast<float>(shown->y - m.y) / m.height;
					src.view[2] = static_cast<float>(shown->x + static_cast<int>(shown->width) - m.x) /
						      m.width;
					src.view[3] = static_cast<float>(shown->y + static_cast<int>(shown->height) - m.y) /
						      m.height;
				}
			}
		}
		/* 边界保护：缓冲小于配置尺寸时整帧报ERROR_BUFFER，防止越界读取。 */
		if (src.data) {
			const size_t ySize = static_cast<size_t>(srcStride_) * srcHeight_;
			const size_t uvOffset = planes.size() > 1 && planes[1].fd.get() == srcFd
							? planes[1].offset
							: planes[0].offset + ySize;
			if (planes[0].offset + ySize > srcLen || uvOffset + ySize / 2 > srcLen) {
				ALOGE("NV12 frame of %zu bytes is too small for %dx%d, dropped", srcLen,
				      srcWidth_, srcHeight_);
				src.data = nullptr;
			} else {
				src.uv = srcMap + uvOffset;
			}
		}
	}

	/* 每16×16像素采样计算Y平面平均亮度，供AUTO闪光暗光判据与AF的AE稳定标志共用。 */
	int lumaStableFor = 0;
	if (src.data) {
		uint64_t sum = 0;
		uint32_t n = 0;
		for (int y = 0; y < srcHeight_; y += 16) {
			const uint8_t *px = src.data + static_cast<size_t>(y) * srcStride_;
			for (int x = 0; x < srcWidth_; x += 16, px += 16) {
				sum += px[0];
				n++;
			}
		}
		if (n) {
			const int luma = static_cast<int>(sum / n);
			std::lock_guard<std::mutex> lk(mutex_);
			lumaStable_ = (std::abs(luma - lastLuma_) < kLumaStableDelta) ? lumaStable_ + 1 : 0;
			lastLuma_ = luma;
			lumaStableFor = lumaStable_;
		}
	}

	/*
	 * 自动对焦：喂入本帧清晰度并在需要时步进马达（见AutoFocus.cpp）。
	 * 在回调中写入新位置可确保下一次入队请求的曝光反映新马达位置。
	 */
	if (src.data && facts_.hasAf) {
		/* The RAW frame of the same request, for phase detection. */
		const libcamera::FrameBuffer *rawFb =
			rawForPhase_ && af_.wantsRaw() ? req->findBuffer(rawStream_) : nullptr;
		const uint8_t *rawMap = nullptr;
		int rawFd = -1;
		RawFrame raw{};
		if (rawFb && rawFb->metadata().status == libcamera::FrameMetadata::FrameSuccess &&
		    !rawFb->planes().empty()) {
			const auto &rp = rawFb->planes()[0];
			rawFd = rp.fd.get();
			rawMap = mapFrame(rawFd, rp.offset + rp.length);
			if (rawMap && rp.length >= static_cast<size_t>(rawStride_) * rawHeight_) {
				/* RDI经DMA写入RAW帧，CPU读取前先使缓存失效 */
				struct dma_buf_sync sync = { DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ };
				ioctl(rawFd, DMA_BUF_IOCTL_SYNC, &sync);
				raw = { rawMap + rp.offset,
					static_cast<int>(rawStride_), rawWidth_, rawHeight_ };
			}
		}
		/* 读取硬件ISP在AF窗口上计算的FocusFoM（若有） */
		const auto fom = req->metadata().get(libcamera::controls::FocusFoM);
		af_.onFrame(src.data, srcWidth_, srcHeight_, srcStride_, lumaStableFor >= 2,
			    raw.data ? &raw : nullptr,
			    fom ? static_cast<double>(*fom) : -1.0, lastGain_, src.view);
		if (raw.data) {
			struct dma_buf_sync sync = { DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ };
			ioctl(rawFd, DMA_BUF_IOCTL_SYNC, &sync);
		}
	}

	/* 提取libcamera（libipa Agc）每帧上报的实际曝光与模拟增益，用于结果回填、降噪与闪光判据。 */
	int64_t exposureNs = 0;
	int32_t sensitivity = 0;
	int64_t frameDurationNs = 0;
	bool aeSearching = false;
	std::array<float, 4> ccGains{};
	std::array<float, 9> ccTransform{};
	bool haveCcGains = false, haveCcTransform = false;
	{
		const libcamera::ControlList &md = req->metadata();
		auto gain = md.get(libcamera::controls::AnalogueGain);
		auto expo = md.get(libcamera::controls::ExposureTime);
		auto cg = md.get(libcamera::controls::ColourGains);
		auto ct = md.get(libcamera::controls::ColourTemperature);
		auto ccm = md.get(libcamera::controls::ColourCorrectionMatrix);
		auto fd = md.get(libcamera::controls::FrameDuration);
		if (fd && *fd > 0)
			frameDurationNs = *fd * 1000;
		std::lock_guard<std::mutex> lk(mutex_);
		if (cg && (*cg)[0] > 0 && (*cg)[1] > 0)
			lastColourGains_ = std::array<float, 2>{ (*cg)[0], (*cg)[1] };
		/*
		 * 下发手动增益（AWB锁定/关闭）的帧不更新lastColourTemp_：此时libipa上报的为
		 * 手动状态残留色温而非场景色温；预设模式上报预设色温，正常更新。
		 */
		if (ct && *ct > 0 && !pend.sentGains)
			lastColourTemp_ = *ct;
		lastEvSteps_ = pend.evSteps;
		if (gain && *gain > 0)
			lastGain_ = *gain;
		if (expo && *expo > 0)
			lastExposureUs_ = *expo;
		/*
		 * AE搜索收敛判据：因libipa AGC按残差比例渐进收敛且传感器存在生效延迟，
		 * 至少等待kAeSearchMinFrames帧后，连续kAeSteadyFrames帧的曝光×增益相对变化
		 * 小于kAeSteadyRel（或达上限kAeSearchMaxFrames帧）即结束SEARCHING状态。
		 */
		if (gain && expo && *gain > 0 && *expo > 0) {
			const double product = *expo * static_cast<double>(*gain);
			const double change =
				lastAeProduct_ > 0.0 ? std::fabs(product / lastAeProduct_ - 1.0) : 1.0;
			aeSteady_ = change < kAeSteadyRel ? aeSteady_ + 1 : 0;
			lastAeProduct_ = product;
		}
		if (aeSearchFrom_ >= 0 && pend.frameNumber >= aeSearchFrom_) {
			const int32_t since = pend.frameNumber - aeSearchLast_;
			if (since >= kAeSearchMaxFrames ||
			    (since >= kAeSearchMinFrames && aeSteady_ >= kAeSteadyFrames))
				aeSearchFrom_ = -1;
			else
				aeSearching = true;
		}
		if (gain)
			sensitivity = static_cast<int32_t>(*gain * 100.0f + 0.5f);
		if (expo)
			exposureNs = static_cast<int64_t>(*expo) * 1000;
		/* 上报本帧实际白平衡增益与色彩矩阵（对应COLOR_CORRECTION_MODE声明） */
		if (cg && (*cg)[0] > 0 && (*cg)[1] > 0) {
			ccGains = { (*cg)[0], 1.0f, 1.0f, (*cg)[1] };
			haveCcGains = true;
		}
		if (ccm) {
			std::copy(ccm->begin(), ccm->end(), ccTransform.begin());
			haveCcTransform = true;
		}
	}

	bool hasBlob = false;
	for (const auto &pb : pend.buffers)
		hasBlob = hasBlob || pb.isBlob;

	/* 双路输出时仅带JPEG或previewFromFull的请求携带FULL缓冲，此处映射并同步DMA缓存。 */
	SrcFrame full;
	const uint8_t *fullMap = nullptr;
	int fullFd = -1;
	if (fullStream_ && (hasBlob || pend.previewFromFull)) {
		const libcamera::FrameBuffer *ffb = req->findBuffer(fullStream_);
		if (!ffb || ffb->metadata().status != libcamera::FrameMetadata::FrameSuccess ||
		    ffb->planes().empty()) {
			/* 仅用于预览变焦时未能分配FULL缓冲属预期降级（见processCaptureRequest()） */
			if (hasBlob || ffb)
				ALOGW("frame=%d: no usable full-size frame", pend.frameNumber);
		} else {
			const auto &fp = ffb->planes();
			fullFd = fp[0].fd.get();
			size_t fullLen = 0;
			for (const auto &p : fp)
				if (p.fd.get() == fullFd)
					fullLen = std::max<size_t>(fullLen, p.offset + p.length);
			const size_t ySize = static_cast<size_t>(fullStride_) * fullHeight_;
			const size_t uvOffset = fp.size() > 1 && fp[1].fd.get() == fullFd
							? fp[1].offset
							: fp[0].offset + ySize;
			if (fp[0].offset + ySize > fullLen || uvOffset + ySize / 2 > fullLen) {
				ALOGE("full-size NV12 frame of %zu bytes is too small for %dx%d", fullLen,
				      fullWidth_, fullHeight_);
			} else if ((fullMap = mapFrame(fullFd, fullLen))) {
				struct dma_buf_sync sync = { DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ };
				ioctl(fullFd, DMA_BUF_IOCTL_SYNC, &sync);
				full.data = fullMap + fp[0].offset;
				full.uv = fullMap + uvOffset;
				full.stride = fullStride_;
				full.w = fullWidth_;
				full.h = fullHeight_;
			}
		}
	}
	/* JPEG源帧；双路输出缺少FULL时为空，对应JPEG流上报ERROR_BUFFER */
	const SrcFrame still = fullStream_ ? full : src;
	/* 非JPEG流源帧；FULL不可用时回退至显示路径 */
	const SrcFrame &view = pend.previewFromFull && full.data ? full : src;
	/* 预览与录像色度降噪半径（拍照降噪见deliverJpeg()） */
	const int chromaBlur = chromaBlurRadius();

	/* 顺序约束：须先发送shutter通知，再发送CaptureResult */
	NotifyMsg msg;
	ShutterMsg shutter;
	shutter.frameNumber = pend.frameNumber;
	shutter.timestamp = timestamp;
	shutter.readoutTimestamp = timestamp;
	msg.set<NotifyMsg::Tag::shutter>(shutter);
	std::vector<NotifyMsg> msgs;
	msgs.push_back(std::move(msg));
	cb_->notify(msgs);

	/* 从本帧请求设置读取ANDROID_JPEG_ORIENTATION（顺时针）与ANDROID_JPEG_QUALITY，缺省为0/90。 */
	const int32_t jpegOrientation =
		requestEntryInt(pend.settings, ANDROID_JPEG_ORIENTATION, 0);
	int32_t jpegQuality = requestEntryInt(pend.settings, ANDROID_JPEG_QUALITY, 90);
	/* libjpeg仅接受1..100，越界值钳位。 */
	if (jpegQuality < 1)
		jpegQuality = 1;
	if (jpegQuality > 100)
		jpegQuality = 100;

	/* 按本帧EDGE_MODE（缺省FAST）、模拟增益及调试属性倍率计算锐化参数 */
	{
		const auto edge = static_cast<uint8_t>(
			requestEntryInt(pend.settings, ANDROID_EDGE_MODE, ANDROID_EDGE_MODE_FAST));
		char v[PROP_VALUE_MAX] = {};
		const double scale = __system_property_get("debug.gaokun3.camera.sharpen", v) > 0
					     ? atof(v)
					     : 1.0;
		sharpen_ = sharpenParams(edge, sensitivity > 0 ? sensitivity / 100.0 : 1.0, scale);
	}
	std::vector<bool> okv;
	renderFrame_++;
	std::copy(pend.crop, pend.crop + 4, cropRegion_);

	/* 采集本帧静态拍照参数快照（裁剪、锐化、EXIF与缩略图） */
	StillParams sp;
	std::copy(pend.crop, pend.crop + 4, sp.crop);
	sp.sharpen = sharpen_;
	{
		ExifInfo &exif = sp.exif;
		exif.make = exifMake_;
		exif.model = exifModel_;
		struct timespec now = {};
		clock_gettime(CLOCK_REALTIME, &now);
		exif.captureTime = now.tv_sec;
		exif.subsecMs = static_cast<int32_t>(now.tv_nsec / 1000000);
		exif.focalLengthMm = lensParams(facts_.frontFacing).focalLengthMm;
		exif.fNumber = lensParams(facts_.frontFacing).fNumber;
		exif.exposureNs = exposureNs;
		exif.iso = sensitivity;
		exif.hasFlash = !flashLed_.empty();
		exif.flashFired = pend.flashFired;
		/* EXIF闪光模式位：1强制闪光（含手电筒），2强制不闪，3自动 */
		exif.flashMode = pend.aeMode == ANDROID_CONTROL_AE_MODE_ON_AUTO_FLASH ? 3
				 : pend.aeMode == ANDROID_CONTROL_AE_MODE_ON_ALWAYS_FLASH ||
						 pend.flashMode == ANDROID_FLASH_MODE_SINGLE ||
						 pend.flashMode == ANDROID_FLASH_MODE_TORCH
					 ? 1
					 : 2;
		const bool controlOff = requestEntryInt(pend.settings, ANDROID_CONTROL_MODE,
							ANDROID_CONTROL_MODE_AUTO) ==
					ANDROID_CONTROL_MODE_OFF;
		exif.manualExposure = controlOff || pend.aeMode == ANDROID_CONTROL_AE_MODE_OFF;
		exif.manualWhiteBalance =
			controlOff || requestEntryInt(pend.settings, ANDROID_CONTROL_AWB_MODE,
						      ANDROID_CONTROL_AWB_MODE_AUTO) !=
					      ANDROID_CONTROL_AWB_MODE_AUTO;
		/* 仅当请求携带有效经纬度时写入GPS信息 */
		const double lat = requestEntryDouble(pend.settings, ANDROID_JPEG_GPS_COORDINATES, 0);
		const double lon = requestEntryDouble(pend.settings, ANDROID_JPEG_GPS_COORDINATES, 1);
		const double alt = requestEntryDouble(pend.settings, ANDROID_JPEG_GPS_COORDINATES, 2);
		if (std::isfinite(lat) && std::isfinite(lon)) {
			ExifGps g;
			g.latitude = lat;
			g.longitude = lon;
			g.altitude = std::isfinite(alt) ? alt : 0.0;
			g.timestamp = requestEntryInt64(pend.settings, ANDROID_JPEG_GPS_TIMESTAMP,
							exif.captureTime);
			g.method = requestEntryBytes(pend.settings, ANDROID_JPEG_GPS_PROCESSING_METHOD);
			exif.gps = g;
		}
		sp.thumbW = std::max(requestEntryInt(pend.settings, ANDROID_JPEG_THUMBNAIL_SIZE, 0, 0), 0);
		sp.thumbH = std::max(requestEntryInt(pend.settings, ANDROID_JPEG_THUMBNAIL_SIZE, 0, 1), 0);
		/* 仅生成kThumbnailSizes声明的缩略图尺寸，非声明尺寸按宽高比匹配最接近项。 */
		if (sp.thumbW == 0 || sp.thumbH == 0) {
			sp.thumbW = sp.thumbH = 0;
		} else {
			int32_t bw = 0, bh = 0;
			double best = 1e9;
			for (size_t i = 0; i + 1 < std::size(kThumbnailSizes); i += 2) {
				const int32_t w = kThumbnailSizes[i], h = kThumbnailSizes[i + 1];
				if (w == sp.thumbW && h == sp.thumbH) {
					bw = w;
					bh = h;
					break;
				}
				const double d = w > 0 && h > 0
							 ? std::fabs(std::log(static_cast<double>(w) * sp.thumbH /
									       (static_cast<double>(h) * sp.thumbW)))
							 : 1e9;
				if (d < best) {
					best = d;
					bw = w;
					bh = h;
				}
			}
			sp.thumbW = bw;
			sp.thumbH = bh;
		}
		sp.thumbQuality = requestEntryInt(pend.settings, ANDROID_JPEG_THUMBNAIL_QUALITY, 85);
	}
	/* 双路输出时JPEG由工作线程异步编码（见Session.h的StillJob），请求归还池后再入队。 */
	std::optional<StillJob> job;
	size_t jobIndex = SIZE_MAX;
	for (size_t i = 0; i < pend.buffers.size(); i++) {
		const PendingBuffer &pb = pend.buffers[i];
		const bool shared = std::count_if(pend.buffers.begin(), pend.buffers.end(),
						  [&](const PendingBuffer &o) {
							  return !o.isBlob && o.width == pb.width &&
								 o.height == pb.height;
						  }) > 1;
		bool ok;
		if (pb.isBlob && fullStream_ && !job) {
			/*
			 * 双路输出时所有JPEG（含FULL不可用的错误帧）均经任务队列顺序交付，
			 * 保证单流缓冲按帧号单调返回（ICameraDeviceCallback.aidl）。
			 */
			job.emplace();
			job->src = full;
			if (full.data) {
				job->fullBuf = req->findBuffer(fullStream_);
				job->fullFd = fullFd;
			}
			job->frameNumber = pend.frameNumber;
			job->streamId = pb.streamId;
			job->bufferId = pb.bufferId;
			job->handle = pb.handle;
			job->width = pb.width;
			job->height = pb.height;
			job->blobSize = pb.blobSize;
			job->quality = jpegQuality;
			job->orientation = jpegOrientation;
			job->params = sp;
			jobIndex = i;
			ok = true;   /* 由工作线程编码后单独交付 */
		} else {
			ok = pb.isBlob ? still.data && deliverJpeg(still, pb.handle, pb.width, pb.height,
								   pb.blobSize, jpegQuality,
								   jpegOrientation, sp, scratch_)
				       : view.data && deliver(view, pb.handle, pb.width, pb.height,
							      chromaBlur, shared);
		}
		okv.push_back(ok);
		if (!ok) {
			NotifyMsg emsg;
			ErrorMsg e;
			e.frameNumber = pend.frameNumber;
			e.errorStreamId = pb.streamId;
			e.errorCode = ErrorCode::ERROR_BUFFER;
			emsg.set<NotifyMsg::Tag::error>(e);
			std::vector<NotifyMsg> emsgs;
			emsgs.push_back(std::move(emsg));
			cb_->notify(emsgs);
		}
	}

	if (srcMap) {
		struct dma_buf_sync sync = { DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ };
		ioctl(srcFd, DMA_BUF_IOCTL_SYNC, &sync);
	}
	/* 转交JPEG任务的FULL缓冲由工作线程编码完成后结束DMA同步 */
	if (fullMap && !job) {
		struct dma_buf_sync sync = { DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ };
		ioctl(fullFd, DMA_BUF_IOCTL_SYNC, &sync);
	}
	mapLock.unlock();

	/*
	 * req读取与DMA同步已全部完成，须在发送CaptureResult前归还请求池：
	 * 过晚归还可能导致框架收回缓冲后立即发来的新请求撞上空池，过早归还则会被并发reuse()。
	 */
	bool staleJob = false;
	{
		std::lock_guard<std::mutex> lk(mutex_);
		/* 若该请求已不属于当前配置（排空超时强制清理后迟到），不可提交给工作线程，按错误交付。 */
		if (job && !configRequests_.count(req)) {
			job.reset();
			staleJob = true;
		}
		/* 先登记fullHeld_，防止returnToPool()提前将任务占用的FULL放回fullFree_ */
		if (job) {
			if (job->fullBuf)
				fullHeld_.insert(job->fullBuf);
			stillInFlight_++;
		}
		returnToPool(std::move(owned));
	}
	if (staleJob) {
		okv[jobIndex] = false;
		NotifyMsg emsg;
		ErrorMsg e;
		e.frameNumber = pend.frameNumber;
		e.errorStreamId = pend.buffers[jobIndex].streamId;
		e.errorCode = ErrorCode::ERROR_BUFFER;
		emsg.set<NotifyMsg::Tag::error>(e);
		std::vector<NotifyMsg> emsgs;
		emsgs.push_back(std::move(emsg));
		cb_->notify(emsgs);
		jobIndex = SIZE_MAX;
	}
	/*
	 * 结果上报的缩略图尺寸：同步编码取实际生成值；异步任务按目标尺寸先行上报（结果元数据
	 * 须按帧号顺序发送，不可等待编码），若编码超64KB被省略则由工作线程记录告警。
	 */
	int32_t thumbSize[2] = { sp.thumbMade[0], sp.thumbMade[1] };
	if (job) {
		int32_t tw = 0, th = 0;
		thumbnailSize(sp, jpegOrientation, &tw, &th);
		thumbSize[0] = tw > 0 && th > 0 ? tw : 0;
		thumbSize[1] = tw > 0 && th > 0 ? th : 0;
		{
			std::lock_guard<std::mutex> g(stillMutex_);
			stillJobs_.push_back(std::move(*job));
		}
		stillCv_.notify_one();
	}

	CaptureResult result;
	result.frameNumber = pend.frameNumber;
	result.fmqResultSize = 0;
	result.partialResult = 1;
	FrameResultFacts fr;
	fr.ccModeFast = pend.ccModeFast;
	fr.flashState = flashLed_.empty() ? ANDROID_FLASH_STATE_UNAVAILABLE
			: (pend.flashFired ? ANDROID_FLASH_STATE_FIRED : ANDROID_FLASH_STATE_READY);
	fr.aeState = aeSearching && pend.aeState == ANDROID_CONTROL_AE_STATE_CONVERGED
			     ? ANDROID_CONTROL_AE_STATE_SEARCHING
			     : pend.aeState;
	fr.awbState = pend.awbState;
	fr.aeMode = pend.aeMode;
	fr.flashMode = pend.flashMode;
	fr.exposureNs = exposureNs;
	fr.frameDurationNs = frameDurationNs;
	std::copy(pend.crop, pend.crop + 4, fr.cropRegion);
	std::copy(thumbSize, thumbSize + 2, fr.thumbnailSize);
	fr.sensitivity = sensitivity;
	/* 填充对焦结果组（AF_STATE/LENS_STATE/LENS_FOCUS_DISTANCE），供CameraX与应用检测锁定。 */
	fr.hasAf = facts_.hasAf;
	fr.manualSensor = facts_.manualSensor;
	fr.lens = lensParams(facts_.frontFacing);
	fr.hasCcGains = haveCcGains;
	fr.ccGains = ccGains;
	fr.hasCcTransform = haveCcTransform;
	fr.ccTransform = ccTransform;
	if (facts_.hasAf) {
		fr.afState = af_.afState();
		fr.lensState = af_.lensState();
		fr.focusDistance = af_.focusDistance();
		if (fr.afState != lastAfState_) {
			ALOGI("AF 状态 %u → %u（frame=%d，结果里交给应用的就是这个）",
			      lastAfState_, fr.afState, pend.frameNumber);
			lastAfState_ = fr.afState;
		}
	}
	result.result.metadata = buildResult(pend.settings, timestamp, /*pipelineDepth=*/4, fr);

	for (size_t i = 0; i < pend.buffers.size(); i++) {
		if (i == jobIndex)
			continue;   /* JPEG缓冲由工作线程异步交付 */
		StreamBuffer sb;
		sb.streamId = pend.buffers[i].streamId;
		sb.bufferId = pend.buffers[i].bufferId;
		sb.status = okv[i] ? BufferStatus::OK : BufferStatus::ERROR;
		/* buffer与fence留空：框架按bufferId识别，回传句柄会被误判为新导入。 */
		result.outputBuffers.push_back(std::move(sb));
	}
	result.inputBuffer.streamId = -1;
	result.inputBuffer.bufferId = 0;

	std::vector<CaptureResult> results;
	results.push_back(std::move(result));
	sendResults(results);

	/* 全部点亮闪光灯的在途请求完成且无需维持亮灯时熄灭LED。 */
	std::lock_guard<std::mutex> lk(mutex_);
	flashRequestDone(pend);
}

} /* namespace gaokun3 */
