# 预编译内核与设备树产物目录（`prebuilt-boot/`）

本目录通过`.gitignore`忽略所有二进制产物，仅将本说明文件纳入版本控制。

由于本机使用外部构建的主线Linux内核（[gaokun3-dev/linux-patches](https://github.com/gaokun3-dev/linux-patches)重放出的内核树，由[`scripts/kernel-source.conf`](../../../../scripts/kernel-source.conf)固定），内核镜像与DTB需作为预编译产物放置于本目录，供AOSP构建系统打包`boot.img`。

## 一、目录结构与文件要求

```text
vmlinuz.efi          内核镜像（开启EFI_ZBOOT的自解压PE镜像，约14 MB；请勿放入未压缩的Image）
dtb/gaokun3.dtb      设备树二进制（目录名由BoardConfig.mk中的BOARD_PREBUILT_DTBIMAGE_DIR固定指向prebuilt-boot/dtb）
```

- **`dtb/`目录下必须仅保留单个`.dtb`文件**：`BOARD_PREBUILT_DTBIMAGE_DIR`会将该目录下所有`*.dtb`首尾拼接写入`boot.img`的dtb段而不报错。`scripts/release.sh`会校验`boot.img` dtb段中的`d00dfeed`魔数数量（不为1则终止），手动更新时请勿在`dtb/`目录下留存旧文件备份。
- **`vmlinuz.efi`安装目标**：由[`BoardConfig.mk`](../BoardConfig.mk)中的`TARGET_PREBUILT_KERNEL`指向本文件，再由Lineage `kernel.mk`复制为`$(PRODUCT_OUT)/kernel`（请勿再在`PRODUCT_COPY_FILES`中重复复制至`kernel`，否则会触发make目标冲突）。
- **为何使用`EFI_ZBOOT`**：OTA `postinstall`钩子会将内核解包写入300 MiB的ESP分区（A/B双槽各存一份，且与固件胶囊文件共用空间）。`EFI_ZBOOT`将单份内核体积从约39.4 MB压缩至约14.0 MB，显著降低ESP空间占用，并可直接由`systemd-boot`或`gk3boot.efi`加载启动。

## 二、编译与更新步骤

```sh
KOUT=<out目录的绝对路径>
bash <本仓>/scripts/kernel-prepare.sh <内核树> "$KOUT"
make -C <内核树> ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- O="$KOUT" -j$(nproc) vmlinuz.efi dtbs
PB=<crDroid源码树>/device/huawei/gaokun3/prebuilt-boot
cp "$KOUT"/arch/arm64/boot/vmlinuz.efi "$PB"/
mkdir -p "$PB"/dtb
cp "$KOUT"/arch/arm64/boot/dts/qcom/sc8280xp-huawei-gaokun3.dtb "$PB"/dtb/gaokun3.dtb
```

`make -C`之后，相对路径的`O=`会按内核树解析，因此out目录须使用绝对路径。产物放入crDroid源码树中的本目录：ROM构建读取的是这一份，`scripts/sync-device-tree.sh`不同步`prebuilt-boot/`。

[`scripts/kernel-prepare.sh`](../../../../scripts/kernel-prepare.sh)取得固定的内核树并接入BakaSU，再从`gaokun3_defconfig`开始依次运行linux-patches的配置脚本生成`.config`。它与配置脚本默认使用`CROSS_COMPILE=aarch64-linux-gnu-`（可通过环境变量覆盖），编译步`make`须显式指定同一个`CROSS_COMPILE`，避免使用宿主机编译器评估`CC_HAS_*`能力符号而静默改变内核配置；宿主机还需安装Rust工具链（`rustc`、`bindgen`与`rust-src`）、`pahole`（1.24及以上版本，开启BTF时Rust需要该版本；Ubuntu/Debian的`dwarves`或`pahole`包）与`libelf-dev`，以生成`CONFIG_DEBUG_INFO_BTF`所需的BTF类型信息并编译宿主工具`resolve_btfids`。
