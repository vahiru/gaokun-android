# 人脸HAL模型（`face/prebuilt/`）

本目录仅将本说明文件纳入Git版本控制。[人脸HAL](../README.md)运行所需的四个QNN上下文模型（面向CDSP HTP，Hexagon v68）放置于本目录：

| 文件 | 用途 | 字节大小 | SHA-256 |
|---|---|---|---|
| `scrfd_10g_320_a8w8_v68.bin` | 人脸检测与5点关键点（SCRFD-10G，输入320x320） | `5,120,000` | `e064dac5730cde9c88d151df7805485b07f000d7c956e8ac8128bceed5e39b97` |
| `w600k_r50_a8w8_v68.bin` | 人脸识别，512维特征（ArcFace ResNet-50，WebFace600K训练） | `43,978,752` | `85788477465d8fa6a2556f49b1f2ef995bdcfacfa43ee0890de121047dd9de5e` |
| `minifas_v2_27_a16w8_v68.bin` | 活体判断（MiniFASNetV2，以人脸框放大2.7倍取块） | `1,269,760` | `3f994350c2ede5d91abc060fb13fcc4d94fe57156d6e83c7af971a98c52a5ec0` |
| `minifas_v1se_40_a16w8_v68.bin` | 活体判断（MiniFASNetV1SE，以人脸框放大4.0倍取块） | `1,253,376` | `8806bfe816d16633c58a13e014a4b8b9234a4fbce8399d68c42eb24d28b1f3f7` |

[`../face.mk`](../face.mk)根据本目录的内容决定是否编入人脸功能：

- **四个文件全部就位且哈希相符**：安装至`/vendor/etc/gaokun3-face/`，并编入人脸HAL与`android.hardware.biometrics.face`特性。
- **一个都没有**：不编入人脸HAL与人脸特性，镜像照常构建，设置中不出现人脸解锁。
- **只有一部分，或哈希不符**：构建报错终止。

模型随构建用的预置文件提供；[`scripts/sync-device-tree.sh`](../../../../../scripts/sync-device-tree.sh)在同步设备树前核对本目录（如需在无模型时构建，可设置`GK3_ALLOW_NO_FACE=1`）。

## 一、不纳入版本控制的原因

四个模型合计约52 MB（压缩后约39 MB），其中识别模型约44 MB，纳入版本库会使仓库体积成倍增长，且每次更换模型都会再增加相近的体积。检测与识别模型由InsightFace发布的预训练权重转换而来，这些权重仅限非商业研究用途。模型随构建用的预置文件提供，如需获取请联系维护者。

## 二、来源

| 模型 | 来源 | 许可 |
|---|---|---|
| SCRFD-10G | InsightFace模型包`buffalo_l`中的`det_10g.onnx`（SHA-256 `5838f7fe053675b1c7a08b633df49e7af5495cee0493c7dcf6697200b85b5b91`） | 仅限非商业研究用途 |
| ArcFace R50 | 同一模型包中的`w600k_r50.onnx`（SHA-256 `4c06341c33c2ca1f86781dab0e829f88ad5b64be9fba56e56bc9ebdefc619e43`） | 仅限非商业研究用途 |
| MiniFASNetV2 / V1SE | [minivision-ai/Silent-Face-Anti-Spoofing](https://github.com/minivision-ai/Silent-Face-Anti-Spoofing)提交`b6d5f04a`中的`2.7_80x80_MiniFASNetV2.pth`（SHA-256 `a5eb02e1843f19b5386b953cc4c9f011c3f985d0ee2bb9819eea9a142099bec0`）与`4_0_0_80x80_MiniFASNetV1SE.pth`（SHA-256 `84ee1d37d96894d5e82de5a57df044ef80a58be2b218b5ed7cdfd875ec2f5990`） | Apache-2.0 |

## 三、转换方法

1. **静态ONNX**：检测模型经onnxsim固定为`1x3x320x320`输入（简化后须手工更正声明的输出形状）；MiniFASNet由PyTorch权重导出（旧版TorchScript导出器，opset 13，输出未经softmax的3类logits）；识别模型直接使用原始ONNX。
2. **量化**：QAIRT `2.43.0.260128`（与降噪服务相同，见[`../../denoise/prebuilt/README.md`](../../denoise/prebuilt/README.md)）的`qnn-onnx-converter`，8位逐通道权重、32位偏置；检测与识别为8位激活（`a8w8`），活体为16位激活（`a16w8`，8位激活下与浮点的判断一致率仅97%）。输入、输出布局保持原模型不变。
3. **校准数据**：LFW中300个身份的图像，与评估用的身份不重叠。检测模型使用信箱式缩放至320x320的整幅图像（其中三分之一额外加边，使人脸更小）；识别模型使用5点对齐后的112x112人脸；活体模型使用按原仓库方法取块的80x80图像。预处理与HAL一致（[`../Vision.cpp`](../Vision.cpp)）：检测为RGB、`(x-127.5)/128`，识别为RGB、`(x-127.5)/127.5`，活体为BGR、`0~255`。
4. **上下文二进制**：`qnn-context-binary-generator`，SoC Model `30`（SM8350，与SC8280XP同为Hexagon v68），unsigned PD。

更换QAIRT版本时须使用对应版本的工具链重新生成全部模型，更新[`../face.mk`](../face.mk)与本文件中的SHA-256，并同步更新[`../Engine.h`](../Engine.h)中的`kModelId`。`kModelId`变化后，库中已有的特征作废：HAL在下一次认证时用录入时保存的对齐人脸重新计算特征，用户无须重新录入；认证时学到的特征随之丢弃。识别模型的输入（ArcFace的5点对齐、112x112）如有变化，保存的人脸图不再适用，须让用户重新录入。

## 四、精度与性能

- **识别**：浮点R50在LFW全部13,233张图像（约4,170万个冒认对）上的验证准确率为99.82%，FAR为`1e-4 / 1e-5 / 1e-6`时TAR为`99.94 / 99.91 / 99.39%`。量化后在3,000张图像的测试子集上（x86 HTP模拟器），FAR为`1e-4 / 1e-5`时TAR为`99.78 / 99.66%`，同一子集上浮点为`99.79 / 99.67%`。
- **检测**：200幅测试图像，量化与浮点相比无漏检、无多检，关键点最大误差平均为两眼间距的1.0%。
- **活体**：LFW中200张真人照片上（与校准用的身份不重叠），`a16w8`与浮点的融合判断200/200一致。本机前置相机实测：真人画面的真人概率均不低于0.999（57/57帧）；手机屏幕显示的本人照片与已录入人脸的相似度约0.89，正对相机时真人概率均不高于0.009（60/60帧）；改变照片的角度与距离后最高约0.49，因此HAL的判定门槛为0.7（见[`../README.md`](../README.md)）。纸质打印照片尚未实测。
- **本机NPU**：`a8w8`上下文的实机输出与x86 HTP模拟器逐位一致。单次推理（burst性能档）检测约1.4 ms、识别约2.8 ms；含活体判断在内，一帧的完整处理约14 ms。
