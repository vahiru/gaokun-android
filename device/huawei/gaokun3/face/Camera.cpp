// SPDX-License-Identifier: Apache-2.0
#include "Camera.h"

#include <android-base/logging.h>
#include <camera/NdkCameraDevice.h>
#include <camera/NdkCameraManager.h>
#include <camera/NdkCameraMetadata.h>
#include <media/NdkImage.h>
#include <media/NdkImageReader.h>

#include <chrono>
#include <cstring>

namespace gaokun3::face {
namespace {

void deviceDisconnected(void* ctx, ACameraDevice*) {
    static_cast<Camera*>(ctx)->onDeviceError(-1);
}
void deviceError(void* ctx, ACameraDevice*, int error) {
    static_cast<Camera*>(ctx)->onDeviceError(error);
}
void imageAvailable(void* ctx, AImageReader* reader) {
    static_cast<Camera*>(ctx)->onImage(reader);
}
void sessionNoop(void*, ACameraCaptureSession*) {}
void sessionClosed(void* ctx, ACameraCaptureSession*) {
    static_cast<Camera*>(ctx)->onSessionClosed();
}

// 平面复制到YuvFrame：U、V保持原有的像素步长（交错存放时为2）。
bool copyImage(AImage* image, YuvFrame* f) {
    int32_t w = 0, h = 0, yStride = 0, uvStride = 0, uvPixel = 0;
    uint8_t *y = nullptr, *u = nullptr, *v = nullptr;
    int yLen = 0, uLen = 0, vLen = 0;
    int64_t ts = 0;
    if (AImage_getWidth(image, &w) != AMEDIA_OK || AImage_getHeight(image, &h) != AMEDIA_OK ||
        AImage_getPlaneRowStride(image, 0, &yStride) != AMEDIA_OK ||
        AImage_getPlaneRowStride(image, 1, &uvStride) != AMEDIA_OK ||
        AImage_getPlanePixelStride(image, 1, &uvPixel) != AMEDIA_OK ||
        AImage_getPlaneData(image, 0, &y, &yLen) != AMEDIA_OK ||
        AImage_getPlaneData(image, 1, &u, &uLen) != AMEDIA_OK ||
        AImage_getPlaneData(image, 2, &v, &vLen) != AMEDIA_OK)
        return false;
    // 采样（Vision.cpp的rgbAt）读到的范围须在平面之内：亮度h行w列，色度按(w+1)/2 x (h+1)/2取样。
    if (w <= 0 || h <= 0 || yStride < w || uvStride <= 0 || uvPixel <= 0) return false;
    const int64_t cw = (w + 1) / 2, ch = (h + 1) / 2;
    const int64_t uvNeed = int64_t(uvStride) * (ch - 1) + (cw - 1) * uvPixel + 1;
    if (yLen < int64_t(yStride) * (h - 1) + w || uLen < uvNeed || vLen < uvNeed) return false;
    AImage_getTimestamp(image, &ts);
    f->width = w, f->height = h, f->yStride = yStride, f->uvStride = uvStride, f->uvPixelStride = uvPixel;
    f->y.assign(y, y + yLen);
    f->u.assign(u, u + uLen);
    f->v.assign(v, v + vLen);
    f->timestampNs = ts;
    return true;
}

}  // namespace

std::string Camera::frontCameraId(std::string* err) {
    ACameraIdList* ids = nullptr;
    if (ACameraManager_getCameraIdList(manager_, &ids) != ACAMERA_OK || !ids) {
        *err = "camera id list unavailable";
        return {};
    }
    std::string found;
    for (int i = 0; i < ids->numCameras && found.empty(); i++) {
        ACameraMetadata* meta = nullptr;
        if (ACameraManager_getCameraCharacteristics(manager_, ids->cameraIds[i], &meta) != ACAMERA_OK) continue;
        ACameraMetadata_const_entry e{};
        if (ACameraMetadata_getConstEntry(meta, ACAMERA_LENS_FACING, &e) == ACAMERA_OK && e.count &&
            e.data.u8[0] == ACAMERA_LENS_FACING_FRONT)
            found = ids->cameraIds[i];
        ACameraMetadata_free(meta);
    }
    ACameraManager_deleteCameraIdList(ids);
    if (found.empty()) *err = "no front camera";
    return found;
}

bool Camera::start(std::string* err) {
    stop();
    {
        std::lock_guard lock(mutex_);
        failed_ = false;
        consumed_ = sequence_;
    }
    manager_ = ACameraManager_create();
    if (!manager_) { *err = "ACameraManager_create"; return false; }
    const std::string id = frontCameraId(err);
    if (id.empty()) { stop(); return false; }
    ACameraDevice_StateCallbacks dcb{};
    dcb.context = this;
    dcb.onDisconnected = deviceDisconnected;
    dcb.onError = deviceError;
    camera_status_t s = ACameraManager_openCamera(manager_, id.c_str(), &dcb, &device_);
    if (s != ACAMERA_OK) { *err = "openCamera " + id + ": " + std::to_string(s); stop(); return false; }
    if (AImageReader_new(kWidth, kHeight, AIMAGE_FORMAT_YUV_420_888, 3, &reader_) != AMEDIA_OK) {
        *err = "AImageReader_new"; stop(); return false;
    }
    AImageReader_ImageListener listener{};
    listener.context = this;
    listener.onImageAvailable = imageAvailable;
    AImageReader_setImageListener(reader_, &listener);
    ANativeWindow* window = nullptr;
    if (AImageReader_getWindow(reader_, &window) != AMEDIA_OK || !window) {
        *err = "AImageReader_getWindow"; stop(); return false;
    }
    if (ACaptureSessionOutputContainer_create(&outputs_) != ACAMERA_OK ||
        ACaptureSessionOutput_create(window, &output_) != ACAMERA_OK ||
        ACaptureSessionOutputContainer_add(outputs_, output_) != ACAMERA_OK ||
        ACameraOutputTarget_create(window, &target_) != ACAMERA_OK ||
        ACameraDevice_createCaptureRequest(device_, TEMPLATE_PREVIEW, &request_) != ACAMERA_OK ||
        ACaptureRequest_addTarget(request_, target_) != ACAMERA_OK) {
        *err = "capture request setup"; stop(); return false;
    }
    // 暗处允许降到15 fps换取更长的曝光（前摄支持[15, 30]与[30, 30]）。
    const int32_t fps[2] = {15, 30};
    ACaptureRequest_setEntry_i32(request_, ACAMERA_CONTROL_AE_TARGET_FPS_RANGE, 2, fps);
    ACameraCaptureSession_stateCallbacks scb{};
    scb.context = this;
    scb.onClosed = sessionClosed;
    scb.onReady = sessionNoop;
    scb.onActive = sessionNoop;
    s = ACameraDevice_createCaptureSession(device_, outputs_, &scb, &session_);
    if (s != ACAMERA_OK) { session_ = nullptr; *err = "createCaptureSession: " + std::to_string(s); stop(); return false; }
    s = ACameraCaptureSession_setRepeatingRequest(session_, nullptr, 1, &request_, nullptr);
    if (s != ACAMERA_OK) { *err = "setRepeatingRequest: " + std::to_string(s); stop(); return false; }
    return true;
}

void Camera::stop() {
    // 关设备前先让会话完全结束：ACameraDevice_close持有设备锁同步调用cameraserver的disconnect，
    // 而还在途的每帧回调（onCaptureStarted等）也要这把锁；同一对象的回调串行投递，堵住后
    // disconnect永远等不到在途请求结束（实测死锁，相机一直不释放）。因此先停止重复请求、放弃在途
    // 采集、关闭会话，等onClosed（此时已没有在途请求），再关设备。
    if (session_) {
        {
            std::lock_guard lock(mutex_);
            sessionClosed_ = false;
        }
        ACameraCaptureSession_stopRepeating(session_);
        ACameraCaptureSession_abortCaptures(session_);
        ACameraCaptureSession_close(session_);
        std::unique_lock lock(mutex_);
        if (!cv_.wait_for(lock, std::chrono::seconds(2), [this] { return sessionClosed_; }))
            LOG(WARNING) << "Face camera session did not report closed within 2 s";
        session_ = nullptr;
    }
    if (device_) { ACameraDevice_close(device_); device_ = nullptr; }
    if (request_) { ACaptureRequest_free(request_); request_ = nullptr; }
    if (target_) { ACameraOutputTarget_free(target_); target_ = nullptr; }
    if (outputs_) { ACaptureSessionOutputContainer_free(outputs_); outputs_ = nullptr; }
    if (output_) { ACaptureSessionOutput_free(output_); output_ = nullptr; }
    // 设备关闭之后再释放reader：此后不会再有回调进来。
    if (reader_) { AImageReader_delete(reader_); reader_ = nullptr; }
    if (manager_) { ACameraManager_delete(manager_); manager_ = nullptr; }
}

void Camera::onImage(AImageReader* reader) {
    AImage* image = nullptr;
    if (AImageReader_acquireLatestImage(reader, &image) != AMEDIA_OK || !image) return;
    YuvFrame f;
    const bool ok = copyImage(image, &f);
    AImage_delete(image);
    if (!ok) return;
    {
        std::lock_guard lock(mutex_);
        latest_ = std::move(f);
        sequence_++;
    }
    cv_.notify_all();
}

void Camera::onDeviceError(int error) {
    LOG(WARNING) << "Face camera " << (error < 0 ? "disconnected" : "error " + std::to_string(error));
    {
        std::lock_guard lock(mutex_);
        failed_ = true;
    }
    cv_.notify_all();
}

void Camera::onSessionClosed() {
    {
        std::lock_guard lock(mutex_);
        sessionClosed_ = true;
    }
    cv_.notify_all();
}

bool Camera::next(YuvFrame* out, int timeoutMs) {
    std::unique_lock lock(mutex_);
    if (!cv_.wait_for(lock, std::chrono::milliseconds(timeoutMs),
                      [this] { return failed_ || sequence_ != consumed_; }) ||
        failed_)
        return false;
    consumed_ = sequence_;
    *out = latest_;
    return true;
}

bool Camera::failed() {
    std::lock_guard lock(mutex_);
    return failed_;
}

}  // namespace gaokun3::face
