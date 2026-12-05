/* Android 蓝牙协议栈的 bt_config.conf：[节] 加 "键 = 值" 的纯文本。状态文件也用这个格式。 */
#ifndef BTKS_BTCONF_H
#define BTKS_BTCONF_H

#include <stddef.h>

struct btconf_kv {
    char *key, *val;
};

struct btconf_sec {
    char *name;
    struct btconf_kv *kv;
    size_t n;
};

struct btconf {
    struct btconf_sec *sec;
    size_t n;
};

int btconf_parse(struct btconf *c, const char *text);
char *btconf_serialize(const struct btconf *c);
void btconf_free(struct btconf *c);

const char *btconf_get(const struct btconf *c, const char *sec, const char *key);
void btconf_set(struct btconf *c, const char *sec, const char *key, const char *val);
void btconf_del(struct btconf *c, const char *sec, const char *key);

#endif
