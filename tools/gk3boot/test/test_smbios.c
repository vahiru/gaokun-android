/* SMBIOS序列号：取值顺序与过滤规则对照device/huawei/gaokun3/bin/gaokun3-serialno.sh。
 * 表都是手工拼的（实机的表含整机序列号，不放进仓库）。 */
#include "t.h"

typedef struct {
    unsigned char b[1024];
    size_t n;
} tbl;

/* 追加一个结构：type、格式化区长度hl（≥4）、偏移7处的字符串序号serial_idx（hl>7时写入），
 * 然后是字符串集合（strs为NULL表示没有字符串：两个NUL）。 */
static void add(tbl *t, unsigned type, unsigned hl, unsigned serial_idx, const char *const *strs, size_t ns)
{
    unsigned char *p = t->b + t->n;
    memset(p, 0, hl);
    p[0] = (unsigned char)type;
    p[1] = (unsigned char)hl;
    p[2] = (unsigned char)(t->n & 0xff);
    if (hl > 7)
        p[7] = (unsigned char)serial_idx;
    t->n += hl;
    if (!ns) {
        t->b[t->n++] = 0;
        t->b[t->n++] = 0;
        return;
    }
    for (size_t i = 0; i < ns; i++) {
        size_t l = strlen(strs[i]);
        memcpy(t->b + t->n, strs[i], l + 1);
        t->n += l + 1;
    }
    t->b[t->n++] = 0;
}

static void end(tbl *t) { add(t, 127, 4, 0, NULL, 0); }

/* BIOS（Type 0）+ System（Type 1）+ Enclosure（Type 3）+ 结束标记 */
static void build(tbl *t, const char *sys_serial, const char *encl_serial)
{
    static const char *const bios[] = {"HUAWEI", "2.16", "01/01/2025"};
    const char *sys[] = {"HUAWEI", "GK-W7X", "M1010", sys_serial};
    const char *encl[] = {"HUAWEI", encl_serial};
    t->n = 0;
    add(t, 0, 0x18, 0, bios, 3);
    if (sys_serial)
        add(t, 1, 0x1b, 4, sys, 4);
    if (encl_serial)
        add(t, 3, 0x15, 2, encl, 2);
    end(t);
}

static void expect(const char *what, const char *sys_serial, const char *encl_serial, gk3_err want,
                   const char *want_sn, unsigned want_type)
{
    tbl t;
    char out[65];
    unsigned type = 0;
    gk3_err e;
    build(&t, sys_serial, encl_serial);
    e = gk3_smbios_serial(t.b, t.n, out, sizeof(out), &type);
    CHECK(e == want, "%s：返回%s，期望%s", what, gk3_strerror(e), gk3_strerror(want));
    if (e == GK3_OK && want == GK3_OK) {
        CHECK(strcmp(out, want_sn) == 0, "%s：得到\"%s\"，期望\"%s\"", what, out, want_sn);
        CHECK(type == want_type, "%s：来源Type %u，期望%u", what, type, want_type);
    }
    if (e != GK3_OK)
        CHECK(out[0] == 0, "%s：失败时out应为空串", what);
}

void test_smbios(void)
{
    tbl t;
    char out[65], small[8];
    unsigned type;

    expect("Type 1可用", "GK3TESTSN0000001", "CHASSIS01", GK3_OK, "GK3TESTSN0000001", 1);
    expect("首尾空白去掉", "  SN-1.2_x\t", NULL, GK3_OK, "SN-1.2_x", 1);
    expect("Type 1占位值退到Type 3", "To be filled by O.E.M.", "CHASSIS01", GK3_OK, "CHASSIS01", 3);
    expect("Default开头", "Default string", "CHASSIS01", GK3_OK, "CHASSIS01", 3);
    expect("None", "None", "CHASSIS01", GK3_OK, "CHASSIS01", 3);
    expect("全是空格", "    ", "CHASSIS01", GK3_OK, "CHASSIS01", 3);
    expect("中间有空格", "AB C", "CHASSIS01", GK3_OK, "CHASSIS01", 3);
    expect("非ASCII", "SN\xc3\xa9", "CHASSIS01", GK3_OK, "CHASSIS01", 3);
    expect("两项都不可用", "None", "Default string", GK3_ENOENT, NULL, 0);
    expect("没有Type 1", NULL, "CHASSIS01", GK3_OK, "CHASSIS01", 3);
    expect("都没有", NULL, NULL, GK3_ENOENT, NULL, 0);
    expect("NoneX不是None", "NoneX", NULL, GK3_OK, "NoneX", 1);
    /* 脚本的read -r只读到第一个换行 */
    expect("截到第一个换行", "SNA\nJUNK", "CHASSIS01", GK3_OK, "SNA", 1);
    expect("以换行开头等于空", "\nSNB", "CHASSIS01", GK3_OK, "CHASSIS01", 3);
    /* 先取到的Type 1可用但放不下（out是65字节）：不退到Type 3，交给脚本（脚本会用Type 1） */
    expect("Type 1太长", "A123456789B123456789C123456789D123456789E123456789F123456789G123456789", "CHASSIS01",
           GK3_ENOSPC, NULL, 0);

    /* 序号为0、序号越界、没有字符串 */
    {
        static const char *const s1[] = {"HUAWEI"};
        t.n = 0;
        add(&t, 1, 0x1b, 0, s1, 1);
        add(&t, 3, 0x15, 5, s1, 1);
        end(&t);
        CHECK_EQ(gk3_smbios_serial(t.b, t.n, out, sizeof(out), NULL), GK3_ENOENT);
        t.n = 0;
        add(&t, 1, 0x1b, 1, NULL, 0);
        end(&t);
        CHECK_EQ(gk3_smbios_serial(t.b, t.n, out, sizeof(out), NULL), GK3_ENOENT);
    }
    /* 格式化区太短（hl≤7）的Type 1不占位，后面那个Type 1照常算（与Linux dmi_save_ident相同） */
    {
        static const char *const first[] = {"SHORT1"}, *const second[] = {"SECOND1"};
        t.n = 0;
        add(&t, 1, 7, 1, first, 1);
        add(&t, 1, 0x1b, 1, second, 1);
        end(&t);
        CHECK_EQ(gk3_smbios_serial(t.b, t.n, out, sizeof(out), NULL), GK3_OK);
        CHECK_STR(out, "SECOND1");
    }
    /* 同类型只看第一个结构：第一个Type 1不可用时，不看第二个Type 1 */
    {
        static const char *const bad[] = {"To be filled"}, *const good[] = {"LATER1"};
        t.n = 0;
        add(&t, 1, 0x1b, 1, bad, 1);
        add(&t, 1, 0x1b, 1, good, 1);
        end(&t);
        CHECK_EQ(gk3_smbios_serial(t.b, t.n, out, sizeof(out), NULL), GK3_ENOENT);
    }
    /* 结束标记之后的结构不看 */
    {
        static const char *const good[] = {"AFTEREND"};
        t.n = 0;
        end(&t);
        add(&t, 1, 0x1b, 1, good, 1);
        CHECK_EQ(gk3_smbios_serial(t.b, t.n, out, sizeof(out), NULL), GK3_ENOENT);
    }
    /* 截断在Type 1序列号的NUL之后、字符串集合的第二个NUL之前：集合没有结尾，这个结构不算。
     * Type 0占0x18+24字节；Type 1格式化区0x1b字节，前三个字符串20字节，序列号17字节（含NUL） */
    build(&t, "GK3TESTSN0000001", NULL);
    CHECK_EQ(gk3_smbios_serial(t.b, 0x18 + 24 + 0x1b + 20 + 17, out, sizeof(out), NULL), GK3_ENOENT);
    /* 值比缓冲区长：不截断，也不退到下一项 */
    build(&t, "GK3TESTSN0000001", "CHASSIS01");
    CHECK_EQ(gk3_smbios_serial(t.b, t.n, small, sizeof(small), &type), GK3_ENOSPC);
    CHECK(small[0] == 0, "放不下时out应为空串");
    CHECK_EQ(gk3_smbios_serial(t.b, t.n, out, 0, NULL), GK3_ENOSPC);
    CHECK_EQ(gk3_smbios_serial(NULL, 0, out, sizeof(out), NULL), GK3_EINVAL);

    /* 交给cmdline：Android与执行端 */
    {
        char o[512];
        gk3_android_args a = {0, NULL, NULL, NULL, NULL, NULL, NULL, "GK3TESTSN0000001", false};
        gk3_fastboot_args f = {"recovery", 1, "1.0.0", "uuid", NULL, true, false, "GK3TESTSN0000001"};
        CHECK_EQ(gk3_cmdline_android("console=tty0 androidboot.serialno=OLD", &a, o, sizeof(o)), GK3_OK);
        CHECK_STR(o, "console=tty0 androidboot.slot_suffix=_a androidboot.serialno=GK3TESTSN0000001");
        a.serialno = "bad value";
        CHECK_EQ(gk3_cmdline_android("console=tty0", &a, o, sizeof(o)), GK3_EINVAL);
        CHECK_EQ(gk3_cmdline_fastboot("console=tty0 gk3.serialno=OLD", &f, o, sizeof(o)), GK3_OK);
        CHECK_STR(o, "console=tty0 panic=10 gk3.mode=fastboot gk3.why=recovery gk3.slot=b gk3.bootver=1.0.0"
                     " gk3.disk=uuid gk3.dispatch=1 gk3.serialno=GK3TESTSN0000001");
        f.serialno = NULL;
        CHECK_EQ(gk3_cmdline_fastboot("console=tty0", &f, o, sizeof(o)), GK3_OK);
        CHECK(strstr(o, "gk3.serialno") == NULL, "不传序列号时不加：%s", o);
    }
}
