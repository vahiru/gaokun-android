# 从源码构建

本文面向希望自行编译系统的开发者；如仅需安装系统，请参见[INSTALL.zh-CN.md](INSTALL.zh-CN.md)。

需要一台Linux构建主机，建议至少64 GB内存（AOSP官方建议）、约400 GB可用磁盘空间。

```sh
repo init -u https://github.com/crdroidandroid/android.git -b 17.0 --git-lfs
mkdir -p .repo/local_manifests
cp <本仓库>/manifests/local_manifest_gaokun3.xml .repo/local_manifests/
repo sync -c -j"$(nproc)"
bash <本仓库>/scripts/prepare-tree.sh .   # 每次repo sync之后运行，见下文
# 编译内核并放入device/huawei/gaokun3/prebuilt-boot/，见文末
source build/envsetup.sh
lunch lineage_gaokun3-cp2a-userdebug
m bacon superimage
```

* local manifest按提交钉住设备树[`android_device_huawei_gaokun3`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3)（同步至`device/huawei/gaokun3`）、vendor仓库[`android_vendor_huawei_gaokun3`](https://github.com/gaokun3-dev/android_vendor_huawei_gaokun3)（二进制文件，同步至`vendor/huawei/gaokun3`；做法与各文件的来源见[`docs/dev/vendor-repo.md`](dev/vendor-repo.md)）、统一启动入口[gk3boot](https://github.com/gaokun3-dev/gk3boot)（同步至`bootable/gk3boot`）、[libcamera](https://github.com/gaokun3-dev/libcamera)（上游libcamera加上本项目的提交与Soong构建文件，替换AOSP的`external/libcamera`）与[Mesa](https://github.com/gaokun3-dev/mesa)（AOSP的Mesa加上本项目的提交与生成的`Android.bp`，替换AOSP的`external/mesa3d`）。更新本仓库后，重新复制local manifest并执行`repo sync`。`external/libcamera`与`external/mesa3d`原先是AOSP的项目，已有的源码树第一次同步时须执行`repo sync -c --force-sync external/libcamera external/mesa3d`。
* [`scripts/prepare-tree.sh`](../scripts/prepare-tree.sh)核对上述项目在钉住的提交上且没有改动，下载并校验不纳入版本控制的构建输入：统一启动入口`gk3boot.efi`与`fastboot.img`（[`fetch-gk3boot.py`](../scripts/fetch-gk3boot.py)，按设备树中的`prebuilt-gk3boot/gk3boot.lock`）、预装中文输入法fcitx5-android（[`fetch-fcitx5.py`](../scripts/fetch-fcitx5.py)）与降噪服务所需的高通QNN运行库和CDSP外壳（[`fetch-denoise-blobs.py`](../scripts/fetch-denoise-blobs.py)）；随后应用[`patches/android/`](../patches/README.md)下的补丁。
* 补丁由[`crdroid-tree-fixes.py`](../scripts/crdroid-tree-fixes.py)应用。项目已是“清单版本＋全部补丁”时不做改动；否则先恢复至清单版本，再按编号重新应用补丁，**这些项目中的本地改动与未跟踪文件会被清除，HEAD回到清单版本，本地提交不再参与构建**。`repo sync`因本地改动无法检出某个项目时，运行一次准备脚本即可将其恢复至清单版本。
* 人脸检测、识别与活体模型（`device/huawei/gaokun3/face/prebuilt/`）随构建用的预置文件提供，不在任何仓库中（[`face/prebuilt/README.md`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/face/prebuilt/README.md)）。缺少模型时准备脚本会停止；设置`GK3_ALLOW_NO_FACE=1`后运行，构建的ROM不包含人脸解锁。
* `bacon`与`superimage`必须在**同一次**`m`命令中同时构建：分两次构建会生成不同的构建时间戳，导致OTA更新包与`super.img`无法匹配（[`scripts/release.sh`](../scripts/release.sh)）。
* 请构建`userdebug`变体，不要构建`user`变体：`gaokun3_hangdump`的SELinux规则（[`sepolicy/gaokun3_scripts.te`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/sepolicy/gaokun3_scripts.te)）依赖`userdebug_or_eng`豁免，`user`变体尚未验证。
* 默认构建产物为**发布构建**（变体仍为`userdebug`）：adb默认关闭，需用户手动开启，每台电脑均需授权；不监听TCP 5555；`ro.debuggable`为0；镜像中不包含adb公钥。`GAOKUN3_DEV_BUILD=1 m bacon superimage`构建的是**开发构建**，启用了若干开发便利配置（adb免授权、监听TCP 5555、`ro.debuggable=1`、内置你的公钥）——切勿用于对外发布。相关开关位于[`lineage_gaokun3.mk`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/lineage_gaokun3.mk)，自v0.7.1-alpha起引入。开发构建还需提供`adb_keys`（你的adb公钥：`cp ~/.android/adbkey.pub device/huawei/gaokun3/adb_keys`），并在运行准备脚本时同样设置`GAOKUN3_DEV_BUILD=1`以便检查；发布构建不使用该文件。

内核需单独构建。内核树由[gaokun3-dev/linux-patches](https://github.com/gaokun3-dev/linux-patches)的补丁队列重放到主线Linux 7.4上得到，发布在[gaokun3-dev/linux](https://github.com/gaokun3-dev/linux)；本仓库在[`scripts/kernel-source.conf`](../scripts/kernel-source.conf)中固定所用的标签。运行`bash <本仓库>/scripts/kernel-prepare.sh <内核树> <out目录>`即可取得该标签、接入BakaSU（[`patches/bakasu/`](../patches/bakasu/README.md)）并按linux-patches的配置脚本生成`.config`，配置脚本同时断言Android所需的选项。构建主机需安装Rust工具链（`rustc`、`bindgen`与`rust-src`，7.4的binder只有Rust实现）、`pahole`（`dwarves` ≥ 1.24，开启BTF时Rust需要该版本）和`libelf-dev`。各版本内核使用的具体源码见对应版本Release附件中的`kernel-source.txt`（v0.7.1-alpha发布时未附带该文件，详见[`docs/relnotes/v0.7.1-alpha-sources.md`](relnotes/v0.7.1-alpha-sources.md)）。`vmlinuz.efi`与DTB的编译方式及存放路径见[`prebuilt-boot/README.md`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/prebuilt-boot/README.md)；内核放入后再次运行准备脚本，可检查DTB数量与指纹驱动是否已开启。
