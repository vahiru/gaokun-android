/*
 * histen_chain.h -- drive the Huawei Histen core library from inside the AIDL
 * audio effect.
 *
 * THE FOUR FUNCTIONS
 *   int ImediaHistenGetSize(void *out8)                       // 8-byte out
 *   int ImediaHistenInit(unsigned long *handle, void *p2, int sz, void *p3, void *ext)
 *   int ImediaHistenSetParams(void *inner,  void *p2, int sz, void *p3, void *ext)
 *   int ImediaHistenApply(unsigned long *handle, void *p2, int sz, void *cfg)
 *
 * ABI constraints:
 *
 *  1. GetSize's out parameter is 8 bytes (a 64-bit magic, not a u32), 8-byte
 *     aligned. The high half is the minimum p2 size (82024), the low half is
 *     the working buffer size (410272).
 *
 *  2. `*handle` must be pre-set to the work-buffer pointer before Init;
 *     passing 0 causes Init to fail.
 *
 *  2b. Init AND Apply both take the address of the handle slot
 *      (`unsigned long *`), while SetParams takes the dereferenced value:
 *
 *        ImediaHistenInit     (&hdl, bufB, 82024, p3, ext)        <- address
 *        ImediaHistenSetParams((void *)hdl, bufB, 82024, p3, ext) <- value
 *        ImediaHistenApply    (&hdl, bufB, 82024, &cfg)           <- address
 *
 *      Apply loads `ctx = *(void **)handle` and accesses `ctx + 0x240`.
 *      Passing the handle value directly causes the library to dereference an
 *      internal tag word at the start of the work buffer and SIGSEGV at
 *      ImediaHistenApply+96.
 *
 *  3. The cfg struct's frame-length field (offset 16, `sr`) MUST be 480;
 *     48000 or 0 makes Apply return -35. `fl` must carry the real frame count
 *     each call to avoid unintended AlgFade transitions.
 *
 * SAMPLE FORMAT
 *   The core library expects int32 samples with audio in the HIGH half-word:
 *       in  : ((int32)(clamp(f, -1, 1) * 32767)) << 16
 *       out :  (float)(v >> 16) / 32768
 *   Feeding packed int16 halves the sample stream and outputs white noise.
 *
 * RE-BLOCKING
 *   Histen only accepts whole 480-frame blocks; AudioFlinger hands us variable
 *   mixer blocks. Two ring buffers bridge them.
 *
 * FAILURE POLICY
 *   On any error the chain falls back to bit-exact passthrough so a library
 *   fault never silences output or crashes audioserver. The proprietary engine
 *   binary is not tracked in git -- see effects/prebuilt/README.md.
 */
#ifndef GAOKUN_HISTEN_CHAIN_H
#define GAOKUN_HISTEN_CHAIN_H

#include <android/log.h>
#include <dlfcn.h>
#include <sys/system_properties.h>

#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "histen_scenes.h"

/* Tuning knobs live under this prefix -- vendor_gaokun3_prop
 * (sepolicy/property_contexts), readable by the effect HAL
 * (sepolicy/hal_audio_default.te) and writable with root.
 * The master switch is separate: see kMasterProp in gaokun_effect.cpp. */
#define GAOKUN_HISTEN_PROP(name) "persist.vendor.gaokun3.histen." name

namespace gaokun {

/* Search order for the proprietary Histen engine (libhw_histen_processing.so).
 * Absolute paths are required because dlopen() ignores linker search paths
 * when a '/' is present.
 *   /vendor first -- installed by the ROM build when effects/prebuilt/ holds the blob.
 *   /system second -- compatibility with out-of-tree KernelSU overlay deployments.
 * Absence in both locations is non-fatal: init() returns false and the effect
 * runs the speaker chain alone. */
constexpr const char* kHistenLibPaths[] = {
    "/vendor/lib64/soundfx/libhw_histen_processing.so",
    "/system/lib64/soundfx/libhw_histen_processing.so",
};

constexpr int kBlk = 480;             /* Histen's hard frame length (10 ms @48k) */
/* Ring capacity in frames.  The verified Ubuntu LADSPA plugin uses 8192, which
 * was sized for PipeWire quanta; Android instead hands the effect whatever the
 * output thread's block is -- on this device "Normal frame count: 4096" -- so
 * each ring has to swallow a whole 4096-frame block on top of the 480-frame
 * cushion.  16384 leaves a comfortable margin, and an overflow would have to
 * drop frames, which is the one failure mode this file exists to avoid. */
constexpr int kRingFrames = 16384;
/* The size ARGUMENT handed to Init/SetParams/Apply: GetSize()'s high half.
 * This is NOT how much memory to allocate -- see the note in init(). */
constexpr size_t kApplyBufSize = 82024;
/* How much memory to actually give both p2 and the work buffer: 1 MB, matching
 * both verified call sequences.  Never shrink this to kApplyBufSize. */
constexpr size_t kScratchSize = 0x100000;
/* Scene 3 = SWS_SPK_LANDSCAPE_TWO.  Scene 0 (LANDSCAPE_ONE) differs from the
 * other speaker scenes only in p3[96..111], the EQ band centres, and has a
 * generic octave table there, misaligned in its upper half: its gains land
 * on the wrong frequencies and the channels come out unbalanced (about 9 dB
 * more at 4 kHz on the left).  Scenes 3/6/9/12 are identical and symmetric;
 * 3 is also the one eqscan calibrated (below). */
constexpr int kDefScene = 3;
constexpr size_t kP3Bytes = 510;      /* scene p3 payload                       */
constexpr size_t kExtBytes = 32;      /* scene ext payload                      */

/* ---------------------------------------------------------------------------
 * Runtime overrides for the 16-value `ext` block (BEN bass + Vol gain).
 * Allows sweeping individual fields live without switching the whole scene:
 *
 *     setprop persist.vendor.gaokun3.histen.ben.on    1        ext[0]/[1]  switch
 *     setprop persist.vendor.gaokun3.histen.ben.freq  300      ext[2]/[3]  Hz
 *     setprop persist.vendor.gaokun3.histen.ben.gain  135      ext[4]/[5]  (raw)
 *     setprop persist.vendor.gaokun3.histen.ben.thr   15       ext[6]/[7]  (raw)
 *     setprop persist.vendor.gaokun3.histen.ben.a     85       ext[8]/[9]  (raw)
 *     setprop persist.vendor.gaokun3.histen.ben.b     50       ext[10]/[11] (raw)
 *     setprop persist.vendor.gaokun3.histen.vol.dig   60       ext[12]/[13] digital gain
 *     setprop persist.vendor.gaokun3.histen.vol.ana   -20      ext[14]/[15] analog gain
 *
 * Unset keeps the scene table value; re-read about once a second while audio
 * flows. Changing a value invokes SetParams, so the next Apply performs a
 * short cross-fade. `gain`/`thr`/`a`/`b` are passed through raw because the
 * engine's internal scaling function is unreversed.
 * ------------------------------------------------------------------------- */
constexpr int kExtLen = 16;           /* 16 x u16                               */

/* CFG struct layout: p0 in, p8 out, then sr / fl / ch / u28 / u32. */
struct HistenCfg {
    void *p0;
    void *p8;
    int sr;
    int fl;
    int ch;
    int u28;
    int u32;
};

/* Integer property -> long.  false means "not set", which is how the caller
 * knows to keep the scene-table value instead. */
inline bool readExtProp(const char *name, long &out) {
    char buf[PROP_VALUE_MAX] = {0};
    if (__system_property_get(name, buf) <= 0 || buf[0] == '\0') return false;
    char *end = nullptr;
    const long v = std::strtol(buf, &end, 10);
    if (end == buf) return false;
    out = v;
    return true;
}

/* ext slots are u16, but the analog-gain pair is negative in every scene table
 * (-20 / -40), so accept signed input and store the two's-complement bits. */
inline uint16_t extU16(long v) {
    if (v < -32768) v = -32768;
    if (v > 65535) v = 65535;
    return static_cast<uint16_t>(v & 0xFFFFL);
}

/* ---------------------------------------------------------------------------
 * Runtime overrides for the p3 EQ block (idx60..70, packed L/R byte pairs).
 *
 *     setprop persist.vendor.gaokun3.histen.eq.1  180     # -> 0xb4b4 (L=R=180)
 *     ...eq.0 through eq.10 (11 slots: idx60..idx70; 0..203, unsigned)
 *
 * Unset keeps the scene value; re-read about once a second, same as ext.
 * Calibrated offline via measurement/android/eqscan.c (scene 3 = SWS_SPK_LANDSCAPE_TWO,
 * linear fit R^2 >= 0.999):
 *   - values are read unsigned (~0.0801 dB per unit);
 *   - slots 1..8 are active, centred at the scene's idx(96+n) frequencies
 *     (120/560/2200/3700/4600/1100/220/14000 Hz in scene 3); slots 0, 9, 10 are inactive;
 *   - values >= 204 cause ImediaHistenInit to return -145, so buildP3() clamps to 0..203
 *     to prevent Init failure from silently dropping the Histen stage.
 * ------------------------------------------------------------------------- */
constexpr int kEqBase = 60;    /* idx60                                      */
constexpr int kEqLen = 11;     /* idx60..70                                  */
constexpr long kEqMax = 203;   /* >= 204 -> Init returns -145                */

/* Scene p3 first, then any eq.N that is set.  Each slot is written to BOTH
 * halves so L and R stay identical -- the scene tables do the same. */
inline void buildP3(uint16_t *out, const uint16_t *base) {
    std::memcpy(out, base, kP3Bytes);
    char name[64];
    long v;
    for (int i = 0; i < kEqLen; i++) {
        std::snprintf(name, sizeof(name), GAOKUN_HISTEN_PROP("eq.%d"), i);
        if (!readExtProp(name, v)) continue;
        /* Unsigned, and Init rejects >= 204 (see above).  A negative value used
         * to wrap into 128..255 here, i.e. into the range that fails Init. */
        if (v < 0) v = 0;
        if (v > kEqMax) v = kEqMax;
        const uint16_t b = static_cast<uint16_t>(v);
        out[kEqBase + i] = static_cast<uint16_t>((b << 8) | b);
    }
}

/* Scene value first, then every property that is actually set. */
inline void buildExt(uint16_t *out, const uint16_t *base) {
    std::memcpy(out, base, kExtBytes);
    long v;
    if (readExtProp(GAOKUN_HISTEN_PROP("ben.on"), v))  out[0]  = out[1]  = v ? 1u : 0u;
    if (readExtProp(GAOKUN_HISTEN_PROP("ben.freq"), v)) out[2] = out[3]  = extU16(v);
    if (readExtProp(GAOKUN_HISTEN_PROP("ben.gain"), v)) out[4] = out[5]  = extU16(v);
    if (readExtProp(GAOKUN_HISTEN_PROP("ben.thr"), v))  out[6] = out[7]  = extU16(v);
    if (readExtProp(GAOKUN_HISTEN_PROP("ben.a"), v))    out[8] = out[9]  = extU16(v);
    if (readExtProp(GAOKUN_HISTEN_PROP("ben.b"), v))    out[10] = out[11] = extU16(v);
    if (readExtProp(GAOKUN_HISTEN_PROP("vol.dig"), v))  out[12] = out[13] = extU16(v);
    if (readExtProp(GAOKUN_HISTEN_PROP("vol.ana"), v))  out[14] = out[15] = extU16(v);
}

class HistenChain {
  public:
    ~HistenChain() { destroy(); }

    /* Returns false if anything at all goes wrong -- the caller then keeps
     * passing audio through untouched. */
    bool init(int sceneIndex = kDefScene) {
        destroy();

        for (const char* path : kHistenLibPaths) {
            mHandle = dlopen(path, RTLD_NOW);
            if (mHandle != nullptr) {
                log("Histen engine loaded from %s", path);
                break;
            }
            log("dlopen %s failed: %s", path, dlerror());
        }
        if (mHandle == nullptr) {
            log("Histen engine not found in any known location -- passthrough");
            return false;
        }
        mGetSize = reinterpret_cast<FnGetSize>(dlsym(mHandle, "ImediaHistenGetSize"));
        mInit = reinterpret_cast<FnInit>(dlsym(mHandle, "ImediaHistenInit"));
        mSetParams = reinterpret_cast<FnSetParams>(dlsym(mHandle, "ImediaHistenSetParams"));
        mApply = reinterpret_cast<FnApply>(dlsym(mHandle, "ImediaHistenApply"));
        if (!mGetSize || !mInit || !mSetParams || !mApply) {
            log("dlsym failed (GetSize=%p Init=%p SetParams=%p Apply=%p)", mGetSize,
                mInit, mSetParams, mApply);
            destroy();
            return false;
        }

        /* 8-byte out parameter, 8-byte aligned. */
        uint64_t magic __attribute__((aligned(8))) = 0;
        if (mGetSize(&magic) != 0) {
            log("GetSize failed");
            destroy();
            return false;
        }

        /* Allocate 1 MB for both p2 and work buffers even though kApplyBufSize
         * (82024, GetSize()'s high half) is passed as the size argument.
         * GetSize()'s 64-bit magic (0x00014068_000642a0) reports a low half of
         * 410272 bytes as the working set; 1 MB provides a verified margin on
         * bionic. Do not shrink these allocations to kApplyBufSize. */
        mP2 = calloc(1, kScratchSize);
        mWork = calloc(1, kScratchSize);
        mP3 = calloc(1, 0x2000);
        mSub = calloc(1, 0x800);
        mP4 = calloc(1, 0x100);
        mInRing = static_cast<int32_t *>(calloc(kRingFrames * 2, sizeof(int32_t)));
        mOutRing = static_cast<int32_t *>(calloc(kRingFrames * 2, sizeof(int32_t)));
        if (!mP2 || !mWork || !mP3 || !mSub || !mP4 || !mInRing || !mOutRing) {
            log("allocation failed");
            destroy();
            return false;
        }
        mInBuf = static_cast<int32_t *>(calloc(kBlk * 2, sizeof(int32_t)));
        mOutBuf = static_cast<int32_t *>(calloc(kBlk * 2, sizeof(int32_t)));
        if (!mInBuf || !mOutBuf) {
            log("block allocation failed");
            destroy();
            return false;
        }

        if (sceneIndex < 0 || sceneIndex >= HISTEN_SCENE_COUNT) sceneIndex = kDefScene;
        mSceneIndex = sceneIndex;   /* refreshExt() needs it to re-read the base */
        const HistenScene &sc = histen_scenes[sceneIndex];

        /* The handle starts out as the work-buffer address, passed by pointer. */
        unsigned long hdl = reinterpret_cast<unsigned long>(mWork);
        memcpy(mP3, sc.p3, kP3Bytes);
        /* Both blocks go through their builder so a setprop made before playback
         * takes effect on the very first buffer, instead of waiting for the
         * ~1 s refresh to notice it.  buildP3() only touches idx60..70, which is
         * well below the 0x200 pointer block written just below. */
        buildP3(reinterpret_cast<uint16_t *>(mP3), sc.p3);
        buildExt(mExt, sc.ext);
        memcpy(mP4, mExt, kExtBytes);
        /* Four pointers to the shared sub-buffer, offsets verified on hardware. */
        *reinterpret_cast<unsigned long *>(static_cast<char *>(mP3) + 0x200) =
                reinterpret_cast<unsigned long>(mSub);
        *reinterpret_cast<unsigned long *>(static_cast<char *>(mP3) + 0x208) =
                reinterpret_cast<unsigned long>(mSub);
        *reinterpret_cast<unsigned long *>(static_cast<char *>(mP3) + 0x210) =
                reinterpret_cast<unsigned long>(mSub);
        *reinterpret_cast<unsigned long *>(static_cast<char *>(mP3) + 0x218) =
                reinterpret_cast<unsigned long>(mSub);

        if (mInit(&hdl, mP2, kApplyBufSize, mP3, mP4) != 0) {
            log("Init failed (scene %s)", sc.name);
            destroy();
            return false;
        }
        if (mSetParams(reinterpret_cast<void *>(hdl), mP2, kApplyBufSize, mP3, mP4) != 0) {
            log("SetParams failed (scene %s)", sc.name);
            destroy();
            return false;
        }
        mHdl = hdl;

        /* offset 16 (sr) MUST be 480, not the 48000 sample rate. */
        memset(&mCfg, 0, sizeof(mCfg));
        mCfg.sr = kBlk;
        mCfg.fl = kBlk;
        mCfg.ch = 2;
        mCfg.u32 = 2;

        /* Warm-up pass: run Apply once with a zero block so the engine builds
         * its internal state before real audio arrives. */
        log("init: dlopen+GetSize(0x%llx)+Init+SetParams ok, warming up "
            "(p2=%p work=%p hdl=%p &hdl=%p p3=%p p4=%p)",
            (unsigned long long)magic, mP2, mWork, reinterpret_cast<void *>(mHdl),
            static_cast<void *>(&mHdl), mP3, mP4);
        memset(mInBuf, 0, kBlk * 2 * sizeof(int32_t));
        memset(mOutBuf, 0, kBlk * 2 * sizeof(int32_t));
        mCfg.p0 = mInBuf;
        mCfg.p8 = mOutBuf;
        /* Apply takes the address of the handle slot (&mHdl), not mHdl by value. */
        mApply(static_cast<void *>(&mHdl), mP2, kApplyBufSize, &mCfg);

        /* Prime the output ring with one block. Without that cushion the pump
         * can come up short at block boundaries because Android's 4096-frame
         * blocks are not a multiple of 480. Cost: 480 frames (10 ms) latency. */
        mInHead = mInCount = 0;
        mOutHead = 0;
        mOutCount = 0;
        ringPush(mOutRing, mOutHead, mOutCount, mOutBuf, kBlk);

        mStarved = 0;
        mReady = true;
        log("ready: scene %s, p2=%p, primed %d frames", sc.name, mP2, mOutCount);
        logEq("init");
        logExt("init");
        return true;
    }

    /* Re-reads the ext overrides and, if any of them changed, pushes the new
     * block through SetParams. Called from process() about once a second.
     * The engine treats SetParams as a parameter change and cross-fades on the
     * next Apply; compare-then-set prevents unnecessary fades. */
    bool refreshExt() {
        if (!mReady || mSetParams == nullptr) return false;

        const HistenScene &sc = histen_scenes[mSceneIndex];
        uint16_t nextExt[kExtLen];
        uint16_t nextP3[kP3Bytes / 2];
        buildP3(nextP3, sc.p3);
        buildExt(nextExt, sc.ext);

        uint16_t *curP3 = reinterpret_cast<uint16_t *>(mP3);
        const bool p3Changed = std::memcmp(nextP3, curP3, kP3Bytes) != 0;
        const bool extChanged = std::memcmp(nextExt, mExt, kExtBytes) != 0;
        if (!p3Changed && !extChanged) return false;

        /* Remember what the engine currently holds, so a failure can be undone.
         * mP3's pointer block (0x200..0x218) must be preserved verbatim -- that
         * is why buildP3() works from the scene table rather than from mP3. */
        const int slots = kP3Bytes / 2;
        for (int i = 0; i < slots; i++) {
            if (i >= kEqBase && i < kEqBase + kEqLen) curP3[i] = nextP3[i];
        }
        std::memcpy(mExt, nextExt, kExtBytes);
        std::memcpy(mP4, mExt, kExtBytes);

        if (mSetParams(reinterpret_cast<void *>(mHdl), mP2, kApplyBufSize, mP3, mP4) != 0) {
            log("SetParams failed on refresh -- keeping previous values");
            /* Back to the plain scene values -- NOT necessarily the last good
             * state, since earlier overrides that did apply are dropped too.
             * The next refresh will see the overrides again and retry. */
            buildP3(curP3, sc.p3);
            buildExt(mExt, sc.ext);
            std::memcpy(mP4, mExt, kExtBytes);
            return false;
        }
        logEq("refresh");
        logExt("refresh");
        return true;
    }

    /* One line per EQ refresh so the A/B log shows which slot moved. */
    void logEq(const char *why) {
        uint16_t *p3 = reinterpret_cast<uint16_t *>(mP3);
        char buf[160];
        int n = 0;
        for (int i = 0; i < kEqLen; i++) {
            n += std::snprintf(buf + n, sizeof(buf) - static_cast<size_t>(n),
                               " %d:%d", kEqBase + i,
                               static_cast<int8_t>(p3[kEqBase + i] & 0xFF));
        }
        log("eq[%s]:%s", why, buf);
    }

    void destroy() {
        mReady = false;
        if (mHandle) {
            dlclose(mHandle);
            mHandle = nullptr;
        }
        free(mP2); free(mWork); free(mP3); free(mSub); free(mP4);
        free(mInRing); free(mOutRing); free(mInBuf); free(mOutBuf);
        mP2 = mWork = mP3 = mSub = mP4 = nullptr;
        mInRing = mOutRing = mInBuf = mOutBuf = nullptr;
        mGetSize = nullptr; mInit = nullptr; mSetParams = nullptr; mApply = nullptr;
        mHdl = 0;
    }

    bool ready() const { return mReady; }

    /* Cumulative frames that had to be replaced by silence because the
     * algorithm had not produced them in time.  Anything above zero here is
     * audible as a dropout, so the worker logs the delta. */
    uint64_t starvedFrames() const { return mStarved; }

    /* Drop everything buffered and re-prime the 10 ms cushion with silence,
     * exactly as init() leaves it.  The effect calls this when it comes back
     * from bypass: without it the first block after the gap would replay audio
     * captured before the gap.  (The engine's own filter history is not
     * touched -- that costs a few ms of settling, not a replayed block.) */
    void flush() {
        if (!mReady) return;
        mInHead = mInCount = 0;
        mOutHead = mOutCount = 0;
        memset(mOutBuf, 0, kBlk * 2 * sizeof(int32_t));
        ringPush(mOutRing, mOutHead, mOutCount, mOutBuf, kBlk);
    }

    /* in/out: interleaved stereo float, `frames` frames.  Never fails: on any
     * error the input is copied to the output. */
    void process(const float *in, float *out, size_t frames) {
        if (!mReady) {
            wire(in, out, frames);
            return;
        }

        /* ext overrides.  AudioFlinger hands ~4096-frame blocks at 48 kHz, i.e.
         * about 12 process() calls per second, so &0x0F lands near once a second
         * -- the same cadence as the speaker-chain knobs. */
        if ((mExtTick++ & 0x0F) == 0) refreshExt();

        int32_t tmp[2048 * 2];
        size_t done = 0;
        while (done < frames) {
            size_t chunk = frames - done;
            if (chunk > 2048) chunk = 2048;
            for (size_t i = 0; i < chunk; i++) {
                float l = in[(done + i) * 2];
                float r = in[(done + i) * 2 + 1];
                l *= 32767.0f;
                r *= 32767.0f;
                if (l > 32767.0f) l = 32767.0f; else if (l < -32768.0f) l = -32768.0f;
                if (r > 32767.0f) r = 32767.0f; else if (r < -32768.0f) r = -32768.0f;
                /* audio in the HIGH half-word -- see the note at the top */
                tmp[i * 2] = static_cast<int32_t>(l) << 16;
                tmp[i * 2 + 1] = static_cast<int32_t>(r) << 16;
            }
            ringPush(mInRing, mInHead, mInCount, tmp, static_cast<int>(chunk));
            done += chunk;
        }

        mCfg.p0 = mInBuf;
        mCfg.p8 = mOutBuf;
        mCfg.fl = kBlk;
        while (mInCount >= kBlk) {
            ringTake(mInRing, mInHead, mInCount, mInBuf, kBlk);
            /* Pass &mHdl by address (see item 2b at top of file). */
            if (mApply(static_cast<void *>(&mHdl), mP2, kApplyBufSize, &mCfg) != 0) {
                /* algorithm died: fall back to a wire for this block */
                memcpy(mOutBuf, mInBuf, kBlk * 2 * sizeof(int32_t));
                mFailed++;
                if (mFailed > 64) {
                    log("Apply failed %d times in a row -- going to passthrough", mFailed);
                    mReady = false;
                    /* Nothing has been written to `out` yet, so with in == out
                     * the buffer still holds this call's untouched input. */
                    wire(in, out, frames);
                    return;
                }
            } else {
                /* "Kept failing" means consecutively: a stray failure every few
                 * minutes must not add up to a permanent passthrough over a
                 * long session. */
                mFailed = 0;
            }
            ringPush(mOutRing, mOutHead, mOutCount, mOutBuf, kBlk);
        }

        size_t avail = static_cast<size_t>(mOutCount);
        size_t take = frames < avail ? frames : avail;
        size_t outI = 0;
        while (outI < take) {
            size_t chunk = take - outI;
            if (chunk > 2048) chunk = 2048;
            ringPop(mOutRing, mOutHead, mOutCount, tmp, static_cast<int>(chunk));
            for (size_t i = 0; i < chunk; i++) {
                out[(outI + i) * 2] = static_cast<float>(tmp[i * 2] >> 16) / 32768.0f;
                out[(outI + i) * 2 + 1] = static_cast<float>(tmp[i * 2 + 1] >> 16) / 32768.0f;
            }
            outI += chunk;
        }
        /* Should never trigger once the ring is primed and the pump keeps
         * consumed == produced.  If it ever does, starvedFrames() says how much
         * audio was replaced by silence. */
        for (size_t i = take; i < frames; i++) {
            out[i * 2] = 0.0f;
            out[i * 2 + 1] = 0.0f;
        }
        mStarved += frames - take;
    }

  private:
    using FnGetSize = int (*)(void *);
    using FnInit = int (*)(void *, void *, int, void *, void *);
    using FnSetParams = int (*)(void *, void *, int, void *, void *);
    using FnApply = int (*)(void *, void *, int, void *);

    /* One line per ext refresh so the A/B log shows exactly which field moved.
     * Written with the same tag as everything else in this file. */
    void logExt(const char *why) {
        log("ext[%s]: on=%u freq=%u gain=%u thr=%u a=%u b=%u volDig=%u/%u volAna=%d/%d",
            why, mExt[0], mExt[2], mExt[4], mExt[6], mExt[8], mExt[10],
            mExt[12], mExt[13],
            static_cast<int16_t>(mExt[14]), static_cast<int16_t>(mExt[15]));
    }

    /* One tag for the whole plugin so `logcat -s gaokun_effect` shows the
     * library contract and the algorithm state next to each other. */
    static void log(const char *fmt, ...) {
        va_list ap;
        va_start(ap, fmt);
        __android_log_vprint(ANDROID_LOG_INFO, "gaokun_effect", fmt, ap);
        va_end(ap);
    }

    /* Bit-exact passthrough.  The effect is INSERT, so in == out is the normal
     * case and there is nothing to copy -- memcpy() onto itself is formally
     * undefined, so skip it rather than rely on the libc tolerating it. */
    static void wire(const float *in, float *out, size_t frames) {
        if (out != in) memcpy(out, in, frames * 2 * sizeof(float));
    }

    static void ringPush(int32_t *ring, int &head, int &count, const int32_t *src, int frames) {
        for (int i = 0; i < frames; i++) {
            int idx = ((head + count) % kRingFrames) * 2;
            ring[idx] = src[i * 2];
            ring[idx + 1] = src[i * 2 + 1];
            if (count < kRingFrames) {
                count++;
            } else {
                head = (head + 1) % kRingFrames; /* drop oldest */
            }
        }
    }
    static void ringPop(int32_t *ring, int &head, int &count, int32_t *dst, int frames) {
        for (int i = 0; i < frames && count > 0; i++) {
            dst[i * 2] = ring[head * 2];
            dst[i * 2 + 1] = ring[head * 2 + 1];
            head = (head + 1) % kRingFrames;
            count--;
        }
    }
    static void ringTake(int32_t *ring, int &head, int &count, int32_t *dst, int frames) {
        ringPop(ring, head, count, dst, frames);
    }

    void *mHandle = nullptr;
    FnGetSize mGetSize = nullptr;
    FnInit mInit = nullptr;
    FnSetParams mSetParams = nullptr;
    FnApply mApply = nullptr;

    void *mP2 = nullptr;
    void *mWork = nullptr;
    void *mP3 = nullptr;
    void *mSub = nullptr;
    void *mP4 = nullptr;
    unsigned long mHdl = 0;

    int32_t *mInRing = nullptr;
    int32_t *mOutRing = nullptr;
    int32_t *mInBuf = nullptr;
    int32_t *mOutBuf = nullptr;
    int mInHead = 0, mInCount = 0, mOutHead = 0, mOutCount = 0;

    HistenCfg mCfg{};
    bool mReady = false;
    int mFailed = 0;
    uint64_t mStarved = 0;   /* frames zero-filled because output was not ready */

    /* ext overrides -- see the block above buildExt() for the property names. */
    uint16_t mExt[kExtLen] = {0};
    int mSceneIndex = kDefScene;
    unsigned mExtTick = 0;
};

}  // namespace gaokun

#endif  // GAOKUN_HISTEN_CHAIN_H
