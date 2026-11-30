#!/vendor/bin/sh
# 启用/禁用磁吸键盘（同步控制键盘与触控板）。
# 用法：gaokun3-keyboard.sh on|off
#
# 通过内核/sys/class/input/inputN/inhibited实现：写入1后保留evdev节点，但停止事件上报与系统唤醒，
# 重新启用时无需重新插拔USB。磁吸键盘跨两个USB接口注册共6个input设备（编号随插拔顺序变化），
# 因此按设备名前缀"HID 12d1:10b8"匹配，并同步禁用触控板以保持行为一致。

WANT="$1"
case "$WANT" in
    on)  VAL=0 ;;
    off) VAL=1 ;;
    *)   log -t gaokun3-keyboard "用法: $0 on|off"; exit 2 ;;
esac

N=0
for d in /sys/class/input/input*; do
    [ -f "$d/name" ] || continue
    case "$(cat "$d/name" 2>/dev/null)" in
        "HID 12d1:10b8"*) ;;
        *) continue ;;
    esac
    [ -w "$d/inhibited" ] || { log -t gaokun3-keyboard "$d/inhibited 不可写"; continue; }
    echo "$VAL" > "$d/inhibited" 2>/dev/null && N=$((N + 1))
done

if [ "$N" = 0 ]; then
    log -t gaokun3-keyboard "键盘已 ${WANT}：没有匹配的设备（键盘没接？）"
else
    log -t gaokun3-keyboard "键盘已 ${WANT}（inhibited=${VAL}，共 $N 个 input 设备）"
fi
