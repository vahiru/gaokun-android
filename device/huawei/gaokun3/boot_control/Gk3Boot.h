/*
 * 统一启动入口（gk3boot.efi）的Android侧线程与关机标记入口。
 * 设计详见tools/gk3boot/README.md，实现说明见Gk3Boot.cpp。
 *
 * Copyright 2026 The gaokun-android contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

namespace gaokun3 {

// 启动分离的后台线程：开机完成线程等待vendor.gaokun3.boot.done=1执行bless、清零boot_streak、
// 导出事件与ESP对齐；请求线程等待vendor.gaokun3.bootentry.ring=1，将双系统请求写入GK3记录并回执ack。
// 由main()在加入binder线程池前调用一次。
void StartBootCompletedWorker();

// 由vendor rc的on shutdown通过--gk3-mark-poweroff调用（不启动binder或后台线程）：
// 关机且默认系统为Windows时置clean_poweroff。始终返回0，避免阻塞关机流程。
int MarkPoweroffMain();

}  // namespace gaokun3
