#!/vendor/bin/sh
# remoteproc后备启动：ramdisk已内置固件，DSP通常在早期probe阶段即进入running；
# 此处仅对未处于running/attached状态的remoteproc补发start（ADSP未启动会导致声卡缺失）。
#
# 不直接在init rc中执行write .../state start的原因（见docs/dev/sensors-ssc-protocol.md）：
# 对已运行的remoteproc写start会使内核drivers/remoteproc/remoteproc_core.c中rproc->power引用计数递增，
# 后续通过sysfs写stop仅递减计数而不实际停止DSP，导致framework软重启累积引用并阻断SLPI调试脚本。
# 先检查状态再写入可保证幂等。
for r in /sys/class/remoteproc/remoteproc*; do
    [ -e "$r/state" ] || continue
    st=$(cat "$r/state" 2>/dev/null)
    name=$(cat "$r/name" 2>/dev/null)
    case "$st" in
        running|attached) ;;
        *)
            log -t gaokun3-rproc "$name（$r）状态是 $st，补一次 start"
            echo start > "$r/state" 2>/dev/null ||
                log -t gaokun3-rproc "$name start 失败"
            ;;
    esac
done
exit 0
