# 恢复模式（recovery）的接线

本机没有recovery分区，recovery以独立initrd的形式从ESP引导。这条链路由三部分咬合：构建期把ramdisk装进vendor、OTA期由postinstall铺到ESP、引导期由BLS条目加载。本文档说明这三段各自的接口与约束，以及更换第三方recovery时的改动边界。

## 一、为什么没有recovery分区

安装器把分区表的剩余空间全部分给了`userdata`，已装机器的`/dev/block/by-name/`只有10项，其中没有任何名为`recovery`的设备。已装好的机器没有余地再切出一个分区，也不应该为了recovery重做分区表。

因此recovery走和内核相同的通路：**作为文件随`vendor`走OTA payload**。`vendor`在`AB_OTA_PARTITIONS`里，每次OTA都会整块更新，和recovery的实际更新节奏一致。

`BoardConfig.mk`里仍然保留`TARGET_NO_RECOVERY := false`与`BOARD_RECOVERYIMAGE_PARTITION_SIZE := 67108864`，目的是让构建系统照常产出`recovery.img`——这个镜像**不刷任何分区**，只作为ramdisk的来源。

> `BOARD_USES_RECOVERY_AS_BOOT`不能开。它会让`build/make/core/board_config.mk`关掉`BUILDING_BOOT_IMAGE`，而本机的`boot_a`/`boot_b`里放的是标准Android boot镜像（内核、ramdisk、DTB三段齐全，由`update_engine`直接刷），UEFI侧由postinstall从刚刷好的`boot_<槽>`里解出内核与DTB铺到ESP。开了这个变量就推翻这套构建方式，A/B的常规做法和本机「独立boot镜像」的方案互斥。

## 二、构建期：ramdisk进入vendor

[`device/huawei/gaokun3/AndroidBoard.mk`](../../device/huawei/gaokun3/AndroidBoard.mk)把ramdisk装成`$(TARGET_OUT_VENDOR)/boot/recovery-ramdisk.img`，并把它加进`ALL_DEFAULT_INSTALLED_MODULES`，所以每次构建都会生成。

数据源有两种，由文件是否存在自动选择：

| 条件 | 数据源 |
| --- | --- |
| `device/huawei/gaokun3/recovery-ramdisk/ramdisk.img`存在 | 直接复制该文件 |
| 不存在 | 用`gaokun3-bootimg-extract`从`$(PRODUCT_OUT)/recovery.img`抽出ramdisk段 |

用`$(wildcard ...)`而不是`$(error ...)`，与`prebuilt-boot/`、`prebuilt-gk3boot/`、`effects/prebuilt/`同一规矩：这些目录里的二进制都不入库，别人checkout后没有该文件也应该能正常构建。放进覆盖件的步骤与格式见[`recovery-ramdisk/README.md`](../../device/huawei/gaokun3/recovery-ramdisk/README.md)。

**只取ramdisk、不装整个`recovery.img`**的理由是体积：本机recovery与系统共用同一个内核与DTB，实测两份镜像的kernel段`sha256`完全相同（`8e55f776…`）。既然ESP上该槽已经有`Image`与`gaokun3.dtb`，就没有必要再存一份28 MB的整镜像去换14 MB的ramdisk——每个OTA payload省一半。

`AndroidBoard.mk`里用**字面路径**`$(PRODUCT_OUT)/recovery.img`作依赖，不用`INSTALLED_RECOVERYIMAGE_TARGET`。后者在`build/make/core/Makefile`里才定义，而本文件被更早地包含进来，引用它会拿到空值。Make解析依赖不看变量定义顺序，写字面路径是对的。

## 三、OTA期：铺到ESP并写启动条目

[`device/huawei/gaokun3/bin/gaokun3-ota-postinstall.sh`](../../device/huawei/gaokun3/bin/gaokun3-ota-postinstall.sh)在OTA安装完成后于设备上运行，取`$HERE/../boot/recovery-ramdisk.img`，写到ESP上该槽的运行时目录，并从该槽已有的`-android-<slot>.conf`派生一条`-recovery-<slot>.conf`，只替换`initrd`、`title`、`version`、`sort-key`四个字段。

**recovery不需要单独的内核命令行**：该ramdisk内嵌的cmdline与`boot`的完全相同，`androidboot.selinux`等参数都一样。判定「这是recovery」的依据是 **ramdisk段的内容**，不是cmdline。这条性质是整条通路成立的前提——它意味着换recovery只需要换ramdisk这一个文件。

### 为什么默认不建这条启动条目

`gaokun3-ota-postinstall.sh`里`REC_ON`只有在`persist.vendor.gaokun3.recovery_entry`为`1`时才置位，默认跳过。原因是AOSP自带的那份recovery在本机会进复位循环：Android一次都没能进入，启动原因历史里也没有新条目，`dmesg`里不留panic记录。

比「进不去」更麻烦的是**菜单里有它**：条目一旦写进`loader/entries/`，就会出现在开机菜单里（等待时间由`loader.conf`的`timeout`决定，安装器写的是5秒）。误选一次就要跑到机器旁按电源键。在这条路径真正验证通过之前，不能把这种坑默认发给所有人。

要试的话：

```sh
setprop persist.vendor.gaokun3.recovery_entry 1
```

该属性是`vendor_gaokun3_prop`，属于`vendor_public_prop`，`coredomain`读它没问题，但shell域本身无权写vendor属性。当前发行版内置ReSukiSU，`adb shell`直接落在root域（`u:r:ksu:s0`），所以上面的命令可以用；没有root的构建上要么`adb root`（userdebug），要么`su -c`。

置位后只影响**下一次OTA**是否铺设条目，不会立即生效。设回`0`之后，下一次OTA的postinstall会删掉目标槽的recovery条目，再删掉两个槽里**没有任何启动项引用**的`recovery-ramdisk.img`（正在运行的那个槽只动这一个文件，`Image`、`ramdisk.img`、`gaokun3.dtb`一概不碰），不需要手工清理。

## 四、引导期：BLS条目

派生出来的条目形如：

```
title   Recovery (gaokun3) — slot _a
linux   /73190ec6406f225e6e73af9de5be51d7/android/slot_a/Image
initrd  /73190ec6406f225e6e73af9de5be51d7/android/slot_a/recovery-ramdisk.img
options androidboot.selinux=enforcing androidboot.veritymode=disabled ...
```

`linux`与该槽的android条目指向同一个`Image`，`options`逐字相同，只有`initrd`不同。systemd-boot加载这个内核与ramdisk，内核把ramdisk解到rootfs，由其中的`/init`接管。

`loader.conf`的`default`不指向recovery条目，正常开机不受影响。

## 五、更换第三方recovery

因为「是ramdisk决定它是recovery」，换成别的recovery只需要换ramdisk文件本身。构建接线、postinstall与SELinux策略都只消费「vendor里那个ramdisk文件」，不关心它由谁产出。安装器不在这条链路上：它只划分区、写`boot.img`与`super.img`、铺ESP目录，从不读写recovery ramdisk（`installer/backend/src/esp.c`里唯一的`recovery`字样是识别启动项文件名用的）。

两种来源：

1. **直接放预置件**——把别人编好的ramdisk放到`device/huawei/gaokun3/recovery-ramdisk/ramdisk.img`，构建时自动采用。这是替换现成recovery最省事的做法。
2. **在自己的设备树里编**——第三方recovery的设备树独立于本仓库维护，构建时产出自己的`recovery.img`，再由上面的机制抽ramdisk段。

放进`recovery-ramdisk/`之前建议先做三项核对（详见该目录的README）：

```sh
xxd -l 4 ramdisk.img                      # 不是空文件
# 解包确认里面确实是目标recovery，而不是AOSP recovery
ls out/target/product/gaokun3/vendor/boot/recovery-ramdisk.img  # 构建后确认已装进vendor
```

ESP的可用空间也需要留意：ramdisk是整块写进ESP的，`userdata`之外没有别处可放。303104 KiB的ESP上，除内核、DTB、系统ramdisk之外还要留出余量。postinstall在做空间检查时按这份文件的实际大小计入，文件不存在才退回15 MiB兜底，所以换一份更大的ramdisk不需要同步改门槛。真正的风险是ESP本身不够：两个槽各存一份时占用翻倍，放不下就会在OTA时当场失败——这是设计如此，宁可失败也不写出一个被截断的ramdisk。

## 六、验证

树外能做的检查：

```sh
bash -n device/huawei/gaokun3/bin/gaokun3-ota-postinstall.sh
grep -n 'recovery-ramdisk' device/huawei/gaokun3/AndroidBoard.mk
```

构建后：

- `out/target/product/gaokun3/vendor/boot/recovery-ramdisk.img`存在，且大小与来源一致；
- `ls -l out/target/product/gaokun3/vendor/boot/`里没有多余文件（`rec-tmp`目录应在规则末尾被删除）。

设备侧：

```sh
getprop persist.vendor.gaokun3.recovery_entry   # 确认是否已打开
ls -l /mnt/.../loader/entries/                  # 或挂载ESP后检查
```

`payload.bin`不是zip，`unzip -l`列不出内容；要确认`recovery-ramdisk.img`进了payload，看`update_engine`日志里的分区列表。

进recovery之后，**先确认能回到Android**：recovery菜单里有重启到系统的选项，也可以长按电源键15秒强制断电后重新开机。误选recovery条目而卡住时的退出方式应当在动手前就知道。

## 七、已知限制

- 没有recovery分区，只能从ESP引导，无法`fastboot flash recovery`。
- AOSP自带的那份recovery在本机会进复位循环，原因未查清（2026-08-20首次实测）。`adb reboot recovery`写进`misc`的BCB需要由`gk3boot`消费，而`gk3.dispatch`编译期缺省为`0`，当前发行版未启用分派，所以这条请求既到不了recovery、也不会被引导器转成一次recovery启动。
