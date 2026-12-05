#!/usr/bin/env bash
# 准备一棵可以直接编译的内核树：
#   1. 取 kernel-source.conf 固定的 linux-patches 提交到 <内核树>/.linux-patches/（基线与配置脚本在其中）；
#   2. 取 gaokun3-dev/linux 的标签（该队列提交重放出的树），连同基线以来的提交；
#   3. 接入 BakaSU（scripts/kernel-setup-bakasu.sh，含 patches/bakasu/）；
#   4. 给出 <out目录> 时，从 gaokun3_defconfig 起依次运行 LINUX_CONFIG_SCRIPTS 生成 .config。
#
#   bash scripts/kernel-prepare.sh <内核树> [<out目录>]
#
# <内核树> 不存在、为空或上次未能取到任何提交时新建，只取标签与基线之间的提交（scripts/release.sh
# 要把它们导出到源码清单）；已存在时必须正好检出在该标签的提交上。
# 可以对同一棵树重复运行。之后编译（脚本结尾会打印带绝对路径的完整命令；make -C 之后相对的
# O= 按内核树解析，所以 <out目录> 须写绝对路径）：
#   make -C <内核树> ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- O=<out目录> -j$(nproc) vmlinuz.efi dtbs
# 产物的去处见 device/huawei/gaokun3/prebuilt-boot/README.md。构建主机需要 Rust 工具链（rustc、
# bindgen、rust-src；7.4 的 binder 只有 Rust 实现）、pahole ≥ 1.24（开启 BTF 时
# Rust 需要它）与 libelf-dev。
set -euo pipefail

REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
TREE=${1:?"用法: $0 <内核树> [<out目录>]"}
KOUT=${2:-}
export CROSS_COMPILE=${CROSS_COMPILE:-aarch64-linux-gnu-}

die() { echo "✗ $*" >&2; exit 1; }
conf() { sed -n "s/^$1=//p" "$REPO/scripts/kernel-source.conf" | tr -d '"'; }
TREE_URL=$(conf LINUX_TREE_URL); TREE_TAG=$(conf LINUX_TREE_TAG)
LP_URL=$(conf LINUX_PATCHES_URL); LP_COMMIT=$(conf LINUX_PATCHES_COMMIT)
CONFIG_SCRIPTS=$(conf LINUX_CONFIG_SCRIPTS)
[ -n "$TREE_URL" ] && [ -n "$TREE_TAG" ] && [ -n "$LP_URL" ] && [ ${#LP_COMMIT} -eq 40 ] \
    || die "scripts/kernel-source.conf 不完整"
[ "${TREE_TAG##*-}" = "${LP_COMMIT:0:12}" ] \
    || die "kernel-source.conf：LINUX_TREE_TAG 末尾的 ${TREE_TAG##*-} 与 LINUX_PATCHES_COMMIT 不一致"

NEW=0
if [ ! -e "$TREE" ] || [ -z "$(ls -A "$TREE" 2>/dev/null)" ]; then
    mkdir -p "$TREE"
    git -C "$TREE" init -q
    NEW=1
elif [ -d "$TREE/.git" ] && ! git -C "$TREE" rev-parse -q --verify HEAD >/dev/null; then
    # 上次在取得标签之前中断（例如网络错误）：仓库里还没有任何提交，按新树重新取
    NEW=1
fi
TREE=$(cd "$TREE" && pwd)

# ---------- 1. linux-patches（基线与配置脚本） ----------
LP=$TREE/.linux-patches   # 内核的 .gitignore 忽略以点开头的路径
if [ "$(git -C "$LP" rev-parse -q --verify HEAD 2>/dev/null || true)" != "$LP_COMMIT" ]; then
    rm -rf "$LP"
    git init -q "$LP"
    git -C "$LP" fetch -q --depth 1 "$LP_URL" "$LP_COMMIT" || die "无法从 $LP_URL 取得提交 $LP_COMMIT"
    git -C "$LP" checkout -q --detach FETCH_HEAD
fi
BASE_COMMIT=$(sed -n 's/^BASE_COMMIT=//p' "$LP/base.conf")
# 共用序列与各flavor的序列（flavors/<名称>/series）中的每个补丁都在基线之上占一个提交，
# 下面按这个数浅取内核树
NPATCHES=0
for f in "$LP/series" "$LP"/flavors/*/series; do
    [ -f "$f" ] || continue
    n=$(grep -cv '^[[:space:]]*\(#\|$\)' "$f" || true)
    NPATCHES=$((NPATCHES + n))
done
echo "== linux-patches：${LP_COMMIT:0:12}（$NPATCHES 个补丁，基线 ${BASE_COMMIT:0:12}）=="

# ---------- 2. 内核树 ----------
if [ "$NEW" = 1 ]; then
    echo "== 取 $TREE_TAG =="
    git -C "$TREE" fetch -q --depth $((NPATCHES + 1)) --no-tags "$TREE_URL" \
        "refs/tags/$TREE_TAG:refs/tags/$TREE_TAG" || die "无法从 $TREE_URL 取得标签 $TREE_TAG"
    git -C "$TREE" checkout -q --detach "refs/tags/$TREE_TAG"
fi
WANT=$(git -C "$TREE" rev-parse -q --verify "refs/tags/$TREE_TAG^{commit}") \
    || die "$TREE 中没有标签 $TREE_TAG：请换一个空目录，或先在该树中取得这个标签"
[ "$(git -C "$TREE" rev-parse HEAD)" = "$WANT" ] \
    || die "$TREE 没有检出在 $TREE_TAG（${WANT:0:12}）上"
git -C "$TREE" merge-base --is-ancestor "$BASE_COMMIT" HEAD 2>/dev/null \
    || die "$TREE_TAG 不在 linux-patches 的基线 ${BASE_COMMIT:0:12} 之上"
echo "== 内核树：$TREE_TAG（${WANT:0:12}）=="

# ---------- 3. BakaSU ----------
bash "$REPO/scripts/kernel-setup-bakasu.sh" "$TREE"

# ---------- 4. 配置 ----------
if [ -n "$KOUT" ]; then
    mkdir -p "$KOUT"
    KOUT=$(cd "$KOUT" && pwd)
    echo "== 配置：gaokun3_defconfig + $CONFIG_SCRIPTS =="
    make -s -C "$TREE" ARCH=arm64 O="$KOUT" gaokun3_defconfig
    for s in $CONFIG_SCRIPTS; do
        (cd "$TREE" && bash "$LP/$s" "$KOUT") || die "$s 未通过"
    done
    echo "== 已生成 $KOUT/.config =="
    echo "编译：make -C $TREE ARCH=arm64 CROSS_COMPILE=$CROSS_COMPILE O=$KOUT -j\$(nproc) vmlinuz.efi dtbs"
fi
