# 从源码构建

本文面向希望自行编译系统的开发者；如仅需安装系统，请参见[INSTALL.zh-CN.md](INSTALL.zh-CN.md)。

需要一台Linux构建主机，建议至少64 GB内存（AOSP官方建议）、约400 GB可用磁盘空间。

```sh
repo init -u https://github.com/crdroidandroid/android.git -b 17.0 --git-lfs
mkdir -p .repo/local_manifests
cp <本仓库>/manifests/local_manifest_gaokun3.xml .repo/local_manifests/
repo sync -c -j"$(nproc)"

cp -a <本仓库>/device/huawei/gaokun3 device/huawei/gaokun3
cp -a <本仓库>/tools/gk3boot/core device/huawei/gaokun3/gk3core
python3 <本仓库>/scripts/crdroid-tree-fixes.py .   # 应用patches/android/下的补丁，见下文
bash <本仓库>/scripts/mesa-a17/regen.sh external/mesa3d --allow-crdroid-tree --tree .   # 见docs/dev/mesa-a17.md
bash <本仓库>/scripts/camera/setup-libcamera-tree.sh . <上游libcamera仓库>   # 见patches/libcamera/README.md
source build/envsetup.sh
lunch lineage_gaokun3-cp2a-userdebug
m bacon superimage
```

* `crdroid-tree-fixes.py`将[`patches/android/`](../patches/README.md)下的补丁应用到对应的项目。项目已是“清单版本＋全部补丁”时不做改动；否则先恢复至清单版本，再按编号重新应用补丁，**这些项目中的本地改动与未跟踪文件会被清除，HEAD回到清单版本，本地提交不再参与构建**。每次`repo sync`之后均需执行；`repo sync`因本地改动无法检出某个项目时，执行一次本脚本即可将其恢复至清单版本。
* `bacon`与`superimage`必须在**同一次**`m`命令中同时构建：分两次构建会生成不同的构建时间戳，导致OTA更新包与`super.img`无法匹配（[`scripts/release.sh`](../scripts/release.sh)）。
* 请构建`userdebug`变体，不要构建`user`变体：`gaokun3_hangdump`的SELinux规则（[`sepolicy/gaokun3_scripts.te`](../device/huawei/gaokun3/sepolicy/gaokun3_scripts.te)）依赖`userdebug_or_eng`豁免，`user`变体尚未验证。
* 默认构建产物为**发布构建**（变体仍为`userdebug`）：adb默认关闭，需用户手动开启，每台电脑均需授权；不监听TCP 5555；`ro.debuggable`为0；镜像中不包含adb公钥。`GAOKUN3_DEV_BUILD=1 m bacon superimage`构建的是**开发构建**，启用了若干开发便利配置（adb免授权、监听TCP 5555、`ro.debuggable=1`、内置你的公钥）——切勿用于对外发布。相关开关位于[`lineage_gaokun3.mk`](../device/huawei/gaokun3/lineage_gaokun3.mk)，自v0.7.1-alpha起引入。
* 部分构建输入**不包含**在本仓库中，各目录的README说明了准备方式：`firmware/`（华为固件，需从你的设备中提取；另需对其中的Wi-Fi `board-2.bin`运行一次[`scripts/wifi/ath11k-board-alias.py`](../scripts/wifi/ath11k-board-alias.py)，缺少会导致构建失败——[`firmware/README.md`](../device/huawei/gaokun3/firmware/README.md)）、`hexagonrpcd-root/`（传感器DSP所需文件）、`prebuilt-boot/`（内核，见下）、`prebuilt-gk3boot/`（统一启动入口`gk3boot.efi`、`version`及可选`fastboot.img`；缺少时构建仍可通过，仅不包含统一启动入口与fastboot——[`prebuilt-gk3boot/README.md`](../device/huawei/gaokun3/prebuilt-gk3boot/README.md)）、`prebuilt-apps/fcitx5/`（预装中文输入法APK；缺少时构建仍可通过，仅不预装fcitx5——[`prebuilt-apps/fcitx5/README.md`](../device/huawei/gaokun3/prebuilt-apps/fcitx5/README.md)）、`effects/prebuilt/`（华为Histen音效库；缺少时构建仍可通过，开源低音增强`speakerfx`仍可用，仅缺少Histen音效——[`effects/README.md`](../device/huawei/gaokun3/effects/README.md)）、`micarray/prebuilt/`（麦克风阵列系数文件，另需对固件中的`audioreach-tplg.bin`运行一次`tplg-four-channel-capture.py`；缺少时构建仍可通过，阵列不接管录音——[`micarray/README.md`](../device/huawei/gaokun3/micarray/README.md)）、`denoise/prebuilt/`（由[`scripts/fetch-denoise-blobs.py`](../scripts/fetch-denoise-blobs.py)拉取高通QNN运行库与CDSP外壳，缺少会导致构建失败——[`denoise/README.md`](../device/huawei/gaokun3/denoise/README.md)）、`firmware/fingerpr.mbn`与`firmware/gaokun3-goodix-cfg.bin`（指纹TA与Goodix配置模板，缺少会导致构建失败——[`firmware/README.md`](../device/huawei/gaokun3/firmware/README.md)第四节）、`face/prebuilt/`（人脸检测、识别与活体模型，随构建用的预置文件提供；缺少时构建仍可通过，仅不包含人脸解锁——[`face/prebuilt/README.md`](../device/huawei/gaokun3/face/prebuilt/README.md)）。开发构建还需提供`adb_keys`（你的adb公钥：`cp ~/.android/adbkey.pub device/huawei/gaokun3/adb_keys`）；发布构建不使用该文件。

内核需单独构建，由以下几层组成：主线**v7.2.9** stable（自1.0.0-rc.1起；此前为v7.2-rc2）、[`linux-gaokun-buildbot`](https://github.com/KawaiiHachimi/linux-gaokun-buildbot)的补丁、本仓库[`patches/`](../patches/)中的补丁（`scripts/kernel-apply-patches.sh <内核树>`，幂等）及ReSukiSU（`scripts/kernel-setup-resukisu.sh <内核树>`）。构建主机需安装`pahole`（`dwarves` ≥ 1.22）和`libelf-dev`，以生成`CONFIG_DEBUG_INFO_BTF`所需的BTF调试信息。各版本内核使用的具体源码见对应版本Release附件中的`kernel-source.txt`（v0.7.1-alpha发布时未附带该文件，详见[`docs/relnotes/v0.7.1-alpha-sources.md`](relnotes/v0.7.1-alpha-sources.md)）。`scripts/clone-refs.sh`拉取的是buildbot的`main`分支，仅供参考，不代表发布构建所用的提交。Android相关的配置断言位于[`scripts/kernel-config-android.sh`](../scripts/kernel-config-android.sh)；`vmlinuz.efi`与DTB的编译方式及存放路径见[`prebuilt-boot/README.md`](../device/huawei/gaokun3/prebuilt-boot/README.md)。
