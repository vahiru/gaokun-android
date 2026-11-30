/*
 * gaokun3-bootimg-extract：从Android boot镜像中提取kernel、ramdisk与dtb。
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * 本设备引导链为UEFI+systemd-boot，无法直接解析Android boot分区；
 * OTA的postinstall钩子使用本程序将update_engine写入boot_<槽>的内容解包至ESP对应目录，
 * 以boot分区作为唯一数据源。头结构直接使用树内<bootimg.h>（bootimg_headers），避免手写偏移。
 *
 * 用法：gaokun3-bootimg-extract <boot分区或镜像文件> <输出目录>
 * 输出：<输出目录>/{Image,ramdisk.img,gaokun3.dtb,cmdline.txt}；标准输出另有一行first_stage_ramdisk=yes|no：
 * ramdisk里有没有first_stage_ramdisk/（recovery放在boot里，BOARD_USES_RECOVERY_AS_BOOT），有时直连条目要加
 * androidboot.force_normal_boot=1（判据与gk3boot.efi相同，均为libgk3core的gk3_ramdisk_scan）。
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <bootimg.h>
#include <gk3core.h>

#include <memory>
#include <vector>

namespace {

bool ReadExact(int fd, off_t off, void* buf, size_t len) {
    uint8_t* p = static_cast<uint8_t*>(buf);
    size_t done = 0;
    while (done < len) {
        ssize_t n = pread(fd, p + done, len - done, off + done);
        if (n == 0) {
            fprintf(stderr, "读到文件末尾（偏移 %lld，还差 %zu 字节）\n",
                    static_cast<long long>(off + done), len - done);
            return false;
        }
        if (n < 0) {
            if (errno == EINTR) continue;
            fprintf(stderr, "pread: %s\n", strerror(errno));
            return false;
        }
        done += static_cast<size_t>(n);
    }
    return true;
}

// 将fd中偏移off起的len字节写入目标目录，采用临时文件fsync后rename的方式。
bool ExtractTo(int fd, off_t off, uint32_t len, const char* dir, const char* name) {
    if (len == 0) {
        fprintf(stderr, "警告: %s 长度为 0，跳过\n", name);
        return true;
    }
    char tmp[1024], dst[1024];
    snprintf(tmp, sizeof(tmp), "%s/.%s.new", dir, name);
    snprintf(dst, sizeof(dst), "%s/%s", dir, name);

    int out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0) {
        fprintf(stderr, "打不开 %s: %s\n", tmp, strerror(errno));
        return false;
    }
    const size_t kChunk = 1 << 20;
    uint8_t* buf = static_cast<uint8_t*>(malloc(kChunk));
    if (buf == nullptr) { close(out); return false; }

    bool ok = true;
    uint32_t left = len;
    off_t cur = off;
    while (left > 0) {
        size_t want = left < kChunk ? left : kChunk;
        if (!ReadExact(fd, cur, buf, want)) { ok = false; break; }
        size_t w = 0;
        while (w < want) {
            ssize_t n = write(out, buf + w, want - w);
            if (n < 0) {
                if (errno == EINTR) continue;
                fprintf(stderr, "write %s: %s\n", tmp, strerror(errno));
                ok = false; break;
            }
            w += static_cast<size_t>(n);
        }
        if (!ok) break;
        cur += want;
        left -= want;
    }
    free(buf);
    if (ok && fsync(out) != 0) {
        fprintf(stderr, "fsync %s: %s\n", tmp, strerror(errno));
        ok = false;
    }
    close(out);
    if (!ok) { unlink(tmp); return false; }
    if (rename(tmp, dst) != 0) {
        fprintf(stderr, "rename -> %s: %s\n", dst, strerror(errno));
        unlink(tmp);
        return false;
    }
    printf("  %-12s %10u 字节\n", name, len);
    return true;
}

// 按page_size向上对齐。
uint64_t PageAlign(uint64_t x, uint32_t page) {
    return (x + page - 1) / page * page;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        fprintf(stderr, "用法: %s <boot 分区或镜像文件> <输出目录>\n", argv[0]);
        return 1;
    }
    const char* src = argv[1];
    const char* dir = argv[2];

    int fd = open(src, O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "打不开 %s: %s\n", src, strerror(errno));
        return 1;
    }

    boot_img_hdr_v2 hdr;
    if (!ReadExact(fd, 0, &hdr, sizeof(hdr))) { close(fd); return 1; }

    if (memcmp(hdr.magic, BOOT_MAGIC, BOOT_MAGIC_SIZE) != 0) {
        fprintf(stderr, "%s 不是 Android boot 镜像（magic 不符）\n", src);
        close(fd);
        return 2;
    }
    if (hdr.page_size == 0 || hdr.page_size > (1u << 20)) {
        fprintf(stderr, "page_size 不合理: %u\n", hdr.page_size);
        close(fd);
        return 2;
    }
    printf("boot 镜像: header_version=%u page_size=%u\n", hdr.header_version,
           hdr.page_size);
    // 仅支持v2头：v0/v1无dtb字段，v3+的dtb位于vendor_boot；本设备使用v2以在单分区容纳kernel+ramdisk+dtb。
    if (hdr.header_version != 2) {
        fprintf(stderr, "只支持 header_version=2，实际是 %u\n", hdr.header_version);
        close(fd);
        return 2;
    }

    const uint32_t page = hdr.page_size;
    // 分区布局（各段按page_size对齐）：header | kernel | ramdisk | second | recovery_dtbo | dtb
    uint64_t off = page;
    const uint64_t kernel_off = off;
    off += PageAlign(hdr.kernel_size, page);
    const uint64_t ramdisk_off = off;
    off += PageAlign(hdr.ramdisk_size, page);
    off += PageAlign(hdr.second_size, page);
    off += PageAlign(hdr.recovery_dtbo_size, page);
    const uint64_t dtb_off = off;

    bool ok = true;
    ok = ExtractTo(fd, kernel_off, hdr.kernel_size, dir, "Image") && ok;
    ok = ExtractTo(fd, ramdisk_off, hdr.ramdisk_size, dir, "ramdisk.img") && ok;
    ok = ExtractTo(fd, dtb_off, hdr.dtb_size, dir, "gaokun3.dtb") && ok;

    // 同步导出cmdline，便于核对BLS条目options与镜像内参数的一致性。
    char cmd[BOOT_ARGS_SIZE + BOOT_EXTRA_ARGS_SIZE + 2];
    snprintf(cmd, sizeof(cmd), "%.*s%.*s", BOOT_ARGS_SIZE,
             reinterpret_cast<const char*>(hdr.cmdline), BOOT_EXTRA_ARGS_SIZE,
             reinterpret_cast<const char*>(hdr.extra_cmdline));
    char cpath[1024];
    // ramdisk结构：解不开时按没有first_stage_ramdisk/处理，与gk3boot.efi相同
    {
        std::vector<uint8_t> rd(hdr.ramdisk_size);
        std::unique_ptr<uint8_t[]> work(new uint8_t[GK3_RD_WORK_SIZE]);
        unsigned found = 0;
        if (ReadExact(fd, ramdisk_off, rd.data(), rd.size()))
            (void)gk3_ramdisk_scan(rd.data(), rd.size(), work.get(), GK3_RD_FIRST_STAGE, &found, nullptr);
        printf("first_stage_ramdisk=%s\n", (found & GK3_RD_FIRST_STAGE) ? "yes" : "no");
    }
    snprintf(cpath, sizeof(cpath), "%s/cmdline.txt", dir);
    FILE* cf = fopen(cpath, "w");
    if (cf != nullptr) {
        fprintf(cf, "%s\n", cmd);
        fclose(cf);
    } else {
        fprintf(stderr, "警告: 写不了 %s: %s\n", cpath, strerror(errno));
    }

    close(fd);
    if (!ok) {
        fprintf(stderr, "解包失败\n");
        return 1;
    }
    printf("解包完成 -> %s\n", dir);
    return 0;
}
