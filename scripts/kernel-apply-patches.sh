#!/usr/bin/env bash
# 把本仓 patches/kernel/ 下的内核补丁应用到一棵内核树。
#
# ★ 为什么需要这个脚本：patches/ 下的内核补丁长期以来【没有任何消费者】——
#   全靠人在构建机上手动 git apply。本会话已经为此付过一次代价：
#   两个 DTS 改动只活在构建机工作区里、从未入库（提交 ee5eca9 才补上）。
#   没有消费者的东西一定会漂。
#
# 用法：
#   bash scripts/kernel-apply-patches.sh /path/to/linux
#   bash scripts/kernel-apply-patches.sh /path/to/linux --check   # 只检查，不改动
#   bash scripts/kernel-apply-patches.sh /path/to/linux --verify  # ★ 精确核对：从 HEAD 起临时 worktree
#                                                                 #   按本表打满，逐文件与真实树比 md5
#
# 幂等：已经打上的补丁会被跳过（用反向 --check 判定），所以可以反复跑。
#
# ★★ 基线：mainline【v7.2.9 stable】（git.kernel.org stable 仓库的 tag v7.2.9 = 5fce161649b4）
#    + gaokun-buildbot 那一层（19 个提交，git am -3），本表打在它上面。
#
# ⚠️★ --check 在【已经打满】的树上有一个已知盲区：叠加补丁里靠前的那个
#    （如 kernel/dts/0004 删掉后摄节点、kernel/dts/0005 又在同一位置写回）反向 --check 对不上，会被报成"打不上"，
#    而树其实是对的。--verify 没有这个问题：它不逐个判定，而是把整条链在干净 worktree 上重放，
#    然后问"每个被补丁碰过的文件，真实树里的与重放出来的是否逐字节相同"。
set -uo pipefail

REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
TREE=${1:-}
MODE=${2:-apply}

[ -n "$TREE" ] || { echo "用法: $0 <内核树路径> [--check]" >&2; exit 2; }
[ -f "$TREE/Makefile" ] && [ -d "$TREE/kernel" ] || {
    echo "✗ $TREE 看着不像内核树（缺 Makefile 或 kernel/）" >&2; exit 2; }

# ⚠️ 只列发版内核补丁（按 patches/kernel/<子系统>/ 分组，各子系统修改的文件集正交，子系统内部按本地编号 0001..NNNN 排列）。
#    每个补丁的背景、技术说明与上游状态均见补丁文件自身的 commit message 及 Origin / Upstream-Status trailer。
#    其余补丁归属各自目录：patches/android/（crdroid-tree-fixes.py）、patches/mesa/（mesa-a17/regen.sh）、
#    patches/libcamera/（setup-libcamera-tree.sh）、patches/resukisu/（kernel-setup-resukisu.sh）。
KPATCHES=(
    # ─── 1. kernel/core：核心内核、Android 基础支撑（ashmem / xt_quota2 / bpffs / SELinux）、架构与通用子系统 ───
    # 0006 引入 CONFIG_ARM64_USER_MMAP_WINDOW_39（kernel-config-android.sh 开启并断言）；
    # 0008与patches/android/frameworks-base/0010、system-core/0003配套。
    # 0010取自ACK：system_server（uid 1000，持有CAP_SYS_NICE）须能迁移不以uid 1000运行的进程（各应用及shell等系统uid），涉及cpuset/cpu/blkio的v1分组。
    # 0011让设备树温区的被动降频点按ACPI的被动降温公式判断趋势，系数由kernel/dts/0032给出。
    kernel/core/0001-efi-pstore-register-backend-when-efivars-ops-arrive-.patch
    kernel/core/0002-bpf-inode-label-bpffs-lazily-for-android-genfscon.patch
    kernel/core/0003-remoteproc-qcom-ratelimit-repeat-handover-error.patch
    kernel/core/0004-staging-android-port-ashmem-from-ack.patch
    kernel/core/0005-netfilter-port-xt-quota2-from-ack.patch
    kernel/core/0006-arm64-user-mmap-window-39-bits-on-48-bit-page-tables.patch
    kernel/core/0007-selinux-netlink-route-remap-getlink-getneigh-priv-perms.patch
    kernel/core/0008-kernel-report-a-set-release-to-android-apps.patch
    kernel/core/0009-misc-fastrpc-fix-context-leak-and-hang-on-signal-interrupted-invoke.patch
    kernel/core/0010-cgroup-relax-permissions-on-moving-tasks-between-cgroups.patch
    kernel/core/0011-thermal-of-Let-passive-trips-follow-the-ACPI-passive-cooling-equation.patch

    # ─── 1b. kernel/iommu：arm-smmu-qcom（SC8280XP的CP非像素上下文，供iris硬件编码）───
    # 只改arm-smmu-qcom.c并新增include/linux/qcom_iommu_cp_nonpixel.h，与其它子系统正交。
    # kernel/iris/0013依赖这里先建立CP非像素bank；iris映射ARP之前不映射任何东西。
    kernel/iommu/0001-iommu-arm-smmu-qcom-add-the-SC8280XP-CP-non-pixel-context.patch
    # 0002让CB15只在第一个映射建立时编程（编程过程先写SCTLR=0，不能在另一路编码进行中重写），映射前检查窗口与对齐，
    # 映射可跨越叶页表；供kernel/iris/0034的多路编码使用。
    kernel/iommu/0002-iommu-arm-smmu-qcom-keep-the-CP-non-pixel-bank-live-across-several-mappings.patch

    # ─── 2. kernel/pcie-pm：PCIe、NVMe、cpuidle、系统休眠与唤醒基础设施 ───
    # 深度待机与 PCIe / NVMe 恢复处理详见 docs/dev/deep-sleep.md。
    # 0003 依赖 0001（L2 下保留 PCIe-MEM active-only 投票）；0011–0012 与 kernel/dts/0021、kernel/wifi/0027 配套。
    # 0013让SC8280XP的PCIe控制器把所有事务都当作需要snoop，见docs/dev/hardware.md。
    kernel/pcie-pm/0001-PCI-qcom-keep-an-active-only-PCIe-MEM-vote-in-L2-on-SC8280XP.patch
    kernel/pcie-pm/0002-serial-qcom-geni-add-force-suspend-resume-to-system-sleep-callbacks.patch
    kernel/pcie-pm/0003-PCI-Allow-D3-for-native-hotplug-capable-Root-Ports-on-non-x86-platforms.patch
    kernel/pcie-pm/0004-PCI-dwc-keep-the-host-up-if-the-link-fails-on-resume.patch
    kernel/pcie-pm/0005-PCI-dwc-retry-a-link-that-doesn-t-come-back-on-resume.patch
    kernel/pcie-pm/0006-PCI-dwc-panic-if-the-link-to-the-NVMe-disk-is-lost-on-resume.patch
    kernel/pcie-pm/0007-nvme-panic-when-a-disk-is-marked-dead.patch
    kernel/pcie-pm/0008-PCI-qcom-resume-the-SC8280XP-controllers-in-parallel.patch
    kernel/pcie-pm/0009-PCI-dwc-abort-suspend-when-a-device-has-signalled-PME.patch
    kernel/pcie-pm/0010-cpuidle-psci-wait-after-a-denied-cluster-request-in-s2idle.patch
    kernel/pcie-pm/0011-PCI-Add-support-for-PCIe-WAKE-interrupt.patch
    kernel/pcie-pm/0012-PM-sleep-disarm-wake-IRQs-before-resuming-device-IRQs.patch
    kernel/pcie-pm/0013-PCI-qcom-Override-NO_SNOOP-attribute-for-SC8280XP-platforms.patch

    # ─── 3. kernel/wifi：ath11k、mac80211 与 MHI ───
    # 0012–0026 叠在 0002–0011 之上（0017、0023 修改 0011 引入的辅助函数；0025 覆盖 0023–0024 之后的失败路径）。
    kernel/wifi/0001-bus-mhi-keep-firmware-images-across-power-cycles-for-ath11k.patch
    kernel/wifi/0002-wifi-ath11k-keep-the-HAL-when-crash-recovery-fails.patch
    kernel/wifi/0003-wifi-ath11k-dont-reap-rings-that-crash-recovery-frees-on-suspend.patch
    kernel/wifi/0004-wifi-ath11k-keep-firmware-crash-recovery-away-from-system-suspend.patch
    kernel/wifi/0005-wifi-ath11k-hand-a-firmware-crash-found-on-resume-to-crash-recovery.patch
    kernel/wifi/0006-wifi-ath11k-stay-awake-for-a-while-after-crash-recovery.patch
    kernel/wifi/0007-wifi-ath11k-arm-the-WoW-disconnect-events-only-when-connected.patch
    kernel/wifi/0008-wifi-mac80211-clear-the-suspending-flag-when-the-driver-fails-to-suspend.patch
    kernel/wifi/0009-wifi-ath11k-keep-the-system-awake-while-a-scan-runs.patch
    kernel/wifi/0010-wifi-ath11k-retry-the-suspend-when-the-firmware-declines-WoW.patch
    kernel/wifi/0011-wifi-ath11k-end-a-reset-that-has-no-radio-to-restart.patch
    kernel/wifi/0012-wifi-ath11k-clear-the-started-flag-of-a-stopped-shadow-timer.patch
    kernel/wifi/0013-wifi-mac80211-set-RX-block-ack-sessions-up-again-after-WoWLAN.patch
    kernel/wifi/0014-wifi-ath11k-keep-the-registered-hw-when-a-restart-fails.patch
    kernel/wifi/0015-wifi-ath11k-don-t-disable-the-PCI-interrupts-twice.patch
    kernel/wifi/0016-wifi-ath11k-reset-again-when-the-firmware-crashes-during-a-restart.patch
    kernel/wifi/0017-wifi-ath11k-back-off-from-a-firmware-crash-loop-then-give-up.patch
    kernel/wifi/0018-wifi-ath11k-don-t-fail-the-removal-of-a-station.patch
    kernel/wifi/0019-wifi-mac80211-shut-down-RX-BA-session-timer-on-teardown.patch
    kernel/wifi/0020-wifi-ath11k-fix-locking-problem-in-ath11k_dp_rx_tid_del_func.patch
    kernel/wifi/0021-wifi-ath11k-avoid-IDR-mutation-during-pending-mgmt-TX-cleanup.patch
    kernel/wifi/0022-wifi-ath11k-avoid-IDR-mutation-during-vif-mgmt-TX-cleanup.patch
    kernel/wifi/0023-wifi-ath11k-don-t-fail-a-restart-on-a-firmware-crash.patch
    kernel/wifi/0024-wifi-ath11k-clear-CRASH_FLUSH-only-after-recovery-rebuilds-the-rings.patch
    kernel/wifi/0025-wifi-ath11k-cover-a-restart-that-fails-and-a-suspend-that-fails-after-it.patch
    kernel/wifi/0026-wifi-ath11k-handle-a-failed-power-up-in-a-reset.patch
    kernel/wifi/0027-wifi-ath11k-keep-the-system-awake-briefly-after-a-WoW-wakeup.patch
    kernel/wifi/0028-wifi-ath11k-report-the-boottime-of-beacons-and-probe-responses.patch

    # ─── 4. kernel/ec-usb：华为高鲲 EC、电池、Type-C UCSI、USB Gadget、xHCI 与 dwc3 ───
    # 0009 与 USB 端口 HAL（device/huawei/gaokun3/usb）配套；0010 与 kernel/dts/0015 配套；
    # 0011 引入 CONFIG_USB_ANDROID_USB_STATE=y（kernel-config-android.sh 开启并断言）。
    kernel/ec-usb/0001-power-supply-gaokun-battery-decode-status-bits-and-capacity-level.patch
    kernel/ec-usb/0002-platform-arm64-gaokun-ec-report-initial-lid-state.patch
    kernel/ec-usb/0003-usb-typec-ucsi-restore-the-USB-data-check-on-partner-change.patch
    kernel/ec-usb/0004-usb-typec-ucsi-huawei_gaokun-set-the-number-of-ports-at-probe.patch
    kernel/ec-usb/0005-usb-typec-ucsi-huawei_gaokun-report-HPD-when-leaving-DP-alt-mode.patch
    kernel/ec-usb/0006-usb-typec-ucsi-huawei_gaokun-dont-block-the-EC-notifier.patch
    kernel/ec-usb/0007-usb-typec-ucsi-huawei_gaokun-set-the-orientation-before-DP.patch
    kernel/ec-usb/0008-usb-typec-ucsi-huawei_gaokun-resend-dropped-GET_CONNECTOR_STATUS.patch
    kernel/ec-usb/0009-usb-typec-ucsi-huawei_gaokun-leave-the-usb_0-role-to-userspace.patch
    kernel/ec-usb/0010-platform-arm64-huawei-gaokun-ec-disable-the-IRQ-across-suspend.patch
    kernel/ec-usb/0011-usb-gadget-add-android_usb-class-for-UsbDeviceManager.patch
    kernel/ec-usb/0012-usb-gadget-configfs-take-none-as-unbind-and-wait-for-an-absent-UDC.patch
    kernel/ec-usb/0013-platform-arm64-huawei-gaokun-ec-report-the-real-lid-state-on-resume.patch
    kernel/ec-usb/0014-usb-xhci-don-t-fail-system-suspend-on-a-dead-host.patch
    kernel/ec-usb/0015-platform-arm64-huawei-gaokun-ec-use-an-edge-triggered-IRQ-while-suspended.patch
    kernel/ec-usb/0016-power-supply-huawei-gaokun-battery-report-temperature.patch
    kernel/ec-usb/0017-usb-typec-ucsi-huawei_gaokun-acknowledge-USB-events-after-a-failed-init.patch
    kernel/ec-usb/0018-usb-typec-ucsi-add-a-quirk-to-retry-the-initialization-after-a-timeout.patch
    kernel/ec-usb/0019-usb-typec-ucsi-huawei_gaokun-retry-the-initialization-after-a-timeout.patch
    kernel/ec-usb/0020-usb-xhci-fail-system-suspend-while-a-USB2-port-is-resuming.patch
    kernel/ec-usb/0021-usb-dwc3-qcom-legacy-don-t-lose-a-remote-wakeup-during-system-suspend.patch

    # ─── 5. kernel/drm：DRM 核心、MSM DPU 色彩与平面、DSI PHY、Himax 面板、MSM GPU ───
    # 显示色彩详见 docs/dev/display-color.md。0003 与 kernel/dts/0017 配套；
    # 0005 依赖 0004 并与 android/drm-hwcomposer/0002 配套；
    # 0007 与 android/drm-hwcomposer/0001 配套。
    # 0016 需要 mesa/0012（Turnip VSC 修正）：内核报告抢占后 Turnip 走 a6xx 抢占路径。
    # 0018 给 DSPP 加 3D LUT；0019 依赖 0005、0018，把工厂校准从 PCC 矩阵换成 3D LUT 的两个存储体。
    kernel/drm/0001-drm-crtc-drop-racy-BUG_ON-in-fence_to_crtc.patch
    kernel/drm/0002-drm-msm-dsi-phy-7nm-reapply-bonded-pll-init-reverting-5de981b7db.patch
    kernel/drm/0003-drm-panel-himax-hx83121a-read-the-panel-from-the-board-s-ID-pins.patch
    kernel/drm/0004-drm-msm-dpu-fix-the-CTM-to-PCC-coefficient-conversion.patch
    kernel/drm/0005-drm-msm-dpu-apply-the-gaokun3-factory-panel-calibration.patch
    kernel/drm/0006-drm-msm-dpu-dither-8-bpc-panels.patch
    kernel/drm/0007-drm-msm-dpu-expose-ABGR-and-XBGR-2101010-on-planes.patch
    kernel/drm/0008-drm-panel-himax-hx83121a-report-a-linear-backlight-scale.patch
    kernel/drm/0009-drm-msm-fix-barriers-accessing-ctx-vm.patch
    kernel/drm/0010-drm-msm-rework-queuelock.patch
    kernel/drm/0011-drm-msm-synchronize-vm-creation-on-ctxlock.patch
    kernel/drm/0012-drm-msm-gem-validate-lazy-vm-in-gem_new.patch
    kernel/drm/0013-drm-msm-allow-lazy-vm-creation-to-fail.patch
    kernel/drm/0014-drm-msm-fix-sched_prio-inversion-within-a-ring.patch
    kernel/drm/0015-drm-msm-a6xx-reset-preemption-records-across-suspend.patch
    kernel/drm/0016-drm-msm-a6xx-enable-preemption-on-a690.patch
    kernel/drm/0017-drm-msm-reset-the-gpu-when-a-preemption-times-out-on-an-idle-ring.patch
    kernel/drm/0018-drm-msm-dpu-add-the-DSPP-3D-LUT-of-sc8280xp.patch
    kernel/drm/0019-drm-msm-dpu-load-the-gaokun3-factory-calibration-into-the-3D-LUT.patch
    kernel/drm/0020-drm-panel-himax-hx83121a-report-the-panel-orientation.patch
    kernel/drm/0021-drm-panel-himax-hx83121a-swap-the-panel-s-width-and-height-in-mm.patch
    kernel/drm/0022-drm-panel-himax-hx83121a-let-userspace-choose-the-CABC-mode.patch
    kernel/drm/0023-drm-msm-dpu-clear-the-DSPP-pointer-when-no-DSPP-is-assigned.patch
    kernel/drm/0024-drm-msm-dpu-clear-the-DSC-blocks-left-by-a-previous-reservation.patch
    kernel/drm/0025-drm-msm-dpu-only-reassign-resources-when-the-encoder-is-reprogrammed.patch

    # ─── 6. kernel/iris：qcom-iris视频编解码驱动 ───
    # 配套 DT 见 kernel/dts/0009–0010、0026、0035；需 CONFIG_VIDEO_QCOM_IRIS=y、CONFIG_VIDEO_QCOM_VENUS 不设。
    # 0009叠在0006之上；0012需与patches/mesa/0002及patches/android/minigbm/0001、v4l2-codec2/0004一起生效。
    kernel/iris/0001-media-iris-irq-thread-skips-hw-access-after-power-off.patch
    kernel/iris/0002-media-iris-fail-firmware-boot-on-invalid-uc_region.patch
    kernel/iris/0003-media-iris-venus-compatible-decoder-capture-g_fmt.patch
    kernel/iris/0004-media-iris-take-core-lock-when-scanning-the-instance-list.patch
    kernel/iris/0005-media-iris-flush-all-on-capture-streamoff-except-drc.patch
    kernel/iris/0006-media-iris-gen1-decoder-seek-mode-switch.patch
    kernel/iris/0007-media-iris-no-output-flush-on-eos.patch
    kernel/iris/0008-media-iris-restore-rc2-stop-check-reverting-0ac05c4.patch
    kernel/iris/0009-media-iris-configure-output-after-flush-before-first-capture-streamon.patch
    kernel/iris/0010-media-iris-gen1-recover-from-firmware-watchdog.patch
    kernel/iris/0011-media-iris-keep-decoder-crop-across-capture-s_fmt.patch
    kernel/iris/0012-media-iris-gen1-decode-10-bit-to-p010.patch
    # 0013把编码器ARP走kernel/iommu/0001建立的CP非像素bank（需先打iommu/0001；没有该上下文的平台不受影响）。
    kernel/iris/0013-media-iris-route-the-encoder-ARP-through-the-CP-non-pixel-context.patch
    # 0014/0015修gen1编码器的档次/级别HFI值与时间戳单位，与CP非像素工作无关，改动文件互不重叠。
    kernel/iris/0014-media-iris-map-gen1-encoder-profile-and-level-to-HFI-values.patch
    kernel/iris/0015-media-iris-send-the-gen1-encoder-timestamp-in-microseconds.patch
    # 0016回移主线的强制关键帧控制（v4l2_codec2设不上FORCE_KEY_FRAME就判编码失败）；
    # 0017让gen1编码器按原始尺寸读输入、按可见尺寸出码流（宽度不是128的倍数时不再带出填充）；
    # 0018清零gen1的EMPTY_BUFFER包。三者都叠在0013–0015之上。
    kernel/iris/0016-media-iris-add-request-key-frame-support-for-encoder.patch
    kernel/iris/0017-media-iris-send-the-raw-and-visible-frame-sizes-to-the-gen1-encoder.patch
    kernel/iris/0018-media-iris-zero-the-gen1-empty-buffer-packets.patch
    # 0019让解码器采用客户端在S_FMT中设置的输入缓冲区大小，限定在分辨率所需的下限（不低于720p）与原来的最坏值之间；
    # 客户端填0时仍为最坏值。android/v4l2-codec2/0011依赖0019：缺少0019时，
    # 1080p及以下的硬件解码与1080p以上的VP9硬件解码会在启动时报错。
    kernel/iris/0019-media-iris-let-the-decoder-client-size-its-input-buffers.patch
    # 0020在SC8280XP上让iris上电期间持有7000 µs的CPU延迟请求，CPU簇不再进入AOSS级休眠（视频硬件在这一级中途挂起），
    # 仍可进入只断APSS的簇状态（需DT提供）。
    kernel/iris/0020-media-iris-keep-the-CPU-cluster-out-of-AOSS-level-idle.patch
    # 0021让gen1编码器在GOP长度为0时向固件发最长的帧内间隔（原来丢掉这一属性，固件把每帧都编成帧内帧）。
    # android/v4l2-codec2/0013依赖0021：缺少0021时每帧都会成为关键帧。
    kernel/iris/0021-media-iris-gen1-honour-a-GOP-size-of-0.patch
    # 0022回移主线的实例引用计数（中断线程处理某个会话的包时，close()不能释放这个实例）。
    # 0023让flush或停流期间对不上号的FBD不再把会话置为错误（VP9在CAPTURE停流的FLUSH_ALL之后会回一个不带缓冲地址的
    # 输出包，force-stop时报error in ftb done）；0024在iris_close()释放m2m上下文之前标记会话正在关闭，gen1的响应
    # 处理不再触碰它；0025让编码器不带码流返回的帧、被拒的命令留下限速告警；0026让正在关闭的解码会话在OUTPUT停流时
    # 完整停止（seek_mode=1时进程退出，原来只flush，SESSION_END被固件拒绝）。0023–0026依次叠加，0026依赖0024的标记。
    kernel/iris/0022-media-iris-reference-count-video-instances.patch
    kernel/iris/0023-media-iris-gen1-do-not-fail-the-session-on-a-late-buffer-return.patch
    kernel/iris/0024-media-iris-gen1-keep-firmware-responses-off-a-closing-instance-s-m2m-context.patch
    kernel/iris/0025-media-iris-gen1-log-encoder-frames-that-come-back-without-bitstream.patch
    kernel/iris/0026-media-iris-gen1-stop-a-closing-decoder-session-at-OUTPUT-streamoff.patch
    # 0027–0033整理固件恢复：错误状态下的打开返回-EBUSY，SYS_INIT失败时由初始化自己拆除核心（原来在半启动的固件上
    # 再次初始化，引用泄漏到重启）；重载期间持有运行时PM引用；热启动失败升级为固件重载；命令写入时运行时恢复失败不再
    # 多放一次引用；启动、关闭与重载失败时记录寄存器与原因；冷启动前清零启动握手寄存器；重载任务改在可冻结的工作队列上。
    # 依次叠加，叠在0022–0026之上。
    kernel/iris/0027-media-iris-do-not-load-the-firmware-on-top-of-a-core-in-error-state.patch
    kernel/iris/0028-media-iris-keep-the-device-runtime-active-while-reloading-the-firmware.patch
    kernel/iris/0029-media-iris-reload-the-firmware-when-a-warm-boot-fails.patch
    kernel/iris/0030-media-iris-do-not-drop-a-runtime-PM-reference-that-was-not-taken.patch
    kernel/iris/0031-media-iris-report-why-a-firmware-boot-shutdown-or-reload-failed.patch
    kernel/iris/0032-media-iris-clear-the-boot-handshake-before-releasing-the-firmware.patch
    kernel/iris/0033-media-iris-run-the-firmware-reload-on-the-freezable-workqueue.patch
    # 0034给每个编码会话在CP非像素窗口里分配自己的ARP槽位（8个256 KiB，槽位0即原来的0x01000000），需iommu/0002；
    # 0035在固件拒绝SESSION_INIT时让第一次REQBUFS失败，而不是等到STREAMON才报-EBUSY。叠在0027–0033之上。
    # 0036把解码码流的三原色11（SMPTE RP 431-2）报告为V4L2_COLORSPACE_DCI_P3（原来标签与返回值写反）。
    # 0037–0039为HEVC Main 10编码：0037让gen1编码器接受P010输入（只在HEVC且有4条VPP管线的核心上），
    # 0038把输入格式的色彩参数写进码流的VUI，0039加上HDR10静态元数据控件（PQ传输特性时写入SEI）。
    # 与patches/android/v4l2-codec2/0024–0025（由crdroid-tree-fixes.py打入）一起生效。
    kernel/iris/0034-media-iris-give-every-encoder-session-its-own-CP-non-pixel-ARP-slot.patch
    kernel/iris/0035-media-iris-gen1-fail-the-session-open-when-the-firmware-rejects-it.patch
    kernel/iris/0036-media-iris-report-the-DCI-P3-colour-primaries-of-decoded-streams.patch
    kernel/iris/0037-media-iris-gen1-accept-P010-encoder-input-for-HEVC-Main-10.patch
    kernel/iris/0038-media-iris-gen1-write-the-raw-format-s-colorimetry-into-the-stream.patch
    kernel/iris/0039-media-iris-gen1-add-HDR10-static-metadata-to-HEVC-Main-10-encoding.patch

    # ─── 7. kernel/camera：camcc 时钟/GDSC、camss 与前后摄传感器驱动（ov13b10 / hi846 / s5k4h7 / s5k3l6）───
    # 0003 与 kernel/dts/0005 配套，需 CONFIG_VIDEO_OV13B10=y 与 CONFIG_VIDEO_DW9714=y；
    # 0007 叠在 0003 之上，0008 叠在 0005–0006 之上。
    # 0038（S5K4H7驱动，需CONFIG_VIDEO_S5K4H7=y）与kernel/dts/0029配套；0039叠在0004之上；0040叠在0038之上。
    # 0041–0042为相机模组探测器（需CONFIG_HUAWEI_GAOKUN3_CAMERA_PROBER=y），与kernel/dts/0033配套；
    # 0043（S5K3L6驱动，需CONFIG_VIDEO_S5K3L6=y）与kernel/dts/0034配套；0044叠在0043之上，与libcamera/0024配套。
    kernel/camera/0001-clk-qcom-camcc-sc8280xp-gdsc-wait-vals.patch
    kernel/camera/0002-clk-qcom-camcc-sc8280xp-mark-camnoc-ahb-rcgs-shared.patch
    kernel/camera/0003-media-i2c-ov13b10-of-match-and-gaokun3-power-sequence.patch
    kernel/camera/0004-media-camss-continue-without-never-bound-sensors.patch
    kernel/camera/0005-media-i2c-hi846-Report-the-pixel-array-rate-and-the-link-frequency.patch
    kernel/camera/0006-media-i2c-hi846-Keep-the-VBLANK-frame-length-when-setting-the-exposure.patch
    kernel/camera/0007-media-i2c-ov13b10-Update-the-exposure-limit-on-every-format-change.patch
    kernel/camera/0008-media-i2c-hi846-Update-the-exposure-limit-on-every-format-change.patch
    # 0009–0036：IFE硬件ISP（像素通路、参数与统计节点、双IFE、显示输出、BHIST等），UAPI为
    # include/uapi/linux/media/qcom/ife17x-config.h，须与patches/libcamera中同名头文件一致；
    # 0030与kernel/dts/0023、0032与kernel/dts/0024配套。详见docs/dev/camera.md。
    kernel/camera/0009-media-qcom-camss-csid-gen2-Add-the-IPP-path-of-the-full-CSID.patch
    kernel/camera/0010-media-qcom-camss-vfe-Allow-a-pixel-pipeline-with-its-own-output-formats.patch
    kernel/camera/0011-media-qcom-camss-vfe-17x-Add-the-pixel-pipeline-Bayer-to-NV12-NV21.patch
    kernel/camera/0012-media-qcom-camss-sc8280xp-Enable-the-CSID-IPP-and-VFE-pixel-pipeline.patch
    kernel/camera/0013-media-qcom-camss-vfe-17x-Add-gamma-black-level-and-white-balance-to-the-pixel-pipeline.patch
    kernel/camera/0014-media-qcom-camss-video-Allow-single-plane-NV12-taller-than-2730-lines.patch
    kernel/camera/0015-media-qcom-camss-vfe-17x-Add-parameters-and-statistics-nodes-to-the-pixel-path.patch
    kernel/camera/0016-media-qcom-camss-Share-the-upstream-subdevs-between-video-nodes.patch
    kernel/camera/0017-media-qcom-camss-csid-gen2-Crop-the-IPP-output.patch
    kernel/camera/0018-media-qcom-camss-vfe-17x-Add-the-phase-detection-pixel-correction.patch
    kernel/camera/0019-media-qcom-camss-csiphy-Feed-several-CSIDs-without-a-clock-mux.patch
    kernel/camera/0020-media-qcom-camss-Add-dual-IFE-pixel-paths.patch
    kernel/camera/0021-media-qcom-camss-Report-VFE-and-CSID-errors-fail-the-queues-of-a-wedged-VFE.patch
    kernel/camera/0022-media-qcom-camss-Vote-the-rail-level-the-clock-rates-need.patch
    kernel/camera/0023-pmdomain-qcom-rpmhpd-Keep-MX-at-or-above-MMCX-on-SC8280XP.patch
    kernel/camera/0024-media-qcom-camss-vfe-17x-Keep-the-buffers-of-a-frame-on-one-frame-number.patch
    kernel/camera/0025-media-qcom-camss-vfe-17x-Add-the-focus-statistics.patch
    kernel/camera/0026-media-qcom-camss-vfe-17x-Add-the-adaptive-Bayer-filter.patch
    kernel/camera/0027-media-qcom-camss-vfe-17x-Add-the-bad-pixel-correction.patch
    kernel/camera/0028-media-qcom-camss-vfe-17x-Add-the-lens-shading-correction.patch
    kernel/camera/0029-media-i2c-ov13b10-Report-the-crop-of-the-binned-modes.patch
    kernel/camera/0030-media-qcom-camss-sc8280xp-Power-the-CSIPHYs-from-their-own-supplies.patch
    kernel/camera/0031-media-qcom-camss-vfe-Clock-the-camera-NoC-for-the-data-it-carries.patch
    kernel/camera/0032-clk-qcom-camcc-sc8280xp-Vote-MX-for-the-PLLs.patch
    kernel/camera/0033-media-qcom-camss-vfe-17x-Add-the-display-output-of-the-pixel-path.patch
    kernel/camera/0034-media-qcom-camss-vfe-17x-Stamp-buffers-with-the-frame-start.patch
    kernel/camera/0035-media-qcom-camss-vfe-17x-Add-the-Bayer-histogram-statistics.patch
    kernel/camera/0036-media-qcom-camss-Quiet-the-stop-flag-the-timestamps.patch
    kernel/camera/0037-media-i2c-hi846-Allow-every-analogue-gain-step.patch
    kernel/camera/0038-media-i2c-Add-a-driver-for-the-Samsung-S5K4H7-sensor.patch
    kernel/camera/0039-media-qcom-camss-Drop-unfitted-alternative-sensors-without-waiting.patch
    kernel/camera/0040-media-i2c-s5k4h7-Fix-mode-changes-and-system-sleep-while-powered.patch
    kernel/camera/0041-i2c-of-prober-Probe-the-components-on-a-given-bus.patch
    kernel/camera/0042-platform-arm64-Add-a-camera-module-prober-for-the-Huawei-Matebook-E-Go.patch
    kernel/camera/0043-media-i2c-Add-a-driver-for-the-Samsung-S5K3L6-sensor.patch
    kernel/camera/0044-media-i2c-s5k3l6-Leave-the-phase-detection-pixels-uncorrected-at-full-size.patch
    kernel/camera/0045-media-i2c-hi846-Fix-default-and-mode-crop-rectangles.patch

    # ─── 8. kernel/audio：ASoC sc8280xp、LPASS 编解码宏、WSA883x 功放、SoundWire 与 Q6APM ───
    # 0007–0008 与 kernel/dts/0016 及 device/huawei/gaokun3/bin/audio-route.sh 配套；
    # 0011–0012 与内置麦克风阵列（device/huawei/gaokun3/micarray/）配套；
    # 0013 与 device.mk 的 ro.vendor.audio.primary.out_latency_ms=5、out_period_count=3 配套。
    kernel/audio/0001-asoc-sc8280xp-retune-wsa-speaker-gain-ceilings.patch
    kernel/audio/0002-ASoC-codecs-lpass-wsa-macro-Switch-to-PM-clock-framework-for-runtime-PM.patch
    kernel/audio/0003-ASoC-codecs-lpass-va-macro-Switch-to-PM-clock-framework-for-runtime-PM.patch
    kernel/audio/0004-ASoC-codecs-lpass-wsa-macro-Use-devm_clk_hw_register-for-MCLK-output.patch
    kernel/audio/0005-ASoC-codecs-lpass-tx-macro-switch-to-PM-clock-framework-for-runtime-PM.patch
    kernel/audio/0006-ASoC-codecs-lpass-rx-macro-switch-to-PM-clock-framework-for-runtime-PM.patch
    kernel/audio/0007-soundwire-qcom-let-the-last-data-port-be-allocated.patch
    kernel/audio/0008-ASoC-codecs-wsa883x-hand-the-PA-gain-over-to-DRE-after-unmute.patch
    kernel/audio/0009-ASoC-codecs-lpass-va-macro-mute-the-decimators-while-they-settle.patch
    kernel/audio/0010-ASoC-codecs-lpass-va-macro-restore-the-high-pass-corner-after-the-start.patch
    kernel/audio/0011-ASoC-qcom-sc8280xp-let-VA-capture-use-four-channels.patch
    kernel/audio/0012-ASoC-qcom-q6apm-dai-keep-the-source-s-channel-order-on-capture.patch
    kernel/audio/0013-ASoC-qcom-q6apm-dai-allow-5-ms-playback-periods.patch

    # ─── 9. kernel/input：Himax SPI 触摸屏、HX83121A 级联手写笔从片与 USB HID ───
    # 0001–0010、0012–0021、0023–0026 按顺序叠在 drivers/input/touchscreen/himax/ 上，回放工具见 scripts/touch/hxsim；
    # 0011 与 kernel/dts/0013、device/huawei/gaokun3/stylus 配套，需 CONFIG_TOUCHSCREEN_HIMAX_HX83121A_PEN=y。
    # 0025也修改0011的从片驱动和Kconfig，此后从片驱动依赖主片驱动，需CONFIG_TOUCHSCREEN_HIMAX_HX83121A_SPI=y。
    kernel/input/0001-Input-himax-spi-runtime-tunable-coordinate-fuzz.patch
    kernel/input/0002-Input-himax-spi-jump-detection-vs-predicted-position.patch
    kernel/input/0003-Input-himax-spi-tunable-isolated-spike-and-edge-gates.patch
    kernel/input/0004-Input-himax-spi-fix-SPI-read-retry-and-split-event-stack.patch
    kernel/input/0005-Input-himax-spi-do-not-abandon-the-grid-when-zones-fill.patch
    kernel/input/0006-Input-himax-spi-mark-palm-zones-instead-of-deleting-them.patch
    kernel/input/0007-Input-himax-spi-per-stage-counters-and-raw-grid-dumps.patch
    kernel/input/0008-Input-himax-spi-report-axis-resolution.patch
    kernel/input/0009-Input-himax-spi-fix-two-kerneldoc-blocks.patch
    kernel/input/0010-Input-himax-spi-pressure-follows-axes-and-log-zone-area.patch
    kernel/input/0011-Input-add-HX83121A-cascade-slave-pen-driver.patch
    kernel/input/0012-Input-himax-spi-expand-the-strongest-peaks-when-there-are-too-many.patch
    kernel/input/0013-Input-himax-spi-hand-map-and-palm-cancel.patch
    kernel/input/0014-Input-himax-spi-narrow-the-track-match-radius.patch
    kernel/input/0015-Input-himax-spi-keep-edge-compensated-positions-on-the-panel.patch
    kernel/input/0016-Input-himax-spi-hold-a-touch-s-down-position-until-it-moves.patch
    kernel/input/0017-Input-himax-spi-filter-the-reported-position-by-speed.patch
    kernel/input/0018-Input-himax-spi-optional-EGoTouchRev-rebuild-style-detection.patch
    kernel/input/0019-Input-himax-spi-default-to-the-EGoTouchRev-rebuild-style-detection.patch
    kernel/input/0020-Input-himax-spi-release-the-tap-lock-on-signal-and-step.patch
    kernel/input/0021-Input-himax-spi-end-a-touch-early-when-the-firmware-sees-no-finger.patch
    kernel/input/0022-HID-usbhid-add-a-quirk-to-send-SET_IDLE-on-resume.patch
    kernel/input/0023-Input-himax-spi-drop-frames-that-fail-the-checksum-and-re-init-the-IC.patch
    kernel/input/0024-Input-himax-spi-keep-a-tap-locked-while-its-signal-collapses.patch
    kernel/input/0025-Input-himax-spi-let-the-IC-idle-while-nothing-touches-the-panel.patch
    kernel/input/0026-Input-himax-spi-return-a-failed-register-write-as-an-error.patch

    # ─── 10. kernel/dts：SC8280XP 与 gaokun3 设备树 ───
    # 0004→0005→0006→0008→0012 依次叠在 sc8280xp-huawei-gaokun3-camera.dtsi 上（0006 需 CONFIG_LEDS_CLASS_FLASH=y、
    # CONFIG_LEDS_QCOM_FLASH=y）；0009→0010 启用 iris 视频解码节点；0011 调整默认 CMA 范围（影响 prebuilt-boot dtb）。
    # 0025把Wi-Fi校准变体改为HW_GK3，要求vendor的board-2.bin带qmi-chip-id=18的HW_GK3名称
    # （scripts/wifi/ath11k-board-alias.py添加，device.mk构建时检查），否则会改用信号弱约22 dB的通用数据。
    # 0026在iris主域预留0x0..0x25800000，范围须与iris_platform_vpu2.c的tz_cp_config_vpu2一致。
    # 0029在摄像头dtsi的前摄位置同时描述HI846与S5K4H7两个节点；0033把前后摄的模组节点标为fail-needs-probe，
    # 由kernel/camera/0042的相机模组探测器启用装配的那个（需CONFIG_HUAWEI_GAOKUN3_CAMERA_PROBER=y）；
    # 0034在后摄位置加入S5K3L6节点，与kernel/camera/0043配套。
    kernel/dts/0001-arm64-dts-gaokun3-drive-ts-mode-gpio174-low.patch
    kernel/dts/0002-arm64-dts-sc8280xp-add-cpu-cooling-maps.patch
    kernel/dts/0003-arm64-dts-gaokun3-usb0-otg-for-usb-adb.patch
    kernel/dts/0004-arm64-dts-gaokun3-camera-drop-rear-s5k3l6.patch
    kernel/dts/0005-arm64-dts-gaokun3-camera-rear-ov13b10-with-board-rails.patch
    kernel/dts/0006-arm64-dts-gaokun3-pmic-flash-led-channels-1-4.patch
    kernel/dts/0007-arm64-dts-gaokun3-touchscreen-fuzz-0.patch
    kernel/dts/0008-arm64-dts-gaokun3-camera-rear-rotation-180-confirmed.patch
    kernel/dts/0009-arm64-dts-qcom-sc8280xp-add-iris-and-videocc.patch
    kernel/dts/0010-arm64-dts-gaokun3-enable-iris.patch
    kernel/dts/0011-arm64-dts-gaokun3-keep-default-cma-below-4g.patch
    kernel/dts/0012-arm64-dts-gaokun3-camera-rear-privacy-led.patch
    kernel/dts/0013-arm64-dts-gaokun3-enable-spi20-and-the-pen-slave.patch
    kernel/dts/0014-arm64-dts-gaokun3-vreg-l9d-always-on.patch
    kernel/dts/0015-arm64-dts-gaokun3-EC-IRQ-as-wakeup-source.patch
    kernel/dts/0016-arm64-dts-gaokun3-map-the-speaker-ports-statically.patch
    kernel/dts/0017-arm64-dts-gaokun3-add-the-panel-ID-pins.patch
    kernel/dts/0018-arm64-dts-gaokun3-vreg-l4b-always-on.patch
    kernel/dts/0019-arm64-dts-gaokun3-lower-the-DMIC-clock-to-3.2-MHz.patch
    kernel/dts/0020-arm64-dts-qcom-sc8280xp-huawei-gaokun3-keep-VCC_WLAN_3R9-on.patch
    kernel/dts/0021-arm64-dts-qcom-sc8280xp-huawei-gaokun3-move-wake-gpios-to-the-Wi-Fi-node.patch
    kernel/dts/0022-arm64-dts-qcom-sc8280xp-mark-the-CDSP-FastRPC-context-banks-dma-coherent.patch
    kernel/dts/0023-arm64-dts-qcom-sc8280xp-huawei-gaokun3-Power-the-CSIPHYs-from-their-own-supplies.patch
    kernel/dts/0024-arm64-dts-qcom-sc8280xp-Give-the-camera-clock-controller-its-MX-domain.patch
    kernel/dts/0025-arm64-dts-qcom-sc8280xp-huawei-gaokun3-Use-the-HW_GK3-Wi-Fi-board-data.patch
    kernel/dts/0026-arm64-dts-qcom-sc8280xp-keep-iris-IOVAs-out-of-the-content-protection-range.patch
    kernel/dts/0027-arm64-dts-qcom-sc8280xp-Fix-GPU-SMMU-context-fault-interrupts.patch
    kernel/dts/0028-arm64-dts-qcom-sc8280xp-fix-GPU-peak-bandwidth-votes.patch
    kernel/dts/0029-arm64-dts-qcom-sc8280xp-huawei-gaokun3-Describe-the-S5K4H7-front-camera.patch
    kernel/dts/0030-arm64-dts-qcom-sc8280xp-huawei-gaokun3-set-the-panel-rotation.patch
    kernel/dts/0031-arm64-dts-qcom-sc8280xp-huawei-gaokun3-throttle-on-the-board-thermistors.patch
    kernel/dts/0032-arm64-dts-qcom-sc8280xp-huawei-gaokun3-Use-the-Windows-passive-cooling-constants.patch
    kernel/dts/0033-arm64-dts-qcom-sc8280xp-huawei-gaokun3-Probe-the-camera-modules.patch
    kernel/dts/0034-arm64-dts-qcom-sc8280xp-huawei-gaokun3-Describe-the-S5K3L6-rear-camera.patch
    kernel/dts/0035-arm64-dts-qcom-sc8280xp-limit-the-video-core-clock-to-444-MHz.patch
    kernel/dts/0036-arm64-dts-qcom-sc8280xp-huawei-gaokun3-Keep-vreg_l6b-and-vreg_l6d-in-high-power-mode.patch
    # 0037的两个地址属性由gk3boot.efi在启动时填入出厂值，与kernel/bluetooth/0001配套，见docs/dev/android-bringup.md的蓝牙一节。
    kernel/dts/0037-arm64-dts-qcom-sc8280xp-huawei-gaokun3-Add-the-address-properties-the-boot-manager-fills-in.patch

    # ─── 10b. kernel/bluetooth：btqca ───
    # 只改drivers/bluetooth/btqca.c，与其它子系统正交。
    kernel/bluetooth/0001-Bluetooth-btqca-take-the-address-from-the-DT-again-when-the-NVM-default-is-in-use.patch

    # ─── 11. kernel/fingerprint：QSEECOM 与指纹传输驱动（/dev/gaokun3_fpcmd，CONFIG_GAOKUN3_FPCMD 由 kernel-config-android.sh 打开）───
    kernel/fingerprint/0001-firmware-qcom-scm-qseecom-app-load-shutdown-listener.patch
    kernel/fingerprint/0002-firmware-qcom-gaokun3-fingerprint-ioctl.patch
    kernel/fingerprint/0003-firmware-qcom-gaokun3-fpcmd-add-the-Goodix-GDIX5125-sensor.patch
    kernel/fingerprint/0004-firmware-qcom-gaokun3-fpcmd-accept-any-reply-to-the-FTE7001-indirect-read.patch
    kernel/fingerprint/0005-firmware-qcom-gaokun3-fpcmd-report-Goodix-finger-down-and-lift-off.patch
)

# 初版 kernel/core/0008 曾直接改写 init/version.c 的 init_uts_ns；现已不再触碰该文件，
# --verify 不会对比它，因此单独拦截残留旧实现的内核树。
if grep -q spoof_uts_release "$TREE/init/version.c"; then
    echo "✗ 旧版 init/version.c (spoof_uts_release) 仍在树里，请先还原 init/version.c" >&2
    exit 1
fi

# ★★ 指纹判据：补丁是否【已在树里】。
#
# ⚠️ 为什么不能只靠 `git apply -R --check`：**用 fuzz 打进去的补丁，反向检查
#    一定失败**（上下文已经和补丁里的不一致了）。于是脚本会认为"没打过"，
#    再用 fuzz 打一遍 —— 结果就是【同一段代码出现两份】。
#
# 判据：从补丁里挑【最长的几条】新增行，到它要改的文件里 grep，要求【全部命中】。
#
# ★ 三处防碰撞约束：
#    ① 探针挑【最长】的新增行（> 25 字符）—— 越长越不可能与既有代码撞车
#       （例如 kernel/dts/0002 的第一条短行 `polling-delay-passive = <250>;` 在未打补丁的
#        sc8280xp.dtsi 里本来就有，挑最长行 `cooling-device = <&cpu0 THERMAL_NO_LIMIT ...>` 才唯一）。
#    ② 取最多 3 条并要求【全部】命中 —— 单条撞车是偶然，三条同时撞车基本不可能。
#    ③ 剔除同时出现在 `-` 侧（仅调整顺序或缩进）的行 —— 避免对调两行代码的补丁在未打补丁的树上
#       因原行本就存在而误判为"已应用"。
already_applied() {
    local f="$1" probes files ff hit n
    probes=$(grep -E '^\+[^+]' "$f" | sed 's/^+//' \
             | grep -vE '^[[:space:]]*$' \
             | grep -vxF -f <(grep -E '^-[^-]' "$f" | sed 's/^-//') \
             | awk 'length($0) > 25' | sort -u \
             | awk '{ print length($0), $0 }' | sort -rn | head -3 | cut -d' ' -f2-)
    [ -n "$probes" ] || return 1
    files=$(grep -E '^\+\+\+ b/' "$f" | sed 's|^+++ b/||')
    n=0
    while IFS= read -r probe; do
        [ -n "$probe" ] || continue
        n=$((n + 1))
        hit=0
        for ff in $files; do
            [ -f "$TREE/$ff" ] || continue
            if grep -qF "$probe" "$TREE/$ff"; then hit=1; break; fi
        done
        [ "$hit" = 1 ] || return 1
    done <<< "$probes"
    [ "$n" -gt 0 ] || return 1
    return 0
}

# ── --verify：干净 worktree 重放整条链，再与真实树逐文件比 ──
if [ "$MODE" = "--verify" ]; then
    WT=$(mktemp -d "${TMPDIR:-/tmp}/kap-verify.XXXXXX") && rmdir "$WT"
    git -C "$TREE" worktree add --detach -q "$WT" HEAD || { echo "✗ 建不了临时 worktree" >&2; exit 2; }
    trap 'git -C "$TREE" worktree remove --force "$WT" 2>/dev/null' EXIT
    echo "内核树: ${TREE}（HEAD $(git -C "$TREE" rev-parse --short HEAD)）"
    echo "重放到: $WT"
    fails=0; fuzzed=0
    for p in "${KPATCHES[@]}"; do
        f="$REPO/patches/$p"
        [ -f "$f" ] || { echo "✗ 缺文件 $p"; fails=$((fails + 1)); continue; }
        if git -C "$WT" apply "$f" 2>/dev/null; then
            :
        elif patch -p1 -d "$WT" -s --fuzz=3 < "$f" >/dev/null 2>&1; then
            echo "  ⚠️ 用了 fuzz=3  $p"; fuzzed=$((fuzzed + 1))
        else
            echo "✗ 干净树上打不上  $p"; fails=$((fails + 1))
        fi
    done
    # 被任何补丁碰过的文件，逐个比
    files=$(for p in "${KPATCHES[@]}"; do
                grep -hE '^\+\+\+ b/' "$REPO/patches/$p" 2>/dev/null; done | sed 's|^+++ b/||' | sort -u)
    diffs=0; same=0
    for ff in $files; do
        a=$(md5sum < "$WT/$ff" 2>/dev/null | cut -c1-32)
        b=$(md5sum < "$TREE/$ff" 2>/dev/null | cut -c1-32)
        if [ "$a" = "$b" ]; then same=$((same + 1)); else
            echo "✗ 与配方重放不一致  $ff"
            diff -u "$WT/$ff" "$TREE/$ff" 2>/dev/null | grep -E '^[-+][^-+]' | head -6 | sed 's/^/      /'
            diffs=$((diffs + 1))
        fi
    done
    echo
    echo "重放：打不上 $fails · 用了 fuzz ${fuzzed}；核对：一致 $same 个文件 · 不一致 $diffs 个"
    if [ "$fails" -eq 0 ] && [ "$diffs" -eq 0 ]; then
        echo "✓ 真实树里被补丁碰过的每个文件都与配方逐字节相同"
        exit 0
    fi
    exit 1
fi

cd "$TREE"
echo "内核树: $TREE"
echo "版本:   $(make kernelversion 2>/dev/null || echo 未知)"
echo

# ★★ 拦截残留旧版 venus 补丁的内核树：
#   视频编解码已迁至 qcom-iris（kernel/dts/0009–0010、kernel/iris/），若在残留 venus 节点的旧树上
#   继续运行，fuzz 回落会把 kernel/dts/0009 打成重复的 videocc / pil_video_mem 节点。
DTSI=arch/arm64/boot/dts/qcom/sc8280xp.dtsi
GK3=arch/arm64/boot/dts/qcom/sc8280xp-huawei-gaokun3.dts
if grep -q 'compatible = "qcom,sm8350-venus"' "$DTSI" 2>/dev/null \
   || grep -q '^&venus {' "$GK3" 2>/dev/null \
   || grep -q 'sc8280xp_res\|sm8350_res' drivers/media/platform/qcom/venus/core.c 2>/dev/null; then
    echo "✗ 这棵树上仍残留旧版 venus 节点或资源结构体，不能直接叠加 iris 补丁。" >&2
    echo "  请从干净 HEAD 新建 worktree（git -C $TREE worktree add --detach <新路径> HEAD）后再运行本脚本。" >&2
    exit 1
fi

applied=0; skipped=0; failed=0; fuzzed=0
for p in "${KPATCHES[@]}"; do
    f="$REPO/patches/$p"
    [ -f "$f" ] || { echo "✗ 缺文件 $p"; failed=$((failed + 1)); continue; }

    # 反向能打通 ⇒ 已经在树里了（精确应用过的走这条）
    if git apply --check -R "$f" 2>/dev/null; then
        echo "· 已应用，跳过  $p"
        skipped=$((skipped + 1)); continue
    fi
    # ★ 正向能干净打上 ⇒ 一定【还没打过】，直接打。
    #   ⚠️★★ 这一步必须排在指纹判据【前面】：例如 patches/kernel/camera/0002 的新增行是
    #   `.ops = &clk_rcg2_shared_ops,`，而文件里别处早有 21 行一模一样；若先跑指纹判据会误判"已应用"并静默跳过。
    #   正向 --check 成功是确定性的"没打过"，指纹判据只留给"正向打不上"之后的分流。
    if git apply --check "$f" 2>/dev/null; then
        if [ "$MODE" = "--check" ]; then
            echo "→ 可应用（--check 模式，未改动）  $p"
        else
            git apply "$f" && echo "✓ 已应用  $p"
        fi
        applied=$((applied + 1)); continue
    fi
    # ★ 指纹判据 —— 专治"用 fuzz 打进去过"的情况，反向检查对它们无效。
    #   少了这一步会把同一个补丁重复打进去（详见 already_applied 的注释）。
    if already_applied "$f"; then
        echo "· 已应用（指纹命中，当初多半是 fuzz 打的），跳过  $p"
        skipped=$((skipped + 1)); continue
    fi
    if ! git apply --check "$f" 2>/dev/null; then
        # ★ 回落到模糊匹配（现役补丁列表在基线树上应为零 fuzz；一旦用到 fuzz 必须显式告警）。
        if patch -p1 -d "$TREE" --dry-run --fuzz=3 < "$f" >/dev/null 2>&1; then
            if [ "$MODE" = "--check" ]; then
                echo "→ 可应用【需 fuzz=3】（--check 模式，未改动）  $p"
            else
                patch -p1 -d "$TREE" --fuzz=3 < "$f" | sed 's/^/    /'
                echo "✓ 已应用 ⚠️【用了 fuzz=3，不是精确匹配】  $p"
            fi
            applied=$((applied + 1)); fuzzed=$((fuzzed + 1)); continue
        fi
        echo "✗ 打不上（既不是已应用、也不干净、fuzz 也救不了）  $p"
        git apply --check "$f" 2>&1 | sed 's/^/    /'
        failed=$((failed + 1)); continue
    fi
    if [ "$MODE" = "--check" ]; then
        echo "→ 可应用（--check 模式，未改动）  $p"
    else
        git apply "$f" && echo "✓ 已应用  $p"
    fi
    applied=$((applied + 1))
done

echo
echo "可应用/已应用 $applied · 跳过 $skipped · 失败 $failed · 其中用了 fuzz $fuzzed"
[ "$failed" -eq 0 ] || exit 1

# ★ 打完之后断言 iris 的 DT 状态（kernel/dts/0009–0010）：
#   恰好一个 videocc、一个 iris 节点、gaokun3 里 &iris 打开了、没有任何 venus 节点。
if [ "$MODE" != "--check" ]; then
    n_vcc=$(grep -c 'videocc: clock-controller@abf0000' "$DTSI")
    n_iris=$(grep -c 'iris: video-codec@aa00000' "$DTSI")
    if [ "$n_vcc" != 1 ] || [ "$n_iris" != 1 ] || grep -q 'venus: video-codec' "$DTSI" \
       || ! grep -A2 '^&iris {' "$GK3" | grep -q 'status = "okay"'; then
        echo "✗ iris 的 DT 状态不对：videocc 节点 ${n_vcc} 个、iris 节点 ${n_iris} 个（都应为 1），" >&2
        echo "  且 gaokun3 里要有 &iris { ... status = \"okay\"; }、sc8280xp.dtsi 里不能有 venus 节点。" >&2
        exit 1
    fi
    echo "✓ iris DT 状态：1 个 videocc、1 个 iris 节点，gaokun3 已打开 &iris"
fi
