// SPDX-License-Identifier: Apache-2.0
#include "Transport.h"
#include "gaokun3_fpcmd.h"
#include <android-base/logging.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <linux/gpio.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <thread>
#include <chrono>
#include <algorithm>
#include <climits>
#include <ctime>
#include <unistd.h>
namespace gaokun3 {
using namespace std::chrono_literals;
// The Goodix fixed pattern follows temperature: retake the no-finger frame
// this often while no finger is present. Not at lift-off: a frame taken just
// after the finger leaves still carries its trace, and decodeGoodix() would
// then take the same finger's ridges out of the next capture.
constexpr int64_t kBaseRefreshMs = 60000;
// Try again this soon after a rejected candidate (a finger close to the key),
// and after a session's first frame, which nothing could be checked against.
constexpr int64_t kBaseRetryMs = 5000;
// Candidates rejected this many times over this long mean the base itself is
// off (drift), not the candidates: take the latest one.
constexpr unsigned kBaseMaxRejects = 3;
constexpr int64_t kBaseRejectSpanMs = 10000;
// A finger leaves its trace on the key for a while after it lifts. After a
// finger seen by this transport, a base (also a session's first, or one that
// fell due during the press) waits until the key has been clear this long.
// Presses before the session went unseen; a session's first base is checked
// again kBaseRetryMs later, and a lighter candidate replaces one with a trace.
constexpr int64_t kBaseSettleMs = 2000;

static int64_t boottimeMs() {
    timespec t{};
    clock_gettime(CLOCK_BOOTTIME,&t);
    return int64_t(t.tv_sec)*1000 + t.tv_nsec/1000000;
}
// poll()的超时不计挂起的时间，等待的截止时刻也不计。
static int64_t monotonicMs() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC,&t);
    return int64_t(t.tv_sec)*1000 + t.tv_nsec/1000000;
}
static void samples(const std::vector<uint8_t>& raw, std::vector<uint16_t>* out) {
    out->resize(raw.size()/2);
    for (size_t i = 0; i < out->size(); ++i) (*out)[i] = raw[2*i] | raw[2*i+1] << 8;
}

Transport::~Transport() { stop(); if (fd_ >= 0) close(fd_); }
const SensorProfile* Transport::detect() {
    int chip = open("/dev/gpiochip4", O_RDONLY | O_CLOEXEC);
    if (chip < 0) { PLOG(ERROR) << "Fingerprint strap GPIO chip unavailable"; return nullptr; }
    gpiochip_info info{};
    gpio_v2_line_request req{};
    bool ok = ioctl(chip,GPIO_GET_CHIPINFO_IOCTL,&info) == 0 &&
              !strcmp(info.label,"f100000.pinctrl") && info.lines == 230;
    // Straps are read as inputs, bias left as the firmware set it.
    req.offsets[0] = 61; req.offsets[1] = 62; req.num_lines = 2;
    strcpy(req.consumer,"gaokun3-fingerprint-strap");
    req.config.flags = GPIO_V2_LINE_FLAG_INPUT;
    if (ok) ok = ioctl(chip,GPIO_V2_GET_LINE_IOCTL,&req) == 0;
    close(chip);
    gpio_v2_line_values values{}; values.mask = 3;
    if (ok) {
        ok = ioctl(req.fd,GPIO_V2_LINE_GET_VALUES_IOCTL,&values) == 0;
        close(req.fd);
    }
    if (!ok) { PLOG(ERROR) << "Fingerprint strap read failed"; return nullptr; }
    const bool g61 = values.bits & 1, g62 = values.bits & 2;
    const SensorProfile* profile = profileFromStraps(g61,g62);
    LOG(INFO) << "Fingerprint straps GPIO61/62 " << g61 << "/" << g62 << ": "
              << (profile ? profile->name : "no sensor");
    return profile;
}
bool Transport::reset() {
    int chip = open("/dev/gpiochip4", O_RDONLY | O_CLOEXEC);
    if (chip < 0) return false;
    gpiochip_info info{};
    gpio_v2_line_request req{};
    bool ok = ioctl(chip,GPIO_GET_CHIPINFO_IOCTL,&info) == 0 &&
              !strcmp(info.label,"f100000.pinctrl") && info.lines == 230;
    req.offsets[0] = 185; req.num_lines = 1;
    strcpy(req.consumer,"gaokun3-fingerprint");
    req.config.flags = GPIO_V2_LINE_FLAG_OUTPUT | GPIO_V2_LINE_FLAG_BIAS_PULL_UP;
    req.config.num_attrs = 1;
    req.config.attrs[0].attr.id = GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
    req.config.attrs[0].attr.values = 1;
    req.config.attrs[0].mask = 1;
    if (ok) ok = ioctl(chip,GPIO_V2_GET_LINE_IOCTL,&req) == 0;
    close(chip);
    if (!ok) return false;
    gpioFd_ = req.fd;
    gpio_v2_line_values readback{}; readback.mask = 1;
    if (ioctl(gpioFd_,GPIO_V2_LINE_GET_VALUES_IOCTL,&readback) ||
        (readback.bits & 1) != 1) return false;
    std::this_thread::sleep_for(10ms);
    gpio_v2_line_values value{}; value.mask = 1;
    ok = ioctl(gpioFd_,GPIO_V2_LINE_SET_VALUES_IOCTL,&value) == 0 &&
         ioctl(gpioFd_,GPIO_V2_LINE_GET_VALUES_IOCTL,&readback) == 0 &&
         (readback.bits & 1) == 0;
    // The verified Windows/reset-probe sequence holds output-low with pull-up
    // throughout the secure operation, matching the initialization-only probe.
    std::this_thread::sleep_for(400ms);
    return ok;
}
bool Transport::start() {
    if (poisoned_) return false;
    if (loaded_) return true;
    if (fd_ < 0) fd_ = open("/dev/gaokun3_fpcmd",O_RDWR | O_CLOEXEC);
    if (fd_ < 0) { PLOG(ERROR) << "Fingerprint device open failed"; return false; }
    if (ioctl(fd_,GAOKUN3_FPCMD_IOC_LOAD) < 0) {
        PLOG(ERROR) << "Fingerprint TA load failed"; return false;
    }
    loaded_ = true;
    if (!reset()) { LOG(ERROR) << "Fingerprint reset failed"; stop(); return false; }
    // FocalTech is the driver's default; kernels without SET_SENSOR stay usable.
    if (profile_->sensor == Sensor::kGoodix) {
        uint32_t sensor = GAOKUN3_FPCMD_SENSOR_GOODIX;
        if (ioctl(fd_,GAOKUN3_FPCMD_IOC_SET_SENSOR,&sensor) < 0) {
            if (errno == ENOTTY) LOG(ERROR) << "Fingerprint kernel driver has no Goodix support";
            else PLOG(ERROR) << "Fingerprint sensor selection failed";
            stop(); return false;
        }
    }
    if (ioctl(fd_,GAOKUN3_FPCMD_IOC_INIT) < 0) {
        PLOG(ERROR) << "Fingerprint TA init failed"; stop(); return false;
    }
    clearBase();
    if (profile_->sensor == Sensor::kGoodix) requestIrq();
    return true;
}
void Transport::requestIrq() {
    int chip = open("/dev/gpiochip4", O_RDONLY | O_CLOEXEC);
    if (chip < 0) { PLOG(WARNING) << "Fingerprint interrupt line unavailable; polling the finger status"; return; }
    gpiochip_info info{};
    gpio_v2_line_request req{};
    bool ok = ioctl(chip,GPIO_GET_CHIPINFO_IOCTL,&info) == 0 &&
              !strcmp(info.label,"f100000.pinctrl") && info.lines == 230;
    // 输入，只要上升沿；偏置保持固件的设定（下拉）。
    req.offsets[0] = 181; req.num_lines = 1;
    strcpy(req.consumer,"gaokun3-fingerprint-irq");
    req.config.flags = GPIO_V2_LINE_FLAG_INPUT | GPIO_V2_LINE_FLAG_EDGE_RISING;
    if (ok) ok = ioctl(chip,GPIO_V2_GET_LINE_IOCTL,&req) == 0;
    close(chip);
    if (!ok) { PLOG(WARNING) << "Fingerprint interrupt line unavailable; polling the finger status"; return; }
    irqFd_ = req.fd;
}
void Transport::releaseIrq() {
    if (irqFd_ >= 0) { close(irqFd_); irqFd_ = -1; }
}
// 不再等待手指报告，此后定时查询状态。
bool Transport::dropReports(const char* why) {
    PLOG(WARNING) << "Fingerprint finger reports unavailable (" << why << "); polling the finger status";
    disarm(); releaseIrq(); errno = EOPNOTSUPP;
    return false;
}
// MCU没有应答（EPROTO等）只算这一次失败，连续3次（其间没有一次布防成功）就不再使用报告；
// 其他错误（内核不支持、无权访问）立即不再使用。
bool Transport::reportError(const char* why) {
    if ((errno == EPROTO || errno == EBADMSG || errno == EIO || errno == EINTR) && ++reportErrors_ < 3)
        return false;
    return dropReports(why);
}
// 丢弃已记下的上升沿：每条有回包的命令都会拉高一次这根线。是否有待读的包以电平为准。
// 读不出时上升沿会一直留着，poll()随即返回，只能改为查询。
bool Transport::drainIrq() {
    gpio_v2_line_event events[16];
    for (;;) {
        pollfd p{irqFd_,POLLIN,0};
        const int n = poll(&p,1,0);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 || (p.revents & (POLLERR | POLLNVAL))) return dropReports("line poll");
        if (!n) return true;
        if (read(irqFd_,events,sizeof(events)) <= 0) return dropReports("line read");
    }
}
bool Transport::lineHigh(bool* high) {
    gpio_v2_line_values level{}; level.mask = 1;
    if (ioctl(irqFd_,GPIO_V2_LINE_GET_VALUES_IOCTL,&level)) return dropReports("line level");
    *high = level.bits & 1;
    return true;
}
// 布防的应答也会拉高一次这根线（内核在布防时已读走），所以布防后丢弃已记下的上升沿。
bool Transport::armFinger(uint32_t mode, bool* early) {
    if (!drainIrq()) return false;
    const int ret = ioctl(fd_,GAOKUN3_FPCMD_IOC_ARM_FDT,&mode);
    if (ret < 0) return reportError("arming");
    armed_ = true; *early = ret > 0; reportErrors_ = 0;
    return drainIrq();
}
void Transport::disarm() {
    uint32_t none = GAOKUN3_FPCMD_FDT_NONE;
    if (armed_ && irqFd_ >= 0 && ioctl(fd_,GAOKUN3_FPCMD_IOC_ARM_FDT,&none))
        PLOG(WARNING) << "Fingerprint finger report disarm failed";
    armed_ = false;
}
bool Transport::waitFinger(bool lift, int64_t timeoutMs, int wakeFd, bool* reported) {
    *reported = false;
    if (!loaded_ || irqFd_ < 0) { errno = EOPNOTSUPP; return false; }
    if (timeoutMs <= 0) return true;
    const uint32_t mode = lift ? GAOKUN3_FPCMD_FDT_UP : GAOKUN3_FPCMD_FDT_DOWN;
    const int64_t deadline = monotonicMs() + timeoutMs;
    // check：来了新的上升沿，或布防期间报告已经到达。上升沿之后线可能已经回落（系统恢复后
    // 内核重新布防时读走了应答，或把先到的报告存了起来），所以线为低也读一次。
    bool check = false;
    if (!armFinger(mode,&check)) return false;
    for (unsigned stuck = 0, others = 0;;) {
        bool high = false;
        if (!lineHigh(&high)) return false;
        if (check || high) {
            check = false;
            uint8_t report = GAOKUN3_FPCMD_FDT_NONE;
            if (ioctl(fd_,GAOKUN3_FPCMD_IOC_READ_FDT,&report)) return reportError("report read");
            if (report == mode) {
                // 手指在键上直到此刻：底图从现在起等它离开满2秒。
                if (lift) lastDownMs_ = boottimeMs();
                armed_ = false; *reported = true;
                return true;
            }
            // 不是所等的报告：MCU可能已不再等待手指，重新布防。读过之后线仍为高、连续几次
            // 如此，说明这根线或MCU不可靠，不再使用报告；一次等待中这样的包太多时交还调用方，
            // 由它300 ms后查询状态。
            if (!lineHigh(&high)) return false;
            stuck = high ? stuck + 1 : 0;
            if (stuck > 3) { errno = EIO; return dropReports("line stays high"); }
            if (++others > 4) {
                LOG(WARNING) << "Fingerprint MCU sent packets but no finger report; checking the status";
                errno = EAGAIN; return false;
            }
            if (!armFinger(mode,&check)) return false;
            continue;
        }
        const int64_t left = deadline - monotonicMs();
        if (left <= 0) return true;
        pollfd fds[2] = {{irqFd_,POLLIN,0},{wakeFd,POLLIN,0}};
        const int n = poll(fds,wakeFd >= 0 ? 2 : 1,int(std::min<int64_t>(left,INT_MAX)));
        if (n < 0 && errno != EINTR) return dropReports("line poll");
        if (n > 0 && (fds[0].revents & (POLLERR | POLLNVAL))) return dropReports("line poll");
        if (n > 0 && (fds[1].revents & POLLIN)) { disarm(); return true; }
        if (n > 0 && (fds[0].revents & POLLIN)) {
            if (!drainIrq()) return false;
            check = true;
        }
    }
}
int64_t Transport::baseDueInMs() const {
    const int64_t now = boottimeMs();
    const int64_t due = std::max(base_.empty() ? now : baseMs_ + kBaseRefreshMs,
                                 lastDownMs_ + kBaseSettleMs);
    return std::max<int64_t>(due - now,0);
}
void Transport::clearBase() {
    base_.clear(); baseMs_ = 0; baseRejects_ = 0; firstRejectMs_ = 0;
}
bool Transport::stop() {
    releaseIrq();
    if (poisoned_) return false;
    if (loaded_ && ioctl(fd_,GAOKUN3_FPCMD_IOC_UNLOAD) < 0) {
        poisoned_ = true; return false;
    }
    loaded_ = false;
    clearBase();
    if (fd_ >= 0) { close(fd_); fd_ = -1; }
    if (gpioFd_ >= 0) {
        gpio_v2_line_config restore{};
        restore.flags = GPIO_V2_LINE_FLAG_INPUT | GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN;
        if (ioctl(gpioFd_,GPIO_V2_LINE_SET_CONFIG_IOCTL,&restore)) {
            PLOG(ERROR) << "Fingerprint GPIO restore failed; retaining ownership";
            poisoned_ = true; return false;
        }
        close(gpioFd_); gpioFd_ = -1;
    }
    return true;
}
bool Transport::status(uint8_t* value) {
    if (!loaded_) { errno = ENODEV; return false; }
    // 任何命令都结束布防（内核随之忘掉它）。
    armed_ = false;
    if (ioctl(fd_,GAOKUN3_FPCMD_IOC_GET_FINGER_STATUS,value)) return false;
    if (profile_->sensor != Sensor::kGoodix) return true;
    // Goodix reports physical presence: take the no-finger frame while clear.
    const int64_t now = boottimeMs();
    if (*value) { lastDownMs_ = now; return true; }
    if ((base_.empty() || now - baseMs_ >= kBaseRefreshMs) && now - lastDownMs_ >= kBaseSettleMs)
        return refreshBase();
    return true;
}
bool Transport::refreshBase() {
    std::vector<uint8_t> raw(profile_->captureBytes);
    std::vector<uint16_t> candidate;
    if (!captureRaw(raw.data(),raw.size())) return false;
    samples(raw,&candidate);
    const int64_t now = boottimeMs();
    const bool first = base_.empty();
    bool accept = goodixBaseUsable(candidate.data(),first ? nullptr : base_.data());
    if (!accept && goodixBaseUsable(candidate.data(),nullptr)) {
        if (!baseRejects_++) firstRejectMs_ = now;
        if (baseRejects_ >= kBaseMaxRejects && now - firstRejectMs_ >= kBaseRejectSpanMs) {
            LOG(INFO) << "Fingerprint no-finger frame rejected " << baseRejects_
                      << " times; replacing the base";
            accept = true;
        }
    }
    if (accept) {
        base_ = std::move(candidate);
        baseRejects_ = 0;
        baseMs_ = first ? now - kBaseRefreshMs + kBaseRetryMs : now;
    } else {
        LOG(INFO) << "Fingerprint no-finger frame rejected; keeping the previous one";
        baseMs_ = now - kBaseRefreshMs + kBaseRetryMs;
    }
    return true;
}
bool Transport::captureRaw(uint8_t* data, size_t bytes) {
    gaokun3_fpcmd_capture req{};
    req.image_bytes = bytes; req.user_ptr = reinterpret_cast<uintptr_t>(data);
    if (!loaded_) { errno = ENODEV; return false; }
    if (bytes != profile_->captureBytes) { errno = EINVAL; return false; }
    armed_ = false;
    if (ioctl(fd_,GAOKUN3_FPCMD_IOC_CAPTURE,&req) < 0) {
        PLOG(ERROR) << "Fingerprint image transport failed"; return false;
    }
    return true;
}
bool Transport::discardPending() {
    if (profile_->sensor == Sensor::kGoodix) return true;
    LOG(INFO) << "Fingerprint frame pending while waiting for lift-off; discarding it";
    std::vector<uint8_t> raw(profile_->captureBytes);
    return captureRaw(raw.data(),raw.size());
}
bool Transport::capture(Gaokun3Frame* frame, bool* usable) {
    std::vector<uint8_t> raw(profile_->captureBytes);
    if (!captureRaw(raw.data(),raw.size())) return false;
    if (profile_->sensor == Sensor::kGoodix) {
        // Without a no-finger frame yet (finger on the key since start), the
        // frame is unusable; the next lift-off provides one.
        std::vector<uint16_t> px;
        samples(raw,&px);
        *usable = decodeGoodix(px.data(),base_.empty() ? nullptr : base_.data(),frame);
    } else {
        *usable = decode(raw.data(),frame);
    }
    return true;
}
}
