/* ramdisk解压与结构判断。gzip样本用zlib现场压（各压缩级别与策略、带FNAME等头字段、多成员），
 * lz4样本是真正的lz4按构建系统的参数压的（test/gen_ramdisk_vectors.py里写了怎么生成）。 */
#include <zlib.h>

#include "t.h"

static unsigned char work[GK3_RD_WORK_SIZE];

#define BOTH (GK3_RD_FIRST_STAGE | GK3_RD_RECOVERY)

/* gk3_ramdisk_scan的错误码；found写进*f */
static gk3_err scan(const unsigned char *in, size_t n, unsigned want, unsigned *f)
{
    *f = 0xffu;
    return gk3_ramdisk_scan(in, n, work, want, f, NULL);
}

typedef struct {
    unsigned char *p;
    size_t n, cap;
    unsigned calls, stop_after;     /* stop_after：第几次调用返回false（0表示不停） */
} sink_buf;

static bool collect(void *ctx, const uint8_t *p, size_t n)
{
    sink_buf *s = ctx;
    if (s->n + n > s->cap) {
        s->cap = (s->n + n) * 2;
        s->p = realloc(s->p, s->cap);
    }
    memcpy(s->p + s->n, p, n);
    s->n += n;
    s->calls++;
    return !(s->stop_after && s->calls >= s->stop_after);
}

/* —— 按mkbootfs的写法拼newc cpio —— */

typedef struct {
    unsigned char *p;
    size_t n, cap;
    unsigned ino;
} cpio;

static void cpio_put(cpio *c, const void *d, size_t n)
{
    if (c->n + n > c->cap) {
        c->cap = (c->n + n) * 2 + 4096;
        c->p = realloc(c->p, c->cap);
    }
    memcpy(c->p + c->n, d, n);
    c->n += n;
}

static void cpio_pad(cpio *c, size_t a)
{
    static const unsigned char z[512];
    cpio_put(c, z, (a - c->n % a) % a);
}

static void cpio_add(cpio *c, const char *name, unsigned mode, const void *data, size_t len)
{
    char h[111];
    snprintf(h, sizeof(h), "070701%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x", 300000 + c->ino++, mode, 0, 0,
             1, 0, (unsigned)len, 0, 0, 0, 0, (unsigned)strlen(name) + 1, 0);
    cpio_put(c, h, 110);
    cpio_put(c, name, strlen(name) + 1);
    cpio_pad(c, 4);
    cpio_put(c, data, len);
    cpio_pad(c, 4);
}

static void cpio_end(cpio *c)
{
    cpio_add(c, "TRAILER!!!", 0755, "", 0);
    cpio_pad(c, 256);
}

static uint32_t xs32(uint32_t *x)
{
    *x ^= *x << 13;
    *x ^= *x >> 17;
    *x ^= *x << 5;
    return *x;
}

/* 一份像样的ramdisk：前面一堆普通文件，names里的条目夹在中间 */
static void build(cpio *c, const char *const *names, size_t nn, bool end)
{
    static const char rc[] = "on early-init\n    start ueventd\n";
    unsigned char blob[3000];
    uint32_t x = 0x1234567u;
    for (size_t i = 0; i < sizeof(blob); i++)
        blob[i] = (unsigned char)(xs32(&x) % 23u + 'a');
    cpio_add(c, "system", 040755, "", 0);
    cpio_add(c, "system/bin", 040755, "", 0);
    for (unsigned i = 0; i < 40; i++) {
        char n[64];
        snprintf(n, sizeof(n), "system/bin/tool%u", i);
        cpio_add(c, n, 0100755, blob, (i * 97u) % sizeof(blob));
        if (i == 20)
            for (size_t k = 0; k < nn; k++)
                cpio_add(c, names[k], names[k][strlen(names[k]) - 1] == '/' ? 040755 : 0100755, rc, sizeof(rc) - 1);
    }
    cpio_add(c, "init.rc", 0100644, rc, sizeof(rc) - 1);
    if (end)
        cpio_end(c);
}

/* —— gzip（zlib） —— */

static unsigned char *gz(const unsigned char *in, size_t n, int level, int strategy, bool hdr, size_t *out_n)
{
    z_stream z;
    gz_header h;
    size_t cap = n + n / 8 + 1024;
    unsigned char *out = malloc(cap);
    memset(&z, 0, sizeof(z));
    deflateInit2(&z, level, Z_DEFLATED, 15 + 16, 9, strategy);
    if (hdr) {
        static unsigned char extra[] = "GK3x\4\0abcd";
        memset(&h, 0, sizeof(h));
        h.name = (Bytef *)"ramdisk.cpio";
        h.comment = (Bytef *)"gk3 test";
        h.extra = extra;
        h.extra_len = sizeof(extra) - 1;
        h.hcrc = 1;
        h.os = 3;
        deflateSetHeader(&z, &h);
    }
    z.next_in = (Bytef *)in;
    z.avail_in = (uInt)n;
    z.next_out = out;
    z.avail_out = (uInt)cap;
    deflate(&z, Z_FINISH);
    *out_n = z.total_out;
    deflateEnd(&z);
    return out;
}

static void expect_unpack(const char *what, const unsigned char *in, size_t n, const unsigned char *want, size_t want_n,
                          gk3_rd_comp want_comp)
{
    sink_buf s = {0};
    gk3_rd_comp comp = (gk3_rd_comp)99;
    gk3_err e = gk3_ramdisk_unpack(in, n, work, collect, &s, &comp);
    CHECK(e == GK3_OK && comp == want_comp && s.n == want_n && !memcmp(s.p, want, want_n),
          "%s：e=%s comp=%d，长度%zu（期望%zu）", what, gk3_strerror(e), comp, s.n, want_n);
    free(s.p);
}

static void test_gzip_roundtrip(void)
{
    static const char *const rab[] = {"first_stage_ramdisk", "system/bin/recovery"};
    static const int strat[] = {Z_DEFAULT_STRATEGY, Z_FILTERED, Z_HUFFMAN_ONLY, Z_RLE, Z_FIXED};
    cpio c = {0};
    build(&c, rab, 2, true);
    for (int level = 0; level <= 9; level += 3) {
        for (size_t s = 0; s < sizeof(strat) / sizeof(strat[0]); s++) {
            size_t n;
            unsigned char *z = gz(c.p, c.n, level, strat[s], (level + (int)s) & 1, &n);
            char what[64];
            gk3_rd_comp comp;
            unsigned f = 0;
            snprintf(what, sizeof(what), "gzip级别%d策略%d", level, strat[s]);
            expect_unpack(what, z, n, c.p, c.n, GK3_RD_GZIP);
            CHECK(gk3_ramdisk_scan(z, n, work, BOTH, &f, &comp) == GK3_OK && f == BOTH && comp == GK3_RD_GZIP,
                  "%s：两样都应见到（found=%u）", what, f);
            free(z);
        }
    }
    /* 不压缩 */
    expect_unpack("不压缩的cpio", c.p, c.n, c.p, c.n, GK3_RD_RAW);
    {
        unsigned f;
        CHECK(scan(c.p, c.n, BOTH, &f) == GK3_OK && f == BOTH, "不压缩：found=%u", f);
    }
    /* 两个gzip成员首尾相接，中间有0填充 */
    {
        size_t n1, n2, half = c.n / 3;
        unsigned char *a = gz(c.p, half, 6, Z_DEFAULT_STRATEGY, false, &n1);
        unsigned char *b = gz(c.p + half, c.n - half, 9, Z_DEFAULT_STRATEGY, true, &n2);
        unsigned char *ab = calloc(1, n1 + 7 + n2);
        memcpy(ab, a, n1);
        memcpy(ab + n1 + 7, b, n2);
        unsigned f;
        expect_unpack("两个gzip成员", ab, n1 + 7 + n2, c.p, c.n, GK3_RD_GZIP);
        CHECK(scan(ab, n1 + 7 + n2, BOTH, &f) == GK3_OK && f == BOTH, "两个gzip成员：found=%u", f);
        free(a);
        free(b);
        free(ab);
    }
    free(c.p);
}

/* 偏斜分布（码长能到15位，走慢路径）、长回溯（跨过环形窗口的回绕）、长度258的匹配 */
static void test_gzip_hard(void)
{
    size_t n = 700000, zn;
    unsigned char *d = malloc(n), *z;
    uint32_t x = 99;
    for (size_t i = 0; i < n;) {
        uint32_t r = xs32(&x);
        if (i > 40000 && r % 7 == 0) {          /* 从32 KiB附近复制一段 */
            size_t dist = 32768 - (r >> 8) % 300, len = 3 + (r >> 20) % 400;
            for (size_t k = 0; k < len && i < n; k++, i++)
                d[i] = d[i - dist];
        } else {                                /* 几何分布的字节：低值多、高值极少 */
            unsigned v = 0;
            while (v < 255 && (xs32(&x) & 3) == 0)
                v++;
            d[i++] = (unsigned char)v;
        }
    }
    for (int level = 1; level <= 9; level += 4) {
        char what[48];
        z = gz(d, n, level, Z_DEFAULT_STRATEGY, false, &zn);
        snprintf(what, sizeof(what), "偏斜数据级别%d", level);
        expect_unpack(what, z, zn, d, n, GK3_RD_GZIP);
        free(z);
    }
    free(d);
}

static void test_lz4_vector(void)
{
    size_t n;
    unsigned char *v = t_vector("ramdisk-rab.cpio.lz4", &n), *two;
    sink_buf s = {0};
    gk3_rd_comp comp;
    gk3_err e;
    unsigned f;
    if (!v)
        return;
    e = gk3_ramdisk_unpack(v, n, work, collect, &s, &comp);
    CHECK(e == GK3_OK && comp == GK3_RD_LZ4, "lz4：e=%s comp=%d", gk3_strerror(e), comp);
    CHECK_EQ(s.n, 84736);                       /* gen_ramdisk_vectors.py的输出长度与CRC32 */
    CHECK_EQ(gk3_crc32(0, s.p, s.n), 0x297ec187u);
    CHECK(scan(v, n, BOTH, &f) == GK3_OK && f == BOTH, "lz4：found=%u", f);
    /* 两份lz4首尾相接（第二份带着自己的魔数），里面是两份cpio */
    two = malloc(2 * n);
    memcpy(two, v, n);
    memcpy(two + n, v, n);
    s.n = 0;
    e = gk3_ramdisk_unpack(two, 2 * n, work, collect, &s, NULL);
    CHECK(e == GK3_OK && s.n == 2 * 84736 && gk3_crc32(0, s.p + 84736, 84736) == 0x297ec187u, "两份lz4：e=%s，长度%zu",
          gk3_strerror(e), s.n);
    CHECK(scan(two, 2 * n, BOTH, &f) == GK3_OK && f == BOTH, "两份lz4：found=%u", f);
    /* 截断 / 块长越界 / 偏移指到输出之前 */
    CHECK_EQ(gk3_ramdisk_unpack(v, n - 100, work, NULL, NULL, NULL), GK3_EINVAL);
    memcpy(two, v, n);
    gk3_put_le32(two + 4, (uint32_t)n);
    CHECK_EQ(gk3_ramdisk_unpack(two, n, work, NULL, NULL, NULL), GK3_EINVAL);
    {
        /* 一个块：1个字面量，然后偏移2的匹配（只输出了1字节） */
        static const unsigned char bad[] = {0x02, 0x21, 0x4c, 0x18, 4, 0, 0, 0, 0x10, 'x', 2, 0};
        static const unsigned char ok[] = {0x02, 0x21, 0x4c, 0x18, 4, 0, 0, 0, 0x10, 'x', 1, 0};
        sink_buf o = {0};
        CHECK_EQ(gk3_ramdisk_unpack(bad, sizeof(bad), work, NULL, NULL, NULL), GK3_EINVAL);
        CHECK(gk3_ramdisk_unpack(ok, sizeof(ok), work, collect, &o, NULL) == GK3_OK && o.n == 5 && !memcmp(o.p, "xxxxx", 5),
              "偏移1的重叠匹配：%zu字节", o.n);
        free(o.p);
    }
    free(two);
    free(s.p);
    free(v);
}

/* names夹在一份像样的ramdisk中间：不压缩与gzip各扫一遍，只找first_stage_ramdisk与两样都找 */
static void expect_found(const char *what, const char *const *names, size_t nn, unsigned want_found)
{
    cpio c = {0};
    size_t zn;
    unsigned char *z;
    unsigned f1, f2, f3;
    gk3_err e1, e2, e3;
    build(&c, names, nn, true);
    z = gz(c.p, c.n, 6, Z_DEFAULT_STRATEGY, false, &zn);
    e1 = scan(c.p, c.n, BOTH, &f1);
    e2 = scan(z, zn, BOTH, &f2);
    e3 = scan(z, zn, GK3_RD_FIRST_STAGE, &f3);
    CHECK(e1 == GK3_OK && e2 == GK3_OK && e3 == GK3_OK && f1 == want_found && f2 == want_found &&
              (f3 & GK3_RD_FIRST_STAGE) == (want_found & GK3_RD_FIRST_STAGE),
          "%s：期望found=%u，得到%u/%u/%u（%s/%s/%s）", what, want_found, f1, f2, f3, gk3_strerror(e1), gk3_strerror(e2),
          gk3_strerror(e3));
    free(z);
    free(c.p);
}

static void test_kinds(void)
{
    {
        static const char *const n[] = {"first_stage_ramdisk", "system/bin/recovery"};
        expect_found("两样都有", n, 2, BOTH);
    }
    {
        static const char *const n[] = {"system/bin/recovery", "first_stage_ramdisk/fstab.gaokun3"};
        expect_found("只有first_stage_ramdisk下的文件", n, 2, BOTH);
    }
    {
        static const char *const n[] = {"./first_stage_ramdisk", "./system/bin/recovery"};
        expect_found("带./前缀", n, 2, BOTH);
    }
    expect_found("都没有（旧结构）", NULL, 0, 0);
    {
        static const char *const n[] = {"first_stage_ramdisk"};
        expect_found("只有first_stage_ramdisk", n, 1, GK3_RD_FIRST_STAGE);
    }
    {
        static const char *const n[] = {"system/bin/recovery"};
        expect_found("只有system/bin/recovery", n, 1, GK3_RD_RECOVERY);
    }
    {
        static const char *const n[] = {"first_stage_ramdisk2", "system/bin/recovery.sh", "xsystem/bin/recovery",
                                        "first_stage_ramdis", "system/bin/recover", "system/bin/recovery/x"};
        expect_found("相近的名字", n, 6, 0);
    }
    /* 两份cpio首尾相接（内核解initramfs也这样接着读）：一样在前一份、一样在后一份 */
    {
        static const char *const a[] = {"first_stage_ramdisk"};
        static const char *const b[] = {"system/bin/recovery"};
        cpio c = {0};
        size_t zn;
        unsigned char *z;
        unsigned f;
        build(&c, a, 1, true);
        build(&c, b, 1, true);
        z = gz(c.p, c.n, 6, Z_DEFAULT_STRATEGY, false, &zn);
        CHECK(scan(z, zn, BOTH, &f) == GK3_OK && f == BOTH, "两份cpio：found=%u", f);
        free(z);
        free(c.p);
    }
    /* 没有TRAILER就结束：已经见到的条目照算；want为0时解到底 */
    {
        cpio c = {0};
        unsigned f;
        build(&c, NULL, 0, false);
        CHECK(scan(c.p, c.n, BOTH, &f) == GK3_OK && f == 0, "没有TRAILER：found=%u", f);
        CHECK(scan(c.p, c.n, 0, &f) == GK3_OK && f == 0, "want=0：found=%u", f);
        free(c.p);
    }
}

static void test_errors(void)
{
    static const char *const legacy[] = {"system/bin/toolbox"};
    static const char *const rab[] = {"first_stage_ramdisk", "system/bin/recovery"};
    cpio c = {0}, r = {0};
    size_t zn, rn;
    unsigned char *z, *rz, *m;
    gk3_rd_comp comp = GK3_RD_LZ4;
    unsigned f;
    build(&c, legacy, 1, true);
    z = gz(c.p, c.n, 6, Z_DEFAULT_STRATEGY, false, &zn);
    m = malloc(zn);

    /* 认不出的格式 */
    CHECK_EQ(gk3_ramdisk_unpack((const uint8_t *)"BZh91AY&", 8, work, NULL, NULL, &comp), GK3_EMAGIC);
    CHECK_EQ(comp, GK3_RD_LZ4);                 /* EMAGIC时不写comp */
    CHECK_EQ(scan((const uint8_t *)"\xfd" "7zXZ\0", 6, BOTH, &f), GK3_EMAGIC);
    CHECK_EQ(f, 0);
    CHECK_EQ(scan((const uint8_t *)"", 0, GK3_RD_FIRST_STAGE, &f), GK3_EMAGIC);
    CHECK_EQ(gk3_ramdisk_unpack(NULL, 10, work, NULL, NULL, NULL), GK3_EINVAL);
    /* newc魔数后面是乱码 / odc格式（070707） */
    memset(m, 'z', 200);
    memcpy(m, "070701", 6);
    CHECK_EQ(scan(m, 200, BOTH, &f), GK3_EINVAL);
    memcpy(m, c.p, 6);
    memcpy(c.p, "070707", 6);
    CHECK_EQ(scan(c.p, c.n, BOTH, &f), GK3_EINVAL);
    memcpy(c.p, m, 6);
    /* 最后一个条目不完整（cpio截断）：说明不了"没有" */
    CHECK_EQ(scan(c.p, c.n - 300, BOTH, &f), GK3_EINVAL);

    /* CRC不符：解压照常交出数据，最后报EVERIFY；判断结构时不核对CRC（入口已核对整份镜像的SHA-1） */
    memcpy(m, z, zn);
    m[zn - 8] ^= 1;
    CHECK_EQ(gk3_ramdisk_unpack(m, zn, work, NULL, NULL, NULL), GK3_EVERIFY);
    CHECK(scan(m, zn, BOTH, &f) == GK3_OK && f == 0, "CRC不符时判断结构照常：found=%u", f);
    /* 截断 */
    CHECK_EQ(gk3_ramdisk_unpack(z, zn / 2, work, NULL, NULL, NULL), GK3_EINVAL);
    CHECK_EQ(gk3_ramdisk_unpack(z, zn - 4, work, NULL, NULL, NULL), GK3_EVERIFY);
    CHECK_EQ(scan(z, zn - 9, BOTH, &f), GK3_EINVAL);   /* 缺了CRC与长度：不完整的成员 */
    CHECK_EQ(scan(z, zn / 2, BOTH, &f), GK3_EINVAL);
    /* 不是deflate（CM≠8）/ 保留的块类型3 */
    memcpy(m, z, zn);
    m[2] = 7;
    CHECK_EQ(gk3_ramdisk_unpack(m, zn, work, NULL, NULL, NULL), GK3_EINVAL);
    {
        static const unsigned char t3[] = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 3, 0x07, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        CHECK_EQ(gk3_ramdisk_unpack(t3, sizeof(t3), work, NULL, NULL, NULL), GK3_EINVAL);
    }

    /* 随机改坏deflate数据里的一个字节：要么报错，要么解出来和原来一样（改到了用不到的位） */
    {
        uint32_t x = 7;
        unsigned bad = 0, same = 0;
        for (int i = 0; i < 3000; i++) {
            sink_buf s = {0};
            size_t at = 10 + xs32(&x) % (zn - 10);
            gk3_err e;
            memcpy(m, z, zn);
            m[at] ^= (unsigned char)(1u << (xs32(&x) % 8));
            e = gk3_ramdisk_unpack(m, zn, work, collect, &s, NULL);
            if (e == GK3_OK)
                same++;
            else
                bad++;
            CHECKQ(e != GK3_OK || (s.n == c.n && !memcmp(s.p, c.p, c.n)), "改了第%zu字节仍返回OK但内容不同", at);
            free(s.p);
        }
        CHECK(bad > 2900, "改坏的样本应几乎都报错：报错%u，未报错%u", bad, same);
    }

    /* 要找的名字都在出错的位置之前见到了：照样返回OK */
    build(&r, rab, 2, true);
    rz = gz(r.p, r.n, 6, Z_DEFAULT_STRATEGY, false, &rn);
    rz[rn - 8] ^= 1;
    CHECK(scan(rz, rn, BOTH, &f) == GK3_OK && f == BOTH, "CRC坏：found=%u", f);
    CHECK(scan(rz, rn * 3 / 4, BOTH, &f) == GK3_OK && f == BOTH, "后面截断：found=%u", f);

    free(rz);
    free(r.p);
    free(m);
    free(z);
    free(c.p);
}

static void test_early_stop(void)
{
    static const char *const rab[] = {"first_stage_ramdisk", "system/bin/recovery"};
    cpio c = {0};
    size_t zn, vn;
    unsigned char *z, *v;
    sink_buf s = {0};
    build(&c, rab, 2, true);
    for (unsigned i = 0; i < 2000; i++) {               /* 让两样名字之后还有大段数据 */
        char n[48];
        snprintf(n, sizeof(n), "system/etc/f%u", i);
        cpio_add(&c, n, 0100644, n, strlen(n));
    }
    cpio_end(&c);
    z = gz(c.p, c.n, 6, Z_DEFAULT_STRATEGY, false, &zn);

    s.stop_after = 1;
    CHECK_EQ(gk3_ramdisk_unpack(z, zn, work, collect, &s, NULL), GK3_OK);
    CHECK(s.calls == 1 && s.n < 16384 + 258 && !memcmp(s.p, c.p, s.n), "gzip：sink要停后不再调用（调用%u次，%zu字节）", s.calls,
          s.n);
    v = t_vector("ramdisk-rab.cpio.lz4", &vn);
    if (v) {
        s.n = s.calls = 0;
        CHECK_EQ(gk3_ramdisk_unpack(v, vn, work, collect, &s, NULL), GK3_OK);
        CHECK(s.calls == 1, "lz4：sink要停后不再调用（调用%u次）", s.calls);
        free(v);
    }
    /* 要找的见到就停：后面截掉三分之一照样OK；只找first_stage_ramdisk时不碰system/bin/recovery */
    {
        unsigned f;
        CHECK(scan(z, zn * 2 / 3, BOTH, &f) == GK3_OK && f == BOTH, "截断：found=%u", f);
        CHECK(scan(z, zn, GK3_RD_FIRST_STAGE, &f) == GK3_OK && f == GK3_RD_FIRST_STAGE, "只找first_stage：found=%u", f);
    }
    /* first_stage_ramdisk排在最前面（mkbootfs排序后的样子）：只找它时解到它就停。第二个gzip成员是坏的：
     * 只找first_stage时碰不到它，两样都找时要解到它、报错 */
    {
        cpio d = {0};
        unsigned f;
        uint32_t x = 5;
        unsigned char *big = malloc(40000), *zz;
        static const unsigned char bad[] = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 3, 0x07, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        for (size_t i = 0; i < 40000; i++)
            big[i] = (unsigned char)xs32(&x);
        cpio_add(&d, "first_stage_ramdisk", 040755, "", 0);
        cpio_add(&d, "init", 0100755, big, 40000);
        cpio_end(&d);
        free(z);
        z = gz(d.p, d.n, 6, Z_DEFAULT_STRATEGY, false, &zn);
        zz = malloc(zn + sizeof(bad));
        memcpy(zz, z, zn);
        memcpy(zz + zn, bad, sizeof(bad));
        CHECK(scan(zz, zn + sizeof(bad), GK3_RD_FIRST_STAGE, &f) == GK3_OK && f == GK3_RD_FIRST_STAGE,
              "只找first_stage：见到就停，不碰后面坏的成员（found=%u）", f);
        CHECK(scan(zz, zn + sizeof(bad), BOTH, &f) == GK3_EINVAL && f == GK3_RD_FIRST_STAGE,
              "两样都找：解到坏的成员报错，found是之前见到的（found=%u）", f);
        CHECK(scan(z, zn, BOTH, &f) == GK3_OK && f == GK3_RD_FIRST_STAGE, "没有坏成员：解到底，found=%u", f);
        free(zz);
        free(big);
        free(d.p);
    }
    free(s.p);
    free(z);
    free(c.p);
}

/* —— 越界防线：这些检查一旦删掉，在UEFI里就是静默的越界读写（ASan在这里能抓到） —— */

typedef struct {
    unsigned char b[64];
    size_t n;
    unsigned bit;
} bitw;

static void put_bits(bitw *w, uint32_t v, unsigned n)   /* deflate的位序：从低位起 */
{
    for (unsigned i = 0; i < n; i++) {
        if (!w->bit)
            w->b[w->n++] = 0;
        if ((v >> i) & 1u)
            w->b[w->n - 1] |= (unsigned char)(1u << w->bit);
        w->bit = (w->bit + 1) & 7u;
    }
}

/* gzip头 + deflate + 8字节（CRC、长度都给0），放进刚好大小的堆缓冲区 */
static unsigned char *gzwrap(const unsigned char *d, size_t n, size_t *out_n)
{
    static const unsigned char h[10] = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 3};
    unsigned char *o = calloc(1, 10 + n + 8);
    memcpy(o, h, 10);
    memcpy(o + 10, d, n);
    *out_n = 10 + n + 8;
    return o;
}

static void test_guards(void)
{
    unsigned char *in;
    size_t n;
    /* 动态块的码长表：重复码18连发三次（3 × 138 = 414 > 286 + 32），第二次就超出HLIT + HDIST */
    {
        bitw w = {{0}, 0, 0};
        put_bits(&w, 1, 1);                          /* BFINAL */
        put_bits(&w, 2, 2);                          /* 动态Huffman */
        put_bits(&w, 0, 5);                          /* HLIT = 257 */
        put_bits(&w, 0, 5);                          /* HDIST = 1 */
        put_bits(&w, 0, 4);                          /* HCLEN = 4：16、17、18、0 */
        put_bits(&w, 0, 3);
        put_bits(&w, 0, 3);
        put_bits(&w, 1, 3);                          /* 18：码长1（码1） */
        put_bits(&w, 1, 3);                          /* 0：码长1（码0） */
        for (int k = 0; k < 3; k++) {
            put_bits(&w, 1, 1);                      /* 18 */
            put_bits(&w, 127, 7);                    /* 重复138次 */
        }
        in = gzwrap(w.b, w.n, &n);
        CHECK_EQ(gk3_ramdisk_unpack(in, n, work, NULL, NULL, NULL), GK3_EINVAL);
        free(in);
    }
    /* stored块声称1000字节，输入只剩18字节 */
    {
        static const unsigned char d[] = {0x01, 0xe8, 0x03, 0x17, 0xfc, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
        in = gzwrap(d, sizeof(d), &n);
        CHECK_EQ(gk3_ramdisk_unpack(in, n, work, NULL, NULL, NULL), GK3_EINVAL);
        free(in);
    }
    /* lz4：字面量长度5，块里只剩3字节 */
    {
        static const unsigned char d[] = {0x02, 0x21, 0x4c, 0x18, 4, 0, 0, 0, 0x50, 'a', 'b', 'c'};
        in = malloc(sizeof(d));
        memcpy(in, d, sizeof(d));
        CHECK_EQ(gk3_ramdisk_unpack(in, sizeof(d), work, NULL, NULL, NULL), GK3_EINVAL);
        free(in);
    }
    /* lz4：20000个字面量后接偏移18000的匹配，sink在第一次（16 KiB）就要停：照约定返回OK */
    {
        size_t bl = 1 + 79 + 20000 + 2, k = 0;
        sink_buf s = {0};
        in = malloc(8 + bl);
        memcpy(in, "\x02\x21\x4c\x18", 4);
        gk3_put_le32(in + 4, (uint32_t)bl);
        in[8 + k++] = 0xf0;                          /* 15 + 78 × 255 + 95 = 20000个字面量，匹配长度4 */
        for (int i = 0; i < 78; i++)
            in[8 + k++] = 255;
        in[8 + k++] = 95;
        for (int i = 0; i < 20000; i++)
            in[8 + k++] = (unsigned char)(i * 7);
        in[8 + k++] = 18000 & 0xff;
        in[8 + k++] = 18000 >> 8;
        s.stop_after = 1;
        CHECK_EQ(gk3_ramdisk_unpack(in, 8 + bl, work, collect, &s, NULL), GK3_OK);
        s.stop_after = 0;
        s.n = s.calls = 0;
        CHECK(gk3_ramdisk_unpack(in, 8 + bl, work, collect, &s, NULL) == GK3_OK && s.n == 20004 &&
                  !memcmp(s.p + 20000, s.p + 2000, 4),
              "不停时完整解出：%zu字节", s.n);
        free(s.p);
        free(in);
    }
    /* cpio截断在头里、在名字里 */
    {
        static const char *const legacy[] = {"system/bin/toolbox"};
        cpio c = {0};
        unsigned f;
        build(&c, legacy, 1, true);                  /* 第一项是"system"：头110字节 + 名字7字节 */
        in = malloc(113);
        memcpy(in, c.p, 113);
        CHECK_EQ(scan(in, 50, BOTH, &f), GK3_EINVAL);
        CHECK_EQ(scan(in, 113, BOTH, &f), GK3_EINVAL);
        free(in);
        free(c.p);
    }
    /* 随机改坏lz4向量：不崩，结果要么报错、要么OK */
    {
        size_t vn;
        unsigned char *v = t_vector("ramdisk-rab.cpio.lz4", &vn);
        uint32_t x = 11;
        if (v) {
            unsigned char *m = malloc(vn);
            for (int i = 0; i < 2000; i++) {
                unsigned f;
                memcpy(m, v, vn);
                for (int k = 0; k < 4; k++)
                    m[4 + xs32(&x) % (vn - 4)] ^= (unsigned char)xs32(&x);
                (void)gk3_ramdisk_unpack(m, vn, work, NULL, NULL, NULL);
                (void)scan(m, vn, BOTH, &f);
            }
            free(m);
            free(v);
        }
        CHECK(1, "改坏的lz4跑完");
    }
}

void test_ramdisk(void)
{
    test_guards();
    test_gzip_roundtrip();
    test_gzip_hard();
    test_lz4_vector();
    test_kinds();
    test_errors();
    test_early_stop();
}
