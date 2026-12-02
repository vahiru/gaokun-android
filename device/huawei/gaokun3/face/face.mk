# 人脸HAL，见face/README.md。四个模型不入库（face/prebuilt/README.md）：
# 全部就位且哈希相符时编入人脸HAL与人脸特性；一个都没有时不编入，镜像照常构建，设置中不出现人脸解锁；
# 只有一部分或哈希不符时构建直接失败。
GAOKUN3_FACE_DIR := $(LOCAL_PATH)/face/prebuilt
GAOKUN3_FACE_MODELS := \
    scrfd_10g_320_a8w8_v68.bin:e064dac5730cde9c88d151df7805485b07f000d7c956e8ac8128bceed5e39b97 \
    w600k_r50_a8w8_v68.bin:85788477465d8fa6a2556f49b1f2ef995bdcfacfa43ee0890de121047dd9de5e \
    minifas_v2_27_a16w8_v68.bin:3f994350c2ede5d91abc060fb13fcc4d94fe57156d6e83c7af971a98c52a5ec0 \
    minifas_v1se_40_a16w8_v68.bin:8806bfe816d16633c58a13e014a4b8b9234a4fbce8399d68c42eb24d28b1f3f7
GAOKUN3_FACE_FOUND := $(wildcard $(foreach m,$(GAOKUN3_FACE_MODELS),$(GAOKUN3_FACE_DIR)/$(word 1,$(subst :, ,$(m)))))
ifneq ($(GAOKUN3_FACE_FOUND),)
ifneq ($(words $(GAOKUN3_FACE_FOUND)),$(words $(GAOKUN3_FACE_MODELS)))
$(error Face models incomplete in $(GAOKUN3_FACE_DIR): see device/huawei/gaokun3/face/prebuilt/README.md)
endif
$(foreach m,$(GAOKUN3_FACE_MODELS),\
    $(if $(filter $(word 2,$(subst :, ,$(m))),$(shell sha256sum $(GAOKUN3_FACE_DIR)/$(word 1,$(subst :, ,$(m))) | cut -d' ' -f1)),,\
        $(error Face model SHA256 mismatch: $(word 1,$(subst :, ,$(m))))))
PRODUCT_PACKAGES += android.hardware.biometrics.face-service.gaokun3
PRODUCT_COPY_FILES += \
    $(foreach m,$(GAOKUN3_FACE_MODELS),$(GAOKUN3_FACE_DIR)/$(word 1,$(subst :, ,$(m))):$(TARGET_COPY_OUT_VENDOR)/etc/gaokun3-face/$(word 1,$(subst :, ,$(m)))) \
    frameworks/native/data/etc/android.hardware.biometrics.face.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.biometrics.face.xml
endif
