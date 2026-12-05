#include "winbt.h"

#include <stdio.h>
#include <string.h>

/*
 * 布局（<适配器>、<设备> 都是 12 位十六进制的蓝牙地址）：
 *
 *   ControlSetNNN\Services\BTHPORT\Parameters\Keys\<适配器>
 *       值 <设备> = 16 字节           经典蓝牙的链路密钥
 *       子键 <设备>                   低功耗设备：LTK、KeyLength、EDIV、ERand、IRK、AddressType
 *   ControlSetNNN\Services\BTHPORT\Parameters\Devices\<设备>
 *       值 Name = UTF-8 字节串        设备名
 *
 * NNN 取 Select\Current：Windows 的 CurrentControlSet 只是开机时建的符号链接，离线文件里没有。
 */

struct ctx {
    const struct regf *h;
    uint32_t devices; /* ...\Parameters\Devices，可能是 0 */
    uint8_t adapter[6];
    struct winbt_dev *out;
    size_t n, max;
};

static int parse_addr(const char *s, uint8_t addr[6])
{
    unsigned b[6];
    int end = 0;
    if (strlen(s) != 12 || sscanf(s, "%2x%2x%2x%2x%2x%2x%n", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5], &end) != 6 ||
        end != 12)
        return -1;
    for (int i = 0; i < 6; i++)
        addr[i] = (uint8_t)b[i];
    return 0;
}

static uint32_t value_u32(const struct regf_value *v)
{
    uint32_t x = 0;
    for (uint32_t i = 0; i < v->len && i < 4; i++)
        x |= (uint32_t)v->data[i] << (8 * i);
    return x;
}

static struct winbt_dev *dev_for(struct ctx *c, const uint8_t addr[6])
{
    for (size_t i = 0; i < c->n; i++)
        if (!memcmp(c->out[i].adapter, c->adapter, 6) && !memcmp(c->out[i].addr, addr, 6))
            return &c->out[i];
    if (c->n == c->max)
        return NULL;
    struct winbt_dev *d = &c->out[c->n++];
    memset(d, 0, sizeof *d);
    memcpy(d->adapter, c->adapter, 6);
    memcpy(d->addr, addr, 6);
    d->addr_type = -1;

    char path[16];
    snprintf(path, sizeof path, "%02x%02x%02x%02x%02x%02x", addr[0], addr[1], addr[2], addr[3], addr[4], addr[5]);
    struct regf_value v;
    uint32_t key = c->devices ? regf_path(c->h, c->devices, path) : 0;
    if (key && regf_value(c->h, key, "Name", &v) && v.type == REGF_BINARY) {
        size_t n = v.len < sizeof d->name - 1 ? v.len : sizeof d->name - 1;
        memcpy(d->name, v.data, n);
        /* 名字会写进按行解析的配置文件。 */
        for (char *p = d->name; *p; p++)
            if ((unsigned char)*p < 0x20)
                *p = ' ';
    }
    return d;
}

static int classic_cb(void *ctx, const struct regf_value *v)
{
    struct ctx *c = ctx;
    uint8_t addr[6];
    if (v->type != REGF_BINARY || v->len != 16 || parse_addr(v->name, addr))
        return 0;
    struct winbt_dev *d = dev_for(c, addr);
    if (!d)
        return 0;
    d->has_link_key = true;
    memcpy(d->link_key, v->data, 16);
    return 0;
}

static int le_value_cb(void *ctx, const struct regf_value *v)
{
    struct winbt_dev *d = ctx;
    if (!strcmp(v->name, "LTK") && v->len == 16) {
        d->has_ltk = true;
        memcpy(d->ltk, v->data, 16);
    } else if (!strcmp(v->name, "IRK") && v->len == 16) {
        d->has_irk = true;
        memcpy(d->irk, v->data, 16);
    } else if (!strcmp(v->name, "ERand") && v->len == 8) {
        memcpy(d->rand, v->data, 8);
    } else if (!strcmp(v->name, "EDIV")) {
        d->ediv = (uint16_t)value_u32(v);
    } else if (!strcmp(v->name, "KeyLength")) {
        d->key_len = (uint8_t)value_u32(v);
    } else if (!strcmp(v->name, "AddressType")) {
        d->addr_type = (int)value_u32(v);
    }
    return 0;
}

static int le_cb(void *ctx, uint32_t key)
{
    struct ctx *c = ctx;
    char name[32];
    uint8_t addr[6];
    if (regf_key_name(c->h, key, name, sizeof name) || parse_addr(name, addr))
        return 0;
    struct winbt_dev *d = dev_for(c, addr);
    if (d)
        regf_each_value(c->h, key, le_value_cb, d);
    return 0;
}

static int adapter_cb(void *ctx, uint32_t key)
{
    struct ctx *c = ctx;
    char name[32];
    if (regf_key_name(c->h, key, name, sizeof name) || parse_addr(name, c->adapter))
        return 0;
    regf_each_value(c->h, key, classic_cb, c);
    regf_each_subkey(c->h, key, le_cb, c);
    return 0;
}

int winbt_read(const struct regf *h, struct winbt_dev *out, size_t max)
{
    struct regf_value cur;
    uint32_t select = regf_path(h, h->root, "Select");
    if (!select || !regf_value(h, select, "Current", &cur) || cur.type != REGF_DWORD)
        return -1;
    char path[80];
    snprintf(path, sizeof path, "ControlSet%03u\\Services\\BTHPORT\\Parameters", (unsigned)value_u32(&cur));
    uint32_t params = regf_path(h, h->root, path);
    uint32_t keys = params ? regf_path(h, params, "Keys") : 0;
    if (!keys)
        return 0;
    struct ctx c = {.h = h, .devices = regf_path(h, params, "Devices"), .out = out, .max = max};
    regf_each_subkey(h, keys, adapter_cb, &c);
    return (int)c.n;
}
