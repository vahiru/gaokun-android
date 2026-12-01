#!/vendor/bin/sh
# 已退役（不再随镜像安装）。
#
# 主线arch/arm64/boot/dts/qcom/sc8280xp.dtsi的CPU温区（cpu0..7-thermal、cluster0-thermal）
# 原先仅有110°C critical关机阈值而缺少passive trip与cooling-maps。该问题已由
# linux-patches:patches/dts/0006-arm64-dts-sc8280xp-add-cpu-cooling-maps.patch在DTS层修复
# （为8个CPU温区添加85°C passive trip并绑定对应簇的cpufreq cooling device）。
#
# 切勿在包含上述补丁的DTB上运行本脚本：内核thermal core接管cur_state后，用户态写入会与step_wise策略冲突。
# 本文件仅保留供旧DTB参考（PATH固定/system/bin以避免调用/vendor/bin/toybox_vendor触发AVC拒绝）。
PATH=/system/bin:/system/xbin
export PATH

CD0=/sys/class/thermal/cooling_device0   # cpufreq-cpu0
CD1=/sys/class/thermal/cooling_device1   # cpufreq-cpu4

# 按type匹配cooling device，避免编号随内核变化而错位。
for c in /sys/class/thermal/cooling_device*; do
    case "$(cat $c/type 2>/dev/null)" in
        cpufreq-cpu0) CD0=$c ;;
        cpufreq-cpu4) CD1=$c ;;
    esac
done
M0=$(cat $CD0/max_state 2>/dev/null || echo 0)
M1=$(cat $CD1/max_state 2>/dev/null || echo 0)
[ "$M0" -gt 0 ] 2>/dev/null || { log -t thermalguard "找不到 cpufreq-cpu0 cooling device，放弃"; exit 1; }

# 仅监控未绑定内核cooling-maps的CPU/内存温区；GPU由内核passive trip独立管控。
ZONES=""
for z in /sys/class/thermal/thermal_zone*; do
    case "$(cat $z/type 2>/dev/null)" in
        cpu*-thermal|cluster*-thermal|mem-thermal) ZONES="$ZONES $z/temp" ;;
    esac
done

# 温度至目标限频比例映射：110°C为critical阈值，105°C以上最高限制至90%以保留基本响应能力。
target_pct() {
    t=$1
    if   [ "$t" -lt  80000 ]; then echo 0
    elif [ "$t" -lt  85000 ]; then echo 10
    elif [ "$t" -lt  90000 ]; then echo 25
    elif [ "$t" -lt  95000 ]; then echo 45
    elif [ "$t" -lt 100000 ]; then echo 65
    elif [ "$t" -lt 105000 ]; then echo 80
    else                             echo 90
    fi
}

restore() { echo 0 > $CD0/cur_state 2>/dev/null; echo 0 > $CD1/cur_state 2>/dev/null; }
trap 'restore; log -t thermalguard "退出，已解除限频"; exit 0' TERM INT HUP

cur=0; round=0; peak=0
log -t thermalguard "启动：接管 $(cat $CD0/type)(max=$M0) + $(cat $CD1/type)(max=$M1)"

while true; do
    MT=0
    for f in $ZONES; do
        v=$(cat "$f" 2>/dev/null)
        [ -n "$v" ] && [ "$v" -gt "$MT" ] 2>/dev/null && MT=$v
    done
    [ "$MT" -gt "$peak" ] 2>/dev/null && peak=$MT

    P=$(target_pct "$MT")
    # 每次步进5%，平滑限频变化。
    if   [ "$P" -gt "$cur" ]; then cur=$((cur + 5)); [ "$cur" -gt "$P" ] && cur=$P
    elif [ "$P" -lt "$cur" ]; then cur=$((cur - 5)); [ "$cur" -lt "$P" ] && cur=$P
    fi

    S0=$((M0 * cur / 100)); S1=$((M1 * cur / 100))
    O0=$(cat $CD0/cur_state 2>/dev/null)
    if [ "$S0" != "$O0" ]; then
        echo $S0 > $CD0/cur_state 2>/dev/null
        echo $S1 > $CD1/cur_state 2>/dev/null
        log -t thermalguard "温度 $((MT/1000))C -> 限制 ${cur}% (cpu0=$S0/$M0 cpu4=$S1/$M1)"
    fi

    round=$((round + 1))
    [ $((round % 150)) -eq 0 ] && log -t thermalguard "心跳 当前 $((MT/1000))C 峰值 $((peak/1000))C 限制 ${cur}%"
    sleep 2
done
