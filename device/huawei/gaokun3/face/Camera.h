// SPDX-License-Identifier: Apache-2.0
// 前置相机取帧：vendor版NDK相机（libcamera2ndk_vendor）经cameraserver打开前摄，
// AImageReader输出640x480的YUV_420_888，只保留最新的一帧。每次认证或录入时打开，结束即关闭。
#pragma once
#include "Vision.h"

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>

struct ACameraManager;
struct ACameraDevice;
struct ACameraCaptureSession;
struct ACaptureRequest;
struct ACaptureSessionOutputContainer;
struct ACaptureSessionOutput;
struct ACameraOutputTarget;
struct AImageReader;
struct AImage;

namespace gaokun3::face {

class Camera {
  public:
    static constexpr int kWidth = 640, kHeight = 480;
    Camera() = default;
    ~Camera() { stop(); }
    Camera(const Camera&) = delete;
    Camera& operator=(const Camera&) = delete;

    // 打开前摄并开始连续取帧。失败时返回false并给出原因（相机被占用、隐私开关已开启等）。
    bool start(std::string* err);
    void stop();
    bool running() const { return session_ != nullptr; }
    // 等待比上次取到的更新的一帧，最多timeoutMs毫秒。
    bool next(YuvFrame* out, int timeoutMs);
    // 相机在运行中被断开或出错（例如被优先级更高的应用抢占）。
    bool failed();

    // NDK回调入口
    void onImage(AImageReader* reader);
    void onDeviceError(int error);
    void onSessionClosed();

  private:
    std::string frontCameraId(std::string* err);

    ACameraManager* manager_ = nullptr;
    ACameraDevice* device_ = nullptr;
    AImageReader* reader_ = nullptr;
    ACaptureSessionOutputContainer* outputs_ = nullptr;
    ACaptureSessionOutput* output_ = nullptr;
    ACameraOutputTarget* target_ = nullptr;
    ACaptureRequest* request_ = nullptr;
    ACameraCaptureSession* session_ = nullptr;

    std::mutex mutex_;
    std::condition_variable cv_;
    YuvFrame latest_;
    uint64_t sequence_ = 0, consumed_ = 0;
    bool failed_ = false;
    bool sessionClosed_ = false;
};

}  // namespace gaokun3::face
