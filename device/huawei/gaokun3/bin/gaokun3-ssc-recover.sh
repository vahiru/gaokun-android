#!/vendor/bin/sh
# SLPI崩溃自愈后的传感器链路恢复脚本（详见docs/dev/sensors-ssc-protocol.md）。
#
# 背景：SLPI崩溃自愈期间init常规重启vendor.hexagonrpcd-sdsp时，SLPI尚未完全就绪，
# 而SEE须在SLPI回到running后再次重启hexagonrpcd才会重新注册传感器。
# 恢复流程：停止HAL -> 停止hexagonrpcd并清理残留进程 -> 启动hexagonrpcd -> 启动HAL
# （HAL在同一client上等待约20秒完成registry与传感器注册）。
#
# 触发途径（etc/sscrecover.rc）：
# 1. 开机完成后init.svc.vendor.hexagonrpcd-sdsp变为restarting（SLPI崩溃导致FastRPC断开退出；
#    常规stop经由stopping->stopped，不会在system/core/init/service.cpp中再次触发restarting）。
# 2. 传感器HAL看门狗置位vendor.gaokun3.sscrecover.req（见sensors-hal/SscHub.cpp）。
# 本服务为oneshot，运行期间重复触发自动去重。
#
# 服务启停通过vendor.gaokun3.sscrecover.step=stop|start-rpc|start-hal|done交由vendor_init执行，
# 避免为本域开放ctl.*属性写权限。
# 约束：仅用pidof精确匹配进程名，禁用pkill -f/pgrep -f；本脚本不打开任何SSC会话，
# 严禁触碰会导致SLPI sensor_process崩溃的ambient_light传感器。
# 调试关闭方式：setprop persist.vendor.gaokun3.sscrecover 0（scripts/ssc/sscexp.sh先stop服务，不触发本脚本）。

TAG=gaokun3-sscrecover
RPC=vendor.hexagonrpcd-sdsp
HAL=vendor.sensors-gaokun3
MAX_RUNS=5          # 单次开机最多恢复次数，防止SLPI持续崩溃引发循环重启
MIN_GAP=120         # 两次恢复之间的最小间隔（秒）

say() { log -t "$TAG" "$*"; }
uptime_s() { v=$(cat /proc/uptime 2>/dev/null); echo "${v%%.*}"; }
svc() { getprop "init.svc.$1"; }

# 等待服务$1进入状态$2，最长等待$3秒；达成返回0。
wait_svc() {
    i=0
    while [ "$i" -lt "$3" ]; do
        [ "$(svc "$1")" = "$2" ] && return 0
        sleep 1
        i=$((i + 1))
    done
    return 1
}

# 读取SLPI的remoteproc状态（running/crashed/offline等）；未找到返回空。
slpi_state() {
    for r in /sys/class/remoteproc/remoteproc*; do
        [ "$(cat "$r/name" 2>/dev/null)" = slpi ] || continue
        cat "$r/state" 2>/dev/null
        return
    done
}

step() {
    setprop vendor.gaokun3.sscrecover.step "$1"
    say "步骤 $1"
}

if [ "$(getprop persist.vendor.gaokun3.sscrecover)" = 0 ]; then
    say "已关闭（persist.vendor.gaokun3.sscrecover=0），不收拾"
    exit 0
fi

now=$(uptime_s)
runs=$(getprop vendor.gaokun3.sscrecover.runs)
runs=${runs:-0}
last=$(getprop vendor.gaokun3.sscrecover.last_end)
last=${last:-0}
why="hexagonrpcd=$(svc $RPC) req=$(getprop vendor.gaokun3.sscrecover.req) slpi=$(slpi_state)"

if [ "$runs" -ge "$MAX_RUNS" ]; then
    say "本次开机已收拾 $runs 次，不再收拾（$why）—— 重启才能恢复传感器"
    exit 0
fi
if [ "$last" -gt 0 ] && [ $((now - last)) -lt "$MIN_GAP" ]; then
    say "距上次收拾只有 $((now - last)) 秒（< $MIN_GAP），这次跳过（$why）"
    exit 0
fi
runs=$((runs + 1))
setprop vendor.gaokun3.sscrecover.runs "$runs"
say "开始第 $runs 次收拾（uptime ${now}s，$why）"

# 1. 等待SLPI恢复至running（最长60秒）；hexagonrpcd须在SLPI就绪后再重启。
i=0
while [ "$(slpi_state)" != running ] && [ "$i" -lt 60 ]; do
    sleep 1
    i=$((i + 1))
done
st=$(slpi_state)
if [ "$st" != running ]; then
    # 不主动向SLPI写入start：由gaokun3-rproc-kick.sh负责启动，且对crashed状态写start未经验证。
    say "SLPI 60 秒内没回到 running（$st），放弃这次收拾"
    setprop vendor.gaokun3.sscrecover.last_end "$(uptime_s)"
    exit 1
fi
# 等待init自带的常规重启完成，避免并发冲突。
sleep 5

# 2. 先停止HAL再停止hexagonrpcd，避免HAL持有会话期间底层服务退出。
step stop
wait_svc $HAL stopped 15 || say "HAL 15 秒没停下（$(svc $HAL)）"
wait_svc $RPC stopped 15 || say "hexagonrpcd 15 秒没停下（$(svc $RPC)）"
# 清理可能不由init托管的残留hexagonrpcd进程（如调试脚本通过setsid启动的实例）。
pids=$(pidof hexagonrpcd)
if [ -n "$pids" ]; then
    say "清掉残留的 hexagonrpcd：$pids"
    kill $pids 2>/dev/null
    sleep 2
    pids=$(pidof hexagonrpcd)
    [ -n "$pids" ] && kill -9 $pids 2>/dev/null
fi
sleep 2

# 3. 启动hexagonrpcd，触发SEE在SLPI就绪后重新注册传感器。
step start-rpc
wait_svc $RPC running 15 || say "hexagonrpcd 15 秒没起来（$(svc $RPC)）"
# 预留与DSP建立连接的时间；registry与传感器注册（约20秒）由HAL等待。
sleep 5

# 4. 启动传感器HAL，由system_server重新建立linkToDeath并注册传感器。
step start-hal
wait_svc $HAL running 15 || say "HAL 15 秒没起来（$(svc $HAL)）"
step done

setprop vendor.gaokun3.sscrecover.last_end "$(uptime_s)"
say "第 $runs 次收拾做完（uptime $(uptime_s)s）；是否恢复看 logcat 的 SscHub: accel=1 gyro=1"
exit 0
