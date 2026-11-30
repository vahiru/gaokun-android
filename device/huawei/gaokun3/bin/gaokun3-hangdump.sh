#!/vendor/bin/sh
# 音频与蓝牙死锁诊断看门狗。
# 每60秒采样一次，服务为oneshot（boot_completed启动），每次开机最多采集一份快照并保留最近5份。
#
# 本脚本运行于vendor域（gaokun3_hangdump），受Treble neverallow限制无法调用/system/bin/logcat或
# 访问/dev/binder（dumpsys），因此binder信息改由binderfs的state节点获取（见sepolicy/gaokun3_scripts.te）。
#
# 检测判据：
# - 线程D状态：同一TID连续3次采样处于不可中断睡眠（持续约2分钟）时触发取证。
# - PCM停滞：/proc/asound/card*/pcm*/sub*/status处于RUNNING且hw_ptr连续两次采样不变，或后台读取
#   status连续两轮超时10秒（规避ASoC nonatomic流的mutex阻塞导致看门狗自身死锁）时触发取证。
# - remoteproc事件：记录各remoteproc状态及q6v5 fatal/wdog、ADSP/CDSP ready中断计数变化
#   （排除常态递增的SLPI ready/handover），仅写入logcat与$DIR/rproc-events.log（上限400行）而不中止看门狗。

PATH=/system/bin:/vendor/bin
export PATH

DIR=/data/vendor/gaokun3
KEEP=5
INTERVAL=60
STRIKES_NEEDED=3

mkdir -p $DIR 2>/dev/null
# 仅保留最近KEEP份快照（ls -t按修改时间降序排列）。
ls -dt $DIR/hangdump-* 2>/dev/null | tail -n +$((KEEP + 1)) | while read -r old; do rm -rf "$old"; done

# 监控共用QRTR/FastRPC通路的音频、蓝牙与DSP文件服务进程（pidof按完整进程名匹配）。
watched_pids() {
    for n in audioserver com.android.bluetooth android.hardware.bluetooth-service.default \
             android.hardware.audio.service-aidl.example android.hardware.audio.effect.service-aidl.example \
             hexagonrpcd; do
        pidof "$n" 2>/dev/null
    done
}

# 返回当前处于D状态的TID列表。
d_state_tids() {
    for p in $(watched_pids); do
        for t in /proc/$p/task/*; do
            [ -d "$t" ] || continue
            # /proc/<tid>/stat第3字段为进程状态；进程名可能含空格，须从右括号后切分。
            st=$(sed -e 's/.*) //' -e 's/ .*//' "$t/stat" 2>/dev/null)
            [ "$st" = "D" ] && basename "$t"
        done
    done
}

# PCM停滞探测：后台子shell将RUNNING子流及hw_ptr原子写入$PCM_OUT。
# 返回0表示读取完成；返回1表示10秒内未返回（沿用同一后台探针继续等待，不重复派发）。
PCM_OUT=$DIR/.pcm-probe
PCM_PENDING=0
pcm_probe() {
    if [ $PCM_PENDING = 0 ]; then
        rm -f "$PCM_OUT" "$PCM_OUT.part"
        (
            for f in /proc/asound/card*/pcm*/sub*/status; do
                [ -f "$f" ] || continue
                st=$(cat "$f" 2>/dev/null)
                case "$st" in "state: RUNNING"*) ;; *) continue ;; esac
                hp=$(echo "$st" | sed -n 's/^hw_ptr[[:space:]]*:[[:space:]]*//p')
                [ -n "$hp" ] && echo "$f=$hp"
            done > "$PCM_OUT.part" 2>/dev/null
            mv -f "$PCM_OUT.part" "$PCM_OUT"
        ) &
        PCM_PENDING=1
    fi
    i=0
    while [ ! -f "$PCM_OUT" ] && [ $i -lt 10 ]; do sleep 1; i=$((i + 1)); done
    [ -f "$PCM_OUT" ] || return 1
    PCM_PENDING=0
    return 0
}

# 生成remoteproc状态与关键中断计数签名（格式：<名称>=<状态>... <中断号>:<各CPU中断总数>...）。
rproc_sig() {
    for r in /sys/class/remoteproc/remoteproc*; do
        [ -d "$r" ] || continue
        n=""; st=""
        read -r n 2>/dev/null < "$r/name"
        read -r st 2>/dev/null < "$r/state"
        printf '%s=%s ' "$n" "$st"
    done
    grep -E 'q6v5 (fatal|wdog)|smp2p-(adsp|nsp[0-9]).*q6v5 ready' /proc/interrupts 2>/dev/null |
    while read -r irq rest; do
        sum=0
        for x in $rest; do
            case "$x" in *[!0-9]*) break ;; esac
            sum=$((sum + x))
        done
        printf '%s%s ' "$irq" "$sum"
    done
}

RPROC_LOG=$DIR/rproc-events.log
rproc_event() {
    log -t hangdump "remoteproc 状态变化：[$1] → [$2]"
    {
        echo "=== uptime $(cat /proc/uptime)"
        echo "前: $1"
        echo "后: $2"
        dmesg -S 2>/dev/null | grep -iE 'remoteproc|q6v5|qcom_q6v5|ssr|fatal|crash|apr|gpr|q6apm|qrtr' | tail -40
    } >> "$RPROC_LOG" 2>&1
    # 截断至最近400行，限制日志体积。
    if [ "$(wc -l < "$RPROC_LOG" 2>/dev/null)" -gt 400 ] 2>/dev/null; then
        tail -n 400 "$RPROC_LOG" > "$RPROC_LOG.new" && mv -f "$RPROC_LOG.new" "$RPROC_LOG"
    fi
}

collect() {
    U=$(cut -d. -f1 /proc/uptime)
    O=$DIR/hangdump-$U
    mkdir -p $O
    log -t hangdump "检测到疑似死锁，取证到 $O"

    { echo "uptime: $(cat /proc/uptime)"; echo "触发原因: $REASON"; echo "卡住的 tid: $STUCK"
      [ -n "$STUCK_PCM" ] && echo "停滞的 PCM（子流=hw_ptr）: $STUCK_PCM"; } > $O/00-summary.txt
    for t in $STUCK; do
        {
            echo "=== tid $t ==="
            cat /proc/$t/comm    2>/dev/null
            cat /proc/$t/wchan   2>/dev/null; echo
            echo "--- status ---"; cat /proc/$t/status 2>/dev/null
        } >> $O/01-stuck-threads.txt 2>&1
    done

    # 仅列出受监控进程：vendor域无权遍历其他进程的/proc，也无CAP_SYS_ADMIN/ptrace权限读取/proc/<tid>/stack。
    L=$(watched_pids | tr -s ' \n' ',' | sed 's/^,//;s/,$//')
    [ -n "$L" ] && ps -T -o PID,TID,S,NAME -p "$L" > $O/02-ps.txt 2>&1
    # 使用-S走syslog(2)接口（策略仅授予kernel:system syslog_read，不开放/dev/kmsg）。
    dmesg -S | tail -800 > $O/03-dmesg.txt 2>&1

    # QRTR服务表，用于定位离线或缺失的DSP服务。
    timeout 10 gaokun3-qrtr-lookup > $O/04-qrtr.txt 2>&1

    # ALSA PCM数据面状态；若后台探针已阻塞在读取status中则跳过，避免cat陷入D状态导致后续采集挂起。
    if [ $PCM_PENDING = 1 ]; then
        echo "PCM status 读不出来（探针卡住 ≥ 10 秒，见 00-summary），本节跳过" > $O/05-pcm.txt
    else
        for f in /proc/asound/card0/pcm*/sub0/status; do
            { echo "== $f"; timeout 5 cat "$f"; } >> $O/05-pcm.txt 2>&1
        done
    fi

    # 仅读取binderfs_logs下的state节点（userdebug版本在system/sepolicy/private/domain.te中豁免）；
    # transactions/failed_transaction_log与debugfs回退路径受neverallow限制，不在此读取。
    BL=/dev/binderfs/binder_logs
    { echo "== $BL/state（前 2000 行）"; timeout 5 head -2000 $BL/state; } > $O/06-binder.txt 2>&1

    # 当前remoteproc签名及本次启动期间的事件历史。
    { echo "当前: $(rproc_sig)"; echo; cat "$RPROC_LOG" 2>/dev/null; } > $O/07-rproc.txt 2>&1

    # vendor域无法直接抓取logcat/dumpsys，事后可通过快照目录名中的uptime时间戳与adb logcat或bugreport对齐。

    sync
    log -t hangdump "取证完成：${O}（本次启动不再重复采集）"
}

PREV=""
STRIKES=0
REASON=""
STUCK=""
STUCK_PCM=""
PCM_PREV=""
PCM_STRIKES=0
PCM_STRIKES_NEEDED=2          # hw_ptr连续两次对比不变（约2分钟）
PCM_HANG=0
PCM_HANG_NEEDED=2             # status连续两轮读取超时（阻塞>=70秒）
# 本次启动重新记录remoteproc变化，上次记录保留为.prev。
[ -f "$RPROC_LOG" ] && mv -f "$RPROC_LOG" "$RPROC_LOG.prev" 2>/dev/null
RPROC_PREV=$(rproc_sig)
log -t hangdump "启动：D 状态 / PCM 停滞判据，remoteproc 基线 [$RPROC_PREV]"
while true; do
    sleep $INTERVAL

    # remoteproc状态变化（仅记录）
    RPROC_NOW=$(rproc_sig)
    if [ "$RPROC_NOW" != "$RPROC_PREV" ]; then
        rproc_event "$RPROC_PREV" "$RPROC_NOW"
        RPROC_PREV=$RPROC_NOW
    fi

    # PCM停滞检测
    if pcm_probe; then
        PCM_HANG=0
        NOWP=$(cat "$PCM_OUT" 2>/dev/null)
        SAMEP=""
        for x in $NOWP; do
            for y in $PCM_PREV; do [ "$x" = "$y" ] && SAMEP="$SAMEP $x"; done
        done
        PCM_PREV="$NOWP"
        if [ -n "$SAMEP" ]; then
            PCM_STRIKES=$((PCM_STRIKES + 1))
            log -t hangdump "PCM 在 RUNNING 但 hw_ptr 不动（第 $PCM_STRIKES/$PCM_STRIKES_NEEDED 次）:$SAMEP"
            if [ $PCM_STRIKES -ge $PCM_STRIKES_NEEDED ]; then
                REASON="PCM 停滞（RUNNING 但 hw_ptr 连续 $PCM_STRIKES 次采样不动）"
                STUCK_PCM="$SAMEP"
                collect
                exit 0
            fi
        else
            PCM_STRIKES=0
        fi
    else
        PCM_HANG=$((PCM_HANG + 1))
        log -t hangdump "读 PCM status 卡住（第 $PCM_HANG/$PCM_HANG_NEEDED 轮，后台探针 10 秒没返回）"
        if [ $PCM_HANG -ge $PCM_HANG_NEEDED ]; then
            REASON="PCM status 读不出来（探针连续 $PCM_HANG 轮卡住 —— PCM 的锁被占着不放）"
            collect
            exit 0
        fi
    fi

    # 线程持续D状态检测
    NOW=$(d_state_tids)
    [ -z "$NOW" ] && { PREV=""; STRIKES=0; continue; }

    # 与上一次采样求交集，仅统计持续处于D状态的同一TID。
    SAME=""
    for t in $NOW; do
        for q in $PREV; do [ "$t" = "$q" ] && SAME="$SAME $t"; done
    done
    PREV="$NOW"

    if [ -z "$SAME" ]; then STRIKES=0; continue; fi
    STRIKES=$((STRIKES + 1))
    log -t hangdump "同一 tid 持续 D 状态（第 $STRIKES/$STRIKES_NEEDED 次）:$SAME"
    if [ $STRIKES -ge $STRIKES_NEEDED ]; then
        REASON="同一 tid 持续 D 状态"
        STUCK="$SAME"
        collect
        exit 0
    fi
done
