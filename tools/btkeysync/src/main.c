#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "btconf.h"
#include "merge.h"
#include "regf.h"
#include "winbt.h"

#define MAX_DEVS 64

static void die(const char *what, const char *path)
{
    fprintf(stderr, "btkeysync: %s: %s\n", what, path);
    exit(1);
}

static char *slurp(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    char *buf = malloc((size_t)n + 1);
    if (fread(buf, 1, (size_t)n, f) != (size_t)n)
        die("read failed", path);
    fclose(f);
    buf[n] = 0;
    if (len)
        *len = (size_t)n;
    return buf;
}

/* 写临时文件再改名；已有文件的属主和权限照搬（配置文件属于 bluetooth 用户）。 */
static void replace_file(const char *path, const struct btconf *c)
{
    char tmp[4096];
    snprintf(tmp, sizeof tmp, "%s.btkeysync", path);
    char *text = btconf_serialize(c);
    FILE *f = fopen(tmp, "wb");
    if (!f)
        die("cannot write", tmp);
    struct stat st;
    if (!stat(path, &st) && (fchmod(fileno(f), st.st_mode & 07777) || fchown(fileno(f), st.st_uid, st.st_gid)))
        die("cannot copy owner and mode", tmp);
    if (fputs(text, f) < 0 || fflush(f) || fsync(fileno(f)) || fclose(f) || rename(tmp, path))
        die("cannot write", path);
    free(text);
}

static void print_hex(const char *label, const uint8_t *d, size_t n)
{
    printf("  %s ", label);
    for (size_t i = 0; i < n; i++)
        printf("%02x", d[i]);
    putchar('\n');
}

static int read_hive(const char *path, struct winbt_dev *dev)
{
    size_t len;
    char *buf = slurp(path, &len);
    struct regf h;
    if (!buf || regf_open(&h, (const uint8_t *)buf, len))
        die("not a registry hive", path);
    if (h.dirty)
        fprintf(stderr, "btkeysync: %s has unflushed changes in its transaction log; keys may be stale\n", path);
    int n = winbt_read(&h, dev, MAX_DEVS);
    if (n < 0)
        die("no current control set", path);
    free(buf);
    return n;
}

static int cmd_dump(const char *hive)
{
    static struct winbt_dev dev[MAX_DEVS];
    int n = read_hive(hive, dev);
    for (int i = 0; i < n; i++) {
        const struct winbt_dev *d = &dev[i];
        const uint8_t *a = d->adapter, *b = d->addr;
        printf("adapter %02x:%02x:%02x:%02x:%02x:%02x device %02x:%02x:%02x:%02x:%02x:%02x name \"%s\"\n", a[0], a[1],
               a[2], a[3], a[4], a[5], b[0], b[1], b[2], b[3], b[4], b[5], d->name);
        if (d->has_link_key)
            print_hex("link_key", d->link_key, 16);
        if (d->has_ltk) {
            print_hex("ltk", d->ltk, 16);
            print_hex("rand", d->rand, 8);
            printf("  ediv %u key_len %u addr_type %d\n", d->ediv, d->key_len, d->addr_type);
        }
        if (d->has_irk)
            print_hex("irk", d->irk, 16);
    }
    return 0;
}

static int cmd_merge(const char *hive, const char *conf_path, const char *state_path, bool le)
{
    static struct winbt_dev dev[MAX_DEVS];
    int n = read_hive(hive, dev);

    struct btconf conf, state;
    char *text = slurp(conf_path, NULL);
    if (!text || btconf_parse(&conf, text))
        die("cannot parse", conf_path);
    free(text);
    text = slurp(state_path, NULL);
    if (btconf_parse(&state, text ? text : ""))
        die("cannot parse", state_path);
    free(text);

    struct merge_result r;
    if (btks_merge(&conf, &state, dev, (size_t)n, le, &r))
        die("no [Adapter] Address yet", conf_path);
    if (r.imported) {
        replace_file(conf_path, &conf);
        replace_file(state_path, &state);
    }
    printf("imported %d unchanged %d other_adapter %d unsupported %d\n", r.imported, r.unchanged, r.other_adapter,
           r.unsupported);
    btconf_free(&conf);
    btconf_free(&state);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "dump"))
        return cmd_dump(argv[2]);
    bool le = argc == 6 && !strcmp(argv[2], "--le");
    if ((argc == 5 || le) && !strcmp(argv[1], "merge"))
        return cmd_merge(argv[2 + le], argv[3 + le], argv[4 + le], le);
    fprintf(stderr,
            "usage: btkeysync dump <SYSTEM hive>\n"
            "       btkeysync merge [--le] <SYSTEM hive> <bt_config.conf> <state file>\n");
    return 2;
}
