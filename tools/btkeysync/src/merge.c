#include "merge.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/*
 * 两边各自保存配对，而外设对同一个主机地址只记最后一次配对的密钥，所以不能每次开机都拿 Windows 的去覆盖：
 * 用户在 Android 里重新配对过的设备，Windows 那份才是过期的。
 *
 * 状态文件记下每台设备上次导入时 Windows 密钥的指纹。只有 Windows 那边的密钥变了（新配对、重新配对）才导入；
 * 没变就不碰配置 —— 这也让用户在 Android 里「忘记」掉的设备不会在下次开机时回来。
 */

#define DEV_TYPE_BREDR 1
#define DEV_TYPE_BLE 2
/* Windows 不保存链路密钥的类型。按未认证的组合密钥报：报成已认证会让协议栈给这条链路超出实际的安全等级。 */
#define LINK_KEY_TYPE_UNAUTH_COMB 4
#define LE_SEC_UNAUTHENTICATE 1

static const char *const LE_KEYS[] = {"LE_KEY_PENC", "LE_KEY_PID", "LE_KEY_PCSRK",
                                      "LE_KEY_LENC", "LE_KEY_LCSRK", "LE_KEY_LID"};

static void hex(char *out, const uint8_t *d, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = "0123456789abcdef"[d[i] >> 4];
        out[2 * i + 1] = "0123456789abcdef"[d[i] & 15];
    }
    out[2 * n] = 0;
}

static void addr_str(char out[18], const uint8_t a[6])
{
    snprintf(out, 18, "%02x:%02x:%02x:%02x:%02x:%02x", a[0], a[1], a[2], a[3], a[4], a[5]);
}

static void fingerprint(char out[17], const uint8_t *d, size_t n)
{
    uint64_t h = 0xcbf29ce484222325ull; /* FNV-1a */
    for (size_t i = 0; i < n; i++)
        h = (h ^ d[i]) * 0x100000001b3ull;
    snprintf(out, 17, "%016llx", (unsigned long long)h);
}

static void set_int(struct btconf *c, const char *sec, const char *key, int v)
{
    char s[16];
    snprintf(s, sizeof s, "%d", v);
    btconf_set(c, sec, key, s);
}

static void add_dev_type(struct btconf *c, const char *sec, int bit)
{
    const char *cur = btconf_get(c, sec, "DevType");
    set_int(c, sec, "DevType", (cur ? atoi(cur) : 0) | bit);
}

/* 状态里的指纹和现在的不一样（或没有）就记下新的并返回 true。 */
static bool key_changed(struct btconf *state, const char *sec, const char *kind, const uint8_t *d, size_t n)
{
    char fp[17];
    fingerprint(fp, d, n);
    const char *old = btconf_get(state, sec, kind);
    if (old && !strcmp(old, fp))
        return false;
    btconf_set(state, sec, kind, fp);
    return true;
}

static void put_classic(struct btconf *c, const char *sec, const struct winbt_dev *d)
{
    /* 协议栈把链路密钥按 HCI 传输顺序的逆序保存（ARRAY16_TO_STREAM），注册表里是传输顺序。 */
    uint8_t key[16];
    char s[33];
    for (int i = 0; i < 16; i++)
        key[i] = d->link_key[15 - i];
    hex(s, key, 16);
    btconf_set(c, sec, "LinkKey", s);
    set_int(c, sec, "LinkKeyType", LINK_KEY_TYPE_UNAUTH_COMB);
    set_int(c, sec, "PinLength", 0);
    add_dev_type(c, sec, DEV_TYPE_BREDR);
}

static void put_le(struct btconf *c, const char *sec, const struct winbt_dev *d)
{
    for (size_t i = 0; i < sizeof LE_KEYS / sizeof *LE_KEYS; i++)
        btconf_del(c, sec, LE_KEYS[i]);

    /* tBTM_LE_PENC_KEYS：ltk[16] rand[8] ediv sec_level key_size，rand / ltk 都是传输顺序，和注册表一致。 */
    uint8_t penc[28];
    char s[57];
    memcpy(penc, d->ltk, 16);
    memcpy(penc + 16, d->rand, 8);
    penc[24] = (uint8_t)d->ediv;
    penc[25] = (uint8_t)(d->ediv >> 8);
    penc[26] = LE_SEC_UNAUTHENTICATE;
    penc[27] = d->key_len ? d->key_len : 16;
    hex(s, penc, sizeof penc);
    btconf_set(c, sec, "LE_KEY_PENC", s);

    if (d->has_irk) {
        /* tBTM_LE_PID_KEYS：irk[16] identity_addr_type identity_addr[6] */
        uint8_t pid[23];
        memcpy(pid, d->irk, 16);
        pid[16] = (uint8_t)d->addr_type;
        memcpy(pid + 17, d->addr, 6);
        hex(s, pid, sizeof pid);
        btconf_set(c, sec, "LE_KEY_PID", s);
    }
    set_int(c, sec, "AddrType", d->addr_type);
    add_dev_type(c, sec, DEV_TYPE_BLE);
}

int btks_merge(struct btconf *conf, struct btconf *state, const struct winbt_dev *dev, size_t n, bool le,
               struct merge_result *res)
{
    *res = (struct merge_result){0};
    const char *local = btconf_get(conf, "Adapter", "Address");
    if (!local)
        return -1;

    for (size_t i = 0; i < n; i++) {
        const struct winbt_dev *d = &dev[i];
        char adapter[18], sec[18];
        addr_str(adapter, d->adapter);
        addr_str(sec, d->addr);
        if (strcasecmp(adapter, local)) {
            res->other_adapter++;
            continue;
        }

        bool wrote = false, kept = false;
        if (d->has_link_key) {
            if (key_changed(state, sec, "Classic", d->link_key, 16)) {
                put_classic(conf, sec, d);
                wrote = true;
            } else {
                kept = true;
            }
        }
        if (d->has_ltk) {
            if (!le || d->addr_type < 0) {
                res->unsupported++;
            } else if (key_changed(state, sec, "LE", d->ltk, 16)) {
                put_le(conf, sec, d);
                wrote = true;
            } else {
                kept = true;
            }
        }
        if (wrote && d->name[0] && !btconf_get(conf, sec, "Name"))
            btconf_set(conf, sec, "Name", d->name);
        res->imported += wrote;
        res->unchanged += !wrote && kept;
    }
    return 0;
}
