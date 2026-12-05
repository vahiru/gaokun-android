/* Windows 注册表文件（regf）的只读解析：只做按路径找键、枚举子键与值。 */
#ifndef BTKS_REGF_H
#define BTKS_REGF_H

#include <stddef.h>
#include <stdint.h>

struct regf {
    const uint8_t *d;
    size_t len;
    uint32_t root;
    int dirty; /* 两个序列号不一致：最后一次写入还在事务日志里，读到的可能是旧内容 */
};

struct regf_value {
    char name[64];
    uint32_t type;
    const uint8_t *data;
    uint32_t len;
};

#define REGF_BINARY 3u
#define REGF_DWORD 4u
#define REGF_QWORD 11u

/* 键用单元偏移表示；0 不是合法的键（第一个单元在 0x20）。 */
int regf_open(struct regf *h, const uint8_t *d, size_t len);
int regf_key_name(const struct regf *h, uint32_t key, char *out, size_t n);
/* 路径用反斜杠分隔，不区分大小写；找不到返回 0。 */
uint32_t regf_path(const struct regf *h, uint32_t key, const char *path);

/* 回调返回非 0 就停，并把这个值原样返回。 */
typedef int (*regf_key_fn)(void *ctx, uint32_t key);
typedef int (*regf_value_fn)(void *ctx, const struct regf_value *v);
int regf_each_subkey(const struct regf *h, uint32_t key, regf_key_fn fn, void *ctx);
int regf_each_value(const struct regf *h, uint32_t key, regf_value_fn fn, void *ctx);
/* 找到返回 1。 */
int regf_value(const struct regf *h, uint32_t key, const char *name, struct regf_value *out);

#endif
