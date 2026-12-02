# 麦克风阵列校准系数来源（`micarray/prebuilt/`）

本目录只保留本说明。内置四麦采集、顶部三麦固定波束成形所需的校准系数文件`hdrec_bf_data.bin`由vendor仓库[`android_vendor_huawei_gaokun3`](https://github.com/gaokun3-dev/android_vendor_huawei_gaokun3)安装至`/vendor/etc/micarray/hdrec_bf_data.bin`（清单与校验值见[`../../proprietary-files.txt`](../../proprietary-files.txt)）；更新或新增文件的步骤见[`docs/dev/vendor-repo.md`](../../../../../docs/dev/vendor-repo.md)。系数文件无法打开时，运行期`libgaokunmicarray`在日志中记录`weights: /vendor/etc/micarray/hdrec_bf_data.bin: cannot open: ... -- array off`，并自动旁路阵列处理，保持原始双声道采集行为。

## 一、来源

`hdrec_bf_data.bin`提取自华为官方Windows录音音效驱动（`HWVEAPO`），属厂商专有标定数据。

## 二、提取方法与校验信息

可从与[`../../firmware/README.md`](../../firmware/README.md)相同的公开驱动归档中提取：

```bash
curl -LO https://github.com/matebook-e-go/uup-drivers-sc8280xp/releases/download/200.0.10.0/200.0.10.0.zip
unzip -j 200.0.10.0.zip '*HWVEAPO.cab'
cabextract -F hdrec_bf_data.bin HWVEAPO.cab     # cab尾部含约9.8 KB数字签名数据，提示额外字节属正常现象
```

| 文件 | 字节大小 | SHA-256 |
|---|---|---|
| `HWVEAPO.cab` | `2,460,732` | `f16481286a8f243c9a8ba1a6563420a73814efb678b8f0921a791c09f31da485` |
| `hdrec_bf_data.bin` | `347,592` | `34a5fb58b694703c1db7b70f01b2cc56fc5283109ca9d3be4b8d6207a77e1654` |

`libgaokunmicarray`在运行期加载该文件时还会校验文件总长度及末尾的两个32位校验字（以`0x55555555`为初值依次异或前`86,896`个32位字，末尾两个32位字均须等于该校验值），校验不通过时自动拒绝加载并在日志中输出原因。
