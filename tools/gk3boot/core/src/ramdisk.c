/* libgk3core：boot镜像ramdisk的解压与结构判断（recovery是否放在boot里）。
 *
 * BOARD_USES_RECOVERY_AS_BOOT时，boot镜像的ramdisk就是recovery的ramdisk，正常开机用的文件在其中的
 * first_stage_ramdisk/下。first stage init见到androidboot.force_normal_boot=1才切到那里启动Android，
 * 否则进recovery（system/core/init/first_stage_init.cpp的ForceNormalBoot）。旧结构的ramdisk没有这个目录，
 * 带上这个参数反而起不来。所以入口要看ramdisk里实际有什么，才能决定加不加这个参数、能不能把recovery请求
 * 交给这份boot镜像。
 *
 * 解压支持构建系统的两种选择：gzip（缺省）与lz4 legacy（BOARD_RAMDISK_USE_LZ4），以及不压缩的newc cpio；
 * 多个gzip成员、多个cpio归档首尾相接时按内核解initramfs的方式接着读。其他格式返回GK3_EMAGIC，
 * 调用者按旧结构处理。输出经64 KiB的环形窗口交给sink，不需要整份解压的内存。 */
#include "gk3core.h"

#define WIN      65536u
#define WMASK    (WIN - 1u)
#define FLUSH_AT 16384u          /* 未交给sink的字节不超过它，窗口里始终留着最近的≥48 KiB作回溯 */
#define FAST     9u

typedef struct {
    uint16_t fast[1u << FAST];   /* 高7位是码长、低9位是符号；为0表示码长超过FAST，走慢路径 */
    uint16_t firstcode[16];
    uint32_t maxcode[17];
    uint16_t firstsym[16];
    uint8_t size[288];
    uint16_t value[288];
} huff_t;

typedef struct {
    uint8_t win[WIN];
    huff_t lit, dist, cl;
} work_t;

_Static_assert(sizeof(work_t) <= GK3_RD_WORK_SIZE, "GK3_RD_WORK_SIZE太小");

typedef struct {
    work_t *w;
    uint64_t pos, flushed;       /* 写进窗口的总字节数 / 已交给sink的字节数 */
    uint32_t crc;                /* 当前gzip成员的CRC32 */
    bool verify;                 /* 算gzip成员的CRC32并核对 */
    gk3_rd_sink sink;
    void *ctx;
    bool stop;                   /* sink要求停下 */
} out_t;

static void flush(out_t *o)
{
    while (!o->stop && o->flushed < o->pos) {
        size_t off = (size_t)(o->flushed & WMASK);
        size_t n = (size_t)(o->pos - o->flushed);
        if (n > WIN - off)
            n = WIN - off;
        if (o->verify)
            o->crc = gk3_crc32(o->crc, o->w->win + off, n);
        if (o->sink && !o->sink(o->ctx, o->w->win + off, n))
            o->stop = true;
        o->flushed += n;
    }
}

static inline void flush_if_full(out_t *o)
{
    if (o->pos - o->flushed >= FLUSH_AT)
        flush(o);
}

/* 原样输出n字节（stored块、lz4的字面量） */
static void emit(out_t *o, const uint8_t *p, size_t n)
{
    while (n && !o->stop) {
        size_t off = (size_t)(o->pos & WMASK), k = FLUSH_AT - (size_t)(o->pos - o->flushed);
        if (k > n)
            k = n;
        if (k > WIN - off)
            k = WIN - off;
        gk3_memcpy(o->w->win + off, p, k);
        o->pos += k;
        p += k;
        n -= k;
        flush_if_full(o);
    }
}

/* 回溯复制；距离为0或超出已输出的字节返回false。每段不超过258字节，两段之间看要不要交给sink */
static bool copy(out_t *o, uint32_t dist, uint32_t len)
{
    uint8_t *win = o->w->win;
    if (o->stop)
        return true;                     /* sink已要求停下，pos可能停在半途，不再核对距离 */
    if (!dist || dist >= WIN || dist > o->pos)
        return false;
    while (len && !o->stop) {
        uint32_t n = len < 258u ? len : 258u;
        size_t d = (size_t)(o->pos & WMASK), s = (size_t)((o->pos - dist) & WMASK);
        len -= n;
        if (d + n <= WIN && s + n <= WIN) {
            /* 两段都不跨窗口末尾：逐字节往前复制（dist < n时就是重复前面的字节，正是要的结果） */
            uint8_t *dp = win + d;
            const uint8_t *sp = win + s;
            for (uint32_t i = 0; i < n; i++)
                dp[i] = sp[i];
            o->pos += n;
        } else {
            for (uint32_t i = 0; i < n; i++, o->pos++)
                win[o->pos & WMASK] = win[(o->pos - dist) & WMASK];
        }
        flush_if_full(o);
    }
    return true;
}

/* ------------------------------------------------------------------ deflate（RFC 1951） */

typedef struct {
    const uint8_t *p, *end;
    uint32_t buf;
    unsigned cnt;                /* buf里的有效位数 */
    unsigned over;               /* 读过末尾后补进来的0字节数 */
} bits_t;

static void fill(bits_t *b, unsigned need)
{
    while (b->cnt < need) {
        uint32_t byte = 0;
        if (b->p < b->end)
            byte = *b->p++;
        else
            b->over++;
        b->buf |= byte << b->cnt;
        b->cnt += 8;
    }
}

/* 用掉了补进来的0（数据被截断）时为true */
static bool overrun(const bits_t *b) { return b->over * 8u > b->cnt; }

static uint32_t bits(bits_t *b, unsigned n)
{
    uint32_t v;
    fill(b, n);
    v = n ? b->buf & ((1u << n) - 1u) : 0;
    b->buf >>= n;
    b->cnt -= n;
    return v;
}

static uint32_t rev16(uint32_t n)
{
    n = ((n & 0xaaaau) >> 1) | ((n & 0x5555u) << 1);
    n = ((n & 0xccccu) >> 2) | ((n & 0x3333u) << 2);
    n = ((n & 0xf0f0u) >> 4) | ((n & 0x0f0fu) << 4);
    n = ((n & 0xff00u) >> 8) | ((n & 0x00ffu) << 8);
    return n;
}

/* 规范Huffman码表：deflate按位从低到高送码，所以快表用反转后的码作下标 */
static bool huff_build(huff_t *h, const uint8_t *lens, unsigned num)
{
    unsigned sizes[17], next[16], i;
    uint32_t code = 0, k = 0;
    gk3_memset(h, 0, sizeof(*h));
    gk3_memset(sizes, 0, sizeof(sizes));
    for (i = 0; i < num; i++)
        sizes[lens[i]]++;
    sizes[0] = 0;
    for (i = 1; i < 16; i++)
        if (sizes[i] > (1u << i))
            return false;
    for (i = 1; i < 16; i++) {
        next[i] = code;
        h->firstcode[i] = (uint16_t)code;
        h->firstsym[i] = (uint16_t)k;
        code += sizes[i];
        if (sizes[i] && code - 1 >= (1u << i))
            return false;            /* 码长分配超额 */
        h->maxcode[i] = code << (16 - i);
        code <<= 1;
        k += sizes[i];
    }
    h->maxcode[16] = 0x10000u;
    for (i = 0; i < num; i++) {
        unsigned s = lens[i];
        if (s) {
            unsigned c = next[s] - h->firstcode[s] + h->firstsym[s];
            h->size[c] = (uint8_t)s;
            h->value[c] = (uint16_t)i;
            if (s <= FAST) {
                unsigned j = rev16(next[s]) >> (16 - s);
                while (j < (1u << FAST)) {
                    h->fast[j] = (uint16_t)((s << 9) | i);
                    j += 1u << s;
                }
            }
            next[s]++;
        }
    }
    return true;
}

static int huff_decode(bits_t *b, const huff_t *h)
{
    uint32_t f, k;
    unsigned s, c;
    fill(b, 16);
    f = h->fast[b->buf & ((1u << FAST) - 1u)];
    if (f) {
        s = f >> 9;
        b->buf >>= s;
        b->cnt -= s;
        return (int)(f & 511u);
    }
    k = rev16(b->buf & 0xffffu);
    for (s = FAST + 1; k >= h->maxcode[s]; s++)
        ;
    if (s >= 16)
        return -1;
    c = (k >> (16 - s)) - h->firstcode[s] + h->firstsym[s];
    if (c >= 288 || h->size[c] != s)
        return -1;
    b->buf >>= s;
    b->cnt -= s;
    return h->value[c];
}

static const uint16_t lbase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                   31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t dbase[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                   193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

static gk3_err inflate_codes(bits_t *b, out_t *o)
{
    work_t *w = o->w;
    for (;;) {
        int sym = huff_decode(b, &w->lit);
        if (sym < 0 || overrun(b))
            return GK3_EINVAL;
        if (sym < 256) {
            w->win[o->pos++ & WMASK] = (uint8_t)sym;
            flush_if_full(o);
        } else if (sym == 256) {
            return GK3_OK;
        } else {
            uint32_t len, dist;
            int d;
            sym -= 257;
            if (sym >= 29)
                return GK3_EINVAL;
            len = lbase[sym] + bits(b, lext[sym]);
            d = huff_decode(b, &w->dist);
            if (d < 0 || d >= 30)
                return GK3_EINVAL;
            dist = dbase[d] + bits(b, dext[d]);
            if (overrun(b) || !copy(o, dist, len))
                return GK3_EINVAL;
        }
        if (o->stop)
            return GK3_OK;
    }
}

static gk3_err inflate_dynamic(bits_t *b, out_t *o)
{
    static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    uint8_t cl[19], lens[286 + 32];
    unsigned hlit = bits(b, 5) + 257, hdist = bits(b, 5) + 1, hclen = bits(b, 4) + 4, n = 0, i;
    if (hlit > 286 || hdist > 30)
        return GK3_EINVAL;
    gk3_memset(cl, 0, sizeof(cl));
    for (i = 0; i < hclen; i++)
        cl[order[i]] = (uint8_t)bits(b, 3);
    if (overrun(b) || !huff_build(&o->w->cl, cl, 19))
        return GK3_EINVAL;
    while (n < hlit + hdist) {
        int c = huff_decode(b, &o->w->cl);
        unsigned rep;
        uint8_t v = 0;
        if (c < 0 || overrun(b))
            return GK3_EINVAL;
        if (c < 16) {
            lens[n++] = (uint8_t)c;
            continue;
        }
        if (c == 16) {
            if (!n)
                return GK3_EINVAL;
            v = lens[n - 1];
            rep = bits(b, 2) + 3;
        } else if (c == 17) {
            rep = bits(b, 3) + 3;
        } else {
            rep = bits(b, 7) + 11;
        }
        if (n + rep > hlit + hdist)
            return GK3_EINVAL;
        while (rep--)
            lens[n++] = v;
    }
    if (!lens[256] || !huff_build(&o->w->lit, lens, hlit) || !huff_build(&o->w->dist, lens + hlit, hdist))
        return GK3_EINVAL;
    return inflate_codes(b, o);
}

static gk3_err inflate_fixed(bits_t *b, out_t *o)
{
    uint8_t lens[288];
    unsigned i;
    for (i = 0; i < 144; i++)
        lens[i] = 8;
    for (; i < 256; i++)
        lens[i] = 9;
    for (; i < 280; i++)
        lens[i] = 7;
    for (; i < 288; i++)
        lens[i] = 8;
    if (!huff_build(&o->w->lit, lens, 288))
        return GK3_EINVAL;
    for (i = 0; i < 30; i++)
        lens[i] = 5;
    if (!huff_build(&o->w->dist, lens, 30))
        return GK3_EINVAL;
    return inflate_codes(b, o);
}

/* 解一个deflate流；返回后*used是流在in里占的字节数（末块之后对齐到字节） */
static gk3_err inflate(const uint8_t *in, size_t len, out_t *o, size_t *used)
{
    bits_t b = {in, in + len, 0, 0, 0};
    unsigned final;
    do {
        unsigned type;
        gk3_err e = GK3_OK;
        final = bits(&b, 1);
        type = bits(&b, 2);
        if (overrun(&b))
            return GK3_EINVAL;
        if (type == 0) {
            uint32_t n, nn;
            bits(&b, b.cnt & 7u);
            n = bits(&b, 16);
            nn = bits(&b, 16);
            if (overrun(&b) || n != (~nn & 0xffffu))
                return GK3_EINVAL;
            /* 已对齐到字节：buf里剩下的整字节先取出来，其余直接从输入复制（这时buf已空，b.p就是下一个字节） */
            while (n && b.cnt >= 8 && !o->stop) {
                uint8_t c = (uint8_t)bits(&b, 8);
                if (overrun(&b))
                    return GK3_EINVAL;
                emit(o, &c, 1);
                n--;
            }
            if (n && !o->stop) {
                if ((size_t)(b.end - b.p) < n)
                    return GK3_EINVAL;
                emit(o, b.p, n);
                b.p += n;
            }
        } else if (type == 1) {
            e = inflate_fixed(&b, o);
        } else if (type == 2) {
            e = inflate_dynamic(&b, o);
        } else {
            return GK3_EINVAL;
        }
        if (e)
            return e;
        if (o->stop)
            return GK3_OK;
    } while (!final);
    *used = (size_t)(b.p - in) - (b.cnt - b.over * 8u) / 8u;
    return GK3_OK;
}

/* ------------------------------------------------------------------ gzip（RFC 1952） */

static gk3_err gunzip(const uint8_t *in, size_t len, out_t *o)
{
    size_t p = 0;
    while (p + 18 <= len && in[p] == 0x1f && in[p + 1] == 0x8b) {
        uint8_t flg;
        size_t used = 0;
        gk3_err e;
        if (in[p + 2] != 8)
            return GK3_EINVAL;
        flg = in[p + 3];
        p += 10;
        if (flg & 4) {
            if (p + 2 > len)
                return GK3_EINVAL;
            p += 2 + gk3_le16(in + p);
        }
        if (flg & 8)
            while (p < len && in[p++])
                ;
        if (flg & 16)
            while (p < len && in[p++])
                ;
        if (flg & 2)
            p += 2;
        if (p > len)
            return GK3_EINVAL;
        o->crc = 0;
        e = inflate(in + p, len - p, o, &used);
        if (e || o->stop)
            return e;
        flush(o);
        if (o->stop)
            return GK3_OK;
        p += used;
        if (p + 8 > len || (o->verify && gk3_le32(in + p) != o->crc))
            return GK3_EVERIFY;
        p += 8;
        while (p < len && !in[p])           /* 成员之间的0填充 */
            p++;
    }
    return GK3_OK;
}

/* ------------------------------------------------------------------ lz4 legacy（lz4 -l，内核的decompress_unlz4） */

#define LZ4_LEGACY_MAGIC 0x184C2102u

static gk3_err lz4_block(const uint8_t *ip, const uint8_t *iend, out_t *o)
{
    while (ip < iend && !o->stop) {
        unsigned token = *ip++;
        size_t lit = token >> 4, ml = token & 15u;
        uint32_t off;
        if (lit == 15) {
            uint8_t s;
            do {
                if (ip >= iend)
                    return GK3_EINVAL;
                s = *ip++;
                lit += s;
            } while (s == 255);
        }
        if ((size_t)(iend - ip) < lit)
            return GK3_EINVAL;
        emit(o, ip, lit);
        ip += lit;
        if (o->stop)
            break;
        if (ip >= iend)
            break;                       /* 块的最后一个序列只有字面量 */
        if (iend - ip < 2)
            return GK3_EINVAL;
        off = (uint32_t)ip[0] | ((uint32_t)ip[1] << 8);
        ip += 2;
        if (ml == 15) {
            uint8_t s;
            do {
                if (ip >= iend)
                    return GK3_EINVAL;
                s = *ip++;
                ml += s;
            } while (s == 255);
        }
        if (!copy(o, off, (uint32_t)(ml + 4)))
            return GK3_EINVAL;
    }
    return GK3_OK;
}

static gk3_err unlz4(const uint8_t *in, size_t len, out_t *o)
{
    size_t p = 4;
    while (p + 4 <= len && !o->stop) {
        uint32_t n = gk3_le32(in + p);
        gk3_err e;
        p += 4;
        if (n == LZ4_LEGACY_MAGIC)          /* 首尾相接的下一份 */
            continue;
        if (!n)
            break;
        if (n > len - p)
            return GK3_EINVAL;
        e = lz4_block(in + p, in + p + n, o);
        if (e)
            return e;
        p += n;
    }
    return GK3_OK;
}

/* ------------------------------------------------------------------ 入口 */

static gk3_err unpack(const uint8_t *in, size_t len, void *work, bool verify, gk3_rd_sink sink, void *ctx,
                     gk3_rd_comp *comp)
{
    out_t o = {(work_t *)work, 0, 0, 0, verify, sink, ctx, false};
    gk3_err e;
    if (!in || !work)
        return GK3_EINVAL;
    if (len >= 4 && gk3_le32(in) == LZ4_LEGACY_MAGIC) {
        if (comp)
            *comp = GK3_RD_LZ4;
        e = unlz4(in, len, &o);
    } else if (len >= 2 && in[0] == 0x1f && in[1] == 0x8b) {
        if (comp)
            *comp = GK3_RD_GZIP;
        e = gunzip(in, len, &o);
    } else if (len >= 6 && !gk3_memcmp(in, "07070", 5)) {
        if (comp)
            *comp = GK3_RD_RAW;
        if (sink)
            sink(ctx, in, len);
        return GK3_OK;
    } else {
        return GK3_EMAGIC;
    }
    if (!e)
        flush(&o);
    return e;
}

gk3_err gk3_ramdisk_unpack(const uint8_t *in, size_t len, void *work, gk3_rd_sink sink, void *ctx, gk3_rd_comp *comp)
{
    return unpack(in, len, work, true, sink, ctx, comp);
}

/* ------------------------------------------------------------------ newc cpio：只看文件名 */

typedef struct {
    unsigned state;              /* 0头，1名字，2跳过，3归档之间的0填充 */
    uint8_t hdr[110];
    uint32_t hn;
    uint32_t namesize, namegot, filesize;
    char name[64];
    uint64_t skip;
    unsigned entries;
    unsigned want, found;        /* GK3_RD_FIRST_STAGE / GK3_RD_RECOVERY */
    bool bad;
} cpio_t;

static bool hex8(const uint8_t *s, uint32_t *v)
{
    uint32_t x = 0;
    for (unsigned i = 0; i < 8; i++) {
        uint8_t c = s[i];
        x <<= 4;
        if (c >= '0' && c <= '9')
            x |= (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f')
            x |= (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            x |= (uint32_t)(c - 'A' + 10);
        else
            return false;
    }
    *v = x;
    return true;
}

static bool name_is(const char *n, const char *want)
{
    if (n[0] == '.' && n[1] == '/')
        n += 2;
    while (*want && *n == *want) {
        n++;
        want++;
    }
    return !*want && (!*n || *n == '/');
}

static void cpio_name_done(cpio_t *c)
{
    const char *n = c->name;
    uint32_t pad = (4u - (110u + c->namesize) % 4u) % 4u;
    if (n[0] == '.' && n[1] == '/')
        n += 2;
    if (!gk3_memcmp(n, "TRAILER!!!", 11)) {
        c->state = 3;
        return;
    }
    c->entries++;
    if (name_is(c->name, "first_stage_ramdisk"))
        c->found |= GK3_RD_FIRST_STAGE;
    if (name_is(c->name, "system/bin/recovery") && !n[19])
        c->found |= GK3_RD_RECOVERY;
    c->skip = (uint64_t)pad + c->filesize + (4u - c->filesize % 4u) % 4u;
    c->state = 2;
}

static bool cpio_sink(void *ctx, const uint8_t *p, size_t n)
{
    cpio_t *c = ctx;
    while (n && !c->bad) {
        switch (c->state) {
        case 3:                          /* 归档之间：跳过0，遇到别的字节当作下一份的头 */
            if (!*p) {
                p++;
                n--;
                continue;
            }
            c->state = 0;
            c->hn = 0;
            /* fall through */
        case 0: {
            size_t k = 110 - c->hn;
            if (k > n)
                k = n;
            gk3_memcpy(c->hdr + c->hn, p, k);
            c->hn += (uint32_t)k;
            p += k;
            n -= k;
            if (c->hn < 110)
                break;
            if (gk3_memcmp(c->hdr, "07070", 5) || (c->hdr[5] != '1' && c->hdr[5] != '2') ||
                !hex8(c->hdr + 6 + 6 * 8, &c->filesize) || !hex8(c->hdr + 6 + 11 * 8, &c->namesize) || !c->namesize) {
                c->bad = true;
                break;
            }
            c->namegot = 0;
            gk3_memset(c->name, 0, sizeof(c->name));
            c->state = 1;
            break;
        }
        case 1: {
            size_t k = c->namesize - c->namegot;
            if (k > n)
                k = n;
            for (size_t i = 0; i < k; i++)
                if (c->namegot + i < sizeof(c->name) - 1)
                    c->name[c->namegot + i] = (char)p[i];
            c->namegot += (uint32_t)k;
            p += k;
            n -= k;
            if (c->namegot == c->namesize)
                cpio_name_done(c);
            break;
        }
        case 2: {
            uint64_t k = c->skip < n ? c->skip : n;
            c->skip -= k;
            p += k;
            n -= (size_t)k;
            if (!c->skip) {
                c->state = 0;
                c->hn = 0;
            }
            break;
        }
        }
        if (c->want && (c->found & c->want) == c->want)
            return false;                /* 要找的都见到了，不用再往下解（want为0时解到底） */
    }
    return !c->bad;
}

gk3_err gk3_ramdisk_scan(const uint8_t *in, size_t len, void *work, unsigned want, unsigned *found,
                         gk3_rd_comp *comp)
{
    cpio_t c;
    gk3_err e;
    gk3_memset(&c, 0, sizeof(c));
    c.want = want & (GK3_RD_FIRST_STAGE | GK3_RD_RECOVERY);
    /* 不核对gzip的CRC32：它占解压时间的六成，而调用者已核对过整份boot镜像（入口核对头里的SHA-1(id)） */
    e = unpack(in, len, work, false, cpio_sink, &c, comp);
    if (found)
        *found = c.found;
    if (c.want && (c.found & c.want) == c.want)
        return GK3_OK;                   /* 在出错的位置（如果有）之前就都见到了 */
    if (e)
        return e;
    /* 解到了头：不是cpio、半截的条目（截断），都说明不了"没有" */
    if (c.bad || !c.entries || c.state == 1 || c.state == 2 || (c.state == 0 && c.hn))
        return GK3_EINVAL;
    return GK3_OK;
}
