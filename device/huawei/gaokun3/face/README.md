# 人脸HAL（`face/`）

本机没有红外相机，也没有厂商Face HAL。这里用前置RGB相机加两个TensorFlow Lite模型，
实现`android.hardware.biometrics.face.IFace`，为锁屏提供人脸解锁。

- 认证等级：Class 2（WEAK）。可用于锁屏解锁，不能用于应用内`BiometricPrompt`，
  也不能绑定密钥。
- 跨层架构与取舍见[`docs/dev/face.md`](../../../../docs/dev/face.md)。

## 文件

| 路径 | 内容 |
|---|---|
| `java/com/gaokun3/face/` | HAL实现：`Main`入口、`Hal`/`Session`接口实现、`FaceEngine`识别流程、`CameraSource`取帧、`Embedder`与`AntiSpoof`模型、`Store`模板 |
| `model/` | 两个模型与许可，来源见`model/README.md` |
| `prebuilt/` | TFLite原生库与Java类的取件说明，二进制不入库 |
| `permissions/` | 让框架认为本机有Face硬件的feature声明 |
| `face-gaokun3.rc` | init服务：`app_process`加载`/vendor/framework/gaokun3-facehal.jar` |
| `face-gaokun3.xml` | VINTF片段：`IFace/default`，版本1 |
| `face.mk` | `PRODUCT_PACKAGES`与feature文件，由`device.mk`引入 |

## 运行路径

| 路径 | 内容 | 来源 |
|---|---|---|
| `/vendor/framework/gaokun3-facehal.jar` | HAL的dex | `java_library`（`installable`+`vendor`） |
| `/vendor/etc/facehal/models/` | 两个模型 | `prebuilt_etc`，随源码入库 |
| `/vendor/etc/facehal/lib/libtensorflowlite_jni.so` | TFLite原生库 | `prebuilt_etc`，构建前取回 |
| `/data/vendor/gaokun3/facehal/` | 模板与日志 | init在post-fs-data创建 |

服务以`user system`运行，`seclabel`固定为`hal_face_default`；进程内自己重试注册
`IFace/default`，不要在init里加`onrestart`。

## 验证

```sh
# 服务是否注册成功（应有IFace/default）
service list | grep biometrics.face
# HAL日志，tag为FaceHal
logcat -s FaceHal
# 录入后再认证一次，正常为1秒左右放行；拿照片对着相机应被活体判定拦下
```

模板落在`/data/vendor/gaokun3/facehal/templates/`：`user0.properties`记录录入ID，
`vec<N>.bin`是4字节长度加192个float的特征，不含任何图像。

## 尚未验证

整树构建、SELinux规则（首次开机需按avc补）、录入页的实时预览（当前不实现预览，
录入时界面没有画面）、多用户切换与删除用户后的模板清理。
