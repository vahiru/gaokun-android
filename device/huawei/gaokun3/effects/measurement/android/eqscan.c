/* eqscan.c：离线扫描各EQ槽对应的频段响应与增益斜率（仅输出WAV数据，不发声）。
 *
 * 用法（设备端）：
 *   ./eqscan <输出目录> [场景号，默认3]
 *
 * 产出文件（<输出目录>/）：
 *   in.wav：输入对数扫频参考信号
 *   base.wav：场景表基线输出（不修改任何EQ槽）
 *   s<NN>_<VVV>.wav：将槽NN（p3索引60+NN）设为VVV、其余保持基线的输出
 *
 * EQ参数与引擎ABI约定（须与histen_chain.h一致）：
 *   - 槽值按无符号字节解析（约0.0801dB/单位）；场景3下槽1..8有效，对应p3[96+n]中心频率
 *     （120/560/2200/3700/4600/1100/220/14000Hz），槽0/9/10无效；>=204会被Init拒绝并返回-145。
 *   - 样本格式为int32高半字：输入为((int32)(clamp(f,-1,1)*32767))<<16，输出取(int16)(v>>16)；
 *     传入紧凑int16会导致引擎内存访问异常（SIGSEGV）。按固定480帧缓冲逐块memcpy并调用Apply。
 *   - cfg.sr=480（帧长而非采样率，填48000会使Apply返回-35）、cfg.fl=480、cfg.ch=2、cfg.u28=0、cfg.u32=2。
 *   - Init与Apply首参数传句柄槽地址，SetParams传句柄值；每组配置须使用全新零初始化缓冲区
 *     （复用缓冲区会导致参数静默失效）。
 *   - 扫频幅度取0.10（-20dBFS），避免触发引擎正向增益削波或内部DRC/限幅非线性区；
 *     运行结束后应确认钳位样本数为0。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#include <dlfcn.h>

#include "histen_scenes.h"

typedef int (*FN_GetSize)(void *);
typedef int (*FN_Init)(void *, void *, int, void *, void *);
typedef int (*FN_SetParams)(void *, void *, int, void *, void *);
typedef int (*FN_Apply)(void *, void *, int, void *);

#define SR      48000
#define DUR     5.0
#define FRAMES  ((int)(SR * DUR))
#define AMP     0.10
/* 引擎搜索顺序与histen_chain.h的kHistenLibPaths一致：优先/vendor（ROM构建安装路径），
 * 其次/system（兼容外部KernelSU叠加层部署）。 */
static const char *const kLibPaths[] = {
    "/vendor/lib64/soundfx/libhw_histen_processing.so",
    "/system/lib64/soundfx/libhw_histen_processing.so",
};
#define EQBASE  60
#define EQLEN   11
#define BLK     480

static void put32(FILE *f, uint32_t v) { fwrite(&v, 1, 4, f); }
static void put16(FILE *f, uint16_t v) { fwrite(&v, 1, 2, f); }

static void write_wav(const char *path, const int16_t *d, int frames) {
    FILE *f = fopen(path, "wb");
    if (!f) { printf("  [ERR] 写不开 %s\n", path); return; }
    const uint32_t data_bytes = (uint32_t)frames * 2 * 2;
    fwrite("RIFF", 1, 4, f);  put32(f, 36 + data_bytes);
    fwrite("WAVE", 1, 4, f);
    fwrite("fmt ", 1, 4, f);  put32(f, 16);
    put16(f, 1);              /* PCM */
    put16(f, 2);              /* channels */
    put32(f, SR);
    put32(f, SR * 2 * 2);     /* byte rate */
    put16(f, 4);              /* block align */
    put16(f, 16);             /* bits */
    fwrite("data", 1, 4, f);  put32(f, data_bytes);
    fwrite(d, 1, data_bytes, f);
    fclose(f);
}

/* 生成20Hz至20kHz对数扫频，逐样本积分相位以保持频率连续，并直接打包至int32高半字。 */
static void make_sweep(int32_t *d, int frames) {
    const double f0 = 20.0, f1 = 20000.0, dur = (double)frames / SR;
    double phase = 0.0;
    for (int i = 0; i < frames; i++) {
        const double t = (double)i / SR;
        const double fr = f0 * pow(f1 / f0, t / dur);
        phase += 2.0 * M_PI * fr / SR;
        const int32_t s = (int32_t)(AMP * sin(phase) * 32767.0) << 16;
        d[i * 2] = d[i * 2 + 1] = s;
    }
}

/* 将int32高半字转为int16并统计越界钳位样本数（非零表明输出削波，结果失真） */
static int pack_out(const int32_t *src, int16_t *dst, int n) {
    int clamped = 0;
    for (int i = 0; i < n * 2; i++) {
        int32_t v = src[i] >> 16;
        if (v > 32767)  { v = 32767;  clamped++; }
        if (v < -32768) { v = -32768; clamped++; }
        dst[i] = (int16_t)v;
    }
    return clamped;
}

/* 扫描探头表：(槽号, 无符号值)。
 * 槽1..8使用0/64/128/192四档做线性拟合，另含上限200复核及槽0/9/10有效性验证
 * （>=204会被Init拒绝返回-145）。 */
typedef struct { unsigned char slot; unsigned char val; } Probe;
static const Probe kProbes[] = {
    /* 按中心频率升序排列：槽1(120)、7(220)、2(560)、6(1100)、3(2200)、4(3700)、5(4600)、8(14kHz) */
    {1, 0}, {1, 64}, {1, 128}, {1, 192},
    {7, 0}, {7, 64}, {7, 128}, {7, 192},
    {2, 0}, {2, 64}, {2, 128}, {2, 192},
    {6, 0}, {6, 64}, {6, 128}, {6, 192},
    {3, 0}, {3, 64}, {3, 128}, {3, 192},
    {4, 0}, {4, 64}, {4, 128}, {4, 192},
    {5, 0}, {5, 64}, {5, 128}, {5, 192},
    {8, 0}, {8, 64}, {8, 128}, {8, 192},
    /* 上限附近复核 */
    {1, 200}, {3, 200},
    /* 槽0基线为0，以非零值验证其有效性；同时以合法高值复核槽9/10 */
    {0, 128}, {9, 128}, {10, 128},
};

int main(int argc, char **argv) {
    /* 禁用stdout缓冲，避免经管道运行时进程异常退出导致日志丢失。 */
    setvbuf(stdout, NULL, _IONBF, 0);

    const char *outdir = argc > 1 ? argv[1] : "/data/local/tmp/eqscan";
    const int scene = argc > 2 ? atoi(argv[2]) : 3;
    if (scene < 0 || scene >= HISTEN_SCENE_COUNT) {
        printf("[FAIL] 场景号越界 (0..%d)\n", HISTEN_SCENE_COUNT - 1);
        return 1;
    }

    int32_t *src  = (int32_t *)calloc((size_t)FRAMES * 2, sizeof(int32_t));
    int32_t *blkI = (int32_t *)calloc((size_t)BLK * 2, sizeof(int32_t));
    int32_t *blkO = (int32_t *)calloc((size_t)BLK * 2, sizeof(int32_t));
    int16_t *out  = (int16_t *)calloc((size_t)FRAMES * 2, sizeof(int16_t));
    if (!src || !blkI || !blkO || !out) { printf("[FAIL] 分配缓冲\n"); return 1; }
    make_sweep(src, FRAMES);
    printf("[OK] 扫频 %d 帧 (%.1f s @%d Hz) 幅度 %.2f, int32 高半字\n",
           FRAMES, DUR, SR, AMP);

    {   /* 将输入扫频还原为int16写入in.wav，供离线分析脚本作为参考信号 */
        char path[256];
        snprintf(path, sizeof(path), "%s/in.wav", outdir);
        pack_out(src, out, FRAMES);
        write_wav(path, out, FRAMES);
        printf("  [OK] 输入参考 -> %s\n", path);
    }

    void *h = NULL;
    for (size_t i = 0; i < sizeof(kLibPaths) / sizeof(kLibPaths[0]) && !h; i++) {
        h = dlopen(kLibPaths[i], RTLD_NOW);
        if (!h) printf("  [..] dlopen %s: %s\n", kLibPaths[i], dlerror());
        else    printf("  [OK] 引擎：%s\n", kLibPaths[i]);
    }
    if (!h) { printf("[FAIL] 两个位置都没有 libhw_histen_processing.so\n"); return 1; }
    FN_GetSize   GetSize   = (FN_GetSize)dlsym(h, "ImediaHistenGetSize");
    FN_Init      Init      = (FN_Init)dlsym(h, "ImediaHistenInit");
    FN_SetParams SetParams = (FN_SetParams)dlsym(h, "ImediaHistenSetParams");
    FN_Apply     Apply     = (FN_Apply)dlsym(h, "ImediaHistenApply");
    if (!GetSize || !Init || !SetParams || !Apply) { printf("[FAIL] dlsym\n"); return 1; }
    printf("[OK] 核心库已加载\n");

    uint64_t magic __attribute__((aligned(8))) = 0;
    if (GetSize(&magic) != 0) { printf("[FAIL] GetSize\n"); return 1; }
    printf("[OK] GetSize -> sz=%d\n", (int)(magic >> 32));

    struct { void *p0; void *p8; int sr; int fl; int ch; int u28; int u32; } cfg;

    {
        const uint16_t *b = histen_scenes[scene].p3;
        printf("[REF] 场景 %s 基线 idx60..70 (无符号): ", histen_scenes[scene].name);
        for (int i = 0; i < EQLEN; i++) printf("%u ", b[EQBASE + i] & 0xFF);
        printf("\n");
        printf("[REF] 频带中心 idx96..105: ");
        for (int i = 96; i <= 105; i++) printf("%u ", b[i]);
        printf("\n");

        /* 将设备实际读取的基线参数写入base_eq.txt，供离线分析脚本直接读取 */
        char path[256];
        snprintf(path, sizeof(path), "%s/base_eq.txt", outdir);
        FILE *f = fopen(path, "w");
        if (f) {
            fprintf(f, "# scene %d %s\n", scene, histen_scenes[scene].name);
            fprintf(f, "# slot idx value_unsigned freq_center_hz\n");
            for (int i = 0; i < EQLEN; i++) {
                fprintf(f, "%d %d %u %u\n", i, EQBASE + i, b[EQBASE + i] & 0xFF,
                        96 + i < 255 ? b[96 + i] : 0);
            }
            fclose(f);
            printf("  [OK] 基线参数 -> %s\n", path);
        }
    }

    const int nblk = FRAMES / BLK;
    int bad = 0, total_clamp = 0;

    /* pi=-1时运行基线配置，其余按kProbes依次执行 */
    for (int pi = -1; pi < (int)(sizeof(kProbes) / sizeof(kProbes[0])); pi++) {
        char name[64];
        int slot = -1, val = 0;
        if (pi < 0) {
            snprintf(name, sizeof(name), "base");
        } else {
            slot = kProbes[pi].slot;
            val  = kProbes[pi].val;
            snprintf(name, sizeof(name), "s%02d_%03d", slot, val);
        }
        if (slot >= EQLEN) { printf("  [SKIP] %-10s 槽越界\n", name); bad++; continue; }

        /* 每组配置须使用全新零初始化缓冲区，复用会导致参数静默失效 */
        void *work = calloc(1, 0x100000);
        void *bufB = calloc(1, 0x100000);
        void *p3   = calloc(1, 0x2000);
        void *sub  = calloc(1, 0x800);
        void *p4   = calloc(1, 0x100);
        unsigned long hdl = (unsigned long)work;

        uint16_t *p3w = (uint16_t *)p3;
        memcpy(p3, histen_scenes[scene].p3, 510);
        memcpy(p4, histen_scenes[scene].ext, 32);
        if (slot >= 0) {
            const uint16_t b = (uint16_t)(val & 0xFF);
            p3w[EQBASE + slot] = (uint16_t)((b << 8) | b);
        }
        *(unsigned long *)((char *)p3 + 0x200) = (unsigned long)sub;
        *(unsigned long *)((char *)p3 + 0x208) = (unsigned long)sub;
        *(unsigned long *)((char *)p3 + 0x210) = (unsigned long)sub;
        *(unsigned long *)((char *)p3 + 0x218) = (unsigned long)sub;

        int r = Init(&hdl, bufB, 82024, p3, p4);
        if (r != 0) { printf("  [SKIP] %-6s Init=%d\n", name, r); bad++; goto next; }
        r = SetParams((void *)hdl, bufB, 82024, p3, p4);
        if (r != 0) { printf("  [SKIP] %-6s SetParams=%d\n", name, r); bad++; goto next; }

        memset(&cfg, 0, sizeof(cfg));
        cfg.sr = BLK; cfg.fl = BLK; cfg.ch = 2; cfg.u28 = 0; cfg.u32 = 2;
        cfg.p0 = blkI; cfg.p8 = blkO;
        r = Apply(&hdl, bufB, 82024, &cfg);          /* 预热：建内部状态 */
        if (r != 0) { printf("  [SKIP] %-6s 预热Apply=%d\n", name, r); bad++; goto next; }

        {
            int ok = 1;
            for (int b = 0; b < nblk; b++) {
                memcpy(blkI, src + (size_t)b * BLK * 2, BLK * 2 * sizeof(int32_t));
                if (Apply(&hdl, bufB, 82024, &cfg) != 0) {
                    printf("  [SKIP] %-6s Apply 失败 @block %d\n", name, b);
                    ok = 0; bad++; break;
                }
                total_clamp += pack_out(blkO, out + (size_t)b * BLK * 2, BLK);
            }
            if (!ok) goto next;
        }

        {
            char path[256];
            int pk = 0;
            for (int i = 0; i < FRAMES * 2; i++) {
                int v = out[i] < 0 ? -out[i] : out[i];
                if (v > pk) pk = v;
            }
            snprintf(path, sizeof(path), "%s/%s.wav", outdir, name);
            write_wav(path, out, FRAMES);
            printf("  [OK] %-6s -> %s  peak=%d(%.2f FS)\n", name, path, pk,
                   (double)pk / 32767.0);
        }

next:
        free(work); free(bufB); free(p3); free(sub); free(p4);
    }

    printf("[DONE] 输出目录: %s\n", outdir);
    printf("[DONE] 失败配置 %d 个；总钳位样本 %d %s\n", bad, total_clamp,
           total_clamp ? "=> 幅度还要降（结果不可信）" : "=> 幅度合适");
    return 0;
}
