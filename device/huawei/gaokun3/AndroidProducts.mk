PRODUCT_MAKEFILES := \
    $(LOCAL_DIR)/lineage_gaokun3.mk

# release config为cp2a，定义于vendor/lineage/vars/aosp_target_release（crDroid 17.0）。
# brunch gaokun3对应lunch lineage_gaokun3-cp2a-userdebug。
COMMON_LUNCH_CHOICES := \
    lineage_gaokun3-cp2a-userdebug \
    lineage_gaokun3-cp2a-eng
