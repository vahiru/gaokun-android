/* SPDX-License-Identifier: Apache-2.0 */
/*
 * gaokun3-lens-probe：后摄VCM（dw9714）独立探针工具，用于离线标定与位置验证。
 *
 * 用法（推送至/data/local/tmp以root运行）：
 *   gaokun3-lens-probe info           # 查询节点、控件范围与当前缓存值（不移动马达）
 *   gaokun3-lens-probe sweep          # 全行程9点扫描并打印每次写入后的控件值
 *   gaokun3-lens-probe hold 512 4000  # 停留指定位置指定毫秒数后恢复原值
 *   gaokun3-lens-probe goto 0         # 移动至指定位置（不恢复）
 *
 * 注意：
 * 1. 相机开启期间HAL自动对焦同时写入该控件，会互相覆盖；预览标定请使用
 *    debug.gaokun3.camera.af.hold属性，本工具仅在相机关闭时验证马达本身。
 * 2. dw9714无g_volatile_ctrl且VCM不支持位置回读，控件值仅为驱动缓存的最后写入值，
 *    实际到位情况需结合画面确认。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "Lens.h"

using gaokun3::Lens;

static int usage()
{
	fprintf(stderr,
		"用法：\n"
		"  gaokun3-lens-probe info\n"
		"  gaokun3-lens-probe sweep\n"
		"  gaokun3-lens-probe hold <pos> [ms]\n"
		"  gaokun3-lens-probe goto <pos>\n");
	return 2;
}

int main(int argc, char *argv[])
{
	const char *cmd = (argc > 1) ? argv[1] : "info";
	const bool isInfo = !strcmp(cmd, "info");
	const bool isSweep = !strcmp(cmd, "sweep");
	const bool isHold = !strcmp(cmd, "hold");
	const bool isGoto = !strcmp(cmd, "goto");
	if (!isInfo && !isSweep && !isHold && !isGoto)
		return usage();
	if ((isHold || isGoto) && argc < 3)
		return usage();

	Lens lens;
	/* center=false：打开时不移动马达。 */
	if (!lens.open(/*center=*/false)) {
		printf("打开 VCM 失败（没有 dw9714 子设备，或权限不够 —— 用 su 跑）\n");
		return 1;
	}
	const int original = lens.readControl();

	if (isInfo) {
		printf("节点     : %s\n", lens.node().c_str());
		printf("范围     : [%d, %d]\n", lens.minPos(), lens.maxPos());
		printf("控件值   : %d（驱动缓存的最后写入值，不是马达回读）\n", original);
		lens.close();
		return 0;
	}

	if (isSweep) {
		const int lo = lens.minPos(), hi = lens.maxPos();
		printf("扫行程 [%d, %d]，每点写入后的控件值：\n", lo, hi);
		for (int i = 0; i <= 8; i++) {
			const int want = lo + (hi - lo) * i / 8;
			const bool ok = lens.setPosition(want);
			printf("  %4d -> 写%s，控件值 %4d\n", want, ok ? "成功" : "失败",
			       lens.readControl());
			fflush(stdout);
			usleep(200 * 1000);
		}
	} else {
		const int pos = atoi(argv[2]);
		const bool ok = lens.setPosition(pos);
		printf("%s %d => %s，控件值 %d\n", cmd, pos, ok ? "成功" : "失败",
		       lens.readControl());
		fflush(stdout);
		if (isHold) {
			const int ms = (argc > 3) ? atoi(argv[3]) : 3000;
			usleep(static_cast<useconds_t>(ms) * 1000);
		}
		if (isGoto) {
			lens.close();
			return ok ? 0 : 1;
		}
	}

	/* sweep/hold模式结束时恢复打开前的控件值。 */
	if (original >= 0) {
		lens.setPosition(original);
		printf("已恢复到 %d\n", original);
	}
	lens.close();
	return 0;
}
