/* BCB 分派的决定（§4.3.4、§4.10）+ GK3 记录里 S5 动作模式新用的字段。 */
#include "t.h"

static void plan_rec(uint8_t *rec, const uint8_t *bcb, bool recovery, gk3_disp_plan *p)
{
    gk3_bcb_info bi;
    gk3_bcb_classify(bcb, &bi);
    gk3_dispatch_plan(&bi, rec, 1, recovery, p);
}

static void plan_for(uint8_t *rec, const uint8_t *bcb, gk3_disp_plan *p) { plan_rec(rec, bcb, false, p); }

/* boot镜像带recovery（RAB）时：recovery类交给recovery，3次上限；bootloader / fastboot照旧进执行端 */
static void test_dispatch_recovery(void)
{
    uint8_t rec[GK3_REC_SIZE], bcb[2048];
    gk3_disp_plan p;
    static const struct {
        const char *arg;
        gk3_bcb_kind kind;
    } cases[] = {
        {"--wipe_data", GK3_BCB_WIPE},
        {"--prompt_and_wipe_data", GK3_BCB_PROMPT_WIPE},
        {"--update_package=/data/ota/x.zip", GK3_BCB_RECOVERY},
        {NULL, GK3_BCB_RECOVERY},             /* 只有"recovery\n"（adb reboot recovery） */
    };
    for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
        const char *a[] = {cases[c].arg, "--reason=test"};
        gk3_rec_init(rec);
        memset(bcb, 0, sizeof(bcb));
        gk3_rec_migrate(rec, bcb, GK3_DISPATCH_VER);
        gk3_bcb_write_recovery(bcb, cases[c].arg ? a : NULL, cases[c].arg ? 2 : 0);
        CHECK(gk3_bcb_for_recovery(cases[c].kind), "%s属于recovery类", gk3_bcb_kind_name(cases[c].kind));
        for (unsigned i = 1; i <= GK3_RECOVERY_MAX_ENTRIES; i++) {
            plan_rec(rec, bcb, true, &p);
            CHECK(p.action == GK3_DISP_RECOVERY && p.why == cases[c].kind && p.count == i && !p.clear_bcb_first,
                  "%s第%u次 → recovery，BCB不动（action=%s count=%u）", gk3_bcb_kind_name(cases[c].kind), i,
                  gk3_disp_name(p.action), p.count);
        }
        CHECK(gk3_rec_dispatch_why(rec) == cases[c].kind && gk3_rec_dispatch_count(rec) == GK3_RECOVERY_MAX_ENTRIES,
              "分派记录：why与计数");
        plan_rec(rec, bcb, true, &p);
        CHECK(p.action == GK3_DISP_RECOVERY_LOOP && p.clear_bcb_first && p.count == GK3_RECOVERY_MAX_ENTRIES + 1,
              "%s第4次 → 先清BCB、进执行端菜单（action=%s）", gk3_bcb_kind_name(cases[c].kind), gk3_disp_name(p.action));
        /* recovery清掉BCB之后：计数作废，下一份从1数起 */
        memset(bcb, 0, sizeof(bcb));
        plan_rec(rec, bcb, true, &p);
        CHECK(p.action == GK3_DISP_NONE && gk3_rec_dispatch_count(rec) == 0, "BCB空 → none，计数清零");
    }
    /* 换了一份BCB（参数变了）：从1数起 */
    {
        const char *a1[] = {"--wipe_data", "--reason=a"}, *a2[] = {"--wipe_data", "--reason=b"};
        gk3_rec_init(rec);
        memset(bcb, 0, sizeof(bcb));
        gk3_rec_migrate(rec, bcb, GK3_DISPATCH_VER);
        gk3_bcb_write_recovery(bcb, a1, 2);
        plan_rec(rec, bcb, true, &p);
        plan_rec(rec, bcb, true, &p);
        gk3_bcb_write_recovery(bcb, a2, 2);
        plan_rec(rec, bcb, true, &p);
        CHECK(p.action == GK3_DISP_RECOVERY && p.count == 1, "不同的BCB从1数起（count=%u）", p.count);
    }
    /* bootloader / fastboot：带recovery也进执行端；未知命令照旧清掉 */
    {
        const char *a[] = {"--fastboot"};
        gk3_rec_init(rec);
        memset(bcb, 0, sizeof(bcb));
        gk3_rec_migrate(rec, bcb, GK3_DISPATCH_VER);
        memcpy(bcb, "bootonce-bootloader", 19);
        plan_rec(rec, bcb, true, &p);
        CHECK(p.action == GK3_DISP_EXECUTOR && p.why == GK3_BCB_BOOTLOADER && p.clear_bcb_first, "bootloader → 执行端");
        gk3_bcb_write_recovery(bcb, a, 1);
        plan_rec(rec, bcb, true, &p);
        CHECK(p.action == GK3_DISP_EXECUTOR && p.why == GK3_BCB_FASTBOOT && p.clear_bcb_first, "--fastboot → 执行端");
        CHECK(!gk3_bcb_for_recovery(GK3_BCB_FASTBOOT) && !gk3_bcb_for_recovery(GK3_BCB_BOOTLOADER) &&
                  !gk3_bcb_for_recovery(GK3_BCB_NONE) && !gk3_bcb_for_recovery(GK3_BCB_UNKNOWN),
              "其他类不交给recovery");
        memset(bcb, 0, sizeof(bcb));
        memcpy(bcb, "boot-quiescent", 14);
        plan_rec(rec, bcb, true, &p);
        CHECK_EQ(p.action, GK3_DISP_CLEAR);
    }
    /* 没迁移：带recovery也只清不执行 */
    {
        const char *a[] = {"--wipe_data"};
        gk3_rec_init(rec);
        gk3_bcb_write_recovery(bcb, a, 1);
        plan_rec(rec, bcb, true, &p);
        CHECK(p.action == GK3_DISP_MIGRATE && p.count == 0, "未迁移、wipe、带recovery → migrate");
    }
    CHECK_STR(gk3_disp_name(GK3_DISP_RECOVERY), "recovery");
    CHECK_STR(gk3_disp_name(GK3_DISP_RECOVERY_LOOP), "recovery_loop");
    CHECK_STR(gk3_ev_name(GK3_EV_RECOVERY_LOOP), "recovery_loop");
    CHECK(GK3_EV_RECOVERY_LOOP == 14, "事件码是盘上格式，不许重排");
}

void test_dispatch(void)
{
    uint8_t rec[GK3_REC_SIZE], bcb[2048];
    gk3_disp_plan p;
    gk3_event ev[GK3_EV_N];

    /* 没迁移：不论 BCB 是什么都先迁移（只清不执行） */
    gk3_rec_init(rec);
    memset(bcb, 0, sizeof(bcb));
    plan_for(rec, bcb, &p);
    CHECK(p.action == GK3_DISP_MIGRATE && p.why == GK3_BCB_NONE, "未迁移 + 空 BCB → migrate");
    {
        const char *a[] = {"--wipe_data", "--reason=MasterClearConfirm"};
        gk3_bcb_write_recovery(bcb, a, 2);
    }
    plan_for(rec, bcb, &p);
    CHECK(p.action == GK3_DISP_MIGRATE && p.why == GK3_BCB_WIPE && p.count == 0, "未迁移 + wipe → migrate，不进执行端");
    CHECK_EQ(gk3_rec_dispatch_count(rec), 0);

    /* 迁移之后 */
    gk3_rec_migrate(rec, bcb, GK3_DISPATCH_VER);
    for (unsigned i = 1; i <= GK3_WIPE_MAX_ENTRIES; i++) {
        plan_for(rec, bcb, &p);
        CHECK(p.action == GK3_DISP_EXECUTOR && p.why == GK3_BCB_WIPE && p.count == i && !p.clear_bcb_first,
              "wipe 第 %u 次 → 执行端（BCB 由执行端擦完再清）", i);
    }
    plan_for(rec, bcb, &p);
    CHECK(p.action == GK3_DISP_WIPE_CAP && p.count == GK3_WIPE_MAX_ENTRIES + 1, "同一份 wipe 第 4 次 → 入口自己清");
    CHECK(gk3_rec_dispatch_why(rec) == GK3_BCB_WIPE, "分派记录的 why = wipe（执行端免确认判据读它）");
    /* ok_streak（偏移 27，S7c 的 bootloop 判据）：独立的一个字节，读写不碰别的字段 */
    {
        uint8_t before[GK3_REC_SIZE];
        memcpy(before, rec, sizeof(before));
        gk3_rec_set_ok_streak(rec, 5);
        CHECK(gk3_rec_ok_streak(rec) == 5 && rec[27] == 5, "ok_streak 在偏移 27");
        CHECK(!memcmp(before, rec, 27) && !memcmp(before + 28, rec + 28, sizeof(before) - 28), "ok_streak 只改一个字节");
        gk3_rec_set_ok_streak(rec, 0);
    }
    /* 执行端清掉之后（BCB 空）：计数作废 */
    memset(bcb, 0, sizeof(bcb));
    plan_for(rec, bcb, &p);
    CHECK(p.action == GK3_DISP_NONE && gk3_rec_dispatch_count(rec) == 0, "BCB 空 → none，旧计数清零");
    plan_for(rec, bcb, &p);
    CHECK(p.action == GK3_DISP_NONE, "再一次也是 none");

    /* prompt_wipe：永不自动清 */
    {
        const char *a[] = {"--prompt_and_wipe_data", "--reason=RescueParty"};
        gk3_bcb_write_recovery(bcb, a, 2);
    }
    for (unsigned i = 0; i < 6; i++)
        plan_for(rec, bcb, &p);
    CHECK(p.action == GK3_DISP_EXECUTOR && p.why == GK3_BCB_PROMPT_WIPE && p.count == 6, "prompt_wipe 第 6 次仍进执行端");

    /* bootonce-bootloader / --fastboot：先清 command */
    memset(bcb, 0, sizeof(bcb));
    memcpy(bcb, "bootonce-bootloader", 19);
    plan_for(rec, bcb, &p);
    CHECK(p.action == GK3_DISP_EXECUTOR && p.why == GK3_BCB_BOOTLOADER && p.clear_bcb_first && p.count == 1,
          "bootonce-bootloader → 先清 command 再进执行端");
    {
        const char *a[] = {"--fastboot"};
        gk3_bcb_write_recovery(bcb, a, 1);
    }
    plan_for(rec, bcb, &p);
    CHECK(p.action == GK3_DISP_EXECUTOR && p.why == GK3_BCB_FASTBOOT && p.clear_bcb_first, "--fastboot 同上");
    {
        const char *a[] = {"--update_package=/x.zip"};
        gk3_bcb_write_recovery(bcb, a, 1);
    }
    plan_for(rec, bcb, &p);
    CHECK(p.action == GK3_DISP_EXECUTOR && p.why == GK3_BCB_RECOVERY && p.clear_bcb_first, "其他 recovery → 菜单（入口先清，S7c）");
    /* 未知命令：清掉，不计次 */
    memset(bcb, 0, sizeof(bcb));
    memcpy(bcb, "boot-quiescent", 14);
    gk3_rec_dispatch_reset(rec);
    plan_for(rec, bcb, &p);
    CHECK(p.action == GK3_DISP_CLEAR && p.why == GK3_BCB_UNKNOWN && gk3_rec_dispatch_count(rec) == 0,
          "boot-quiescent → 清掉，不进执行端");

    /* S5 动作模式新用的字段：flags 的回落位、bcb_seen（偏移 356），都进 CRC、不碰别的字段 */
    gk3_rec_init(rec);
    gk3_rec_migrate(rec, bcb, 1);
    gk3_rec_set_flag(rec, GK3_REC_F_IN_FALLBACK, true);
    CHECK(gk3_rec_migrated(rec) && (gk3_rec_flags(rec) & GK3_REC_F_IN_FALLBACK), "置回落位不碰迁移位");
    gk3_rec_set_flag(rec, GK3_REC_F_IN_FALLBACK, false);
    CHECK(gk3_rec_flags(rec) == GK3_REC_F_MIGRATED, "清回落位");
    CHECK_EQ(gk3_rec_bcb_seen(rec), 0);
    gk3_rec_set_bcb_seen(rec, 0xdeadbeefu);
    CHECK_EQ(gk3_rec_bcb_seen(rec), 0xdeadbeefu);
    CHECK(rec[356] == 0xef && rec[359] == 0xde && rec[355] == 0 && rec[360] == 0, "bcb_seen 在偏移 356，小端");
    gk3_rec_seal(rec);
    CHECK_EQ(gk3_rec_validate(rec), GK3_OK);
    rec[357] ^= 1;
    CHECK_EQ(gk3_rec_validate(rec), GK3_ECRC);
    gk3_rec_init(rec);
    gk3_rec_event_add(rec, GK3_EV_BCB_IGNORED, 0xff, GK3_BCB_WIPE);
    CHECK(gk3_rec_events(rec, ev, GK3_EV_N) == 1 && ev[0].code == GK3_EV_BCB_IGNORED && ev[0].aux == GK3_BCB_WIPE,
          "BCB_IGNORED 事件");
    CHECK_STR(gk3_ev_name(GK3_EV_BCB_IGNORED), "bcb_ignored");
    CHECK_STR(gk3_disp_name(GK3_DISP_WIPE_CAP), "wipe_cap");
    test_dispatch_recovery();
}
