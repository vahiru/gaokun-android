/*
 * Slot mirroring from Android's misc partition into systemd-boot's loader.conf.
 *
 * Copyright 2026 The gaokun-android contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#pragma once

#include <mutex>

namespace gaokun3 {

// Point systemd-boot at the given slot (0 = _a, 1 = _b) by rewriting the
// `default` line of loader.conf on the ESP. Returns false if the ESP could
// not be mounted or written; the caller should surface that as a HAL error
// so update_engine does not believe the switch happened.
bool SetEspDefaultSlot(int slot);

// ESP挂载路径（MountedEsp存活期间有效）。
inline constexpr char kEspRoot[] = "/mnt/gaokun3_esp";

// RAII挂载ESP，析构时执行sync与umount。
// 内部使用进程级互斥锁序列化binder线程与开机完成线程对同一挂载点的访问；
// read_only=true用于只读探测，避免vfat读写挂载置脏位。
class MountedEsp {
  public:
    explicit MountedEsp(bool read_only = false);
    ~MountedEsp();
    bool ok() const { return mounted_; }

    MountedEsp(const MountedEsp&) = delete;
    MountedEsp& operator=(const MountedEsp&) = delete;

  private:
    std::unique_lock<std::mutex> lock_;
    bool mounted_ = false;
};

}  // namespace gaokun3
