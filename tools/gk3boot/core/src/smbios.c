/* libgk3core：从SMBIOS结构表取整机序列号。
 *
 * 取值与device/huawei/gaokun3/bin/gaokun3-serialno.sh一致：先Type 1（System Information）偏移0x07，
 * 再Type 3（System Enclosure）偏移0x07，分别对应Linux的/sys/class/dmi/id/product_serial与
 * chassis_serial（drivers/firmware/dmi_scan.c的dmi_decode：同类型只取第一个结构）。脚本用read -r读sysfs，
 * 只取到第一个换行为止，并去掉首尾的空格与制表符；这里照做，然后空、None、Default…、To be filled…、
 * 含[A-Za-z0-9._-]以外字符的一律跳过。
 * 脚本的第三个来源（SoC序列号）在UEFI里拿不到：两项都不可用时返回GK3_ENOENT，入口不传序列号，
 * 由Android侧的脚本照旧决定。先取到的那一项可用但放不下时返回GK3_ENOSPC、不退到下一项，
 * 同样交给脚本（脚本没有长度限制，会用这一项），免得两边选出不同的来源。
 * 结构表按SMBIOS 3.x入口的语义遍历，遇到Type 127即结束；2.x入口给出的结构个数不看（本机固件提供3.x入口）。 */
#include "gk3core.h"

#define SMBIOS_TYPE_SYSTEM    1u
#define SMBIOS_TYPE_ENCLOSURE 3u
#define SMBIOS_TYPE_END       127u
#define SMBIOS_SERIAL_OFF     0x07u

/* 第idx个字符串（从1起），strs指向格式化区之后，end是字符串集合末尾的第二个NUL。找不到返回NULL。 */
static const uint8_t *smbios_string(const uint8_t *strs, const uint8_t *end, uint8_t idx, size_t *len)
{
    const uint8_t *p = strs;
    if (!idx)
        return NULL;
    for (uint8_t i = 1; p < end && *p; i++) {
        const uint8_t *q = p;
        while (q < end && *q)
            q++;
        if (i == idx) {
            *len = (size_t)(q - p);
            return p;
        }
        p = q + 1;
    }
    return NULL;
}

static bool has_prefix(const uint8_t *s, size_t n, const char *pfx)
{
    size_t k = gk3_strnlen(pfx, 64);
    return n >= k && !gk3_memcmp(s, pfx, k);
}

typedef enum { SERIAL_OK, SERIAL_SKIP, SERIAL_TOO_LONG } serial_take;

/* 截到第一个换行、去首尾空白后按脚本的规则判断；可用且放得下时复制到out（NUL结尾）。 */
static serial_take take_serial(const uint8_t *s, size_t n, char *out, size_t out_len)
{
    for (size_t i = 0; i < n; i++)
        if (s[i] == '\n') {
            n = i;
            break;
        }
    while (n && (*s == ' ' || *s == '\t')) {
        s++;
        n--;
    }
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t'))
        n--;
    if (!n || (n == 4 && !gk3_memcmp(s, "None", 4)) || has_prefix(s, n, "Default") ||
        has_prefix(s, n, "To be filled"))
        return SERIAL_SKIP;
    for (size_t i = 0; i < n; i++) {
        uint8_t c = s[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' ||
              c == '_' || c == '-'))
            return SERIAL_SKIP;
    }
    if (n + 1 > out_len)
        return SERIAL_TOO_LONG;
    gk3_memcpy(out, s, n);
    out[n] = 0;
    return SERIAL_OK;
}

gk3_err gk3_smbios_serial(const uint8_t *table, size_t len, char *out, size_t out_len, unsigned *type)
{
    const uint8_t *p = table, *end = table + len;
    const uint8_t *found[2] = {NULL, NULL};   /* Type 1、Type 3的第一个结构 */
    const uint8_t *strs[2] = {NULL, NULL}, *strs_end[2] = {NULL, NULL};

    if (!out_len)
        return GK3_ENOSPC;
    out[0] = 0;
    if (!table || !len)
        return GK3_EINVAL;
    for (unsigned n = 0; n < 4096 && p + 4 <= end; n++) {
        uint8_t t = p[0], hl = p[1];
        const uint8_t *s, *q;
        if (hl < 4 || p + hl > end)
            break;
        s = p + hl;
        q = s;
        while (q + 1 < end && (q[0] || q[1]))
            q++;
        if (q + 1 >= end)
            break;                          /* 字符串集合没有结尾：表被截断 */
        for (unsigned k = 0; k < 2; k++) {
            unsigned want = k ? SMBIOS_TYPE_ENCLOSURE : SMBIOS_TYPE_SYSTEM;
            if (t == want && !found[k] && hl > SMBIOS_SERIAL_OFF) {
                found[k] = p;
                strs[k] = s;
                strs_end[k] = q + 1;
            }
        }
        if (t == SMBIOS_TYPE_END)
            break;
        p = q + 2;
    }
    for (unsigned k = 0; k < 2; k++) {
        const uint8_t *v;
        size_t vn = 0;
        if (!found[k])
            continue;
        v = smbios_string(strs[k], strs_end[k], found[k][SMBIOS_SERIAL_OFF], &vn);
        if (!v)
            continue;
        switch (take_serial(v, vn, out, out_len)) {
        case SERIAL_OK:
            if (type)
                *type = k ? SMBIOS_TYPE_ENCLOSURE : SMBIOS_TYPE_SYSTEM;
            return GK3_OK;
        case SERIAL_TOO_LONG:
            return GK3_ENOSPC;
        case SERIAL_SKIP:
            break;
        }
    }
    return GK3_ENOENT;
}
