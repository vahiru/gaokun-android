# 人脸HAL（`face/`）

面向本仓crDroid 17.0（Android 17）的AIDL face V4服务（`android.hardware.biometrics.face.IFace/default`）：录入、认证、枚举、删除、取消和用户切换，每个用户可录入一张人脸。前置相机经cameraserver取帧，人脸检测、识别与活体判断的模型在CDSP的NPU（Hexagon v68 HTP）上运行，图像预处理、比对与模板存储在HAL里完成。

| 文件 | 内容 |
|---|---|
| `Service.cpp` | AIDL服务与会话：操作队列、录入与认证流程、令牌、锁定、预览 |
| `Engine.{h,cpp}` | 一帧的处理：检测（依次尝试四个旋转方向）、质量检查、对齐、特征、活体 |
| `Vision.{h,cpp}` | 与Android无关的图像处理：检测器输入与输出解码、5点对齐、活体取块、预览、姿态估计；主机测试见`test_vision.cpp` |
| `Npu.{h,cpp}` | 经QNN加载上下文模型并在HTP上推理，操作期间提高HTP性能档 |
| `Camera.{h,cpp}` | vendor版NDK相机：打开前摄，AImageReader输出640x480的YUV |
| `Store.{h,cpp}` | 每个用户的人脸库 |
| `face.mk` | 模型就位时编入HAL、模型与人脸特性 |
| [`prebuilt/`](prebuilt/README.md) | 四个模型（不入库）：来源、转换方法、精度 |

## 能力边界

服务向框架报告`STRONG`（Class 3），认证成功时签发HardwareAuthToken，可用于锁屏解锁、BiometricPrompt以及绑定生物识别的Keystore密钥。取舍与指纹HAL相同（[指纹HAL“能力边界”](../fingerprint/README.md#能力边界)）：本机的KeyMint与Gatekeeper本来就是软件实现，HAL在用户态签发令牌不会让密钥的保护比PIN更弱。

活体判断使用单目RGB图像，能拒绝手机屏幕上显示的照片（见[`prebuilt/README.md`](prebuilt/README.md)第四节），纸质照片与面具尚未实测；没有红外或深度信息，不能与带结构光的手机人脸解锁相比。人脸库没有TEE保护，有root权限即可读写。

`TARGET_FACE_UNLOCK_SUPPORTED`不得开启：crDroid的FaceUnlock会另外注册一个人脸传感器（见`lineage_gaokun3.mk`）。

## 认证

一次认证最多4秒。每一帧依次：

1. **检测**：从上次找到人脸的方向开始，依次将帧旋转0、90、180、270度送入SCRFD-10G，取分数不低于0.6的最大人脸，并且只接受在该方向上正立的人脸（两眼连线倾斜不超过45度、嘴在两眼下方）：SCRFD对侧转90度或倒置的人脸也常给出0.6以上的分数。横屏、竖屏与倒置都能识别，不依赖方向传感器。
2. **质量检查**：两眼间距28–220像素（640x480画面），脸部平均亮度25–235，偏转、俯仰、侧倾在限度内。不合格时向框架报告相应的`AcquiredInfo`（光线不足、请正视等）。
3. **识别**：按ArcFace的5点模板对齐到112x112，ArcFace R50输出512维特征，与该用户录入及学到的特征逐个比较余弦相似度，取最大值。
4. **活体**：两个MiniFASNet分别以人脸框放大2.7倍与4.0倍取块，两者softmax的“真人”概率取平均。

相似度不低于0.45且活体概率不低于0.7的帧累计达到2帧时认证通过。活体门槛高于Silent-Face-Anti-Spoofing原仓库的判定（0.5，即真人类在三类中最大）：本机前摄拍摄手机屏幕上的本人照片时，活体概率最高约0.49，室内光线下的真人不低于0.88。0.45低于量化后的R50在LFW全集上误识率`1e-6`对应的阈值（约0.47），本机前摄拍到的同一人正脸通常在0.6以上。4秒内看到过合格的人脸却未通过才计一次失败；始终没有合格人脸时只报告超时。看到过合格的人脸、在通过之前被取消（例如熄屏）时同样计一次失败，否则反复唤醒、熄屏就能不受锁定限制地一直尝试。

认证通过时，若本次判为真人的帧中最相似的一帧相似度不低于0.60、且与已学到的特征都不过于相似（余弦不超过0.97），该帧的特征补充进模板，最多保留10个，旧的先替换，使模板适应发型、光照的变化。

锁定与指纹HAL相同（`biometrics/Auth.{h,cpp}`）：失败计数持久化，每5次失败锁定30秒，20次永久锁定。PIN验证后解除；按AIDL的要求，任何真实且较新的令牌都可解除锁定，框架在指纹等Class 3生物识别认证成功后也会这样解除人脸的锁定。用户的SID只取自PIN令牌，失败次数为0且SID不变时不重写人脸库。达到锁定次数的那次失败只报告锁定：锁定回调与认证失败回调都会结束本次认证，只能发出其中一个。被取消的认证达到锁定次数时只报告取消，锁定在下一次认证开始时报告。失败次数无法写入（例如存储已满）时仍记在内存中，锁定照常生效。

本HAL不支持可选功能（需要注视等）：`getFeatures`返回空列表，`setFeature`报告`UNABLE_TO_PROCESS`。

## 录入

录入页（Settings的`FaceEnrollEnrolling`）将预览窗口随`enrollWithOptions`交给HAL（`halControlsPreview`，Settings覆盖层`config_face_enroll_hal_owns_camera`）。HAL把转正、左右镜像后的画面中央正方形画入480x480的窗口（`face_preview_width/height`）。

用户按引导缓慢转动头部。合格的帧按姿态分入正面、左、右、上、下五格，每格2帧：

- 正面先采，正面样本的俯仰作为其余各格的基准。偏转达到0.12（鼻尖偏离两眼中点的距离与两眼间距之比）计为左或右；俯仰与基准相差0.25以上计为上或下。
- 样本须与第一个样本是同一个人（余弦不低于0.35），且与已采样本不过于相似（不超过0.97），两次采样至少间隔150毫秒。
- 五格采满立即结束；正面与左右三格采满后，上下两格如6秒内没有新样本也结束。录入最长60秒，到期时正面与左右三格已采满的也算完成。

合格的帧用不上超过1秒时，HAL提示下一个要采的方向，提示持续期间每300毫秒重发一次（录入页每条提示只显示约1.8秒，显示期间收到的提示会被丢弃）。方向提示以`AcquiredInfo::VENDOR`发出，文字在框架覆盖层的`face_acquired_vendor`数组中（`overlay/frameworks/base/core/res/res/values*/face_strings.xml`，下标与`Service.cpp`中的`VendorHint`一致）。左右指用户自己的左右，与镜像预览中的方向一致。

## 令牌

认证令牌的HMAC密钥与指纹HAL一样，由本机ISharedSecret各参与方的协商参数推导，签发与校验共用`biometrics/`（[指纹HAL“令牌”](../fingerprint/README.md#令牌)）。录入要求本HAL生成、仍在有效期内的challenge，以及Gatekeeper为它签发、MAC校验通过的PIN令牌。

## 人脸库

`/data/vendor_de/<用户>/facedata/gaokun3-face.db`（目录由vold建立），整个文件原子替换，末尾带SHA-256。内容为模型标识（`Engine.h`中的`kModelId`）、authenticatorId、用户SID、失败计数，以及每张脸录入时的特征、学到的特征和录入时对齐后的人脸图（10张112x112 RGB）。

库中的模型标识与当前模型不同时，特征作废：HAL在下一次认证前用保存的人脸图重新计算录入特征，学到的特征丢弃，用户无须重新录入。在那之前的写回（例如PIN解锁后框架调用`resetLockout`）仍保留原模型的标识，库不会因此失去待重算的状态。主机测试`test_store.cpp`覆盖这一流程。

## 运行环境

- **进程**：`vendor.face-gaokun3`，用户system，开机启动并常驻（`face-gaokun3.rc`）。先注册服务，再在后台加载模型，约0.2秒；加载失败时每次操作前重试。
- **NPU**：与降噪服务共用QNN运行库（QAIRT 2.43）、自编的`libcdsprpc`与CDSP外壳（[`../denoise/`](../denoise/README.md)）。QNN不认识本机的soc_id，由`denoise/service/socid_override.c`在本进程内作答。推理失败时（例如CDSP重启后原有会话失效）当前操作以`HW_UNAVAILABLE`结束，下一次操作前重新加载模型；活体推理失败的帧不会只凭相似度被接受。
- **相机**：经cameraserver的vendor接口打开前摄，不直接访问相机设备节点；其他应用占用前摄时报告`HW_UNAVAILABLE`。
- **SELinux**：平台定义的`hal_face_default`域，设备侧规则见[`../sepolicy/hal_face_gaokun3.te`](../sepolicy/hal_face_gaokun3.te)。
- **传感器属性**：sensorId 4（指纹为0），`RGB`，不支持接触检测（`supportsDetectInteraction`）。

## 验证

- **主机**：`c++ -std=c++17 Vision.cpp test_vision.cpp && ./a.out`（图像处理，含四个旋转方向的一致性）；在ROM树中`m gaokun3-face-vision-test gaokun3-face-store-test`（后者为人脸库）。
- **实机**：`logcat -s android.hardware.biometrics.face-service.gaokun3`。每次认证结束时记录可用帧数、最高相似度、达标帧的活体概率范围与被判为非真人的帧数；录入时记录每个样本的姿态格与偏转、俯仰。

已知限制：光线较暗时会较长时间提示光线不足；纸质照片、口罩、墨镜尚未实测。
