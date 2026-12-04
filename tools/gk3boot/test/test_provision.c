/* DPP（RWFS）目录、预置记录与FDT属性定位。分区内容是按实机布局手工拼的（实机的分区含本机地址，不放进仓库）。 */
#include "t.h"

#define ENTRY 244
#define DATA 0x1000

static unsigned char part[0x3000];

static void put32(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)v, p[1] = (unsigned char)(v >> 8), p[2] = (unsigned char)(v >> 16), p[3] = (unsigned char)(v >> 24);
}

static void ucs2(unsigned char *p, const char *s)
{
    for (; *s; s++, p += 2)
        p[0] = (unsigned char)*s;
}

static void entry(unsigned i, const char *type, const char *name, unsigned valid, unsigned off, const void *data,
                  unsigned size)
{
    unsigned char *e = part + 0x88 + i * ENTRY;
    ucs2(e, name);
    ucs2(e + 98, type);
    put32(e + 196, 0x100);
    put32(e + 200, size);
    put32(e + 204, valid);
    put32(e + 208, off);
    memcpy(part + DATA + off, data, size);
}

static void build(void)
{
    static const unsigned char wlan[] = {1, 7, 1, 0x02, 0x11, 0x22, 0x33, 0x44, 0x55},
                               bt[] = {1, 6, 0x02, 0xaa, 0xbb, 0xcc, 0xdd, 0xee}, stale[] = {1, 6, 2, 9, 9, 9, 9, 9};
    memset(part, 0, sizeof(part));
    memcpy(part, "RWFS", 4);
    put32(part + 4, 0x1000);
    put32(part + 8, 0x44);
    memcpy(part + 0x44, "RWFS", 4);
    put32(part + 0x48, 0x44);
    put32(part + 0x4c, 0x88);
    put32(part + 0x50, 16 * ENTRY);
    put32(part + 0x54, 16);
    put32(part + 0x58, DATA);
    put32(part + 0x5c, sizeof(part) - DATA);
    entry(0, "QCOM", "BT.PROVISION", 0, 0x300, stale, sizeof(stale));   /* 已删除的旧项 */
    entry(1, "QCOM", "WLAN.PROVISION", 1, 0x100, wlan, sizeof(wlan));
    entry(2, "OEM", "BT.PROVISION", 1, 0x400, stale, sizeof(stale));    /* 类型不同 */
    entry(3, "QCOM", "BT.PROVISION", 1, 0x200, bt, sizeof(bt));
    entry(4, "QCOM", "BT.PROVISION.G", 1, 0x500, stale, sizeof(stale)); /* 名字只是前缀相同 */
}

/* 一棵最小的树：/ { a { local-bd-address = [6字节]; x = <4字节>; }; b { local-mac-address = [6字节]; }; } */
static size_t fdt(unsigned char *out, int dup)
{
    static const char strs[] = "local-bd-address\0x\0local-mac-address";
    unsigned char *p = out + 40;
#define BE(v) (p[0] = (unsigned char)((v) >> 24), p[1] = (unsigned char)((v) >> 16), p[2] = (unsigned char)((v) >> 8), p[3] = (unsigned char)(v), p += 4)
#define NODE(n) (BE(1), memset(p, 0, 4), memcpy(p, n, strlen(n)), p += 4)
#define PROP(off, len, fill) (BE(3), BE(len), BE(off), memset(p, fill, 8), p += ((len) + 3) & ~3)
    BE(1), BE(0);
    NODE("a");
    PROP(0, 6, 0x11);
    PROP(17, 4, 0x22);
    BE(2);
    NODE("b");
    PROP(19, 6, 0x33);
    if (dup)
        PROP(0, 6, 0x44);
    BE(2);
    BE(2), BE(9);
    size_t st_sz = (size_t)(p - (out + 40));
    memcpy(p, strs, sizeof(strs));
    size_t total = 40 + st_sz + sizeof(strs);
    p = out;
    BE(0xd00dfeedu), BE(total), BE(40), BE(40 + st_sz), BE(0), BE(17), BE(16), BE(0), BE(sizeof(strs)), BE(st_sz);
    return total;
}

void test_provision(void)
{
    uint64_t off = 0;
    uint32_t size = 0;
    uint8_t a[6];
    build();

    CHECK_EQ(gk3_dpp_find(part, 0x1000, sizeof(part), "QCOM", "BT.PROVISION", &off, &size), GK3_OK);
    CHECK_EQ(off, DATA + 0x200);
    CHECK_EQ(size, 8);
    CHECK_EQ(gk3_prov_bt(part + off, size, a), GK3_OK);
    CHECK_MEM(a, "\x02\xaa\xbb\xcc\xdd\xee", 6);
    CHECK_EQ(gk3_dpp_find(part, 0x1000, sizeof(part), "QCOM", "WLAN.PROVISION", &off, &size), GK3_OK);
    CHECK_EQ(gk3_prov_wlan(part + off, size, a), GK3_OK);
    CHECK_MEM(a, "\x02\x11\x22\x33\x44\x55", 6);
    CHECK_EQ(gk3_dpp_find(part, 0x1000, sizeof(part), "QCOM", "NOPE", &off, &size), GK3_ENOENT);
    /* 数据越过分区末尾 */
    CHECK_EQ(gk3_dpp_find(part, 0x1000, DATA + 0x204, "QCOM", "BT.PROVISION", &off, &size), GK3_ERANGE);
    /* 目录伸出给的缓冲区、魔数不对 */
    CHECK_EQ(gk3_dpp_find(part, 0x800, sizeof(part), "QCOM", "BT.PROVISION", &off, &size), GK3_ERANGE);
    part[0x44] = 'X';
    CHECK_EQ(gk3_dpp_find(part, 0x1000, sizeof(part), "QCOM", "BT.PROVISION", &off, &size), GK3_EMAGIC);

    /* 记录：版本、长度、未预置（全零）与组播地址 */
    CHECK_EQ(gk3_prov_bt((const uint8_t *)"\x02\x06\x02\x01\x01\x01\x01\x01", 8, a), GK3_EVERSION);
    CHECK_EQ(gk3_prov_bt((const uint8_t *)"\x01\x05\x02\x01\x01\x01\x01\x01", 8, a), GK3_EINVAL);
    CHECK_EQ(gk3_prov_bt((const uint8_t *)"\x01\x06\x00\x00\x00\x00\x00\x00", 8, a), GK3_EINVAL);
    CHECK_EQ(gk3_prov_bt((const uint8_t *)"\x01\x06\x01\x01\x01\x01\x01\x01", 8, a), GK3_EINVAL);
    CHECK_EQ(gk3_prov_bt((const uint8_t *)"\x01\x06\x02\x01\x01\x01\x01", 7, a), GK3_EVERSION);
    CHECK_EQ(gk3_prov_wlan((const uint8_t *)"\x01\x07\x00\x02\x01\x01\x01\x01\x01", 9, a), GK3_EINVAL);

    unsigned char t[256];
    size_t n = fdt(t, 0), v = 0;
    CHECK_EQ(gk3_fdt_find_prop(t, n, "local-bd-address", 6, &v), GK3_OK);
    CHECK(v && t[v] == 0x11 && t[v + 5] == 0x11, "local-bd-address的值偏移 %zu", v);
    CHECK_EQ(gk3_fdt_find_prop(t, n, "local-mac-address", 6, &v), GK3_OK);
    CHECK(t[v] == 0x33, "local-mac-address的值偏移 %zu", v);
    CHECK_EQ(gk3_fdt_find_prop(t, n, "local-bd-address", 4, &v), GK3_ENOENT);   /* 长度不符不算 */
    CHECK_EQ(gk3_fdt_find_prop(t, n, "x", 6, &v), GK3_ENOENT);
    CHECK_EQ(gk3_fdt_find_prop(t, n - 1, "x", 4, &v), GK3_ERANGE);
    n = fdt(t, 1);
    CHECK_EQ(gk3_fdt_find_prop(t, n, "local-bd-address", 6, &v), GK3_EDUP);
    t[0] = 0;
    CHECK_EQ(gk3_fdt_find_prop(t, n, "local-bd-address", 6, &v), GK3_EMAGIC);
}
