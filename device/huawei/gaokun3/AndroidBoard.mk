LOCAL_PATH := $(call my-dir)

# 将recovery的ramdisk打包至vendor分区，以便recovery随OTA更新。
# 本机无独立recovery分区（剩余磁盘空间已全部分配给userdata），因此随vendor
# （位于AB_OTA_PARTITIONS中）经OTA payload下发，由postinstall脚本写入ESP的目标槽目录
# 并生成对应的BLS启动项。
# 仅提取ramdisk（约14MB）而非完整的recovery.img（约28MB）：recovery.img中的内核与DTB
# 和boot.img完全一致，recovery的BLS启动项直接复用同槽位的内核与gaokun3.dtb。
#
# 依赖项须写字面路径$(PRODUCT_OUT)/recovery.img，不能引用INSTALLED_RECOVERYIMAGE_TARGET：
# 后者在build/make/core/Makefile中定义，晚于本文件（由build/make/target/board/android-info.mk引入）
# 的解析时机，直接展开会得到空值；Make解析规则依赖不受定义顺序影响。
GAOKUN3_REC_RAMDISK := $(TARGET_OUT_VENDOR)/boot/recovery-ramdisk.img
GAOKUN3_REC_EXTRACT := $(HOST_OUT_EXECUTABLES)/gaokun3-bootimg-extract

$(GAOKUN3_REC_RAMDISK): $(PRODUCT_OUT)/recovery.img $(GAOKUN3_REC_EXTRACT)
	@echo "gaokun3: 从 recovery.img 取出 ramdisk -> vendor/boot/recovery-ramdisk.img"
	@rm -rf $(dir $@)rec-tmp
	@mkdir -p $(dir $@)rec-tmp
	$(GAOKUN3_REC_EXTRACT) $< $(dir $@)rec-tmp
	$(hide) cp $(dir $@)rec-tmp/ramdisk.img $@
	@rm -rf $(dir $@)rec-tmp

ALL_DEFAULT_INSTALLED_MODULES += $(GAOKUN3_REC_RAMDISK)
