/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <functional>
#include <string>
#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#include <aidl/android/hardware/camera/device/BnCameraDeviceSession.h>
#include <cutils/native_handle.h>
#include <fmq/AidlMessageQueue.h>
#include <optional>

#include <libcamera/libcamera.h>

#include "AutoFocus.h"
#include "Exif.h"
#include "Sharpen.h"
#include "Lens.h"
#include "Metadata.h"

namespace gaokun3 {

class Session : public aidl::android::hardware::camera::device::BnCameraDeviceSession {
public:
	Session(std::shared_ptr<libcamera::Camera> cam, SensorFacts facts,
		std::shared_ptr<aidl::android::hardware::camera::device::ICameraDeviceCallback> cb);
	~Session() override;

	bool init();

	/* 输出流最大尺寸为maxW×maxH时向硬件ISP请求的NV12画面尺寸（保持传感器宽高比并覆盖全部流）。 */
	static libcamera::Size hwIspFrameSize(const SensorFacts &f, int64_t maxW, int64_t maxH);

	::ndk::ScopedAStatus close() override;
	::ndk::ScopedAStatus configureStreams(
		const aidl::android::hardware::camera::device::StreamConfiguration &in_cfg,
		std::vector<aidl::android::hardware::camera::device::HalStream> *out) override;
	/* V2新增接口，将HalStream数组封装为parcelable后委托至configureStreams()。 */
	::ndk::ScopedAStatus configureStreamsV2(
		const aidl::android::hardware::camera::device::StreamConfiguration &in_cfg,
		aidl::android::hardware::camera::device::ConfigureStreamsRet *out) override;
	::ndk::ScopedAStatus constructDefaultRequestSettings(
		aidl::android::hardware::camera::device::RequestTemplate in_type,
		aidl::android::hardware::camera::device::CameraMetadata *out) override;
	::ndk::ScopedAStatus flush() override;
	::ndk::ScopedAStatus isReconfigurationRequired(
		const aidl::android::hardware::camera::device::CameraMetadata &in_oldSessionParams,
		const aidl::android::hardware::camera::device::CameraMetadata &in_newSessionParams,
		bool *out) override;
	::ndk::ScopedAStatus processCaptureRequest(
		const std::vector<aidl::android::hardware::camera::device::CaptureRequest> &in_requests,
		const std::vector<aidl::android::hardware::camera::device::BufferCache> &in_cachesToRemove,
		int32_t *out) override;
	::ndk::ScopedAStatus switchToOffline(
		const std::vector<int32_t> &in_streamsToKeep,
		aidl::android::hardware::camera::device::CameraOfflineSessionInfo *out_info,
		std::shared_ptr<aidl::android::hardware::camera::device::ICameraOfflineSession>
			*out) override;
	::ndk::ScopedAStatus repeatingRequestEnd(int32_t in_frameNumber,
						 const std::vector<int32_t> &in_streamIds) override;
	/* FMQ元数据队列接口：结果不经FMQ传输（fmqResultSize恒为0），但建会话时框架需获取有效描述符。 */
	::ndk::ScopedAStatus getCaptureRequestMetadataQueue(
		::aidl::android::hardware::common::fmq::MQDescriptor<
			int8_t, ::aidl::android::hardware::common::fmq::SynchronizedReadWrite>
			*out) override;
	::ndk::ScopedAStatus getCaptureResultMetadataQueue(
		::aidl::android::hardware::common::fmq::MQDescriptor<
			int8_t, ::aidl::android::hardware::common::fmq::SynchronizedReadWrite>
			*out) override;
	/* 会话关闭时通知Device恢复手电筒可用状态。 */
	void setOnClosed(std::function<void()> f) { onClosed_ = std::move(f); }

	::ndk::ScopedAStatus signalStreamFlush(const std::vector<int32_t> &in_streamIds,
					       int32_t in_streamConfigCounter) override;

private:
	/* libcamera请求完成回调（运行于CameraManager线程）。 */
	void onRequestCompleted(libcamera::Request *req);
	struct Pending;
	/* 按契约上报单帧ERROR_REQUEST并归还ERROR状态缓冲（仅在完成回调中调用以保证帧序）。 */
	void reportRequestError(const Pending &p);
	/* 以下两函数要求调用者持有mutex_。 */
	void flashRequestDone(const Pending &p);
	void returnToPool(std::unique_ptr<libcamera::Request> r);

	/*
	 * 获取指定流bufferId对应的gralloc句柄（带缓存）。
	 * 按StreamBuffer.aidl契约，同一bufferId仅首次传输有效句柄，后续请求buffer字段为空，
	 * HAL须自行维护映射表。
	 */
	buffer_handle_t getBuffer(
		const aidl::android::hardware::camera::device::StreamBuffer &sb);
	/* 按cachesToRemove释放缓存句柄；会话关闭时释放全部缓存。 */
	void dropCaches(const std::vector<
			aidl::android::hardware::camera::device::BufferCache> &caches);
	void dropAllCaches();

	/*
	 * libcamera输出帧：qcom-ife管线产出全范围BT.601 NV12，data为Y平面、uv为交错CbCr平面，
	 * 行宽均为stride字节，尺寸w×h。
	 */
	struct SrcFrame {
		const uint8_t *data = nullptr;
		const uint8_t *uv = nullptr;
		int stride = 0;
		int w = 0, h = 0;
		/*
		 * IFE变焦（ScalerCrop）信息：win为请求区域在当前画面中的像素坐标（由元数据实际显示矩形
		 * 换算，可超出边界；hasWin为false时按全视场居中）；view为当前画面在ScalerCropMaximum中的
		 * 比例范围(x0, y0, x1, y1)，供对焦换算AF区域。
		 */
		bool hasWin = false;
		double win[4] = {};
		float view[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
	};
	/*
	 * 交付路径跨帧复用的暂存区（避免每帧mmap重新分配触发缺页）；
	 * 完成回调线程使用scratch_，JPEG工作线程持有独立副本。
	 */
	struct Scratch {
		std::vector<uint8_t> scale;    /* toJ420()缩放后的NV12 */
		std::vector<uint8_t> half[2];  /* scaleNv12()分级减半暂存 */
		std::vector<uint16_t> sharpen; /* sharpenLuma()行缓冲 */
		std::vector<uint8_t> blurSrc;  /* boxBlur()源副本 */
		std::vector<uint16_t> blurCols;
	};
	/*
	 * 静态拍照逐帧参数快照（在完成回调中采集）：裁剪区域、锐化、EXIF与缩略图配置，
	 * 随StillJob传递至工作线程，避免编码期间读取易变成员。
	 */
	struct StillParams {
		int32_t crop[4] = {};
		SharpenParams sharpen;
		ExifInfo exif;                     /* 尺寸与缩略图由exifApp1()补填 */
		int32_t thumbW = 0, thumbH = 0;    /* 旋转前请求的缩略图尺寸；0表示不生成 */
		int thumbQuality = 85;
		int32_t thumbMade[2] = { -1, -1 }; /* 旋转后实际生成的缩略图尺寸 */
	};

	/* 将源帧按目标流宽高比裁剪、缩放并交付至gralloc缓冲；shared表示同帧存在另一同尺寸流。 */
	bool deliver(const SrcFrame &src, buffer_handle_t dst,
		     int32_t dstW, int32_t dstH, int chromaBlur, bool shared);
	/* 将源帧渲染为指定输出尺寸的NV12缓存（同帧同尺寸仅执行一次裁剪、缩放、降噪与锐化）；失败返回nullptr。 */
	const uint8_t *renderNv12(const SrcFrame &src, int32_t dstW, int32_t dstH, int chromaBlur);
	/* 按dstW×dstH宽高比裁剪缩放为全范围4:2:0平面（J420），返回libyuv状态码（0为成功）。 */
	int toJ420(const SrcFrame &src, const int32_t crop[4], int32_t dstW, int32_t dstH,
		   uint8_t *dy, int ys, uint8_t *du, uint8_t *dv, int cs, Scratch &s) const;
	/* 同上，直接输出半平面NV12（仅裁剪与必要缩放，不做色度拆平面）。 */
	int toNv12(const SrcFrame &src, int32_t dstW, int32_t dstH,
		   uint8_t *dy, int ys, uint8_t *duv, int cs) const;
	/* NV12缩放至目标尺寸，缩小倍率超过2倍时分级减半。 */
	int scaleNv12(const uint8_t *sy, int ss, const uint8_t *suv, int suvs, int sw, int sh,
		      uint8_t *dy, int ds, uint8_t *duv, int duvs, int dw, int dh, Scratch &s) const;
	/* Centre crop of the source frame with the aspect ratio of dstW x dstH,
	 * even-aligned. */
	struct Crop {
		int x, y, w, h;
	};
	Crop cropFor(const SrcFrame &src, int32_t dstW, int32_t dstH) const;
	/* 按调用方指定的视场裁剪区域（SCALER_CROP_REGION）计算源帧裁剪矩形 */
	Crop cropIn(const SrcFrame &src, const int32_t region[4], int32_t dstW, int32_t dstH) const;
	/*
	 * JPEG编码交付：NV12裁剪、缩放并按顺时针jpegOrientation旋转为J420，直接以YCbCr原始数据
	 * 经libjpeg写入BLOB缓冲（90/270度时实际JPEG宽高互换）。仅读取配置期固定成员，可于工作线程调用。
	 */
	bool deliverJpeg(const SrcFrame &src, buffer_handle_t dst,
			 int32_t dstW, int32_t dstH, int32_t blobSize,
			 int quality, int32_t jpegOrientation, StillParams &sp, Scratch &s);

	/*
	 * 闪光灯控制：PM8350C闪光模块仅提供torch模式（/sys/class/leds/white:flash/brightness），
	 * 无硬件strobe同步。预闪触发时点亮LED以供AGC适应灯光，经firedPending_计数确保所有点亮请求
	 * 均完成后再熄灭，避免后续紧跟的预览请求在拍照曝光前提前灭灯。
	 */
	void setLed(bool on);
	void parseFlashControls(const std::vector<uint8_t> &settings, uint8_t *trigger,
				uint8_t *intent);
	static constexpr int kDarkLuma = 50;          /* AUTO闪光暗光判据之一（0..255采样均值） */
	static constexpr double kDarkGain = 4.0;      /* AUTO闪光暗光判据之二（libcamera模拟增益≥4x） */
	/* 预闪收敛窗口：至少等待kPrecaptureMin帧且亮度连续2帧稳定，上限kPrecaptureMax帧以供AGC适应。 */
	static constexpr int kPrecaptureMin = 8;
	static constexpr int kPrecaptureMax = 15;
	static constexpr int kLumaStableDelta = 8;
	std::string flashLed_;          /* 空表示无闪光灯 */
	std::string ledMax_ = "255";    /* max_brightness文本值 */
	bool ledOn_ = false;
	uint8_t aeMode_ = ANDROID_CONTROL_AE_MODE_ON;   /* 粘滞设置：请求缺省时沿用上一帧 */
	uint8_t flashMode_ = ANDROID_FLASH_MODE_OFF;
	bool flashArmed_ = false;       /* 预闪触发至静态拍照完成期间维持点亮 */
	bool precaptureActive_ = false; /* 预闪进行中（上报AE_STATE_PRECAPTURE） */
	bool precaptureLocked_ = false; /* 预拍触发时AE已锁定，维持LOCKED状态 */
	int precaptureFrames_ = 0;
	int lumaStable_ = 0;            /* 连续帧间亮度变化小于kLumaStableDelta的帧数 */
	int firedPending_ = 0;          /* 在途的点亮闪光灯请求计数 */
	int lastLuma_ = 128;            /* 上一帧采样平均亮度 */
	double lastGain_ = 1.0;         /* 上一帧libcamera上报模拟增益 */
	int32_t lastExposureUs_ = 0;

	/*
	 * 预览与录像色度降噪（IFE不含降噪）：对1/4分辨率U/V平面做盒式模糊以抑制彩噪，
	 * 模拟增益低于kDenoiseGain时不处理。静态照片降噪见deliverJpeg()。
	 */
	static constexpr double kDenoiseGain = 2.0;
	/* 盒式模糊：h行、每行n字节、行距stride字节；step为同通道步长（独立平面1，NV12 CbCr为2）。 */
	static void boxBlur(uint8_t *p, int n, int h, int stride, int step, int radius, Scratch &s);
	int chromaBlurRadius() const;   /* 0表示不模糊 */
	std::function<void()> onClosed_;

	/* 完成回调线程暂存区（见Scratch） */
	mutable std::vector<uint8_t> planeScratch_;   /* 写入目标前的J420或CbCr暂存 */
	mutable Scratch scratch_;
	struct RenderedNv12 {
		uint64_t frame = 0;     /* 所属renderFrame_序号，0表示无效 */
		int32_t w = 0, h = 0;
		int blur = 0;
		bool sharpened = false;
		std::vector<uint8_t> data;
	};
	RenderedNv12 rendered_[2];
	uint64_t renderFrame_ = 0;
	/* 本帧亮度锐化参数（由请求EDGE_MODE与增益决定，见Sharpen.h），仅在完成回调线程使用。 */
	SharpenParams sharpen_;
	std::vector<uint8_t> lumaScratch_;

	/*
	 * libcamera帧缓冲mmap缓存（按dmabuf fd索引），首次访问时映射并保留至缓冲释放，
	 * 避免每帧重复映射20MB全尺寸缓冲。完成回调读帧时持有frameMapMutex_。
	 *
	 * 锁顺序约束：完成回调先持frameMapMutex_再持mutex_；close()/configureStreams()持mutex_
	 * 调用unmapFrames()。为避免死锁，unmapFrames()仅可在cam_->stop()返回后调用（stop()在
	 * CameraManager线程同步排空所有完成回调）。
	 */
	std::map<int, std::pair<void *, size_t>> frameMaps_;
	std::mutex frameMapMutex_;
	/* 调用方须持有frameMapMutex_；mmap()失败返回nullptr */
	const uint8_t *mapFrame(int fd, size_t len);
	void unmapFrames();

	/*
	 * 自动对焦（仅后摄）：lens_由本会话独占管理供电，af_内置独立锁供请求线程与完成回调线程访问。
	 * 关闭时须先执行af_.attach(nullptr)再关闭lens_，防止回调写入已关闭的fd。
	 */
	AutoFocus af_;
	std::unique_ptr<Lens> lens_;

	std::shared_ptr<libcamera::Camera> cam_;
	SensorFacts facts_;
	std::shared_ptr<aidl::android::hardware::camera::device::ICameraDeviceCallback> cb_;

	std::mutex mutex_;
	std::condition_variable drainCv_;
	/* freeRequests_或fullFree_有空位时唤醒processCaptureRequest，防止请求池短暂耗尽导致拒绝请求。 */
	std::condition_variable freeCv_;
	bool streaming_ = false;
	bool closed_ = false;

	/*
	 * 双路输出异步JPEG编码：13MP全尺寸照片（FULL流）叠加降噪与锐化需0.1–0.2s，若在完成回调
	 * 线程同步编码会阻塞请求归还导致预览卡顿。完成回调立即交付预览与结果元数据并归还请求，
	 * FULL缓冲记入fullHeld_交由工作线程编码，完成后另发仅含JPEG缓冲的CaptureResult并归还FULL。
	 * 所有双路JPEG请求（含错误帧）均经stillJobs_顺序交付以保证单流帧号单调递增。
	 * stillInFlight_/fullHeld_受mutex_保护，任务队列受stillMutex_保护；configureStreams()/close()
	 * 须先经waitStillJobs()等待在途任务完毕后再解除映射与释放缓冲。单路输出时仍在回调同步编码。
	 */
	struct StillJob {
		SrcFrame src;                               /* FULL画面（映射于frameMaps_） */
		libcamera::FrameBuffer *fullBuf = nullptr;
		int fullFd = -1;
		int32_t frameNumber = 0;
		int32_t streamId = -1;
		int64_t bufferId = 0;
		buffer_handle_t handle = nullptr;           /* 来自bufferCache_，不拥有所有权 */
		int32_t width = 0, height = 0, blobSize = 0;
		int quality = 90;
		int32_t orientation = 0;
		StillParams params;
		bool requestError = false;  /* 整帧ERROR_REQUEST标记：仅按帧序归还ERROR状态JPEG缓冲 */
	};
	void stillWorker();
	/*
	 * ICameraDeviceCallback::processCaptureResult不允许并发调用，完成回调与JPEG工作线程
	 * 统一经此串行发送；resultMutex_为叶子锁，持有期间不获取其他锁。
	 */
	void sendResults(std::vector<aidl::android::hardware::camera::device::CaptureResult> &results);
	std::mutex resultMutex_;
	/* 调用方须持有mutex_（lk），阻塞至无在途JPEG任务 */
	void waitStillJobs(std::unique_lock<std::mutex> &lk);
	std::thread stillThread_;
	std::mutex stillMutex_;
	std::condition_variable stillCv_;
	std::deque<StillJob> stillJobs_;
	bool stillStop_ = false;
	int stillInFlight_ = 0;
	std::set<libcamera::FrameBuffer *> fullHeld_;

	std::unique_ptr<libcamera::CameraConfiguration> config_;
	std::unique_ptr<libcamera::FrameBufferAllocator> allocator_;
	/* 预览、录像、YUV流与对焦所用的NV12流（双路输出时为显示路径） */
	libcamera::Stream *stream_ = nullptr;
	/*
	 * 双路输出时的全尺寸FULL流（单路时为空，见configureStreams()）：仅带JPEG或变焦需从FULL
	 * 裁出的请求（Pending::previewFromFull）挂载其缓冲，其余帧不写全尺寸输出。
	 */
	libcamera::Stream *fullStream_ = nullptr;
	int32_t fullWidth_ = 0, fullHeight_ = 0, fullStride_ = 0;
	/*
	 * 双路输出且管线支持ScalerCrop时启用IFE硬件变焦：显示路径由IFE裁剪缩放（超出硬件上限
	 * 部分再由CPU放大），FULL保持全视场供照片裁剪；scalerCropMax_用于视场到像素阵列坐标换算。
	 */
	bool ifeZoom_ = false;
	bool zoomMetaWarned_ = false;   /* 元数据缺失ScalerCrop的警告仅输出一次 */
	libcamera::Rectangle scalerCropMax_;
	/* 将视场坐标裁剪区域（SCALER_CROP_REGION）换算为像素阵列坐标ScalerCrop */
	libcamera::Rectangle scalerCropFor(const int32_t crop[4]) const;
	/* Full-size RAW stream for phase detection (rear camera in full-size mode). */
	libcamera::Stream *rawStream_ = nullptr;
	bool rawForPhase_ = false;
	/* 管线支持AfWindows时记录的像素阵列视场（ScalerCropMaximum），用于换算硬件对焦统计窗口。 */
	std::optional<libcamera::Rectangle> afFov_;
	unsigned int rawStride_ = 0;
	int32_t rawWidth_ = 0, rawHeight_ = 0;

	/* 已配置的Android流列表；libcamera产出1路（或双路含FULL）NV12，经libyuv分发至各流。 */
	struct HalStreamInfo {
		int32_t id = -1;
		int32_t width = 0, height = 0;
		bool isBlob = false;        /* JPEG流 */
		int32_t blobSize = 0;       /* Stream::bufferSize */
	};
	std::vector<HalStreamInfo> halStreams_;
	/* stream_尺寸与行宽（单路为hwIspFrameSize()，双路为显示路径）。 */
	int32_t srcWidth_ = 0, srcHeight_ = 0;
	int32_t srcStride_ = 0;
	/* DMA_BUF_IOCTL_SYNC失败告警仅打印一次。 */
	bool syncWarned_ = false;

	/* 空闲libcamera请求池。 */
	std::deque<std::unique_ptr<libcamera::Request>> freeRequests_;
	/* 当前configureStreams()创建的Request集合，用于过滤重配置后迟到的旧代Request。 */
	std::set<libcamera::Request *> configRequests_;
	/*
	 * 每个Request固定绑定的缓冲（显示/单路流与RAW）；FULL缓冲由fullFree_按需挂载并归还。
	 */
	std::map<libcamera::Request *, std::vector<std::pair<libcamera::Stream *, libcamera::FrameBuffer *>>>
		reqBuffers_;
	std::vector<libcamera::FrameBuffer *> fullFree_;
	/* 请求池短暂为空时processCaptureRequest最大等待时长（ms）。 */
	static constexpr int kPoolWaitMs = 1000;
	/* 上一帧非空请求设置（经stripTriggers()清除一次性触发），供后续空设置请求沿用。 */
	std::vector<uint8_t> lastSettings_;
	/* 上一帧上报的AF状态（仅用于状态跳变日志）。 */
	uint8_t lastAfState_ = 0xff;
	/*
	 * 在途请求映射（libcamera Request* -> Android帧号与已导入缓冲句柄）：
	 * - Request::cookie_为构造期常量且Request复用于多帧，故以指针作键；
	 * - AIDL StreamBuffer含不可拷贝的ScopedFileDescriptor，故收请求时即导入并缓存句柄。
	 */
	struct PendingBuffer {
		int32_t streamId = -1;
		int64_t bufferId = 0;
		buffer_handle_t handle = nullptr;   /* 来自bufferCache_，不拥有所有权 */
		int32_t width = 0, height = 0;
		bool isBlob = false;
		int32_t blobSize = 0;
	};
	struct Pending {
		int32_t frameNumber = 0;
		std::vector<PendingBuffer> buffers;
		std::vector<uint8_t> settings;
		/* 闪光灯与3A状态记录 */
		bool flashFired = false;
		bool endsFlash = false;
		uint8_t aeState = ANDROID_CONTROL_AE_STATE_CONVERGED;
		uint8_t awbState = ANDROID_CONTROL_AWB_STATE_CONVERGED;
		uint8_t aeMode = ANDROID_CONTROL_AE_MODE_ON;
		uint8_t flashMode = ANDROID_FLASH_MODE_OFF;
		int32_t evSteps = 0;    /* 本请求曝光补偿步数（步进1/kEvStepsPerStop EV） */
		bool sentGains = false; /* 本请求向libcamera下发了手动ColourGains */
		bool ccModeFast = false; /* 请求的TRANSFORM_MATRIX因AWB开启被忽略，结果报FAST */
		/* 数码变焦实际裁剪区域（有效阵列坐标） */
		int32_t crop[4] = {};
		/* 双路输出且无IFE变焦时，变焦裁剪小于非JPEG流尺寸，需挂FULL供非JPEG流降采样。 */
		bool previewFromFull = false;
	};
	std::map<libcamera::Request *, Pending> pending_;
	/* 当前交付帧的裁剪区域（供cropFor()使用）；w为0表示全画面 */
	int32_t cropRegion_[4] = {};
	std::string exifMake_, exifModel_;
	/* 生成JPEG的EXIF APP1载荷（thumb为缩略图BGRA像素），实际生成的缩略图尺寸写入sp.thumbMade。 */
	static std::vector<uint8_t> exifApp1(StillParams &sp, int32_t outW, int32_t outH,
					     bool rotated, const std::vector<uint8_t> &thumb,
					     int32_t tw, int32_t th);
	/* 计算旋转rotation度后的缩略图尺寸（0x0表示无缩略图） */
	static void thumbnailSize(const StillParams &sp, int32_t rotation, int32_t *tw,
				  int32_t *th);
	/* 应用是否指定了AF区域（未指定时默认区域随变焦更新） */
	bool afAppRegion_ = false;
	/* 应用最后指定的AF区域（视场坐标x0, y0, x1, y1），每请求与裁剪区域求交 */
	int32_t afAppRect_[4] = {};

	/*
	 * AE/AWB锁定与曝光补偿（受mutex_保护）：
	 * AE锁定切至手动曝光/增益并显式下发锁定时测得值（lockedExposureUs_/lockedGain_），
	 * 以便锁定期间继续响应曝光补偿缩放；AWB锁定显式下发锁定增益（libcamera手动AWB默认从单位增益起）。
	 */
	void apply3aControls(Pending &p, libcamera::ControlList &ctrls);
	bool aeLocked_ = false;
	int32_t lockEvSteps_ = 0;
	int32_t lockedExposureUs_ = 0;
	double lockedGain_ = 0.0;
	/* 上一完成帧对应的曝光补偿步数（其上报曝光在该补偿下测得） */
	int32_t lastEvSteps_ = 0;
	/*
	 * AE搜索状态跟踪：aeSearchFrom_为开始上报SEARCHING的首帧号（-1表示空闲），
	 * aeSearchLast_为最近一次参数变更帧号，收敛判据见onRequestCompleted()。
	 */
	int32_t aeSearchFrom_ = -1;
	int32_t aeSearchLast_ = -1;
	double lastAeProduct_ = 0.0;    /* 上一完成帧的曝光(us)×模拟增益 */
	int aeSteady_ = 0;              /* 连续帧间曝光×增益相对变化小于kAeSteadyRel的帧数 */
	static constexpr double kAeSteadyRel = 0.02;
	static constexpr int kAeSteadyFrames = 3;
	static constexpr int kAeSearchMinFrames = 8;
	static constexpr int kAeSearchMaxFrames = 45;
	int32_t reqEvSteps_ = 0;        /* 上一请求的曝光补偿步数 */
	bool reqAutoAe_ = true;         /* 上一请求AE处于自动状态（未锁定且非手动曝光） */
	bool awbLocked_ = false;
	std::array<float, 2> lockedColourGains_{};
	std::optional<std::array<float, 2>> lastColourGains_;
	/*
	 * 锁定色温，随手动增益一并下发：libipa CCM在非自动AWB下仅依据ColourTemperature更新，
	 * 不下发会回退至默认5000K或上次预设；AWB同时收到ColourGains时忽略色温。
	 */
	int32_t lockedColourTemp_ = 0;
	int32_t lastColourTemp_ = 0;
	/* 当前配置支持的曝光时间（微秒）与模拟增益范围 */
	int32_t expMinUs_ = 0, expMaxUs_ = 0;
	float gainMin_ = 1.0f, gainMax_ = 1.0f;

	/* (streamId, bufferId)到已导入gralloc句柄的缓存映射（见getBuffer()）。 */
	std::map<std::pair<int32_t, int64_t>, buffer_handle_t> bufferCache_;

	using MetadataQueue = ::android::AidlMessageQueue<
		int8_t, ::aidl::android::hardware::common::fmq::SynchronizedReadWrite>;
	std::shared_ptr<MetadataQueue> requestQueue_;
	std::shared_ptr<MetadataQueue> resultQueue_;
};

} /* namespace gaokun3 */
