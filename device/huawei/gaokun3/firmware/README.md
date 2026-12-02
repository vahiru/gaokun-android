# 专有固件来源（`device/huawei/gaokun3/firmware/`）

本目录只保留本说明。下列固件由vendor仓库[`android_vendor_huawei_gaokun3`](https://github.com/gaokun3-dev/android_vendor_huawei_gaokun3)安装（在crDroid源码树中位于`vendor/huawei/gaokun3`，清单与SHA-1校验值见[`../proprietary-files.txt`](../proprietary-files.txt)），构建前无需手动放置。本文记录各文件的原始来源；更新或新增文件的步骤见[`docs/dev/vendor-repo.md`](../../../../docs/dev/vendor-repo.md)。硬件固件路径总表见[`docs/dev/hardware.md`](../../../../docs/dev/hardware.md)。

## 一、从运行本项目系统的设备提取

设备上已运行本项目的Android系统时，在crDroid源码树的`device/huawei/gaokun3`目录中运行`./extract-files.py`（不带参数），即可经adb重新生成vendor仓库并核对全部校验值。传入OTA包或已解包目录的绝对路径时，从中提取。

## 二、固件清单与来源

| 相对路径 | 用途 | 来源 |
|---|---|---|
| `qcom/a660_sqe.fw`<br>`qcom/a660_gmu.bin` | Adreno 690 GPU微码 | `linux-firmware` ≥ 20241210 |
| `qcom/sc8280xp/HUAWEI/gaokun3/qcdxkmsuc8280.mbn` | GPU受保护上下文切换（Zap Shader） | 华为Windows驱动包 |
| `qca/wcnhpbtfw21.tlv`<br>`qca/wcnhpnv21g.bin` | WCN6855蓝牙固件 | `linux-firmware` ≥ 20241210 |
| `ath11k/WCN6855/hw2.0/{amss,board-2,m3,regdb}.bin` | WCN6855 Wi-Fi固件（`board-2.bin`需补充板级数据名称，见下文） | `linux-firmware` ≥ 20241210 |
| `qcom/sc8280xp/HUAWEI/gaokun3/qcadsp8280.mbn`<br>`qccdsp8280.mbn`<br>`qcslpi8280.mbn` | ADSP / CDSP / SLPI远端处理器固件 | 华为Windows驱动包 |
| `qcom/sc8280xp/HUAWEI/gaokun3/audioreach-tplg.bin` | Audioreach声卡拓扑（vendor仓库中的文件已用`micarray/tplg-four-channel-capture.py`开启四声道采集上限，详见[`../micarray/README.md`](../micarray/README.md)） | `audioreach-topology` / 驱动包 |
| `qcom/sc8280xp/HUAWEI/gaokun3/qcvss8280.mbn` | Iris / Venus硬件视频编解码固件 | 华为Windows驱动包 |
| `qcom/sc8280xp/HUAWEI/gaokun3/{adspr,adspua,battmgr,cdspr}.jsn` | `pd-mapper`服务映射表 | 华为Windows驱动包 |

**Wi-Fi板级数据名称**：从`linux-firmware`更新`board-2.bin`后，还需在crDroid源码树根目录对vendor仓库中的文件运行（再按[`docs/dev/vendor-repo.md`](../../../../docs/dev/vendor-repo.md)更新其校验值）：

```bash
python3 -I <本仓库>/scripts/wifi/ath11k-board-alias.py vendor/huawei/gaokun3/proprietary/vendor/firmware/ath11k/WCN6855/hw2.0/board-2.bin
```

设备树按`HW_GK3`选择Wi-Fi射频校准数据（`linux-patches:patches/dts/0027`），而`linux-firmware`只在`qmi-chip-id=2`下登记了这份数据，本机芯片上报的是18。脚本为`qmi-chip-id=18`补充一个指向同一份数据的名称，写入前校验数据的SHA-256，已包含该名称时不改动文件。缺少该名称时驱动会改用通用数据，信号减弱约22 dB，因此`device.mk`会使构建失败。vendor仓库中的`board-2.bin`已包含该名称。

## 三、从公开Windows驱动归档提取（无需保留Windows分区）

可从`matebook-e-go/uup-drivers-sc8280xp`发布包提取所有板级专有固件：

```bash
curl -LO https://github.com/matebook-e-go/uup-drivers-sc8280xp/releases/download/200.0.10.0/200.0.10.0.zip
unzip -o 200.0.10.0.zip 'qc*.cab' 'Qc*.cab' 'gfspi.cab'
# 使用cabextract（Linux）或expand.exe（Windows）解包对应.cab文件
```

| 所需文件 | 所在cab包 |
|---|---|
| `qcslpi8280.mbn`、`RSCS.bin` | `qcsubsys_ext_scss8280.cab` |
| `qcadsp8280.mbn` | `qcsubsys_ext_adsp8280.cab` |
| `qccdsp8280.mbn` | `qcsubsys_ext_cdsp8280.cab` |
| 传感器配置JSON、`sns_reg_config`、`socinfo` | `qcSensorsConfigQrd8280.cab` |
| 指纹可信应用`fingerpr.mbn`（详见[`docs/dev/fingerprint-driver-design.md`](../../../../docs/dev/fingerprint-driver-design.md)） | `QcTreeExtOem8280.cab` |
| `gfspi.dll`（用于导出Goodix配置模板，见第四节） | `gfspi.cab` |

第二节表中其余源自华为Windows驱动包的固件（`qcdxkmsuc8280.mbn`、`qcvss8280.mbn`及`{adspr,adspua,battmgr,cdspr}.jsn`）同样位于`200.0.10.0.zip`内的对应高通cab归档中。

## 四、指纹TA与Goodix配置模板

两者都是专有二进制，由vendor仓库提供，构建必需：缺失或哈希不符时[`fingerprint.mk`](../fingerprint/fingerprint.mk)直接报错。

- `fingerpr.mbn`：指纹可信应用（TA名`fingerprint`，单一secelf，3669575字节，sha256前缀`b081543c7b6ae4`），与上表`QcTreeExtOem8280.cab`中的相同。fpcmd驱动（`linux-patches:patches/fingerprint/0002`）通过`kernel_read_file_from_path(..., READING_FIRMWARE)`读取`/vendor/firmware/fingerpr.mbn`。
- `gaokun3-goodix-cfg.bin`：装Goodix GDIX5125的机器初始化时下发的传感器配置（类型14，224字节，sha256前缀`273537378e759cc1`），取自同一发布包`gfspi.cab`中的`gfspi.dll`。驱动（`linux-patches:patches/fingerprint/0003`）从`/vendor/firmware/gaokun3-goodix-cfg.bin`读取，只接受这一份，再按每台机器的OTP修补。

更新vendor仓库中的这两个文件时，用第三节解出的`fingerpr.mbn`和`gfspi.dll`运行`python3 scripts/fingerprint/prepare-crdroid.py --ta <fingerpr.mbn> --gfspi <gfspi.dll> --firmware-dir <vendor/huawei/gaokun3>/proprietary/vendor/firmware`：脚本核对TA哈希、从`gfspi.dll`导出模板，再写入该目录。不传`--ta`时TA改从私有交接包读取，不传`--gfspi`时读取仓库根目录的`gfspi.dll`。完整步骤见[指纹HAL说明](../fingerprint/README.md)。
