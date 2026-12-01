#!/vendor/bin/sh
# 为Wi-Fi固件配置WoWLAN收包唤醒规则，使待机状态下Google Play服务FCM长连接（端口5228–5230）
# 的推送TCP包可唤醒系统（原理与排查见docs/dev/deep-sleep.md的Wi-Fi一节）。
#
# 实现参考ChromeOS（GCMConnectionObserver与shill/wake_on_wifi.cc）：由于无法修改Google Play服务，
# 本脚本轮询/proc/net/tcp与/proc/net/tcp6中处于ESTABLISHED且远端端口为5228–5230的连接，
# 为每个服务器地址生成一条匹配规则，上限MAXPAT条（固件上限22条），并叠加wifi/wpa_supplicant.conf
# 所需的断线与GTK重协商失败触发条件（BASE）。
# 局限性：vendor域无法读取packages.list获取UID，使用相同端口的其他应用也会被纳入规则；
# 若Play服务未连接、回落至443端口，或流量经过VPN/464XLAT转换，则对应规则不匹配。
#
# 动态维护与限流：
# - 仅在系统活跃期间每POLL秒轮询一次（挂起时sleep不计时，不主动唤醒系统），地址变更或
#   wpa_supplicant覆盖触发条件时重新下发。
# - 防唤醒风暴：1分钟内唤醒超过3次或10分钟内超过10次时，撤除收包规则BACKOFF秒。
#   计数取自内核ath11k_wow唤醒源的event_count（linux-patches:patches/wifi/0024）；若该唤醒源不存在
#   （内核缺少linux-patches:patches/pcie-pm/0009、linux-patches:patches/dts/0024、linux-patches:patches/wifi/0024），
#   脚本直接退出。仅依赖mksh与toybox内置工具，不依赖awk。

POLL=10             # 轮询间隔（秒，仅计活跃时间）
BACKOFF=600         # 唤醒风暴退避时长（秒）
MAXPAT=8
BASE="disconnect gtk-rekey-failure"
IW=/vendor/bin/iw

say() {
    log -t gaokun3-wifiwake "$*"
}

# ath11k在probe时将ath11k_wow注册于PCI设备下（linux-patches:patches/wifi/0024），早于wlan0创建。
# 仅遍历ath11k_pci绑定目录，避免访问/sys/class/wakeup中本域无权读取的其他唤醒源（如EC power_supply）。
wakeup_source() {
    for _d in /sys/bus/pci/drivers/ath11k_pci/*/wakeup/wakeup*; do
        if [ "$(cat "$_d/name" 2>/dev/null)" = ath11k_wow ]; then
            echo "$_d"
            return
        fi
    done
}

# 统计iw wowlan show输出中的规则数；不使用here-document（mksh会在临时目录建文件，本服务无写权限）。
npatterns() {
    _k=0
    _s=$1
    while :; do
        case $_s in
        *"wake up on packet"*)
            _k=$((_k + 1))
            _s=${_s#*wake up on packet}
            ;;
        *)
            break
            ;;
        esac
    done
    echo $_k
}

# 将/proc/net/tcp*中主机序（小端）8位十六进制32位字转为网络序"AA:BB:CC:DD"。
word() {
    echo "${1:6:2}:${1:4:2}:${1:2:2}:${1:0:2}"
}

# 输出去重后的推送服务器列表（"v4 AA:BB:CC:DD"或"v6 <16字节>"），最多MAXPAT行。
# /proc/net/tcp*字段：sl local_address rem_address st ...；端口为大端十六进制（5228–5230对应146C–146E），
# st=01表示ESTABLISHED；双栈套接字的IPv4映射地址（::ffff:a.b.c.d）归入v4。
servers() {
    cat /proc/net/tcp /proc/net/tcp6 2>/dev/null | {
        _seen="|"
        _n=0
        while read -r _sl _local _rem _st _rest; do
            [ "$_st" = 01 ] || continue
            case ${_rem#*:} in
            146C|146D|146E) ;;
            *) continue ;;
            esac
            _a=${_rem%:*}
            case ${#_a} in
            8)
                _s="v4 $(word "$_a")"
                ;;
            32)
                if [ "${_a:0:24}" = 0000000000000000FFFF0000 ]; then
                    _s="v4 $(word "${_a:24:8}")"
                else
                    _s="v6 $(word "${_a:0:8}"):$(word "${_a:8:8}"):$(word "${_a:16:8}"):$(word "${_a:24:8}")"
                fi
                ;;
            *)
                continue
                ;;
            esac
            case $_seen in
            *"|$_s|"*) continue ;;
            esac
            _seen="$_seen$_s|"
            echo "$_s"
            _n=$((_n + 1))
            [ $_n -lt $MAXPAT ] || break
        done
    }
}

# 按以太网帧偏移生成匹配规则：EtherType在偏移12；IPv4协议在23、源地址在26；
# IPv6 Next Header在20、源地址在22（带扩展头的报文不匹配，推送服务器TCP报文无扩展头）。
pattern() {
    case $1 in
    v4) echo "12+08:00:-:-:-:-:-:-:-:-:-:06:-:-:$2" ;;
    v6) echo "12+86:dd:-:-:-:-:-:-:06:-:$2" ;;
    esac
}

# 估算最近$1秒（boottime）内固件唤醒次数；跨越长睡眠窗口边界的增量按时间线性分摊。
wakeups() {
    _start=$((now - $1))
    _ot=
    _oc=
    _it=$now
    _ic=$count
    for _x in $samples; do
        _t=${_x%:*}
        _c=${_x#*:}
        if [ "$_t" -le "$_start" ]; then
            _ot=$_t
            _oc=$_c
        else
            _it=$_t
            _ic=$_c
            break
        fi
    done
    _d=$((count - _ic))
    if [ -n "$_ot" ] && [ "$_it" -gt "$_ot" ]; then
        _d=$((_d + (_ic - _oc) * (_it - _start) / (_it - _ot)))
    fi
    echo $_d
}

# 仅保留10分钟前最新一个边界样本及其后的所有样本。
prune() {
    _keep=
    for _x in $samples; do
        if [ "${_x%:*}" -le $((now - 600)) ]; then
            _keep=$_x
        else
            _keep="$_keep $_x"
        fi
    done
    samples=$_keep
}

# ath11k于post-fs-data阶段绑定（init.gaokun3.rc），此处最多等待60秒直至唤醒源就绪。
i=0
until WS=$(wakeup_source); [ -n "$WS" ] || [ $i -ge 12 ]; do
    i=$((i + 1))
    sleep 5
done
if [ -z "$WS" ]; then
    say "ath11k_pci 的设备下没有 ath11k_wow 唤醒源（内核没有 WAKE# 那几个补丁，或者 Wi-Fi 驱动没有绑定），不设收包唤醒规则"
    exit 0
fi
say "开始，唤醒源 $WS"

samples=
applied=
lasterr=
backoff=0
while :; do
    read -r now _rest < /proc/uptime
    now=${now%.*}
    # 驱动重新绑定后唤醒源编号变更且计数归零，清空历史样本。
    if [ "$(cat "$WS/name" 2>/dev/null)" != ath11k_wow ]; then
        WS=$(wakeup_source)
        samples=
        if [ -z "$WS" ]; then
            sleep $POLL
            continue
        fi
        say "唤醒源重新注册了：$WS"
    fi
    if ! count=$(cat "$WS/event_count" 2>/dev/null); then
        sleep $POLL
        continue
    fi
    if [ -n "$samples" ] && [ "$count" -lt "${samples##*:}" ]; then
        samples=
    fi
    samples="$samples $now:$count"
    prune
    m1=$(wakeups 60)
    m10=$(wakeups 600)
    if [ "$now" -ge "$backoff" ] && { [ "$m1" -gt 3 ] || [ "$m10" -gt 10 ]; }; then
        backoff=$((now + BACKOFF))
        say "最近一分钟固件叫醒系统 $m1 次、十分钟 $m10 次，撤掉规则 $BACKOFF 秒"
    fi

    phy=$(cat /sys/class/net/wlan0/phy80211/name 2>/dev/null)
    if [ -n "$phy" ]; then
        list=$(servers)
        set --
        if [ "$now" -ge "$backoff" ] && [ -n "$list" ]; then
            set -- $(echo "$list" | while read -r _v _a; do pattern "$_v" "$_a"; done)
        fi
        want="$BASE${1:+ patterns $*}"
        # 通过比对规则条数检测wpa_supplicant覆盖（其仅下发BASE，不含收包规则）。
        have=$("$IW" phy "$phy" wowlan show 2>/dev/null)
        if [ "$want" != "$applied" ] || [ "$(npatterns "$have")" != $# ]; then
            [ "$want" = "$applied" ] && [ -z "$lasterr" ] && say "触发条件被别人改过，重新设置"
            if err=$("$IW" phy "$phy" wowlan enable $want 2>&1); then
                applied=$want
                lasterr=
                if [ "$now" -lt "$backoff" ]; then
                    say "撤着规则，到 boottime $backoff 秒为止"
                else
                    say "$# 条规则：$(echo $list)"
                fi
            elif [ "$err" != "$lasterr" ]; then
                lasterr=$err
                say "设置失败：$err"
            fi
        else
            lasterr=
        fi
    fi
    sleep $POLL
done
