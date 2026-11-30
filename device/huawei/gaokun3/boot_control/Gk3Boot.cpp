/*
 * 统一启动入口（gk3boot.efi）的Android侧逻辑（详见tools/gk3boot/README.md）。
 *
 * 架构说明：
 *   本逻辑作为boot_control HAL的后台线程运行，复用HAL已具备的ESP挂载与misc读写权限
 *   （hal_bootctl_default），避免新增SELinux域及挂载点竞争。
 *
 * 开机完成流程（Worker）：
 *   由android.hardware.boot-service.gaokun3.rc将sys.boot_completed=1中转至
 *   vendor.gaokun3.boot.done=1触发（boot_status_prop为system_restricted_prop）。
 *   每次开机仅执行一次；若HAL重启时vendor.gaokun3.bootentry.done已有值则跳过。
 *   1. 读取并更新misc+8KiB的GK3记录：清零boot_streak，提取未通知事件并标记为已通知，
 *      经O_DIRECT写后读回校验。记录无效时保持只读，不主动创建记录。
 *   2. bless：若ro.boot.gk3boot.entry带+N[-M]计数，重命名为无计数的现役条目。
 *      计数由systemd-boot递减，连续3次未完成开机时自动回落至直连条目。
 *   3. 按persist.vendor.gaokun3.gk3boot（off/observe/action）对齐ESP上的二进制与条目。
 *      步骤2、3先以只读方式挂载ESP计算变更，确有改动才以读写方式二次挂载，保证正常开机对ESP零写入
 *      （vfat读写挂载即会置脏位）。
 *      - off：清理所有gk3boot/gk3prev条目（含.staged与gk3boot-tools.conf）及版本目录（保留log/）。
 *      - observe/action：部署/vendor/boot/gk3boot/{gk3boot.efi,version[,fastboot.img]}，
 *        fastboot.img校验剩余空间（文件大小+1MiB），其失败不阻断入口部署；
 *        仅在action模式且fastboot.img就绪时部署gk3boot-tools.conf；
 *        现役版本已验证且变更时降级保留为gk3prev，新现役条目带+3计数，最后回收无引用目录。
 *      - 计数耗尽（+0-N）的条目不会自动重置，需切换off后重新启用。
 *   4. 导出vendor.gaokun3.bootentry.*属性供Parts使用，最后写入done令牌。
 *
 * 双系统请求处理（RequestWorker）：
 *   Parts（system_app）无法直接写vendor属性，经init将sys.gaokun3.bootreq中转至
 *   vendor.gaokun3.bootentry.request与ring=1。线程将next_windows/default_windows/default_android
 *   写入misc的GK3记录并经ack属性回执；Android侧不访问efivarfs，由下次启动的入口消费意图。
 *
 * 关机标记（MarkPoweroffMain）：
 *   init在on shutdown阶段通过exec调用本二进制--gk3-mark-poweroff（经init_daemon_domain进入
 *   hal_bootctl_default，满足核心SELinux对misc_block_device写权限的白名单约束）。
 *   当sys.powerctl为关机、默认系统为Windows且本次经action模式入口启动时置clean_poweroff。
 *   设alarm(5)避免阻塞关机流程。已知限制：关机后若在systemd-boot菜单手动选择Windows，
 *   标记会延迟至下一次入口运行时才被消费。
 *
 * Copyright 2026 The gaokun-android contributors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "Gk3Boot.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/properties.h>
#include <android-base/strings.h>
#include <android-base/unique_fd.h>

#include <gk3core.h>

#include "EspSlot.h"

namespace gaokun3 {
namespace {

using android::base::EndsWith;
using android::base::GetProperty;
using android::base::SetProperty;
using android::base::StartsWith;

constexpr char kTrigger[] = "vendor.gaokun3.boot.done";
constexpr char kModeProp[] = "persist.vendor.gaokun3.gk3boot";
constexpr char kOutPrefix[] = "vendor.gaokun3.bootentry.";
constexpr char kVendorEfi[] = "/vendor/boot/gk3boot/gk3boot.efi";
constexpr char kVendorVer[] = "/vendor/boot/gk3boot/version";
constexpr char kVendorFb[] = "/vendor/boot/gk3boot/fastboot.img";
constexpr char kMiscDev[] = "/dev/block/by-name/misc";
constexpr char kActivePrefix[] = "gk3boot-android-";
constexpr char kPrevPrefix[] = "gk3prev-android-";
constexpr char kToolsEntry[] = "gk3boot-tools.conf";
// ESP上的Windows启动管理器（systemd-boot据此生成auto-windows条目）。
constexpr char kBootmgfw[] = "/EFI/Microsoft/Boot/bootmgfw.efi";
constexpr char kFallbackLoader[] = "/EFI/BOOT/BOOTAA64.EFI";
constexpr char kSdBoot[] = "/EFI/systemd/systemd-bootaa64.efi";
constexpr char kReqProp[] = "vendor.gaokun3.bootentry.request";
constexpr char kRingProp[] = "vendor.gaokun3.bootentry.ring";
// 写入fastboot.img前ESP需至少预留“镜像大小+此余量”（包含.new临时文件并存开销）。
constexpr uint64_t kFbReserve = 1 << 20;
constexpr size_t kPropMax = 91;  // PROP_VALUE_MAX - 1

void Out(const char* key, const std::string& value) {
    std::string v = value.substr(0, kPropMax);
    if (!SetProperty(std::string(kOutPrefix) + key, v))
        LOG(WARNING) << "gk3boot: setprop " << kOutPrefix << key << "=" << v << " failed";
}

// misc分区GK3记录操作

// O_DIRECT要求缓冲区、偏移与长度按逻辑块对齐；按4096字节对齐可同时满足512与4096块大小。
constexpr uint32_t kBlk = 4096;

int BlkRead(void* ctx, uint64_t lba, uint32_t count, void* buf) {
    int fd = *static_cast<int*>(ctx);
    ssize_t n = static_cast<ssize_t>(count) * kBlk;
    return TEMP_FAILURE_RETRY(pread(fd, buf, n, static_cast<off_t>(lba * kBlk))) == n ? 0 : -1;
}
int BlkWrite(void* ctx, uint64_t lba, uint32_t count, const void* buf) {
    int fd = *static_cast<int*>(ctx);
    ssize_t n = static_cast<ssize_t>(count) * kBlk;
    return TEMP_FAILURE_RETRY(pwrite(fd, buf, n, static_cast<off_t>(lba * kBlk))) == n ? 0 : -1;
}
int BlkFlush(void* ctx) {
    return fsync(*static_cast<int*>(ctx)) == 0 ? 0 : -1;
}

// 仅将Parts（BootEntryNotifier）需向用户展示的事件导出到notify属性。
bool Interesting(uint16_t code) {
    switch (code) {
        case GK3_EV_FALLBACK:
        case GK3_EV_DEFAULT_RESET:    // LoaderEntryDefault无效已被入口清除（恢复默认Android）
        case GK3_EV_INTENT_DROPPED:   // 双系统跳转或默认系统请求未被执行
            return true;
        // wipe_failed/refused_merging/bootloop/noslot已在执行端屏幕展示，无需重复通知；
        // recovery_loop在有执行端时同样展示；执行端不可用时入口直接清掉请求，目前只记入logcat；
        // bcb_dropped为迁移丢弃的无效旧请求或未识别命令；
        // migrated/bcb_ignored/to_windows/default_set仅记入logcat。
        default:
            return false;
    }
}

// 串行化同进程内开机完成线程与请求线程对misc中GK3记录的读改写。
std::mutex& MiscMu() {
    static std::mutex m;
    return m;
}

// 读改写misc+8KiB的GK3记录：仅当edit返回true时封签写入并读回校验CRC；
// 若记录无效则置*valid=false且不写入（不代入口创建记录）。返回false表示I/O错误。
bool RecRmw(const std::function<bool(uint8_t*)>& edit, bool* valid, std::string* err) {
    std::lock_guard<std::mutex> g(MiscMu());
    *valid = false;
    android::base::unique_fd fd(TEMP_FAILURE_RETRY(open(kMiscDev, O_RDWR | O_DIRECT | O_CLOEXEC)));
    if (fd < 0) {
        *err = std::string("open misc: ") + strerror(errno);
        return false;
    }
    off_t size = lseek(fd.get(), 0, SEEK_END);
    if (size < static_cast<off_t>(GK3_MISC_GK3_OFF + GK3_REC_SIZE)) {
        *err = "misc too small";
        return false;
    }
    int raw = fd.get();
    gk3_blk dev = {&raw, kBlk, static_cast<uint64_t>(size) / kBlk, BlkRead, BlkWrite, BlkFlush};

    void* scratch = nullptr;
    if (posix_memalign(&scratch, kBlk, 2 * kBlk) != 0) {
        *err = "posix_memalign failed";
        return false;
    }
    std::unique_ptr<void, decltype(&free)> scratch_guard(scratch, &free);

    uint8_t rec[GK3_REC_SIZE];
    gk3_err e = gk3_blk_read_bytes(&dev, 0, dev.num_blocks, GK3_MISC_GK3_OFF, rec, sizeof(rec), scratch, 2 * kBlk);
    if (e != GK3_OK) {
        *err = std::string("read GK3 record: ") + gk3_strerror(e);
        return false;
    }
    if (gk3_rec_validate(rec) != GK3_OK) {
        // 无有效记录（入口尚未以action模式运行或记录损坏，将由入口下次重建），保持只读。
        LOG(INFO) << "gk3boot: no valid GK3 record at misc+8KiB (" << gk3_strerror(gk3_rec_validate(rec)) << ")";
        return true;
    }
    *valid = true;
    if (!edit(rec)) return true;  // 无变更时不执行写入
    gk3_rec_seal(rec);
    e = gk3_blk_write_bytes_verify(&dev, 0, dev.num_blocks, GK3_MISC_GK3_OFF, rec, sizeof(rec), scratch, 2 * kBlk);
    if (e != GK3_OK) {
        *err = std::string("write GK3 record: ") + gk3_strerror(e);
        return false;
    }
    // 按字节读回并重新校验CRC，确认写入内容完整有效。
    uint8_t back[GK3_REC_SIZE];
    e = gk3_blk_read_bytes(&dev, 0, dev.num_blocks, GK3_MISC_GK3_OFF, back, sizeof(back), scratch, 2 * kBlk);
    if (e != GK3_OK || gk3_rec_validate(back) != GK3_OK || memcmp(back, rec, sizeof(rec)) != 0) {
        *err = "GK3 record read-back mismatch";
        return false;
    }
    return true;
}

struct RecResult {
    bool valid = false;                    // misc中是否存在有效的GK3记录
    int streak = -1;                       // 清零前的boot_streak值
    std::vector<std::string> notify;       // 未通知且需展示的事件名（去重，按旧到新）
    std::string error;
    gk3_os default_os = GK3_OS_UNKNOWN;    // 入口缓存的默认启动系统
    gk3_setdef pending = GK3_SETDEF_NONE;  // 待入口应用的set_default请求
};

const char* OsName(gk3_os o) {
    return o == GK3_OS_WINDOWS ? "windows" : o == GK3_OS_ANDROID ? "android" : "unknown";
}
const char* SetdefName(gk3_setdef d) {
    return d == GK3_SETDEF_WINDOWS ? "windows" : d == GK3_SETDEF_ANDROID ? "android" : "";
}

RecResult ClearStreakAndTakeEvents() {
    RecResult r;
    uint32_t upto = 0;
    bool pending = false;
    bool ok = RecRmw(
            [&](uint8_t* rec) {
                r.streak = gk3_rec_boot_streak(rec);
                r.default_os = gk3_rec_default_os(rec);
                r.pending = gk3_rec_set_default_req(rec);
                gk3_event ev[GK3_EV_N];
                uint32_t n = std::min<uint32_t>(gk3_rec_events(rec, ev, GK3_EV_N), GK3_EV_N);
                for (uint32_t i = 0; i < n; i++) {
                    if (ev[i].flags & GK3_EVF_NOTIFIED) continue;
                    pending = true;
                    upto = std::max(upto, ev[i].seq);
                    // 所有新事件均记入logcat，仅Interesting()命中的事件交付Parts通知。
                    std::string name = gk3_ev_name(static_cast<gk3_ev_code>(ev[i].code));
                    LOG(INFO) << "gk3boot: event seq=" << ev[i].seq << " " << name << " slot=" << unsigned(ev[i].slot)
                              << " aux=" << ev[i].aux;
                    if (!Interesting(ev[i].code)) continue;
                    if (std::find(r.notify.begin(), r.notify.end(), name) == r.notify.end()) r.notify.push_back(name);
                }
                if (r.streak == 0 && !pending) return false;  // 正常开机无变更时不写入
                gk3_rec_set_boot_streak(rec, 0);
                if (pending) gk3_rec_events_mark_notified(rec, upto);
                return true;
            },
            &r.valid, &r.error);
    if (ok && r.valid && (r.streak != 0 || pending))
        LOG(INFO) << "gk3boot: GK3 record: boot_streak " << r.streak << " -> 0"
                  << (pending ? ", events up to seq " + std::to_string(upto) + " marked notified" : "")
                  << " (written, read back OK)";
    if (!r.valid) r.notify.clear();
    return r;
}

// ESP条目解析与扫描

enum class Kind { kActive, kStaged, kPrev, kTools };

struct Gk3Entry {
    std::string file;      // loader/entries下的文件名
    Kind kind = Kind::kActive;
    char slot = 'a';
    bool counted = false;  // 文件名带+N[-M]计数后缀
    std::string version;   // efi行/EFI/gk3boot/<ver>/gk3boot.efi中的<ver>，未解析则为空
    bool observe = false;  // options中含gk3.observe=1
};

std::string EntriesDir() { return std::string(kEspRoot) + "/loader/entries"; }
std::string Gk3Dir() { return std::string(kEspRoot) + "/EFI/gk3boot"; }

bool AllDigits(const std::string& s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// 版本串需与tools/gk3boot/efi/Makefile的BOOT_VERSION字符集一致（[A-Za-z0-9._+-]，长度<=64），
// 且不可为log（EFI/gk3boot/log为入口日志目录）、.或..。
bool ValidVersion(const std::string& v) {
    if (v.empty() || v.size() > 64 || v == "." || v == ".." || strcasecmp(v.c_str(), "log") == 0) return false;
    return std::all_of(v.begin(), v.end(), [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' ||
               c == '_' || c == '+' || c == '-';
    });
}

// 匹配直连条目<32位小写十六进制>-android-<x>.conf（与postinstall及gk3boot.c规则一致）。
bool IsDirectEntry(const std::string& n, char* slot) {
    if (n.size() != 32 + 9 + 1 + 5) return false;
    for (size_t i = 0; i < 32; i++)
        if (!((n[i] >= '0' && n[i] <= '9') || (n[i] >= 'a' && n[i] <= 'f'))) return false;
    if (n.compare(32, 9, "-android-") != 0 || (n[41] != 'a' && n[41] != 'b') || n.compare(42, 5, ".conf") != 0)
        return false;
    *slot = n[41];
    return true;
}

// 解析gk3boot-android-<x>[+N[-M]].conf、.conf.staged、gk3prev-android-<x>.conf及gk3boot-tools.conf。
bool ParseEntryName(const std::string& n, Gk3Entry* e) {
    std::string rest;
    if (n == kToolsEntry) {
        e->kind = Kind::kTools;
        e->slot = 'a';
        e->file = n;
        e->counted = false;
        return true;
    }
    if (StartsWith(n, kActivePrefix)) {
        e->kind = Kind::kActive;
        rest = n.substr(strlen(kActivePrefix));
    } else if (StartsWith(n, kPrevPrefix)) {
        e->kind = Kind::kPrev;
        rest = n.substr(strlen(kPrevPrefix));
    } else {
        return false;
    }
    if (rest.empty() || (rest[0] != 'a' && rest[0] != 'b')) return false;
    e->slot = rest[0];
    rest = rest.substr(1);
    e->file = n;
    e->counted = false;
    if (rest == ".conf") return true;
    if (e->kind == Kind::kActive && rest == ".conf.staged") {
        e->kind = Kind::kStaged;
        return true;
    }
    // systemd-boot启动计数语法+LEFT[-DONE]（参见boot_entry_parse_tries），仅用于现役条目。
    if (e->kind != Kind::kActive || rest.size() < 7 || rest[0] != '+' || !EndsWith(rest, ".conf")) return false;
    std::string c = rest.substr(1, rest.size() - 1 - 5);
    size_t dash = c.find('-');
    if (dash == std::string::npos ? !AllDigits(c) : (!AllDigits(c.substr(0, dash)) || !AllDigits(c.substr(dash + 1))))
        return false;
    e->counted = true;
    return true;
}

// 提取efi行指向/EFI/gk3boot/<ver>/...时的<ver>目录名（涵盖外部自定义条目）。
std::string EfiDirOf(const std::string& content) {
    for (const auto& raw : android::base::Split(content, "\n")) {
        std::string line = android::base::Trim(raw);
        if (!StartsWith(line, "efi") || line.size() < 4 || (line[3] != ' ' && line[3] != '\t')) continue;
        std::string path = android::base::Trim(line.substr(3));
        std::replace(path.begin(), path.end(), '\\', '/');
        // vfat路径不区分大小写，与systemd-boot匹配方式保持一致。
        static const std::string kPfx = "/EFI/gk3boot/";
        if (path.size() <= kPfx.size() || strncasecmp(path.c_str(), kPfx.c_str(), kPfx.size()) != 0) return "";
        std::string rest = path.substr(kPfx.size());
        size_t slash = rest.find('/');
        return slash == std::string::npos ? "" : rest.substr(0, slash);
    }
    return "";
}

bool OptionsObserve(const std::string& content) {
    for (const auto& raw : android::base::Split(content, "\n")) {
        std::string line = android::base::Trim(raw);
        if (!StartsWith(line, "options")) continue;
        for (const auto& tok : android::base::Split(line, " \t"))
            if (tok == "gk3.observe=1") return true;
    }
    return false;
}

struct EspScan {
    std::vector<Gk3Entry> gk3;         // gk3boot相关条目
    bool direct[2] = {false, false};
    std::set<std::string> referenced;  // 任意.conf/.conf.staged引用的EFI/gk3boot/<ver>（小写）
    bool ok = false;
};

std::string Lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(tolower(c)); });
    return s;
}

EspScan ScanEsp() {
    EspScan s;
    std::unique_ptr<DIR, decltype(&closedir)> d(opendir(EntriesDir().c_str()), &closedir);
    if (!d) {
        PLOG(ERROR) << "gk3boot: opendir " << EntriesDir();
        return s;
    }
    while (struct dirent* de = readdir(d.get())) {
        std::string n = de->d_name;
        char slot;
        if (IsDirectEntry(n, &slot)) {
            s.direct[slot - 'a'] = true;
            continue;
        }
        if (!EndsWith(n, ".conf") && !EndsWith(n, ".conf.staged")) continue;
        std::string content;
        if (!android::base::ReadFileToString(EntriesDir() + "/" + n, &content)) {
            PLOG(WARNING) << "gk3boot: read " << n;
            continue;
        }
        std::string dir = EfiDirOf(content);
        if (!dir.empty()) s.referenced.insert(Lower(dir));
        Gk3Entry e;
        if (!ParseEntryName(n, &e)) continue;
        e.version = dir;
        e.observe = OptionsObserve(content);
        s.gk3.push_back(e);
    }
    s.ok = true;
    return s;
}


// ESP两遍对齐（先只读dry-run，确有变更才读写挂载）

// vfat读写挂载即会在磁盘置脏位，因此先只读计算变更（dry=true），仅在changed=true时二次读写挂载。
struct Pass {
    bool dry = true;
    bool changed = false;
};

// 写小文件：经<path>.new与fsync后rename，尽量缩小vfat上文件内容截断窗口。
bool WriteFileAtomic(Pass* p, const std::string& path, const std::string& data) {
    std::string have;
    if (android::base::ReadFileToString(path, &have) && have == data) return true;
    p->changed = true;
    if (p->dry) return true;
    const std::string tmp = path + ".new";
    {
        android::base::unique_fd fd(
                TEMP_FAILURE_RETRY(open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644)));
        if (fd < 0 || !android::base::WriteFully(fd.get(), data.data(), data.size()) || fsync(fd.get()) != 0) {
            PLOG(ERROR) << "gk3boot: write " << tmp;
            unlink(tmp.c_str());
            return false;
        }
    }
    if (rename(tmp.c_str(), path.c_str()) != 0) {
        PLOG(ERROR) << "gk3boot: rename " << tmp << " -> " << path;
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

bool MkdirP(const std::string& path) {
    std::string cur;
    for (const auto& part : android::base::Split(path, "/")) {
        if (part.empty()) continue;
        cur += "/" + part;
        if (mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST) {
            PLOG(ERROR) << "gk3boot: mkdir " << cur;
            return false;
        }
    }
    return true;
}

bool RemoveTree(const std::string& path) {
    std::unique_ptr<DIR, decltype(&closedir)> d(opendir(path.c_str()), &closedir);
    if (!d) return unlink(path.c_str()) == 0;
    bool ok = true;
    while (struct dirent* de = readdir(d.get())) {
        std::string n = de->d_name;
        if (n == "." || n == "..") continue;
        std::string p = path + "/" + n;
        struct stat st;
        if (lstat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
            ok = RemoveTree(p) && ok;
        } else if (unlink(p.c_str()) != 0) {
            PLOG(WARNING) << "gk3boot: unlink " << p;
            ok = false;
        }
    }
    d.reset();
    if (rmdir(path.c_str()) != 0) {
        PLOG(WARNING) << "gk3boot: rmdir " << path;
        return false;
    }
    return ok;
}

// 将want写入EFI/gk3boot/<ver>/<name>：内容一致则跳过，否则经.new、fsync、读回比对后rename。
// space_check=true时提前检查ESP剩余空间（用于fastboot.img）。
bool PutVerified(Pass* p, const std::string& ver, const std::string& name, const std::string& want, bool space_check,
                 std::string* err) {
    const std::string dir = Gk3Dir() + "/" + ver;
    const std::string dst = dir + "/" + name;
    std::string have;
    if (android::base::ReadFileToString(dst, &have) && have == want) return true;
    // 在只读dry阶段即检查空间，避免ESP空间不足时每次开机重复触发读写挂载。
    if (space_check) {
        // statvfs依赖fs_type:filesystem getattr权限（所有域默认允许）。
        struct statvfs sv;
        if (statvfs(kEspRoot, &sv) == 0) {
            uint64_t avail = static_cast<uint64_t>(sv.f_bavail) * sv.f_frsize;
            if (avail < want.size() + kFbReserve) {
                if (!p->dry)
                    LOG(ERROR) << "gk3boot: ESP has " << avail << " bytes free, " << name << " needs " << want.size()
                               << " + " << kFbReserve << " reserve; not writing it";
                *err = name + ": ESP too full";
                return false;
            }
        } else if (!p->dry) {
            PLOG(WARNING) << "gk3boot: statvfs " << kEspRoot << " (writing " << name << " anyway)";
        }
    }
    p->changed = true;
    if (p->dry) return true;
    if (!MkdirP(dir)) {
        *err = "mkdir EFI/gk3boot/" + ver + " failed";
        return false;
    }
    const std::string tmp = dst + ".new";
    {
        android::base::unique_fd fd(
                TEMP_FAILURE_RETRY(open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644)));
        if (fd < 0 || !android::base::WriteFully(fd.get(), want.data(), want.size()) || fsync(fd.get()) != 0) {
            PLOG(ERROR) << "gk3boot: write " << tmp;
            unlink(tmp.c_str());
            *err = "write " + name + " failed (ESP full?)";
            return false;
        }
    }
    std::string back;
    if (!android::base::ReadFileToString(tmp, &back) || back != want) {
        unlink(tmp.c_str());
        *err = name + " read-back mismatch";
        return false;
    }
    if (rename(tmp.c_str(), dst.c_str()) != 0) {
        PLOG(ERROR) << "gk3boot: rename " << tmp;
        unlink(tmp.c_str());
        *err = "rename " + name + " failed";
        return false;
    }
    LOG(INFO) << "gk3boot: installed " << dst << " (" << want.size() << " bytes)";
    return true;
}

// 将vendor中的gk3boot.efi部署至EFI/gk3boot/<ver>/gk3boot.efi；失败则中止本次部署。
bool InstallBinary(Pass* p, const std::string& ver, std::string* err) {
    std::string want;
    if (!android::base::ReadFileToString(kVendorEfi, &want) || want.size() < 1024 || want.compare(0, 2, "MZ") != 0) {
        *err = "vendor gk3boot.efi unreadable or not a PE";
        return false;
    }
    return PutVerified(p, ver, "gk3boot.efi", want, false, err);
}

// 部署执行端initramfs（fastboot.img，gzip cpio）至EFI/gk3boot/<ver>/fastboot.img：
//   kAbsent  vendor未携带该镜像（若ESP同版本目录残留同名文件则删除）
//   kReady   ESP上的镜像与vendor逐字节一致
//   kFailed  镜像损坏、空间不足或写入失败；仅记录*err，不阻断入口部署
enum class FbState { kAbsent, kReady, kFailed };

FbState InstallFastboot(Pass* p, const std::string& ver, std::string* err) {
    if (access(kVendorFb, F_OK) != 0) {
        const std::string stale = Gk3Dir() + "/" + ver + "/fastboot.img";
        if (access(stale.c_str(), F_OK) == 0) {
            p->changed = true;
            if (!p->dry) {
                LOG(WARNING) << "gk3boot: vendor has no fastboot.img but " << stale
                             << " exists (same version string, different file set?); removing it";
                if (unlink(stale.c_str()) != 0) PLOG(WARNING) << "gk3boot: unlink " << stale;
            }
        }
        return FbState::kAbsent;
    }
    std::string want;
    if (!android::base::ReadFileToString(kVendorFb, &want) || want.size() < 18 ||
        static_cast<unsigned char>(want[0]) != 0x1f || static_cast<unsigned char>(want[1]) != 0x8b) {
        *err = "vendor fastboot.img unreadable or not gzip";
        return FbState::kFailed;
    }
    return PutVerified(p, ver, "fastboot.img", want, true, err) ? FbState::kReady : FbState::kFailed;
}

// 生成入口BLS条目内容，须与bin/gaokun3-ota-postinstall.sh中gk3_entry_text保持一致。
// title仅使用ASCII字符以确保UEFI ConOut正常显示。
std::string EntryText(Kind kind, char slot, const std::string& ver, bool observe) {
    std::string title = kind == Kind::kPrev ? "Android (previous loader)"
                                            : (observe ? "Android (gk3boot observe)" : "Android");
    std::string sort = kind == Kind::kPrev ? "0gk3prev" : "0gk3";
    return "title      " + title + "\n" +
           "version    gk3boot-" + ver + "\n" +
           "sort-key   " + sort + "\n" +
           "efi        /EFI/gk3boot/" + ver + "/gk3boot.efi\n" +
           "options    gk3.observe=" + (observe ? "1" : "0") + " gk3.hint=" + slot +
           // action模式启用BCB分派以处理恢复出厂等请求；observe模式不启用。
           (observe ? "" : " gk3.dispatch=1") + "\n";
}

// 生成gk3boot-tools.conf内容（从systemd-boot菜单直接进入执行端），须与postinstall的gk3_tools_text一致。
std::string ToolsText(const std::string& ver) {
    return "title      Android fastboot / boot menu\n"
           "version    gk3boot-" + ver + "\n" +
           "sort-key   0gk3tools\n"
           "efi        /EFI/gk3boot/" + ver + "/gk3boot.efi\n" +
           "options    gk3.action=fastboot\n";
}

std::string ActiveName(char slot, bool counted) {
    return std::string(kActivePrefix) + slot + (counted ? "+3" : "") + ".conf";
}
std::string PrevName(char slot) { return std::string(kPrevPrefix) + slot + ".conf"; }

void RemoveEntry(Pass* p, const Gk3Entry& e) {
    p->changed = true;
    if (p->dry) return;
    std::string path = EntriesDir() + "/" + e.file;
    if (unlink(path.c_str()) != 0 && errno != ENOENT) PLOG(WARNING) << "gk3boot: unlink " << path;
    else LOG(INFO) << "gk3boot: removed entry " << e.file;
}

// 回收无任何条目引用的EFI/gk3boot/<ver>/目录（保留log/）。dry模式下由调用方传入预期引用集。
void CollectGarbage(Pass* p, const std::set<std::string>& refs) {
    std::unique_ptr<DIR, decltype(&closedir)> d(opendir(Gk3Dir().c_str()), &closedir);
    if (!d) return;
    std::vector<std::string> doomed;
    while (struct dirent* de = readdir(d.get())) {
        std::string n = de->d_name;
        if (n == "." || n == ".." || strcasecmp(n.c_str(), "log") == 0) continue;
        std::string path = Gk3Dir() + "/" + n;
        struct stat st;
        if (lstat(path.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        if (refs.count(Lower(n))) continue;
        doomed.push_back(path);
    }
    d.reset();
    if (!doomed.empty()) p->changed = true;
    if (p->dry) return;
    for (const auto& path : doomed) {
        if (RemoveTree(path)) LOG(INFO) << "gk3boot: removed unreferenced " << path;
    }
}

// 计算对齐后仍被引用的版本目录集合：保留非托管条目引用，托管条目仅保留keep_versions。
std::set<std::string> RefsAfter(const EspScan& s, const std::vector<std::string>& keep_versions) {
    std::set<std::string> refs = s.referenced;
    for (const auto& e : s.gk3) refs.erase(Lower(e.version));  // 重新计算托管条目引用
    // 外部条目可能与托管条目指向同一版本目录，重扫非托管条目以避免误删。
    std::unique_ptr<DIR, decltype(&closedir)> d(opendir(EntriesDir().c_str()), &closedir);
    if (d) {
        while (struct dirent* de = readdir(d.get())) {
            std::string n = de->d_name;
            Gk3Entry tmp;
            char slot;
            if (ParseEntryName(n, &tmp) || IsDirectEntry(n, &slot)) continue;
            if (!EndsWith(n, ".conf") && !EndsWith(n, ".conf.staged")) continue;
            std::string content;
            if (!android::base::ReadFileToString(EntriesDir() + "/" + n, &content)) continue;
            std::string dir = EfiDirOf(content);
            if (!dir.empty()) refs.insert(Lower(dir));
        }
    }
    for (const auto& v : keep_versions)
        if (!v.empty()) refs.insert(Lower(v));
    return refs;
}

enum class Mode { kOff, kObserve, kAction, kUnknown };

Mode ParseMode(const std::string& v) {
    if (v.empty() || v == "off") return Mode::kOff;
    if (v == "observe") return Mode::kObserve;
    if (v == "action") return Mode::kAction;
    return Mode::kUnknown;
}

struct EspResult {
    std::string via;               // gk3boot/gk3prev/direct
    bool bypassed = false;
    bool windows = false;          // ESP上存在bootmgfw.efi
    bool loader_replaced = false;  // 存在Windows且回落引导文件BOOTAA64.EFI与systemd-boot不一致
    bool executor = false;         // 对齐后现役action版本在ESP上具备fastboot.img
    std::string mode;              // 对齐后的模式：off/observe/action/unknown
    std::string version;
    std::string error;
};

// 移除本次启动所用现役条目文件名的+N[-M]计数后缀。
void Bless(Pass* p, const std::string& entry) {
    Gk3Entry e;
    if (!ParseEntryName(entry, &e) || e.kind != Kind::kActive || !e.counted) return;
    const std::string from = EntriesDir() + "/" + entry;
    const std::string to = EntriesDir() + "/" + ActiveName(e.slot, false);
    if (access(from.c_str(), F_OK) != 0) {
        if (!p->dry) LOG(WARNING) << "gk3boot: bless: " << entry << " is not on the ESP (renamed meanwhile?)";
        return;
    }
    p->changed = true;
    if (p->dry) return;
    if (rename(from.c_str(), to.c_str()) != 0) {
        PLOG(ERROR) << "gk3boot: bless: rename " << from << " -> " << to;
        return;
    }
    LOG(INFO) << "gk3boot: blessed " << entry << " -> " << ActiveName(e.slot, false);
}

// 对齐gk3boot-tools.conf：仅在want=true时写入指向<ver>的条目，否则删除；写失败记入*soft不阻断启动。
void AlignTools(Pass* p, const std::vector<Gk3Entry>& tools, bool want, const std::string& ver, std::string* soft) {
    if (!want) {
        for (const auto& e : tools) RemoveEntry(p, e);
        return;
    }
    if (!WriteFileAtomic(p, EntriesDir() + "/" + kToolsEntry, ToolsText(ver))) {
        *soft += (soft->empty() ? "" : "; ") + std::string("write ") + kToolsEntry + " failed";
        return;
    }
    if (!p->dry && (tools.empty() || tools[0].version != ver))
        LOG(INFO) << "gk3boot: " << kToolsEntry << " -> " << ver << " (gk3.action=fastboot)";
}

void Reconcile(Pass* p, Mode mode, EspResult* r) {
    EspScan s = ScanEsp();
    if (!s.ok) {
        r->error = "cannot list loader/entries";
        r->mode = "unknown";
        return;
    }
    std::vector<Gk3Entry> active, staged, prev, tools;
    for (const auto& e : s.gk3) {
        switch (e.kind) {
            case Kind::kActive: active.push_back(e); break;
            case Kind::kStaged: staged.push_back(e); break;
            case Kind::kPrev: prev.push_back(e); break;
            case Kind::kTools: tools.push_back(e); break;
        }
    }
    auto keep_as_is = [&]() {
        r->mode = active.empty() ? "off" : (active[0].observe ? "observe" : "action");
        r->version = active.empty() ? "" : active[0].version;
    };

    if (mode == Mode::kUnknown) {
        if (!p->dry)
            LOG(ERROR) << "gk3boot: " << kModeProp << "=" << GetProperty(kModeProp, "")
                       << " is not off|observe|action; leaving the ESP as it is";
        r->error = std::string(kModeProp) + " invalid";
        keep_as_is();
        return;
    }
    if (mode == Mode::kOff) {
        for (const auto& e : s.gk3) RemoveEntry(p, e);
        CollectGarbage(p, RefsAfter(s, {}));
        r->mode = "off";
        return;
    }

    const bool observe = mode == Mode::kObserve;
    std::string ver;
    if (!android::base::ReadFileToString(kVendorVer, &ver)) {
        r->error = "no /vendor/boot/gk3boot in this build";
        keep_as_is();
        return;
    }
    ver = android::base::Trim(ver);
    if (!ValidVersion(ver)) {
        r->error = "bad /vendor/boot/gk3boot/version";
        keep_as_is();
        return;
    }
    // 入口fail-open依赖直连条目，ESP上不存在任何直连条目时拒绝部署。
    if (!s.direct[0] && !s.direct[1]) {
        r->error = "no <machine-id>-android-x.conf on ESP";
        keep_as_is();
        return;
    }
    if (!InstallBinary(p, ver, &r->error)) {
        keep_as_is();
        return;
    }
    // 执行端镜像部署失败仅记录至fb_err并汇总到error，不阻断入口部署。
    std::string fb_err;
    const FbState fb = InstallFastboot(p, ver, &fb_err);
    if (fb == FbState::kFailed && !p->dry)
        LOG(ERROR) << "gk3boot: fastboot.img not deployed (" << fb_err << "); the loader is deployed anyway, "
                   << "gk3boot boots Android when the executor is missing";
    const bool want_tools = !observe && fb == FbState::kReady;
    auto soft = [&]() {
        if (!fb_err.empty()) r->error += (r->error.empty() ? "" : "; ") + fb_err;
    };

    bool have[2] = {false, false}, up_to_date = !active.empty(), proven = false;
    std::string old_ver = active.empty() ? "" : active[0].version;
    bool old_observe = !active.empty() && active[0].observe;
    for (const auto& e : active) {
        have[e.slot - 'a'] = true;
        if (e.version != ver || e.observe != observe) up_to_date = false;
        if (e.version != old_ver) old_ver.clear();  // 槽位条目版本不一致时不视作可保留的上一版
        if (!e.counted) proven = true;
    }
    if (!have[0] || !have[1]) up_to_date = false;

    std::string prev_ver = prev.empty() ? "" : prev[0].version;
    if (up_to_date) {
        for (const auto& e : staged) RemoveEntry(p, e);
        AlignTools(p, tools, want_tools, ver, &fb_err);
        CollectGarbage(p, RefsAfter(s, {ver, prev_ver}));
        r->mode = observe ? "observe" : "action";
        r->version = ver;
        soft();
        return;
    }

    // 现役入口为已验证的另一版本时降级保留为gk3prev；未验证（带计数）的旧版不覆盖原有gk3prev。
    if (!old_ver.empty() && old_ver != ver && proven && ValidVersion(old_ver)) {
        for (const auto& e : prev) RemoveEntry(p, e);
        for (char x : {'a', 'b'}) {
            if (!WriteFileAtomic(p, EntriesDir() + "/" + PrevName(x), EntryText(Kind::kPrev, x, old_ver, old_observe)))
                r->error = "write " + PrevName(x) + " failed";
        }
        prev_ver = old_ver;
        if (!p->dry) LOG(INFO) << "gk3boot: previous loader " << old_ver << " kept as gk3prev-android-{a,b}.conf";
    }

    // 先写入带+3计数的新现役条目再删除旧条目，避免写入中断导致无可用入口。
    for (char x : {'a', 'b'}) {
        if (!WriteFileAtomic(p, EntriesDir() + "/" + ActiveName(x, true), EntryText(Kind::kActive, x, ver, observe))) {
            r->error = "write " + ActiveName(x, true) + " failed";
            keep_as_is();
            soft();
            return;  // 保留旧现役条目与gk3boot-tools.conf
        }
    }
    // 新现役条目就绪后再同步gk3boot-tools.conf。
    AlignTools(p, tools, want_tools, ver, &fb_err);
    for (const auto& e : active) {
        if (e.file != ActiveName(e.slot, true)) RemoveEntry(p, e);
    }
    for (const auto& e : staged) RemoveEntry(p, e);
    CollectGarbage(p, RefsAfter(s, {ver, prev_ver}));
    if (!p->dry)
        LOG(INFO) << "gk3boot: active loader now " << ver << " (" << (observe ? "observe" : "action")
                  << "), entries gk3boot-android-{a,b}+3.conf";
    r->mode = observe ? "observe" : "action";
    r->version = ver;
    soft();
}

// 单遍执行bless与ESP对齐；dry模式下通过p->changed返回是否需要写入。
EspResult OnePass(Pass* p, const std::string& entry, Mode mode) {
    EspResult r;
    r.via = entry.empty() ? "direct" : StartsWith(entry, kPrevPrefix) ? "gk3prev" : "gk3boot";
    MountedEsp esp(p->dry);
    if (!esp.ok()) {
        r.error = "cannot mount ESP";
        r.mode = "unknown";
        return r;
    }
    // 在对齐前检查bypassed：ESP已有现役条目但本次为直连启动。
    EspScan before = ScanEsp();
    bool had_active = false;
    for (const auto& e : before.gk3) had_active |= e.kind == Kind::kActive;
    r.bypassed = mode != Mode::kOff && had_active && entry.empty();

    if (!entry.empty()) Bless(p, entry);
    Reconcile(p, mode, &r);
    // 只读探测Windows启动器、回落引导文件一致性及执行端可用状态；有写入时以第二遍结果为准。
    const std::string root = kEspRoot;
    r.windows = access((root + kBootmgfw).c_str(), F_OK) == 0;
    if (r.windows) {
        std::string a, b;
        if (android::base::ReadFileToString(root + kFallbackLoader, &a) &&
            android::base::ReadFileToString(root + kSdBoot, &b) && !b.empty())
            r.loader_replaced = a != b;
    }
    r.executor = r.mode == "action" && !r.version.empty() &&
                 access((Gk3Dir() + "/" + r.version + "/fastboot.img").c_str(), F_OK) == 0;
    return r;
}

EspResult DoEsp(const std::string& entry, Mode mode) {
    Pass dry;
    EspResult r = OnePass(&dry, entry, mode);
    if (r.bypassed)
        LOG(WARNING) << "gk3boot: loader entries are on the ESP but this boot did not go through gk3boot "
                        "(entry counter used up, direct entry picked in the menu, or fail-open)";
    if (!dry.changed) {
        LOG(INFO) << "gk3boot: ESP already in the wanted state (mode=" << r.mode << " version=" << r.version
                  << "), mounted read-only, nothing written";
        return r;
    }
    Pass real;
    real.dry = false;
    EspResult w = OnePass(&real, entry, mode);
    w.bypassed = r.bypassed;  // 以首遍开机时的状态为准
    return w;
}

void Worker() {
    if (!GetProperty(std::string(kOutPrefix) + "done", "").empty()) {
        LOG(INFO) << "gk3boot: boot-completed work already done this boot (HAL restarted?)";
        return;
    }
    android::base::WaitForProperty(kTrigger, "1");

    const std::string entry = GetProperty("ro.boot.gk3boot.entry", "");
    const std::string event = GetProperty("ro.boot.gk3boot.event", "");
    const Mode mode = ParseMode(GetProperty(kModeProp, ""));
    LOG(INFO) << "gk3boot: boot completed; entry=" << (entry.empty() ? "<direct>" : entry)
              << " event=" << (event.empty() ? "-" : event) << " " << kModeProp << "="
              << GetProperty(kModeProp, "<unset>");

    RecResult rec = ClearStreakAndTakeEvents();
    std::vector<std::string> notify = rec.notify;
    // 无有效GK3记录时（observe模式不写misc）退回cmdline的event；有记录时以事件环为准避免重复通知。
    if (!rec.valid && event == "fallback") notify.push_back(event);

    EspResult esp = DoEsp(entry, mode);
    if (esp.windows && esp.loader_replaced) {
        // 仅通知不自动覆盖，避免修改默认引导文件触发BitLocker恢复。
        LOG(WARNING) << "gk3boot: " << kFallbackLoader << " differs from " << kSdBoot
                     << " (Windows replaced the fallback loader?); NOT repairing";
        notify.push_back("loader_replaced");
    }

    std::string err = rec.error;
    if (!esp.error.empty()) err += (err.empty() ? "" : "; ") + esp.error;
    if (!err.empty()) LOG(ERROR) << "gk3boot: " << err;

    Out("via", esp.via);
    Out("event", event);
    Out("notify", android::base::Join(notify, ","));
    Out("bypassed", esp.bypassed ? "1" : "0");
    Out("streak", rec.streak < 0 ? "" : std::to_string(rec.streak));
    Out("mode", esp.mode);
    Out("version", esp.version);
    Out("windows", esp.windows ? "1" : "0");
    Out("default", rec.valid ? OsName(rec.default_os) : "unknown");
    Out("default_pending", rec.valid ? SetdefName(rec.pending) : "");
    const bool dispatch = GetProperty("ro.boot.gk3boot.dispatch", "") == "1";
    Out("menu", dispatch && esp.via == "gk3boot" && esp.executor ? "1" : "0");
    Out("error", err);
    Out("done", std::to_string(time(nullptr)) + "-" + std::to_string(getpid()));
}

// 双系统请求处理与关机标记

bool EspHasWindows(std::string* err) {
    MountedEsp esp(true);
    if (!esp.ok()) {
        *err = "esp";
        return false;
    }
    return access((std::string(kEspRoot) + kBootmgfw).c_str(), F_OK) == 0;
}

std::string HandleRequest(const std::string& req) {
    gk3_setdef sd = GK3_SETDEF_NONE;
    if (req == "default_windows") sd = GK3_SETDEF_WINDOWS;
    else if (req == "default_android") sd = GK3_SETDEF_ANDROID;
    else if (req != "next_windows") return "error:unknown-request";
    if (sd != GK3_SETDEF_ANDROID) {
        std::string e;
        bool win = EspHasWindows(&e);
        if (!e.empty()) return "error:" + e;
        if (!win) return "error:no-windows";
    }
    bool valid = false;
    std::string err;
    bool ok = RecRmw(
            [&](uint8_t* rec) {
                if (sd == GK3_SETDEF_NONE)
                    gk3_rec_set_next(rec, GK3_NEXT_WINDOWS, 0);
                else
                    gk3_rec_put_set_default_req(rec, sd);
                return true;
            },
            &valid, &err);
    if (!ok) {
        LOG(ERROR) << "gk3boot: request " << req << ": " << err;
        return "error:misc";
    }
    if (!valid) return "error:no-record";
    LOG(INFO) << "gk3boot: request " << req << " written to the GK3 record (read back OK); the loader acts on it "
              << "at the next boot";
    if (sd != GK3_SETDEF_NONE) Out("default_pending", SetdefName(sd));
    return "ok";
}

void RequestWorker() {
    unsigned n = 0;
    for (;;) {
        android::base::WaitForProperty(kRingProp, "1");
        SetProperty(kRingProp, "0");
        const std::string req = GetProperty(kReqProp, "");
        const std::string res = HandleRequest(req);
        Out("ack", req + ":" + res + ":" + std::to_string(getpid()) + "-" + std::to_string(++n));
    }
}

}  // namespace

void StartBootCompletedWorker() {
    std::thread(Worker).detach();
    std::thread(RequestWorker).detach();  // 处理Parts的双系统切换与默认系统请求
}

int MarkPoweroffMain() {
    alarm(5);  // 超时5秒强制退出，避免阻塞init关机流程
    const std::string pc = GetProperty("sys.powerctl", "");
    const std::string mode = GetProperty("ro.boot.gk3boot.mode", "");
    if (mode != "action") {
        LOG(INFO) << "gk3boot: mark-poweroff: this boot did not come through the loader in action mode (mode="
                  << (mode.empty() ? "<none>" : mode) << "); nothing to mark";
        return 0;
    }
    bool valid = false, marked = false;
    std::string err;
    bool ok = RecRmw([&](uint8_t* rec) { return marked = gk3_rec_mark_poweroff(rec, pc.c_str()); }, &valid, &err);
    if (!ok)
        LOG(ERROR) << "gk3boot: mark-poweroff: " << err << " (next power-on boots Android)";
    else
        LOG(INFO) << "gk3boot: mark-poweroff: sys.powerctl=" << pc << ": "
                  << (!valid ? "no GK3 record" : marked ? "clean_poweroff set (next power-on goes to Windows)"
                                                        : "not marked (not a shutdown, or the default is not Windows)");
    return 0;
}

}  // namespace gaokun3
