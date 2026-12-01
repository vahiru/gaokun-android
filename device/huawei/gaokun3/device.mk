#
# Huawei MateBook E Go (gaokun3)设备配置
#

LOCAL_PATH := device/huawei/gaokun3

# vendor基础组件（vendor_compatibility_matrix.xml、/vendor/bin/sh与toybox_vendor等）
# 随lineage_gaokun3.mk继承的full_base.mk -> base_vendor.mk一并安装。

# fstab：同时安装至正常启动的ramdisk（first-stage mount）与vendor分区。
# recovery放在boot里（BoardConfig.mk的BOARD_USES_RECOVERY_AS_BOOT），boot镜像的ramdisk即recovery的根目录，
# 正常启动用的文件在其中的first_stage_ramdisk/（first stage init切进该目录后按/fstab.<hardware>读取）。
# $(TARGET_COPY_OUT_RAMDISK)不进入这种boot镜像，故直接写目标路径。
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/fstab.gaokun3:$(TARGET_COPY_OUT_RECOVERY)/root/first_stage_ramdisk/fstab.gaokun3 \
    $(LOCAL_PATH)/fstab.gaokun3:$(TARGET_COPY_OUT_VENDOR)/etc/fstab.gaokun3

# 显示配置：亮度-尼特映射与HDR提亮，详见docs/dev/display-color.md。
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/etc/displayconfig/display_port_0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/displayconfig/display_port_0.xml

# init与ueventd配置。
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/init.gaokun3.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/hw/init.gaokun3.rc \
    $(LOCAL_PATH)/init.gaokun3.usb.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/hw/init.gaokun3.usb.rc \
    $(LOCAL_PATH)/ueventd.gaokun3.rc:$(TARGET_COPY_OUT_VENDOR)/etc/ueventd.rc \
    $(LOCAL_PATH)/init.recovery.gaokun3.rc:$(TARGET_COPY_OUT_RECOVERY)/root/init.recovery.gaokun3.rc

# 仅开发构建（GAOKUN3_DEV_BUILD=1）默认开启TCP adb，发布构建不开启（TCP adb监听所有网卡）。
# 须置于PRODUCT_SYSTEM_EXT_PROPERTIES（init上下文），vendor_init无权写入persist.adb.*属性。
# build.prop默认值不会写入/data/property/persistent_properties，仅运行时setprop会持久化。
ifeq ($(GAOKUN3_DEV_BUILD),1)
PRODUCT_SYSTEM_EXT_PROPERTIES += \
    persist.adb.tcp.port=5555
endif

# 注：crDroid上游仅在eng构建安装adb_root，userdebug发布构建不安装；设备树无法经PRODUCT_PACKAGES剔除上游包。

# 屏幕密度
# 面板分辨率1600x2560，物理尺寸166x266mm，对角12.34英寸，约245dpi。
# 取280：1dp=1.75px，最小宽度约914dp，横屏宽度约1463dp。按物理密度240（1067dp）时
# 界面在平板观看距离下偏小，320（800dp）及以上偏大。
# “显示大小”档位按默认值的0.7～1.5倍推算（DisplayDensityUtils），取280时为196～420，
# 最大一档约610dp，仍高于600dp大屏阈值（平行视界、ignoreOrientationRequest）；默认值>=286时会低于600dp。
PRODUCT_PROPERTY_OVERRIDES += \
    ro.sf.lcd_density=280

# USB gadget控制器（UDC名称为a600000.usb）。
PRODUCT_PROPERTY_OVERRIDES += \
    sys.usb.controller=a600000.usb

# USB Host特性：SystemServer仅在声明usb.host或usb.accessory时启动UsbService，缺少时
# getSystemService(USB_SERVICE)返回null。不声明accessory（主线内核无f_accessory）。
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.usb.host.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.usb.host.xml

# MIDI特性：SystemServer与Settings USB页据此启用MidiService及MIDI选项；
# gadget侧配合内核USB_CONFIGFS_F_MIDI与init.gaokun3.usb.rc中的functions/midi.gs5。
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.software.midi.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.software.midi.xml

# USB端口HAL（usb/）：向UsbPortManager上报port0状态并切换数据角色，主机枚举期间持wakelock阻止休眠，
# 并经linux-patches:patches/ec-usb/0015的android_usb类向UsbDeviceManager上报连接状态。
# 权限见ueventd.gaokun3.rc与sepolicy/hal_usb_default.te。
PRODUCT_PACKAGES += \
    android.hardware.usb-service.gaokun3

# 内存：zram交换空间
# 开机完成后由mmd（system/memory/mmd）将zram0配置为默认大小的交换空间（物理内存的一半，为压缩前容量上限，
# 压缩数据按需占用内存）。内核ZRAM与LZ4支持在linux-patches的config/kernel-config-android.sh中启用；以下属性的SELinux类型
# 允许vendor设置，mmd_setup策略由system/sepolicy提供。
# 无交换空间时，CachedAppOptimizer（am compact system）仅能回收文件页，会导致SurfaceFlinger、audioserver
# 与音频HAL的代码页反复被逐出并重新读回，引发画面剧烈掉帧与扬声器爆音；启用zram后可回收匿名页以避免代码页抖动。
PRODUCT_VENDOR_PROPERTIES += \
    mmd.zram.enabled=true \
    mmd.zram.comp_algorithm=lz4

# 安全HAL（软件实现）：本机无可用TEE，使用AOSP非安全实现供keystore2与gatekeeper启动
# （keystore2由init.rc的vdc keymaster earlyBootEnded同步等待，无法启动会阻塞开机）。
PRODUCT_PACKAGES += \
    com.android.hardware.keymint.rust_nonsecure \
    com.android.hardware.gatekeeper.nonsecure

# 基础HAL（lights示例实现会被下方android.hardware.light-service.gaokun3的overrides取代；
# IPower由下方lineage-libperfmgr提供）。刻意不安装vibrator示例HAL：本机无振动马达（无EV_FF），
# 缺失时VintfHalVibratorManager退回无硬件模式，且不违反FCM要求。
PRODUCT_PACKAGES += \
    android.hardware.health-service.example \
    android.hardware.memtrack-service.example \
    android.hardware.lights-service.example

# Power HAL
# Lineage的lineage-libperfmgr（hardware/lineage/interfaces/power-libperfmgr，与Pixel共用libperfmgr），
# 按power/powerhint.json处理触摸、启动应用、省电模式等提示，并为ADPF会话的线程设置uclamp。
# 三个目录各是一个Soong namespace，HAL依赖另外两个。配置的取值依据见power/README.md。
PRODUCT_SOONG_NAMESPACES += \
    hardware/google/interfaces \
    hardware/google/pixel/power-libperfmgr \
    hardware/lineage/interfaces/power-libperfmgr
PRODUCT_PACKAGES += \
    android.hardware.power-service.lineage-libperfmgr
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/power/powerhint.json:$(TARGET_COPY_OUT_VENDOR)/etc/powerhint.json \
    $(LOCAL_PATH)/power/task_profiles.json:$(TARGET_COPY_OUT_VENDOR)/etc/task_profiles.json
# HWUI默认不为应用的UI线程和RenderThread创建ADPF会话（frameworks/base libs/hwui/Properties.cpp，
# debug.hwui.use_hint_manager缺省为false）；没有会话，Power HAL无从按帧耗时调整这些线程的uclamp。
PRODUCT_VENDOR_PROPERTIES += \
    debug.hwui.use_hint_manager=true
# 本机没有显示空闲节点（idle_state），触摸提示按固定时长生效（1.4–5.65秒）；明确声明，HAL启动时不再报错。
PRODUCT_VENDOR_PROPERTIES += \
    vendor.powerhal.disp.idle_support=false

# 音频HAL APEX（android.hardware.audio.service-aidl.example为installable: false，须通过APEX安装；
# AudioService同步等待IAudioPolicyService，audioserver无法启动会触发system_server看门狗复位）。
PRODUCT_PACKAGES += \
    com.android.hardware.audio

# 自研温控HAL（取代com.android.hardware.thermal示例APEX；overrides对APEX无效，不可将示例APEX加入包列表）。
# 示例HAL的skin/battery关机阈值仅36.0°C，低于本机空载温度（36-37°C），实际阈值定义见thermal/Thermal.cpp。
PRODUCT_PACKAGES += \
    android.hardware.thermal-service.gaokun3

# 音频音效配置：关闭hardware/interfaces/audio/aidl/default中默认prebuilt_etc（仅门控该配置模块），
# 改用本设备树effects/audio_effects_config.xml（基于ROM默认配置的增量修改，同步ROM升级时须重新比对）。
# 两项须成对存在，缺少配置会导致effects HAL启动退出。
$(call soong_config_set_bool,hardware_interfaces_audio,use_default_audio_effects_config,false)
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/effects/audio_effects_config.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_effects_config.xml

# 扬声器增强AIDL音效（Histen引擎+LR4高通+makeup+限幅+软削波，详见effects/README.md）。
# 默认关闭；Parts写入persist.sys.gaokun3.histen，由histen.rc镜像至vendor.gaokun3.histen.on，
# 仅在启用且输出为内置扬声器时生效，其余直通。
PRODUCT_PACKAGES += \
    libgaokunhisteneffect
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/etc/histen.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/histen.rc

# Histen专有引擎二进制（不入版本库，按wildcard可选安装；缺失时音效仅运行扬声器滤波链，见effects/prebuilt/README.md）。
GAOKUN3_HISTEN_ENGINE := $(LOCAL_PATH)/effects/prebuilt/lib64/soundfx/libhw_histen_processing.so
ifneq ($(wildcard $(GAOKUN3_HISTEN_ENGINE)),)
PRODUCT_COPY_FILES += \
    $(GAOKUN3_HISTEN_ENGINE):$(TARGET_COPY_OUT_VENDOR)/lib64/soundfx/libhw_histen_processing.so
endif

# 音频策略配置：音频HAL按audio_policy_configuration.xml注册IModule实例，XInclude相对路径要求所有配置位于同目录。
# audio_policy_volumes.xml与default_volume_tables.xml须成对取自同一frameworks/av源码树以保持曲线名一致。
# bluetooth与usb策略使用本树自定义版本（bluetooth增加HFP端口；usb去掉HIDL时代的USB_ACCESSORY，并配合manifest.xml中的IModule/usb）。
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/audio/audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_policy_configuration.xml \
    $(LOCAL_PATH)/audio/primary_audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/primary_audio_policy_configuration.xml \
    frameworks/av/services/audiopolicy/config/r_submix_audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/r_submix_audio_policy_configuration.xml \
    $(LOCAL_PATH)/audio/bluetooth_audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/bluetooth_audio_policy_configuration.xml \
    frameworks/av/services/audiopolicy/config/audio_policy_volumes.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_policy_volumes.xml \
    frameworks/av/services/audiopolicy/config/default_volume_tables.xml:$(TARGET_COPY_OUT_VENDOR)/etc/default_volume_tables.xml \
    $(LOCAL_PATH)/audio/usb_audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/usb_audio_policy_configuration.xml

# 头戴耳机麦克风路由至hw:0,2（TX_CODEC_DMA_TX_3 -> MultiMedia3）：可插拔端口无法在策略XML指定address，
# 由patches/android/hardware-interfaces/0007在StreamPrimary按设备类型读取此属性。
PRODUCT_VENDOR_PROPERTIES += \
    ro.vendor.audio.primary.alsa.in_headset=CARD_0_DEV_2

# 低延迟播放：播放块5ms（240帧）使AudioFlinger启用FastMixer，由patches/android/hardware-interfaces/0008读取。
# 须与linux-patches:patches/audio/0008（q6apm-dai 240帧period步长）配套修改：内核为480帧步长时period仍会向上取整；
# 若内核为240帧而此处为10ms（HAL单次写2个period、ALSA为3个period），存在断音风险。
PRODUCT_VENDOR_PROPERTIES += \
    ro.vendor.audio.primary.out_latency_ms=5

# 播放方向ALSA缓冲为3个period（3×240帧=15ms），录音保持默认4个，由patches/android/hardware-interfaces/0011读取。
# 不可减至2个：DSP缺数据时扣留最后一个period且不报XRUN，会导致可听断音；若遇断音可先调回4。
PRODUCT_VENDOR_PROPERTIES += \
    ro.vendor.audio.primary.out_period_count=3

# 扬声器低音处理钩子（speakerfx/README.md）：经patches/android/hardware-interfaces/0009在写入ALSA前调用，
# 覆盖无法挂载会话音效的FAST轨；仅在扬声器增强开启且未使用Histen时生效。
# 安装至/vendor/lib64/soundfx，因音频APEX链接器命名空间仅放行该目录（patches/android/hardware-interfaces/0005）。
PRODUCT_PACKAGES += \
    libgaokunspeakerfx
PRODUCT_VENDOR_PROPERTIES += \
    ro.vendor.audio.primary.playback_hook=/vendor/lib64/soundfx/libgaokunspeakerfx.so

# 内置麦克风阵列采集钩子（micarray/README.md）：由patches/android/hardware-interfaces/0010调用，
# 接管时ALSA开启四路采集并将顶部三麦波束成形为双声道（延迟30ms；UNPROCESSED、VOICE_PERFORMANCE直通）。
# 四路采集依赖修改后的拓扑（micarray/tplg-four-channel-capture.py）及内核linux-patches:patches/audio/0006、0007；
# 系数文件不入版本库（wildcard可选安装，缺失时不接管，见micarray/prebuilt/README.md）。
PRODUCT_PACKAGES += \
    libgaokunmicarray
PRODUCT_VENDOR_PROPERTIES += \
    ro.vendor.audio.primary.capture_hook=/vendor/lib64/soundfx/libgaokunmicarray.so
GAOKUN3_MICARRAY_WEIGHTS := $(LOCAL_PATH)/micarray/prebuilt/hdrec_bf_data.bin
ifneq ($(wildcard $(GAOKUN3_MICARRAY_WEIGHTS)),)
PRODUCT_COPY_FILES += \
    $(GAOKUN3_MICARRAY_WEIGHTS):$(TARGET_COPY_OUT_VENDOR)/etc/micarray/hdrec_bf_data.bin
endif
# 麦克风降噪的场景开关：Parts“声音 -> 麦克风降噪”写persist.sys.gaokun3.denoise.*，此rc镜像为
# vendor.gaokun3.denoise.*供采集钩子读取（原因同histen.rc）。
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/etc/denoise.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/denoise.rc

# 麦克风降噪服务gk3denoised（denoise/README.md）：在CDSP的NPU上运行DeepFilterNet3，音频HAL采集钩子经
# /dev/socket/gk3denoise调用。QNN运行库与头文件、CDSP外壳和DSP侧C++库、FastRPC源码不入库，构建前须按
# denoise/prebuilt/README.md放入denoise/prebuilt/（模型已入库）；刻意不用wildcard，缺失时直接构建报错。
# ELF经PRODUCT_COPY_FILES安装至vendor依赖BoardConfig.mk的BUILD_BROKEN_ELF_PREBUILT_PRODUCT_COPY_FILES。
GAOKUN3_DENOISE := $(LOCAL_PATH)/denoise
PRODUCT_PACKAGES += \
    gk3denoised \
    libcdsprpc_gk3denoise
PRODUCT_COPY_FILES += \
    $(GAOKUN3_DENOISE)/prebuilt/qairt/lib/aarch64-android/libQnnHtp.so:$(TARGET_COPY_OUT_VENDOR)/lib64/gk3denoise/libQnnHtp.so \
    $(GAOKUN3_DENOISE)/prebuilt/qairt/lib/aarch64-android/libQnnHtpV68Stub.so:$(TARGET_COPY_OUT_VENDOR)/lib64/gk3denoise/libQnnHtpV68Stub.so \
    $(GAOKUN3_DENOISE)/prebuilt/qairt/lib/aarch64-android/libQnnSystem.so:$(TARGET_COPY_OUT_VENDOR)/lib64/gk3denoise/libQnnSystem.so \
    $(GAOKUN3_DENOISE)/prebuilt/qairt/lib/hexagon-v68/unsigned/libQnnHtpV68Skel.so:$(TARGET_COPY_OUT_VENDOR)/dsp/gk3denoise/libQnnHtpV68Skel.so \
    $(GAOKUN3_DENOISE)/prebuilt/dsp/fastrpc_shell_unsigned_3:$(TARGET_COPY_OUT_VENDOR)/dsp/gk3denoise/fastrpc_shell_unsigned_3 \
    $(GAOKUN3_DENOISE)/prebuilt/dsp/libc++.so.1:$(TARGET_COPY_OUT_VENDOR)/dsp/gk3denoise/libc++.so.1 \
    $(GAOKUN3_DENOISE)/prebuilt/dsp/libc++abi.so.1:$(TARGET_COPY_OUT_VENDOR)/dsp/gk3denoise/libc++abi.so.1 \
    $(GAOKUN3_DENOISE)/model/dfn3_v2_cal2_x8_a16w8_v68.bin:$(TARGET_COPY_OUT_VENDOR)/etc/gk3denoise/dfn3_v2_cal2_x8_a16w8_v68.bin \
    $(GAOKUN3_DENOISE)/prebuilt/qairt/LICENSE.pdf:$(TARGET_COPY_OUT_VENDOR)/etc/gk3denoise/QNN-LICENSE.pdf \
    $(GAOKUN3_DENOISE)/prebuilt/qairt/NOTICE.txt:$(TARGET_COPY_OUT_VENDOR)/etc/gk3denoise/QNN-NOTICE.txt \
    $(GAOKUN3_DENOISE)/prebuilt/fastrpc/LICENSE.txt:$(TARGET_COPY_OUT_VENDOR)/etc/gk3denoise/fastrpc-LICENSE.txt \
    $(GAOKUN3_DENOISE)/model/LICENSE-MIT:$(TARGET_COPY_OUT_VENDOR)/etc/gk3denoise/DeepFilterNet-LICENSE-MIT \
    $(GAOKUN3_DENOISE)/model/LICENSE-APACHE:$(TARGET_COPY_OUT_VENDOR)/etc/gk3denoise/DeepFilterNet-LICENSE-APACHE

# 基础固件（配合命令行firmware_class.path=/vendor/firmware/保持相对路径；
# 华为DSP .mbn专有固件不在linux-firmware中，须按firmware/README.md提取）。
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/firmware/qcom/a660_sqe.fw:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/a660_sqe.fw \
    $(LOCAL_PATH)/firmware/qcom/a660_gmu.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/a660_gmu.bin \
    $(LOCAL_PATH)/firmware/qca/wcnhpbtfw21.tlv:$(TARGET_COPY_OUT_VENDOR)/firmware/qca/wcnhpbtfw21.tlv \
    $(LOCAL_PATH)/firmware/qca/wcnhpnv21g.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/qca/wcnhpnv21g.bin \
    $(LOCAL_PATH)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/qcadsp8280.mbn:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/qcadsp8280.mbn \
    $(LOCAL_PATH)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/qccdsp8280.mbn:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/qccdsp8280.mbn \
    $(LOCAL_PATH)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/qcslpi8280.mbn:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/qcslpi8280.mbn

# 图形栈（参考device/linaro/dragonboard/shared/graphics/高通主线方案）

# gralloc：minigbm（platform=msm为高通UBWC后端）
$(call soong_config_set,minigbm,platform,msm)
PRODUCT_PACKAGES += \
    android.hardware.graphics.allocator-service.minigbm \
    mapper.minigbm
PRODUCT_PROPERTY_OVERRIDES += \
    ro.hardware.gralloc=minigbm

# hwcomposer：drm_hwcomposer HWC3 APEX
PRODUCT_PACKAGES += \
    com.android.hardware.graphics.composer.drm_hwcomposer

# GLES/Vulkan：ANGLE提供GLES（Vulkan后端由ro.hardware.vulkan指定）；
# vulkan.pastel（SwiftShader）仅保留用于排障回退（需配合BoardConfig.mk同步调整SELinux）。
PRODUCT_PACKAGES += \
    libEGL_angle \
    libGLESv1_CM_angle \
    libGLESv2_angle \
    vulkan.pastel
# OpenGL ES 3.2（0x30002），与ANGLE over Turnip（Adreno 690）及下方AEP特性声明保持一致。
PRODUCT_PROPERTY_OVERRIDES += \
    ro.opengles.version=196610
# EGL驱动选择（frameworks/native/opengl/libs/EGL/Loader.cpp按persist.graphics.egl、ro.hardware.egl、
# ro.board.platform依次取首个非空值）。两项须同时设置：设置中的ANGLE开关读取persist.graphics.egl，
# 而关闭“开发者选项”会清空persist.graphics.egl（GraphicsDriverEnableAngleAsSystemDriverController），
# 缺少ro.hardware.egl=angle作为回退会导致下次开机zygote在preload阶段因未找到GLES驱动而中止。
PRODUCT_PROPERTY_OVERRIDES += \
    persist.graphics.egl=angle
PRODUCT_VENDOR_PROPERTIES += \
    ro.hardware.egl=angle
PRODUCT_VENDOR_PROPERTIES += \
    debug.hwui.renderer=skiagl
# 启用多文件EGL着色器/管线磁盘缓存（frameworks/native/opengl/libs/EGL/egl_cache.cpp）：
# 将默认单文件上限（总量2MiB、单条64KiB）提升至多文件模式（总量32MiB、单条8MiB），避免大型游戏反复重编着色器。
PRODUCT_VENDOR_PROPERTIES += \
    ro.egl.blobcache.multifile=true

# 禁用GameManagerService默认将未调用setFrameRate的游戏限制在60Hz（本机面板为120Hz）；
# 仍可由开发者选项中的“停用游戏默认帧率”开关在运行时调整。
PRODUCT_SYSTEM_EXT_PROPERTIES += \
    debug.graphics.game_default_frame_rate.disabled=true

# 启用SurfaceFlinger与WindowManager跨窗口模糊（锁屏、通知栏、控制中心及多任务界面）。
PRODUCT_SYSTEM_EXT_PROPERTIES += \
    ro.surface_flinger.supports_background_blur=1

# 广色域与HDR（docs/dev/display-color.md）：面板原生接近Display P3，内核在有工厂校准表时按连接器
# Colorspace属性切换sRGB与P3（缺失校准表时自动退回sRGB）；force_p3_support由patches/android/drm-hwcomposer/0002读取。
PRODUCT_SYSTEM_EXT_PROPERTIES += \
    ro.surface_flinger.has_wide_color_display=true
PRODUCT_VENDOR_PROPERTIES += \
    vendor.hwc.drm.force_p3_support=true \
    vendor.hwc.drm.force_hdr_support=true

# 颜色模式默认设为“鲜艳”（1=COLOR_MODE_SATURATED，SurfaceFlinger不做色彩管理，由内核按工厂P3校准输出）。
# 仅对全新安装生效，ColorDisplayService完成初始化后以/data持久化属性为准。
PRODUCT_SYSTEM_EXT_PROPERTIES += \
    persist.sys.sf.native_mode=1

# 内屏的自然方向为横屏：面板按竖屏扫描（1600x2560），接键盘横放时面板右侧朝上。设备树在面板节点上声明
# rotation = <90>（linux-patches:patches/dts/0031），面板驱动把它作为连接器的panel orientation属性上报
# （linux-patches:patches/drm/0015），drm_hwcomposer再把它作为屏幕的物理方向交给SurfaceFlinger
# （hwc3/ComposerClient.cpp，getDisplayPhysicalOrientation()）。SurfaceFlinger据此按2560x1600上报模式，
# 开机动画、WindowManager和应用都按横屏工作：ROTATION_0是接键盘横放，面板自身的竖屏是ROTATION_270。
# 随之调整的部分：
#   - 触摸屏和手写笔上报面板坐标：下方的usr/idc；
#   - 加速度计和陀螺仪：sensors-hal/Sensor.cpp；
#   - 相机的SENSOR_ORIENTATION：camera/Device.cpp；
#   - 指纹传感器（电源键）的位置：fingerprint/Service.cpp、rro/Gaokun3SystemUIFingerprintOverlay；
#   - 已保存的旋转锁定（Settings.System.USER_ROTATION）：parts/RotationLockMigration.java。
# 不再需要ro.bootanim.set_orientation_*：开机动画按上报的模式确定画面尺寸（cmds/bootanimation/BootAnimation.cpp，
# readyToRun()），WindowManager的初始旋转随之为0，外接显示器上的开机动画也不再横躺。

# 强制minigbm分配线性缓冲（关闭UBWC压缩，兼容SwiftShader排障回退）。
PRODUCT_VENDOR_PROPERTIES += \
    vendor.minigbm.debug=nocompression

# 指定msm的KMS主节点：simpledrm先占card0后被msm替代，msm实际位于card1；
# 不指定时drm_hwcomposer默认扫描card0并进入无头模式。主线驱动名为msm，走generic后端（非SdmBackend）。
PRODUCT_VENDOR_PROPERTIES += \
    vendor.hwc.drm.device=/dev/dri/card1

# 将看门狗（120秒）、输入分发ANR（10秒）及debuggerd/tombstoned/llkd超时统一放大2倍，
# 为冷启动预留余量，同时避免过高倍数导致卡死应用长时间不弹出ANR。
PRODUCT_VENDOR_PROPERTIES += \
    ro.hw_timeout_multiplier=2

# 可选项目版本属性：由构建环境变量GK3_VERSION注入（未设置时不写入），发版脚本scripts/release.sh会校验其取值。
# 属性上下文为vendor_gaokun3_prop（sepolicy/property_contexts），不修改OTA清单gaokun3.json中的version字段。
ifneq ($(GK3_VERSION),)
PRODUCT_VENDOR_PROPERTIES += \
    ro.vendor.gaokun3.version=$(GK3_VERSION)
endif

# 核心硬件与传感器特性：使用自定义tablet_core_hardware.xml剔除本机不存在的磁力计（sensor.compass），
# 并补充SH3001六轴IMU提供的陀螺仪（sensor.gyroscope）。
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/permissions/tablet_core_hardware.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/tablet_core_hardware.xml \
    frameworks/native/data/etc/android.hardware.sensor.gyroscope.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.gyroscope.xml

PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.opengles.aep.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.opengles.aep.xml \
    frameworks/native/data/etc/android.hardware.vulkan.level-1.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.vulkan.level.xml

# Vulkan 1.3与compute特性：Turnip在Adreno 690（a6xx且has_hw_multiview=True，见tu_device.cc）上报Vulkan 1.3。
# 未运行dEQP认证，刻意不声明android.software.vulkan.deqp.level。
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.vulkan.compute-0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.vulkan.compute.xml \
    frameworks/native/data/etc/android.hardware.vulkan.version-1_3.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.vulkan.version.xml

# Wi-Fi（ath11k主线 + AIDL HAL APEX + wpa_supplicant）
# wpa_cli安装至/vendor/bin/wpa_cli用于调试（/data/vendor/wifi/wpa/sockets为0770 wifi:wifi，连接需root权限）。
# 注：Android 17（cp2a）启用RELEASE_DISABLE_WIFICOND=true，PRODUCT_SHIPPING_API_LEVEL>33默认不安装wificond，
# 框架改走Wi-Fi mainline的Java nl80211实现（WifiInjector -> Nl80211Native）；如需回退wificond，
# 须同时将wificond加入PRODUCT_PACKAGES并在Gaokun3WifiOverlay中设config_wificondMigrationEnabled=false。
# RELEASE_WIFI_MAINLINE_SUPPLICANT_BINARY增加的wpa_supplicant_mainline仅用于NAN/USD，不替换vendor wpa_supplicant。
PRODUCT_PACKAGES += \
    com.android.hardware.wifi \
    wpa_supplicant \
    wpa_cli

# SoftAP（热点）：提供IHostapd/default服务，配合BoardConfig.mk的WIFI_HAL_INTERFACE_COMBINATIONS实现STA+AP并发。
PRODUCT_PACKAGES += \
    hostapd \
    hostapd_cli

# vendor侧iw（/vendor/bin/iw，供vendor域脚本执行），用于开机预建热点接口wlan1及配置待机推送WoWLAN规则。
PRODUCT_PACKAGES += \
    iw_vendor
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/bin/gaokun3-wlan-ap.sh:$(TARGET_COPY_OUT_VENDOR)/bin/gaokun3-wlan-ap.sh
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/bin/gaokun3-wifi-wake.sh:$(TARGET_COPY_OUT_VENDOR)/bin/gaokun3-wifi-wake.sh

# 调大Wi-Fi TCP接收缓冲区上限（rro/Gaokun3WifiOverlay，8MB替代默认2MB），提升高延迟单连接（如系统OTA）吞吐。
PRODUCT_PACKAGES += \
    Gaokun3WifiOverlay

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/wifi/wpa_supplicant.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/wpa_supplicant.rc \
    frameworks/native/data/etc/android.hardware.wifi.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.wifi.xml

# WLAN直连：框架只在声明android.hardware.wifi.direct时启动WifiP2pService，crDroid的设置也只在声明后显示
# “WLAN直连”。p2p_supplicant_overlay.conf的作用见文件内说明，P2P接口名见下方的wifi.direct.interface。
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.wifi.direct.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.wifi.direct.xml \
    $(LOCAL_PATH)/wifi/p2p_supplicant_overlay.conf:$(TARGET_COPY_OUT_VENDOR)/etc/wifi/p2p_supplicant_overlay.conf

# WCN6855固件，来自linux-firmware。设备树的qcom,calibration-variant是HW_GK3（linux-patches:patches/dts/0027），
# 本机芯片上报qmi-chip-id=18，而linux-firmware只在qmi-chip-id=2下登记了HW_GK3，所以board-2.bin要先用
# scripts/wifi/ath11k-board-alias.py补上qmi-chip-id=18的名称。缺少这个名称时驱动会改用通用板级数据，
# 信号弱约22dB，因此构建直接失败。
GAOKUN3_WLAN_BOARD := $(LOCAL_PATH)/firmware/ath11k/WCN6855/hw2.0/board-2.bin
ifneq ($(shell grep -qaF 'subsystem-device=0108,qmi-chip-id=18,qmi-board-id=255,variant=HW_GK3' $(GAOKUN3_WLAN_BOARD) 2>/dev/null && echo yes),yes)
$(error WCN6855 board-2.bin lacks the qmi-chip-id=18 HW_GK3 board name: see device/huawei/gaokun3/firmware/README.md)
endif
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/firmware/ath11k/WCN6855/hw2.0/amss.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/ath11k/WCN6855/hw2.0/amss.bin \
    $(LOCAL_PATH)/firmware/ath11k/WCN6855/hw2.0/board-2.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/ath11k/WCN6855/hw2.0/board-2.bin \
    $(LOCAL_PATH)/firmware/ath11k/WCN6855/hw2.0/m3.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/ath11k/WCN6855/hw2.0/m3.bin \
    $(LOCAL_PATH)/firmware/ath11k/WCN6855/hw2.0/regdb.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/ath11k/WCN6855/hw2.0/regdb.bin

# wifi.direct.interface：Wi-Fi HAL的createP2pIface按这个属性确定P2P接口名，只登记、不创建网卡，默认值p2p0在本机
# 不存在。名称以p2p-dev-开头时，wpa_supplicant通过nl80211在wlan0所在的无线网卡上自行创建P2P Device（不是网卡，
# ath11k为WCN6855声明了P2P-device），群组接口p2p-wlan0-N也由它创建，不经过libwifi-hal-emu。
PRODUCT_VENDOR_PROPERTIES += \
    wifi.interface=wlan0 \
    wifi.direct.interface=p2p-dev-wlan0

# 硬件芯片为WCN6855 hw2.1，上游WHENCE将hw2.1软链至hw2.0，此处将hw2.0固件同步安装一份至hw2.1路径。
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/firmware/ath11k/WCN6855/hw2.0/amss.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/ath11k/WCN6855/hw2.1/amss.bin \
    $(LOCAL_PATH)/firmware/ath11k/WCN6855/hw2.0/board-2.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/ath11k/WCN6855/hw2.1/board-2.bin \
    $(LOCAL_PATH)/firmware/ath11k/WCN6855/hw2.0/m3.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/ath11k/WCN6855/hw2.1/m3.bin \
    $(LOCAL_PATH)/firmware/ath11k/WCN6855/hw2.0/regdb.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/ath11k/WCN6855/hw2.1/regdb.bin

# cfg80211的无线监管数据库（wifi/regdb，wireless-regdb发布包）。cfg80211在/vendor挂载前加载它，/vendor/firmware里也没有这份文件，
# 所以安装至boot镜像ramdisk根目录的/lib/firmware，并在first_stage_ramdisk/lib/firmware再装一份（见下方ramdisk固件副本一节）：
# 它在/init启动前后几十毫秒内异步请求，可能落在first stage init切进first_stage_ramdisk/之后。缺少它时，下发国家码后cfg80211会
# 反复等待CRDA超时约30秒，期间后续的国家码请求都要排队。见wifi/regdb/README.md。
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/wifi/regdb/regulatory.db:$(TARGET_COPY_OUT_RECOVERY)/root/lib/firmware/regulatory.db \
    $(LOCAL_PATH)/wifi/regdb/regulatory.db.p7s:$(TARGET_COPY_OUT_RECOVERY)/root/lib/firmware/regulatory.db.p7s \
    $(LOCAL_PATH)/wifi/regdb/regulatory.db:$(TARGET_COPY_OUT_RECOVERY)/root/first_stage_ramdisk/lib/firmware/regulatory.db \
    $(LOCAL_PATH)/wifi/regdb/regulatory.db.p7s:$(TARGET_COPY_OUT_RECOVERY)/root/first_stage_ramdisk/lib/firmware/regulatory.db.p7s

# goldfish命名空间：提供主线nl80211通用Wi-Fi HAL实现libwifi-hal-emu。
PRODUCT_SOONG_NAMESPACES += device/generic/goldfish

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/wifi/wpa_supplicant.conf:$(TARGET_COPY_OUT_VENDOR)/etc/wifi/wpa_supplicant.conf

# 相机HAL（AIDL，基于external/libcamera与qcom-ife硬件ISP，详见docs/dev/camera.md与patches/libcamera/）。
# 构建前须确保external/libcamera/generated/已由meson生成就位。
PRODUCT_PACKAGES += \
    android.hardware.camera.provider-service.gaokun3 \
    libcamera_gk3 \
    libcamera_base_gk3 \
    libcamera_ipa_qcom_ife_gk3

# 相机特性与qcom-ife IPA调优配置（路径须符合libcamera config.h定义的IPA_CONFIG_DIR=/vendor/etc/libcamera/ipa，
# 缺失<传感器型号>.yaml与uncalibrated.yaml会导致IPA初始化失败、摄像头无法注册；须与patches/libcamera同步）。
# 相机设备节点权限统一写在ueventd.gaokun3.rc，不可另行覆盖/vendor/etc/ueventd.rc。
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/camera/gaokun3-camera-features.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/gaokun3-camera-features.xml \
    $(LOCAL_PATH)/camera/ipa-data/qcom-ife/hi846.yaml:$(TARGET_COPY_OUT_VENDOR)/etc/libcamera/ipa/qcom-ife/hi846.yaml \
    $(LOCAL_PATH)/camera/ipa-data/qcom-ife/ov13b10.yaml:$(TARGET_COPY_OUT_VENDOR)/etc/libcamera/ipa/qcom-ife/ov13b10.yaml \
    $(LOCAL_PATH)/camera/ipa-data/qcom-ife/s5k3l6.yaml:$(TARGET_COPY_OUT_VENDOR)/etc/libcamera/ipa/qcom-ife/s5k3l6.yaml \
    $(LOCAL_PATH)/camera/ipa-data/qcom-ife/s5k4h7.yaml:$(TARGET_COPY_OUT_VENDOR)/etc/libcamera/ipa/qcom-ife/s5k4h7.yaml \
    $(LOCAL_PATH)/camera/ipa-data/qcom-ife/uncalibrated.yaml:$(TARGET_COPY_OUT_VENDOR)/etc/libcamera/ipa/qcom-ife/uncalibrated.yaml

# 蓝牙（WCN6855 / hci_qca）：AOSP默认AIDL HAL的BluetoothHci.cpp优先通过NetBluetoothMgmt::openHci()
# 以HCI_CHANNEL_USER打开主线内核hci0，无需修改源码。
# 内核前提：CONFIG_RT_GROUP_SCHED必须关闭，否则bt_main_thread无法获取SCHED_FIFO而致命退出。
PRODUCT_PACKAGES += \
    android.hardware.bluetooth-service.default

PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.bluetooth.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.bluetooth.xml \
    frameworks/native/data/etc/android.hardware.bluetooth_le.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.bluetooth_le.xml

# 蓝牙profile开关（定义于system/libsysprop/srcs/android/sysprop/BluetoothProperties.sysprop）：
# Android 14起各profile未设置时默认关闭（仅运行AdapterService，可配对但无法使用音频/输入等服务）。
# 无modem/SIM故不开启sap.server；LE Audio（bap/ccp/csip/hap/mcp/vcp/bass）暂保持关闭。
PRODUCT_VENDOR_PROPERTIES += \
    bluetooth.profile.gatt.enabled=true \
    bluetooth.profile.a2dp.source.enabled=true \
    bluetooth.profile.avrcp.target.enabled=true \
    bluetooth.profile.hfp.ag.enabled=true \
    bluetooth.profile.hid.host.enabled=true \
    bluetooth.profile.hid.device.enabled=true \
    bluetooth.profile.bas.client.enabled=true \
    bluetooth.profile.asha.central.enabled=true \
    bluetooth.profile.opp.enabled=true \
    bluetooth.profile.pan.nap.enabled=true \
    bluetooth.profile.pan.panu.enabled=true \
    bluetooth.profile.pbap.server.enabled=true \
    bluetooth.profile.map.server.enabled=true

# 蓝牙通话（HFP软件数据通路）
# 本机声卡没有接蓝牙芯片的PCM/I2S后端，SCO音频只能经HCI传给协议栈，再经蓝牙音频HAL交给音频HAL的
# ModuleBluetooth。修改两个属性后要重启：
#   - bluetooth.sco.managed_by_audio：由音频框架按路由开关SCO。框架在AudioDeviceBroker构造时读入final字段，
#     蓝牙协议栈经AudioManager.isScoManagedByAudio()获知；协议栈只在这个模式下建立HFP会话
#     （packages/modules/Bluetooth/system/bta/ag/bta_ag_sco.cc的bta_ag_init_hfp_client_interface()）。
#     还需要ROM中的aconfig开关android.media.audio.sco_managed_by_audio与amsco_available_api（Android 17默认开启）。
#   - bluetooth.hfp.software_datapath.enabled：只由协议栈读取（蓝牙启动、HFP服务启动时与每次建立SCO时）。HFP会话用
#     软件数据通路，所有编解码器的数据都走HCI（CVSD由芯片编解码，mSBC与LC3由协议栈编解码）；不设时协议栈
#     按硬件offload建链，本机没有那条通路。
# 还需要audio/bluetooth_audio_policy_configuration.xml的HFP端口和patches/android/hardware-interfaces/0012。
PRODUCT_VENDOR_PROPERTIES += \
    bluetooth.sco.managed_by_audio=true \
    bluetooth.hfp.software_datapath.enabled=true

# 专有固件双路安装（GPU zap shader qcdxkmsuc8280.mbn、音频拓扑audioreach-tplg.bin、视频固件qcvss8280.mbn、
# pd_mapper服务表*.jsn；均不入库，见firmware/README.md）。
# 内核sound/soc/qcom/qdsp6/topology.c按qcom/<driver_name>/<card_name>-tplg.bin查找拓扑，
# 须同时安装为qcom/sc8280xp/SC8280XP-HUAWEI-GAOKUN3-tplg.bin，否则声卡无法注册。
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/qcdxkmsuc8280.mbn:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/qcdxkmsuc8280.mbn \
    $(LOCAL_PATH)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/audioreach-tplg.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/audioreach-tplg.bin \
    $(LOCAL_PATH)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/audioreach-tplg.bin:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/sc8280xp/SC8280XP-HUAWEI-GAOKUN3-tplg.bin \
    $(LOCAL_PATH)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/qcvss8280.mbn:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/qcvss8280.mbn \
    $(LOCAL_PATH)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/adspr.jsn:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/adspr.jsn \
    $(LOCAL_PATH)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/adspua.jsn:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/adspua.jsn \
    $(LOCAL_PATH)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/battmgr.jsn:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/battmgr.jsn \
    $(LOCAL_PATH)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/cdspr.jsn:$(TARGET_COPY_OUT_VENDOR)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/cdspr.jsn

# ramdisk固件副本：供remoteproc、GPU与蓝牙驱动在/vendor挂载前的首次probe阶段通过/lib/firmware回退路径加载。
# remoteproc与cfg80211是内置驱动，在内核执行/init之前就请求固件（实机dmesg中remoteproc约1.3秒；cfg80211约在/init前8至
# 15毫秒发起异步请求，见上方regulatory.db一节），
# 这时根目录是boot镜像ramdisk的根，即recovery的根目录（BOARD_USES_RECOVERY_AS_BOOT），不是first_stage_ramdisk/，
# 所以装在$(TARGET_COPY_OUT_RECOVERY)/root/lib/firmware。内核按init（PID 1）的根目录查找固件：first stage init切进
# first_stage_ramdisk/之后，recovery根目录下的/lib/firmware就不可见了，到切换至/system之前（实机约0.15秒；OTA后首次开机
# 要映射快照，约0.4秒）只能找到first_stage_ramdisk/lib/firmware；切换至/system之后、/vendor挂载之前（约20毫秒）两处均
# 不可见。切换至/system之前这段时间里可能请求的固件须在first_stage_ramdisk/lib/firmware再装一份：蓝牙（见下）与regulatory.db（见上）。
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/qcadsp8280.mbn:$(TARGET_COPY_OUT_RECOVERY)/root/lib/firmware/qcom/sc8280xp/HUAWEI/gaokun3/qcadsp8280.mbn \
    $(LOCAL_PATH)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/qccdsp8280.mbn:$(TARGET_COPY_OUT_RECOVERY)/root/lib/firmware/qcom/sc8280xp/HUAWEI/gaokun3/qccdsp8280.mbn \
    $(LOCAL_PATH)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/qcslpi8280.mbn:$(TARGET_COPY_OUT_RECOVERY)/root/lib/firmware/qcom/sc8280xp/HUAWEI/gaokun3/qcslpi8280.mbn \
    $(LOCAL_PATH)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/qcdxkmsuc8280.mbn:$(TARGET_COPY_OUT_RECOVERY)/root/lib/firmware/qcom/sc8280xp/HUAWEI/gaokun3/qcdxkmsuc8280.mbn \
    $(LOCAL_PATH)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/audioreach-tplg.bin:$(TARGET_COPY_OUT_RECOVERY)/root/lib/firmware/qcom/sc8280xp/HUAWEI/gaokun3/audioreach-tplg.bin \
    $(LOCAL_PATH)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/audioreach-tplg.bin:$(TARGET_COPY_OUT_RECOVERY)/root/lib/firmware/qcom/sc8280xp/SC8280XP-HUAWEI-GAOKUN3-tplg.bin \
    $(LOCAL_PATH)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/qcvss8280.mbn:$(TARGET_COPY_OUT_RECOVERY)/root/lib/firmware/qcom/sc8280xp/HUAWEI/gaokun3/qcvss8280.mbn \
    $(LOCAL_PATH)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/adspr.jsn:$(TARGET_COPY_OUT_RECOVERY)/root/lib/firmware/qcom/sc8280xp/HUAWEI/gaokun3/adspr.jsn \
    $(LOCAL_PATH)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/adspua.jsn:$(TARGET_COPY_OUT_RECOVERY)/root/lib/firmware/qcom/sc8280xp/HUAWEI/gaokun3/adspua.jsn \
    $(LOCAL_PATH)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/battmgr.jsn:$(TARGET_COPY_OUT_RECOVERY)/root/lib/firmware/qcom/sc8280xp/HUAWEI/gaokun3/battmgr.jsn \
    $(LOCAL_PATH)/firmware/qcom/sc8280xp/HUAWEI/gaokun3/cdspr.jsn:$(TARGET_COPY_OUT_RECOVERY)/root/lib/firmware/qcom/sc8280xp/HUAWEI/gaokun3/cdspr.jsn

# 蓝牙（hci_uart内置）在/init之前开始下载补丁（实机约1.4秒），经UART传完约需0.7秒，紧接着请求的NVM正好落在
# first stage init切进first_stage_ramdisk/之后（实机约2.11秒，晚于切换0.06至0.12秒），所以两份文件在first_stage_ramdisk/lib/firmware
# 也各装一份。缺少时首次初始化不带NVM，要到Android打开蓝牙、重新初始化时才从/vendor/firmware读到。
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/firmware/qca/wcnhpbtfw21.tlv:$(TARGET_COPY_OUT_RECOVERY)/root/lib/firmware/qca/wcnhpbtfw21.tlv \
    $(LOCAL_PATH)/firmware/qca/wcnhpnv21g.bin:$(TARGET_COPY_OUT_RECOVERY)/root/lib/firmware/qca/wcnhpnv21g.bin \
    $(LOCAL_PATH)/firmware/qca/wcnhpbtfw21.tlv:$(TARGET_COPY_OUT_RECOVERY)/root/first_stage_ramdisk/lib/firmware/qca/wcnhpbtfw21.tlv \
    $(LOCAL_PATH)/firmware/qca/wcnhpnv21g.bin:$(TARGET_COPY_OUT_RECOVERY)/root/first_stage_ramdisk/lib/firmware/qca/wcnhpnv21g.bin

# 硬件Vulkan（Turnip / freedreno on主线msm DRM）：
# 由scripts/mesa-a17/regen.sh基于external/mesa3d（26.1+）与mesa/hermetic/生成Android.bp并构建
# vulkan.freedreno（见docs/dev/mesa-a17.md；repo sync与tree-fixes后须重新运行regen.sh）。
# 依赖上方安装的qcdxkmsuc8280.mbn zap shader固件，缺失会导致adreno probe失败。
PRODUCT_PACKAGES += \
    vulkan.freedreno

# 指定硬件Vulkan驱动（如需回退至pastel软渲染，须同时按BoardConfig.mk说明恢复execmem策略）。
PRODUCT_VENDOR_PROPERTIES += \
    ro.hardware.vulkan=freedreno

# 构建期资源overlay（含Updater服务端地址等未声明<overlayable>的资源；子目录结构须匹配各模块resource_dirs）。
DEVICE_PACKAGE_OVERLAYS += device/huawei/gaokun3/overlay

# 静态RRO（system_ext）：将新装设备的默认备份通道设为Seedvault，覆盖MindTheGapps的GmsSettingsProviderOverlay
# （详见rro/Gaokun3SettingsProviderOverlay/Android.bp）。
PRODUCT_PACKAGES += \
    Gaokun3SettingsProviderOverlay

# 注：CPU温控已由linux-patches:patches/dts/0006在设备树中为cpu0-7添加85°C passive温控点与cpufreq cooling-maps，
# 不可再同时安装用户态thermal-guard.sh，避免与内核step_wise调速器冲突。

# 音频混音器路由初始化（Android无ALSA UCM，路由参数与增益说明见bin/audio-route.sh）。
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/bin/audio-route.sh:$(TARGET_COPY_OUT_VENDOR)/bin/audio-route.sh \
    $(LOCAL_PATH)/etc/audioroute.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/audioroute.rc

# 死锁取证看门狗与remoteproc回退脚本：每60秒轮询/proc线程状态，同一tid连续三次处于D状态时
# 采集一次现场至/data/vendor/gaokun3/hangdump-<uptime>/（每次开机最多一次）。
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/bin/gaokun3-hangdump.sh:$(TARGET_COPY_OUT_VENDOR)/bin/gaokun3-hangdump.sh \
    $(LOCAL_PATH)/bin/gaokun3-rproc-kick.sh:$(TARGET_COPY_OUT_VENDOR)/bin/gaokun3-rproc-kick.sh \
    $(LOCAL_PATH)/etc/hangdump.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/hangdump.rc

# 整机序列号：gk3boot从SMBIOS取序列号并传androidboot.serialno；没有传时，etc/serialno.rc在init阶段运行
# bin/gaokun3-serialno.sh读SMBIOS的序列号，再由vendor_init写入ro.boot.serialno与ro.serialno。
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/bin/gaokun3-serialno.sh:$(TARGET_COPY_OUT_VENDOR)/bin/gaokun3-serialno.sh \
    $(LOCAL_PATH)/etc/serialno.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/serialno.rc

# 待机总开关persist.vendor.gaokun3.allow_suspend，默认1（允许s2idle）：
#   - init.gaokun3.rc在1时释放wakelock gaokun3_nosuspend，在0时重新获取，运行中两个方向均立即生效。
#     开机时属性触发器可能先按此处的默认值释放，持久值0加载后再重新获取。
#   - port0在两种USB角色下都可以挂起（vreg_l9d常开，linux-patches:patches/dts/0017），息屏时不切换角色；
#     主机枚举了平板时，由USB端口HAL持有gaokun3_usbhost（usb/Usb.cpp开头）。
#   - 修改方法（persist属性，重启后保留）：写persist.sys.gaokun3.allow_suspend（init.gaokun3.rc镜像成vendor属性），
#     或在root下直接setprop persist.vendor.gaokun3.allow_suspend。普通adb shell在enforcing下无法设置vendor属性。
#   - 属性名用vendor前缀：persist.gaokun3.*会落在property_contexts末尾的默认规则*上，即default_prop，enforcing下除init外
#     均不可写，而vendor的property_contexts只许标注vendor前缀。persist.sys.gaokun3.*（键盘、触摸模式）保持
#     system_prop，供Parts写入。
PRODUCT_VENDOR_PROPERTIES += \
    persist.vendor.gaokun3.allow_suspend=1

# Aperture的按应用兼容覆盖（etc/compat_framework_overrides.xml，内含各项说明）：让它在大屏方向策略下
# 把屏幕转为竖屏使用，其他应用不受影响。CompatConfig在开机时读取/product/etc/appcompat下的这个文件
# （services/core/java/com/android/server/compat/CompatConfig.java，STATIC_OVERRIDES_PRODUCT_DIR）。
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/etc/compat_framework_overrides.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/appcompat/compat_framework_overrides.xml

# 触摸屏和手写笔上报面板（竖屏）坐标，而屏幕的自然方向是横屏（见上方关于自然方向的说明）。
# InputReader先按厂商和产品号、再按设备名查找配置文件（frameworks/native libs/input/InputDevice.cpp，
# getInputDeviceConfigurationFilePathByDeviceIdentifier()），详见各文件中的注释。
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/idc/Himax_Capacitive_TouchScreen.idc:$(TARGET_COPY_OUT_VENDOR)/usr/idc/Himax_Capacitive_TouchScreen.idc \
    $(LOCAL_PATH)/idc/Vendor_12d1_Product_cd54.idc:$(TARGET_COPY_OUT_VENDOR)/usr/idc/Vendor_12d1_Product_cd54.idc

# tinyalsa工具集：audio-route.sh依赖tinymix配置混音器，其余用于硬件音频调试（扬声器位于hw:0,1）。
PRODUCT_PACKAGES += \
    tinymix \
    tinyplay \
    tinycap \
    tinypcminfo

# 传感器栈（SLPI DSP SSC，详见docs/dev/sensors-ssc-protocol.md）：
# 本机传感器（SH3001 IMU、TCS3701光感、铰链角等）挂在SLPI DSP上，由hexagonrpcd经FastRPC向DSP提供
# 只读配置VFS（-R /vendor/etc/hexagonrpcd-root），DSP启动SSC后经QRTR服务400回传读数。
# 依赖内核CONFIG_QCOM_FASTRPC=y、ueventd.gaokun3.rc的/dev/fastrpc-sdsp权限与patches/android/hexagonrpc/0001。
PRODUCT_PACKAGES += \
    hexagonrpcd \
    hexagonrpcd-sdsp.rc

# QRTR服务列举工具（tools/qrtr-lookup/）与SSC命令行测试工具（ssc/）。
PRODUCT_PACKAGES += \
    gaokun3-qrtr-lookup

PRODUCT_PACKAGES += \
    gaokun3-ssc-test

# 自研AIDL传感器HAL（sensors-hal/），链入libgaokun3ssc提供加速度计、陀螺仪等传感器。
PRODUCT_PACKAGES += \
    android.hardware.sensors-service.gaokun3

# SLPI崩溃或自愈后恢复传感器链（停止HAL -> 重启hexagonrpcd -> 启动HAL，见bin/gaokun3-ssc-recover.sh）。
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/bin/gaokun3-ssc-recover.sh:$(TARGET_COPY_OUT_VENDOR)/bin/gaokun3-ssc-recover.sh \
    $(LOCAL_PATH)/etc/sscrecover.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/sscrecover.rc

# hexagonrpcd只读VFS根目录（路径由上游hexagonrpcd-sdsp.rc的-R参数固定）。
# 0字节空registry使DSP采用默认启用配置；不可使用sscregistrygen预生成，否则会破坏加速度计。
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/etc/hexagonrpcd-empty-registry:$(TARGET_COPY_OUT_VENDOR)/etc/hexagonrpcd-root/sensors/registry/registry \
    $(LOCAL_PATH)/hexagonrpcd-root/sensors/sns_reg.conf:$(TARGET_COPY_OUT_VENDOR)/etc/hexagonrpcd-root/sensors/sns_reg.conf \
    $(LOCAL_PATH)/hexagonrpcd-root/dsp/sdsp/RSCS.bin:$(TARGET_COPY_OUT_VENDOR)/etc/hexagonrpcd-root/dsp/sdsp/RSCS.bin

# 批量安装传感器JSON配置与socinfo文件。
PRODUCT_COPY_FILES += $(foreach f,$(wildcard $(LOCAL_PATH)/hexagonrpcd-root/sensors/config/*.json),\
    $(f):$(TARGET_COPY_OUT_VENDOR)/etc/hexagonrpcd-root/sensors/config/$(notdir $(f)))
PRODUCT_COPY_FILES += $(foreach f,$(wildcard $(LOCAL_PATH)/hexagonrpcd-root/socinfo/*),\
    $(f):$(TARGET_COPY_OUT_VENDOR)/etc/hexagonrpcd-root/socinfo/$(notdir $(f)))

# OTA内核解包与postinstall部署：
# boot_a/boot_b存放标准Android boot镜像（header v2）并由update_engine刷写。
# 在systemd-boot过渡期内，postinstall调用gaokun3-bootimg-extract从目标槽boot分区解包内核至ESP，
# 避免在vendor payload中重复携带约26MB启动文件。
# 注：内核经BoardConfig.mk的TARGET_PREBUILT_KERNEL提供（选用13MB的EFI_ZBOOT vmlinuz.efi以适配300MiB ESP），
# 不可再通过PRODUCT_COPY_FILES复制至$(PRODUCT_OUT)/kernel，否则会与build/make/core/Makefile规则冲突。
PRODUCT_PACKAGES += \
    gaokun3-bootimg-extract

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/bin/gaokun3-ota-postinstall.sh:$(TARGET_COPY_OUT_VENDOR)/bin/gaokun3-ota-postinstall.sh

# 统一EFI启动入口gk3boot.efi（tools/gk3boot/README.md）与可选fastboot执行端fastboot.img：
# 随vendor下发，由OTA postinstall与boot_control HAL（boot_control/Gk3Boot.cpp）部署至ESP的
# EFI/gk3boot/<version>/。二进制不入版本库（见prebuilt-gk3boot/README.md），gk3boot.efi与version
# 均存在时才打包安装；fastboot.img与gk3boot.efi共用同一version（更新任一文件须同步递增版本串）。
GAOKUN3_GK3BOOT_EFI := $(LOCAL_PATH)/prebuilt-gk3boot/gk3boot.efi
GAOKUN3_GK3BOOT_VER := $(LOCAL_PATH)/prebuilt-gk3boot/version
GAOKUN3_GK3BOOT_FB  := $(LOCAL_PATH)/prebuilt-gk3boot/fastboot.img
ifneq ($(and $(wildcard $(GAOKUN3_GK3BOOT_EFI)),$(wildcard $(GAOKUN3_GK3BOOT_VER))),)
# recovery放在boot里（BoardConfig.mk的BOARD_USES_RECOVERY_AS_BOOT）：认不得这种结构的gk3boot.efi不会加
# androidboot.force_normal_boot=1，经它的每次正常启动都会进入recovery。二进制里没有这个参数名就停止构建。
ifneq ($(shell grep -qaF androidboot.force_normal_boot $(GAOKUN3_GK3BOOT_EFI) && echo yes),yes)
$(error $(GAOKUN3_GK3BOOT_EFI) predates recovery-as-boot (no androidboot.force_normal_boot): rebuild it from tools/gk3boot, see prebuilt-gk3boot/README.md)
endif
PRODUCT_COPY_FILES += \
    $(GAOKUN3_GK3BOOT_EFI):$(TARGET_COPY_OUT_VENDOR)/boot/gk3boot/gk3boot.efi \
    $(GAOKUN3_GK3BOOT_VER):$(TARGET_COPY_OUT_VENDOR)/boot/gk3boot/version
ifneq ($(wildcard $(GAOKUN3_GK3BOOT_FB)),)
PRODUCT_COPY_FILES += \
    $(GAOKUN3_GK3BOOT_FB):$(TARGET_COPY_OUT_VENDOR)/boot/gk3boot/fastboot.img
endif
# 随镜像打包gk3boot时默认启用action模式（条目带gk3.dispatch=1，支持恢复出厂及
# adb reboot bootloader|fastboot|recovery分派）；如需禁用可设persist.vendor.gaokun3.gk3boot=off并重启。
PRODUCT_VENDOR_PROPERTIES += \
    persist.vendor.gaokun3.gk3boot=action
endif

# 硬件视频编解码（external/v4l2_codec2 + 内核qcom-iris驱动，详见docs/dev/audio-video.md）：
# - 使用AIDL服务android.hardware.media.c2-service-v4l2（非上游README中的旧HIDL模块）；
#   不安装可选的libv4l2_codec2_vendor_allocator（仅安全播放使用）。
# - 各编解码组件由ro.vendor.v4l2_codec2.*.supported.*门控（V4L2ComponentStore.cpp，未设则零组件）
#   且须在media_codecs_c2.xml中声明（Codec2InfoBuilder.cpp）。
# - external/v4l2_codec2声明了soong_namespace{}，须显式加入命名空间。
PRODUCT_SOONG_NAMESPACES += external/v4l2_codec2

PRODUCT_PACKAGES += \
    android.hardware.media.c2-service-v4l2

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/etc/media_codecs_c2.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_codecs_c2.xml

# 录像档位与录像编码能力（MediaProfiles）。没有这个文件时只剩内置的H.263缺省档位，
# Camera1应用只能录320x240，前摄没有录像档位，详见文件头注释。
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/etc/media_profiles_V1_0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_profiles_V1_0.xml

# 硬件解码能力（匹配qcom-iris gen1驱动iris_platform_vpu2.c：仅支持H.264/HEVC/VP9）：
# VP8不受iris支持且须保持关闭（组件rank 0x80高于软解0x200，启用会导致start()失败而不回退软解）；
# AV1、MPEG-2及secure变体均保持关闭。
PRODUCT_VENDOR_PROPERTIES += \
    ro.vendor.v4l2_codec2.decoder.supported.h264=true \
    ro.vendor.v4l2_codec2.decoder.supported.hevc=true \
    ro.vendor.v4l2_codec2.decoder.supported.vp9=true \
    ro.vendor.v4l2_codec2.decode_concurrent_instances=8

# 硬件编码：H.264和HEVC（iris gen1编码器，不支持VP8/VP9编码；已知限制见docs/dev/audio-video.md）。
# 内核前提：
#   - 必须包含linux-patches:patches/iommu/0001与linux-patches:patches/iris/0011–0015：编码器固件经内容保护非像素流
#     读写ARP缓冲，缺少CP非像素上下文时首次编码会导致整板复位。
#   - encode_concurrent_instances>1还必须包含linux-patches:patches/iommu/0002与linux-patches:patches/iris/0030：
#     缺少iris/0030时ARP固定于同一IOVA，第二路编码开流失败。内容保护范围由主线iris驱动在探测时保留
#     （200473c198，Linux 7.4已包含），多并发时内部缓冲不会落入该范围。
# Codec2侧依赖patches/android/v4l2-codec2/0008（输入块CPU读权限及RGB转NV12）与0009（HEVC编码组件），
# 且需与media_codecs_c2.xml中的<Encoders>条目保持一致。
# encode_concurrent_instances=3（AVC与HEVC共用，内核共8个ARP槽位）：超限时MediaCodec优先经资源管理器
# 回收低优先级进程的硬件编解码器，无法回收时再回退c2.android.*软编。
PRODUCT_VENDOR_PROPERTIES += \
    ro.vendor.v4l2_codec2.encoder.supported.h264=true \
    ro.vendor.v4l2_codec2.encoder.supported.hevc=true \
    ro.vendor.v4l2_codec2.encode_concurrent_instances=3

# Codec2内存池掩码：启用BLOB（第19位，本机无/dev/ion）与GRALLOC（第17位，避免字节缓冲解码器在
# VideoFramePool中耗尽缓冲，见patches/android/v4l2-codec2/0006）。
PRODUCT_VENDOR_PROPERTIES += \
    debug.stagefright.c2-poolmask=0xfe0000

# v4l2_codec2扩展seccomp策略（放行eventfd2等系统调用以避免SIGSYS）。
# 目标文件名由service.cpp硬编码（不同于上游README中的codec2.vendor.ext.policy）。
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/etc/media-c2-extended-seccomp.policy:$(TARGET_COPY_OUT_VENDOR)/etc/seccomp_policy/android.hardware.media.c2-extended-seccomp_policy

# 启用CCodec.cpp中的AidlGraphicBufferSource回退，避免无Codec2 input surface服务时
# CCodec::createInputSurface()解引用空指针触发SIGSEGV。
PRODUCT_VENDOR_PROPERTIES += \
    debug.stagefright.c2inputsurface=-1

# 命令行视频解码验证工具（tools/decode-test.cpp）。
PRODUCT_PACKAGES += \
    gaokun3-decode-test

# 背光lights HAL（通过lights/Android.bp的overrides取代android.hardware.lights-service.example，见lights/Lights.cpp）。
PRODUCT_PACKAGES += \
    android.hardware.light-service.gaokun3

# LiveDisplay：面板CABC开关（vendor.lineage.livedisplay的IAdaptiveBacklight，节点来自linux-patches:patches/drm/0017）。
PRODUCT_PACKAGES += \
    vendor.lineage.livedisplay-service.gaokun3

# 手写笔（M-Pencil）：gk3pend合并触摸从片驱动（linux-patches:patches/input/0013、linux-patches:patches/dts/0016）与笔MCU的
# 压感、侧键及电量并输出至uinput（权限见ueventd.gaokun3.rc与sepolicy/gk3pend.te，详见docs/dev/stylus.md）。
PRODUCT_PACKAGES += \
    gk3pend

# EC充电上限HAL（vendor.lineage.health的IChargingControl，仅报LIMIT模式，对应“设置 -> 电池 -> 充电控制”；
# 详见health/ChargingControl.cpp）。
PRODUCT_PACKAGES += \
    vendor.lineage.health-service.gaokun3

# 磁吸键盘开关与设备设置页（Gaokun3Parts经IA_SETTINGS注入设置页；persist.sys.gaokun3.keyboard控制
# HID 12d1:10b8输入设备的inhibited状态）。控制中心键盘、防误触与桌面模式磁贴由Gaokun3SystemUIQsOverlay自动添加。
PRODUCT_PACKAGES += \
    Gaokun3Parts \
    Gaokun3SystemUIQsOverlay

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/bin/gaokun3-keyboard.sh:$(TARGET_COPY_OUT_VENDOR)/bin/gaokun3-keyboard.sh \
    $(LOCAL_PATH)/etc/keyboard.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/keyboard.rc

# 触摸模式（基于EGoTouchRev-rebuild检测与一欧滤波，见linux-patches:patches/input/0019–0021与bin/gaokun3-touch-mode.sh）：
# game与daily预设均关闭track_smoothing并将track_jump_dist2置0（开启jump检测会导致高速滑动被截断），
# 两者仅相差hand_enabled（手掌识别）。默认设为game以减少游戏握持时边缘拇指导致的误拦截。
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/bin/gaokun3-touch-mode.sh:$(TARGET_COPY_OUT_VENDOR)/bin/gaokun3-touch-mode.sh \
    $(LOCAL_PATH)/etc/touchmode.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/touchmode.rc

# 置于PRODUCT_SYSTEM_EXT_PROPERTIES：persist.sys.*为system_prop，vendor_init无权设置，置于vendor会被enforcing静默丢弃。
PRODUCT_SYSTEM_EXT_PROPERTIES += \
    persist.sys.gaokun3.touch_mode=game

# 游戏时自动关闭防误触、自动开启性能模式（Parts的两个开关，默认开启）。touchmode.rc与温控HAL的.rc按
# 它们和vendor.gaokun3.game（Power HAL按框架的GAME模式设置）决定实际生效的预设，用户的设置不改。
# perf_mode给出默认值balanced（与未设置时的含义相同），这样从未切换过性能模式时，自动开启的触发器
# 也有值可比。
PRODUCT_SYSTEM_EXT_PROPERTIES += \
    persist.sys.gaokun3.touch_mode_auto=1 \
    persist.sys.gaokun3.perf_mode=balanced \
    persist.sys.gaokun3.perf_mode_auto=1

# Kernel release reported to apps (linux-patches:patches/core/0008), changed in Settings -> System. init hands it
# to the kernel before zygote starts; everything that is not an app keeps the real release.
# Some environment checks accept only 4.x to 6.x. Placed in system_ext for the same reason as touch_mode above.
PRODUCT_SYSTEM_EXT_PROPERTIES += \
    persist.sys.gaokun3.app_kernel_custom=1 \
    persist.sys.gaokun3.app_kernel_release=6.6.30-android15-8-g0a4d3c12b3

# 默认时区Asia/Shanghai（无基带设备新装默认GMT；/data中已持久化的用户选择与自动时区检测结果优先覆盖）。
# 置于PRODUCT_SYSTEM_EXT_PROPERTIES（init上下文），因timezone_prop不可由vendor_init写入。
PRODUCT_SYSTEM_EXT_PROPERTIES += \
    persist.sys.timezone=Asia/Shanghai

# 中文输入法fcitx5-android（prebuilt-apps/fcitx5/Android.mk，APK不入版本库，存在时自动预装；
# 传GAOKUN3_WITH_FCITX5=false可显式禁用；仅预装而不更改默认输入法，实体键盘中英切换尚未上机测试）。
ifneq ($(GAOKUN3_WITH_FCITX5),false)
ifneq ($(wildcard $(LOCAL_PATH)/prebuilt-apps/fcitx5/fcitx5-android-arm64-v8a.apk),)
PRODUCT_PACKAGES += \
    Fcitx5Android
endif
endif
# 指纹HAL、TA与Goodix配置模板，见fingerprint/README.md。
include $(LOCAL_PATH)/fingerprint/fingerprint.mk
