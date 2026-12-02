#
# Huawei MateBook E Go (sc8280xp / gaokun3)板级配置
#

# 架构（Cortex-A78C + Cortex-X1C，ARMv8.2-A）
TARGET_ARCH             := arm64
TARGET_ARCH_VARIANT     := armv8-2a
TARGET_CPU_VARIANT      := generic
TARGET_CPU_ABI          := arm64-v8a

TARGET_2ND_ARCH         := arm
TARGET_2ND_ARCH_VARIANT := armv8-2a
TARGET_2ND_CPU_VARIANT  := generic
TARGET_2ND_CPU_ABI      := armeabi-v7a
TARGET_2ND_CPU_ABI2     := armeabi

TARGET_BOARD_PLATFORM     := sc8280xp
TARGET_BOOTLOADER_BOARD_NAME := gaokun3

# 引导与recovery
# 本机采用UEFI + systemd-boot + gk3boot.efi，无Android bootloader及独立recovery分区。
TARGET_NO_BOOTLOADER := true
# recovery放在boot镜像里：boot.img按recovery的规则构建（build/make/core/board_config.mk在此时关闭
# BUILDING_BOOT_IMAGE、打开BUILDING_RECOVERY_IMAGE，产物仍名为boot.img），ramdisk的根目录是recovery，
# 正常启动用的文件在first_stage_ramdisk/。first stage init见到androidboot.force_normal_boot=1才切进该目录
# 启动Android，否则进入recovery。按AOSP的约定该参数不写进BOARD_KERNEL_CMDLINE，由引导程序添加：
# gk3boot.efi与各处写直连启动项的程序（OTA postinstall、gk3-fastbootd、安装器）检查ramdisk后添加，
# gk3boot.efi对boot-recovery、清除数据与RescueParty的请求不加该参数（tools/gk3boot/README.md §2.4）。
BOARD_USES_RECOVERY_AS_BOOT := true
TARGET_NO_RECOVERY   := false
# 复用主fstab，避免维护双份配置发生漂移。
TARGET_RECOVERY_FSTAB := device/huawei/gaokun3/fstab.gaokun3
# minui只支持4字节像素格式，未设置时按RGB565分配缓冲区，清屏越界导致recovery反复崩溃。
TARGET_RECOVERY_PIXEL_FORMAT := RGBX_8888
# recovery空闲时调暗屏幕所用的背光节点（主线msm DSI背光，两种面板相同）。
TARGET_RECOVERY_UI_BRIGHTNESS_FILE := /sys/class/backlight/ae96000.dsi.0/brightness
TARGET_RECOVERY_UI_MAX_BRIGHTNESS_FILE := /sys/class/backlight/ae96000.dsi.0/max_brightness
BOARD_USES_GENERIC_KERNEL_IMAGE := false

# 构建标准Android boot.img并纳入A/B OTA（刷入boot_a/boot_b）。
# 在systemd-boot过渡期内，OTA postinstall通过gaokun3-bootimg-extract从目标槽boot分区解包内核至ESP；
# boot分区为唯一镜像源，后续切换至直接解析boot.img的EFI加载器后可移除解包步骤。
TARGET_NO_KERNEL := false

# 使用树外预编译内核（主线+gaokun3补丁栈）：指示vendor/lineage/build/tasks/kernel.mk将其复制为
# $(PRODUCT_OUT)/kernel（该文件中扫描PRODUCT_COPY_FILES的分支因误写$(ifeq ...)实际不生效）。
# 构建时输出的废弃警告不适用于树外主线内核场景。
TARGET_PREBUILT_KERNEL := device/huawei/gaokun3/prebuilt-boot/vmlinuz.efi

# 采用boot header v2将kernel、ramdisk与DTB打包在同一分区（v3及以上会拆分至vendor_boot）。
BOARD_BOOT_HEADER_VERSION := 2
BOARD_MKBOOTIMG_ARGS += --header_version $(BOARD_BOOT_HEADER_VERSION)
# 注意变量名为BOARD_INCLUDE_DTB_IN_BOOTIMG（非BOOT_IMG），误拼会在lunch阶段报错。
BOARD_INCLUDE_DTB_IN_BOOTIMG := true
BOARD_PREBUILT_DTBIMAGE_DIR := device/huawei/gaokun3/prebuilt-boot/dtb
# boot.img（含recovery）的上限：内核约16MB、ramdisk约30MB（recovery约15MB、/lib/firmware约12MB），64MiB留有余量。
BOARD_BOOTIMAGE_PARTITION_SIZE := 67108864

# 内核命令行
# 嵌入boot.img（槽位后缀由启动加载器根据misc动态追加）；过渡期须与systemd-boot BLS配置保持一致。
# 注意：
# - 禁止添加earlycon=efifb，会导致启动卡死（见docs/dev/android-bringup.md）。
# - androidboot.selinux=enforcing：userdebug下可临时改为permissive排障；enforcing下要求ESP的GPT名称
#   为esp或EFI system partition，否则postinstall无法扫描块设备定位ESP。
# - efi_pstore.pstore_disable=1：阻止linux-patches:patches/core/0001的efi_pstore经uefisecapp写入UEFI NVRAM
#   （efi=noruntime无法阻止QSEECOM通路），避免oops日志写满NVRAM导致固件无法新建Boot####项；
#   调试抓崩溃时可临时关闭并通过pstore-ctl clear清理。
# - fw_devlink.sync_state=timeout：3d6a000.gmu无对应驱动导致GCC/GPUCC的sync_state无限等待，超时后
#   由of_genpd_sync_state()关闭6个未使用的GDSC（2个UFS与4个MMNOC TBU），不受pd_ignore_unused影响。
# - usbhid.quirks=0x12d1:0x10b8:0x21000000：HID_QUIRK_NO_INIT_REPORTS(0x20000000)与
#   HID_QUIRK_IDLE_ON_RESUME(0x01000000，linux-patches:patches/input/0024)。MCU休眠后按接口扣留IN报文直至收到
#   SET_IDLE或OUT，接口0（hid-generic）依赖此quirk恢复压感报文（0x55），避免复位MCU丢失唤醒按键。
# - himax_hx83121a_spi.disable_pressure=0：只读模块参数，启用ABS_MT_TOUCH_MAJOR/PRESSURE上报，
#   配合gaokun3-touch-mode.sh中的pressure_enabled=1使用。
# - snd_usb_audio.index=-2,-2,-2,-2：只读模块参数（掩码-2排除card0，见sound/core/init.c的
#   get_slot_from_bitmask），防止开机即插的USB声卡抢占内置ADSP声卡写死的card0。
# - cgroup_disable=pressure：关闭per-cgroup PSI开销，保留系统级/proc/pressure/*供lmkd使用（与GKI一致）。
BOARD_KERNEL_CMDLINE := \
    androidboot.flash.locked=0 androidboot.verifiedbootstate=orange \
    iommu.passthrough=0 iommu.strict=0 \
    androidboot.hardware=gaokun3 \
    androidboot.boot_devices=soc@0/1c20000.pcie \
    androidboot.selinux=enforcing androidboot.veritymode=disabled \
    firmware_class.path=/vendor/firmware/ \
    init=/init printk.devkmsg=on deferred_probe_timeout=10 \
    fw_devlink.sync_state=timeout \
    cgroup_disable=pressure \
    console=tty0 \
    clk_ignore_unused pd_ignore_unused arm64.nopauth efi=noruntime \
    efi_pstore.pstore_disable=1 \
    fbcon=rotate:1 usbhid.quirks=0x12d1:0x10b8:0x21000000 \
    himax_hx83121a_spi.disable_pressure=0 \
    snd_usb_audio.index=-2,-2,-2,-2

# 分区布局
# PRODUCT_USE_DYNAMIC_PARTITIONS属product变量，设于lineage_gaokun3.mk（本文件解析时已只读）。
BOARD_SUPER_PARTITION_SIZE   := 12884901888        # 12 GiB
BOARD_SUPER_PARTITION_GROUPS := gaokun3_dynamic_partitions
BOARD_GAOKUN3_DYNAMIC_PARTITIONS_PARTITION_LIST := system system_ext product vendor
# 预留200MiB给动态分区元数据。
BOARD_GAOKUN3_DYNAMIC_PARTITIONS_SIZE := 12683575296   # super - 200 MiB

# 必须在system根目录创建/metadata挂载点，否则init在switch_root移动/metadata挂载时失败复位。
BOARD_USES_METADATA_PARTITION := true

BOARD_SYSTEMIMAGE_FILE_SYSTEM_TYPE := ext4
BOARD_VENDORIMAGE_FILE_SYSTEM_TYPE := ext4
BOARD_SYSTEM_EXTIMAGE_FILE_SYSTEM_TYPE := ext4
BOARD_PRODUCTIMAGE_FILE_SYSTEM_TYPE := ext4
BOARD_USERDATAIMAGE_FILE_SYSTEM_TYPE := ext4
TARGET_USERIMAGES_USE_EXT4 := true
TARGET_USERIMAGES_USE_F2FS := true

TARGET_COPY_OUT_VENDOR      := vendor
TARGET_COPY_OUT_SYSTEM_EXT  := system_ext
TARGET_COPY_OUT_PRODUCT     := product

BOARD_FLASH_BLOCK_SIZE := 262144

# Virtual A/B OTA
# 采用非压缩Virtual A/B（lineage_gaokun3.mk引入virtual_ab_ota/launch.mk）：
# 内核支持CONFIG_DM_SNAPSHOT=y但未启用CONFIG_DM_USER，不能使用compression.mk。
# COW快照存放在/data，super仅需容纳单份动态分区。
AB_OTA_UPDATER := true
AB_OTA_PARTITIONS += \
    boot \
    system \
    system_ext \
    product \
    vendor

# postinstall钩子将boot镜像的内核、ramdisk与DTB部署至ESP目标槽目录（由update_engine的postinstall_runner_action.cc
# 传入目标槽位号与状态fd）。POSTINSTALL_OPTIONAL_vendor设为false，确保ESP空间不足（共300MiB）等异常时
# 中止OTA，防止出现新system配旧内核的不一致状态。
AB_OTA_POSTINSTALL_CONFIG +=     RUN_POSTINSTALL_vendor=true     POSTINSTALL_PATH_vendor=bin/gaokun3-ota-postinstall.sh     FILESYSTEM_TYPE_vendor=ext4     POSTINSTALL_OPTIONAL_vendor=false

# 图形栈与SwiftShader execmem开关
# PRODUCT_REQUIRES_INSECURE_EXECMEM_FOR_SWIFTSHADER仅控制system_server.te中execmem的allow/neverallow分支。
# 当前默认使用freedreno/turnip硬件渲染，无进程加载SwiftShader，保持关闭以维持AOSP默认的neverallow约束。
# 如需临时回退至SwiftShader软渲染，须同时修改三处（否则enforcing下因execmem拒绝导致界面无法启动）：
#   1) 取消下方PRODUCT_REQUIRES_INSECURE_EXECMEM_FOR_SWIFTSHADER的注释；
#   2) 将device/linaro/dragonboard/shared/graphics/swangle/sepolicy重新加入BOARD_VENDOR_SEPOLICY_DIRS；
#   3) 将device.mk中的ro.hardware.vulkan改为pastel。
# PRODUCT_REQUIRES_INSECURE_EXECMEM_FOR_SWIFTSHADER := true

# SELinux策略
BOARD_VENDOR_SEPOLICY_DIRS += device/huawei/gaokun3/sepolicy
# lineage-libperfmgr的通用规则（CPU调频节点、cgroup、vendor.powerhal.*属性、温控HAL客户端）；
# 本机另需的规则在sepolicy/hal_power_default.te。
include device/lineage/sepolicy/libperfmgr/sepolicy.mk
# 复用dragonboard的minigbm策略（其file_contexts对/system下libdrm.so的标注已在
# selinux_treble_labeling_tracking.yaml中豁免）。不引入swangle/sepolicy，避免与关闭execmem后的neverallow冲突。
BOARD_VENDOR_SEPOLICY_DIRS += device/linaro/dragonboard/shared/graphics/minigbm_msm/sepolicy

# VINTF
DEVICE_MANIFEST_FILE := device/huawei/gaokun3/manifest.xml
# 空vendor兼容性矩阵，缺失会导致checkvintf在Checking vendor matrix阶段失败。
DEVICE_MATRIX_FILE += device/huawei/gaokun3/compatibility_matrix.xml

# 以下废弃或系统只读变量刻意不设置（在Android 16/17构建系统中已移除、清空或标记为obsolete）：
# BOARD_VNDK_VERSION、PRODUCT_FULL_TREBLE、PRODUCT_TREBLE_LINKER_NAMESPACES、
# PRODUCT_ENFORCE_VINTF_MANIFEST、TARGET_USES_HWC2、WITH_DEXPREOPT_PIC、BOARD_USES_DRM_HWCOMPOSER。

# Wi-Fi
WPA_SUPPLICANT_VERSION := VER_0_8_X
BOARD_WPA_SUPPLICANT_DRIVER := NL80211
BOARD_WLAN_DEVICE := emulator
BOARD_HOSTAPD_DRIVER := NL80211
# wpa_supplicant的私有驱动命令库（wifi/wpa_supplicant_8_lib）：框架下发国家码走私有命令“COUNTRY XX”，
#   不设这一项时wpa_supplicant以桩模式构建，没有私有命令，国家码无法送达内核。除COUNTRY外的行为与桩模式相同。
#   hostapd不需要私有库：热点的国家码由框架经IWifiApIface.setCountryCode设置，libwifi-hal-emu中这一调用
#   不起作用，热点使用固件经STA路径确定的国家。
BOARD_WPA_SUPPLICANT_PRIVATE_LIB := lib_driver_cmd_gaokun3

# 启用STA+AP与STA+P2P接口组合（经board_config_wifi.mk传给wifi AIDL HAL的WIFI_HAL_INTERFACE_COMBINATIONS）。
# ath11k对WCN6855 hw2.1声明了support_dual_stations并支持STA+AP并发；因libwifi-hal-emu未实现虚拟接口创建，
# 须配合gaokun3_wlanap（bin/gaokun3-wlan-ap.sh）预建wlan1。
WIFI_HAL_INTERFACE_COMBINATIONS := {{{STA}, 1}, {{AP}, 1}}, {{{STA}, 1}, {{P2P}, 1}}

# 允许通过PRODUCT_COPY_FILES安装ELF格式文件（boot镜像ramdisk中/lib/firmware下的.mbn固件与预编译vendor库）。
BUILD_BROKEN_ELF_PREBUILT_PRODUCT_COPY_FILES := true

# crDroid / LineageOS板级配置
# 须在include BoardConfigLineage.mk之前设为false，以覆盖其中的BOARD_USES_FULL_RECOVERY_IMAGE ?= true。
BOARD_USES_FULL_RECOVERY_IMAGE := false

# 禁用高通CAF硬件路径（本机采用主线内核与自建HAL，不引入BoardConfigQcom.mk）。
BOARD_USES_QCOM_HARDWARE := false

# 留空以禁止Lineage kernel.mk搜索树内内核源码。
TARGET_KERNEL_SOURCE :=

# 可选GApps板级片段（未同步vendor/gapps时静默跳过）。
-include vendor/gapps/arm64/BoardConfigVendor.mk
include vendor/huawei/gaokun3/BoardConfigVendor.mk

include vendor/lineage/config/BoardConfigLineage.mk

# What vendor policy cannot do: a context for a persist.sys.* property that apps cannot read.
# After the include above, so nothing it sets can drop the directory: that would still
# build, and apps could read the setting again.
SYSTEM_EXT_PRIVATE_SEPOLICY_DIRS += device/huawei/gaokun3/sepolicy_private
