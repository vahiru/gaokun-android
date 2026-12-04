# AGENTS.md

This repository brings Android (crDroid) to the **Huawei MateBook E Go (`gaokun3`, Snapdragon 8cx Gen 3 / `SC8280XP`)** on a **mainline Linux kernel and UEFI**.

## 1. Repository Layout & Boundaries

This repository pins the source tree (the local manifest), holds the BakaSU and e2fsprogs patch queues and the kernel preparation scripts, and contains the standalone installer tools. The Android device tree and the AOSP patch queue live in their own repositories:

- Device tree: [android_device_huawei_gaokun3](https://github.com/gaokun3-dev/android_device_huawei_gaokun3), checked out at `device/huawei/gaokun3/` in the source tree and pinned by commit in [`manifests/local_manifest_gaokun3.xml`](manifests/local_manifest_gaokun3.xml) together with the vendor repository ([`docs/dev/vendor-repo.md`](docs/dev/vendor-repo.md)) and gk3boot. Device tree changes go to that repository; the pin here moves with them. It holds the Android device configuration, custom AIDL HALs (camera, sensors, light, LiveDisplay adaptive backlight, thermal, health, fingerprint, USB, boot control, audio hooks/mic array/NPU denoise/speaker effects), `lineage-libperfmgr` power configuration, stylus daemon, Parts settings app, RRO overlays, and SELinux policies.
- AOSP/crDroid patch queue: [crdroid-patches](https://github.com/gaokun3-dev/crdroid-patches), checked out at `vendor/gaokun3-patches/` and pinned by commit in the local manifest. It holds `patches/<project>/` (any AOSP change outside the device tree goes there as a patch; a new project also needs an entry in `PROJECTS` of its `scripts/crdroid-tree-fixes.py`), the source-tree preparation script `scripts/prepare-tree.sh` and the fetch scripts for untracked build inputs. `crdroid-patches:patches/<project>/<NNNN>` in this repository refers to a patch there.
- [`patches/`](patches/README.md): The remaining patch queues (`bakasu/`, `e2fsprogs/`), applied by [`scripts/kernel-setup-bakasu.sh`](scripts/kernel-setup-bakasu.sh) and [`installer/backend/mke2fs/build.sh`](installer/backend/mke2fs/build.sh).
- Kernel: the Linux kernel patch queue and its config scripts live in [gaokun3-dev/linux-patches](https://github.com/gaokun3-dev/linux-patches), whose CI publishes replayed trees to [gaokun3-dev/linux](https://github.com/gaokun3-dev/linux). [`scripts/kernel-source.conf`](scripts/kernel-source.conf) pins the tree tag and queue commit this repository builds; [`scripts/kernel-prepare.sh`](scripts/kernel-prepare.sh) fetches the tree, wires in BakaSU, and configures it. Kernel changes go to linux-patches; `linux-patches:patches/<subsystem>/<NNNN>` in this repository refers to a patch there.
- [`tools/`](tools/) and [`installer/`](installer/): Self-contained subprojects — [`installer/backend/`](installer/backend/) (C installer backend: `gk3l` for the live installer, `gk3w` for Windows), [`installer/live/`](installer/live/README.md) (Flutter live installer, image built via [`installer/tools/`](installer/tools/README.md)), and [`installer/windows/`](installer/windows/README.md) (Flutter Windows installer). The UEFI boot manager `gk3boot.efi` and its `fastboot` executor live in their own repository, [gk3boot](https://github.com/gaokun3-dev/gk3boot): the ROM checks it out at `bootable/gk3boot` and fetches its pinned release (crdroid-patches' `scripts/fetch-gk3boot.py`), and the installer uses it as the submodule `installer/backend/third_party/gk3boot` (run `git submodule update --init` after cloning).
- `refs/` (git-ignored, fetched via `bash scripts/clone-refs.sh`): Read-only reference trees (`linux-gaokun`, `gaokun-buildbot`, `aospm-*`, `lineage-sepolicy`).

## 2. Patch Queue Workflow & Format (`patches/`)

Modifications to BakaSU and e2fsprogs are maintained as declarative **patch queues** under [`patches/`](patches/README.md) and applied onto pinned upstream baselines by their consumer scripts. AOSP/crDroid patches live in [crdroid-patches](https://github.com/gaokun3-dev/crdroid-patches) (its README and AGENTS.md have the same rules). libcamera and Mesa are forks instead, [gaokun3-dev/libcamera](https://github.com/gaokun3-dev/libcamera) and [gaokun3-dev/mesa](https://github.com/gaokun3-dev/mesa), pinned in the local manifest: changes to them are commits there.

### Organization

- **Hierarchy by target tree**: [`patches/bakasu/`](patches/bakasu/README.md), [`patches/e2fsprogs/`](patches/e2fsprogs/): Patches for their respective upstream trees.
- **Local `0001..NNNN` numbering per leaf directory**: Each leaf directory numbers its patches independently from `0001` (`NNNN-<topic>.patch`). Do not use a global cross-directory number sequence.

### What Belongs in `patches/` and What Does Not

- **Keep**: Active patches applied to the current target baselines, registered in their consumer script and [`patches/README.md`](patches/README.md).
- **Do NOT commit**:
  - **Retired, superseded, or already-upstreamed patches**: Delete them directly when upgrading baselines or replacing fixes (Git history preserves them; never create `archive/` or `old/` folders).
  - **Diagnostic or `printk`/trace probes**: Do not commit one-off debugging or tracing patches to `patches/`.
  - **Unconsumed WIP snapshots or duplicate mailing-list copies**: Every patch in `patches/` must be wired into a consumer script; do not commit unreferenced work-in-progress patches or separate copies of patches already in the queue.

### Patch Format Guidelines

- **Generate with Git (`git format-patch -N`)**: Never hand-write diff headers or line counts. Always pass `-N` (`--no-numbered`) so `Subject:` uses `[PATCH]` rather than `[PATCH N/M]` series counters (avoiding cross-file churn when adding or removing patches).
- **Standard English mbox header**:
  - `From: Name <email>`: Real author identity (never placeholders like `<local>` or `<dev@localhost>`).
  - `Subject: [PATCH] <subsystem>: <concise summary>` in English.
  - **Commit message body in English**: Explain the symptom, underlying mechanism or hardware/spec constraint, and why the change is made. Do not include chronological debugging diaries, session logs, or references to deleted/internal planning docs.
- **Provenance & upstream status trailers**: Immediately before the `---` separator (alongside any `Fixes:` / `Signed-off-by:` trailers), every patch must carry DEP-3 / Yocto trailers:
  - `Origin: local` | `Origin: backport, <commit / MR / URL>` | `Origin: other, <URL>`
  - `Upstream-Status: Pending` | `Upstream-Status: Backport [<ref>]` | `Upstream-Status: Inappropriate [<reason>]` (e.g., `[Android-specific]`, `[firmware workaround]`, `[device-specific policy]`)

## 3. Development Workflow & Verification

- **Read subsystem docs first**: Before modifying a component, read its local `README.md` or the corresponding architecture doc under [`docs/dev/`](docs/dev/) (full index in [`docs/README.md`](docs/README.md), open tasks in [`docs/TODO.md`](docs/TODO.md)).
- **Verify symbols from source**: Always `grep` this repo or `refs/` for exact kernel `CONFIG_*` names, AOSP properties, HAL interfaces, SELinux types, and file paths; never guess from memory.
- **Respect module boundaries**: Place fixes in the driver or module where the problem originates rather than layering workarounds elsewhere. Keep code, scripts, and configs host-agnostic (never hardcode personal file paths, hostnames, network addresses, or credentials).
- **Hardware safety**: Writing `boot` partitions, altering ESP boot entries, writing EC charging thresholds, or issuing untested TrustZone SMCs requires explicit user confirmation beforehand.
- **Local verification commands**:
  - Boot manager & fastboot: in the gk3boot repository (its README §7); the device tree's host tests (`tests/boot_control`, `tests/postinstall`, `tests/fingerprint`): in the device tree repository (its README)
  - Source tree preparation: `bash vendor/gaokun3-patches/scripts/prepare-tree.sh . --manifest <this repository>/manifests/local_manifest_gaokun3.xml` from the source tree root after every `repo sync` ([`docs/BUILDING.zh-CN.md`](docs/BUILDING.zh-CN.md))
  - Installer backend: `make -C installer/backend test`; container tests: `bash installer/tools/test/test-in-container.sh installer/backend/test/linux/test-{probe,apply,jobs,live}.sh`
  - Installer frontend: `flutter test` inside `installer/live/` and `installer/windows/`
  - Kernel tree & config: `bash scripts/kernel-prepare.sh <kernel-tree> <kout>` (fetches the pinned tree, wires in BakaSU, runs the linux-patches config scripts and their assertions)
  - Documentation links: `python3 -I scripts/check-doc-links.py`
  - On-device release acceptance: `bash scripts/accept.sh` (pass `SER=<serial>` if multiple devices are attached; see [`docs/dev/release-checklist.md`](docs/dev/release-checklist.md))

## 4. Language & Documentation Conventions

### Language

- **Developer communication, developer docs (`docs/dev/`, component `README.md`, `docs/TODO.md`), code comments in our own modules, and repository commit messages**: Simplified Chinese.
- **Patch headers and descriptions (`patches/**/*.patch`) and runtime log messages (`dmesg` / `logcat`)**: English, following upstream commit format (`Subject: [PATCH] <subsystem>: <summary>` with `Origin:` and `Upstream-Status:` trailers).
- **User-facing documentation (`README*`, `docs/INSTALL*`, `docs/FAQ*`, `docs/known-limitations*`, `docs/relnotes/`)**: Maintained in both English (`.md`) and Simplified Chinese (`.zh-CN.md`).
- **User-facing UI strings (`installer/*/lib/l10n/*.arb`, the device tree's `parts/res/values*/strings.xml`)**: Maintained in both English and Simplified Chinese.
- **End-user CLI / script output**: Formal Simplified Chinese (or bilingual where appropriate).

### User-Facing Copy & Terminology

Applies to user-facing documentation, UI strings (`.arb`, Android `strings.xml`), and end-user script/CLI output:

- **Register**: Target tech-literate enthusiasts at the register of Windows / Android system settings. Use standard written prose in both Chinese and English — never chatty spoken vernacular, oversimplified phrasing, awkward literal translations, or unidiomatic Englishisms (e.g., write `C盘`, not `C:盘`; `中取消勾选`, not `里取消`).
- **Plain-text terminal output**: Keep CLI and script messages formal and concise. Never emit raw Markdown syntax (such as `**bold**`) in terminal output, and avoid Unicode symbols or emoji that break on default GBK/CP936 Windows consoles (prefer plain text prefixes such as `错误：` / `注意：` over `✗` / `⚠️`).
- **Preferred wording (Chinese)**:
  - Unverified behavior: `……尚未实测` / `……还未上机测试` / `……还没有实测过` (not `……还没测过` / `……还没上机`)
  - Unavailable features: `因……，○○无法使用` / `暂时不可用` / `尚不能正常工作` (not `○○用不了` / `不能用` / `没有○○` / `坏了` / `不行`)
  - Built-in root: `内核内置BakaSU，检测root的应用可能拒绝运行` (not `系统自带KernelSU，装上管理器后由你决定给哪些应用……`)
  - States & paths: `……已开启` / `未关闭` / `已关闭`、`安装文件所在目录` (not `……开着` / `关着`、`放着安装文件的文件夹`)
  - Errors: `无法连接……` / `无法读取……` / `无法打开……` / `未找到……` / `无法获取……` (not `连不上……` / `读不到……` / `打不开……` / `找不到……` / `没有拿到……`)
  - Disk & install actions: `写入磁盘` / `修改磁盘` / `安装至` / `安装完成后` / `选择安装位置` / `校验` / `空间不足` (not `写盘` / `动磁盘` / `装进` / `装好后` / `装在哪里` / `核对` / `太小`)
  - Technical precision: `导致磁盘分区处于不完整状态`、`卸载流程仅完成一部分`、`默认引导文件（BOOTAA64.EFI）`、`安装启动管理器（systemd-boot）` (not `留下装了一半的磁盘`、`卸载做了一部分`、`回落引导文件`、`放入启动菜单`)
- **Preferred wording (English)**:
  - Use `is enabled / is disabled`, `Installation target`, `Android will be installed into…`, `Directory containing installation files`, `leave disk partitions in an incomplete state` (not `is on / is off`, `Where Android goes`, `Android goes into…`, `Folder with the installation files`, `leave a half-installed disk`).

### Documentation Structure & Style

1. **Document hierarchy**:
   - [`docs/`](docs/) top level: User- and contributor-facing documents only (`INSTALL`, `FAQ`, `known-limitations`, `BUILDING`, `TODO`, `relnotes/`). Do not place developer design docs or planning files at the top level of `docs/`.
   - Component `README.md` (the device tree's `<module>/`, `tools/<tool>/`, `scripts/<dir>/`, `installer/<app>/`): Document single-component usage, interfaces, parameters, and verification next to the code.
   - [`docs/dev/`](docs/dev/): Cross-layer and subsystem architecture documentation. Prefer updating existing files; create a new file under `docs/dev/` only when introducing a distinct new subsystem, and register it in [`docs/README.md`](docs/README.md).
2. **Content & tone**:
   - Document **current architecture, design rationale (why), build/verification steps, and known limitations**. Code comments should explain non-obvious hardware or framework constraints, not change history.
   - **No raw work logs in the repo**: Do not commit debugging diaries, chronological trial-and-error logs, stage plans (`*-plan.md`), or raw experiment dumps (historical context belongs in commit messages and PR descriptions).
   - **No ad-hoc internal IDs**: Do not invent custom tracking codes in docs, comments, or commit messages; reference GitHub Issue/PR numbers instead.
   - **Chinese formatting**: Do not insert spaces between Chinese characters and inline English words, numbers, or `` `code` `` spans.
   - Always run `python3 -I scripts/check-doc-links.py` after adding, moving, or editing documentation.
