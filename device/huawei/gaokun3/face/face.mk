# 人脸HAL（软件实现）：设备树接线。
#
# 由device.mk末尾的
#     include $(LOCAL_PATH)/face/face.mk
# 引入，与fingerprint/fingerprint.mk同一位置。
#
# 模型随源码入库，TFLite原生库与Java类由scripts/fetch-facehal-tflite.sh取回，
# 缺失时下面两行prebuilt模块会让构建直接失败（见face/prebuilt/README.md）。

PRODUCT_PACKAGES += \
    gaokun3-facehal \
    face-gaokun3-init-rc \
    face-gaokun3-vintf \
    face-gaokun3-models \
    face-gaokun3-tflite \
    Gaokun3FaceEnrollOverlay

# 让框架认为本机有可用人脸硬件。crDroid 17.0的SystemServer判断用的是
# android.hardware.biometrics.face，AOSP常量PackageManager.FEATURE_FACE是
# android.hardware.face，两个都声明，避免随版本变化失配。
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/face/permissions/android.hardware.biometrics.face.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.biometrics.face.xml

# 数据目录：模板与日志在/data/vendor/gaokun3/facehal，SELinux标签见
# sepolicy/hal_face_default.te；构建期只建目录，不预置内容。
