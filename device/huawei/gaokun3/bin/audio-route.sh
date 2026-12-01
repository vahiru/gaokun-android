#!/vendor/bin/sh
# 开机配置LPASS ALSA混音器路由（Android不带ALSA UCM）。
#
# 控件序列参考上游alsa-ucm-conf的sc8280xp配置（HUAWEI MateBook E Go与ThinkPad X13s共用
# Qualcomm/sc8280xp/HiFi.conf及audioreach拓扑固件）：
#   扬声器 = PCM 1（WSA_CODEC_DMA_RX_0 <- MultiMedia2）
#   耳机   = PCM 0（RX_CODEC_DMA_RX_0  <- MultiMedia1）
# 注：两颗WSA883x功放（sdw:1:...:1与:2）均可能触发SoundWire Alert（"Bus clash detected"）
# 并伴随保护中断或电平漂移，继续提高PA增益前需先确认功放状态。

# 必须将PATH固定在/system/bin：脚本以#!/vendor/bin/sh启动时默认优先搜索/vendor/bin，
# 会使log/sleep调用/vendor/bin/toybox_vendor（vendor_toolbox_exec），在非豁免域下触发AVC拒绝。
PATH=/system/bin:/system/xbin
export PATH

M=/system/bin/tinymix
[ -x $M ] || M=/vendor/bin/tinymix
[ -x $M ] || { log -t audioroute "找不到 tinymix，放弃"; exit 1; }

n=0
while [ ! -e /dev/snd/controlC0 ] && [ $n -lt 60 ]; do sleep 1; n=$((n+1)); done
[ -e /dev/snd/controlC0 ] || { log -t audioroute "等不到声卡（60s）"; exit 1; }

# 扬声器增益与端口配置：
# - BOOST保持关闭（0）：该开关控制SoundWire端口使能（wsa883x_set_swr_port(WSA883X_PORT_BOOST)），
#   开启会导致音频流起停爆音，关闭不影响稳态响度（偏差<0.3dB）。
# - 数字增益不超过单位增益84（0dB），响度由PA提供，避免高电平素材数字削波（90=+6dB会导致-6dBFS削波）。
# - 通过右功放DT节点是否存在qcom,port-mapping区分内核版本（需gaokun3_scripts.te授予sysfs stat权限）：
#   * 存在（含linux-patches:patches/audio/0002–0003与linux-patches:patches/dts/0019）：VISENSE=0（无扬声器保护时关闭，
#     与上游UCM一致）、WSA_DIG=78（-6dB，补偿动态DRE带来的约+6dB满幅增量）。
#   * 不存在（旧内核）：VISENSE=1、WSA_DIG=84（无端口映射时VISENSE=0+BOOST=0会使右DAC落入3号端口而无声）。
# - 此处设为基准数字音量；低音处理（speakerfx）在播放时临时将数字音量提至84并在结束后恢复（见speakerfx/README.md）。
SPK_MAP=/sys/firmware/devicetree/base/soc@0/soundwire@3250000/wsa8830-right@0,2/qcom,port-mapping
if [ -e "$SPK_MAP" ]; then
    VISENSE=0; WSA_DIG=78
else
    VISENSE=1; WSA_DIG=84
fi
set -- \
    "WSA_CODEC_DMA_RX_0 Audio Mixer MultiMedia2" 1 \
    "WSA RX0 MUX" AIF1_PB \
    "WSA RX1 MUX" AIF1_PB \
    "WSA_RX0 INP0" RX0 \
    "WSA_RX1 INP0" RX1 \
    "WSA_COMP1 Switch" 1 \
    "WSA_COMP2 Switch" 1 \
    "SpkrLeft COMP Switch" 1 \
    "SpkrLeft BOOST Switch" 0 \
    "SpkrLeft VISENSE Switch" $VISENSE \
    "SpkrLeft DAC Switch" 1 \
    "SpkrRight COMP Switch" 1 \
    "SpkrRight BOOST Switch" 0 \
    "SpkrRight VISENSE Switch" $VISENSE \
    "SpkrRight DAC Switch" 1 \
    "SpkrLeft PA Volume" 17 \
    "SpkrRight PA Volume" 17 \
    "WSA_RX0 Digital Volume" $WSA_DIG \
    "WSA_RX1 Digital Volume" $WSA_DIG

apply() {
    while [ $# -ge 2 ]; do
        $M "$1" "$2" >/dev/null 2>&1 || log -t audioroute "设置失败: $1 -> $2"
        shift 2
    done
}
apply "$@"
# 混音器应用完成后向speakerfx通告基准数字音量；未设置该属性时speakerfx不操作混音器。
setprop vendor.gaokun3.audioroute.spkdig "$WSA_DIG" ||
    log -t audioroute "写不进 vendor.gaokun3.audioroute.spkdig（低音处理不会借数字音量余量）"

# PA音量分两步写入以兼容新旧内核：上方已设为上游上限17（0dB），此处再尝试提升至PA_TARGET=21（+6dB，
# 步进1.5dB，linux-patches:patches/audio/0001将上限放宽至23/+9dB）。不可颠倒写入顺序；
# 若任一通道失败则双侧回退至17，保持左右声道平衡。进一步提高PA增益前需检查起停爆音及
# /sys/class/hwmon/*/temp1_input功放温度。
PA_TARGET=21
if $M "SpkrLeft PA Volume" $PA_TARGET >/dev/null 2>&1 &&
   $M "SpkrRight PA Volume" $PA_TARGET >/dev/null 2>&1; then
    PA_NOW=$PA_TARGET
else
    $M "SpkrLeft PA Volume" 17 >/dev/null 2>&1
    $M "SpkrRight PA Volume" 17 >/dev/null 2>&1
    PA_NOW=17
fi

log -t audioroute "扬声器路由已应用（PCM1 / WSA / 数字=$WSA_DIG / PA=$PA_NOW / BOOST=off 防爆音 / VISENSE=$VISENSE）"

# 耳机路由（PCM 0 / RX_CODEC_DMA_RX_0 <- MultiMedia1）
# 序列对应上游ALSA UCM2：
#   codecs/wcd938x/HeadphoneABEnableSeq.conf
#   codecs/qcom-lpass/rx-macro/HeadphoneEnableSeq.conf
#   codecs/qcom-lpass/rx-macro/init.conf（RX_RXn Digital Volume 84）
#
# 关键约束：
# - 必须完整配置插值器链（RX INTn_1 MIX1 INP0与RX INTn DEM MUX=CLSH_DSM_OUT），否则DAPM通路断开导致PCM 0无法打开。
# - 双侧压扩器均须关闭（RX_COMPn Switch=0、HPHx_COMP Switch=0，同上游alsa-ucm-conf PR #670）：
#   HPHx_COMP为0时wcd938x锁定寄存器增益，若数字侧压扩器仍开启会导致低电平（<-22dBFS）被净抬升约20dB；
#   主线wcd938x放音后无法将GAIN_SRC_SEL切回压扩器，且lpass-rx-macro在流开启期间关闭RX_COMPn不会立即生效。
# - RX HPH Mode采用CLS_AB_LOHIFI（与上游sc8280xp AB类配置一致）：Class-H在大摆幅下削波（CLS_H_LOHIFI自-6dBFS起），
#   Class-AB电源轨固定、无削波，同档音量输出比CLS_H_ULP/CLS_AB高约5.6dB。
# - HPHL/R Volume设为8（-18dB；刻度为-30+1.5*v dB，上限24=+6dB），抵消CLS_AB_LOHIFI的+5.6dB增益差，
#   留约5dB不削波余量，用户音量由Android框架控制。
# 扬声器（WSA）与耳机（RX）后端独立，可在开机时同时配置，由DAPM按需上电。
set --     "RX_CODEC_DMA_RX_0 Audio Mixer MultiMedia1" 1     "RX_RX0 Digital Volume" 84     "RX_RX1 Digital Volume" 84     "HPHL Volume" 8     "HPHR Volume" 8     "HPHL_RDAC Switch" 1     "HPHR_RDAC Switch" 1     "HPHL Switch" 1     "HPHR Switch" 1     "HPHR_COMP Switch" 0     "HPHL_COMP Switch" 0     "CLSH Switch" 1     "LO Switch" 1     "RX HPH Mode" CLS_AB_LOHIFI     "RX_HPH PWR Mode" LOHIFI     "RX_MACRO RX0 MUX" AIF1_PB     "RX_MACRO RX1 MUX" AIF1_PB     "RX INT0_1 MIX1 INP0" RX0     "RX INT1_1 MIX1 INP0" RX1     "RX INT0 DEM MUX" CLSH_DSM_OUT     "RX INT1 DEM MUX" CLSH_DSM_OUT     "RX_COMP1 Switch" 0     "RX_COMP2 Switch" 0
apply "$@"

log -t audioroute "耳机路由已应用（PCM0 / RX / HPH=-18dB / AB类 / 压扩器关 / 含插值器链）"

# 耳机麦克风路由（PCM 2 / TX_CODEC_DMA_TX_3 -> MultiMedia3）
# 序列对应codecs/wcd938x/HeadphoneMicEnableSeq.conf与codecs/qcom-lpass/tx-macro/HeadphoneMicEnableSeq.conf。
# ADC2 Volume=10对应+15dB（analog_gain范围0..20对应0..30dB）。
set --     "MultiMedia3 Mixer TX_CODEC_DMA_TX_3" 1     "ADC2_MIXER Switch" 1     "HDR12 MUX" NO_HDR12     "ADC2 MUX" INP2     "ADC2 Switch" 1     "TX1 MODE" ADC_NORMAL     "ADC2 Volume" 10     "TX DEC0 MUX" SWR_MIC     "TX SMIC MUX0" ADC1     "TX_AIF1_CAP Mixer DEC0" 1     "TX_DEC0 Volume" 110
apply "$@"

log -t audioroute "耳机麦路由已应用（PCM2 / TX）"

# 内置麦克风路由（PCM 3 / VA_CODEC_DMA_TX_0 -> MultiMedia4）
# 序列对应上游UCM的codecs/qcom-lpass/va-macro/DMIC0EnableSeq.conf与DMIC1EnableSeq.conf。
# 必须接通MultiMedia4 Mixer与VA DMIC通路以构成完整DAPM路径，否则PCM 3无法打开。
# 注：PCM 2与PCM 3采集设备均仅支持双声道（channels min=2 max=2），单声道参数会被hw_params拒绝。
# VA_DECn Volume刻度为v-84 dB，112=+28dB；依赖linux-patches:patches/dts/0022抑制4.8MHz时钟下的脉冲噪声。
set -- \
    "MultiMedia4 Mixer VA_CODEC_DMA_TX_0" 1 \
    "VA DEC0 MUX" VA_DMIC \
    "VA DMIC MUX0" DMIC0 \
    "VA_AIF1_CAP Mixer DEC0" 1 \
    "VA_DEC0 Volume" 112 \
    "VA DEC1 MUX" VA_DMIC \
    "VA DMIC MUX1" DMIC1 \
    "VA_AIF1_CAP Mixer DEC1" 1 \
    "VA_DEC1 Volume" 112
apply "$@"

log -t audioroute "内置麦路由已应用（PCM3 / VA / DMIC0+1）"

# 与上游UCM的主要差异备忘：
# - HPHL/R Volume固定为8（上游开机为2），用户音量由Android框架管理。
# - SpkrLeft/Right BOOST Switch为0（上游为1），消除起停爆音且无响度损失。
# - SpkrLeft/Right VISENSE Switch与WSA_RXn Digital Volume按DT port-mapping动态选择（0/78或1/84）。
# - WSA_RXn Digital Volume刻度为v-84 dB，内核sound/soc/qcom/sc8280xp.c通过snd_soc_limit_volume()
#   限制上限（上游81=-3dB；linux-patches:patches/audio/0001调整为84=0dB防削波，并将PA上限由17提至23）。
