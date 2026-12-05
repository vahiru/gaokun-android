# 专有固件准备说明（`device/huawei/gaokun3/firmware/`）

`.gitignore`忽略本目录下的专有固件二进制文件，仅保留本说明文档。在构建ROM前，请按以下任一方式将固件放入本目录。硬件固件路径总表见[`docs/dev/hardware.md`](../../../../docs/dev/hardware.md)。

## 一、从已安装Android或Linux的本机提取

若设备上已运行本项目的Android系统，可直接从`/vendor/firmware/`拉取：

```bash
mkdir -p /tmp/fw
adb pull /vendor/firmware /tmp/fw
cp -r /tmp/fw/firmware/* device/huawei/gaokun3/firmware/
```

注：拉取结果中`qcom/sc8280xp/SC8280XP-HUAWEI-GAOKUN3-tplg.bin`与`qcom/sc8280xp/HUAWEI/gaokun3/audioreach-tplg.bin`内容相同，`device.mk`会从后者自动安装至两个目标路径，可删除多余副本。

## 二、固件清单与来源

| 相对路径 | 用途 | 来源 |
|---|---|---|
| `qcom/a660_sqe.fw`<br>`qcom/a660_gmu.bin` | Adreno 690 GPU微码 | `linux-firmware` ≥ 20241210 |
| `qcom/sc8280xp/HUAWEI/gaokun3/qcdxkmsuc8280.mbn` | GPU受保护上下文切换（Zap Shader） | 华为Windows驱动包 |
| `qca/wcnhpbtfw21.tlv`<br>`qca/wcnhpnv21g.bin` | WCN6855蓝牙固件 | `linux-firmware` ≥ 20241210 |
| `ath11k/WCN6855/hw2.0/{amss,board-2,m3,regdb}.bin` | WCN6855 Wi-Fi固件（`board-2.bin`需补充板级数据名称，见下文） | `linux-firmware` ≥ 20241210 |
| `qcom/sc8280xp/HUAWEI/gaokun3/qcadsp8280.mbn`<br>`qccdsp8280.mbn`<br>`qcslpi8280.mbn` | ADSP / CDSP / SLPI远端处理器固件 | 华为Windows驱动包 |
| `qcom/sc8280xp/HUAWEI/gaokun3/audioreach-tplg.bin` | Audioreach声卡拓扑（构建前需运行`micarray/tplg-four-channel-capture.py`开启四声道采集上限，详见[`../micarray/README.md`](../micarray/README.md)） | `audioreach-topology` / 驱动包 |
| `qcom/sc8280xp/HUAWEI/gaokun3/qcvss8280.mbn` | Iris / Venus硬件视频编解码固件 | 华为Windows驱动包 |
| `qcom/sc8280xp/HUAWEI/gaokun3/{adspr,adspua,battmgr,cdspr}.jsn` | `pd-mapper`服务映射表 | 华为Windows驱动包 |

**蓝牙NVM文件里的地址**：`wcnhpnv21g.bin`带有一个缺省的设备地址，不同来源的文件里地址不同。内核只把它当作"未设置"的标志，实际使用的地址来自设备树（见[`docs/dev/android-bringup.md`](../../../../docs/dev/android-bringup.md)的蓝牙一节），因此不需要修改这个文件。

**Wi-Fi板级数据名称**：放入`board-2.bin`后，还需在仓库根目录运行：

```bash
python3 -I scripts/wifi/ath11k-board-alias.py device/huawei/gaokun3/firmware/ath11k/WCN6855/hw2.0/board-2.bin
```

设备树按`HW_GK3`选择Wi-Fi射频校准数据（`patches/kernel/dts/0025`），而`linux-firmware`只在`qmi-chip-id=2`下登记了这份数据，本机芯片上报的是18。脚本为`qmi-chip-id=18`补充一个指向同一份数据的名称，写入前校验数据的SHA-256，已包含该名称时不改动文件。缺少该名称时驱动会改用通用数据，信号减弱约22 dB，因此`device.mk`会使构建失败。从早于此改动的系统中拉取的`board-2.bin`同样需要运行此脚本。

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

两者都是专有二进制，不入库，但构建必需：缺失或哈希不符时[`fingerprint.mk`](../fingerprint/fingerprint.mk)直接报错。

- `fingerpr.mbn`：指纹可信应用（TA名`fingerprint`，单一secelf，3669575字节，sha256前缀`b081543c7b6ae4`），与上表`QcTreeExtOem8280.cab`中的相同。fpcmd驱动（`patches/kernel/fingerprint/0002`）通过`kernel_read_file_from_path(..., READING_FIRMWARE)`读取`/vendor/firmware/fingerpr.mbn`。
- `gaokun3-goodix-cfg.bin`：装Goodix GDIX5125的机器初始化时下发的传感器配置（类型14，224字节，sha256前缀`273537378e759cc1`），取自同一发布包`gfspi.cab`中的`gfspi.dll`。驱动（`patches/kernel/fingerprint/0003`）从`/vendor/firmware/gaokun3-goodix-cfg.bin`读取，只接受这一份，再按每台机器的OTP修补。

用第三节解出的`fingerpr.mbn`和`gfspi.dll`运行`python3 scripts/fingerprint/prepare-crdroid.py --ta <fingerpr.mbn> --gfspi <gfspi.dll>`，脚本核对TA哈希、从`gfspi.dll`导出模板，再把两者放到这里。不传`--ta`时TA改从私有交接包读取，不传`--gfspi`时读取仓库根目录的`gfspi.dll`。完整步骤见[指纹HAL说明](../fingerprint/README.md)。
