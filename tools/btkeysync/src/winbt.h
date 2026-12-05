/* 从 Windows 的 SYSTEM 注册表文件里取出蓝牙配对密钥。 */
#ifndef BTKS_WINBT_H
#define BTKS_WINBT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "regf.h"

/* 地址一律按书写顺序存（addr[0] 是最高字节）；密钥保持注册表里的字节顺序。 */
struct winbt_dev {
    uint8_t adapter[6];
    uint8_t addr[6];
    char name[249];

    bool has_link_key;
    uint8_t link_key[16];

    bool has_ltk;
    uint8_t ltk[16];
    uint8_t rand[8];
    uint16_t ediv;
    uint8_t key_len;
    int addr_type; /* 注册表里没有 AddressType 时是 -1 */
    bool has_irk;
    uint8_t irk[16];
};

/* 返回设备数；注册表里没有蓝牙密钥返回 0，结构损坏返回 -1。 */
int winbt_read(const struct regf *h, struct winbt_dev *out, size_t max);

#endif
