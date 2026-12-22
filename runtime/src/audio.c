/* Audio natives: the music banks stay on the card (see "lazy files" in libc.c). */
#include "runtime.h"
#include "thraudit.h"

#include <stdlib.h>
#include <string.h>

int lazy_contains(uint32_t addr);
int lazy_read(uint32_t addr, void *dst, uint32_t n);
void lazy_fixup(void);

/* size_t ycAudio::Decoder::ycOggRead(void *dst, size_t size, size_t n, void *src)
 * src: {u64 pos, item*}; item: +8 u32 length, +16 data pointer */
void nat__ZN7ycAudio7Decoder9ycOggReadEPvmmS1_(Ctx *c)
{
    THR_AUDIT(c);
    uint64_t dst = A0, want = A1 * A2, src = A3;
    uint64_t pos = rt_ld64(G(src));
    uint64_t item = rt_ld64(G(src + 8));
    uint64_t len = rt_ld32(G(item + 8));
    uint64_t data = rt_ld64(G(item + 16));
    uint64_t n = pos >= len ? 0 : (pos + want > len ? len - pos : want);
    if (n) {
        if (!lazy_read((uint32_t)(data + pos), G(dst), (uint32_t)n))
            memcpy(G(dst), G(data + pos), (size_t)n);
        rt_st64(G(src), pos + n);
    }
    RET(n);
}

/* int ov_open_callbacks(void *ds, OggVorbis_File *vf, const char *initial, long ibytes,
 *                       ov_callbacks cb)
 * The decoder also opens sounds from memory (initial = the whole item, no
 * callbacks): libvorbis copies the initial bytes during the call, so an item
 * on the card is read into a temporary buffer freed when the call returns. */
void f_9b3a8_orig(Ctx *c);

/* MINA_AUDIOINS=1: the decoder threads' guest instructions (v3k_icount, Vita3K-icount.app), every
 * 2 s per presented frame: opening the Oggs (ov_open_callbacks: headers and codebooks) and the
 * rest of DecodeCtx (decoding) */
static int ains_on(void)
{
    static int on = -1;
    if (on < 0)
        on = getenv("MINA_AUDIOINS") != NULL && v3k_icount_on();
    return on;
}
uint64_t a_now(void);
static uint64_t ains_open, ains_dec, ains_out, ains_t0;
/* the game thread (Game::FixedUpdate), the renderer (metal_present) and the game thread's worker
 * (after each wake) store their own count here; the report takes the differences */
static uint64_t ains_snap[3], ains_snap0[3];
void ains_snapshot(int k)
{
    if (ains_on())
        __atomic_store_n(&ains_snap[k], v3k_icount(), __ATOMIC_RELAXED);
}
/* per decoder thread (by guest thread id: __thread is not per thread here): its count when its
 * last DecodeCtx returned, and its opens */
static uint32_t ains_tid[8];
static uint64_t ains_last[8], ains_open_th[8];
static int ains_slot(uint32_t tid)
{
    for (int k = 0; k < 8; k++) {
        const uint32_t t = __atomic_load_n(&ains_tid[k], __ATOMIC_RELAXED);
        if (t == tid)
            return k;
        uint32_t z = 0;
        if (!t && __atomic_compare_exchange_n(&ains_tid[k], &z, tid, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            return k;
        if (!t && __atomic_load_n(&ains_tid[k], __ATOMIC_RELAXED) == tid)
            return k;
    }
    return 7;
}
static uint32_t ains_nopen, ains_ndec, ains_f0;
static void ains_report(void)
{
    extern int g_present_frames;
    const uint64_t now = a_now();
    uint64_t t0 = __atomic_load_n(&ains_t0, __ATOMIC_RELAXED);
    if (!t0) {
        __atomic_store_n(&ains_t0, now, __ATOMIC_RELAXED);
        ains_f0 = (uint32_t)g_present_frames;
        return;
    }
    if (now - t0 < 2000000 || !__atomic_compare_exchange_n(&ains_t0, &t0, now, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        return;
    const uint32_t f = (uint32_t)g_present_frames, nf = f - ains_f0 ? f - ains_f0 : 1;
    ains_f0 = f;
    const uint64_t o = __atomic_exchange_n(&ains_open, 0, __ATOMIC_RELAXED), d = __atomic_exchange_n(&ains_dec, 0, __ATOMIC_RELAXED);
    const uint64_t out = __atomic_exchange_n(&ains_out, 0, __ATOMIC_RELAXED);
    double th[3];
    for (int k = 0; k < 3; k++) {
        const uint64_t v = __atomic_load_n(&ains_snap[k], __ATOMIC_RELAXED);
        th[k] = ains_snap0[k] && v >= ains_snap0[k] ? (v - ains_snap0[k]) / 1e6 / nf : 0;
        ains_snap0[k] = v;
    }
    rt_log("[audioins] %u frames, a frame: game thread %.2fM instructions, renderer %.2fM, its worker %.2fM\n",
           nf, th[0], th[1], th[2]);
    const uint32_t no = __atomic_exchange_n(&ains_nopen, 0, __ATOMIC_RELAXED), nd = __atomic_exchange_n(&ains_ndec, 0, __ATOMIC_RELAXED);
    rt_log("[audioins] %u frames: opening %u Oggs %.2fM instructions (%.2fM a frame), decoding %u calls %.2fM (%.2fM a frame), "
           "the decoder threads between their calls %.2fM (%.2fM a frame)\n",
           nf, no, o / 1e6, o / 1e6 / nf, nd, d / 1e6, d / 1e6 / nf, out / 1e6, out / 1e6 / nf);
}

static int atrace_on(void);
void nat_ov_open_callbacks(Ctx *c)
{
    THR_AUDIT(c);
    const uint64_t ains0 = ains_on() ? v3k_icount() : 0;
    uint64_t initial = A2, ibytes = A3;
    static int dbg = -1, n;
    if (dbg < 0)
        dbg = getenv("MINA_AUDIODBG") != NULL;
    if (dbg)
        rt_log("[audio] ov_open #%d %llu bytes at %#llx\n", ++n, (unsigned long long)ibytes,
               (unsigned long long)initial);
    static int st = -1;
    if (st < 0)
        st = getenv("MINA_AUDIOSTAT") != NULL;
    uint64_t a_now(void);
    const uint64_t t0 = st || atrace_on() ? a_now() : 0;
    const int lz = initial && ibytes && lazy_contains((uint32_t)initial);
    uint64_t t1 = t0;
    if (lz) {
        uint32_t tmp = gmalloc(ibytes);
        lazy_read((uint32_t)initial, G(tmp), (uint32_t)ibytes);
        if (st || atrace_on())
            t1 = a_now();
        c->x[2] = tmp;
        f_9b3a8_orig(c);
        gfree(tmp);
    } else
        f_9b3a8_orig(c);
    if (ains_on()) {
        const uint64_t di = v3k_icount() - ains0;
        ains_open_th[ains_slot(c->thread_id)] += di;
        __atomic_add_fetch(&ains_open, di, __ATOMIC_RELAXED);
        __atomic_add_fetch(&ains_nopen, 1, __ATOMIC_RELAXED);
    }
    if (atrace_on() && a_now() - t0 > 15000) {
        static uint32_t told;
        if (told++ < 300)
            rt_log("[atrace] ov_open %.1f ms (reading %.1f) on thread %u: the Ogg at %#llx, %llu bytes%s\n",
                   (a_now() - t0) / 1000.0, (t1 - t0) / 1000.0, c->thread_id, (unsigned long long)initial,
                   (unsigned long long)ibytes, lz ? " (on the card)" : "");
    }
    if (st && a_now() - t0 > 10000)
        rt_log("[audiostat] ov_open of %llu bytes%s: %.1f ms (reading %.1f)\n", (unsigned long long)ibytes,
               lz ? " from the card" : "", (a_now() - t0) / 1000.0, (t1 - t0) / 1000.0);
}

/* The bank's events are read (and short sounds decoded) right after it loads:
 * its Ogg pointers move to the card window first. */
void f_cdeb4_orig(Ctx *c);
void f_ce080_orig(Ctx *c);
/* After the events, InitBankQueue asks the decoder to decode every sound of
 * the bank whose item has the "predecode" byte (+0x24) to float PCM, kept
 * for the bank's lifetime: 212 MiB for the 26 MiB of Ogg of the effects.
 * With the byte clear the decoder leaves the slot empty and plays the sound
 * straight from its Ogg (only what is playing is decoded). Items: bank+0x148
 * -> {u64 count << 34, item **}; item +8 length, +0x10 data, +0x18 channels,
 * +0x1c frames, +0x24 predecode. MINA_SFX_PREDECODE=1 keeps the original. */
static int atrace_on(void);
static void bank_no_predecode(uint64_t bank)
{
    static int keep = -1;
    if (keep < 0)
        keep = getenv("MINA_SFX_PREDECODE") != NULL;
    uint64_t table = rt_ld64(G(bank + 0x148));
    if (keep || !table)
        return;
    uint32_t n = (uint32_t)((rt_ld64(G(table)) >> 34) & 0xffff);
    uint64_t items = rt_ld64(G(table + 8));
    uint32_t cleared = 0, kept = 0;
    uint64_t saved = 0, kept_b = 0;
    /* Every effect played from its Ogg kept the sound core's decoders busy (Vorbis in real
     * time, 35-65% of the core in a busy room) and an effect that starts waits for its
     * decoder (opening the Ogg alone: 15-40 ms): the effects came late. Those up to
     * MINA_SFX_SHORT_KIB of PCM (256: ~0.7 s of stereo) stay decoded, ~30 MiB. */
    static uint64_t short_max = ~0ull;
    if (short_max == ~0ull) {
        const char *v = getenv("MINA_SFX_SHORT_KIB");
        short_max = (uint64_t)(v ? atoi(v) : 256) << 10;
    }
    static int hist = -1;
    if (hist < 0)
        hist = getenv("MINA_SFX_HIST") != NULL;
    uint32_t hn[16] = { 0 };
    uint64_t hb[16] = { 0 };
    for (uint32_t i = 0; i < n && items; i++) {
        uint64_t it = rt_ld64(G(items + 8ull * i));
        if (!it || it >> 32)
            continue;
        if (rt_ld8(G(it + 0x24))) {
            const uint64_t pcm = (uint64_t)rt_ld32(G(it + 0x18)) * rt_ld32(G(it + 0x1c)) * 4;
            if (pcm <= short_max) {         /* short effects stay decoded: they start at once */
                kept++;
                kept_b += pcm;
                continue;
            }
            int k = 0;
            while (k < 15 && (16384ull << k) < pcm)
                k++;
            hn[k]++;
            hb[k] += pcm;
            saved += pcm;
            rt_st8(G(it + 0x24), 0);
            cleared++;
        }
    }
    if (hist)
        for (int k = 0; k < 16; k++)
            if (hn[k])
                rt_log("[audio]   up to %llu KiB: %u sounds, %.1f MiB\n", (16384ull << k) >> 10, hn[k], hb[k] / 1048576.0);
    if (cleared)
        rt_log("[audio] %u sounds play from Ogg instead of %.1f MiB of decoded PCM; %u short ones decoded (%.1f MiB)\n",
               cleared, saved / 1048576.0, kept, kept_b / 1048576.0);
}

void nat__ZN7ycAudio11FileManager10LoadEventsEPNS_10BankHandleEP15ycAudioItemBaseb(Ctx *c)
{
    THR_AUDIT(c);
    uint64_t bank = A0;
    if (atrace_on())
        rt_log("[atrace] LoadEvents bank %#llx items %#llx on thread %u\n", (unsigned long long)bank,
               (unsigned long long)A1, c->thread_id);
    lazy_fixup();
    f_cdeb4_orig(c);
    bank_no_predecode(bank);
    if (atrace_on())
        rt_log("[atrace] LoadEvents bank %#llx done\n", (unsigned long long)bank);
}
void nat__ZN7ycAudio11FileManager11CacheEventsEPKNS_10BankHandleEP15ycAudioItemBaseb(Ctx *c)
{
    THR_AUDIT(c);
    if (atrace_on())
        rt_log("[atrace] CacheEvents bank %#llx items %#llx on thread %u\n", (unsigned long long)A0,
               (unsigned long long)A1, c->thread_id);
    lazy_fixup();
    f_ce080_orig(c);
}

/* MINA_AUDIOSTAT: the decoder threads' work (ycAudio::Decoder::DecodeCtx: one call fills
 * one sound's ring), per 2 s: calls, time, the longest */
void f_cb964_orig(Ctx *c);
#if defined(__vita__)
#include <psp2/kernel/processmgr.h>
uint64_t a_now(void) { return sceKernelGetProcessTimeWide(); }
#else
#include <time.h>
uint64_t a_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}
#endif
/* MINA_AUDIOTRACE=1: the decoders' work as the sounds see it, once a second: DecodeCtx calls (on
 * which thread), the sounds opened (ov_open and the first fill: ready 0 at the call) and their
 * time, the calls over 8 ms, the decoder queues' depth (ycAudio::Decoder::s_queue and
 * s_lowPrioQueue, 1024 entries each: the banks' predecoding goes to the second), the mixer's
 * sources in use (s_sources' flags) and the card's reads for the banks. Each open over 15 ms
 * logged on its own (the first 200); the banks' LoadEvents / CacheEvents and lazy_fixup too. */
static int atrace_on(void)
{
    static int on = -1;
    if (on < 0)
        on = getenv("MINA_AUDIOTRACE") != NULL;
    return on;
}
static void atrace_decode(Ctx *c)
{
    static uint64_t last, open_us, open_max, call_max;
    static uint32_t calls, opens, slow, qmax, lqmax, smax, told;
    static uint32_t by_thread[2], tid0;
    const uint64_t ctx = A0;
    const int32_t ready = (int32_t)rt_ld32(G(ctx + 0xa0));
    const uint32_t hdr = 0x1e89e68u + rt_ld32(G(ctx + 0x10)) * 0x40020u + 0xc00u;
    const uint32_t w0 = rt_ld32(G(hdr + 4)), r0 = rt_ld32(G(hdr + 0xc));
    const uint32_t q = (uint32_t)rt_ld64(G(0x1e6d698u)), lq = (uint32_t)rt_ld64(G(0x1e776a8u));
    const uint32_t tid = c->thread_id;
    const uint64_t t0 = a_now();
    f_cb964_orig(c);
    const uint64_t dt = a_now() - t0;
    __atomic_add_fetch(&calls, 1, __ATOMIC_RELAXED);
    if (!tid0)
        tid0 = tid;
    __atomic_add_fetch(&by_thread[tid != tid0], 1, __ATOMIC_RELAXED);
    if (dt > call_max)
        call_max = dt;
    if (dt > 8000)
        __atomic_add_fetch(&slow, 1, __ATOMIC_RELAXED);
    if (q > qmax)
        qmax = q;
    if (lq > lqmax)
        lqmax = lq;
    if (ready == 0) {
        __atomic_add_fetch(&opens, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&open_us, dt, __ATOMIC_RELAXED);
        if (dt > open_max)
            open_max = dt;
        if (dt > 15000 && told < 200) {
            told++;
            rt_log("[atrace] open %.1f ms on thread %u: ctx %#llx, queue %u, low %u\n", dt / 1000.0, tid,
                   (unsigned long long)ctx, q, lq);
        }
    }
    (void)w0, (void)r0;
    if (t0 - last > 1000000) {
        last = t0;
        uint32_t used = 0;
        for (uint32_t i = 0; i < 768; i++)
            used += rt_ld32(G(0x1e89e68u + 4 * i)) != 0;
        if (used > smax)
            smax = used;
        rt_log("[atrace] 1 s: %u decodes (threads %u/%u), %u opens (%.1f ms, longest %.1f), %u over 8 ms "
               "(longest %.1f); queues up to %u and %u; sources in use %u\n",
               calls, by_thread[0], by_thread[1], opens, open_us / 1000.0, open_max / 1000.0, slow,
               call_max / 1000.0, qmax, lqmax, used);
        extern uint64_t g_lz_reads, g_lz_us, g_lz_max, g_lz_wait_us, g_lz_hits;
        rt_log("[atrace]   the card: %llu reads %.1f ms (longest %.1f), %llu from the kept blocks, %.1f ms waiting "
               "for another thread's read\n", (unsigned long long)g_lz_reads, g_lz_us / 1000.0, g_lz_max / 1000.0,
               (unsigned long long)g_lz_hits, g_lz_wait_us / 1000.0);
        g_lz_reads = g_lz_us = g_lz_max = g_lz_wait_us = g_lz_hits = 0;
        calls = opens = slow = qmax = lqmax = 0;
        by_thread[0] = by_thread[1] = 0;
        open_us = open_max = call_max = 0;
    }
}
void nat__ZN7ycAudio7Decoder9DecodeCtxEPNS0_3CtxE(Ctx *c)
{
    THR_AUDIT(c);
    /* The console crashed here once, in a long play: the sound's OggVorbis_File (ctx+0x20)
     * had a vorbis_info (vf+0x68) whose channel count read 2.6 billion, and the copy of the
     * decoded samples ran over that many channel pointers. A sound in that state is not
     * decoded (it stays silent) and says so. */
    {
        const uint64_t vi = rt_ld64(G(A0 + 0x88));
        const int32_t ready = (int32_t)rt_ld32(G(A0 + 0xa0));
        int bad = 0;
        if (!ready)
            ;                     /* not open yet: DecodeCtx opens it (ov_open clears the struct) */
        else if (vi)
            bad = vi < GUEST_IMAGE_BASE || vi >= 0x20000000u || rt_ld32(G(vi + 4)) - 1u >= 8u;
        else
            bad = ready >= 2;
        if (bad) {
            static int told;
            if (told++ < 20)
                rt_log("[audio] sound %#llx not decoded: vorbis_info %#llx (channels %d), state %d\n",
                       (unsigned long long)A0, (unsigned long long)vi,
                       vi && vi < 0x20000000u ? (int)rt_ld32(G(vi + 4)) : -1, ready);
            return;
        }
    }
    static int on = -1;
    if (on < 0)
        on = getenv("MINA_AUDIOSTAT") != NULL;
    if (atrace_on()) {
        atrace_decode(c);
        return;
    }
    if (ains_on()) {
        const int sl = ains_slot(c->thread_id);
        const uint64_t o0 = ains_open_th[sl], i0 = v3k_icount();
        if (ains_last[sl])
            __atomic_add_fetch(&ains_out, i0 - ains_last[sl], __ATOMIC_RELAXED);
        f_cb964_orig(c);
        /* minus the opens it did */
        const uint64_t di = v3k_icount() - i0, od = ains_open_th[sl] - o0;
        __atomic_add_fetch(&ains_dec, di > od ? di - od : 0, __ATOMIC_RELAXED);
        __atomic_add_fetch(&ains_ndec, 1, __ATOMIC_RELAXED);
        ains_report();
        ains_last[sl] = v3k_icount();
        return;
    }
    if (!on) {
        f_cb964_orig(c);
        return;
    }
    static uint64_t last, tot, mx;
    static uint32_t calls;
    const uint64_t ctx = A0;
    const uint32_t hdr = 0x1e89e68u + rt_ld32(G(ctx + 0x10)) * 0x40020u + 0xc00u;
    const uint32_t b0 = rt_ld32(G(ctx + 0x14)), s0 = rt_ld32(G(hdr)), w0 = rt_ld32(G(hdr + 4)), r0 = rt_ld32(G(hdr + 0xc));
    const uint64_t t0 = a_now();
    f_cb964_orig(c);
    const uint64_t dt = a_now() - t0;
    if (dt > 30000) {
        const uint64_t in = rt_ld64(G(ctx + 8)), fc = in ? rt_ld64(G(in + 0x110)) : 0;
        const uint64_t fr = fc ? rt_ld64(G(fc + 0x18)) : 0;
        rt_log("[audiostat] %.1f ms: slot %u ctx+14 %#x ring size %u write %u read %u -> write %u; inst %#llx "
               "filter %#llx kind %u ring %#llx size %u write %u read %u\n",
               dt / 1000.0, rt_ld32(G(ctx + 0x10)), b0, s0, w0, r0, rt_ld32(G(hdr + 4)), (unsigned long long)in,
               (unsigned long long)fc, fc ? rt_ld32(G(fc + 0xc)) : 0, (unsigned long long)fr,
               fr ? rt_ld32(G(fr)) : 0, fr ? rt_ld32(G(fr + 4)) : 0, fr ? rt_ld32(G(fr + 0xc)) : 0);
    }
    __atomic_add_fetch(&tot, dt, __ATOMIC_RELAXED);
    __atomic_add_fetch(&calls, 1, __ATOMIC_RELAXED);
    if (dt > mx)
        mx = dt;
    if (t0 - last > 2000000) {
        last = t0;
        rt_log("[audiostat] decoder: %u calls in 2 s, %.1f ms, longest %.1f ms\n", calls, tot / 1000.0, mx / 1000.0);
        calls = 0;
        tot = mx = 0;
    }
}
