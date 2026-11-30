#!/usr/bin/env bash
#
# 读取本机的Google Services Framework Android ID，用于登记“未认证设备”。
#
# 原因：自编译系统不在Google的认证设备名单中，Play商店会提示“此设备未经Play保护机制认证”，
# 部分应用会受限。将该ID登记至 https://www.google.com/android/uncertified/ 即可解决
# （一次性、免费，使用设备上登录的同一Google账号；详见docs/INSTALL.zh-CN.md）。
#
# 注意：该ID是与账号绑定的设备标识，请勿写入本仓库或任何公开位置。
# 本脚本仅将结果打印至终端，内容只保留在内存中，不写入磁盘。
#
# 权限说明：ID保存在Google Play服务私有目录中（com.google.android.gms/shared_prefs/Checkin.xml；
# 新版GMS不再写入com.google.android.gsf/databases/gservices.db），读取需要root权限。
# 依次尝试：1. adb root（开发构建）；2. setprop service.adb.root 1后adb root；
# 3. ReSukiSU的su -c（发布构建ro.debuggable=0需先安装ReSukiSU管理器并为Shell授予root权限）。
#
# 用法：bash scripts/google/gsf-android-id.sh [adb-serial]

set -uo pipefail
SER=${1:-${SER:-}}

die() { echo "错误：$*" >&2; exit 1; }

command -v adb >/dev/null 2>&1 || die "未找到adb，请先安装Android SDK Platform Tools并将其加入PATH"

A() {
    if [ -n "$SER" ]; then
        adb -s "$SER" "$@"
    else
        adb "$@"
    fi
}
S() { A shell "$@"; }

if ! ERR=$(S true 2>&1 >/dev/null); then
    ERR=$(printf '%s' "$ERR" | tr -d '\r' | sed '/^$/d')
    if [ -n "$SER" ]; then
        echo "错误：无法通过adb连接设备（序列号：$SER）" >&2
    else
        echo "错误：无法通过adb连接设备" >&2
    fi
    [ -n "$ERR" ] && printf '%s\n' "$ERR" | sed 's/^/  /' >&2
    exit 1
fi

A root >/dev/null 2>&1 || true
[ "$(S id -u 2>/dev/null | tr -d '\r')" = "0" ] || {
    S setprop service.adb.root 1 >/dev/null 2>&1 || true
    A root >/dev/null 2>&1 || true
}

CHECKIN=/data/data/com.google.android.gms/shared_prefs/Checkin.xml
# R "<命令>"：以root权限在设备上执行命令并原样带回stdout（exec-out不经pty，不附加\r）。
# 注意：<命令>中不能包含单引号，su路径会将其包入su -c '…'。
if [ "$(S id -u 2>/dev/null | tr -d '\r')" = "0" ]; then
    R() { A exec-out "$1"; }
elif [ "$(S "su -c 'id -u'" 2>/dev/null | tr -d '\r')" = "0" ]; then
    R() { A exec-out "su -c '$1'"; }
else
    die "需要root权限。发布构建（ro.debuggable=0）：请先安装ReSukiSU管理器，为Shell（com.android.shell）授予root权限后重试；开发构建：请先执行adb root（或adb shell setprop service.adb.root 1 && adb root）"
fi

# 整份XML读取至内存后在本机解析，不写入磁盘。
XML=$(R "cat $CHECKIN 2>/dev/null" | tr -d '\r')
ID=$(printf '%s\n' "$XML" | sed -n 's/.*name="android_id" *>\([0-9][0-9]*\)<.*/\1/p' | head -1)

if [ -z "$ID" ]; then
    {
        echo "错误：无法读取android_id。可能的原因："
        echo "  - 尚未登录Google账号，或Google Play服务尚未完成首次checkin（联网后请等待数分钟）"
        echo "  - 刚执行过恢复出厂设置，checkin完成后Android ID会变更，需重新登记"
        R "ls $CHECKIN 2>&1" | tr -d '\r' | sed 's/^/  /'
    } >&2
    exit 1
fi

LAST=$(printf '%s\n' "$XML" | sed -n 's/.*CheckinService_lastCheckinSuccessTime" value="\([0-9][0-9]*\)".*/\1/p' | head -1)
ADB_CMD="adb${SER:+ -s $SER}"

echo "Android ID：$ID"
if [ -n "$LAST" ]; then
    SEC=$((LAST / 1000))
    LAST_FMT=$(date -d "@$SEC" '+%Y-%m-%d %H:%M:%S %z' 2>/dev/null || date -r "$SEC" '+%Y-%m-%d %H:%M:%S %z' 2>/dev/null || echo "$LAST ms")
    echo "上次checkin：$LAST_FMT"
fi

cat <<TXT

请使用该设备上登录的同一Google账号访问以下页面进行登记：
    https://www.google.com/android/uncertified/

登记后通常需数分钟至数小时生效；随后请清除Google Play商店的存储数据并重新打开：
    $ADB_CMD shell pm clear com.android.vending

注意：
  - 恢复出厂设置或清除Google Play服务数据后，Android ID会变更，需重新登记。
  - 该登记仅解决“此设备未经Play保护机制认证”提示；Play Integrity（部分银行和支付应用使用的强校验）要求锁定的bootloader与Google签名的系统，本设备无法满足。
TXT
