#
# Huawei MateBook E Go (sc8280xp / gaokun3)产品配置
# 目标ROM：crDroid 17.0（LineageOS 24.0布局，Android 17 / cp2a）
#
# 产品名须为lineage_gaokun3：vendor/lineage/build/envsetup.sh的breakfast/brunch固定拼接
# lunch lineage_<target>-<aosp_target_release>-<variant>（其中aosp_target_release为cp2a）。
#

# 10英寸平板Dalvik堆配置：避免system_server在默认16MB growth limit下发生OOM。
$(call inherit-product, frameworks/native/build/tablet-10in-xhdpi-2048-dalvik-heap.mk)

# 64位为主，同时保留32位ABI兼容。
$(call inherit-product, $(SRC_TARGET_DIR)/product/core_64_bit.mk)

# AOSP基础产品：vendor/lineage/config/*.mk仅提供增量配置，设备树须自行继承AOSP基座
# （full_base -> generic_no_telephony -> handheld_* -> base_vendor，并包含AllAudio.mk）。
$(call inherit-product, $(SRC_TARGET_DIR)/product/full_base.mk)

# 开发构建与发布构建开关
# 默认按发布构建（安全配置）：ro.adb.secure=1、ro.debuggable=0、不内置adb_keys、不开启TCP adb，
# USB adb默认关闭（由init.gaokun3.usb.rc按persist.sys.usb.config控制）。
# 仅在传入GAOKUN3_DEV_BUILD=1时启用开发调试便利项（WITH_ADB_INSECURE、ro.debuggable=1、
# PRODUCT_ADB_KEYS，以及device.mk中的persist.adb.tcp.port=5555）。
# 注：init是否支持permissive由userdebug变体决定（ALLOW_PERMISSIVE_SELINUX），与ro.debuggable无关。
# 在开发机刷入发布构建前，如需保持adb连通，须提前在/data持久化persist.sys.usb.config=adb、
# persist.adb.tcp.port=5555与/data/misc/adb/adb_keys。
ifeq ($(GAOKUN3_DEV_BUILD),1)

# 关闭adb授权检查：须在inherit vendor/lineage/config/common.mk之前设置，
# 否则common.mk会设置ro.adb.secure=1与PRODUCT_NOT_DEBUGGABLE_IN_USERDEBUG := true。
WITH_ADB_INSECURE := true

# 在system_ext覆盖ro.debuggable=1：crDroid在gen_build_prop.py中将非eng构建的/system/build.prop
# 固定写为ro.debuggable=0、ro.adb.secure=1（构建指纹由patches/android/build-make/0001对齐）。
# init按system -> system_ext -> vendor -> odm -> product顺序加载且后者覆盖前者；/vendor使用
# vendor_init上下文，无权设置system属性会被静默拒绝，因此须由system_ext（init上下文）写入。
# 同时build/make/tools/post_process_props.py见到ro.debuggable=1会自动补充persist.sys.usb.config=adb。
PRODUCT_SYSTEM_EXT_PROPERTIES += \
    ro.debuggable=1

endif # GAOKUN3_DEV_BUILD

# 指定Codec2 HAL使用AIDL：frameworks/av/media/codec2/hal/common/HalSelection.cpp默认选择hidl，
# 而Android 15起已移除hwservicemanager，不设此项会导致MediaCodecList为空。
# 须在开机时就位（media.swcodec启动时读取），且codec2_config_prop不可由vendor_init写入，故置于system_ext。
PRODUCT_SYSTEM_EXT_PROPERTIES += \
    media.c2.hal.selection=aidl

# 仅开发构建内置开发机adb公钥至/product/etc/security/adb_keys（由/adb_keys符号链接指向）。
# 构建系统在userdebug变体下不会自动清除PRODUCT_ADB_KEYS，须由GAOKUN3_DEV_BUILD=1严格隔离。
# adb_keys文件已被.gitignore忽略，配置新环境时执行：
#   cp $HOME/.android/adbkey.pub device/huawei/gaokun3/adb_keys
ifeq ($(GAOKUN3_DEV_BUILD),1)
PRODUCT_ADB_KEYS := device/huawei/gaokun3/adb_keys
endif

# 禁用vendor/lineage/config/common.mk默认编入recovery ramdisk的fastbootd：
# 本机fastboot由gk3boot执行端承担（tools/gk3boot/README.md），避免上游fastbootd开放对任意by-name节点的擦写。
# 须置于inherit common_full_tablet_wifionly.mk之前。
TARGET_DISABLE_FASTBOOTD := true

# crDroid平板+无modem配置层。
# 注：crDroid 17.0将FaceUnlock改为由TARGET_FACE_UNLOCK_SUPPORTED := true显式开启。本树使用自己的人脸HAL
# （face/），不得开启：否则FaceUnlock与人脸HAL会同时注册人脸传感器；
# 窗口模糊与禁用游戏默认帧率限制在device.mk中配置。
$(call inherit-product, vendor/lineage/config/common_full_tablet_wifionly.mk)

# 强制启用otapackage构建目标（跳过build/make/core/Makefile中的特定条件检查）。
PRODUCT_BUILD_GENERIC_OTA_PACKAGE := true

# 启用非压缩Virtual A/B（launch.mk设置PRODUCT_VIRTUAL_AB_OTA、ro.virtual_ab.enabled并安装e2fsck_ramdisk）。
# 内核未启用CONFIG_DM_USER，不能使用compression.mk。
$(call inherit-product, $(SRC_TARGET_DIR)/product/virtual_ab_ota/launch.mk)

# 自定义boot_control HAL及A/B诊断工具：systemd-boot不读取misc分区，自定义HAL在封装
# libboot_control的同时将槽位状态镜像至ESP的loader.conf（见boot_control/Android.bp）。
PRODUCT_PACKAGES += \
    android.hardware.boot-service.gaokun3 \
    update_engine \
    update_engine_sideload \
    update_verifier \
    bootctl \
    update_engine_client

$(call inherit-product, device/huawei/gaokun3/device.mk)

# 可选GApps（MindTheGapps，专有闭源软件，仅限自用不可随公开ROM分发）。
# 使用inherit-product-if-exists，未同步vendor/gapps时仍可正常构建；
# 不能使用Lineage的WITH_GMS := true（其指向vendor/partner_gms布局）。
$(call inherit-product-if-exists, vendor/gapps/arm64/arm64-vendor.mk)

# 说明：不能在此使用filter-out从PRODUCT_PACKAGES剔除SetupWizard或libjni_latinimegoogle
# （AOSP会按产品继承图重新汇总PRODUCT_PACKAGES，中途过滤无效）。
# 剔除Google SetupWizard（避免无Google网络时无法完成初始化向导，保留LineageSetupWizard）与
# 与LatinIME重名的libjni_latinimegoogle由patches/android/vendor-gapps/0001在源头完成。

# 启用动态分区（super）。此项为product变量，须在此处而非BoardConfig.mk设置。
PRODUCT_USE_DYNAMIC_PARTITIONS := true

PRODUCT_NAME   := lineage_gaokun3
PRODUCT_DEVICE := gaokun3
PRODUCT_BRAND  := Huawei
PRODUCT_MODEL  := MateBook E Go
PRODUCT_MANUFACTURER := Huawei

# 声明平板设备特性：单值产品变量须置于全部inherit之后（common_full_tablet_wifionly.mk未设置此项）。
# 同时设置ro.build.characteristics与aapt --product tablet，以加载平板资源并使应用识别平板形态。
PRODUCT_CHARACTERISTICS := tablet

# 出厂API等级保持36（对应VSR_VENDOR_API_LEVEL=202504，与manifest.xml的target-level一致），
# 避免触发VSR>=202604的新增限制（如TARGET_RESTRICTS_ASHMEM_USAGE要求内核memfd_class）。
PRODUCT_SHIPPING_API_LEVEL := 36

# Android 17（RELEASE_BOARD_API_LEVEL=202604）默认强制执行SELinux Treble标签检查；
# 通过豁免清单仅放行上游dragonboard minigbm_msm策略中的既定条目，而不全局关闭检查。
PRODUCT_SELINUX_TREBLE_LABELING_TRACKING_LIST_FILE := device/huawei/gaokun3/selinux_treble_labeling_tracking.yaml

# 关闭VINTF内核版本与配置兼容性检查：本机使用较新的主线内核，其版本与命名格式不在FCM 202504
# 列表内且无法被检查器解析。跨ROM大版本升级时须人工核对内核是否满足新框架要求。
PRODUCT_OTA_ENFORCE_VINTF_KERNEL_REQUIREMENTS := false
