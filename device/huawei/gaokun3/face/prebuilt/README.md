# TFLite运行时预置目录（`face/prebuilt/`）

本目录只提交这份说明，二进制不入库，与[`denoise/prebuilt/`](../../denoise/prebuilt/README.md)的做法一致。

## 一、需要什么

| 文件 | 大小 | SHA-256 |
|---|---|---|
| `tensorflow-lite-2.16.1-classes.jar` | 28,212字节 | `009f796bd829c206f2a2f8cfe9412ba9e4ef6f9f01f8b74c87bc8d7b1d541bc8` |
| `libtensorflowlite_jni.so`（arm64-v8a） | 3,401,672字节 | `a4f950ebb6ddb191cfaf77a4c821b577c5a3200a02b3b338bfa68d00c7446623` |

第一个是编译期依赖（`org.tensorflow.lite.Interpreter`等类），由`Android.bp`里的
`java_import`引入；第二个是运行期加载的原生库，装到`/vendor/etc/facehal/lib/`。

## 二、来源

取自Maven Central的TensorFlow Lite Java运行时：

```text
https://repo1.maven.org/maven2/org/tensorflow/tensorflow-lite/2.16.1/tensorflow-lite-2.16.1.aar
```

AAR内路径为`classes.jar`与`jni/arm64-v8a/libtensorflowlite_jni.so`。许可为Apache License 2.0
（AAR内`LICENSE`）；版本固定为`2.16.1`，升级时同步更新上表的大小与SHA-256。

## 三、获取方式

```sh
sh scripts/fetch-facehal-tflite.sh
```

脚本下载AAR、解出两个文件、逐个校验SHA-256后再写入本目录；校验失败立即退出。

## 四、为什么不入库

第三方预编译二进制按校验值在构建前获取，避免在设备树里维护来源不明的副本。
构建前务必先跑一次脚本，否则Soong会因为缺文件而在编译期报错。
