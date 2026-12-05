# 文档索引 · Documentation Index

**Using the ROM?** Start here — these are the pages written for end users, in English and Chinese:

| | English | 中文 |
|---|---|---|
| Install / update / remove | [INSTALL.md](INSTALL.md) | [INSTALL.zh-CN.md](INSTALL.zh-CN.md) |
| Questions & troubleshooting | [FAQ.md](FAQ.md) | [FAQ.zh-CN.md](FAQ.zh-CN.md) |
| Known limitations, unsupported features | [known-limitations.md](known-limitations.md) | [known-limitations.zh-CN.md](known-limitations.zh-CN.md) |
| Release notes | [relnotes/](relnotes/) (latest: [v1.0.0](relnotes/v1.0.0.md)) | [relnotes/](relnotes/)（最新：[v1.0.0](relnotes/v1.0.0.zh-CN.md)；v1.0.0-rc.1起提供中文版） |

项目总览与硬件支持状态表位于仓库根目录的[README.md](../README.md)与[README.zh-CN.md](../README.zh-CN.md)。

## 一、用户与构建者文档（`docs/`顶层）

| 文档 | 内容说明 |
|---|---|
| [INSTALL.md](INSTALL.md) / [INSTALL.zh-CN.md](INSTALL.zh-CN.md) | Windows安装器与Live安装器的使用、系统更新、开机菜单、fastboot与清除数据 |
| [FAQ.md](FAQ.md) / [FAQ.zh-CN.md](FAQ.zh-CN.md) | 常见问题与故障排查：启动菜单、版本回退、抓取日志、恢复出厂设置与卸载 |
| [known-limitations.md](known-limitations.md) / [known-limitations.zh-CN.md](known-limitations.zh-CN.md) | 当前版本的已知限制、硬件不支持项与安全模型说明 |
| [BUILDING.zh-CN.md](BUILDING.zh-CN.md) | 从源码编译ROM与主线Linux内核：拉取crDroid树、准备专有固件、发布构建与开发构建的区别 |
| [TODO.md](TODO.md) | 待办事项、已知问题与后续功能开发清单 |
| [relnotes/](relnotes/) | 历次发布的版本说明、模板（[TEMPLATE.md](relnotes/TEMPLATE.md)）及GPL源码对应清单（[v0.7.1-alpha-sources.md](relnotes/v0.7.1-alpha-sources.md)） |

## 二、开发者技术文档（`docs/dev/`）

面向内核、驱动与Android系统开发者的架构说明、硬件参考及协议规范统一放在[`dev/`](dev/)目录下：

### 1. 平台与子系统架构

| 文档 | 内容说明 |
|---|---|
| [dev/hardware.md](dev/hardware.md) | 硬件清单与平台基线：SoC/外设拓扑、BIOS 2.16引脚警告、DRM/DSI显示、USB控制器分工、专有固件清单与`efi_pstore`崩溃日志机制 |
| [dev/android-bringup.md](dev/android-bringup.md) | Android系统移植总览：UEFI双阶段启动链路、必选内核Kconfig项、温控/电源/导航栏HAL、桌面模式、Wi-Fi 6E与蓝牙集成、SELinux策略与内置`BakaSU` |
| [dev/gpu-turnip.md](dev/gpu-turnip.md) | Adreno 690 GPU加速架构：Turnip + ANGLE + DPU图形栈、`VkNativeBufferANDROID`延迟绑定修复、GPU SMMU中断与带宽投票修复、GPU抢占、游戏/应用专项修复及P010零拷贝合成 |
| [dev/mesa-a17.md](dev/mesa-a17.md) | Android 17上的Turnip构建管线（Mesa的基线、`meson2hermetic`与gaokun3-dev/mesa） |
| [dev/audio-video.md](dev/audio-video.md) | 音频与硬件视频编解码：Audioreach/SoundWire拓扑、扬声器增益与防爆音、有线耳机插拔检测、内置麦克风录音、低延迟音频播放、蓝牙耳机通话（HFP软件数据通路）及`qcom-iris`视频硬件编解码 |
| [dev/camera.md](dev/camera.md) | 相机子系统：前后摄（Hi-846、S5K4H7 / OV13B10、S5K3L6）与闪光灯供电拓扑、`titan_top_gdsc`电源域死锁修复、`libcamera` `qcom-ife`硬件ISP管线及自研AIDL Camera HAL |

### 2. 专题设计与协议参考

| 文档 | 内容说明 |
|---|---|
| [dev/display-color.md](dev/display-color.md) | 显示色彩管理：ACPI `DLUT`出厂3D LUT校准提取、BOE/CSOT双面板识别、sRGB与Display P3切换、10-bit抖动、HDR提亮与面板CABC开关 |
| [dev/stylus.md](dev/stylus.md) | 手写笔（M-Pencil）：Himax SPI与蓝牙双通路、压感/倾斜上报、双击与侧键守护进程 |
| [dev/palm-rejection.md](dev/palm-rejection.md) | 触摸屏防误触：驱动层手掌位置图算法、`MT_TOOL_PALM`撤回机制与调参接口 |
| [dev/deep-sleep.md](dev/deep-sleep.md) | 深度待机（`s2idle`）：`qcom_stats`睡眠计数、阻断`cx`/`ddr`下电的投票排查、PCIe电源与Wi-Fi唤醒恢复 |
| [dev/parallel-view.md](dev/parallel-view.md) | 平行视界：读取应用自带的`easygo.json`分栏规则，转换为Activity嵌入规则；按应用的兼容变更、扩展库加载与应用行为的兼容处理 |
| [dev/gaming.md](dev/gaming.md) | 游戏兼容性与性能调优：39位虚拟地址空间窗口、内核与GPU驱动伪装、Mesa/ANGLE修复、低延迟音频、触摸与内存/调度配置 |
| [dev/sensors-ssc-protocol.md](dev/sensors-ssc-protocol.md) | SLPI传感器中枢（SSC）QMI over QRTR与Protobuf协议规格、`hexagonrpcd`文件服务及`ambient_light`流类型约束 |
| [dev/fingerprint-driver-design.md](dev/fingerprint-driver-design.md) | 侧边指纹（FocalTech `FTE7001`、Goodix `GDIX5125`）：TrustZone QSEECOM TA加载、固定ioctl驱动与用户态HAL的分工 |
| [dev/fingerprint-machine-check-2026-10-30.md](dev/fingerprint-machine-check-2026-10-30.md)、[dev/crdroid-fingerprint-machine-check-2026-11-01.md](dev/crdroid-fingerprint-machine-check-2026-11-01.md) | 指纹实机记录：TA命令收发与首帧取图；crDroid候选的构建、部署与录入解锁 |
| [dev/release-checklist.md](dev/release-checklist.md) | 候选版与正式版发布回归测试清单（自动检查 / 核心冒烟 / 按改动触发专项 / 日常观察与按需测量 / 宿主机发版核对） |
| [dev/hw/README.md](dev/hw/README.md) | 硬件原始转储：后摄模组EEPROM镜像与[BIOS 2.16解包工具及清单](dev/hw/bios-2.16/README.md) |
| [dev/fingerprint/README.md](dev/fingerprint/README.md) | 指纹Windows侧专有二进制本地逆向报告目录说明 |

## 三、各代码目录内的模块说明

各工具、脚本与HAL子目录自带的`README.md`说明该模块的使用与测试方式：

- 启动入口与Fastboot：[gk3boot仓库README](https://github.com/gaokun3-dev/gk3boot/blob/main/README.md)、[`device/huawei/gaokun3/prebuilt-gk3boot/README.md`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/prebuilt-gk3boot/README.md)
- 安装器：[安装器仓库README](https://github.com/gaokun3-dev/installer/blob/main/README.md)、[`installer/tools/README.md`](https://github.com/gaokun3-dev/installer/blob/main/installer/tools/README.md)、[`installer/live/README.md`](https://github.com/gaokun3-dev/installer/blob/main/installer/live/README.md)、[`installer/common/README.md`](https://github.com/gaokun3-dev/installer/blob/main/installer/common/README.md)、[`installer/windows/README.md`](https://github.com/gaokun3-dev/installer/blob/main/installer/windows/README.md)
- 补丁队列：[crdroid-patches仓库README](https://github.com/gaokun3-dev/crdroid-patches/blob/lineage-24.0/README.md)（AOSP与crDroid项目）、[`patches/README.md`](../patches/README.md)、[`patches/bakasu/README.md`](../patches/bakasu/README.md)
- 设备树HAL、音频后处理与内置配置：[`camera/README.md`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/camera/README.md)、[`fingerprint/README.md`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/fingerprint/README.md)、[`face/README.md`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/face/README.md)、[`power/README.md`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/power/README.md)、[`sensors-hal/README.md`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/sensors-hal/README.md)、[`ssc/README.md`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/ssc/README.md)、[`micarray/README.md`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/micarray/README.md)、[`denoise/README.md`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/denoise/README.md)、[`speakerfx/README.md`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/speakerfx/README.md)、[`effects/README.md`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/effects/README.md)、[`wifi/regdb/README.md`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/wifi/regdb/README.md)
- vendor仓库（二进制文件）：[`dev/vendor-repo.md`](dev/vendor-repo.md)；各文件来源：[`firmware/README.md`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/firmware/README.md)、[`hexagonrpcd-root/README.md`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/hexagonrpcd-root/README.md)
- 构建输入准备：[`prebuilt-boot/README.md`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/prebuilt-boot/README.md)、[`prebuilt-apps/fcitx5/README.md`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/prebuilt-apps/fcitx5/README.md)
- 调试、bringup与性能脚本：[`tools/fingerprint-bringup/README.md`](../tools/fingerprint-bringup/README.md)、[`scripts/touch/README.md`](../scripts/touch/README.md)、[`scripts/perf/README.md`](../scripts/perf/README.md)、[`scripts/selinux/README.md`](../scripts/selinux/README.md)、[`scripts/s2idle/README.md`](../scripts/s2idle/README.md)、[`scripts/gmu-forensics/README.md`](../scripts/gmu-forensics/README.md)、[`scripts/camera/README.md`](../scripts/camera/README.md)、[`scripts/ssc/README.md`](../scripts/ssc/README.md)

检查仓库内所有Markdown相对链接与锚点：

```sh
python3 -I scripts/check-doc-links.py
```
