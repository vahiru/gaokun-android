#!/system/bin/sh
# A/B OTA postinstall脚本：将目标槽位boot镜像中的内核、ramdisk与DTB同步至ESP。
#
# 本机采用UEFI+systemd-boot引导，无法直接加载Android boot分区镜像，因此需将
# boot_<slot>解包至ESP对应槽位目录（boot分区为源，ESP文件为派生副本）。
# 双槽BLS条目固定指向各自的slot_a/slot_b目录，更新时仅修改目标槽位文件，不影响回滚。
# recovery无独立分区，其ramdisk随vendor分发，启用后同样部署至ESP并生成BLS条目。
# 待独立EFI加载器接管boot镜像解析与选槽后，本脚本及相关派生文件将退役。
#
# 参数由update_engine传入（system/update_engine/payload_consumer/postinstall_runner_action.cc）：
#   argv[1] = target_slot（0对应_a，1对应_b），argv[2] = 状态fd
# 任何关键步骤失败均返回非0以中止OTA，避免出现新system搭配旧内核的不一致状态。
set -u

TARGET_SLOT="${1:-}"
case "$TARGET_SLOT" in
    0) SUFFIX=a ;;
    1) SUFFIX=b ;;
    *) echo "postinstall: 目标槽位参数无效: '$TARGET_SLOT'"; exit 1 ;;
esac

# 脚本随新vendor分区挂载于/postinstall，同目录下的解包工具与新boot镜像格式一致。
HERE="$(dirname "$0")"
EXTRACT="$HERE/gaokun3-bootimg-extract"
BOOT_DEV="/dev/block/by-name/boot_$SUFFIX"
ESP_DEV=/dev/block/by-name/esp
MNT=/mnt/gaokun3_ota_esp

log()  { echo "postinstall: $*"; }
fail() { log "失败: $*"; [ -n "${MOUNTED:-}" ] && { sync; umount "$MNT" 2>/dev/null; }; exit 1; }

log "目标槽位 = _$SUFFIX"

[ -x "$EXTRACT" ] || fail "$EXTRACT 不存在或不可执行"
[ -e "$BOOT_DEV" ] || fail "$BOOT_DEV 不存在（boot_a/boot_b 分区建了吗？）"
# 定位包含Android启动项的ESP设备：
# 优先检查by-name候选节点（esp与Windows共用的EFI_system_partition，均已在file_contexts标注），
# 并通过只读挂载校验loader/entries/*-android-*.conf以区分独立Windows ESP。
# 若候选均未命中，则扫描全部vfat分区（enforcing模式下因domain.te限制通用block_device访问会失败），
# 最终回退至首个存在的命名候选。
find_esp() {
    # stdout作为函数返回值（ESP_DEV=$(find_esp)），日志须输出至stderr。
    # 此处仅用于识别Android ESP，无需排除gk3boot/gk3prev条目。
    PROBE=/mnt/gaokun3_esp_probe; mkdir -p "$PROBE" || return 1
    NAMED=""
    for n in esp EFI_system_partition; do
        d=/dev/block/by-name/$n
        [ -e "$d" ] || continue
        [ -n "$NAMED" ] || NAMED=$d
        mount -o ro -t vfat "$d" "$PROBE" 2>/dev/null || continue
        if ls "$PROBE"/loader/entries/*-android-*.conf >/dev/null 2>&1; then
            umount "$PROBE"; echo "$d"; return 0
        fi
        umount "$PROBE"
    done
    log "by-name 候选（esp / EFI_system_partition）里没有带 android 启动项的，改为按内容探测全部 vfat 分区（enforcing 下会失败）" >&2
    for d in /dev/block/nvme*n*p* /dev/block/sd*[0-9] /dev/block/mmcblk*p*; do
        [ -b "$d" ] || continue
        toybox blkid "$d" 2>/dev/null | grep -q 'TYPE="vfat"' || continue
        mount -o ro -t vfat "$d" "$PROBE" 2>/dev/null || continue
        if ls "$PROBE"/loader/entries/*-android-*.conf >/dev/null 2>&1; then
            umount "$PROBE"; log "按内容找到 ESP = $d" >&2; echo "$d"; return 0
        fi
        umount "$PROBE"
    done
    # 回退策略：按内容未命中时使用首个存在的by-name候选。
    [ -n "$NAMED" ] && { log "按内容没找到，退回用 $NAMED" >&2; echo "$NAMED"; return 0; }
    return 1
}
ESP_DEV=$(find_esp) || fail "找不到 ESP：没有 /dev/block/by-name/esp（PARTLABEL=esp），扫描 vfat 分区也没有含 loader/entries/*-android-*.conf 的那个"

mkdir -p "$MNT" || fail "mkdir $MNT"
mount -t vfat "$ESP_DEV" "$MNT" || fail "挂载 ESP"
MOUNTED=1

# 从目标槽位的直连BLS条目反推<machine-id>目录，避免与其他systemd-boot系统共用ESP时写错目录。
# 仅匹配<32位小写十六进制>-android-<槽>.conf，排除无linux行的gk3boot/gk3prev EFI条目；
# 直连条目必须恰好存在一个且linux行严格匹配/<MID>/android/slot_<槽>/Image，否则中止OTA。
# 匹配规则与tools/gk3boot/efi/boot/gk3boot.c（direct_cb）及installer/backend/src/linux/apply.c（esp_pick_mid）保持一致。
# $1=条目文件名（不含目录），$2=槽位字母；为直连条目时返回0。
is_direct_entry() {
    _id=${1%-android-"$2".conf}
    [ "$_id" != "$1" ] && [ "${#_id}" -eq 32 ] || return 1
    case "$_id" in *[!0-9a-f]*) return 1 ;; esac
    return 0
}
ENTS=""; NENT=0
for e in "$MNT"/loader/entries/*-android-"$SUFFIX".conf; do
    [ -f "$e" ] || continue
    is_direct_entry "${e##*/}" "$SUFFIX" || continue
    ENTS="$ENTS ${e##*/}"; NENT=$((NENT + 1)); ENT=$e
done
[ "$NENT" = 1 ] || fail "ESP 上 <machine-id>-android-$SUFFIX.conf 直连启动项有 $NENT 个（${ENTS:- 无}）—— 要恰好一个，才知道内核该写进哪个目录。多出来的那个请用安装器 live 清理（或改名成 .conf.disabled）"
KPATH=$(sed -n 's/^linux[[:space:]][[:space:]]*//p' "$ENT" | head -1 | tr -d '\r' | sed 's/[[:space:]]*$//')
# 去除systemd-boot允许的行尾空白。
case "$KPATH" in
    /*/android/slot_"$SUFFIX"/Image) ;;
    *) fail "启动项 ${ENT##*/} 的 linux 行是 '$KPATH'，不是 /<目录>/android/slot_$SUFFIX/Image —— 不知道该往哪写" ;;
esac
MID=${KPATH#/}; MID=${MID%%/*}
# 反向校验单层目录结构，防止/x/y/android/slot_<槽>/Image这类嵌套路径误匹配。
[ "$KPATH" = "/$MID/android/slot_$SUFFIX/Image" ] || fail "启动项 ${ENT##*/} 的 linux 行 '$KPATH' 不是 /<目录>/android/slot_$SUFFIX/Image 这一层结构 —— 不知道该往哪写"
[ -n "$MID" ] && [ -d "$MNT/$MID" ] || fail "启动项 ${ENT##*/} 指向的目录 /$MID 在 ESP 上不存在"
DEST="$MNT/$MID/android/slot_$SUFFIX"
mkdir -p "$DEST" || fail "mkdir $DEST"
log "启动项 = ${ENT##*/} → 目标目录 = $DEST"

# 仅在显式开启recovery启动项时才部署约15MB的recovery-ramdisk.img。
# 未开启时在空间检查前先清理目标槽旧recovery条目及所有未被启动项引用的recovery-ramdisk.img，
# 不触碰Image/ramdisk.img/gaokun3.dtb，确保回滚不受影响。
REC_ON=0
[ "$(getprop persist.vendor.gaokun3.recovery_entry 2>/dev/null)" = "1" ] && REC_ON=1
if [ "$REC_ON" = 0 ]; then
    # 先移除目标槽的旧recovery条目，以便解除其对ramdisk的引用并回收空间。
    REC_ENT_T="$MNT/loader/entries/$MID-recovery-$SUFFIX.conf"
    [ -f "$REC_ENT_T" ] && rm -f "$REC_ENT_T" && log "recovery 启动项没开 ⇒ 删掉旧的 ${REC_ENT_T##*/}"
    for sl in a b; do
        r="$MNT/$MID/android/slot_$sl/recovery-ramdisk.img"
        [ -f "$r" ] || continue
        if grep -qs "slot_$sl/recovery-ramdisk.img" "$MNT"/loader/entries/*.conf; then
            log "slot_$sl 的 recovery-ramdisk.img 还被启动项引用，保留"
        else
            rm -f "$r" && log "recovery 启动项没开 ⇒ 删掉 slot_$sl 里用不上的 recovery-ramdisk.img"
        fi
    done
fi

# 写入前校验ESP剩余空间（300MiB ESP还需容纳约73MiB的固件Persisted_Capsules.bin），
# 空间不足则立即中止，避免写出截断的内核镜像。目标槽将被覆盖的旧文件计入可用空间。
avail_kb=$(df -k "$MNT" | tail -1 | awk '{print $4}')
# 仅在REC_ON=1会重写recovery-ramdisk.img时才将其计入可覆盖空间。
OVERWRITE="Image ramdisk.img gaokun3.dtb"
[ "$REC_ON" = 1 ] && OVERWRITE="$OVERWRITE recovery-ramdisk.img"
for f in $OVERWRITE; do
    [ -f "$DEST/$f" ] && avail_kb=$((avail_kb + $(stat -c%s "$DEST/$f") / 1024))
done
log "可用（含将被覆盖的旧文件）约 ${avail_kb} KB"
# zboot内核(约13MB)+ramdisk(约13MB)+dtb(0.2MB)+recovery ramdisk(约15MB)约42MB，预留56MiB余量；
# 不部署recovery时门槛相应减去15MiB。
need_kb=57344
[ "$REC_ON" = 0 ] && need_kb=$((need_kb - 15360))
# 启用gk3boot时追加本次待写入版本（gk3boot.efi、可选fastboot.img及16KB条目余量）所需空间；
# 已部署的现役与gk3prev目录已计入df已用量，激活时由HAL回收无引用的旧版本。
GK3_PROP=persist.vendor.gaokun3.gk3boot
GK3_MODE=$(getprop "$GK3_PROP" 2>/dev/null); [ -n "$GK3_MODE" ] || GK3_MODE=off
GK3_SRC="$HERE/../boot/gk3boot"
case "$GK3_MODE" in
    observe|action)
        if [ -f "$GK3_SRC/gk3boot.efi" ]; then
            need_kb=$((need_kb + $(stat -c%s "$GK3_SRC/gk3boot.efi") / 1024 + 16))
            [ -f "$GK3_SRC/fastboot.img" ] && need_kb=$((need_kb + $(stat -c%s "$GK3_SRC/fastboot.img") / 1024 + 1))
        fi ;;
esac
[ "$avail_kb" -gt "$need_kb" ] || \
    fail "ESP 空间不足（需约 $((need_kb / 1024)) MB）。清掉 <ESP>/$MID/android/ 下的 *.bak-* 再试"

# 解包工具内部采用临时文件原子替换，并逐段校验长度。输出中的first_stage_ramdisk=yes表示recovery放在boot里
# （ramdisk带first_stage_ramdisk/，判据与gk3boot.efi相同），直连条目正常启动须带androidboot.force_normal_boot=1。
XOUT=$("$EXTRACT" "$BOOT_DEV" "$DEST"); XRC=$?
printf '%s\n' "$XOUT"
[ "$XRC" = 0 ] || fail "从$BOOT_DEV解包失败"
FNB=0
case "$XOUT" in *first_stage_ramdisk=yes*) FNB=1 ;; esac

# 将boot.img中的cmdline同步至目标槽直连条目的options行，保证BOARD_KERNEL_CMDLINE变更随OTA生效。
# 采用临时文件原子替换；若cmdline.txt缺失或为空则保留原options。
if [ -s "$DEST/cmdline.txt" ] && [ -f "$ENT" ]; then
    NEWCMD=$(tr -d '\r\n' < "$DEST/cmdline.txt")
    case " $NEWCMD " in
        *" androidboot.slot_suffix="*) ;;                       # 避免重复添加slot_suffix
        *) NEWCMD="$NEWCMD androidboot.slot_suffix=_$SUFFIX" ;;
    esac
    # 直连条目不经过gk3boot.efi，由条目自身携带正常启动参数（与gk3boot.efi、gk3-fastbootd、安装器相同）
    if [ "$FNB" = 1 ]; then
        case " $NEWCMD " in
            *" androidboot.force_normal_boot="*) ;;
            *) NEWCMD="$NEWCMD androidboot.force_normal_boot=1" ;;
        esac
    fi
    if awk -v cmd="$NEWCMD" '/^options[[:space:]]/ { print "options    " cmd; next } { print }'            "$ENT" > "$ENT.new" && grep -q "^options " "$ENT.new"; then
        mv -f "$ENT.new" "$ENT"
        log "启动项 options 已同步为 boot.img 的 cmdline（$(wc -c < "$DEST/cmdline.txt") 字节）"
    else
        rm -f "$ENT.new"
        log "⚠️ 同步 options 失败，保留旧启动项（内核仍能起，但 cmdline 改动不会生效）"
    fi
else
    log "⚠️ 没有 cmdline.txt 或找不到 $ENT，启动项 options 未更新"
fi

# 同步旧版安装器创建的救援条目options（<MID>-rescue.conf复用slot_a内核，<MID>-rescue-b.conf复用slot_b内核）：
# 去除androidboot.*、init=*、firmware_class.path=*，追加loglevel=3 panic=10 gk3.squash=/gaokun3/rescue.squashfs
# （与tools/gk3boot/test/postinstall/run.sh校验规则一致）。
# 仅处理linux行指向本槽Image且含gk3.squash=/gaokun3/rescue.squashfs的条目；若目标为b槽且缺少rescue-b条目则自动派生，
# 同时将旧标题"(runs from RAM)"修正为"(slot <槽> kernel)"。本节失败仅记日志，不中止OTA。
rescue_cmdline() {   # $1=Android cmdline
    _rk=""
    set -f
    for _t in $1; do
        case "$_t" in androidboot.*|init=*|firmware_class.path=*) ;; *) _rk="$_rk$_t " ;; esac
    done
    set +f
    echo "${_rk}loglevel=3 panic=10 gk3.squash=/gaokun3/rescue.squashfs"
}
rescue_ours() {   # $1=条目路径 $2=槽位字母；匹配安装器生成且复用该槽内核的救援条目时返回0
    _rl=$(sed -n 's/^linux[[:space:]][[:space:]]*//p' "$1" | head -1 | tr -d '\r' | sed 's/[[:space:]]*$//')
    [ "$_rl" = "/$MID/android/slot_$2/Image" ] || return 1
    grep -qE '^options[[:space:]].*gk3\.squash=/gaokun3/rescue\.squashfs([[:space:]]|$)' "$1"
}
RESC_OLD_TITLE="gaokun3 rescue (runs from RAM)"
RA="$MNT/loader/entries/$MID-rescue.conf"; RB="$MNT/loader/entries/$MID-rescue-b.conf"
if [ -s "$DEST/cmdline.txt" ] && [ -f "$RA" ]; then
    RCMD=$(rescue_cmdline "$(tr -d '\r\n' < "$DEST/cmdline.txt")")
    if [ "$SUFFIX" = b ] && [ ! -e "$RB" ] && rescue_ours "$RA" a; then
        if sed -e "s|^title .*|title      gaokun3 rescue (slot b kernel)|" -e "s|^version .*|version    gaokun3-rescue-b|" \
               -e "s|^sort-key .*|sort-key   linux2|" -e "s|^\(linux[[:space:]].*\)/android/slot_a/|\1/android/slot_b/|" \
               -e "s|^\(devicetree[[:space:]].*\)/android/slot_a/|\1/android/slot_b/|" "$RA" > "$RB.new" &&
           grep -q "^linux .*/android/slot_b/Image" "$RB.new" && mv -f "$RB.new" "$RB"; then
            log "救援条目：从 ${RA##*/} 派生了借 slot_b 内核的 ${RB##*/}（INST-17）"
        else
            rm -f "$RB.new"; log "⚠️ 派生 ${RB##*/} 失败（救援系统仍可从 ${RA##*/} 进）"
        fi
    fi
    for e in "$MNT/loader/entries/$MID"-rescue*.conf; do
        [ -f "$e" ] || continue
        rescue_ours "$e" "$SUFFIX" || continue
        if awk -v cmd="$RCMD" -v old="$RESC_OLD_TITLE" -v sl="$SUFFIX" '
               /^options[[:space:]]/ { print "options    " cmd; next }
               /^title[[:space:]]/ { t = $0; sub(/^title[[:space:]]+/, "", t); if (t == old) { print "title      gaokun3 rescue (slot " sl " kernel)"; next } }
               { print }' "$e" > "$e.new" && grep -q "^options " "$e.new"; then
            if cmp -s "$e.new" "$e"; then rm -f "$e.new"
            elif mv -f "$e.new" "$e"; then log "救援条目 ${e##*/}：options 已同步为 boot.img 的 cmdline（按安装器的规则派生）"
            else rm -f "$e.new"; log "⚠️ 救援条目 ${e##*/} 的 options 没同步上（救援系统用旧 cmdline 起，仍可用）"; fi
        else
            rm -f "$e.new"; log "⚠️ 救援条目 ${e##*/} 的 options 没同步上（救援系统用旧 cmdline 起，仍可用）"
        fi
    done
fi

# 统一启动入口gk3boot.efi部署（详见tools/gk3boot/README.md），由persist.vendor.gaokun3.gk3boot控制（默认off）：
# - off：删除所有gk3boot-android-*、gk3prev-android-*（含.staged）与gk3boot-tools.conf，回退至直连条目；
#   EFI/gk3boot/<ver>/目录留待新槽boot_control HAL回收（postinstall运行于旧槽策略下，无vfat:dir rmdir权限）。
# - observe/action：从新vendor的boot/gk3boot/同步gk3boot.efi及可选fastboot.img至EFI/gk3boot/<ver>/（.new->sync->cmp->mv）；
#   fastboot.img写入失败不阻塞入口部署。尚无现役入口时直接写入gk3boot-android-{a,b}+3.conf（连续3次启动失败自动回退直连条目）；
#   版本与模式一致时保持不变；否则写入.staged由新槽HAL在开机完成后激活并将旧版转为gk3prev。
#   gk3boot-tools.conf跟随现役版本，仅在action模式且fastboot.img就绪时写入，暂存.staged期间不修改。
# 条目格式须与boot_control/Gk3Boot.cpp的EntryText/ToolsText逐字节一致。本节失败不中止OTA。
gk3_entry_text() {   # $1=active|prev $2=槽位 $3=版本 $4=observe(0|1)
    if [ "$1" = prev ]; then _gt="Android (previous loader)"; _gk=0gk3prev
    elif [ "$4" = 1 ]; then _gt="Android (gk3boot observe)"; _gk=0gk3
    else _gt="Android"; _gk=0gk3; fi
    # action模式追加gk3.dispatch=1（与boot_control/Gk3Boot.cpp的EntryText保持一致）。
    if [ "$4" = 1 ]; then _gd=""; else _gd=" gk3.dispatch=1"; fi
    printf 'title      %s\nversion    gk3boot-%s\nsort-key   %s\nefi        /EFI/gk3boot/%s/gk3boot.efi\noptions    gk3.observe=%s gk3.hint=%s%s\n' \
        "$_gt" "$3" "$_gk" "$3" "$4" "$2" "$_gd"
}
gk3_put() {   # $1=目标路径 $2..=gk3_entry_text参数；通过.new原子替换
    gk3_entry_text "$2" "$3" "$4" "$5" > "$1.new" && mv -f "$1.new" "$1" && return 0
    rm -f "$1.new"; return 1
}
gk3_tools_text() {   # $1=版本；生成gk3boot-tools.conf正文（无计数及gk3.hint/gk3.observe）
    printf 'title      Android fastboot / boot menu\nversion    gk3boot-%s\nsort-key   0gk3tools\nefi        /EFI/gk3boot/%s/gk3boot.efi\noptions    gk3.action=fastboot\n' \
        "$1" "$1"
}
gk3_tools() {   # 同步gk3boot-tools.conf：action且_gfb=1时指向$GV，否则删除；失败仅记日志
    _gtf="$GK3_ENT/gk3boot-tools.conf"
    if [ "$GK3_MODE" = action ] && [ "$_gfb" = 1 ]; then
        gk3_tools_text "$GV" > "$_gtf.new" || { rm -f "$_gtf.new"; log "⚠️ 统一启动入口：写 gk3boot-tools.conf 失败（菜单里暂时没有 fastboot 项，入口不受影响）"; return 0; }
        if cmp -s "$_gtf.new" "$_gtf"; then
            rm -f "$_gtf.new"
        elif mv -f "$_gtf.new" "$_gtf"; then
            log "统一启动入口：gk3boot-tools.conf → ${GV}（菜单里的 Android fastboot / boot menu）"
        else
            rm -f "$_gtf.new"; log "⚠️ 统一启动入口：写 gk3boot-tools.conf 失败（菜单里暂时没有 fastboot 项，入口不受影响）"
        fi
    elif [ -f "$_gtf" ]; then
        rm -f "$_gtf" && log "统一启动入口：模式 ${GK3_MODE}、执行端就位 = ${_gfb} ⇒ 删掉 gk3boot-tools.conf"
    fi
    return 0
}
# recovery放在boot里（FNB=1）时，只有认得这种结构的入口才能把新槽正常启动起来：它的二进制里有
# androidboot.force_normal_boot这个参数名（core/src/cmdline.c）。不认得的入口经它开机只会进recovery，新槽开不了机，
# HAL也就没有机会激活.staged。所以在部署的任何一步之前，先删掉指向这类入口的gk3prev条目（systemd-boot在入口计数
# 用完后会落到它）与现役条目、.staged：之后新版写成了就直接启用，没写成（vendor不带入口、写ESP失败等）则由直连条目
# 启动新槽（直连条目上面已加了参数）。删了现役条目时置_grepl=1。
gk3_rab_guard() {
    _grepl=0
    [ "$FNB" = 1 ] || return 0
    for _ge in "$GK3_ENT"/gk3prev-android-*; do
        [ -f "$_ge" ] || continue
        _gp=$(sed -n 's/^efi[[:space:]][[:space:]]*//p' "$_ge" | head -1 | tr -d '\r' | sed 's/[[:space:]]*$//')
        grep -qF androidboot.force_normal_boot "$MNT$_gp" 2>/dev/null && continue
        rm -f "$_ge" && log "统一启动入口：${_ge##*/}指向的入口不认得recovery放在boot里的结构，删掉"
    done
    _gold=0
    for _ge in "$GK3_ENT"/gk3boot-android-*.conf; do
        [ -f "$_ge" ] || continue
        _gp=$(sed -n 's/^efi[[:space:]][[:space:]]*//p' "$_ge" | head -1 | tr -d '\r' | sed 's/[[:space:]]*$//')
        grep -qF androidboot.force_normal_boot "$MNT$_gp" 2>/dev/null || _gold=1
    done
    if [ "$_gold" = 1 ]; then
        rm -f "$GK3_ENT"/gk3boot-android-*.conf "$GK3_ENT"/gk3boot-android-*.conf.staged
        _grepl=1
        log "统一启动入口：现役入口不认得recovery放在boot里的结构，删掉它的条目（不暂存新版）"
    fi
    return 0
}
gk3_deploy() {
    GK3_ENT="$MNT/loader/entries"
    gk3_rab_guard
    case "$GK3_MODE" in
        off)
            _gn=0
            for _ge in "$GK3_ENT"/gk3boot-android-* "$GK3_ENT"/gk3prev-android-* "$GK3_ENT"/gk3boot-tools.conf; do
                [ -f "$_ge" ] || continue
                rm -f "$_ge" && _gn=$((_gn + 1))
            done
            [ "$_gn" = 0 ] || log "统一启动入口：$GK3_PROP=off ⇒ 删掉 $_gn 个入口条目（EFI/gk3boot/ 下的目录由新槽开机完成时回收）"
            return 0 ;;
        observe) _gobs=1 ;;
        action)  _gobs=0 ;;
        *) log "⚠️ 统一启动入口：$GK3_PROP='$GK3_MODE' 不是 off|observe|action，不动 ESP 上的入口"; return 0 ;;
    esac
    if [ ! -f "$GK3_SRC/gk3boot.efi" ] || [ ! -f "$GK3_SRC/version" ]; then
        log "统一启动入口：新 vendor 里没有 boot/gk3boot/（这一版不带入口），不动 ESP 上的入口"
        return 0
    fi
    GV=$(head -n 1 "$GK3_SRC/version" | tr -d '\r')
    case "$GV" in
        ''|*[!A-Za-z0-9._+-]*|log|LOG|.|..) log "⚠️ 统一启动入口：vendor 里的版本串 '$GV' 不合法，不部署"; return 0 ;;
    esac
    [ "${#GV}" -le 64 ] || { log "⚠️ 统一启动入口：版本串太长，不部署"; return 0; }

    # 匹配现役条目（gk3boot-android-<槽>[+N[-M]].conf；.staged不以.conf结尾，不会被匹配）。
    _ghave=0; _gsame=1
    for _ge in "$GK3_ENT"/gk3boot-android-*.conf; do
        [ -f "$_ge" ] || continue
        _ghave=1
        grep -qF "/EFI/gk3boot/$GV/gk3boot.efi" "$_ge" || _gsame=0
        if grep -qE '^options[[:space:]].*gk3\.observe=1([[:space:]]|$)' "$_ge"; then _go=1; else _go=0; fi
        [ "$_go" = "$_gobs" ] || _gsame=0
    done

    _gd="$MNT/EFI/gk3boot/$GV"
    if ! cmp -s "$GK3_SRC/gk3boot.efi" "$_gd/gk3boot.efi" 2>/dev/null; then
        if mkdir -p "$_gd" && cp "$GK3_SRC/gk3boot.efi" "$_gd/gk3boot.efi.new" && sync &&
           cmp -s "$GK3_SRC/gk3boot.efi" "$_gd/gk3boot.efi.new" && mv -f "$_gd/gk3boot.efi.new" "$_gd/gk3boot.efi"; then
            log "统一启动入口：写好 EFI/gk3boot/$GV/gk3boot.efi（$(stat -c%s "$_gd/gk3boot.efi") 字节，读回一致）"
        else
            rm -f "$_gd/gk3boot.efi.new"
            log "⚠️ 统一启动入口：写 EFI/gk3boot/$GV/gk3boot.efi 失败（ESP 满了？）—— 这次不部署，直连条目照常可用"
            return 0
        fi
    fi

    # 同步执行端fastboot.img；写入失败仅记日志，不影响gk3boot启动Android。
    # 仅当ESP上的fastboot.img与vendor一致（_gfb=1）时才生成gk3boot-tools.conf。
    _gfb=0
    if [ ! -f "$GK3_SRC/fastboot.img" ]; then
        log "统一启动入口：这一版 vendor 不带执行端 fastboot.img（入口照常部署，菜单里没有 fastboot 项）"
    elif cmp -s "$GK3_SRC/fastboot.img" "$_gd/fastboot.img" 2>/dev/null; then
        _gfb=1
    elif cp "$GK3_SRC/fastboot.img" "$_gd/fastboot.img.new" && sync &&
         cmp -s "$GK3_SRC/fastboot.img" "$_gd/fastboot.img.new" && mv -f "$_gd/fastboot.img.new" "$_gd/fastboot.img"; then
        _gfb=1
        log "统一启动入口：写好 EFI/gk3boot/$GV/fastboot.img（$(stat -c%s "$_gd/fastboot.img") 字节，读回一致）"
    else
        rm -f "$_gd/fastboot.img.new"
        log "⚠️ 统一启动入口：写 EFI/gk3boot/$GV/fastboot.img 失败（ESP 满了？）—— 入口照常部署，只是没有执行端"
    fi

    if [ "$_ghave" = 0 ]; then
        # 计数：第一次部署为3（连续3次没开机完成改走直连条目，与没有入口时相同）。替换不认得新结构的旧入口时为8：
        # 旧入口原先已祝福、不计数，新槽起不来时靠入口扣tries（7次）回落到旧槽；计数若先用完，systemd-boot改走
        # 直连条目，而直连条目不扣tries，坏掉的新槽就回不去了。8大于7，回落先于计数用完发生。
        _gcnt=3
        [ "$_grepl" = 1 ] && _gcnt=8
        for _gx in a b; do
            if ! gk3_put "$GK3_ENT/gk3boot-android-$_gx+$_gcnt.conf" active "$_gx" "$GV" "$_gobs"; then
                rm -f "$GK3_ENT/gk3boot-android-a+$_gcnt.conf" "$GK3_ENT/gk3boot-android-b+$_gcnt.conf"
                log "⚠️ 统一启动入口：写条目失败，撤掉这次写的条目 —— 直连条目照常可用"
                return 0
            fi
        done
        rm -f "$GK3_ENT"/gk3boot-android-*.conf.staged
        log "统一启动入口：部署 ${GV}（${GK3_MODE}）：gk3boot-android-{a,b}+$_gcnt.conf —— 重启后经入口启动；连续 $_gcnt 次没开机完成会自动改走直连条目"
        gk3_tools
    elif [ "$_gsame" = 1 ]; then
        rm -f "$GK3_ENT"/gk3boot-android-*.conf.staged
        log "统一启动入口：ESP 上已是 ${GV}（${GK3_MODE}），不动"
        gk3_tools   # 现役版本已一致，同步tools条目以补齐可能缺失的执行端入口
    else
        # 暂存期间不更新gk3boot-tools.conf，留待新槽HAL激活.staged时切换。

        for _gx in a b; do
            if ! gk3_put "$GK3_ENT/gk3boot-android-$_gx.conf.staged" active "$_gx" "$GV" "$_gobs"; then
                rm -f "$GK3_ENT"/gk3boot-android-*.conf.staged
                log "⚠️ 统一启动入口：写 .staged 失败 —— 新槽开机完成时 HAL 仍会从它自己的 vendor 部署这一版"
                return 0
            fi
        done
        log "统一启动入口：已有别的入口，新版 ${GV}（${GK3_MODE}）只铺目录 + gk3boot-android-{a,b}.conf.staged；新槽开机完成时由 boot_control HAL 激活（旧版留作 gk3prev）"
    fi
    return 0
}
gk3_deploy

# 将旧版安装器生成的loader.conf默认菜单等待时间由15秒调整为5秒（详见tools/gk3boot/README.md）；
# 仅精确匹配"timeout 15"行，保留用户自定义配置。修改loader.conf仅影响PCR5（不触发BitLocker恢复），
# 且仅需既有vfat:file权限；失败不中止OTA。
LC="$MNT/loader/loader.conf"
if [ -f "$LC" ] && grep -qx 'timeout 15' "$LC"; then
    if sed 's/^timeout 15$/timeout 5/' "$LC" > "$LC.new" && grep -qx 'timeout 5' "$LC.new" &&
       [ "$(grep -vx 'timeout 5' "$LC.new")" = "$(grep -vx 'timeout 15' "$LC")" ] && mv -f "$LC.new" "$LC"; then
        log "loader.conf 的 timeout 从安装器原来写的 15 改成 5"
    else
        rm -f "$LC.new"; log "⚠️ 没能把 loader.conf 的 timeout 改成 5（菜单仍等 15 秒，不影响启动）"
    fi
fi

# recovery与系统共用同一Image和gaokun3.dtb，ESP上仅需额外部署recovery-ramdisk.img。
REC_SRC="$HERE/../boot/recovery-ramdisk.img"
DST_ENT="$MNT/loader/entries/$MID-recovery-$SUFFIX.conf"
if [ "$REC_ON" = 0 ]; then
    # 未启用时跳过部署（旧文件与本槽旧条目已在空间检查前清理）。
    log "recovery 按默认跳过（persist.vendor.gaokun3.recovery_entry 不是 1；未验证，会复位循环）"
elif [ -f "$REC_SRC" ]; then
    log "铺设 recovery ramdisk"
    if cp "$REC_SRC" "$DEST/.recovery-ramdisk.new" &&
       mv -f "$DEST/.recovery-ramdisk.new" "$DEST/recovery-ramdisk.img"; then
        # 条目由本槽直连Android条目派生，仅替换initrd/title/version/sort-key以保持cmdline一致。
        # 默认禁用（需设置persist.vendor.gaokun3.recovery_entry=1调试）：当前recovery ramdisk在
        # 本机启动后会进入复位循环且不留pstore记录，未验证通过前不默认生成启动项。
        SRC_ENT="$ENT"
        if [ -f "$SRC_ENT" ]; then
            sed -e "s|^initrd .*|initrd     /$MID/android/slot_$SUFFIX/recovery-ramdisk.img|" \
                -e "s|^title .*|title      Recovery (gaokun3) — slot _$SUFFIX|" \
                -e "s|^version .*|version    gaokun3-recovery-$SUFFIX|" \
                -e "s|^sort-key .*|sort-key   zzrecovery$SUFFIX|" \
                "$SRC_ENT" > "$DST_ENT" &&
                log "recovery 条目已写: $MID-recovery-$SUFFIX.conf"
        else
            log "警告: 找不到 ${SRC_ENT}，跳过 recovery 条目"
        fi
    else
        log "警告: recovery ramdisk 写入失败，recovery 条目不会更新"
    fi
else
    log "vendor 里没有 recovery-ramdisk.img，跳过 recovery（旧 vendor 会这样）"
fi

sync
umount "$MNT" || log "警告: umount 失败（数据已 sync）"
log "完成：_$SUFFIX 槽的内核已就位"
exit 0
