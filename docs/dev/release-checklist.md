# 发版回归清单

> 面向个人维护节奏设计：常规版本跑完**1（自动）+ 2（核心冒烟）+ 5（发版核对）**约25–30分钟；改动涉及特定子系统时按**3（按改动触发）**补测；大版本或改动内核/GPU/调度时结合**4（日常观察与按需测量）**。

## 1. 自动检查（约10分钟）

将新版本装入备用槽位启动、开机满10分钟后运行（只连一台设备时可省略`SER`；`#99`起adb序列号为整机SMBIOS序列号）：

```bash
SER=<设备序列号> bash scripts/accept.sh --stamp <构建的ro.build.date.utc> --soak 600 --video <测试视频.mp4>
echo $?        # 0 = 无FAIL；1 = 有FAIL；2 = adb不通或中途掉线（不要接管道后再取$?）
```

- 报告与快照保存在`out/accept/<戳>-<时间>/report.txt`；日常小测可传`--readonly`（跳过相机、录音、硬解与硬编）；开发构建传`--profile dev`，发布构建一律使用默认的`release`。
- 硬件编码测试仅在亮屏且内核日志确认`cp-nonpixel: CB15 ready`时执行（否则记为SKIP），运行前先点亮屏幕。
- 脚本自动核验A1–A20：构建时间戳与`tablet`特征、开机时长、发布安全默认值（`ro.adb.secure=1`/`ro.debuggable=0`/无5555端口与预置公钥）、默认允许待机、自研服务与SELinux域、三颗DSP（`adsp`/`cdsp`/`slpi`）、加速度计与陀螺仪、Wi-Fi/热点/WLAN直连配置、USB Host、NTP校时、硬件编解码冒烟、前后摄与麦克风冒烟、扬声器音效库加载、Turnip GPU浸泡（无GMU/SMMU错误）、系统崩溃与SELinux AVC汇总、待机与温控快照、GApps与Root通路。
- 原则上不再维护手工只读查表；需要长期守住的只读断言直接补进`scripts/accept.sh`。

## 2. 每版必做的人工冒烟（约15分钟）

无论改动大小，每次发版前顺手在实机走一遍主链路：

| 检查项 | 操作与判据 |
| --- | --- |
| 升级与开机 | OTA装入备用槽重启进桌面（确认数据保留、`getprop vendor.gaokun3.bootentry.via`为`gk3boot`且`error`为空） |
| 显示与窗口 | 自动亮度与自动旋转响应正常；切换一次桌面模式磁贴，任选一个已开启平行视界的应用确认分栏正常 |
| 触摸、手写笔与键盘 | 触摸无断触/漂移；手写笔书写几笔并吸附充电区域确认弹出电量小窗；磁吸键盘打字、触控板与合盖息屏正常 |
| 音频与相机 | 扬声器外放与耳机（有线或蓝牙）正常出声无爆音；前后摄各拍一张照片正常对焦成片；系统录屏几秒可正常回放 |
| USB与网络 | 接电脑测试USB adb与“文件传输”，插一个U盘确认自动挂载；连接Wi-Fi时开启一次热点确认不断线 |
| 待机与唤醒 | `allow_suspend=1`下拔线息屏静置数分钟后按键唤醒，确认`suspend_stats/success`增长且Wi-Fi、键盘、USB adb正常恢复 |
| 指纹与日常应用 | 侧边指纹解锁一次；点开2–3个常用应用/游戏确认正常启动、无新增系统崩溃 |

## 3. 按改动触发的专项检查

发版前先运行`git diff --stat <上一版tag> HEAD`，**只测试本版实际改动到的子系统**，未改动项直接跳过；详细排查命令见各子系统文档：

| 改动涉及的子系统 | 触发后重点验证的内容 | 参考文档 |
| --- | --- | --- |
| 启动入口与安装器（gk3boot仓库、`boot_control/`、`installer/`） | 涉及重启前确保人在设备旁：`adb reboot bootloader`验证`fastboot devices`/`getvar all`/音量电源键操作与BCB清零；Live安装器改动时跑`flutter test`并验证受影响的安装路径与防休眠；新版本升级链路变动时验证一次OTA回滚或恢复出厂设置 | [gk3boot仓库README](https://github.com/gaokun3-dev/gk3boot/blob/main/README.md)、[installer/live/README.md](../../installer/live/README.md) |
| 内核休眠、PCIe、EC与USB（`pcie-pm/`、`ec-usb/`、`usb/`） | 挂起前后操作键盘/触控板/笔确认无内部xHCI失效（`HC died`）；关USB调试插电脑等待>15秒后确认“USB用途”仍可用；充电控制有改动且经确认时核对sysfs与停充；插拔电脑时核对`gaokun3_usbhost`锁的持有与释放 | [deep-sleep.md](deep-sleep.md)、[hardware.md](hardware.md) |
| 显示、色彩、桌面与平行视界（`drm/`、`livedisplay/`、`drm-hwcomposer/`、`frameworks-base/`） | 切换“鲜艳/标准”与播10-bit HDR视频；LiveDisplay“降低耗电”（CABC）开关经息屏亮屏保持且Enforcing下无AVC拒绝；横竖屏切换与竖屏应用居中/全屏；反复插拔外接显示器确认内屏无花屏；平行视界拖动分隔条与右侧全屏展开 | [display-color.md](display-color.md)、[parallel-view.md](parallel-view.md)、[android-bringup.md](android-bringup.md) |
| GPU、Mesa与游戏调度（gaokun3-dev/mesa、`power/`、`thermal/`） | 常用游戏高负载运行无花屏/黑块/卡顿，确认游戏前台时自动关闭防误触并开启性能模式、退出后恢复；核对“GPU驱动兼容”开关与浏览器WebGL 1正常；插拔电源与性能模式切换下频率/温控降频点生效 | [gpu-turnip.md](gpu-turnip.md)、[gaming.md](gaming.md)、[power/README.md](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/power/README.md) |
| 相机与硬件视频编解码（`camera/`、`iris/`、`v4l2-codec2/`） | 核对模组探测与前后摄方向/相位对焦；多路并发硬件编码（如录屏+录像）、HEVC Main 10与息屏继续编码不挂起；视频播完seek/分辨率切换；`adb bugreport`期间Codec2 HAL无`SIGSYS`退出 | [camera.md](camera.md)、[audio-video.md](audio-video.md) |
| 音频与蓝牙（`audio/`、`effects/`、`speakerfx/`、`micarray/`、`denoise/`） | 扬声器音效三档（关闭/低音增强/华为Histen）切换且不影响耳机；外放通话回声消除与各场景麦克风降噪开关；蓝牙耳机通话双向语音与切回平板 | [audio-video.md](audio-video.md) |
| 触摸屏与手写笔（`input/`、`stylus/`、`parts/`） | 防误触开关与游戏自动关闭联动；手写笔平滑档位、双击默认“关”、断开与吸附重连、未配对/笔尖松动提示及跨设备后吸附恢复；验证“MateBook E Go设置”总入口与控制中心自动添加的3个磁贴联动 | [palm-rejection.md](palm-rejection.md)、[stylus.md](stylus.md) |
| Wi-Fi、热点与WLAN直连（`wifi/`、`packages-modules-wifi/`） | 确认重启后`wlan0`稳定MAC不变、国家码与2.4 GHz 12/13信道正常；STA+AP并发与WPA2/WPA3混合路由稳定；WLAN直连发现连接与开启热点时的互斥行为；息屏期间推送唤醒与断线自动回连 | [android-bringup.md](android-bringup.md) |

## 4. 日常观察与按需测量

按实际改动选用：

- **大版本日常体验**：发版前将测试版作为主力日常使用1–2天，睡前顺手跑一晚`SER=<设备序列号> bash scripts/perf/standby.sh start`（拔线息屏，次日插回`pull`并`stop`），确认夜间掉电、挂起次数及`cxsd`/`aosd`/`ddr`正常、无系统崩溃与关键进程重启。
- **改动内核休眠/Wi-Fi恢复时**：运行[`scripts/s2idle/android-ath11k-s2loop.sh`](../../scripts/s2idle/android-ath11k-s2loop.sh)（见[README](../../scripts/s2idle/README.md)），确认连续循环全部正常唤醒且Wi-Fi恢复。
- **改动GPU/Mesa/温控/电源调度/刷新率时**：按需用[`scripts/perf/game-perf.sh`](../../scripts/perf/game-perf.sh)采样固定游戏场景（见[README](../../scripts/perf/README.md)），对比上一版确认平均帧率下降不超过10%、最高温升不超过5 °C、GMU/SMMU错误为0。

## 5. 发版核对（宿主机侧）

| 检查项 | 操作方法与通过判据 |
| --- | --- |
| 安装器版本号（打ROM标签前） | 运行`git diff --stat <上一个Live安装器标签> HEAD -- installer/live installer/common installer/backend installer/tools`：有影响Live安装器的代码改动时，先在ROM标签提交之前更新`installer/live/pubspec.yaml`与`installer/live/lib/version.dart`；仅改注释或Windows安装器时保持不变 |
| 文档、发版说明与安装器链接 | 确认`README*.md`、`docs/known-limitations*.md`、`docs/FAQ*.md`、`docs/TODO.md`与本版一致，安装器链接指向最新标签；补齐`docs/relnotes/v<版本>{,.zh-CN}.md`中的`<YYYYMMDD>`与`<大小>`、检查已知限制/Root/签名/GPL清单披露完整并删除顶部`TODO(release)`注释；运行`python3 -I scripts/check-doc-links.py`为0问题 |
| 构建与产物预检 | 构建时不设`GAOKUN3_DEV_BUILD`，运行`release.sh --dry-run --no-build`确认断言全通过（覆盖非开发构建安全默认值、各分区`date.utc`时间戳一致、`gk3boot`版本不含`-dirty`且与`prebuilt-gk3boot`一致、`persist.vendor.gaokun3.gk3boot=action`）；如有内核改动，额外抽检`/proc/config.gz`与仓库配方一致 |
| 发布后校验与归档 | 核对GitHub Release与R2上所有附件与`install-artifacts.sha256`、`kernel-source.txt`、`kernel-config.txt`、`kernel-patches.tar.gz`、`crdroid-manifest.xml`链接返回200且字节数一致；归档`out/accept/`报告 |
| 随本版发布Live安装器 | ROM发布后，在本版ROM标签所在的同一提交推送`live-installer-v<安装器版本>-for-<ROM标签>`标签（如`live-installer-v0.2.0-for-v1.0.0`），待[`.github/workflows/installer-live.yml`](../../.github/workflows/installer-live.yml)生成草稿Release后核对两个ISO、`SHA256SUMS`与`release.txt`（`GK3_ROM_TAG`、`GK3_BOOTIMG_SHA256`），补写说明并发布（不设为最新版本） |
