# 可选预置中文输入法：fcitx5-android（LGPL-2.1，内置拼音/双拼/五笔/仓颉并支持物理键盘浮动候选窗）。
# 来源：GitHub release 0.1.3（与F-Droid构建签名不同，后续升级须与预装来源一致）。
# 源码出处（LGPL合规，发版时须同步至发行说明与NOTICE）：
#   https://github.com/fcitx5-android/fcitx5-android/tree/0.1.3（含fcitx5/libime/fcitx5-chinese-addons等子模块）。
#
# 使用方式：将APK置于本目录并命名为fcitx5-android-arm64-v8a.apk（不入库，见.gitignore），
# 同时在lineage_gaokun3.mk或构建参数中设置GAOKUN3_WITH_FCITX5 := true（device.mk据此加入PRODUCT_PACKAGES）。
#
# 采用Android.mk+wildcard而非Android.bp（android_app_import）：Soong在分析期若找不到APK会直接中断构建，
# 而Android.mk可按文件存在条件定义模块（device/huawei不在build/soong/ui/build/androidmk_denylist.go禁用列表中，
# BUILD_PREBUILT在build/make/core/deprecation.mk中仍为可用模块类型）。

LOCAL_PATH := $(call my-dir)

ifneq ($(wildcard $(LOCAL_PATH)/fcitx5-android-arm64-v8a.apk),)
include $(CLEAR_VARS)
LOCAL_MODULE := Fcitx5Android
LOCAL_MODULE_CLASS := APPS
LOCAL_MODULE_SUFFIX := $(COMMON_ANDROID_PACKAGE_SUFFIX)
LOCAL_SRC_FILES := fcitx5-android-arm64-v8a.apk
LOCAL_CERTIFICATE := PRESIGNED
LOCAL_PRODUCT_MODULE := true
LOCAL_DEX_PREOPT := false
# 与APK manifest中的uses-library-not-required保持一致，以满足enforce_uses_libraries构建检查。
LOCAL_OPTIONAL_USES_LIBRARIES := androidx.window.extensions androidx.window.sidecar
# 逐字节原样安装：该APK内含压缩.so（extractNativeLibs），默认PRESIGNED流程（build/make/core/app_prebuilt_internal.mk）
# 会解压.so并重新对齐，导致APK Signature Scheme v2签名失效而无法被PackageManager安装。
LOCAL_REPLACE_PREBUILT_APK_INSTALLED := $(LOCAL_PATH)/fcitx5-android-arm64-v8a.apk
LOCAL_LICENSE_KINDS := SPDX-license-identifier-LGPL-2.1
LOCAL_LICENSE_CONDITIONS := restricted
include $(BUILD_PREBUILT)
endif
