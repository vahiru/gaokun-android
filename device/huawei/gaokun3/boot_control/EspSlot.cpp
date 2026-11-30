/*
 * Slot mirroring from Android's misc partition into systemd-boot's loader.conf.
 *
 * Copyright 2026 The gaokun-android contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "EspSlot.h"

#include <sys/mount.h>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <android-base/file.h>
#include <dirent.h>
#include <fnmatch.h>
#include <unistd.h>

#include <android-base/logging.h>
#include <android-base/strings.h>

namespace gaokun3 {
namespace {

// A wipe install gives the ESP the PARTLABEL `esp`. A dual-boot install reuses
// the Windows ESP untouched, whose PARTLABEL is "EFI system partition"; ueventd
// sanitizes that to EFI_system_partition (system/core/init/devices.cpp,
// SanitizePartitionName). Both names are labeled gaokun3_esp_block_device in
// sepolicy/file_contexts. Anything else falls through to the content probe
// below, which cannot work under enforcing because generic block_device nodes
// cannot be opened (domain.te neverallow).
constexpr const char* kEspDevices[] = {"/dev/block/by-name/esp",
                                       "/dev/block/by-name/EFI_system_partition"};
constexpr const char* kMountPoint = kEspRoot;
constexpr char kLoaderConf[] = "/mnt/gaokun3_esp/loader/loader.conf";

// The BLS entry filenames are prefixed with the systemd machine-id, which this
// HAL has no business knowing. systemd-boot accepts a glob in `default`, so we
// write a pattern and stay independent of it. This glob also intentionally
// matches gk3boot/gk3prev entries: their sort-key (0gk3 / 0gk3prev) sorts ahead
// of direct entries (zandroid<x>), so systemd-boot prefers gk3boot and falls
// back to the slot's direct entry if boot counting is exhausted.
std::string DefaultLineForSlot(int slot) {
    return std::string("default *-android-") + (slot == 0 ? "a" : "b") + ".conf";
}

// Hand-partitioned dual-boot disks may lack a matching PARTLABEL on the ESP,
// so fall back to probing vfat partitions for loader/entries/*-android-*.conf
// (which matches both direct and gk3boot/gk3prev entries created by Android).
constexpr char kProbeMountPoint[] = "/mnt/gaokun3_esp_probe";

bool HasAndroidEntries(const std::string& root) {
    bool found = false;
    std::string entries = root + "/loader/entries";
    if (DIR* d = opendir(entries.c_str())) {
        while (struct dirent* e = readdir(d)) {
            if (fnmatch("*-android-*.conf", e->d_name, 0) == 0) { found = true; break; }
        }
        closedir(d);
    }
    return found;
}

// If the ESP is already mounted rw elsewhere, a secondary ro mount returns
// EBUSY on vfat because the superblock is rw. Inspect the existing mount point
// from /proc/mounts (matching either literal path or resolved realpath).
std::string ExistingMountOf(const std::string& dev) {
    char real_dev[PATH_MAX];
    if (!realpath(dev.c_str(), real_dev)) return "";
    FILE* f = fopen("/proc/mounts", "re");
    if (!f) return "";
    std::string result;
    char src[4096], dst[4096], type[64];
    while (fscanf(f, "%4095s %4095s %63s %*[^\n]", src, dst, type) == 3) {
        if (strcmp(type, "vfat") != 0) continue;
        char real_src[PATH_MAX];
        if (dev == src || (realpath(src, real_src) && strcmp(real_src, real_dev) == 0)) { result = dst; break; }
    }
    fclose(f);
    return result;
}

bool LooksLikeOurEsp(const std::string& dev) {
    if (mkdir(kProbeMountPoint, 0700) != 0 && errno != EEXIST) return false;
    if (mount(dev.c_str(), kProbeMountPoint, "vfat", MS_RDONLY | MS_NOATIME, nullptr) != 0) {
        if (errno != EBUSY) return false;
        std::string at = ExistingMountOf(dev);
        if (at.empty()) return false;
        LOG(INFO) << dev << " is already mounted at " << at << "; checking it there";
        return HasAndroidEntries(at);
    }
    bool found = HasAndroidEntries(kProbeMountPoint);
    umount(kProbeMountPoint);
    return found;
}

std::string FindEspDevice() {
    // The by-name links are candidates, not answers: a disk can carry the
    // Windows ESP ("EFI system partition") next to a separate Android ESP with
    // some other name — the hand-partitioned layout the content probe below was
    // written for. So each candidate must pass the same content check. Both
    // candidates carry gaokun3_esp_block_device, so this works under enforcing.
    const char* named = nullptr;
    for (const char* dev : kEspDevices) {
        if (access(dev, F_OK) != 0) continue;
        if (!named) named = dev;
        if (LooksLikeOurEsp(dev)) return dev;
    }
    LOG(WARNING) << "no by-name ESP candidate holds loader/entries/*-android-*.conf; probing vfat partitions by content"
                 << " (fails under enforcing: those nodes are generic block_device)";
    // Under enforcing, /dev/block cannot be opened (generic block_device); do not
    // return early so we still reach the named-device fallback below.
    DIR* d = opendir("/dev/block");
    std::string result;
    if (!d) PLOG(WARNING) << "opendir /dev/block (expected under enforcing)";
    while (d) {
        struct dirent* e = readdir(d);
        if (!e) break;
        std::string name = e->d_name;
        if (fnmatch("nvme*n*p*", e->d_name, 0) != 0 && fnmatch("sd*[0-9]", e->d_name, 0) != 0 &&
            fnmatch("mmcblk*p*", e->d_name, 0) != 0)
            continue;
        std::string dev = "/dev/block/" + name;
        if (LooksLikeOurEsp(dev)) { result = dev; break; }
    }
    if (d) closedir(d);
    // Last resort: trust the by-name candidate. by-name/esp is what a wipe
    // install creates, so an empty loader/entries there is more likely a
    // damaged ESP than a wrong partition.
    if (result.empty() && named) {
        LOG(WARNING) << "content probe found nothing; falling back to " << named;
        return named;
    }
    if (result.empty()) LOG(ERROR) << "no vfat partition with loader/entries/*-android-*.conf found";
    else LOG(INFO) << "ESP found by content: " << result;
    return result;
}

// 挂载点与探测挂载点在进程内共享（参见EspSlot.h中MountedEsp的说明）。
std::mutex& EspMutex() {
    static std::mutex m;
    return m;
}

}  // namespace

MountedEsp::MountedEsp(bool read_only) : lock_(EspMutex()) {
    if (mkdir(kMountPoint, 0700) != 0 && errno != EEXIST) {
        PLOG(ERROR) << "mkdir " << kMountPoint;
        return;
    }
    std::string dev = FindEspDevice();
    if (dev.empty()) return;
    if (mount(dev.c_str(), kMountPoint, "vfat", MS_NOATIME | (read_only ? MS_RDONLY : 0), nullptr) != 0) {
        PLOG(ERROR) << "mount " << dev << " -> " << kMountPoint;
        return;
    }
    mounted_ = true;
}

MountedEsp::~MountedEsp() {
    if (mounted_) {
        sync();
        if (umount(kMountPoint) != 0) PLOG(WARNING) << "umount " << kMountPoint;
    }
}

bool SetEspDefaultSlot(int slot) {
    if (slot != 0 && slot != 1) {
        LOG(ERROR) << "SetEspDefaultSlot: invalid slot " << slot;
        return false;
    }

    MountedEsp esp;
    if (!esp.ok()) return false;

    std::string contents;
    if (!android::base::ReadFileToString(kLoaderConf, &contents)) {
        PLOG(ERROR) << "read " << kLoaderConf;
        return false;
    }

    // Replace the existing `default` directive in place so that timeout,
    // console-mode, editor and any comments the operator left survive.
    const std::string wanted = DefaultLineForSlot(slot);
    std::vector<std::string> out;
    bool replaced = false;
    for (const auto& line : android::base::Split(contents, "\n")) {
        if (android::base::StartsWith(android::base::Trim(line), "default")) {
            if (!replaced) {
                out.push_back(wanted);
                replaced = true;
            }
            continue;  // drop any further default lines; systemd-boot honours the first
        }
        out.push_back(line);
    }
    if (!replaced) out.push_back(wanted);

    const std::string result = android::base::Join(out, "\n");

    // Write through a temporary file in the same directory, then rename.
    // vfat has no atomic-rename-over-existing guarantee the way ext4 does, but
    // this still shrinks the window in which loader.conf is truncated, and a
    // torn loader.conf only costs a trip through the boot menu — systemd-boot
    // falls back to showing the entry list.
    const std::string tmp = std::string(kLoaderConf) + ".new";
    if (!android::base::WriteStringToFile(result, tmp)) {
        PLOG(ERROR) << "write " << tmp;
        return false;
    }
    if (rename(tmp.c_str(), kLoaderConf) != 0) {
        PLOG(ERROR) << "rename " << tmp << " -> " << kLoaderConf;
        unlink(tmp.c_str());
        return false;
    }

    LOG(INFO) << "systemd-boot default now: " << wanted;
    return true;
}

}  // namespace gaokun3
