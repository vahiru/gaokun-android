# 人脸模型（`face/model/`）

本目录存放HAL使用的两个TensorFlow Lite模型，均来自同一上游仓库，字节未经修改。

| 文件 | 大小 | SHA-256 |
|---|---|---|
| `MobileFaceNet.tflite` | 5,233,396字节 | `d8ba40c0127fb8ca9917e8fddc79bbbda063657bc92a496d34da0bc8a760443b` |
| `FaceAntiSpoofing.tflite` | 4,113,768字节 | `a980757d55e2835aff69f2fa9b04914e21d426dd8a43588c2982d50e8038ec02` |

## 一、来源

- 仓库：[`syaringan357/Android-MobileFaceNet-MTCNN-FaceAntiSpoofing`](https://github.com/syaringan357/Android-MobileFaceNet-MTCNN-FaceAntiSpoofing)，分支`master`，目录`app/src/main/assets/`。
- 许可：MIT，Copyright (c) 2019 syaringan357，全文见[`LICENSE-MIT`](LICENSE-MIT)。
- 文件取自该仓库`master`的`app/src/main/assets/`，字节未修改；校验值见上表。

## 二、模型规格

| 项目 | `MobileFaceNet.tflite` | `FaceAntiSpoofing.tflite` |
|---|---|---|
| 输入 | `[2,112,112,3]`，float32，`(v-127.5)/128` | `[1,256,256,3]`，float32，`v/255` |
| 输出 | `[2,192]`，张量名`embeddings`；取L2归一化后算余弦相似度 | 两个`[1,8]`，张量名`Identity`与`Identity_1`；分数为`Σ\|cls_i\|×mask_i` |
| 转换 | TOCO，描述字段`TOCO Converted.` | 同上，`min_runtime_version=1.14.0` |

`MobileFaceNet`在文件内是固定batch为2的成对输入，HAL把两路都填同一张图并取第0个输出。

## 三、上游权重的来历与限制

- `MobileFaceNet`：上游README说明权重取自[`sirius-ai/MobileFaceNet_TF`](https://github.com/sirius-ai/MobileFaceNet_TF)。该项目的README交代训练数据用insightface提供的数据集，并特别推荐`MS1M-refine-v2`（MS-Celeb-1M的清洗版）；训练代码为Apache-2.0，权重另受数据集许可约束。
- `FaceAntiSpoofing`：上游README写明由其本人按[`yaojieliu/CVPR2019-DeepTreeLearningForZeroShotFaceAntispoofing`](https://github.com/yaojieliu/CVPR2019-DeepTreeLearningForZeroShotFaceAntispoofing)训练，**只覆盖打印与重放两类攻击**，三维面具等其它攻击不在训练范围内。

## 四、许可说明

模型文件按上游MIT许可随本目录分发。上游没有说明训练数据集的许可，MS-Celeb-1M等数据集对再分发另有约束；本HAL的定位是设备自用的便利解锁，认证等级为Class 2。
