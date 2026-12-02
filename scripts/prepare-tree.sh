#!/usr/bin/env bash
# 准备crDroid源码树以构建gaokun3，每次repo sync之后运行一次：
#
#   bash <本仓库>/scripts/prepare-tree.sh <源码树> [--libcamera <上游libcamera仓库>]
#
# 前提：已按docs/BUILDING.zh-CN.md执行repo init，将manifests/local_manifest_gaokun3.xml复制到
# <源码树>/.repo/local_manifests/并执行repo sync。设备树（device/huawei/gaokun3）、vendor仓库与gk3boot
# 均由local manifest按提交钉住，由repo同步，不从本仓库复制。
#
# 步骤：
#   1. 源码树中的local manifest与本仓库的相同；设备树、vendor仓库与gk3boot在钉住的提交上，且没有改动或
#      多出的文件（已忽略的构建输入除外）。其余项目由repo sync与第5步的crdroid-tree-fixes.py负责。
#   2. 不由本脚本获取的构建输入：
#      - 人脸模型（face/prebuilt/），须与face/face.mk中的哈希相符；缺失时停止，设置GK3_ALLOW_NO_FACE=1时
#        构建的ROM不含人脸解锁；
#      - 内核（prebuilt-boot/），已放入时检查只有一个DTB且开启了指纹驱动，尚未放入时只提示；
#      - 开发构建（GAOKUN3_DEV_BUILD=1）所需的adb_keys。
#   3. 设备树中的XML均可解析（整包构建要到systemfeatures-gen-tool才会报错，约在开始后2分钟）。
#   4. 获取并校验不纳入版本控制的构建输入：统一启动入口（fetch-gk3boot.py，另核对version与二进制中
#      嵌入的版本串）、fcitx5-android（fetch-fcitx5.py）、降噪服务所需的高通文件（fetch-denoise-blobs.py）。
#   5. 应用patches/android/下的补丁（crdroid-tree-fixes.py）。
#   6. 将external/libcamera换成上游libcamera并应用patches/libcamera（camera/setup-libcamera-tree.sh）。
#      未指定--libcamera时使用${XDG_CACHE_HOME:-~/.cache}/gaokun3/libcamera，不存在时克隆。
#   7. 重新生成Mesa的Android.bp（mesa-a17/regen.sh）。
#
# 内核不在这里编译，见docs/BUILDING.zh-CN.md。运行期间不要同时构建：crdroid-tree-fixes.py会把被修补的
# 项目恢复到清单版本后重新应用补丁。
set -euo pipefail
G=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
die() { echo "✗ $*" >&2; exit 1; }
ok()  { echo "✓ $*"; }
usage() { echo "用法：bash $0 <源码树> [--libcamera <上游libcamera仓库>]" >&2; exit 2; }

T= LC=
while [ $# -gt 0 ]; do
    case "$1" in
        --libcamera) [ $# -ge 2 ] || usage; LC=$2; shift 2 ;;
        -h|--help) usage ;;
        -*) echo "未知选项：$1" >&2; usage ;;
        *) [ -z "$T" ] || usage; T=$1; shift ;;
    esac
done
[ -n "$T" ] || usage
[ -d "$T/.repo" ] || die "$T 不是repo源码树（没有.repo目录）"
T=$(cd "$T" && pwd)
DT=$T/device/huawei/gaokun3
MAN=$G/manifests/local_manifest_gaokun3.xml

echo "═══ 1. local manifest与钉住的项目 ═══"
cmp -s "$MAN" "$T/.repo/local_manifests/local_manifest_gaokun3.xml" ||
    die "$T/.repo/local_manifests/local_manifest_gaokun3.xml与本仓库的manifests/local_manifest_gaokun3.xml不同：复制后执行repo sync"
# 只核对本项目自己的三个仓库。其余按提交钉住的项目（如external/hexagonrpc）由crdroid-tree-fixes.py修补：
# repo sync因这些改动无法检出时，第5步会把它们恢复到清单版本，这里不能先拦下。
for path in device/huawei/gaokun3 vendor/huawei/gaokun3 bootable/gk3boot; do
    rev=$(python3 -I - "$MAN" "$path" <<'PY'
import sys, xml.etree.ElementTree as ET
for p in ET.parse(sys.argv[1]).getroot().iter("project"):
    if p.get("path") == sys.argv[2]:
        print(p.get("revision") or "")
PY
)
    [[ $rev =~ ^[0-9a-f]{40}$ ]] || die "local manifest没有按提交钉住 $path"
    got=$(git -C "$T/$path" rev-parse HEAD 2>/dev/null) || die "未找到 $path：执行repo sync"
    [ "$got" = "$rev" ] || die "$path 在 ${got:0:12}，local manifest钉住的是 ${rev:0:12}：执行repo sync $path"
    dirty=$(git -C "$T/$path" status --porcelain) || die "无法读取 $path 的状态"
    [ -z "$dirty" ] || { echo "$dirty" | head -10 >&2; die "$path 有改动或多出的文件（见上）：提交或移走后再运行"; }
    ok "$path 在钉住的提交上（${rev:0:12}），没有改动"
done

echo "═══ 2. 不由本脚本获取的构建输入 ═══"
# 人脸模型：期望的哈希在face/face.mk（GAOKUN3_FACE_MODELS）中，多出的.bin也算不符。
want=$(grep -oE '[a-z0-9_]+_v68\.bin:[0-9a-f]{64}' "$DT/face/face.mk" | awk -F: '{print $2 "  ./" $1}' | LC_ALL=C sort -k2)
[ "$(wc -l <<<"$want")" = 4 ] || die "无法从face/face.mk读出四个模型的哈希"
got=$(cd "$DT/face/prebuilt" && sha256sum ./*.bin 2>/dev/null | LC_ALL=C sort -k2 || true)
if [ "$want" = "$got" ]; then
    ok "人脸模型（4个）"
elif [ -z "$got" ] && [ "${GK3_ALLOW_NO_FACE:-0}" = 1 ]; then
    echo "· 没有人脸模型，已设置GK3_ALLOW_NO_FACE=1：构建的ROM不含人脸解锁"
else
    diff <(echo "$want") <(echo "$got") | head -10 >&2 || true
    die "face/prebuilt/中的人脸模型缺失或不符（上面是差别，< 期望，> 实际），见face/prebuilt/README.md；不需要人脸解锁时移走全部模型并设置GK3_ALLOW_NO_FACE=1"
fi
# 内核：BOARD_PREBUILT_DTBIMAGE_DIR会拼接目录中的全部.dtb；指纹HAL总会装入，内核缺驱动时录入才会失败。
PB=$DT/prebuilt-boot
if [ -f "$PB/vmlinuz.efi" ]; then
    n=0
    [ -d "$PB/dtb" ] && n=$(find "$PB/dtb" -maxdepth 1 -name '*.dtb' | wc -l)
    [ "$n" = 1 ] || die "prebuilt-boot/dtb/中有 $n 个.dtb，应恰好为1个"
    kcfg=$(python3 -I "$G/scripts/extract-kconfig.py" "$PB/vmlinuz.efi") ||
        die "无法读取prebuilt-boot/vmlinuz.efi的内核配置（见上）"
    grep -qx 'CONFIG_GAOKUN3_FPCMD=y' <<<"$kcfg" ||
        die "prebuilt-boot/vmlinuz.efi未开启CONFIG_GAOKUN3_FPCMD（指纹驱动）：用scripts/kernel-prepare.sh重新配置并编译内核"
    ok "内核：vmlinuz.efi与1个DTB，已开启指纹驱动"
    KERNEL=1
else
    echo "· prebuilt-boot/中尚无内核：构建前按prebuilt-boot/README.md编译并放入"
    KERNEL=0
fi
if [ "${GAOKUN3_DEV_BUILD:-}" = 1 ]; then
    [ -f "$DT/adb_keys" ] && [ "$(wc -c < "$DT/adb_keys")" -gt 500 ] ||
        die "开发构建（GAOKUN3_DEV_BUILD=1）需要adb公钥：cp ~/.android/adbkey.pub $DT/adb_keys"
    ok "adb_keys（开发构建）"
fi

echo "═══ 3. 设备树中的XML ═══"
(cd "$DT" && git ls-files -z '*.xml' | python3 -I -c '
import sys, xml.etree.ElementTree as ET
bad = 0
for p in sys.stdin.read().split("\0"):
    if not p:
        continue
    try:
        ET.parse(p)
    except ET.ParseError as e:
        print("  ✗ %s: %s" % (p, e))
        bad += 1
sys.exit(1 if bad else 0)') || die "设备树中有无法解析的XML（见上）"
ok "设备树中的XML均可解析"

echo "═══ 4. 不纳入版本控制的构建输入 ═══"
python3 -I "$G/scripts/fetch-gk3boot.py" "$DT/prebuilt-gk3boot" || die "无法获取gk3boot.lock钉住的统一启动入口（见上）"
# version决定ESP上的目录EFI/gk3boot/<version>/，须与二进制中的androidboot.bootloader=gk3boot-<version>一致。
v=$(head -n 1 "$DT/prebuilt-gk3boot/version")
e=$(LC_ALL=C grep -ao 'gk3boot-[A-Za-z0-9._+-]*' "$DT/prebuilt-gk3boot/gk3boot.efi" | sort -u | tr '\n' ' ')
[ "$e" = "gk3boot-$v " ] || die "prebuilt-gk3boot/version为 $v，gk3boot.efi中嵌入的是 ${e% }"
python3 -I "$G/scripts/fetch-fcitx5.py" "$DT/prebuilt-apps/fcitx5" || die "无法获取fcitx5-android（见上）"
python3 -I "$G/scripts/fetch-denoise-blobs.py" "$DT/denoise/prebuilt" || die "无法获取降噪服务所需的高通文件（见上）"
ok "统一启动入口 $v、fcitx5-android与降噪服务所需的文件均已就位"

echo "═══ 5. patches/android/下的补丁 ═══"
python3 "$G/scripts/crdroid-tree-fixes.py" "$T" || die "应用patches/android/下的补丁失败（见上）"

echo "═══ 6. libcamera ═══"
PIN=$(sed -n 's/^PIN=\([0-9a-f]\{40\}\).*/\1/p' "$G/scripts/camera/setup-libcamera-tree.sh")
[ -n "$PIN" ] || die "无法从scripts/camera/setup-libcamera-tree.sh读取libcamera的PIN"
if [ -z "$LC" ]; then
    LC=${XDG_CACHE_HOME:-$HOME/.cache}/gaokun3/libcamera
    if [ ! -d "$LC/.git" ]; then
        mkdir -p "$(dirname "$LC")"
        git clone -q https://gitlab.freedesktop.org/camera/libcamera.git "$LC" ||
            git clone -q https://git.libcamera.org/libcamera/libcamera.git "$LC" ||
            die "无法克隆上游libcamera"
    fi
fi
git -C "$LC" cat-file -e "$PIN^{commit}" 2>/dev/null || git -C "$LC" fetch -q origin ||
    die "无法更新上游libcamera仓库 $LC"
bash "$G/scripts/camera/setup-libcamera-tree.sh" "$T" "$LC" || die "准备external/libcamera失败（见上）"

echo "═══ 7. Mesa ═══"
bash "$G/scripts/mesa-a17/regen.sh" "$T/external/mesa3d" --allow-crdroid-tree --tree "$T" ||
    die "重新生成Mesa的Android.bp失败（见上）"

echo
if [ "$KERNEL" = 1 ]; then
    ok "源码树已准备完成：source build/envsetup.sh && lunch lineage_gaokun3-cp2a-userdebug && m bacon superimage"
else
    ok "源码树已准备完成；将内核放入prebuilt-boot/后即可构建（见prebuilt-boot/README.md）"
fi
