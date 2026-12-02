# 统一启动入口与执行端预置目录（`prebuilt-gk3boot/`）

统一启动入口（`gk3boot.efi`）与fastboot执行端（`fastboot.img`）由[gk3boot仓库](https://github.com/gaokun3-dev/gk3boot)维护，完整设计与实现规范见该仓库的[README](https://github.com/gaokun3-dev/gk3boot/blob/main/README.md)。本目录只纳入本说明与钉住版本的`gk3boot.lock`，二进制文件由`.gitignore`忽略。

## 一、目录结构与文件要求

```text
gk3boot.lock   钉住的发布版本、其tag所指的提交，以及gk3boot.efi与fastboot.img的sha256（纳入版本控制）
gk3boot.efi    aarch64 UEFI PE镜像（约100 KB），来自该版本的release
fastboot.img   执行端initramfs（gzip压缩cpio，2–4 MiB），来自该版本的release
version        单行文本：版本号（仅限[A-Za-z0-9._+-]，不超过64字符，且不可为"log"）
commit         该版本构建所用的提交，来自release，用于核对（不打包）
```

- **可选打包机制**：[`device.mk`](../device.mk)通过`wildcard`检查本目录。当`gk3boot.efi`与`version`同时存在时，安装至`/vendor/boot/gk3boot/{gk3boot.efi,version}`；若`fastboot.img`一并存在，则同步安装至`/vendor/boot/gk3boot/fastboot.img`。文件缺失时不影响ROM编译；文件存在但`version`与`gk3boot.lock`不一致时停止构建。
- **版本号约束（`version`）**：
  - ESP上的部署目录命名为`EFI/gk3boot/<version>/`，`boot_control` HAL与OTA `postinstall`均依据`version`判断ESP上的启动入口是否已更新（只比较是否相同）。
  - `version`内容必须与`gk3boot.efi`内部嵌入的版本串（`gk3boot-<version>`）完全一致，`scripts/sync-device-tree.sh`会在同步时提取二进制字符串进行比对。
  - `fastboot.img`与`gk3boot.efi`共用同一个`version`，同步部署至同一`EFI/gk3boot/<version>/`目录并随版本轮换或回收。gk3boot的每个发布版本都有自己的版本号，旧版本能正常保留至上一版回退槽（`gk3prev`）。

## 二、获取与更新

```sh
python3 scripts/fetch-gk3boot.py           # 按gk3boot.lock下载并校验，写入version
python3 scripts/fetch-gk3boot.py --check   # 只核对本目录现有的文件
```

脚本还核对`gk3boot.lock`的`commit`与[`manifests/local_manifest_gaokun3.xml`](../../../../manifests/local_manifest_gaokun3.xml)中`bootable/gk3boot`的`revision`、release中的`commit`三者相同：ROM中的`libgk3core`由该检出按源码编译，须与`gk3boot.efi`出自同一提交。

更新到gk3boot的新版本时：

1. 在gk3boot仓库推送tag `vX.Y.Z`，等待CI发布release（附带`commit`与`SHA256SUMS`）；
2. 将`gk3boot.lock`的`version`、`commit`（该tag所指的提交）与两个sha256改为新版本的值，并把local manifest中`bootable/gk3boot`的`revision`改为同一提交；
3. 运行`python3 scripts/fetch-gk3boot.py`；构建机上在`~/crdroid`中更新local manifest后运行`repo sync bootable/gk3boot`。

安装器以submodule `installer/backend/third_party/gk3boot`引用gk3boot仓库，与这里分开更新。

## 三、ESP部署模式与条目格式

打包进`/vendor/boot/gk3boot/`的产物由`boot_control` HAL（开机完成时）与[`gaokun3-ota-postinstall.sh`](../bin/gaokun3-ota-postinstall.sh)（OTA升级时）根据属性`persist.vendor.gaokun3.gk3boot`（[`device.mk`](../device.mk)默认设为`action`）部署至ESP：

| 属性值 | `boot_control` HAL（[`Gk3Boot.cpp`](../boot_control/Gk3Boot.cpp)，开机完成时） | OTA `postinstall`（[`gaokun3-ota-postinstall.sh`](../bin/gaokun3-ota-postinstall.sh)） |
|---|---|---|
| `off` / 未设置 | 清理全部`gk3boot-*`与`gk3prev-*`条目（含`gk3boot-tools.conf`）及`EFI/gk3boot/<ver>/`目录（保留`log/`） | 移除启动条目，目录留待新槽位HAL回收 |
| `observe` | 部署本槽位版本，设`gk3.observe=1`（仅计算决策、不修改`misc`）；不生成`gk3boot-tools.conf` | 若ESP尚无入口则直接部署`+3`条目；若已有旧版则仅铺设目录与`.staged`标记（新`boot_x`带recovery而旧版不支持该结构时例外，见下） |
| `action` | 部署本槽位版本，设`gk3.observe=0 gk3.dispatch=1`（扣减`tries_remaining`、自动回滚、启用BCB分派、写入GK3记录）；存在`fastboot.img`时一并生成`gk3boot-tools.conf` | 同上，并在首次部署或版本一致时同步生成`gk3boot-tools.conf` |

recovery放在boot镜像里（`BOARD_USES_RECOVERY_AS_BOOT`）时，只有二进制里带`androidboot.force_normal_boot`的`gk3boot.efi`能正常启动`boot_x`，旧版启动后进入的是recovery：

- [`device.mk`](../device.mk)在本目录的`gk3boot.efi`不带该参数名时停止构建，避免打包旧版。
- OTA `postinstall`在新`boot_x`带recovery时，先删除指向不带该参数名的入口的现役条目、`.staged`与`gk3prev`条目，再直接启用新版（`+8`条目，多于tries的7次）；新版没能部署时由已带该参数的直连条目启动新槽。

ESP上常态最多保留两个版本目录（当前生效版本与`gk3prev`上一版本）；OTA写入新槽位后、新槽位首次开机完成前最多暂存三个版本（含`.staged`），待HAL激活新版本时自动回收最旧目录。

生成的BLS启动项格式如下：

```text
# gk3boot-android-<slot>.conf
title      Android                          （observe模式为"Android (gk3boot observe)"，上一版为"Android (previous loader)"）
version    gk3boot-<ver>
sort-key   0gk3                             （上一版为0gk3prev，均排在直连条目zandroid<x>之前）
efi        /EFI/gk3boot/<ver>/gk3boot.efi
options    gk3.observe=0 gk3.hint=<x> gk3.dispatch=1  （observe模式为gk3.observe=1 gk3.hint=<x>）

# gk3boot-tools.conf（菜单手动进入fastboot执行端）
title      Android fastboot / boot menu
version    gk3boot-<ver>
sort-key   0gk3tools
efi        /EFI/gk3boot/<ver>/gk3boot.efi
options    gk3.action=fastboot
```
