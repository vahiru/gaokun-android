# Android 17上的Turnip：基于meson2hermetic生成Mesa的构建规则

状态：**现行**（1.0.0-rc.3起随Android 17发布构建使用）。

Android 17的`external/mesa3d`是AOSP的26.1.0-devel快照，其中的`Android.bp`不含`freedreno` / `turnip`。本项目采用上游生成器`meson2hermetic`（`meson convert`），在上游Android配置基础上加入`gaokun_turnip`目标，一次性生成整棵Mesa的`Android.bp`，直接产出`cc_library_shared "vulkan.freedreno"`。

Mesa由[gaokun3-dev/mesa](https://github.com/gaokun3-dev/mesa)提供：上游Mesa加上本项目的提交、meson2hermetic配置与生成好的`Android.bp`，由local manifest钉在`external/mesa3d`，构建时不再重新生成。改动影响构建规则时（`meson.build`、`gaokun3/`中的配置，或更换基线），在该仓库的检出中重新生成，生成结果单独提交：

```bash
bash gaokun3/gen-android-bp.sh                    # 约20秒，不执行m
bash gaokun3/gen-android-bp.sh --tree ~/crdroid   # 另在整棵源码树中核对模块引用（约1–3分钟）
```

语法检查使用源码树中的`prebuilts/build-tools/linux-x86/bin/bpfmt`。在单独的检出中运行时，用`--tree`或环境变量`BPFMT`指定，否则跳过语法检查。

## 1. 基线

| 项目 | 详情 |
| --- | --- |
| 当前基线 | 上游`mesa-26.3.1`（分支`mesa-26.3.1-gaokun3`） |
| 此前的基线 | AOSP `platform/external/mesa3d`的`875160ed`（`android-17.0.0_r1`，26.1.0-devel，分支`android-17.0.0_r1-gaokun3`）。其上携带的12个上游回移提交已包含在26.3.1中；ANB延迟绑定改由上游`c22e4022a86`实现（见[`gpu-turnip.md`](gpu-turnip.md)） |
| 生成配置 | 上游MR !42932（26.3起）把Android配置合入`src/gfxstream/hermetic/android/`；`gaokun3/`中的配置以它为基础 |
| AOSP的改动 | 只带入删除基于make的构建文件（AOSP `cbdd6b74cb2`，`android/Android.mk`会使构建失败）。AOSP树中的`LICENSE`由`licenses/`中的文本代替；`METADATA`、`OWNERS`、Fuchsia构建文件与检入的gfxstream代码生成结果不参与本设备的构建 |

## 2. 生成方案设计

采用`gurchetansingh/mesonbuild`的`meson2hermetic`分支（固定在提交`1217e6125d76`），将`gaokun_turnip`与上游`gfxstream` / `lavapipe`配置一起运行`meson convert`，一次性生成整棵树的`Android.bp`：
* **避免模块重名冲突**：Turnip依赖的`mesa_util`、`vulkan_runtime`、`nir`、`compiler`等公共模块与其他配置共用，由生成器在同一平台下通过`select()`自动求并集，模块名保持闭合。
* **静态库依赖自动传递**：生成器直接生成`cc_library_shared "vulkan.freedreno"`。
* **后处理**（`postprocess.py`）：为`vulkan.freedreno`补齐`compile_multilib: "64"`；让静态driconf表（`driconf_static.h`）同时读取`00-turnip-defaults.conf`。26.2起各驱动的driconf文件分散在各自目录中，Soong的filegroup又不能按平台选择，生成器只保留了lavapipe配置的那一份，缺了这一步Turnip在Android上会失去全部应用条目（包括微信与原神的条目）。

## 3. 生成管线（`gaokun3/`）

| 步骤 | 操作内容 | 对应文件 |
| --- | --- | --- |
| 1 | 检查`VERSION`为`26.3.*`、`python3 >= 3.11`（需标准库`tomllib`）且工作区没有改动 | [`gaokun3/gen-android-bp.sh`](https://github.com/gaokun3-dev/mesa/blob/mesa-26.3.1-gaokun3/gaokun3/gen-android-bp.sh) |
| 2 | 按固定SHA浅克隆生成器至`~/.cache/gaokun-mesa/mesonbuild-<SHA>`（或由`--generator`指定本地路径） | 同上 |
| 3 | 清理带`The Magma GPU Project`头部的旧生成文件，执行`meson convert` | [`gaokun3/aosp_mesa3d.toml`](https://github.com/gaokun3-dev/mesa/blob/mesa-26.3.1-gaokun3/gaokun3/aosp_mesa3d.toml)、`gaokun3/dependencies.toml`、上游的`platforms.toml`与`gfxstream_workaround.txt` |
| 4 | 后处理（见上文） | [`gaokun3/postprocess.py`](https://github.com/gaokun3-dev/mesa/blob/mesa-26.3.1-gaokun3/gaokun3/postprocess.py) |
| 5 | 运行`bpfmt -l`检查语法 | `gaokun3/gen-android-bp.sh` |
| 6 | 运行`check-output.py`验证模块闭合性、编译参数与静态driconf表 | [`gaokun3/check-output.py`](https://github.com/gaokun3-dev/mesa/blob/mesa-26.3.1-gaokun3/gaokun3/check-output.py) |

### 3.1 关键配置项（`gaokun3/`）

* **`aosp_mesa3d.toml`**：以上游`src/gfxstream/hermetic/android/aosp_mesa3d.toml`为基础，`aosp_reference_embedded_drivers`（msm与KGSL）换成`gaokun_turnip`（仅`android_arm64`，`vulkan-drivers = "freedreno"`，`freedreno-kmds = "msm"`，关闭EGL / GBM / GL，GLES由ANGLE提供）。
  * `gaokun_turnip`与`aosp_reference_drivers`均设置`platform-sdk-version = 37`：一方面避免同一`Android.bp`的`"android"`与`("arm64","android")`分支出现`-DANDROID_API_LEVEL`宏重定义，另一方面确保`ANDROID_STRICT`下按API 36与37放行的扩展（如`VK_KHR_maintenance7`、`VK_KHR_maintenance8`、`VK_KHR_robustness2`，见`src/vulkan/util/vk_extensions.py`）正常暴露。
  * 两者都开启zlib、关闭zstd（上游配置中zlib关闭），使着色器磁盘缓存仍可压缩，且只依赖SP-HAL可以加载的`libz`。
  * 许可证文本取自`licenses/`；手写的gfxstream兼容模块直接使用上游目录中的`gfxstream_workaround.txt`。
* **`dependencies.toml`**：在上游文件基础上移除`libzstd`。生成器只要在`dependencies.toml`中查到条目就会无条件置`is_found = True`，而vendor分区的`libzstd`未标记`same_process_hal_file`，在SELinux enforcing下会导致应用进程加载Turnip失败。

### 3.2 提交

每个基线一个分支，命名为`<基线>-gaokun3`，当前为`mesa-26.3.1-gaokun3`。换基线时新建分支，旧分支不强制推送，以免旧版本local manifest钉住的提交失效。基线之上依次为尚未合入上游的提交、本项目的通用修改、只针对Android或个别应用的修改、Android构建所需的调整、meson2hermetic配置（`gaokun3: Add the meson2hermetic configuration`）与生成的`Android.bp`（`gaokun3: Regenerate the Android.bp files`）；此后的提交追加在末尾，换基线时再按此顺序整理。

| 提交 | 来源 | 作用 |
| --- | --- | --- |
| `tu: Check the copied plane for R8G8 tile layout in image copies`至`freedreno/fdl: Support P010 formats`（6个） | 上游MR !45721（尚未合入） | Turnip支持P010（`VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16`），配合`minigbm`开启10-bit视频零拷贝渲染 |
| `tu: Allow preemption on a6xx and expose the realtime queue priority` | 本项目 | msm上的A6xx队列也声明`MSM_SUBMITQUEUE_ALLOW_PREEMPT`；内核有多个ring时声明REALTIME队列优先级。依赖上游`ebdcf841`（26.2起包含），必须与`linux-patches:patches/drm/0011`同时发布（详见[`gpu-turnip.md`](gpu-turnip.md)） |
| `ir3: Write zero for undefined phi sources` | 本项目 | φ的来源是未定义值时，ir3在前驱块末尾写入0，与`emit_undef()`对其他未定义值的处理一致；修正读取未初始化变量的应用（如小米天气）读到寄存器中的残留值（详见[`gpu-turnip.md`](gpu-turnip.md)第十节） |
| `vulkan,tu: Drop waits on binary semaphores nothing will signal` | 本项目 | 新增driconf选项`tu_drop_unsignaled_binary_waits`，只对微信打开：丢弃对没有signal的二值信号量的等待，避免微信的Impeller重复等待acquire信号量时卡死在`vkQueueSubmit`（详见[`gpu-turnip.md`](gpu-turnip.md)） |
| `tu: Add tu_dont_care_as_store and enable it for Genshin Impact` | 本项目 | 新增driconf选项`tu_dont_care_as_store`（应用传入的`STORE_OP_DONT_CARE`按`STORE_OP_STORE`处理），与`tu_dont_care_as_load`一起只对原神的国际服、国服和B服打开，修正水面在部分帧中消失；`tu_dont_care_as_load`也改为只作用于应用传入的附件（详见[`gpu-turnip.md`](gpu-turnip.md)） |
| `android: remove make-based build files again` | AOSP `cbdd6b74cb2` | 删除`android/Android.mk`与`android/mesa3d_cross.mk` |

26.2起driconf选项由各驱动的`*_drirc_gen.py`声明，选项名带驱动前缀（`tu_`），应用条目在`src/freedreno/vulkan/00-turnip-defaults.conf`中；26.1基线上对应的选项名为`vk_drop_unsignaled_binary_waits`、`vk_dont_care_as_store`与`vk_dont_care_as_load`。

## 4. 构建与实机验证要点

1. **符号导出检查**：`llvm-readelf --dyn-syms vulkan.freedreno.so`需包含`HMI`与`vk_icdGetInstanceProcAddr`。
2. **安装路径与SELinux标签**：产物位于`/vendor/lib64/hw/vulkan.freedreno.so`（32位不编译），由`sepolicy/file_contexts`标记为`same_process_hal_file`。
3. **上机验证**：运行`scripts/verify-turnip.sh`确认GLES渲染器为`Turnip Adreno (TM) 690`、SMMU fault为0、截屏正常，并按[`gaming.md`](gaming.md)回归主流3D游戏。
