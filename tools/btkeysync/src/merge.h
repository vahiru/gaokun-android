/* 把 Windows 的配对并入 Android 的蓝牙配置。 */
#ifndef BTKS_MERGE_H
#define BTKS_MERGE_H

#include <stdbool.h>
#include <stddef.h>

#include "btconf.h"
#include "winbt.h"

struct merge_result {
    int imported;      /* 写进了配置 */
    int unchanged;     /* Windows 里的密钥和上次导入时一样 */
    int other_adapter; /* 配对在另一个蓝牙地址名下，密钥在本机地址上用不了 */
    int unsupported;   /* 低功耗设备：没开 le，或缺地址类型 */
};

/* 配置里还没有本机地址（蓝牙从没启动过）返回 -1。 */
int btks_merge(struct btconf *conf, struct btconf *state, const struct winbt_dev *dev, size_t n, bool le,
               struct merge_result *res);

#endif
