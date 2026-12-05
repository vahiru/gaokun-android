#include "btconf.h"

#include <stdlib.h>
#include <string.h>

static char *dup_trim(const char *s, size_t n)
{
    while (n && strchr(" \t\r", *s))
        s++, n--;
    while (n && strchr(" \t\r", s[n - 1]))
        n--;
    char *r = malloc(n + 1);
    memcpy(r, s, n);
    r[n] = 0;
    return r;
}

static struct btconf_sec *find_sec(const struct btconf *c, const char *name)
{
    for (size_t i = 0; i < c->n; i++)
        if (!strcmp(c->sec[i].name, name))
            return &c->sec[i];
    return NULL;
}

static struct btconf_kv *find_kv(const struct btconf_sec *s, const char *key)
{
    for (size_t i = 0; s && i < s->n; i++)
        if (!strcmp(s->kv[i].key, key))
            return &s->kv[i];
    return NULL;
}

static struct btconf_sec *add_sec(struct btconf *c, char *name)
{
    c->sec = realloc(c->sec, (c->n + 1) * sizeof *c->sec);
    c->sec[c->n] = (struct btconf_sec){.name = name};
    return &c->sec[c->n++];
}

static void add_kv(struct btconf_sec *s, char *key, char *val)
{
    s->kv = realloc(s->kv, (s->n + 1) * sizeof *s->kv);
    s->kv[s->n++] = (struct btconf_kv){key, val};
}

/* 不比协议栈的 LegacyConfigFile::Read 宽松：它读不了的文件会被它整份丢弃重建，我们也不去改。 */
int btconf_parse(struct btconf *c, const char *text)
{
    struct btconf_sec *cur = NULL;
    *c = (struct btconf){0};
    while (*text) {
        size_t n = strcspn(text, "\n");
        char *line = dup_trim(text, n);
        size_t len = strlen(line);
        text += n + (text[n] == '\n');
        if (!len || line[0] == '#') {
            free(line);
        } else if (line[0] == '[') {
            if (line[len - 1] != ']') {
                free(line);
                return -1;
            }
            char *name = dup_trim(line + 1, len - 2);
            free(line);
            cur = find_sec(c, name);
            if (cur)
                free(name);
            else
                cur = add_sec(c, name);
        } else {
            char *eq = strchr(line, '=');
            if (!eq || !cur) {
                free(line);
                return -1;
            }
            add_kv(cur, dup_trim(line, (size_t)(eq - line)), dup_trim(eq + 1, strlen(eq + 1)));
            free(line);
        }
    }
    return 0;
}

char *btconf_serialize(const struct btconf *c)
{
    size_t size = 1;
    for (size_t i = 0; i < c->n; i++) {
        size += strlen(c->sec[i].name) + 4;
        for (size_t j = 0; j < c->sec[i].n; j++)
            size += strlen(c->sec[i].kv[j].key) + strlen(c->sec[i].kv[j].val) + 4;
    }
    char *out = malloc(size), *p = out;
    for (size_t i = 0; i < c->n; i++) {
        p = stpcpy(stpcpy(stpcpy(p, "["), c->sec[i].name), "]\n");
        for (size_t j = 0; j < c->sec[i].n; j++)
            p = stpcpy(stpcpy(stpcpy(stpcpy(p, c->sec[i].kv[j].key), " = "), c->sec[i].kv[j].val), "\n");
        p = stpcpy(p, "\n");
    }
    *p = 0;
    return out;
}

void btconf_free(struct btconf *c)
{
    for (size_t i = 0; i < c->n; i++) {
        for (size_t j = 0; j < c->sec[i].n; j++) {
            free(c->sec[i].kv[j].key);
            free(c->sec[i].kv[j].val);
        }
        free(c->sec[i].kv);
        free(c->sec[i].name);
    }
    free(c->sec);
    *c = (struct btconf){0};
}

const char *btconf_get(const struct btconf *c, const char *sec, const char *key)
{
    struct btconf_kv *kv = find_kv(find_sec(c, sec), key);
    return kv ? kv->val : NULL;
}

void btconf_set(struct btconf *c, const char *sec, const char *key, const char *val)
{
    struct btconf_sec *s = find_sec(c, sec);
    if (!s)
        s = add_sec(c, strdup(sec));
    struct btconf_kv *kv = find_kv(s, key);
    if (kv) {
        free(kv->val);
        kv->val = strdup(val);
    } else {
        add_kv(s, strdup(key), strdup(val));
    }
}

void btconf_del(struct btconf *c, const char *sec, const char *key)
{
    struct btconf_sec *s = find_sec(c, sec);
    struct btconf_kv *kv = find_kv(s, key);
    if (!kv)
        return;
    free(kv->key);
    free(kv->val);
    memmove(kv, kv + 1, (size_t)(&s->kv[--s->n] - kv) * sizeof *kv);
}
