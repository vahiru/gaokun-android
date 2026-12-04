/*
 * 出厂预置的蓝牙 / WLAN地址：从固件闪存的DPP分区读出，写进交给内核的设备树。
 *
 * DPP（Device Provisioning Partition）是高通固件存放出厂数据的分区，内容是固件自己的"RWFS"格式：
 * 第一个4 KiB块里是两段头和一张定长目录，数据区从头里给出的偏移开始。布局取自本机BIOS 2.16的
 * DppDxe与实机分区内容（QcomBds用同一组名字读写QCOM / BT.PROVISION、WLAN.PROVISION）：
 *
 *   0x00  "RWFS"  u32 块大小  u32 第二段头的偏移 ...
 *   +0x00 "RWFS"  u32 本段长度  u32 目录偏移  u32 目录字节数  u32 目录项数  u32 数据区偏移  u32 数据区长度
 *   目录项（244字节）：UCS-2名字[49]  UCS-2类型[49]  u32 占用  u32 长度  u32 有效  u32 数据区内偏移
 *
 * Windows的蓝牙与WLAN驱动用的就是这两项，所以用它们才能与Windows报出同一个地址。
 */
#include "gk3core.h"

#define RWFS_MAGIC 0x53465752u /* "RWFS" */
#define RWFS_NAME_CHARS 49u
#define RWFS_ENTRY_SIZE (2u * RWFS_NAME_CHARS * 2u + 48u)

static bool name_eq(const uint8_t *ucs2, const char *s)
{
    for (uint32_t i = 0; i < RWFS_NAME_CHARS; i++) {
        uint16_t c = (uint16_t)(ucs2[2 * i] | ucs2[2 * i + 1] << 8);
        if (c != (uint8_t)s[i])
            return false;
        if (!c)
            return true;
    }
    return false;
}

gk3_err gk3_dpp_find(const uint8_t *head, size_t head_len, uint64_t part_len, const char *type, const char *name,
                     uint64_t *off, uint32_t *size)
{
    if (head_len < 12 || gk3_le32(head) != RWFS_MAGIC)
        return GK3_EMAGIC;
    uint32_t h2 = gk3_le32(head + 8);
    if (h2 > head_len || head_len - h2 < 28 || gk3_le32(head + h2) != RWFS_MAGIC)
        return GK3_EMAGIC;
    uint32_t dir = gk3_le32(head + h2 + 8), n = gk3_le32(head + h2 + 16), data = gk3_le32(head + h2 + 20);
    if (dir > head_len || n > (head_len - dir) / RWFS_ENTRY_SIZE)
        return GK3_ERANGE;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *e = head + dir + i * RWFS_ENTRY_SIZE, *f = e + 4 * RWFS_NAME_CHARS;
        if (!gk3_le32(f + 8) || !name_eq(e, name) || !name_eq(e + 2 * RWFS_NAME_CHARS, type))
            continue;
        uint64_t o = (uint64_t)data + gk3_le32(f + 12);
        uint32_t sz = gk3_le32(f + 4);
        if (o > part_len || sz > part_len - o)
            return GK3_ERANGE;
        *off = o;
        *size = sz;
        return GK3_OK;
    }
    return GK3_ENOENT;
}

/* 单播、非全零（全零是"未预置"；组播位为1的不是设备地址） */
static bool addr_ok(const uint8_t a[6])
{
    return !(a[0] & 1) && (a[0] | a[1] | a[2] | a[3] | a[4] | a[5]);
}

gk3_err gk3_prov_bt(const uint8_t *rec, size_t len, uint8_t addr[6])
{
    if (len < 8 || rec[0] != 1)
        return GK3_EVERSION;
    if (rec[1] != 6 || !addr_ok(rec + 2))
        return GK3_EINVAL;
    gk3_memcpy(addr, rec + 2, 6);
    return GK3_OK;
}

gk3_err gk3_prov_wlan(const uint8_t *rec, size_t len, uint8_t addr[6])
{
    if (len < 9 || rec[0] != 1)
        return GK3_EVERSION;
    if (rec[1] != 7 || rec[2] < 1 || !addr_ok(rec + 3))
        return GK3_EINVAL;
    gk3_memcpy(addr, rec + 3, 6);
    return GK3_OK;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

gk3_err gk3_fdt_find_prop(const uint8_t *fdt, size_t len, const char *prop, uint32_t val_len, size_t *val_off)
{
    if (len < 40 || be32(fdt) != 0xd00dfeedu)
        return GK3_EMAGIC;
    uint32_t total = be32(fdt + 4), st = be32(fdt + 8), str = be32(fdt + 12), str_sz = be32(fdt + 32),
             st_sz = be32(fdt + 36);
    if (total > len || st > total || st_sz > total - st || str > total || str_sz > total - str)
        return GK3_ERANGE;
    size_t want = gk3_strnlen(prop, 64) + 1, found = 0;
    const uint8_t *s = fdt + st;
    for (uint32_t p = 0; p + 4 <= st_sz;) {
        uint32_t tok = be32(s + p);
        p += 4;
        if (tok == 1) { /* FDT_BEGIN_NODE：名字，NUL结尾，补齐到4字节 */
            while (p < st_sz && s[p])
                p++;
            p = (p + 4) & ~3u;
        } else if (tok == 3) { /* FDT_PROP */
            if (p + 8 > st_sz)
                return GK3_ERANGE;
            uint32_t l = be32(s + p), nameoff = be32(s + p + 4);
            p += 8;
            if (l > st_sz - p)
                return GK3_ERANGE;
            if (l == val_len && nameoff < str_sz && str_sz - nameoff >= want &&
                !gk3_memcmp(fdt + str + nameoff, prop, want)) {
                if (found)
                    return GK3_EDUP;
                found = (size_t)st + p;
            }
            p = (p + l + 3) & ~3u;
        } else if (tok == 9) { /* FDT_END */
            break;
        } else if (tok != 2 && tok != 4) { /* FDT_END_NODE、FDT_NOP之外都是坏表 */
            return GK3_EINVAL;
        }
    }
    if (!found)
        return GK3_ENOENT;
    *val_off = found;
    return GK3_OK;
}
