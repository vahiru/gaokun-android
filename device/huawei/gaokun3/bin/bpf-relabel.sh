#!/vendor/bin/sh
# 已退役（不再随镜像安装，见device.mk）。
# 内核已通过linux-patches:patches/core/0002修复bpffs标签问题；此外在SELinux enforcing模式下，
# vendor_init.te的neverallow（entrypoint/execute_no_trans）禁止以vendor_init域执行vendor脚本。
# 以下保留原脚本供旧内核参考。
#
# 修正/sys/fs/bpf各子目录的SELinux标签：
# 主线kernel/bpf/inode.c在inode创建时调用security_inode_init_security()急切继承父目录标签fs_bpf，
# 绕过system/sepolicy/private/genfs_contexts的惰性子路径标注，导致ClatCoordinator
# （packages/modules/Connectivity/service/jni/com_android_server_connectivity_ClatCoordinator.cpp
# 的verifyClatPerms()）校验标签字符串失败并使system_server反复崩溃。
# 触发时机：挂接在system/core/rootdir/init.rc的bpf-progs-loaded之后、zygote启动之前。
# 先检查net_shared标签，若内核惰性genfscon已生效则直接退出，避免无谓的chcon -R触发大量AVC拒绝。
PROBE=/sys/fs/bpf/net_shared
WANT=u:object_r:fs_bpf_net_shared:s0
CUR=$(ls -Zd "$PROBE" 2>/dev/null | awk '{print $1}')

if [ "$CUR" = "$WANT" ]; then
    log -t bpfrelabel "标签已正确（${CUR}）—— 内核惰性 genfscon 正常，不做任何事"
    exit 0
fi

log -t bpfrelabel "标签不对（实际 [$CUR] 期望 [$WANT]）—— 内核多半没带 linux-patches:patches/core/0002，开始修正"

for d in cputimeinstate loader memevents net_private net_shared netd_readonly netd_shared tethering uprobestats vendor; do
    p="/sys/fs/bpf/$d"
    [ -d "$p" ] || continue
    # -R递归修正：genfscon采用最长前缀匹配，子路径继承同一标签。
    chcon -R "u:object_r:fs_bpf_$d:s0" "$p" 2>/dev/null ||
        log -t bpfrelabel "chcon 失败: $p"
done

log -t bpfrelabel "bpf 标签修正完毕: $(ls -Zd /sys/fs/bpf/net_shared 2>/dev/null)"
