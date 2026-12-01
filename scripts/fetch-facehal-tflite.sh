#!/bin/sh
# 取回TensorFlow Lite 2.16.1的Java类与arm64-v8a原生库，校验SHA-256后放到face/prebuilt/。
# 这两个文件不随源码入库，理由见face/prebuilt/README.md。
set -eu

AAR_URL="https://repo1.maven.org/maven2/org/tensorflow/tensorflow-lite/2.16.1/tensorflow-lite-2.16.1.aar"
AAR_SHA256="34b065817e294e7dd3569504e8b9454938ceae453b6a459da54d5f6e45d3c94e"
CLASSES_SHA256="009f796bd829c206f2a2f8cfe9412ba9e4ef6f9f01f8b74c87bc8d7b1d541bc8"
SO_SHA256="a4f950ebb6ddb191cfaf77a4c821b577c5a3200a02b3b338bfa68d00c7446623"

here=$(cd "$(dirname "$0")/.." && pwd)
out="$here/device/huawei/gaokun3/face/prebuilt"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

echo "下载 tensorflow-lite-2.16.1.aar"
curl -fsSL -o "$tmp/tflite.aar" "$AAR_URL"

echo "校验AAR"
echo "$AAR_SHA256  $tmp/tflite.aar" | sha256sum -c -

echo "解出classes.jar与libtensorflowlite_jni.so"
(cd "$tmp" && unzip -q -j tflite.aar classes.jar jni/arm64-v8a/libtensorflowlite_jni.so)

echo "校验classes.jar"
echo "$CLASSES_SHA256  $tmp/classes.jar" | sha256sum -c -

echo "校验libtensorflowlite_jni.so"
echo "$SO_SHA256  $tmp/libtensorflowlite_jni.so" | sha256sum -c -

mkdir -p "$out"
cp "$tmp/classes.jar" "$out/tensorflow-lite-2.16.1-classes.jar"
cp "$tmp/libtensorflowlite_jni.so" "$out/libtensorflowlite_jni.so"

echo "完成："
ls -l "$out"
