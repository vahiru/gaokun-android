# 补丁目录说明（`patches/`）

本目录按**目标源码树**存放BakaSU与e2fsprogs的补丁。每个叶子子目录使用独立的本地四位序号（`0001..NNNN`），新增补丁只需在对应子目录末尾顺延编号，无需跨子系统抢占全局序号。

AOSP与crDroid项目的补丁队列不在本仓库，而在[gaokun3-dev/crdroid-patches](https://github.com/gaokun3-dev/crdroid-patches)：local manifest将其钉在`vendor/gaokun3-patches`，每次`repo sync`之后由其中的`scripts/prepare-tree.sh`打在各项目的清单版本上（见[`docs/BUILDING.zh-CN.md`](../docs/BUILDING.zh-CN.md)）。补丁一览与编号规范见该仓库的README。本仓库文档与注释中的`crdroid-patches:patches/<目录>/<编号>`指该仓库中的补丁。

Linux内核的补丁队列不在本仓库，而在[gaokun3-dev/linux-patches](https://github.com/gaokun3-dev/linux-patches)：其CI把队列重放到基线上，发布到[gaokun3-dev/linux](https://github.com/gaokun3-dev/linux)。本仓库在[`scripts/kernel-source.conf`](../scripts/kernel-source.conf)中固定所用的内核树标签与配置脚本，由[`scripts/kernel-prepare.sh`](../scripts/kernel-prepare.sh)准备内核树。本仓库文档与注释中的`linux-patches:patches/<子系统>/<编号>`指该仓库中的补丁。

libcamera同样不在本仓库：[gaokun3-dev/libcamera](https://github.com/gaokun3-dev/libcamera)是上游libcamera加上本项目的提交与Soong构建文件的分支，由local manifest钉在`external/libcamera`。分支与提交的组织见[`docs/dev/camera.md`](../docs/dev/camera.md)。

Mesa同样不在本仓库：[gaokun3-dev/mesa](https://github.com/gaokun3-dev/mesa)是上游Mesa加上本项目的提交、meson2hermetic配置与生成的`Android.bp`的分支，由local manifest钉在`external/mesa3d`。分支与提交的组织见[`docs/dev/mesa-a17.md`](../docs/dev/mesa-a17.md)。

## 目录结构与消费者

| 目录 | 目标源码树 / 子系统 | 消费脚本 / 工具 | 说明 |
|---|---|---|---|
| [`e2fsprogs/`](e2fsprogs/) | Debian `e2fsprogs` 1.47.2-3（Windows安装器自带的`mke2fs.exe`） | [`installer/backend/mke2fs/build.sh`](../installer/backend/mke2fs/build.sh) | `-E android_sparse`下跨块的按字节读写（1 KiB块时`zap_sector()`越界） |
| [`bakasu/`](bakasu/) | 内核树内`KernelSU/`（BakaSU，原名ReSukiSU） | [`scripts/kernel-setup-bakasu.sh`](../scripts/kernel-setup-bakasu.sh) | BakaSU的本地补丁（目前没有，此前的补丁均已进入上游）；符号链接与Kconfig/Makefile接入由脚本完成，详见[`bakasu/README.md`](bakasu/README.md) |

## 编号与维护规范

1. **子目录内局部编号**：每个子目录内部从`0001`起连续编号，文件名格式为`NNNN-<subsystem-or-topic>.patch`。
2. **头部说明与溯源标签（Git Trailers）**：所有补丁采用标准英文mbox头部格式（`From:` / `Subject: [PATCH] ...` / `---`），并在`---`分隔线前附带以下两个Trailer字段（遵循DEP-3与Yocto/OpenEmbedded规范）：
   - `Origin:`：`local`（本仓库编写）、`backport, <commit / MR / URL>`（自上游主线、维护者队列、MR或ACK回移）或`other, <URL>`（移植或参考自第三方社区树）。
   - `Upstream-Status:`：
     - `Backport [<ref>]`：上游已合入或在审的回移补丁，基线升级包含后即可移除。
     - `Pending`：通用的驱动修复、DTS节点或功能补丁，具备向上游投递的价值。
     - `Inappropriate [<reason>]`：仅限本地维护的补丁（如`[Android-specific]`、`[firmware workaround]`、`[device-specific policy]`等），不向上游主线投递。
3. **验证命令**：
   - 核对文档链接完整性：`python3 -I scripts/check-doc-links.py`
