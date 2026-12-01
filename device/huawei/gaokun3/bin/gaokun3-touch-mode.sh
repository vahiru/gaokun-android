#!/vendor/bin/sh
# 触摸模式配置：game（关闭手掌识别）/ daily（开启手掌识别）。
# 通过himax_hx83121a驱动导出的/sys/bus/spi/devices/*/algo/接口在运行期调整以下参数
# （其余面板标定参数如基线、CMF、检测门限、掌压与边缘补偿保持默认不变）：
# - track_smoothing：固定坐标平滑（(3*旧+新)/4，稳态滞后约3帧/25ms）。驱动已启用一欧滤波
#   （track_filter_*，由linux-patches:patches/input/0019引入、0021起默认开启），两档预设均关闭此项。
# - track_start_debounce / debounce_base：设为1帧以将按下延迟由约25ms降至约17ms，同时保持足够噪声余量。
# - track_jump_dist2：两档均保持0。按原始位移比较阈值（如6400）相当于约1.0m/s限速，快速滑动时
#   会反复复位轨迹导致断触与碎片触点；在基于预测偏差的跳点检测（linux-patches:patches/input/0004）验证前
#   保持关闭（详见scripts/touch/README.md）。
# - hand_enabled（linux-patches:patches/input/0015）：game关闭以避免贴边拇指触发掌压误判并在抬手后约300ms内
#   抑制点按；daily开启。

MODE="$1"
case "$MODE" in
    # game与daily仅在hand_enabled上存在差异。
    game)  SMOOTH=0; DEB=1; JUMP=0; HAND=0 ;;
    daily) SMOOTH=0; DEB=1; JUMP=0; HAND=1 ;;
    *) log -t gaokun3-touch "用法: $0 game|daily"; exit 2 ;;
esac

# 按spi总线通配查找algo目录，避免写死完整DT路径在内核或SPI编号变动时失效。
ALGO=""
for d in /sys/bus/spi/devices/*/algo; do
    [ -d "$d" ] && ALGO="$d" && break
done
[ -n "$ALGO" ] || { log -t gaokun3-touch "找不到 algo 目录 —— 触摸驱动没起来？"; exit 1; }

fail=0
# pressure_enabled=1用于兼容旧内核（linux-patches:patches/input/0012前），避免压力轴存在时恒报1/4095。
for kv in "track_smoothing=$SMOOTH" "track_start_debounce=$DEB" "debounce_base=$DEB" "track_jump_dist2=$JUMP" "pressure_enabled=1"; do
    k="${kv%%=*}"; v="${kv##*=}"
    if ! echo "$v" > "$ALGO/$k" 2>/dev/null; then
        log -t gaokun3-touch "写 $k 失败"; fail=1; continue
    fi
    # 回读校验，确认驱动未钳位或静默拒绝写入值。
    got="$(cat "$ALGO/$k" 2>/dev/null)"
    [ "$got" = "$v" ] || { log -t gaokun3-touch "$k 回读 $got != 期望 $v"; fail=1; }
done

# hand_enabled单独处理：旧内核无此节点时跳过而不报错；daily模式显式写1以从game状态恢复。
if [ -e "$ALGO/hand_enabled" ]; then
    if ! echo "$HAND" > "$ALGO/hand_enabled" 2>/dev/null ||
       [ "$(cat "$ALGO/hand_enabled" 2>/dev/null)" != "$HAND" ]; then
        log -t gaokun3-touch "hand_enabled 写入或回读失败（期望 $HAND）"; fail=1
    fi
fi

if [ "$fail" = 0 ]; then
    log -t gaokun3-touch "触摸模式 = ${MODE}（${ALGO}）"
else
    log -t gaokun3-touch "触摸模式 $MODE 未完全应用"
fi
exit $fail
