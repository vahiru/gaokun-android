# patches/bakasu/

本目录存放对**BakaSU**（KernelSU的分支，原名ReSukiSU；在[`scripts/kernel-setup-bakasu.sh`](../../scripts/kernel-setup-bakasu.sh)中固定上游提交`7b65bde0`）的本地补丁。脚本以`git apply`将这些补丁打入`<内核树>/KernelSU/`，因此补丁内的文件路径均相对于BakaSU仓库根目录（`kernel/...`）。

这4个补丁打在`7b65bde0`上的结果，与在Linux 7.4上验证过的构建完全相同。

## 补丁列表

| 补丁 | 说明 |
|---|---|
| `0001` | 主线已移除`strncpy()`，`allowlist.c`、`apk_sign.c`、`throne_tracker.c`与`dispatch.c`链接失败。在`kernel/compat/kernel_compat.h`中，内核没有`strncpy()`时提供语义相同的`ksu_compat_strncpy()`。由原`patches/resukisu/0002`改写而来 |
| `0002` | Linux 7.3起，arm64原生系统调用的包装函数从`regs->orig_x0`取第一个参数，兼容（32位）调用仍取`regs->regs[0]`。读取原生调用的第一个参数时改用`orig_x0`；改写第一个参数时两个寄存器同时写入，否则获准的32位进程执行`su`时虽取得root身份，`exec`却会失败。对应上游KernelSU的`9ae6e65aa88a` |
| `0003` | KernelSU装入修改后的SELinux策略时，向netlink与SELinux状态页报告的策略序号为0，新策略也沿用原来的`latest_granting`，用户态AVC（libselinux）因此察觉不到策略已经更新。改为使用`latest_granting + 1`并报告该序号。对应上游KernelSU的`28db74f6f469` |
| `0004` | KernelSU用与内核同名的静态变量`module_blacklist`保存查到的内核符号地址。内置KernelSU且开启`CONFIG_KALLSYMS_ALL`时，按名称查找会取到KernelSU自己的变量，内核的模块黑名单因此从未被扩展。将KernelSU的变量改名 |

## 管理器

BakaSU内核的UAPI版本为6，与ReSukiSU v4.2.0-rc3管理器（UAPI 4）不兼容，需要使用对应的BakaSU管理器。管理器的包名仍为`com.resukisu.resukisu`。
