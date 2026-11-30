# 给AI Agent的Bug报告指南

> 本文面向**AI Agent**（见[CONTRIBUTING.md](CONTRIBUTING.md)“报告问题”）。如果你是用户，请将本文提供给你的Agent，由它按以下流程收集信息并整理报告，最后由你自己检查并提交。

你正在协助用户向**gaokun-android**（华为MateBook E Go上的Android 16/17 crDroid，运行于主线Linux内核）提交bug报告。报告应使维护者**无需反复追问**即可定位问题。请按以下顺序操作。

## 原则

* **仅陈述事实**：命令输出须原样粘贴，不得改写或截断看似“无关”的部分。如需补充你对原因的判断，请单独放在“其他补充”中并注明为推测。
* **不要在用户的设备上执行有风险的操作**：收集信息时仅使用下文列出的**只读**命令。禁止执行以下操作：重启或关机（除非用户自行决定）、恢复出厂设置、修改分区或EFI分区、写入`/dev/mem`、unbind/rebind驱动、`setenforce`、修改系统属性、安装或卸载应用。该设备无串口调试接口，系统无响应时只能长按电源键强制重启。
* **提交前由用户确认**：不要代替用户直接提交issue；应先将整理好的内容展示给用户，经用户确认后再提交。
* **隐私**：见下文“第5步”。

## 第0步：确认是否为已知问题

1. 阅读最新发版说明：<https://github.com/vahiru/gaokun-android/releases>（包含正式版与候选版）。
2. 阅读[docs/known-limitations.md](docs/known-limitations.md)（[中文](docs/known-limitations.zh-CN.md)）——长期限制与不支持的功能均列于此。
3. 在<https://github.com/vahiru/gaokun-android/issues>搜索现有issue，**包括已关闭的**。
4. 若已有相同问题的issue：直接在该issue下补充版本信息、复现情况和日志，不要另开新issue。

## 第1步：连接设备

* 按[FAQ“Setting up adb”](docs/FAQ.md#setting-up-adb)开启USB调试。**仅靠近电源键的USB-C接口支持USB调试**。也可使用无线调试（见FAQ同一节）。
* 需要root权限的命令使用`adb shell su -c '…'`。首次执行需由用户在ReSukiSU管理器中为**Shell**授予root权限。
* Android无法启动时：跳转至“第4步”中的“Android无法启动”。

## 第2步：收集版本与设备信息

```sh
adb shell 'getprop ro.build.date.utc; getprop ro.build.version.incremental; getprop ro.build.fingerprint; getprop ro.vendor.gaokun3.version; uname -a; getprop ro.boot.slot_suffix'
adb shell 'cat /sys/class/dmi/id/product_name /sys/class/dmi/id/product_sku /sys/class/dmi/id/bios_version'
```

* `ro.build.date.utc`（10位数字）为**构建时间戳**，可唯一标识所安装的版本；每份发版说明均会列出该值。
* 在1.0.0-rc.2与rc.3上，整个系统（包括`adb shell uname -a`和崩溃记录）都会报告伪装的`6.6.30-android15-…`版本号；自1.0.0-rc.4起仅应用进程读取到该伪装版本（见known-limitations第一节），`adb shell uname -a`已为真实版本。真实内核版本一律以`adb shell su -c 'dmesg | head -1'`为准；报告中请一并附上。
* 询问用户：当前版本的安装方式（Windows安装器 / Live安装器的具体模式 / 系统更新 / 其他方式），以及升级前的旧版本。

## 第3步：明确现象

* 实际现象与预期行为，各用一两句说明。
* 复现步骤：尽量从冷启动开始编号列出，应用名、设置项与命令均保持原文。
* 出现频率：每次 / 经常 / 偶发 / 长时间运行后 / 待机唤醒后。
* 出现问题的大致时间（以设备时钟为准），便于在日志中定位。

## 第4步：收集日志（按问题类型）

**所有问题均需收集：**

```sh
adb logcat -b all -d > logcat.txt          # 问题出现后尽快抓取
adb shell su -c dmesg > dmesg.txt          # 内核日志，需要root权限
```

**按问题类型补充收集：**

| 问题类型 | 补充收集内容 |
|---|---|
| 意外重启、死机后重启 | `1.0.0-rc.3`起发布构建默认关闭`efi_pstore`且热复位会清空内存，`/sys/fs/pstore`通常为空；记下重启时间、触发前操作和复现条件，并附上重启后的`logcat`与`dmesg`（如为`rc.2`及更早版本或调试时手动开启过`efi_pstore`，再运行`adb exec-out "su -c 'tar -C /sys/fs -cf - pstore'" > pstore.tar`） |
| 应用崩溃 / 闪退 | `adb logcat -b crash -d > crash.txt`；`adb shell su -c 'ls -t /data/tombstones/'`，提取最新记录：`adb exec-out "su -c 'cat /data/tombstones/<文件名>'" > tombstone.txt` |
| 卡死、声音或蓝牙无响应 | 看门狗保存的记录：`adb exec-out "su -c 'cd /data/vendor/gaokun3 && tar -cf - hangdump-*'" > hangdump.tar` |
| USB-C（连接电脑无法识别、接口无法工作） | 发布构建使用`adb logcat -b all -d -s gaokun3-usb`、`adb shell su -c 'dmesg \| grep -iE "ucsi\|typec\|dwc3\|gaokun"'`及`adb shell 'for p in /sys/class/typec/port*; do echo "$p data=$(cat $p/data_role) power=$(cat $p/power_role)"; done'`（若为开发构建，可额外在仓库中运行`bash scripts/usb/ucsi-snapshot.sh <adb序列号> "<外接设备>"`） |
| 游戏 / 应用画面、性能 | `adb shell getprop ro.hardware.vulkan`（若为`pastel`，说明正在使用软件渲染，性能数据无参考价值）；游戏内画质设置 |
| 触摸 / 手写笔 | `adb shell getevent -pl > getevent.txt` |
| Android无法启动 | 按[FAQ“The machine keeps restarting or hangs”](docs/FAQ.md#the-machine-keeps-restarting-or-hangs-what-can-i-do)：先等待系统自动退回上一版本，退回后按上方命令收集日志；仍无法启动时，明确是更新后还是全新安装后出现，以及启动停滞的位置 |
| 安装失败 | 使用*Install / boot failure*表单；写明安装方式、安装模式、系统镜像来源、安装器版本以及屏幕上的报错原文 |

`adb bugreport`可一次性收集完整日志，但包含大量个人信息。优先使用上述针对性命令；若用户希望附上bugreport，请先完成第5步。

## 第5步：隐私检查

公开上传前，从附件与正文中删除或脱敏以下信息，并告知用户已移除的内容：

* Wi-Fi网络名（SSID）、密码、IP地址以外的网络标识；
* 账号名、邮箱、手机号；
* 设备序列号（`ro.serialno`）、Android ID；
* 已安装应用列表中用户不愿公开的部分；
* 照片及文件名中的个人信息。

不确定的内容，请向用户确认。

## 第6步：选择表单并填写

在<https://github.com/vahiru/gaokun-android/issues/new/choose>选择对应表单：

| 表单 | 适用场景 |
|---|---|
| Bug report / 问题报告 | Android可正常启动，但某项功能异常 |
| Install / boot failure / 安装与启动问题 | 安装失败、无法启动、更新后无法启动 |
| Test report / 测试报告 | 在实机上测试了某项功能或配件（正常工作的结果也欢迎反馈） |
| Game & app compatibility / 游戏与应用兼容性 | 某个游戏或应用的兼容性、显示、性能问题 |
| Feature request / 功能建议 · Documentation / 文档问题 · Other / 其他 | 功能建议、文档问题、其他 |

* *Version / 版本*一栏粘贴第2步的输出；无adb时填写所安装的发布tag（例如`v1.0.0`），自行编译的填写"self-built"。
* 较长的日志作为**文件附件**上传，不要直接粘贴到正文；屏摄仅作补充，不能替代文本日志。
* 标题用一句话写明“在何种条件下、哪个模块出现了什么异常”。

## 第7步：交由用户确认

将整理完成的报告（标题、各栏内容、附件清单以及已移除的隐私信息）展示给用户，经用户确认后再提交。
