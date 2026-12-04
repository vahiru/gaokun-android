# patches/bakasu/

本目录存放对**BakaSU**（KernelSU的分支，原名ReSukiSU；在[`scripts/kernel-setup-bakasu.sh`](../../scripts/kernel-setup-bakasu.sh)中固定上游提交`903493e7`）的本地补丁。脚本以`git apply`将这些补丁打入`<内核树>/KernelSU/`，因此补丁内的文件路径均相对于BakaSU仓库根目录（`kernel/...`）。

目前没有本地补丁。此前的4个补丁均已进入BakaSU上游，`903493e7`已包含：

| 原补丁 | 说明 | 上游提交 |
|---|---|---|
| `0001` | 主线已移除`strncpy()`，改用`strscpy()`、`strscpy_pad()`与`memcpy()` | `903493e7`（Baka-SU/BakaSU#692） |
| `0002` | Linux 7.3起，arm64原生系统调用的第一个参数取自`regs->orig_x0` | `a769d962`（读取）、`2e7f5925`（Baka-SU/BakaSU#693，改写） |
| `0003` | 装入修改后的SELinux策略时，报告新的策略序号 | `7ae97867` |
| `0004` | 将`module_blacklist`变量改名，不再遮蔽要查找的内核符号 | `ab857f44`（Baka-SU/BakaSU#694） |

## 管理器

BakaSU内核的UAPI版本为6，与ReSukiSU v4.2.0-rc3管理器（UAPI 4）不兼容，需要使用对应的BakaSU管理器。管理器的包名仍为`com.resukisu.resukisu`。
