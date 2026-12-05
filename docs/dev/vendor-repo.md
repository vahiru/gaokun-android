# vendor仓库（`vendor/huawei/gaokun3`）

设备树只存放源码与配置，构建ROM所需的二进制文件放在vendor仓库[`android_vendor_huawei_gaokun3`](https://github.com/gaokun3-dev/android_vendor_huawei_gaokun3)中：固件、传感器配置、华为Histen音效引擎、麦克风阵列系数、降噪模型与人脸模型。它在crDroid源码树中位于`vendor/huawei/gaokun3`，由[`manifests/local_manifest_gaokun3.xml`](../../manifests/local_manifest_gaokun3.xml)按提交固定，`repo sync`时随其他项目一并同步。

做法沿用LineageOS的惯例：

- [`device/huawei/gaokun3/proprietary-files.txt`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/proprietary-files.txt)列出每个文件在设备上的安装路径，并固定其SHA-1。
- [`extract-files.py`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/extract-files.py)按该清单从gaokun3的构建中复制文件、核对SHA-1，并生成`gaokun3-vendor.mk`与`Android.bp`；`device.mk`继承`gaokun3-vendor.mk`，`BoardConfig.mk`引用`BoardConfigVendor.mk`。
- vendor仓库的内容全部由脚本生成，不要手动编辑。每次完整提取都会先清空该目录（以`.`开头的文件除外）。

各文件的原始来源见设备树中的说明：[`firmware/README.md`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/firmware/README.md)（固件与指纹TA）、[`hexagonrpcd-root/README.md`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/hexagonrpcd-root/README.md)（传感器配置）、[`effects/prebuilt/README.md`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/effects/prebuilt/README.md)（Histen音效引擎）、[`micarray/prebuilt/README.md`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/micarray/prebuilt/README.md)（麦克风阵列系数）、[`denoise/model/README.md`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/denoise/model/README.md)（降噪模型）、[`face/prebuilt/README.md`](https://github.com/gaokun3-dev/android_device_huawei_gaokun3/blob/lineage-24.0/face/prebuilt/README.md)（人脸模型）。

## 一、重新生成

在crDroid源码树的`device/huawei/gaokun3`目录中运行（脚本按当前目录找到`../../../tools/extract-utils`；`tools/extract-utils`与`prebuilts/extract-tools`已包含在crDroid的manifest中）：

```sh
cd device/huawei/gaokun3
./extract-files.py <OTA包或已解包目录的绝对路径>   # 不带参数时经adb从已连接的设备提取
```

脚本按`proprietary-files.txt`提取文件、核对SHA-1，并重新生成makefile。只修改了`proprietary-files.txt`的注释或文件顺序时，在同一目录运行`./setup-makefiles.py`即可，它只重新生成makefile。

## 二、更新或新增文件

1. 按上述说明取得新文件，放到vendor仓库`proprietary/`下的同一路径（例如`proprietary/vendor/firmware/...`）。
2. 在设备树的`proprietary-files.txt`中更新该文件的SHA-1；新增文件时添加一行。
3. 在`device/huawei/gaokun3`目录中运行`./setup-makefiles.py`重新生成makefile。
4. 在vendor仓库提交并推送；再在设备树仓库提交`proprietary-files.txt`与使用该文件的改动。最后在gaokun-android的同一个PR中，把`manifests/local_manifest_gaokun3.xml`里这两个项目的`revision`更新为对应的提交。
