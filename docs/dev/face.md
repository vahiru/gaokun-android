# 人脸解锁（软件Face HAL）

本机前置相机是RGB模组，没有红外或结构光，也没有厂商提供的Face HAL。crDroid的框架侧
组件（`FaceEnroll`、`FaceService`、`BiometricService`）是齐的，缺的只有服务端，因此这里
用前置相机加两个TensorFlow Lite模型实现`android.hardware.biometrics.face.IFace`。

定位是“方便解锁”，不是安全认证：认证等级Class 2（WEAK），详见第七节。

## 一、进程与接口

HAL跑在`app_process`里，由init拉起（`face-gaokun3.rc`），加载`/vendor/framework/facehal.jar`。
选择Java而不是native的原因：相机走框架的Camera2，模型走TensorFlow Lite的Java接口，
两条路在Java侧都是现成的；换成C++要自己写相机客户端与JNI胶水，收益不足以抵消成本。
jar装在`/vendor/framework/gaokun3-facehal.jar`，模型与原生库在`/vendor/etc/facehal`，
模板与日志在`/data/vendor/gaokun3/facehal`。

接口形状是`IFace`的当前版本：`getSensorProps()`返回一个RGB、`SensorStrength.WEAK`、
`maxEnrollmentsPerUser`为5的传感器；`createSession(sensorId, userId, cb)`返回`ISession`。

### 接口版本

`Hal.getInterfaceVersion()`返回1，`getInterfaceHash()`返回V1的hash，而VINTF片段也按1声明。

这是实测结果倒推出来的取值：报当前版本时`FaceService`在初始化阶段就放弃这个HAL，报1时
认证与录入都正常。框架按transaction号分发调用，`getSensorProps`/`createSession`照常被调用，
版本号只影响可选的特性判断。**没有逐行追过`FaceService`的分支**，这个取值属于取巧，随
crDroid升级必须复测；若某次升级后人脸消失，先查这里。

## 二、一次认证的路径

1. 亮屏后`BiometricService`经`FaceService`创建会话（`sensorId=4`）。
2. `ISession.authenticate(operationId)`进入`FaceEngine`的主循环。
3. `CameraSource`打开前置相机：1280×960、JPEG。
4. 在320像素宽的小图上做检测，把人脸框映射回原图后裁切（`half=2.2`，`cy=0.2`）。
5. 裁切图缩到112×112送`MobileFaceNet`，得到192维特征，L2归一化后与模板算余弦相似度。
6. 同一张裁切图缩到256×256送`FaceAntiSpoofing`，得到spoof分数。
7. 判定：相似度≥0.62且spoof≤0.45，连续2帧即`onAuthSuccess`；6秒超时后，只有可信帧里
   spoof≥0.75占多数才`onAuthFailed`。
8. 采信条件：人脸框至少160像素、平均亮度至少45。不满足时只看相似度，不看活体分数，
   避免暗光下把本人拒掉。

## 三、相机

- **独占**：`config_face_enroll_hal_owns_camera`由RRO设为`true`（`rro/Gaokun3FaceEnrollOverlay`）。
  为`false`时Settings会先开前摄做预览，HAL再开得到`CAMERA_DISCONNECTED`；而且Settings按
  “填满”缩放，预览画面横向被压扁。
- **采集与处理解耦**：采集回调只把最新一帧放进槽位，工作线程取最新帧处理，识别慢不会
  堵住相机。
- **只取JPEG**：本机相机HAL的JPEG由`libjpeg-turbo`编码（见[`camera.md`](camera.md)），
  取一帧就能结束会话并释放相机。

## 四、识别与活体

| 项目 | 取值 | 依据 |
|---|---|---|
| 相似度阈值 | 0.62（余弦） | 同一人实测0.85以上，不同人0.3以下，取中间偏低处 |
| 活体阈值 | spoof≤0.45且连续2帧 | 真人spoof约0.008，屏幕照片约0.99 |
| 超时 | 6秒 | 与Settings录入页的引导节奏一致 |
| 亮度归一化 | 均值拉到110，增益上限3倍 | 暗光下模型会把真人判成假脸 |

活体模型只覆盖打印与重放两类攻击（模型来源与限制见[`face/model/README.md`](../../device/huawei/gaokun3/face/model/README.md)），
三维面具不在训练范围内。

## 五、模板

- 位置：`/data/vendor/gaokun3/facehal/templates/`，所有用户共用同一个目录。
  删除Android用户不会清理对应模板，需要手动删除，这一点与fingerprint的`/data/vendor_de`不同。
- 内容：`user<N>.properties`记录录入ID，`vec<N>.bin`是4字节长度加192个float的特征，
  不含任何图像。
- 删除：`removeEnrollments`与`resetLockout`按框架调用实现；模板被删后需重新录入。

## 六、日志

只写自己的`facehal.log`与logcat，tag为`FaceHal`，内容为传感器props、会话创建、相似度与
活体分数、判定结果，不写图像。

## 七、等级与限制

- Class 2（WEAK）：`getSensorProps`里明确声明，框架据此把它算作弱生物识别。
- 没有HAT，不能用于应用内`BiometricPrompt`，也不能参与密钥绑定。
- 建议保留指纹或密码作为强认证手段。
- 相机被遮挡、侧脸、戴口罩时无法识别，属于预期。

## 八、构建与验证

```sh
# 取回TFLite运行时（不入库），校验SHA-256后落到face/prebuilt/
sh scripts/fetch-facehal-tflite.sh

# 服务注册
service list | grep biometrics.face
# HAL日志
logcat -s FaceHal
```

实测（单人、内部构建，尚未在整树构建的镜像上复测）：

| 场景 | 结果 |
|---|---|
| 本人正视 | 约1秒放行 |
| 手机屏幕上的本人照片 | 拒绝 |
| 纸质打印照片 | 拒绝 |
| 室内暗光 | 放行，未出现误拒 |
| 侧脸、戴口罩 | 不识别，超时 |

样本量只有一名用户、几十次认证，没有统计误受率与误拒率。

## 九、尚未验证

- 整树内构建（`Android.bp`的模块名与`prebuilt_etc`写法按现有HAL类推，未编译过）。
- SELinux规则：`sepolicy/hal_face_default.te`是按`hal_camera_default`与fingerprint的写法
  推的，首次开机会有avc要按dmesg补。
- 录入页的实时预览：当前不实现，HAL只负责取帧识别。
- 多用户切换与删除用户后的模板清理。
- 接口版本取值随crDroid升级的复测（见第一节末尾）。
- 录入页的实时预览：`config_face_enroll_hal_owns_camera`为true后Settings不再自己开相机，
  而HAL声明`halControlsPreview=false`且不绘制预览，因此录入过程中界面没有画面。
