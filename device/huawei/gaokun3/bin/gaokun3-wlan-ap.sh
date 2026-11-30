#!/vendor/bin/sh
# 开机设置wlan0稳定MAC并预创建用于STA+AP并发热点的wlan1接口。
#
# 预创建wlan1原因：
# - 本机legacy Wi-Fi HAL采用libwifi-hal-emu（BOARD_WLAN_DEVICE := emulator，见
#   frameworks/opt/net/wifi/libwifi_hal/Android.bp与device/generic/goldfish/wifi/wifi_hal/wifi_hal.cpp），
#   未实现wifi_virtual_interface_create；hardware/interfaces/wifi/aidl/default/wifi_legacy_hal.cpp
#   的handleVirtualInterfaceCreateOrDeleteStatus在收到NOT_SUPPORTED时仅通过if_nametoindex检查接口是否存在。
# - 开启STA+AP并发后wifi_chip.cpp（startIdxOfApIface）默认选用wlan1，而goldfish HAL在wifi_initialize阶段
#   （device/generic/goldfish/wifi/wifi_hal/info.cpp）枚举/sys/class/net下的wlan0/wlan1，因此须在Wi-Fi启用前建好。
# - 新建wlan1类型为managed（hostapd启动时通过nl80211 set_mode切换为AP）且保持down状态：mac80211仅在接口up时
#   经ieee80211_do_open->drv_add_interface向固件创建vdev，关闭热点时无额外固件、功耗或挂起开销。
#   初始地址由mac80211从ath11k地址列表（ath11k_mac_setup_mac_address_list）分配，热点启用后由框架设置随机MAC。

i=0
while [ ! -e /sys/class/net/wlan0 ]; do
    i=$((i + 1))
    if [ "$i" -ge 120 ]; then
        log -t gaokun3-wlan "60 秒内没等到 wlan0，不建 wlan1（热点将只能与 Wi-Fi 二选一）"
        exit 0
    fi
    sleep 0.5
done

# 为wlan0设置由SoC序列号派生的稳定MAC地址：
# patches/android/hardware-interfaces/0013仅修改HAL上报的出厂MAC（ETHTOOL_GPERMADDR）；当
# config_wifi_connected_mac_randomization_supported=false（rro/Gaokun3WifiOverlay）时框架连接前不改写
# 接口地址，wlan0会保留固件随机分配的00:03:7f:12:xx:xx。因此在接口up前直接写入同一派生值（若已up则跳过以免断网）。
# gaokun3_stable_mac <接口名> <序列号>与HAL的gaokun3StableMac算法一致：对"gaokun3-wifi-mac:<接口名>:<序列号>"
# 计算FNV-1a 64位哈希，取低6字节（小端）并清除组播位、置位本地管理位。因mksh仅支持32位整数运算，
# 拆分为4个16位分量h3:h2:h1:h0，按0x100000001b3=2^40+0x1b3分步计算。
gaokun3_stable_mac() {
    _h0=$((0x2325)); _h1=$((0x8422)); _h2=$((0x9ce4)); _h3=$((0xcbf2))
    for _c in $(printf '%s' "gaokun3-wifi-mac:$1:$2" | od -An -tu1); do
        _h0=$(( _h0 ^ _c ))
        _a0=$(( _h0 * 0x1b3 )); _a1=$(( _h1 * 0x1b3 + (_a0 >> 16) )); _a2=$(( _h2 * 0x1b3 + (_a1 >> 16) )); _a3=$(( _h3 * 0x1b3 + (_a2 >> 16) ))
        _a0=$(( _a0 & 0xffff )); _a1=$(( _a1 & 0xffff )); _a2=$(( _a2 & 0xffff )); _a3=$(( _a3 & 0xffff ))
        _s2=$(( _a2 + ((_h0 << 8) & 0xffff) ))
        _s3=$(( _a3 + (((_h0 >> 8) | (_h1 << 8)) & 0xffff) + (_s2 >> 16) ))
        _h0=$_a0; _h1=$_a1; _h2=$(( _s2 & 0xffff )); _h3=$(( _s3 & 0xffff ))
    done
    printf '%02x:%02x:%02x:%02x:%02x:%02x\n' $(( ((_h0 & 0xff) & 0xfe) | 0x02 )) $(( _h0 >> 8 )) $(( _h1 & 0xff )) $(( _h1 >> 8 )) $(( _h2 & 0xff )) $(( _h2 >> 8 ))
}

SERIAL=$(cat /sys/devices/soc0/serial_number 2>/dev/null)
if [ -n "$SERIAL" ] && [ "$SERIAL" != 0 ]; then
    WANT=$(gaokun3_stable_mac wlan0 "$SERIAL")
    HAVE=$(cat /sys/class/net/wlan0/address 2>/dev/null)
    if [ "$HAVE" = "$WANT" ]; then
        :
    elif [ "$(( $(cat /sys/class/net/wlan0/flags 2>/dev/null || echo 0) & 1 ))" = 1 ]; then
        log -t gaokun3-wlan "wlan0 已经 up（$HAVE），这次不改成稳定 MAC $WANT"
    elif /vendor/bin/ifconfig wlan0 hw ether "$WANT"; then
        log -t gaokun3-wlan "wlan0 MAC $HAVE → $WANT（由 SoC 序列号派生，与 HAL 的出厂 MAC 相同）"
    else
        log -t gaokun3-wlan "wlan0 改 MAC 失败（$HAVE，想要 $WANT）"
    fi
else
    log -t gaokun3-wlan "读不到 soc0/serial_number，wlan0 沿用固件给的 MAC"
fi

if [ -e /sys/class/net/wlan1 ]; then
    exit 0
fi

if /vendor/bin/iw dev wlan0 interface add wlan1 type managed; then
    log -t gaokun3-wlan "已建 wlan1（给热点用）：$(cat /sys/class/net/wlan1/address 2>/dev/null)"
else
    log -t gaokun3-wlan "iw 建 wlan1 失败（热点将只能与 Wi-Fi 二选一）"
fi
exit 0
