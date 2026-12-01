#!/usr/bin/env bash
# 构建随ROM打包的统一启动入口（device/huawei/gaokun3/prebuilt-gk3boot/的gk3boot.efi、fastboot.img与version）：
#
#   bash scripts/gk3boot/build-prebuilt.sh <输出目录>
#
# 1. 主机单测（make -C tools/gk3boot test），不通过就不构建；
# 2. gk3boot.efi：在gk3boot-build镜像里编（与test-boot.sh同一个镜像）；
# 3. fastboot.img：scripts/gk3boot/build-fastboot-img.sh（fbi-build镜像）。
#
# 版本串0.2.0-e5.g<提交>，<提交>是进入产物的源码（SRC_PATHS，与build-fastboot-img.sh相同）最近一次改动所在的
# 提交：源码不变时版本串与两份产物都不变（构建可复现），OTA不会在ESP上多出一个内容相同的版本目录；只改测试或
# 文档不换版本。这些源码有未提交的改动时拒绝构建（开发中的版本用test-boot.sh编，版本串带.dirty）。
#
# 两份构建镜像固定了基础镜像与编译器、binutils等包的版本，产物只随源码变化。
#
# 镜像是arm64的。x86_64宿主上用DOCKER_DEFAULT_PLATFORM=linux/arm64跑，宿主须已注册qemu-user的binfmt
# （Debian/Ubuntu：apt install qemu-user-static）。
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${1:?用法：build-prebuilt.sh <输出目录>}
IMG=${GK3_DOCKER_PREFIX:-}gk3boot-build
die() { echo "✗ $*" >&2; exit 1; }
# build-fastboot-img.sh的开发用开关：换成别的守护进程或不带守护进程会让产物与版本串对不上
unset GK3_FASTBOOTD

SRC_PATHS=(tools/gk3boot/core tools/gk3boot/efi tools/gk3boot/fastbootd tools/gk3boot/initramfs
           ':!tools/gk3boot/initramfs/test' scripts/gk3boot/gk3boot-build.Dockerfile
           scripts/gk3boot/fbi-build.Dockerfile scripts/gk3boot/build-fastboot-img.sh scripts/gk3boot/build-prebuilt.sh)
[ -z "$(git -C "$ROOT" status --porcelain -- "${SRC_PATHS[@]}")" ] || die "进入产物的源码有未提交的改动"
REV=$(git -C "$ROOT" log -1 --format=%H -- "${SRC_PATHS[@]}")
[ -n "$REV" ] || die "找不到这些源码的提交"
V=0.2.0-e5.g${REV:0:12}
export GK3_SRC_REV=$REV GK3_FBD_VER=$V
# 构建期间容器经挂载读工作树：结束后再核对一次，期间有改动就作废
recheck() {
    [ -z "$(git -C "$ROOT" status --porcelain -- "${SRC_PATHS[@]}")" ] &&
        [ "$(git -C "$ROOT" log -1 --format=%H -- "${SRC_PATHS[@]}")" = "$REV" ] ||
        die "构建期间进入产物的源码有变动，产物作废"
}
echo "▶ 版本串 $V（$(git -C "$ROOT" log -1 --format='%h %cs %s' "$REV")）"

if [ "$(uname -m)" != aarch64 ] && [ "$(uname -m)" != arm64 ]; then
    export DOCKER_DEFAULT_PLATFORM=${DOCKER_DEFAULT_PLATFORM:-linux/arm64}
    # Linux宿主上docker直接用宿主内核的binfmt；macOS等由docker所在的虚拟机负责，这里不查
    if [ "$(uname -s)" = Linux ] && [ ! -e /proc/sys/fs/binfmt_misc/qemu-aarch64 ]; then
        die "宿主未注册qemu-aarch64的binfmt，无法运行arm64镜像（Debian/Ubuntu：apt install qemu-user-static）"
    fi
fi
docker info >/dev/null 2>&1 || die "docker不通"

echo "▶ 主机单测"
TLOG=$ROOT/tools/gk3boot/build/prebuilt-test.log
mkdir -p "$ROOT/tools/gk3boot/build"
make -s -C "$ROOT/tools/gk3boot" test > "$TLOG" 2>&1 || { tail -n 20 "$TLOG"; die "主机单测未通过"; }
tail -n 1 "$TLOG"

echo "▶ 构建环境镜像 ${IMG}（scripts/gk3boot/gk3boot-build.Dockerfile）"
docker build -q -t "$IMG" ${GK3_DEBIAN_MIRROR:+--build-arg GK3_DEBIAN_MIRROR=$GK3_DEBIAN_MIRROR} \
    -f "$ROOT/scripts/gk3boot/gk3boot-build.Dockerfile" "$ROOT/scripts/gk3boot" >/dev/null \
    || die "镜像构建失败（网络？试GK3_DEBIAN_MIRROR=…）"
arch=$(docker run --rm "$IMG" uname -m) || die "无法运行构建镜像（x86_64宿主要先注册qemu-user的binfmt）"
[ "$arch" = aarch64 ] || die "构建镜像是$arch，不是aarch64（x86_64宿主要先注册qemu-user的binfmt）"

echo "▶ gk3boot.efi"
# 在容器里清：rootful docker留下的目录属于root，宿主上的普通用户删不掉
docker run --rm -v "$ROOT:/src" -w /src/tools/gk3boot "$IMG" sh -c 'rm -rf build/efi && make -s -C efi BOOT_VERSION="$1"' \
    _ "$V" || die "gk3boot.efi构建失败"

echo "▶ fastboot.img"
bash "$ROOT/scripts/gk3boot/build-fastboot-img.sh" || die "fastboot.img构建失败"

recheck
mkdir -p "$OUT"
cp "$ROOT/tools/gk3boot/build/efi/gk3boot.efi" "$OUT/gk3boot.efi"
cp "$ROOT/tools/gk3boot/build/fastboot/fastboot.img" "$OUT/fastboot.img"
echo "$V" > "$OUT/version"
e=$(LC_ALL=C grep -ao "gk3boot-[A-Za-z0-9._+-]*" "$OUT/gk3boot.efi" | sort -u | tr '\n' ' ' || true)
[ "$e" = "gk3boot-$V " ] || die "gk3boot.efi里的版本串是'$e'，应为gk3boot-$V"
echo "▶ $OUT"
( cd "$OUT" && sha256sum gk3boot.efi fastboot.img && cat version )
