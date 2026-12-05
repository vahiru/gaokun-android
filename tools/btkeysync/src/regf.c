#include "regf.h"

#include <string.h>
#include <strings.h>

/* 单元偏移都相对于第一个 hbin，它紧跟在 4096 字节的基本块后面。 */
#define HBASE 0x1000u
#define NK_COMP_NAME 0x20u
#define VK_COMP_NAME 0x01u
#define VK_INLINE 0x80000000u
/* 超过这个长度的值在 1.4 版以后拆成 db 分段存放；蓝牙密钥用不到，不支持。 */
#define VK_MAX_DIRECT 16344u

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

static uint32_t le32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* 已分配单元的内容（长度字段之后），至少 min 字节。 */
static const uint8_t *cell(const struct regf *h, uint32_t off, uint32_t min, uint32_t *len)
{
    uint64_t pos = (uint64_t)HBASE + off;
    if (pos + 4 > h->len)
        return NULL;
    int32_t raw = (int32_t)le32(h->d + pos);
    if (raw >= 0) /* 正数是空闲单元 */
        return NULL;
    uint64_t size = (uint64_t)(-(int64_t)raw);
    if (size < 4 + (uint64_t)min || pos + size > h->len)
        return NULL;
    if (len)
        *len = (uint32_t)size - 4;
    return h->d + pos + 4;
}

static const uint8_t *typed(const struct regf *h, uint32_t off, const char *sig, uint32_t min,
                            uint32_t *len)
{
    const uint8_t *c = cell(h, off, min, len);
    return c && !memcmp(c, sig, 2) ? c : NULL;
}

/* 名字只用来和 ASCII 常量比较、或当十六进制地址解析，非 ASCII 字符换成 '?'。 */
static void decode_name(const uint8_t *src, size_t bytes, int comp, char *out, size_t n)
{
    size_t step = comp ? 1 : 2, o = 0;
    for (size_t i = 0; i + step <= bytes && o + 1 < n; i += step) {
        unsigned c = comp ? src[i] : le16(src + i);
        out[o++] = c >= 0x20 && c < 0x7f ? (char)c : '?';
    }
    out[o] = 0;
}

int regf_open(struct regf *h, const uint8_t *d, size_t len)
{
    if (len < HBASE + 0x20 || memcmp(d, "regf", 4) || memcmp(d + HBASE, "hbin", 4))
        return -1;
    uint32_t sum = 0;
    for (size_t i = 0; i < 508; i += 4)
        sum ^= le32(d + i);
    if (sum == 0xffffffffu)
        sum = 0xfffffffeu;
    if (sum == 0)
        sum = 1;
    if (sum != le32(d + 508))
        return -1;
    h->d = d;
    h->len = len;
    h->root = le32(d + 36);
    h->dirty = le32(d + 4) != le32(d + 8);
    return typed(h, h->root, "nk", 76, NULL) ? 0 : -1;
}

int regf_key_name(const struct regf *h, uint32_t key, char *out, size_t n)
{
    uint32_t len;
    const uint8_t *nk = typed(h, key, "nk", 76, &len);
    if (!nk || 76u + le16(nk + 72) > len)
        return -1;
    decode_name(nk + 76, le16(nk + 72), le16(nk + 2) & NK_COMP_NAME, out, n);
    return 0;
}

static int walk_list(const struct regf *h, uint32_t off, int depth, regf_key_fn fn, void *ctx)
{
    uint32_t len;
    const uint8_t *l = cell(h, off, 4, &len);
    if (!l)
        return -1;
    uint32_t n = le16(l + 2);
    /* lf / lh 每项是（子键偏移, 散列），li / ri 每项只有偏移；ri 指向的是下一级列表。 */
    uint32_t item = !memcmp(l, "lf", 2) || !memcmp(l, "lh", 2)   ? 8
                    : !memcmp(l, "li", 2) || !memcmp(l, "ri", 2) ? 4
                                                                 : 0;
    if (!item || 4 + n * item > len)
        return -1;
    int nested = !memcmp(l, "ri", 2);
    if (nested && depth)
        return -1;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t child = le32(l + 4 + i * item);
        int r = nested ? walk_list(h, child, 1, fn, ctx) : fn(ctx, child);
        if (r)
            return r;
    }
    return 0;
}

int regf_each_subkey(const struct regf *h, uint32_t key, regf_key_fn fn, void *ctx)
{
    const uint8_t *nk = typed(h, key, "nk", 76, NULL);
    if (!nk)
        return -1;
    return le32(nk + 20) ? walk_list(h, le32(nk + 28), 0, fn, ctx) : 0;
}

struct find {
    const struct regf *h;
    const char *name;
    size_t name_len;
    uint32_t found;
};

static int find_cb(void *ctx, uint32_t key)
{
    struct find *f = ctx;
    char name[256];
    if (regf_key_name(f->h, key, name, sizeof name))
        return 0;
    if (strlen(name) == f->name_len && !strncasecmp(name, f->name, f->name_len)) {
        f->found = key;
        return 1;
    }
    return 0;
}

uint32_t regf_path(const struct regf *h, uint32_t key, const char *path)
{
    while (key && *path) {
        size_t n = strcspn(path, "\\");
        struct find f = {h, path, n, 0};
        regf_each_subkey(h, key, find_cb, &f);
        key = f.found;
        path += n + (path[n] == '\\');
    }
    return key;
}

int regf_each_value(const struct regf *h, uint32_t key, regf_value_fn fn, void *ctx)
{
    const uint8_t *nk = typed(h, key, "nk", 76, NULL);
    if (!nk)
        return -1;
    uint32_t n = le32(nk + 36), len;
    if (!n)
        return 0;
    const uint8_t *list = cell(h, le32(nk + 40), 0, &len);
    if (!list || n > len / 4)
        return -1;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t vlen;
        const uint8_t *vk = typed(h, le32(list + 4 * i), "vk", 20, &vlen);
        if (!vk || 20u + le16(vk + 2) > vlen)
            return -1;
        struct regf_value v;
        decode_name(vk + 20, le16(vk + 2), le16(vk + 16) & VK_COMP_NAME, v.name, sizeof v.name);
        v.type = le32(vk + 12);
        uint32_t size = le32(vk + 4);
        if (size & VK_INLINE) {
            /* 不超过 4 字节的数据直接放在偏移字段里。 */
            v.len = size & ~VK_INLINE;
            v.data = vk + 8;
            if (v.len > 4)
                return -1;
        } else {
            v.len = size;
            v.data = size > VK_MAX_DIRECT ? NULL : cell(h, le32(vk + 8), size, NULL);
            if (!v.data)
                return -1;
        }
        int r = fn(ctx, &v);
        if (r)
            return r;
    }
    return 0;
}

struct find_value {
    const char *name;
    struct regf_value *out;
};

static int find_value_cb(void *ctx, const struct regf_value *v)
{
    struct find_value *f = ctx;
    if (strcasecmp(v->name, f->name))
        return 0;
    *f->out = *v;
    return 1;
}

int regf_value(const struct regf *h, uint32_t key, const char *name, struct regf_value *out)
{
    struct find_value f = {name, out};
    return regf_each_value(h, key, find_value_cb, &f) == 1;
}
