// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "Core.h"
#include <cstdint>
#include <vector>
namespace gaokun3 {
class Transport {
  public:
    explicit Transport(const SensorProfile& profile) : profile_(&profile) {}
    ~Transport();
    // Reads the board straps once; nullptr if the board has no sensor.
    static const SensorProfile* detect();
    bool start();
    bool stop();
    bool status(uint8_t* value);
    // profile.captureBytes of raw fpcmd CAPTURE data.
    bool captureRaw(uint8_t* data, size_t bytes);
    bool capture(Gaokun3Frame* frame, bool* usable);
    // 等待手指抬起期间状态位为1时调用。FocalTech的状态位表示有一帧待读，读出之前
    // 始终为1，这里读出并丢弃；Goodix的状态位表示手指在位，不执行任何操作。
    bool discardPending();
    // Goodix：MCU可以报告手指按下与抬起，有待读的报告时拉高GPIO181。内核或GPIO不支持
    // 时为false，调用方定时查询状态。
    bool fingerReports() const { return irqFd_ >= 0; }
    // 让MCU报告手指按下（lift为false）或抬起，在GPIO181上等到报告、超时（毫秒）或
    // wakeFd可读为止，其间不查询状态，返回true；*reported表示是否等到了所等的报告。
    // 出错时返回false并设置errno；不再使用报告时为EOPNOTSUPP，此后fingerReports()为false。
    bool waitFinger(bool lift, int64_t timeoutMs, int wakeFd, bool* reported);
    // 操作结束而布防仍在时调用：内核不再于系统恢复后重新布防。
    void disarm();
    // Goodix：距下一次刷新无手指底图还有多少毫秒，到时由status()刷新。
    int64_t baseDueInMs() const;
  private:
    const SensorProfile* profile_;
    int fd_ = -1;
    int gpioFd_ = -1;
    // GPIO181（ACPI中\_SB.SPBA的GpioInt），只用于等待手指报告。
    int irqFd_ = -1;
    bool armed_ = false;
    // 连续几次布防或读报告时MCU出错。
    unsigned reportErrors_ = 0;
    bool loaded_ = false;
    bool poisoned_ = false;
    // Goodix: no-finger frame of this session and the time its refresh
    // interval counts from, and how many candidates were rejected in a row,
    // since when.
    std::vector<uint16_t> base_;
    int64_t baseMs_ = 0;
    // When the status last read a finger (Goodix).
    int64_t lastDownMs_ = INT64_MIN / 2;
    unsigned baseRejects_ = 0;
    int64_t firstRejectMs_ = 0;
    bool reset();
    void requestIrq();
    void releaseIrq();
    bool drainIrq();
    bool lineHigh(bool* high);
    // 成功时*early表示布防期间报告已经到达（线不会再为它升高）。
    bool armFinger(uint32_t mode, bool* early);
    bool dropReports(const char* why);
    bool reportError(const char* why);
    bool refreshBase();
    void clearBase();
};
}
