/* Natives for the game's own hot code (runtime/natives.txt): measured first,
 * then replaced where the recompiled code is too slow for the Vita. */
#include "runtime.h"
#include "thraudit.h"

#include <arm_neon.h>
#include <pthread.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(__vita__)
#include <psp2/kernel/processmgr.h>
#include <psp2/io/stat.h>
static uint64_t now_us(void) { return sceKernelGetProcessTimeWide(); }
#else
#include <time.h>
static uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}
#endif

/* MINA_THREAD_AUDIT (thraudit.h): -1 until read */
int g_thr_audit = -1;
Ctx *par_worker_ctx(void);
void thr_audit(const char *fn, const void *cv)
{
    static pthread_mutex_t lk = PTHREAD_MUTEX_INITIALIZER;
    enum { NF = 512, NT = 8 };
    static struct { const char *fn; const void *c[NT]; uint32_t tid[NT]; int n; } tab[NF];
    static int nf;
    if (g_thr_audit < 0) {
        g_thr_audit = getenv("MINA_THREAD_AUDIT") != NULL;
        if (!g_thr_audit)
            return;
        rt_log("[thr-audit] on: a native's second thread is logged\n");
    }
    const Ctx *c = cv;
    pthread_mutex_lock(&lk);
    int i;
    for (i = 0; i < nf && tab[i].fn != fn; i++)
        ;
    if (i == nf) {
        if (nf == NF) {
            pthread_mutex_unlock(&lk);
            return;
        }
        tab[nf].fn = fn;
        tab[nf].n = 0;
        nf++;
    }
    int k;
    for (k = 0; k < tab[i].n && tab[i].c[k] != c; k++)
        ;
    if (k == tab[i].n && k < NT) {
        tab[i].c[k] = c;
        tab[i].tid[k] = c->thread_id;
        tab[i].n++;
        if (k > 0)
            rt_log("[thr-audit] %s: thread %#x (ctx %p) after thread %#x (ctx %p)%s\n", fn, c->thread_id, (const void *)c,
                   tab[i].tid[0], tab[i].c[0], c == par_worker_ctx() ? " [par_run's worker]" : "");
    }
    pthread_mutex_unlock(&lk);
}

/* Hot natives read the guest memory base once (GM_BEGIN): through the global
 * the compiler reloads it after every store to guest memory. A guest pointer's
 * low 32 bits are the address. */
#define GM_BEGIN uint8_t *const gm_ = g_mem
#define GP(a) ((void *)(gm_ + (uint32_t)(a)))
#define lp(a) ((uint64_t)rt_ld32(GP(a)))
/* MINA_CALLS=1: calls per fixed update of a few hot functions in the [fps] lines (the counts
 * always kept: one add each) */
uint32_t g_calls[24];
const char *const g_call_name[24] = { "RecalcWorld", "DerivedState", "UpdateFrame", "RenderFrame", "RenderFrameFast",
                                      "Shapes", "ShapesFast", "AttackList", "PalComp", "PalAnimEntry", "GetIndex",
                                      "UQItems", "PalSame", "PalNoEntry", "PalNoEntryUs", "PalEntryUs",
                                      "PalOff", "PalSkipped", "InputIdle", "Attackers", "DefBoxes", "AtkHits", "BoxTests", "RenderFrameNew" };
#define CALLS(k) (g_calls[k]++)
static int g_calls_on;           /* MINA_CALLS set (read once at the first palette update) */
#define ldfp(a) ({ float f_; memcpy(&f_, GP(a), 4); f_; })
#define stfp(a, v) do { float f_ = (v); memcpy(GP(a), &f_, 4); } while (0)

/* 64- and 24-byte float blocks into guest memory (any alignment) with NEON:
 * GCC's memcpy for them is a loop of four single stores per 16 bytes */
static inline void put_mat(void *dst, const float *m)
{
    float *d = dst;
    const float32x4_t a = vld1q_f32(m), b = vld1q_f32(m + 4), c = vld1q_f32(m + 8), e = vld1q_f32(m + 12);
    vst1q_f32(d, a);
    vst1q_f32(d + 4, b);
    vst1q_f32(d + 8, c);
    vst1q_f32(d + 12, e);
}
/* a draw call (0x220 bytes) with NEON: memcpy goes to sceClibMemcpy. On the Vita 32 bytes a
 * load and a store (vld1/vst1 of four d registers, any alignment, the address advanced by the
 * instruction), two sets in turn so a store does not wait on the load just before it: 34
 * instructions where GCC's code from the intrinsics took 8 per 32 bytes (~136; Game::Render
 * makes ~1650 of these a frame in the spark tower). MINA_NO_ASM_COPY=1: the intrinsics. */
#if defined(__arm__)
int g_no_asm_copy = -1;
static inline void copy_dc_asm(void *dst, const void *src)
{
    uint8_t *d = dst;
    const uint8_t *q = src;
    /* written out (not .rept: GCC sizes an asm by its lines, and a branch over a shorter
     * estimate went out of range) */
    __asm__ volatile("vld1.8 {d16-d19}, [%1]!\n\t"
                     "vld1.8 {d20-d23}, [%1]!\n\t"
                     "vst1.8 {d16-d19}, [%0]!\n\t"
                     "vld1.8 {d16-d19}, [%1]!\n\t"
                     "vst1.8 {d20-d23}, [%0]!\n\t"
                     "vld1.8 {d20-d23}, [%1]!\n\t"
                     "vst1.8 {d16-d19}, [%0]!\n\t"
                     "vld1.8 {d16-d19}, [%1]!\n\t"
                     "vst1.8 {d20-d23}, [%0]!\n\t"
                     "vld1.8 {d20-d23}, [%1]!\n\t"
                     "vst1.8 {d16-d19}, [%0]!\n\t"
                     "vld1.8 {d16-d19}, [%1]!\n\t"
                     "vst1.8 {d20-d23}, [%0]!\n\t"
                     "vld1.8 {d20-d23}, [%1]!\n\t"
                     "vst1.8 {d16-d19}, [%0]!\n\t"
                     "vld1.8 {d16-d19}, [%1]!\n\t"
                     "vst1.8 {d20-d23}, [%0]!\n\t"
                     "vld1.8 {d20-d23}, [%1]!\n\t"
                     "vst1.8 {d16-d19}, [%0]!\n\t"
                     "vld1.8 {d16-d19}, [%1]!\n\t"
                     "vst1.8 {d20-d23}, [%0]!\n\t"
                     "vld1.8 {d20-d23}, [%1]!\n\t"
                     "vst1.8 {d16-d19}, [%0]!\n\t"
                     "vld1.8 {d16-d19}, [%1]!\n\t"
                     "vst1.8 {d20-d23}, [%0]!\n\t"
                     "vld1.8 {d20-d23}, [%1]!\n\t"
                     "vst1.8 {d16-d19}, [%0]!\n\t"
                     "vld1.8 {d16-d19}, [%1]!\n\t"
                     "vst1.8 {d20-d23}, [%0]!\n\t"
                     "vld1.8 {d20-d23}, [%1]!\n\t"
                     "vst1.8 {d16-d19}, [%0]!\n\t"
                     "vld1.8 {d16-d19}, [%1]!\n\t"
                     "vst1.8 {d20-d23}, [%0]!\n\t"
                     "vst1.8 {d16-d19}, [%0]!"
                     : "+r"(d), "+r"(q)
                     :
                     : "d16", "d17", "d18", "d19", "d20", "d21", "d22", "d23", "memory");
}
#endif
static inline void copy_dc(void *dst, const void *src)
{
    uint8_t *d = dst;
    const uint8_t *q = src;
#if defined(__arm__)
    if (__builtin_expect(g_no_asm_copy < 0, 0))
        g_no_asm_copy = getenv("MINA_NO_ASM_COPY") ? 1 : getenv("MINA_VERIFY_COPY") ? 2 : 0;
    if (!g_no_asm_copy) {
        copy_dc_asm(d, q);
        return;
    }
    if (g_no_asm_copy == 2) {      /* MINA_VERIFY_COPY=1: each copy compared with its source */
        static uint32_t n, bad;
        copy_dc_asm(d, q);
        if (memcmp(d, q, 0x220))
            bad++;
        if ((++n & 0xffff) == 0)
            rt_log("[verify] draw call copies: %u, %u differ\n", n, bad);
        return;
    }
#endif
    for (int i = 0; i < 0x220; i += 32) {
        const uint8x16_t a = vld1q_u8(q + i), b = vld1q_u8(q + i + 16);
        vst1q_u8(d + i, a);
        vst1q_u8(d + i + 16, b);
    }
}
/* equal, 16 bytes a step with no early out (equal is the usual case where it is used:
 * newlib's memcmp goes a byte at a time) */
static inline int mem_eq(const void *a_, const void *b_, size_t n)
{
    const uint8_t *a = a_, *b = b_;
    uint8x16_t acc = vdupq_n_u8(0);
    size_t i = 0;
    for (; i + 64 <= n; i += 64) {
        acc = vorrq_u8(acc, veorq_u8(vld1q_u8(a + i), vld1q_u8(b + i)));
        acc = vorrq_u8(acc, veorq_u8(vld1q_u8(a + i + 16), vld1q_u8(b + i + 16)));
        acc = vorrq_u8(acc, veorq_u8(vld1q_u8(a + i + 32), vld1q_u8(b + i + 32)));
        acc = vorrq_u8(acc, veorq_u8(vld1q_u8(a + i + 48), vld1q_u8(b + i + 48)));
    }
    for (; i + 16 <= n; i += 16)
        acc = vorrq_u8(acc, veorq_u8(vld1q_u8(a + i), vld1q_u8(b + i)));
    const uint64x2_t w = vreinterpretq_u64_u8(acc);
    uint32_t r = (vgetq_lane_u64(w, 0) | vgetq_lane_u64(w, 1)) != 0;
    for (; i < n; i++)
        r |= a[i] ^ b[i];
    return !r;
}
static inline void put_box(void *dst, const float *b)
{
    float *d = dst;
    vst1q_f32(d, vld1q_f32(b));
    vst1_f32(d + 4, vld1_f32(b + 4));
    ovg_note((uint32_t)((uint8_t *)dst - g_mem), 24);     /* (Overlap's grid: a box in its slots) */
}

/* MINA_FPS: fixed updates (Game::FixedUpdate) and updates per presented frame,
 * and the time spent in them */
uint32_t g_fixed_updates, g_updates;
static uint32_t g_frames_mono, g_fixed_mono;   /* the same, never reset (MINA_FPS's lines reset those) */
/* Memory asked for ahead of its use (PLD): the Vita's Cortex-A9 runs with its data prefetcher
 * off, every line of the objects walked each step is a wait of its own. Only hints: the same
 * results (the console: 3-11% less a step in 44 of 46 comparisons; Vita3K, without caches, shows
 * 5% more work). MINA_NO_AHEAD=1: none. MINA_AB=1: on and off by turns of 30 steps, the mean step of
 * each logged every 1200 (a comparison in the same place, on the console). */
static int g_ahead = 1;
#define AHEAD(p) __builtin_prefetch(p)
/* MINA_CORE_PLD=1 (opt-in, to measure on the console): in the update queue, CombatCore::Update's
 * whole core (0x290 bytes) asked for two items ahead, and one item ahead its two shapes (attack
 * +0xd0: 0x260 bytes, defense +0xd8: 0x1c0), line by line (32 bytes, the Cortex-A9's).
 * MINA_RWT_PLD=1: in ycEntity::RefreshWorldTransform's loop over the components, the next
 * component's lines (its flags, vtable, and what GameAnim::RecalcWorldTransform reads first).
 * Hints only (PLD, no fault, no write): the same results by construction. */
static int g_core_pld, g_rwt_pld;
static inline void ahead_range(const uint8_t *p, uint32_t n)
{
    for (uint32_t o = 0; o < n; o += 32)
        AHEAD(p + o);
}
static void ahead_ab(uint64_t step_us)
{
    static int ab = -1;
    static uint32_t n, cnt[2];
    static uint64_t us[2];
    if (ab < 0) {
        ab = getenv("MINA_AB") != NULL;
        g_ahead = getenv("MINA_NO_AHEAD") == NULL;
        g_core_pld = getenv("MINA_CORE_PLD") != NULL;
        g_rwt_pld = getenv("MINA_RWT_PLD") != NULL;
        rt_log("[pld] prefetch %s; CombatCore's core and shapes ahead (MINA_CORE_PLD) %s; the next component in "
               "RefreshWorldTransform (MINA_RWT_PLD) %s\n", g_ahead ? "on" : "off (MINA_NO_AHEAD)",
               g_core_pld ? "on" : "off", g_rwt_pld ? "on" : "off");
    }
    if (!ab)
        return;
    if (step_us < 40000 && n % 30 > 1) {      /* not a load, not the first two steps of a turn */
        us[g_ahead] += step_us;
        cnt[g_ahead]++;
    }
    if (++n % 30 == 0)
        g_ahead = !g_ahead;
    if (n % 1200 == 0 && cnt[0] && cnt[1]) {
        rt_log("[ab] prefetch off %.3f ms a step (%u), on %.3f ms (%u): %+.1f%%\n", us[0] / 1000.0 / cnt[0], cnt[0],
               us[1] / 1000.0 / cnt[1], cnt[1],
               100.0 * ((double)us[1] / cnt[1] - (double)us[0] / cnt[0]) / ((double)us[0] / cnt[0]));
        us[0] = us[1] = cnt[0] = cnt[1] = 0;
    }
}
uint64_t g_fixed_us, g_update_us;
uint32_t g_composites, g_bounds;        /* calls (MINA_FPS) */

/* ---- MINA_BREAKDOWN=N: where a frame's time goes, on the game's clock, with the fast paths on.
 * One fixed update in N (default 4) is timed by parts: ycUpdateQueue::Update's callbacks by
 * function, the queue's own time between them (dispatch), GameAnim::PostUpdate's transforms on two
 * cores (pu_flush: the game thread's share and its wait for the worker), the queue's removals, and
 * what the fixed update does outside the queue. Each timer read costs about C (measured at the
 * first report); C is taken off per read (a callback's time holds about one C). par_run (every
 * call, both kinds) and the worker: its busy time, how late it wakes, the game thread's wait. The
 * frame: Game::Update, its fixed updates, Game::Render, the swap's wait (MINA_FPS) and the rest. */
int g_bd = -1;
static int bd_period, bd_s, bd_depth;
static uint64_t bd_stamps;
static inline uint64_t bd_now(void)
{
    bd_stamps++;
    return now_us();
}
/* Vita3K's clock jumps (~1.3 ms when the host deschedules the emulator's thread, in ~15% of short
 * measurements on a loaded host): so each kind of time also goes into a histogram (bins of `div`
 * us) and is reported by its median and minimum per call; a fixed probe (a loop of the same work
 * each time, 8 per timed fixed update, outside the timed parts) counts the jumps: its mean over its
 * median is the share of a long interval the jumps add. */
typedef struct { uint32_t n, div, b[512]; } BdH;
static inline void bd_h(BdH *h, uint64_t us)
{
    const uint64_t v = us / (h->div ? h->div : 1);
    const uint64_t k = v < 256 ? v : 256 + ((v - 256) / 16 > 255 ? 255 : (v - 256) / 16);
    h->b[k]++;
    h->n++;
}
static inline double bd_hv(const BdH *h, int k)      /* a bin's value, us */
{
    const double div = h->div ? h->div : 1;
    return (k < 256 ? k + (div > 1 ? 0.5 : 0) : 256 + (k - 256) * 16 + 8) * div;
}
/* the mean of the measurements up to lim us (those over it: the clock's jumps), and how many */
static double bd_htrim(const BdH *h, double lim, uint32_t *over)
{
    double sum = 0;
    uint32_t n = 0, o = 0;
    for (int k = 0; k < 512; k++) {
        if (!h->b[k])
            continue;
        if (bd_hv(h, k) > lim)
            o += h->b[k];
        else {
            sum += bd_hv(h, k) * h->b[k];
            n += h->b[k];
        }
    }
    if (over)
        *over = o;
    return n ? sum / n : 0;
}
static double bd_hq(const BdH *h, double q)      /* the quantile q, us (the bin's middle; the minimum: q 0) */
{
    if (!h->n)
        return 0;
    uint32_t want = (uint32_t)(q * h->n + 0.5);
    if (!want)
        want = 1;
    uint32_t acc = 0;
    for (int k = 0; k < 512; k++)
        if ((acc += h->b[k]) >= want)
            return bd_hv(h, k);
    return bd_hv(h, 511);
}
static uint32_t bd_hover(const BdH *h, double us)   /* measurements over us */
{
    uint32_t n = 0;
    for (int k = 0; k < 512; k++)
        if (bd_hv(h, k) > us)
            n += h->b[k];
    return n;
}
static void bd_hreset(BdH *h)
{
    const uint32_t d = h->div;
    memset(h, 0, sizeof *h);
    h->div = d;
}
static BdH bd_h_probe = { .div = 1 }, bd_h_fix = { .div = 200 }, bd_h_q1 = { .div = 200 }, bd_h_render = { .div = 50 },
           bd_h_upd = { .div = 50 }, bd_h_pwait = { .div = 1 }, bd_h_wlat = { .div = 4 }, bd_h_flush = { .div = 4 };
static volatile uint32_t bd_probe_sink;
static void bd_probe(void)
{
    for (int r = 0; r < 8; r++) {
        const uint64_t t = now_us();
        for (uint32_t i = 0; i < 6000; i++)
            bd_probe_sink += i;
        bd_h(&bd_h_probe, now_us() - t);
    }
}
/* MINA_BREAKDOWN_CLOCK=1: the clock against a known count of instructions (a loop of 2 a turn), at
 * each report: what a piece of work of that size reads, its minimum, mean and maximum. In the climb
 * (speed mode, 240 M instructions/s): 6 M read 24.2-26.0 ms (25.0 expected), 1 M 2.9-5.4 ms
 * (mean ~4.1), 100 k 29-1934 us (mean ~400): the thread runs at the host's speed and the throttle
 * then sleeps ~1.3-1.5 ms at a time, so a short call's median or minimum is the host's speed (~14x
 * too fast) while the mean over many calls is the emulated cost. The reports' means are the ones
 * to add up; the medians only show which calls are short. */
static void bd_scale_probe(void)
{
    static const uint32_t turns[4] = { 5000, 50000, 500000, 3000000 }, runs[4] = { 16, 8, 4, 2 };
    char line[400];
    int n = 0;
    for (int s = 0; s < 4; s++) {
        uint64_t mn = ~0ull, mx = 0, sum = 0;
        for (uint32_t r = 0; r < runs[s]; r++) {
            uint32_t k = turns[s];
            const uint64_t t = now_us();
#if defined(__arm__) || defined(__aarch64__)
            __asm__ volatile("1: subs %0, %0, #1\n\tbne 1b" : "+r"(k) : : "cc");
#else
            while (k)
                bd_probe_sink += k--;
#endif
            const uint64_t us = now_us() - t;
            mn = us < mn ? us : mn;
            mx = us > mx ? us : mx;
            sum += us;
        }
        n += snprintf(line + n, sizeof line - (size_t)n, " %u instructions: min %llu, mean %.0f, max %llu (%u runs);",
                      2 * turns[s], (unsigned long long)mn, (double)sum / runs[s], (unsigned long long)mx, runs[s]);
    }
    rt_log("[bd] clock against instructions (us):%s\n", line);
}
typedef struct { uint32_t fn, calls; uint64_t us, stamps; BdH h; } BdCb;   /* fn: its nesting level in bits 30-31 */
static BdCb bd_cb[256];
static uint64_t bd_fix_us, bd_fix_n, bd_fix_stamps, bd_fix_fine, bd_fix_us_c, bd_fix_stamps_c;
/* by the queue's nesting level (World::Update runs the objects' queues from the outer one's) */
typedef struct {
    uint64_t us, stamps, runs, items, called, defer, cb_us, cb_stamps, flush_us, flush_stamps, flush_n, tail_us;
} BdQ;
static BdQ bd_q[2][3];      /* [1]: fixed updates timed callback by callback, [0]: by queue run only */
static int bd_fine;
static int bd_cur;          /* the level of the queue running (pu_flush's) */
/* par_run, by kind (0: PostUpdate's transforms, 1: Game::Update's render passes, 2: the tower's
 * remapped things' world transforms, tower.c; 3: the tower's UpdateRenderFrames): calls, units, the
 * worker's units, total, the game thread's units, its wait; the worker's busy time, wake latency,
 * wakes too late for any unit */
static int par_tag;
enum { PAR_KINDS = 4 };
static uint64_t bd_par_n[PAR_KINDS], bd_par_units[PAR_KINDS], bd_par_us[PAR_KINDS], bd_par_mine[PAR_KINDS], bd_par_wait[PAR_KINDS];
static volatile uint64_t bd_w_busy[PAR_KINDS], bd_w_lat[PAR_KINDS], bd_w_units[PAR_KINDS], bd_w_wakes[PAR_KINDS], bd_w_late[PAR_KINDS];
static volatile uint64_t bd_par_t_sig;
static uint64_t bd_render_us, bd_render_n, bd_render_nested;
static int bd_in_update;
/* The game thread's frame by its pieces (MINA_BREAKDOWN): the outermost fixed updates, Game::Update
 * and Game::Render outside it, and the rest of its loop; each piece's time, instructions (the
 * icount app, 0 elsewhere) and time blocked (mutexes, condition variables, semaphores, groups,
 * sleeps). A frame: from one Game::Update to the next. The rest's time = its instructions at
 * 240 M/s + its waits + what neither explains (host locks, spins, the limiter's sleeps between). */
extern uint64_t g_spk_wait_us[32], g_gt_wait_k[6], g_gt_sem_us[4];
extern uint32_t g_gt_wait_n[6], g_gt_sem_obj[4];
static int gt_depth;
static uint64_t gt_ic[3], gt_us[3], gt_wt[3], gt_n[3], gt_nested_fixed;
static uint64_t gt_tot_ic, gt_tot_us, gt_tot_wt, gt_frames, gt_last_ic, gt_last_us, gt_last_wt;
static uint64_t gt_wk0[6];        /* the game thread's waits by kind at the last piece's end */
static uint64_t gt_rest_wk[6];    /* its waits by kind outside the pieces */
/* the rest's instructions and time by what came last: 0 a fixed update, 1 Game::Update, 2 Game::Render,
 * 3 a wait on the frame semaphore (gt_evt from threads.c, around the game thread's semaphore waits) */
static uint64_t gt_seg_ic[4], gt_seg_us[4], gt_seg_n[4], gt_ev_ic, gt_ev_us;
static int gt_ev = -1;
static inline void gt_seg_close(void)
{
    const uint64_t ic = v3k_icount(), us = now_us();
    if (gt_ev >= 0) {
        gt_seg_ic[gt_ev] += ic - gt_ev_ic;
        gt_seg_us[gt_ev] += us - gt_ev_us;
        gt_seg_n[gt_ev]++;
    }
    gt_ev = -1;
}
static inline void gt_seg_open(int ev)
{
    gt_ev = ev;
    gt_ev_ic = v3k_icount();
    gt_ev_us = now_us();
}
void gt_evt(int before)           /* the game thread's semaphore waits */
{
    if (g_bd <= 0 || gt_depth)
        return;
    if (before)
        gt_seg_close();
    else
        gt_seg_open(3);
}
typedef struct { uint64_t ic, us, wt; int on, d; } GtMark;
static inline void gt_in(Ctx *c, GtMark *m)
{
    m->d = g_bd > 0;
    m->on = m->d && gt_depth++ == 0;
    if (!m->on)
        return;
    for (int k = 0; k < 6; k++)
        gt_rest_wk[k] += g_gt_wait_k[k] - gt_wk0[k];
    gt_seg_close();
    m->wt = g_spk_wait_us[c->thread_id < 32 ? c->thread_id : 0];
    m->us = now_us();
    m->ic = v3k_icount();
}
static inline void gt_out(Ctx *c, const GtMark *m, int kind)
{
    if (!m->d)
        return;
    gt_depth--;
    if (!m->on)
        return;
    gt_ic[kind] += v3k_icount() - m->ic;
    gt_us[kind] += now_us() - m->us;
    gt_wt[kind] += g_spk_wait_us[c->thread_id < 32 ? c->thread_id : 0] - m->wt;
    gt_n[kind]++;
    for (int k = 0; k < 6; k++)
        gt_wk0[k] = g_gt_wait_k[k];
    gt_seg_open(kind);
}
static inline void gt_frame(Ctx *c)       /* at each Game::Update, outside the pieces */
{
    if (g_bd <= 0 || gt_depth)
        return;
    const uint64_t ic = v3k_icount(), us = now_us(), wt = g_spk_wait_us[c->thread_id < 32 ? c->thread_id : 0];
    if (gt_last_us) {
        gt_tot_ic += ic - gt_last_ic;
        gt_tot_us += us - gt_last_us;
        gt_tot_wt += wt - gt_last_wt;
        gt_frames++;
    }
    gt_last_ic = ic;
    gt_last_us = us;
    gt_last_wt = wt;
}
static void rpu_rank_report(int frames);
static void gt_report(int frames)
{
    rpu_rank_report(frames);
    if (!gt_frames)
        return;
    const double F = (double)gt_frames, M = 240000.0;    /* instructions a ms */
    double in_us = 0, in_ic = 0, in_wt = 0;
    for (int k = 0; k < 3; k++)
        in_us += gt_us[k], in_ic += gt_ic[k], in_wt += gt_wt[k];
    const double r_us = gt_tot_us - in_us, r_ic = gt_tot_ic - in_ic, r_wt = gt_tot_wt - in_wt;
    rt_log("[bd] game thread per frame (%.0f of its frames, %.2f per presented one; ms, emulated; instructions in "
           "M, at 240 M/s): %.2f (%.2f M = %.2f ms, waits %.2f) = fixed updates %.2f (%.2f calls; %.2f M = %.2f ms, "
           "waits %.2f) + Game::Update %.2f (%.2f M = %.2f, waits %.2f) + Game::Render outside it %.2f (%.2f calls; "
           "%.2f M = %.2f, waits %.2f) + the rest %.2f (%.3f M = %.2f ms, waits %.2f, neither %.2f)\n",
           F, F / frames, gt_tot_us / 1000.0 / F, gt_tot_ic / 1e6 / F, gt_tot_ic / M / F, gt_tot_wt / 1000.0 / F,
           gt_us[0] / 1000.0 / F, gt_n[0] / F, gt_ic[0] / 1e6 / F, gt_ic[0] / M / F, gt_wt[0] / 1000.0 / F,
           gt_us[1] / 1000.0 / F, gt_ic[1] / 1e6 / F, gt_ic[1] / M / F, gt_wt[1] / 1000.0 / F, gt_us[2] / 1000.0 / F,
           gt_n[2] / F, gt_ic[2] / 1e6 / F, gt_ic[2] / M / F, gt_wt[2] / 1000.0 / F, r_us / 1000.0 / F, r_ic / 1e6 / F,
           r_ic / M / F, r_wt / 1000.0 / F, (r_us - r_ic / M * 1000.0 - r_wt) / 1000.0 / F);
    static const char *const wk[6] = { "mutex", "condition", "semaphore", "group", "sleep", "other" };
    char b[400];
    int n = 0;
    for (int k = 0; k < 6; k++)
        n += snprintf(b + n, sizeof b - (size_t)n, " %s %.2f ms (%.2f)", wk[k], gt_rest_wk[k] / 1000.0 / F,
                      g_gt_wait_n[k] / F);
    n += snprintf(b + n, sizeof b - (size_t)n, "; semaphores (all its waits):");
    for (int i = 0; i < 4 && g_gt_sem_obj[i]; i++)
        n += snprintf(b + n, sizeof b - (size_t)n, " %#x %.2f ms", g_gt_sem_obj[i], g_gt_sem_us[i] / 1000.0 / F);
    rt_log("[bd]   its waits outside the pieces per frame, by kind (calls in all its waits):%s; fixed updates nested "
           "in Game::Update %.2f\n", b, gt_nested_fixed / F);
    {
        static const char *const sn[4] = { "a fixed update", "Game::Update", "Game::Render", "a semaphore wait" };
        char sb[400];
        int k2 = 0;
        for (int e = 0; e < 4; e++)
            k2 += snprintf(sb + k2, sizeof sb - (size_t)k2, " after %s %.3f M, %.2f ms (%.2f);", sn[e], gt_seg_ic[e] / 1e6 / F,
                           gt_seg_us[e] / 1000.0 / F, gt_seg_n[e] / F);
        rt_log("[bd]   the rest's work by what came before it (instructions, time and stretches per frame):%s\n", sb);
        memset(gt_seg_ic, 0, sizeof gt_seg_ic);
        memset(gt_seg_us, 0, sizeof gt_seg_us);
        memset(gt_seg_n, 0, sizeof gt_seg_n);
    }
    memset(gt_ic, 0, sizeof gt_ic);
    memset(gt_us, 0, sizeof gt_us);
    memset(gt_wt, 0, sizeof gt_wt);
    memset(gt_n, 0, sizeof gt_n);
    memset(gt_rest_wk, 0, sizeof gt_rest_wk);
    memset(g_gt_wait_n, 0, sizeof g_gt_wait_n);
    memset(g_gt_sem_us, 0, sizeof g_gt_sem_us);
    gt_tot_ic = gt_tot_us = gt_tot_wt = gt_frames = gt_nested_fixed = 0;
}
static inline int bd_init(void)
{
    if (g_bd < 0) {
        const char *e = getenv("MINA_BREAKDOWN");
        bd_period = e ? atoi(e) : 0;
        if (e && bd_period < 1)
            bd_period = 4;
        g_bd = e != NULL;
    }
    return g_bd;
}
static void bd_cb_note(uint32_t fn, uint64_t us, uint64_t stamps)
{
    uint32_t h = (fn >> 2) * 2654435761u >> 24;
    for (int k = 0; k < 256; k++, h = (h + 1) & 255) {
        BdCb *s = &bd_cb[h];
        if (s->fn == fn || !s->fn) {
            s->fn = fn;
            s->calls++;
            s->us += us;
            s->stamps += stamps;
            bd_h(&s->h, us);
            return;
        }
    }
}
void bd_report(int frames, uint64_t window_us, uint64_t swap_us)
{
    if (bd_init() <= 0 || !frames)
        return;
    static int scale = -1;
    if (scale < 0)
        scale = getenv("MINA_BREAKDOWN_CLOCK") != NULL;
    if (scale)
        bd_scale_probe();       /* (~75 ms in the frame of each report) */
    static double C = -1;
    if (C < 0) {
        const uint64_t t0 = now_us();
        for (int i = 0; i < 1000; i++)
            (void)now_us();
        C = (now_us() - t0) / 1000.0;
        rt_log("[bd] a timer read costs %.3f us (emulated)\n", C);
    }
    extern uint32_t g_fixed_updates, g_updates;
    extern uint64_t g_fixed_us, g_update_us;
    const double fpf = g_fixed_updates / (double)frames, N = bd_fix_n ? (double)bd_fix_n : 1;
    const double fix = (bd_fix_us - C * bd_fix_stamps) / 1000.0 / N;   /* (both kinds: the line below) */
    const double Nc = bd_fix_n - bd_fix_fine ? (double)(bd_fix_n - bd_fix_fine) : 1;
    const double fixc = (bd_fix_us_c - C * bd_fix_stamps_c) / 1000.0 / Nc;
    const double q0 = (bd_q[0][0].us - C * bd_q[0][0].stamps) / 1000.0 / Nc;
    (void)fix;
    rt_log("[bd] per fixed update timed by queue runs (%.0f of them, %.0f timer reads each; ms, emulated): mean %.3f = update queue %.3f + outside it %.3f\n",
           Nc, bd_fix_stamps_c / Nc, fixc, q0, fixc - q0);
    for (int f = 0; f < 2; f++)
        for (int d = 0; d < 3; d++) {
            const BdQ *b = &bd_q[f][d];
            const double Nf = (f ? bd_fix_fine : bd_fix_n - bd_fix_fine) ? (f ? bd_fix_fine : bd_fix_n - bd_fix_fine) : 1;
            if (!b->runs)
                continue;
            const double q = (b->us - C * b->stamps) / 1000.0 / Nf, cbs = (b->cb_us - C * b->cb_stamps) / 1000.0 / Nf,
                         fl = (b->flush_us - C * b->flush_stamps) / 1000.0 / Nf, tl = (b->tail_us - C * b->runs) / 1000.0 / Nf;
            rt_log("[bd]   %s queue level %d: %.2f runs, %.0f items: %.3f = callbacks %.3f (%.0f calls) + PostUpdate transforms on two cores %.3f (%.1f runs) "
                   "+ removals %.3f + the rest %.3f (%.0f PostUpdates held)\n",
                   f ? "callback by callback:" : "queue runs only:", d, b->runs / Nf, b->items / Nf, q, cbs, b->called / Nf, fl,
                   b->flush_n / Nf, tl, q - cbs - fl - tl, b->defer / Nf);
        }
    for (int r = 0; r < 24; r++) {
        int best = -1;
        for (int k = 0; k < 256; k++)
            if (bd_cb[k].fn && (best < 0 || bd_cb[k].us > bd_cb[best].us))
                best = k;
        if (best < 0 || !bd_cb[best].us)
            break;
        const BdCb *e = &bd_cb[best];
        const double Nf = bd_fix_fine ? (double)bd_fix_fine : 1;
        const double ms = (e->us - C * e->stamps) / 1000.0 / Nf, calls = e->calls / Nf;
        const double med = bd_hq(&e->h, 0.5), mn = bd_hq(&e->h, 0), per = (double)e->stamps / e->calls;
        uint32_t jumps;
        const double trim = bd_htrim(&e->h, med + 800, &jumps) - C * per;
        char what[48];
        if ((e->fn & 0x3fffffffu) == 1)
            snprintf(what, sizeof what, "PostUpdate, nothing to do");
        else
            snprintf(what, sizeof what, "callback 0x1%08x", (e->fn & 0x3fffffffu) - 0x1000000u);
        rt_log("[bd]   %u %-26s %7.1f calls: per call median %.0f us, min %.0f; without jumps %.3f ms (mean %.3f; "
               "%u of %u calls over median+800 us left out; %.1f timer reads a call)\n",
               e->fn >> 30, what, calls, med, mn, trim * calls / 1000.0, ms, jumps, e->calls, per);
        bd_cb[best].us = 0;
    }
    {
        const double pmed = bd_hq(&bd_h_probe, 0.5);
        double sum = 0;
        for (int k = 0; k < 512; k++)
            sum += bd_h_probe.b[k] * (double)k;
        const double mean = bd_h_probe.n ? sum / bd_h_probe.n : 0;
        rt_log("[bd] probe (fixed work): %u runs, median %.0f us, min %.0f, mean %.1f; %u over median+500 us; "
               "jumps add %.1f%% to a long interval\n",
               bd_h_probe.n, pmed, bd_hq(&bd_h_probe, 0), mean, bd_hover(&bd_h_probe, pmed + 500),
               pmed > 0 ? 100.0 * (mean - pmed) / pmed : 0.0);
        rt_log("[bd] medians (min, count) per call, ms: fixed update %.2f (%.2f, %u), level-1 queue run %.2f (%.2f, %u), "
               "Game::Update %.2f (%.2f, %u), Game::Render %.2f (%.2f, %u)\n",
               bd_hq(&bd_h_fix, 0.5) / 1000, bd_hq(&bd_h_fix, 0) / 1000, bd_h_fix.n, bd_hq(&bd_h_q1, 0.5) / 1000,
               bd_hq(&bd_h_q1, 0) / 1000, bd_h_q1.n, bd_hq(&bd_h_upd, 0.5) / 1000, bd_hq(&bd_h_upd, 0) / 1000, bd_h_upd.n,
               bd_hq(&bd_h_render, 0.5) / 1000, bd_hq(&bd_h_render, 0) / 1000, bd_h_render.n);
        rt_log("[bd] medians per call, us: PostUpdate transforms on two cores %.0f (%u runs), the game thread's wait for the "
               "worker %.0f (%u, %u over 500), the worker's wake latency %.0f (%u wakes)\n",
               bd_hq(&bd_h_flush, 0.5), bd_h_flush.n, bd_hq(&bd_h_pwait, 0.5), bd_h_pwait.n, bd_hover(&bd_h_pwait, 500),
               bd_hq(&bd_h_wlat, 0.5), bd_h_wlat.n);
        BdH *hs[] = { &bd_h_probe, &bd_h_fix, &bd_h_q1, &bd_h_render, &bd_h_upd, &bd_h_pwait, &bd_h_wlat, &bd_h_flush };
        for (unsigned k = 0; k < sizeof hs / sizeof *hs; k++)
            bd_hreset(hs[k]);
    }
    static const char *const kind[PAR_KINDS] = { "PostUpdate transforms", "render passes", "tower remap transforms", "tower UpdateRenderFrames" };
    for (int k = 0; k < PAR_KINDS; k++)
        if (bd_par_n[k])
            rt_log("[bd] par_run %s per frame: %.1f calls, %.1f units (worker %.1f); %.3f ms = game thread's units %.3f + waiting %.3f; "
                   "worker busy %.3f ms, wakes %.1f (%.1f too late), wake latency %.1f us\n",
                   kind[k], bd_par_n[k] / (double)frames, bd_par_units[k] / (double)frames, bd_w_units[k] / (double)frames,
                   bd_par_us[k] / 1000.0 / frames, bd_par_mine[k] / 1000.0 / frames, bd_par_wait[k] / 1000.0 / frames,
                   bd_w_busy[k] / 1000.0 / frames, bd_w_wakes[k] / (double)frames, bd_w_late[k] / (double)frames,
                   bd_w_wakes[k] ? bd_w_lat[k] / (double)bd_w_wakes[k] : 0.0);
    const double frame = window_us / 1000.0 / frames, upd = g_update_us / 1000.0 / frames,
                 fx = g_fixed_us / 1000.0 / frames, ren = bd_render_us / 1000.0 / frames, sw = swap_us / 1000.0 / frames;
    rt_log("[bd] per frame (ms, emulated): %.2f = updates %.2f (%.2f fixed updates %.2f, Game::Update %.2f) + Game::Render %.2f "
           "(%.2f calls, %.2f inside Game::Update) + swap wait %.2f + the rest %.2f; %u updates\n",
           frame, upd + fx, fpf, fx, upd, ren, bd_render_n / (double)frames, bd_render_nested / (double)frames, sw,
           frame - upd - fx - (bd_render_n > bd_render_nested ? ren : 0) - sw, g_updates);
    gt_report(frames);
    memset(bd_cb, 0, sizeof bd_cb);
    bd_fix_us = bd_fix_n = bd_fix_stamps = bd_fix_fine = bd_fix_us_c = bd_fix_stamps_c = 0;
    memset(bd_q, 0, sizeof bd_q);
    for (int k = 0; k < PAR_KINDS; k++)
        bd_par_n[k] = bd_par_units[k] = bd_par_us[k] = bd_par_mine[k] = bd_par_wait[k] = bd_w_busy[k] = bd_w_lat[k] =
            bd_w_units[k] = bd_w_wakes[k] = bd_w_late[k] = 0;
    bd_render_us = bd_render_n = bd_render_nested = 0;
}
uint32_t g_recalcs, g_recalc_same;      /* RecalcWorldTransform runs, and those whose matrix came out unchanged (MINA_RECALC_STATS) */
/* gameplay (as opposed to menus and cut-scenes): fixed updates moving
 * thousands of transforms for a second; MINA_INPUT_UNTIL_PLAY stops the
 * scripted keys there */
int g_in_play;
static uint32_t composites_total, recalcs_total;
/* (par_run's worker counts its own: a ++ of the game thread's from both threads at once lost some) */
static uint32_t recalcs_worker;

void f_99f430_orig(Ctx *c);
void f_ae1690(Ctx *c);     /* StatusMenu::Warp(int level): the game's own warp (a transition to that level) */
int mina_level_index(const char *name);
/* (tests) a level named in ux0:data/mina/warp.txt (MINA_WARP_FILE on the Mac) is
 * warped to by the game's StatusMenu::Warp, from the game thread, once per write */
static uint32_t g_player_updates;   /* Player::Update's calls: the game is in play */
static void warp_requests(Ctx *c)
{
    static uint32_t tick;
    static int done;
    if (++tick % 30)
        return;
#if defined(__vita__)
    /* MINA_WARP=play: the file can wait on the card from boot (the FTP server is off while the
     * game runs): it is taken once the player has been updated for some seconds (a save loaded,
     * not the title), and only once. MINA_WARP=1: at once, each write (tools/vita/warp_tour.sh) */
    static int at_play = -1;
    if (at_play < 0) {
        const char *w = getenv("MINA_WARP");
        at_play = w && !strcmp(w, "play");
    }
    if (at_play && (done || g_player_updates < 300))
        return;
#endif
#if defined(__vita__)
    /* (tests) only with MINA_WARP=1: the console's game thread opened the file twice a second,
     * and an open behind the card's other reads (the music banks) held it 100-260 ms (the
     * [spike] lines all in Game::FixedUpdate itself) */
    static int on = -1;
    if (on < 0)
        on = getenv("MINA_WARP") != NULL;
    if (!on)
        return;
    const char *path = "ux0:data/mina/warp.txt";
#else
    const char *path = getenv("MINA_WARP_FILE");
    if (!path)
        return;
#endif
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char name[128] = { 0 };
    const int ok = fscanf(f, "%127s", name) == 1;
    fclose(f);
    remove(path);
    if (!ok)
        return;
    const int idx = mina_level_index(name);
    rt_log("[warp] %s -> level %d\n", name, idx);
    if (getenv("MINA_CJK_TEST")) {      /* (tests) the on-demand load, mid-game */
        void cjk_fonts_load_test(Ctx *c);
        cjk_fonts_load_test(c);
    }
    if (idx <= 0)
        return;
    done = 1;
    const Ctx save = *c;
    c->x[0] = 0;
    c->x[1] = (uint64_t)idx;
    f_ae1690(c);
    *c = save;
}
/* (tests) MINA_TOWER_TEST=1: the player burrows (Player::SetBurrow) as if on the tower device of
 * the level, once, some seconds after it is there: the climb starts without any key */
void f_a28a54_orig(Ctx *c);
void f_a1def0(Ctx *c);      /* Player::SetBurrow */
void f_96b63c(Ctx *c);      /* the box of a GameAnim */
void nat__ZN6Player6UpdateEf(Ctx *c)
{
    THR_AUDIT(c);
    static int on = -1, wait;
    g_player_updates++;
    if (on < 0)
        on = getenv("MINA_TOWER_TEST") != NULL;
    if (on) {
        const uint32_t pl = (uint32_t)c->x[0];
        const uint32_t ent = (uint32_t)rt_ld64(G(pl + 16));
        const uint32_t world = ent ? (uint32_t)rt_ld64(G(ent + 80)) : 0;
        const uint32_t node = world ? (uint32_t)rt_ld64(G(world + 1960)) : 0;
        /* the bottom device (+0x2c25 clear: its end is the climb); the top one's is the finale.
         * MINA_TOWER_TEST=top: that one */
        static int last = -1, listed;
        uint32_t dev = 0, n = node;
        const int top = getenv("MINA_TOWER_TEST")[0] == 't';
        for (; n; n = (uint32_t)rt_ld64(G(n + 24))) {
            const uint32_t d = (uint32_t)rt_ld64(G(n + 8));
            if (!listed)
                rt_log("[tower] device %#x: top %d, blocked %d, type %d, state %d, at %.1f %.1f %.1f\n", d,
                       *(uint8_t *)G(d + 0x2c25), *(uint8_t *)G(d + 0x2c26), (int)rt_ld32(G(d + 0x2c18)),
                       (int)rt_ld32(G(d + 604)), *(float *)G(d + 0x180), *(float *)G(d + 0x184),
                       *(float *)G(d + 0x188));
            if (!dev && (*(uint8_t *)G(d + 0x2c25) != 0) == top)
                dev = d;
        }
        listed = node != 0;
        static int tick;
        if (dev && ++tick % 30 == 0) {
            const uint32_t spool = (uint32_t)rt_ld64(G(pl + 0x2290));
            rt_log("[tower] player state %d at %.1f %.1f, spool %#x, end %.1f\n", (int)rt_ld32(G(pl + 0x254)),
                   *(float *)G(ent + 0xdc), *(float *)G(ent + 0xe0), spool, *(float *)G(dev + 0x2bf0));
        }
        if (dev && (int)rt_ld32(G(dev + 604)) != last) {
            last = (int)rt_ld32(G(dev + 604));
            rt_log("[tower] device state %d\n", last);
        }
        /* MINA_TOWER_TEST=near: 4 s into each climb the player is put 12 below the climb's end
         * (its local and world y), to reach the top every time (the end's hang) */
        static int near_t;
        if (dev && last == 6 && getenv("MINA_TOWER_TEST")[0] == 'n') {
            const float endy = *(float *)G(dev + 0x2bf0), y = *(float *)G(ent + 0xe0);
            if (++near_t == 240 && y < endy - 12) {
                *(float *)G(ent + 0xa0) += endy - 12 - y;
                *(float *)G(ent + 0xe0) = endy - 12;
                rt_log("[tower] near the end: the player from y %.1f to %.1f\n", y, endy - 12);
            }
        } else
            near_t = 0;
        if (!dev)
            wait = 0;
        else if (++wait % 600 == 0 && last == 0) {
            const Ctx save = *c;
            uint8_t box[24];
            const uint32_t layer = rt_ld32(G(dev + 348));
            memcpy(box, G(dev + 384), 24);
            c->sp -= 64;
            c->x[0] = c->sp;
            c->x[1] = rt_ld64(G(pl + 176));
            c->x[2] = c->x[3] = 0;
            f_96b63c(c);
            memcpy(G(dev + 384), G(c->sp), 24);
            rt_st32(G(dev + 348), rt_ld32(G(pl + 348)));
            const int blocked = *(uint8_t *)G(dev + 0x2c26);
            *(uint8_t *)G(dev + 0x2c26) = 0;
            c->x[0] = pl;
            f_a1def0(c);
            memcpy(G(dev + 384), box, 24);
            rt_st32(G(dev + 348), layer);
            *c = save;
            rt_log("[tower] burrowed on the device (was blocked %d): its player %#llx, state %d\n", blocked,
                   (unsigned long long)rt_ld64(G(dev + 640)), (int)rt_ld32(G(dev + 604)));
        }
    }
    f_a28a54_orig(c);
}
static void phys_stats_tick(void);
static int g_in_fixed;     /* in Game::FixedUpdate (MINA_RPU_STATS: where the passes update) */
volatile int g_game_stage; /* the watchdog's view: 2 in Game::FixedUpdate, 1 in Game::Update */
/* MINA_FPS: a game update longer than 40 ms logs where its time went: files
 * (the last one opened), texture uploads, waiting for the GPU lock */
extern uint64_t g_spk_io_us[32], g_spk_lock_us[32], g_spk_tex_us[32], g_spk_wait_us[32];
extern uint32_t g_spk_io_n[32];
extern char g_spk_io_file[32][64];
typedef struct { uint64_t t, io, lock, tex, wait, al[4]; uint32_t n, aln[4]; } Spk;
extern uint64_t g_al_us[4];
extern uint32_t g_al_n[4];
extern int g_alstat;
static int spk_on(void)
{
    static int on = -1;
    if (on < 0)
        on = getenv("MINA_FPS") != NULL;
    return on;
}
static void spk_take(Ctx *c, Spk *k)
{
    const uint32_t id = c->thread_id < 32 ? c->thread_id : 0;
    k->t = now_us();
    k->io = g_spk_io_us[id];
    k->n = g_spk_io_n[id];
    k->lock = g_spk_lock_us[id];
    k->tex = g_spk_tex_us[id];
    k->wait = g_spk_wait_us[id];
    memcpy(k->al, g_al_us, sizeof k->al);
    memcpy(k->aln, g_al_n, sizeof k->aln);
}
static void spk_check(Ctx *c, const Spk *k, const char *what)
{
    const uint64_t dt = now_us() - k->t;
    if (dt < 40000)
        return;
    const uint32_t id = c->thread_id < 32 ? c->thread_id : 0;
    rt_log("[spike] %s %.1f ms: files %.1f ms (%u calls, last %s), texture uploads %.1f ms, GPU lock %.1f ms, "
           "waiting %.1f ms\n", what, dt / 1000.0, (g_spk_io_us[id] - k->io) / 1000.0, g_spk_io_n[id] - k->n,
           g_spk_io_n[id] != k->n ? g_spk_io_file[id] : "-", (g_spk_tex_us[id] - k->tex) / 1000.0,
           (g_spk_lock_us[id] - k->lock) / 1000.0, (g_spk_wait_us[id] - k->wait) / 1000.0);
    if (g_alstat > 0)
        rt_log("[spike]   heap (all threads): small %.1f ms (%u), mid %.1f ms (%u), newlib %.1f ms (%u), "
               "clearing %.1f ms (%u)\n", (g_al_us[0] - k->al[0]) / 1000.0, g_al_n[0] - k->aln[0],
               (g_al_us[1] - k->al[1]) / 1000.0, g_al_n[1] - k->aln[1], (g_al_us[2] - k->al[2]) / 1000.0,
               g_al_n[2] - k->aln[2], (g_al_us[3] - k->al[3]) / 1000.0, g_al_n[3] - k->aln[3]);
    void rt_profile_spike(uint64_t t0, uint64_t t1);
    rt_profile_spike(k->t, now_us());
}
/* ---- The world's rate (Vita): s_targetFPS, which ycGameThread::ThreadMain reads for every frame
 * (the Max FPS option changes it while the game runs). MINA_TARGET_FPS=n fixes it (0: the game's);
 * unset, it adapts: 60 steps a second while a step and the frame's update fit a 60 fps frame, 30
 * when they don't (the frame falls behind: frames with 2 steps while steps are long). At 30 it
 * tries 60 again after a wait (windows of 30 steps, 1 s) that doubles while tries fail (up to
 * 8 s; 1 s after a drop caused by a hitch such as a load); measuring at 30 can't tell: a step
 * there does ~1.7x the work of one at 60.
 * MINA_RATE_LOG=1 logs the windows. */
static int g_rate_auto;              /* set by Game::InitFromSave */
static uint32_t rate_fixed_since;    /* steps since the last Game::Update */
static uint64_t rate_step_us;        /* the last step's time */
static void rate_set(uint32_t fps, const char *why, double avg_ms, double max_ms)
{
    GM_BEGIN;
    rt_st32(GP(0x1e14de8), fps);
    rt_log("[rate] the world steps %u times a second (%s: step+update %.1f ms average, %.1f worst)\n", fps, why,
           avg_ms, max_ms);
}
static void rate_frame(uint64_t update_us)
{
    static uint32_t frames, late, held, wait = 2, waited, since_fail;
    static double tried_at, fail_ref;     /* the 30 Hz cost when 60 was tried; that of a failed try */
    static uint64_t sum_us, max_us;
    static int log = -1;
    if (log < 0)
        log = getenv("MINA_RATE_LOG") != NULL;
    const uint32_t steps = rate_fixed_since;
    rate_fixed_since = 0;
    if (!steps)
        return;                      /* a frame without a step (30 Hz): no information */
    GM_BEGIN;
    const uint32_t fps = rt_ld32(GP(0x1e14de8));
    const uint64_t cost = rate_step_us + update_us;
    frames++;
    late += steps > 1;
    sum_us += cost;
    if (cost > max_us)
        max_us = cost;
    if (frames < 30)
        return;
    const double avg = sum_us / 1000.0 / frames, worst = max_us / 1000.0;
    if (log)
        rt_log("[rate] %u Hz: %u frames, %u late, step+update %.1f ms average, %.1f worst; next try in %u/%u\n", fps,
               frames, late, avg, worst, waited, wait);
    if (fps >= 60) {
        /* behind: frames with 2 steps while the steps are long (a load's single long
         * step makes frames late too, with short steps around it) */
        /* (the console's hub at 10-13 ms dropped with 4 late frames of 30 and tried again a few
         * seconds later, over and over: each switch a jolt. A late frame now and then at 60 is
         * smoother than that) */
        if ((late >= 8 && avg > 11.0) || avg > 14.5) {
            /* a window with a long hitch (a load, a room) says little: soon again; else the
             * wait doubles while tries fail (a failed try is half a second of 2-step frames) */
            /* (the window's average without its worst frame: a hitch on top of steps that
             * don't fit is a failure all the same; on the console the hub flipped 30/60 every
             * few seconds, each flip a jolt) */
            const double rest = frames > 1 ? (sum_us - max_us) / 1000.0 / (frames - 1) : avg;
            if ((worst > 50.0 && rest < 12.0) || held >= 10) {
                wait = 1;
                fail_ref = 0;
            } else {
                wait = wait * 2 > 8 ? 8 : (wait < 2 ? 2 : wait * 2);
                fail_ref = tried_at;
                since_fail = 0;
            }
            rate_set(30, "falling behind", avg, worst);
            held = waited = 0;
        } else if (++held == 10)
            wait = 2;                /* 60 held for 10 windows: the next drop tries again soon */
    } else if (++since_fail, ++waited >= wait) {
        /* a step at 30 does more work than one at 60 (about 1.7x): hopeless when even
         * half of it would not fit a 60 fps frame; after a failed try, not again until the
         * scene got lighter (15% under the cost then) or 30 s went by */
        waited = 0;
        if (avg * 0.5 >= 14.0)
            wait = wait * 2 > 8 ? 8 : wait * 2;
        else if (fail_ref > 0 && avg > fail_ref * 0.85 && since_fail < 30)
            ;
        else {
            tried_at = avg;
            rate_set(60, "trying", avg, worst);
        }
    }
    frames = late = 0;
    sum_us = max_us = 0;
}

/* MINA_FREEZE=1 (a test: images compared with MINA_GXD_AB's MINA_GXD_TAG): while ux0:data/mina/freeze.txt is there (looked for
 * every 30 updates), the game's time stands still: no fixed updates and Game::Update with dt 0, so
 * each frame draws the same picture */
volatile int g_frozen;
static int freeze_poll(void)
{
    static int on = -1;
    static uint32_t n;
    if (on < 0)
        on = getenv("MINA_FREEZE") != NULL;
    if (!on)
        return 0;
    if (n++ % 30 == 0) {
#if defined(__vita__)
        SceIoStat st;
        const int f = sceIoGetstat("ux0:data/mina/freeze.txt", &st) >= 0;
#else
        const int f = 0;
#endif
        if (f != g_frozen)
            rt_log("[freeze] the game's time %s\n", f ? "stands still" : "runs again");
        g_frozen = f;
    }
    return g_frozen;
}

void nat__ZN4Game11FixedUpdateEv(Ctx *c)
{
    THR_AUDIT(c);
    if (g_frozen)
        return;
    {
        void ains_snapshot(int k);
        ains_snapshot(0);
    }
    Spk spk;
    const int spk_ = spk_on();
    if (spk_)
        spk_take(c, &spk);
    warp_requests(c);
    bd_s = bd_init() > 0 && g_fixed_updates % (uint32_t)bd_period == 0;
    if (bd_s) {
        bd_probe();
        bd_fine ^= 1;
    }
    GtMark gm;
    if (gt_depth)
        gt_nested_fixed++;
    gt_in(c, &gm);
    const uint64_t bs0 = bd_stamps;
    uint64_t t0 = now_us();
    uint32_t before = recalcs_total + recalcs_worker;
    g_fixed_updates++;
    g_fixed_mono++;
    g_in_fixed = 1;
    g_game_stage = 2;
    extern int g_lk_ab;
    const uint64_t lk_i0 = g_lk_ab ? v3k_icount() : 0;
#if defined(MINA_PROFILE)
    /* MINA_CP_FIXED=1 (and MINA_CP=-1, the icount Vita3K): each fixed update a call profile window,
     * by turns counted and not: the game thread's costs per fixed update, self and inclusive */
    static int cpf = -1;
    if (cpf < 0)
        cpf = getenv("MINA_CP_FIXED") != NULL;
    int cp_window(Ctx *c, const char *what, void (*fn)(Ctx *));
    if (!(cpf && cp_window(c, "Game::FixedUpdate", f_99f430_orig)))
#endif
    f_99f430_orig(c);
    if (g_lk_ab) {
        void lk_ab_game(uint64_t n);
        lk_ab_game(v3k_icount() - lk_i0);
    }
    g_game_stage = 0;
    g_in_fixed = 0;
    rate_step_us = now_us() - t0;
    gt_out(c, &gm, 0);
    if (bd_s) {
        bd_fix_us += rate_step_us;
        if (!bd_fine) {
            bd_h(&bd_h_fix, rate_step_us);
            bd_fix_us_c += rate_step_us;
            bd_fix_stamps_c += bd_stamps - bs0 + 1;
        }
        bd_fix_n++;
        bd_fix_fine += (uint64_t)bd_fine;
        bd_fix_stamps += bd_stamps - bs0 + 1;
        bd_s = 0;
    }
    rate_fixed_since++;
    g_fixed_us += rate_step_us;
    ahead_ab(rate_step_us);
    if (spk_)
        spk_check(c, &spk, "fixed update");
    static int heavy;          /* consecutive fixed updates moving thousands of transforms */
    heavy = recalcs_total + recalcs_worker - before > 1500 ? heavy + 1 : 0;
    if (heavy == 20 && !g_in_play) {
        g_in_play = 1;
        rt_log("[play] gameplay (%u world transforms in a fixed update)\n", recalcs_total + recalcs_worker - before);
    }
    phys_stats_tick();
}

void f_9a0638_orig(Ctx *c);
void nat__ZN4Game6UpdateEf(Ctx *c)
{
    THR_AUDIT(c);
    if (freeze_poll())
        c->v[0].f[0] = 0.0f;                    /* dt */
    gt_frame(c);
    GtMark gm;
    gt_in(c, &gm);
    uint64_t t0 = now_us();
    Spk spk;
    const int spk_ = spk_on();
    if (spk_)
        spk_take(c, &spk);
    g_updates++;
    g_frames_mono++;
    g_game_stage = 1;
    bd_in_update = 1;
    const uint64_t tu = now_us();
    f_9a0638_orig(c);
    if (g_bd > 0)
        bd_h(&bd_h_upd, now_us() - tu);
    bd_in_update = 0;
    g_game_stage = 0;
    g_update_us += now_us() - t0;
    gt_out(c, &gm, 1);
    if (g_rate_auto)
        rate_frame(now_us() - t0);
    if (spk_)
        spk_check(c, &spk, "update (frame, with its fixed updates)");
}

/* ---- ycTransform ----------------------------------------------------------------------
 * 40 bytes: rotation quaternion q[4] (x y z w), scale s[3], translation t[3]. The
 * natives below do what the game's code does, operation for operation (the same
 * float results: the file is built with -ffp-contract=off). */
typedef struct XForm {
    float q[4], s[3], t[3];
} XForm;

/* o = b composed under a (flags pick the parts), then o.q normalized.
 * x0 = out, x1 = a, x2 = b, x3 = flags (the code addresses them like this,
 * whatever its symbol says) */
static void composite(Ctx *c);
void f_1e4cdc_orig(Ctx *c);

/* MINA_VERIFY_XFORM: each call also runs the game's code on a scratch copy and
 * compares (logs the first mismatches) */
static int xf_diag(void)
{
    static int on = -1;
    if (on < 0)
        on = getenv("MINA_XFORM_DIAG") != NULL;
    return on;
}
static int verify_xform(void)
{
    static int on = -1;
    if (on < 0)
        on = getenv("MINA_VERIFY_XFORM") != NULL;
    return on;
}
/* MINA_VERIFY_XFORM's buffers, one set per guest thread (thr_slot; __thread is one copy on the Vita): the game thread and par_run's worker
 * verify at the same time (the tower's remap prepass), and other guest threads call some of these
 * natives too. Shared, one thread's snapshot was put back
 * into the other's object (RecalcWorldTransform: an object given another's matrix, its vtable
 * cleared), and the objects read after it differed: 10 RecalcWorldTransform and 10 UpdateBounds
 * "differences" at the start of each climb, in a run without any native of the worker's too. */
static Ctx *volatile g_par_wc;
static inline int xf_thr(const Ctx *c) { return c == g_par_wc; }
/* a small index per guest thread (its Ctx), 0..THR_SLOTS-1, for per-thread host buffers: on the
 * Vita __thread is one global copy (runtime.h's HostTls), so a __thread buffer was shared there */
int thr_slot(const Ctx *c)
{
    static const Ctx *slots[THR_SLOTS];
    for (int i = 0; i < THR_SLOTS; i++) {
        const Ctx *s = __atomic_load_n(&slots[i], __ATOMIC_ACQUIRE);
        if (s == c)
            return i;
        if (!s) {
            const Ctx *exp = NULL;
            if (__atomic_compare_exchange_n(&slots[i], &exp, c, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) || exp == c)
                return i;
        }
    }
    rt_fatal("thr_slot: more than %d threads", THR_SLOTS);
}
/* MINA_PAR_AUDIT=1: the guest functions par_run's worker calls through RefreshWorldTransform's
 * virtual calls (the provider's, the components' RecalcWorldTransform other than GameAnim's
 * native) and render position hooks other than the tower's, each distinct one logged once: the code it runs besides the natives */
static int par_audit_on = -1;
static void par_audit_note(char k, uint32_t fn)
{
    static uint32_t seen[64];
    static int n;
    for (int i = 0; i < n; i++)
        if (seen[i] == fn)
            return;
    if (n < 64)
        seen[n++] = fn;
    rt_log("[par-audit] worker calls %s 0x1%08x\n", k == 'p' ? "a transform provider" : k == 'h' ? "a render position hook" : k == 'k' ? "a render sort key function" : k == 'i' ? "ycMtx4::Inverted (camera)" : "a component's RecalcWorldTransform",
           fn - 0x1000000u);
}
static void verify_against(Ctx *c, void (*nat)(Ctx *), void (*orig)(Ctx *), const char *name, uint32_t out_size)
{
    static uint32_t checked, bad;
    static uint32_t scratches[THR_SLOTS];   /* (each thread its own: xf_thr's note) */
    uint32_t *const scratchp = &scratches[thr_slot(c)];
    if (!*scratchp)
        *scratchp = gmalloc(4096);
    const uint32_t scratch = *scratchp;
    Ctx save = *c;
    uint32_t out = (uint32_t)c->x[0];
    memcpy(G(scratch), G(out), out_size);          /* the output's previous contents, for the original */
    nat(c);
    uint8_t mine[256];
    memcpy(mine, G(out), out_size);
    memcpy(G(out), G(scratch), out_size);
    ovg_note(out, out_size);
    *c = save;
    orig(c);
    checked++;
    if (memcmp(mine, G(out), out_size) != 0 && bad++ < 10) {
        const float *m = (const float *)mine, *g = G(out);
        rt_log("[verify] %s differs (%u of %u):", name, bad, checked);
        for (uint32_t i = 0; i < out_size / 4; i++)
            rt_log(" %g/%g", m[i], g[i]);
        rt_log(" flags %#llx\n", (unsigned long long)save.x[3]);
    }
    if ((checked & 0xffff) == 0)
        rt_log("[verify] %s: %u calls checked, %u differ\n", name, checked, bad);
}

/* MINA_VERIFY_NANBOX=1 (with MINA_VERIFY_XFORM): every 4th call is made again, the native's and
 * the game's code, on copies of its transforms (in scratch memory, aliasing kept) with one of
 * their values, or two, a NaN or an infinity by turns (negative and positive quiet NaNs with
 * payloads, a signaling one, +-inf), the outputs compared. regs: the transforms' registers, the
 * output first (x0) */
static int nanbox_on(void)
{
    static int on = -1;
    if (on < 0)
        on = getenv("MINA_VERIFY_NANBOX") != NULL;
    return on;
}
typedef struct NbCount {
    uint32_t calls, checked, bad;
} NbCount;
static void nanbox_call(Ctx *c, void (*nat)(Ctx *), void (*orig)(Ctx *), const char *name, NbCount *k,
                        const int *regs, int nregs)
{
    static uint32_t scratches[THR_SLOTS];   /* (each thread its own: xf_thr's note) */
    static int busys[THR_SLOTS];
    const int thr = thr_slot(c);
    int *const busyp = &busys[thr];
#define busy (*busyp)
    if (busy || (k->calls++ & 3) != 0)
        return;
    busy = 1;
    if (!scratches[thr])
        scratches[thr] = gmalloc(4096);
    const uint32_t scratch = scratches[thr];
    static const uint32_t val[] = { 0xffc00000u, 0x7fc00000u, 0xffc12345u, 0x7fc00abcu, 0xff800001u, 0x7f800000u,
                                    0xff800000u };
    Ctx save = *c;
    uint32_t at[8], src[8];
    for (int i = 0; i < nregs; i++) {
        src[i] = (uint32_t)c->x[regs[i]];
        at[i] = scratch + 64 * (uint32_t)i;
        for (int j = 0; j < i; j++)
            if (src[j] == src[i])
                at[i] = at[j];
        if (at[i] == scratch + 64 * (uint32_t)i)
            memcpy(G(at[i]), G(src[i]), sizeof(XForm));
    }
    /* one value of an input (regs 1..), or two */
    const uint32_t t = k->checked;
    const int in = 1 + (int)(t % (uint32_t)(nregs - 1));
    uint32_t *w = (uint32_t *)G(at[in]);
    w[(t / 2) % 10] = val[(t / 20) % 7];
    if (t % 3 == 0) {
        const int in2 = 1 + (int)((t / 3) % (uint32_t)(nregs - 1));
        ((uint32_t *)G(at[in2]))[(t / 5 + 3) % 10] = val[(t / 20 + 3) % 7];
    }
    uint8_t before[64 * 8], mine[sizeof(XForm)];
    memcpy(before, G(scratch), sizeof before);
    for (int i = 0; i < nregs; i++)
        c->x[regs[i]] = at[i];
    const Ctx in_ = *c;
    nat(c);
    memcpy(mine, G(at[0]), sizeof mine);
    memcpy(G(scratch), before, sizeof before);
    *c = in_;
    orig(c);
    k->checked++;
    if (memcmp(mine, G(at[0]), sizeof mine) != 0 && k->bad++ < 10) {
        const uint32_t *m = (const uint32_t *)mine, *g = G(at[0]), *a = (const uint32_t *)before;
        rt_log("[verify] %s with a NaN put in differs (%u of %u), mine/game:", name, k->bad, k->checked);
        for (int i = 0; i < 10; i++)
            rt_log(" %08x/%08x", m[i], g[i]);
        rt_log("; the inputs:");
        for (int r = 1; r < nregs; r++) {
            rt_log(" |");
            for (int i = 0; i < 10; i++)
                rt_log(" %08x", a[(at[r] - scratch) / 4 + (uint32_t)i]);
        }
        rt_log(" flags %#llx\n", (unsigned long long)save.x[regs[1] == 1 ? 3 : 4]);
    }
    if ((k->checked & 0x3fff) == 0)
        rt_log("[verify] %s with a NaN put in: %u calls checked, %u differ\n", name, k->checked, k->bad);
    *c = save;
    busy = 0;
}
#undef busy

static int g_bs_on;
static void composite_stats(Ctx *c, const void *ra);
void nat__ZNK11ycTransform9CompositeERKS_y(Ctx *c)
{
    THR_AUDIT(c);
    g_composites++;
    composites_total++;
    if (__builtin_expect(g_bs_on != 0, 0)) {
        composite_stats(c, __builtin_return_address(0));
        return;
    }
    if (verify_xform()) {
        if (nanbox_on()) {
            static NbCount k;
            static const int regs[] = { 0, 1, 2 };
            nanbox_call(c, composite, f_1e4cdc_orig, "ycTransform::Composite", &k, regs, 3);
        }
        verify_against(c, composite, f_1e4cdc_orig, "ycTransform::Composite", sizeof(XForm));
        return;
    }
    composite(c);
}

static void compose(XForm *o, const XForm *a, const XForm *bp, uint64_t f);
/* A NaN in a transform: with two NaN operands an operation gives the first one (sign and
 * payload, FPSCR.DN=0), and which one is first is up to the compiler, in the native's C as in the
 * recompiled game's (GCC may swap a commutative operation's operands): MINA_VERIFY_XFORM found 1 of
 * 61225 Composite calls with t -nan where the game had nan, and MINA_VERIFY_NANBOX (NaNs put into
 * the inputs) two thirds of such calls differing in sign or payload. So with a NaN in an input
 * the game's code itself is run (xf_game: on copies of the transforms in the guest stack, aliasing
 * kept), the same bits by construction. Infinities too: a NaN made of them (inf - inf, 0 * inf) is
 * the default NaN 7fc00000, but one side's GCC may negate it (vmls: d - n * m as d + -(n * m)),
 * the other's not (MINA_VERIFY_NANBOX: ffc00000 / 7fc00000 with an inf put in). Finite inputs
 * make neither (but for an overflow). The check: 10 words a transform (exponent all ones), NEON */
static inline int xf_special(const XForm *x)
{
    const uint32_t *w = (const uint32_t *)x;
    const uint32x4_t m = vdupq_n_u32(0x7fffffffu), inf = vdupq_n_u32(0x7f800000u);
    const uint32x4_t a = vcgeq_u32(vandq_u32(vld1q_u32(w), m), inf);
    const uint32x4_t b = vcgeq_u32(vandq_u32(vld1q_u32(w + 4), m), inf);
    const uint32x2_t c = vcge_u32(vand_u32(vld1_u32(w + 8), vget_low_u32(m)), vget_low_u32(inf));
    const uint32x4_t ab = vorrq_u32(a, b);
    const uint32x2_t r = vorr_u32(vorr_u32(vget_low_u32(ab), vget_high_u32(ab)), c);
    return (vget_lane_u32(r, 0) | vget_lane_u32(r, 1)) != 0;
}
uint64_t g_xf_game_calls;
/* the game's function fn on copies of the transforms (n of them: the output first, then the
 * inputs, each with its register; the same pointer, the same copy) below c's sp, the other
 * registers as given; the output copied back */
static void xf_game(Ctx *c, void (*fn)(Ctx *), XForm *o, const XForm *const *in, const int *reg, int n,
                    const int *oreg, const uint64_t *oval, int no)
{
    Ctx save = *c;
    const uint64_t base = (c->sp - 64 * 8 - 64) & ~15ull;
    uint64_t at[8];
    const void *ptr[8];
    for (int i = 0; i < n; i++) {
        ptr[i] = i ? (const void *)in[i - 1] : (const void *)o;
        at[i] = base + 64 * (uint64_t)i;
        int fresh = 1;
        for (int j = 0; j < i && fresh; j++)
            if (ptr[j] == ptr[i])
                at[i] = at[j], fresh = 0;
        if (fresh)
            memcpy(G(at[i]), ptr[i], sizeof(XForm));
    }
    for (int i = 0; i < n; i++)
        c->x[reg[i]] = at[i];
    for (int i = 0; i < no; i++)
        c->x[oreg[i]] = oval[i];
    c->sp = base;
    fn(c);
    memcpy(o, G(at[0]), sizeof(XForm));
    *c = save;
    g_xf_game_calls++;
}
static void compose_x(Ctx *c, XForm *o, const XForm *a, const XForm *bp, uint64_t f)
{
    if (__builtin_expect(xf_special(a) | xf_special(bp), 0)) {
        static const int reg[] = { 0, 1, 2 }, oreg[] = { 3 };
        const XForm *in[] = { a, bp };
        xf_game(c, f_1e4cdc_orig, o, in, reg, 3, oreg, &f, 1);
        return;
    }
    compose(o, a, bp, f);
}
static void composite(Ctx *c)
{
    compose_x(c, G(c->x[0]), G(c->x[1]), G(c->x[2]), c->x[3]);
}

/* o may be a: b is copied into o first, a is read after (as the game does) */
/* exactly (+0, +0, +0, 1): the product of two of them is one again, bit for
 * bit, and normalizing one changes nothing (n = 1, 1/sqrt(1) = 1) */
static inline int q_identity(const float *q)
{
    uint32_t b[4];
    memcpy(b, q, 16);
    return (b[0] | b[1] | b[2]) == 0 && b[3] == 0x3f800000u;
}
/* rotated by the identity, t gains 2 (±0) per component: no change unless a
 * component is -0 (-0 + +0 is +0) or not finite (0 * inf is NaN) */
static inline int t_plain(const float *t)
{
    uint32_t b[3];
    memcpy(b, t, 12);
    for (int i = 0; i < 3; i++)
        if (b[i] == 0x80000000u || (b[i] & 0x7f800000u) == 0x7f800000u)
            return 0;
    return 1;
}
static void compose(XForm *o, const XForm *a, const XForm *bp, uint64_t f)
{
    /* b into o (b is not read again): straight when apart, through a copy when they overlap */
    if ((uintptr_t)o + sizeof *o <= (uintptr_t)bp || (uintptr_t)bp + sizeof *bp <= (uintptr_t)o) {
        *o = *bp;            /* a struct copy: no library call */
    } else if (o != bp) {
        const XForm b = *bp;
        *o = b;
    }
    int scale_t = 0;
    if (!(f & 0x10)) {
        if (!(f & 0x80)) {
            o->s[0] = a->s[0] * o->s[0];
            o->s[1] = a->s[1] * o->s[1];
            o->s[2] = a->s[2] * o->s[2];
        }
        if ((f & 0x48) == 0)
            scale_t = 1;
    }
    if (scale_t) {
        o->t[0] = a->s[0] * o->t[0];
        o->t[1] = a->s[1] * o->t[1];
        o->t[2] = a->s[2] * o->t[2];
    }
    const int a_id = q_identity(a->q);
    if (!(f & 0x20)) {
        if (!(f & 0x200) && !(a_id && q_identity(o->q))) {
            const float ox = o->q[0], oy = o->q[1], oz = o->q[2], ow = o->q[3];
            const float ax = a->q[0], ay = a->q[1], az = a->q[2], aw = a->q[3];
            const float w = ow * aw - ((ox * ax + oy * ay) + oz * az);
            const float zz = aw * oz + ow * az;
            o->q[0] = (ox * aw + ax * ow) + (oz * ay - oy * az);
            o->q[1] = (oy * aw + ay * ow) + (ox * az - oz * ax);
            o->q[2] = (oy * ax - ox * ay) + zz;
            o->q[3] = w;
        }
        if (!(f & 0x108) && !(a_id && t_plain(o->t))) {
            /* t rotated by a.q: t + 2 (w (u x t) + u x (u x t)) */
            const float ax = a->q[0], ay = a->q[1], az = a->q[2], aw = a->q[3];
            const float tx = o->t[0], ty = o->t[1], tz = o->t[2];
            const float cx = ay * tz - az * ty, cy = az * tx - ax * tz, cz = ax * ty - ay * tx;
            float rx = cx * aw + (ay * cz - az * cy);
            float rz = cz * aw + (ax * cy - ay * cx);
            float ry = cy * aw + (az * cx - ax * cz);
            rx = rx + rx;
            rz = rz + rz;
            ry = ry + ry;
            o->t[0] = tx + rx;
            o->t[1] = ty + ry;
            o->t[2] = tz + rz;
        }
    }
    if (!(f & 0x8)) {
        o->t[0] = a->t[0] + o->t[0];
        o->t[1] = a->t[1] + o->t[1];
        o->t[2] = a->t[2] + o->t[2];
    }
    if (q_identity(o->q))
        return;
    float sq0 = o->q[0] * o->q[0], sq1 = o->q[1] * o->q[1], sq2 = o->q[2] * o->q[2], sq3 = o->q[3] * o->q[3];
    float n = ((sq0 + sq1) + sq2) + sq3;
    if (n != 0.0f) {
        float inv = 1.0f / sqrtf(n);
        o->q[0] *= inv;
        o->q[1] *= inv;
        o->q[2] *= inv;
        o->q[3] *= inv;
    }
}

/* ---- ycCutterAnimComponent::UpdateBounds ------------------------------------------------
 * The frame's box (center x/y, size w/h at +0x30 of the object at this+0x48, if this+0x40
 * and this+0x48 are set), its corners through the 4x4 matrix at this+0x60 (rows of 4
 * floats, y negated, z 0), min/max per axis: center and half extents (6 floats) into
 * the boxes at this+0x80 and, up to the first null, +0x88, +0x90, +0x98. */
static uint64_t ld_ptr(uint64_t a)
{
    uint64_t v;
    memcpy(&v, G(a), 8);
    return v;
}
/* one row's contribution to an axis: lo/hi products, ordered as the game does */
static inline void minmax(float lo, float hi, float *mn, float *mx)
{
#if defined(__arm__) && defined(__thumb2__) && defined(__VFP_FP__) && !defined(__SOFTFP__)
    /* one compare for both (GCC compared twice): gt false when unordered, as hi > lo is */
    float a, b;
    __asm__("vcmpe.f32 %[h], %[l]\n\t"
            "vmrs APSR_nzcv, fpscr\n\t"
            "itete gt\n\t"
            "vmovgt.f32 %[a], %[l]\n\t"
            "vmovle.f32 %[a], %[h]\n\t"
            "vmovgt.f32 %[b], %[h]\n\t"
            "vmovle.f32 %[b], %[l]"
            : [a] "=&t"(a), [b] "=&t"(b)
            : [l] "t"(lo), [h] "t"(hi)
            : "cc");
    *mn = a;
    *mx = b;
#else
    int m = hi > lo;
    *mn = m ? lo : hi;
    *mx = m ? hi : lo;
#endif
}
static void update_bounds(Ctx *c)
{
    GM_BEGIN;
    const uint64_t self = c->x[0];
    const float *m = GP(lp(self + 0x60));
    float box[6];
    uint64_t src = lp(self + 0x40) ? lp(self + 0x48) : 0;
    const float *b = src ? GP(src + 0x30) : NULL;
    float hw = 0, hh = 0;
    if (b) {
        hw = b[2] * 0.5f;
        hh = b[3] * 0.5f;
    }
    if (b && !(hw < 0.0f) && !(hh < 0.0f)) {
        const float cx = b[0], ny = -b[1], hz = 0.0f, zero = 0.0f;
        const float xl = cx - hw, xh = cx + hw, yl = ny - hh, yh = ny + hh, zl = zero - hz, zh = hz + zero;
        float mn[3][3], mx[3][3];          /* [row][axis] */
        const float lo[3] = { xl, yl, zl }, hi[3] = { xh, yh, zh };
        for (int r = 0; r < 2; r++)
            for (int a = 0; a < 3; a++)
                minmax(m[r * 4 + a] * lo[r], m[r * 4 + a] * hi[r], &mn[r][a], &mx[r][a]);
        /* the z row: lo and hi both +0 (0 - 0, 0 + 0), the two products the same bits: min and max
         * that value either way */
        for (int a = 0; a < 3; a++)
            mn[2][a] = mx[2][a] = m[8 + a] * hi[2];
        for (int a = 0; a < 3; a++) {
            const float t = m[12 + a];
            float hi_ = mx[2][a] + (mx[1][a] + (mx[0][a] + t));
            float lo_ = mn[2][a] + (mn[1][a] + (mn[0][a] + t));
            float e = (hi_ - lo_) * 0.5f;
            box[a] = lo_ + e;
            box[3 + a] = e;
        }
    } else {
        for (int a = 0; a < 3; a++) {
            const float t = m[12 + a];
            float e = (t - t) * 0.5f;
            box[a] = t + e;
            box[3 + a] = e;
        }
    }
    put_box(GP(lp(self + 0x80)), box);
    for (int k = 1; k < 4; k++) {
        uint64_t p = lp(self + 0x80 + 8 * k);
        if (!p)
            break;
        put_box(GP(p), box);
    }
}
/* MINA_BOUNDS_STATS=1: ycCutterAnimComponent::UpdateBounds and ycTransform::Composite (the game
 * thread's) by caller (the host return address: a recompiled function or a native, resolved with
 * addr2line on the binary) and the update queue's callback under way: calls and guest instructions
 * per frame, the calls that left their outputs as they were, the calls on an object already done
 * this frame (UpdateBounds), each 120 frames. The worker's (PostUpdate's split) only counted. */
static uint32_t rwt_uq_fn;
static Ctx *volatile g_par_wc;
static int g_bs_on = -1;
typedef struct { uint32_t ra, cb, kind, n, noop, again; uint64_t ins; } BsE;
static BsE bs_tab[1024];
static uint32_t bs_worker[2], bs_frame0, bs_seen_fr;
static uint32_t bs_seen[8192];
static inline int bs_on(void)
{
    if (__builtin_expect(g_bs_on < 0, 0))
        g_bs_on = getenv("MINA_BOUNDS_STATS") != NULL;
    return g_bs_on;
}
static void bs_report(void)
{
    const uint32_t fr = g_frames_mono - bs_frame0;
    if (fr < 120)
        return;
    bs_frame0 = g_frames_mono;
    uint64_t tot[2] = { 0, 0 }, ins[2] = { 0, 0 };
    for (int i = 0; i < 1024; i++)
        if (bs_tab[i].n) {
            tot[bs_tab[i].kind] += bs_tab[i].n;
            ins[bs_tab[i].kind] += bs_tab[i].ins;
        }
    rt_log("[bounds] per frame (%u): UpdateBounds %.1f (%.0f instructions), Composite %.1f (%.0f); the worker's %.1f / %.1f\n", fr,
           (double)tot[0] / fr, (double)ins[0] / fr, (double)tot[1] / fr, (double)ins[1] / fr, (double)bs_worker[0] / fr,
           (double)bs_worker[1] / fr);
    for (int k = 0; k < 30; k++) {
        int best = -1;
        for (int i = 0; i < 1024; i++)
            if (bs_tab[i].n && (best < 0 || bs_tab[i].ins > bs_tab[best].ins))
                best = i;
        if (best < 0)
            break;
        const BsE *e = &bs_tab[best];
        rt_log("[bounds]   %s caller %#x callback 0x1%08x: %.1f calls (%.0f instructions), %.1f left as they were, %.1f again on the object\n",
               e->kind ? "Composite" : "UpdateBounds", e->ra, e->cb - 0x1000000u, (double)e->n / fr, (double)e->ins / fr,
               (double)e->noop / fr, (double)e->again / fr);
        bs_tab[best].n = 0;
    }
    memset(bs_tab, 0, sizeof bs_tab);
    bs_worker[0] = bs_worker[1] = 0;
}
static void bs_note(int kind, uint32_t ra, uint64_t ins, int noop, int again)
{
    const uint32_t cb = rwt_uq_fn;
    uint32_t h = ((ra ^ cb * 31u ^ (uint32_t)kind) * 2654435761u) >> 22;
    for (int i = 0; i < 1024; i++, h = (h + 1) & 1023) {
        BsE *e = &bs_tab[h];
        if (!e->n || (e->ra == ra && e->cb == cb && e->kind == (uint32_t)kind)) {
            e->ra = ra, e->cb = cb, e->kind = (uint32_t)kind;
            e->n++;
            e->ins += ins;
            e->noop += noop;
            e->again += again;
            break;
        }
    }
    bs_report();
}
static void update_bounds(Ctx *c);
static void update_bounds_stats(Ctx *c, const void *ra)
{
    if (c == g_par_wc) {
        __atomic_add_fetch(&bs_worker[0], 1, __ATOMIC_RELAXED);
        update_bounds(c);
        return;
    }
    const uint32_t self = (uint32_t)c->x[0];
    float before[4][6];
    uint32_t outs[4], n = 0;
    for (; n < 4; n++) {
        outs[n] = rt_ld32(G(self + 0x80 + 8 * n));
        if (!outs[n])
            break;
        memcpy(before[n], G(outs[n]), 24);
    }
    if (bs_seen_fr != g_frames_mono) {
        memset(bs_seen, 0, sizeof bs_seen);
        bs_seen_fr = g_frames_mono;
    }
    int again = 0;
    for (uint32_t h = (self >> 3) * 2654435761u >> 19, k = 0; k < 8192; h = (h + 1) & 8191, k++) {
        if (bs_seen[h] == self) {
            again = 1;
            break;
        }
        if (!bs_seen[h]) {
            bs_seen[h] = self;
            break;
        }
    }
    const uint64_t i0 = v3k_icount();
    update_bounds(c);
    const uint64_t ins = v3k_icount() - i0;
    int same = 1;
    for (uint32_t i = 0; i < n; i++)
        same &= !memcmp(before[i], G(outs[i]), 24);
    bs_note(0, (uint32_t)(uintptr_t)ra, ins, same, again);
}
static void composite_stats(Ctx *c, const void *ra)
{
    if (!bs_on() || verify_xform()) {
        if (verify_xform())
            verify_against(c, composite, f_1e4cdc_orig, "ycTransform::Composite", sizeof(XForm));
        else
            composite(c);
        return;
    }
    if (c == g_par_wc) {
        __atomic_add_fetch(&bs_worker[1], 1, __ATOMIC_RELAXED);
        composite(c);
        return;
    }
    uint8_t before[40];
    memcpy(before, G(c->x[0]), 40);
    const uint64_t i0 = v3k_icount();
    composite(c);
    const uint64_t ins = v3k_icount() - i0;
    bs_note(1, (uint32_t)(uintptr_t)ra, ins, !memcmp(before, G(c->x[0]), 40), 0);
}
void f_d3e24_orig(Ctx *c);
void nat__ZN21ycCutterAnimComponent12UpdateBoundsEv(Ctx *c)
{
    THR_AUDIT(c);
    __atomic_add_fetch(&g_bounds, 1, __ATOMIC_RELAXED);     /* (the worker too: the tower's UpdateRenderFrames) */
    if (__builtin_expect(g_bs_on != 0, 0) && bs_on()) {
        update_bounds_stats(c, __builtin_return_address(0));
        return;
    }
    if (verify_xform()) {
        /* the outputs are the boxes the object points at */
        static uint32_t checked, bad;
        uint64_t self = c->x[0];
        uint64_t outs[4] = { 0 };
        float before[4][6], mine[4][6];
        int n = 0;
        for (; n < 4; n++) {
            outs[n] = ld_ptr(self + 0x80 + 8 * n);
            if (!outs[n])
                break;
            memcpy(before[n], G(outs[n]), 24);
        }
        Ctx save = *c;
        update_bounds(c);
        for (int i = 0; i < n; i++) {
            memcpy(mine[i], G(outs[i]), 24);
            memcpy(G(outs[i]), before[i], 24);
        }
        *c = save;
        f_d3e24_orig(c);
        checked++;
        for (int i = 0; i < n; i++)
            if (memcmp(mine[i], G(outs[i]), 24) != 0 && bad++ < 10) {
                const float *g = G(outs[i]);
                rt_log("[verify] UpdateBounds box %d differs: %g %g %g %g %g %g / %g %g %g %g %g %g\n", i, mine[i][0],
                       mine[i][1], mine[i][2], mine[i][3], mine[i][4], mine[i][5], g[0], g[1], g[2], g[3], g[4], g[5]);
                if (xf_diag()) {
                    /* MINA_XFORM_DIAG=1: the bits, the thread, and the native once more from the same boxes */
                    float theirs[4][6], m2[4][6];
                    for (int j = 0; j < n; j++) {
                        memcpy(theirs[j], G(outs[j]), 24);
                        memcpy(G(outs[j]), before[j], 24);
                    }
                    *c = save;
                    update_bounds(c);
                    for (int j = 0; j < n; j++) {
                        memcpy(m2[j], G(outs[j]), 24);
                        memcpy(G(outs[j]), theirs[j], 24);
                    }
                    *c = save;
                    f_d3e24_orig(c);
                    const uint32_t *mb = (const uint32_t *)mine[i], *gb = G(outs[i]), *bb = (const uint32_t *)before[i];
                    rt_log("[xdiag] UB self %#x box %#x thread %s (par worker active %d): before %08x %08x %08x %08x %08x %08x "
                           "native %08x %08x %08x %08x %08x %08x game %08x %08x %08x %08x %08x %08x; the native again %s the "
                           "game's first; the game's again %s its first\n", (unsigned)self, (unsigned)outs[i],
                           c == g_par_wc ? "worker" : "game", g_par_wc != NULL, bb[0], bb[1], bb[2], bb[3], bb[4], bb[5],
                           mb[0], mb[1], mb[2], mb[3], mb[4], mb[5], ((const uint32_t *)theirs[i])[0],
                           ((const uint32_t *)theirs[i])[1], ((const uint32_t *)theirs[i])[2], ((const uint32_t *)theirs[i])[3],
                           ((const uint32_t *)theirs[i])[4], ((const uint32_t *)theirs[i])[5],
                           memcmp(m2[i], theirs[i], 24) ? "differs from" : "equals",
                           memcmp(gb, theirs[i], 24) ? "differs from" : "equals");
                }
            }
        if ((checked & 0xffff) == 0)
            rt_log("[verify] UpdateBounds: %u calls checked, %u differ\n", checked, bad);
        return;
    }
    update_bounds(c);
}

/* ---- IsoAnim::CalcTransform ----------------------------------------------------------------
 * x0 out, x1 the iso parameters P, x2 transform A, x3 transform B, x4 flags,
 * w5/w6 bools. With w5 and P's mode (P+0xc) set, B's z comes from
 * IsoAnim::GetIsoDepth (the game's code) and A's z is dropped before the
 * composite. */
static float iso_depth(uint64_t comp, uint32_t mode, float a, float b, float cc);
void f_87363c_orig(Ctx *c);
/* 1 when done; 0 (o not written) with a NaN or an infinity in A, B, P's floats or the iso depth: then the
 * game's code (calc_transform_x) */
static int calc_transform_p(Ctx *c, XForm *o, uint64_t pa, const XForm *ap, const XForm *bp, uint64_t flags,
                            uint32_t w5, uint32_t w6)
{
    GM_BEGIN;
    const uint32_t mode = w5 ? rt_ld32(GP(pa + 0xc)) : 0;
    if (!mode) {
        if (xf_special(ap) | xf_special(bp))
            return 0;
        compose(o, ap, bp, flags);
        return 1;
    }
    const float *p = GP(pa);
    if (xf_special(ap) | xf_special(bp) | !isfinite(p[0]) | !isfinite(p[1]) | !isfinite(p[2]) | !isfinite(p[4]))
        return 0;
    XForm b = *bp;
    const float bz = b.t[2];
    const float ty = w6 ? b.t[1] : -0.0f;
    /* GetIsoDepth(x0 = P+0x18, x1 = mode, s0 = A.t[1] + P[0] + (B.t[1] or -0), s1 = P[4], s2 = P[2]) */
    const float depth = iso_depth(lp(pa + 0x18), mode, (ap->t[1] + p[0]) + ty, p[4], p[2]);
    if (__builtin_expect(!isfinite(depth), 0))
        return 0;
    b.t[2] = depth - p[1];
    XForm a = *ap;
    const uint32_t pflags = rt_ld32(GP(pa + 0x14));
    const float az = (a.t[2] < 0.0f && (pflags >> 8 & 1)) ? 0.0f : a.t[2];
    a.t[2] = az;
    if (mode == 1) {
        b.t[2] = bz;
        compose(o, &a, &b, flags);
        return 1;
    }
    a.t[2] = 0.0f;
    compose(o, &a, &b, flags);
    if (mode != 8 && !(pflags >> 10 & 1))
        o->t[1] = bz + (az + o->t[1]);
    return 1;
}
static void calc_transform_x(Ctx *c, XForm *o, uint64_t pa, const XForm *ap, const XForm *bp, uint64_t flags,
                             uint32_t w5, uint32_t w6)
{
    if (calc_transform_p(c, o, pa, ap, bp, flags, w5, w6))
        return;
    static const int reg[] = { 0, 2, 3 }, oreg[] = { 1, 4, 5, 6 };
    const XForm *in[] = { ap, bp };
    const uint64_t oval[] = { pa, flags, w5, w6 };
    xf_game(c, f_87363c_orig, o, in, reg, 3, oreg, oval, 4);
}
static void calc_transform(Ctx *c)
{
    calc_transform_x(c, G(c->x[0]), c->x[1], G(c->x[2]), G(c->x[3]), c->x[4], (uint32_t)c->x[5], (uint32_t)c->x[6]);
}
void nat__ZN7IsoAnim13CalcTransformERK11ycTransformS2_ybb(Ctx *c)
{
    THR_AUDIT(c);
    if (verify_xform()) {
        if (nanbox_on()) {
            static NbCount k;
            static const int regs[] = { 0, 2, 3 };
            nanbox_call(c, calc_transform, f_87363c_orig, "IsoAnim::CalcTransform", &k, regs, 3);
        }
        verify_against(c, calc_transform, f_87363c_orig, "IsoAnim::CalcTransform", sizeof(XForm));
        return;
    }
    calc_transform(c);
}

/* ---- GameAnim::RecalcWorldTransform -------------------------------------------------------
 * x0 the GameAnim O, x1 the world transform W. The parent's transform (O+0x200)
 * composed with the local one (O+0x180), the iso transform (IsoAnim::CalcTransform),
 * a virtual hook (O+0x2b8, slot 0x60) that may move it, then the 4x4 matrix
 * (rotation x scale, translation) into up to 4 places and the bounds. Fields
 * O+0x1d0/0x1d8/0x1e0 are only changed for the duration. The locals the hook
 * sees are in a guest stack frame, as in the game. */
static inline float ldf(uint64_t a) { float f; memcpy(&f, G(a), 4); return f; }
static inline void stf(uint64_t a, float f) { memcpy(G(a), &f, 4); }
/* MINA_NO_NATIVES=1: the game's functions made native run recompiled;
 * =a,b,...: only those whose names contain one of the words */
int rt_native_off(const char *name)
{
    const char *v = getenv("MINA_NO_NATIVES");
    int off = 0;
    /* ycAudio::FileManager::LoadEvents / CacheEvents and ycAudio::Decoder::ycOggRead are not
     * speed-ups but part of the lazy banks (libc.c): LoadEvents' and CacheEvents' lazy_fixup moves
     * a bank's Ogg pointers into its window on the card, ycOggRead reads that window (no memory)
     * from the card. Recompiled, the decoders read and wrote past the bank's 1 MiB prefix in the
     * heap (MINA_NO_NATIVES=1: the guest heap corrupted within seconds of the boot, "block has no
     * header", invalid accesses in t_remove) and the window itself (invalid reads in memcpy).
     * They stay native while the banks are lazy (MINA_LAZY_BANKS=0: switchable like the rest). */
    if ((strstr(name, "ycAudio11FileManager") && (strstr(name, "10LoadEvents") || strstr(name, "11CacheEvents"))) ||
        strstr(name, "ycAudio7Decoder9ycOggRead")) {
        const char *lz = getenv("MINA_LAZY_BANKS");
        if (!(lz && *lz == '0'))
            return 0;
    }
    {   /* MINA_KEEP_NATIVES=a,b: those stay native whatever MINA_NO_NATIVES says */
        const char *k = getenv("MINA_KEEP_NATIVES");
        if (k) {
            char *buf = strdup(k), *save = NULL;
            int keep = 0;
            for (char *w = strtok_r(buf, ",", &save); w && !keep; w = strtok_r(NULL, ",", &save))
                keep = strstr(name, w) != NULL;
            free(buf);
            if (keep)
                return 0;
        }
    }
    if (v && strcmp(v, "1") == 0)
        off = 1;
    else if (v) {
        char buf[256];
        snprintf(buf, sizeof buf, "%s", v);
        char *save = NULL;
        for (char *w = strtok_r(buf, ",", &save); w && !off; w = strtok_r(NULL, ",", &save))
            off = strstr(name, w) != NULL;
    }
    if (off)
        rt_log("[natives] %s runs recompiled\n", name);
    return off;
}
void f_9a65c4_orig(Ctx *c);
static Ctx *volatile g_par_wc;     /* par_run's worker's (the game thread: any other) */
Ctx *par_worker_ctx(void) { return g_par_wc; }
/* ---- The object's render position hook (O+0x2b8, slot 0x60), called with x0 the hook, x1 the
 * object, x2 the position, x3 the scale, x4 the angle, x5 a bool out, s0 a shift. The spark tower's,
 * TowerScrollingGameAnimRenderPosModifier::ModifyRenderPos (0x100728850), done here: the sprite's
 * flags (O+0x248 -> +0x160), TowerScrollingBg::GetPerspectiveSkewedPosAndAngle (its native entry,
 * with its own modes) on the hook's tower (+56) with the object, false, the position, the angle, an
 * int and a bool in its frame (sp-0x40 +12, +11) and s0; the bool out; unless flag bit 18, an |int|
 * of 4 or more turns the scale's x round (its sign). Any other hook: the game's.
 * MINA_NO_RWT_HOOK=1: the game's. MINA_VERIFY_RWT_HOOK=1: both from the same locals (all it writes is
 * in the recalculation's frame), compared. */
void nat__ZN16TowerScrollingBg31GetPerspectiveSkewedPosAndAngleEP8GameAnimbP6ycVec3PfPiPbf(Ctx *c);
static void mrp_native(Ctx *c)
{
    GM_BEGIN;
    const uint64_t h = c->x[0], O = c->x[1], pos = c->x[2], scale = c->x[3], ang = c->x[4], bout = c->x[5];
    const float s0 = c->v[0].f[0];
    const uint64_t saved_sp = c->sp, fr = saved_sp - 0x40;
    const uint32_t fl = rt_ld32(GP(lp(O + 0x248) + 352));
    rt_st32(GP(fr + 12), 0);
    c->sp = fr;
    c->x[0] = lp(h + 56);
    c->x[1] = O;
    c->x[2] = 0;
    c->x[3] = pos;
    c->x[4] = ang;
    c->x[5] = fr + 12;
    c->x[6] = fr + 11;
    c->v[0] = vset_f32(s0);
    nat__ZN16TowerScrollingBg31GetPerspectiveSkewedPosAndAngleEP8GameAnimbP6ycVec3PfPiPbf(c);
    c->sp = saved_sp;
    if (bout)
        rt_st8(GP(bout), rt_ld8(GP(fr + 11)));
    if (!(fl >> 18 & 1)) {
        uint32_t n = rt_ld32(GP(fr + 12));
        n = (int32_t)n >= 0 ? n : 0u - n;
        if (n >= 4)
            rt_st32(GP(scale), rt_ld32(GP(scale)) ^ 0x80000000u);
    }
}
static void rwt_hook(Ctx *c, uint64_t h)
{
    GM_BEGIN;
    static int on = -1, ver;
    if (__builtin_expect(on < 0, 0)) {
        ver = getenv("MINA_VERIFY_RWT_HOOK") != NULL;
        on = !getenv("MINA_NO_RWT_HOOK");
        rt_log("[natives] the tower's render position hook: %s\n", !on ? "the game's" : ver ? "native, verified" : "native");
    }
    const uint64_t fn = lp(lp(h) + 0x60);
    if (!on || fn != 0x1728850) {
        if (__builtin_expect(par_audit_on > 0, 0) && c == g_par_wc)
            par_audit_note('h', (uint32_t)fn);
        rt_call(c, fn);
        return;
    }
    if (!ver) {
        mrp_native(c);
        return;
    }
    /* the locals it writes: the transform (position, scale) at x2 - 0x1c, the angle, the bool */
    const uint64_t L = c->x[2] - 0x1c, A = c->x[4], B = c->x[5];
    uint8_t pre[40], preA[4], preB, mine[40], mineA[4], mineB;
    memcpy(pre, GP(L), 40);
    memcpy(preA, GP(A), 4);
    preB = rt_ld8(GP(B));
    const Ctx in = *c;
    mrp_native(c);
    memcpy(mine, GP(L), 40);
    memcpy(mineA, GP(A), 4);
    mineB = rt_ld8(GP(B));
    memcpy(GP(L), pre, 40);
    memcpy(GP(A), preA, 4);
    rt_st8(GP(B), preB);
    *c = in;
    rt_call(c, fn);
    static uint32_t checks[2], bads[2];
    const int thr = c == g_par_wc;
    checks[thr]++;
    if (memcmp(mine, GP(L), 40) || memcmp(mineA, GP(A), 4) || mineB != rt_ld8(GP(B))) {
        if (bads[thr]++ < 20) {
            const uint32_t *m = (const uint32_t *)mine, *g = GP(L);
            rt_log("[verify] tower render position hook differs (thread %d): pos %08x %08x / %08x %08x, scale x %08x / %08x, angle %08x / %08x, bool %u / %u\n",
                   thr, m[7], m[8], g[7], g[8], m[4], g[4], *(uint32_t *)mineA, rt_ld32(GP(A)), mineB, rt_ld8(GP(B)));
        }
    }
    if ((checks[thr] & 0xffff) == 0)
        rt_log("[verify] tower render position hook (thread %d): %u checked, %u differ\n", thr, checks[thr], bads[thr]);
}
/* MINA_TOWER_STATS: GameAnim::RecalcWorldTransform's parts inside the tower's RefreshWorldTransform
 * (calls, then instructions: the start and the parent's compose, calc_transform_x, the render position
 * hook, the matrix and its stores, update_bounds), printed by tower.c */
uint64_t g_rwtseg[6];
extern int g_ts_rwt;
#define RSEG(k) do { if (seg_) { const uint64_t t_ = v3k_icount(); g_rwtseg[k] += t_ - seg0_; seg0_ = t_; } } while (0)
static void rwt_run(Ctx *c)
{
    GM_BEGIN;
    const uint64_t O = c->x[0];
    const int seg_ = g_ts_rwt == 2;
    uint64_t seg0_ = seg_ ? v3k_icount() : 0;
    if (seg_)
        g_rwtseg[0]++;
    if (g_ahead) {
        static const uint16_t at[] = { 0x60, 0x80, 0xa0, 0x180, 0x1a0, 0x1c0, 0x1e0, 0x200, 0x248, 0x268, 0x2b8 };
        for (unsigned k = 0; k < sizeof at / sizeof *at; k++)
            AHEAD(GP(O + at[k]));
    }
    const XForm *W = GP(c->x[1]);
    {
        /* a NaN or an infinity in what the matrix is made of (the world W, the local transform, the
         * parent's world, the depths): the game's code (compose_x's reason; MINA_VERIFY_NANBOX found
         * the matrix's NaNs of the other sign) */
        const uint64_t pr = lp(O + 0x200);
        const float d0 = ldfp(O + 0x1d0), d1 = ldfp(O + 0x1d4), d2 = ldfp(O + 0x1d8), d4 = ldfp(O + 0x1e0);
        int sp_ = xf_special(W) | xf_special(GP(O + 0x180)) | !isfinite(d0) | !isfinite(d1) | !isfinite(d2) |
                  !isfinite(d4);
        if (pr)
            sp_ |= xf_special(GP(pr + 0x78)) | !isfinite(ldfp(pr + 0xc0)) | !isfinite(ldfp(pr + 0xc4));
        if (__builtin_expect(sp_, 0)) {
            g_xf_game_calls++;
            f_9a65c4_orig(c);
            return;
        }
    }
    const uint64_t saved_sp = c->sp;
    const uint64_t sp = saved_sp - 0xf0;
    c->sp = sp;
    XForm *L = GP(sp + 0x8), *Wc = GP(sp + 0x30), *R = GP(sp + 0x60);

    const uint64_t par = lp(O + 0x200);
    if (g_ahead) {         /* where the results go (written after the maths), and what is read of the parent */
        const uint64_t m = lp(O + 0x60), b = lp(O + 0x80);
        AHEAD(GP(m));
        AHEAD(GP(m + 32));
        AHEAD(GP(b));
        if (par) {
            AHEAD(GP(par + 0x78));
            AHEAD(GP(par + 0x98));
            AHEAD(GP(par + 0xbc));
        }
    }
    if (par && !(*(uint8_t *)GP(O + 0x1f8) & 2)) {
        rt_st32(GP(O + 0x1dc), rt_ld32(GP(par + 0xbc)));
        rt_st32(GP(O + 0x1e4), rt_ld32(GP(O + 0x1e4)) | 0x20);
    }
    const float s8 = ldfp(O + 0x1d8);
    uint32_t w22 = rt_ld32(GP(O + 0x1e4));
    float s11 = s8;
    if ((w22 & (1u << 20)) && rt_ld32(GP(O + 0x1dc)) != 4) {
        s11 = -s8;
        stfp(O + 0x1d8, s11);
    }
    const float s9 = ldfp(O + 0x1d0), s10 = ldfp(O + 0x1e0);

    /* the layer: O+0x1e0 (when 0) from the depth of the parent's or own sprite */
    int layer = 0;            /* 0: keep, 1: from x8 below, 2: 1.0 */
    uint64_t x8 = 0;
    if (par) {
        compose_x(c, R, GP(par + 0x78), GP(O + 0x180), lp(O + 0x18));
        const uint32_t f = rt_ld32(GP(O + 0x1f8));
        if (!(f & 1))
            stfp(O + 0x1d0, ldfp(par + 0xc0) + s9);
        if (!(f & 2)) {
            rt_st32(GP(O + 0x1dc), rt_ld32(GP(par + 0xbc)));
            w22 |= 0x20;
            rt_st32(GP(O + 0x1e4), w22);
            stfp(O + 0x1d8, ldfp(par + 0xc4) + s11);
        }
        if (f & 0x20) {
            if (s10 == 0.0f) {
                x8 = lp(O + 0x248);
                layer = x8 && !(*(uint8_t *)GP(O + 0x1f8) & 0x40) ? 1 : 2;
                if (!x8)
                    layer = 3;               /* 1.0 stored as is */
                else if (layer == 2)
                    layer = 3;
            }
        } else {
            x8 = lp(par + 0x50);
            layer = x8 ? 1 : 2;
        }
    } else {
        *R = *(const XForm *)GP(O + 0x180);
        if (s10 == 0.0f) {
            x8 = lp(O + 0x248);
            layer = x8 && !(*(uint8_t *)GP(O + 0x1f8) & 0x40) ? 1 : 3;
        }
    }
    if (layer) {
        float v = 1.0f;
        if (layer == 1) {
            int32_t d = (int32_t)rt_ld32(GP(x8 + 0x15c));
            if (d > 10)
                d -= 10;
            d += 2;
            v = (float)(int32_t)((float)d * 0.5f);
        }
        stfp(O + 0x1e0, layer == 3 ? v : s10 + v);
    }

    *Wc = *W;
    if (*(uint8_t *)GP(O + 0x1cb)) {
        /* whole pixels: floor(t * k0 + 0.5) * k1 */
        const float k0 = ldfp(0x6039f5c), k1 = ldfp(0x6039f58);
        for (int i = 0; i < 2; i++) {
            Wc->t[i] = floorf(Wc->t[i] * k0 + 0.5f) * k1;
            R->t[i] = floorf(R->t[i] * k0 + 0.5f) * k1;
        }
    }
    memcpy(GP(O + 0x274), R->t, 12);
    RSEG(1);
    calc_transform_x(c, L, O + 0x1d0, Wc, R, lp(O + 0x18), w22 >> 4 & 1, w22 >> 2 & 1);
    RSEG(2);
    memcpy(GP(O + 0x25c), L->t, 12);
    stfp(sp + 4, 0.0f);
    float hook = 0.0f;
    const uint64_t h = lp(O + 0x2b8);
    if (h) {
        *(uint8_t *)GP(sp + 3) = 0;
        c->v[0] = vset_f32((rt_ld32(GP(O + 0x1e4)) & 0x1000000) ? -0.8f : 0.0f);
        c->x[0] = h;
        c->x[1] = O;
        c->x[2] = sp + 0x8 + 0x1c;
        c->x[3] = sp + 0x8 + 0x10;
        c->x[4] = sp + 4;
        c->x[5] = sp + 3;
        rwt_hook(c, h);
        if (!(*(uint8_t *)GP(O + 0x1e6) & 0x20)) {
            /* behind the tower (byte set): the first layer forward; in front: every other one back */
            const float layer_now = ldfp(O + 0x1e0);
            if (*(uint8_t *)GP(sp + 3)) {
                if (layer_now == 1.0f)
                    L->t[2] = L->t[2] + 10.0f;
            } else if (layer_now != 1.0f) {
                L->t[2] = L->t[2] + -10.0f;
            }
        }
        hook = ldfp(sp + 4);
    }
    RSEG(3);
    memcpy(GP(O + 0x268), L->t, 12);

    /* rotation (L.q) x scale (L.s), translation (L.t) */
    const float x = L->q[0], y = L->q[1], z = L->q[2], w = L->q[3];
    const float xx = x * x, yy = y * y, zz = z * z, xz = x * z, xy = x * y, yz = y * z, xw = x * w, yw = y * w,
                zw = z * w;
    float m00 = yy + zz; m00 = m00 + m00; m00 = 1.0f - m00;
    float m01 = xy + zw; m01 = m01 + m01;
    float m02 = xz - yw; m02 = m02 + m02;
    float m10 = xy - zw; m10 = m10 + m10;
    float m11 = xx + zz; m11 = m11 + m11; m11 = 1.0f - m11;
    float m12 = yz + xw; m12 = m12 + m12;
    float m20 = xz + yw; m20 = m20 + m20;
    float m21 = yz - xw; m21 = m21 + m21;
    float m22 = xx + yy; m22 = m22 + m22; m22 = 1.0f - m22;
    const float sx = L->s[0], sy = L->s[1], sz = L->s[2];
    const float m[16] = { m00 * sx, m01 * sx, m02 * sx, 0.0f * sx, m10 * sy, m11 * sy, m12 * sy, 0.0f * sy,
                          m20 * sz, m21 * sz, m22 * sz, 0.0f * sz, L->t[0], L->t[1], L->t[2], 1.0f };
    {
        static int st = -1;
        if (st < 0)
            st = getenv("MINA_RECALC_STATS") != NULL;
        if (st) {
            g_recalcs++;
            if (!memcmp(GP(lp(O + 0x60)), m, 64))
                g_recalc_same++;
        }
    }
    stfp(lp(O + 0xa0) + 4, hook);
    for (int k = 1; k < 4; k++) {
        uint64_t p = lp(O + 0xa0 + 8 * k);
        if (!p)
            break;
        stfp(p + 4, hook);
    }
    put_mat(GP(lp(O + 0x60)), m);
    for (int k = 1; k < 4; k++) {
        uint64_t p = lp(O + 0x60 + 8 * k);
        if (!p)
            break;
        put_mat(GP(p), m);
    }
    c->x[0] = O;
    RSEG(4);
    update_bounds(c);
    RSEG(5);
    stfp(O + 0x1e0, s10);
    stfp(O + 0x1d0, s9);
    stfp(O + 0x1d8, s8);
    c->sp = saved_sp;
}
#undef RSEG
/* what it writes: the object, its 4 matrices, the 4 hook floats, the 4 boxes */
typedef struct RwtSnap {
    uint8_t obj[0x300];
    uint64_t mat[4], hk[4], box[4];
    float m[4][16], h[4], b[4][6];
} RwtSnap;
static void rwt_take(uint64_t O, RwtSnap *s)
{
    memcpy(s->obj, G(O), sizeof s->obj);
    for (int k = 0; k < 4; k++) {
        s->mat[k] = ld_ptr(O + 0x60 + 8 * k);
        s->hk[k] = ld_ptr(O + 0xa0 + 8 * k);
        s->box[k] = ld_ptr(O + 0x80 + 8 * k);
        if (s->mat[k]) memcpy(s->m[k], G(s->mat[k]), 64);
        if (s->hk[k]) memcpy(&s->h[k], G(s->hk[k] + 4), 4);
        if (s->box[k]) memcpy(s->b[k], G(s->box[k]), 24);
    }
}
static void rwt_put(uint64_t O, const RwtSnap *s)
{
    /* (the verifies' putting back: noted for Overlap's grid, as the game's stores are) */
    memcpy(G(O), s->obj, sizeof s->obj);
    ovg_note((uint32_t)O, sizeof s->obj);
    for (int k = 0; k < 4; k++) {
        if (s->mat[k]) memcpy(G(s->mat[k]), s->m[k], 64), ovg_note((uint32_t)s->mat[k], 64);
        if (s->hk[k]) memcpy(G(s->hk[k] + 4), &s->h[k], 4), ovg_note((uint32_t)s->hk[k] + 4, 4);
        if (s->box[k]) memcpy(G(s->box[k]), s->b[k], 24), ovg_note((uint32_t)s->box[k], 24);
    }
}
/* ---- RecalcWorldTransform's memo ---------------------------------------------------------------
 * An object with no hook (O+0x2b8) or the tower's (rwt_key) whose every input is what it was at its
 * last run writes what it wrote then: the inputs (the key) are the world W, O's fields read (+0x18, +0x40..0xc0: the source
 * box and the output pointers, the local transform +0x180, +0x1c8..0x200: the iso parameters, the
 * layer, the flags), the parent's (+0x78..0xc8, +0x50), the sprite depth the layer uses, the
 * pixel constants, the source box (+0x48 -> +0x30), and GetIsoDepth's level values in its modes
 * that read them; all read as the run reads them (the same conditions: nothing more). The outputs:
 * +0x1dc, +0x1e4, +0x25c..0x280, the hook floats, the matrix and the box (the same
 * one into each place). A table per thread (the game thread, par_run's worker): an object's output
 * is a function of its key alone, whichever thread ran it last. Off: in the tower climb the inputs
 * change at most calls (23% hits where it is measured), and the key's gathering and comparison cost
 * more than the hits save (Vita3K, the game thread: 11.1-13.5% in this path with it, 9.7% without).
 * MINA_RWT_MEMO=1: on.
 * MINA_VERIFY_RWT_MEMO=1: on a hit the replay, then the run from the same memory, compared. */
enum { RWT_KEY = 464, RWT_SLOTS = 1024 };
typedef struct RwtEnt {
    uint8_t key[RWT_KEY];
    uint32_t f1dc, f1e4;
    float t3[9];
    float m[16], box[6], hook;
} __attribute__((aligned(16))) RwtEnt;
static RwtEnt *rwt_tab[2];
static uint32_t rwt_calls, rwt_hooked, rwt_hits, rwt_tower, rwt_tower_hits;
extern int g_rm_on;
/* 0: not memoized (a hook other than the tower's render position modifier). 1: no hook, 2: the
 * tower's: TowerScrollingGameAnimRenderPosModifier::ModifyRenderPos (0x100728850) reads the sprite's
 * flags (O+0x248 -> +0x160) and calls TowerScrollingBg::GetPerspectiveSkewedPosAndAngle (tower.c's
 * skew) with its tower (h+56), which reads the tower's +2044, +2052, (+16 -> +220) and the object's
 * (+16 -> +228), the position and the angle the run made (from the key), and the band table (constant).
 * (Not while MINA_VERIFY_TOWER_REMAP records the calls.) */
static int rwt_key(uint8_t *gm_, uint64_t O, uint64_t Wa, uint8_t *k)
{
    const uint64_t h = lp(O + 0x2b8);
    uint32_t tw[8] = { 0 };
    if (h) {
        const uint64_t T = lp(h + 56);
        if (lp(lp(h) + 0x60) != 0x1728850 || !T || g_rm_on)
            return 0;
        tw[0] = (uint32_t)h;
        tw[1] = (uint32_t)T;
        tw[2] = (uint32_t)lp(T + 16);
        tw[3] = rt_ld32(GP(tw[2] + 220));
        tw[4] = rt_ld32(GP(T + 2044));
        tw[5] = rt_ld32(GP(T + 2052));
        tw[6] = rt_ld32(GP(lp(O + 16) + 228));
        tw[7] = rt_ld32(GP(lp(O + 0x248) + 0x160));
    }
    vst1q_u8(k + 432, vld1q_u8((const uint8_t *)tw));
    vst1q_u8(k + 448, vld1q_u8((const uint8_t *)(tw + 4)));
    const uint64_t par = lp(O + 0x200);
    uint32_t hdr[8] = { (uint32_t)O, (uint32_t)par, 0, 0, 0, 0, 0, 0 };
    const uint32_t f1f8 = rt_ld32(GP(O + 0x1f8));
    const float s10 = ldfp(O + 0x1e0);
    /* the layer's sprite depth, read when the run reads it */
    uint64_t x8 = 0;
    int layer1 = 0;
    if (par) {
        if (f1f8 & 0x20) {
            if (s10 == 0.0f) {
                x8 = lp(O + 0x248);
                layer1 = x8 && !(f1f8 & 0x40);
            }
        } else {
            x8 = lp(par + 0x50);
            layer1 = x8 != 0;
        }
    } else if (s10 == 0.0f) {
        x8 = lp(O + 0x248);
        layer1 = x8 && !(f1f8 & 0x40);
    }
    hdr[2] = (uint32_t)x8;
    hdr[3] = layer1 ? rt_ld32(GP(x8 + 0x15c)) : 0;
    hdr[4] = rt_ld32(GP(0x6039f5c));
    hdr[5] = rt_ld32(GP(0x6039f58));
    hdr[6] = par ? (uint32_t)lp(par + 0x50) : 0;
    /* NEON copies (memcpy of guest memory, alignment unknown, is a library call here) */
#define KC16(dst, src) vst1q_u8((dst), vld1q_u8((const uint8_t *)(src)))
    KC16(k, hdr);
    KC16(k + 16, hdr + 4);
    {
        const uint8_t *w = GP(Wa);
        KC16(k + 32, w);
        KC16(k + 48, w + 16);
        vst1_u8(k + 64, vld1_u8(w + 32));
    }
    vst1_u8(k + 72, vld1_u8((const uint8_t *)GP(O + 0x18)));
    {
        const uint8_t *o = GP(O + 0x40);
        for (int i = 0; i < 128; i += 16)
            KC16(k + 80 + i, o + i);
    }
    {
        const uint8_t *o = GP(O + 0x180);
        KC16(k + 208, o);
        KC16(k + 224, o + 16);
        vst1_u8(k + 240, vld1_u8(o + 32));
    }
    {
        const uint8_t *o = GP(O + 0x1c8);
        KC16(k + 248, o);
        KC16(k + 264, o + 16);
        KC16(k + 280, o + 32);
        vst1_u8(k + 296, vld1_u8(o + 48));
    }
    const uint8x16_t z = vdupq_n_u8(0);
    if (par) {
        const uint8_t *o = GP(par + 0x78);
        for (int i = 0; i < 80; i += 16)
            KC16(k + 304 + i, o + i);
    } else {
        for (int i = 0; i < 80; i += 16)
            vst1q_u8(k + 304 + i, z);
    }
    vst1q_u8(k + 384, z);
    vst1q_u8(k + 400, z);
    vst1q_u8(k + 416, z);
    if (lp(O + 0x40)) {
        const uint64_t src = lp(O + 0x48);
        if (src)
            KC16(k + 384, GP(src + 0x30));
    }
#undef KC16
    /* GetIsoDepth's level values (its modes 4 and above 11, with O+0x1e4 bit 4) */
    const uint32_t w22 = rt_ld32(GP(O + 0x1e4));
    const uint32_t mode = (par && !(f1f8 & 2)) ? rt_ld32(GP(par + 0xbc)) : rt_ld32(GP(O + 0x1dc));
    if ((w22 >> 4 & 1) && (mode == 4 || mode > 11)) {
        const uint64_t lv = lp(lp(lp(lp(O + 0x1e8) + 0x10) + 0x50) + 0x16c0);
        const uint64_t q = lv + 0x6a88;
        const uint32_t iso[5] = { (uint32_t)lv, rt_ld32(GP(q + 0x58)), rt_ld32(GP(q)), rt_ld32(GP(q + 0x60)),
                                  rt_ld32(GP(lv + 0x138)) };
        memcpy(k + 400, iso, 20);
    }
    return h ? 2 : 1;
}
static inline int rwt_same(const uint8_t *a, const uint8_t *b)
{
    uint8x16_t acc = vdupq_n_u8(0);
    for (int i = 0; i < RWT_KEY; i += 16)
        acc = vorrq_u8(acc, veorq_u8(vld1q_u8(a + i), vld1q_u8(b + i)));
    const uint32x4_t w = vreinterpretq_u32_u8(acc);
    const uint32x2_t r = vorr_u32(vget_low_u32(w), vget_high_u32(w));
    return (vget_lane_u32(r, 0) | vget_lane_u32(r, 1)) == 0;
}
static void rwt_replay(uint8_t *gm_, uint64_t O, const RwtEnt *e)
{
    rt_st32(GP(O + 0x1dc), e->f1dc);
    rt_st32(GP(O + 0x1e4), e->f1e4);
    {   /* +0x25c, +0x268, +0x274: 36 bytes in a row */
        uint8_t *d = GP(O + 0x25c);
        const uint8_t *t = (const uint8_t *)e->t3;
        vst1q_u8(d, vld1q_u8(t));
        vst1q_u8(d + 16, vld1q_u8(t + 16));
        memcpy(d + 32, t + 32, 4);
    }
    stfp(lp(O + 0xa0) + 4, e->hook);
    for (int k = 1; k < 4; k++) {
        uint64_t p = lp(O + 0xa0 + 8 * k);
        if (!p)
            break;
        stfp(p + 4, e->hook);
    }
    put_mat(GP(lp(O + 0x60)), e->m);
    for (int k = 1; k < 4; k++) {
        uint64_t p = lp(O + 0x60 + 8 * k);
        if (!p)
            break;
        put_mat(GP(p), e->m);
    }
    put_box(GP(lp(O + 0x80)), e->box);
    for (int k = 1; k < 4; k++) {
        uint64_t p = lp(O + 0x80 + 8 * k);
        if (!p)
            break;
        put_box(GP(p), e->box);
    }
}
const char *guest_func_at_host(const void *pc);
/* ---- MINA_RWT_REPEAT=1: who recalculates which object how often in a frame ----------------------
 * Each recalculation is counted under its origin: the update queue's callback under way (its guest
 * address: 0x1b66874 is World::UpdateSpawnManager, 0x19a7b04 GameAnim::PostUpdate; the game's
 * address is that + 0xff000000) and the host return address into the code that called
 * ycEntity::RefreshWorldTransform or GameAnim::RecalcWorldTransform (resolve it with the ELF's
 * symbols; tail calls skip frames), or a native's tag. An object recalculated again in the same frame (Game::Update to the next) is a
 * repeat: its memory (the object, its matrices, hook floats and boxes) is photographed before and
 * after that run; the same bytes after is a no-op (the call changed nothing). Logged every 100
 * frames: calls, objects and repeats a frame, by origin, and the pairs (the earlier call's origin ->
 * the repeat's). Counts are the game thread's: run with MINA_NO_PU_PAR=1 (else the worker's
 * recalculations are not counted). */
const char *g_rwt_tag;            /* set around a native's call of RefreshWorldTransform */
static int rwt_rep_on = -1;
static const void *rwt_org_ra;    /* the origin of the recalculations under way */
static const char *rwt_org_tag;
static int rwt_in_refresh;
enum { RWT_ORGS = 64, RWT_SEEN = 8192 };
typedef struct { const void *ra; const char *tag; uint32_t uq, calls, rep, noop; } RwtOrg;
static uint32_t rwt_uq_fn;        /* the update queue's callback under way (its guest address), or 0 */
static RwtOrg rwt_org[RWT_ORGS];
static int rwt_norg;
static uint32_t rwt_pair[RWT_ORGS][RWT_ORGS], rwt_pair_noop[RWT_ORGS][RWT_ORGS];
typedef struct { uint32_t O, stamp; uint8_t org, n; } RwtSeen;
static RwtSeen rwt_seen[RWT_SEEN];
static uint32_t rwt_frame0, rwt_fixed0, rwt_n, rwt_objs, rwt_rep, rwt_noop, rwt_max;
static int rwt_org_of(const void *ra, const char *tag)
{
    const uint32_t uq = rwt_uq_fn;
    for (int i = 0; i < rwt_norg; i++)
        if (rwt_org[i].ra == ra && rwt_org[i].tag == tag && rwt_org[i].uq == uq)
            return i;
    if (rwt_norg == RWT_ORGS)
        return RWT_ORGS - 1;
    rwt_org[rwt_norg].ra = ra;
    rwt_org[rwt_norg].tag = tag;
    rwt_org[rwt_norg].uq = uq;
    return rwt_norg++;
}
static const char *rwt_org_name(int i)
{
    /* the update queue's callback (a guest address), then the tag or the host return address (resolve
     * with the ELF's symbols; tail calls skip frames: the nearest caller that is not one) */
    static char buf[4][160];
    static int k;
    char *o = buf[k++ & 3];
    if (rwt_org[i].tag)
        snprintf(o, sizeof buf[0], "uq %#x, %s", rwt_org[i].uq, rwt_org[i].tag);
    else
        snprintf(o, sizeof buf[0], "uq %#x, ra %p", rwt_org[i].uq, rwt_org[i].ra);
    return o;
}
static void rwt_rep_log(void)
{
    const uint32_t fr = g_frames_mono - rwt_frame0, fx = g_fixed_mono - rwt_fixed0;
    rt_log("[rwt-rep] %u frames (%u fixed updates): %.1f recalculations a frame, %.1f objects, %.1f repeats "
           "(%.1f of them no-ops), at most %u of one object in a frame\n",
           fr, fx, (double)rwt_n / fr, (double)rwt_objs / fr, (double)rwt_rep / fr, (double)rwt_noop / fr, rwt_max);
    for (int k = 0; k < 12; k++) {
        int best = -1;
        for (int i = 0; i < rwt_norg; i++)
            if (rwt_org[i].calls && (best < 0 || rwt_org[i].calls > rwt_org[best].calls))
                best = i;
        if (best < 0)
            break;
        rt_log("[rwt-rep]   %7.1f a frame, repeats %6.1f (no-ops %6.1f): %s\n", (double)rwt_org[best].calls / fr,
               (double)rwt_org[best].rep / fr, (double)rwt_org[best].noop / fr, rwt_org_name(best));
        rwt_org[best].calls = rwt_org[best].rep = rwt_org[best].noop = 0;
    }
    for (int k = 0; k < 10; k++) {
        int bi = -1, bj = -1;
        for (int i = 0; i < rwt_norg; i++)
            for (int j = 0; j < rwt_norg; j++)
                if (rwt_pair[i][j] && (bi < 0 || rwt_pair[i][j] > rwt_pair[bi][bj])) {
                    bi = i;
                    bj = j;
                }
        if (bi < 0)
            break;
        rt_log("[rwt-rep]   pair %6.1f a frame (no-ops %6.1f): %s -> %s\n", (double)rwt_pair[bi][bj] / fr,
               (double)rwt_pair_noop[bi][bj] / fr, rwt_org_name(bi), rwt_org_name(bj));
        rwt_pair[bi][bj] = rwt_pair_noop[bi][bj] = 0;
    }
    memset(rwt_pair, 0, sizeof rwt_pair);
    memset(rwt_pair_noop, 0, sizeof rwt_pair_noop);
    rwt_n = rwt_objs = rwt_rep = rwt_noop = rwt_max = 0;
    rwt_frame0 = g_frames_mono;
    rwt_fixed0 = g_fixed_mono;
}
static void rwt_run_counted(Ctx *c)
{
    const uint32_t O = (uint32_t)c->x[0], stamp = g_frames_mono + 1;   /* (0: an empty slot) */
    if (g_frames_mono - rwt_frame0 >= 100 && rwt_n)
        rwt_rep_log();
    const int org = rwt_org_of(rwt_org_ra, rwt_org_tag);
    rwt_n++;
    rwt_org[org].calls++;
    uint32_t h = (O >> 4) * 2654435761u >> 19;
    RwtSeen *e;
    for (;; h = (h + 1) & (RWT_SEEN - 1)) {
        e = &rwt_seen[h];
        if (e->stamp != stamp || e->O == O)
            break;
    }
    if (e->stamp != stamp || e->O != O) {
        e->O = O;
        e->stamp = stamp;
        e->org = (uint8_t)org;
        e->n = 1;
        rwt_objs++;
        rwt_run(c);
        return;
    }
    static RwtSnap before, after;
    memset(&before, 0, sizeof before);
    memset(&after, 0, sizeof after);
    rwt_take(O, &before);
    rwt_run(c);
    rwt_take(O, &after);
    const int noop = memcmp(&before, &after, sizeof before) == 0;
    rwt_rep++;
    rwt_noop += noop;
    rwt_org[org].rep++;
    rwt_org[org].noop += noop;
    rwt_pair[e->org][org]++;
    rwt_pair_noop[e->org][org] += noop;
    e->org = (uint8_t)org;
    if (e->n < 255)
        e->n++;
    if (e->n > rwt_max)
        rwt_max = e->n;
}
static inline int rwt_rep_enabled(void)
{
    if (__builtin_expect(rwt_rep_on < 0, 0)) {
        rwt_rep_on = getenv("MINA_RWT_REPEAT") != NULL;
        if (rwt_rep_on)
            rt_log("[rwt-rep] counting the recalculations (MINA_RWT_REPEAT)\n");
    }
    return rwt_rep_on;
}
static void recalc_world_transform(Ctx *c)
{
    CALLS(0);
    if (__builtin_expect(rwt_rep_enabled(), 0) && c != g_par_wc) {
        rwt_run_counted(c);
        return;
    }
    static int on = -1, ver;
    if (__builtin_expect(on < 0, 0)) {
        ver = getenv("MINA_VERIFY_RWT_MEMO") != NULL;
        on = (getenv("MINA_RWT_MEMO") || ver) && !verify_xform();
        if (on) {
            for (int t = 0; t < 2; t++) {
                rwt_tab[t] = aligned_alloc(64, sizeof(RwtEnt) * RWT_SLOTS);
                memset(rwt_tab[t], 0, sizeof(RwtEnt) * RWT_SLOTS);   /* (key O 0: never an object) */
            }
            rt_log("[natives] RecalcWorldTransform memo on%s\n", ver ? " (verified)" : "");
        }
    }
    if (!on) {
        rwt_run(c);
        return;
    }
    GM_BEGIN;
    const uint64_t O = c->x[0];
    uint8_t key[RWT_KEY] __attribute__((aligned(16)));
    rwt_calls++;
    const int kind = rwt_key(gm_, O, c->x[1], key);
    if (!kind) {
        rwt_hooked++;
        rwt_run(c);
        goto stats;
    }
    rwt_tower += kind == 2;
    {
        const int thr = c == g_par_wc;
        RwtEnt *e = &rwt_tab[thr][((uint32_t)O >> 4) * 2654435761u >> 22];
        if (rwt_same(key, e->key)) {
            rwt_hits++;
            rwt_tower_hits += kind == 2;
            if (ver) {
                /* each thread its own (the worker verifies at the same time) */
                static RwtSnap snaps[2][3];
                static uint32_t checks[2], bads[2];
                RwtSnap *const sn = snaps[thr];
#define before sn[0]
#define mine sn[1]
#define theirs sn[2]
#define checked checks[thr]
#define bad bads[thr]
                memset(&mine, 0, sizeof mine);
                memset(&theirs, 0, sizeof theirs);
                rwt_take(O, &before);
                rwt_replay(gm_, O, e);
                rwt_take(O, &mine);
                rwt_put(O, &before);
                rwt_run(c);
                rwt_take(O, &theirs);
                checked++;
                if (memcmp(&mine, &theirs, sizeof mine) != 0) {
                    if (bad++ < 20) {
                        const uint8_t *a = (const uint8_t *)&mine, *b = (const uint8_t *)&theirs;
                        size_t i = 0;
                        while (a[i] == b[i]) i++;
                        uint32_t wa, wb;
                        memcpy(&wa, a + (i & ~3u), 4);
                        memcpy(&wb, b + (i & ~3u), 4);
                        rt_log("[verify] RWT memo (thread %d) differs at snapshot byte %#x (mat at %#x, hooks %#x, boxes %#x): %08x, the run's %08x; class %#x\n",
                               thr, (unsigned)i, (unsigned)offsetof(RwtSnap, m), (unsigned)offsetof(RwtSnap, h),
                               (unsigned)offsetof(RwtSnap, b), wa, wb, rt_ld32(G(O)));
                    }
                }
                if ((checked & 0xfff) == 0)
                    rt_log("[verify] RWT memo (thread %d): %u hits checked, %u differ\n", thr, checked, bad);
#undef before
#undef mine
#undef theirs
#undef checked
#undef bad
                goto stats;
            }
            rwt_replay(gm_, O, e);
            goto stats;
        }
        rwt_run(c);
        for (int i = 0; i < RWT_KEY; i += 16)
            vst1q_u8(e->key + i, vld1q_u8(key + i));
        e->f1dc = rt_ld32(GP(O + 0x1dc));
        e->f1e4 = rt_ld32(GP(O + 0x1e4));
        {
            const uint8_t *t = GP(O + 0x25c);
            uint8_t *d = (uint8_t *)e->t3;
            vst1q_u8(d, vld1q_u8(t));
            vst1q_u8(d + 16, vld1q_u8(t + 16));
            memcpy(d + 32, t + 32, 4);
        }
        {
            const float *m = GP(lp(O + 0x60));
            for (int i = 0; i < 16; i += 4)
                vst1q_f32(e->m + i, vld1q_f32(m + i));
            const float *b = GP(lp(O + 0x80));
            vst1q_f32(e->box, vld1q_f32(b));
            vst1_f32(e->box + 4, vld1_f32(b + 4));
            e->hook = ldfp(lp(O + 0xa0) + 4);
        }
    }
stats:
    if ((rwt_calls & 0x3fff) == 0)
        rt_log("[rwt] %u calls: %u not memoized (another hook), %u memo hits; the tower's hook %u, hits %u\n", rwt_calls,
               rwt_hooked, rwt_hits, rwt_tower, rwt_tower_hits);
}
static int arm_defer(Ctx *c);
static void nat_recalc(Ctx *c);
static void nat_recalc_entry(Ctx *c);
extern int g_sp_in;               /* (MINA_SPAWN_STATS: inside the spawn manager's Spawn or Kill) */
static uint32_t spx_shadow_rwt, spx_in_shadow;   /* (MINA_SPAWN_STATS: in ShadowComponent's constructor) */
/* (MINA_SPAWN_STATS) RecalcWorldTransforms: all, with UpdateSpawnManager's callback marked, inside its native */
static uint32_t spx_rwt_all, spx_rwt_uq, spx_rwt_spm, spx_in_spm;
static int g_sp_stats = -1;       /* MINA_SPAWN_STATS (read at the spawn manager's first call) */
void spx_note(int k, uint64_t t0);
void nat__ZN8GameAnim20RecalcWorldTransformERK11ycTransformS2_(Ctx *c)
{
    THR_AUDIT(c);
    if (__builtin_expect(spx_in_shadow, 0))
        spx_shadow_rwt++;
    if (__builtin_expect(g_sp_stats > 0, 0)) {
        spx_rwt_all++;
        spx_rwt_uq += rwt_uq_fn == 0x1b66874;
        spx_rwt_spm += spx_in_spm != 0;
    }
    if (__builtin_expect(g_sp_in, 0)) {
        const uint64_t t = now_us();
        nat_recalc_entry(c);
        spx_note(2, t);
        return;
    }
    nat_recalc_entry(c);
}
static void nat_recalc_entry(Ctx *c)
{
    if (__builtin_expect(rwt_rep_on > 0, 0) && !rwt_in_refresh && c != g_par_wc) {
        const void *ra = rwt_org_ra;
        const char *tag = rwt_org_tag;
        rwt_org_ra = __builtin_return_address(0);
        rwt_org_tag = NULL;
        nat_recalc(c);
        rwt_org_ra = ra;
        rwt_org_tag = tag;
        return;
    }
    nat_recalc(c);
}
/* MINA_VERIFY_XFORM: the native and the game's code on the object (its snapshot put back between);
 * restore: the snapshot from before put back after (the injected NaNs' runs) */
static void rwt_cmp(Ctx *c, uint32_t *checked, uint32_t *bad, const char *what, int restore)
{
    static RwtSnap *sns[THR_SLOTS];     /* (each thread its own, on the heap: xf_thr's note) */
    RwtSnap **const snp = &sns[thr_slot(c)];
    if (!*snp)
        *snp = malloc(3 * sizeof **snp);
    RwtSnap *const sn = *snp;
#define before sn[0]
#define mine sn[1]
#define theirs sn[2]
    const uint64_t O = c->x[0];
    /* (no matrix, hook or box: not the last object's) */
    memset(&mine, 0, sizeof mine);
    memset(&theirs, 0, sizeof theirs);
    rwt_take(O, &before);
    Ctx save = *c;
    recalc_world_transform(c);
    rwt_take(O, &mine);
    rwt_put(O, &before);
    *c = save;
    f_9a65c4_orig(c);
    rwt_take(O, &theirs);
    (*checked)++;
    if (memcmp(&mine, &theirs, sizeof mine) != 0 && (*bad)++ < 10) {
        const uint8_t *a = (const uint8_t *)&mine, *b = (const uint8_t *)&theirs;
        size_t i = 0;
        while (a[i] == b[i]) i++;
        uint32_t wa, wb;
        memcpy(&wa, a + (i & ~3u), 4);
        memcpy(&wb, b + (i & ~3u), 4);
        rt_log("[verify] RecalcWorldTransform%s differs at snapshot byte %#x of %#x (mat at %#x, hooks %#x, boxes %#x): %08x, the game's %08x; its class %#x\n",
               what, (unsigned)i, (unsigned)sizeof mine, (unsigned)offsetof(RwtSnap, m), (unsigned)offsetof(RwtSnap, h),
               (unsigned)offsetof(RwtSnap, b), wa, wb, rt_ld32(G(O)));
        if (xf_diag()) {
            /* MINA_XFORM_DIAG=1: which thread, and the native once more from the same snapshot */
            RwtSnap b2, m2, t2;
            memset(&m2, 0, sizeof m2);
            memset(&t2, 0, sizeof t2);
            memcpy(&b2, &before, sizeof b2);
            memcpy(&t2, &theirs, sizeof t2);
            rwt_put(O, &b2);
            *c = save;
            recalc_world_transform(c);
            rwt_take(O, &m2);
            rwt_put(O, &t2);
            *c = save;
            rt_log("[xdiag] RWT O %#x thread %s (par worker active %d); the native again: %s the game's; the first native's "
                   "snapshot %s the second's\n", (unsigned)O, c == g_par_wc ? "worker" : "game", g_par_wc != NULL,
                   memcmp(&m2, &t2, sizeof m2) ? "differs from" : "equals", memcmp(&m2, &mine, sizeof m2) ? "differs from" : "equals");
        }
    }
    if ((*checked & (restore ? 0x3ffu : 0xffffu)) == 0)
        rt_log("[verify] RecalcWorldTransform%s: %u calls checked, %u differ\n", what, *checked, *bad);
    if (restore)
        rwt_put(O, &before);
#undef before
#undef mine
#undef theirs
}
static void nat_recalc(Ctx *c)
{
    if (c == g_par_wc)
        recalcs_worker++;
    else
        recalcs_total++;
    if (arm_defer(c))
        return;
    if (verify_xform()) {
        static uint32_t checked, bad;
        if (nanbox_on()) {
            /* MINA_VERIFY_NANBOX: every 8th call made again first on copies of its two transforms
             * (x1, x2: in the guest stack) with a NaN or an infinity in one value, or two, the
             * object put back after */
            static uint32_t nb_calls, nb_checked, nb_bad;
            if ((nb_calls++ & 7) == 0) {
                static const uint32_t val[] = { 0xffc00000u, 0x7fc00000u, 0xffc12345u, 0x7fc00abcu, 0xff800001u,
                                                0x7f800000u, 0xff800000u };
                const uint64_t x1 = c->x[1], x2 = c->x[2], sp = c->sp;
                const uint64_t base = (sp - 256) & ~15ull;
                memcpy(G(base), G(x1), sizeof(XForm));
                memcpy(G(base + 64), x2 == x1 ? G(x1) : G(x2), sizeof(XForm));
                const uint32_t t = nb_checked;
                ((uint32_t *)G(base + 64 * (t & 1)))[(t / 2) % 10] = val[(t / 20) % 7];
                if (t % 3 == 0)
                    ((uint32_t *)G(base + 64 * ((t / 3) & 1)))[(t / 5 + 3) % 10] = val[(t / 20 + 3) % 7];
                c->x[1] = base;
                c->x[2] = x2 == x1 ? base : base + 64;
                c->sp = base;
                rwt_cmp(c, &nb_checked, &nb_bad, " with a NaN put in", 1);
                c->x[1] = x1;
                c->x[2] = x2;
                c->sp = sp;
            }
        }
        rwt_cmp(c, &checked, &bad, "", 0);
        return;
    }
    recalc_world_transform(c);
}

/* ---- ycEntity::RefreshWorldTransform ---------------------------------------------------------
 * The entity's world transform (E+0xc0): its local one (E+0x80) as is, or (flag
 * bit 0 of E+0x18) composed under its frame: a provider object (E+0x60, virtual
 * slot 0, returns a transform), else the parent's world (E+0x10), else identity.
 * Then each active component of the pages at E+0x38 gets RecalcWorldTransform
 * (virtual slot 0x48) with the new and the previous world. */
void f_1cb43c_orig(Ctx *c);
/* MINA_CALLERS=n: every n calls of a counted native, the recompiled
 * functions that called it (by the host return address), most frequent first */
const char *guest_func_at_host(const void *pc);
typedef struct CallerHist { const char *what; uint32_t n, every, count[64]; const void *ra[64]; } CallerHist;
static void caller_count_(CallerHist *h, const void *ra);
/* off (no MINA_CALLERS): one test, no call */
static inline __attribute__((always_inline)) void caller_count(CallerHist *h, const void *ra)
{
    if (__builtin_expect(h->every == ~0u, 1))
        return;
    caller_count_(h, ra);
}
static void caller_count_(CallerHist *h, const void *ra)
{
    if (!h->every) {
        const char *v = getenv("MINA_CALLERS");
        h->every = v && atoi(v) > 0 ? (uint32_t)atoi(v) : ~0u;
    }
    if (h->every == ~0u)
        return;
    uint32_t i;
    for (i = 0; i < 64 && h->ra[i] && h->ra[i] != ra; i++)
        ;
    if (i < 64) {
        h->ra[i] = ra;
        h->count[i]++;
    }
    if (++h->n % h->every)
        return;
    rt_log("[callers] %s, %u calls:\n", h->what, h->every);
    for (int k = 0; k < 10; k++) {
        uint32_t best = 0;
        for (i = 1; i < 64; i++)
            if (h->count[i] > h->count[best])
                best = i;
        if (!h->count[best])
            break;
        rt_log("[callers]   %6u  %s\n", h->count[best], guest_func_at_host(h->ra[best]));
        h->count[best] = 0;
    }
    memset(h->ra, 0, sizeof h->ra);
    memset(h->count, 0, sizeof h->count);
}

void nat__ZN8GameAnim20RecalcWorldTransformERK11ycTransformS2_(Ctx *c);
static int native_off_rwt;        /* MINA_NO_NATIVES covers GameAnim::RecalcWorldTransform: through its entry */
int g_ts_rwt;                  /* (tower.c's MINA_TOWER_STATS: inside the tower's RefreshWorldTransform) */
void ts_comp_note(uint32_t fn, uint64_t ins);
static void refresh_world_transform(Ctx *c)
{
    if (__builtin_expect(par_audit_on < 0, 0))
        par_audit_on = getenv("MINA_PAR_AUDIT") != NULL;
    GM_BEGIN;
    const int ts = g_ts_rwt == 1;
    if (ts)
        g_ts_rwt = 2;          /* (the nested ones are in their component's count) */
    {
        static int init;
        if (!init) {
            init = 1;
            int rt_native_off(const char *name);
            native_off_rwt = rt_native_off("__ZN8GameAnim20RecalcWorldTransformERK11ycTransformS2_");
        }
    }
    const uint64_t E = c->x[0];
    const uint64_t saved_sp = c->sp, sp = saved_sp - 0xb0;
    c->sp = sp;
    XForm *world = GP(E + 0xc0);
    XForm *P = GP(sp), *prev = GP(sp + 0x50);
    *prev = *world;
    uint64_t flags = lp(E + 0x18);
    if (!(flags & 1)) {
        *world = *(const XForm *)GP(E + 0x80);
    } else {
        const uint64_t prov = lp(E + 0x60);
        if (prov) {
            static const GuestFunc *ic;
            c->x[0] = prov;
            c->x[8] = sp;                        /* the transform comes back at sp */
            if (__builtin_expect(par_audit_on, 0) && c == g_par_wc)
                par_audit_note('p', (uint32_t)lp(lp(prov)));
            RT_CALL_IC(c, lp(lp(prov)), ic);
            flags = lp(E + 0x18);
        } else {
            const uint64_t parent = lp(E + 0x10);
            if (parent) {
                *P = *(const XForm *)GP(parent + 0xc0);
            } else {
                memcpy(P, GP(0x1d48610), 16);       /* identity: the game's constants */
                memcpy((uint8_t *)P + 16, GP(0x1d486d0), 16);
                memset((uint8_t *)P + 32, 0, 8);
            }
        }
        XForm r;
        compose_x(c, &r, P, GP(E + 0x80), flags);
        *world = r;
    }
    if (ts) {   /* (MINA_TOWER_STATS) the world transform: unchanged, only its translation, more */
        extern uint64_t g_ts_wt[3];
        g_ts_wt[!memcmp(world, prev, sizeof *world) ? 0 : !memcmp(world, prev, 28) ? 1 : 2]++;
    }
    {   /* MINA_CALLERS: how the world transform changed */
        static uint32_t n, same, tonly, other;
        static int on = -1;
        if (on < 0)
            on = getenv("MINA_CALLERS") != NULL;
        if (on) {
            if (!memcmp(world, prev, sizeof *world))
                same++;
            else if (!memcmp(world, prev, 28))
                tonly++;
            else
                other++;
            if (++n % 20000 == 0) {
                rt_log("[callers] world transform: %u unchanged, %u only moved, %u rotated/scaled\n", same, tonly, other);
                same = tonly = other = 0;
            }
        }
    }
    for (uint64_t page = lp(E + 0x38); page; page = lp(page + 0x8)) {
        for (uint32_t i = 0; i < lp(page + 0x10); i++) {
            const uint64_t comp = lp(page + 0x18 + 8 * (uint64_t)i);
            if (g_rwt_pld && i + 1 < lp(page + 0x10)) {
                /* (MINA_RWT_PLD) the next component: its vtable and flags, GameAnim's first lines */
                const uint8_t *nx = GP(lp(page + 0x18 + 8 * (uint64_t)(i + 1)));
                static const uint16_t at[] = { 0x0, 0x18, 0x60, 0x80, 0xa0, 0x180, 0x1a0, 0x1c0, 0x1e0, 0x200, 0x248, 0x268, 0x2b8 };
                for (unsigned k = 0; k < sizeof at / sizeof *at; k++)
                    AHEAD(nx + at[k]);
            }
            const uint64_t f = lp(comp + 0x18);
            if (!(f & 1) || (f & 0x3000) == 0x1000)
                continue;
            static const GuestFunc *ic;
            {   /* MINA_CALLERS: which components' RecalcWorldTransform run */
                static CallerHist h = { "component RecalcWorldTransform" };
                static int on = -1;
                if (on < 0)
                    on = getenv("MINA_CALLERS") != NULL;
                if (on) {
                    GuestFn cpu_lookup(uint32_t a);
                    caller_count(&h, (const void *)cpu_lookup((uint32_t)lp(lp(comp) + 0x48)));
                }
            }
            const uint64_t fn = lp(lp(comp) + 0x48);
            if (fn == 0x109eb48)              /* ycComponent::RecalcWorldTransform: an empty function */
                continue;
            c->x[0] = comp;
            c->x[1] = E + 0xc0;
            c->x[2] = sp + 0x50;
            const uint64_t i0 = ts ? v3k_icount() : 0;
            if (fn == 0x19a65c4 && !native_off_rwt)   /* GameAnim::RecalcWorldTransform: the native, directly */
                nat__ZN8GameAnim20RecalcWorldTransformERK11ycTransformS2_(c);
            else
            {
                if (__builtin_expect(par_audit_on, 0) && c == g_par_wc)
                    par_audit_note('c', (uint32_t)fn);
                RT_CALL_IC(c, fn, ic);
            }
            if (ts)
                ts_comp_note((uint32_t)fn, v3k_icount() - i0);
        }
    }
    c->sp = saved_sp;
    if (ts)
        g_ts_rwt = 1;
}
extern uint64_t g_zone_us[8];
static inline int zones_on(void);
extern int g_rm_on;
void rm_trace_rwt(uint32_t x0);
void nat__ZN8ycEntity21RefreshWorldTransformEb(Ctx *c)
{
    THR_AUDIT(c);
    if (__builtin_expect(g_rm_on, 0))     /* (MINA_VERIFY_TOWER_REMAP: tower.c) */
        rm_trace_rwt((uint32_t)c->x[0]);
    static CallerHist h = { "ycEntity::RefreshWorldTransform" };
    caller_count(&h, __builtin_return_address(0));
    if (__builtin_expect(rwt_rep_on > 0, 0) && c != g_par_wc) {
        const void *ra = rwt_org_ra;
        const char *tag = rwt_org_tag;
        const int in = rwt_in_refresh;
        rwt_org_ra = g_rwt_tag ? NULL : __builtin_return_address(0);
        rwt_org_tag = g_rwt_tag;
        rwt_in_refresh = 1;
        refresh_world_transform(c);
        rwt_org_ra = ra;
        rwt_org_tag = tag;
        rwt_in_refresh = in;
        return;
    }
    static int depth;
    if (depth || !zones_on()) {
        refresh_world_transform(c);
        return;
    }
    depth = 1;
    const uint64_t t = now_us();
    refresh_world_transform(c);
    g_zone_us[6] += now_us() - t;
    depth = 0;
}

/* ---- IsoAnim::GetIsoDepth --------------------------------------------------------------------
 * x0 component, w1 mode, s0 a, s1 b, s2 c: a depth (s0). Fixed per mode, or
 * from the camera's position against the level's (mode 4 and above 11). */
static inline float hexf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
void f_873480_orig(Ctx *c);
static float iso_depth(uint64_t comp, uint32_t mode, float a, float b, float cc)
{
    GM_BEGIN;
    float s3 = (cc + 10.0f) / 20.0f;
    s3 = fmin_f32(s3, 1.0f);
    s3 = fmax_f32(s3, 0.0f);
    float s0, s2;
    switch (mode) {
    case 0: case 1:
        return cc;
    case 2:
        return -cc;
    case 3:
        s0 = s3 * hexf(0x3eccccc0); s2 = 8.5f; break;
    case 5: case 8:
        s0 = s3 * hexf(0x3e4cccd0); s2 = 3.0f; break;
    case 6: case 9:
        s0 = s3 * hexf(0x3e0f5c30); s2 = hexf(0x40566666); break;
    case 7: case 10:
        s0 = s3 * hexf(0x3db85200); s2 = hexf(0x40333333); break;
    case 11:
        s0 = s3 * hexf(0x3db851e8); s2 = hexf(0x3f4ccccd); break;
    default: {
        const uint64_t lv = lp(lp(lp(comp + 0x10) + 0x50) + 0x16c0);
        const uint64_t q = lv + 0x6a88;
        const uint32_t k = rt_ld32(GP(q + 0x58));
        const uint64_t p = (k != 3 && k != 0) ? q + 0x60 : q;
        const float cam = ldfp(lv + 0x138);
        const float lo = cam + ldfp(p);
        float span = (ldfp(p) - cam) - lo;
        float d = a - lo;
        float m = span > 0.0f ? span : -span;
        m = fmaxnm_f32(m, hexf(0x322bcc77));
        m = span >= 0.0f ? m : -m;
        d = d / m;
        d = fmin_f32(d, 1.0f);
        d = fmax_f32(d, 0.0f);
        d = d * hexf(0x467ffc00);
        d = floorf(d);
        d = s3 + d;
        d = d * hexf(0x38800000);
        s0 = d * hexf(0x40999999);
        s2 = hexf(0x40666666);
        break;
    }
    }
    s0 = s0 + s2;
    const float b1 = b < 0.0f ? b : b + -1.0f;
    s0 = b1 * 10.0f + s0;
    return -s0;
}
static void get_iso_depth(Ctx *c)
{
    c->v[0] = vset_f32(iso_depth(c->x[0], (uint32_t)c->x[1], c->v[0].f[0], c->v[1].f[0], c->v[2].f[0]));
}
void nat__ZN7IsoAnim11GetIsoDepthEP11ycComponentRK6ycVec3fif(Ctx *c)
{
    THR_AUDIT(c);
    if (verify_xform()) {
        static uint32_t checked, bad;
        Ctx save = *c;
        get_iso_depth(c);
        const float mine = c->v[0].f[0];
        *c = save;
        f_873480_orig(c);
        checked++;
        if (memcmp(&mine, &c->v[0].f[0], 4) != 0 && bad++ < 10)
            rt_log("[verify] GetIsoDepth differs: %g / %g (mode %u)\n", mine, c->v[0].f[0], (uint32_t)save.x[1]);
        if ((checked & 0xffff) == 0)
            rt_log("[verify] GetIsoDepth: %u calls checked, %u differ\n", checked, bad);
        return;
    }
    get_iso_depth(c);
}

/* ---- ycRenderPass::Update ---------------------------------------------------------------------
 * For each of the 5 views (camera at RP+0x10+8v): the frustum planes of the
 * camera's two matrices, then every render object of the pages at RP+0x130:
 * the bounds of all of them (RP+0xb0+0x18v), a layer/flag filter, the planes,
 * and the visible ones into the view's lists (objects RP+0x218+8v, sort keys
 * RP+0x1f0+8v), their bounds (RP+0x150+0x18v) and count (RP+0x1c8+8v), sorted
 * by key unless the key function (RP+0x128) is the default one. */
void f_a33c0(Ctx *c);            /* ycMtx4::Inverted */
void f_1e0ca0(Ctx *c);           /* ycRenderPass::SetMaxVisibleObjects */
void f_1e13ac_orig(Ctx *c);

typedef struct { float x, y, z, w; } Plane;
typedef struct { float x, y, z, w, ax, ay, az; } PlaneA;
/* ycRenderPass::Update's per-camera work, by the camera's matrices' bytes */
/* every culling plane's normal with one component that is not ±0 (or none), 2 at most an axis:
 * the planes by axis (x0 x1 y0 y1 z0 z1), {p, |p|} and w each (cull16_axis) */
typedef struct { int ok; float pe[6][2], w[6]; } PlaneAxis;
typedef struct { uint32_t key[32]; float inv[16]; PlaneA act[6]; int nact; float soa[7][8]; PlaneAxis axis; } CamCache;
/* the sort's last orders by pass and view (rpu_sort) */
typedef struct { uint64_t rp; uint32_t v, n, cap; uint32_t *keys; uint16_t *order; } SortMemo;
enum { RPU_MAXN = 4096 };
/* what ycRenderPass::Update keeps between calls, one set per thread that runs it (the game thread,
 * the worker that shares the passes of Game::Update: rpu_batch): the camera cache, the sort's
 * arrays and memos, slots looked at */
typedef struct RpuThr {
    CamCache cam[4];
    int cam_n, cam_next;
    uint64_t slots;
    SortMemo memo[32];
    uint64_t oa[RPU_MAXN], pa[RPU_MAXN], pb[RPU_MAXN];
    uint32_t *vbox, vbox_cap;    /* the view's visible boxes in scan order (rpu_view: a NaN's bounds again) */
} RpuThr;
static RpuThr rpu_thr[2];
static CamCache *cam_cache_find(RpuThr *T, const void *ab)
{
    for (int i = 0; i < T->cam_n; i++) {
        const uint32_t *k = T->cam[i].key, *m = ab;
        uint32_t d = 0;
        for (int j = 0; j < 32; j++)
            d |= k[j] ^ m[j];
        if (!d)
            return &T->cam[i];
    }
    return NULL;
}
static CamCache *cam_cache_slot(RpuThr *T, const void *ab)
{
    CamCache *cc = &T->cam[T->cam_next];
    T->cam_next = (T->cam_next + 1) & 3;
    if (T->cam_n < 4)
        T->cam_n++;
    memcpy(cc->key, ab, 128);
    return cc;
}
static inline float fabs_sel(float v) { return v > 0.0f ? v : -v; }
static void make_plane(Plane *p, float x, float y, float z, float w)
{
    float n = x * x;
    n = n + y * y;
    n = n + z * z;
    const float inv = 1.0f / sqrtf(n);
    p->x = x * inv;
    p->y = y * inv;
    p->z = z * inv;
    p->w = w * -inv;
}
/* bounds (center, extent) grown by a box, exactly as the game does it, NaNs included: each
 * operation one VFP instruction in the game's operand order (vadd/vsub/vmul in asm: GCC may swap a
 * commutative operation's operands, and with two NaN operands the first one is the result), so a
 * NaN in a box comes out with its sign and payload as on arm64 (FPCR.DN=0) and in the recompiled
 * code. NEON (grow4) cannot: ARMv7 Advanced SIMD always gives the default NaN 7fc00000. Used only
 * when grow4's bounds came out NaN (bounds_exact_pages, bounds_exact_list). vis: the visible
 * bounds' order (hi = extent + center), else the bounds of all objects' (hi = center + extent) */
static inline float vf_add(float a, float b) { float r; __asm__("vadd.f32 %0, %1, %2" : "=t"(r) : "t"(a), "t"(b)); return r; }
static inline float vf_sub(float a, float b) { float r; __asm__("vsub.f32 %0, %1, %2" : "=t"(r) : "t"(a), "t"(b)); return r; }
static inline float vf_mul(float a, float b) { float r; __asm__("vmul.f32 %0, %1, %2" : "=t"(r) : "t"(a), "t"(b)); return r; }
static void grow_bounds_exact(float *bc, float *be, const float *box, const int vis)
{
    for (int i = 0; i < 3; i++) {
        float lo = vf_sub(bc[i], be[i]);
        const float blo = vf_sub(box[i], box[3 + i]);
        lo = blo > lo ? lo : blo;                     /* (z: lo < blo ? lo : blo, the same) */
        float hi = vis ? vf_add(be[i], bc[i]) : vf_add(bc[i], be[i]);
        const float bhi = vf_add(box[i], box[3 + i]);
        hi = bhi > hi ? bhi : hi;
        be[i] = vf_mul(vf_sub(hi, lo), 0.5f);
        bc[i] = vf_add(lo, be[i]);
    }
}
/* grow4's bounds (center, extent: lanes 0..2) with a NaN in them. Bounds that are not NaN never
 * met a NaN (hi = NaN never loses to a box's hi, so a NaN stays), and NEON gave the same bits
 * then; with a NaN: grown again from empty, exactly, over the same boxes in the same order.
 * MINA_BOUNDS_NEON=1 (tests): NEON's bounds kept, the default NaN (as before) */
static uint32_t g_bounds_nan;          /* (bounds grown again) */
static int bounds_neon_only(void)
{
    static int on = -1;
    if (on < 0)
        on = getenv("MINA_BOUNDS_NEON") != NULL;
    return on;
}
static inline int nan3(float32x4_t c, float32x4_t e)
{
    const uint32x4_t ok = vandq_u32(vceqq_f32(c, c), vceqq_f32(e, e));
    const uint32x2_t m = vand_u32(vget_low_u32(ok), vget_high_u32(ok) | vcreate_u32(0xffffffff00000000ull));
    return (vget_lane_u32(m, 0) & vget_lane_u32(m, 1)) != 0xffffffffu && !bounds_neon_only();
}
static void bounds_exact_pages(uint8_t *gm_, const uint64_t RP, float32x4_t *c, float32x4_t *e)
{
    float bc[4] = { 0.0f, 0.0f, 0.0f, 0.0f }, be[4];
    be[0] = be[1] = be[2] = be[3] = hexf(0xfe7fffff);
    const uint32_t np = (uint32_t)lp(RP + 0x138);
    for (uint32_t pg = 0; pg < np; pg++) {
        const uint32_t pages = (uint32_t)lp(RP + 0x130);
        uint32_t left = *(uint16_t *)GP(pages + 0x6660 + 2 * pg);
        if (!left)
            continue;
        const uint32_t page = (uint32_t)lp(pages + 8 * pg);
        for (uint32_t j = 0; left; j++) {
            const uint32_t obj = (uint32_t)lp(page + 8 * j);
            if (!obj)
                continue;
            left--;
            const uint32_t *bb = GP(page + 0x4800 + 0x18 * j);
            static uint32_t logged;            /* (the first 16 boxes with a NaN or an infinity) */
            if (logged < 16)
                for (int q = 0; q < 6; q++)
                    if ((bb[q] & 0x7f800000u) == 0x7f800000u) {
                        logged++;
                        rt_log("[rpu] pass %#llx: object %#x (vtable %#x) has a box %08x %08x %08x %08x %08x %08x\n",
                               (unsigned long long)RP, obj, (uint32_t)lp(obj), bb[0], bb[1], bb[2], bb[3], bb[4], bb[5]);
                        break;
                    }
            grow_bounds_exact(bc, be, (const float *)bb, 0);
        }
    }
    *c = vld1q_f32(bc);
    *e = vld1q_f32(be);
    g_bounds_nan++;
}
static void bounds_exact_list(uint8_t *gm_, const uint32_t *boxes, const uint32_t n, float32x4_t *c, float32x4_t *e)
{
    float bc[4] = { 0.0f, 0.0f, 0.0f, 0.0f }, be[4];
    be[0] = be[1] = be[2] = be[3] = hexf(0xfe7fffff);
    for (uint32_t i = 0; i < n; i++)
        grow_bounds_exact(bc, be, GP(boxes[i]), 1);
    *c = vld1q_f32(bc);
    *e = vld1q_f32(be);
    g_bounds_nan++;
}

/* grow_bounds and grow_bounds_vis for x, y, z at once: the same operations per
 * axis (blo > lo ? lo : blo is lo < blo ? lo : blo, NaN and signed zeros
 * included; the additions commute), so one NEON lane each; vcgt.f32 itself
 * (GCC turns the intrinsic compare into a VFP compare per lane) */
static inline uint32x4_t vgt4(float32x4_t a, float32x4_t b)
{
    uint32x4_t r;
    __asm__("vcgt.f32 %q0, %q1, %q2" : "=w"(r) : "w"(a), "w"(b));
    return r;
}
static inline void grow4(float32x4_t *bc, float32x4_t *be, float32x4_t bx, float32x4_t bex)
{
    float32x4_t lo = vsubq_f32(*bc, *be);
    const float32x4_t blo = vsubq_f32(bx, bex);
    lo = vbslq_f32(vgt4(blo, lo), lo, blo);
    float32x4_t hi = vaddq_f32(*bc, *be);
    const float32x4_t bhi = vaddq_f32(bx, bex);
    hi = vbslq_f32(vgt4(bhi, hi), bhi, hi);
    *be = vmulq_n_f32(vsubq_f32(hi, lo), 0.5f);
    *bc = vaddq_f32(lo, *be);
}

/* 4 boxes (center 3, extent 3 each, one after the other) against the planes: a bit per box that some
 * plane culls. Per lane the same products and sums as one box against the planes (x b0 + y b1 +
 * z b2, then ax b3 + ay b4 + az b5, then the two added; culled when w is greater); its own function,
 * so the boxes stay in registers */
static inline __attribute__((always_inline)) uint32_t cull4(const float *bp, const PlaneA *act, int nact)
{
    const float32x4x3_t A = vld3q_f32(bp), B = vld3q_f32(bp + 12);
    const float32x4x2_t X = vuzpq_f32(A.val[0], B.val[0]), Y = vuzpq_f32(A.val[1], B.val[1]),
                        Z = vuzpq_f32(A.val[2], B.val[2]);
    uint32x4_t any = vdupq_n_u32(0);
    for (int q = 0; q < nact; q++) {
        const float32x4_t pa = vld1q_f32(&act[q].x);      /* x y z w */
        const float32x4_t pb = vld1q_f32(&act[q].w);      /* w ax ay az */
        float32x4_t dd = vmulq_lane_f32(X.val[0], vget_low_f32(pa), 0);
        dd = vaddq_f32(dd, vmulq_lane_f32(Y.val[0], vget_low_f32(pa), 1));
        dd = vaddq_f32(dd, vmulq_lane_f32(Z.val[0], vget_high_f32(pa), 0));
        float32x4_t r = vmulq_lane_f32(X.val[1], vget_low_f32(pb), 1);
        r = vaddq_f32(r, vmulq_lane_f32(Y.val[1], vget_high_f32(pb), 0));
        r = vaddq_f32(r, vmulq_lane_f32(Z.val[1], vget_high_f32(pb), 1));
        any = vorrq_u32(any, vgt4(vdupq_lane_f32(vget_high_f32(pa), 1), vaddq_f32(dd, r)));
    }
    return (vgetq_lane_u32(any, 0) & 1) | (vgetq_lane_u32(any, 1) & 2) | (vgetq_lane_u32(any, 2) & 4) |
           (vgetq_lane_u32(any, 3) & 8);
}
/* 16 boxes: a bit each (fewer calls from the big loop, which keeps its own registers around them) */
static __attribute__((noinline)) uint32_t cull16(const float *bp, const PlaneA *act, int nact)
{
    uint32_t m = 0;
    for (int i = 0; i < 4; i++)
        m |= cull4(bp + 24 * i, act, nact) << (4 * i);
    return m;
}
/* cull16 when every plane's normal has one component that is not ±0 (or none), at most 2 planes an
 * axis (PlaneAxis: x0 x1 y0 y1 z0 z1, {p, |p|} and w each; a missing one p = |p| = 0, w = -inf,
 * which never culls). A plane's terms of the other two axes are its ±0 times a box's value: ±0
 * when the value is finite, and adding ±0 changes no sum but a zero's sign, which w > sum does not
 * see: the sum is c p + e |p|, the same two products and the one addition. Boxes with a value not
 * finite (0 x inf is NaN) go through cull4. The planes stay in registers for the 16 boxes. */
static __attribute__((noinline)) uint32_t cull16_axis(const float *bp, const PlaneAxis *pa, const PlaneA *act,
                                                      int nact)
{
    const float32x2_t x0 = vld1_f32(pa->pe[0]), x1 = vld1_f32(pa->pe[1]), y0 = vld1_f32(pa->pe[2]),
                      y1 = vld1_f32(pa->pe[3]), z0 = vld1_f32(pa->pe[4]), z1 = vld1_f32(pa->pe[5]);
    const float32x2_t wx = vld1_f32(pa->w), wy = vld1_f32(pa->w + 2), wz = vld1_f32(pa->w + 4);
    const uint32x4_t E = vdupq_n_u32(0x7f800000u);
    uint32_t m = 0;
    for (int i = 0; i < 4; i++, bp += 24) {
        const float32x4x3_t A = vld3q_f32(bp), B = vld3q_f32(bp + 12);
        /* the 24 floats' exponents: the largest all ones when one is inf or NaN */
        uint32x4_t e = vandq_u32(vreinterpretq_u32_f32(A.val[0]), E);
        e = vmaxq_u32(e, vandq_u32(vreinterpretq_u32_f32(A.val[1]), E));
        e = vmaxq_u32(e, vandq_u32(vreinterpretq_u32_f32(A.val[2]), E));
        e = vmaxq_u32(e, vandq_u32(vreinterpretq_u32_f32(B.val[0]), E));
        e = vmaxq_u32(e, vandq_u32(vreinterpretq_u32_f32(B.val[1]), E));
        e = vmaxq_u32(e, vandq_u32(vreinterpretq_u32_f32(B.val[2]), E));
        uint32x2_t e2 = vpmax_u32(vget_low_u32(e), vget_high_u32(e));
        e2 = vpmax_u32(e2, e2);
        if (__builtin_expect(vget_lane_u32(e2, 0) == 0x7f800000u, 0)) {
            m |= cull4(bp, act, nact) << (4 * i);
            continue;
        }
        const float32x4x2_t X = vuzpq_f32(A.val[0], B.val[0]), Y = vuzpq_f32(A.val[1], B.val[1]),
                            Z = vuzpq_f32(A.val[2], B.val[2]);
#define AX(V, P, W, L) \
    vgt4(vdupq_lane_f32(W, L), vaddq_f32(vmulq_lane_f32(V.val[0], P, 0), vmulq_lane_f32(V.val[1], P, 1)))
        uint32x4_t any = vorrq_u32(AX(X, x0, wx, 0), AX(X, x1, wx, 1));
        any = vorrq_u32(any, vorrq_u32(AX(Y, y0, wy, 0), AX(Y, y1, wy, 1)));
        any = vorrq_u32(any, vorrq_u32(AX(Z, z0, wz, 0), AX(Z, z1, wz, 1)));
#undef AX
        m |= ((vgetq_lane_u32(any, 0) & 1) | (vgetq_lane_u32(any, 1) & 2) | (vgetq_lane_u32(any, 2) & 4) |
              (vgetq_lane_u32(any, 3) & 8))
             << (4 * i);
    }
    return m;
}
static int g_cull_axis = -1, g_cull_ab;
static uint32_t g_cull_turn;
/* the planes by axis, when each has one and no axis more than 2 (ok 0 otherwise) */
static void plane_axis(PlaneAxis *pa, const PlaneA *act, int nact)
{
    int n[3] = { 0, 0, 0 };
    for (int s = 0; s < 6; s++) {
        pa->pe[s][0] = pa->pe[s][1] = 0.0f;
        pa->w[s] = -__builtin_inff();
    }
    pa->ok = 0;
    for (int q = 0; q < nact; q++) {
        const PlaneA *P = &act[q];
        const int nzx = (f2u(P->x) & 0x7fffffffu) != 0, nzy = (f2u(P->y) & 0x7fffffffu) != 0,
                  nzz = (f2u(P->z) & 0x7fffffffu) != 0;
        if (nzx + nzy + nzz > 1)
            return;
        const int k = nzy ? 1 : nzz ? 2 : 0;
        if (n[k] == 2)
            return;
        const int s = 2 * k + n[k]++;
        pa->pe[s][0] = k == 0 ? P->x : k == 1 ? P->y : P->z;
        pa->pe[s][1] = k == 0 ? P->ax : k == 1 ? P->ay : P->az;
        pa->w[s] = P->w;
    }
    pa->ok = 1;
}
/* MINA_RPU_STATS: per 60 calls of ycRenderPass::Update, objects seen, culled,
 * keyed (by a call) and sorted, and the time in the scan and the sort */
static struct { uint64_t calls, objs, culled, keyed, sorted, scan_us, sort_us, slots, views, in_fixed, big, reused; } rpu;
/* ycRenderPass::Update's sort: bottom-up merge sort by key, ties taking the
 * right run first, the game's two buffers (the result ends in the first) -
 * done in local arrays (the same merges, so the same order); keys already
 * strictly increasing are left as they are (every merge would take the left) */
static void rpu_sort(uint8_t *gm_, uint64_t RP, uint32_t v, uint32_t n, RpuThr *T)
{
    const uint64_t o0 = lp(RP + 0x218 + 8 * v), k0 = lp(RP + 0x1f0 + 8 * v);
    const uint32_t *keys = GP(k0);
    uint32_t i;
    for (i = 1; i < n && keys[i - 1] < keys[i]; i++)
        ;
    if (i == n)
        return;
    enum { MAXN = RPU_MAXN };
    uint64_t *const oa = T->oa;
    if (n > MAXN) {           /* (not seen) the game's buffers, as before */
        const uint64_t o1 = lp(RP + 0x248), k1 = lp(RP + 0x240);
        uint64_t so = o0, sk = k0, dob = o1, dk = k1;
        for (uint32_t w = 1;; w *= 2) {
            for (uint32_t s0 = 0; s0 < n;) {
                const uint32_t mid = s0 + w < n ? s0 + w : n, end = s0 + 2 * w < n ? s0 + 2 * w : n;
                uint32_t a = s0, b = mid, d = s0;
                while (d < end) {
                    const int left = a < mid && (b >= end || rt_ld32(GP(sk + 4 * (uint64_t)a)) < rt_ld32(GP(sk + 4 * (uint64_t)b)));
                    const uint32_t from = left ? a++ : b++;
                    memcpy(GP(dob + 8 * (uint64_t)d), GP(so + 8 * (uint64_t)from), 8);
                    rt_st32(GP(dk + 4 * (uint64_t)d), rt_ld32(GP(sk + 4 * (uint64_t)from)));
                    d++;
                }
                s0 = s0 + 2 * w;
            }
            uint64_t t = so; so = dob; dob = t;
            t = sk; sk = dk; dk = t;
            if (2 * w >= n)
                break;
        }
        if (so != o0) {
            memcpy(GP(o0), GP(o1), 8 * (size_t)n);
            memcpy(GP(k0), GP(k1), 4 * (size_t)n);
        }
        return;
    }
    /* The game's merges (bottom-up, a tie taking the right run first) give the
     * order by key, then by position from last to first: any sort by that pair
     * gives the same. (key, ~position) in one 64-bit value: insertion for the
     * usual few objects, merges for more; the objects follow at the end. */
    uint64_t *const pa = T->pa, *const pb = T->pb;
    /* the big passes: the same keys as last time (a still camera), the same order */
    SortMemo *const memo = T->memo;
    SortMemo *sm = NULL;
    if (n > 48) {
        sm = &memo[((uint32_t)RP >> 4 ^ v * 7) & 31];
        if (sm->rp == RP && sm->v == v && sm->n == n && !memcmp(sm->keys, keys, 4 * (size_t)n)) {
            const uint8_t *ob8 = GP(o0);
            for (uint32_t j = 0; j < n; j++)
                memcpy(&oa[j], ob8 + 8 * j, 8);
            uint32_t *kd = GP(k0);
            uint8_t *od = GP(o0);
            for (uint32_t j = 0; j < n; j++) {
                const uint32_t k = sm->order[j];
                kd[j] = sm->keys[k];
                memcpy(od + 8 * j, &oa[k], 8);
            }
            return;
        }
    }
    for (uint32_t j = 0; j < n; j++)
        pa[j] = (uint64_t)keys[j] << 32 | (uint32_t)~j;
    if (sm) {
        if (sm->cap < n) {
            free(sm->keys);
            free(sm->order);
            sm->cap = n + 64;
            sm->keys = malloc(4 * (size_t)sm->cap);
            sm->order = malloc(2 * (size_t)sm->cap);
        }
        memcpy(sm->keys, keys, 4 * (size_t)n);
    }
    uint64_t *srt = pa;
    /* the camera moving: new keys, but most often the last order still sorts them. The pairs
     * (key, ~position) are all different, so an order that makes them strictly increasing is
     * the one sorted order: checked, and the full sort only when it fails */
    int reused = 0;
    if (sm && sm->rp == RP && sm->v == v && sm->n == n) {
        uint32_t j = 0;
        pb[0] = pa[sm->order[0]];
        for (j = 1; j < n; j++) {
            pb[j] = pa[sm->order[j]];
            if (!(pb[j - 1] < pb[j]))
                break;
        }
        if (j == n) {
            srt = pb;
            reused = 1;
        }
    }
    if (sm && T == &rpu_thr[0]) {
        rpu.big++;
        rpu.reused += reused;
    }
    if (reused) {
    } else if (n <= 48) {
        for (uint32_t j = 1; j < n; j++) {
            const uint64_t v = pa[j];
            uint32_t k = j;
            while (k && pa[k - 1] > v) {
                pa[k] = pa[k - 1];
                k--;
            }
            pa[k] = v;
        }
    } else {
        uint64_t *src = pa, *dst = pb;
        for (uint32_t w = 1; w < n; w *= 2) {
            for (uint32_t s0 = 0; s0 < n; s0 += 2 * w) {
                const uint32_t mid = s0 + w < n ? s0 + w : n, end = s0 + 2 * w < n ? s0 + 2 * w : n;
                uint32_t x = s0, y = mid, d = s0;
                while (x < mid && y < end)
                    dst[d++] = src[x] < src[y] ? src[x++] : src[y++];
                while (x < mid)
                    dst[d++] = src[x++];
                while (y < end)
                    dst[d++] = src[y++];
            }
            uint64_t *t = src;
            src = dst;
            dst = t;
        }
        srt = src;
    }
    {
        const uint8_t *ob8 = GP(o0);
        for (uint32_t j = 0; j < n; j++)
            memcpy(&oa[j], ob8 + 8 * j, 8);
        uint32_t *kd = GP(k0);
        uint8_t *od = GP(o0);
        for (uint32_t j = 0; j < n; j++) {
            kd[j] = (uint32_t)(srt[j] >> 32);
            memcpy(od + 8 * j, &oa[~(uint32_t)srt[j]], 8);
        }
    }
    if (sm) {
        for (uint32_t j = 0; j < n; j++)
            sm->order[j] = (uint16_t)~(uint32_t)srt[j];
        sm->rp = RP;
        sm->v = v;
        sm->n = n;
    }
}

/* ---- render pass memo (MINA_NO_RPU_MEMO=1: off): a pass whose inputs are byte for byte the
 * ones of its last update gets that update's outputs again (about a third of the passes on
 * the deck and on boneBeachA, frame after frame). The inputs: the pass's fields the scan
 * reads, its cameras' matrices and direction, and for every page the object slots, boxes and
 * flag blocks up to the last object. The outputs: per view the count, keys, objects and the
 * two bounds. Passes whose sort calls the game (unknown key functions) or whose lists grew
 * are not kept. */
typedef struct RpuMemo {
    uint32_t rp, in_len, in_cap, out_len, out_cap;
    uint8_t *in, *out;
    uint32_t seen, cam, missed;     /* the last call's pass and cameras, misses in a row */
} RpuMemo;
/* the cameras of a pass, summed up (only to guess whether keeping its result can pay) */
static uint32_t rpu_cam_sum(uint8_t *gm_, uint64_t RP)
{
    uint32_t h = 2166136261u;
    for (uint32_t v = 0; v < 5; v++) {
        const uint64_t cam = lp(RP + 0x10 + 8 * v);
        if (!cam)
            continue;
        const uint32_t *w = GP(cam);
        for (int i = 0; i < 32; i++)
            h = (h ^ w[i]) * 16777619u;
    }
    return h;
}
static RpuMemo rpu_memo[64];
static uint8_t *rpu_gbuf;
static uint32_t rpu_gcap;
static uint32_t rpu_hits, rpu_misses;
static inline void rpu_put(uint32_t *len, const void *src, uint32_t n)
{
    if (*len + n > rpu_gcap) {
        rpu_gcap = (*len + n) * 2 + 4096;
        rpu_gbuf = realloc(rpu_gbuf, rpu_gcap);
    }
    memcpy(rpu_gbuf + *len, src, n);
    *len += n;
}
static int rpu_known_sort(uint32_t f)
{
    return f == 0x11e2844u || f == 0x11e2894u || f == 0x11e28e0u || f == 0x11e0ae4u;
}
/* the inputs into rpu_gbuf; 0 when the pass cannot be kept */
static uint32_t rpu_gather(uint8_t *gm_, uint64_t RP)
{
    uint32_t len = 0;
    if (!rpu_known_sort((uint32_t)lp(RP + 0x128)))
        return 0;
    rpu_put(&len, GP(RP + 0x8), 2);                  /* layers, views that skip flag 8 */
    rpu_put(&len, GP(RP + 0x10), 5 * 8);              /* cameras */
    rpu_put(&len, GP(RP + 0x128), 0x28);              /* sort function, pages, page count, ..., capacity */
    rpu_put(&len, GP(RP + 0x1f0), 0x50);              /* the key and object lists */
    for (uint32_t v = 0; v < 5; v++) {
        const uint64_t cam = lp(RP + 0x10 + 8 * v);
        if (!cam)
            continue;
        rpu_put(&len, GP(cam), 0x80);
        rpu_put(&len, GP(cam + 0x10c), 12);
    }
    const uint32_t pages = (uint32_t)lp(RP + 0x130), np = (uint32_t)lp(RP + 0x138);
    for (uint32_t pg = 0; pg < np; pg++) {
        uint32_t left = *(uint16_t *)GP(pages + 0x6660 + 2 * pg);
        rpu_put(&len, &left, 4);
        if (!left)
            continue;
        const uint32_t page = (uint32_t)lp(pages + 8 * pg);
        rpu_put(&len, &page, 4);
        uint32_t j = 0;
        for (; left; j++)
            if (lp(page + 8 * j))
                left--;
        rpu_put(&len, GP(page), 8 * j);
        rpu_put(&len, GP(page + 0x4800), 0x18 * j);
        rpu_put(&len, GP(page + 0x6000), 8 * j);
    }
    return len;
}
static RpuMemo *rpu_slot(uint64_t RP) { return &rpu_memo[((uint32_t)RP >> 4 ^ (uint32_t)RP >> 10) & 63]; }
/* outputs: per active view n, keys, objects, both bounds */
static void rpu_save(uint8_t *gm_, uint64_t RP, const uint8_t *in, uint32_t in_len)
{
    RpuMemo *m = rpu_slot(RP);
    if (m->in_cap < in_len) {
        m->in_cap = in_len + 1024;
        m->in = realloc(m->in, m->in_cap);
    }
    memcpy(m->in, in, in_len);
    m->in_len = in_len;
    uint32_t len = 0;
    for (uint32_t v = 0; v < 5; v++) {
        if (!lp(RP + 0x10 + 8 * v))
            continue;
        const uint32_t n = (uint32_t)lp(RP + 0x1c8 + 8 * v);
        len += 4 + 48 + 12 * n;
    }
    if (m->out_cap < len) {
        m->out_cap = len + 1024;
        m->out = realloc(m->out, m->out_cap);
    }
    uint8_t *o = m->out;
    for (uint32_t v = 0; v < 5; v++) {
        if (!lp(RP + 0x10 + 8 * v))
            continue;
        const uint32_t n = (uint32_t)lp(RP + 0x1c8 + 8 * v);
        memcpy(o, &n, 4); o += 4;
        memcpy(o, GP(RP + 0xb0 + 0x18 * v), 24); o += 24;
        memcpy(o, GP(RP + 0x150 + 0x18 * v), 24); o += 24;
        memcpy(o, GP(lp(RP + 0x1f0 + 8 * v)), 4 * n); o += 4 * n;
        memcpy(o, GP(lp(RP + 0x218 + 8 * v)), 8 * n); o += 8 * n;
    }
    m->out_len = len;
    m->rp = (uint32_t)RP;
}
/* the inputs (in rpu_gather's order) compared where they are with the last run's, without
 * copying them first: 1 when all are the same */
static int rpu_match(uint8_t *gm_, uint64_t RP, const RpuMemo *m)
{
    const uint8_t *in = m->in, *const end = m->in + m->in_len;
#define RPM(src, n) do { const uint32_t n_ = (n); if (in + n_ > end || !mem_eq(in, (src), n_)) return 0; in += n_; } while (0)
    RPM(GP(RP + 0x8), 2);
    RPM(GP(RP + 0x10), 5 * 8);
    RPM(GP(RP + 0x128), 0x28);
    RPM(GP(RP + 0x1f0), 0x50);
    for (uint32_t v = 0; v < 5; v++) {
        const uint64_t cam = lp(RP + 0x10 + 8 * v);
        if (!cam)
            continue;
        RPM(GP(cam), 0x80);
        RPM(GP(cam + 0x10c), 12);
    }
    const uint32_t pages = (uint32_t)lp(RP + 0x130), np = (uint32_t)lp(RP + 0x138);
    for (uint32_t pg = 0; pg < np; pg++) {
        uint32_t left = *(uint16_t *)GP(pages + 0x6660 + 2 * pg);
        RPM(&left, 4);
        if (!left)
            continue;
        const uint32_t page = (uint32_t)lp(pages + 8 * pg);
        RPM(&page, 4);
        uint32_t j = 0;
        for (; left; j++)
            if (lp(page + 8 * j))
                left--;
        RPM(GP(page), 8 * j);
        RPM(GP(page + 0x4800), 0x18 * j);
        RPM(GP(page + 0x6000), 8 * j);
    }
#undef RPM
    return in == end;
}
static void rpu_restore_out(uint8_t *gm_, uint64_t RP, const RpuMemo *m)
{
    const uint8_t *o = m->out;
    for (uint32_t v = 0; v < 5; v++) {
        if (!lp(RP + 0x10 + 8 * v))
            continue;
        uint32_t n;
        memcpy(&n, o, 4); o += 4;
        memcpy(GP(RP + 0xb0 + 0x18 * v), o, 24); o += 24;
        memcpy(GP(RP + 0x150 + 0x18 * v), o, 24); o += 24;
        memcpy(GP(lp(RP + 0x1f0 + 8 * v)), o, 4 * n); o += 4 * n;
        memcpy(GP(lp(RP + 0x218 + 8 * v)), o, 8 * n); o += 8 * n;
        const uint64_t n64 = n;
        memcpy(GP(RP + 0x1c8 + 8 * v), &n64, 8);
    }
}
/* the memo before a pass's scan: 1 when its last outputs were put back (the inputs the same);
 * else *in_len: the inputs gathered into rpu_gbuf to keep after the scan (0: not kept) */
static int rpu_memo_pre(uint8_t *gm_, uint64_t RP, uint32_t *in_len)
{
    static int memo_off = -1;
    if (memo_off < 0)
        memo_off = getenv("MINA_NO_RPU_MEMO") != NULL;
    *in_len = 0;
    if (!memo_off && rpu_known_sort((uint32_t)lp(RP + 0x128))) {
        RpuMemo *m = rpu_slot(RP);
        if (m->rp == (uint32_t)RP && rpu_match(gm_, RP, m)) {
            rpu_restore_out(gm_, RP, m);
            rpu_hits++;
            m->missed = 0;
            return 1;
        }
        /* kept for the next call only when it may serve: not with the camera moving (its
         * matrices are among the inputs), and one call in four of a pass that keeps missing */
        const uint32_t cam = rpu_cam_sum(gm_, RP);
        const int still = m->seen == (uint32_t)RP && m->cam == cam;
        m->seen = (uint32_t)RP;
        m->cam = cam;
        m->missed++;
        if (still && (m->missed <= 4 || (m->missed & 3) == 0))
            *in_len = rpu_gather(gm_, RP);
    }
    rpu_misses++;
    return 0;
}
uint64_t g_rpu_slots;     /* object slots looked at, all calls (MINA_FPS logs it) */
static uint64_t rpu_sort_ic[2];     /* the sorts' instructions by thread (MINA_BREAKDOWN) */
static int g_rpu_old = -1;
/* a view's camera: its inverse at fr + 0x20 (the game's ycMtx4::Inverted, or the thread's cache of
 * the cameras seen), its planes (rpu_view's part before the scan) */
static CamCache *rpu_cam(Ctx *c, uint8_t *gm_, const uint64_t cam, const uint64_t fr, RpuThr *T, const int stats)
{
    const float *A = GP(cam), *B = GP(cam + 0x40);
    /* the camera's matrices (A, B: 128 bytes) seen in an earlier call: its
     * inverse and planes again (the passes of a frame share a few cameras) */
    CamCache *cc = cam_cache_find(T, A);
    PlaneA *act;
    int nact;
    if (cc) {
        memcpy(GP(fr + 0x20), cc->inv, 64);
        act = cc->act;
        nact = cc->nact;
    } else {
    cc = cam_cache_slot(T, A);
    act = cc->act;
    /* camera position: the translation of B's inverse (the game's code) */
    c->x[0] = cam + 0x40;
    c->x[8] = fr + 0x20;
    if (__builtin_expect(par_audit_on > 0, 0) && c == g_par_wc)
        par_audit_note('i', 0x1a33c0);
    f_a33c0(c);
    memcpy(cc->inv, GP(fr + 0x20), 64);
    /* M = B x A, by rows */
    float M[4][4];
    for (int r = 0; r < 4; r++)
        for (int k = 0; k < 4; k++) {
            float s = A[0 * 4 + k] * B[r * 4 + 0];
            s = s + A[1 * 4 + k] * B[r * 4 + 1];
            s = s + A[2 * 4 + k] * B[r * 4 + 2];
            s = s + A[3 * 4 + k] * B[r * 4 + 3];
            M[r][k] = s;
        }
    /* planes in the order they are tested */
    Plane P[6];
    make_plane(&P[0], M[0][3] - M[0][2], M[1][3] - M[1][2], M[2][3] - M[2][2], M[3][3] - M[3][2]);
    make_plane(&P[1], M[0][2], M[1][2], M[2][2], M[3][2]);
    make_plane(&P[2], M[0][3] + M[0][0], M[1][3] + M[1][0], M[2][3] + M[2][0], M[3][3] + M[3][0]);
    make_plane(&P[3], M[0][3] - M[0][0], M[1][3] - M[1][0], M[2][3] - M[2][0], M[3][3] - M[3][0]);
    make_plane(&P[4], M[0][3] - M[0][1], M[1][3] - M[1][1], M[2][3] - M[2][1], M[3][3] - M[3][1]);
    make_plane(&P[5], M[0][3] + M[0][1], M[1][3] + M[1][1], M[2][3] + M[2][1], M[3][3] + M[3][1]);
    /* the planes that can cull (not at infinity), with their absolute normals:
     * plane_culls's operations, what does not depend on the box done once */
    nact = 0;
    /* the side planes first (in a 2D game they cull; the order of the
       tests does not change the result: any plane culls) */
    static const int porder[6] = { 2, 3, 4, 5, 0, 1 };
    for (int kk = 0; kk < 6; kk++) {
        const int k = porder[kk];
        if (__builtin_fabsf(P[k].w) == __builtin_inff())
            continue;
        act[nact] = (PlaneA){ P[k].x, P[k].y, P[k].z, P[k].w, fabs_sel(P[k].x), fabs_sel(P[k].y), fabs_sel(P[k].z) };
        nact++;
    }
    cc->nact = nact;
    plane_axis(&cc->axis, act, nact);
    if (stats) {         /* (MINA_RPU_STATS: the first cameras' planes, the cull's inputs) */
        static int shown;
        if (shown < 12) {
            shown++;
            for (int q = 0; q < nact; q++)
                rt_log("[rpu] camera %#llx plane %d: %08x %08x %08x w %08x\n", (unsigned long long)cam, q,
                       f2u(act[q].x), f2u(act[q].y), f2u(act[q].z), f2u(act[q].w));
            rt_log("[rpu] camera %#llx: planes by axis %s\n", (unsigned long long)cam, cc->axis.ok ? "yes" : "no");
        }
    }
    /* the planes by component, 4 to a NEON register; the padding never
       culls (0 < -inf is false, and so is NaN < -inf) */
    for (int k = 0; k < 8; k++) {
        const int on = k < nact;
        cc->soa[0][k] = on ? act[k].x : 0.0f;
        cc->soa[1][k] = on ? act[k].y : 0.0f;
        cc->soa[2][k] = on ? act[k].z : 0.0f;
        cc->soa[3][k] = on ? act[k].ax : 0.0f;
        cc->soa[4][k] = on ? act[k].ay : 0.0f;
        cc->soa[5][k] = on ? act[k].az : 0.0f;
        cc->soa[6][k] = on ? act[k].w : -__builtin_inff();
    }
    }
    return cc;
}
/* one view of a pass (camera at RP + 0x10 + 8v): its planes, the scan of the pass's objects, the
 * sort. fr: 0x80 bytes of the thread's guest stack (c->sp is fr), T: the thread's state. On the
 * worker (rpu_batch: passes whose key function is known), 1 when the view's lists are full: it
 * stops there, to be done again on the game thread (the lists grow). */
static int rpu_view(Ctx *c, uint8_t *gm_, const uint64_t RP, const uint32_t v, const uint64_t fr, RpuThr *T,
                     const int stats, uint64_t *t_scan)
{
    const uint64_t cam = lp(RP + 0x10 + 8 * v);
    if (!cam)
        return 0;
    if (stats)
        rpu.views++;
    if (__builtin_expect(g_cull_axis < 0, 0)) {
        g_cull_ab = getenv("MINA_CULL_AB") != NULL;
        g_cull_axis = getenv("MINA_NO_CULL_AXIS") == NULL;
    }
    const uint32_t mask = *(uint8_t *)GP(RP + 0x9);
    CamCache *cc = rpu_cam(c, gm_, cam, fr, T, stats);
    const PlaneA *act = cc->act;
    const int nact = cc->nact;
    /* the planes by axis (MINA_NO_CULL_AXIS=1: never; MINA_CULL_AB=1: by turns of 512 views) */
    const int axis = cc->axis.ok && g_cull_axis && !(g_cull_ab && (++g_cull_turn & 512));
    const float *Binv = GP(fr + 0x20);
    float *campos = GP(fr), *camdir = GP(fr + 0x10);
    campos[0] = Binv[12]; campos[1] = Binv[13]; campos[2] = Binv[14];
    memcpy(camdir, GP(cam + 0x10c), 12);
    /* bounds of all objects: empty */
    float *abm = GP(RP + 0xb0 + 0x18 * v);        /* center 3, extent 3 */
    const float neg_max = hexf(0xfe7fffff);
    /* (in registers; stored at the end) */
    float32x4_t abc = vdupq_n_f32(0.0f), abe = vdupq_n_f32(neg_max);
    float32x4_t vcc = vdupq_n_f32(0.0f), vce = vdupq_n_f32(neg_max);
    const uint32_t skip_flag = ((1u << v) & mask) ? 8 : 0;
    /* the planes in registers for the whole loop */
    float32x4_t pl[2][7];
    for (int q = 0; q < 2; q++)
        for (int m = 0; m < 7; m++)
            pl[q][m] = vld1q_f32(&cc->soa[m][4 * q]);
    uint32_t n = 0;
    const uint32_t sortfn = (uint32_t)lp(RP + 0x128);
    const uint32_t npages = (uint32_t)lp(RP + 0x138);
    /* what the loop reads of the pass and the camera, in locals (with -fno-strict-aliasing
     * every store to guest memory made GCC load them again): read again after the calls
     * into the game (the list growing, a key function) */
    uint32_t layers = *(uint8_t *)GP(RP + 0x8), cap = (uint32_t)lp(RP + 0x148);
    uint32_t *keyl = GP(lp(RP + 0x1f0 + 8 * v));
    uint8_t *objl = GP(lp(RP + 0x218 + 8 * v));
    float cp0 = ((const float *)GP(fr))[0], cp1 = ((const float *)GP(fr))[1], cp2 = ((const float *)GP(fr))[2];
    float cd0 = ((const float *)GP(fr + 0x10))[0], cd1 = ((const float *)GP(fr + 0x10))[1],
          cd2 = ((const float *)GP(fr + 0x10))[2];
#define RPU_RELOAD()                                                                                  \
    do {                                                                                          \
        layers = *(uint8_t *)GP(RP + 0x8);                                                        \
        cap = (uint32_t)lp(RP + 0x148);                                                           \
        keyl = GP(lp(RP + 0x1f0 + 8 * v));                                                        \
        objl = GP(lp(RP + 0x218 + 8 * v));                                                        \
        cp0 = ((const float *)GP(fr))[0], cp1 = ((const float *)GP(fr))[1], cp2 = ((const float *)GP(fr))[2]; \
        cd0 = ((const float *)GP(fr + 0x10))[0], cd1 = ((const float *)GP(fr + 0x10))[1];                    \
        cd2 = ((const float *)GP(fr + 0x10))[2];                                                  \
    } while (0)
    for (uint32_t pg = 0; pg < npages; pg++) {
        const uint32_t pages = (uint32_t)lp(RP + 0x130);
        uint32_t left = *(uint16_t *)GP(pages + 0x6660 + 2 * pg);
        if (!left)
            continue;
        const uint32_t page = (uint32_t)lp(pages + 8 * pg);
        uint32_t cullm = 0;      /* culled bits of the 16 slots from j & ~15 */
        uint32_t j = 0;
        for (; left; j++) {
            if (!(j & 15) && nact && !g_rpu_old) {
                /* (16 boxes from j: the page's 256 slots hold them) */
                if (axis)
                    cullm = cull16_axis(GP(page + 0x4800 + 0x18 * j), &cc->axis, act, nact);
                else
                    cullm = cull16(GP(page + 0x4800 + 0x18 * j), act, nact);
            }
            const uint64_t obj = lp(page + 8 * j);
            if (stats)
                rpu.slots++;
            if (!obj)
                continue;
            left--;
            if (stats)
                rpu.objs++;
            const uint32_t boxa = page + 0x4800 + 0x18 * j;
            const float *box = GP(boxa);
            const float32x4_t bx = vld1q_f32(box), bex = vld1q_f32(box + 3);   /* (lane 3: the next float, unused) */
            grow4(&abc, &abe, bx, bex);
            const uint8_t layer = *(uint8_t *)GP(page + 8 * j + 0x6001);
            if (!(layers & layer))
                continue;
            const uint64_t fa = page + 8 * j + 0x6000;
            uint8_t f = *(uint8_t *)GP(fa);
            if (f & skip_flag)
                continue;
            if (f & 1) {
                int culled = cullm >> (j & 15) & 1;
                if (g_rpu_old) {   /* (MINA_RPU_OLD: one box against 4 planes at a time, as before) */
                    culled = 0;
                    for (int q4 = 0; q4 < nact; q4 += 4) {
                        const float32x4_t *pq = pl[q4 >> 2];
                        float32x4_t dd = vmulq_n_f32(pq[0], box[0]);
                        dd = vaddq_f32(dd, vmulq_n_f32(pq[1], box[1]));
                        dd = vaddq_f32(dd, vmulq_n_f32(pq[2], box[2]));
                        float32x4_t r = vmulq_n_f32(pq[3], box[3]);
                        r = vaddq_f32(r, vmulq_n_f32(pq[4], box[4]));
                        r = vaddq_f32(r, vmulq_n_f32(pq[5], box[5]));
                        uint32x4_t lt;
                        const float32x4_t sum = vaddq_f32(dd, r), wv = pq[6];
                        __asm__("vcgt.f32 %q0, %q1, %q2" : "=w"(lt) : "w"(wv), "w"(sum));
                        const uint32x2_t m = vorr_u32(vget_low_u32(lt), vget_high_u32(lt));
                        if (vget_lane_u32(vpmax_u32(m, m), 0)) {
                            culled = 1;
                            break;
                        }
                    }
                }
                if (culled) {
                    if (stats)
                        rpu.culled++;
                    continue;
                }
            }
            if (n == cap) {
                if (T != &rpu_thr[0])
                    return 1;          /* (growing allocates: the view is done again on the game thread) */
                c->x[0] = RP;
                c->x[1] = (uint64_t)n * 2;
                f_1e0ca0(c);
                f = *(uint8_t *)GP(fa);
                RPU_RELOAD();
            }
            uint32_t key;
            if (f & 6) {
                key = (f >> 1 & 1) - 1u;
            } else if (sortfn == 0x11e2844u || sortfn == 0x11e2894u || sortfn == 0x11e28e0u ||
                       sortfn == 0x11e0ae4u) {
                /* the game's sort keys (ycRenderPass::BackToFrontLook,
                 * FrontToBackLook, HUDSort, NullSort), the same operations */
                float k;
                if (sortfn == 0x11e0ae4u) {
                    key = 0;
                    goto keyed;
                }
                if (sortfn == 0x11e28e0u) {
                    k = box[2] + 100.0f;
                } else {
                    k = (box[0] - cp0) * cd0;
                    const float k1 = (box[1] - cp1) * cd1, k2 = (box[2] - cp2) * cd2;
                    k = k + k1;
                    k = k + k2;
                    k = ldfp(fa + 4) + k;
                }
                if (sortfn == 0x11e28e0u)
                    k = k + ldfp(fa + 4);
                k = k > 0.0f ? k : 0.0f;          /* fmaxnm(k, 0) */
                memcpy(&key, &k, 4);
                if (sortfn != 0x11e2894u)
                    key = ~key;
            } else {
                c->x[0] = boxa;
                c->x[1] = fr;
                c->x[2] = fr + 0x10;
                c->x[3] = fa;                    /* the object's flags (ycRenderObjectFlags) */
                static const GuestFunc *ic;
                if (__builtin_expect(par_audit_on > 0, 0) && c == g_par_wc)
                    par_audit_note('k', (uint32_t)lp(RP + 0x128));
                RT_CALL_IC(c, lp(RP + 0x128), ic);
                key = (uint32_t)c->x[0];
                RPU_RELOAD();
                if (stats) {
                    rpu.keyed++;
                    static uint32_t seen[16];
                    const uint32_t t = (uint32_t)lp(RP + 0x128);
                    int i = 0;
                    while (i < 16 && seen[i] && seen[i] != t)
                        i++;
                    if (i < 16 && !seen[i]) {
                        seen[i] = t;
                        rt_log("[rpu] key function %#x\n", t);
                    }
                }
            }
        keyed:
            memcpy((uint8_t *)keyl + 4 * (size_t)n, &key, 4);
            const uint64_t o64 = obj;
            memcpy(objl + 8 * (size_t)n, &o64, 8);
            if (__builtin_expect(n >= T->vbox_cap, 0)) {
                T->vbox_cap = n < 2048 ? 4096 : 2 * n;
                T->vbox = realloc(T->vbox, 4 * (size_t)T->vbox_cap);
            }
            T->vbox[n] = boxa;
            n++;
            grow4(&vcc, &vce, vld1q_f32(box), vld1q_f32(box + 3));   /* (read again, as the game does) */
        }
        T->slots += j;
    }
    if (__builtin_expect(nan3(abc, abe), 0))
        bounds_exact_pages(gm_, RP, &abc, &abe);
    if (__builtin_expect(nan3(vcc, vce), 0))
        bounds_exact_list(gm_, T->vbox, n, &vcc, &vce);
    float ab[8];
    vst1q_f32(ab, abc);
    vst1q_f32(ab + 4, abe);
    abm[0] = ab[0]; abm[1] = ab[1]; abm[2] = ab[2];
    abm[3] = ab[4]; abm[4] = ab[5]; abm[5] = ab[6];
    {   /* MINA_POISON_ALLBOUNDS: is the bounds of all objects read at all? */
        static int poison = -1;
        if (poison < 0)
            poison = getenv("MINA_POISON_ALLBOUNDS") != NULL;
        if (poison)
            for (int k = 0; k < 6; k++)
                abm[k] = __builtin_nanf("");
    }
    float *vb = GP(RP + 0x150 + 0x18 * v);
    {
        float v8[8];
        vst1q_f32(v8, vcc);
        vst1q_f32(v8 + 4, vce);
        vb[0] = v8[0]; vb[1] = v8[1]; vb[2] = v8[2];
        vb[3] = v8[4]; vb[4] = v8[5]; vb[5] = v8[6];
    }
    uint64_t t_sort = stats ? now_us() : 0;
    if (stats) {
        rpu.scan_us += t_sort - *t_scan;
        rpu.sorted += n;
    }
    if (lp(RP + 0x128) != 0x11e0ae4 && n >= 2) {
        const uint64_t ic0 = g_bd > 0 ? v3k_icount() : 0;
        rpu_sort(gm_, RP, v, n, T);
        if (g_bd > 0)
            rpu_sort_ic[T != &rpu_thr[0]] += v3k_icount() - ic0;
    }
    memcpy(GP(RP + 0x1c8 + 8 * v), &(uint64_t){ n }, 8);
    if (stats) {
        *t_scan = now_us();
        rpu.sort_us += *t_scan - t_sort;
    }
    return 0;
}

static int par_worker_on;
static const uint32_t rpu_seq[26];
/* ---- the big view split by pages (Game::Update's batch, rpu_batch). In the spark tower's heavy
 * stretch one view (pass 0x60516a8: ~4500 objects) held ~85-90% of the passes' work, all on one
 * thread. Its pages go in RPS_CH ranges (about as many objects each), units of par_run like the
 * views: each range's scan (the same cull and keys as rpu_view, which calls no game code for the
 * known key functions) into host lists of its own - every object's box, the visible ones' keys,
 * objects and boxes - and its visible ones sorted by (key, position from last to first). Then here,
 * in page order: the two bounds grown over the boxes one after the other (grow4: the order
 * matters), the lists written (merged: the game's sort orders by key, ties by position from last to
 * first, a total order, so the ranges' sorted runs merged give the same lists; a tie between ranges
 * takes the later range first), the count. When the lists would grow (more visible objects than
 * their room) or the sort is the game's buffers' (more than RPU_MAXN), the visible objects go into
 * the lists in scan order, growing them where the game's scan does, then rpu_sort as before.
 * The camera (ycMtx4::Inverted on a miss) is done here first. MINA_NO_RPU_SPLIT=1: not split.
 * MINA_VERIFY_RPU_PAR=1 compares each such pass with the one-thread path, every frame. */
enum { RPS_CH = 4, RPS_MIN = 1536 };
/* ranges (MINA_RPU_SPLIT_CH, 2..4, default 2) and the first one's share of the objects in percent
 * (MINA_RPU_SPLIT_FIRST, default 50; the game thread takes it, the worker the next and the rest) */
static int rps_nch = -1, rps_first = 50;
typedef struct {
    uint32_t pg0, pg1, n_all, n_vis, cap, mn, mcap;
    uint32_t *vis_box, *vis_key, *vis_obj, *mkeys;
    uint16_t *morder;
    uint64_t *pa, *pb, *srt;
    uint64_t slots;
} RpsChunk;
typedef struct {
    int on;
    uint8_t k, v;
    uint32_t sortfn, layers, skip_flag, objs, cost[RPS_CH];
    int axis;
    float cp[3], cd[3];
    float ab[8];            /* the bounds of all objects (rps_allbounds): center 3, -, extent 3, - */
    CamCache cc;
    RpsChunk ch[RPS_CH];
} RpsView;
static RpsView rps;
static uint64_t rps_views, rps_fallback;
/* MINA_RPU_SPLIT_AB=1: split and not by turns, batch by batch: the game thread's time (par_run and
 * the join) and its guest instructions (Vita3K-icount) for each, logged every 256 batches with a
 * view of RPS_MIN objects or more */
static int rps_ab = -1, rps_ab_turn, rps_ab_min;   /* MINA_RPU_SPLIT_AB=N: batches whose big view has N objects or more */
static uint64_t rps_ab_us[2], rps_ab_ins[2], rps_ab_n[2], rps_ab_join, rps_ab_wait[2], rps_ab_units[2], rps_ab_wunits[2];
static void rps_reserve(RpsChunk *C, uint32_t n)
{
    if (C->cap >= n)
        return;
    C->cap = n + 256;
    C->vis_box = realloc(C->vis_box, 4 * (size_t)C->cap);
    C->vis_key = realloc(C->vis_key, 4 * (size_t)C->cap);
    C->vis_obj = realloc(C->vis_obj, 4 * (size_t)C->cap);
    C->pa = realloc(C->pa, 8 * (size_t)C->cap);
    C->pb = realloc(C->pb, 8 * (size_t)C->cap);
}
/* a range's visible objects sorted by (key, ~position): the last order kept (the same keys:
 * the same order; else the last order checked for strictly increasing pairs, as rpu_sort) */
static void rps_sort(RpsChunk *C)
{
    const uint32_t n = C->n_vis;
    const uint32_t *keys = C->vis_key;
    uint64_t *pa = C->pa, *pb = C->pb;
    for (uint32_t j = 0; j < n; j++)
        pa[j] = (uint64_t)keys[j] << 32 | (uint32_t)~j;
    C->srt = pa;
    if (n < 2)
        return;
    uint32_t i;
    for (i = 1; i < n && pa[i - 1] < pa[i]; i++)
        ;
    if (i == n)
        return;
    if (C->mn == n) {
        if (!memcmp(C->mkeys, keys, 4 * (size_t)n)) {
            for (uint32_t j = 0; j < n; j++)
                pb[j] = pa[C->morder[j]];
            C->srt = pb;
            return;
        }
        uint32_t j;
        pb[0] = pa[C->morder[0]];
        for (j = 1; j < n; j++) {
            pb[j] = pa[C->morder[j]];
            if (!(pb[j - 1] < pb[j]))
                break;
        }
        if (j == n) {
            memcpy(C->mkeys, keys, 4 * (size_t)n);
            C->srt = pb;
            return;
        }
    }
    uint64_t *src = pa, *dst = pb;
    for (uint32_t w = 1; w < n; w *= 2) {
        for (uint32_t s0 = 0; s0 < n; s0 += 2 * w) {
            const uint32_t mid = s0 + w < n ? s0 + w : n, end = s0 + 2 * w < n ? s0 + 2 * w : n;
            uint32_t x = s0, y = mid, d = s0;
            while (x < mid && y < end)
                dst[d++] = src[x] < src[y] ? src[x++] : src[y++];
            while (x < mid)
                dst[d++] = src[x++];
            while (y < end)
                dst[d++] = src[y++];
        }
        uint64_t *t = src;
        src = dst;
        dst = t;
    }
    C->srt = src;
    if (C->mcap < n) {
        C->mcap = n + 256;
        C->mkeys = realloc(C->mkeys, 4 * (size_t)C->mcap);
        C->morder = realloc(C->morder, 2 * (size_t)C->mcap);
    }
    memcpy(C->mkeys, keys, 4 * (size_t)n);
    for (uint32_t j = 0; j < n; j++)
        C->morder[j] = (uint16_t)~(uint32_t)src[j];
    C->mn = n;
}
/* the bounds of all the view's objects, page after page (a unit of its own: every object's box,
 * the order of the scan; it needs nothing of the cull) */
static void rps_allbounds(uint8_t *gm_)
{
    RpsView *S = &rps;
    const uint64_t RP = rpu_seq[S->k];
    const float neg_max = hexf(0xfe7fffff);
    float32x4_t abc = vdupq_n_f32(0.0f), abe = vdupq_n_f32(neg_max);
    const uint32_t np = (uint32_t)lp(RP + 0x138);
    for (uint32_t pg = 0; pg < np; pg++) {
        const uint32_t pages = (uint32_t)lp(RP + 0x130);
        uint32_t left = *(uint16_t *)GP(pages + 0x6660 + 2 * pg);
        if (!left)
            continue;
        const uint32_t page = (uint32_t)lp(pages + 8 * pg);
        const uint32_t *slot = GP(page);
        const float *box = GP(page + 0x4800);
        for (uint32_t j = 0; left; j++, slot += 2, box += 6) {
            if (!slot[0])
                continue;
            left--;
            grow4(&abc, &abe, vld1q_f32(box), vld1q_f32(box + 3));
        }
    }
    if (__builtin_expect(nan3(abc, abe), 0))
        bounds_exact_pages(gm_, RP, &abc, &abe);
    vst1q_f32(S->ab, abc);
    vst1q_f32(S->ab + 4, abe);
}
/* one range of pages: rpu_view's loop, into the range's lists (no game code, no guest writes) */
static void rps_scan(uint8_t *gm_, int ci)
{
    RpsView *S = &rps;
    RpsChunk *C = &S->ch[ci];
    const uint64_t RP = rpu_seq[S->k];
    const CamCache *cc = &S->cc;
    const PlaneA *act = cc->act;
    const int nact = cc->nact, axis = S->axis;
    const uint32_t layers = S->layers, skip_flag = S->skip_flag, sortfn = S->sortfn;
    const float cp0 = S->cp[0], cp1 = S->cp[1], cp2 = S->cp[2], cd0 = S->cd[0], cd1 = S->cd[1], cd2 = S->cd[2];
    uint32_t na = 0, nv = 0;
    uint32_t *const vis_box = C->vis_box, *const vis_key = C->vis_key,
                   *const vis_obj = C->vis_obj;
    uint64_t slots = 0;
    for (uint32_t pg = C->pg0; pg < C->pg1; pg++) {
        const uint32_t pages = (uint32_t)lp(RP + 0x130);
        uint32_t left = *(uint16_t *)GP(pages + 0x6660 + 2 * pg);
        if (!left)
            continue;
        const uint32_t page = (uint32_t)lp(pages + 8 * pg);
        uint32_t cullm = 0;
        uint32_t j = 0;
        for (; left; j++) {
            if (!(j & 15) && nact) {
                if (axis)
                    cullm = cull16_axis(GP(page + 0x4800 + 0x18 * j), &cc->axis, act, nact);
                else
                    cullm = cull16(GP(page + 0x4800 + 0x18 * j), act, nact);
            }
            const uint32_t obj = rt_ld32(GP(page + 8 * j));
            if (!obj)
                continue;
            left--;
            const uint32_t boxa = page + 0x4800 + 0x18 * j;
            na++;
            const uint8_t layer = *(uint8_t *)GP(page + 8 * j + 0x6001);
            if (!(layers & layer))
                continue;
            const uint64_t fa = page + 8 * j + 0x6000;
            const uint8_t f = *(uint8_t *)GP(fa);
            if (f & skip_flag)
                continue;
            if ((f & 1) && (cullm >> (j & 15) & 1))
                continue;
            const float *box = GP(boxa);
            uint32_t key;
            if (f & 6) {
                key = (f >> 1 & 1) - 1u;
            } else if (sortfn == 0x11e0ae4u) {
                key = 0;
            } else {
                float kf;
                if (sortfn == 0x11e28e0u) {
                    kf = box[2] + 100.0f;
                } else {
                    kf = (box[0] - cp0) * cd0;
                    const float k1 = (box[1] - cp1) * cd1, k2 = (box[2] - cp2) * cd2;
                    kf = kf + k1;
                    kf = kf + k2;
                    kf = ldfp(fa + 4) + kf;
                }
                if (sortfn == 0x11e28e0u)
                    kf = kf + ldfp(fa + 4);
                kf = kf > 0.0f ? kf : 0.0f;
                memcpy(&key, &kf, 4);
                if (sortfn != 0x11e2894u)
                    key = ~key;
            }
            vis_key[nv] = key;
            vis_obj[nv] = obj;
            vis_box[nv] = boxa;
            nv++;
        }
        slots += j;
    }
    C->n_all = na;
    C->n_vis = nv;
    C->slots = slots;
    if (sortfn != 0x11e0ae4u)
        rps_sort(C);
}
/* the split view set up here before the batch: 1 when it is split */
static int rps_setup(Ctx *c, uint8_t *gm_, int k, uint32_t v, uint32_t objs)
{
    static int off = -1;
    if (off < 0) {
        off = getenv("MINA_NO_RPU_SPLIT") != NULL;
        const char *e = getenv("MINA_RPU_SPLIT_CH");
        rps_nch = e ? atoi(e) : 2;
        rps_nch = rps_nch < 2 ? 2 : rps_nch > RPS_CH ? RPS_CH : rps_nch;
        e = getenv("MINA_RPU_SPLIT_FIRST");
        rps_first = e ? atoi(e) : 50;
        rps_first = rps_first < 10 ? 10 : rps_first > 90 ? 90 : rps_first;
        rt_log("[rpu] the big view split: %s (%d ranges, the first %d%%)\n", off ? "off" : "on", rps_nch, rps_first);
    }
    if (off || g_rpu_old || objs < RPS_MIN || rps.on || !par_worker_on)
        return 0;
    if (rps_ab > 0 && rps_ab_turn)
        return 0;
    const uint64_t RP = rpu_seq[k], cam = lp(RP + 0x10 + 8 * v);
    if (__builtin_expect(g_cull_axis < 0, 0)) {
        g_cull_ab = getenv("MINA_CULL_AB") != NULL;
        g_cull_axis = getenv("MINA_NO_CULL_AXIS") == NULL;
    }
    if (g_cull_ab)
        return 0;
    const uint64_t saved_sp = c->sp, fr = saved_sp - 0x80;
    c->sp = fr;
    CamCache *cc = rpu_cam(c, gm_, cam, fr, &rpu_thr[0], 0);
    c->sp = saved_sp;
    RpsView *S = &rps;
    S->cc = *cc;
    S->axis = cc->axis.ok && g_cull_axis;
    const float *Binv = GP(fr + 0x20);
    S->cp[0] = Binv[12];
    S->cp[1] = Binv[13];
    S->cp[2] = Binv[14];
    memcpy(S->cd, GP(cam + 0x10c), 12);
    {   /* (rpu_view leaves them on the guest stack: the same) */
        float *campos = GP(fr), *camdir = GP(fr + 0x10);
        memcpy(campos, S->cp, 12);
        memcpy(camdir, S->cd, 12);
    }
    S->k = (uint8_t)k;
    S->v = (uint8_t)v;
    S->sortfn = (uint32_t)lp(RP + 0x128);
    S->layers = *(uint8_t *)GP(RP + 0x8);
    S->skip_flag = ((1u << v) & *(uint8_t *)GP(RP + 0x9)) ? 8 : 0;
    S->objs = objs;
    /* the ranges: the first rps_first percent of the objects, the rest in equal parts */
    const uint32_t pages = (uint32_t)lp(RP + 0x130), np = (uint32_t)lp(RP + 0x138);
    uint32_t pg = 0, acc = 0;
    const uint32_t first = (uint32_t)((uint64_t)objs * rps_first / 100);
    for (int ci = 0; ci < RPS_CH; ci++) {
        RpsChunk *C = &S->ch[ci];
        C->pg0 = pg;
        const uint32_t target = ci == 0 ? first : first + (uint32_t)((uint64_t)(objs - first) * ci / (rps_nch - 1));
        uint32_t n = 0;
        while (pg < np && ci < rps_nch && (ci == rps_nch - 1 || acc < target)) {
            const uint32_t m = *(uint16_t *)GP(pages + 0x6660 + 2 * pg);
            acc += m;
            n += m;
            pg++;
        }
        C->pg1 = pg;
        C->n_all = C->n_vis = 0;
        C->slots = 0;
        S->cost[ci] = n + 1;
        rps_reserve(C, n + 1);
    }
    S->on = 1;
    rps_views++;
    return 1;
}
/* after the batch: bounds, lists, count, in page order (here) */
static void rps_join(Ctx *c, uint8_t *gm_)
{
    RpsView *S = &rps;
    S->on = 0;
    const uint64_t RP = rpu_seq[S->k];
    const uint32_t v = S->v;
    const float neg_max = hexf(0xfe7fffff);
    float32x4_t vcc = vdupq_n_f32(0.0f), vce = vdupq_n_f32(neg_max);
    uint32_t N = 0;
    for (int ci = 0; ci < RPS_CH; ci++) {
        const RpsChunk *C = &S->ch[ci];
        for (uint32_t i = 0; i < C->n_vis; i++) {
            const float *box = GP(C->vis_box[i]);
            grow4(&vcc, &vce, vld1q_f32(box), vld1q_f32(box + 3));
        }
        N += C->n_vis;
        rpu_thr[0].slots += C->slots;
    }
    if (__builtin_expect(nan3(vcc, vce), 0)) {   /* (a NaN: again, exactly, chunk after chunk) */
        float bc[4] = { 0.0f, 0.0f, 0.0f, 0.0f }, be[4] = { neg_max, neg_max, neg_max, neg_max };
        for (int ci = 0; ci < RPS_CH; ci++)
            for (uint32_t i = 0; i < S->ch[ci].n_vis; i++)
                grow_bounds_exact(bc, be, GP(S->ch[ci].vis_box[i]), 1);
        vcc = vld1q_f32(bc);
        vce = vld1q_f32(be);
        g_bounds_nan++;
    }
    {
        float ab[8];
        float *abm = GP(RP + 0xb0 + 0x18 * v);
        memcpy(ab, S->ab, sizeof ab);
        abm[0] = ab[0]; abm[1] = ab[1]; abm[2] = ab[2];
        abm[3] = ab[4]; abm[4] = ab[5]; abm[5] = ab[6];
        static int poison = -1;
        if (poison < 0)
            poison = getenv("MINA_POISON_ALLBOUNDS") != NULL;
        if (poison)
            for (int k = 0; k < 6; k++)
                abm[k] = __builtin_nanf("");
        float *vb = GP(RP + 0x150 + 0x18 * v);
        vst1q_f32(ab, vcc);
        vst1q_f32(ab + 4, vce);
        vb[0] = ab[0]; vb[1] = ab[1]; vb[2] = ab[2];
        vb[3] = ab[4]; vb[4] = ab[5]; vb[5] = ab[6];
    }
    const uint32_t cap = (uint32_t)lp(RP + 0x148);
    const int nullsort = S->sortfn == 0x11e0ae4u;
    if (N > cap || N > RPU_MAXN || nullsort || N < 2) {
        /* in scan order, the lists growing where the scan grows them, then the sort as before */
        if (N > cap || N > RPU_MAXN)
            rps_fallback++;
        const uint64_t saved_sp = c->sp;
        c->sp = saved_sp - 0x80;
        uint32_t n = 0, cp = cap;
        uint32_t *keyl = GP(lp(RP + 0x1f0 + 8 * v));
        uint8_t *objl = GP(lp(RP + 0x218 + 8 * v));
        for (int ci = 0; ci < RPS_CH; ci++) {
            const RpsChunk *C = &S->ch[ci];
            for (uint32_t i = 0; i < C->n_vis; i++) {
                if (n == cp) {
                    c->x[0] = RP;
                    c->x[1] = (uint64_t)n * 2;
                    f_1e0ca0(c);
                    cp = (uint32_t)lp(RP + 0x148);
                    keyl = GP(lp(RP + 0x1f0 + 8 * v));
                    objl = GP(lp(RP + 0x218 + 8 * v));
                }
                memcpy((uint8_t *)keyl + 4 * (size_t)n, &C->vis_key[i], 4);
                const uint64_t o64 = C->vis_obj[i];
                memcpy(objl + 8 * (size_t)n, &o64, 8);
                n++;
            }
        }
        c->sp = saved_sp;
        if (!nullsort && N >= 2)
            rpu_sort(gm_, RP, v, N, &rpu_thr[0]);
    } else {
        /* the ranges' runs merged: the smallest key first, a tie to the later range */
        uint8_t *keyl = GP(lp(RP + 0x1f0 + 8 * v));
        uint8_t *objl = GP(lp(RP + 0x218 + 8 * v));
        uint32_t h[RPS_CH] = { 0 };
        if (rps_nch == 2) {
            const RpsChunk *A = &S->ch[0], *B = &S->ch[1];
            const uint64_t *sa = A->srt, *sb = B->srt;
            const uint32_t na = A->n_vis, nb = B->n_vis;
            uint32_t x = 0, y = 0, n = 0;
            while (x < na && y < nb) {
                const uint32_t ka = (uint32_t)(sa[x] >> 32), kb = (uint32_t)(sb[y] >> 32);
                uint32_t kk, o;
                if (kb <= ka) {          /* a tie: the later range first */
                    kk = kb;
                    o = B->vis_obj[~(uint32_t)sb[y++]];
                } else {
                    kk = ka;
                    o = A->vis_obj[~(uint32_t)sa[x++]];
                }
                memcpy(keyl + 4 * (size_t)n, &kk, 4);
                const uint64_t o64 = o;
                memcpy(objl + 8 * (size_t)n, &o64, 8);
                n++;
            }
            for (; x < na; x++, n++) {
                const uint32_t kk = (uint32_t)(sa[x] >> 32);
                const uint64_t o64 = A->vis_obj[~(uint32_t)sa[x]];
                memcpy(keyl + 4 * (size_t)n, &kk, 4);
                memcpy(objl + 8 * (size_t)n, &o64, 8);
            }
            for (; y < nb; y++, n++) {
                const uint32_t kk = (uint32_t)(sb[y] >> 32);
                const uint64_t o64 = B->vis_obj[~(uint32_t)sb[y]];
                memcpy(keyl + 4 * (size_t)n, &kk, 4);
                memcpy(objl + 8 * (size_t)n, &o64, 8);
            }
        } else
        for (uint32_t n = 0; n < N; n++) {
            int best = -1;
            uint32_t bk = 0;
            for (int ci = RPS_CH - 1; ci >= 0; ci--) {
                const RpsChunk *C = &S->ch[ci];
                if (h[ci] == C->n_vis)
                    continue;
                const uint32_t kk = (uint32_t)(C->srt[h[ci]] >> 32);
                if (best < 0 || kk < bk) {
                    best = ci;
                    bk = kk;
                }
            }
            RpsChunk *C = &S->ch[best];
            const uint32_t at = ~(uint32_t)C->srt[h[best]++];
            memcpy(keyl + 4 * (size_t)n, &bk, 4);
            const uint64_t o64 = C->vis_obj[at];
            memcpy(objl + 8 * (size_t)n, &o64, 8);
        }
    }
    memcpy(GP(RP + 0x1c8 + 8 * v), &(uint64_t){ N }, 8);
}

static void render_pass_update(Ctx *c)
{
    GM_BEGIN;
    static int stats = -1;
    if (stats < 0)
        stats = getenv("MINA_RPU_STATS") != NULL;
    if (g_rpu_old < 0)
        g_rpu_old = getenv("MINA_RPU_OLD") != NULL;
    uint64_t t_scan = stats ? now_us() : 0;
    if (stats) {
        rpu.calls++;
        rpu.in_fixed += g_in_fixed;
    }
    const uint64_t RP = c->x[0];
    if (!*(uint8_t *)GP(RP + 0x258))
        return;
    if (stats) {   /* how many passes share their object pages and camera (per 600 calls) */
        static uint32_t keys[600], nk, ndist;
        const uint32_t k = (uint32_t)lp(RP + 0x130) * 31u ^ (uint32_t)lp(RP + 0x10);
        int seen = 0;
        for (uint32_t i = 0; i < nk; i++)
            if (keys[i] == k) {
                seen = 1;
                break;
            }
        if (!seen && nk < 600)
            keys[nk++] = k;
        {   /* would last frame's result do? a hash of what the scan reads */
            static struct { uint32_t rp, h; } last[64];
            static uint32_t same, total;
            uint32_t h = 2166136261u;
            const uint32_t pages = (uint32_t)lp(RP + 0x130), np = (uint32_t)lp(RP + 0x138);
            for (uint32_t pg = 0; pg < np; pg++) {
                const uint32_t left = *(uint16_t *)GP(pages + 0x6660 + 2 * pg);
                if (!left)
                    continue;
                const uint32_t page = (uint32_t)lp(pages + 8 * pg);
                const uint32_t *a = GP(page), *b = GP(page + 0x4800), *f = GP(page + 0x6000);
                for (uint32_t j = 0; j < 2 * left; j++)
                    h = (h ^ a[j]) * 16777619u;
                for (uint32_t j = 0; j < 6 * left; j++)
                    h = (h ^ b[j]) * 16777619u;
                for (uint32_t j = 0; j < 2 * left; j++)
                    h = (h ^ f[j]) * 16777619u;
            }
            const float *cm = GP(lp(RP + 0x10));
            const uint32_t *cmu = (const uint32_t *)cm;
            for (int j = 0; j < 32; j++)
                h = (h ^ cmu[j]) * 16777619u;
            const uint32_t slot = ((uint32_t)RP >> 4) & 63;
            total++;
            if (last[slot].rp == (uint32_t)RP && last[slot].h == h)
                same++;
            last[slot].rp = (uint32_t)RP;
            last[slot].h = h;
            if (total == 600) {
                rt_log("[rpu] %u of 600 passes read the same as last time\n", same);
                same = total = 0;
            }
        }
        if (rpu.calls % 600 == 0) {
            ndist = nk;
            rt_log("[rpu] %u distinct (pages, camera) in 600 calls; pages %#x mask %#x layer %#x\n", ndist,
                   (uint32_t)lp(RP + 0x130), *(uint8_t *)GP(RP + 0x9), *(uint8_t *)GP(RP + 0x8));
            nk = 0;
        }
    }
    uint32_t in_len = 0;
    if (rpu_memo_pre(gm_, RP, &in_len))
        return;
    const uint64_t lists_before = lp(RP + 0x1f0) ^ lp(RP + 0x218) * 3u ^ lp(RP + 0x148) * 7u;
    const uint64_t saved_sp = c->sp, fr = saved_sp - 0x80;    /* campos +0, camdir +0x10, inverse +0x20 */
    c->sp = fr;
    for (uint32_t v = 0; v < 5; v++)
        rpu_view(c, gm_, RP, v, fr, &rpu_thr[0], stats, &t_scan);
    c->sp = saved_sp;
    /* kept unless a list grew during the scan (the inputs gathered before no longer hold) */
    if (in_len && (lp(RP + 0x1f0) ^ lp(RP + 0x218) * 3u ^ lp(RP + 0x148) * 7u) == lists_before)
        rpu_save(gm_, RP, rpu_gbuf, in_len);
    g_rpu_slots += rpu_thr[0].slots;
    rpu_thr[0].slots = 0;
    if (stats && (rpu_hits + rpu_misses) >= 6000) {
        rt_log("[rpu] memo: %u of %u passes from last time\n", rpu_hits, rpu_hits + rpu_misses);
        rpu_hits = rpu_misses = 0;
    }
    if (stats && rpu.calls % 600 == 0) {
        rt_log("[rpu] per call: %.0f objects, %.0f culled, %.0f keyed, %.0f sorted; %.1f us scan, %.1f us sort; %.0f slots, %.2f views, %.0f%% in fixed updates; big sorts %llu, last order kept %llu\n",
               rpu.objs / 600.0, rpu.culled / 600.0, rpu.keyed / 600.0, rpu.sorted / 600.0, rpu.scan_us / 600.0,
               rpu.sort_us / 600.0, rpu.slots / 600.0, rpu.views / 600.0, rpu.in_fixed / 6.0,
               (unsigned long long)rpu.big, (unsigned long long)rpu.reused);
        memset(&rpu, 0, sizeof rpu);
    }
}
/* ---- Game::Update's 26 passes on two cores. Game::Update ends with 26 calls of
 * ycRenderPass::Update, one after another (0x9a0868..0x9a0a3c; its only other caller is 0x1d2378,
 * pass 0x5e9d838). The memory trace of the tower climb (tools/vita/memtrace.py TRACE block
 * ycRenderPass::Update): no pass writes a word another reads or writes, and the game's code between
 * them (after the 15th) writes one word that no pass reads. So at the first one's call all 26 are
 * done: each pass's memo first (here, in their order), then their views (a view: a camera, its own
 * lists, bounds and count) taken in turn by this thread and a worker on another core, the biggest
 * first (the pass at 0x60516a8 holds most of the objects), each thread with its own state
 * (RpuThr); then the 25 calls after it return at once. Only passes whose key function is one of
 * the game's known ones are shared (else the game's code is called): the others are done here,
 * first. A view whose lists fill up on the worker stops there and is done again here after (growing
 * them allocates). The pass at 0x60516a8 has one view (most of the time: ~2.4 ms in the tower's
 * ivy in Vita3K), so this gains little yet. MINA_NO_RPU_PAR=1: one pass at a time, as before.
 * MINA_VERIFY_RPU_PAR=1: every pass of a batch done again here after it, its outputs compared.
 * MINA_FPS: the time of the 26 passes a frame. */
static const uint32_t rpu_seq[26] = {
    0x604e880, 0x604dc80, 0x604eae0, 0x604dee0, 0x604ed40, 0x604e140, 0x604efa0, 0x604e3a0, 0x6050348,
    0x604f200, 0x604e610, 0x60516a8, 0x604f460, 0x604f6c0, 0x604fb80, 0x604fde0, 0x604d6e8, 0x604f920,
    0x604d9c0, 0x604d460, 0x6050040, 0x6039ff0, 0x60453a0, 0x6045600, 0x6045140, 0x6045860,
};
typedef struct { uint8_t k, v, redo, ch; uint32_t cost; } RpuUnit;   /* ch: a range of the split view (0xff: none) */
static RpuUnit rpu_units[26 * 5 + 8];
static uint8_t *rpu_pend[26];            /* each pass's inputs for its memo (rpu_gbuf serves one pass) */
static uint32_t rpu_pend_cap[26], rpu_in_len[26];
static uint64_t rpu_lists_before[26];
static uint8_t rpu_did[26];              /* done by the batch: 1 here at once, 2 by views */
static int rpu_next_call;                /* the next of rpu_seq's calls already done (0: no batch) */
static volatile uint32_t rpu_by_worker, rpu_units_all;   /* views done by the worker, all (MINA_FPS) */
static uint64_t rpu_t_pre, rpu_t_mine, rpu_t_wait, rpu_t_post;   /* (MINA_FPS) */
/* ---- A worker on another core for the game thread's work proven independent (the memory trace,
 * tools/vita/memtrace.py): par_run(c, fn, n) runs fn(c, i, thread) for i < n, the units taken in
 * turn by the game thread (0) and the worker (1), and returns when all are done. The worker has its
 * own guest stack and Ctx; fn must keep any state of its own per thread. A claim is made against
 * the job's number, so a worker late for one job takes nothing of the next. Vita only (else all
 * here); MINA_NO_PAR=1: no worker. */
typedef void (*ParFn)(Ctx *c, int i, int thr);
static volatile ParFn par_fn;
/* job number << 22 | units << 11 | next unit */
static volatile uint32_t par_claim;
static volatile uint32_t par_ndone, par_by_worker;
static int par_worker_on = -1;     /* (declared above: rps_setup) */
static int par_take(uint32_t job)
{
    uint32_t v = __atomic_load_n(&par_claim, __ATOMIC_ACQUIRE);
    for (;;) {
        if ((v >> 22) != job || (v & 0x7ff) >= (v >> 11 & 0x7ff))
            return -1;
        if (__atomic_compare_exchange_n(&par_claim, &v, v + 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return (int)(v & 0x7ff);
    }
}
#if defined(__vita__)
#include <psp2/kernel/threadmgr.h>
#include <malloc.h>
static SceUID par_sem = -1;
static uint32_t par_wtls, par_wtid;
static int par_worker_main(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    Ctx *wc = memalign(64, sizeof *wc);
    memset(wc, 0, sizeof *wc);
    const uint32_t stk = rt_alloc(0x10000, 16);
    wc->stack_lo = stk;
    wc->stack_hi = stk + 0x10000;
    wc->sp = stk + 0x10000 - 0x100;
    wc->tls_base = par_wtls;
    wc->thread_id = par_wtid;
    g_par_wc = wc;
    for (;;) {
        {
            void ains_snapshot(int k);
            ains_snapshot(2);
        }
        if (sceKernelWaitSema(par_sem, 1, NULL) < 0)
            break;
        const uint32_t job = __atomic_load_n(&par_claim, __ATOMIC_ACQUIRE) >> 22;
        const int bd = g_bd > 0, tag = par_tag;
        const uint64_t tw = bd ? now_us() : 0;
        int i, took = 0;
        while ((i = par_take(job)) >= 0) {
            wc->sp = stk + 0x10000 - 0x100;
            par_fn(wc, i, 1);           /* (the job is still this one: it cannot end before this unit) */
            par_by_worker++;
            took++;
            __atomic_fetch_add(&par_ndone, 1, __ATOMIC_RELEASE);
        }
        if (bd) {
            bd_w_wakes[tag]++;
            bd_w_lat[tag] += tw - bd_par_t_sig;
            if (tag == 0)
                bd_h(&bd_h_wlat, tw - bd_par_t_sig);
            bd_w_busy[tag] += now_us() - tw;
            bd_w_units[tag] += (uint64_t)took;
            if (!took)
                bd_w_late[tag]++;
        }
    }
    return 0;
}
#endif
/* MINA_AFFINITY=key=val,...: the background threads' cores, for tests on the console (unset:
 * as before). Cores as a mask of the game's three (1 core 0, 2 core 1, 4 core 2): dec (the two
 * Ogg decoders, default 5), mix (the mixer, default 4), par (the game thread's worker, default
 * 4); decprio: the decoders' priority below their own (default 8). -1: not given. */
int rt_affinity(const char *key)
{
    const char *v = getenv("MINA_AFFINITY");
    const size_t n = strlen(key);
    for (const char *q = v; q && *q;) {
        if (!strncmp(q, key, n) && q[n] == '=')
            return atoi(q + n + 1);
        q = strchr(q, ',');
        q = q ? q + 1 : NULL;
    }
    return -1;
}
static void par_start(Ctx *c)
{
    if (par_worker_on >= 0)
        return;
    par_worker_on = 0;
#if defined(__vita__)
    if (getenv("MINA_NO_PAR"))
        return;
    par_wtls = c->tls_base;
    par_wtid = c->thread_id;
    par_sem = sceKernelCreateSema("mina_par", 0, 0, 255, NULL);
    int rt_background_cores(void);
    const int am = rt_affinity("par");
    const int cores = am > 0 ? (am & 7) << 16 : rt_background_cores() ? rt_background_cores() : SCE_KERNEL_CPU_MASK_USER_2;
    const int prio = sceKernelGetThreadCurrentPriority();
    const SceUID t = par_sem >= 0 ? sceKernelCreateThread("mina_par", par_worker_main, prio, 0x10000, 0, cores, NULL) : -1;
    par_worker_on = t >= 0 && sceKernelStartThread(t, 0, NULL) >= 0;
    rt_log("[thread] worker for the game thread: %s (cores %#x, priority %d)\n", par_worker_on ? "on" : "FAILED", cores, prio);
#else
    (void)c;
#endif
}
volatile int g_par_active;     /* par_run with the worker (MINA_VERIFY_URF=2's log) */
static int g_par_wait_on;         /* (MINA_RPU_SPLIT_AB) the game thread's instructions waiting for the worker */
static uint64_t g_par_wait_ins;
static void par_run(Ctx *c, ParFn fn, int n)
{
    static uint32_t job;
    par_start(c);
    if (n > 0x7ff)
        rt_fatal("par_run: %d units", n);
    const int bd = g_bd > 0, tag = par_tag;
    const uint64_t ta = bd ? bd_now() : 0;
    if (bd) {
        bd_par_n[tag]++;
        bd_par_units[tag] += (uint64_t)n;
    }
    if (!par_worker_on || n < 2) {
        const uint64_t sp = c->sp;
        for (int i = 0; i < n; i++) {
            c->sp = sp;
            fn(c, i, 0);
        }
        c->sp = sp;
        if (bd) {
            const uint64_t us = bd_now() - ta;
            bd_par_us[tag] += us;
            bd_par_mine[tag] += us;
        }
        return;
    }
    job = (job + 1) & 0x3ff;
    par_fn = fn;
    __atomic_store_n(&par_ndone, 0, __ATOMIC_RELAXED);
    if (bd)
        bd_par_t_sig = ta;
    __atomic_store_n(&par_claim, job << 22 | (uint32_t)n << 11, __ATOMIC_RELEASE);
#if defined(__vita__)
    g_par_active = 1;
    sceKernelSignalSema(par_sem, 1);
#endif
    int i, mine = 0;
    const uint64_t sp = c->sp;
    while ((i = par_take(job)) >= 0) {
        c->sp = sp;
        fn(c, i, 0);
        mine++;
    }
    c->sp = sp;
    __atomic_fetch_add(&par_ndone, (uint32_t)mine, __ATOMIC_RELEASE);
    const uint64_t tb = bd ? bd_now() : 0;
    const uint64_t wi0 = g_par_wait_on ? v3k_icount() : 0;
    while (__atomic_load_n(&par_ndone, __ATOMIC_ACQUIRE) < (uint32_t)n)
        __asm__ volatile("yield");
    if (g_par_wait_on)
        g_par_wait_ins += v3k_icount() - wi0;
    if (bd) {
        const uint64_t tc = bd_now();
        bd_par_us[tag] += tc - ta;
        bd_par_mine[tag] += tb - ta;
        bd_par_wait[tag] += tc - tb;
        if (tag == 0)
            bd_h(&bd_h_pwait, tc - tb);
    }
    g_par_active = 0;
}

/* par_run for the other files (tower.c): kind, PAR_KINDS' index (MINA_BREAKDOWN's lines) */
void rt_par_run(Ctx *c, void (*fn)(Ctx *c, int i, int thr), int n, int kind)
{
    par_tag = kind;
    par_run(c, fn, n);
}

/* MINA_BREAKDOWN: Game::Update's views by their rank (0: the biggest, taken first; 1; the others):
 * instructions (the icount app), those of the sort, objects of the pass, visible ones, which thread */
static uint64_t rpu_r_ic[3], rpu_r_sort[3], rpu_r_objs[3], rpu_r_vis[3], rpu_r_n[3], rpu_r_gt[3];
static void rpu_par_unit(Ctx *c, int i, int thr)
{
    GM_BEGIN;
    RpuUnit *u = &rpu_units[i];
    if (u->ch != 0xff) {
        if (u->ch == 0x80)
            rps_allbounds(gm_);
        else
            rps_scan(gm_, u->ch);
        if (thr)
            rpu_by_worker++;
        return;
    }
    const uint64_t saved_sp = c->sp, fr = saved_sp - 0x80;
    c->sp = fr;
    uint64_t t = 0;
    const int bd = g_bd > 0;
    const uint64_t ic0 = bd ? v3k_icount() : 0;
    if (bd)
        rpu_sort_ic[thr] = 0;
    u->redo = rpu_view(c, gm_, rpu_seq[u->k], u->v, fr, &rpu_thr[thr], 0, &t);
    if (bd) {
        const int r = i < 2 ? i : 2;
        rpu_r_ic[r] += v3k_icount() - ic0;
        rpu_r_sort[r] += rpu_sort_ic[thr];
        rpu_r_objs[r] += u->cost - 1;
        rpu_r_vis[r] += lp(rpu_seq[u->k] + 0x1c8 + 8 * u->v);
        rpu_r_n[r]++;
        rpu_r_gt[r] += !thr;
        if (i == 0) {
            static uint32_t seen;
            if (seen++ % 4096 == 0)
                rt_log("[bd] the biggest view: pass %u (%#x) view %u, %u objects\n", u->k, rpu_seq[u->k], u->v, u->cost - 1);
        }
    }
    if (thr)
        rpu_by_worker++;
    c->sp = saved_sp;
}
static void rpu_rank_report(int frames)
{
    static const char *const rn[3] = { "the biggest", "the second", "the others" };
    for (int r = 0; r < 3; r++) {
        if (!rpu_r_n[r])
            continue;
        const double N = (double)rpu_r_n[r];
        rt_log("[bd] Game::Update's views, %s: %.2f a frame, each %.1f k instructions (sort %.1f k), %.0f objects, %.0f visible; "
               "%.0f%% on the game thread\n", rn[r], N / frames, rpu_r_ic[r] / N / 1000, rpu_r_sort[r] / N / 1000,
               rpu_r_objs[r] / N, rpu_r_vis[r] / N, 100.0 * rpu_r_gt[r] / N);
        rpu_r_ic[r] = rpu_r_sort[r] = rpu_r_objs[r] = rpu_r_vis[r] = rpu_r_n[r] = rpu_r_gt[r] = 0;
    }
}
static void rpu_run_pass(Ctx *c, uint64_t P)
{
    GM_BEGIN;
    const uint64_t saved_sp = c->sp, fr = saved_sp - 0x80;
    c->sp = fr;
    uint64_t t = 0;
    for (uint32_t v = 0; v < 5; v++)
        rpu_view(c, gm_, P, v, fr, &rpu_thr[0], 0, &t);
    c->sp = saved_sp;
}
/* the outputs of a pass (its fields, the views' lists), done again here and compared */
static void rpu_verify_pass(Ctx *c, uint64_t P)
{
    GM_BEGIN;
    static uint32_t checked, bad;
    static uint8_t mine[0x260], mo[5][4096 * 8], mk[5][4096 * 4];
    uint32_t cnt[5];
    memcpy(mine, GP(P), sizeof mine);
    for (int v = 0; v < 5; v++) {
        cnt[v] = lp(P + 0x10 + 8 * v) ? (uint32_t)lp(P + 0x1c8 + 8 * v) : 0;
        if (cnt[v] > 4096)
            cnt[v] = 4096;
        if (cnt[v]) {
            memcpy(mo[v], GP(lp(P + 0x218 + 8 * v)), 8 * cnt[v]);
            memcpy(mk[v], GP(lp(P + 0x1f0 + 8 * v)), 4 * cnt[v]);
        }
    }
    rpu_run_pass(c, P);
    checked++;
    int diff = memcmp(mine, GP(P), sizeof mine) != 0;
    for (int v = 0; v < 5 && !diff; v++)
        if (cnt[v] && (memcmp(mo[v], GP(lp(P + 0x218 + 8 * v)), 8 * cnt[v]) ||
                       memcmp(mk[v], GP(lp(P + 0x1f0 + 8 * v)), 4 * cnt[v])))
            diff = 2;
    if (diff && bad++ < 10) {
        unsigned i = 0;
        while (i < sizeof mine && mine[i] == ((uint8_t *)GP(P))[i])
            i++;
        rt_log("[verify] render pass %#llx on two cores differs (%s, first byte %#x)\n", (unsigned long long)P,
               diff == 2 ? "lists" : "pass", i);
    }
    if ((checked & 0x3ff) == 0)
        rt_log("[verify] render passes on two cores: %u checked, %u differ\n", checked, bad);
}
/* ycRenderPass::Update's call: 1 when the batch did (or does now) this pass */
static int rpu_batch(Ctx *c)
{
    static int off = -1, verify;
    static uint32_t calls;
    const uint64_t RP = c->x[0];
    if (rpu_next_call) {
        if (RP == rpu_seq[rpu_next_call]) {
            if (++rpu_next_call == 26)
                rpu_next_call = 0;
            return 1;
        }
        /* (not seen: the calls are in Game::Update's code, one after another) */
        rt_log("[rpu] pass %#llx called where %#x was expected: one pass at a time from now on\n",
               (unsigned long long)RP, rpu_seq[rpu_next_call]);
        rpu_next_call = 0;
        off = 1;
        return 0;
    }
    if (RP != rpu_seq[0])
        return 0;
    if (off < 0) {
        off = getenv("MINA_NO_RPU_PAR") != NULL || getenv("MINA_RPU_STATS") != NULL;
        verify = getenv("MINA_VERIFY_RPU_PAR") != NULL;
        rt_log("[rpu] Game::Update's passes: %s%s\n", off ? "one at a time" : "by view on two cores",
               verify ? " (verified)" : "");
    }
    if (off || calls++ < 3)            /* (the first ones one at a time: the natives' statics set up) */
        return 0;
    GM_BEGIN;
    const uint64_t t0 = now_us();
    int nu = 0, big = 0;
    if (rps_ab < 0) {
        rps_ab = getenv("MINA_RPU_SPLIT_AB") != NULL;
        rps_ab_min = rps_ab ? atoi(getenv("MINA_RPU_SPLIT_AB")) : 0;
    }
    for (int k = 0; k < 26; k++) {
        const uint64_t P = rpu_seq[k];
        rpu_did[k] = 0;
        if (!*(uint8_t *)GP(P + 0x258))
            continue;
        uint32_t in_len;
        rpu_did[k] = 1;
        if (rpu_memo_pre(gm_, P, &in_len)) {
            rpu_in_len[k] = 0;
            continue;
        }
        if (in_len) {           /* (the next pass's gather reuses rpu_gbuf) */
            if (rpu_pend_cap[k] < in_len) {
                rpu_pend_cap[k] = in_len + 4096;
                rpu_pend[k] = realloc(rpu_pend[k], rpu_pend_cap[k]);
            }
            memcpy(rpu_pend[k], rpu_gbuf, in_len);
        }
        rpu_in_len[k] = in_len;
        rpu_lists_before[k] = lp(P + 0x1f0) ^ lp(P + 0x218) * 3u ^ lp(P + 0x148) * 7u;
        uint32_t objs = 0;
        const uint32_t pages = (uint32_t)lp(P + 0x130), np = (uint32_t)lp(P + 0x138);
        for (uint32_t pg = 0; pg < np; pg++)
            objs += *(uint16_t *)GP(pages + 0x6660 + 2 * pg);
        if (objs >= (uint32_t)rps_ab_min && objs >= RPS_MIN && rpu_known_sort((uint32_t)lp(P + 0x128)))
            big = 1;
        if (!rpu_known_sort((uint32_t)lp(P + 0x128))) {
            rpu_run_pass(c, P);
            continue;
        }
        rpu_did[k] = 2;
        for (uint32_t v = 0; v < 5; v++) {
            if (!lp(P + 0x10 + 8 * v))
                continue;
            const int split = rps_setup(c, gm_, k, v, objs);
            for (int ch = 0; ch < (split ? rps_nch + 1 : 1); ch++) {
                const uint32_t cost = !split ? objs + 1 : ch < rps_nch ? rps.cost[ch] : objs / 4 + 1;
                int at = nu++;
                while (at && rpu_units[at - 1].cost < cost) {    /* the biggest first, else in order */
                    rpu_units[at] = rpu_units[at - 1];
                    at--;
                }
                rpu_units[at] = (RpuUnit){ (uint8_t)k, (uint8_t)v, 0,
                                           !split ? 0xff : ch < rps_nch ? (uint8_t)ch : 0x80, cost };
            }
        }
    }
    rpu_units_all += nu;
    const uint64_t t1 = now_us();
    const uint64_t i1 = rps_ab > 0 ? v3k_icount() : 0;
    g_par_wait_on = rps_ab > 0;
    g_par_wait_ins = 0;
    const uint32_t byw0 = rpu_by_worker;
    par_tag = 1;
    par_run(c, rpu_par_unit, nu);
    if (rps.on) {
        const uint64_t j0 = rps_ab > 0 ? v3k_icount() : 0;
        rps_join(c, gm_);
        if (rps_ab > 0)
            rps_ab_join += v3k_icount() - j0;
    }
    const uint64_t t2 = now_us();
    for (int u = 0; u < nu; u++)          /* the views whose lists were full on the worker */
        if (rpu_units[u].redo) {
            rpu_units[u].redo = 0;
            rpu_by_worker--;
            rpu_par_unit(c, u, 0);
        }
    const uint64_t t3 = now_us();
    rpu_t_pre += t1 - t0;
    rpu_t_mine += t2 - t1;
    if (rps_ab > 0 && big) {
        const int m = rps_ab_turn;
        rps_ab_us[m] += t2 - t1;
        rps_ab_ins[m] += v3k_icount() - i1 - g_par_wait_ins;
        rps_ab_wait[m] += g_par_wait_ins;
        rps_ab_units[m] += nu;
        rps_ab_wunits[m] += rpu_by_worker - byw0;
        if (++rps_ab_n[m] == 256 && rps_ab_n[!m] >= 256) {
            rt_log("[rpu] split by turns, per batch with a big view: split %.3f ms, %.0f instructions on the game "
                   "thread (the join %.0f); not split %.3f ms, %.0f instructions (%llu split views, %llu by the scan's order)\n",
                   rps_ab_us[0] / 256000.0, rps_ab_ins[0] / 256.0, rps_ab_join / 256.0, rps_ab_us[1] / 256000.0,
                   rps_ab_ins[1] / (double)rps_ab_n[1], (unsigned long long)rps_views, (unsigned long long)rps_fallback);
            memset(rps_ab_us, 0, sizeof rps_ab_us);
            memset(rps_ab_ins, 0, sizeof rps_ab_ins);
            rt_log("[rpu]   waiting for the worker: split %.0f instructions, not split %.0f; units %.1f (worker %.1f) and %.1f "
                   "(worker %.1f)\n", rps_ab_wait[0] / 256.0, rps_ab_wait[1] / (double)rps_ab_n[1], rps_ab_units[0] / 256.0,
                   rps_ab_wunits[0] / 256.0, rps_ab_units[1] / (double)rps_ab_n[1], rps_ab_wunits[1] / (double)rps_ab_n[1]);
            memset(rps_ab_wait, 0, sizeof rps_ab_wait);
            memset(rps_ab_units, 0, sizeof rps_ab_units);
            memset(rps_ab_wunits, 0, sizeof rps_ab_wunits);
            memset(rps_ab_n, 0, sizeof rps_ab_n);
            rps_ab_join = 0;
        }
    }
    g_par_wait_on = 0;
    if (rps_ab > 0)
        rps_ab_turn = !rps_ab_turn;
    rpu_t_wait += t3 - t2;
    for (int k = 0; k < 26; k++) {
        const uint64_t P = rpu_seq[k];
        if (rpu_did[k] && rpu_in_len[k] &&
            (lp(P + 0x1f0) ^ lp(P + 0x218) * 3u ^ lp(P + 0x148) * 7u) == rpu_lists_before[k])
            rpu_save(gm_, P, rpu_pend[k], rpu_in_len[k]);
    }
    g_rpu_slots += rpu_thr[0].slots + rpu_thr[1].slots;
    rpu_thr[0].slots = rpu_thr[1].slots = 0;
    if (verify)
        for (int k = 0; k < 26; k++)
            if (rpu_did[k] == 2)
                rpu_verify_pass(c, rpu_seq[k]);
    g_rpu_slots += rpu_thr[0].slots;
    rpu_thr[0].slots = 0;
    rpu_t_post += now_us() - t3;
    rpu_next_call = 1;
    return 1;
}
void nat__ZN12ycRenderPass6UpdateEv(Ctx *c)
{
    THR_AUDIT(c);
    static int off = -1;
    if (off < 0)
        off = getenv("MINA_NO_NATIVE_RPU") != NULL;
    if (off) {
        f_1e13ac_orig(c);
        return;
    }
    {   /* MINA_TEST_ABORT=s: abort() s seconds into the game (rt_exit_process through the wrap);
         * MINA_TEST_ABORT_OLD=1: newlib's own abort (__real_abort), as before */
        static int tab = -1, old;
        static uint64_t t0;
        if (tab < 0) {
            const char *v = getenv("MINA_TEST_ABORT");
            tab = v ? atoi(v) : 0;
            old = getenv("MINA_TEST_ABORT_OLD") != NULL;
            t0 = now_us();
        }
        if (tab > 0 && now_us() - t0 > (uint64_t)tab * 1000000u) {
            rt_log("[test] abort() after %d s (MINA_TEST_ABORT%s)\n", tab, old ? ", newlib's" : "");
#if defined(__vita__)
            void __real_abort(void);
            if (old)
                __real_abort();
#endif
            abort();
        }
    }
    /* MINA_FPS: the time of Game::Update's 26 passes, from the first one's call to the last one's
     * return, per frame (every 120 frames) */
    static int timed = -1;
    static uint64_t t_first, t_sum, t_max, t_n;
    if (timed < 0)
        timed = getenv("MINA_FPS") != NULL;
    const uint64_t RP0 = c->x[0];
    if (timed && RP0 == rpu_seq[0])
        t_first = now_us();
    if (!verify_xform() && rpu_batch(c)) {
        if (timed && RP0 == rpu_seq[25])
            goto timed_end;
        return;
    }
    if (timed && RP0 == rpu_seq[25]) {
        render_pass_update(c);
    timed_end:;
        const uint64_t d = now_us() - t_first;
        t_sum += d;
        t_max = d > t_max ? d : t_max;
        if (++t_n == 120) {
            rt_log("[rpu] Game::Update's 26 passes: %.3f ms a frame (worst %.3f); views by the worker %u of %u; bounds grown again (a NaN) %u\n",
                   t_sum / 120000.0, t_max / 1000.0, rpu_by_worker, rpu_units_all, g_bounds_nan);
            rt_log("[rpu]   memos and passes done here first %.3f ms, views here %.3f, waiting %.3f, memos kept %.3f\n",
                   rpu_t_pre / 120000.0, rpu_t_mine / 120000.0, rpu_t_wait / 120000.0, rpu_t_post / 120000.0);
            rpu_by_worker = rpu_units_all = 0;
            rpu_t_pre = rpu_t_mine = rpu_t_wait = rpu_t_post = 0;
            t_sum = t_max = t_n = 0;
        }
        return;
    }
    if (verify_xform()) {
        /* the pass and the view lists it writes */
        static uint8_t before[0x260], mine[0x260];
        static uint32_t checked, bad, nb_n;
        const uint64_t RP = c->x[0];
        /* MINA_VERIFY_NANBOX=1 (with MINA_VERIFY_XFORM): every 8th call one value of the first
         * object's box (the first page's) made a NaN or an infinity, by turns: negative and positive
         * quiet NaNs with payloads, a signaling NaN, +-inf (inf - inf), both of a center and its
         * extent; put back after the two runs */
        static int nbt = -1;
        if (nbt < 0)
            nbt = getenv("MINA_VERIFY_NANBOX") != NULL;
        uint8_t *const gm_ = g_mem;
        uint32_t nb_at = 0, nb_old[6];
        if (nbt && (checked & 7) == 0 && lp(RP + 0x138)) {
            const uint32_t page = (uint32_t)lp(lp(RP + 0x130));
            for (uint32_t j = 0; j < 256 && !nb_at; j++)
                if (lp(page + 8 * j))
                    nb_at = page + 0x4800 + 0x18 * j;
            if (nb_at) {
                static const uint32_t val[] = { 0xffc00000u, 0x7fc00000u, 0xffc12345u, 0x7fc00abcu, 0xff800001u,
                                                0x7f800000u, 0xff800000u };
                static uint32_t turn;
                uint32_t *b = (uint32_t *)G(nb_at);
                memcpy(nb_old, b, 24);
                const uint32_t t = turn++;
                b[t % 6] = val[t / 6 % 7];
                if (t % 5 == 0)                  /* (and another one of the same axis: two NaNs) */
                    b[(t % 6 + 3) % 6] = val[(t / 6 + 2) % 7];
            }
        }
        memcpy(before, G(RP), sizeof before);
        Ctx save = *c;
        render_pass_update(c);
        memcpy(mine, G(RP), sizeof mine);
        uint64_t lists[5][2];
        static uint8_t mo[5][4096 * 8], mk[5][4096 * 4];
        uint32_t cnt[5];
        for (int v = 0; v < 5; v++) {
            cnt[v] = ld_ptr(RP + 0x10 + 8 * v) ? (uint32_t)ld_ptr(RP + 0x1c8 + 8 * v) : 0;
            if (cnt[v] > 4096) cnt[v] = 4096;
            lists[v][0] = ld_ptr(RP + 0x218 + 8 * v);
            lists[v][1] = ld_ptr(RP + 0x1f0 + 8 * v);
            if (cnt[v]) {
                memcpy(mo[v], G(lists[v][0]), 8 * cnt[v]);
                memcpy(mk[v], G(lists[v][1]), 4 * cnt[v]);
            }
        }
        /* the lists grew (reallocated): the game's code would free them again */
        if (memcmp(before + 0x1f0, mine + 0x1f0, 0x60) != 0) {
            if (nb_at)
                memcpy(G(nb_at), nb_old, 24);
            return;
        }
        memcpy(G(RP), before, sizeof before);
        *c = save;
        f_1e13ac_orig(c);
        if (nb_at) {
            memcpy(G(nb_at), nb_old, 24);
            nb_n++;
        }
        checked++;
        int diff = memcmp(mine, G(RP), sizeof mine) != 0;
        for (int v = 0; v < 5 && !diff; v++)
            if (cnt[v] && (memcmp(mo[v], G(ld_ptr(RP + 0x218 + 8 * v)), 8 * cnt[v]) ||
                           memcmp(mk[v], G(ld_ptr(RP + 0x1f0 + 8 * v)), 4 * cnt[v])))
                diff = 2;
        if (diff && bad++ < 10) {
            size_t i = 0;
            while (i < sizeof mine && mine[i] == ((uint8_t *)G(RP))[i])
                i++;
            rt_log("[verify] RenderPass::Update differs (%s, first byte %#x)\n", diff == 2 ? "lists" : "pass", (unsigned)i);
            if (i >= 0xb0 && i < 0x180) {
                const size_t o = 0xb0 + (i - 0xb0) / 0x18 * 0x18;
                const uint32_t *a = (const uint32_t *)(mine + o), *b = (const uint32_t *)((uint8_t *)G(RP) + o);
                rt_log("[verify]   mine %08x %08x %08x %08x %08x %08x\n[verify]   game %08x %08x %08x %08x %08x %08x\n",
                       a[0], a[1], a[2], a[3], a[4], a[5], b[0], b[1], b[2], b[3], b[4], b[5]);
            }
        }
        if ((checked & 0x3ff) == 0)
            rt_log("[verify] RenderPass::Update: %u calls checked, %u differ (%u with a NaN or inf put in a box)\n", checked, bad, nb_n);
        return;
    }
    render_pass_update(c);
}

/* ---- ycInputState::UpdateDerivedState ---------------------------------------------------------
 * For two arrays of inputs (43 at +0x2f4, 137 at +0x650): the value when just
 * pressed, the time held when just released, the time held; three groups of
 * five (26-30, 31-35, 36-40 of the first) summed up; then this frame's values
 * become the previous ones. s0 = dt. */
void f_a3a00_orig(Ctx *c);
static void input_array(uint8_t *cur, uint8_t *prev, uint8_t *pressed, uint8_t *hold, uint8_t *released, int n,
                        float dt)
{
    for (int i = 0; i < n; i++) {
        float cv, pv, h;
        memcpy(&cv, cur + 4 * i, 4);
        memcpy(&pv, prev + 4 * i, 4);
        memcpy(&h, hold + 4 * i, 4);
        const float p = (pv == 0.0f && cv > 0.0f) ? cv : 0.0f;
        const float r = (pv > 0.0f && !(cv > 0.0f)) ? h : 0.0f;
        const float nh = cv > 0.0f ? h + dt : 0.0f;
        memcpy(pressed + 4 * i, &p, 4);
        memcpy(released + 4 * i, &r, 4);
        memcpy(hold + 4 * i, &nh, 4);
    }
}
/* all bytes zero (n a multiple of 4) */
static inline int all_zero(const uint8_t *p, size_t n)
{
    uint32_t acc = 0;
    for (size_t i = 0; i < n; i += 4) {
        uint32_t w;
        memcpy(&w, p + i, 4);
        acc |= w;
    }
    return acc == 0;
}
static void update_derived_state(Ctx *c)
{
    CALLS(1);
    uint8_t *s = G(c->x[0]);
    const float dt = c->v[0].f[0];
    uint8_t *a = s + 0x2f4;
    /* an idle input state (most are the enemies'): every value, previous value, press, hold and
     * release +0 gives all of them +0 again (and the groups' flags and maxima +0): nothing to do */
    if (all_zero(s + 0x2f4, 0x35c) && all_zero(s + 0x650, 0xab4) && all_zero(s + 0x1104, 0x24)) {
        CALLS(18);
        return;
    }
    input_array(a, a + 0xac, a + 0x158, a + 0x204, a + 0x2b0, 43, dt);
    input_array(s + 0x650, s + 0x874, s + 0xa98, s + 0xcbc, s + 0xee0, 137, dt);
    const float one = 1.0f, zero = 0.0f;
    for (int g = 0; g < 3; g++) {
        memcpy(s + 0x1104 + 4 * g, &zero, 4);
        memcpy(s + 0x111c + 4 * g, &zero, 4);
        float m = 0.0f;
        for (int k = 0; k < 5; k++) {
            const int i = 26 + 5 * g + k;
            float p, h, r;
            memcpy(&p, a + 0x158 + 4 * i, 4);
            memcpy(&h, a + 0x204 + 4 * i, 4);
            memcpy(&r, a + 0x2b0 + 4 * i, 4);
            if (p > 0.0f)
                memcpy(s + 0x1104 + 4 * g, &one, 4);
            m = k == 0 ? fmax_f32(h, 0.0f) : (m > h ? m : h);
            if (r > 0.0f)
                memcpy(s + 0x111c + 4 * g, &one, 4);
        }
        memcpy(s + 0x1110 + 4 * g, &m, 4);
    }
    memcpy(a + 0xac, a, 0xac);
    memcpy(s + 0x874, s + 0x650, 0x224);
}
void nat__ZN12ycInputState18UpdateDerivedStateEf(Ctx *c)
{
    THR_AUDIT(c);
    if (verify_xform()) {
        static uint8_t before[0x1130], mine[0x1130];
        static uint32_t checked, bad;
        uint8_t *s = G(c->x[0]);
        memcpy(before, s, sizeof before);
        Ctx save = *c;
        update_derived_state(c);
        memcpy(mine, s, sizeof mine);
        memcpy(s, before, sizeof before);
        *c = save;
        f_a3a00_orig(c);
        checked++;
        if (memcmp(mine, s, sizeof mine) != 0 && bad++ < 10) {
            size_t i = 0;
            while (mine[i] == s[i])
                i++;
            rt_log("[verify] UpdateDerivedState differs at %#zx\n", i);
        }
        if ((checked & 0xfff) == 0)
            rt_log("[verify] UpdateDerivedState: %u calls checked, %u differ\n", checked, bad);
        return;
    }
    update_derived_state(c);
}

/* ---- ycCutterAnimComponent::UpdateFrame -------------------------------------------------------
 * x0 component, s0 dt, w1 whether to update the render frame. The clock (after
 * a start delay at +0x1c4) times the speed (+0x178) moves the times at +0x15c,
 * +0x164, +0x168; the frame index (+0x158) steps over the frame durations of
 * the current animation (+0x17c), forward or backward, looping (+0x170 loops
 * left, +0x16c loops done) or stopping at the end. If the frame changed (+0x174)
 * and w1: UpdateRenderFrame. */
void f_d3b20_orig(Ctx *c);
void f_d3d2c(Ctx *c);            /* ycCutterAnimComponent::UpdateRenderFrame */
/* the frame index's steps (loops > 0): 1 if it changed */
static __attribute__((noinline)) int frame_steps(uint8_t *gm_, const uint64_t O, const float speed, float t,
                                                 uint32_t loops)
{
    int changed = 0;
    const uint64_t anims = lp(lp(lp(O + 0x40) + 0x10) + 0x30);
    const uint32_t an = rt_ld32(GP(O + 0x17c));
    const uint64_t A = anims + 0x38 * (uint64_t)an;
    const uint64_t frames0 = lp(A + 0x20);
    uint32_t fi = rt_ld32(GP(O + 0x158));
    uint64_t fr = frames0 + 0x18 * (uint64_t)fi;
    int32_t wraps = 4;
    const float eps = hexf(0xb8d1b717);
    for (;;) {
        int dir;
        const float dur = ldfp(fr + 4);
        if (speed >= 0.0f && t >= dur + eps) {
            t = t - dur;
            dir = 1;
        } else if (speed < 0.0f && t <= -(dur + eps)) {
            t = dur + t;
            dir = -1;
        } else {
            break;
        }
        stfp(O + 0x168, t);
        fi = fi + (uint32_t)dir;
        rt_st32(GP(O + 0x158), fi);
        *(uint8_t *)GP(O + 0x174) = 1;
        changed = 1;
        const uint64_t count = ld_ptr(A + 0x18) >> 34;
        if ((uint64_t)fi < count) {
            fr = frames0 + 0x18 * (uint64_t)fi;
            if (!loops || wraps < 0)
                break;
            continue;
        }
        /* past the end: one loop less */
        if ((int32_t)(loops - 1) >= 0) {
            loops = loops - 1;
            rt_st32(GP(O + 0x170), loops);
        }
        if (!loops) {
            const uint32_t idx = (speed >= 0.0f || speed != speed) ? (uint32_t)count - 1 : 0u;
            rt_st32(GP(O + 0x158), idx);
            changed = frames0 + 0x18 * (uint64_t)idx != fr;
            *(uint8_t *)GP(O + 0x174) = (uint8_t)changed;
            break;
        }
        fi = speed < 0.0f ? (uint32_t)count - 1 : 0u;
        rt_st32(GP(O + 0x158), fi);
        stfp(O + 0x164, t);
        rt_st32(GP(O + 0x16c), rt_ld32(GP(O + 0x16c)) + 1);
        *(uint8_t *)GP(O + 0x174) = 1;
        if (count == 1)
            break;
        wraps--;
        fr = frames0 + 0x18 * (uint64_t)fi;
        if (wraps < 0)
            break;
    }
    return changed;
}
#ifdef MINA_PROBE
int pr_live(void);
void pr_seg(int k, const char *name, uint64_t d);
static int uf_p = -1;
#endif
static void update_frame(Ctx *c)
{
    CALLS(2);
#ifdef MINA_PROBE
    if (uf_p < 0)
        uf_p = pr_live();
#endif
    GM_BEGIN;
    const uint64_t O = c->x[0];
    float dt = c->v[0].f[0];
    float adv = 0.0f;
    if (!*(uint8_t *)GP(O + 0x1ca)) {
        const float delay = ldfp(O + 0x1c4);
        if (delay == 0.0f) {
            adv = dt;
        } else {
            float left = delay - dt;
            left = (left > 0.0f || left != left) ? left : 0.0f;      /* fcsel ls: <= 0 gives 0 */
            stfp(O + 0x1c4, left);
            adv = fmax_f32(dt - delay, 0.0f);
        }
    }
    const float speed = ldfp(O + 0x178);
    const float step = adv * speed;
    const float a = step + ldfp(O + 0x164);
    float t = step + ldfp(O + 0x168);
    stfp(O + 0x164, a);
    stfp(O + 0x168, t);
    const float prev = ldfp(O + 0x15c);
    stfp(O + 0x160, prev);
    stfp(O + 0x15c, step + prev);
    *(uint8_t *)GP(O + 0x174) = 0;
    uint32_t loops = rt_ld32(GP(O + 0x170));
    int changed = 0;
    if (loops) {
        /* the frame's duration not reached (most calls): no step, frame_steps not called (this
         * is its loop's first test, the same operations); else the steps there */
        const uint32_t an = rt_ld32(GP(O + 0x17c));
        const uint32_t A = (uint32_t)lp(lp(lp(O + 0x40) + 0x10) + 0x30) + 0x38u * an;
        const float dur = ldfp(lp(A + 0x20) + 0x18u * rt_ld32(GP(O + 0x158)) + 4);
        const float eps = hexf(0xb8d1b717);
        if ((speed >= 0.0f && t >= dur + eps) || (speed < 0.0f && t <= -(dur + eps)))
            changed = frame_steps(gm_, O, speed, t, loops);
    }
    if (changed && (uint32_t)c->x[1] & 0xff) {
        c->x[0] = O;
#ifdef MINA_PROBE
        if (uf_p > 0) {
            const uint64_t i0 = v3k_icount();
            f_d3d2c(c);
            pr_seg(60, "UpdateFrame: its UpdateRenderFrame (a new frame)", v3k_icount() - i0 - 18);
            return;
        }
#endif
        f_d3d2c(c);
    }
#ifdef MINA_PROBE
    if (uf_p > 0 && changed)
        pr_seg(61, "UpdateFrame: frame changed, no render (w1 0)", 0);
#endif
}
void nat__ZN21ycCutterAnimComponent11UpdateFrameEfb(Ctx *c)
{
    THR_AUDIT(c);
    if (verify_xform()) {
        static uint8_t befores[THR_SLOTS][0x200], mines[THR_SLOTS][0x200];   /* (each thread its own: xf_thr's note) */
        const int thr = thr_slot(c);
        uint8_t *const before = befores[thr], *const mine = mines[thr];
        static uint32_t checked, bad;
        uint8_t *s = G(c->x[0]);
        memcpy(before, s, 0x200);
        Ctx save = *c;
        save.x[1] = 0;                   /* the render frame part is not compared */
        Ctx run = save;
        update_frame(&run);
        memcpy(mine, s, 0x200);
        memcpy(s, before, 0x200);
        run = save;
        f_d3b20_orig(&run);
        checked++;
        if (memcmp(mine, s, 0x200) != 0 && bad++ < 10) {
            size_t i = 0;
            while (mine[i] == s[i])
                i++;
            rt_log("[verify] UpdateFrame differs at %#x\n", (unsigned)i);
        }
        if ((checked & 0xffff) == 0)
            rt_log("[verify] UpdateFrame: %u calls checked, %u differ\n", checked, bad);
        memcpy(s, before, 0x200);
        update_frame(c);
        return;
    }
    update_frame(c);
}

/* ---- TowerScrollingBg::Update: the tiles looked at again only when something moved ---------------
 * Each call compares every tile of the tower's window (+0x180, 0xc8 each) with what the level's map
 * (built once, by the manager's constructor) says for the tower's angle, and changes the ones that
 * differ. Its inputs: the angle's whole part and quarter (+0x170), the palette (+0x814), the sizes
 * (+0x7fc..+0x804), the map (the manager's entry: +0xa8..+0xb8). All as in the last call: nothing
 * can differ; left are the barriers' frames (+0x7b0), which each call sets. ResetTiles clears the
 * tiles' states: looked at again. (Every write of the game's Update other than the barriers' is
 * behind a compare with a tile's field and changes that field: a call with all inputs as before
 * writes nothing but the barriers.) MINA_TOWER_REFRESH=N: every Nth call runs the game's anyway
 * (it was 16; off by default since the check below found nothing to refresh).
 * MINA_VERIFY_TOWER=1: each call with nothing moved done this way and the game's from the same
 * memory, and compared: the tiles, each tile's anims (+0x150..+0x290, their palette component,
 * +0xf8's), the tile's +0xa0 object and its listeners, +0xa8's position, the barriers' anims. */
void f_721e44_orig(Ctx *c);
void f_723f7c_orig(Ctx *c);
void f_1b4914(Ctx *c);
typedef struct { uint32_t self, entry, tiles, map, cells, quarter, age; int32_t whole, w[10]; } TowerKey;
static TowerKey g_tower[4];
void nat__ZN16TowerScrollingBg10ResetTilesEv(Ctx *c)
{
    THR_AUDIT(c);
    memset(g_tower, 0, sizeof g_tower);
    f_723f7c_orig(c);
}
/* The call with nothing moved: only the barriers' anims (+0x7b0, 0x200 each: lists at +0x150
 * (0x20 each) and +0x1d0 (8 each)) get the quarter and their frame looked at again, as the game's
 * code does on every call. */
static void tower_hit(Ctx *c, uint32_t O, uint32_t quarter)
{
    const Ctx save = *c;
    for (uint32_t i = 0; i < (uint32_t)rt_ld64(G(O + 0x7b8)); i++) {
        for (uint32_t pass = 0; pass < 2; pass++) {
            const uint32_t at = (pass ? 0x1d0u : 0x150u) + (i << 9), size = pass ? 8 : 32;
            for (uint32_t j = 0; j < (uint32_t)rt_ld64(G((uint32_t)rt_ld64(G(O + 0x7b0)) + at + 8)); j++) {
                const uint32_t lst = (uint32_t)rt_ld64(G((uint32_t)rt_ld64(G(O + 0x7b0)) + at));
                const uint32_t anim = (uint32_t)rt_ld64(G(lst + j * size));
                rt_st32(G(anim + 0x158), quarter);
                rt_st32(G(anim + 0x164), 0);
                *(uint8_t *)G(anim + 0x174) = 1;
                c->x[0] = anim;
                c->sp = save.sp;     /* (the recompiled code returns with sp where its own calls left it) */
                f_d3d2c(c);
            }
        }
    }
    *c = save;
}
/* MINA_VERIFY_TOWER: the memory the game's Update can write, as regions: the tiles; for each
 * tile its anims (the slots +0, 0x20 each, +0xc0 of them: +0x150..+0x290 (frame, palette state,
 * flags), their palette component (+0x128: 0x100) and +0xf8's object (0x48)); the tile's +0xa0
 * object (+0x1c8..+0x1d8, its +0xf8's object, its listeners' (+0x128 list, +0x18 next) objects
 * (+8) and theirs (+0x1c8..+0x1d8, +0xf8's)); the +0xa8 position (16); the barriers' anims
 * (0x300 each, from +0x48). */
typedef struct { uint32_t at, len, off, kind; } TwReg;
static uint32_t tw_kind, tw_shared;
enum { TW_TRACE = 4096 };
static uint32_t tw_expect[TW_TRACE];
int g_tw_trace_on;
uint32_t g_tw_trace[TW_TRACE], g_tw_trace_n, g_tw_pal_n;
static TwReg tw_reg[65536];
static uint8_t *tw_buf[3];
static uint32_t tw_cap, tw_used, tw_n, tw_bytes;
static void tw_add(uint32_t at, uint32_t len)
{
    if (!guest_ptr_ok(at) || !guest_ptr_ok(at + len - 1) || tw_n >= 65536)
        return;
    tw_reg[tw_n++] = (TwReg){ at, len, tw_used, tw_kind };
    tw_used += len;
}
/* kinds: 0 the tiles, 5 fields the game's tile loop stores itself, 6 memory only the functions it
 * calls (UpdateRenderFrame, ycPaletteTexture::Set) write, 3 the +0xa8 position, 4 the barriers' anims */
static void tw_obj248(uint32_t p)
{
    if (!guest_ptr_ok(p))
        return;
    tw_kind = 6;
    tw_add(p, 0x48);
    tw_kind = 5;
    tw_add(p + 40, 16);
    tw_add(p + 60, 4);
}
static uint32_t tower_regions(uint32_t O, uint32_t tiles, uint32_t ntiles)
{
    tw_n = tw_used = 0;
    tw_kind = 0;
    tw_add(tiles, ntiles * 0xc8u);
    for (uint32_t t = 0; t < ntiles; t++) {
        const uint32_t T = tiles + t * 0xc8u;
        const int32_t cnt = (int32_t)rt_ld32(G(T + 0xc0));
        for (int32_t s = 0; s < cnt && s < 6; s++) {
            const uint32_t e = (uint32_t)rt_ld64(G(T + 32 * s));
            if (!guest_ptr_ok(e) || !guest_ptr_ok(e + 0x290))
                continue;
            tw_kind = 6;
            tw_add(e + 0x150, 0x140);
            tw_add((uint32_t)rt_ld64(G(e + 0x128)), 0x100);
            tw_kind = 5;
            tw_add(e + 341, 1);
            tw_add(e + 344, 40);
            tw_add(e + 456, 16);
            tw_add(e + 488, 4);
            tw_add(e + 652, 1);
            tw_obj248((uint32_t)rt_ld64(G(e + 0xf8)));
        }
        const uint32_t o = (uint32_t)rt_ld64(G(T + 0xa0));
        if (guest_ptr_ok(o) && guest_ptr_ok(o + 0x1d8)) {
            tw_kind = 5;
            tw_add(o + 0x1c8, 0x10);
            tw_obj248((uint32_t)rt_ld64(G(o + 0xf8)));
            for (uint32_t l = (uint32_t)rt_ld64(G(o + 0x128)), guard = 0; guest_ptr_ok(l) && guest_ptr_ok(l + 0x20) && guard < 256;
                 l = (uint32_t)rt_ld64(G(l + 0x18)), guard++) {
                const uint32_t a = (uint32_t)rt_ld64(G(l + 8));
                if (!guest_ptr_ok(a) || !guest_ptr_ok(a + 0x10))
                    continue;
                tw_kind = 5;
                tw_add(a + 8, 8);
                const uint32_t b = (uint32_t)rt_ld64(G(a));
                if (guest_ptr_ok(b) && guest_ptr_ok(b + 0x1d8)) {
                    tw_kind = 5;
                    tw_add(b + 0x1c8, 0x10);
                    tw_obj248((uint32_t)rt_ld64(G(b + 0xf8)));
                }
            }
        }
        tw_kind = 3;
        tw_add((uint32_t)rt_ld64(G(T + 0xa8)), 16);
    }
    tw_kind = 4;
    for (uint32_t i = 0; i < (uint32_t)rt_ld64(G(O + 0x7b8)); i++)
        for (uint32_t pass = 0; pass < 2; pass++) {
            const uint32_t B = (uint32_t)rt_ld64(G(O + 0x7b0)) + (pass ? 0x1d0u : 0x150u) + (i << 9), size = pass ? 8 : 32;
            for (uint32_t j = 0; j < (uint32_t)rt_ld64(G(B + 8)); j++) {
                const uint32_t a = (uint32_t)rt_ld64(G((uint32_t)rt_ld64(G(B)) + j * size));
                if (guest_ptr_ok(a))
                    tw_add(a + 0x48, 0x300);
            }
        }
    if (tw_cap < tw_used) {
        tw_cap = tw_used;
        for (int k = 0; k < 3; k++)
            tw_buf[k] = realloc(tw_buf[k], tw_cap);
    }
    tw_bytes = tw_used;
    return tw_n;
}
/* 0: memory -> before, 1: memory -> mine, 2: before -> memory */
static void tower_take(uint32_t n, int k)
{
    for (uint32_t i = 0; i < n; i++) {
        uint8_t *g = G(tw_reg[i].at), *b = (k == 1 ? tw_buf[1] : tw_buf[0]) + tw_reg[i].off;
        if (k == 2)
            memcpy(g, b, tw_reg[i].len);
        else
            memcpy(b, g, tw_reg[i].len);
    }
    if (k == 2)     /* (regions may overlap: the first ones' bytes put back last) */
        for (uint32_t i = n; i-- > 0;)
            memcpy(G(tw_reg[i].at), tw_buf[0] + tw_reg[i].off, tw_reg[i].len);
}
/* ---- TowerScrollingBg::Update, the whole call in C (the calls where something moved) ------------
 * The recompiled original line by line (0x100721e44): the manager's entry of the tower's name, the
 * quarter of the angle, then every tile of the window (+0x180: rows +0x800, columns +0x7fc + 2) and
 * each tile's anims (+0xc0 of them, 0x20 apart): visible or not (the row inside the map's), the
 * palette (+0x814; the cell's for the anims after the first), the quarter, the cell's frame (the
 * anim's frame list searched for the cell's id), the tile's +0xa0 object (the edge's offsets at
 * +0xa8, the cell at +0xb0, its listeners' boxes); then the barriers (+0x7b0). The same loads,
 * compares and stores, the same calls (ycPaletteTexture::Set, ycCutterAnimComponent::UpdateRenderFrame)
 * in the same order with the same arguments, on 32-bit values where the arm64 code used 32-bit ones.
 * In the climb a call where the angle crossed a quarter looks at ~1100 anims: the recompiled loop
 * was ~360 guest instructions an anim besides the calls.
 * MINA_NO_TOWER_FULL=1: the original. MINA_VERIFY_TOWER_FULL=1: each such call run both ways from
 * the same memory with the two callees recorded, not run (their arguments and the anim's frame
 * fields at each call), then the original for real: the calls and the memory the loop writes
 * (MINA_VERIFY_TOWER's regions) compared. */
#define TL8(a) (*(uint8_t *)G(a))
#define TL32(a) rt_ld32(G(a))
#define TL64(a) rt_ld64(G(a))
static int tf_log;       /* (MINA_VERIFY_TOWER_FULL: each store's address and old bytes, to put back) */
typedef struct { uint32_t a, n; uint8_t old[8], now[8]; } TfUndo;
enum { TF_UNDO = 1 << 16 };
static TfUndo *tf_undo;
static uint32_t tf_n;
static void tf_note(uint64_t a, uint32_t n)
{
    if (tf_n < TF_UNDO) {
        tf_undo[tf_n].a = (uint32_t)a;
        tf_undo[tf_n].n = n;
        memcpy(tf_undo[tf_n].old, G(a), n);
    }
    tf_n++;
}
#define TS8(a, v) do { if (__builtin_expect(tf_log, 0)) tf_note((a), 1); *(uint8_t *)G(a) = (uint8_t)(v); } while (0)
#define TS32(a, v) do { if (__builtin_expect(tf_log, 0)) tf_note((a), 4); rt_st32(G(a), (uint32_t)(v)); } while (0)
#define TS64(a, v) do { if (__builtin_expect(tf_log, 0)) tf_note((a), 8); rt_st64(G(a), (uint64_t)(v)); } while (0)
/* m mod w as the game's (sdiv, then the sign fixed): with no division when m is within (-w, w),
 * the common case (no integer divide on the Cortex-A9: a library call) */
static inline uint32_t tf_mod(uint32_t m, uint32_t w)
{
    if ((int32_t)w > 0 && (int32_t)m < (int32_t)w && (int32_t)m > -(int32_t)w)
        return (int32_t)m < 0 ? m + w : m;
    m = m - sdiv32(m, w) * w;
    return (w & (uint32_t)((int32_t)m >> 31)) + m;
}
enum { PAL_TABLE = 0x1ddebb0u };
#ifdef MINA_MEMTRACE
/* (a memory trace: each callee a segment of its own: UpdateRenderFrame 0xf0c001, ycPaletteTexture::Set
 * 0xf0c002, the anim or palette texture as its object; memtrace.py TRACE urf) */
void mt_enter(uint32_t site, int kind, uint64_t obj, uint64_t sp);
void mt_leave(int kind);
#define TF_IN(k, o) mt_enter(0xf0c000u + (k), 0, (o), sp)
#define TF_OUT() mt_leave(0)
#else
#define TF_IN(k, o) ((void)0)
#define TF_OUT() ((void)0)
#endif
/* ---- tower_full's UpdateRenderFrames on two cores ------------------------------------------------
 * In a call where the angle crossed a quarter, ~1000 of the tiles' anims get a new quarter and
 * their UpdateRenderFrame (~430 instructions each: two towers, ~2100 in the fixed update). The
 * memory traces of the climb (MINA_MEMTRACE: each call a segment, site 0xf0c001; memtrace.py TRACE
 * urf): a call on one anim shares no word with a call on another anim, nor with the loop's code
 * after it (it writes its own anim, ~10 words, and its bounds box, 6; reads the frame data); the
 * only sharing was an anim called twice in one Update (with a palette change: its frame searched,
 * then its quarter). So here each UpdateRenderFrame is put off to the end of the call, and the ones
 * put off run there, split between the game thread and the worker (par_run), when each is the
 * native's common case, worked out first from the same memory (urf_plan): the frame's indices good,
 * its texture set up (flag 4) and either the same frame and texture as shown (it writes nothing)
 * or a new frame whose quads are made (flag 2): render_change and UpdateBounds, natives, on guest
 * memory only. Anything else and the ones put off run first, in order, on the game thread, and the
 * rest of the call is as before: a call not in the common case (a frame to set up: InitVerts,
 * InitTexture, the game's code), an anim already put off (the same anim twice), a palette Set.
 * The frame search's UpdateRenderFrame (the first of an anim's two) runs in its place. The host
 * statics UpdateRenderFrame touches end as the calls in order leave them: urf_shown_o/f (the last
 * call's: the last one put off, or one run in place after it), g_calls[3]/[4]/[23] (added after),
 * g_bounds (atomic). Not with the tower's checks and traces (MINA_VERIFY_TOWER_FULL, MINA_TOWER_STATS),
 * MINA_VERIFY_URF, MINA_ANIM_AB, the natives off, a memory trace. MINA_NO_TOWER_URF_PAR=1: in their
 * places. MINA_VERIFY_TOWER_URF_PAR=1: each batch's plans made again at the end (a change between
 * a call's place and the end: logged), the batch run in order and on two cores from the same memory,
 * compared; every 8th with a NaN or an infinity put in one anim's transform for both runs (then put
 * back and run for real). */
static inline int ptr_ok_heap_first(uint32_t a);
static uint32_t urf_shown_o, urf_shown_f;
extern int g_tw_stub, g_tw_rec, g_ts_on;
int anim_verify_urf(void);
int anim_par_ok(void);
void anim_render_change_par(Ctx *c, uint32_t O, uint64_t F64, uint32_t f);
typedef struct { uint32_t O, F, f, same, seq; uint64_t F64; } TfpRec;
enum { TFP_MAX = 4096, TFP_MIN = 48, TFP_CHUNK = 32, TFP_HASH = 8192 };
static TfpRec tfp_rec[TFP_MAX];
static int tfp_on = -1, tfp_verify, tfp_mode, tfp_n;
static uint32_t tfp_seq, tfp_inl_seq, tfp_inl_set;
static uint32_t tfp_hkey[TFP_HASH], tfp_hgen[TFP_HASH], tfp_gen;
/* calls, batches on two cores, their calls, then why in order: not the common case, an anim twice,
 * a Set, too many, a batch too small (those calls) */
static uint32_t tfp_st[8];
static int tfp_pending(uint32_t O, int add)
{
    uint32_t h = (O >> 3) * 2654435761u >> 19;
    while (tfp_hgen[h] == tfp_gen) {
        if (tfp_hkey[h] == O)
            return 1;
        h = (h + 1) & (TFP_HASH - 1);
    }
    if (add) {
        tfp_hgen[h] = tfp_gen;
        tfp_hkey[h] = O;
    }
    return 0;
}
/* urf_body's tests, from the same memory, nothing written: 1 when the native's common case */
static int urf_plan(uint8_t *gm_, uint32_t O, TfpRec *r)
{
    const uint32_t an = rt_ld32(GP(O + 0x17c));
    if ((int32_t)an < 0)
        return 0;
    const uint32_t anim = rt_ld32(GP(O + 0x40));
    if (!ptr_ok_heap_first(anim))
        return 0;
    const uint32_t data = rt_ld32(GP(anim + 0x10));
    if (!ptr_ok_heap_first(data) || an >= rt_ld32(GP(data + 0x2c)) >> 2)
        return 0;
    const uint32_t lst = rt_ld32(GP(data + 0x30));
    if (!ptr_ok_heap_first(lst))
        return 0;
    const uint32_t A = lst + 0x38u * an, fi = rt_ld32(GP(O + 0x158));
    if (fi >= rt_ld32(GP(A + 0x1c)) >> 2)
        return 0;
    const uint32_t trk = rt_ld32(GP(A + 0x20));
    if (!ptr_ok_heap_first(trk))
        return 0;
    const uint32_t f = rt_ld32(GP(trk + 0x18u * fi));
    if (f >= rt_ld32(GP(anim + 0x18)))
        return 0;
    const uint32_t frames = rt_ld32(GP(anim + 0x28));
    if (!ptr_ok_heap_first(frames))
        return 0;
    const uint32_t F = frames + 0x58u * f, fl = rt_ld32(GP(F + 0x40));
    if (!(fl & 4))
        return 0;
    r->O = O;
    r->F = F;
    r->f = f;
    r->same = rt_ld32(GP(O + 0x48)) == F && rt_ld64(GP(O + 0x110)) == rt_ld64(GP(F + 0x10));
    if (!r->same && !(fl & 2))
        return 0;          /* (its quads to make: InitVerts) */
    r->F64 = rt_ld64(GP(anim + 0x28)) + 0x58 * (uint64_t)(int64_t)(int32_t)f;
    return 1;
}
static void tfp_exec(Ctx *c, const TfpRec *r)
{
    if (!r->same)
        anim_render_change_par(c, r->O, r->F64, r->f);
    c->x[0] = r->O;
}
static void tfp_unit(Ctx *c, int i, int thr)
{
    (void)thr;
    const int end = (i + 1) * TFP_CHUNK < tfp_n ? (i + 1) * TFP_CHUNK : tfp_n;
    for (int k = i * TFP_CHUNK; k < end; k++)
        tfp_exec(c, &tfp_rec[k]);
}
/* the host statics as the calls in order leave them */
static void tfp_after(void)
{
    uint32_t same = 0;
    for (int k = 0; k < tfp_n; k++)
        same += tfp_rec[k].same;
    g_calls[3] += (uint32_t)tfp_n;
    g_calls[4] += same;
    g_calls[23] += (uint32_t)tfp_n - same;
    const TfpRec *l = &tfp_rec[tfp_n - 1];
    if (!tfp_inl_set || l->seq > tfp_inl_seq) {
        urf_shown_o = l->O;
        urf_shown_f = l->F;
    }
}
/* the ones put off, in order, on the game thread; the rest of the call in place */
static void tfp_flush(Ctx *c, uint64_t sp)
{
    if (tfp_n) {
        for (int k = 0; k < tfp_n; k++) {
            c->sp = sp;
            tfp_exec(c, &tfp_rec[k]);
        }
        tfp_after();
    }
    tfp_n = 0;
    tfp_mode = 0;
}
static void tfp_begin(void)
{
    if (__builtin_expect(tfp_on < 0, 0)) {
#ifdef MINA_MEMTRACE
        tfp_on = 0;     /* (the trace sees the calls in their places) */
#else
        tfp_on = !getenv("MINA_NO_TOWER_URF_PAR") && !rt_native_off("__ZN21ycCutterAnimComponent17UpdateRenderFrameEv") &&
                 anim_par_ok() && !anim_verify_urf();
#endif
        tfp_verify = tfp_on && getenv("MINA_VERIFY_TOWER_URF_PAR") != NULL;
        rt_log("[tower] the Update's UpdateRenderFrames: %s\n", !tfp_on ? "in their places" : tfp_verify ? "at its end, on two cores (verified)" :
               "at its end, on two cores");
    }
    tfp_mode = tfp_on && !tf_log && !g_tw_stub && !g_tw_rec && !g_tw_trace_on && g_ts_on <= 0;
    tfp_n = 0;
    tfp_seq = tfp_inl_set = 0;
    if (tfp_mode && ++tfp_gen == 0) {
        memset(tfp_hgen, 0, sizeof tfp_hgen);
        tfp_gen = 1;
    }
}
static void tfp_verify_run(Ctx *c, uint64_t sp);
static void tfp_end(Ctx *c, uint64_t sp)
{
    if (!tfp_mode || !tfp_n) {
        tfp_mode = 0;
        return;
    }
    if (tfp_n < TFP_MIN) {
        tfp_st[7] += (uint32_t)tfp_n;
        tfp_flush(c, sp);
        return;
    }
    tfp_st[1]++;
    tfp_st[2] += (uint32_t)tfp_n;
    if (tfp_verify) {
        tfp_verify_run(c, sp);
    } else {
        const uint64_t sp0 = c->sp;
        c->sp = sp;
        par_tag = 3;
        par_run(c, tfp_unit, (tfp_n + TFP_CHUNK - 1) / TFP_CHUNK);
        c->sp = sp0;
        tfp_after();
    }
    if ((tfp_st[1] & 255) == 0)
        rt_log("[tower] UpdateRenderFrames: %u calls, %u batches on two cores (%u calls); the rest in place after: not the common case %u, "
               "an anim twice %u, a Set %u, too many %u; batches too small (in order at the end) %u calls\n", tfp_st[0], tfp_st[1], tfp_st[2],
               tfp_st[3], tfp_st[4], tfp_st[5], tfp_st[6], tfp_st[7]);
    tfp_n = 0;
    tfp_mode = 0;
}
/* an UpdateRenderFrame of the loop (inl: the frame search's, run in its place) */
static void tf_urf_call(Ctx *c, uint64_t sp, uint64_t a0)
{
    TF_IN(1, a0);
    c->x[0] = a0;
    c->sp = sp;
    f_d3d2c(c);
    TF_OUT();
}
static void tf_urf_at(Ctx *c, uint64_t sp, uint64_t a0, int inl)
{
    if (tfp_mode) {
        GM_BEGIN;
        const uint32_t seq = ++tfp_seq;
        tfp_st[0]++;
        const int pend = tfp_pending((uint32_t)a0, 0);
        TfpRec r;
        const int common = !pend && urf_plan(gm_, (uint32_t)a0, &r);
        if (common && !inl && tfp_n < TFP_MAX) {
            r.seq = seq;
            tfp_rec[tfp_n++] = r;
            tfp_pending((uint32_t)a0, 1);
            return;
        }
        if (common && inl) {
            /* in its place (another anim than those put off): which urf_shown it leaves */
            const uint32_t so = urf_shown_o, sf = urf_shown_f;
            urf_shown_o = 0;
            tf_urf_call(c, sp, a0);
            if (urf_shown_o) {
                tfp_inl_set = 1;
                tfp_inl_seq = seq;
            } else {
                urf_shown_o = so;
                urf_shown_f = sf;
            }
            return;
        }
        tfp_st[pend ? 4 : common ? 6 : 3]++;
        tfp_flush(c, sp);
    }
    tf_urf_call(c, sp, a0);
}
static inline void tf_urf(Ctx *c, uint64_t sp, uint64_t a0)
{
    tf_urf_at(c, sp, a0, 0);
}
static inline void tf_set(Ctx *c, uint64_t sp, uint64_t a0, uint64_t a1)
{
    if (tfp_mode) {
        tfp_st[5]++;
        tfp_flush(c, sp);
    }
    TF_IN(2, a0);
    c->x[0] = a0;
    c->x[1] = a1;
    c->sp = sp;
    f_1b4914(c);
    TF_OUT();
}
/* MINA_VERIFY_TOWER_URF_PAR: the regions a batch writes or its NaN changes (each anim's frame fields,
 * its boxes, its transform): taken (0), compared (1: nonzero when any differs), put back (2) */
static uint8_t *tfp_vbuf[2];
static uint32_t tfp_vst[5];      /* batches, calls, with a NaN or an infinity, differ, plans changed */
static int tfp_regions(uint8_t *gm_, int k, int which)
{
    uint8_t *b = tfp_vbuf[which];
    int d = 0;
    for (int i = 0; i < tfp_n; i++) {
        const uint32_t O = tfp_rec[i].O;
        uint32_t at[8], len[8], nr = 0;
        at[nr] = O + 0x48, len[nr++] = 8;
        at[nr] = O + 0x110, len[nr++] = 0x18;
        at[nr] = O + 0x1bc, len[nr++] = 8;
        at[nr] = (uint32_t)lp(O + 0x60), len[nr++] = 64;
        for (int j = 0; j < 4; j++) {
            const uint32_t p = (uint32_t)lp(O + 0x80 + 8 * j);
            if (!p)
                break;
            at[nr] = p, len[nr++] = 24;
        }
        for (uint32_t q = 0; q < nr; q++) {
            if (k == 0)
                memcpy(b, GP(at[q]), len[q]);
            else if (k == 1)
                d |= memcmp(b, GP(at[q]), len[q]) != 0;
            else
                memcpy(GP(at[q]), b, len[q]);
            b += len[q];
        }
    }
    return d;
}
static void tfp_verify_run(Ctx *c, uint64_t sp)
{
    GM_BEGIN;
    if (!tfp_vbuf[0]) {
        tfp_vbuf[0] = malloc(TFP_MAX * 224);
        tfp_vbuf[1] = malloc(TFP_MAX * 224);
    }
    /* the plans as the memory is now (anything between a call's place and here that changed them) */
    for (int i = 0; i < tfp_n; i++) {
        TfpRec r;
        const TfpRec *p = &tfp_rec[i];
        if ((!urf_plan(gm_, p->O, &r) || r.F != p->F || r.f != p->f || r.same != p->same || r.F64 != p->F64) && tfp_vst[4]++ < 10)
            rt_log("[verify] tower UpdateRenderFrame put off: its frame changed before the end (component %#x, frame %#x)\n", p->O, p->F);
    }
    const uint64_t sp0 = c->sp;
    const int inj = (tfp_vst[0] & 7) == 7;
    const uint32_t ik = tfp_vst[0] % (uint32_t)tfp_n, im = (uint32_t)lp(tfp_rec[ik].O + 0x60);
    const uint32_t iat = im + 4 * (12 + tfp_vst[0] / 8 % 3);
    static const uint32_t odd[4] = { 0x7fc00000u, 0x7f800000u, 0xff800000u, 0xffc00001u };
    const uint32_t ival = odd[tfp_vst[0] / 8 % 4];
    tfp_regions(gm_, 0, 0);
    for (int round = 0; round < 1 + inj; round++) {
        const int bad = round == 0 && inj;
        if (bad)
            rt_st32(GP(iat), ival);
        for (int i = 0; i < tfp_n; i++) {
            c->sp = sp;
            tfp_exec(c, &tfp_rec[i]);
        }
        tfp_regions(gm_, 0, 1);     /* the calls in order */
        tfp_regions(gm_, 2, 0);
        if (bad)
            rt_st32(GP(iat), ival);
        c->sp = sp;
        par_tag = 3;
        par_run(c, tfp_unit, (tfp_n + TFP_CHUNK - 1) / TFP_CHUNK);
        if (tfp_regions(gm_, 1, 1) && tfp_vst[3]++ < 10)
            rt_log("[verify] tower UpdateRenderFrames on two cores differ from in order (%d calls%s)\n", tfp_n, bad ? ", a NaN put in" : "");
        if (bad)
            tfp_regions(gm_, 2, 0);
        tfp_vst[2] += bad;
    }
    c->sp = sp0;
    tfp_after();
    tfp_vst[0]++;
    tfp_vst[1] += (uint32_t)tfp_n;
    if ((tfp_vst[0] & 63) == 0)
        rt_log("[verify] tower UpdateRenderFrames on two cores: %u batches checked (%u calls, %u with a NaN or an infinity put in), "
               "%u differ, %u with a frame changed before the end\n", tfp_vst[0], tfp_vst[1], tfp_vst[2], tfp_vst[3], tfp_vst[4]);
}
/* 1: done; 0: a path left to the original (the +0x7d0 link of the second tower, no manager) */
static uint64_t tf_searched;    /* (MINA_TOWER_STATS: the anims called twice in a row, after the frame search and the quarter) */
uint32_t tf_double;
static int tower_full_body(Ctx *c)
{
    const uint64_t O = c->x[0];
    const uint64_t sp = c->sp - 0x140;
    uint64_t x8 = TL64(O + 360), x9, x10, x11;
    x9 = TL64(x8 + 1032);
    if (x9 && !TL8(x9 + 56))
        return 1;
    if (TL8(O + 2072) && !TL64(O + 2000))
        return 0;
    x9 = TL64(O + 168);
    if (!x9)
        return 1;
    x9 = TL64(x9 + 64);
    if (!x9)
        return 1;
    const uint64_t mgr = TL64(x8 + 1032);
    if (!mgr)
        return 0;
    x9 = TL64(x9);
    const uint32_t id = x9 ? TL32(x9 + 48) : 0;
    uint64_t E;
    x10 = TL64(mgr + 112);
    for (x11 = 0;;) {
        if (!x10)
            return 1;
        E = x10 + TL64(mgr + 64) + TL64(mgr + 72) * x11;
        if (TL32(E) == id)
            break;
        x11++;
        if (x11 == TL64(x10 + 16)) {
            x10 = TL64(x10 + 8);
            x11 = 0;
        }
    }
    /* L_721f24 */
    const uint32_t angle_u = TL32(O + 368);
    const float angle = u2f(angle_u);
    float r = fmodf(angle, 1.0f);
    {
        const uint32_t fa = f2u(r);
        /* (the arm64 code's fcmp/fcsel: 1 when below zero or unordered, not at zero) */
        const float add = !(((int32_t)fa > 0 && fa <= 0x7f800000u) || (fa & 0x7fffffffu) == 0) ? 1.0f : 0.0f;
        r = r + add;
    }
    uint32_t q = cvt_u32((double)r * 4.0, 'z');
    q = q < 3u ? q : 3u;     /* x26 */
    const uint64_t rows = TL32(O + 2048);
    if ((int32_t)rows >= 1) {
        const uint64_t cols0 = (uint64_t)(int64_t)(int32_t)TL32(O + 2044);
        const uint64_t cols = (uint32_t)((uint32_t)cols0 + 2u);
        if ((int32_t)cols >= 1) {
            const int64_t e180 = (int32_t)TL32(E + 180), e172 = (int32_t)TL32(E + 172);
            const uint32_t base52 = TL32(E + 168) + ~(uint32_t)cvt_s32((double)angle, 'z');
            const float v8 = (float)q * 0.25f, v10 = v8 + -1.0f;
            const uint64_t x15 = (uint32_t)((uint32_t)cols0 + 1u);
            const uint32_t q12 = q | 0xcu;
            for (uint64_t row = 0;; ) {
                const uint64_t rc = row * cols;
                const int64_t ry = (int64_t)(row + (uint64_t)e172);
                const uint32_t x22 = (ry >= 0 && ry < e180) ? 1u : 0u;
                for (uint64_t x23 = 0; x23 != cols; x23++) {
                    const uint64_t tiles = TL64(O + 384);
                    const uint64_t x21 = tiles + (x23 + rc) * 0xc8u;
                    const int inner = x23 != 0 && !((int64_t)x23 > (int64_t)cols0);
                    const uint32_t cnt = TL32(x21 + 192);
                    uint64_t x28 = 1;
                    if ((int32_t)cnt > 0) {
                        const uint64_t s144 = x23 == x15 ? 1 : 2;
                        if (TL8(x21 + 24) != x22) {
                            TS8(x21 + 24, x22);
                            const uint64_t a = TL64(x21);
                            TS8(a + 652, x22);
                            const uint64_t p = TL64(a + 512);
                            uint32_t v = x22;
                            if (p) {
                                v = (TL8(a + 504) >> 3) & 1u;
                                if ((v | (x22 ^ 1u)) & 1u)
                                    v &= x22;
                                else
                                    v = TL8(p + 204) != 0;
                            }
                            TS8(a + 341, v);
                        }
                        const uint32_t s124 = base52 + (uint32_t)x23;
                        uint32_t x9w = 0, x8w = 0;
                        uint64_t x25 = 0;
                        uint32_t x20 = q;
                        int sub1 = 0;     /* 1: on to L_722320 with x8w, x9w, x25, x20 */
                        if (x22) {
                            if (TL32(x21 + 16) != TL32(O + 2068)) {
                                const uint32_t pal = TL32(O + 2068);
                                tf_set(c, sp, TL64(TL64(x21) + 296), TL64(PAL_TABLE + (uint64_t)pal * 0x50u));
                                TS32(x21 + 16, TL32(O + 2068));
                            }
                            if (TL32(x21 + 20) != q) {
                                TS32(x21 + 20, q);
                                const uint64_t a = TL64(x21);
                                TS32(a + 344, q);
                                TS32(a + 356, 0);
                                TS8(a + 372, 1);
                                tf_urf(c, sp, a);
                            }
                            if (cnt != 1) {
                                uint32_t m = s124 - (x23 == x15 ? 1u : 0u);
                                const uint32_t w = TL32(O + 2052);
                                m = tf_mod(m, w);
                                m = m + w * (uint32_t)(row + (uint64_t)e172);
                                const uint64_t cells = TL64(E + 184);
                                x25 = cells + (uint64_t)m * 0x30u;
                                const uint64_t l = TL64(x25);
                                x28 = x23 == x15 ? l : 1;
                                if (x23 == 0) {
                                    x8w = TL32(x25 + 20);
                                    x20 = x8w == 0 ? q : q12;
                                } else {
                                    x8w = x23 != x15 ? TL32(x25 + 16) : TL32(x25 + 24);
                                    x20 = q;
                                }
                                x9w = x8w != 0;
                                sub1 = 1;
                            }
                        } else if (cnt != 1) {
                            x9w = 0;
                            x8w = 0;
                            x25 = 0;
                            x20 = q;
                            x28 = 1;
                            sub1 = 1;
                        }
                        if (sub1) {
                            /* L_722320: the second anim (+0x20) */
                            int go = 1;
                            if (TL8(x21 + 56) != x9w) {
                                TS8(x21 + 56, x9w);
                                const uint64_t a = TL64(x21 + 32);
                                TS8(a + 652, x9w);
                                const uint64_t p = TL64(a + 512);
                                uint32_t v = x9w;
                                if (p) {
                                    const uint32_t f = TL32(a + 504);
                                    v = x9w & (f >> 3);
                                    if (!((f >> 3) & 1) && ((x9w ^ 1u) & 1u) == 0)
                                        v = TL8(p + 204) != 0;
                                }
                                TS8(a + 341, v);
                            }
                            if (!x9w)
                                go = 0;
                            if (go) {
                                if (x22 & 1) {
                                    if (x23 == x15)
                                        x28 = TL64(x25);
                                    if (TL32(x21 + 40) != x8w) {
                                        TS32(x21 + 40, x8w);
                                        const uint64_t a = TL64(x21 + 32);
                                        const uint64_t h = TL64(TL64(a + 64) + 16);
                                        const uint64_t n = (TL64(h + 40) >> 34) & 0x3fffffffu;
                                        if (n) {
                                            const uint64_t lst = TL64(h + 48);
                                            for (uint64_t i = 0; n > i; i = (uint32_t)(i + 1)) {
                                                if (TL32(lst + i * 0x38u) == x8w) {
                                                    const uint32_t iw = (uint32_t)i;
                                                    if (iw != 0xffffffffu && TL32(a + 380) != iw) {
                                                        TS32(a + 380, iw);
                                                        TS64(a + 352, 0);
                                                        TS64(a + 360, 0);
                                                        TS64(a + 344, 0);
                                                        TS32(a + 368, 0xffffffffu);
                                                        TS32(a + 376, 0);
                                                        TS8(a + 372, 1);
                                                        tf_urf_at(c, sp, a, 1), tf_searched = a;
                                                    }
                                                    break;
                                                }
                                            }
                                        }
                                    }
                                    /* L_722454 */
                                    const uint32_t f28 = TL32(x25 + 28);
                                    if (TL32(x21 + 44) != f28 || TL32(x21 + 48) != TL32(O + 2068)) {
                                        const uint32_t pal = TL32(O + 2068);
                                        const uint32_t k = f28 + 1u;
                                        tf_set(c, sp, TL64(TL64(x21 + 32) + 296),
                                               TL64(PAL_TABLE + (uint64_t)pal * 0x50u + ((uint64_t)(int64_t)(int32_t)k << 3)));
                                        TS32(x21 + 44, TL32(x25 + 28));
                                        TS32(x21 + 48, TL32(O + 2068));
                                    }
                                } else if (TL32(x21 + 48) != TL32(O + 2068)) {
                                    const uint32_t pal = TL32(O + 2068);
                                    tf_set(c, sp, TL64(TL64(x21 + 32) + 296), TL64(PAL_TABLE + (uint64_t)pal * 0x50u));
                                    TS32(x21 + 48, TL32(O + 2068));
                                }
                                /* L_7224b4 */
                                const uint32_t fq = inner ? q : x20;
                                if (TL32(x21 + 52) != fq) {
                                    TS32(x21 + 52, fq);
                                    const uint64_t a = TL64(x21 + 32);
                                    TS32(a + 344, fq);
                                    TS32(a + 356, 0);
                                    TS8(a + 372, 1);
                                    tf_urf(c, sp, a), tf_double += tf_searched == a;
                                }
                            }
                            /* L_7223d4 / L_7224ec: the anims from the third */
                            for (uint64_t k = 2; cnt != 2 && k != (uint64_t)cnt; k++) {
                                uint32_t y8 = 0, y9 = 0, y20 = q;
                                uint64_t x27 = 0;
                                if (x22) {
                                    const uint32_t d = x23 == x15 ? (uint32_t)k - 2u : 1u - (uint32_t)k;
                                    uint32_t m = s124 + d;
                                    const uint32_t w = TL32(O + 2052);
                                    m = tf_mod(m, w);
                                    m = m + w * (uint32_t)(row + (uint64_t)e172);
                                    const uint64_t cells = TL64(E + 184);
                                    x27 = cells + (uint64_t)m * 0x30u;
                                    const uint64_t l = TL64(x27);
                                    x28 = k == s144 ? l : x28;
                                    if (x23 == 0 || x23 == x15) {
                                        uint32_t t;
                                        if (x23 == 0) {
                                            y8 = TL32(x27 + 20);
                                            t = 0x10u - ((uint32_t)k << 2);
                                        } else {
                                            y8 = TL32(x27 + 24);
                                            t = (((uint32_t)k & 0x3fffffffu) << 2) - 4u;
                                        }
                                        t |= q;
                                        y20 = y8 == 0 ? q : t;
                                    } else {
                                        y8 = TL32(x27 + 12);
                                        y20 = q;
                                    }
                                    y9 = y8 != 0;
                                }
                                const uint64_t x19 = x21 + (k << 5);
                                if (TL8(x19 + 24) != y9) {
                                    TS8(x19 + 24, y9);
                                    const uint64_t a = TL64(x19);
                                    TS8(a + 652, y9);
                                    const uint64_t p = TL64(a + 512);
                                    uint32_t v = y9;
                                    if (p) {
                                        const uint32_t f = TL32(a + 504);
                                        v = y9 & (f >> 3);
                                        if (!((f >> 3) & 1) && ((y9 ^ 1u) & 1u) == 0)
                                            v = TL8(p + 204) != 0;
                                    }
                                    TS8(a + 341, v);
                                }
                                if (!y9)
                                    continue;
                                if (x22) {
                                    if (k == s144)
                                        x28 = TL64(x27);
                                    if (TL32(x19 + 8) != y8) {
                                        TS32(x19 + 8, y8);
                                        const uint64_t a = TL64(x19);
                                        const uint64_t h = TL64(TL64(a + 64) + 16);
                                        const uint64_t n = (TL64(h + 40) >> 34) & 0x3fffffffu;
                                        if (n) {
                                            const uint64_t lst = TL64(h + 48);
                                            for (uint64_t i = 0; n > i; i = (uint32_t)(i + 1)) {
                                                if (TL32(lst + i * 0x38u) == y8) {
                                                    const uint32_t iw = (uint32_t)i;
                                                    if (iw != 0xffffffffu && TL32(a + 380) != iw) {
                                                        TS32(a + 380, iw);
                                                        TS64(a + 352, 0);
                                                        TS64(a + 360, 0);
                                                        TS64(a + 344, 0);
                                                        TS32(a + 368, 0xffffffffu);
                                                        TS32(a + 376, 0);
                                                        TS8(a + 372, 1);
                                                        tf_urf_at(c, sp, a, 1), tf_searched = a;
                                                    }
                                                    break;
                                                }
                                            }
                                        }
                                    }
                                    /* L_72271c */
                                    const uint32_t f28 = TL32(x27 + 28);
                                    if (TL32(x19 + 12) != f28 || TL32(x19 + 16) != TL32(O + 2068)) {
                                        const uint32_t pal = TL32(O + 2068);
                                        const uint32_t kk = f28 + 1u;
                                        tf_set(c, sp, TL64(TL64(x19) + 296),
                                               TL64(PAL_TABLE + (uint64_t)pal * 0x50u + ((uint64_t)(int64_t)(int32_t)kk << 3)));
                                        TS32(x19 + 12, TL32(x27 + 28));
                                        TS32(x19 + 16, TL32(O + 2068));
                                    }
                                } else if (TL32(x19 + 16) != TL32(O + 2068)) {
                                    const uint32_t pal = TL32(O + 2068);
                                    tf_set(c, sp, TL64(TL64(x19) + 296), TL64(PAL_TABLE + (uint64_t)pal * 0x50u));
                                    TS32(x19 + 16, TL32(O + 2068));
                                }
                                /* L_722784 */
                                const uint32_t fq = inner ? q : y20;
                                if (TL32(x19 + 20) != fq) {
                                    TS32(x19 + 20, fq);
                                    const uint64_t a = TL64(x19);
                                    TS32(a + 344, fq);
                                    TS32(a + 356, 0);
                                    TS8(a + 372, 1);
                                    tf_urf(c, sp, a), tf_double += tf_searched == a;
                                }
                            }
                        }
                    }
                    /* L_7221e8: the tile's +0xa0 object */
                    const uint64_t t = x21;
                    const uint64_t ob = TL64(t + 160);
                    if (!ob)
                        continue;
                    if (q != TL32(t + 188)) {
                        const float a0 = x23 == 1 ? -1.0f : v10;
                        const float a1 = x23 == x15 ? 1.0f : v8;
                        TS32(t + 188, q);
                        const float k08 = u2f(0x3f4ccccdu);
                        const float v3 = (a0 + a1) * k08;
                        const float v2 = v3 + u2f(TL32(t + 184));
                        TS32(TL64(t + 168), f2u(v2));
                        const float v0 = (a1 - a0) * k08;
                        TS32(TL64(t + 168) + 12, f2u(v0));
                    }
                    if (TL64(t + 176) == x28)
                        continue;
                    TS64(t + 176, x28);
                    const uint64_t o = TL64(t + 160);
                    for (uint64_t nd = TL64(o + 296); nd; nd = TL64(nd + 24)) {
                        const uint64_t a = TL64(nd + 8);
                        if ((TL8(a + 133) >> 6) & 1)
                            continue;
                        TS64(a + 8, x28);
                        const uint64_t b = TL64(a);
                        if (!b)
                            continue;
                        TS64(b + 456, 0);
                        TS64(b + 464, 0);
                        uint64_t lo = 0;
                        const uint64_t l0 = TL64(b + 296);
                        if (l0) {
                            uint64_t hi = 0;
                            for (uint64_t l = l0; l; l = TL64(l + 24)) {
                                const uint64_t s = TL64(l + 8);
                                lo |= TL64(s + 8);
                                hi |= TL64(s + 16);
                            }
                            TS64(b + 456, lo);
                            TS64(b + 464, hi);
                        }
                        TS64(TL64(b + 248) + 40, lo);
                        TS64(TL64(b + 248) + 48, TL64(b + 464));
                    }
                    TS64(o + 456, x28);
                    TS64(TL64(o + 248) + 40, x28);
                }
                row++;
                if (row == rows)
                    break;
            }
        }
    }
    /* L_7227c8: the barriers */
    if (!TL64(O + 1976))
        return 1;
    for (uint32_t i = 0; TL64(O + 1976) > i; i++) {
        for (uint32_t j = 0; TL64(TL64(O + 1968) + ((uint64_t)i << 9) + 344) > j; j++) {
            const uint64_t a = TL64(TL64(TL64(O + 1968) + ((uint64_t)i << 9) + 0x150) + ((uint64_t)j << 5));
            TS32(a + 344, q);
            TS32(a + 356, 0);
            TS8(a + 372, 1);
            tf_urf(c, sp, a);
        }
        for (uint32_t j = 0; TL64(TL64(O + 1968) + ((uint64_t)i << 9) + 472) > j; j++) {
            const uint64_t a = TL64(TL64(TL64(O + 1968) + ((uint64_t)i << 9) + 0x1d0) + ((uint64_t)j << 3));
            TS32(a + 344, q);
            TS32(a + 356, 0);
            TS8(a + 372, 1);
            tf_urf(c, sp, a);
        }
    }
    return 1;
}
/* the whole call: its UpdateRenderFrames put off, run at the end (above) */
static int tower_full(Ctx *c)
{
    const uint64_t sp = c->sp - 0x140;
    tfp_begin();
    const int r = tower_full_body(c);
    if (r)
        tfp_end(c, sp);
    else
        tfp_flush(c, sp);
    return r;
}

/* the callees while MINA_VERIFY_TOWER_FULL compares: recorded, not run (tower.c's Set too) */
int g_tw_stub;
enum { TW_EV = 8192 };
uint32_t g_tw_ev[TW_EV][6], g_tw_ev_n;
static uint32_t tw_ev_mine[TW_EV][6];
void tw_stub_ev(uint32_t k, uint32_t a, uint32_t b, uint32_t c3, uint32_t d, uint32_t e)
{
    if (g_tw_ev_n < TW_EV) {
        uint32_t *v = g_tw_ev[g_tw_ev_n];
        v[0] = k, v[1] = a, v[2] = b, v[3] = c3, v[4] = d, v[5] = e;
    }
    g_tw_ev_n++;
}
int g_tw_rec;       /* the callees recorded and run (the game's code, verified against) */
extern int g_ts_on;
extern uint64_t g_ts[32];
static void tower_miss(Ctx *c)
{
    static int on = -1, ver;
    static uint32_t checked, bad, calls_n, stores_n;
    if (on < 0) {
        on = getenv("MINA_NO_TOWER_FULL") == NULL;
        ver = getenv("MINA_VERIFY_TOWER_FULL") != NULL;
        if (ver)
            tf_undo = malloc(sizeof(TfUndo) * TF_UNDO);
        rt_log("[natives] TowerScrollingBg::Update where something moved: %s\n", !on ? "the game's" : ver ? "native, verified" : "native");
    }
    if (!on) {
        f_721e44_orig(c);
        return;
    }
    const Ctx in = *c;
    if (__builtin_expect(g_ts_on > 0, 0) && !ver) {
        /* MINA_TOWER_STATS: each tower's calls alternately the game's and this way, their own
         * instructions (without UpdateRenderFrame's and Set's) by way */
        static uint32_t abo[4], abn[4];
        uint32_t k = 0;
        while (k < 3 && abo[k] && abo[k] != (uint32_t)in.x[0])
            k++;
        abo[k] = (uint32_t)in.x[0];
        const int way = abn[k]++ & 1;
        const uint64_t i0 = v3k_icount(), u0 = g_ts[23], p0 = g_ts[22];
        if (!way || !tower_full(c)) {
            *c = in;
            f_721e44_orig(c);
        }
        g_ts[27 + way]++;
        g_ts[29 + way] += v3k_icount() - i0 - (g_ts[23] - u0) - (g_ts[22] - p0);
        return;
    }
    if (!ver || !tf_undo) {
        if (!tower_full(c)) {
            *c = in;
            f_721e44_orig(c);
        }
        return;
    }
    /* this way, the callees recorded and not run, each store logged */
    tf_n = 0;
    tf_log = 1;
    g_tw_stub = 1;
    g_tw_ev_n = 0;
    Ctx m = in;
    const int done = tower_full(&m);
    g_tw_stub = 0;
    tf_log = 0;
    const uint32_t ns = tf_n < TF_UNDO ? tf_n : TF_UNDO, nm = g_tw_ev_n;
    for (uint32_t i = 0; i < ns; i++)
        memcpy(tf_undo[i].now, G(tf_undo[i].a), tf_undo[i].n);
    for (uint32_t i = ns; i-- > 0;)
        memcpy(G(tf_undo[i].a), tf_undo[i].old, tf_undo[i].n);
    if (!done) {
        *c = in;
        f_721e44_orig(c);
        return;
    }
    memcpy(tw_ev_mine, g_tw_ev, sizeof(uint32_t) * 6 * (nm < TW_EV ? nm : TW_EV));
    /* the game's, for real, its callees' calls recorded */
    g_tw_ev_n = 0;
    g_tw_rec = 1;
    *c = in;
    f_721e44_orig(c);
    g_tw_rec = 0;
    const uint32_t no = g_tw_ev_n;
    const char *why = NULL;
    uint32_t at = 0, i;
    if (nm != no || nm > TW_EV || tf_n > TF_UNDO)
        why = nm > TW_EV || tf_n > TF_UNDO ? "too many to compare" : "the number of calls";
    for (i = 0; !why && i < nm; i++)
        if (memcmp(tw_ev_mine[i], g_tw_ev[i], 24)) {
            why = "a call";
            at = i;
        }
    /* what this way stored, as the game's left it: but an anim's frame fields (+344..+383), which
     * UpdateRenderFrame (run by the game's, not by this way) may change, compared in the calls */
    static uint32_t aset[8192];     /* the anims called, as a set */
    memset(aset, 0, sizeof aset);
    for (uint32_t e = 0; e < nm && e < TW_EV; e++)
        if (tw_ev_mine[e][0] == 'U')
            for (uint32_t h = (tw_ev_mine[e][1] >> 3) * 2654435761u >> 19;; h = (h + 1) & 8191)
                if (!aset[h] || aset[h] == tw_ev_mine[e][1]) {
                    aset[h] = tw_ev_mine[e][1];
                    break;
                }
    for (i = 0; !why && i < ns; i++) {
        const uint32_t ad = tf_undo[i].a;
        int frame = 0;
        /* the anim whose +344..+383 it would be: at ad - 344 - (0..39); anims are 8-aligned */
        for (uint32_t d = 344 + (ad & 7u); d < 384 && !frame; d += 8)
            for (uint32_t h = ((ad - d) >> 3) * 2654435761u >> 19; aset[h]; h = (h + 1) & 8191)
                if (aset[h] == ad - d) {
                    frame = 1;
                    break;
                }
        if (!frame && memcmp(tf_undo[i].now, G(ad), tf_undo[i].n)) {
            why = "a store";
            at = i;
        }
    }
    checked++;
    stores_n += ns;
    calls_n += no;
    if (why && ++bad <= 20) {
        if (!strcmp(why, "a store")) {
            uint64_t mv = 0, gv = 0;
            memcpy(&mv, tf_undo[at].now, tf_undo[at].n);
            memcpy(&gv, G(tf_undo[at].a), tf_undo[at].n);
            rt_log("[verify] TowerScrollingBg::Update (native) differs: store %u of %u at %#x (%u bytes): %#llx, the game's %#llx\n", at, ns,
                   tf_undo[at].a, tf_undo[at].n, (unsigned long long)mv, (unsigned long long)gv);
        } else if (!strcmp(why, "a call"))
            rt_log("[verify] TowerScrollingBg::Update (native) differs: call %u of %u: %c %#x %#x %#x %#x %#x / the game's %c %#x %#x %#x %#x %#x\n",
                   at, nm, tw_ev_mine[at][0], tw_ev_mine[at][1], tw_ev_mine[at][2], tw_ev_mine[at][3], tw_ev_mine[at][4], tw_ev_mine[at][5],
                   g_tw_ev[at][0], g_tw_ev[at][1], g_tw_ev[at][2], g_tw_ev[at][3], g_tw_ev[at][4], g_tw_ev[at][5]);
        else
            rt_log("[verify] TowerScrollingBg::Update (native) differs: %s (%u calls, the game's %u; %u stores)\n", why, nm, no, tf_n);
    }
    if (checked % 16 == 0 || !(checked & (checked - 1)))
        rt_log("[verify] TowerScrollingBg::Update (native): %u calls checked (%u callee calls, %u stores), %u differ\n", checked, calls_n, stores_n, bad);
}
static int tower_was_hit;
static void tower_update(Ctx *c);
extern int g_ts_on;
extern uint64_t g_ts[32];
void nat__ZN16TowerScrollingBg6UpdateEP20ycUpdateQueueContext(Ctx *c)
{
    THR_AUDIT(c);
    if (g_ts_on <= 0) {
        tower_update(c);
        return;
    }
    tower_was_hit = 0;
    const uint64_t i0 = v3k_icount();
    const int tr = g_tw_trace_on;
    if (!tr) {                  /* (the UpdateRenderFrame and palette Set calls counted) */
        g_tw_trace_n = g_tw_pal_n = 0;
        g_tw_trace_on = 1;
    }
    tower_update(c);
    if (!tr) {
        g_tw_trace_on = 0;
        g_ts[20] += g_tw_trace_n;
        g_ts[21] += g_tw_pal_n;
    }
    const int k = tower_was_hit ? 16 : 18;     /* (tower.c's TS_UPD_HIT, TS_UPD_MISS) */
    g_ts[k]++;
    g_ts[k + 1] += v3k_icount() - i0;
}
static void tower_update(Ctx *c)
{
    static int on = -1, verify;
    static uint32_t hits, calls, bad, refresh;
    if (on < 0) {
        on = getenv("MINA_NO_TOWER") == NULL;
        verify = getenv("MINA_VERIFY_TOWER") != NULL;
        const char *r = getenv("MINA_TOWER_REFRESH");
        refresh = r ? (uint32_t)atoi(r) : 0;
    }
    const uint32_t O = (uint32_t)c->x[0];
    const uint32_t region = (uint32_t)rt_ld64(G(O + 0x168));
    const uint32_t mgr = region ? (uint32_t)rt_ld64(G(region + 0x408)) : 0;
    const uint32_t info = (uint32_t)rt_ld64(G(O + 0xa8));
    const uint32_t name = info ? (uint32_t)rt_ld64(G(info + 0x40)) : 0;
    if (!on || !mgr || !*(uint8_t *)G(mgr + 0x38) || !name ||
        (*(uint8_t *)G(O + 0x818) && !rt_ld64(G(O + 0x7d0)))) {
        f_721e44_orig(c);
        return;
    }
    /* the manager's entry of this name: a list of pages */
    const uint32_t str = (uint32_t)rt_ld64(G(name));
    const uint32_t id = str ? rt_ld32(G(str + 0x30)) : 0;
    const uint32_t base = (uint32_t)rt_ld64(G(mgr + 0x40)), step = (uint32_t)rt_ld64(G(mgr + 0x48));
    uint32_t pg = (uint32_t)rt_ld64(G(mgr + 0x70)), E = 0;
    for (; pg && !E; pg = (uint32_t)rt_ld64(G(pg + 8))) {
        const uint32_t n = (uint32_t)rt_ld64(G(pg + 0x10));
        for (uint32_t i = 0; i < n; i++)
            if (rt_ld32(G(pg + base + step * i)) == id) {
                E = pg + base + step * i;
                break;
            }
    }
    const float a = *(float *)G(O + 0x170);
    if (!str || !E || !(a > -1e6f && a < 1e6f)) {
        f_721e44_orig(c);
        return;
    }
    float f = fmodf(a, 1.0f);
    if (f < 0.0f)
        f += 1.0f;
    TowerKey k;
    memset(&k, 0, sizeof k);
    k.self = O;
    k.entry = E;
    k.tiles = (uint32_t)rt_ld64(G(O + 0x180));
    k.map = rt_ld32(G(O + 0x188));
    k.cells = (uint32_t)rt_ld64(G(E + 0xb8));
    k.quarter = (uint32_t)(f * 4.0f);
    if (k.quarter > 3)
        k.quarter = 3;
    k.whole = (int32_t)a;
    k.w[0] = (int32_t)rt_ld32(G(E + 0xa8));
    k.w[1] = (int32_t)rt_ld32(G(E + 0xac));
    k.w[2] = (int32_t)rt_ld32(G(E + 0xb0));
    k.w[3] = (int32_t)rt_ld32(G(E + 0xb4));
    k.w[4] = (int32_t)rt_ld32(G(O + 0x7fc));
    k.w[5] = (int32_t)rt_ld32(G(O + 0x800));
    k.w[6] = (int32_t)rt_ld32(G(O + 0x804));
    k.w[7] = (int32_t)rt_ld32(G(O + 0x814));
    /* a state of the first tile: a tower made anew at an old one's place starts all clear */
    k.w[8] = k.tiles ? (int32_t)rt_ld32(G(k.tiles + 0x14)) : 0;
    k.w[9] = k.tiles ? (int32_t)rt_ld32(G(k.tiles + 0xbc)) : 0;
    /* this tower's entry (two towers whose addresses shared (O >> 6) & 3 used to push each
     * other out on every call: none of the calls matched) */
    TowerKey *m = NULL;
    for (int i = 0; i < 4 && !m; i++)
        if (g_tower[i].self == O)
            m = &g_tower[i];
    if (!m) {
        static unsigned next;
        m = &g_tower[next++ & 3];
        memset(m, 0, sizeof *m);
    }
    const uint32_t age = m->age;
    k.age = age;
    calls++;
    const int hit = !memcmp(m, &k, sizeof k) && (!refresh || age % refresh != refresh - 1);
    m->age = age + 1;
    if (verify && calls % 256 == 0)
        rt_log("[verify] TowerScrollingBg::Update: %u calls, %u with nothing moved, %u differ, %u bytes compared (last)\n", calls, hits, bad, tw_bytes);
    if (!hit) {
        tower_miss(c);
        k.w[8] = k.tiles ? (int32_t)rt_ld32(G(k.tiles + 0x14)) : 0;
        k.w[9] = k.tiles ? (int32_t)rt_ld32(G(k.tiles + 0xbc)) : 0;
        k.age = age + 1;
        *m = k;
        return;
    }
    hits++;
    tower_was_hit = 1;
    if (!verify) {
        tower_hit(c, O, k.quarter);
        return;
    }
    /* verified: the game's Update runs (not this way too: the barriers' UpdateRenderFrame may
     * allocate and free, it cannot run twice from the same memory); with nothing moved it must
     * leave every region as it was but the barriers' anims (which both do the same way: the
     * quarter at +0x158, 0 at +0x164, 1 at +0x174, then UpdateRenderFrame; those three checked) */
    const uint32_t n = tower_regions(O, k.tiles, k.map);
    tower_take(n, 0);
    /* the anims the barriers' part calls UpdateRenderFrame on, in order */
    uint32_t nexp = 0;
    for (uint32_t i = 0; i < (uint32_t)rt_ld64(G(O + 0x7b8)); i++)
        for (uint32_t pass = 0; pass < 2; pass++) {
            const uint32_t B = (uint32_t)rt_ld64(G(O + 0x7b0)) + (pass ? 0x1d0u : 0x150u) + (i << 9), size = pass ? 8 : 32;
            for (uint32_t j = 0; j < (uint32_t)rt_ld64(G(B + 8)) && nexp < TW_TRACE; j++)
                tw_expect[nexp++] = (uint32_t)rt_ld64(G((uint32_t)rt_ld64(G(B)) + j * size));
        }
    const Ctx in = *c;
    g_tw_trace_n = g_tw_pal_n = 0;
    g_tw_trace_on = 1;
    f_721e44_orig(c);
    g_tw_trace_on = 0;
    *c = in;
    /* the game's code called UpdateRenderFrame on the barriers' anims only, in that order, and
     * set no palette: then all it wrote to the "via calls" memory came from the barriers' part,
     * which this way does the same */
    const int same_calls = g_tw_pal_n == 0 && g_tw_trace_n == nexp && !memcmp(g_tw_trace, tw_expect, nexp * 4);
    uint32_t d = 0;
    if (!same_calls) {
        d = 1;
        if (bad < 30)
            rt_log("[verify] TowerScrollingBg::Update differs: call %u, tower %#x: the game's code made %u UpdateRenderFrame calls (%u expected) and %u palette sets\n",
                   calls, O, g_tw_trace_n, nexp, g_tw_pal_n);
    }
    uint32_t nb = 0;
    for (uint32_t i = 0; i < n && !d; i++) {
        const TwReg *r = &tw_reg[i];
        const uint8_t *g = G(r->at), *bf = tw_buf[0] + r->off;
        if (r->kind == 4) {
            const uint32_t A = r->at - 0x48;
            nb++;
            if (rt_ld32(G(A + 0x158)) != k.quarter || rt_ld32(G(A + 0x164)) != 0 || *(uint8_t *)G(A + 0x174) != 1) {
                d = 1;
                if (bad < 30)
                    rt_log("[verify] TowerScrollingBg::Update differs: call %u, tower %#x, barrier anim %#x: %u %u %u (quarter %u)\n", calls, O, A,
                           rt_ld32(G(A + 0x158)), rt_ld32(G(A + 0x164)), *(uint8_t *)G(A + 0x174), k.quarter);
            }
            continue;
        }
        if (!memcmp(g, bf, r->len))
            continue;
        if (r->kind == 6) {
            tw_shared++;        /* written by the barriers' UpdateRenderFrame calls */
            continue;
        }
        d = 1;
        for (uint32_t j = 0; j < r->len; j++)
            if (g[j] != bf[j]) {
                if (bad < 30)
                    rt_log("[verify] TowerScrollingBg::Update differs: call %u, tower %#x, region %u of %u (kind %u) at %#x +%#x: before %02x, the game's %02x\n",
                           calls, O, i, n, r->kind, r->at, j, bf[j], g[j]);
                break;
            }
    }
    bad += d;
    if (hits % 64 == 0)
        rt_log("[verify] TowerScrollingBg::Update: %u calls, %u with nothing moved checked (tiles, their anims and objects, %u barrier anims), %u differ, %u bytes compared, %u regions written by the barriers' UpdateRenderFrame\n",
               calls, hits, nb, bad, tw_bytes, tw_shared);
}

/* ---- ycCutterAnimComponent::UpdateRenderFrame: its indices checked ------------------------------
 * The render frame is the anim's (O+0x40) frame (+0x28, 0x58 each, +0x18 of them) that the
 * current animation's (data +0x10: list +0x30, 0x38 each, count +0x28 >> 34) track (+0x20,
 * 0x18 each, count +0x18 >> 34) names at the frame index (O+0x158). The console crashed in a
 * long play (ycCutterAnimFrame::InitTexture on a frame 0x5_8e8d4b20: an index far out of its
 * anim's frames, on the game thread). An index or pointer out of range keeps the frame
 * shown (logged, with the component) instead. */
void f_d3d2c_orig(Ctx *c);
int anim_render_change(Ctx *c, uint32_t O, uint32_t f);
int anim_verify_urf(void);
void anim_verify_same(Ctx *c, uint32_t O, uint32_t F);
/* (out of range: the checks again, to say which, logged; the frame kept) */
static __attribute__((noinline, cold)) void urf_bad(Ctx *c, const uint64_t O)
{
    GM_BEGIN;
    const uint32_t an = rt_ld32(GP(O + 0x17c));
    const uint64_t anim = lp(O + 0x40);
    const char *why = NULL;
    uint64_t nan = 0, nfr = 0, nf = 0;
    uint32_t fi = rt_ld32(GP(O + 0x158)), f = 0;
    uint64_t data = 0, lst = 0, A = 0, trk = 0, frames = 0;
    if (!guest_ptr_ok((uint32_t)anim) || !guest_ptr_ok((uint32_t)(data = lp(anim + 0x10))))
        why = "anim";
    else if (an >= (nan = rt_ld64(GP(data + 0x28)) >> 34) || !guest_ptr_ok((uint32_t)(lst = lp(data + 0x30))))
        why = "animation";
    else if (A = lst + 0x38ull * an, fi >= (nfr = rt_ld64(GP(A + 0x18)) >> 34) || !guest_ptr_ok((uint32_t)(trk = lp(A + 0x20))))
        why = "frame index";
    else if (f = rt_ld32(GP(trk + 0x18ull * fi)), f >= (nf = rt_ld32(GP(anim + 0x18))) ||
             !guest_ptr_ok((uint32_t)(frames = lp(anim + 0x28))))
        why = "frame";
    static int told;
    if (told++ < 20)
        rt_log("[anim] component %#llx (vtable %#x, entity %#x): %s out of range (anim %#llx, animation %u of %llu, "
               "index %u of %llu, frame %u of %llu); frame kept\n",
               (unsigned long long)O, rt_ld32(GP(O)), rt_ld32(GP(O + 0x10)), why ? why : "?", (unsigned long long)anim, an,
               (unsigned long long)nan, fi, (unsigned long long)nfr, f, (unsigned long long)nf);
    c->x[0] = O;
}
/* guest_ptr_ok with the heap's range first (where the anims' data is) */
static inline int ptr_ok_heap_first(uint32_t a)
{
    return a - g_ok_lo[1] < g_ok_len[1] || a - g_ok_lo[0] < g_ok_len[0];
}
static void urf_body(Ctx *c);
/* the last urf_body call that ended with its frame shown: the component and the frame */
static uint32_t urf_shown_o, urf_shown_f;
extern int g_ts_on;
extern uint64_t g_ts[32];
void nat__ZN21ycCutterAnimComponent17UpdateRenderFrameEv(Ctx *c)
{
    THR_AUDIT(c);
    if (__builtin_expect(g_tw_stub | g_tw_rec, 0)) {
        const uint32_t a = (uint32_t)c->x[0];
        tw_stub_ev('U', a, rt_ld32(G(a + 344)), rt_ld32(G(a + 356)), *(uint8_t *)G(a + 372), rt_ld32(G(a + 380)));
        if (g_tw_stub)
            return;
    }
    if (__builtin_expect(g_ts_on > 0 && g_tw_trace_on, 0)) {   /* (MINA_TOWER_STATS: its instructions in the tower's Update) */
        const uint64_t i0 = v3k_icount();
        urf_body(c);
        g_ts[23] += v3k_icount() - i0;
        return;
    }
    urf_body(c);
}
static void urf_body(Ctx *c)
{
    CALLS(3);
    if (__builtin_expect(g_tw_trace_on, 0) && g_tw_trace_n < TW_TRACE)
        g_tw_trace[g_tw_trace_n++] = (uint32_t)c->x[0];
    GM_BEGIN;
    const uint32_t O = (uint32_t)c->x[0];
    const uint32_t an = rt_ld32(GP(O + 0x17c));
    if ((int32_t)an < 0) {
        f_d3d2c_orig(c);
        return;
    }
    /* the same checks as urf_bad's, 32-bit (a count >> 34 is its high word >> 2; addresses wrap
     * at 32 bits in GP either way): fewer registers, nothing kept for the log */
    const uint32_t anim = rt_ld32(GP(O + 0x40));
    if (!ptr_ok_heap_first(anim))
        goto bad;
    const uint32_t data = rt_ld32(GP(anim + 0x10));
    if (!ptr_ok_heap_first(data) || an >= rt_ld32(GP(data + 0x2c)) >> 2)
        goto bad;
    const uint32_t lst = rt_ld32(GP(data + 0x30));
    if (!ptr_ok_heap_first(lst))
        goto bad;
    const uint32_t A = lst + 0x38u * an, fi = rt_ld32(GP(O + 0x158));
    if (fi >= rt_ld32(GP(A + 0x1c)) >> 2)
        goto bad;
    const uint32_t trk = rt_ld32(GP(A + 0x20));
    if (!ptr_ok_heap_first(trk))
        goto bad;
    const uint32_t f = rt_ld32(GP(trk + 0x18u * fi));
    if (f >= rt_ld32(GP(anim + 0x18)))
        goto bad;
    const uint32_t frames = rt_ld32(GP(anim + 0x28));
    if (!ptr_ok_heap_first(frames))
        goto bad;
    {
        /* the usual case natively: the frame's texture set up (InitTexture returns at once on
         * its flag 4) and the same frame and texture as shown (the original's early return) */
        const uint32_t F = frames + 0x58u * f;
        if (rt_ld32(GP(F + 0x40)) & 4) {
            if (rt_ld32(GP(O + 0x48)) == F && rt_ld64(GP(O + 0x110)) == rt_ld64(GP(F + 0x10))) {
                urf_shown_o = O;
                urf_shown_f = F;
                static int urf_verify = -1;
                if (__builtin_expect(urf_verify != 0, 0)) {
                    if (urf_verify < 0)
                        urf_verify = anim_verify_urf();
                    if (urf_verify)
                        anim_verify_same(c, O, F);
                }
                c->x[0] = O;
                CALLS(4);
                return;
            }
            /* a new frame: natively too (runtime/src/anim.c) */
            if (anim_render_change(c, O, f)) {
                CALLS(23);
                urf_shown_o = O;
                urf_shown_f = F;
                return;
            }
        }
        f_d3d2c_orig(c);
        return;
    }
bad:
    urf_bad(c, O);
}

/* ---- CombatShape::UpdateShapes(dt, names, n): its common cases natively -----------------------
 * - the owner's anim (S+0x58) at the same position, animation, frame, scale (and rotation, when
 *   S+0x40 asks for it: the game's acosf) as the last time and nothing moved: the timers
 *   (+0x44, +0x48) advance, the motion (+0x90..0x98) is stored, the bounds' offset (+0xc0, +0xc8)
 *   cleared, 0 returned;
 * - the same, but moved, with every shape kept: the shapes moved and the bounds made again, 1;
 * - no anim (S+0x58 clear, ~2/3 of the calls in the tower climb): the position from the entity,
 *   the shapes moved (those flagged so) and the bounds made again, 1.
 * That decided from reads only; anything else with an anim (a new frame, animation, scale or
 * rotation, a shape not kept yet) goes to shapes_slow: the shapes looked up again by name, also
 * natively unless a shape must be allocated, freed or added to the list. The arithmetic in the
 * original's order (fp-contract off). MINA_NO_NATIVES=ShapesFast (all of it) or ShapesSlow.
 * MINA_VERIFY_SHAPES=1: each native return checked against the original (the shape, its list
 * and its shapes' data). MINA_SHAPES_STATS=1: the calls by case, how many of each ran the
 * original, and why the slow path did. */
void f_987cac_orig(Ctx *c);
static int shapes_fast(Ctx *c);
static uint32_t shsl_bail[8], shsl_done;
static uint32_t sh_dbg[6]; /* MINA_VERIFY_SHAPES: the last native return (path, same, stl, kind 0, fl 0, keep 0) */
/* MINA_SHAPES_STATS=1: the calls by case (the order of shapes_fast's checks) */
static uint32_t shst_r[16], shst_f[16], shst_tot;
static int g_sh_old; /* MINA_SHAPES_STEP2_AB (below) */
static int shapes_stats(Ctx *c)
{
    GM_BEGIN;
    const uint64_t S = c->x[0];
    const uint32_t st = rt_ld32(GP(S + 0xb4));
    const uint64_t A = lp(S + 0x58);
    int k;
    if (st & 8) k = 0;
    else if (!A) k = 2;
    else if ((st >> 3) & 2) k = 1;
    else if (rt_ld64(GP(S + 0x60)) != A) k = 3;
    else if (*(uint8_t *)GP(S + 0xbd)) k = 4;
    else if (*(uint8_t *)GP(lp(S + 0x38) + 0x254)) k = 5;
    else if (rt_ld32(GP(S + 0x68)) != rt_ld32(GP(A + 0x17c)) || rt_ld32(GP(S + 0xb0)) != rt_ld32(GP(A + 0x158))) k = 6;
    else if (!(ldfp(S + 0x9c) == ldfp(A + 0x190)) || !(ldfp(S + 0xa0) == ldfp(A + 0x194)) || !(ldfp(S + 0xa4) == ldfp(A + 0x198))) k = 7;
    else if (*(uint8_t *)GP(S + 0x40)) k = 8;
    else k = 9;
    shst_r[k]++;
    return k;
}
static void shapes_stats_done(int k, int fast)
{
    shst_f[k] += !fast;
    if ((++shst_tot & 0x3fff) == 0)
        rt_log("[shapes] %u calls; class: calls/to the game: st8 %u/%u st10 %u/%u noA %u/%u A!=60 %u/%u bd %u/%u e254 %u/%u "
               "frame %u/%u scale %u/%u rot %u/%u same %u/%u\n", shst_tot, shst_r[0], shst_f[0], shst_r[1], shst_f[1],
               shst_r[2], shst_f[2], shst_r[3], shst_f[3], shst_r[4], shst_f[4], shst_r[5], shst_f[5], shst_r[6], shst_f[6],
               shst_r[7], shst_f[7], shst_r[8], shst_f[8], shst_r[9], shst_f[9]);
    if ((shst_tot & 0x3fff) == 0)
        rt_log("[shapes] the slow path natively %u; to the game's code: e254 %u, >32 shapes %u, list to grow %u, "
               "to allocate %u, to free %u, null name %u, long name %u\n", shsl_done, shsl_bail[0], shsl_bail[1],
               shsl_bail[2], shsl_bail[3], shsl_bail[4], shsl_bail[5], shsl_bail[6]);
}
extern int g_core_vgame;
void nat__ZN11CombatShape12UpdateShapesEfPPKcj(Ctx *c)
{
    THR_AUDIT(c);
    CALLS(5);
    if (__builtin_expect(g_core_vgame, 0)) { /* MINA_VERIFY_CORE's second run: the game's code */
        f_987cac_orig(c);
        return;
    }
    static int verify = -1;
    if (verify < 0)
        verify = getenv("MINA_VERIFY_SHAPES") != NULL;
    if (!verify) {
        static int stats = -1, ab;
        if (stats < 0) {
            stats = getenv("MINA_SHAPES_STATS") != NULL;
            ab = getenv("MINA_SHAPES_AB") != NULL;
        }
        static int ab2 = -1;
        if (ab2 < 0)
            ab2 = getenv("MINA_SHAPES_STEP2_AB") != NULL;
        if (ab2) {
            /* MINA_SHAPES_STEP2_AB=1: the bounds' code before and after the step by turns, call by
             * call, in guest instructions, by case (noA, the same frame moved: the two using it) */
            static uint32_t k2, rnd = 12345;
            static uint64_t ic2[2][16], n2[2][16];
            const int cls = shapes_stats(c);
            /* the arm by a pseudo-random bit: by turns, the same objects (called in the same order
             * each frame) would always get the same arm */
            rnd = rnd * 1103515245u + 12345u;
            const int arm = (rnd >> 16) & 1;
            k2++;
            g_sh_old = arm;
            const uint64_t i0 = v3k_icount();
            const int fast = shapes_fast(c);
            const uint64_t d = v3k_icount() - i0;
            g_sh_old = 0;
            if (!fast)
                f_987cac_orig(c);
            else
                ic2[arm][cls] += d, n2[arm][cls]++;
            if ((k2 & 0xffff) == 0) {
                rt_log("[shapes-ab] noA: before %llu calls %.1f a call, after %llu calls %.1f a call; same: before %llu "
                       "calls %.1f, after %llu calls %.1f\n", (unsigned long long)n2[1][2],
                       n2[1][2] ? (double)ic2[1][2] / n2[1][2] : 0.0, (unsigned long long)n2[0][2],
                       n2[0][2] ? (double)ic2[0][2] / n2[0][2] : 0.0, (unsigned long long)n2[1][9],
                       n2[1][9] ? (double)ic2[1][9] / n2[1][9] : 0.0, (unsigned long long)n2[0][9],
                       n2[0][9] ? (double)ic2[0][9] / n2[0][9] : 0.0);
                memset(ic2, 0, sizeof ic2);
                memset(n2, 0, sizeof n2);
            }
            return;
        }
        if (ab) {
            /* MINA_SHAPES_AB=1: the game's code and this by turns, call by call, each timed on
             * the game's clock */
            static uint32_t n;
            static uint64_t us[2];
            const int orig = n & 1;
            if ((++n & 65535) == 0) {
                rt_log("[shapes] 32768 calls each: the game's code %.2f ms, the native %.2f ms\n", us[1] / 1000.0,
                       us[0] / 1000.0);
                us[0] = us[1] = 0;
            }
            const uint64_t t0 = now_us();
            if (orig || !shapes_fast(c))
                f_987cac_orig(c);
            us[orig] += now_us() - t0;
            return;
        }
        extern int g_core_ic;
        extern uint64_t g_shapes_ic[2][16], g_shapes_icn[2][16];
        const int ic = g_core_ic > 0;
        const int k = stats || ic ? shapes_stats(c) : 0;
        const uint64_t i0 = ic ? v3k_icount() : 0;
        const int fast = shapes_fast(c);
        if (!fast)
            f_987cac_orig(c);
        else
            CALLS(6);
        if (ic) {
            g_shapes_ic[!fast][k] += v3k_icount() - i0;
            g_shapes_icn[!fast][k]++;
        }
        if (stats)
            shapes_stats_done(k, fast);
        return;
    }
    /* MINA_VERIFY_SHAPES=1: a fast return checked against the original on the same object: the
     * shape (0x1a0 bytes), its kept shapes' data (0x18 bytes each) and the return */
    GM_BEGIN;
    static uint32_t checked, moved, bad;
    static uint8_t s0[0x1a0], s1[0x1a0], d0[64][0x18], d1[64][0x18], t0[64 * 32], t1[64 * 32];
    static uint32_t dp[64];
    const uint64_t S = c->x[0];
    memcpy(s0, GP(S), sizeof s0);
    const uint64_t vA = lp(S + 0x58);
    const uint32_t vfr = vA ? rt_ld32(GP(vA + 0x158)) : 0, van = vA ? rt_ld32(GP(vA + 0x17c)) : 0;
    uint32_t nd = 0;
    const uint64_t tab0 = lp(S + 0x178), cnt0 = rt_ld64(GP(S + 0x180));
    const uint32_t nt = cnt0 < 64 ? (uint32_t)cnt0 : 64;
    memcpy(t0, GP(tab0), 32 * nt);
    {
        for (uint64_t i = 0; i < cnt0 && nd < 64; i++)
            if ((dp[nd] = (uint32_t)rt_ld64(GP(tab0 + 32 * i + 8))))
                memcpy(d0[nd], GP(dp[nd]), 0x18), nd++;
    }
    const Ctx save = *c;
    sh_dbg[0] = 0;
    if (!shapes_fast(c)) {
        f_987cac_orig(c);
        return;
    }
    const uint64_t mine = c->x[0];
    /* everything the native wrote saved first, then restored (they overlap: a short list sits in
     * the shape itself, its first 4 entries at +0xf8..+0x178, inside the 0x1a0 bytes saved).
     * MINA_VERIFY_SHAPES_OLD_ORDER=1: the order used before 426cbdf (the list saved after the
     * shape was restored), to show its false differences. */
    static int old_order = -1;
    if (old_order < 0)
        old_order = getenv("MINA_VERIFY_SHAPES_OLD_ORDER") != NULL;
    if (old_order) {
        memcpy(s1, GP(S), sizeof s1);
        memcpy(GP(S), s0, sizeof s0);
        for (uint32_t k = 0; k < nd; k++)
            memcpy(d1[k], GP(dp[k]), 0x18), memcpy(GP(dp[k]), d0[k], 0x18);
        memcpy(t1, GP(tab0), 32 * nt);
        memcpy(GP(tab0), t0, 32 * nt);
    } else {
        memcpy(s1, GP(S), sizeof s1);
        for (uint32_t k = 0; k < nd; k++)
            memcpy(d1[k], GP(dp[k]), 0x18);
        memcpy(t1, GP(tab0), 32 * nt);
        memcpy(GP(tab0), t0, 32 * nt);
        for (uint32_t k = 0; k < nd; k++)
            memcpy(GP(dp[k]), d0[k], 0x18);
        memcpy(GP(S), s0, sizeof s0);
    }
    *c = save;
    f_987cac_orig(c);
    checked++;
    moved += mine != 0;
    static uint32_t inl;
    inl += tab0 >= S && tab0 < S + 0x1a0;
    int dk = -1;
    for (uint32_t k = 0; k < nd && dk < 0; k++)
        if (memcmp(d1[k], GP(dp[k]), 0x18))
            dk = (int)k;
    if (dk < 0 && (lp(S + 0x178) != tab0 || memcmp(t1, GP(tab0), 32 * nt)))
        dk = 100; /* the list (types, data, flags) */
    if (dk == 100 && bad < 10) {
        uint32_t o = 0;
        while (o < 32 * nt && t1[o] == ((uint8_t *)GP(tab0))[o]) o++;
        o &= ~3u;
        const uint64_t nm0 = save.x[1] ? rt_ld64(GP(save.x[1])) : 0;
        if (o < 32 * nt)
            rt_log("[verify]   list differs at +%#x: mine %08x, game %08x, before %08x; n %u, name 0 '%.40s', "
                   "+0x198 %#x, +0x40 %u; the anim's frame %d then %d, animation %d then %d\n", o, rt_ld32(t1 + o),
                   rt_ld32(GP(tab0 + o)), rt_ld32(t0 + o), (unsigned)save.x[2], nm0 ? (const char *)GP(nm0) : "",
                   rt_ld32(s0 + 0x198), s0[0x40], (int)vfr, vA ? (int)rt_ld32(GP(vA + 0x158)) : 0, (int)van,
                   vA ? (int)rt_ld32(GP(vA + 0x17c)) : 0);
        rt_log("[verify]   S %#llx, list %#llx, shape 0 data %#x\n", (unsigned long long)S, (unsigned long long)tab0, nd ? dp[0] : 0);
        rt_log("[verify]   mine by path %u (1 fast moved, 2 slow): same %u, b4 %u, kind %u, found by %u, keep %u; S+0x68 %d S+0xb0 %d\n",
               sh_dbg[0], sh_dbg[1], sh_dbg[2], sh_dbg[3], sh_dbg[4], sh_dbg[5], (int)rt_ld32(s0 + 0x68), (int)rt_ld32(s0 + 0xb0));
    }
    if ((memcmp(s1, GP(S), sizeof s1) || mine != c->x[0] || dk >= 0) && bad++ < 10) {
        unsigned i = 0;
        while (i < sizeof s1 && s1[i] == ((uint8_t *)GP(S))[i]) i++;
        rt_log("[verify] UpdateShapes differs at +%#x: %02x / %02x, returns %llu / %llu, shape data %d\n", i,
               i < sizeof s1 ? s1[i] : 0, i < sizeof s1 ? ((uint8_t *)GP(S))[i] : 0, (unsigned long long)mine,
               (unsigned long long)c->x[0], dk);
        rt_log("[verify]   anim %#x, before b4 %#x, n50 %u n54 %u be %u cnt %u; bounds mine / game:\n",
               rt_ld32(s0 + 0x58), rt_ld32(s0 + 0xb4), rt_ld32(s0 + 0x50), rt_ld32(s0 + 0x54), s0[0xbe],
               rt_ld32(s0 + 0x180));
        for (int k = 0; k < 6; k++)
            rt_log("[verify]   +%#x %08x / %08x (was %08x)\n", 0x14 + 4 * k, rt_ld32(s1 + 0x14 + 4 * k),
                   rt_ld32(GP(S + 0x14 + 4 * k)), rt_ld32(s0 + 0x14 + 4 * k));
        for (uint32_t k = 0; k < nd && k < 8; k++)
            rt_log("[verify]   shape %u: %08x %08x %08x %08x %08x %08x\n", k, rt_ld32(d0[k]), rt_ld32(d0[k] + 4),
                   rt_ld32(d0[k] + 8), rt_ld32(d0[k] + 12), rt_ld32(d0[k] + 16), rt_ld32(d0[k] + 20));
        {
            const uint64_t tab = lp(S + 0x178);
            for (uint32_t k = 0; k < rt_ld32(s0 + 0x180) && k < 8; k++)
                rt_log("[verify]   entry %u: type %u ptr %#x flags %#x\n", k, rt_ld32(GP(tab + 32 * k)),
                       rt_ld32(GP(tab + 32 * k + 8)), rt_ld32(GP(tab + 32 * k + 16)));
        }
    }
    if ((checked & 0xfff) == 0)
        rt_log("[verify] UpdateShapes: %u fast returns checked (%u moved, %u with the list inside the shape), %u differ\n",
               checked, moved, inl, bad);
}
#define LB8(a) (*(uint8_t *)GP(a))
/* One shape taken into the bounds (bc centre, bh half sizes), as the game's loop at 0x100988044 /
 * 0x1009880a4: type 1 box (corner, size), 4 (centre, half sizes), 8 (centre, radius). */
static inline __attribute__((always_inline)) void shapes_acc(uint8_t *gm_, uint64_t q, uint32_t ty, float bc[3], float bh[3])
{
    const float px = ldfp(q), py = ldfp(q + 4), pz = ldfp(q + 8);
    float c0, c1, c2, h0, h1, h2;
    if (ty == 1) {
        const float z1 = pz + ldfp(q + 0x14);
        const float zl = pz < z1 ? pz : z1, z0 = pz + 0.0f, zh = z0 < z1 ? z1 : z0;
        const float dz = zh - zl;
        const float x2 = px + ldfp(q + 0xc), y2 = py + ldfp(q + 0x10);
        const float xl = x2 > px ? px : x2, yl = y2 > py ? py : y2;
        const float x0 = px + 0.0f, y0 = py + 0.0f;
        const float xh = x2 > x0 ? x2 : x0, yh = y2 > y0 ? y2 : y0;
        h0 = (xh - xl) * 0.5f;
        h1 = (yh - yl) * 0.5f;
        h2 = dz * 0.5f;
        c0 = xl + h0;
        c1 = yl + h1;
        c2 = zl + h2;
    } else if (ty == 4) {
        c0 = px, c1 = py, c2 = pz;
        h0 = ldfp(q + 0xc), h1 = ldfp(q + 0x10), h2 = ldfp(q + 0x14);
    } else {
        c0 = px, c1 = py, c2 = pz;
        h0 = h1 = h2 = ldfp(q + 0xc);
    }
    {
        float lo = bc[2] - bh[2];
        const float sl = c2 - h2;
        lo = lo < sl ? lo : sl;
        float hi = bc[2] + bh[2];
        const float sh = h2 + c2;
        hi = hi < sh ? sh : hi;
        bh[2] = (hi - lo) * 0.5f;
        bc[2] = lo + bh[2];
    }
    const float cc[2] = { c0, c1 }, hh[2] = { h0, h1 };
    for (int k = 0; k < 2; k++) {
        const float sl = cc[k] - hh[k], sh = hh[k] + cc[k];
        float lo = bc[k] - bh[k], hi = bc[k] + bh[k];
        lo = sl > lo ? lo : sl;
        hi = sh > hi ? sh : hi;
        bh[k] = (hi - lo) * 0.5f;
        bc[k] = lo + bh[k];
    }
}
/* The shapes' bounds made again, as the game's loop over the shapes (n of them) does when the
 * owner moved: each kept shape (+0x178, 32 bytes each, count +0x180; its data at +8, its type at
 * +0, its flags at +0x10) of type 1 (box: corner, size), 4 (centre, half sizes) or 8 (centre,
 * radius) moved by the motion (+0x84) with its z set to 0, then taken into the bounds (+0x14
 * centre, +0x20 half sizes: from centre 0, half 0xfe7fffff = -FLT_MAX/2). noanim: no anim (+0x58 clear): only
 * shapes flagged 4 (and not 1) move. The caller has checked that no shape needs the game's code
 * (shapes_rebound_ok). The arithmetic in the game's order, its compares (NaN, -0) included. */
static void shapes_rebound(uint8_t *gm_, uint64_t S, uint32_t n, int noanim)
{
    float bc[3] = { 0.0f, 0.0f, 0.0f }, bh[3];
    bh[0] = bh[1] = bh[2] = hexf(0xfe7fffffu);
    const float mx = ldfp(S + 0x84), my = ldfp(S + 0x88);
    /* the shapes past the list's count are skipped: the loop stops at the smaller of the two */
    const uint32_t tab = rt_ld32(GP(S + 0x178));
    const uint64_t cnt = rt_ld64(GP(S + 0x180));
    const uint32_t m = cnt < n ? (uint32_t)cnt : n;
    for (uint32_t i = 0; i < m; i++) {
        const uint32_t e = tab + 32u * i;
        if (!(rt_ld32(GP(e + 8)) | rt_ld32(GP(e + 12))))
            continue;
        const uint32_t ty = rt_ld32(GP(e));
        if (ty != 1 && ty != 4 && ty != 8)
            continue;
        const uint64_t q = lp(e + 8);
        if (!noanim || !(rt_ld32(GP(e + 0x10)) & 1)) {
            stfp(q, mx + ldfp(q));
            stfp(q + 4, my + ldfp(q + 4));
            rt_st32(GP(q + 8), 0);
        }
        shapes_acc(gm_, q, ty, bc, bh);
    }
    for (int k = 0; k < 3; k++) {
        stfp(S + 0x14 + 4 * k, bc[k]);
        stfp(S + 0x20 + 4 * k, bh[k]);
    }
}
/* MINA_SHAPES_STEP2_AB=1: the code before the step (shapes_acc called, 64-bit loop) by turns
 * with the current, call by call, in guest instructions (v3k_icount) */
static int g_sh_old;
static __attribute__((noinline)) void shapes_acc_old(uint8_t *gm_, uint64_t q, uint32_t ty, float bc[3], float bh[3])
{
    shapes_acc(gm_, q, ty, bc, bh);
}
static __attribute__((noinline)) void shapes_rebound_old(uint8_t *gm_, uint64_t S, uint32_t n, int noanim)
{
    float bc[3] = { 0.0f, 0.0f, 0.0f }, bh[3];
    bh[0] = bh[1] = bh[2] = hexf(0xfe7fffffu);
    const float mx = ldfp(S + 0x84), my = ldfp(S + 0x88);
    const uint64_t tab = lp(S + 0x178), cnt = rt_ld64(GP(S + 0x180));
    for (uint32_t i = 0; i < n; i++) {
        if (i >= cnt)
            continue;
        const uint64_t e = tab + 32ull * i;
        if (!rt_ld64(GP(e + 8)))
            continue;
        const uint32_t ty = rt_ld32(GP(e));
        if (ty != 1 && ty != 4 && ty != 8)
            continue;
        const uint64_t q = lp(e + 8);
        if (!noanim || !(rt_ld32(GP(e + 0x10)) & 1)) {
            stfp(q, mx + ldfp(q));
            stfp(q + 4, my + ldfp(q + 4));
            rt_st32(GP(q + 8), 0);
        }
        shapes_acc_old(gm_, q, ty, bc, bh);
    }
    for (int k = 0; k < 3; k++) {
        stfp(S + 0x14 + 4 * k, bc[k]);
        stfp(S + 0x20 + 4 * k, bh[k]);
    }
}
/* No anim (+0x58 clear), the game's code at 0x100987f54: the position from the entity's
 * (+0x38) +0xb0 +0x10 component (+0xdc, z +0xe4 or 0 with the entity's flag 0x80000 at
 * +0x1d0), the motion, then the shapes: a kept shape not flagged 4 is freed and one flagged
 * 0x20 (and not 1) calls SetShapeFlag: those run the game's code. Returns 1. */
static int shapes_noanim(Ctx *c, uint8_t *gm_, uint64_t S, uint32_t st, float dt)
{
    const uint64_t E = lp(S + 0x38);
    if (!E || !rt_ld64(GP(E + 0xb0)))
        return 0;
    const uint32_t n = rt_ld32(GP(S + (LB8(S + 0xbe) ? 0x54 : 0x50)));
    {
        const uint32_t tab = rt_ld32(GP(S + 0x178));
        const uint64_t cnt = rt_ld64(GP(S + 0x180));
        const uint32_t m = cnt < n ? (uint32_t)cnt : n;
        for (uint32_t i = 0; i < m; i++) {
            const uint32_t e = tab + 32u * i;
            if (!(rt_ld32(GP(e + 8)) | rt_ld32(GP(e + 12))))
                continue;
            const uint32_t f = rt_ld32(GP(e + 0x10));
            if (!(f & 4) || ((f & 0x21) == 0x20))
                return 0;
        }
    }
    stfp(S + 0x44, ldfp(S + 0x44) + dt);
    stfp(S + 0x48, ldfp(S + 0x48) + dt);
    rt_st32(GP(S + 0xb4), ((st >> 3) & 2) | 4);
    if (LB8(S + 0xbf))
        rt_st32(GP(S + 0x48), 0);
    const uint64_t X = lp(lp(E + 0xb0) + 0x10);
    const float z = (rt_ld64(GP(E + 0x1d0)) & 0x80000) ? 0.0f : ldfp(X + 0xe4);
    const float x = ldfp(X + 0xdc), y = ldfp(X + 0xe0);
    stfp(S + 0x98, z - ldfp(S + 0x74));
    stfp(S + 0x90, x - ldfp(S + 0x6c));
    stfp(S + 0x94, y - ldfp(S + 0x70));
    stfp(S + 0x6c, x);
    stfp(S + 0x70, y);
    stfp(S + 0x74, z);
    const float dz = z - ldfp(S + 0x80);
    const float dx = x - ldfp(S + 0x78), dy = y - ldfp(S + 0x7c);
    stfp(S + 0x84, dx);
    stfp(S + 0x88, dy);
    stfp(S + 0x8c, dz);
    stfp(S + 0x78, x);
    stfp(S + 0x7c, y);
    stfp(S + 0x80, z);
    stfp(S + 0xac, z);
    if (__builtin_expect(g_sh_old, 0))
        shapes_rebound_old(gm_, S, n, 1);
    else
        shapes_rebound(gm_, S, n, 1);
    rt_st64(GP(S + 0xc0), 0);
    rt_st32(GP(S + 0xc8), 0);
    c->x[0] = 1;
    return 1;
}
/* ---- UpdateShapes with an anim, every case (the game's code from 0x100987d18 on) --------------
 * A new frame, animation, scale or rotation, another anim, the flag at +0xbd, the flag 0x10 of
 * +0xb4, or a shape not kept yet: the shapes looked up again by name in the anim's properties
 * (GetProperty by hashlittle of the name, then of name "_floor", "_floorAdd" and "_ground", as the
 * game builds them; the property tagged 0xf633fc51ca9e5de7), each one's box made from the
 * property (offset +0x10, half sizes +0x18, angle +0x20) scaled by the anim's scale and its
 * layer's (+0x10 +0xd0), the first one by +0xb8 too, and the global at 0x100e14e28; turned by the
 * angle (and the anim's, with +0x40: the game's acosf) as a quaternion (the game's sincosf, the
 * same code as its import); stored in the kept shape (+0x178) as type 4; the flags 8, 0x10, 0x800
 * as the lookup found it (unless flagged 0x400), +0x44 cleared when the size changed; a shape no
 * longer found forgotten. Then the bounds as the game makes them.
 * All of it decided from reads first: a shape to allocate, to free or to add to the list (the
 * game's allocator, its ycVector), the entity's flag +0x254 (a virtual call per shape), a name
 * too long or null, or more than 32 shapes: the game's code instead. The arithmetic in the
 * game's order, lane by lane where it used NEON (fp-contract off). */
static uint32_t hash_little(const uint8_t *k, uint32_t length);
void nat__ZNK21ycCutterAnimComponent11GetPropertyEjii(Ctx *c);
void rt_sincosf(float x, float *s, float *co);
/* MINA_SHAPES_STATS=1: what sent the slow path to the game's code (shsl_bail, above) */
enum { SHB_E254, SHB_MANY, SHB_GROW, SHB_ALLOC, SHB_FREE, SHB_NONAME, SHB_LONG };
#define SH_PROP_TAG 0xf633fc51ca9e5de7ull
static uint64_t shapes_lookup(Ctx *c, uint8_t *gm_, uint64_t A, const char *s, uint32_t len)
{
    c->x[0] = A;
    c->x[1] = hash_little((const uint8_t *)s, len);
    c->x[2] = 0xffffffffu;
    c->x[3] = 0xffffffffu;
    nat__ZNK21ycCutterAnimComponent11GetPropertyEjii(c);
    const uint64_t p = c->x[0];
    return p && rt_ld64(GP(p)) == SH_PROP_TAG ? p : 0;
}
static inline void shapes_flag(uint8_t *gm_, uint64_t e, uint32_t f, int on)
{
    const uint32_t v = rt_ld32(GP(e + 0x10));
    rt_st32(GP(e + 0x10), on ? v | f : v & ~f);
}
enum { SHK_NONE, SHK_OFFSET, SHK_CUSTOM, SHK_PROP, SHK_CLEAR };
static int shapes_slow(Ctx *c, uint8_t *gm_, uint64_t S, uint32_t st, float dt)
{
    static int off = -1;
    if (off < 0)
        off = rt_native_off("ShapesSlow");
    if (off)
        return 0;
    const uint64_t A64 = rt_ld64(GP(S + 0x58)), A = (uint32_t)A64;
    const uint64_t E = lp(S + 0x38);
    if (!E || LB8(E + 0x254)) {
        shsl_bail[SHB_E254]++;
        return 0;
    }
    uint32_t w20 = (st >> 3) & 2;
    float s1 = ldfp(A + 0x25c), s2 = ldfp(A + 0x260);
    const float s0 = ldfp(A + 0x264);
    const uint64_t P = rt_ld64(GP(A + 0x200));
    if (P) {
        const uint64_t p = (uint32_t)P;
        const float s3 = ldfp(p + 0x94) - ldfp(p + 0xa0);
        const float d0 = ldfp(p + 0x98) - ldfp(p + 0xa4), d1 = ldfp(p + 0x9c) - ldfp(p + 0xa8);
        s1 = s1 - s3;
        s2 = s2 - d0;
        s2 = s2 - d1;
    }
    const float s8 = s1 + ldfp(S + 0xd8);
    const float s9 = s0 + 0.0f;
    const float s10 = (s2 + ldfp(S + 0xdc)) + ldfp(S + 0xe0);
    const float s12 = s8 - ldfp(S + 0x6c), s11 = s10 - ldfp(S + 0x70), m = s9 - ldfp(S + 0x74);
    const int moved = !(s12 == 0.0f) || !(s11 == 0.0f);
    int same = rt_ld64(GP(S + 0x60)) == A64 && !LB8(S + 0xbd) && rt_ld32(GP(S + 0x68)) == rt_ld32(GP(A + 0x17c)) &&
               rt_ld32(GP(S + 0xb0)) == rt_ld32(GP(A + 0x158)) && ldfp(S + 0x9c) == ldfp(A + 0x190) &&
               ldfp(S + 0xa0) == ldfp(A + 0x194) && ldfp(S + 0xa4) == ldfp(A + 0x198);
    if (same && LB8(S + 0x40)) {
        float r = acosf(ldfp(A + 0x18c));
        r = r + r;
        if (ldfp(A + 0x188) < 0.0f)
            r = -r;
        same = ldfp(S + 0xa8) == r;
    }
    uint32_t stl;
    if (!same)
        stl = 2;
    else
        stl = moved ? (w20 | 1) : w20;
    const int loop = !same || stl != 0;
    /* the shapes' plan, from reads only */
    const uint32_t n = rt_ld32(GP(S + (LB8(S + 0xbe) ? 0x54 : 0x50)));
    uint8_t kind[32], keep[32], fl[32];
    uint64_t prop[32];
    if (loop) {
        if (n > 32) {
            shsl_bail[SHB_MANY]++;
            return 0;
        }
        const uint64_t cnt = rt_ld64(GP(S + 0x180)), tab = lp(S + 0x178), names = c->x[1];
        const uint32_t n50 = rt_ld32(GP(S + 0x50)), narg = (uint32_t)c->x[2];
        /* +0x198 (the flags for shapes not kept yet, its 0x400 read by every shape) is read again
         * by the game for each shape: were it a forgotten entry's flags it would change (it is not:
         * the list sits at +0xf8 or on the heap; kept exact anyway) */
        uint32_t f198 = rt_ld32(GP(S + 0x198));
        const uint64_t sp0 = c->sp;
        /* the lookups use c: the arguments kept for the game's code when it runs instead */
        uint64_t sx[31];
        V128 sv[8];
        memcpy(sx, c->x, sizeof sx);
        memcpy(sv, c->v, sizeof sv);
        c->sp = sp0 - 0x230;
        for (uint32_t i = 0; i < n; i++) {
            const uint64_t e = tab + 32ull * i;
            const uint64_t ptr = i < cnt ? rt_ld64(GP(e + 8)) : 0;
            const uint32_t f = i < cnt ? rt_ld32(GP(e + 0x10)) : 0;
            prop[i] = 0;
            keep[i] = 0;
            fl[i] = 0;
            if ((stl & 3) == 1 && ptr) {
                kind[i] = SHK_OFFSET;
                continue;
            }
            if (i < cnt && (f & 4)) {
                kind[i] = SHK_CUSTOM;
                continue;
            }
            if (i >= narg) {
                kind[i] = SHK_NONE;
                continue;
            }
            const uint64_t name = i < n50 ? rt_ld64(GP(names + 8ull * i)) : 0;
            if (!name) {
                shsl_bail[SHB_NONAME]++;
                memcpy(c->x, sx, sizeof sx), memcpy(c->v, sv, sizeof sv), c->sp = sp0;
                return 0;
            }
            keep[i] = (ptr && (f & 0x400)) || (cnt >= i && (f198 & 0x400));
            if (!keep[i] && i >= cnt) {
                shsl_bail[SHB_GROW]++;
                memcpy(c->x, sx, sizeof sx), memcpy(c->v, sv, sizeof sv), c->sp = sp0;
                return 0;
            }
            const char *nm = (const char *)GP(name);
            const size_t L = strlen(nm);
            if (L > 200) {
                shsl_bail[SHB_LONG]++;
                memcpy(c->x, sx, sizeof sx), memcpy(c->v, sv, sizeof sv), c->sp = sp0;
                return 0;
            }
            uint64_t pr = shapes_lookup(c, gm_, A64, nm, (uint32_t)L);
            if (!pr) {
                char b[216];
                memcpy(b, nm, L);
                memcpy(b + L, "_floorAdd", 9);
                if ((pr = shapes_lookup(c, gm_, A64, b, (uint32_t)L + 6)))
                    fl[i] = 1; /* flag 8 set */
                else if ((pr = shapes_lookup(c, gm_, A64, b, (uint32_t)L + 9)))
                    fl[i] = 2; /* flag 0x10 set */
                else {
                    memcpy(b + L, "_ground", 7);
                    if ((pr = shapes_lookup(c, gm_, A64, b, (uint32_t)L + 7)))
                        fl[i] = 4; /* flag 0x800 set */
                }
            }
            if (pr) {
                if (!ptr) {
                    shsl_bail[SHB_ALLOC]++;
                    memcpy(c->x, sx, sizeof sx), memcpy(c->v, sv, sizeof sv), c->sp = sp0;
                    return 0;
                }
                kind[i] = SHK_PROP;
                prop[i] = pr;
            } else {
                if (ptr && (f & 2)) {
                    shsl_bail[SHB_FREE]++;
                    memcpy(c->x, sx, sizeof sx), memcpy(c->v, sv, sizeof sv), c->sp = sp0;
                    return 0;
                }
                kind[i] = SHK_CLEAR;
                if (ptr && e + 0x10 == S + 0x198)
                    f198 = 2;
            }
        }
        memcpy(c->x, sx, sizeof sx), memcpy(c->v, sv, sizeof sv), c->sp = sp0;
    }
    shsl_done++;
    sh_dbg[0] = 2, sh_dbg[1] = same, sh_dbg[2] = stl, sh_dbg[3] = loop ? kind[0] : 99, sh_dbg[4] = loop ? fl[0] : 99, sh_dbg[5] = loop ? keep[0] : 99;
    /* the game's code from here, its writes in its order */
    stfp(S + 0x44, ldfp(S + 0x44) + dt);
    stfp(S + 0x48, ldfp(S + 0x48) + dt);
    rt_st32(GP(S + 0xb4), w20);
    stfp(S + 0x90, s12);
    stfp(S + 0x94, s11);
    stfp(S + 0x98, m);
    const uint64_t eb = rt_ld64(GP(E + 0xb0));
    if (!same) {
        rt_st64(GP(S + 0x60), A64);
        rt_st32(GP(S + 0x68), rt_ld32(GP(A + 0x17c)));
        rt_st32(GP(S + 0xb0), rt_ld32(GP(A + 0x158)));
        if (moved) {
            stfp(S + 0x6c, s8);
            stfp(S + 0x70, s10);
            stfp(S + 0x74, s9);
        }
        if (LB8(S + 0xbf)) {
            const float lim = ldfp(S + 0xe4);
            float a = s12 + (ldfp(S + 0xc0) + ldfp(S + 0xcc));
            a = a > 0.0f ? a : -a;
            int stop = a > lim;
            if (!stop) {
                float b = s11 + (ldfp(S + 0xc4) + ldfp(S + 0xd0));
                b = b > 0.0f ? b : -b;
                stop = !(b <= lim);
            }
            if (stop)
                rt_st32(GP(S + 0x48), 0);
        }
        rt_st64(GP(S + 0x9c), rt_ld64(GP(A + 0x190)));
        rt_st32(GP(S + 0xa4), rt_ld32(GP(A + 0x198)));
        float r = acosf(ldfp(A + 0x18c));
        r = r + r;
        if (ldfp(A + 0x188) < 0.0f)
            r = -r;
        stfp(S + 0xa8, r);
        rt_st32(GP(S + 0xb4), 2);
        if (eb)
            stfp(S + 0xac, (rt_ld64(GP(E + 0x1d0)) & 0x80000) ? 0.0f : ldfp(lp((uint32_t)eb + 0x10) + 0xe4));
    } else {
        if (moved) {
            stfp(S + 0x6c, s8);
            stfp(S + 0x70, s10);
            stfp(S + 0x74, s9);
            rt_st32(GP(S + 0xb4), stl);
            if (eb)
                stfp(S + 0xac, (rt_ld64(GP(E + 0x1d0)) & 0x80000) ? 0.0f : ldfp(lp((uint32_t)eb + 0x10) + 0xe4));
        }
        if (LB8(S + 0xbf)) {
            const float lim = ldfp(S + 0xe4);
            float a = s12 - (ldfp(S + 0xc0) + ldfp(S + 0xcc));
            a = a > 0.0f ? a : -a;
            int stop = a > lim;
            if (!stop) {
                float b = s11 - (ldfp(S + 0xc4) + ldfp(S + 0xd0));
                b = b > 0.0f ? b : -b;
                stop = !(b <= lim);
            }
            if (stop)
                rt_st32(GP(S + 0x48), 0);
        }
        if (!stl) {
            rt_st64(GP(S + 0xc0), 0);
            rt_st32(GP(S + 0xc8), 0);
            c->x[0] = 0;
            return 1;
        }
    }
    {
        const float d0 = s8 - ldfp(S + 0x78), d1 = s10 - ldfp(S + 0x7c), d2 = s9 - ldfp(S + 0x80);
        stfp(S + 0x84, d0);
        stfp(S + 0x88, d1);
        stfp(S + 0x8c, d2);
        stfp(S + 0x78, s8);
        stfp(S + 0x7c, s10);
        stfp(S + 0x80, s9);
    }
    /* the shapes */
    float bc[3] = { 0.0f, 0.0f, 0.0f }, bh[3];
    bh[0] = bh[1] = bh[2] = hexf(0xfe7fffffu);
    const float K = ldfp(0x1e14e28u); /* the game's global at 0x100e14e28 */
    const int rotf = LB8(S + 0x40);
    for (uint32_t i = 0; i < n; i++) {
        const uint64_t tab = lp(S + 0x178), cnt = rt_ld64(GP(S + 0x180));
        const uint64_t e = tab + 32ull * i;
        const uint64_t ptr = i < cnt ? rt_ld64(GP(e + 8)) : 0;
        const uint64_t q = (uint32_t)ptr;
        const uint32_t ty = i < cnt ? rt_ld32(GP(e)) : 0;
        const int tyok = ty == 1 || ty == 4 || ty == 8;
        switch (kind[i]) {
        case SHK_OFFSET:
            if (tyok) {
                stfp(q, ldfp(S + 0x84) + ldfp(q));
                stfp(q + 4, ldfp(S + 0x88) + ldfp(q + 4));
                rt_st32(GP(q + 8), 0);
            }
            break;
        case SHK_CUSTOM: {
            const uint32_t f = rt_ld32(GP(e + 0x10));
            if (!ptr || (f & 1))
                break;
            if (f & 0x20) {
                if (tyok) {
                    stfp(q, ldfp(A + 0x25c) + ldfp(q));
                    stfp(q + 4, ldfp(A + 0x260) + ldfp(q + 4));
                    rt_st32(GP(q + 8), 0);
                }
                shapes_flag(gm_, e, 0x20, 0);
            } else if (tyok) {
                stfp(q, ldfp(S + 0x84) + ldfp(q));
                stfp(q + 4, ldfp(S + 0x88) + ldfp(q + 4));
                rt_st32(GP(q + 8), 0);
            }
            break;
        }
        case SHK_CLEAR:
            if (!keep[i]) {
                shapes_flag(gm_, e, 8, 0);
                shapes_flag(gm_, e, 0x10, 0);
            }
            if (ptr && !(rt_ld32(GP(e + 0x10)) & 4)) {
                rt_st32(GP(e), 0);
                rt_st64(GP(e + 8), 0);
                rt_st32(GP(e + 0x10), 2);
            }
            break;
        case SHK_PROP: {
            if (!keep[i]) {
                shapes_flag(gm_, e, 8, 0);
                shapes_flag(gm_, e, 0x10, 0);
            }
            const uint64_t pr = (uint32_t)prop[i];
            const uint64_t D = lp(A + 0x10);
            float vx = ldfp(A + 0x190) * ldfp(D + 0xd0), vy = ldfp(A + 0x194) * ldfp(D + 0xd4);
            if (i == 0) {
                const float k = ldfp(S + 0xb8);
                vx = vx * k;
                vy = vy * k;
            }
            const float ox = ldfp(pr + 0x10), oy = ldfp(pr + 0x14), a0 = ldfp(pr + 0x20);
            float ang = vx < 0.0f ? -a0 : a0;
            if (rotf) {
                float r = acosf(ldfp(A + 0x18c));
                r = r + r;
                if (ldfp(A + 0x188) < 0.0f)
                    r = -r;
                ang = ang + r;
            }
            float q0, q1, cw;
            if (ang == 0.0f) {
                q0 = 0.0f;
                q1 = 0.0f;
                cw = 1.0f;
            } else {
                float sn, cs;
                rt_sincosf(ang * 0.5f, &sn, &cs);
                q0 = sn;
                q1 = sn * 0.0f;
                cw = cs;
            }
            float px = vx * ox, py = vy * oy;
            px = px * K;
            py = py * K;
            float hx = vx * ldfp(pr + 0x18), hy = vy * ldfp(pr + 0x1c);
            hx = hx * K;
            hy = hy * K;
            hx = hx > 0.0f ? hx : -hx;
            hy = hy > 0.0f ? hy : -hy;
            float oa, ob0, ob1;
            if (!rotf) {
                oa = hx;
                ob0 = hy;
                ob1 = 0.0f;
            } else {
                /* 0x100988574..0x10098863c, lane by lane */
                const float t3a = 0.0f * q1, t3b = hx * q1;
                const float v4a = q0 * py;
                const float v5a = px * q0;
                const float v6a = px * q1, v6b = py * q1;
                const float w6a = v6b - v6a;
                const float u4a = t3a - v4a, u4b = v5a - t3a;
                const float u5a = q0 * u4a, u5b = q1 * w6a;
                const float u7a = q0 * u4b, u7b = u5b;
                const float x5a = u5b - u7a, x5b = u5a - u7b;
                float y4a = u4a * cw, y4b = u4b * cw;
                y4a = y4a + x5a;
                y4b = y4b + x5b;
                y4a = y4a + y4a;
                y4b = y4b + y4b;
                px = px + y4a;
                py = py + y4b;
                const float m4a = q0 * hy, m4b = q1 * hy;
                const float z4a = t3a - m4a, z4b = t3b - m4b;
                (void)z4b;
                const float z5a = q0 * hx, z5b = q1 * hy;
                const float s6 = cw * z4a;
                const float z3a = z5a - t3a, z3b = z5b - t3b;
                const float r5a = q0 * z3a;
                const float r7a = z3b * q1, r7b = z4a * q1;
                const float k5a = r7a - r5a;
                const float p0a = q0 * z4a, p0b = q1 * z3a;
                const float o0a = p0a - r7a, o0b = p0b - r7b;
                const float c1a = z3a * cw, c1b = z3b * cw;
                const float s3 = s6 + k5a;
                float g0a = c1a + o0a, g0b = c1b + o0b;
                float sa = s3 + s3;
                g0a = g0a + g0a;
                g0b = g0b + g0b;
                sa = hx + sa;
                g0a = hy + g0a;
                g0b = 0.0f + g0b;
                oa = sa > 0.0f ? sa : -sa;
                ob0 = g0a > 0.0f ? g0a : -g0a;
                ob1 = g0b > 0.0f ? g0b : -g0b;
            }
            const float cx = px + ldfp(S + 0x78), cy = py + ldfp(S + 0x7c);
            int w21;
            if (ldfp(q + 0xc) == oa && ldfp(q + 0x10) == ob0)
                w21 = !(ldfp(q + 0x14) == ob1);
            else
                w21 = 1;
            stfp(q, cx);
            stfp(q + 4, cy);
            rt_st32(GP(q + 8), 0);
            stfp(q + 0xc, oa);
            stfp(q + 0x10, ob0);
            stfp(q + 0x14, ob1);
            if (!keep[i]) {
                shapes_flag(gm_, e, 8, fl[i] == 1);
                shapes_flag(gm_, e, 0x10, fl[i] == 2);
                shapes_flag(gm_, e, 0x800, fl[i] == 4);
            }
            if (w21)
                rt_st32(GP(S + 0x44), 0);
            break;
        }
        default:
            break;
        }
        /* taken into the bounds (the entry read again: a forgotten one is not) */
        if (i < cnt) {
            const uint64_t p2 = rt_ld64(GP(e + 8));
            const uint32_t t2 = rt_ld32(GP(e));
            if (p2 && (t2 == 1 || t2 == 4 || t2 == 8))
                shapes_acc(gm_, (uint32_t)p2, t2, bc, bh);
        }
    }
    for (int k = 0; k < 3; k++) {
        stfp(S + 0x14 + 4 * k, bc[k]);
        stfp(S + 0x20 + 4 * k, bh[k]);
    }
    rt_st64(GP(S + 0xc0), 0);
    rt_st32(GP(S + 0xc8), 0);
    c->x[0] = 1;
    return 1;
}
static int shapes_fast(Ctx *c)
{
    static int off = -1;
    if (off < 0)
        off = rt_native_off("ShapesFast");
    if (off)
        return 0;
    GM_BEGIN;
    const uint64_t S = c->x[0];
    const float dt = c->v[0].f[0];
    const uint32_t st = rt_ld32(GP(S + 0xb4));
    if (st & 8) {
        stfp(S + 0x44, ldfp(S + 0x44) + dt);
        stfp(S + 0x48, ldfp(S + 0x48) + dt);
        rt_st64(GP(S + 0xc0), 0);
        rt_st32(GP(S + 0xc8), 0);
        c->x[0] = 0;
        return 1;
    }
    const uint64_t A = lp(S + 0x58);
    if (!A)
        return shapes_noanim(c, gm_, S, st, dt);
    if (((st >> 3) & 2) || rt_ld64(GP(S + 0x60)) != A || LB8(S + 0xbd))
        goto orig;
    {
        const uint64_t E = lp(S + 0x38);
        if (LB8(E + 0x254) || rt_ld32(GP(S + 0x68)) != rt_ld32(GP(A + 0x17c)) ||
            rt_ld32(GP(S + 0xb0)) != rt_ld32(GP(A + 0x158)) || !(ldfp(S + 0x9c) == ldfp(A + 0x190)) ||
            !(ldfp(S + 0xa0) == ldfp(A + 0x194)) || !(ldfp(S + 0xa4) == ldfp(A + 0x198)))
            goto orig;
        if (LB8(S + 0x40)) {
            /* the rotation compared: the game's acosf (libc's, as its import) */
            float r = acosf(ldfp(A + 0x18c));
            r = r + r;
            if (ldfp(A + 0x188) < 0.0f)
                r = -r;
            if (!(ldfp(S + 0xa8) == r))
                goto orig;
        }
        float s1 = ldfp(A + 0x25c), s2 = ldfp(A + 0x260);
        const float s0 = ldfp(A + 0x264);
        const uint64_t P = rt_ld64(GP(A + 0x200));
        if (P) {
            const uint64_t p = (uint32_t)P;
            const float s3 = ldfp(p + 0x94) - ldfp(p + 0xa0);
            const float d0 = ldfp(p + 0x98) - ldfp(p + 0xa4), d1 = ldfp(p + 0x9c) - ldfp(p + 0xa8);
            s1 = s1 - s3;
            s2 = s2 - d0;
            s2 = s2 - d1;
        }
        const float s8 = s1 + ldfp(S + 0xd8);
        const float s9 = s0 + 0.0f;
        const float s10 = (s2 + ldfp(S + 0xdc)) + ldfp(S + 0xe0);
        const float s12 = s8 - ldfp(S + 0x6c), s11 = s10 - ldfp(S + 0x70), m = s9 - ldfp(S + 0x74);
        const int moved = !(s12 == 0.0f) || !(s11 == 0.0f);
        uint32_t n = 0;
        if (moved) {
            /* moved, the same frame: every shape kept (+0x178, count +0x180) is moved by the motion
             * and the bounds made again; a shape not kept yet runs the game's code */
            n = rt_ld32(GP(S + (LB8(S + 0xbe) ? 0x54 : 0x50)));
            const uint64_t cnt = rt_ld64(GP(S + 0x180)), tab = lp(S + 0x178);
            if (n > cnt)
                goto orig;
            for (uint32_t i = 0; i < n; i++)
                if (!rt_ld64(GP(tab + 32ull * i + 8)))
                    goto orig;
        }
        int stop = 0;
        if (LB8(S + 0xbf)) {
            const float lim = ldfp(S + 0xe4);
            float a = s12 - (ldfp(S + 0xc0) + ldfp(S + 0xcc));
            a = a > 0.0f ? a : -a;
            if (a > lim)
                stop = 1;
            else {
                float b = s11 - (ldfp(S + 0xc4) + ldfp(S + 0xd0));
                b = b > 0.0f ? b : -b;
                stop = !(b <= lim);
            }
        }
        stfp(S + 0x44, ldfp(S + 0x44) + dt);
        stfp(S + 0x48, ldfp(S + 0x48) + dt);
        stfp(S + 0x90, s12);
        stfp(S + 0x94, s11);
        stfp(S + 0x98, m);
        if (!moved) {
            rt_st32(GP(S + 0xb4), 0);
            if (stop)
                rt_st32(GP(S + 0x48), 0);
            rt_st64(GP(S + 0xc0), 0);
            rt_st32(GP(S + 0xc8), 0);
            c->x[0] = 0;
            return 1;
        }
        stfp(S + 0x6c, s8);
        stfp(S + 0x70, s10);
        stfp(S + 0x74, s9);
        rt_st32(GP(S + 0xb4), 1);
        const uint64_t eb = rt_ld64(GP(E + 0xb0));
        if (eb) {
            const float z = ldfp(lp((uint32_t)eb + 0x10) + 0xe4);
            stfp(S + 0xac, (rt_ld64(GP(E + 0x1d0)) & 0x80000) ? 0.0f : z);
        }
        if (stop)
            rt_st32(GP(S + 0x48), 0);
        {
            const float d0 = s8 - ldfp(S + 0x78), d1 = s10 - ldfp(S + 0x7c), d2 = s9 - ldfp(S + 0x80);
            stfp(S + 0x88, d1);
            stfp(S + 0x8c, d2);
            stfp(S + 0x78, s8);
            stfp(S + 0x7c, s10);
            stfp(S + 0x80, s9);
            stfp(S + 0x84, d0);
        }
        sh_dbg[0] = 1;
        if (__builtin_expect(g_sh_old, 0))
            shapes_rebound_old(gm_, S, n, 0);
        else
            shapes_rebound(gm_, S, n, 0);
        c->x[0] = 1;
        return 1;
    }
orig:
    return shapes_slow(c, gm_, S, st, dt);
}

/* ---- GameAnim::UpdateFacing: its early out natively ------------------------------------------
 * Nothing to do unless the facing flag (bit 3 of +0x1e4) is set and the facing
 * (from the owner at +0x248 +0x144, or +0x280) differs from the one used
 * (+0x250): then the game's code runs. */
void f_9a7c54_orig(Ctx *c);
void nat__ZN8GameAnim12UpdateFacingEv(Ctx *c)
{
    THR_AUDIT(c);
    GM_BEGIN;
    const uint64_t O = c->x[0];
    const uint32_t f = rt_ld32(GP(O + 0x1e4));
    if (!(f & 8) || (int32_t)rt_ld32(GP(O + 0x2d0)) < 0)
        return;
    const uint64_t own = lp(O + 0x248);
    const int from_owner = own && !(f & 0x10000000);
    const uint64_t xy = from_owner ? own + 0x144 : O + 0x280, z = from_owner ? own + 0x14c : O + 0x288;
    if (ldfp(xy) == ldfp(O + 0x250) && ldfp(xy + 4) == ldfp(O + 0x254) && ldfp(z) == ldfp(O + 0x258))
        return;
    f_9a7c54_orig(c);
}

/* ---- GameAnim::Update / PostUpdate (ycUpdateQueueContext): the update queue's most called
 * callbacks (~700 GameAnims each per update in hub_overworld_south), natively: the facing, the
 * frame and the render frame through their natives' early outs, the world transform (vtable
 * +0x80) when flagged (+0x1e4 bit 5, or bit 4 with mode 4 at +0x1dc), then bit 5 cleared.
 * PostUpdate taking itself off its queue (bit 27 without 26) runs the game's code.
 * MINA_NO_NATIVES=GameAnimUQ. */
void f_9a7af0_orig(Ctx *c);
void f_9a7b04_orig(Ctx *c);
static int gameanim_uq_off = -1;
static inline void gameanim_xform(Ctx *c, uint8_t *gm_, uint64_t O)
{
    uint32_t f = rt_ld32(GP(O + 0x1e4));
    if ((f & 0x20) || ((f & 0x10) && rt_ld32(GP(O + 0x1dc)) == 4)) {
        c->x[0] = O;
        static const GuestFunc *ic;
        RT_CALL_IC(c, rt_ld64(GP(lp(O) + 0x80)), ic);
        f = rt_ld32(GP(O + 0x1e4));
    }
    rt_st32(GP(O + 0x1e4), f & ~0x20u);
}
/* GameAnim::Update's UpdateRenderFrame right after UpdateFrame's own (a new frame, ~2 in 3 calls in
 * the climb): when that call ended with the frame shown (urf_shown_*: the same frame and texture,
 * or a new one set up) and nothing ran since, the game's second call reads the same memory, finds
 * the same frame (the indices and the anim's tables unchanged) and returns at its first test
 * (frame +0x48 and texture +0x110 as shown, set up flag): it writes nothing. Those three tests
 * here, from the frame found. Not with the tower's traces or MINA_VERIFY_URF.
 * MINA_VERIFY_URF2=1: the game's way (the native's full call) every time, checked that it found
 * the same frame and returned there. MINA_NO_NATIVES=RenderAgain. */
static int ga_render_again(Ctx *c, uint8_t *gm_, uint32_t O)
{
    static int off = -1, verify = 0;
    if (__builtin_expect(off < 0, 0)) {
        off = rt_native_off("RenderAgain") || anim_verify_urf();
        verify = getenv("MINA_VERIFY_URF2") != NULL;
    }
    if (urf_shown_o != O || off || g_tw_stub | g_tw_rec || g_tw_trace_on)
        return 0;
    const uint32_t F = urf_shown_f;
    const int same = (rt_ld32(GP(F + 0x40)) & 4) && rt_ld32(GP(O + 0x48)) == F &&
                     rt_ld64(GP(O + 0x110)) == rt_ld64(GP(F + 0x10));
    if (verify) {
        static uint32_t checked, bad;
        urf_shown_o = 0;
        const uint32_t c4 = g_calls[4];
        c->x[0] = O;
        nat__ZN21ycCutterAnimComponent17UpdateRenderFrameEv(c);
        const int ok = !same || (urf_shown_o == O && urf_shown_f == F && g_calls[4] == c4 + 1);
        checked += same;
        if (!ok && bad++ < 10)
            rt_log("[verify] GameAnim's second UpdateRenderFrame: component %#x, frame %#x: the game's call did not return at its first test\n", O, F);
        if (same && (checked & 0xffff) == 0)
            rt_log("[verify] GameAnim's second UpdateRenderFrame: %u skips checked, %u differ\n", checked, bad);
        return 1;
    }
    if (!same)
        return 0;
    CALLS(3);
    CALLS(4);
    c->x[0] = O;
    return 1;
}
#ifdef MINA_PROBE
/* MINA_PROBE=1: GameAnim::Update's parts in guest instructions (pr_seg; a counter read's 18 off) */
int pr_live(void);
void pr_seg(int k, const char *name, uint64_t d);
static int ga_p = -1;
#define GA_T(v) const uint64_t v = ga_p > 0 ? v3k_icount() : 0
#define GA_S(k, name, a, b)                                                                       \
    do {                                                                                          \
        if (ga_p > 0)                                                                             \
            pr_seg(k, name, (b) - (a) - 18);                                                      \
    } while (0)
#else
#define GA_T(v)
#define GA_S(k, name, a, b)
#endif
void nat__ZN8GameAnim6UpdateEP20ycUpdateQueueContext(Ctx *c)
{
    THR_AUDIT(c);
    if (gameanim_uq_off < 0)
        gameanim_uq_off = rt_native_off("GameAnimUQ");
    if (gameanim_uq_off) {
        f_9a7af0_orig(c);
        return;
    }
#ifdef MINA_PROBE
    if (ga_p < 0)
        ga_p = pr_live();
#endif
    GA_T(t0);
    GM_BEGIN;
    const uint64_t O = c->x[0];
    const float dt = ldfp(c->x[1] + 8) * ldfp(lp(O + 0x10) + 0x68);
    nat__ZN8GameAnim12UpdateFacingEv(c);
    GA_T(t1);
    GA_S(51, "GameAnim::Update: dt and UpdateFacing", t0, t1);
    if ((int32_t)rt_ld32(GP(O + 0x17c)) < 0) {
        rt_st32(GP(O + 0x124), 0);
        GA_T(t2);
        GA_S(52, "GameAnim::Update: no animation (+0x17c < 0)", t1, t2);
    } else {
        urf_shown_o = 0;
        if (!*(uint8_t *)GP(O + 0x1c9)) {
            c->x[0] = O;
            c->x[1] = 1;
            c->v[0] = vset_f32(dt);
            nat__ZN21ycCutterAnimComponent11UpdateFrameEfb(c);
        }
        GA_T(t2);
        c->x[0] = O;
#ifdef MINA_PROBE
        /* MINA_GA_AB=1: every other call without the skip (55 below: 62), the same run */
        static int ga_ab = -1;
        static uint32_t ga_n;
        if (ga_ab < 0)
            ga_ab = getenv("MINA_GA_AB") != NULL;
        const int plain = ga_ab && (ga_n++ & 1);
        const int newf = *(uint8_t *)GP(O + 0x174) && !*(uint8_t *)GP(O + 0x1c9);
        const int again = !plain && ga_render_again(c, gm_, (uint32_t)O);
        if (!again)
#else
        if (!ga_render_again(c, gm_, (uint32_t)O))
#endif
            nat__ZN21ycCutterAnimComponent17UpdateRenderFrameEv(c);
        GA_T(t3);
        if (*(uint8_t *)GP(O + 0x1c9)) {
            c->x[0] = O;
            c->x[1] = 0;
            c->v[0] = vset_f32(dt);
            nat__ZN21ycCutterAnimComponent11UpdateFrameEfb(c);
        }
        GA_T(t4);
        GA_S(53, "GameAnim::Update: UpdateFrame", t1, t2);
#ifdef MINA_PROBE
        if (plain)
            GA_S(62, "GameAnim::Update: UpdateRenderFrame (no skip, A/B)", t2, t3);
        else
#endif
            GA_S(54, "GameAnim::Update: UpdateRenderFrame", t2, t3);
        GA_S(55, "GameAnim::Update: UpdateFrame after (+0x1c9)", t3, t4);
#ifdef MINA_PROBE
        /* (the same parts by the frame: a new one from the first UpdateFrame or the same) */
        if (newf)
            GA_S(63, "GameAnim::Update: UpdateFrame, a new frame", t1, t2);
        else
            GA_S(64, "GameAnim::Update: UpdateFrame, the same frame", t1, t2);
        if (again)
            GA_S(65, "GameAnim::Update: UpdateRenderFrame skipped (render again)", t2, t3);
        else if (newf)
            GA_S(66, "GameAnim::Update: UpdateRenderFrame after a new frame", t2, t3);
        else
            GA_S(67, "GameAnim::Update: UpdateRenderFrame, the same frame", t2, t3);
        {
            GA_T(ta);
            GA_T(tb);
            GA_S(68, "GameAnim::Update: probe: two counter reads in a row", ta, tb);
        }
#endif
    }
    GA_T(t5);
    if (rt_ld64(GP(O + 0x3d8)) || (rt_ld32(GP(O + 0x1e4)) & (1u << 26))) {
        GA_T(t6);
        GA_S(56, "GameAnim::Update: no transform (+0x3d8 or bit 26)", t5, t6);
        GA_S(59, "GameAnim::Update (all)", t0, t6);
        return;
    }
#ifdef MINA_PROBE
    const int called = (rt_ld32(GP(O + 0x1e4)) & 0x20) ||
                       ((rt_ld32(GP(O + 0x1e4)) & 0x10) && rt_ld32(GP(O + 0x1dc)) == 4);
#endif
    gameanim_xform(c, gm_, O);
#ifdef MINA_PROBE
    GA_T(t7);
    if (called)
        GA_S(57, "GameAnim::Update: the transform (vtable +0x80)", t5, t7);
    else
        GA_S(58, "GameAnim::Update: the transform flags only", t5, t7);
    GA_S(59, "GameAnim::Update (all)", t0, t7);
#endif
}
#undef GA_T
#undef GA_S
void nat__ZN8GameAnim10PostUpdateEP20ycUpdateQueueContext(Ctx *c)
{
    THR_AUDIT(c);
    if (gameanim_uq_off < 0)
        gameanim_uq_off = rt_native_off("GameAnimUQ");
    GM_BEGIN;
    const uint64_t O = c->x[0];
    const uint32_t f = rt_ld32(GP(O + 0x1e4));
    if (gameanim_uq_off || ((f & (1u << 27)) && !(f & (1u << 26)))) {
        f_9a7b04_orig(c);
        return;
    }
    gameanim_xform(c, gm_, O);
}

/* ---- StateMachine::Update(float) ----------------------------------------------------------------
 * ~400 calls a fixed update in the climb. T: +8 the implementor (vtable +0 InitState, +8 UpdateState,
 * +0x10 ExitState), +0x10 "entering" byte, +0x14 state, +0x18 previous, +0x1c next, +0x20 "next set"
 * byte, +0x24 time in state, +0x28 the previous time, +0x2c dt, +0x30 updates in state. The game's
 * code, its branches and stores in its order: the transitions (exit, then init, until the state
 * stays), the times, UpdateState, the transitions again. MINA_NO_NATIVES=StateMachine.
 * MINA_VERIFY_SM=1: each call, from a copy of T (with its entering / next-set bytes and the -1 time
 * in all 8 combinations, the implementor's calls made to the game's empty StateMachineImplementor
 * functions or none), this one and the game's code, the copies compared; then this one for real. */
void f_ad90ec_orig(Ctx *c);
#ifdef MINA_PROBE
void pr_probe(Ctx *c, int k, const char *name, void (*fn)(Ctx *));
static int sm_prof = -1;
static uint64_t sm_target;
static void sm_vcall(Ctx *c) { rt_call(c, sm_target); }
#define SM_CALL(slot)                                                                         \
    do {                                                                                      \
        static const GuestFunc *ic_;                                                          \
        c->x[0] = impl;                                                                       \
        if (sm_prof > 0) {                                                                    \
            sm_target = rt_ld64(GP(lp(impl) + (slot)));                                       \
            pr_probe(c, 49, "StateMachine: the implementor's calls", sm_vcall);               \
        } else                                                                                \
            RT_CALL_IC(c, rt_ld64(GP(lp(impl) + (slot))), ic_);                               \
    } while (0)
#else
#define SM_CALL(slot)                                                                         \
    do {                                                                                      \
        static const GuestFunc *ic_;                                                          \
        c->x[0] = impl;                                                                       \
        RT_CALL_IC(c, rt_ld64(GP(lp(impl) + (slot))), ic_);                                   \
    } while (0)
#endif
/* the next state taken: +0x14 <- +0x1c, +0x18 <- the old +0x14, the times (+0x24, +0x28) from the
 * game's constant pair, the update count and the next-set byte cleared */
static inline void sm_take(uint8_t *gm_, uint64_t T, uint64_t K)
{
    const uint32_t nx = rt_ld32(GP(T + 0x1c)), cur = rt_ld32(GP(T + 0x14));
    rt_st32(GP(T + 0x14), nx);
    rt_st32(GP(T + 0x18), cur);
    rt_st64(GP(T + 0x24), K);
    rt_st32(GP(T + 0x30), 0);
    *(uint8_t *)GP(T + 0x20) = 0;
}
/* the game's transition loop: entering set: init; else exit then init; a next state set by either
 * taken; again until the state is the one of the round before (s) */
static __attribute__((noinline)) void sm_loop(Ctx *c, uint8_t *gm_, uint64_t T, uint32_t s, uint64_t K)
{
    for (;;) {
        uint64_t impl;
        if (!*(uint8_t *)GP(T + 0x10)) {
            impl = lp(T + 8);
            if (!impl) {
                *(uint8_t *)GP(T + 0x10) = 0;
                goto next;
            }
            SM_CALL(0x10);
            if (*(uint8_t *)GP(T + 0x20))
                sm_take(gm_, T, K);
        }
        impl = lp(T + 8);
        *(uint8_t *)GP(T + 0x10) = 0;
        if (impl) {
            SM_CALL(0);
            if (*(uint8_t *)GP(T + 0x20))
                sm_take(gm_, T, K);
        }
    next: {
        const uint32_t now = rt_ld32(GP(T + 0x14));
        if (now == s)
            return;
        s = now;
    }
    }
}
static void sm_update(Ctx *c)
{
    GM_BEGIN;
    const uint64_t T = c->x[0];
    const float dt = c->v[0].f[0];
    const uint64_t K = rt_ld64(G(0x1d4e2f8));     /* (the game's constant at 0x100d4e2f8) */
    stfp(T + 0x2c, dt);
    if (!*(uint8_t *)GP(T + 0x10)) {
        /* TransitionNextStateNow */
        if (*(uint8_t *)GP(T + 0x20)) {
            const uint32_t s = rt_ld32(GP(T + 0x1c));
            sm_take(gm_, T, K);
            sm_loop(c, gm_, T, s, K);
            stfp(T + 0x28, ldfp(T + 0x24));
        }
    } else {
        rt_st32(GP(T + 0x18), 0xffffffffu);
        if (*(uint8_t *)GP(T + 0x20)) {
            const uint32_t s = rt_ld32(GP(T + 0x1c));
            sm_take(gm_, T, K);
            sm_loop(c, gm_, T, s, K);
        } else if (ldfp(T + 0x28) == -1.0f) {
            sm_loop(c, gm_, T, rt_ld32(GP(T + 0x14)), K);
        }
        *(uint8_t *)GP(T + 0x10) = 0;
    }
    const float was = ldfp(T + 0x24);
    stfp(T + 0x28, was);
    stfp(T + 0x24, was + dt);
    rt_st32(GP(T + 0x30), rt_ld32(GP(T + 0x30)) + 1);
    const uint64_t impl = lp(T + 8);
    if (impl)
        SM_CALL(8);
    if (*(uint8_t *)GP(T + 0x20)) {
        const uint32_t s = rt_ld32(GP(T + 0x1c));
        sm_take(gm_, T, K);
        sm_loop(c, gm_, T, s, K);
    } else if (ldfp(T + 0x28) == -1.0f) {
        sm_loop(c, gm_, T, rt_ld32(GP(T + 0x14)), K);
    }
}
#undef SM_CALL
static void sm_verify(Ctx *c)
{
    static uint32_t scr, checked, bad;
    if (!scr) {
        scr = gmalloc(0x200);
        /* the implementor at scr + 0x100, its vtable at + 0x140: the game's empty functions */
        rt_st64(G(scr + 0x100), scr + 0x140);
        rt_st64(G(scr + 0x140), 0x012769c8u);     /* StateMachineImplementor::InitState */
        rt_st64(G(scr + 0x148), 0x012769ccu);     /* StateMachineImplementor::UpdateState */
        rt_st64(G(scr + 0x150), 0x011f17e8u);     /* StateMachineImplementor::ExitState */
    }
    const uint64_t T = c->x[0];
    uint8_t t0[0x38], a[0x38];
    memcpy(t0, G(T), sizeof t0);
    for (int k = 0; k < 16; k++) {
        uint8_t s[0x38];
        memcpy(s, t0, sizeof s);
        if (k & 1)
            s[0x10] ^= 1;
        if (k & 2)
            s[0x20] ^= 1;
        if (k & 4) {
            const float m1 = -1.0f;
            memcpy(s + 0x28, &m1, 4);
        }
        const uint64_t impl = (k & 8) ? 0 : scr + 0x100;
        memcpy(s + 8, &impl, 8);
        Ctx run = *c;
        memcpy(G(scr), s, sizeof s);
        run.x[0] = scr;
        sm_update(&run);
        memcpy(a, G(scr), sizeof a);
        memcpy(G(scr), s, sizeof s);
        run = *c;
        run.x[0] = scr;
        f_ad90ec_orig(&run);
        if (memcmp(a, G(scr), sizeof a) != 0 && bad++ < 10) {
            int i = 0;
            while (a[i] == ((uint8_t *)G(scr))[i])
                i++;
            rt_log("[verify] StateMachine::Update differs at %#x (case %d)\n", i, k);
        }
        checked++;
    }
    if ((checked & 0x3fff) == 0)
        rt_log("[verify] StateMachine::Update: %u cases checked, %u differ\n", checked, bad);
    sm_update(c);
}
#ifdef MINA_PROBE
/* MINA_SM_IC=1 (probe builds, Vita3K-icount): each call, from a copy of T with the implementor's
 * calls made to the game's empty functions, this one and the game's code counted (same state,
 * same run: the dispatcher's own cost), the copies compared; then the call as usual */
static void sm_ic(Ctx *c)
{
    static uint32_t scr, n, bad;
    static uint64_t mine, game;
    if (!scr) {
        scr = gmalloc(0x200);
        rt_st64(G(scr + 0x100), scr + 0x140);
        rt_st64(G(scr + 0x140), 0x012769c8u);
        rt_st64(G(scr + 0x148), 0x012769ccu);
        rt_st64(G(scr + 0x150), 0x011f17e8u);
    }
    uint8_t s[0x38], a[0x38];
    memcpy(s, G(c->x[0]), sizeof s);
    if (rt_ld64(G(c->x[0] + 8))) {
        const uint64_t impl = scr + 0x100;
        memcpy(s + 8, &impl, 8);
    }
    const int sp0 = sm_prof;
    sm_prof = 0;
    Ctx run = *c;
    memcpy(G(scr), s, sizeof s);
    run.x[0] = scr;
    uint64_t i0 = v3k_icount();
    sm_update(&run);
    mine += v3k_icount() - i0 - 18;
    memcpy(a, G(scr), sizeof a);
    memcpy(G(scr), s, sizeof s);
    run = *c;
    run.x[0] = scr;
    i0 = v3k_icount();
    f_ad90ec_orig(&run);
    game += v3k_icount() - i0 - 18;
    sm_prof = sp0;
    if (memcmp(a, G(scr), sizeof a))
        bad++;
    if (++n % 20000 == 0)
        rt_log("[sm_ic] StateMachine::Update on the same state, the implementor's calls empty: %u calls, this one %.1f, the game's %.1f instructions a call; %u differ\n",
               n, (double)mine / n, (double)game / n, bad);
}
#endif
void nat__ZN12StateMachine6UpdateEf(Ctx *c)
{
    THR_AUDIT(c);
    static int off = -1, verify = -1;
    if (off < 0) {
        off = rt_native_off("StateMachine");
        verify = getenv("MINA_VERIFY_SM") != NULL;
    }
    if (off) {
        f_ad90ec_orig(c);
        return;
    }
    if (verify) {
        sm_verify(c);
        return;
    }
#ifdef MINA_PROBE
    /* MINA_PROBE=1: this one's own instructions (its implementor's calls apart, 49);
     * MINA_SM_AB=1 also every other call the game's code (50), both inclusive, in the same run */
    if (sm_prof < 0)
        sm_prof = getenv("MINA_PROBE") && v3k_icount_on();
    if (sm_prof > 0) {
        static int ic = -1;
        if (ic < 0)
            ic = getenv("MINA_SM_IC") != NULL;
        if (ic)
            sm_ic(c);
        static int ab = -1;
        static uint32_t n;
        if (ab < 0)
            ab = getenv("MINA_SM_AB") != NULL;
        if (ab && (n++ & 1))
            pr_probe(c, 50, "StateMachine::Update (the game's)", f_ad90ec_orig);
        else
            pr_probe(c, 10, "StateMachine::Update", sm_update);
        return;
    }
#endif
    sm_update(c);
}

/* ---- CombatCore::Update (ycUpdateQueueContext), ~240 a world update: the timers (+0x268..0x288
 * counted down while positive; the list at +0x108, count +0x1c8, entries dropped when done), then
 * its defense (+0xd8) and attack (+0xd0) shapes' UpdateShapes (natives first: a "nothing changed"
 * 0 skips the box comparison) and, when a box moved by 1e-6 or more, the core's data again;
 * UpdateDamageDesc with an attack shape. The game's order and arithmetic. MINA_NO_NATIVES=CoreUQ. */
void f_981fc4_orig(Ctx *c);
void f_982398(Ctx *c);          /* CombatCore::UpdateCoreDefenseData */
void f_98245c(Ctx *c);          /* CombatCore::UpdateCoreAttackData */
void f_982588(Ctx *c);          /* CombatCore::UpdateDamageDesc */
/* CombatCore::UpdateDamageDesc (0x100982588) natively: the damage's direction (+0x1d8, +0x1dc of
 * the core's +0xd0) turned to the side the owner (+0xf8) faces (its owner's +0x144 / +0x148, or
 * its own +0x280 / +0x284 with flag 0x10 of +0x1e7 or no owner at +0x248) when +0x24e asks for
 * it; then its position (+0x218..+0x220) = the entity's (+0xb0 +0x10 +0xdc, z +0xe4 plus +0x22c)
 * or the owner's (+0x25c, z +0x22c + 0) plus the offset (+0x224). The game's compares (NaN) and
 * order. MINA_NO_NATIVES=DamageDesc. MINA_VERIFY_DAMAGEDESC=1: each call checked against the
 * game's (the 0x58 bytes from +0x1d8). */
static inline uint64_t dd_facing(uint8_t *gm_, uint64_t F, uint32_t own_off, uint32_t self_off)
{
    const uint64_t q = rt_ld64(GP(F + 0x248));
    if (q && !(LB8(F + 0x1e7) & 0x10))
        return (uint32_t)q + own_off;
    return F + self_off;
}
static void damage_desc(uint8_t *gm_, uint64_t O)
{
    uint64_t D = rt_ld64(GP(O + 0xd0));
    if (!D)
        return;
    D = (uint32_t)D;
    const uint64_t F0 = rt_ld64(GP(O + 0xf8));
    if (F0 && LB8(O + 0x24e)) {
        const uint64_t F = (uint32_t)F0;
        const float x = ldfp(D + 0x1d8);
        int neg = 0;
        if (x < 0.0f && ldfp(dd_facing(gm_, F, 0x144, 0x280)) > 0.0f)
            neg = 1;
        else if (x > 0.0f && ldfp(dd_facing(gm_, F, 0x144, 0x280)) < 0.0f)
            neg = 1;
        int doy = 1;
        if (neg) {
            stfp(D + 0x1d8, -x);
            doy = LB8(O + 0x24e) != 0;
        }
        if (doy) {
            const uint64_t D2 = lp(O + 0xd0);
            const float y = ldfp(D2 + 0x1dc);
            const uint64_t F2 = lp(O + 0xf8);
            if ((y < 0.0f && ldfp(dd_facing(gm_, F2, 0x148, 0x284)) > 0.0f) ||
                (y > 0.0f && ldfp(dd_facing(gm_, F2, 0x148, 0x284)) < 0.0f))
                stfp(D2 + 0x1dc, -y);
        }
    }
    uint64_t p9, p10, Dp;
    float s0;
    const uint64_t X = rt_ld64(GP(O + 0xb0));
    if (X) {
        Dp = lp(O + 0xd0);
        const uint64_t T = lp((uint32_t)X + 0x10);
        p9 = T + 0xdc;
        p10 = T + 0xe4;
        s0 = ldfp(Dp + 0x22c);
    } else {
        const uint64_t F = rt_ld64(GP(O + 0xf8));
        if (!F)
            return;
        Dp = lp(O + 0xd0);
        p9 = (uint32_t)F + 0x25c;
        p10 = Dp + 0x22c;
        s0 = 0.0f;
    }
    const float ax = ldfp(p9), ay = ldfp(p9 + 4);
    const float z = ldfp(p10) + s0;
    const float bx = ldfp(Dp + 0x224), by = ldfp(Dp + 0x228);
    stfp(Dp + 0x218, ax + bx);
    stfp(Dp + 0x21c, ay + by);
    stfp(Dp + 0x220, z);
}
static void core_damage_desc(Ctx *c, uint8_t *gm_, uint64_t O)
{
    static int off = -1, verify;
    if (off < 0) {
        off = rt_native_off("DamageDesc");
        verify = getenv("MINA_VERIFY_DAMAGEDESC") != NULL;
    }
    if (off) {
        c->x[0] = O;
        f_982588(c);
        return;
    }
    if (!verify) {
        damage_desc(gm_, O);
        c->x[0] = O; /* as the game's leaves it */
        return;
    }
    static uint32_t checked, bad;
    const uint64_t D = lp(O + 0xd0);
    uint8_t b0[0x58], b1[0x58];
    if (D)
        memcpy(b0, GP(D + 0x1d8), sizeof b0);
    damage_desc(gm_, O);
    if (!D) {
        c->x[0] = O;
        f_982588(c);
        return;
    }
    memcpy(b1, GP(D + 0x1d8), sizeof b1);
    memcpy(GP(D + 0x1d8), b0, sizeof b0);
    c->x[0] = O;
    f_982588(c);
    checked++;
    if (memcmp(b1, GP(D + 0x1d8), sizeof b1) && bad++ < 10) {
        unsigned i = 0;
        while (b1[i] == ((uint8_t *)GP(D + 0x1d8))[i]) i++;
        rt_log("[verify] UpdateDamageDesc differs at +%#x: %02x / %02x\n", 0x1d8 + i, b1[i], ((uint8_t *)GP(D + 0x1d8))[i]);
    }
    if ((checked & 0xffff) == 0)
        rt_log("[verify] UpdateDamageDesc: %u checked, %u differ\n", checked, bad);
}
static int core_shape(Ctx *c, uint8_t *gm_, uint64_t O, uint32_t so, uint32_t names, uint32_t n, float dt)
{
    const uint64_t sh = lp(O + so);
    float old[6];
    memcpy(old, GP(sh + 0x14), sizeof old);
    c->x[0] = sh;
    c->x[1] = rt_ld64(GP(O + names));
    c->x[2] = rt_ld32(GP(O + n));
    c->v[0] = vset_f32(dt);
    nat__ZN11CombatShape12UpdateShapesEfPPKcj(c);
    if (!(uint32_t)c->x[0])
        return 0;
    const float eps = hexf(0x358637bdu);
    const uint64_t sh2 = lp(O + so);      /* (read again, as the game does) */
    for (int k = 0; k < 6; k++) {
        float d = ldfp(sh2 + 0x14 + 4 * k) - old[k];
        d = d > 0.0f ? d : -d;
        if (!(d < eps))
            return 1;
    }
    return 0;
}
static void core_update(Ctx *c);
/* MINA_VERIFY_CORE=1: each call run twice on the same state, this one then the game's whole code
 * (CombatCore::Update's and, inside it, UpdateShapes' own: g_core_vgame), and everything either
 * can write compared byte for byte. What the game's code writes (0x100981fc4 and its callees:
 * UpdateShapes and what it calls, UpdateCoreDefenseData / UpdateCoreAttackData, UpdateDamageDesc):
 *   the core (0x290 bytes, CombatCore::Init's allocation), its defense shape (+0xd8, 0x1c0) and
 *   attack shape (+0xd0, 0x260), each shape's data block at +8 (0x28: Update*Data's stores), each
 *   shape's list when it is not inside the shape (+0x178, capacity +0x188, 32 bytes an entry) and
 *   its entries' data (0x18, entry +8); the +8 blocks of the cores below (+0x58 list, Update*Data
 *   goes down it); the heap (data blocks, a list that grows, long names' strings).
 * The heap through libc.c's record and replay (arec): the first run's allocations are made for
 * real and its frees put off, the second run gets the same blocks back in the same order, so a
 * pointer to a block made in the call is the same in both; the blocks made are compared too; a
 * block both runs free is not (its bytes are dead). Any heap call that does not match, a heap call
 * not through the hooked imports (g_arec_raw), or a table that overflows makes the call differ.
 * MINA_VERIFY_CORE=2: no replay, each run allocates its own blocks (as the harness before
 * did, without its faults): the differences classified, a pointer to the n-th block made in the
 * call (the same n in both runs) apart from the rest. The game's outcome stays. */
int g_core_vgame; /* the second run: UpdateShapes runs the game's code */
typedef struct { uint64_t a; uint32_t len, kind, off; } CvReg;
enum { CV_MAXR = 1024, CV_POOL = 1 << 20 };
static CvReg cv_r[CV_MAXR];
static int cv_n, cv_full;
static uint32_t cv_used;
static uint8_t cv_pre[CV_POOL], cv_mine[CV_POOL];
static const char *const cv_kname[9] = { "core", "defense shape", "attack shape", "shape +8 block", "list",
                                         "shape data", "new block", "child's +8 block", "?" };
static void cv_add(uint64_t a, uint32_t len, uint32_t kind)
{
    if (!a || !len)
        return;
    for (int i = 0; i < cv_n; i++)
        if (cv_r[i].a == a && cv_r[i].len == len)
            return;
    if (cv_n >= CV_MAXR || cv_used + len > CV_POOL) {
        cv_full = 1;
        return;
    }
    cv_r[cv_n++] = (CvReg){ a, len, kind, cv_used };
    cv_used += len;
}
static void cv_shape(uint8_t *gm_, uint64_t S, uint32_t size, uint32_t kind)
{
    if (!S)
        return;
    cv_add(S, size, kind);
    cv_add(lp(S + 8), 0x28, 3);
    const uint64_t tab = lp(S + 0x178), cnt = rt_ld64(GP(S + 0x180)), cap = rt_ld64(GP(S + 0x188));
    if (!tab)
        return;
    if (cap > 4096 || cnt > cap) {
        cv_full = 1;
        return;
    }
    if (!(tab >= S && tab < S + size))
        cv_add(tab, (uint32_t)(32 * cap), 4);
    for (uint64_t i = 0; i < cnt; i++)
        cv_add(lp(tab + 32 * i + 8), 0x18, 5);
}
static void cv_children(uint8_t *gm_, uint64_t C, int depth)
{
    if (depth > 16) {
        cv_full = 1;
        return;
    }
    uint32_t k = 0;
    for (uint64_t nd = lp(C + 0x58); nd; nd = lp(nd + 0x18)) {
        if (++k > 256) {
            cv_full = 1;
            return;
        }
        const uint64_t K = lp(nd + 8);
        if (!K)
            continue;
        for (int s = 0; s < 2; s++) {
            const uint64_t sh = lp(K + (s ? 0xd0 : 0xd8));
            if (sh)
                cv_add(lp(sh + 8), 0x28, 7);
        }
        cv_children(gm_, K, depth + 1);
    }
}
/* the index among list l's allocations of the block holding a (*off: a's offset in it; the
 * game's allocator hands out a pointer past its own header, inside the malloc'ed block), -1 if none */
static int cv_alloc_idx(int l, uint32_t a, uint32_t *off)
{
    int k = 0;
    for (int i = 0; i < g_arec_n[l]; i++) {
        const ArecEnt *e = &g_arec[l][i];
        if (e->kind == AREC_FREE)
            continue;
        if (a && e->b && a >= e->b && (uint64_t)(a - e->b) < (e->n ? e->n : 1)) {
            if (off)
                *off = a - e->b;
            return k;
        }
        k++;
    }
    return -1;
}
static uint32_t cv_alloc_at(int l, int idx)
{
    int k = 0;
    for (int i = 0; i < g_arec_n[l]; i++) {
        const ArecEnt *e = &g_arec[l][i];
        if (e->kind == AREC_FREE)
            continue;
        if (k++ == idx)
            return e->b;
    }
    return 0;
}
/* freed in the call by both runs (replay: list 0's free matched; no replay: in both lists) */
static int cv_freed(int l, uint32_t a)
{
    for (int i = 0; i < g_arec_n[l]; i++) {
        const ArecEnt *e = &g_arec[l][i];
        if ((e->kind == AREC_FREE || e->kind == AREC_REALLOC) && e->a == a && (l || e->matched))
            return 1;
    }
    return 0;
}
static int cv_in_freed(uint64_t a, int mode)
{
    {
        for (int i = 0; i < g_arec_n[0]; i++) {
            const ArecEnt *e = &g_arec[0][i];
            if (!((e->kind == AREC_FREE || e->kind == AREC_REALLOC) && e->a))
                continue;
            if (mode == 1 ? !e->matched : !cv_freed(1, e->a))
                continue;
            const uint64_t lo = e->a, hi = lo + gmalloc_usable(e->a);
            if (a >= lo && a < hi)
                return 1;
        }
    }
    return 0;
}
/* differences by class: [kind][0 real, 1 pointer to the call's n-th block, 2 a block both freed] */
static uint32_t cv_cls[9][3];
typedef struct { uint16_t kind, off; uint32_t n; } CvHot;
static CvHot cv_hot[32];
static void cv_hot_note(uint32_t kind, uint32_t off)
{
    for (int i = 0; i < 32; i++) {
        if (cv_hot[i].n && (cv_hot[i].kind != kind || cv_hot[i].off != off))
            continue;
        cv_hot[i].kind = (uint16_t)kind;
        cv_hot[i].off = (uint16_t)off;
        cv_hot[i].n++;
        return;
    }
}
/* one region (or block) compared: mine (host copy) against the game's (guest memory now);
 * returns the classes seen (bit 0 real, 1 pointer, 2 freed) */
static int cv_cmp(uint8_t *gm_, const uint8_t *mine, uint64_t a, uint32_t len, uint32_t kind, int mode, int *first_off)
{
    const uint8_t *game = GP(a);
    if (!memcmp(mine, game, len))
        return 0;
    int seen = 0;
    for (uint32_t o = 0; o < len;) {
        if (mine[o] == game[o]) {
            o++;
            continue;
        }
        /* the 8-byte word (guest alignment) with the byte */
        const uint64_t w = (a + o) & ~7ull;
        const uint32_t wo = (uint32_t)(w - a);
        int cls = 0;
        if (cv_in_freed(a + o, mode))
            cls = 2;
        else if (mode == 2 && w >= a && w + 8 <= a + len) {
            uint64_t m, g;
            memcpy(&m, mine + wo, 8);
            memcpy(&g, game + wo, 8);
            uint32_t om = 0, og = 0;
            const int im = cv_alloc_idx(0, (uint32_t)m, &om), ig = cv_alloc_idx(1, (uint32_t)g, &og);
            if (im >= 0 && im == ig && om == og && (m >> 32) == (g >> 32))
                cls = 1;
        }
        seen |= 1 << cls;
        cv_cls[kind][cls]++;
        if (cls == 0) {
            cv_hot_note(kind, o);
            if (*first_off < 0)
                *first_off = (int)o;
        }
        o = (w + 8 > a + o) ? (uint32_t)(w + 8 - a) : o + 1;
    }
    return seen;
}
/* an allocator whose Alloc and Free are ycSysAllocator's (0x1001e4b08, 0x1001e4b5c: malloc and free) */
static int cv_sys(uint8_t *gm_, uint64_t a)
{
    if (!a)
        return 0;
    const uint64_t vt = lp(a);
    const uint32_t al = (uint32_t)rt_ld64(GP(vt)), fr = (uint32_t)rt_ld64(GP(vt + 8));
    return (al == 0x011e4b08u || al == 0x001e4b08u) && (fr == 0x011e4b5cu || fr == 0x001e4b5cu);
}
static void core_verify(Ctx *c, int mode)
{
    GM_BEGIN;
    static uint32_t checked, bad, ptr_only, freed_only, heap_bad, recs, unmatched, raw, over, full, logged, cmp_new;
    static int told;
    const uint64_t O = c->x[0];
    if (!told++) {
        const uint64_t ga = lp(0x6053520), gs = lp(0x6039f90);
        rt_log("[verify] CombatCore::Update (mode %d): the allocators: +0x5053520 %#llx (vtable %#llx: Alloc %#llx, Free %#llx), "
               "+0x5039f90 %#llx (vtable %#llx); ycSysAllocator's Alloc / Free 0x1001e4b08 / 0x1001e4b5c\n", mode,
               (unsigned long long)ga, (unsigned long long)(ga ? lp(ga) : 0), (unsigned long long)(ga ? rt_ld64(GP(lp(ga))) : 0),
               (unsigned long long)(ga ? rt_ld64(GP(lp(ga) + 8)) : 0), (unsigned long long)gs, (unsigned long long)(gs ? lp(gs) : 0));
    }
    cv_n = 0;
    cv_used = 0;
    cv_full = 0;
    cv_add(O, 0x290, 0);
    cv_shape(gm_, lp(O + 0xd8), 0x1c0, 1);
    cv_shape(gm_, lp(O + 0xd0), 0x260, 2);
    cv_children(gm_, O, 0);
    /* the shapes' allocators (the list's fallback at +0xf0) must be the ycSysAllocator: its
     * blocks come from malloc (hooked); any other is a state this harness does not cover */
    int foreign = 0;
    {
        const uint64_t ga = lp(0x6053520);
        if (!cv_sys(gm_, ga) || !cv_sys(gm_, lp(0x6039f90)))
            foreign = 1;
        for (int s = 0; s < 2; s++) {
            const uint64_t sh = lp(O + (s ? 0xd0 : 0xd8));
            if (sh && lp(sh + 0xf0) != ga)
                foreign = 1;
        }
    }
    const int nr = cv_n;
    for (int i = 0; i < nr; i++)
        memcpy(cv_pre + cv_r[i].off, GP(cv_r[i].a), cv_r[i].len);
    const Ctx save = *c;
    arec_begin(c, 1);
    core_update(c);
    arec_pause();
    /* everything the native wrote saved first, then put back (regions can overlap: a short list
     * inside its shape; all were saved at the same moment, so the order does not matter) */
    for (int i = 0; i < nr; i++)
        memcpy(cv_mine + cv_r[i].off, GP(cv_r[i].a), cv_r[i].len);
    /* the blocks made by the native (not freed by it): mine as they are now */
    const int nmine0 = g_arec_n[0];
    for (int i = 0; i < nmine0; i++) {
        const ArecEnt *e = &g_arec[0][i];
        if (e->kind == AREC_FREE || !e->b)
            continue;
        int gone = 0;
        for (int j = i + 1; j < nmine0 && !gone; j++)
            gone = (g_arec[0][j].kind == AREC_FREE || g_arec[0][j].kind == AREC_REALLOC) && g_arec[0][j].a == e->b;
        if (!gone && e->n <= 0x10000) {
            const int k = cv_n;
            cv_add(e->b, (uint32_t)e->n, 6);
            if (cv_n > k)
                memcpy(cv_mine + cv_r[k].off, GP(e->b), (size_t)e->n);
        }
    }
    for (int i = 0; i < nr; i++)
        if (memcmp(cv_pre + cv_r[i].off, GP(cv_r[i].a), cv_r[i].len))
            memcpy(GP(cv_r[i].a), cv_pre + cv_r[i].off, cv_r[i].len);
    *c = save;
    arec_begin(c, mode == 2 ? 2 : 3);
    g_core_vgame = 1;
    f_981fc4_orig(c);
    g_core_vgame = 0;
    arec_pause();
    checked++;
    /* the comparison */
    int seen = 0, first = -1, first_r = -1;
    for (int i = 0; i < nr; i++) {
        int fo = -1;
        const int s = cv_cmp(gm_, cv_mine + cv_r[i].off, cv_r[i].a, cv_r[i].len, cv_r[i].kind, mode, &fo);
        seen |= s;
        if (fo >= 0 && first < 0)
            first = fo, first_r = i;
    }
    for (int i = nr; i < cv_n; i++) {
        /* a block the native made: replay, the same block; no replay, the game's n-th block */
        uint64_t ga = cv_r[i].a;
        if (mode == 2) {
            const int idx = cv_alloc_idx(0, (uint32_t)cv_r[i].a, NULL);
            ga = cv_alloc_at(1, idx);
            if (!ga) {
                seen |= 1;
                cv_cls[6][0]++;
                continue;
            }
        }
        int fo = -1;
        cmp_new++;
        const int s = cv_cmp(gm_, cv_mine + cv_r[i].off, ga, cv_r[i].len, 6, mode, &fo);
        seen |= s;
        if (fo >= 0 && first < 0)
            first = fo, first_r = i;
    }
    /* the heap calls */
    recs += (uint32_t)g_arec_n[0];
    const int hbad = mode == 2 ? 0 : (g_arec_bad || g_arec_pos != g_arec_n[0]);
    if (mode != 2)
        unmatched += (uint32_t)(g_arec_bad + (g_arec_n[0] - g_arec_pos));
    raw += g_arec_raw;
    over += (uint32_t)g_arec_over;
    full += (uint32_t)cv_full;
    const int differs = (seen & 1) || hbad || g_arec_raw || g_arec_over || cv_full || foreign;
    if (hbad)
        heap_bad++;
    if (!differs && (seen & 2))
        ptr_only++;
    if (!differs && (seen & 4))
        freed_only++;
    if (differs) {
        bad++;
        if (logged++ < 12) {
            if (first_r >= 0) {
                const CvReg *r = &cv_r[first_r];
                uint64_t m, g;
                memcpy(&m, cv_mine + r->off + (first & ~7), 8);
                memcpy(&g, GP(r->a + (first & ~7)), 8);
                rt_log("[verify] CombatCore::Update differs: %s %#llx +%#x: mine %#llx, game %#llx\n", cv_kname[r->kind],
                       (unsigned long long)r->a, first, (unsigned long long)m, (unsigned long long)g);
            }
            rt_log("[verify]   heap: %d calls recorded, %d replayed, %d unmatched, %u outside the hooks, %d over; "
                   "regions %d (+%d blocks), full %d, foreign allocator %d\n", g_arec_n[0], g_arec_pos, g_arec_bad, g_arec_raw,
                   g_arec_over, nr, cv_n - nr, cv_full, foreign);
        }
    }
    arec_end(mode == 2);
    if ((checked & 0x3fff) == 0) {
        rt_log("[verify] CombatCore::Update (mode %d): %u checked, %u differ; %u heap calls recorded, %u unmatched, %u outside "
               "the hooks, %u over, %u regions overflowed; %u made blocks compared; equal only after: pointers to the "
               "call's blocks %u, freed blocks %u\n", mode, checked, bad, recs, unmatched, raw, over, full, cmp_new, ptr_only,
               freed_only);
        for (int k = 0; k < 9; k++)
            if (cv_cls[k][0] || cv_cls[k][1] || cv_cls[k][2])
                rt_log("[verify]   %-16s differing words: %u real, %u pointer to the call's n-th block, %u in a freed block\n",
                       cv_kname[k], cv_cls[k][0], cv_cls[k][1], cv_cls[k][2]);
        for (int i = 0; i < 32 && cv_hot[i].n; i++)
            rt_log("[verify]   real: %s +%#x x%u\n", cv_kname[cv_hot[i].kind], cv_hot[i].off, cv_hot[i].n);
    }
}
void nat__ZN10CombatCore6UpdateEP20ycUpdateQueueContext(Ctx *c)
{
    THR_AUDIT(c);
    static int off = -1, verify = -1;
    if (off < 0) {
        off = rt_native_off("CoreUQ");
        const char *v = getenv("MINA_VERIFY_CORE");
        verify = v ? (atoi(v) == 2 ? 2 : 1) : 0;
    }
    if (off) {
        f_981fc4_orig(c);
        return;
    }
    if (!verify) {
        core_update(c);
        return;
    }
    core_verify(c, verify);
}
/* MINA_CORE_IC=1: CombatCore::Update's instructions by part (v3k_icount, the icount Vita3K):
 * 0 timers, 1 defense shapes, 2 UpdateCoreDefenseData, 3 attack shapes, 4 UpdateCoreAttackData,
 * 5 UpdateDamageDesc; and UpdateShapes' own by case (native / the game's), see shapes_ic */
int g_core_ic = -1;
static uint64_t core_ic[8], core_icn[8];
uint64_t g_shapes_ic[2][16], g_shapes_icn[2][16];
#define CORE_IC(k) do { if (g_core_ic) { const uint64_t t_ = v3k_icount(); core_ic[k] += t_ - ic0; core_icn[k]++; ic0 = t_; } } while (0)
static void core_ic_log(void)
{
    static uint32_t n;
    if ((++n & 8191) != 0)
        return;
    static const char *const part[6] = { "timers", "defense shapes", "UpdateCoreDefenseData", "attack shapes",
                                         "UpdateCoreAttackData", "UpdateDamageDesc" };
    uint64_t tot = 0;
    for (int k = 0; k < 6; k++)
        tot += core_ic[k];
    rt_log("[core-ic] 8192 CombatCore::Update: %llu instructions (%.0f a call)\n", (unsigned long long)tot, tot / 8192.0);
    for (int k = 0; k < 6; k++)
        rt_log("[core-ic]   %-22s %5.1f%%  %llu calls, %.0f instructions a call\n", part[k], tot ? 100.0 * core_ic[k] / tot : 0.0,
               (unsigned long long)core_icn[k], core_icn[k] ? (double)core_ic[k] / core_icn[k] : 0.0);
    static const char *const cls[10] = { "st8", "st10", "noA", "A!=60", "bd", "e254", "frame", "scale", "rot", "same" };
    for (int k = 0; k < 10; k++)
        if (g_shapes_icn[0][k] || g_shapes_icn[1][k])
            rt_log("[core-ic]   UpdateShapes %-6s native %llu calls %.0f a call | the game's %llu calls %.0f a call (%.1f%% of the core's)\n",
                   cls[k], (unsigned long long)g_shapes_icn[0][k],
                   g_shapes_icn[0][k] ? (double)g_shapes_ic[0][k] / g_shapes_icn[0][k] : 0.0,
                   (unsigned long long)g_shapes_icn[1][k],
                   g_shapes_icn[1][k] ? (double)g_shapes_ic[1][k] / g_shapes_icn[1][k] : 0.0,
                   tot ? 100.0 * g_shapes_ic[1][k] / tot : 0.0);
    memset(core_ic, 0, sizeof core_ic);
    memset(core_icn, 0, sizeof core_icn);
    memset(g_shapes_ic, 0, sizeof g_shapes_ic);
    memset(g_shapes_icn, 0, sizeof g_shapes_icn);
}
static void core_update(Ctx *c)
{
    GM_BEGIN;
    if (g_core_ic < 0)
        g_core_ic = getenv("MINA_CORE_IC") != NULL && v3k_icount_on();
    uint64_t ic0 = g_core_ic ? v3k_icount() : 0;
    const uint64_t O = c->x[0];
    const float dt = ldfp(c->x[1] + 8) * ldfp(lp(O + 0x10) + 0x68);
    stfp(O + 0x1e4, ldfp(O + 0x1e0));
    for (uint32_t o = 0x268; o <= 0x288; o += 4) {
        const float v = ldfp(O + o);
        if (v > 0.0f)
            stfp(O + o, v - dt);
    }
    for (uint32_t i = 0; i < rt_ld32(GP(O + 0x1c8)); i++) {
        const uint64_t e = O + 0x108 + 8ull * i;
        const float v = ldfp(e) - dt;
        stfp(e, v);
        if (v > 0.0f)
            continue;
        const uint32_t n = rt_ld32(GP(O + 0x1c8));
        rt_st64(GP(e), rt_ld64(GP(O + 0x108 + 8ull * (n - 1))));
        rt_st32(GP(O + 0x1c8), n - 1);
        i--;
    }
    CORE_IC(0);
    const uint64_t D = lp(O + 0xd8);
    if (D && core_shape(c, gm_, O, 0xd8, 0xc0, 0xcc, dt)) {
        CORE_IC(1);
        c->x[0] = O;
        f_982398(c);
        CORE_IC(2);
    } else
        CORE_IC(1);
    const uint64_t A = lp(O + 0xd0);
    if (!A) {
        if (g_core_ic)
            core_ic_log();
        return;
    }
    if (core_shape(c, gm_, O, 0xd0, 0xb8, 0xc8, dt)) {
        CORE_IC(3);
        c->x[0] = O;
        f_98245c(c);
        CORE_IC(4);
    } else
        CORE_IC(3);
    core_damage_desc(c, gm_, O);
    CORE_IC(5);
    if (g_core_ic)
        core_ic_log();
}

/* ---- ShipIntroBossArm::ApplySpline ------------------------------------------------------------
 * The arm's 32 segments (A+0x510+0x28k) follow its spline, then 4 rounds of
 * relaxation move pairs of them: each move recalculates the segment's world
 * transform (GameAnim::RecalcWorldTransform, ~390 a call), though only the
 * segments' positions (+0x19c) are read until GameAnim::GetFrameBound. That
 * recalculation is a function of its inputs (what it changes for itself is
 * restored), so the segments' recalculations wait: the last one of each runs,
 * in the order of those last calls, before any GetFrameBound and at the end.
 * MINA_VERIFY_XFORM=1 runs every call, and checks that running the last one
 * again changes nothing. MINA_NO_ARM_DEFER=1: no waiting. */
void f_66e660_orig(Ctx *c);
void f_9a6dc4_orig(Ctx *c);
static uint64_t arm_active;
static uint32_t arm_skipped, arm_ran, arm_calls;
/* the segments' components (read when the arm starts), and per segment its
 * pending recalculation: arguments and the order of its last call (0: none) */
static uint64_t arm_seg[32];
/* component -> segment + 1, open addressing (64 slots), made when the arm starts */
static struct { uint32_t comp; uint8_t k; } arm_hash[64];
static inline uint32_t arm_slot(uint32_t comp) { return (comp >> 4) * 2654435761u >> 26; }
static struct { uint64_t a1, a2; uint32_t seq; } arm_pend[32];
static uint32_t arm_seq;
static int arm_npending;          /* segments with a pending recalculation */
static int arm_find(uint32_t comp)
{
    for (uint32_t h = arm_slot(comp);; h = (h + 1) & 63) {
        if (!arm_hash[h].k)
            return -1;
        if (arm_hash[h].comp == comp)
            return arm_hash[h].k - 1;
    }
}

static int arm_defer(Ctx *c)
{
    if (!arm_active)
        return 0;
    const int k = arm_find((uint32_t)c->x[0]);
    if (k < 0)
        return 0;
    if (!arm_pend[k].seq)
        arm_npending++;
    arm_pend[k].a1 = c->x[1];
    arm_pend[k].a2 = c->x[2];
    arm_pend[k].seq = ++arm_seq;
    if (verify_xform())
        return 0;                    /* runs now too; the flush checks it */
    arm_skipped++;
    return 1;
}
static void arm_flush(Ctx *c)
{
    if (!arm_npending)
        return;
    int order[32], n = 0;
    for (int k = 0; k < 32; k++) {   /* pending ones by their last call */
        if (!arm_pend[k].seq)
            continue;
        int i = n++;
        while (i > 0 && arm_pend[order[i - 1]].seq > arm_pend[k].seq) {
            order[i] = order[i - 1];
            i--;
        }
        order[i] = k;
    }
    if (!n)
        return;
    const uint64_t x0 = c->x[0], x1 = c->x[1], x2 = c->x[2];
    const uint64_t active = arm_active;
    arm_active = 0;                  /* these run */
    arm_npending = 0;
    const void *org_ra = rwt_org_ra;
    const char *org_tag = rwt_org_tag;
    rwt_org_ra = NULL;
    rwt_org_tag = "arm segments (deferred, run at GetFrameBound)";
    for (int i = 0; i < n; i++) {
        const int k = order[i];
        arm_pend[k].seq = 0;
        c->x[0] = arm_seg[k];
        c->x[1] = arm_pend[k].a1;
        c->x[2] = arm_pend[k].a2;
        if (verify_xform()) {
            static RwtSnap ran, again;
            static uint32_t checked, bad;
            rwt_take(arm_seg[k], &ran);
            recalc_world_transform(c);
            rwt_take(arm_seg[k], &again);
            checked++;
            if (memcmp(&ran, &again, sizeof ran) != 0 && bad++ < 10)
                rt_log("[verify] arm segment %#llx: its last recalculation run again differs\n",
                       (unsigned long long)arm_seg[k]);
            if ((checked & 0xfff) == 0)
                rt_log("[verify] arm segments: %u checked, %u differ\n", checked, bad);
        } else {
            recalc_world_transform(c);
            arm_ran++;
        }
    }
    arm_active = active;
    rwt_org_ra = org_ra;
    rwt_org_tag = org_tag;
    c->x[0] = x0;
    c->x[1] = x1;
    c->x[2] = x2;
}
/* one segment's bounds: its own pending recalculation runs (the others wait:
 * each is a function of its own inputs); any other object's: all of them */
static void arm_flush_one(Ctx *c, int k)
{
    if (!arm_pend[k].seq || verify_xform()) {
        if (verify_xform())
            arm_flush(c);
        return;
    }
    const uint64_t x0 = c->x[0], x1 = c->x[1], x2 = c->x[2];
    const uint64_t active = arm_active;
    arm_active = 0;
    arm_pend[k].seq = 0;
    arm_npending--;
    c->x[0] = arm_seg[k];
    c->x[1] = arm_pend[k].a1;
    c->x[2] = arm_pend[k].a2;
    const void *org_ra = rwt_org_ra;
    const char *org_tag = rwt_org_tag;
    rwt_org_ra = NULL;
    rwt_org_tag = "arm segments (deferred, run at GetFrameBound)";
    recalc_world_transform(c);
    rwt_org_ra = org_ra;
    rwt_org_tag = org_tag;
    arm_ran++;
    arm_active = active;
    c->x[0] = x0;
    c->x[1] = x1;
    c->x[2] = x2;
}
void nat__ZN8GameAnim13GetFrameBoundEb(Ctx *c)
{
    THR_AUDIT(c);
    const int k = arm_active ? arm_find((uint32_t)c->x[0]) : -1;
    if (k >= 0)
        arm_flush_one(c, k);
    else
        arm_flush(c);
    f_9a6dc4_orig(c);
}
void nat__ZN16ShipIntroBossArm11ApplySplineEv(Ctx *c)
{
    THR_AUDIT(c);
    static int off = -1;
    if (off < 0)
        off = getenv("MINA_NO_ARM_DEFER") != NULL;
    if (off || arm_active) {
        f_66e660_orig(c);
        return;
    }
    {
        GM_BEGIN;
        memset(arm_hash, 0, sizeof arm_hash);
        for (int k = 0; k < 32; k++) {
            arm_seg[k] = lp(c->x[0] + 0x510 + 0x28 * k);
            if (!arm_seg[k])
                continue;
            uint32_t h = arm_slot((uint32_t)arm_seg[k]);
            while (arm_hash[h].k && arm_hash[h].comp != (uint32_t)arm_seg[k])
                h = (h + 1) & 63;
            if (!arm_hash[h].k) {          /* (a component twice: its first segment, as the scan found) */
                arm_hash[h].comp = (uint32_t)arm_seg[k];
                arm_hash[h].k = (uint8_t)(k + 1);
            }
        }
    }
    arm_active = c->x[0];
    f_66e660_orig(c);
    arm_flush(c);
    arm_active = 0;
    if (++arm_calls % 600 == 0 && getenv("MINA_CALLERS"))
        rt_log("[arm] %u calls: %u segment recalculations waited, %u ran\n", arm_calls, arm_skipped, arm_ran);
}

/* ---- Game::InitFromSave ----------------------------------------------------------------------
 * The saved video options become the renderer's: among them the integer scale
 * of the game's buffers (settings +0x668 -> s_bufferIntScale; 0 picks the
 * biggest that fits: 3, 768x432, on the Vita's screen). The Vita draws them
 * at 1x (256x144, the art's own pixels) unless the player chose a scale:
 * MINA_BUFFER_SCALE=n picks another default (0: the game's). */
void f_99d1a8_orig(Ctx *c);
void nat__ZN4Game12InitFromSaveEv(Ctx *c)
{
    THR_AUDIT(c);
    f_99d1a8_orig(c);
#if defined(__vita__)
    GM_BEGIN;
    const char *v = getenv("MINA_BUFFER_SCALE");
    const uint32_t want = v ? (uint32_t)atoi(v) : 1;
    const uint64_t settings = lp(0x6051920);
    rt_log("[video] saved buffer scale %u, pixel mode %u\n", settings ? rt_ld32(GP(settings + 0x668)) : 0xffffffffu,
           settings ? rt_ld32(GP(settings + 0x664)) : 0xffffffffu);
    if (want && settings && rt_ld32(GP(settings + 0x668)) == 0) {
        rt_st32(GP(settings + 0x668), want);
        rt_st32(GP(0x6045fc0), want);           /* (anonymous)::s_bufferIntScale */
        rt_log("[video] game buffers at %ux (%ux%u)\n", want, 256 * want, 144 * want);
    }
#endif
    /* The game steps its world (Game::FixedUpdate) s_targetFPS times a
     * second, by 1/s_targetFPS: 60 or 120 (the Max FPS option), presenting
     * after up to 2 steps. The Vita starts at 30 and adapts (rate_frame);
     * MINA_TARGET_FPS=n fixes another rate, 0 the game's. */
    const char *t = getenv("MINA_TARGET_FPS");
#if defined(__vita__)
    g_rate_auto = !t || strcmp(t, "auto") == 0;
    const uint32_t fps = t && !g_rate_auto ? (uint32_t)atoi(t) : 30;
#else
    const uint32_t fps = t ? (uint32_t)atoi(t) : 0;
#endif
    if (fps) {
        GM_BEGIN;
        rt_st32(GP(0x1e14de8), fps);            /* (anonymous)::s_targetFPS */
        rt_log("[video] the world steps %u times a second\n", fps);
    }
}

/* ---- SpawnBase::GetPropertyEquals (MINA_PROPLOG) ---------------------------------------------
 * x1 the property's name, x2 a table of x3 strings: the index of the one the
 * property's value equals (x4 when none). MINA_PROPLOG=1 logs each answer. */
void f_ac2490_orig(Ctx *c);
void nat__ZNK9SpawnBase17GetPropertyEqualsEPKcPS1_yi(Ctx *c)
{
    THR_AUDIT(c);
    static int on = -1;
    if (on < 0)
        on = getenv("MINA_PROPLOG") != NULL;
    if (!on) {
        f_ac2490_orig(c);
        return;
    }
    GM_BEGIN;
    const uint64_t key = c->x[1], tab = c->x[2], n = c->x[3], def = c->x[4];
    f_ac2490_orig(c);
    const int64_t r = (int64_t)(int32_t)c->x[0];
    const char *chosen = r >= 0 && (uint64_t)r < n ? (const char *)GP(lp(tab + 8 * (uint64_t)r)) : "-";
    rt_log("[prop] %s of %u (default %d) -> %lld %s\n", (const char *)GP(key), (unsigned)n, (int)def, (long long)r,
           chosen);
}

/* ---- threads on cores ------------------------------------------------------------------
 * The Vita gives the game 3 cores and does not move threads between them by
 * load: the game thread (the frame's bottleneck), the renderer and the audio
 * (a mixer, two Ogg decoders) each get one, so the decoders never take the
 * game thread's core. MINA_NO_PIN: as before (any core). */
#if defined(__vita__)
#include <psp2/kernel/threadmgr.h>
#endif
static void pin_to_core(int core, const char *what)
{
    int rt_affinity(const char *key);
    {
        Ctx *thread_ctx(void);
        Ctx *tc = thread_ctx();
        rt_log("[thread] %s is guest thread %u\n", what, tc ? tc->thread_id : 0);
    }
#if defined(__vita__)
    static int off = -1;
    if (off < 0)
        off = getenv("MINA_NO_PIN") != NULL;
    if (off)
        return;
    const int am = !strcmp(what, "audio mixer") ? rt_affinity("mix") : -1;
    const int r = sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), am > 0 ? (am & 7) << 16 : SCE_KERNEL_CPU_MASK_USER_0 << core);
    rt_log("[thread] %s on core %d (%#x)\n", what, core, r);
#else
    (void)core;
    (void)what;
#endif
}
void f_1ced98_orig(Ctx *c);
void rt_tslot_set(int k, int on);     /* (memory.c: this thread's slot for its own caches) */
void nat__ZN12ycGameThread10ThreadMainEPv(Ctx *c)
{
    THR_AUDIT(c);
    pin_to_core(0, "game thread");
    {
        void hle_set_thread(int k);
        hle_set_thread(1);
    }
    rt_tslot_set(1, 1);
    {
        extern uint32_t g_game_tid;
        g_game_tid = c->thread_id;
    }
    {
        /* The frame semaphore (signalled when the renderer commits a frame,
         * waited on by this loop before each one) starts at 1 on the Vita: the
         * game builds its next frame while the renderer draws the last one,
         * instead of game, renderer, game... in turn (the deck: 54-58 fps,
         * frames with a world step 28 ms; 60.0, worst 21 ms). The command lists
         * come from a pool; uploads to textures still drawn may show a frame
         * early. MINA_FRAME_SLACK=n: n frames (0: the game's lockstep) */
        const char *v = getenv("MINA_FRAME_SLACK");
#if defined(__vita__)
        const int n = v ? atoi(v) : 1;
#else
        const int n = v ? atoi(v) : 0;
#endif
        void rt_dispatch_semaphore_signal(uint64_t sem);
        const uint64_t sem = rt_ld64(G(0x6033bf8));
        for (int i = 0; i < n && sem; i++)
            rt_dispatch_semaphore_signal(sem);
        if (n)
            rt_log("[thread] frame semaphore %#llx starts at %d\n", (unsigned long long)sem, n);
    }
    f_1ced98_orig(c);
    rt_tslot_set(1, 0);
}
void f_1dfccc_orig(Ctx *c);
void nat__ZN10ycRenderer10ThreadMainEPv(Ctx *c)
{
    THR_AUDIT(c);
    pin_to_core(1, "renderer");
    {
        void hle_set_thread(int k);
        hle_set_thread(0);
    }
    rt_tslot_set(0, 1);
    f_1dfccc_orig(c);
    rt_tslot_set(0, 0);
}
void f_d033c_orig(Ctx *c);
void nat__ZN7ycAudio5Mixer10ThreadMainEPv(Ctx *c)
{
    THR_AUDIT(c);
    pin_to_core(2, "audio mixer");
    f_d033c_orig(c);
}
void f_cb1ac_orig(Ctx *c);
void nat__ZN7ycAudio7Decoder10ThreadMainEPv(Ctx *c)
{
    THR_AUDIT(c);
    pin_to_core(2, "audio decoder");
#if defined(__vita__)
    /* The decoders (Vorbis: the bank's short effects decoded whole when it loads, ~29 MiB
     * of PCM at the title, and the playing streams' rings) shared the sound core with the
     * mixer: at the start the music's rings ran dry behind the effects (choppy, late music)
     * while the game's core idled. Below the game thread's and the mixer's priority, on
     * either core: they take only the time those leave. MINA_DEC_CORE2: the sound core only. */
    if (!getenv("MINA_DEC_CORE2")) {
        const int p = sceKernelGetThreadCurrentPriority();
        int rt_affinity(const char *key);
        const int dp = rt_affinity("decprio"), dm = rt_affinity("dec");
        const int r1 = sceKernelChangeThreadPriority(0, p + (dp >= 0 ? dp : 8));
        int rt_background_cores(void);
        const int bg = rt_background_cores();      /* the fourth core, when a plugin opens it: off the game's */
        const int cores = dm > 0 ? (dm & 7) << 16 : bg ? bg : SCE_KERNEL_CPU_MASK_USER_0 | SCE_KERNEL_CPU_MASK_USER_2;
        const int r2 = sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), cores);
        rt_log("[thread] audio decoder: priority %d -> %d (%#x), cores %#x (%#x)\n", p, p + (dp >= 0 ? dp : 8), r1, cores, r2);
    }
#endif
    f_cb1ac_orig(c);
}

/* ---- ycCutterAnimRenderObject::Render ----------------------------------------------------------
 * A sprite's draw call, every frame: the pass's draw call template (RenderCtx
 * +0xb0, 0x220 bytes) with the sprite's material (a hash of its flags looked up
 * in ycMaterials' shader table), its constants (billboard matrix, snapped
 * offset, two colours, palette, the UV rect) in 0x100 bytes of the command
 * list's memory, its stencil state, then ycRenderCmdList::DrawCall. The same
 * operations as the game's code (MINA_NO_NATIVES=ycCutterAnimRenderObject runs it). */
void f_d589c_orig(Ctx *c);
void f_1b6a48(Ctx *c);     /* ycRenderUtils::CalcBillboardMtx */
void f_1b5b10(Ctx *c);     /* ycPaletteTexture::SetOnDrawCall */
void f_1df70c(Ctx *c);     /* ycRenderCmdList::DrawCall */
static inline uint32_t rotr32_(uint32_t v, int n) { return v >> n | v << (32 - n); }
static uint64_t cmdlist_alloc(Ctx *c, uint64_t L);
static int cutter_direct = 1;     /* the draw call made in the command list's entry (0: on the stack, then copied) */
extern int g_rs_on;
extern uint64_t g_rsz[16][2];
/* (zones: MINA_RENDER_STATS=1; =2: the totals only, without the zones' own instructions) */
#define RSZ(i, stmt) do { if (__builtin_expect(g_rs_on == 1, 0)) { const uint64_t z0_ = v3k_icount(); stmt; \
    g_rsz[i][0]++; g_rsz[i][1] += v3k_icount() - z0_; } else { stmt; } } while (0)
static void cutter_render_(Ctx *c);
static void cutter_render(Ctx *c) { RSZ(0, cutter_render_(c)); }
static void cutter_render_(Ctx *c)
{
    GM_BEGIN;
    const uint64_t O = c->x[0], CTX = c->x[1];
    const uint8_t *ob = GP(O);
    if (!ob[0xfd])
        return;
    uint32_t w9 = ob[0xdf];
    if (!w9 || !rt_ld32(GP(O + 0xcc)))
        return;
    const uint64_t tex = lp(O + 0xb8);
    if (!tex)
        return;
    const uint64_t saved_sp = c->sp, fr = saved_sp - 0x2b0;
    c->sp = fr;
    const uint64_t cmdlist = lp(CTX + 0x10);
    uint64_t entry = 0, D = fr + 0x40;
    if (cutter_direct)
        RSZ(2, entry = cmdlist_alloc(c, cmdlist));
    if (entry)
        D = entry + 8;
    uint8_t *d = GP(D);
    RSZ(3, copy_dc(d, GP(CTX + 0xb0)));
    if (ob[0xfe])
        rt_st32(d + 0x208, 0x01010101u);
    /* white and opaque, no added colour: 0 (the code reuses the register for
     * those bytes); else 1 */
    if (ob[0xdc] == 0xff && ob[0xdd] == 0xff && ob[0xde] == 0xff && w9 == 0xff && !ob[0xd8] && !ob[0xd9] &&
        !ob[0xda] && !ob[0xdb])
        w9 = 0;
    else
        w9 = 1;
    const uint64_t pal = lp(O + 0xd0);
    if (pal) {
        const int32_t w10 = (int32_t)rt_ld32(GP(pal + 0x30));
        const int lt = lp(0x60210c0) != 0 ? w10 < 0 : 1;
        w9 |= lt ? 8u : 24u;
    }
    {
        const float a = ldfp(O + 0x98), b = ldfp(O + 0x9c);
        if (a < b) {
            const float e = ldfp(O + 0xa0), f = ldfp(O + 0xa4);
            w9 |= e <= f ? 2u : 4u;
        }
    }
    /* the material: the flags hashed into the 256-slot table */
    uint32_t w10 = 0xdeadc42cu, w11 = 0x8ef4c855u, w12 = w9 + w10, w13, w14;
    w12 ^= w11;
    w12 += 0x59bd5389u;
    w10 = w12 ^ 0xdeadc42cu;
    w13 = w10 - rotr32_(w12, 7);
    w11 = w13 ^ w11;
    w14 = rotr32_(w13, 16);
    const uint64_t table = lp(0x60204b0);
    w11 -= w14;
    w12 = w11 ^ w12;
    w12 -= rotr32_(w11, 28);
    w13 = w12 ^ w13;
    w12 = w13 - rotr32_(w12, 18);
    w11 = w12 ^ w11;
    w11 -= w12 >> 8;
    uint32_t slot;
    for (;; w11++) {
        slot = w11 & 0xff;
        if (rt_ld32(GP(table + 8 * (uint64_t)slot)) == w9)
            break;
    }
    const uint32_t mat = rt_ld32(GP(table + 8 * (uint64_t)slot + 4));
    memcpy(d, GP(0x5ea1670 + 8 * (uint64_t)mat), 8);
    rt_st32(d + 0xf8, 0x200);
    memcpy(d + 0x100, &tex, 8);
    d[0x1b8] = ob[0xff] ^ 1;
    d[0x1b9] = 1;
    d[0x1ba] = 0;
    d[0x1bb] = 0x80;
    /* 0x100 bytes of the command list's memory for the constants */
    uint64_t cl = lp(0x6039f88), blk = lp(cl + 0x50), cb = 0;
    int have = 0;
    if (blk) {
        cb = lp(blk + 8);
        have = blk - cb + 0x80000 > 0xff;
    }
    if (!have) {
        const uint64_t alloc = lp(0x6039f60);
        c->x[0] = alloc;
        c->x[1] = 0x80000;
        c->x[2] = 0x100;
        c->x[3] = 0;
        c->x[4] = 0;
        c->x[5] = 0;
        static const GuestFunc *ic;
        RT_CALL_IC(c, lp(lp(alloc)), ic);
        blk = c->x[0];
        memset(GP(blk), 0, 8);
        const uint64_t top = blk + 0x100;
        memcpy(GP(blk + 8), &top, 8);
        memset(GP(blk + 0x10), 0, 8);
        uint64_t link = lp(cl + 0x50);
        if (!link)
            link = cl + 0x48;
        memcpy(GP(link), &blk, 8);
        memcpy(GP(cl + 0x50), &blk, 8);
        cb = lp(blk + 8);
        cl = lp(0x6039f88);
    }
    {
        const uint64_t top = cb + 0x100;
        memcpy(GP(blk + 8), &top, 8);
        const uint64_t cur = lp(cl + 0x50);
        memcpy(d + 0x50, &cur, 8);
        memcpy(d + 0x58, &cb, 8);
        memcpy(d + 0x60, GP(0x1d4e160), 8);
    }
    uint64_t mtx = lp(O + 8);
    if (ob[0xe0]) {           /* a billboard (mode 0 returns the matrix itself) */
        c->x[0] = fr;
        c->x[1] = mtx;
        c->x[2] = lp(CTX + 8);
        c->x[3] = ob[0xe0];
        RSZ(4, f_1b6a48(c));
        mtx = c->x[0];
    }
    float *k = GP(cb);
    const uint64_t z6 = g_rs_on > 0 ? v3k_icount() : 0;
    put_mat(k, GP(mtx));
    {   /* the offset snapped to whole pixels */
        const float s1 = ldfp(0x6039f5c), s0 = ldfp(0x6039f58);
        float v2[2];
        const float ox = ldfp(O + 0xac), oy = ldfp(O + 0xb0);
        if (ox != 0.0f || oy != 0.0f || ox != ox || oy != oy) {
            const float o[2] = { ox, oy };
            for (int i = 0; i < 2; i++) {
                float t = o[i] * s1;
                t = t + 0.5f;
                t = floorf(t);
                t = t * s0;
                t = t - o[i];
                v2[i] = t + k[12 + i];
            }
        } else {
            v2[0] = k[12];
            v2[1] = k[13];
        }
        for (int i = 0; i < 2; i++) {
            float t = v2[i] * s1;
            t = t + 0.5f;
            t = floorf(t);
            k[12 + i] = t * s0;
        }
    }
    for (int i = 0; i < 4; i++) {
        k[16 + i] = (float)ob[0xdc + i] / 255.0f;
        k[20 + i] = (float)ob[0xd8 + i] / 255.0f;
    }
    if (g_rs_on > 0) {
        g_rsz[6][0]++;
        g_rsz[6][1] += v3k_icount() - z6;
    }
    if (pal) {
        c->x[0] = pal;
        c->x[1] = D;
        c->x[2] = cb + 0x60;
        RSZ(5, f_1b5b10(c));
        d = GP(D);
        k = GP(cb);
    }
    const uint64_t pal2 = lp(O + 0xe8);
    if (pal2) {
        rt_st32(d + 0x128, 0x202);
        memcpy(d + 0x130, &pal2, 8);
        k[28] = ldfp(O + 0xf0);
        k[29] = ldfp(O + 0xf0);
    }
    {
        const float a = ldfp(O + 0x98), b = ldfp(O + 0x9c);
        if (a < b) {
            k[28] = a;
            k[29] = ldfp(O + 0x9c);
            const float e = ldfp(O + 0xa0), f = ldfp(O + 0xa4);
            k[30] = e < f ? e : f;
            k[31] = e > f ? e : f;
        }
    }
    d[0x1e9] = 0;
    {
        const uint64_t z = 0, a = lp(0x603a548), b = lp(O + 0xc0), e = lp(0x604dc38);
        memcpy(d + 0x18, &z, 8);
        memcpy(d + 0x20, &a, 8);
        memcpy(d + 0x8, &b, 8);
        memcpy(d + 0x10, &z, 8);
        memcpy(d + 0x28, &e, 8);
    }
    rt_st32(d + 0x210, rt_ld32(GP(O + 0xc8)) * 6u >> 2);
    rt_st32(d + 0x214, rt_ld32(GP(O + 0xcc)) * 6u >> 2);
    rt_st32(d + 0x218, 1);
    rt_st32(d + 0x21c, rt_ld32(d + 0x21c) | 1);
    const uint8_t sa8 = ob[0xa8];
    if (sa8) {
        d[0x206] = 1;
        rt_st16(d + 0x1fe, 2);
        rt_st16(d + 0x202, 2);
        d[0x1f9] = ob[0xaa];
        d[0x1fa] = ob[0xaa];
        d[0x1fb] = sa8;
    }
    const uint8_t sa9 = ob[0xa9];
    if (sa9 != 0xff) {
        d[0x206] = 1;
        d[0x1ff] = 3;
        d[0x203] = 3;
        d[0x1f9] = ob[0xaa];
        d[0x1fa] = ob[0xaa];
        d[0x1fb] = sa9;
    }
    if (entry) {
        memcpy(GP(entry), GP(0x1d4e3b8), 8);
    } else {
        c->x[0] = cmdlist;
        c->x[1] = D;
        f_1df70c(c);
    }
    c->sp = saved_sp;
}
/* ycRenderCmdList::DrawCall: 0x228 bytes of the list's current block (a new
 * block, or the next one already made, when it is full): a header, then the
 * draw call as is */
static uint64_t cmdlist_alloc(Ctx *c, uint64_t L)
{
    GM_BEGIN;
    uint64_t e, left = lp(L + 0x28);
    if (left >= 0x228) {
        e = lp(L + 0x20);
        const uint64_t nx = e + 0x228;
        memcpy(GP(L + 0x20), &nx, 8);
    } else {
        uint64_t cur = lp(L + 0x18), bsize = lp(L + 0x30), next = 0;
        if (cur)
            next = lp(cur + bsize - 8);
        if (cur && next) {
            e = next;
        } else {
            const uint64_t alloc = lp(L + 8);
            const uint64_t x0 = c->x[0], x1 = c->x[1];
            c->x[0] = alloc;
            c->x[1] = bsize;
            c->x[2] = 0x40;
            c->x[3] = 0;
            c->x[4] = 0;
            c->x[5] = 0;
            static const GuestFunc *ic;
            RT_CALL_IC(c, lp(lp(alloc)), ic);
            e = c->x[0];
            c->x[0] = x0;
            c->x[1] = x1;
            bsize = lp(L + 0x30);
            memset(GP(e + bsize - 8), 0, 8);
            cur = lp(L + 0x18);
        }
        if (!e || !cur) {
            if (!cur)
                memcpy(GP(L + 0x10), &e, 8);
        }
        if (cur) {
            const uint64_t at = lp(L + 0x20), z = 0;
            memcpy(GP(at), &z, 8);
            memcpy(GP(at + 8), &e, 8);
            memcpy(GP(cur + bsize - 8), &e, 8);
        }
        const uint64_t nx = e + 0x228;
        memcpy(GP(L + 0x18), &e, 8);
        memcpy(GP(L + 0x20), &nx, 8);
        left = lp(L + 0x38);
    }
    left -= 0x228;
    memcpy(GP(L + 0x28), &left, 8);
    return e;
}
static void cmdlist_draw_call(Ctx *c)
{
    GM_BEGIN;
    const uint64_t L = c->x[0], dc = c->x[1];
    const uint64_t e = cmdlist_alloc(c, L);
    memcpy(GP(e), GP(0x1d4e3b8), 8);
    copy_dc(GP(e + 8), GP(dc));
}

/* MINA_VERIFY_CUTTER: each sprite's draw call made by both, captured at
 * ycRenderCmdList::DrawCall (not drawn), compared (the struct but its constant
 * pointers, and the 0x100 bytes of constants), then the native's is drawn.
 * The constants are the next 0x100 bytes of the command list's memory, and
 * neither writes all of them: 0x68..0x6f and 0x80..0xff never, 0x70..0x77 only
 * with a second palette (O+0xe8) or a UV rect (O+0x98 < O+0x9c), 0x78..0x7f
 * only with the rect (the game's code: the stores to x22+112..124 at d5cf8 and
 * d5d18..d5d40). What is there is what an earlier frame left in that memory,
 * different for the two runs (each takes its own 0x100 bytes): so before each
 * run those bytes are filled with the same pattern, and all 0x100 compared
 * (a run that makes a new block of memory first: not filled, those bytes left
 * out). Before this, ~20% of sprites differed in 0x78..0x7f (constants byte
 * 0x7e): the leftovers, not the native. Whether each draws (the list it draws
 * to, 0: none) is compared too, and only a draw the native made is drawn: the
 * list was left from the last sprite, and a sprite that draws nothing drew a
 * zeroed draw call (the renderer then read through its null pointers: the
 * invalid reads of MINA_VERIFY_CUTTER runs). */
void f_1df70c_orig(Ctx *c);
static int cutter_capture;           /* 1, 2: the call that DrawCall records */
static uint8_t cutter_dc[2][0x220], cutter_k[2][0x100];
static uint64_t cutter_list[2];
/* MINA_VERIFY_TILE (TileLevelRenderObject::Render): the original's draw calls recorded, not added */
static int tile_capture, tile_cap_n;
static uint8_t tile_cap_dc[2][0x220], tile_cap_k[2][0x100];
static uint64_t tile_cap_list[2];
void nat__ZN15ycRenderCmdList8DrawCallEPK16ycRenderDrawCall(Ctx *c)
{
    THR_AUDIT(c);
    if (tile_capture) {
        if (tile_cap_n < 2) {
            const int k = tile_cap_n;
            memcpy(tile_cap_dc[k], G(c->x[1]), 0x220);
            uint64_t kp;
            memcpy(&kp, tile_cap_dc[k] + 0x58, 8);
            memcpy(tile_cap_k[k], G(kp), 0x100);
            tile_cap_list[k] = c->x[0];
        }
        tile_cap_n++;
        return;
    }
    if (cutter_capture) {
        const int k = cutter_capture - 1;
        memcpy(cutter_dc[k], G(c->x[1]), 0x220);
        uint64_t kp;
        memcpy(&kp, cutter_dc[k] + 0x58, 8);
        memcpy(cutter_k[k], G(kp), 0x100);
        cutter_list[k] = c->x[0];
        return;
    }
    cmdlist_draw_call(c);
}
/* the constants' 0x100 bytes the next sprite will take, filled with a pattern;
 * 0 when it will make a new block (as cutter_render decides) */
static int cutter_prefill(void)
{
    GM_BEGIN;
    const uint64_t cl = lp(0x6039f88), blk = lp(cl + 0x50);
    if (!blk)
        return 0;
    const uint64_t cb = lp(blk + 8);
    if (!(blk - cb + 0x80000 > 0xff))
        return 0;
    memset(GP(cb), 0xa5, 0x100);
    return 1;
}
void nat__ZN24ycCutterAnimRenderObject6RenderERKN14ycRenderObject9RenderCtxE(Ctx *c)
{
    THR_AUDIT(c);
    static int verify = -1;
    if (verify < 0)
        verify = getenv("MINA_VERIFY_CUTTER") != NULL;
    if (!verify) {
        cutter_render(c);
        return;
    }
    static uint32_t checked, bad, unfilled;
    cutter_direct = 0;
    Ctx save = *c;
    memset(cutter_dc, 0, sizeof cutter_dc);
    memset(cutter_list, 0, sizeof cutter_list);   /* (was left from the last sprite: one that draws
                                                   * nothing then drew a zeroed draw call) */
    const int pf0 = cutter_prefill();
    cutter_capture = 1;
    cutter_render(c);
    *c = save;
    const int pf1 = cutter_prefill();
    cutter_capture = 2;
    f_d589c_orig(c);
    cutter_capture = 0;
    checked++;
    uint8_t a[0x220], b[0x220];
    memcpy(a, cutter_dc[0], sizeof a);
    memcpy(b, cutter_dc[1], sizeof b);
    memset(a + 0x50, 0, 16);         /* the constants' block and address */
    memset(b + 0x50, 0, 16);
    if (!pf0 || !pf1) {                    /* not filled: the bytes neither writes left out */
        unfilled++;
        memset(cutter_k[0] + 0x68, 0, 0x98);
        memset(cutter_k[1] + 0x68, 0, 0x98);
    }
    if ((memcmp(a, b, sizeof a) || memcmp(cutter_k[0], cutter_k[1], 0x100) || cutter_list[0] != cutter_list[1]) &&
        bad++ < 10) {
        int i = 0;
        while (i < 0x220 && a[i] == b[i])
            i++;
        int j = 0;
        while (j < 0x100 && cutter_k[0][j] == cutter_k[1][j])
            j++;
        rt_log("[verify] cutter render differs: draw call byte %#x (%#x/%#x), constants byte %#x\n", i,
               i < 0x220 ? a[i] : 0, i < 0x220 ? b[i] : 0, j);
    }
    if ((checked & 0x3ff) == 0)
        rt_log("[verify] cutter render: %u checked, %u differ (%u with the constants not filled: 0x68..0xff "
               "left out)\n", checked, bad, unfilled);
    if (cutter_list[0]) {     /* the native's draw call, drawn (if it made one) */
        memcpy(G(save.sp - 0x2b0 + 0x40), cutter_dc[0], 0x220);
        c->x[0] = cutter_list[0];
        c->x[1] = save.sp - 0x2b0 + 0x40;
        const uint64_t sp = c->sp;
        c->sp = save.sp - 0x2b0;
        f_1df70c_orig(c);
        c->sp = sp;
    }
}

/* ---- CombatCore::UpdateCoreAttackData / UpdateCoreDefenseData ----------------------------------
 * A combat core's attack (C+0xd0) / defense (C+0xd8) shape data from the core
 * and its chain of parents (C+0x40, followed while a flag of C+0x210 says the
 * value comes from the parent), then the same for its children (C+0x58 list). */
static uint64_t core_root(uint8_t *gm_, uint64_t c, uint32_t bit)
{
    for (;;) {
        if (!(*(uint8_t *)GP(c + 0x210) & bit))
            return c;
        const uint64_t p = lp(c + 0x40);
        if (!p)
            return c;
        c = p;
    }
}
static void core_copy_floats(uint8_t *gm_, uint64_t C, uint32_t off, uint64_t sd, uint64_t d)
{
    stfp(d + 0x8, ldfp(sd + 0x14));
    sd = lp(C + off);
    stfp(lp(sd + 8) + 0xc, ldfp(sd + 0x18));
    sd = lp(C + off);
    stfp(lp(sd + 8), ldfp(sd + 0x20));
    sd = lp(C + off);
    stfp(lp(sd + 8) + 4, ldfp(sd + 0x24));
}
static void core_attack(uint8_t *gm_, uint64_t C)
{
    const uint64_t sd = lp(C + 0xd0);
    if (sd) {
        const uint64_t d = lp(sd + 8);
        memcpy(GP(d + 0x10), &sd, 8);
        memset(GP(d + 0x20), 0, 8);
        int on = 0;
        const uint64_t P = lp(C + 0x40);
        if ((*(uint8_t *)GP(C + 0x210) & 4) && P) {
            if (*(uint8_t *)GP(core_root(gm_, P, 4) + 0x255)) {
                uint8_t v;
                if (!(*(uint8_t *)GP(P + 0x210) & 4) || !lp(P + 0x40))
                    v = *(uint8_t *)GP(P + 0x256);
                else
                    v = *(uint8_t *)GP(core_root(gm_, lp(P + 0x40), 4) + 0x255);
                on = v != 0;
            }
        } else {
            on = *(uint8_t *)GP(C + 0x256) && *(uint8_t *)GP(C + 0x255);
        }
        if (on) {
            const uint64_t one = 1;
            memcpy(GP(d + 0x20), &one, 8);
        }
        const uint64_t team = rt_ld32(GP(core_root(gm_, C, 1) + 0x20c));
        memcpy(GP(d + 0x18), &team, 8);
        core_copy_floats(gm_, C, 0xd0, sd, d);
    }
    for (uint64_t n = lp(C + 0x58); n; n = lp(n + 0x18))
        core_attack(gm_, lp(n + 8));
}
static void core_defense(uint8_t *gm_, uint64_t C)
{
    const uint64_t sd = lp(C + 0xd8);
    if (sd) {
        const uint64_t d = lp(sd + 8);
        memcpy(GP(d + 0x10), &sd, 8);
        memset(GP(d + 0x20), 0, 8);
        if (*(uint8_t *)GP(core_root(gm_, C, 8) + 0x257)) {
            const uint64_t two = 2;
            memcpy(GP(d + 0x20), &two, 8);
        }
        const uint64_t team = rt_ld32(GP(core_root(gm_, C, 2) + 0x208));
        memcpy(GP(d + 0x18), &team, 8);
        core_copy_floats(gm_, C, 0xd8, sd, d);
    }
    for (uint64_t n = lp(C + 0x58); n; n = lp(n + 0x18))
        core_defense(gm_, lp(n + 8));
}
void nat__ZN10CombatCore20UpdateCoreAttackDataEv(Ctx *c)
{
    THR_AUDIT(c);
    GM_BEGIN;
    core_attack(gm_, c->x[0]);
}
void nat__ZN10CombatCore21UpdateCoreDefenseDataEv(Ctx *c)
{
    THR_AUDIT(c);
    GM_BEGIN;
    core_defense(gm_, c->x[0]);
}

/* ---- ShadowComponent::SetVisible ---------------------------------------------------------------
 * The shadow's render objects (+0x155: drawn) follow its visibility, the
 * blob (+0xdd), and the owner's sprite (S+0x80). */
void nat__ZN15ShadowComponent10SetVisibleEb(Ctx *c)
{
    THR_AUDIT(c);
    GM_BEGIN;
    const uint64_t S = c->x[0];
    const uint32_t vis = (uint32_t)c->x[1];
    uint8_t *s = GP(S);
    s[0xdc] = (uint8_t)vis;
    uint64_t x8 = lp(S + 0x68);
    if (x8)
        *(uint8_t *)GP(x8 + 0x155) = vis && !s[0xdd] ? *(uint8_t *)GP(lp(S + 0x80) + 0x155) != 0 : 0;
    x8 = lp(S + 0x70);
    int lit = 0;                      /* the light (S+0x88) follows the sprite */
    if (!vis) {
        *(uint8_t *)GP(x8 + 0x155) = 0;
        x8 = lp(S + 0x78);
        if (x8)
            *(uint8_t *)GP(x8 + 0x155) = 0;
        x8 = lp(S + 0x88);
        if (!x8)
            return;
    } else {
        const uint8_t blob = s[0xdd];
        *(uint8_t *)GP(x8 + 0x155) = blob;
        x8 = lp(S + 0x78);
        if (x8)
            *(uint8_t *)GP(x8 + 0x155) = blob != 0;
        x8 = lp(S + 0x88);
        if (!x8)
            return;
        lit = s[0xe5] != 0;
    }
    uint8_t w9 = 0;
    if (lit) {
        w9 = *(uint8_t *)GP(lp(S + 0x80) + 0x155);
        *(uint8_t *)GP(x8 + 0x90) = w9;
        w9 = w9 && *(uint8_t *)GP(x8 + 0x91) ? 1 : 0;
    } else {
        *(uint8_t *)GP(x8 + 0x90) = 0;
    }
    *(uint8_t *)GP(lp(x8 + 0x50) + 0x155) = w9;
    *(uint8_t *)GP(lp(x8 + 0x58) + 0x155) = w9;
    *(uint8_t *)GP(lp(lp(x8 + 0x60) + 0x120) + 0x155) = w9;
}

/* ---- ycPaletteTexture::SetOnDrawCall -----------------------------------------------------------
 * A palette's textures on a draw call (units at +0x108 and +0x118: the palette
 * and, for a palette group entry (P+0x30 >= 0, ycMaterials' table at
 * 0x60210c0), the group's), and 1/width of each into the constants. */
static uint64_t pal_group_tex(uint8_t *gm_, uint64_t tab, uint32_t idx)
{
    const uint64_t ent = tab + (uint64_t)idx * 64, t = lp(ent);
    if (t && *(uint8_t *)GP(ent + 0x3e))
        return lp((rt_ld32(GP(ent + 0x30)) & 0x80000000u) ? t + 0x18 : t + 0x20);
    return lp(ent + 8);
}
void nat__ZNK16ycPaletteTexture13SetOnDrawCallEP16ycRenderDrawCallPf(Ctx *c)
{
    THR_AUDIT(c);
    GM_BEGIN;
    const uint64_t P = c->x[0], D = c->x[1], out = c->x[2];
    uint64_t t = lp(P);
    if (t && *(uint8_t *)GP(P + 0x3e)) {
        const uint32_t w = rt_ld32(GP(P + 0x30));
        t = lp(!(w & 0x80000000u) && lp(0x60210c0) ? t + 0x20 : t + 0x18);
    } else {
        t = lp(P + 8);
    }
    if (!t)
        return;
    rt_st32(GP(D + 0x108), 0x200);
    memcpy(GP(D + 0x110), &t, 8);
    rt_st32(GP(D + 0x1bc), 0x80000100u);
    uint32_t w = rt_ld32(GP(P + 0x30));
    const uint64_t tab = lp(0x60210c0);
    uint64_t g = 0;
    if (!(w & 0x80000000u) && tab) {
        g = pal_group_tex(gm_, tab, w);
        rt_st32(GP(D + 0x118), 0x200);
        memcpy(GP(D + 0x120), &g, 8);
        rt_st32(GP(D + 0x1c0), 0x80000100u);
        w = rt_ld32(GP(P + 0x30));
    }
    stfp(out, 1.0f / (float)rt_ld32(GP(t + 8)));
    if ((w & 0x80000000u) || !tab)
        return;
    /* (the game looks the group's texture up again: the same entry, w read again, the table
     * and the entry not written in between: the draw call and the constants are elsewhere) */
    if (w != rt_ld32(GP(P + 0x30)) || !g)
        g = pal_group_tex(gm_, tab, w);
    stfp(out + 4, 1.0f / (float)rt_ld32(GP(g + 8)));
}

/* ---- AnimTile::UpdateLayerProps ----------------------------------------------------------------
 * An animated tile follows its layer (T+0x180 level, T+0x1ac layer, 0x1d8 bytes
 * each): its entity's position (the layer's offset snapped to whole pixels),
 * the layer's render pass, its visibility and visible rect, its palette. The
 * game's operations, in order. */
void f_56701c_orig(Ctx *c);
void f_1e10f4(Ctx *c);     /* ycRenderPass::Unregister */
void f_1e0f7c(Ctx *c);     /* ycRenderPass::Register */
void f_9a7b98(Ctx *c);     /* GameAnim::Update(float) */
void f_1b49d0(Ctx *c);     /* ycPaletteTexture::~ycPaletteTexture */
void nat__ZN8ycEntity21RefreshWorldTransformEb(Ctx *c);
static void anim_tile_layer_props(Ctx *c)
{
    GM_BEGIN;
    const uint64_t T = c->x[0];
    uint32_t li = rt_ld32(GP(T + 0x1ac));
    const uint64_t L = lp(lp(T + 0x180) + 0x40) + (uint64_t)li * 0x1d8;
    const float k0 = ldfp(0x6039f5c), k1 = ldfp(0x6039f58);
    float px[2];
    for (int i = 0; i < 2; i++) {
        float v = ldfp(L + 0x13c + 4 * i) * k0;
        v = v + 0.5f;
        v = floorf(v);
        v = v * k1;
        px[i] = ldfp(T + 0x1a0 + 4 * i) + v;
    }
    const float base = ldfp(T + 0x1a8);
    const float s4 = base + 0.0f;
    float z = base + ldfp(L + 0x144);
    z = z + hexf(0xbba3d70a);
    z = *(uint8_t *)GP(T + 0x1b7) ? s4 : z;
    z = *(uint8_t *)GP(T + 0x1bd) ? z : 0.0f;
    const uint64_t E = lp(T + 0x10);
    if (!(ldfp(E + 0xdc) == px[0]) || !(ldfp(E + 0xe0) == px[1]) || !(ldfp(E + 0xe4) == z)) {
        stfp(E + 0x9c, px[0]);
        stfp(E + 0xa0, px[1]);
        stfp(E + 0xa4, z);
        const uint64_t x1 = c->x[1];
        c->x[0] = E;
        g_rwt_tag = "AnimTileLayer props (native)";
        nat__ZN8ycEntity21RefreshWorldTransformEb(c);
        g_rwt_tag = NULL;
        c->x[1] = x1;
        li = rt_ld32(GP(T + 0x1ac));
    }
    /* the layer's render pass */
    if (!((int32_t)li < 0) && *(uint8_t *)GP(T + 0x1b9)) {
        const uint64_t pass = lp(lp(lp(T + 0x180) + 0x40) + (uint64_t)li * 0x1d8 + 0x68);
        const uint64_t ro = lp(T + 0x120), cur = lp(ro + 0xc0);
        if (pass != cur) {
            if (cur) {
                c->x[0] = cur;
                c->x[1] = ro + 0x58;
                f_1e10f4(c);
            }
            c->x[0] = pass;
            c->x[1] = ro + 0x58;
            f_1e0f7c(c);
            li = rt_ld32(GP(T + 0x1ac));
        }
    }
    uint64_t ro = lp(T + 0x120);
    {
        const uint64_t mask = lp(T + 0x198);
        const uint64_t lv = lp(lp(T + 0x180) + 0x40);
        const uint8_t layer_on = *(uint8_t *)GP(lv + (uint64_t)li * 0x1d8 + 0xb4);
        uint32_t w9;
        int hidden = 0;
        if (mask) {
            if (!layer_on || !*(uint8_t *)GP(T + 0x1b4))
                hidden = 1;
            else
                w9 = *(uint16_t *)GP(mask);
        } else {
            if (!layer_on)
                hidden = 1;
            else
                w9 = *(uint8_t *)GP(T + 0x1b4);
        }
        if (hidden) {
            *(uint8_t *)GP(ro + 0x155) = 0;
        } else {
            uint8_t vis = w9 != 0;
            *(uint8_t *)GP(ro + 0x155) = vis;
            if (*(uint8_t *)GP(T + 0x1b8) && vis) {
                const uint64_t le = lv + (uint64_t)li * 0x1d8;
                float s11 = ldfp(le + 0xc0), s10 = ldfp(le + 0xc4), s8 = ldfp(le + 0xc8), s9 = ldfp(le + 0xcc);
                if (!*(uint8_t *)GP(T + 0x1be)) {
                    float r[4];
                    memcpy(r, GP(le + 0x198), 16);
                    const uint64_t saved_sp = c->sp, fr = saved_sp - 0x80;
                    c->sp = fr;
                    c->x[0] = ro;
                    c->x[1] = 0;
                    c->x[8] = fr + 0x18;
                    static const GuestFunc *ic;
                    RT_CALL_IC(c, lp(lp(ro) + 0x90), ic);
                    c->sp = saved_sp;
                    vis = 0;
                    ro = lp(T + 0x120);
                    const float b0 = ldfp(fr + 0x18), b1 = ldfp(fr + 0x1c), b3 = ldfp(fr + 0x24), b4 = ldfp(fr + 0x28);
                    float d = r[0] - b0;
                    d = d > 0.0f ? d : -d;
                    const float e0 = r[2] + b3;
                    if (!(d > e0)) {
                        float d1 = r[1] - b1;
                        d1 = d1 > 0.0f ? d1 : -d1;
                        const float e1 = r[3] + b4;
                        vis = d1 <= e1;
                    }
                    *(uint8_t *)GP(ro + 0x155) = vis;
                    const float lo0 = r[0] - r[2];
                    s11 = s11 > lo0 ? s11 : lo0;
                    const float hi0 = r[2] + r[0];
                    s10 = s10 < hi0 ? s10 : hi0;
                    const float lo1 = r[1] - r[3];
                    s8 = s8 > lo1 ? s8 : lo1;
                    const float hi1 = r[3] + r[1];
                    s9 = s9 < hi1 ? s9 : hi1;
                }
                if (vis) {
                    const int both = ldfp(ro + 0xf8) > ldfp(ro + 0xfc) && s11 > s10;
                    const float a = both ? hexf(0xff7fffff) : s11, b = both ? hexf(0x7f7fffff) : s10;
                    stfp(ro + 0xf0, a);
                    stfp(ro + 0xf4, b);
                    stfp(ro + 0xf8, s8);
                    stfp(ro + 0xfc, s9);
                    if (a > b) {
                        if (s8 > s9)
                            memcpy(GP(ro + 0xf8), GP(0x1d4ec00), 8);
                        memcpy(GP(ro + 0xf0), GP(0x1d4ec00), 8);
                    }
                    c->x[0] = ro;
                    c->v[0] = vset_f32(0.0f);
                    f_9a7b98(c);
                    ro = lp(T + 0x120);
                    c->x[0] = ro;
                    static const GuestFunc *ic2;
                    RT_CALL_IC(c, lp(lp(ro) + 0x78), ic2);
                }
            }
        }
    }
    /* the layer's palette */
    if (!*(uint8_t *)GP(T + 0x1b6))
        return;
    uint64_t r8 = lp(T + 0x120), lv = lp(lp(T + 0x180) + 0x40);
    li = rt_ld32(GP(T + 0x1ac));
    const uint64_t pal = lp(lv + (uint64_t)li * 0x1d8 + 0x98);
    const uint64_t old = lp(r8 + 0x128);
    const uint8_t owned = *(uint8_t *)GP(r8 + 0x1c8);
    *(uint8_t *)GP(r8 + 0x1c8) = 0;
    memcpy(GP(r8 + 0x128), &pal, 8);
    if (owned && old) {
        const uint32_t refs = rt_ld32(GP(old + 0x34)) - 1;
        rt_st32(GP(old + 0x34), refs);
        if (!refs) {
            const uint64_t alloc = lp(0x6053520);
            c->x[0] = old;
            f_1b49d0(c);
            c->x[0] = alloc;
            c->x[1] = old;
            c->x[2] = 0;
            static const GuestFunc *ic3;
            RT_CALL_IC(c, lp(lp(alloc) + 8), ic3);
            r8 = lp(T + 0x120);
            lv = lp(lp(T + 0x180) + 0x40);
            li = rt_ld32(GP(T + 0x1ac));
        }
    }
    rt_st32(GP(r8 + 0x134), rt_ld32(GP(lv + (uint64_t)li * 0x1d8 + 0xb0)));
}
void nat__ZN8AnimTile16UpdateLayerPropsEv(Ctx *c)
{
    THR_AUDIT(c);
    anim_tile_layer_props(c);
}

/* ---- AnimTile::PostUpdate ---------------------------------------------------------------------
 * dt = ctx+8 scaled by the world's time scale (entity's world +0x68): an
 * optional virtual update, the layer props, the layer scroll speed, the
 * sprite's animation. */
void nat__ZN8AnimTile10PostUpdateEP20ycUpdateQueueContext(Ctx *c)
{
    THR_AUDIT(c);
    GM_BEGIN;
    const uint64_t T = c->x[0], Q = c->x[1];
    if (*(uint8_t *)GP(T + 0x1bb)) {
        const float dt = ldfp(Q + 8) * ldfp(lp(T + 0x10) + 0x68);
        c->x[0] = T;
        c->v[0] = vset_f32(dt);
        static const GuestFunc *ic;
        RT_CALL_IC(c, lp(lp(T) + 0xc0), ic);
    }
    const float s8 = ldfp(Q + 8), s9 = ldfp(lp(T + 0x10) + 0x68);
    c->x[0] = T;
    c->x[1] = Q;
    anim_tile_layer_props(c);
    if (*(uint8_t *)GP(T + 0x1b5)) {
        const float s0 = s8 * s9;
        const float now = ldfp(lp(lp(T + 0x10) + 0x50) + 0x1810), was = ldfp(T + 0x1b0);
        stfp(T + 0x1b0, now);
        float v = 0.0f;
        if (s0 != 0.0f)
            v = (now - was) / s0;
        stfp(lp(T + 0x120) + 0x178, v);
    }
    if (*(uint8_t *)GP(T + 0x1bc)) {
        const uint64_t ro = lp(T + 0x120);
        const float dt = ldfp(Q + 8) * ldfp(lp(ro + 0x10) + 0x68);
        c->x[0] = ro;
        c->v[0] = vset_f32(dt);
        f_9a7b98(c);
    }
}

/* ---- SessionManager::StartActiveSaveSlot -------------------------------------------------------
 * MINA_START_LEVEL (tests): the game, once its save slot starts, goes to that
 * level instead (the level index it was about to warp to, 0x1e48120) */
void f_a907dc_orig(Ctx *c);
int mina_start_level_index(void);
void nat__ZN14SessionManager19StartActiveSaveSlotEv(Ctx *c)
{
    THR_AUDIT(c);
    f_a907dc_orig(c);
    const int idx = mina_start_level_index();
    if (idx >= 0) {
        rt_log("[levels] the save slot starts in level %d (was %d)\n", idx, (int)(int32_t)rt_ld32(G(0x1e48120)));
        rt_st32(G(0x1e48120), (uint32_t)idx);
    }
}

/* ---- PhysicsManager::Overlap -------------------------------------------------------------------
 * Which physics objects and tile layers a set of query shapes (PhysicsQueryShape,
 * 40 bytes: mask, flags, shape) at pos overlaps; the listener (L) gets each hit.
 * The recompiled scan reloads its spilled locals for every slot of the 12 buckets
 * of 64-slot pools; here the occupied slots come from the free bitmap's zeros.
 * Pool slot (0x40): +0 half x/y, +8 offset x/y, +0x10 pos x/y/z, +0x20 owner,
 * +0x28/+0x30 masks, +0x3a flags, +0x3c z. Same memory reads and calls, in the
 * same order, as the game's code (callbacks may change what follows).
 * MINA_VERIFY_PHYS=1: each call runs the game's code, and the shapes this one
 * would test (its ycGeo::Intersects and TileLayerOverlap calls, made without
 * calling them) are compared with the game's calls. MINA_PHYS_STATS=1: counts. */
void f_1abdf4_orig(Ctx *c);     /* ycGeo::Intersects */
void f_7bdfe4_orig(Ctx *c);     /* TileLevelCollision::TileLayerOverlap */
void f_9748c0_orig(Ctx *c);     /* PhysicsManager::Overlap */

typedef struct { uint32_t a, b, c, d; } PhysRec;
static PhysRec phys_rec_buf[2][512];
static int phys_rec_n[2], phys_rec_on = -1;   /* [0]: the game's calls, [1]: this one's */
static uint32_t phys_q, phys_slots, phys_cand, phys_tn[3];
uint32_t g_phys_q_total;   /* Overlap and Sweep queries so far (MINA_PU_SLOW) */
static int phys_stats_on = -1;
static void phys_stats_tick(void)
{
    static int n;
    if (phys_stats_on < 0)
        phys_stats_on = getenv("MINA_PHYS_STATS") != NULL;
    if (!phys_stats_on || ++n < 300)
        return;
    rt_log("[phys] per fixed update: %.1f queries, %.0f slots scanned, %.1f shape tests; overlap tiles: %.0f entities, %.0f components, %.0f layers\n",
           phys_q / 300.0, phys_slots / 300.0, phys_cand / 300.0, phys_tn[0] / 300.0, phys_tn[1] / 300.0, phys_tn[2] / 300.0);
    memset(phys_tn, 0, sizeof phys_tn);
    n = 0;
    phys_q = phys_slots = phys_cand = 0;
}
static inline void phys_rec(int w, uint32_t a, uint32_t b, uint32_t c_, uint32_t d)
{
    if (phys_rec_n[w] < 512)
        phys_rec_buf[w][phys_rec_n[w]] = (PhysRec){a, b, c_, d};
    phys_rec_n[w]++;
}
void nat__ZN5ycGeo10IntersectsEjRK7ycShapeRK6ycVec3jS2_S5_j(Ctx *c)
{
    THR_AUDIT(c);
    if (phys_rec_on > 0)
        phys_rec(0, (uint32_t)c->x[1], (uint32_t)c->x[3], (uint32_t)c->x[4], (uint32_t)c->x[5]);
    f_1abdf4_orig(c);
}
static void tile_layer_overlap(Ctx *c, int dry);
static int tile_rec_on = -1, tile_rec_stop;
/* MINA_VERIFY_TILE=1: the tiles TileLayerOverlap hands to the callback, the
 * game's (from the callback, CheckOverlap) and this one's (without calling it) */
void f_7bb798_orig(Ctx *c);
void nat__ZN33PhysicsTileLevelCollisionCallback12CheckOverlapERKN26TileLevelCollisionCallback11CollideInfoEbRK6ycVec39ShapeTypePK7ycShape(Ctx *c)
{
    THR_AUDIT(c);
    if (tile_rec_on > 0 && !tile_rec_stop) {
        GM_BEGIN;
        const uint64_t ci = c->x[1];
        phys_rec(0, rt_ld32(GP(ci + 8)), rt_ld32(GP(ci + 0xc)), rt_ld32(GP(ci + 0x20)) & 0xffffff,
                 ((uint32_t)c->x[2] & 1) | (uint32_t)*(uint8_t *)GP(ci + 0x24) << 8);
    }
    f_7bb798_orig(c);
    if (tile_rec_on > 0 && ((uint32_t)c->x[0] & 1))
        tile_rec_stop = 1;
}
void nat__ZN18TileLevelCollision16TileLayerOverlapEPN26TileLevelCollisionCallback11CollideInfoERKNS_11CommonParamE9ShapeTypePK7ycShapeRK6ycVec3(Ctx *c)
{
    THR_AUDIT(c);
    if (phys_rec_on > 0) {
        GM_BEGIN;
        phys_rec(0, (uint32_t)c->x[0] | 0x80000000u, (uint32_t)c->x[4], rt_ld32(GP(c->x[1] + 0x18)), rt_ld32(GP(c->x[1] + 0x1c)));
        f_7bdfe4_orig(c);
        return;
    }
    if (tile_rec_on < 0)
        tile_rec_on = getenv("MINA_VERIFY_TILE") != NULL;
    if (tile_rec_on > 0) {
        static uint32_t calls, bad;
        Ctx save = *c;
        phys_rec_n[1] = 0;
        tile_layer_overlap(c, 1);
        *c = save;
        phys_rec_n[0] = 0;
        tile_rec_stop = 0;
        f_7bdfe4_orig(c);
        calls++;
        const int n0 = phys_rec_n[0], n1 = phys_rec_n[1];
        const int ok = (tile_rec_stop ? n1 >= n0 : n0 == n1) &&
                       !memcmp(phys_rec_buf[0], phys_rec_buf[1], sizeof(PhysRec) * (n0 < 512 ? n0 : 512));
        if (!ok && bad++ < 20) {
            rt_log("[verify] TileLayerOverlap differs (%u of %u): game %d tiles, mine %d%s\n", bad, calls, n0, n1,
                   tile_rec_stop ? " (stopped)" : "");
            for (int i = 0; i < 4 && (i < n0 || i < n1); i++) {
                const PhysRec *a = &phys_rec_buf[0][i], *b = &phys_rec_buf[1][i];
                rt_log("  %d: %08x %08x %08x %08x | %08x %08x %08x %08x\n", i, i < n0 ? a->a : 0, i < n0 ? a->b : 0,
                       i < n0 ? a->c : 0, i < n0 ? a->d : 0, i < n1 ? b->a : 0, i < n1 ? b->b : 0, i < n1 ? b->c : 0,
                       i < n1 ? b->d : 0);
            }
        }
        if ((calls & 0xfff) == 0)
            rt_log("[verify] TileLayerOverlap: %u calls checked, %u differ\n", calls, bad);
        return;
    }
    tile_layer_overlap(c, 0);
}

static inline uint64_t ld64g(uint8_t *gm_, uint64_t a) { return rt_ld64(GP(a)); }
#define L64(a) ld64g(gm_, (a))
#define L32(a) rt_ld32(GP(a))
#define L8(a) (*(uint8_t *)GP(a))
/* the game's lane ops: fcmgt + bsl/bit */
static inline float gt_sel(float a, float b, float t, float f) { return a > b ? t : f; }

/* aligned float loads (vldr) for the spawn tests: the records' floats are 4-byte aligned */
static inline float ldfa(const uint8_t *p) { return *(const float *)__builtin_assume_aligned(p, 4); }

/* ---- PhysicsManager::Overlap's grid (default; MINA_NO_OV_GRID=1: the scan) --------------------------------------
 * Overlap scans every live slot of the manager's pools (~1080 in the climb, a 64-byte line each) and
 * ~3 pass its y test. The grid keeps each live slot in the cells of a y axis its y interval covers
 * (Overlap's own expressions: t = [O+0x14] + [O+0xc], lo = t - [O+4], hi = [O+4] + t; the cells of
 * [min, max] of the two, a cell = (y - y0) * inv clamped to the axis and truncated: monotone), the
 * ones with a NaN or over more than OVG_MAXSPAN cells in a list tested always. A query takes the
 * slots of the cells its [s12, s11] covers (a slot passing !(s12 > hi) && !(lo > s11) has lo <= s11
 * and hi >= s12: the two hulls meet, so their cells do), in the scan's order, and runs the scan's
 * whole chain of tests and calls on each; a query bound NaN, or over more than 256 cells: the scan.
 * Kept true: the pools (manager, page count, each bucket's pool array and count, each pool's slots
 * and bitmap) compared at each query, all made again when they differ; the bitmaps compared word by
 * word at each query (a slot that came or went: put again); the slots' y fields written only by the
 * functions runtime/hooks.txt marks "storewatch" (MINA_SLOTWATCH's census), whose stores mark their
 * slot (ovg_note), put again at the next query. A listener called back from the scan may change
 * anything: after it, the rest of that word is the scan's own loop (its bits as read before, as the
 * scan holds them), then, when the pools are still the grid's, the grid again (synced) from the next
 * word; else the scan's loop to the end. A note marks a slot only when the store reaches its y fields
 * (+0x4, +0xc, +0x14); a slot put again with the same cells keeps its entries.
 * MINA_VERIFY_PHYS with the grid on compares the whole call with the game's; MINA_VERIFY_OV_GRID=1
 * also checks at each query every live slot's cells against its fields now (a write not noted:
 * "stale"), =2 also puts, in every 4th query, a NaN or an infinity in a live slot's y field or the
 * query's position and compares the grid's dry run with the scan's (then restores it); =3 also, in
 * the dry runs (the verifies'), goes on with the scan's loop after each slot found as after a
 * listener's call (the resumption checked from every place it is taken). */
uint32_t g_ovg_lo, g_ovg_span;
#define OVG_MAXP 128
#define OVG_NC 1024
#define OVG_MAXSPAN 32
#define OVG_ALWAYS OVG_NC         /* the always list's bucket */
#define OVG_DEADC INT32_MIN         /* c0 of a slot not in the grid */
#define OVG_ALW INT32_MAX           /* c0 = c1 of a slot on the always list */
#define OVG_CLAMP (1 << 29)
typedef struct { uint32_t pool, base, bmp, b, k; } OvgPool;
typedef struct { uint32_t ord, ver; } OvgEnt;
static struct {
    int built;
    uint32_t T, nw, np, nslots, per;        /* per: slots a pool (nw * 64) */
    OvgPool p[OVG_MAXP];
    uint64_t scnt[12], sarr[12];
    uint64_t *bits;
    int32_t *c0, *c1;   /* a slot's cells (unwrapped: bucket = cell & (OVG_NC - 1)) */
    uint32_t *ver, *stamp, *dl, *cand;
    uint32_t *sa;       /* each ordinal's slot address */
    uint8_t *spi;       /* each ordinal's pool (index of p) */
    uint32_t *sy;       /* each live slot's y fields (+0x4, +0xc, +0x14) as put: the guard's copy */
    uint32_t cw;        /* the guard's sweep: its bitmap word (pool * nw + word: ordinals cw * 64 + bit) */
    uint64_t swm;       /* that word's live slots not swept yet */
    uint8_t *dirty;
    uint32_t dn;
    OvgEnt *cell[OVG_NC + 1];
    uint32_t cn[OVG_NC + 1], ccap[OVG_NC + 1];
    uint32_t entries, live, qid;
    float inv;          /* 1 / the cells' height (a power of 2: a quarter of the queries' commonest height) */
    int qk;             /* that height's histogram bucket */
} ovg;
static volatile int ovg_lock;
static int ovg_on = -1, ovg_vf = -1;
static uint64_t ovg_q, ovg_lin_nan, ovg_lin_wide, ovg_lin_off, ovg_rebuilds, ovg_cands, ovg_resumes, ovg_puts;
static uint64_t ovg_stale, ovg_stale_q, ovg_stale_slots;
static uint64_t ovg_kept, ovg_ents, ovg_lsl, ovg_back;   /* puts with the same cells; entries gathered; slots the scan walked (grid builds) */
/* the guard (release builds too): every query, after the notes are put, OVG_SWEEP live slots in
 * turn (MINA_OV_GRID_SWEEP=n) have their y fields compared with the copy taken when they were put;
 * one that differs was written by something not noted: logged, the grid off for the session, that
 * query and every later one by the scan. MINA_OV_GRID_STALE_TEST=q: at query q, a write without a
 * note (+0x14 of the slot the sweep checks next, 64.0 added), undone once the sweep has seen it */
#define OVG_SWEEP 8
static int ovg_sweep = -1, ovg_dead;
static uint64_t ovg_stest, ovg_swept;
/* MINA_OV_GRID_AB: instructions of the grid's parts (sync, gather, the scan resumed, listeners) */
static int ovg_icon;
static uint64_t ovg_ic[2][4];
#define OVG_IC() (ovg_icon ? v3k_icount() : 0)
static inline void ovg_lk(void)
{
    while (__atomic_exchange_n(&ovg_lock, 1, __ATOMIC_ACQUIRE))
        ;
}
static inline void ovg_ul(void) { __atomic_store_n(&ovg_lock, 0, __ATOMIC_RELEASE); }
static uint32_t ovg_qh[24];     /* queries by height: [k] = 2^(k-8) <= h < 2^(k-7) (the report's) */
static uint32_t ovg_qhc[24];    /* the same, all along (halved now and then) */
/* the commonest query height's bucket (-1: none yet) */
static int ovg_qmode(void)
{
    int m = -1;
    for (int k = 0; k < 24; k++)
        if (ovg_qhc[k] && (m < 0 || ovg_qhc[k] > ovg_qhc[m]))
            m = k;
    return m;
}
/* the cell of y: floor(y * inv), clamped (monotone in y; y not NaN) */
static inline int ovg_cellf(float y)
{
    const float f = y * ovg.inv;
    if (!(f > (float)-OVG_CLAMP))
        return -OVG_CLAMP;
    if (f >= (float)OVG_CLAMP)
        return OVG_CLAMP;
    int i = (int)f;
    if ((float)i > f)
        i--;
    return i;
}
/* a live slot's cells (c0 = c1 = OVG_ALWAYS: the list tested always) */
static inline void ovg_cells(uint8_t *gm_, uint32_t ord, int *a, int *b)
{
    const uint32_t O = ovg.sa[ord];
    const float hh = ldfa(gm_ + (uint32_t)(O + 0x4)), t = ldfa(gm_ + (uint32_t)(O + 0x14)) + ldfa(gm_ + (uint32_t)(O + 0xc));
    const float lo = t - hh, hi = hh + t;
    if (lo != lo || hi != hi) {
        *a = *b = OVG_ALW;
        return;
    }
    const int x = ovg_cellf(lo < hi ? lo : hi), y = ovg_cellf(lo < hi ? hi : lo);
    if (y - x > OVG_MAXSPAN)
        *a = *b = OVG_ALW;
    else
        *a = x, *b = y;
}
static inline int ovg_live(uint32_t ord)
{
    const uint32_t pi = ovg.spi[ord], r = ord - pi * ovg.per;
    return !((ovg.bits[pi * ovg.nw + (r >> 6)] >> (r & 63)) & 1);
}
static void ovg_add(int k, uint32_t ord)
{
    if (ovg.cn[k] == ovg.ccap[k]) {
        const uint32_t nc = ovg.ccap[k] ? ovg.ccap[k] * 2 : 16;
        OvgEnt *ne = realloc(ovg.cell[k], nc * sizeof *ne);
        if (!ne)
            abort();
        ovg.cell[k] = ne;
        ovg.ccap[k] = nc;
    }
    ovg.cell[k][ovg.cn[k]++] = (OvgEnt){ ord, ovg.ver[ord] };
    ovg.entries++;
}
/* a slot into the buckets of its cells a..b (or the always list) */
static void ovg_addc(int a, int b, uint32_t ord)
{
    if (a == OVG_ALW) {
        ovg_add(OVG_ALWAYS, ord);
        return;
    }
    for (int k = a; k <= b; k++)
        ovg_add(k & (OVG_NC - 1), ord);
}
static inline uint32_t ovg_slot(uint32_t ord) { return ovg.sa[ord]; }
static inline void ovg_snap(uint8_t *gm_, uint32_t ord)
{
    const uint32_t O = ovg_slot(ord);
    uint32_t *y = ovg.sy + 3 * ord;
    memcpy(&y[0], gm_ + (uint32_t)(O + 0x4), 4);
    memcpy(&y[1], gm_ + (uint32_t)(O + 0xc), 4);
    memcpy(&y[2], gm_ + (uint32_t)(O + 0x14), 4);
}
static void ovg_put(uint8_t *gm_, uint32_t ord)
{
    if (ovg.c0[ord] != OVG_DEADC && ovg_live(ord)) {
        int a, b;
        ovg_cells(gm_, ord, &a, &b);
        if (a == ovg.c0[ord] && b == ovg.c1[ord]) {
            ovg_kept++;     /* (the same cells: its entries still true) */
            ovg_snap(gm_, ord);
            return;
        }
    }
    ovg_puts++;
    ovg.ver[ord]++;
    if (ovg.c0[ord] != OVG_DEADC)
        ovg.live--;
    ovg.c0[ord] = ovg.c1[ord] = OVG_DEADC;
    if (!ovg_live(ord))
        return;
    int a, b;
    ovg_cells(gm_, ord, &a, &b);
    ovg.c0[ord] = a;
    ovg.c1[ord] = b;
    ovg_snap(gm_, ord);
    ovg.live++;
    ovg_addc(a, b, ord);
}
/* the cells' lists again from c0/c1 (stale entries out) */
static void ovg_compact(void)
{
    for (int k = 0; k <= OVG_NC; k++)
        ovg.cn[k] = 0;
    ovg.entries = 0;
    for (uint32_t o = 0; o < ovg.nslots; o++)
        if (ovg.c0[o] != OVG_DEADC)
            ovg_addc(ovg.c0[o], ovg.c1[o], o);
}
static void ovg_free(void)
{
    free(ovg.bits);
    free(ovg.c0);
    free(ovg.c1);
    free(ovg.ver);
    free(ovg.stamp);
    free(ovg.dl);
    free(ovg.cand);
    free(ovg.dirty);
    free(ovg.sy);
    free(ovg.sa);
    free(ovg.spi);
    ovg.sy = NULL;
    ovg.sa = NULL;
    ovg.spi = NULL;
    ovg.bits = NULL;
    ovg.c0 = ovg.c1 = NULL;
    ovg.ver = ovg.stamp = ovg.dl = ovg.cand = NULL;
    ovg.dirty = NULL;
    ovg.built = 0;
}
/* the pools as the scan walks them: 1 when they are what the grid holds */
static int ovg_same(uint8_t *gm_, uint64_t T, uint32_t nw)
{
    if (!ovg.built || (uint32_t)T != ovg.T || nw != ovg.nw)
        return 0;
    uint32_t i = 0;
    for (uint32_t b = 0; b < 12; b++) {
        const uint64_t bk = T + (uint64_t)b * 32;
        const uint64_t cnt = L64(bk + 0x168), arr = L64(bk + 0x160);
        if (cnt != ovg.scnt[b] || arr != ovg.sarr[b])
            return 0;
        if (!cnt)
            continue;
        const uint64_t end = (uint32_t)(arr + cnt * 8);
        for (uint64_t pp = (uint32_t)arr; pp != end; pp = (uint32_t)(pp + 8), i++) {
            const uint64_t pool = L64(pp);
            if (i >= ovg.np || ovg.p[i].pool != (uint32_t)pool || ovg.p[i].base != (uint32_t)L64(pool + 0x20) ||
                ovg.p[i].bmp != (uint32_t)L64(pool))
                return 0;
        }
    }
    return i == ovg.np;
}
static int ovg_build(uint8_t *gm_, uint64_t T, uint32_t nw)
{
    ovg_lk();
    g_ovg_span = 0;
    ovg_free();
    ovg_rebuilds++;
    uint32_t np = 0;
    for (uint32_t b = 0; b < 12; b++) {
        const uint64_t bk = T + (uint64_t)b * 32;
        const uint64_t cnt = L64(bk + 0x168), arr = L64(bk + 0x160);
        ovg.scnt[b] = cnt;
        ovg.sarr[b] = arr;
        if (!cnt)
            continue;
        if (cnt > OVG_MAXP) {
            ovg_ul();
            return 0;
        }
        const uint64_t end = (uint32_t)(arr + cnt * 8);
        uint32_t k = 0;
        for (uint64_t pp = (uint32_t)arr; pp != end; pp = (uint32_t)(pp + 8), k++) {
            if (np == OVG_MAXP) {
                ovg_ul();
                return 0;
            }
            const uint64_t pool = L64(pp);
            ovg.p[np++] = (OvgPool){ (uint32_t)pool, (uint32_t)L64(pool + 0x20), (uint32_t)L64(pool), b, k };
        }
    }
    ovg.T = (uint32_t)T;
    ovg.nw = nw;
    ovg.np = np;
    ovg.per = nw * 64;
    ovg.nslots = np * nw * 64;
    const uint32_t ns = ovg.nslots ? ovg.nslots : 1;
    ovg.bits = malloc(sizeof(uint64_t) * (np * nw + 1));
    ovg.c0 = malloc(4 * ns);
    ovg.c1 = malloc(4 * ns);
    ovg.ver = calloc(ns, 4);
    ovg.stamp = calloc(ns, 4);
    ovg.dl = malloc(4 * ns);
    ovg.cand = malloc(4 * ns);
    ovg.dirty = calloc(ns, 1);
    ovg.sy = malloc(12 * ns);
    ovg.sa = malloc(4 * ns);
    ovg.spi = malloc(ns);
    ovg.cw = 0;
    ovg.swm = 0;
    if (!ovg.sa || !ovg.spi || !ovg.bits || !ovg.c0 || !ovg.c1 || !ovg.ver || !ovg.stamp || !ovg.dl || !ovg.cand || !ovg.dirty || !ovg.sy) {
        ovg_free();
        ovg_ul();
        return 0;
    }
    ovg.dn = 0;
    ovg.qid = 0;
    for (uint32_t i = 0, o = 0; i < np; i++)
        for (uint32_t r = 0; r < ovg.per; r++, o++) {
            ovg.sa[o] = ovg.p[i].base + r * 64;
            ovg.spi[o] = (uint8_t)i;
        }
    uint32_t lo = ~0u, hi = 0;
    for (uint32_t i = 0; i < np; i++) {
        for (uint32_t w = 0; w < nw; w++)
            ovg.bits[i * nw + w] = L64(ovg.p[i].bmp + (uint64_t)w * 8);
        if (ovg.p[i].base < lo)
            lo = ovg.p[i].base;
        if (ovg.p[i].base + nw * 0x1000 > hi)
            hi = ovg.p[i].base + nw * 0x1000;
    }
    /* the cells: a quarter of the queries' commonest height (1 before any query) */
    ovg.qk = ovg_qmode();
    ovg.inv = ovg.qk < 0 ? 1.0f : ldexpf(1.0f, 10 - ovg.qk);
    for (uint32_t o = 0; o < ovg.nslots; o++)
        ovg.c0[o] = ovg.c1[o] = OVG_DEADC;
    for (int k = 0; k <= OVG_NC; k++)
        ovg.cn[k] = 0;
    ovg.entries = ovg.live = 0;
    for (uint32_t o = 0; o < ovg.nslots; o++)
        if (ovg_live(o)) {
            int a, b;
            ovg_cells(gm_, o, &a, &b);
            ovg.c0[o] = a;
            ovg.c1[o] = b;
            ovg_snap(gm_, o);
            ovg.live++;
            ovg_addc(a, b, o);
        }
    ovg.built = 1;
    g_ovg_lo = lo;
    g_ovg_span = hi > lo ? hi - lo : 0;
    ovg_ul();
    return 1;
}
/* a store into [a, a + n) by a "storewatch" function (recomp.h's ovg_note): its slots marked */
void ovg_note_slow(uint32_t a, uint32_t n)
{
    ovg_lk();
    if (ovg.built) {
        const uint32_t len = ovg.nw * 0x1000;
        for (uint32_t i = 0; i < ovg.np; i++) {
            const uint32_t base = ovg.p[i].base;
            if (a + n <= base || a >= base + len)
                continue;
            const uint32_t s = ((a < base ? base : a) - base) >> 6;
            const uint32_t e = ((a + n > base + len ? base + len : a + n) - 1 - base) >> 6;
            for (uint32_t k = s; k <= e; k++) {
                const uint32_t o = i * ovg.per + k, so = base + k * 64;
                const uint32_t x0 = a < so ? 0 : a - so, x1 = a + n >= so + 64 ? 64 : a + n - so;
                const uint64_t m = (x1 - x0 == 64 ? ~0ull : ((1ull << (x1 - x0)) - 1) << x0);
                if (!(m & 0xf0f0f0ull))     /* (not the y fields: no cell changes) */
                    continue;
                if (!ovg.dirty[o]) {
                    ovg.dirty[o] = 1;
                    ovg.dl[ovg.dn++] = o;
                }
            }
        }
    }
    ovg_ul();
}
/* before a query: the grid made true (0: no grid, the scan) */
static int ovg_sync(uint8_t *gm_, uint64_t T, int guard)
{
    const uint32_t nw = L32(T + 0x2e4);
    if (!nw || ovg_dead)
        return 0;
    if (guard && ovg.built && (ovg_q & 4095) == 0) {
        const int m = ovg_qmode();
        if (m >= 0 && (ovg.qk < 0 || m - ovg.qk >= 2 || ovg.qk - m >= 2))
            ovg.built = 0;      /* (the cells again, sized for the queries now) */
    }
    if (!ovg_same(gm_, T, nw) && !ovg_build(gm_, T, nw))
        return 0;
    ovg_lk();
    for (uint32_t i = 0; i < ovg.np; i++)
        for (uint32_t w = 0; w < nw; w++) {
            const uint64_t cur = L64(ovg.p[i].bmp + (uint64_t)w * 8);
            uint64_t d = cur ^ ovg.bits[i * nw + w];
            if (!d)
                continue;
            ovg.bits[i * nw + w] = cur;
            while (d) {
                const uint32_t j = __builtin_ctzll(d);
                d &= d - 1;
                ovg_put(gm_, i * ovg.per + w * 64 + j);
            }
        }
    for (uint32_t k = 0; k < ovg.dn; k++) {
        const uint32_t o = ovg.dl[k];
        ovg.dirty[o] = 0;
        ovg_put(gm_, o);
    }
    ovg.dn = 0;
    if (ovg.entries > 4 * ovg.live + 8192)
        ovg_compact();
    /* the guard: OVG_SWEEP live slots' y fields against their copies */
    const uint64_t si0 = OVG_IC();
    uint32_t tO = 0, tv = 0;
    if (!guard) {
        ovg_ul();
        return 1;
    }
    if (ovg_stest && ovg_q >= ovg_stest && ovg.nslots) {
        /* (the test: a write not noted into the next live slot the sweep reaches) */
        const uint32_t nwt = ovg.np * ovg.nw;
        uint32_t o = ovg.swm ? ovg.cw * 64 + __builtin_ctzll(ovg.swm) : (ovg.cw + 1 >= nwt ? 0 : ovg.cw + 1) * 64;
        for (uint32_t i = 0; i < ovg.nslots; i++, o = o + 1 == ovg.nslots ? 0 : o + 1)
            if (ovg.c0[o] != OVG_DEADC && !ovg.dirty[o]) {
                tO = ovg_slot(o);
                tv = rt_ld32(GP(tO + 0x14));
                float fv;
                memcpy(&fv, &tv, 4);
                fv += 64.0f;
                uint32_t nv;
                memcpy(&nv, &fv, 4);
                rt_st32(GP(tO + 0x14), nv);
                rt_log("[phys] grid guard test: +0x14 of slot %#x written without a note (query %llu)\n", tO,
                       (unsigned long long)ovg_q);
                break;
            }
        ovg_stest = 0;
    }
    uint32_t n = 0;
    for (uint32_t words = 0, nwt = ovg.np * ovg.nw; n < (uint32_t)ovg_sweep && nwt;) {
        if (!ovg.swm) {
            if (++words > nwt)
                break;
            ovg.cw = ovg.cw + 1 >= nwt ? 0 : ovg.cw + 1;
            ovg.swm = ~ovg.bits[ovg.cw];
            continue;
        }
        const uint32_t o = ovg.cw * 64 + __builtin_ctzll(ovg.swm);
        ovg.swm &= ovg.swm - 1;
        if (ovg.dirty[o] || ovg.c0[o] == OVG_DEADC)     /* (a note to put; dead since the word was taken) */
            continue;
        n++;
        const uint32_t O = ovg_slot(o), *y = ovg.sy + 3 * o;
        uint32_t v[3];
        memcpy(&v[0], gm_ + (uint32_t)(O + 0x4), 4);
        memcpy(&v[1], gm_ + (uint32_t)(O + 0xc), 4);
        memcpy(&v[2], gm_ + (uint32_t)(O + 0x14), 4);
        if (v[0] != y[0] || v[1] != y[1] || v[2] != y[2]) {
            const int f = v[0] != y[0] ? 0 : v[1] != y[1] ? 1 : 2;
            const uint32_t own = (uint32_t)rt_ld64(GP(O + 0x20));
            rt_log("[phys] grid stale: slot %#x field +%#x (%08x put, %08x now; owner %#x, its vtable %#x), writer unknown "
                   "-> the scan for the rest of the session (query %llu)\n", O, f == 0 ? 0x4 : f == 1 ? 0xc : 0x14, y[f], v[f],
                   own, own ? (uint32_t)rt_ld64(GP(own)) : 0, (unsigned long long)ovg_q);
            ovg_dead = 1;
            g_ovg_span = 0;
            break;
        }
    }
    ovg_swept += n;
    if (tO)     /* (the test's write undone: the game goes on as it would have) */
        rt_st32(GP(tO + 0x14), tv);
    if (ovg_icon)
        ovg_ic[0][1] += v3k_icount() - si0;
    ovg_ul();
    return !ovg_dead;
}
/* MINA_VERIFY_OV_GRID: every slot's cells against its fields and bit now */
static void ovg_check(uint8_t *gm_)
{
    uint32_t bad = 0;
    for (uint32_t o = 0; o < ovg.nslots; o++) {
        if (!ovg_live(o)) {
            if (ovg.c0[o] != OVG_DEADC)
                bad++;
            continue;
        }
        int a, b;
        ovg_cells(gm_, o, &a, &b);
        ovg_stale_slots++;
        if (a != ovg.c0[o] || b != ovg.c1[o]) {
            if (ovg_stale++ < 10) {
                const uint32_t O = ovg.sa[o];
                const uint32_t own = (uint32_t)rt_ld64(GP(O + 0x20));
                rt_log("[verify] Overlap grid: slot %#x stale: cells %d..%d held, %d..%d now (+4 %08x +c %08x +14 %08x; "
                       "owner %#x, its vtable %#x; query %llu)\n", O, ovg.c0[o], ovg.c1[o], a, b, rt_ld32(GP(O + 4)),
                       rt_ld32(GP(O + 0xc)), rt_ld32(GP(O + 0x14)), own, own ? (uint32_t)rt_ld64(GP(own)) : 0,
                       (unsigned long long)ovg_q);
            }
            bad++;
        }
    }
    if (bad)
        ovg_stale_q++;
}
/* the candidates of [s12, s11] in the scan's order: their number; -1: the scan */
static int ovg_gather(float s12, float s11)
{
    if (s12 != s12 || s11 != s11) {
        ovg_lin_nan++;
        return -1;
    }
    {
        const float h = s11 > s12 ? s11 - s12 : s12 - s11;
        uint32_t hb;
        memcpy(&hb, &h, 4);
        const int e = (int)((hb >> 23) & 0xff) - 127 + 8, k = e < 0 ? 0 : e > 23 ? 23 : e;
        ovg_qh[k]++;
        if (++ovg_qhc[k] >= 1u << 20)
            for (int j = 0; j < 24; j++)
                ovg_qhc[j] >>= 1;
    }
    const int a = ovg_cellf(s12 < s11 ? s12 : s11), b = ovg_cellf(s12 < s11 ? s11 : s12);
    if (b - a > 256) {
        ovg_lin_wide++;
        return -1;
    }
    if (++ovg.qid == 0) {
        memset(ovg.stamp, 0, 4 * ovg.nslots);
        ovg.qid = 1;
    }
    uint32_t n = 0;
    for (int kk = a;; kk = kk == b ? OVG_ALW : kk + 1) {
        const int k = kk == OVG_ALW ? OVG_ALWAYS : kk & (OVG_NC - 1);
        const OvgEnt *e = ovg.cell[k];
        ovg_ents += ovg.cn[k];
        for (uint32_t i = 0, m = ovg.cn[k]; i < m; i++)
            if (e[i].ver == ovg.ver[e[i].ord] && ovg.stamp[e[i].ord] != ovg.qid) {
                ovg.stamp[e[i].ord] = ovg.qid;
                ovg.cand[n++] = e[i].ord;
            }
        if (kk == OVG_ALW)
            break;
    }
    /* the scan's order: insertion sort (a few) */
    uint32_t *c = ovg.cand;
    for (uint32_t i = 1; i < n; i++) {
        const uint32_t x = c[i];
        uint32_t j = i;
        while (j && c[j - 1] > x) {
            c[j] = c[j - 1];
            j--;
        }
        c[j] = x;
    }
    ovg_cands += n;
    return (int)n;
}

static void phys_verify(Ctx *c, void (*nat)(Ctx *, int), void (*orig)(Ctx *), const char *name, int kreg);
static int phys_ic_on;
static uint64_t phys_ic_mid;   /* MINA_PHYS_IC: the counter where the dry Overlap's pool scan ended */
static void phys_ic(Ctx *c, void (*nat)(Ctx *, int), void (*nat0)(Ctx *, int), int w);
static void phys_overlap_v0(Ctx *c, int dry);
static void phys_sweep_v0(Ctx *c, int dry);
/* v = 1: the slot filters in the order that rejects soonest (the climb: of ~1080 live slots a
 * query, ~400 pass the mask, ~380 the owner and z, ~350 x, ~3 y): mask, y, x, then owner and z.
 * They only read memory, so the order changes which reads are made, not what is found or called.
 * v = 0: the previous order (mask, owner, z, x, y), kept for MINA_PHYS_IC's comparison.
 * v & 2 (MINA_OV_PLD=1): the slots' lines prefetched ahead in the scan (pld of the 2nd and 3rd live
 * slots after the current one, and of a half's first slots when it starts): hints only, no value
 * read or written differs */
static inline __attribute__((always_inline)) void phys_overlap_v(Ctx *c, int dry, const int v)
{
    GM_BEGIN;
    const uint64_t T = c->x[0], S = c->x[2], L = c->x[4];
    const uint32_t n = (uint32_t)c->x[1], kind = (uint32_t)c->x[5];
    const uint32_t z = (uint32_t)c->x[3];
    const float px = c->v[0].f[0], py = c->v[1].f[0], pz = c->v[2].f[0];
    const uint64_t saved_sp = c->sp, saved_fp = c->x[29];
    const uint64_t F = saved_sp - 0x190;
    stfp(F + 0xc0, px);
    stfp(F + 0xc4, py);
    stfp(F + 0xc8, pz);
    uint64_t ret = 0;
    if (n == 0)
        goto done;
    if (!dry)
        phys_q++, g_phys_q_total++;
    /* the shapes' bounds (the game's registers: types it has no case for reuse
       the previous shape's box, the first one the caller's v6/v7) */
    float h6[2] = {c->v[6].f[0], c->v[6].f[1]}, c7[2] = {c->v[7].f[0], c->v[7].f[1]};
    float ac[2] = {0.0f, 0.0f}, ah[2];
    {
        float m = hexf(0xfe7fffffu);
        ah[0] = ah[1] = m;
    }
    uint64_t mask = 0;
    const uint64_t cfg = L + 0x28dc;
    for (uint32_t i = 0; i < n; i++) {
        const uint64_t e = S + (uint64_t)i * 40;
        const uint64_t m = L64(e);
        const uint64_t sh = L64(e + 0x10);
        const uint32_t ty = L32(sh) - 1;
        if (ty <= 8) {
            const uint64_t d = L64(sh + 8);
            if (ty == 0 || ty == 8) {
                float mn[2], mx[2], v7[2];
                for (int k = 0; k < 2; k++) {
                    const float a = ldfp(d + 4 * k);
                    if (ty == 0) {
                        const float q = a + ldfp(d + 0xc + 4 * k);
                        mn[k] = gt_sel(q, a, a, q);
                        mx[k] = a;
                        v7[k] = q;
                    } else {
                        const float b = ldfp(d + 0x18 + 4 * k), mm = ldfp(d + 0xc + 4 * k);
                        float lo = gt_sel(b, a, a, b);
                        mx[k] = gt_sel(a, b, a, b);
                        mn[k] = gt_sel(lo, mm, mm, lo);
                        v7[k] = mm;
                    }
                    const float x6 = mx[k] + 0.0f;
                    const float hi = gt_sel(v7[k], x6, v7[k], x6);
                    h6[k] = (hi - mn[k]) * 0.5f;
                    c7[k] = mn[k] + h6[k];
                }
            } else if (ty == 3) {
                c7[0] = ldfp(d);
                c7[1] = ldfp(d + 4);
                h6[0] = ldfp(d + 0xc);
                h6[1] = ldfp(d + 0x10);
            } else if (ty == 7) {
                c7[0] = ldfp(d);
                c7[1] = ldfp(d + 4);
                h6[0] = h6[1] = ldfp(d + 0xc);
            }
        }
        mask |= m;
        for (int k = 0; k < 2; k++) {
            const float lo = ac[k] - ah[k], hi = ac[k] + ah[k];
            float nlo = c7[k] - h6[k];
            nlo = gt_sel(nlo, lo, lo, nlo);
            float nhi = c7[k] + h6[k];
            nhi = gt_sel(nhi, hi, nhi, hi);
            ah[k] = (nhi - nlo) * 0.5f;
            ac[k] = nlo + ah[k];
        }
    }
    if (!mask)
        goto done;
    const uint32_t zz = L8(cfg + 0xd) ? z : 0;
    const uint64_t ign = L64(L + 0x60);
    const uint32_t moff = kind == 0 ? 0x30 : 0x28, coff = kind == 0 ? 0x10 : 0x8;
    const uint32_t mlo = (uint32_t)mask, mhi = (uint32_t)(mask >> 32);
    const int stats_on = !dry && phys_stats_on > 0;
    const float cx = ac[0] + px, cy = ac[1] + py;
    const float hx = ah[0] + hexf(0x3f4ccccdu), hy = ah[1] + hexf(0x3f4ccccdu);
    const float s9 = cx - hx, s10 = hx + cx, s11 = hy + cy, s12 = cy - hy;
    c->sp = F;
    c->x[29] = F + 0x180;
    int ovg_called = 0, rs = 0, nc = -1;
    uint32_t rb = 0, rk = 0, rw = 0, rj = 0, rpi = 0, gfrom = 0;
    uint64_t rbits = 0;
    if (v & 4) {
        /* the grid (MINA_OV_GRID): its candidates through the scan's chain; after a listener's
         * call back, the scan's own loop from the next slot */
        ovg_q++;
        const uint64_t gi0 = OVG_IC();
        const int sy = ovg_sync(gm_, T, 1);
        const uint64_t gi1 = OVG_IC();
        nc = sy ? ovg_gather(s12, s11) : (ovg_lin_off++, -1);
        if (ovg_icon) {
            ovg_ic[1][0] += gi1 - gi0;
            ovg_ic[1][1] += v3k_icount() - gi1;
        }
        if (nc >= 0) {
            if (ovg_vf > 0)
                ovg_check(gm_);
ovg_again:
            for (int ci = 0; ci < nc; ci++) {
                const uint32_t ord = ovg.cand[ci], pi = ovg.spi[ord], r = ord - pi * ovg.per;
                if (ord < gfrom)
                    continue;
                const uint32_t w = r >> 6, j64 = r & 63, j = j64 & 31;
                const uint32_t ob = (uint32_t)(ovg.p[pi].base + w * 0x1000 + (j64 >> 5) * 0x800);
                const uint8_t *mb = gm_ + (uint32_t)(ob + moff);
                        const uint8_t *mp = mb + (j << 6);
                        if (!((rt_ld32(mp) & mlo) | (rt_ld32(mp + 4) & mhi)))
                            continue;
                        const uint64_t O = (uint32_t)(ob + (j << 6));
#define OV_OWNZ                                                                                   \
                        if (L64(O + 0x20) == ign)                                                 \
                            continue;                                                             \
                        if (zz) {                                                                 \
                            uint32_t dz = zz - L32(O + 0x3c);                                     \
                            if ((int32_t)dz < 0)                                                  \
                                dz = -dz;                                                         \
                            if (dz >= 2 && !(L8(O + 0x3a) & 0x80) && L8(cfg + 0xd))               \
                                continue;                                                         \
                        }
#define OV_X                                                                                      \
                        {                                                                         \
                            const float t = ldfa(gm_ + (uint32_t)(O + 0x10)) + ldfa(gm_ + (uint32_t)(O + 0x8)), hw = ldfa(gm_ + (uint32_t)(O));         \
                            const float lo = t - hw, hi = hw + t;                                 \
                            if (s9 > hi || lo > s10)                                              \
                                continue;                                                         \
                        }
#define OV_Y                                                                                      \
                        {                                                                         \
                            const float hh = ldfa(gm_ + (uint32_t)(O + 0x4)), t = ldfa(gm_ + (uint32_t)(O + 0x14)) + ldfa(gm_ + (uint32_t)(O + 0xc));   \
                            const float lo = t - hh, hi = hh + t;                                 \
                            if (s12 > hi || lo > s11)                                             \
                                continue;                                                         \
                        }
                        if (v) {
                            OV_Y
                            OV_X
                            OV_OWNZ
                        } else {
                            OV_OWNZ
                            OV_X
                            OV_Y
                        }
#undef OV_OWNZ
#undef OV_X
#undef OV_Y
                        const uint64_t own = L64(O + 0x20);
                        for (uint64_t nd = L64(own + 0x128); nd; nd = L64(nd + 0x18)) {
                            const uint64_t cp = L64(nd + 8);
                            for (uint32_t k = 0; k < (n > 1 ? n : 1); k++) {
                                const uint64_t e = S + (uint64_t)k * 40;
                                if (!(L64(cp + coff) & L64(e)))
                                    continue;
                                const uint32_t fl = L32(e + 8);
                                if (!(L32(cp + 0x84) & fl & 0x1e00))
                                    continue;
                                const uint64_t sh = L64(e + 0x10);
                                const uint32_t ty = L32(sh);
                                const uint64_t sd = L64(sh + 8);
                                const uint32_t ct = L32(cp + 0x18);
                                const uint64_t cd = L64(cp + 0x20);
                                if (fl & 0xa00) {
                                    if (!(pz == 0.0f))
                                        continue;
                                    if (!(ldfp(O + 0x18) == 0.0f))
                                        continue;
                                }
                                if (dry) {
                                    phys_rec(1, (uint32_t)sd, ct, (uint32_t)cd, (uint32_t)(O + 0x10));
                                    if ((v & 4) && ovg_vf == 3)
                                        ovg_called = 1;     /* (MINA_VERIFY_OV_GRID=3: the scan goes on from here) */
                                    continue;
                                }
                                phys_cand++;
                                c->x[0] = ty;
                                c->x[1] = sd;
                                c->x[2] = F + 0xc0;
                                c->x[3] = ct;
                                c->x[4] = cd;
                                c->x[5] = O + 0x10;
                                f_1abdf4_orig(c);
                                if (!(uint32_t)c->x[0])
                                    continue;
                                rt_st64(GP(L + 0x8), T);
                                rt_st64(GP(L + 0x18), S);
                                rt_st64(GP(L + 0x3c), L64(F + 0xc0));
                                rt_st32(GP(L + 0x44), L32(F + 0xc8));
                                rt_st64(GP(L + 0x48), 0);
                                rt_st32(GP(L + 0x50), 0);
                                c->x[0] = L;
                                c->x[1] = L64(O + 0x20);
                                c->x[2] = cp;
                                c->x[3] = k;
                                {
                                    const uint64_t li0 = OVG_IC();
                                    rt_call(c, L64(L64(L) + 8));
                                    if (ovg_icon)
                                        ovg_ic[(v & 4) != 0][3] += v3k_icount() - li0;
                                }
                                ovg_called = 1;
                            }
                        }
                if (ovg_called) {
                    rs = 1;
                    rb = ovg.p[pi].b;
                    rk = ovg.p[pi].k;
                    rw = w;
                    rj = j64;
                    rbits = ovg.bits[pi * ovg.nw + w];
                    rpi = pi;
                    ovg_resumes++;
                    ovg_ic[0][0] = OVG_IC();
                    break;
                }
            }
            if (!rs)
                goto ov_scanned;
        }
    }
    for (uint32_t b = 0; b < 12; b++) {
        if ((v & 4) && rs && b < rb)
            continue;
        const uint64_t bk = T + (uint64_t)b * 32;
        const uint64_t cnt = L64(bk + 0x168);
        if (!cnt || !L32(T + 0x2e4))
            continue;
        const uint64_t arr = L64(bk + 0x160);
        const uint64_t end = (uint32_t)(arr + cnt * 8);
        uint32_t w9 = 1, pk = 0;
        for (uint64_t pp = (uint32_t)arr; pp != end; pp = (uint32_t)(pp + 8)) {
            if (!w9)
                continue;
            const uint32_t mypk = pk++;
            if ((v & 4) && rs && b == rb && mypk < rk)
                continue;
            const uint64_t pool = L64(pp);
            uint64_t O0 = L64(pool + 0x20);
            uint32_t w = 0, nw;
            if ((v & 4) && rs && b == rb && mypk == rk) {
                w = rw;
                O0 = (uint32_t)(O0 + (uint64_t)rw * 0x1000);
            }
            for (;;) {
                const int rhere = (v & 4) && rs && b == rb && mypk == rk && w == rw;
                const uint64_t bits = rhere ? rbits : L64(L64(pool) + (uint64_t)w * 8);
                if (bits != ~0ull) {
                    if (stats_on)
                        phys_slots += __builtin_popcountll(~bits);
                    /* by 32-bit halves: one word of live slots in a register */
                    for (int hf = 0; hf < 2; hf++) {
                    uint32_t live = ~(uint32_t)(bits >> (hf * 32));
                    if (rhere) {    /* (resumed: the slots after rj only) */
                        const int k0 = (int)rj - hf * 32;
                        if (k0 >= 31)
                            live = 0;
                        else if (k0 >= 0)
                            live &= ~0u << (k0 + 1);
                    }
                    const uint32_t ob = (uint32_t)(O0 + hf * 0x800);
                    const uint8_t *mb = gm_ + (uint32_t)(ob + moff);
                    if ((v & 2) && live) {
                        const uint32_t l1 = live & (live - 1);
                        __builtin_prefetch(mb + (__builtin_ctz(live) << 6));
                        if (l1)
                            __builtin_prefetch(mb + (__builtin_ctz(l1) << 6));
                    }
                    while (live) {
                        const uint32_t j = __builtin_ctz(live);
                        live &= live - 1;
                        if (v & 4)
                            ovg_lsl++;
                        if (v & 2) {
                            const uint32_t l1 = live & (live - 1);
                            if (l1) {
                                const uint32_t l2 = l1 & (l1 - 1);
                                if (l2)
                                    __builtin_prefetch(mb + (__builtin_ctz(l2) << 6));
                            }
                        }
                        const uint8_t *mp = mb + (j << 6);
                        if (!((rt_ld32(mp) & mlo) | (rt_ld32(mp + 4) & mhi)))
                            continue;
                        const uint64_t O = (uint32_t)(ob + (j << 6));
#define OV_OWNZ                                                                                   \
                        if (L64(O + 0x20) == ign)                                                 \
                            continue;                                                             \
                        if (zz) {                                                                 \
                            uint32_t dz = zz - L32(O + 0x3c);                                     \
                            if ((int32_t)dz < 0)                                                  \
                                dz = -dz;                                                         \
                            if (dz >= 2 && !(L8(O + 0x3a) & 0x80) && L8(cfg + 0xd))               \
                                continue;                                                         \
                        }
#define OV_X                                                                                      \
                        {                                                                         \
                            const float t = ldfa(gm_ + (uint32_t)(O + 0x10)) + ldfa(gm_ + (uint32_t)(O + 0x8)), hw = ldfa(gm_ + (uint32_t)(O));         \
                            const float lo = t - hw, hi = hw + t;                                 \
                            if (s9 > hi || lo > s10)                                              \
                                continue;                                                         \
                        }
#define OV_Y                                                                                      \
                        {                                                                         \
                            const float hh = ldfa(gm_ + (uint32_t)(O + 0x4)), t = ldfa(gm_ + (uint32_t)(O + 0x14)) + ldfa(gm_ + (uint32_t)(O + 0xc));   \
                            const float lo = t - hh, hi = hh + t;                                 \
                            if (s12 > hi || lo > s11)                                             \
                                continue;                                                         \
                        }
                        if (v) {
                            OV_Y
                            OV_X
                            OV_OWNZ
                        } else {
                            OV_OWNZ
                            OV_X
                            OV_Y
                        }
#undef OV_OWNZ
#undef OV_X
#undef OV_Y
                        const uint64_t own = L64(O + 0x20);
                        for (uint64_t nd = L64(own + 0x128); nd; nd = L64(nd + 0x18)) {
                            const uint64_t cp = L64(nd + 8);
                            for (uint32_t k = 0; k < (n > 1 ? n : 1); k++) {
                                const uint64_t e = S + (uint64_t)k * 40;
                                if (!(L64(cp + coff) & L64(e)))
                                    continue;
                                const uint32_t fl = L32(e + 8);
                                if (!(L32(cp + 0x84) & fl & 0x1e00))
                                    continue;
                                const uint64_t sh = L64(e + 0x10);
                                const uint32_t ty = L32(sh);
                                const uint64_t sd = L64(sh + 8);
                                const uint32_t ct = L32(cp + 0x18);
                                const uint64_t cd = L64(cp + 0x20);
                                if (fl & 0xa00) {
                                    if (!(pz == 0.0f))
                                        continue;
                                    if (!(ldfp(O + 0x18) == 0.0f))
                                        continue;
                                }
                                if (dry) {
                                    phys_rec(1, (uint32_t)sd, ct, (uint32_t)cd, (uint32_t)(O + 0x10));
                                    if ((v & 4) && ovg_vf == 3)
                                        ovg_called = 1;     /* (MINA_VERIFY_OV_GRID=3: the scan goes on from here) */
                                    continue;
                                }
                                phys_cand++;
                                c->x[0] = ty;
                                c->x[1] = sd;
                                c->x[2] = F + 0xc0;
                                c->x[3] = ct;
                                c->x[4] = cd;
                                c->x[5] = O + 0x10;
                                f_1abdf4_orig(c);
                                if (!(uint32_t)c->x[0])
                                    continue;
                                rt_st64(GP(L + 0x8), T);
                                rt_st64(GP(L + 0x18), S);
                                rt_st64(GP(L + 0x3c), L64(F + 0xc0));
                                rt_st32(GP(L + 0x44), L32(F + 0xc8));
                                rt_st64(GP(L + 0x48), 0);
                                rt_st32(GP(L + 0x50), 0);
                                c->x[0] = L;
                                c->x[1] = L64(O + 0x20);
                                c->x[2] = cp;
                                c->x[3] = k;
                                {
                                    const uint64_t li0 = OVG_IC();
                                    rt_call(c, L64(L64(L) + 8));
                                    if (ovg_icon)
                                        ovg_ic[(v & 4) != 0][3] += v3k_icount() - li0;
                                }
                                ovg_called = 1;
                            }
                        }
                    }
                    }
                    O0 = (uint32_t)(O0 + 0x1000);
                } else {
                    O0 = (uint32_t)(O0 + 0x1000);
                }
                if ((v & 4) && rs == 1 && b == rb && mypk == rk && w == rw) {
                    /* the resumed word done: when the pools are still the grid's (the scan
                     * goes on through the same ones), the grid again, from the next word */
                    rs = 0;
                    if (ovg_icon)
                        ovg_ic[1][2] += v3k_icount() - ovg_ic[0][0];
                    if (ovg_same(gm_, T, L32(T + 0x2e4)) && ovg_sync(gm_, T, 0)) {
                        nc = ovg_gather(s12, s11);
                        if (nc >= 0) {
                            ovg_back++;
                            if (ovg_vf > 0)
                                ovg_check(gm_);
                            gfrom = rpi * ovg.per + (rw + 1) * 64;
                            ovg_called = 0;
                            goto ovg_again;
                        }
                    }
                    rs = 2;     /* (the scan's own loop to the end: nothing skipped any more) */
                }
                w++;
                nw = L32(T + 0x2e4);
                if (w == nw)
                    break;
            }
            w9 = nw;
        }
    }
ov_scanned:
    if ((v & 4) && rs == 1 && ovg_icon)
        ovg_ic[1][2] += v3k_icount() - ovg_ic[0][0];
    if (dry && phys_ic_on > 0)
        phys_ic_mid = v3k_icount();
    if (kind == 1) {
        if (!dry) {
            rt_st64(GP(L + 0x8), T);
            rt_st64(GP(L + 0x18), S);
            rt_st64(GP(L + 0x3c), L64(F + 0xc0));
            rt_st32(GP(L + 0x44), L32(F + 0xc8));
            rt_st64(GP(L + 0x48), 0);
            rt_st32(GP(L + 0x50), 0);
        }
        rt_st64(GP(F + 0x98), GUEST_IMAGE_BASE + 0xde6970);
        rt_st64(GP(F + 0xa0), L);
        float s0 = 1.0f;
        if (!L8(cfg))
            s0 = ldfp(L + 0x28d4);
        stfp(F + 0xa8, s0);
        rt_st64(GP(F + 0x88), F + 0x98);
        rt_st64(GP(F + 0x90), F + 0xa8);
        for (uint32_t i = 0; i < (n > 1 ? n : 1); i++) {
            const uint64_t e = S + (uint64_t)i * 40;
            rt_st64(GP(F + 0xb8), L64(e));
            rt_st32(GP(F + 0xb4), i);
            if (!L64(L64(L64(T + 0x10) + 0x50) + 0xb0))
                continue;
            for (uint64_t nd = L64(L64(L64(T + 0x10) + 0x50) + 0xb0); nd; nd = L64(nd + 0x18)) {
                uint64_t r = L64(nd + 8), q;
                if (stats_on)
                    phys_tn[0]++;
                while ((q = L64(r + 0x450)) != 0)
                    r = q;
                for (uint64_t n2 = L64(r + 0x438); n2; n2 = L64(n2 + 0x18)) {
                    const uint64_t cp = L64(n2 + 8);
                    if (stats_on)
                        phys_tn[1]++;
                    if (L32(cp + 0x370) != 5)
                        continue;
                    rt_st32(GP(F + 0xac), L32(e + 8));
                    const uint64_t X = L64(cp + 0x398);
                    const uint64_t sh = L64(e + 0x10);
                    const uint32_t ty = L32(sh);
                    const uint64_t sd = L64(sh + 8);
                    rt_st64(GP(F + 0xd0), X);
                    uint64_t x8 = L64(X), x9 = L64(x8 + 0x10);
                    if (!(L64(x9 + 0x38) >> 34))
                        continue;
                    for (uint64_t l = 0; l < (L64(x9 + 0x38) >> 34); l = (uint32_t)(l + 1)) {
                        const uint64_t lay = L64(x9 + 0x40);
                        if (stats_on)
                            phys_tn[2]++;
                        const uint64_t a = L64(lay + l * 168 + 0x60);
                        if (a) {
                            const uint64_t x12 = a & ~L64(x8 + 0xb0);
                            const uint32_t pass = (x12 & ~1ull) == 0 ? !(a & 1) : (uint32_t)a;
                            if (!(pass & 1))
                                continue;
                        }
                        if (!L8(L64(X + 8) + l))
                            continue;
                        const uint32_t lz = L32(lay + l * 168 + 0x88);
                        if (!lz)
                            continue;
                        if (zz) {
                            uint32_t dz = lz - zz;
                            if ((int32_t)dz < 0)
                                dz = -dz;
                            if (dz > 1)
                                continue;
                        }
                        rt_st32(GP(F + 0xe8), lz);
                        rt_st32(GP(F + 0xec), (uint32_t)l);
                        if (dry) {
                            phys_rec(1, (uint32_t)X | 0x80000000u, (uint32_t)sd, lz, (uint32_t)l);
                            continue;
                        }
                        c->x[0] = X;
                        c->x[1] = F + 0xd0;
                        c->x[2] = F + 0x88;
                        c->x[3] = ty;
                        c->x[4] = sd;
                        c->x[5] = F + 0xc0;
                        nat__ZN18TileLevelCollision16TileLayerOverlapEPN26TileLevelCollisionCallback11CollideInfoERKNS_11CommonParamE9ShapeTypePK7ycShapeRK6ycVec3(c);
                        x8 = L64(X);
                        x9 = L64(x8 + 0x10);
                    }
                }
            }
        }
    }
    c->sp = saved_sp;
    c->x[29] = saved_fp;
done:
    ret = L64(L + 0x1480) != 0;
    c->x[0] = ret;
}
static void phys_overlap(Ctx *c, int dry) { phys_overlap_v(c, dry, 1); }
static void phys_overlap_v0(Ctx *c, int dry) { phys_overlap_v(c, dry, 0); }
static void phys_overlap_pld(Ctx *c, int dry) { phys_overlap_v(c, dry, 3); }
static void phys_overlap_grid(Ctx *c, int dry) { phys_overlap_v(c, dry, 5); }
static void phys_overlap_grid_pld(Ctx *c, int dry) { phys_overlap_v(c, dry, 7); }
static int ovg_ab;
/* the grid's counts, every 8192 queries */
static void ovg_report(void)
{
    static uint64_t last;
    if (ovg_q - last < 8192)
        return;
    last = ovg_q;
    const uint64_t lin = ovg_lin_nan + ovg_lin_wide + ovg_lin_off, g = ovg_q - lin;
    rt_log("[ovg] %llu queries: %llu by the grid (%.1f candidates each, %llu went on with the scan after a listener, %llu of them back to the grid after that word), "
           "%llu by the scan (%llu a bound NaN, %llu wide, %llu no grid); %llu grids made, %llu slots put again (%llu notes with the same cells), %u live; "
           "a query: %.1f cell entries gathered, %.1f slots walked by the scan (resumed or not); "
           "guard: %llu slots swept%s\n",
           (unsigned long long)ovg_q, (unsigned long long)g, g ? (double)ovg_cands / g : 0.0, (unsigned long long)ovg_resumes, (unsigned long long)ovg_back,
           (unsigned long long)lin, (unsigned long long)ovg_lin_nan, (unsigned long long)ovg_lin_wide,
           (unsigned long long)ovg_lin_off, (unsigned long long)ovg_rebuilds, (unsigned long long)ovg_puts, (unsigned long long)ovg_kept, ovg.live,
           ovg_q ? (double)ovg_ents / ovg_q : 0.0, ovg_q ? (double)ovg_lsl / ovg_q : 0.0,
           (unsigned long long)ovg_swept, ovg_dead ? ", found a slot stale: the grid off" : "");
    {
        char hs[256];
        int o = 0;
        for (int k = 0; k < 24; k++)
            if (ovg_qh[k])
                o += snprintf(hs + o, sizeof hs - o, " 2^%d:%u", k - 8, ovg_qh[k]);
        rt_log("[ovg] cell %.3g high, %u slots on the always list; queries by height:%s\n", ovg.inv > 0 ? 1.0 / ovg.inv : 0.0,
               ovg.built ? ovg.cn[OVG_ALWAYS] : 0, o ? hs : " none");
        memset(ovg_qh, 0, sizeof ovg_qh);
    }
    if (ovg_vf)
        rt_log("[verify] Overlap grid: %llu slots checked against their fields, %llu stale (in %llu queries)\n",
               (unsigned long long)ovg_stale_slots, (unsigned long long)ovg_stale, (unsigned long long)ovg_stale_q);
}
/* MINA_VERIFY_OV_GRID=2: in every 4th call, a NaN or an infinity in a live slot's y field (noted,
 * as its writers' stores are) or in the query's x or y; the grid's dry run and the scan's compared;
 * all put back */
static void ovg_inject(Ctx *c, void (*grid)(Ctx *, int), void (*scan)(Ctx *, int))
{
    static uint32_t n, ninj, bad, rnd = 12345;
    static PhysRec ref[512];
    if ((++n & 3))
        return;
    GM_BEGIN;
    if (!ovg_sync(gm_, c->x[0], 0) || !ovg.nslots)
        return;
    static const uint32_t vals[4] = { 0x7fc00000u, 0xffc00001u, 0x7f800000u, 0xff800000u };
    const uint32_t val = vals[(n >> 2) & 3];
    const Ctx orig = *c;
    rnd = rnd * 1103515245u + 12345u;
    uint32_t addr = 0, old = 0;
    if ((rnd >> 16) % 4 == 0) {
        float f;
        memcpy(&f, &val, 4);
        c->v[(rnd >> 20) & 1].f[0] = f;
    } else {
        uint32_t o = (rnd >> 8) % ovg.nslots;
        for (int t = 0; t < 4096 && !ovg_live(o); t++)
            o = (o + 1) % ovg.nslots;
        if (!ovg_live(o))
            return;
        static const uint32_t fo[3] = { 0x4, 0xc, 0x14 };
        addr = ovg.sa[o] + fo[(rnd >> 24) % 3];
        old = rt_ld32(GP(addr));
        rt_st32(GP(addr), val);
        ovg_note_slow(addr, 4);
    }
    const Ctx inj = *c;
    phys_rec_n[1] = 0;
    grid(c, 1);
    const int n1 = phys_rec_n[1];
    memcpy(ref, phys_rec_buf[1], sizeof(PhysRec) * (n1 < 512 ? n1 : 512));
    *c = inj;
    phys_rec_n[1] = 0;
    scan(c, 1);
    const int n0 = phys_rec_n[1];
    ninj++;
    if ((n0 != n1 || memcmp(ref, phys_rec_buf[1], sizeof(PhysRec) * (n0 < 512 ? n0 : 512))) && bad++ < 10)
        rt_log("[verify] Overlap grid with %08x put in %s: grid %d records, scan %d\n", val, addr ? "a slot" : "the query", n1, n0);
    if (addr) {
        rt_st32(GP(addr), old);
        ovg_note_slow(addr, 4);
    }
    *c = orig;
    if ((ninj & 255) == 0)
        rt_log("[verify] Overlap grid: %u calls with a NaN or an infinity put in, %u differ\n", ninj, bad);
}
static int ov_pld = -1;     /* MINA_OV_PLD=1: phys_overlap_pld */

#ifdef MINA_PROBE
static void phys_overlap0(Ctx *c) { phys_overlap(c, 0); }
void pr_probe(Ctx *c, int k, const char *name, void (*fn)(Ctx *));    /* (MINA_PROBE) */
#endif
void nat__ZN14PhysicsManager7OverlapEjP17PhysicsQueryShapei6ycVec3P20PhysicsQueryListenerj(Ctx *c)
{
    THR_AUDIT(c);
#ifdef MINA_MEMTRACE
    {   /* MINA_SLOTWATCH (memtrace.c): the pools' writers */
        void sw_pools(uint64_t T);
        sw_pools(c->x[0]);
    }
#endif
    if (__builtin_expect(ov_pld < 0, 0)) {
        const char *e = getenv("MINA_OV_PLD");
        ov_pld = e && atoi(e) > 0;
        rt_log("[phys] Overlap's scan: %s\n", ov_pld ? "slots prefetched (MINA_OV_PLD)" : "no prefetch");
    }
    if (__builtin_expect(ovg_on < 0, 0)) {
        const char *e = getenv("MINA_NO_OV_GRID");
        ovg_on = !(e && atoi(e) > 0);
        e = getenv("MINA_OV_GRID");
        if (e && atoi(e) <= 0)
            ovg_on = 0;     /* (MINA_OV_GRID=0 too) */
        e = getenv("MINA_VERIFY_OV_GRID");
        ovg_vf = e ? (atoi(e) >= 2 && atoi(e) <= 3 ? atoi(e) : 1) : 0;
        e = getenv("MINA_OV_GRID_SWEEP");
        ovg_sweep = e ? atoi(e) : OVG_SWEEP;
        if (ovg_sweep < 0)
            ovg_sweep = 0;
        e = getenv("MINA_OV_GRID_STALE_TEST");
        ovg_stest = e ? strtoull(e, NULL, 0) : 0;
        e = getenv("MINA_OV_GRID_AB");
        ovg_ab = e && atoi(e) > 0 && v3k_icount_on();
        if (ovg_ab)
            ovg_on = 1;
        rt_log("[phys] Overlap's grid guard: %d slots a query swept%s\n", ovg_sweep, ovg_stest ? " (a write without a note at MINA_OV_GRID_STALE_TEST's query)" : "");
        rt_log("[phys] Overlap's grid: %s%s%s\n", ovg_on ? "on (MINA_NO_OV_GRID=1: the scan)" : "off (MINA_NO_OV_GRID)",
               ovg_on && ovg_vf ? (ovg_vf == 3 ? ", checked with NaN and infinities put in and the scan going on after each slot found (MINA_VERIFY_OV_GRID=3)"
                                   : ovg_vf == 2 ? ", checked with NaN and infinities put in (MINA_VERIFY_OV_GRID=2)" : ", checked (MINA_VERIFY_OV_GRID)") : "",
               ovg_ab ? ", by turns with the scan (MINA_OV_GRID_AB)" : "");
    }
    void (*const fn)(Ctx *, int) = ovg_on ? (ov_pld ? phys_overlap_grid_pld : phys_overlap_grid)
                                          : (ov_pld ? phys_overlap_pld : phys_overlap);
    if (phys_rec_on < 0)
        phys_rec_on = getenv("MINA_VERIFY_PHYS") != NULL;
    if (phys_rec_on > 0) {
        if (ovg_on && ovg_vf >= 2)
            ovg_inject(c, fn, ov_pld ? phys_overlap_pld : phys_overlap);
        phys_verify(c, fn, f_9748c0_orig, "Overlap", 5);
        ovg_report();
        return;
    }
    if (phys_ic_on < 0)
        phys_ic_on = getenv("MINA_PHYS_IC") != NULL;
    if (phys_ic_on > 0) {
        phys_ic(c, phys_overlap, phys_overlap_v0, 0);
        return;
    }
#ifdef MINA_PROBE
    pr_probe(c, 40, "PhysicsManager::Overlap", phys_overlap0);
#else
    if (ovg_ab) {
        /* turns of 64 calls: the grid, the scan; instructions a call */
        static uint32_t n;
        static uint64_t ic[2], cn[2];
        const int g = !((n++ >> 6) & 1);
        ovg_icon = 1;
        const uint64_t t0 = v3k_icount();
        if (g)
            (ov_pld ? phys_overlap_grid_pld : phys_overlap_grid)(c, 0);
        else
            (ov_pld ? phys_overlap_pld : phys_overlap)(c, 0);
        ic[g] += v3k_icount() - t0;
        ovg_icon = 0;
        cn[g]++;
        if ((n & 4095) == 0) {
            rt_log("[ovgab] instructions per Overlap call (listeners' calls in): grid %.0f (%llu calls), scan %.0f (%llu calls)\n",
                   cn[1] ? (double)ic[1] / cn[1] : 0.0, (unsigned long long)cn[1], cn[0] ? (double)ic[0] / cn[0] : 0.0,
                   (unsigned long long)cn[0]);
            rt_log("[ovgab] the guard's sweep a grid call: %.0f instructions (in sync)\n", cn[1] ? (double)ovg_ic[0][1] / cn[1] : 0.0);
            rt_log("[ovgab] of it a call: grid: sync %.0f, gather %.0f, scan resumed %.0f (listeners' calls in), listeners %.0f; scan: listeners %.0f\n",
                   cn[1] ? (double)ovg_ic[1][0] / cn[1] : 0.0, cn[1] ? (double)ovg_ic[1][1] / cn[1] : 0.0,
                   cn[1] ? (double)ovg_ic[1][2] / cn[1] : 0.0, cn[1] ? (double)ovg_ic[1][3] / cn[1] : 0.0,
                   cn[0] ? (double)ovg_ic[0][3] / cn[0] : 0.0);
            memset(ovg_ic, 0, sizeof ovg_ic);
            memset(ic, 0, sizeof ic);
            memset(cn, 0, sizeof cn);
        }
        ovg_report();
        return;
    }
    fn(c, 0);
    if (ovg_on)
        ovg_report();
#endif
}

/* ---- PhysicsManager::Sweep ---------------------------------------------------------------------
 * Overlap's scan for a moving query: the shapes' box swept along the segment
 * (ycLineSeg: start +0, delta +0xc), hits from ycGeo::Sweep (time of impact,
 * normal) and TileLevelCollision::TileLayerSweep. L+0x2c: the unit direction,
 * +0x38 its length, +0x3c the segment. Same verification as Overlap. */
void f_1ad96c_orig(Ctx *c);     /* ycGeo::Sweep */
void f_7bd5bc_orig(Ctx *c);     /* TileLevelCollision::TileLayerSweep */
void f_974fe0_orig(Ctx *c);     /* PhysicsManager::Sweep */
void nat__ZN5ycGeo5SweepEPfP6ycVec3jRK7ycShapeRK9ycLineSegjS5_S8_j(Ctx *c)
{
    THR_AUDIT(c);
    if (phys_rec_on > 0)
        phys_rec(0, (uint32_t)c->x[3], (uint32_t)c->x[5], (uint32_t)c->x[6], (uint32_t)c->x[4]);
    f_1ad96c_orig(c);
}
void nat__ZN18TileLevelCollision14TileLayerSweepEPN26TileLevelCollisionCallback11CollideInfoERKNS_11CommonParamE9ShapeTypePK7ycShapeRK6ycVec3SC_(Ctx *c)
{
    THR_AUDIT(c);
    if (phys_rec_on > 0) {
        GM_BEGIN;
        phys_rec(0, (uint32_t)c->x[0] | 0x80000000u, (uint32_t)c->x[4], rt_ld32(GP(c->x[1] + 0x18)), rt_ld32(GP(c->x[1] + 0x1c)));
    }
    f_7bd5bc_orig(c);
}

/* v: as Overlap's (phys_overlap_v) */
static inline __attribute__((always_inline)) void phys_sweep_v(Ctx *c, int dry, const int v)
{
    GM_BEGIN;
    const uint64_t T = c->x[0], S = c->x[2], G = c->x[4], L = c->x[5];
    const uint32_t n = (uint32_t)c->x[1], kind = (uint32_t)c->x[6];
    const uint32_t z = (uint32_t)c->x[3];
    const uint64_t saved_sp = c->sp, saved_fp = c->x[29];
    const uint64_t F = saved_sp - 0x1b0;
    if (n == 0)
        goto done;
    if (!dry)
        phys_q++, g_phys_q_total++;
    float h4[2] = {c->v[4].f[0], c->v[4].f[1]}, c5[2] = {c->v[5].f[0], c->v[5].f[1]};
    float ac[2] = {0.0f, 0.0f}, ah[2];
    ah[0] = ah[1] = hexf(0xfe7fffffu);
    uint64_t mask = 0;
    const uint64_t cfg = L + 0x28dc;
    for (uint32_t i = 0; i < n; i++) {
        const uint64_t e = S + (uint64_t)i * 40;
        const uint64_t m = L64(e);
        const uint64_t sh = L64(e + 0x10);
        const uint32_t ty = L32(sh) - 1;
        if (ty <= 8) {
            const uint64_t d = L64(sh + 8);
            if (ty == 0 || ty == 8) {
                for (int k = 0; k < 2; k++) {
                    const float a = ldfp(d + 4 * k);
                    float mn, x4, v5;
                    if (ty == 0) {
                        const float q = a + ldfp(d + 0xc + 4 * k);
                        mn = gt_sel(q, a, a, q);
                        x4 = a + 0.0f;
                        v5 = q;
                    } else {        /* no +0 on this path (the jump skips it) */
                        const float b = ldfp(d + 0x18 + 4 * k), mm = ldfp(d + 0xc + 4 * k);
                        const float lo = gt_sel(b, a, a, b);
                        x4 = gt_sel(a, b, a, b);
                        mn = gt_sel(lo, mm, mm, lo);
                        v5 = mm;
                    }
                    const float hi = gt_sel(v5, x4, v5, x4);
                    h4[k] = (hi - mn) * 0.5f;
                    c5[k] = mn + h4[k];
                }
            } else if (ty == 3) {
                c5[0] = ldfp(d);
                c5[1] = ldfp(d + 4);
                h4[0] = ldfp(d + 0xc);
                h4[1] = ldfp(d + 0x10);
            } else if (ty == 7) {
                c5[0] = ldfp(d);
                c5[1] = ldfp(d + 4);
                h4[0] = h4[1] = ldfp(d + 0xc);
            }
        }
        mask |= m;
        for (int k = 0; k < 2; k++) {
            const float lo = ac[k] - ah[k], hi = ac[k] + ah[k];
            float nlo = c5[k] - h4[k];
            nlo = gt_sel(nlo, lo, lo, nlo);
            float nhi = c5[k] + h4[k];
            nhi = gt_sel(nhi, hi, nhi, hi);
            ah[k] = (nhi - nlo) * 0.5f;
            ac[k] = nlo + ah[k];
        }
    }
    if (!mask)
        goto done;
    const uint32_t zz = L8(cfg + 0xd) ? z : 0;
    rt_st64(GP(F + 0xe8), 0);
    rt_st64(GP(F + 0xf0), 0);
    rt_st64(GP(F + 0xf8), 0);
    if (!dry) {
        uint8_t seg[24];
        memcpy(seg, GP(G), 24);
        memcpy(GP(L + 0x3c), seg, 24);
        rt_st64(GP(L + 0x2c), L64(G + 0xc));
        rt_st32(GP(L + 0x34), L32(G + 0x14));
        const float dx = ldfp(L + 0x2c), dy = ldfp(L + 0x30), dz = ldfp(L + 0x34);
        float len = dx * dx + dy * dy + dz * dz;
        if (len == 0.0f) {
            len = 0.0f;
        } else {
            len = sqrtf(len);
            const float inv = 1.0f / len;
            const float ux = ldfp(L + 0x2c) * inv, uy = ldfp(L + 0x30) * inv;
            stfp(L + 0x2c, ux);
            stfp(L + 0x30, uy);
            stfp(L + 0x34, inv * dz);
        }
        stfp(L + 0x38, len);
    }
    const uint64_t ign = L64(L + 0x60);
    const uint32_t moff = kind == 0 ? 0x30 : 0x28, coff = kind == 0 ? 0x10 : 0x8;
    const uint32_t mlo = (uint32_t)mask, mhi = (uint32_t)(mask >> 32);
    const int stats_on = !dry && phys_stats_on > 0;
    float lo[2], hi[2];
    {
        const float e8 = hexf(0x3f4ccccdu);
        const float h0[2] = {ah[0] + e8, ah[1] + e8};
        for (int k = 0; k < 2; k++) {
            const float p = ldfp(G + 4 * k), d = ldfp(G + 0xc + 4 * k);
            const float v3 = ac[k] + p;
            const float v1 = ac[k] + (p + d);
            const float l2 = v3 - h0[k], l4 = v1 - h0[k];
            lo[k] = l2 > l4 ? l4 : l2;
            const float u3 = h0[k] + v3, u0 = h0[k] + v1;
            hi[k] = u0 > u3 ? u0 : u3;
        }
    }
    const float hx = (hi[0] - lo[0]) * 0.5f, hy = (hi[1] - lo[1]) * 0.5f;
    const float cx = lo[0] + hx, cy = lo[1] + hy;
    const float s8 = cx - hx, s9 = hx + cx, s10 = hy + cy, s11 = cy - hy;
    c->sp = F;
    c->x[29] = F + 0x1a0;
    for (uint32_t b = 0; b < 12; b++) {
        const uint64_t bk = T + (uint64_t)b * 32;
        const uint64_t cnt = L64(bk + 0x168);
        if (!cnt || !L32(T + 0x2e4))
            continue;
        const uint64_t arr = L64(bk + 0x160);
        const uint64_t end = (uint32_t)(arr + cnt * 8);
        uint32_t w9 = 1;
        for (uint64_t pp = (uint32_t)arr; pp != end; pp = (uint32_t)(pp + 8)) {
            if (!w9)
                continue;
            const uint64_t pool = L64(pp);
            uint64_t O0 = L64(pool + 0x20);
            uint32_t w = 0, nw;
            for (;;) {
                const uint64_t bits = L64(L64(pool) + (uint64_t)w * 8);
                if (stats_on)
                    phys_slots += __builtin_popcountll(~bits);
                /* by 32-bit halves: one word of live slots in a register */
                for (int hf = 0; hf < 2; hf++) {
                uint32_t live = ~(uint32_t)(bits >> (hf * 32));
                const uint32_t ob = (uint32_t)(O0 + hf * 0x800);
                const uint8_t *mb = gm_ + (uint32_t)(ob + moff);
                while (live) {
                    const uint32_t j = __builtin_ctz(live);
                    live &= live - 1;
                    const uint8_t *mp = mb + (j << 6);
                    if (!((rt_ld32(mp) & mlo) | (rt_ld32(mp + 4) & mhi)))
                        continue;
                    const uint64_t O = (uint32_t)(ob + (j << 6));
#define SW_OWNZ                                                                                   \
                    if (L64(O + 0x20) == ign)                                                     \
                        continue;                                                                 \
                    if (zz) {                                                                     \
                        uint32_t dz = zz - L32(O + 0x3c);                                         \
                        if ((int32_t)dz < 0)                                                      \
                            dz = -dz;                                                             \
                        if (dz >= 2 && !(L8(O + 0x3a) & 0x80) && L8(cfg + 0xd))                   \
                            continue;                                                             \
                    }
#define SW_X                                                                                      \
                    {                                                                             \
                        const float t = ldfa(gm_ + (uint32_t)(O + 0x10)) + ldfa(gm_ + (uint32_t)(O + 0x8)), hw = ldfa(gm_ + (uint32_t)(O));             \
                        const float l = t - hw, h = hw + t;                                       \
                        if (s8 > h || l > s9)                                                     \
                            continue;                                                             \
                    }
#define SW_Y                                                                                      \
                    {                                                                             \
                        const float hh = ldfa(gm_ + (uint32_t)(O + 0x4)), t = ldfa(gm_ + (uint32_t)(O + 0x14)) + ldfa(gm_ + (uint32_t)(O + 0xc));       \
                        const float l = t - hh, h = hh + t;                                       \
                        if (s11 > h || l > s10)                                                   \
                            continue;                                                             \
                    }
                    if (v) {
                        SW_Y
                        SW_X
                        SW_OWNZ
                    } else {
                        SW_OWNZ
                        SW_X
                        SW_Y
                    }
#undef SW_OWNZ
#undef SW_X
#undef SW_Y
                    const uint64_t own = L64(O + 0x20);
                    for (uint64_t nd = L64(own + 0x128); nd; nd = L64(nd + 0x18)) {
                        const uint64_t cp = L64(nd + 8);
                        for (uint32_t k = 0; k < (n > 1 ? n : 1); k++) {
                            const uint64_t e = S + (uint64_t)k * 40;
                            if (!(L64(cp + coff) & L64(e)))
                                continue;
                            if (!(L32(cp + 0x84) & L32(e + 8) & 0x1e00))
                                continue;
                            const uint64_t ow = L64(O + 0x20);
                            rt_st64(GP(F + 0xe8), L64(ow + 0x140));
                            rt_st32(GP(F + 0xf0), L32(ow + 0x148));
                            const uint64_t sh = L64(e + 0x10);
                            const uint32_t ty = L32(sh);
                            const uint64_t sd = L64(sh + 8);
                            const uint32_t ct = L32(cp + 0x18);
                            const uint64_t cd = L64(cp + 0x20);
                            if (dry) {
                                phys_rec(1, (uint32_t)sd, ct, (uint32_t)cd, (uint32_t)G);
                                continue;
                            }
                            phys_cand++;
                            c->x[0] = F + 0xc0;
                            c->x[1] = F + 0x100;
                            c->x[2] = ty;
                            c->x[3] = sd;
                            c->x[4] = G;
                            c->x[5] = ct;
                            c->x[6] = cd;
                            c->x[7] = F + 0xe8;
                            f_1ad96c_orig(c);
                            if (!(uint32_t)c->x[0])
                                continue;
                            rt_st64(GP(L + 0x8), T);
                            rt_st64(GP(L + 0x18), S);
                            {
                                uint8_t seg[24];
                                memcpy(seg, GP(G), 24);
                                memcpy(GP(L + 0x3c), seg, 24);
                            }
                            c->x[0] = L;
                            c->x[1] = L64(O + 0x20);
                            c->x[2] = L64(nd + 8);
                            memset(&c->v[0], 0, 16);
                            c->v[0].f[0] = ldfp(F + 0xc0);
                            c->x[3] = F + 0x100;
                            c->x[4] = k;
                            rt_call(c, L64(L64(L)));
                        }
                    }
                }
                }
                O0 = (uint32_t)(O0 + 0x1000);
                w++;
                nw = L32(T + 0x2e4);
                if (w == nw)
                    break;
            }
            w9 = nw;
        }
    }
    if (kind == 1) {
        if (!dry) {
            rt_st64(GP(L + 0x8), T);
            rt_st64(GP(L + 0x18), S);
            uint8_t seg[24];
            memcpy(seg, GP(G), 24);
            memcpy(GP(L + 0x3c), seg, 24);
        }
        rt_st64(GP(F + 0xc0), GUEST_IMAGE_BASE + 0xde6970);
        rt_st64(GP(F + 0xc8), L);
        float s0 = 1.0f;
        if (!L8(cfg))
            s0 = ldfp(L + 0x28d4);
        stfp(F + 0xd0, s0);
        rt_st64(GP(F + 0xb0), F + 0xc0);
        rt_st64(GP(F + 0xb8), F + 0xd0);
        for (uint32_t i = 0; i < (n > 1 ? n : 1); i++) {
            const uint64_t e = S + (uint64_t)i * 40;
            rt_st32(GP(F + 0xdc), i);
            rt_st64(GP(F + 0xe0), L64(e));
            if (!L64(L64(L64(T + 0x10) + 0x50) + 0xb0))
                continue;
            for (uint64_t nd = L64(L64(L64(T + 0x10) + 0x50) + 0xb0); nd; nd = L64(nd + 0x18)) {
                uint64_t r = L64(nd + 8), q;
                while ((q = L64(r + 0x450)) != 0)
                    r = q;
                for (uint64_t n2 = L64(r + 0x438); n2; n2 = L64(n2 + 0x18)) {
                    const uint64_t cp = L64(n2 + 8);
                    if (L32(cp + 0x370) != 5)
                        continue;
                    rt_st32(GP(F + 0xd4), L32(e + 8));
                    const uint64_t X = L64(cp + 0x398);
                    const uint64_t sh = L64(e + 0x10);
                    const uint32_t ty = L32(sh);
                    const uint64_t sd = L64(sh + 8);
                    {
                        const float pz = ldfp(G + 8);
                        stfp(F + 0xa8, pz);
                        const float ez = pz + ldfp(G + 0x14);
                        rt_st64(GP(F + 0xa0), L64(G));
                        const float ex = ldfp(G) + ldfp(G + 0xc), ey = ldfp(G + 4) + ldfp(G + 0x10);
                        stfp(F + 0x90, ex);
                        stfp(F + 0x94, ey);
                        stfp(F + 0x98, ez);
                    }
                    rt_st64(GP(F + 0x100), X);
                    uint64_t x8 = L64(X), x9 = L64(x8 + 0x10);
                    if (!(L64(x9 + 0x38) >> 34))
                        continue;
                    for (uint64_t l = 0; l < (L64(x9 + 0x38) >> 34); l = (uint32_t)(l + 1)) {
                        const uint64_t lay = L64(x9 + 0x40);
                        const uint64_t a = L64(lay + l * 168 + 0x60);
                        if (a) {
                            const uint64_t x12 = a & ~L64(x8 + 0xb0);
                            const uint32_t pass = (x12 & ~1ull) == 0 ? !(a & 1) : (uint32_t)a;
                            if (!(pass & 1))
                                continue;
                        }
                        if (!L8(L64(X + 8) + l))
                            continue;
                        const uint32_t lz = L32(lay + l * 168 + 0x88);
                        if (!lz)
                            continue;
                        if (zz) {
                            uint32_t dz = lz - zz;
                            if ((int32_t)dz < 0)
                                dz = -dz;
                            if (dz > 1)
                                continue;
                        }
                        rt_st32(GP(F + 0x118), lz);
                        rt_st32(GP(F + 0x11c), (uint32_t)l);
                        if (dry) {
                            phys_rec(1, (uint32_t)X | 0x80000000u, (uint32_t)sd, lz, (uint32_t)l);
                            continue;
                        }
                        c->x[0] = X;
                        c->x[1] = F + 0x100;
                        c->x[2] = F + 0xb0;
                        c->x[3] = ty;
                        c->x[4] = sd;
                        c->x[5] = F + 0xa0;
                        c->x[6] = F + 0x90;
                        f_7bd5bc_orig(c);
                        x8 = L64(X);
                        x9 = L64(x8 + 0x10);
                    }
                }
            }
        }
    }
    c->sp = saved_sp;
    c->x[29] = saved_fp;
done:
    c->x[0] = L64(L + 0x1480) != 0;
}
static void phys_sweep(Ctx *c, int dry) { phys_sweep_v(c, dry, 1); }
static void phys_sweep_v0(Ctx *c, int dry) { phys_sweep_v(c, dry, 0); }

/* MINA_PHYS_IC=1 (Vita3K's counter build): each Overlap/Sweep call runs this one's scan dry first
 * (the slots and tile layers it would test, nothing called) on the same state, then for real;
 * logged per 4096 calls of each: instructions of the dry scan and of the whole call (callees in) */
static int phys_ic_on = -1;
static void phys_ic(Ctx *c, void (*nat)(Ctx *, int), void (*nat0)(Ctx *, int), int w)
{
    static uint32_t calls[2], bad[2];
    static uint64_t dry_i[2], all_i[2], recs[2], pool_i, ref_i[2];
    static PhysRec ref[512];
    static const char *const name[2] = {"Overlap", "Sweep"};
    const Ctx save = *c;
    /* the previous filter order first, dry: its records and instructions */
    phys_rec_n[1] = 0;
    const uint64_t r0 = v3k_icount();
    nat0(c, 1);
    ref_i[w] += v3k_icount() - r0;
    const int nref = phys_rec_n[1];
    memcpy(ref, phys_rec_buf[1], sizeof(PhysRec) * (nref < 512 ? nref : 512));
    *c = save;
    phys_rec_n[1] = 0;
    phys_ic_mid = 0;
    const uint64_t i0 = v3k_icount();
    nat(c, 1);
    const uint64_t i1 = v3k_icount();
    recs[w] += (uint64_t)phys_rec_n[1];
    if (phys_rec_n[1] != nref || memcmp(ref, phys_rec_buf[1], sizeof(PhysRec) * (nref < 512 ? nref : 512)))
        if (bad[w]++ < 10)
            rt_log("[physic] %s: the two orders' tests differ (%d against %d)\n", name[w], phys_rec_n[1], nref);
    *c = save;
    const uint64_t i2 = v3k_icount();
    nat(c, 0);
    const uint64_t i3 = v3k_icount();
    dry_i[w] += i1 - i0;
    if (w == 0)
        pool_i += (phys_ic_mid ? phys_ic_mid : i1) - i0;
    all_i[w] += i3 - i2;
    if ((++calls[w] & 1023) == 0) {
        /* the pools' shape: buckets in use, pools, words a pool, words with a live slot, live slots */
        GM_BEGIN;
        const uint64_t T = save.x[0];
        const uint32_t nw = L32(T + 0x2e4);
        uint32_t nb = 0, np = 0, wl = 0, ls = 0;
        for (uint32_t b = 0; b < 12; b++) {
            const uint64_t cnt = L64(T + (uint64_t)b * 32 + 0x168);
            if (!cnt || !nw)
                continue;
            nb++;
            const uint64_t arr = L64(T + (uint64_t)b * 32 + 0x160);
            for (uint64_t q = 0; q < cnt; q++) {
                const uint64_t pool = L64(arr + q * 8);
                np++;
                for (uint32_t k = 0; k < nw; k++) {
                    const uint64_t bits = L64(L64(pool) + (uint64_t)k * 8);
                    wl += bits != ~0ull;
                    ls += __builtin_popcountll(~bits);
                }
            }
        }
        rt_log("[physic] %s: %u buckets in use, %u pools of %u words, %u words with live slots, %u live slots\n",
               w ? "Sweep" : "Overlap", nb, np, nw, wl, ls);
        rt_log("[physic] %s, %u calls: the scan (dry) %.0f instructions a call (the pools %.0f), the previous order's "
               "%.0f; the whole call %.0f; %.2f tests a call, %u calls where the orders' tests differ\n", name[w],
               calls[w], dry_i[w] / (double)calls[w], w == 0 ? pool_i / (double)calls[w] : 0.0,
               ref_i[w] / (double)calls[w], all_i[w] / (double)calls[w], recs[w] / (double)calls[w], bad[w]);
    }
}

static void phys_verify(Ctx *c, void (*nat)(Ctx *, int), void (*orig)(Ctx *), const char *name, int kreg)
{
    static uint32_t calls[2], bad[2];
    const int w = kreg == 6;
    Ctx save = *c;
    phys_rec_n[1] = 0;
    nat(c, 1);
    *c = save;
    phys_rec_n[0] = 0;
    orig(c);
    calls[w]++;
    const int n0 = phys_rec_n[0], n1 = phys_rec_n[1];
    if ((n0 != n1 || memcmp(phys_rec_buf[0], phys_rec_buf[1], sizeof(PhysRec) * (n0 < 512 ? n0 : 512))) && bad[w]++ < 20) {
        rt_log("[verify] %s differs (%u of %u): game %d calls, mine %d (kind %u n %u)\n", name, bad[w], calls[w], n0, n1,
               (unsigned)save.x[kreg], (unsigned)save.x[1]);
        for (int i = 0; i < 6 && (i < n0 || i < n1); i++) {
            const PhysRec *a = &phys_rec_buf[0][i], *b = &phys_rec_buf[1][i];
            rt_log("  %d: %08x %08x %08x %08x | %08x %08x %08x %08x\n", i, i < n0 ? a->a : 0, i < n0 ? a->b : 0,
                   i < n0 ? a->c : 0, i < n0 ? a->d : 0, i < n1 ? b->a : 0, i < n1 ? b->b : 0, i < n1 ? b->c : 0,
                   i < n1 ? b->d : 0);
        }
    }
    if ((calls[w] & 0x3ff) == 0 || (calls[w] & (calls[w] - 1)) == 0)
        rt_log("[verify] %s: %u calls checked, %u differ\n", name, calls[w], bad[w]);
}

#ifdef MINA_PROBE
static void phys_sweep0(Ctx *c) { phys_sweep(c, 0); }
#endif
void nat__ZN14PhysicsManager5SweepEjP17PhysicsQueryShapeiRK9ycLineSegP20PhysicsQueryListenerj(Ctx *c)
{
    THR_AUDIT(c);
    if (phys_rec_on < 0)
        phys_rec_on = getenv("MINA_VERIFY_PHYS") != NULL;
    if (phys_rec_on > 0)
        phys_verify(c, phys_sweep, f_974fe0_orig, "Sweep", 6);
    else {
        if (phys_ic_on < 0)
            phys_ic_on = getenv("MINA_PHYS_IC") != NULL;
        if (phys_ic_on > 0)
            phys_ic(c, phys_sweep, phys_sweep_v0, 1);
        else
#ifdef MINA_PROBE
            pr_probe(c, 41, "PhysicsManager::Sweep", phys_sweep0);
#else
            phys_sweep(c, 0);
#endif
    }
}

/* ---- ycBezier::GetLengthAppox ------------------------------------------------------------------
 * The length of a cubic Bezier (p0..p3 at +0, +0xc, +0x18, +0x24) from 0 to t:
 * 5-point Gauss-Legendre over |B'(u)|, B'(u) = c + u (b + u a) per axis.
 * The game's operations and groupings (its NEON pairs as scalars); the
 * recompiled vector code is slow on the Vita. MINA_VERIFY_XFORM: checked. */
void f_d1db4_orig(Ctx *c);
static float bez_len(const float *B, float t)
{
    const float p0x = B[0], p0y = B[1], p0z = B[2], p1x = B[3], p1y = B[4], p1z = B[5];
    const float p2x = B[6], p2y = B[7], p2z = B[8], p3x = B[9], p3y = B[10], p3z = B[11];
    const float h = t * 0.5f;
    /* y */
    float s6 = (p3y - p2y) * 3.0f;
    const float s4 = (p3y - p0y) * 6.0f;
    const float s3 = s6 * 3.0f;
    s6 = s6 + s6;
    const float cy = (p1y - p0y) * 3.0f;
    const float ay = (3.0f * cy - s4) + s3;
    const float by = (s4 + -4.0f * cy) - s6;
    /* x, z */
    const float cx = (p1x - p0x) * 3.0f, cz = (p1z - p0z) * 3.0f;
    const float ex = (p3x - p2x) * 3.0f, ez = (p3z - p2z) * 3.0f;
    const float fx = (p3x - p0x) * 6.0f, fz = (p3z - p0z) * 6.0f;
    const float ax = (cx * 3.0f - fx) + ex * 3.0f, az = (cz * 3.0f - fz) + ez * 3.0f;
    const float bx = (fx + cx * -4.0f) - (ex + ex), bz = (fz + cz * -4.0f) - (ez + ez);
#define BEZ_D(a, b, cc, u) (((b) + (a) * (u)) * (u) + (cc))
    float sum;
    {
        const float y = BEZ_D(ay, by, cy, h), x = BEZ_D(ax, bx, cx, h), z = BEZ_D(az, bz, cz, h);
        sum = sqrtf(z * z + (x * x + y * y)) * hexf(0x3f11a2b4u) + 0.0f;
    }
    static const uint32_t nodes[2][2] = { { 0x3eec4dc0u, 0x3fc4ec90u }, { 0x3dc024c8u, 0x3ff3fdb4u } };
    static const uint32_t weights[2] = { 0x3ef50ed1u, 0x3e729cf6u };
    for (int k = 0; k < 2; k++) {
        float r[2];
        for (int i = 0; i < 2; i++) {
            const float u = hexf(nodes[k][i]) * h;
            const float y = BEZ_D(ay, by, cy, u), x = BEZ_D(ax, bx, cx, u), z = BEZ_D(az, bz, cz, u);
            r[i] = sqrtf(z * z + (x * x + y * y)) * hexf(weights[k]);
        }
        sum = sum + r[0];
        sum = sum + r[1];
    }
#undef BEZ_D
    return sum * h;
}
void nat__ZNK8ycBezier14GetLengthAppoxEf(Ctx *c)
{
    THR_AUDIT(c);
    GM_BEGIN;
    float B[12];
    memcpy(B, GP(c->x[0]), 48);
    const float t = c->v[0].f[0];
    const float r = bez_len(B, t);
    if (verify_xform()) {
        static uint32_t checked, bad;
        Ctx save = *c;
        f_d1db4_orig(c);
        const float g = c->v[0].f[0];
        checked++;
        if (memcmp(&g, &r, 4) && bad++ < 10)
            rt_log("[verify] Bezier::GetLengthAppox differs (%u of %u): %a / %a (t %a)\n", bad, checked, r, g, t);
        if ((checked & 0xffff) == 0)
            rt_log("[verify] Bezier::GetLengthAppox: %u calls checked, %u differ\n", checked, bad);
        *c = save;
    }
    memset(&c->v[0], 0, 16);
    c->v[0].f[0] = r;
}

/* ---- CombatManager::ProcessAttackList ----------------------------------------------------------
 * Attack shapes (pool slots of 0x28: +0 half x/y, +8 center x/y, +0x10 the
 * CombatShape, +0x18 owner, +0x20 flags: 1 attack, 2 defense) against the
 * defense shapes of bucket idx (this+0x80+32 idx: pool list, count); pools of
 * 64 slots with a free bitmap, this+0xe4 words. Every overlapping pair: each
 * attack shape i of the attacker against each defense shape j of the defender
 * (AttackShape::CheckAttackOverlap), a hit assigning the damage. The game's
 * order, reads and calls; its stack frame (0x1b0) for the shape containers
 * passed by value and the stack arguments. The scans were the cost: the
 * recompiled code reloads its spills for every slot.
 * MINA_VERIFY_COMBAT=1: the game's code runs, and the CheckAttackOverlap calls
 * this one would make (before the first hit) are compared with the game's. */
void f_986898_orig(Ctx *c);     /* CombatManager::ProcessAttackList */
void f_987548(Ctx *c);          /* CombatShape::GetShape */
void f_98944c(Ctx *c);          /* CombatShape::GetModifiedShape */
void f_5721dc_orig(Ctx *c);     /* AttackShape::CheckAttackOverlap */
void f_98375c(Ctx *c);          /* CombatCore::AssignDamage */
static int combat_rec_on = -1, combat_rec_hit;
static int combat_hit_any;      /* a hit ran the game's code (the defenders may have changed) */
void nat__ZN11AttackShape18CheckAttackOverlapE16ycShapeContainerjjS0_jP12DefenseShapejb(Ctx *c)
{
    THR_AUDIT(c);
    if (combat_rec_on > 0 && !combat_rec_hit) {
        GM_BEGIN;
        phys_rec(0, (uint32_t)c->x[0], (uint32_t)c->x[4], (uint32_t)L64(c->sp), L32(c->sp + 8));
    }
    f_5721dc_orig(c);
    if (combat_rec_on > 0 && (uint32_t)c->x[0])
        combat_rec_hit = 1;
}

static uint64_t combat_root(uint8_t *gm_, uint64_t r, uint32_t off, uint32_t bit)
{
    for (;;) {
        const uint64_t x9 = r;
        if (!(L8(r + off) & bit))
            return x9;
        r = L64(x9 + 0x40);
        if (!r)
            return x9;
    }
}
static inline uint32_t combat_count(uint8_t *gm_, uint64_t s)
{
    return L32(s + (L8(s + 0xbe) ? 0x54 : 0x50));
}

static void combat_tail(Ctx *c, uint8_t *gm_, uint64_t F, uint64_t A, uint64_t D, int dry)
{
    const uint64_t fp = F + 0x1a0;      /* x29 */
    const uint64_t x20 = L64(A + 0x10);
    if (!combat_count(gm_, x20))
        return;
    const uint64_t x22 = L64(D + 0x10);
    for (uint64_t i = 0; i < combat_count(gm_, x20); i++) {
        c->x[0] = x20;
        c->x[1] = i;
        f_987548(c);
        uint32_t w0 = (uint32_t)c->x[0];
        uint64_t x3;
        if (w0 <= 8 && ((1u << (w0 & 31)) & 0x112)) {
            rt_st32(GP(fp - 0xa0), w0);
            x3 = fp - 0x90;
            rt_st64(GP(fp - 0x98), x3);
        } else {
            x3 = L64(fp - 0x98);
        }
        c->x[0] = x20;
        c->x[1] = i;
        c->x[2] = L64(fp - 0xa0);
        c->x[3] = x3;
        f_98944c(c);
        const uint64_t sc0 = c->x[0], x25 = c->x[1];
        rt_st64(GP(F + 0xd0), sc0);
        if (!x25)
            continue;
        uint64_t p8 = x20 + 0x198;
        if (L64(x20 + 0x180) > i)
            p8 = L64(x20 + 0x178) + (i << 5) + 0x10;
        const uint32_t w9 = L32(p8);
        const uint32_t fl = (uint32_t)((L64(x20 + 0x1f8) >> 34) & 0x10) | w9;
        rt_st32(GP(F + 0xb4), w9);
        rt_st32(GP(F + 0xcc), fl);
        const uint64_t a38 = L64(x20 + 0x38);
        const uint32_t teamA = L32(combat_root(gm_, a38, 0x210, 1) + 0x20c);
        const uint64_t d38 = L64(x22 + 0x38);
        if (!(L32(combat_root(gm_, d38, 0x210, 2) + 0x208) & teamA))
            continue;
        if (!L8(combat_root(gm_, d38, 0x210, 8) + 0x257))
            continue;
        if (a38 && d38) {
            if (a38 == d38)
                continue;
            if (L64(a38 + 0x40) == d38 || L64(d38 + 0x40) == a38) {
                if (!(L8(d38 + 0x1d2) & 1) && !(L8(a38 + 0x1d2) & 1))
                    continue;
            }
        }
        if (!combat_count(gm_, x22))
            continue;
        for (uint64_t j = 0; j < combat_count(gm_, x22); j++) {
            c->x[0] = x20;              /* (the attacker's shape j: the game's code) */
            c->x[1] = j;
            f_987548(c);
            w0 = (uint32_t)c->x[0];
            uint64_t y3;
            if (w0 <= 8 && ((1u << (w0 & 31)) & 0x112)) {
                rt_st32(GP(fp - 0xc8), w0);
                y3 = fp - 0xb8;
                rt_st64(GP(fp - 0xc0), y3);
            } else {
                y3 = L64(fp - 0xc0);
            }
            c->x[0] = x22;
            c->x[1] = j;
            c->x[2] = L64(fp - 0xc8);
            c->x[3] = y3;
            f_98944c(c);
            const uint64_t x5 = c->x[0], x6 = c->x[1];
            uint64_t q8 = x22 + 0x198;
            if (L64(x22 + 0x180) > j)
                q8 = L64(x22 + 0x178) + (j << 5) + 0x10;
            const uint32_t w7 = L32(q8);
            rt_st32(GP(F + 8), (uint32_t)j);
            rt_st64(GP(F), x22);
            if (dry) {
                phys_rec(1, (uint32_t)x20, (uint32_t)i, (uint32_t)x22, (uint32_t)j);
                continue;
            }
            c->x[0] = x20;
            c->x[1] = L64(F + 0xd0);
            c->x[2] = x25;
            c->x[3] = L32(F + 0xcc);
            c->x[4] = i;
            c->x[5] = x5;
            c->x[6] = x6;
            c->x[7] = w7;
            c->sp = F;                      /* (its stack arguments are at sp: a callee above left it lower) */
            f_5721dc_orig(c);
            if (!(uint32_t)c->x[0])
                continue;
            /* a hit */
            combat_hit_any = 1;
            const uint32_t saved = L32(x20 + 0x1ec);
            if (L32(F + 0xb4) & (1u << 11))
                rt_st32(GP(x20 + 0x1ec), 1);
            const uint64_t o = L64(x22 + 0x38);
            rt_st64(GP(x20 + 0x1c8), o);
            rt_st64(GP(x20 + 0x238), x22);
            rt_st32(GP(x20 + 0x240), (uint32_t)j);
            rt_st32(GP(x20 + 0x244), (uint32_t)i);
            const uint64_t dd = x20 + 0x1c0;
            if (!(L8(x20 + 0x1f8) & 8)) {
                c->x[0] = o;
                c->x[1] = dd;
                c->x[2] = j;
                c->sp = F;
                f_98375c(c);
            } else {
                rt_st32(GP(o + 0x204), (uint32_t)j);
                const uint64_t r = combat_root(gm_, o, 0x211, 2);
                const uint32_t n = L32(r + 0x1c8);
                int skip = 0;
                if (n) {
                    const uint32_t id = L32(x20 + 0x214);
                    if (L32(r + 0x10c) == id) {
                        skip = 1;
                    } else {
                        uint64_t k = 0, p = r + 0x114;
                        for (;;) {
                            if ((uint64_t)n - 1 == k)
                                break;
                            const uint32_t v = L32(p);
                            p += 8;
                            k++;
                            if (v == id) {
                                skip = k < n;
                                break;
                            }
                        }
                    }
                }
                if (!skip) {
                    c->x[0] = o;
                    c->x[1] = dd;
                    rt_call(c, L64(L64(o) + 0x68));
                    const uint64_t res = c->x[0];
                    const uint64_t x24 = res ? L64(x20 + 0x38) : 0;
                    if (res && x24) {
                        rt_st64(GP(x20 + 0x250), res);
                        const int32_t k = (int32_t)L32(x20 + 0x248);
                        if (k >= 0) {
                            const uint64_t obj = L64(GUEST_IMAGE_BASE + 0x5051d28u + (uint64_t)(int64_t)k * 8 + 8);
                            c->x[0] = obj;
                            c->x[1] = dd;
                            rt_call(c, L64(L64(obj) + 0x1a8));
                        }
                        const uint64_t x0b = L64(x24 + 0x38);
                        if (x0b) {
                            c->x[0] = x0b;
                            c->x[1] = dd;
                            rt_call(c, L64(L64(x0b) + 0x50));
                        }
                        const uint64_t f250 = L64(x20 + 0x250);
                        if (!(f250 & 4)) {
                            rt_st64(GP(x24 + 0x1d8), f250);
                            rt_st32(GP(x24 + 0x200), (uint32_t)j);
                        }
                    }
                }
            }
            rt_st64(GP(x20 + 0x1c8), 0);
            rt_st64(GP(x20 + 0x238), 0);
            rt_st64(GP(x20 + 0x240), 0);
            rt_st32(GP(x20 + 0x1ec), saved);
        }
    }
}

/* ProcessAttackList's defenders: those of B's pools with flag 2 and a shape, their boxes as
 * the loop computes them (n -1: too many, the loop reads them itself) */
/* (as ordered integers: a float's bits with -0 made +0, negatives' magnitude bits flipped, compare
 * as signed ints in the same order as the floats; a NaN box takes the widest range: always a
 * candidate, the exact test is the loop's) */
typedef struct { int32_t xlo, xhi, ylo, yhi; } DefBox;
static inline int32_t fkey(float f, int *nan)
{
    uint32_t b;
    memcpy(&b, &f, 4);
    if ((b & 0x7fffffffu) > 0x7f800000u)
        *nan = 1;
    if (!(b & 0x7fffffffu))
        b = 0;
    return (int32_t)(b ^ ((uint32_t)((int32_t)b >> 31) & 0x7fffffffu));
}
#define DCACHE_MAX 2048
static DefBox dcache[DCACHE_MAX];
static int dcache_n = -1, dcache_dirty = 1;
/* the boxes ordered by xlo, the widest's width (in keys): an attacker [k8, k9] can only touch
 * boxes with k8 - width <= xlo <= k9 (one with a smaller xlo ends before k8), found by bisection
 * (200 attackers a step against 115 boxes on hub_overworld_south: 11k tests, now a few each).
 * A box with a NaN (all of the keys' range) touches every attacker. */
static DefBox dsort[DCACHE_MAX];
static int32_t dsort_xlo[DCACHE_MAX];
static int64_t dcache_w;
static int dcache_all;
/* sorted from the last order (the boxes come in the pools' order and move little between
 * builds: insertion sort of a nearly sorted list, linear) */
static uint16_t dperm[DCACHE_MAX];
static int dperm_n = -1;
static void dcache_sort(void)
{
    dcache_w = 0;
    dcache_all = 0;
    if (dperm_n != dcache_n) {
        for (int i = 0; i < dcache_n; i++)
            dperm[i] = (uint16_t)i;
        dperm_n = dcache_n;
    }
    for (int i = 0; i < dcache_n; i++) {
        const uint16_t pi = dperm[i];
        const DefBox b = dcache[pi];
        if (b.xlo == INT32_MIN && b.xhi == INT32_MAX && b.ylo == INT32_MIN && b.yhi == INT32_MAX)
            dcache_all = 1;
        const int64_t w = (int64_t)b.xhi - b.xlo;
        if (w > dcache_w)
            dcache_w = w;
        int j = i;
        while (j > 0 && dsort[j - 1].xlo > b.xlo) {
            dsort[j] = dsort[j - 1];
            dperm[j] = dperm[j - 1];
            j--;
        }
        dsort[j] = b;
        dperm[j] = pi;
    }
    for (int i = 0; i < dcache_n; i++)
        dsort_xlo[i] = dsort[i].xlo;
}
/* 1: some box overlaps [k8, k9] x [k11, k10] */
static inline int dcache_any(int32_t k8, int32_t k9, int32_t k10, int32_t k11)
{
    if (dcache_all)
        return 1;
    const int64_t lo = (int64_t)k8 - dcache_w;
    int a = 0, b = dcache_n;
    while (a < b) {
        const int m = (a + b) >> 1;
        if ((int64_t)dsort_xlo[m] < lo)
            a = m + 1;
        else
            b = m;
    }
    int any = 0;
    const int a0 = a;
    for (; a < dcache_n && dsort_xlo[a] <= k9; a++) {
        const DefBox *d = &dsort[a];
        if (k8 > d->xhi || k11 > d->yhi || d->ylo > k10)
            continue;
        any = 1;
        break;
    }
    g_calls[22] += (uint32_t)(a - a0);
    return any;
}
static void dcache_build(uint8_t *gm_, uint64_t T, uint64_t B)
{
    dcache_dirty = 0;
    dcache_n = 0;
    const uint64_t bcnt = L64(B + 8);
    if (!bcnt || !L32(T + 0xe4))
        return;
    const uint64_t barr = L64(B);
    const uint64_t bend = (uint32_t)(barr + bcnt * 8);
    uint32_t v9 = L32(T + 0xe4);
    for (uint64_t pp = (uint32_t)barr; pp != bend; pp = (uint32_t)(pp + 8)) {
        if (!v9)
            continue;
        const uint64_t dpool = L64(pp);
        uint64_t dbase0 = L64(dpool + 0x20);
        uint32_t w2 = 0, nw2;
        for (;;) {
            const uint64_t db = L64(L64(dpool) + (uint64_t)w2 * 8);
            if (db != ~0ull) {
                for (int h2 = 0; h2 < 2; h2++) {
                    uint32_t lv = ~(uint32_t)(db >> (h2 * 32));
                    const uint32_t dbase = (uint32_t)(dbase0 + h2 * 32 * 0x28);
                    while (lv) {
                        const uint32_t k = __builtin_ctz(lv);
                        lv &= lv - 1;
                        const uint64_t D = dbase + k * 0x28;
                        const uint8_t *dp = gm_ + (uint32_t)D;
                        if (!(dp[0x20] & 2) || !(rt_ld32(dp + 0x18) | rt_ld32(dp + 0x1c)))
                            continue;
                        if (dcache_n == DCACHE_MAX) {
                            dcache_n = -1;
                            return;
                        }
                        DefBox *d = &dcache[dcache_n++];
                        int nan = 0;
                        {
                            const float t = ldfp(D + 8), h = ldfp(D);
                            d->xlo = fkey(t - h, &nan);
                            d->xhi = fkey(t + h, &nan);
                        }
                        {
                            const float h = ldfp(D + 4), t = ldfp(D + 0xc);
                            d->ylo = fkey(t - h, &nan);
                            d->yhi = fkey(h + t, &nan);
                        }
                        if (nan) {
                            d->xlo = d->ylo = INT32_MIN;
                            d->xhi = d->yhi = INT32_MAX;
                        }
                    }
                }
            }
            dbase0 = (uint32_t)(dbase0 + 0xa00);
            w2++;
            nw2 = L32(T + 0xe4);
            if (w2 == nw2)
                break;
        }
        v9 = nw2;
    }
}
static void process_attack_list(Ctx *c, int dry)
{
    GM_BEGIN;
    dcache_dirty = 1;
    const uint64_t T = c->x[0];
    const uint32_t idx = (uint32_t)c->x[1];
    const uint64_t cnt = L64(T + 0x88);
    if (!cnt || !L32(T + 0xe4))
        return;
    const uint64_t saved_sp = c->sp, saved_fp = c->x[29];
    const uint64_t F = saved_sp - 0x1b0;
    c->sp = F;
    c->x[29] = F + 0x1a0;
    const uint64_t arr = L64(T + 0x80);
    const uint64_t end = (uint32_t)(arr + cnt * 8);
    const uint64_t B = T + (uint64_t)idx * 32 + 0x80;
    uint32_t w9 = 1;
    for (uint64_t cur = (uint32_t)arr; cur != end; cur = (uint32_t)(cur + 8)) {
        if (!w9)
            continue;
        const uint64_t pool = L64(cur);
        uint64_t abase = L64(pool + 0x20);
        uint32_t w = 0, nw;
        for (;;) {
            const uint64_t bits = L64(L64(pool) + (uint64_t)w * 8);
            if (bits != ~0ull) {
                for (int hf = 0; hf < 2; hf++) {
                    uint32_t live = ~(uint32_t)(bits >> (hf * 32));
                    const uint32_t ab = (uint32_t)(abase + hf * 32 * 0x28);
                    while (live) {
                        const uint32_t j = __builtin_ctz(live);
                        live &= live - 1;
                        const uint64_t A = ab + j * 0x28;
                        if (!L64(A + 0x18) || !(L8(A + 0x20) & 1))
                            continue;
                        const uint64_t bcnt = L64(B + 8);
                        if (!bcnt || !L32(T + 0xe4))
                            continue;
                        const float e8 = hexf(0x3f4ccccdu);
                        const float hx = ldfp(A) + e8, hy = ldfp(A + 4) + e8;
                        const float cx = ldfp(A + 8), cy = ldfp(A + 0xc);
                        const float s8 = cx - hx, s9 = hx + cx, s10 = hy + cy, s11 = cy - hy;
                        /* the defenders once (their flags and boxes), until a hit runs game code:
                         * an attacker that touches none of them does nothing in the game's loop */
                        CALLS(19);
                        if (dcache_dirty) {
                            dcache_build(gm_, T, B);
                            g_calls[20] += dcache_n > 0 ? dcache_n : 0;
                            if (dcache_n >= 0)
                                dcache_sort();
                        }
                        if (dcache_n >= 0) {
                            int nan = 0;
                            const int32_t k8 = fkey(s8, &nan), k9 = fkey(s9, &nan), k10 = fkey(s10, &nan),
                                          k11 = fkey(s11, &nan);
                            int any = nan;
                            if (!any)
                                any = dcache_any(k8, k9, k10, k11);
                            if (!any)
                                continue;
                            CALLS(21);
                        }
                        combat_hit_any = 0;
                        const uint64_t barr = L64(B);
                        const uint64_t bend = (uint32_t)(barr + bcnt * 8);
                        uint32_t v9 = L32(T + 0xe4);
                        for (uint64_t pp = (uint32_t)barr; pp != bend; pp = (uint32_t)(pp + 8)) {
                            if (!v9)
                                continue;
                            const uint64_t dpool = L64(pp);
                            uint64_t dbase0 = L64(dpool + 0x20);
                            uint32_t w2 = 0, nw2;
                            for (;;) {
                                const uint64_t db = L64(L64(dpool) + (uint64_t)w2 * 8);
                                if (db != ~0ull) {
                                    for (int h2 = 0; h2 < 2; h2++) {
                                        uint32_t lv = ~(uint32_t)(db >> (h2 * 32));
                                        const uint32_t dbase = (uint32_t)(dbase0 + h2 * 32 * 0x28);
                                        while (lv) {
                                            const uint32_t k = __builtin_ctz(lv);
                                            lv &= lv - 1;
                                            const uint64_t D = dbase + k * 0x28;
                                            const uint8_t *dp = gm_ + (uint32_t)D;
                                            if (!(dp[0x20] & 2) || !(rt_ld32(dp + 0x18) | rt_ld32(dp + 0x1c)))
                                                continue;
                                            {
                                                const float t = ldfp(D + 8), h = ldfp(D);
                                                const float lo = t - h, hi = t + h;
                                                if (s8 > hi || lo > s9)
                                                    continue;
                                            }
                                            {
                                                const float h = ldfp(D + 4), t = ldfp(D + 0xc);
                                                const float lo = t - h, hi = h + t;
                                                if (s11 > hi || lo > s10)
                                                    continue;
                                            }
                                            combat_tail(c, gm_, F, A, D, dry);
                                            if (combat_hit_any)
                                                dcache_dirty = 1;
                                        }
                                    }
                                }
                                dbase0 = (uint32_t)(dbase0 + 0xa00);
                                w2++;
                                nw2 = L32(T + 0xe4);
                                if (w2 == nw2)
                                    break;
                            }
                            v9 = nw2;
                        }
                    }
                }
            }
            abase = (uint32_t)(abase + 0xa00);
            w++;
            nw = L32(T + 0xe4);
            if (w == nw)
                break;
        }
        w9 = nw;
    }
    c->sp = saved_sp;
    c->x[29] = saved_fp;
}

void nat__ZN13CombatManager17ProcessAttackListEi(Ctx *c)
{
    THR_AUDIT(c);
    CALLS(7);
    if (combat_rec_on < 0)
        combat_rec_on = getenv("MINA_VERIFY_COMBAT") != NULL;
    if (combat_rec_on > 0) {
        static uint32_t calls, bad;
        Ctx save = *c;
        phys_rec_n[1] = 0;
        process_attack_list(c, 1);
        *c = save;
        phys_rec_n[0] = 0;
        combat_rec_hit = 0;
        f_986898_orig(c);
        calls++;
        const int n0 = phys_rec_n[0], n1 = phys_rec_n[1];
        /* up to the game's first hit (a hit changes what follows) */
        const int cmp = combat_rec_hit ? n0 : (n0 > n1 ? n0 : n1);
        const int same = (combat_rec_hit ? n1 >= n0 : n0 == n1) &&
                         !memcmp(phys_rec_buf[0], phys_rec_buf[1], sizeof(PhysRec) * (cmp < 512 ? cmp : 512));
        if (!same && bad++ < 20)
            rt_log("[verify] ProcessAttackList differs (%u of %u): game %d checks, mine %d%s\n", bad, calls, n0, n1,
                   combat_rec_hit ? " (game hit)" : "");
        if ((calls & 0x3ff) == 0)
            rt_log("[verify] ProcessAttackList: %u calls checked, %u differ\n", calls, bad);
        return;
    }
    process_attack_list(c, 0);
}

/* ---- ycSpline::GetPos --------------------------------------------------------------------------
 * The point at t (0..1 of the spline's length): the segment from the length
 * table (data+0x28 pairs (length, start), data+0x38 index by length/0x40,
 * data+0x44 the total), then the parameter in it: linear (this+0x78 == 1, or
 * control points on the line at 1/3 and 2/3 within 1e-4) or a bisection on
 * ycBezier::GetLengthAppox to 1e-4; the cubic (segments of 3 points, 0x24
 * bytes, at data+8). The game's operations; the bisection's lengths from
 * bez_len directly (it was ~600 calls through the context a fixed update).
 * MINA_VERIFY_XFORM: checked against the game's code. */
void f_1bdc18_orig(Ctx *c);
static inline uint32_t fcvtzu32(float x)
{
    if (!(x >= 0.0f))
        return 0;
    if (x >= 4294967296.0f)
        return 0xffffffffu;
    return (uint32_t)x;
}
static inline float fabs_g(float v) { return v > 0.0f ? v : -v; }   /* fneg + fcsel gt */
static void spline_pos(uint8_t *gm_, uint64_t S, float t, float out[4])
{
    uint64_t data = S + 0x10;
    const uint64_t p68 = L64(S + 0x68);
    if (p68) {
        const uint64_t d = L64(p68 + 8);
        if (d)
            data = d;
    }
    const uint32_t mode = L8(S + 0x78);
    float u = 1.0f;
    int32_t seg;
    const float eps = hexf(0x38d1b717u), third = hexf(0x3eaaaaabu), two3 = hexf(0x3f2aaaabu);
    float p0x = 0, p0y = 0, p0z = 0, p3x = 0, p3y = 0, p3z = 0;
    uint64_t B = 0;
    int have_pts = 0;
    if (t >= 1.0f) {
        const uint64_t n = L64(data) >> 34;
        seg = n ? (int32_t)((uint32_t)(n - 1) / 3u) - 1 : -1;
        goto eval;
    }
    {
        const uint64_t tab = L64(data + 0x28);
        uint32_t w9 = (uint32_t)(L64(data + 0x30) >> 34) - 1;
        const float unit = ldfp(data + 0x40), total = ldfp(data + 0x44);
        const float target = total * t;
        const uint32_t w10 = fcvtzu32(target / unit);
        const int lo_ = w9 < w10;
        w9 = lo_ ? w9 : w10;
        const float s2 = lo_ ? total : target;
        w9 = L32(L64(data + 0x38) + (uint64_t)w9 * 4);
        float s1, s0;
        for (;;) {
            const uint64_t e = tab + (uint64_t)w9 * 8;
            s1 = ldfp(e);
            s0 = s2 - ldfp(e + 4);
            w9++;
            if (!(s0 > s1))
                break;
        }
        seg = (int32_t)(w9 - 1);
        if (mode != 1) {
            B = L64(data + 8) + (int64_t)seg * 36;
            p3z = ldfp(B + 0x2c);
            p3x = ldfp(B + 0x24);
            p3y = ldfp(B + 0x28);
            p0x = ldfp(B);
            p0y = ldfp(B + 4);
            p0z = ldfp(B + 8);
            have_pts = 1;
            const float dx = p3x - p0x, dy = p3y - p0y;
            int straight = 0;
            if (fabs_g((p0x + dx * third) - ldfp(B + 0xc)) < eps &&
                fabs_g((p0y + dy * third) - ldfp(B + 0x10)) < eps) {
                const float dz = p3z - p0z;
                if (fabs_g((p0z + dz * third) - ldfp(B + 0x14)) < eps &&
                    fabs_g((p0x + dx * two3) - ldfp(B + 0x18)) < eps &&
                    fabs_g((p0y + dy * two3) - ldfp(B + 0x1c)) < eps &&
                    fabs_g((p0z + dz * two3) - ldfp(B + 0x20)) < eps)
                    straight = 1;
            }
            if (!straight) {
                const float s13 = s0 + 0.0f;
                if (!(s13 > 0.0f) && !(s13 != s13)) {     /* b.ls: <= 0 (not NaN) */
                    u = 0.0f;
                    goto cubic;
                }
                float Bf[12];
                memcpy(Bf, GP(B), 48);
                float s8 = bez_len(Bf, 1.0f);
                if (!(s8 > s13) && !(s8 != s8 || s13 != s13)) {
                    u = 1.0f;
                    goto cubic;
                }
                float lo = 0.0f, best = 1.0f, bestlen = hexf(0x7f7fffffu), hi = 1.0f;
                int w8 = 1;
                for (;;) {
                    if (w8 && s8 < bestlen) {
                        const float d = fabs_g(s8 - s13);
                        best = hi;
                        bestlen = s8;
                        if (d < eps) {
                            u = hi;
                            goto eval_pts;
                        }
                    }
                    if (lo >= hi + hexf(0xb8d1b717u)) {
                        u = best;
                        goto eval_pts;
                    }
                    const float mid = lo + (hi - lo) * 0.5f;
                    const float len = bez_len(Bf, mid);
                    const int less = len < s13;          /* mi */
                    w8 = !less;                           /* pl (>= or NaN) */
                    s8 = less ? s8 : len;
                    hi = less ? hi : mid;
                    lo = less ? mid : lo;
                }
            }
        }
        /* linear */
        if (s1 == 0.0f)
            u = 0.0f;
        else
            u = s0 / s1;
    }
eval:
eval_pts:
    B = L64(data + 8) + (int64_t)seg * 36;
    if (mode == 1) {
        const float z0 = ldfp(B + 8);
        const float s2 = u * (ldfp(B + 0x2c) - z0);
        const float x0 = ldfp(B), y0 = ldfp(B + 4);
        out[0] = x0 + (ldfp(B + 0x24) - x0) * u;
        out[1] = y0 + (ldfp(B + 0x28) - y0) * u;
        out[2] = z0 + s2;
        return;
    }
    p0z = ldfp(B + 8);
    p3z = ldfp(B + 0x2c);
    p0x = ldfp(B);
    p0y = ldfp(B + 4);
    p3x = ldfp(B + 0x24);
    p3y = ldfp(B + 0x28);
    have_pts = 1;
cubic:
    (void)have_pts;
    {
        const float v = 1.0f - u;
        const float a = v * (v * v);
        const float s2a = v * 3.0f;
        const float b = (v * s2a) * u;
        const float cc = (s2a * u) * u;
        const float d = (u * u) * u;
        float z = a * p0z;
        z = z + b * ldfp(B + 0x14);
        z = z + cc * ldfp(B + 0x20);
        const float z3 = d * p3z;
        float x = p0x * a, y = p0y * a;
        x = x + ldfp(B + 0xc) * b;
        y = y + ldfp(B + 0x10) * b;
        x = x + ldfp(B + 0x18) * cc;
        y = y + ldfp(B + 0x1c) * cc;
        x = x + p3x * d;
        y = y + p3y * d;
        out[0] = x;
        out[1] = y;
        out[2] = z + z3;
    }
}
void nat__ZNK8ycSpline6GetPosEfb(Ctx *c)
{
    THR_AUDIT(c);
    GM_BEGIN;
    float o[4] = { 0, 0, 0, 0 };
    const float t = c->v[0].f[0];
    spline_pos(gm_, c->x[0], t, o);
    if (verify_xform()) {
        static uint32_t checked, bad;
        Ctx save = *c;
        f_1bdc18_orig(c);
        checked++;
        if ((memcmp(&c->v[0].f[0], &o[0], 4) || memcmp(&c->v[1].f[0], &o[1], 4) || memcmp(&c->v[2].f[0], &o[2], 4)) &&
            bad++ < 10)
            rt_log("[verify] Spline::GetPos differs (%u of %u): %a %a %a / %a %a %a (t %a)\n", bad, checked, o[0], o[1],
                   o[2], c->v[0].f[0], c->v[1].f[0], c->v[2].f[0], t);
        if ((checked & 0xfff) == 0)
            rt_log("[verify] Spline::GetPos: %u calls checked, %u differ\n", checked, bad);
        *c = save;
    }
    memset(&c->v[0], 0, 48);
    c->v[0].f[0] = o[0];
    c->v[0].f[1] = o[1];
    c->v[1].f[0] = o[1];
    c->v[2].f[0] = o[2];
}

/* ---- TileLevelCollision::TileLayerOverlap ------------------------------------------------------
 * The tiles of layer ci+0x1c under a shape's box: the box (by shape type, as
 * in PhysicsManager::Overlap; types without a case keep the registers' values)
 * in the layer's tiles (layer offset L->0x40[l]+0x130, scroll layers[l]+0x68,
 * the world scale at 0x100e14e28, y down), clamped to the layer (+0x80 w,
 * +0x84 h); each non-empty tile (direct, +0x128 of the transform, or by
 * chunk when the layer has them) fills ci (+8 center, +0x20 kind, +0x22/+0x23
 * flips, +0x24 solid) and goes to the callback (cp->0 vtable +0x20, with
 * whether the tile is inside the range's border), which can stop the scan.
 * The game's operations. Verified through Overlap's MINA_VERIFY_PHYS (calls
 * of the callback) and MINA_VERIFY_XFORM (ci compared). */
static inline int32_t fcvtms32(float x)
{
    if (x != x)
        return 0;
    const float f = floorf(x);
    if (f >= 2147483648.0f)
        return 0x7fffffff;
    if (f < -2147483648.0f)
        return (int32_t)0x80000000;
    return (int32_t)f;
}
static inline uint32_t udiv0(uint32_t a, uint32_t b) { return b ? a / b : 0; }   /* arm64 udiv: 0 for /0 */
static void tile_layer_overlap(Ctx *c, int dry)
{
    GM_BEGIN;
    const uint64_t X = c->x[0], CI = c->x[1], CP = c->x[2], SH = c->x[4], POS = c->x[5];
    const uint32_t ty = (uint32_t)c->x[3];
    const uint64_t KA = GUEST_IMAGE_BASE + 0xe14e28u;
    float K = ldfp(KA);
    uint64_t M = L64(L64(X) + 0x10);
    const float tw = (float)L32(M + 8), th = (float)L32(M + 0xc);
    float v2[2] = { (tw * 0.5f) * K, (th * 0.5f) * K };
    stfp(CI + 0x10, v2[0]);
    stfp(CI + 0x14, v2[1]);
    float v3[2] = { c->v[3].f[0], c->v[3].f[1] };
    const uint32_t t1 = ty - 1;
    if (t1 <= 8) {
        if (t1 == 0 || t1 == 8) {
            for (int k = 0; k < 2; k++) {
                float a = ldfp(SH + 4 * k), mn, x2, q;
                if (t1 == 0) {
                    q = a + ldfp(SH + 0xc + 4 * k);
                    mn = gt_sel(q, a, a, q);
                    x2 = a + 0.0f;
                } else {
                    const float b = a;                       /* d3 = [shp] */
                    const float d2 = ldfp(SH + 0x18 + 4 * k);
                    const float lo = gt_sel(d2, b, b, d2);   /* v4 = d2 > b ? b : d2 */
                    x2 = gt_sel(b, d2, b, d2);               /* v2 = b > d2 ? b : d2 */
                    q = ldfp(SH + 0xc + 4 * k);
                    mn = gt_sel(lo, q, q, lo);
                }
                const float hi = gt_sel(q, x2, q, x2);
                v3[k] = (hi - mn) * 0.5f;
                v2[k] = mn + v3[k];
            }
        } else if (t1 == 3) {
            v2[0] = ldfp(SH); v2[1] = ldfp(SH + 4);
            v3[0] = ldfp(SH + 0xc); v3[1] = ldfp(SH + 0x10);
        } else if (t1 == 7) {
            v2[0] = ldfp(SH); v2[1] = ldfp(SH + 4);
            v3[0] = v3[1] = ldfp(SH + 0xc);
        }
    }
    const uint32_t l = L32(CI + 0x1c);
    const uint64_t L0 = L64(X);
    const float px = ldfp(POS), py = ldfp(POS + 4);
    const float lox = (v2[0] - v3[0]) + px, loy = (v2[1] - v3[1]) + py;
    const uint64_t T = L64(L0 + 0x40) + (uint64_t)l * 0x1d8;
    const uint64_t LY = L64(L64(L0 + 0x10) + 0x40) + (uint64_t)l * 0xa8;
    const float ox = ldfp(T + 0x130), oy = ldfp(T + 0x134), sx = ldfp(LY + 0x68), sy = ldfp(LY + 0x6c);
    const float nK = -K;
    const float a4 = (lox - ox) / K - sx, a6 = (loy - oy) / nK - sy;
    const float hix = (v2[0] + v3[0]) + px, hiy = (v2[1] + v3[1]) + py;
    const float a1 = (hix - ox) / K - sx, a2 = (hiy - oy) / nK - sy;
    const int32_t w9 = fcvtms32(a4 / tw), w10 = fcvtms32(a2 / th), w11 = fcvtms32(a1 / tw), w12 = fcvtms32(a6 / th);
    const int32_t lw0 = (int32_t)L32(LY + 0x80), lh0 = (int32_t)L32(LY + 0x84);
    const int32_t x0 = w9 > 0 ? w9 : 0, y0 = w10 > 0 ? w10 : 0;
    const int32_t xm = lw0 > w11 ? w11 : lw0 - 1, ym = lh0 > w12 ? w12 : lh0 - 1;
    if (y0 > ym || x0 > xm)
        return;
    const uint64_t saved_sp = c->sp;
    for (uint32_t y = (uint32_t)y0;; y++) {
        for (uint32_t x = (uint32_t)x0; x != (uint32_t)xm + 1; x++) {
            const uint64_t L1 = L64(X);
            const uint32_t li = L32(CI + 0x1c);
            const uint64_t M1 = L64(L1 + 0x10);
            const uint64_t LY1 = L64(M1 + 0x40) + (uint64_t)li * 0xa8;
            const uint32_t lw = L32(LY1 + 0x80), lh = L32(LY1 + 0x84);
            if (!(lw > x && lh > y))
                continue;
            const uint64_t T1 = L64(L1 + 0x40) + (uint64_t)li * 0x1d8;
            uint64_t tp;
            if (!(L64(LY1 + 0x50) >> 34)) {
                tp = L64(T1 + 0x128) + (uint64_t)(uint32_t)(y * lw + x) * 2;
            } else {
                const uint32_t cw = L32(M1 + 0x10), ch = L32(M1 + 0x14);
                const uint32_t ci = udiv0(cw - 1 + lw, cw) * udiv0(y, ch) + udiv0(x, cw);
                const uint32_t chunk = L32(L64(LY1 + 0x58) + (uint64_t)ci * 4);
                if (chunk == 0xffffffffu)
                    continue;
                const uint32_t off = ((ch - 1) & y) * cw + ((cw - 1) & x);
                tp = L64(T1 + 0x128) + (uint64_t)(uint32_t)(off + chunk) * 2;
            }
            if (!tp)
                continue;
            const uint32_t tile = rt_ld16(GP(tp));
            if (!tile)
                continue;
            const float ftw = (float)L32(M1 + 8), fth = (float)L32(M1 + 0xc);
            float cx = 0.5f * ftw + (float)(int32_t)x * ftw;
            float cy = (float)(int32_t)y * fth + 0.5f * fth;
            stfp(CI + 8, cx);
            stfp(CI + 0xc, cy);
            const uint64_t LY2 = L64(L64(L64(X) + 0x10) + 0x40) + (uint64_t)li * 0xa8;
            const float K2 = ldfp(KA);
            cx = (cx + ldfp(LY2 + 0x68)) * K2;
            cy = (cy + ldfp(LY2 + 0x6c)) * -K2;
            const uint64_t T2 = L64(L64(X) + 0x40) + (uint64_t)li * 0x1d8;
            cx = cx + ldfp(T2 + 0x130);
            cy = cy + ldfp(T2 + 0x134);
            stfp(CI + 8, cx);
            stfp(CI + 0xc, cy);
            *(uint8_t *)GP(CI + 0x22) = (tile >> 14) & 1;
            *(uint8_t *)GP(CI + 0x23) = (uint8_t)(tile >> 15);
            const uint64_t def = L64(M1 + 0x80) + (uint64_t)(tile & 0x3fff) * 6;
            rt_st16(GP(CI + 0x20), rt_ld16(GP(def - 2)));
            *(uint8_t *)GP(CI + 0x24) = (int16_t)rt_ld16(GP(def - 6)) == -1;
            const int inner = x > (uint32_t)x0 && (int32_t)x < xm && y > (uint32_t)y0 && (int32_t)y < ym;
            if (dry) {
                phys_rec(1, L32(CI + 8), L32(CI + 0xc), L32(CI + 0x20) & 0xffffff, (uint32_t)inner | (uint32_t)L8(CI + 0x24) << 8);
                continue;
            }
            const uint64_t cb = L64(CP);
            c->x[0] = cb;
            c->x[1] = CI;
            c->x[2] = (uint32_t)inner;
            c->x[3] = POS;
            c->x[4] = ty;
            c->x[5] = SH;
            c->sp = saved_sp - 0xa0;
            rt_call(c, L64(L64(cb) + 0x20));
            c->sp = saved_sp;
            if ((uint32_t)c->x[0] & 1)
                return;
        }
        if ((int32_t)y == ym)
            return;
    }
}

/* ---- World::UpdateSpawnManager ----------------------------------------------------------------
 * Every spawn manager of the level's tile components: the camera's region
 * (SM+0xa4.., active area A/B, camera margins D), then each spawn record
 * (pool slots: records of 0x40 at P+0x36080, spawn points of 0xd8 at P+0x80,
 * 64 to a word of the free bitmap at P): by state (0 waiting, 2, 3) and kind,
 * distance tests against the active area and the camera, then IsEventReady
 * and Spawn, or the kill of what it spawned. ~2900 records a fixed update in
 * astralOrrery; the recompiled code spent ~190 instructions on each. The
 * game's operations, writes and calls in order (w1 of Spawn is what the last
 * call left, as in the game).
 * MINA_VERIFY_SPAWN=1: the game's code runs with its calls recorded (arguments
 * and results); the records go back to before it, this one runs on them with
 * the recorded results instead of the calls, and both outcomes are compared
 * (slots handed to a call aside: the call's own effects are not replayed);
 * the game's outcome stays. */
void f_b66874_orig(Ctx *c);
void f_ac3554_orig(Ctx *c); /* SpawnManager::SpawnPersistentEntities */
void f_a7692c_orig(Ctx *c); /* SaveSlot::UpdateMode */
void f_ac4b18_orig(Ctx *c); /* SpawnPoint::IsEventReady */
void f_ac4f3c_orig(Ctx *c); /* SpawnPoint::Spawn */
void f_9ae200_orig(Ctx *c); /* GameComponent::Kill */
void f_ac5a70_orig(Ctx *c); /* SpawnPoint::DisownParent */
void f_ac52b8_orig(Ctx *c); /* SpawnPoint::IsEntityPermanentKilled */
void f_615680_orig(Ctx *c); /* PropUtil::GetPropertyExists */
enum { SPC_READY = 1, SPC_SPAWN, SPC_KILL, SPC_DISOWN, SPC_PERMKILLED, SPC_PROP, SPC_PERSIST, SPC_MODE, SPC_VCALL };
typedef struct { uint32_t id; uint64_t a0, a1, r0, r1; uint32_t d0, d1; } SpCall;
static SpCall sp_trace[2048];
static uint32_t sp_vcall_unver;
static int sp_n, sp_pos, sp_mode, sp_bad, sp_unverifiable;   /* sp_mode: 1 recording (the game's code), 2 replaying */
static int sp_depth;        /* only the calls the function itself makes (not those inside them) */
/* MINA_VERIFY_SPAWN=2: what each call of the game's run changed in the compared regions (the
 * managers' heads and pools), recorded as runs of bytes [d0, d1) in sp_dbuf, and written again
 * when the native's replay reaches the same call: the native goes on through the whole function
 * on the state the game's code saw, and every byte is compared (nothing handed to a call set
 * aside). A call whose changes do not fit makes the call unverifiable (counted). */
typedef struct { uint64_t addr; uint32_t len; uint8_t *pre, *game; } SpSnap;
static int sp_delta;
static const SpSnap *sp_sn;
static int sp_nsn;
static uint8_t *sp_tmp, *sp_dbuf;
static uint32_t sp_dn, sp_dover;
enum { SP_DBUF = 8u << 20 };
static void sp_delta_pre(void)
{
    uint8_t *gm_ = g_mem;
    uint32_t o = 0;
    for (int i = 0; i < sp_nsn; i++) {
        memcpy(sp_tmp + o, GP(sp_sn[i].addr), sp_sn[i].len);
        o += sp_sn[i].len;
    }
}
static void sp_delta_post(int k)
{
    uint8_t *gm_ = g_mem;
    const uint32_t d0 = sp_dn;
    uint32_t o = 0;
    for (int i = 0; i < sp_nsn; i++) {
        const uint8_t *now = GP(sp_sn[i].addr), *was = sp_tmp + o;
        const uint32_t len = sp_sn[i].len;
        if (!memcmp(now, was, len)) {
            o += len;
            continue;
        }
        for (uint32_t b = 0; b < len;) {
            if ((b & 255) == 0 && b + 256 <= len && !memcmp(now + b, was + b, 256)) {
                b += 256;
                continue;
            }
            if (now[b] == was[b]) {
                b++;
                continue;
            }
            uint32_t e = b + 1;
            while (e < len && (now[e] != was[e] || (e + 8 < len && memcmp(now + e, was + e, 8)))) e++;
            const uint32_t n = e - b;
            if (sp_dn + 8 + n + 3 > SP_DBUF) {
                sp_dover++;
                sp_unverifiable = 1;
                return;
            }
            const uint32_t a = (uint32_t)(sp_sn[i].addr + b);
            memcpy(sp_dbuf + sp_dn, &a, 4);
            memcpy(sp_dbuf + sp_dn + 4, &n, 4);
            memcpy(sp_dbuf + sp_dn + 8, now + b, n);
            sp_dn += (8 + n + 3) & ~3u;
            b = e;
        }
        o += len;
    }
    if (k >= 0) {
        sp_trace[k].d0 = d0;
        sp_trace[k].d1 = sp_dn;
    }
}
static void sp_delta_apply(const SpCall *t)
{
    uint8_t *gm_ = g_mem;
    for (uint32_t q = t->d0; q < t->d1;) {
        uint32_t a, n;
        memcpy(&a, sp_dbuf + q, 4);
        memcpy(&n, sp_dbuf + q + 4, 4);
        memcpy(GP(a), sp_dbuf + q + 8, n);
        q += (8 + n + 3) & ~3u;
    }
}
#define SP_WRAP(name, orig, id)                                    \
    void name(Ctx *c)                                              \
    {                                                              \
        if (sp_mode != 1 || sp_depth) {                            \
            orig(c);                                               \
            return;                                                \
        }                                                          \
        const int k_ = sp_n < 2048 ? sp_n++ : -1;                  \
        if (k_ < 0)                                                \
            sp_unverifiable = 1;                                   \
        else                                                       \
            sp_trace[k_] = (SpCall){ id, c->x[0], c->x[1], 0, 0, 0, 0 }; \
        if (sp_delta)                                              \
            sp_delta_pre();                                        \
        sp_depth++;                                                \
        orig(c);                                                   \
        sp_depth--;                                                \
        if (k_ >= 0) {                                             \
            sp_trace[k_].r0 = c->x[0];                             \
            sp_trace[k_].r1 = c->x[1];                             \
        }                                                          \
        if (sp_delta)                                              \
            sp_delta_post(k_);                                     \
    }
SP_WRAP(nat__ZN10SpawnPoint12IsEventReadyEfPNS_8CoreDataEPS_P11WorldRegion, f_ac4b18_orig, SPC_READY)
SP_WRAP(nat__ZN10SpawnPoint5SpawnEb, f_ac4f3c_orig, SPC_SPAWN)
SP_WRAP(nat__ZN13GameComponent4KillEv, f_9ae200_orig, SPC_KILL)
SP_WRAP(nat__ZN10SpawnPoint12DisownParentEv, f_ac5a70_orig, SPC_DISOWN)
SP_WRAP(nat__ZN10SpawnPoint23IsEntityPermanentKilledEb, f_ac52b8_orig, SPC_PERMKILLED)
SP_WRAP(nat__ZN8PropUtil17GetPropertyExistsEPK11ycDataArrayI20ycTileLevel2PropertyEPKc, f_615680_orig, SPC_PROP)
SP_WRAP(nat__ZN12SpawnManager23SpawnPersistentEntitiesEv, f_ac3554_orig, SPC_PERSIST)
SP_WRAP(nat__ZN8SaveSlot10UpdateModeE20ycTileLevel2ModeFlagb, f_a7692c_orig, SPC_MODE)
/* ---- MINA_SPAWN_STATS=1: what the spawn manager creates and destroys, and what it costs ------------
 * Each SpawnPoint::Spawn and GameComponent::Kill the spawn manager calls is timed (us), with what ran
 * inside it counted and timed apart: malloc/calloc (0), free/delete (1), RecalcWorldTransform (2),
 * ycUpdateQueue::Add (3), Remove(callback) (4), Remove(item) (5), ShadowComponent's constructor
 * (6; nested ones counted in their own too). Per type (the spawn point's +0xa4) and class (the
 * spawned entity's or killed component's vtable, a guest address - 0xff000000 + 0x100000000 in
 * the game's symbols), the lifetime in frames from a record's spawn to its kill. Logged every 100
 * frames: counts a frame, min and median of each (Vita3K's clock jumps ~1.3 ms in some samples:
 * the median and the minimum, not the mean). */
int g_sp_in;                     /* inside a Spawn (2) or Kill (3) of the spawn manager */
enum { SPX_N = 7 };
static uint32_t spx_n[SPX_N];
static uint64_t spx_us[SPX_N];
uint64_t spx_now(void) { return now_us(); }
void spx_note(int k, uint64_t t0)
{
    spx_n[k]++;
    spx_us[k] += now_us() - t0;
}
typedef struct { uint8_t kill; uint32_t type, vt, us; uint16_t n[SPX_N]; uint32_t kus[SPX_N]; } SpxSample;
enum { SPX_SAMPLES = 2048 };
static SpxSample spx_s[SPX_SAMPLES];
static uint32_t spx_ns, spx_frame0, spx_spawns, spx_kills;
static uint64_t sp_cur_R;        /* the record sp_slot is on */
/* ycUpdateQueue::Remove(item)'s moves of the rest of its page: [queue not updating, updating] */
static uint32_t spx_mm_n[2], spx_mm_max;
/* ShadowComponent's constructor anywhere: calls, RecalcWorldTransforms inside, [not, inside] World::UpdateSpawnManager */
static uint32_t spx_shadow[2], spx_shadow_uq[2];
static uint64_t spx_mm_b[2];
typedef struct { uint32_t type, vt, spawns, kills; } SpxType;
static SpxType spx_t[64];
static int spx_nt;
static uint32_t spx_life[9];     /* 0, 1, 2-3, 4-7, 8-15, 16-31, 32-63, 64+, not seen spawned */
static struct { uint32_t R, frame; } spx_born[4096];
static int spx_cmp(const void *a, const void *b)
{
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}
static void spx_type(uint32_t type, uint32_t vt, int kill)
{
    int i;
    for (i = 0; i < spx_nt; i++)
        if (spx_t[i].type == type && spx_t[i].vt == vt)
            break;
    if (i == spx_nt) {
        if (spx_nt == 64)
            return;
        spx_t[spx_nt++] = (SpxType){ type, vt, 0, 0 };
    }
    if (kill)
        spx_t[i].kills++;
    else
        spx_t[i].spawns++;
}
static void spx_report(void)
{
    const uint32_t fr = g_frames_mono - spx_frame0;
    rt_log("[spawn] %u frames: update queue removals moving the rest of their page: %.1f a frame (%.0f bytes) with "
           "no update running, %.1f (%.0f bytes) during one; at most %u bytes\n", fr, (double)spx_mm_n[0] / fr,
           (double)spx_mm_b[0] / fr, (double)spx_mm_n[1] / fr, (double)spx_mm_b[1] / fr, spx_mm_max);
    rt_log("[spawn] %u frames: ShadowComponent constructed %.2f a frame (%.2f in UpdateSpawnManager's callback), "
           "%.2f RecalcWorldTransforms in them a frame\n", fr, (double)spx_shadow[0] / fr, (double)spx_shadow_uq[1] / fr,
           (double)spx_shadow[1] / fr);
    rt_log("[spawn] %u frames: RecalcWorldTransform %.1f a frame, %.1f with UpdateSpawnManager's callback marked, %.1f "
           "inside its native\n", fr, (double)spx_rwt_all / fr, (double)spx_rwt_uq / fr, (double)spx_rwt_spm / fr);
    spx_rwt_all = spx_rwt_uq = spx_rwt_spm = 0;
    memset(spx_shadow, 0, sizeof spx_shadow);
    memset(spx_shadow_uq, 0, sizeof spx_shadow_uq);
    memset(spx_mm_n, 0, sizeof spx_mm_n);
    memset(spx_mm_b, 0, sizeof spx_mm_b);
    spx_mm_max = 0;
    rt_log("[spawn] %u frames: %.2f spawns a frame, %.2f kills a frame; lifetimes (frames) 0:%u 1:%u 2-3:%u 4-7:%u "
           "8-15:%u 16-31:%u 32-63:%u 64+:%u unknown:%u\n", fr, (double)spx_spawns / fr, (double)spx_kills / fr,
           spx_life[0], spx_life[1], spx_life[2], spx_life[3], spx_life[4], spx_life[5], spx_life[6], spx_life[7],
           spx_life[8]);
    for (int k = 0; k < 10; k++) {
        int b = -1;
        for (int i = 0; i < spx_nt; i++)
            if (spx_t[i].spawns + spx_t[i].kills && (b < 0 || spx_t[i].spawns + spx_t[i].kills > spx_t[b].spawns + spx_t[b].kills))
                b = i;
        if (b < 0)
            break;
        rt_log("[spawn]   type %#x class vtable %#x: %.2f spawns, %.2f kills a frame\n", spx_t[b].type, spx_t[b].vt,
               (double)spx_t[b].spawns / fr, (double)spx_t[b].kills / fr);
        spx_t[b].spawns = spx_t[b].kills = 0;
    }
    static const char *const nm[SPX_N] = { "malloc", "free", "RWT", "UQ Add", "UQ Remove(cb)", "UQ Remove(item)", "ShadowComponent()" };
    static uint32_t v[SPX_SAMPLES];
    for (int kill = 0; kill < 2; kill++) {
        uint32_t n = 0;
        for (uint32_t i = 0; i < spx_ns && i < SPX_SAMPLES; i++)
            if (spx_s[i].kill == kill)
                v[n++] = spx_s[i].us;
        if (!n)
            continue;
        qsort(v, n, 4, spx_cmp);
        rt_log("[spawn]   %s: %u timed, us min %u median %u\n", kill ? "Kill" : "Spawn", n, v[0], v[n / 2]);
        for (int k = 0; k < SPX_N; k++) {
            uint32_t m = 0, cnt = 0;
            for (uint32_t i = 0; i < spx_ns && i < SPX_SAMPLES; i++)
                if (spx_s[i].kill == kill) {
                    v[m++] = spx_s[i].kus[k];
                    cnt += spx_s[i].n[k];
                }
            if (!cnt)
                continue;
            qsort(v, m, 4, spx_cmp);
            uint32_t m2 = 0;
            static uint32_t w[SPX_SAMPLES];
            for (uint32_t i = 0; i < spx_ns && i < SPX_SAMPLES; i++)
                if (spx_s[i].kill == kill)
                    w[m2++] = spx_s[i].n[k];
            qsort(w, m2, 4, spx_cmp);
            rt_log("[spawn]     %-18s %.2f calls each (median %u), us median %u, min %u\n", nm[k], (double)cnt / m, w[m2 / 2],
                   v[m / 2], v[0]);
        }
    }
    spx_ns = spx_spawns = spx_kills = 0;
    memset(spx_life, 0, sizeof spx_life);
    spx_frame0 = g_frames_mono;
}
static void spx_call(Ctx *c, uint32_t id, void (*fn)(Ctx *))
{
    GM_BEGIN;
    if (g_frames_mono - spx_frame0 >= 100 && spx_ns)
        spx_report();
    const int kill = id == SPC_KILL;
    const uint64_t x0 = c->x[0];
    const uint32_t type = kill ? 0 : rt_ld32(GP(x0 + 0xa4));
    const uint32_t vt_before = kill ? (uint32_t)lp(x0) : 0;
    uint32_t n0[SPX_N];
    uint64_t u0[SPX_N];
    memcpy(n0, spx_n, sizeof n0);
    memcpy(u0, spx_us, sizeof u0);
    const int was = g_sp_in;
    g_sp_in = kill ? 3 : 2;
    const uint64_t t0 = now_us();
    fn(c);
    const uint64_t t1 = now_us();
    g_sp_in = was;
    const uint32_t vt = kill ? vt_before : (lp(x0 + 0x38) ? (uint32_t)lp(lp(x0 + 0x38)) : 0);
    spx_type(type, vt, kill);
    const uint32_t R = (uint32_t)sp_cur_R, h = (R >> 6) * 2654435761u >> 20;
    if (kill) {
        spx_kills++;
        int b = 8;
        if (spx_born[h].R == R && R) {
            const uint32_t life = g_frames_mono - spx_born[h].frame;
            b = life == 0 ? 0 : life == 1 ? 1 : life < 4 ? 2 : life < 8 ? 3 : life < 16 ? 4 : life < 32 ? 5 : life < 64 ? 6 : 7;
            spx_born[h].R = 0;
        }
        spx_life[b]++;
    } else {
        spx_spawns++;
        spx_born[h].R = R;
        spx_born[h].frame = g_frames_mono;
    }
    if (spx_ns < SPX_SAMPLES) {
        SpxSample *s = &spx_s[spx_ns];
        s->kill = (uint8_t)kill;
        s->type = type;
        s->vt = vt;
        s->us = (uint32_t)(t1 - t0);
        for (int k = 0; k < SPX_N; k++) {
            s->n[k] = (uint16_t)(spx_n[k] - n0[k]);
            s->kus[k] = (uint32_t)(spx_us[k] - u0[k]);
        }
    }
    spx_ns++;
}
static inline int spx_on(void)
{
    if (__builtin_expect(g_sp_stats < 0, 0)) {
        g_sp_stats = getenv("MINA_SPAWN_STATS") != NULL;
        if (g_sp_stats)
            rt_log("[spawn] counting the spawn manager's spawns and kills (MINA_SPAWN_STATS)\n");
    }
    return g_sp_stats;
}
static void sp_dbg_dump(uint64_t R);
/* a call of the native: the function, or the recorded result when replaying */
/* MINA_SPM_PROF=1 (the icount Vita3K): World::UpdateSpawnManager's records by state and kind, in
 * guest instructions: each record's own (sp_slot, its calls apart) and the calls' by id; and
 * per record, whether its 0x40 bytes and its spawn point's 0xd8 and its outcome (state after,
 * the calls made) are those of the previous fixed update. Logged every 64 updates. */
static int g_spm_prof = -1;
static uint64_t spm_call_ic[16], spm_call_n[16], spm_call_max[16];
static uint64_t spm_rec_ic[5][16], spm_rec_n[5][16];
static uint32_t spm_ncalls;
/* the record table: R -> hash of its bytes and the outcome at the last update */
typedef struct { uint32_t R, h, o, gen; } SpmEnt;
enum { SPM_TAB = 16384 };
static SpmEnt spm_tab[SPM_TAB];
static uint32_t spm_gen;
static uint64_t spm_same_in[5], spm_same_all[5], spm_seen[5];
static uint32_t spm_hash(const uint8_t *p, uint32_t n)
{
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < n; i++)
        h = (h ^ p[i]) * 16777619u;
    return h;
}
static uint64_t spm_call_tot;
static void spm_call_note(uint32_t id, uint64_t ic)
{
    spm_call_tot += ic;
    spm_ncalls++;
    id &= 15;
    spm_call_ic[id] += ic;
    spm_call_n[id]++;
    if (ic > spm_call_max[id])
        spm_call_max[id] = ic;
}
static void spm_rec(uint8_t *gm_, uint64_t R, uint64_t SPt, uint32_t st0, uint32_t kind, uint64_t ic, uint32_t calls, uint32_t hin)
{
    const uint32_t s = st0 < 4 ? st0 : 4, k = kind < 15 ? kind : 15;
    spm_rec_ic[s][k] += ic;
    spm_rec_n[s][k]++;
    const uint32_t o = L32(R) * 131u + calls * 7u + L8(R + 4);
    uint32_t i = (uint32_t)(R >> 6) & (SPM_TAB - 1);
    for (int p = 0; p < 64; p++, i = (i + 1) & (SPM_TAB - 1)) {
        SpmEnt *e = &spm_tab[i];
        if (e->R == (uint32_t)R || !e->R) {
            if (e->R == (uint32_t)R && e->gen + 1 == spm_gen) {
                spm_seen[s]++;
                if (e->h == hin) {
                    spm_same_in[s]++;
                    if (e->o == o)
                        spm_same_all[s]++;
                }
            }
            *e = (SpmEnt){ (uint32_t)R, hin, o, spm_gen };
            return;
        }
    }
    (void)SPt;
}
static void spm_log(void)
{
    if ((++spm_gen & 63) != 0)
        return;
    static const char *const sn[5] = { "state 0", "state 1", "state 2", "state 3", "other" };
    uint64_t tot = 0, totc = 0;
    for (int s = 0; s < 5; s++)
        for (int k = 0; k < 16; k++)
            tot += spm_rec_ic[s][k];
    for (int k = 0; k < 16; k++)
        totc += spm_call_ic[k];
    rt_log("[spm-prof] 64 updates: records' own %.0f a update, calls %.0f a update\n", tot / 64.0, totc / 64.0);
    for (int s = 0; s < 5; s++)
        for (int k = 0; k < 16; k++)
            if (spm_rec_n[s][k])
                rt_log("[spm-prof]   %s kind %2d: %7.1f a update, %5.1f instructions each\n", sn[s], k,
                       spm_rec_n[s][k] / 64.0, (double)spm_rec_ic[s][k] / spm_rec_n[s][k]);
    static const char *const cn[10] = { "?", "IsEventReady", "Spawn", "Kill", "DisownParent", "PermKilled", "GetPropertyExists",
                                        "SpawnPersistent", "UpdateMode", "vcall" };
    for (int k = 0; k < 10; k++)
        if (spm_call_n[k])
            rt_log("[spm-prof]   call %-18s %7.1f a update, %8.0f instructions each (max %llu)\n", cn[k], spm_call_n[k] / 64.0,
                   (double)spm_call_ic[k] / spm_call_n[k], (unsigned long long)spm_call_max[k]);
    for (int s = 0; s < 5; s++)
        if (spm_seen[s])
            rt_log("[spm-prof]   %s: of %llu seen the update before, bytes the same %.1f%%, bytes and outcome the same %.1f%%\n",
                   sn[s], (unsigned long long)spm_seen[s], 100.0 * spm_same_in[s] / spm_seen[s],
                   100.0 * spm_same_all[s] / spm_seen[s]);
    memset(spm_rec_ic, 0, sizeof spm_rec_ic);
    memset(spm_rec_n, 0, sizeof spm_rec_n);
    memset(spm_call_ic, 0, sizeof spm_call_ic);
    memset(spm_call_n, 0, sizeof spm_call_n);
    memset(spm_call_max, 0, sizeof spm_call_max);
    memset(spm_seen, 0, sizeof spm_seen);
    memset(spm_same_in, 0, sizeof spm_same_in);
    memset(spm_same_all, 0, sizeof spm_same_all);
}
#if defined(MINA_PROFILE)
int cp_window(Ctx *c, const char *what, void (*fn)(Ctx *));
/* MINA_CP_CB=<the callback's Mac address, e.g. 0x10071fab4>: the call profile of each call the update
 * queue makes of it (a -DMINA_PROFILE=ON build, the icount Vita3K) */
static uint64_t cp_cb = ~0ull, cp_cb_fn;
static int cp_cb_on(uint64_t fn)
{
    if (__builtin_expect(cp_cb == ~0ull, 0)) {
        const char *e = getenv("MINA_CP_CB");
        cp_cb = e ? strtoull(e, NULL, 0) - 0xff000000ull : 0;
    }
    return cp_cb && fn == cp_cb;
}
static void cp_cb_run(Ctx *c) { rt_call(c, cp_cb_fn); }
static void cp_cb_call(Ctx *c, uint64_t fn)
{
    static char what[40];
    if (!what[0])
        snprintf(what, sizeof what, "callback %#llx", (unsigned long long)(fn + 0xff000000ull));
    extern int g_cp_arm;
    cp_cb_fn = fn;
    g_cp_arm = (int)(g_fixed_mono & 1);     /* (on and off by fixed updates: all of one's calls alike) */
    const int done = cp_window(c, what, cp_cb_run);
    g_cp_arm = -1;
    if (!done)
        rt_call(c, fn);
}
/* MINA_CPCB=<the Mac address of an update queue callback, e.g. 0x100a711fc> (a -DMINA_PROFILE=ON
 * build, the icount Vita3K; MINA_CP=-1 turns the call profile on): the call profile of that callback's
 * calls, by turns with and without. MINA_CPCB=any: of every callback the loop does not send to a
 * native, a window each (MINA_CP_WINDOWS: windows counted a report). A list (comma-separated
 * addresses): one at a time, the next after each report (2 x MINA_CP_WINDOWS windows), round. */
static uint64_t cpcb_fn = 1;
static char cpcb_what[48];
static uint64_t cpcb_cur;
static uint64_t cpcb_list[16];
static int cpcb_nlist, cpcb_at;
static uint32_t cpcb_wins, cpcb_per;
static void cpcb_call(Ctx *c) { rt_call(c, cpcb_cur); }
static int cpcb_window(Ctx *c)
{
    const int r = cp_window(c, cpcb_what, cpcb_call);
    if (r && cpcb_nlist > 1 && ++cpcb_wins == 2 * cpcb_per) {
        cpcb_wins = 0;
        cpcb_at = (cpcb_at + 1) % cpcb_nlist;
        cpcb_fn = cpcb_list[cpcb_at];
        snprintf(cpcb_what, sizeof cpcb_what, "callback %#llx", (unsigned long long)(cpcb_fn + 0xff000000ull));
    }
    return r;
}
static int cpcb_match(uint64_t fn)
{
    if (cpcb_fn == 1) {     /* (the first call: the environment is read by then) */
        const char *e = getenv("MINA_CPCB");
        cpcb_fn = !e ? 0 : !strcmp(e, "any") ? ~0ull : strtoull(e, NULL, 0) - 0xff000000ull;
        snprintf(cpcb_what, sizeof cpcb_what, "callback %s", e ? e : "-");
        if (e && strchr(e, ',')) {
            for (const char *q = e; q && *q && cpcb_nlist < 16; q = strchr(q, ',') ? strchr(q, ',') + 1 : NULL)
                cpcb_list[cpcb_nlist++] = strtoull(q, NULL, 0) - 0xff000000ull;
            const char *w = getenv("MINA_CP_WINDOWS");
            cpcb_per = w && strtoul(w, NULL, 0) ? (uint32_t)strtoul(w, NULL, 0) : 32;
            cpcb_fn = cpcb_list[0];
            snprintf(cpcb_what, sizeof cpcb_what, "callback %#llx", (unsigned long long)(cpcb_fn + 0xff000000ull));
        }
    }
    cpcb_cur = fn;
    extern Ctx *volatile g_cp_ctx;
    if (g_cp_ctx)       /* (inside a window: counted with it) */
        return 0;
    /* any: not World::Update, whose queue's callbacks have windows of their own */
    return fn == cpcb_fn || (cpcb_fn == ~0ull && fn != 0x1b5d3a8u);     /* (any: every callback not sent to a native) */
}
#endif
static void sp_call(Ctx *c, uint32_t id, void (*fn)(Ctx *))
{
#if defined(MINA_PROFILE)
    {   /* MINA_CP=<type> (a -DMINA_PROFILE=ON build, the icount Vita3K): the call profile of the
         * spawn manager's SpawnPoint::Spawn of that spawn type (+0xa4), by turns with and without */
        static int cpt = -2;
        if (cpt == -2) {
            const char *e = getenv("MINA_CP");
            cpt = e ? (int)strtol(e, NULL, 0) : -1;
        }
        if (__builtin_expect(cpt >= 0, 0) && id == SPC_SPAWN && sp_mode != 2 &&
            (int)rt_ld32(g_mem + (uint32_t)(c->x[0] + 0xa4)) == cpt && cp_window(c, "SpawnPoint::Spawn", fn))
            return;
    }
#endif
    if (sp_mode != 2) {
        if (__builtin_expect(g_spm_prof > 0, 0)) {
            const uint64_t ic0 = v3k_icount();
            if (__builtin_expect(g_sp_stats != 0, 0) && (id == SPC_SPAWN || id == SPC_KILL) && spx_on())
                spx_call(c, id, fn);
            else
                fn(c);
            spm_call_note(id, v3k_icount() - ic0);
            return;
        }
        if (__builtin_expect(g_sp_stats != 0, 0) && (id == SPC_SPAWN || id == SPC_KILL) && spx_on()) {
            spx_call(c, id, fn);
            return;
        }
        fn(c);
        return;
    }
    if (sp_unverifiable) {      /* past a call whose effects are not replayed: nothing more to compare */
        c->x[0] = 0;
        return;
    }
    if (sp_pos < sp_n && sp_trace[sp_pos].id == id && sp_trace[sp_pos].a0 == c->x[0] &&
        (id == SPC_SPAWN || id == SPC_KILL || id == SPC_DISOWN || id == SPC_PERSIST || sp_trace[sp_pos].a1 == c->x[1])) {
        c->x[0] = sp_trace[sp_pos].r0;
        c->x[1] = sp_trace[sp_pos].r1;
        if (sp_delta) {         /* MINA_VERIFY_SPAWN=2: the call's changes written again */
            sp_delta_apply(&sp_trace[sp_pos]);
            sp_pos++;
            return;
        }
        sp_pos++;
        /* what Spawn, Kill, DisownParent and the persistent spawns change is not replayed */
        if (id == SPC_SPAWN || id == SPC_KILL || id == SPC_DISOWN || id == SPC_PERSIST)
            sp_unverifiable = 1;
        return;
    }
    if (!sp_bad++) {
        rt_log("[verify] UpdateSpawnManager: call %d (id %u x0 %#llx) where the game made %d (id %u x0 %#llx)\n", sp_pos,
               id, (unsigned long long)c->x[0], sp_pos, sp_pos < sp_n ? sp_trace[sp_pos].id : 0,
               (unsigned long long)(sp_pos < sp_n ? sp_trace[sp_pos].a0 : 0));
        for (int k = 0; k < sp_n && k < 8; k++)
            rt_log("  game %d: id %u x0 %#llx x1 %#llx -> %#llx\n", k, sp_trace[k].id, (unsigned long long)sp_trace[k].a0,
                   (unsigned long long)sp_trace[k].a1, (unsigned long long)sp_trace[k].r0);
        if (id == SPC_READY)
            sp_dbg_dump(c->x[0]);
    }
    c->x[0] = 0;
}
#define SPCALL(id, fn) sp_call(c, (id), (fn))

typedef struct {
    float Ax, Ay, Bx, By, Dx, Dy, Z, camx, camy, e0, e4;
    const float *lofs;      /* the game's array on its stack (an index past what was copied reads what is there) */
} SpRegion;
/* |v| as the game's (v > 0 ? v : -v) is only ever compared: fabs is the same there (+0 and -0
 * compare equal, a NaN compares false whatever its sign) and one instruction */
static inline float sp_abs(float v) { return __builtin_fabsf(v); }
/* a record's float (records: 0x40 bytes in pages from the heap, 4-byte aligned) */
#define SPF(a) ldfa((const uint8_t *)GP(a))
static const void *sp_dbg_region;
static void sp_dbg_dump(uint64_t R)
{
    uint8_t *gm_ = g_mem;
    rt_log("  record: state %u kind %u mask %#llx li %u pos %a %a r1c %a r20 %a r24 %a r28 %a\n", L32(R), L8(R + 4),
           (unsigned long long)L64(R + 8), L8(R + 0x2c), SPF(R + 0x10), SPF(R + 0x14), SPF(R + 0x1c), SPF(R + 0x20),
           SPF(R + 0x24), SPF(R + 0x28));
    const SpRegion *g = sp_dbg_region;
    if (g)
        rt_log("  region: A %a %a B %a %a D %a %a cam %a %a e %a %a\n", g->Ax, g->Ay, g->Bx, g->By, g->Dx, g->Dy, g->camx,
               g->camy, g->e0, g->e4);
}
/* the record's position (+ its layer's offset) in the active area A/B */
static inline int sp_in_area(uint8_t *gm_, uint64_t R, const SpRegion *g)
{
    float x = SPF(R + 0x10), y = SPF(R + 0x14);
    const uint32_t li = L8(R + 0x2c);
    if (li != 0xff) {
        x = x + g->lofs[2 * li];
        y = y + g->lofs[2 * li + 1];
    }
    if (sp_abs((x + SPF(R + 0x1c)) - g->Ax) > SPF(R + 0x24) + g->Bx)
        return 0;
    if (sp_abs((y + SPF(R + 0x20)) - g->Ay) > g->By + SPF(R + 0x28))
        return 0;
    return 1;
}
/* bd0: A/B, then the camera with margins D */
static inline int sp_visible_bd0(uint8_t *gm_, uint64_t R, const SpRegion *g)
{
    const float x0 = SPF(R + 0x10), y0 = SPF(R + 0x14);
    const uint32_t li = L8(R + 0x2c);
    float x = x0, y = y0;
    if (li != 0xff) {
        x = x0 + g->lofs[2 * li];
        y = y0 + g->lofs[2 * li + 1];
    }
    const float r1c = SPF(R + 0x1c), r24 = SPF(R + 0x24), r20 = SPF(R + 0x20), r28 = SPF(R + 0x28);
    if (sp_abs((x + r1c) - g->Ax) > r24 + g->Bx)
        return 0;
    if (sp_abs((y + r20) - g->Ay) > g->By + r28)
        return 0;
    float x2 = x0, y2 = y0;
    if (li != 0xff) {
        x2 = x0 + g->lofs[2 * li];
        y2 = y0 + g->lofs[2 * li + 1];
    }
    if (sp_abs((x2 + r1c) - g->camx) > r24 + g->Dx)
        return 0;
    if (sp_abs((y2 + r20) - g->camy) > g->Dy + r28)
        return 0;
    return 1;
}
/* cec / ec8: the camera with margins e0/e4, then A/B */
static inline int sp_near_cam(uint8_t *gm_, uint64_t R, const SpRegion *g)
{
    const float x0 = SPF(R + 0x10), y0 = SPF(R + 0x14);
    const uint32_t li = L8(R + 0x2c);
    float x = x0, y = y0;
    if (li != 0xff) {
        x = x0 + g->lofs[2 * li];
        y = y0 + g->lofs[2 * li + 1];
    }
    const float r1c = SPF(R + 0x1c), r24 = SPF(R + 0x24), r20 = SPF(R + 0x20), r28 = SPF(R + 0x28);
    if (sp_abs((x + r1c) - g->camx) > r24 + g->e0)
        return 0;
    if (sp_abs((y + r20) - g->camy) > g->e4 + r28)
        return 0;
    float x2 = x0, y2 = y0;
    if (li != 0xff) {
        x2 = x0 + g->lofs[2 * li];
        y2 = y0 + g->lofs[2 * li + 1];
    }
    if (sp_abs((x2 + r1c) - g->Ax) > r24 + g->Bx)
        return 0;
    if (sp_abs((y2 + r20) - g->Ay) > g->By + r28)
        return 0;
    return 1;
}

/* the kill path (7054) */
static void sp_kill(Ctx *c, uint8_t *gm_, uint64_t R)
{
    rt_st32(GP(R + 0x38), 0);
    if (!(L8(R + 0x2d) & 8))
        return;
    const uint64_t comp = L64(R + 0x30);
    if (!comp)
        return;
    c->x[0] = comp;
    SPCALL(SPC_KILL, f_9ae200_orig);
    rt_st64(GP(R + 0x30), 0);
}
/* e78: ready -> spawn */
static void sp_ready_spawn(Ctx *c, uint8_t *gm_, uint64_t R, uint64_t SPt, uint64_t SM, float dts)
{
    c->x[0] = R;
    c->x[1] = SPt;
    c->x[2] = L64(SM + 0x88);
    memset(&c->v[0], 0, 16);
    c->v[0].f[0] = dts;
    SPCALL(SPC_READY, f_ac4b18_orig);
    if (!(uint32_t)c->x[0])
        return;
    c->x[0] = SPt;
    SPCALL(SPC_SPAWN, f_ac4f3c_orig);
}
/* 7230: the spawned entity takes the parent's value */
static void sp_after_spawn(Ctx *c, uint8_t *gm_, uint64_t SPt, uint64_t x25)
{
    const uint64_t par = L64(SPt + 0x40);
    if (!par)
        return;
    const uint32_t v = L32(par + 0xc8);
    rt_st32(GP(x25 + 0x15c), v);
    const uint64_t o = L64(x25 + 0xb0);
    if (!o)
        return;
    c->x[0] = o;
    c->x[1] = 0x9e39a155e35e877eull;
    if (sp_mode == 2) {
        sp_unverifiable = 1;
        sp_vcall_unver++;
        return;
    }
    rt_call(c, L64(L64(o) + 0x18));
    if (!(uint32_t)c->x[0])
        return;
    const uint64_t o2 = L64(x25 + 0xb0);
    if (!o2)
        return;
    rt_st32(GP(o2 + 0x1e8), v);
    rt_st32(GP(L64(o2 + 0xf8) + 0x3c), v);
}
/* 7130 / 71ec: spawned at the parent's offset (the position put back after) */
static void sp_spawn_offset(Ctx *c, uint8_t *gm_, uint64_t SPt, uint64_t par)
{
    const uint64_t r = L64(SPt + 0x30);
    const float z = ldfp(r + 0x18);
    const float nz = z + ldfp(par + 0x90);
    const uint64_t xy = L64(r + 0x10);
    float x, y;
    memcpy(&x, &xy, 4);
    memcpy(&y, (const uint8_t *)&xy + 4, 4);
    stfp(r + 0x10, x + ldfp(par + 0x88));
    stfp(r + 0x14, y + ldfp(par + 0x8c));
    stfp(r + 0x18, nz);
    c->x[0] = SPt;
    SPCALL(SPC_SPAWN, f_ac4f3c_orig);
    const uint64_t r2 = L64(SPt + 0x30);
    rt_st64(GP(r2 + 0x10), xy);
    stfp(r2 + 0x18, z);
}

static void sp_slot(Ctx *c, uint8_t *gm_, uint64_t R, uint64_t SPt, uint64_t SM, uint64_t mode, const SpRegion *g, float dts)
{
    sp_cur_R = R;
    const uint32_t st = L32(R);
    const uint32_t kind = L8(R + 4);
    if (st == 3) {
        if (kind == 8)
            goto zero;
        if (L8(SPt + 0xbb) && kind == 7)
            goto zero;
        if (!(kind <= 9 && ((1u << (kind & 31)) & 0x261)))
            return;
        if (!sp_near_cam(gm_, R, g))
            goto zero;
        return;
    }
    if (st == 2) {
        if (kind - 8 < 4 || kind == 6)
            goto zero;
        if (L8(SM + 0xfe)) {
            if (kind - 3 < 3 || kind == 0)
                goto ec8;
            if (kind == 7)
                goto zero;
            goto fb0;
        }
        if (L8(SPt + 0xbb) && kind == 7)
            goto zero;
        if (kind > 5 || !((1u << kind) & 0x39))
            goto fb0;
    ec8:
        if (!sp_near_cam(gm_, R, g))
            goto zero;
    fb0: {
            const uint64_t par = L64(SPt + 0x40);
            if (!par)
                return;
            const uint64_t pr = L64(par + 0x30);
            if (!(L8(pr + 0x2d) & 1))
                return;
            if (L32(pr) == 1)
                goto zero;
            return;
        }
    }
    if (st != 0)
        return;
    {
        const uint64_t m = L64(R + 8);
        if (m) {
            const uint64_t x10 = m & ~mode;
            const uint32_t pass = (x10 & ~1ull) == 0 ? !(m & 1) : (uint32_t)m;
            if (!(pass & 1))
                return;
        }
    }
    switch (kind) {
    case 1: case 2:
        sp_ready_spawn(c, gm_, R, SPt, SM, dts);
        return;
    case 3: case 9:
        if (!sp_in_area(gm_, R, g))
            goto kill;
        sp_ready_spawn(c, gm_, R, SPt, SM, dts);
        return;
    case 12: case 13:
        return;
    case 14: {
        *(uint8_t *)GP(SPt + 0xb9) = 1;
        rt_st32(GP(L64(SPt + 0x30)), 3);
        rt_st64(GP(SPt + 0x38), 0);
        return;
    }
    case 8: {
        const uint64_t par = L64(SPt + 0x40);
        if (!par)
            goto kill;
        const uint64_t R2 = L64(par + 0x30);
        float x = SPF(R2 + 0x10), y = SPF(R2 + 0x14);
        const uint32_t li = L8(R2 + 0x2c);
        if (li != 0xff) {
            x = x + g->lofs[2 * li];
            y = y + g->lofs[2 * li + 1];
        }
        if (sp_abs((x + SPF(R2 + 0x1c)) - g->Ax) > SPF(R2 + 0x24) + g->Bx)
            goto kill;
        {
            const float d = sp_abs((y + SPF(R2 + 0x20)) - g->Ay), lim = g->By + SPF(R2 + 0x28);
            if (d > lim)                 /* (b.le: NaN goes on) */
                goto kill;
        }
        const uint32_t t = L32(SPt + 0xa4);
        if (t == 0x1f8 || t == 0x20a || t == 0x146 || t == 0x175 || t == 0xaa || t == 0x11f || t == 0x2f || t == 0x45) {
            sp_ready_spawn(c, gm_, R, SPt, SM, dts);
            return;
        }
        c->x[0] = SPt;
        c->x[1] = 1;
        SPCALL(SPC_PERMKILLED, f_ac52b8_orig);
        if ((uint32_t)c->x[0] & 1)
            goto kill;
        sp_ready_spawn(c, gm_, R, SPt, SM, dts);
        return;
    }
    case 7: {
        const uint64_t par = L64(SPt + 0x40);
        if (!par) {
            c->x[0] = SPt;
            SPCALL(SPC_SPAWN, f_ac4f3c_orig);
            c->x[0] = SPt;
            SPCALL(SPC_DISOWN, f_ac5a70_orig);
            return;
        }
        int go710c = 0;
        const uint64_t pr = L64(par + 0x30);
        if (L32(pr) == 1) {
            if (L8(pr + 0x2d) & 1) {
                go710c = 1;
            } else if (L32(par + 0xa4) == 0x16d) {
                const uint32_t w = L32(SPt + 0xa4);
                if (w == 0x30 || w == 0x2d) {
                    go710c = 1;
                } else if (w == 0x24) {
                    uint64_t props = L64(SPt);
                    if (props) {
                        c->x[0] = props;
                        c->x[1] = GUEST_IMAGE_BASE + 0xd03b10u;     /* "Buried" */
                        SPCALL(SPC_PROP, f_615680_orig);
                        if ((uint32_t)c->x[0] & 1) {
                            go710c = 1;
                        } else {
                            props = L64(SPt);
                            if (props) {
                                c->x[0] = props;
                                c->x[1] = GUEST_IMAGE_BASE + 0xd03b17u; /* "BuriedGlass" */
                                SPCALL(SPC_PROP, f_615680_orig);
                                go710c = (uint32_t)c->x[0] != 0;
                            }
                        }
                    }
                }
            }
        }
        if (go710c) {
            const uint64_t p2 = L64(SPt + 0x40);
            if (L8(L64(p2 + 0x30) + 0x2d) & 0x10) {
                sp_spawn_offset(c, gm_, SPt, p2);
            } else {
                c->x[0] = SPt;
                SPCALL(SPC_SPAWN, f_ac4f3c_orig);
            }
            const uint64_t x25 = L64(SPt + 0x38);
            if (x25)
                sp_after_spawn(c, gm_, SPt, x25);
            return;
        }
        {   /* 7130 */
            const uint64_t p2 = L64(SPt + 0x40);
            const uint64_t pr2 = L64(p2 + 0x30);
            if (L32(pr2) != 3 || !(L8(pr2 + 0x2d) & 2))
                return;
            sp_spawn_offset(c, gm_, SPt, p2);
            const uint64_t p3 = L64(SPt + 0x40);
            if (!p3 || L8(p3 + 0xb9)) {
                rt_st64(GP(SPt + 0x40), 0);
                c->x[0] = SPt;
                SPCALL(SPC_DISOWN, f_ac5a70_orig);
            }
            const uint64_t x25 = L64(SPt + 0x38);
            if (x25)
                sp_after_spawn(c, gm_, SPt, x25);
            return;
        }
    }
    default:        /* 0, 4, 5, 6, 10, 11 and anything above 14 */
        if (!sp_visible_bd0(gm_, R, g))
            goto kill;
        sp_ready_spawn(c, gm_, R, SPt, SM, dts);
        return;
    }
kill:
    sp_kill(c, gm_, R);
    return;
zero:
    rt_st32(GP(R), 0);
}

/* the records' fast path in update_spawn_manager's loop: on unless MINA_NO_NATIVES=SpawnFast;
 * MINA_SPM_FAST_AB=1 decides it by a pseudo-random bit for each call of the function and logs
 * both arms' guest instructions (v3k_icount) every 512 calls */
static int spm_fast = 1;
static void update_spawn_manager_(Ctx *c);
static void update_spawn_manager(Ctx *c)
{
    static int ab = -1;
    if (ab < 0) {
        ab = getenv("MINA_SPM_FAST_AB") != NULL && v3k_icount_on();
        if (ab && g_spm_prof <= 0)
            g_spm_prof = 2; /* the calls timed (sp_call), apart from the records' own */
        spm_fast = !rt_native_off("SpawnFast");
    }
    if (!ab) {
        update_spawn_manager_(c);
        return;
    }
    static uint32_t rnd = 12345, n;
    static uint64_t ic[2], cn[2];
    rnd = rnd * 1103515245u + 12345u;
    const int arm = (rnd >> 16) & 1;
    spm_fast = arm;
    const uint64_t ct0 = spm_call_tot, t0 = v3k_icount();
    update_spawn_manager_(c);
    ic[arm] += v3k_icount() - t0 - (spm_call_tot - ct0);
    cn[arm]++;
    if ((++n & 511) == 0) {
        rt_log("[spm-ab] UpdateSpawnManager: records' fast path %llu calls %.0f instructions a call (its calls apart) | without %llu calls %.0f\n",
               (unsigned long long)cn[1], cn[1] ? (double)ic[1] / cn[1] : 0.0, (unsigned long long)cn[0],
               cn[0] ? (double)ic[0] / cn[0] : 0.0);
        memset(ic, 0, sizeof ic);
        memset(cn, 0, sizeof cn);
    }
}
static void update_spawn_manager_(Ctx *c)
{
    GM_BEGIN;
    if (__builtin_expect(g_spm_prof < 0, 0))
        g_spm_prof = getenv("MINA_SPM_PROF") != NULL && v3k_icount_on();
    const uint64_t W = c->x[0], CTX = c->x[1];
    const uint64_t saved_sp = c->sp;
    c->sp = saved_sp - 0x930;
    float *const lofs = GP(saved_sp - 0x930 + 0x88);
    for (uint64_t nd = L64(W + 0xb0); nd; nd = L64(nd + 0x18)) {
        const uint64_t comp = L64(nd + 8);
        if (L32(comp + 0x370) != 5)
            continue;
        for (uint64_t n2 = L64(comp + 0x438); n2; n2 = L64(n2 + 0x18)) {
            const uint64_t SM = L64(L64(n2 + 8) + 0x3a0);
            if (!L8(SM + 0xfc))
                continue;
            const uint64_t WR = L64(SM + 0x88);
            const uint64_t lt = L64(WR + 0x390);
            if (lt) {
                const uint64_t cnt = L64(L64(lt + 0x10) + 0x38) >> 34;
                uint64_t src = L64(lt + 0x40) + 0x130;
                for (uint64_t i = 0; i < cnt; i++, src += 0x1d8)
                    rt_st64(GP(saved_sp - 0x930 + 0x88 + 8 * i), L64(src));
            }
            SpRegion g;
            g.lofs = lofs;
            sp_dbg_region = &g;
            float dts = ldfp(CTX + 8);
            const float scale = ldfp(L64(L64(SM + 0x108) + 0x10) + 0x68);
            const uint64_t CAM = L64(L64(WR + 0x10) + 0x16c0);
            const uint64_t CV = CAM + 0x6a24;
            g.camx = ldfp(CV + 0x88);
            const float cy0 = ldfp(CV + 0x8c), cz = ldfp(CV + 0x90);
            g.camy = cy0 + (ldfp(CAM + 0x1bc) - ldfp(CAM + 0x1c0)) * 0.5f;
            stfp(SM + 0xa4, g.camx);
            stfp(SM + 0xa8, g.camy);
            stfp(SM + 0xac, cz);
            const float s0 = ldfp(SM + 0xdc) + ldfp(SM + 0xc4);
            g.Dx = ldfp(SM + 0xd4) + ldfp(SM + 0xbc);
            g.Dy = ldfp(SM + 0xd8) + ldfp(SM + 0xc0);
            stfp(SM + 0xb0, g.Dx);
            stfp(SM + 0xb4, g.Dy);
            stfp(SM + 0xb8, s0);
            if (L8(CV + 0xc)) {
                g.Ax = ldfp(CAM + 0x6a18);
                g.Ay = ldfp(CAM + 0x6a1c);
                const float e4 = hexf(0x3ecccccdu);
                g.Bx = (ldfp(CV) + e4) + ldfp(SM + 0xc8);
                g.By = (ldfp(CV + 4) + e4) + ldfp(SM + 0xcc);
                g.Z = (ldfp(CV + 8) + 0.0f) + ldfp(SM + 0xd0);
            } else {
                g.Ax = g.Ay = 0.0f;
                g.Bx = g.By = g.Z = hexf(0xfe7fffffu);       /* mov w8, #-0x1800001 */
            }
            g.e0 = ldfp(SM + 0xe0);
            g.e4 = ldfp(SM + 0xe4);
            if (L8(SM + 0x101)) {
                c->x[0] = SM;
                SPCALL(SPC_PERSIST, f_ac3554_orig);
                *(uint8_t *)GP(SM + 0x101) = 0;
            }
            c->x[0] = L64(GUEST_IMAGE_BASE + 0x5051910u);
            c->x[1] = 0;
            SPCALL(SPC_MODE, f_a7692c_orig);
            const uint64_t mode = c->x[0];
            const uint64_t pcnt = L64(SM + 0x20);
            if (pcnt && L32(SM + 0x14)) {
                dts = dts * scale;
                const uint64_t arr = L64(SM + 0x18);
                const uint64_t end = (uint32_t)(arr + pcnt * 8);
                uint32_t w9 = 1;
                for (uint64_t cur = (uint32_t)arr; cur != end; cur = (uint32_t)(cur + 8)) {
                    if (!w9)
                        continue;
                    const uint64_t P = L64(cur);
                    uint32_t w = 0, nw;
                    for (;;) {
                        const uint64_t bits = L64(P + (uint64_t)w * 8);
                        if (bits != ~0ull) {
                            const uint64_t R0 = P + 0x36080 + (uint64_t)w * 0x1000;
                            const uint64_t S0 = P + 0x80 + (uint64_t)w * 0x3600;
                            for (int hf = 0; hf < 2; hf++) {
                                uint32_t live = ~(uint32_t)(bits >> (32 * hf));
                                while (live) {
                                    const uint32_t j = __builtin_ctz(live) + 32 * hf;
                                    live &= live - 1;
                                    if (__builtin_expect(g_spm_prof == 1, 0)) {
                                        const uint64_t R = (uint32_t)(R0 + j * 0x40), SPt = (uint32_t)(S0 + j * 0xd8);
                                        const uint32_t hin = spm_hash(GP(R), 0x40) ^ (spm_hash(GP(SPt), 0xd8) * 31u);
                                        const uint32_t st0 = L32(R), kind = L8(R + 4), n0 = spm_ncalls;
                                        const uint64_t ct0 = spm_call_tot, ic0 = v3k_icount();
                                        sp_slot(c, gm_, R, SPt, SM, mode, &g, dts);
                                        const uint64_t ic = v3k_icount() - ic0 - (spm_call_tot - ct0);
                                        spm_rec(gm_, R, SPt, st0, kind, ic, spm_ncalls - n0, hin);
                                    } else if (spm_fast) {
                                        /* the records that end without a call or a write other than the
                                         * kill path's +0x38 = 0, here (sp_slot's order and tests); anything
                                         * else goes to sp_slot. Why each is sp_slot's own path:
                                         * - state 1 or above 3: sp_slot tests st == 3, st == 2, then
                                         *   "if (st != 0) return": no call, no guest write.
                                         * - state 0, kind 12 or 13: sp_slot's mask test only reads, then
                                         *   either returns (mask) or reaches "case 12: case 13: return":
                                         *   no call, no write, whatever the mask says.
                                         * - state 0, mask not passed: the same expression on the same
                                         *   R+8 and mode, and sp_slot's "if (!(pass & 1)) return" comes
                                         *   before its switch.
                                         * - state 0 of the switch's default kinds (0, 4, 5, 6, 10, 11 and
                                         *   above 14: the cases 1, 2, 3, 7, 8, 9, 12, 13, 14 are explicit;
                                         *   0x0c71 is bits 0, 4, 5, 6, 10, 11), not visible: sp_slot's
                                         *   "if (!sp_visible_bd0) goto kill" with the same inline function,
                                         *   then sp_kill: +0x38 = 0, return if !(+0x2d & 8), return if
                                         *   +0x30 is 0, else GameComponent::Kill. The same store and the
                                         *   same two tests here; when Kill would be called, sp_slot runs
                                         *   from the start on the record: its tests read +0, +4, +8 and
                                         *   sp_visible_bd0 reads +0x10..+0x2c, none of them the +0x38 just
                                         *   written, so it takes the same path, stores the same 0 again
                                         *   and calls Kill.
                                         * - sp_cur_R (host, MINA_SPAWN_STATS) is not set for the records
                                         *   handled here: it is only read inside a Spawn or Kill of the
                                         *   record sp_slot is on, and none is made on these paths. */
                                        const uint32_t R = (uint32_t)(R0 + j * 0x40);
                                        const uint32_t st = L32(R);
                                        if (st == 1 || st > 3)
                                            continue;
                                        if (st == 0) {
                                            const uint32_t kind = L8(R + 4);
                                            if (kind == 12 || kind == 13)
                                                continue;
                                            const uint64_t m = L64(R + 8);
                                            if (m) {
                                                const uint64_t x10 = m & ~mode;
                                                const uint32_t pass = (x10 & ~1ull) == 0 ? !(m & 1) : (uint32_t)m;
                                                if (!(pass & 1))
                                                    continue;
                                            }
                                            if (kind > 14 || ((1u << kind) & 0x0c71u)) {
                                                if (!sp_visible_bd0(gm_, R, &g)) {
                                                    rt_st32(GP(R + 0x38), 0);
                                                    if (!(L8(R + 0x2d) & 8) || !L64(R + 0x30))
                                                        continue;
                                                }
                                            }
                                        }
                                        sp_slot(c, gm_, R, (uint32_t)(S0 + j * 0xd8), SM, mode, &g, dts);
                                    } else
                                        sp_slot(c, gm_, (uint32_t)(R0 + j * 0x40), (uint32_t)(S0 + j * 0xd8), SM, mode, &g, dts);
                                }
                            }
                        }
                        w++;
                        nw = L32(SM + 0x14);
                        if (w == nw)
                            break;
                    }
                    w9 = nw;
                }
            }
            /* after: the area set up once both halves are not negative */
            if (!(g.Bx < 0.0f) && !(g.By < 0.0f) && !(g.Z < 0.0f))
                *(uint8_t *)GP(SM + 0x100) = 1;
        }
    }
    c->sp = saved_sp;
    if (__builtin_expect(g_spm_prof == 1, 0))
        spm_log();
}

/* MINA_VERIFY_SPAWN: the regions the function writes (managers' heads, pools) */
static int sp_snap(uint8_t *gm_, uint64_t W, SpSnap *sn, int max)
{
    int n = 0;
    for (uint64_t nd = L64(W + 0xb0); nd; nd = L64(nd + 0x18)) {
        const uint64_t comp = L64(nd + 8);
        if (L32(comp + 0x370) != 5)
            continue;
        for (uint64_t n2 = L64(comp + 0x438); n2; n2 = L64(n2 + 0x18)) {
            const uint64_t SM = L64(L64(n2 + 8) + 0x3a0);
            if (!L8(SM + 0xfc) || n >= max)
                continue;
            sn[n++] = (SpSnap){ SM, 0x110, NULL, NULL };
            const uint64_t cnt = L64(SM + 0x20), arr = L64(SM + 0x18);
            for (uint64_t k = 0; k < cnt && n < max; k++)
                sn[n++] = (SpSnap){ L64(arr + 8 * k), 0x36080 + 0x10000, NULL, NULL };
            /* what the function reads outside them and a call can change (SpawnPersistentEntities
             * sets the camera up): the camera's +0x1bc..+0x1c4 and +0x6a18..+0x6ab8 (the active
             * area, its flag, the position), the layers' offsets (+0x130 of each 0x1d8 entry) */
            const uint64_t WR = L64(SM + 0x88);
            const uint64_t CAM = L64(L64(WR + 0x10) + 0x16c0);
            if (CAM && n + 2 <= max) {
                sn[n++] = (SpSnap){ CAM + 0x1bc, 8, NULL, NULL };
                sn[n++] = (SpSnap){ CAM + 0x6a18, 0xa0, NULL, NULL };
            }
            const uint64_t lt = L64(WR + 0x390);
            if (lt && n < max) {
                const uint64_t lc = L64(L64(lt + 0x10) + 0x38) >> 34;
                if (lc && lc < 256)
                    sn[n++] = (SpSnap){ L64(lt + 0x40) + 0x130, (uint32_t)(lc * 0x1d8 - 0x1d0), NULL, NULL };
            }
        }
    }
    return n;
}
void nat__ZN5World18UpdateSpawnManagerEP20ycUpdateQueueContext(Ctx *c)
{
    THR_AUDIT(c);
    static int verify = -1;
    if (verify < 0) {
        const char *v = getenv("MINA_VERIFY_SPAWN");
        verify = v ? (atoi(v) == 2 ? 2 : 1) : 0;
    }
    if (!verify) {
        spx_in_spm++;
        update_spawn_manager(c);
        spx_in_spm--;
        return;
    }
    GM_BEGIN;
    static uint32_t calls, bad, skipped;
    SpSnap sn[64];
    const int ns = sp_snap(gm_, c->x[0], sn, 64);
    /* one buffer for all the copies, kept from call to call (a malloc and free of each region
     * every call cut the heap up: a long tour ran out of it) */
    static uint8_t *snbuf;
    static size_t snbuf_len;
    {
        size_t need = 0;
        for (int i = 0; i < ns; i++)
            need += 2 * (size_t)sn[i].len;
        if (need > snbuf_len) {
            free(snbuf);
            snbuf_len = need + need / 4;
            snbuf = malloc(snbuf_len);
            if (!snbuf)
                rt_fatal("MINA_VERIFY_SPAWN: no room for %zu bytes of copies", snbuf_len);
        }
    }
    for (int i = 0, o = 0; i < ns; i++) {
        sn[i].pre = snbuf + o;
        sn[i].game = snbuf + o + sn[i].len;
        o += 2 * (int)sn[i].len;
        memcpy(sn[i].pre, GP(sn[i].addr), sn[i].len);
    }
    static uint32_t moved, unver_n, ncalls_n, delta_bytes;
    if (verify == 2) {
        uint32_t tot = 0;
        for (int i = 0; i < ns; i++)
            tot += sn[i].len;
        static uint32_t tmp_len;
        if (tot > tmp_len) {
            free(sp_tmp);
            sp_tmp = malloc(tot);
            if (!sp_tmp)
                rt_fatal("MINA_VERIFY_SPAWN: no room for %u bytes", tot);
            tmp_len = tot;
        }
        if (!sp_dbuf && !(sp_dbuf = malloc(SP_DBUF)))
            rt_fatal("MINA_VERIFY_SPAWN: no room for the changes' buffer");
        sp_delta = 1;
        sp_sn = sn;
        sp_nsn = ns;
        sp_dn = 0;
    }
    const Ctx save = *c;
    sp_n = 0;
    sp_depth = 0;
    sp_unverifiable = 0;
    sp_mode = 1;
    f_b66874_orig(c);
    sp_mode = 0;
    const Ctx after = *c;
    if (verify == 2) {
        /* the regions as the game's run left them: a manager or pool added or gone is counted */
        SpSnap sn2[64];
        const int ns2 = sp_snap(gm_, save.x[0], sn2, 64);
        int same = ns2 == ns;
        for (int i = 0; i < ns && same; i++)
            same = sn2[i].addr == sn[i].addr && sn2[i].len == sn[i].len;
        if (!same) {
            moved++;
            sp_unverifiable = 1;
        }
        ncalls_n += (uint32_t)sp_n;
        delta_bytes += sp_dn;
    }
    for (int i = 0; i < ns; i++) {
        memcpy(sn[i].game, GP(sn[i].addr), sn[i].len);
        memcpy(GP(sn[i].addr), sn[i].pre, sn[i].len);
    }
    *c = save;
    sp_pos = 0;
    sp_bad = 0;
    sp_mode = 2;
    update_spawn_manager(c);
    sp_mode = 0;
    calls++;
    if (verify == 2 && sp_unverifiable)
        unver_n++;
    if (sp_unverifiable && !sp_bad) {
        skipped++;
    } else {
        int diff = sp_bad || sp_pos != sp_n;
        for (int i = 0; i < ns && !diff; i++) {
            const uint8_t *mine = GP(sn[i].addr);
            if (!memcmp(mine, sn[i].game, sn[i].len))
                continue;
            for (uint32_t o = 0; o < sn[i].len; o++) {
                if (mine[o] == sn[i].game[o])
                    continue;
                if ((o & 255) == 0 && o + 256 <= sn[i].len && !memcmp(mine + o, sn[i].game + o, 256)) {
                    o += 255;
                    continue;
                }
                /* a byte of a record or spawn point handed to a call: the call's effects are not replayed */
                const uint64_t a = sn[i].addr + o;
                int called = 0;
                for (int k = 0; k < sp_n && !called && verify != 2; k++) {
                    const uint64_t t = sp_trace[k].a0;
                    called = (a >= t && a < t + 0xd8) || (a >= (t & ~0x3full) && a < (t & ~0x3full) + 0x40);
                }
                if (called)
                    continue;
                if (bad < 20)
                    rt_log("[verify] UpdateSpawnManager differs at %#llx (+%#x of %#llx): game %02x, mine %02x\n",
                           (unsigned long long)a, o, (unsigned long long)sn[i].addr, sn[i].game[o], mine[o]);
                diff = 1;
                break;
            }
        }
        if (diff && bad++ < 20)
            rt_log("[verify] UpdateSpawnManager differs (%u of %u): %d calls replayed of %d\n", bad, calls, sp_pos, sp_n);
    }
    /* the game's outcome stays */
    for (int i = 0; i < ns; i++) {
        memcpy(GP(sn[i].addr), sn[i].game, sn[i].len);
    }
    *c = after;
    sp_delta = 0;
    if ((calls & 0x3ff) == 0) {
        if (verify == 2)
            rt_log("[verify] UpdateSpawnManager (whole calls, the game's calls' changes replayed): %u calls checked, %u differ, "
                   "%u unverifiable (%u with a manager or pool added or gone, %u changes over the buffer, %u vcalls after a spawn); "
                   "%u calls replayed, %u bytes of their changes\n", calls, bad, unver_n, moved, sp_dover, sp_vcall_unver,
                   ncalls_n, delta_bytes);
        else
            rt_log("[verify] UpdateSpawnManager: %u calls checked, %u differ, %u compared up to a call with effects\n", calls,
                   bad, skipped);
    }
}

/* ---- ycTexture::AllocStagingBuf ---------------------------------------------------------
 * A texture upload's staging record (32 bytes from the game's TLSF heap):
 * [0] mip, [8] the buffer's contents, [16] the buffer, [24] 0. The game
 * stores the new buffer into [16] with objc_storeStrong, releasing what the
 * block held there: a reused block's old bytes. On macOS that is nil (the
 * game works); here it was a live object's address, so a sampler, a texture
 * or a depth/stencil state got one release too many and died while bound
 * (the scene drawn without its tiles or its depth test). The same steps,
 * with [16] empty first. */
void f_ca5c80(Ctx *c);    /* _objc_msgSend$newBufferWithLength:options: */
void f_ca4860(Ctx *c);    /* _objc_msgSend$contents */
void f_1e4bcc(Ctx *c);    /* ycTexture::CalcLinearMipChainSize */
extern uint32_t g_stage_made, g_stage_kept, g_stage_gone;
void nat__ZN9ycTexture15AllocStagingBufEj(Ctx *c)
{
    THR_AUDIT(c);
    GM_BEGIN;
    if (getenv("MINA_STAGE_STATS") && (__atomic_add_fetch(&g_stage_made, 1, __ATOMIC_RELAXED) % 600) == 0)
        rt_log("[stage] records made %u, kept for reuse %u, let go %u\n", g_stage_made, g_stage_kept, g_stage_gone);
    const uint64_t T = c->x[0];
    const uint32_t mip = (uint32_t)c->x[1];
    const uint64_t heap = L64(0x6039f60);              /* the game's allocator */
    c->x[0] = heap;
    c->x[1] = 32;
    c->x[2] = 8;
    c->x[3] = 0;
    c->x[4] = 0;
    c->x[5] = 0;
    rt_call(c, L64(L64(heap)));
    const uint64_t S = c->x[0];
    rt_st32(GP(S), mip);
    rt_st64(GP(S + 16), 0);
    const uint32_t fmt = L32(T + 0x18), w = L32(T + 0x8), h = L32(T + 0xc);
    uint32_t size;
    if (mip != 0xffffffffu) {
        const uint64_t e = 0x1d33ab4 + (uint64_t)fmt * 12;   /* block width, height, bytes */
        size = udiv0(w, L32(e)) * udiv0(h, L32(e + 4)) * L32(e + 8);
    } else {
        c->x[0] = fmt;
        c->x[1] = w;
        c->x[2] = h;
        c->x[3] = L32(T + 0x14);
        f_1e4bcc(c);
        size = (uint32_t)c->x[0];
    }
    const uint32_t len = (L32(T + 0x1c) & 4) ? size * 6 : size;
    c->x[0] = L64(0x603ad38);                           /* the device */
    c->x[2] = len;
    c->x[3] = 0;
    f_ca5c80(c);
    rt_st64(GP(S + 16), c->x[0]);                       /* (what was there: nothing) */
    c->x[0] = L64(S + 16);
    f_ca4860(c);
    rt_st64(GP(S + 8), c->x[0]);
    rt_st64(GP(S + 24), 0);
    c->x[0] = S;
}

/* ---- ycPaletteTexture color lookups (linear searches, ~15% of the game thread on
 * hub_overworld_south: recompiled, each color compare is four byte loads) ----
 * A palette's colors: its own (+0x18, count +0x28), or with a source (+0, flag +0x3e)
 * the source's (+0x10 -> +0x10 colors, +4 count). MINA_PAL_CHECK=1 runs the original
 * too and reports differences. */
void f_1b5f8c_orig(Ctx *c);
void f_1b4758_orig(Ctx *c);
static int pal_check = -1;
static inline void pal_colors(uint8_t *gm_, uint64_t P, uint32_t *n, uint32_t *colors)
{
    const uint64_t src = L64(P);
    if (src && L8(P + 0x3e)) {
        const uint64_t d = L64(src + 0x10);
        *n = L32(d + 4);
        *colors = (uint32_t)L64(d + 0x10);
    } else {
        *n = L32(P + 0x28);
        *colors = (uint32_t)L64(P + 0x18);
    }
}
/* the first i < n with a[i] == x (n when none): 8 colors a step with NEON (the
 * byte-wise compares of the recompiled code, then a word loop, were ~19% of the
 * game thread on hub_overworld_south: palettes of ~85 colors, found after ~40) */
static inline uint32_t find_u32(const uint8_t *a, uint32_t n, uint32_t x)
{
    uint32_t i = 0;
    const uint32x4_t vx = vdupq_n_u32(x);
    for (; i + 8 <= n; i += 8) {
        const uint32x4_t e0 = vceqq_u32(vreinterpretq_u32_u8(vld1q_u8(a + 4 * i)), vx);
        const uint32x4_t e1 = vceqq_u32(vreinterpretq_u32_u8(vld1q_u8(a + 4 * i + 16)), vx);
        const uint32x4_t o = vorrq_u32(e0, e1);
        const uint32x2_t r = vorr_u32(vget_low_u32(o), vget_high_u32(o));
        if (vget_lane_u32(vpmax_u32(r, r), 0))
            break;
    }
    for (; i < n; i++) {
        uint32_t v;
        memcpy(&v, a + 4 * i, 4);
        if (v == x)
            return i;
    }
    return n;
}
/* Inside a ycPaletteComponent::Update (pal_scope) the palettes searched (a group's, a base) don't
 * change: only the component's own palette (pal_avoid, its colors) is written. There a palette
 * searched again and again (per color of an animation) gets a table of the first index of each
 * of its colors, built at its third search in the scope; outside, or for the component's own
 * palette, the scan. */
static int pal_scope;
static uint32_t pal_gen;
static uint32_t pal_avoid;
/* a table per palette (8, by its colors' address), kept across scopes with a copy of the colors
 * it was built from: the first search of a scope compares them (one memcmp), rebuilt if changed */
#define PAL_SLOTS 8
typedef struct { uint32_t cols, n, gen, used; uint32_t snap[256]; uint16_t tab[512]; } PalHash;
static PalHash pal_h[PAL_SLOTS];
static uint32_t pal_use;
static inline uint32_t pal_hash(uint32_t x) { return (x * 2654435761u) >> 23; }
static PalHash *pal_table(uint8_t *gm_, uint32_t cols, uint32_t n);
static inline uint32_t pal_lookup(const PalHash *h, uint32_t x)
{
    uint32_t i = pal_hash(x);
    while (h->tab[i] != 0xffff) {
        if (h->snap[h->tab[i]] == x)
            return h->tab[i];
        i = (i + 1) & 511;
    }
    return h->n;
}
static uint32_t find_first(uint8_t *gm_, uint32_t cols, uint32_t n, uint32_t x)
{
    PalHash *h = pal_table(gm_, cols, n);
    return h ? pal_lookup(h, x) : find_u32(GP(cols), n, x);
}
/* the table of a palette's colors in this scope, or null (out of a scope, small or big palettes,
 * the component's own) */
static PalHash *pal_table(uint8_t *gm_, uint32_t cols, uint32_t n)
{
    const uint8_t *a = GP(cols);
    if (!pal_scope || n < 16 || n > 256 || cols == pal_avoid)
        return NULL;
    int k = 0;
    while (k < PAL_SLOTS && !(pal_h[k].cols == cols && pal_h[k].n == n))
        k++;
    PalHash *h;
    if (k < PAL_SLOTS) {
        h = &pal_h[k];
        if (h->gen != pal_gen) {
            if (memcmp(h->snap, a, n * 4))
                h->cols = 0;          /* changed: rebuilt below */
            else
                h->gen = pal_gen;
        }
    } else {
        int lru = 0;
        for (int j = 1; j < PAL_SLOTS; j++)
            if (pal_h[j].used < pal_h[lru].used)
                lru = j;
        h = &pal_h[lru];
        h->cols = 0;
    }
    if (!h->cols) {
        h->cols = cols;
        h->n = n;
        h->gen = pal_gen;
        memcpy(h->snap, a, n * 4);
        memset(h->tab, 0xff, sizeof h->tab);
        for (uint32_t j = 0; j < n; j++) {
            const uint32_t v = h->snap[j];
            uint32_t i = pal_hash(v);
            while (h->tab[i] != 0xffff && h->snap[h->tab[i]] != v)
                i = (i + 1) & 511;
            if (h->tab[i] == 0xffff)
                h->tab[i] = (uint16_t)j;
        }
    }
    h->used = ++pal_use;
    return h;
}
static uint32_t pal_find_from_base(uint8_t *gm_, uint64_t P, uint64_t color, uint64_t B)
{
    uint32_t n, cols, bn, bcols;
    pal_colors(gm_, P, &n, &cols);
    pal_colors(gm_, B, &bn, &bcols);
    const uint32_t want = L32(color);
    const uint32_t i = find_first(gm_, bcols, bn, want);
    if (i == bn)
        return want;
    if (i < n)
        return L32(cols + 4 * i);
    /* past this palette's end: wrapped into 1..n-1 (udiv by 0 gives 0 on arm64) */
    const uint32_t m = n - 1;
    const uint32_t q = m ? i / m : 0;
    return L32(cols + 4 * (i - q * m + 1));
}
static uint32_t pal_get_index(uint8_t *gm_, uint64_t P, uint32_t color, uint32_t fuzzy)
{
    uint32_t n, cols;
    pal_colors(gm_, P, &n, &cols);
    const uint8_t *pc = GP(cols);
    const uint32_t i = find_first(gm_, cols, n, color);
    if (i < n)
        return i;
    if (!fuzzy || (color >> 24) == 0xff)
        return 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t v;
        memcpy(&v, pc + 4 * i, 4);
        if (((v ^ color) & 0xffffff) == 0)
            return i;
    }
    return 0;
}
static void pal_report(const char *what, uint32_t got, uint32_t want)
{
    static unsigned calls, bad;
    calls++;
    if (got != want && bad++ < 16)
        rt_log("[verify] %s: native %#x, original %#x\n", what, got, want);
    if ((calls & 0xffff) == 0)
        rt_log("[verify] palette lookups: %u checked, %u differ\n", calls, bad);
}
void nat__ZNK16ycPaletteTexture12FindFromBaseERK7ycColorPKS_(Ctx *c)
{
    THR_AUDIT(c);
    GM_BEGIN;
    {
        static CallerHist h = { .what = "ycPaletteTexture::FindFromBase" };
        caller_count(&h, __builtin_return_address(0));
    }
    const uint32_t r = pal_find_from_base(gm_, c->x[0], c->x[1], c->x[2]);
    if (pal_check < 0)
        pal_check = getenv("MINA_PAL_CHECK") != NULL;
    if (pal_check) {
        f_1b5f8c_orig(c);
        pal_report("FindFromBase", r, (uint32_t)c->x[0]);
    }
    c->x[0] = r;
}
void nat__ZNK16ycPaletteTexture8GetIndexE7ycColorb(Ctx *c)
{
    THR_AUDIT(c);
    CALLS(10);
    GM_BEGIN;
    {
        static CallerHist h = { .what = "ycPaletteTexture::GetIndex" };
        caller_count(&h, __builtin_return_address(0));
    }
    const uint32_t r = pal_get_index(gm_, c->x[0], (uint32_t)c->x[1], (uint32_t)c->x[2]);
    if (pal_check < 0)
        pal_check = getenv("MINA_PAL_CHECK") != NULL;
    if (pal_check) {
        f_1b4758_orig(c);
        pal_report("GetIndex", r, (uint32_t)c->x[0]);
    }
    c->x[0] = r;
}

/* ---- ycUpdateQueue::Update: MINA_UQ_STATS=1 times each update callback (by function), the
 * game's loop redone here; otherwise the original runs. The queue's pages (+0x28, linked by
 * +0x8, count +0x10) hold items of 0x28 bytes from +0x18: object, member function pointer
 * (address or vtable offset), adjustment (bit 0: virtual), removed. The callbacks get the
 * context the loop keeps in its frame (queue +0x38); removals they ask for are done after. */
void f_1e5c84_orig(Ctx *c);
extern uint64_t g_zone_us[8];
static inline int zones_on(void);
void f_1e5f8c(Ctx *c);
void f_1e5e34(Ctx *c);
typedef struct { uint32_t fn; uint32_t calls; uint64_t us; } UqStat;
static int uq_depth;
static UqStat uq_stat[256];
static uint32_t uq_runs;
static uint64_t uq_total_us;
static void uq_note(uint32_t fn, uint64_t us)
{
    if (us > 10000)
        rt_log("[uq] long callback 0x1%08x (level %d): %.1f ms\n", fn - 0x1000000u, uq_depth, us / 1000.0);
    fn |= (uint32_t)(uq_depth > 3 ? 3 : uq_depth) << 30;      /* the nesting level in the top bits */
    uint32_t h = (fn >> 2) * 2654435761u >> 24;
    for (int k = 0; k < 256; k++, h = (h + 1) & 255) {
        UqStat *s = &uq_stat[h];
        if (s->fn == fn || !s->fn) {
            s->fn = fn;
            s->calls++;
            s->us += us;
            return;
        }
    }
}
static void uq_report(void)
{
    rt_log("[uq] %u outer updates, %.2f ms each; by callback (nesting level, ms and calls per outer update):\n",
           uq_runs, uq_total_us / 1000.0 / uq_runs);
    for (int r = 0; r < 30; r++) {
        int best = -1;
        for (int k = 0; k < 256; k++)
            if (uq_stat[k].fn && (best < 0 || uq_stat[k].us > uq_stat[best].us))
                best = k;
        if (best < 0 || !uq_stat[best].us)
            break;
        rt_log("[uq]   %u 0x1%08x  %6.3f ms  %6.1f\n", uq_stat[best].fn >> 30, (uq_stat[best].fn & 0x3fffffffu) - 0x1000000u,
               uq_stat[best].us / 1000.0 / uq_runs, (double)uq_stat[best].calls / uq_runs);
        uq_stat[best].us = 0;
    }
    memset(uq_stat, 0, sizeof uq_stat);
    uq_runs = 0;
    uq_total_us = 0;
}
void nat__ZN8GameAnim6UpdateEP20ycUpdateQueueContext(Ctx *c);
void nat__ZN8GameAnim10PostUpdateEP20ycUpdateQueueContext(Ctx *c);
void nat__ZN10CombatCore6UpdateEP20ycUpdateQueueContext(Ctx *c);
static int uq_remove_marked(Ctx *c, uint64_t Q, uint64_t F);
/* the lines the next item's callback reads first, by the function its kind called last */
static uint32_t uq_kind_mp[64], uq_kind_fn[64];
static inline void uq_ahead(uint8_t *gm_, uint64_t it)
{
    const uint32_t o = (uint32_t)L64(it) + (uint32_t)((int32_t)(uint32_t)L64(it + 0x10) >> 1);
    const uint32_t mp = (uint32_t)L64(it + 8), k = mp >> 2 & 63;
    const uint32_t fn = uq_kind_mp[k] == mp ? uq_kind_fn[k] : 0;
    if (fn == 0x19a7b04) {           /* GameAnim::PostUpdate: its flags */
        AHEAD(GP(o + 0x1e4));
    } else if (fn == 0x19a7af0) {    /* GameAnim::Update */
        static const uint16_t at[] = { 0x10, 0x40, 0x110, 0x158, 0x17c, 0x1c9, 0x1e4, 0x248, 0x2d0, 0x3d8 };
        for (unsigned i = 0; i < sizeof at / sizeof *at; i++)
            AHEAD(GP(o + at[i]));
    } else if (fn == 0x1981fc4) {    /* CombatCore::Update */
        if (g_core_pld) {
            ahead_range(GP(o), 0x290);
        } else {
            static const uint16_t at[] = { 0x10, 0xc0, 0xd8, 0x1c8, 0x1e0, 0x268, 0x288 };
            for (unsigned i = 0; i < sizeof at / sizeof *at; i++)
                AHEAD(GP(o + at[i]));
        }
    } else {
        AHEAD(GP(o));
        AHEAD(GP(o + 0x20));
    }
}
/* MINA_CORE_PLD: the next item, a CombatCore::Update (its core asked for an item before): its
 * shapes (a plain read of the two pointers: nothing written) */
static inline void uq_ahead_core(uint8_t *gm_, uint64_t it)
{
    if (rt_ld64(GP(it + 0x18)))
        return;
    const uint32_t mp = (uint32_t)L64(it + 8), k = mp >> 2 & 63;
    if (uq_kind_mp[k] != mp || uq_kind_fn[k] != 0x1981fc4)
        return;
    const uint32_t o = (uint32_t)L64(it) + (uint32_t)((int32_t)(uint32_t)L64(it + 0x10) >> 1);
    const uint32_t a = (uint32_t)L64(o + 0xd0), d = (uint32_t)L64(o + 0xd8);
    if (a)
        ahead_range(GP(a), 0x260);
    if (d)
        ahead_range(GP(d), 0x1c0);
}
/* MINA_PU_TIME=1: the time in GameAnim::PostUpdate's calls that do something (MINA_FPS's lines) */
int g_pu_timed = -1;
uint64_t g_pu_us, g_pu_n;
/* ---- GameAnim::PostUpdate's transforms on two cores. In the update queue, the GameAnims'
 * PostUpdate come one after another (~1080 a fixed update in the tower; ~85% with nothing to do,
 * most do their transform while the tower moves: ~6 us each, ~10 ms a frame in the climb). The
 * memory trace of the climb (tools/vita/memtrace.py TRACE block GameAnim::PostUpdate): no
 * PostUpdate writes a word that another reads or writes. So the transforms of a run of them wait
 * (pu_obj) until any other callback comes (or the queue ends), then are done by the game thread and
 * the worker (par_run), 8 at a time. Only the plain ones: GameAnim::UpdateTransform at +0x80 of the
 * vtable, GameAnim::RecalcWorldTransform (the native: its state is the object's) at +0x48, no render
 * position modifier or the tower's (TowerScrollingBg::GetPerspectiveSkewedPosAndAngle: arithmetic and
 * sinf); a PostUpdate leaving its queue (bit 27 without 26) or of another kind runs here, in its
 * turn, after the waiting ones. MINA_NO_PU_PAR=1: one at a time. MINA_VERIFY_PU_PAR=1: each run
 * done again here (from the state before it), the objects, matrices, hook floats and boxes
 * compared. */
enum { PU_MAX = 1024, PU_CHUNK = 8 };
static uint32_t pu_obj[PU_MAX];
static int pu_n, pu_par = -1, pu_verify, pu_runs;
static void pu_init(void)
{
#ifdef MINA_MEMTRACE
    pu_par = 0;            /* (the worker's accesses are not traced) */
#else
    pu_par = !getenv("MINA_NO_PU_PAR") && !getenv("MINA_UQ_STATS") && !verify_xform();
#endif
    pu_verify = getenv("MINA_VERIFY_PU_PAR") != NULL;
    rt_log("[pu] GameAnim::PostUpdate's transforms: %s%s\n", pu_par ? "on two cores" : "one at a time",
           pu_par && pu_verify ? " (verified)" : "");
}
static inline int pu_eligible(uint8_t *gm_, uint64_t O, uint32_t af)
{
    if ((af & (1u << 27)) && !(af & (1u << 26)))
        return 0;
    const uint64_t vt = lp(O);
    if (lp(vt + 0x80) != 0x19a6c90 || lp(vt + 0x48) != 0x19a65c4)
        return 0;
    const uint64_t h = lp(O + 0x2b8);
    return !h || lp(lp(h) + 0x60) == 0x1728850;
}
static int pu_count;
static void pu_job(Ctx *c, int i, int thr)
{
    (void)thr;
    GM_BEGIN;
    const int end = (i + 1) * PU_CHUNK < pu_count ? (i + 1) * PU_CHUNK : pu_count;
    const uint64_t sp = c->sp;
    for (int k = i * PU_CHUNK; k < end; k++) {
        c->sp = sp;             /* (the recompiled code returns with sp where its own calls left it) */
        c->x[0] = pu_obj[k];
        gameanim_xform(c, gm_, pu_obj[k]);
    }
    c->sp = sp;
}
static void pu_flush(Ctx *c, uint64_t F)
{
    GM_BEGIN;
    const int n = pu_n;
    pu_n = 0;
    pu_count = n;
    c->sp = F;
    const int bdt = bd_s;
    const uint64_t tf = bdt ? bd_now() : 0, sf = bd_stamps;
    const uint64_t t = g_pu_timed ? now_us() : 0;
    static RwtSnap *before, *mine;
    if (pu_verify) {
        if (!before) {
            before = malloc(sizeof *before * PU_MAX);
            mine = malloc(sizeof *mine * PU_MAX);
        }
        for (int k = 0; k < n; k++) {
            memset(&before[k], 0, sizeof *before);
            rwt_take(pu_obj[k], &before[k]);
        }
    }
    par_tag = 0;
    par_run(c, pu_job, (n + PU_CHUNK - 1) / PU_CHUNK);
    if (bdt) {
        BdQ *b = &bd_q[bd_fine][bd_cur];
        const uint64_t tf1 = bd_now();
        b->flush_us += tf1 - tf;
        bd_h(&bd_h_flush, tf1 - tf);
        b->flush_stamps += bd_stamps - sf;
        b->flush_n++;
    }
    if (g_pu_timed) {
        g_pu_us += now_us() - t;
        g_pu_n += n;
    }
    if (pu_verify) {
        static uint32_t checked, bad;
        static RwtSnap theirs;
        for (int k = 0; k < n; k++) {
            memset(&mine[k], 0, sizeof *mine);
            rwt_take(pu_obj[k], &mine[k]);
        }
        for (int k = 0; k < n; k++)
            rwt_put(pu_obj[k], &before[k]);
        for (int k = 0; k < n; k++) {
            c->sp = F;
            c->x[0] = pu_obj[k];
            gameanim_xform(c, gm_, pu_obj[k]);
        }
        c->sp = F;
        for (int k = 0; k < n; k++) {
            memset(&theirs, 0, sizeof theirs);
            rwt_take(pu_obj[k], &theirs);
            checked++;
            if (memcmp(&mine[k], &theirs, sizeof theirs) && bad++ < 10) {
                const uint8_t *a = (const uint8_t *)&mine[k], *b = (const uint8_t *)&theirs;
                size_t j = 0;
                while (a[j] == b[j])
                    j++;
                rt_log("[verify] PostUpdate on two cores differs: object %#x, snapshot byte %#x\n", pu_obj[k], (unsigned)j);
            }
        }
        if (checked >> 14 != (checked - (uint32_t)n) >> 14)
            rt_log("[verify] PostUpdate on two cores: %u checked, %u differ (worker: %u units)\n", checked, bad,
                   par_by_worker);
    }
}
/* MINA_UQ_ICOUNT=1 (Vita3K-icount.app): ycUpdateQueue::Update's own work in guest instructions
 * (v3k_icount), item by item, with the fast paths on. Each queue run is cut into segments between
 * counter reads: the queue's setup, each item's part before its callback and after it (by the
 * item's kind), the transforms waiting for two cores (pu_flush), the removals and the end; one
 * read's own instructions (measured at the start: the least of back-to-back reads) taken off each
 * segment. Callbacks counted apart, nested queues inside them. Reported every 100 frames, by fixed
 * update. */
enum { UQI_SKIP, UQI_PU_NOOP, UQI_PU_DEFER, UQI_PU_CALL, UQI_GA_UPD, UQI_CC_UPD, UQI_IC, UQI_SETUP,
       UQI_FLUSH, UQI_TAIL, UQI_N };
static const char *const uqi_name[UQI_N] = { "removed (skipped)", "PostUpdate, nothing to do", "PostUpdate, to two cores",
                                             "PostUpdate, called", "GameAnim::Update", "CombatCore::Update",
                                             "other (call cache)", "queue setup", "pu_flush", "removals + end" };
static int uqi_on = -1;
static uint64_t uqi_k, uqi_seg[UQI_N], uqi_n[UQI_N], uqi_cb[UQI_N], uqi_runs, uqi_pages, uqi_icmiss;
static uint32_t uqi_frame0, uqi_fixed0;
static void uqi_init(void)
{
    uqi_on = getenv("MINA_UQ_ICOUNT") && v3k_icount_on();
    if (!uqi_on)
        return;
    uint64_t k = ~0ull;
    for (int i = 0; i < 64; i++) {
        const uint64_t a = v3k_icount(), b = v3k_icount();
        if (b - a < k)
            k = b - a;
    }
    uqi_k = k;
    rt_log("[uqi] ycUpdateQueue::Update in guest instructions; one counter read: %llu instructions\n",
           (unsigned long long)k);
}
/* by callback (its address): calls and instructions, the queue runs inside it apart (uqi_child:
 * the instructions of the queue runs nested in the call under way) */
typedef struct { uint32_t fn, n; uint64_t ins, nest; } UqiFn;
static UqiFn uqi_fn[1024];
static uint64_t uqi_child;
static void uqi_fn_note(uint32_t fn, uint64_t ins)
{
    uint32_t h = (fn >> 2) * 0x9e3779b1u >> 22;
    while (uqi_fn[h].fn && uqi_fn[h].fn != fn)
        h = (h + 1) & 1023;
    UqiFn *e = &uqi_fn[h];
    e->fn = fn;
    e->n++;
    e->ins += ins - uqi_child;
    e->nest += uqi_child;
}
static int uqi_fn_cmp(const void *a, const void *b)
{
    const UqiFn *x = a, *y = b;
    return x->ins < y->ins ? 1 : x->ins > y->ins ? -1 : 0;
}
static void uqi_fn_report(uint32_t fx)
{
    static UqiFn t[1024];
    int n = 0;
    uint64_t all = 0;
    for (int i = 0; i < 1024; i++)
        if (uqi_fn[i].fn) {
            t[n++] = uqi_fn[i];
            all += uqi_fn[i].ins;
        }
    qsort(t, n, sizeof *t, uqi_fn_cmp);
    rt_log("[uqi] callbacks by their own instructions (queue runs inside apart), %d kinds, %.0f a fixed update in all\n", n,
           (double)all / fx);
    for (int i = 0; i < n && i < 30; i++)
        rt_log("[uqi]   fn %#010x (game %#llx) %7.1f calls %9.0f instr a fixed update (%.0f a call)%s%.0f\n", t[i].fn,
               (unsigned long long)t[i].fn + 0xff000000ull, (double)t[i].n / fx, (double)t[i].ins / fx,
               (double)t[i].ins / t[i].n, t[i].nest ? ", queues inside " : "", t[i].nest ? (double)t[i].nest / fx : 0.0);
    memset(uqi_fn, 0, sizeof uqi_fn);
}
static void uqi_report(void)
{
    const uint32_t fx = g_fixed_mono - uqi_fixed0;
    if (!fx)
        return;
    uint64_t items = 0, own = 0;
    for (int i = 0; i < UQI_N; i++) {
        own += uqi_seg[i];
        if (i <= UQI_IC)
            items += uqi_n[i];
    }
    rt_log("[uqi] %u fixed updates: %.1f queue runs, %.1f pages, %.1f items, the queue's own %.0f instructions a fixed update (%.1f an item); call cache misses %.1f\n",
           fx, (double)uqi_runs / fx, (double)uqi_pages / fx, (double)items / fx, (double)own / fx,
           items ? (double)own / items : 0.0, (double)uqi_icmiss / fx);
    for (int i = 0; i < UQI_N; i++)
        if (uqi_n[i] || uqi_seg[i])
            rt_log("[uqi]   %-26s %7.1f a fixed update, own %8.0f instr (%.1f each)%s%.0f%s\n", uqi_name[i],
                   (double)uqi_n[i] / fx, (double)uqi_seg[i] / fx, uqi_n[i] ? (double)uqi_seg[i] / uqi_n[i] : 0.0,
                   uqi_cb[i] ? ", callbacks " : "", uqi_cb[i] ? (double)uqi_cb[i] / fx : 0.0, uqi_cb[i] ? " instr" : "");
    memset(uqi_seg, 0, sizeof uqi_seg);
    memset(uqi_n, 0, sizeof uqi_n);
    memset(uqi_cb, 0, sizeof uqi_cb);
    uqi_fn_report(fx);
    uqi_runs = uqi_pages = uqi_icmiss = 0;
    uqi_fixed0 = g_fixed_mono;
    uqi_frame0 = g_frames_mono;
}
/* a segment ends: its instructions to kind k */
#define UQI_MARK(k)                                         \
    do {                                                    \
        if (iq) {                                           \
            const uint64_t n_ = v3k_icount();               \
            uqi_seg[k] += n_ - ilast - uqi_k;               \
            ilast = n_;                                     \
            uqi_child = 0;                                  \
        }                                                   \
    } while (0)
#define UQI_CB(k)                                           \
    do {                                                    \
        if (iq) {                                           \
            const uint64_t n_ = v3k_icount();               \
            uqi_cb[k] += n_ - ilast - uqi_k;                \
            uqi_fn_note((uint32_t)fn, n_ - ilast - uqi_k);  \
            ilast = n_;                                     \
        }                                                   \
    } while (0)
#define UQI_SET(k)                                          \
    do {                                                    \
        if (iq) {                                           \
            icat = (k);                                     \
            uqi_n[icat]++;                                  \
        }                                                   \
    } while (0)
/* ---- ycUpdateQueue::Update's loop, leaner (the fast paths on, no MINA_UQ_STATS or timed
 * breakdown): the item read once as six words, its target found with 32-bit compares, a
 * PostUpdate with nothing to do left before the registers are set (nothing is called: x0/x1/x8
 * are the caller's scratch registers), the prefetch tables written only with the prefetch on, the
 * items counted once a run (MINA_CALLS), and no breakdown reads in the loop. The same callbacks in
 * the same order with the same x0, x1, x8 and sp; the same transforms put off and done at the same
 * points (pu_flush). MINA_UQ_OLD=1: the loop before. MINA_VERIFY_UQ_SEQ=1: at each item, what the
 * loop before would do from the same state (skip, nothing to do, put off, call; a pu_flush first;
 * the target and its registers) worked out first and compared with what this loop does. */
static int uq_old = -1, uq_vseq;
enum { UQA_SKIP, UQA_NOOP, UQA_DEFER, UQA_CALL };
typedef struct {
    int act, flush;
    uint64_t fn, x0, x1;
} UqRef;
static uint64_t uqv_checked, uqv_bad, uqv_calls, uqv_noop, uqv_defer, uqv_skip, uqv_flush;
/* the loop before, its decision for the item at `it` (reads only) */
static void uq_ref(uint8_t *gm_, uint64_t Q, uint64_t it, UqRef *r)
{
    memset(r, 0, sizeof *r);
    if (L64(it + 0x18)) {
        r->act = UQA_SKIP;
        return;
    }
    const uint64_t obj = L64(it), mp = L64(it + 8), adj = L64(it + 0x10);
    const uint64_t x0 = obj + (uint64_t)((int64_t)adj >> 1);
    const uint64_t fn = (adj & 1) ? L64(L64(x0) + (uint32_t)mp) : mp;
    r->fn = fn;
    r->x0 = x0;
    r->x1 = L64(Q + 0x38);
    if (pu_n && fn != 0x19a7b04ull)
        r->flush = 1;
    r->act = UQA_CALL;
    if (fn == 0x19a7b04ull) {
        const uint32_t af = rt_ld32(GP(x0 + 0x1e4));
        if (gameanim_uq_off != 0 || (af & 0x0c000030u) != 0) {
            if (pu_par > 0 && gameanim_uq_off == 0 && pu_eligible(gm_, x0, af)) {
                r->act = UQA_DEFER;
                r->flush = pu_n + 1 == PU_MAX ? 2 : 0;
            } else if (pu_n)
                r->flush = 1;
        } else
            r->act = UQA_NOOP;
    }
}
static void uq_check(const UqRef *r, int act, int flush, const Ctx *c, uint64_t F)
{
    uqv_checked++;
    switch (act) {
    case UQA_SKIP: uqv_skip++; break;
    case UQA_NOOP: uqv_noop++; break;
    case UQA_DEFER: uqv_defer++; break;
    default: uqv_calls++; break;
    }
    if (flush)
        uqv_flush++;
    int bad = r->act != act || r->flush != flush;
    if (!bad && act == UQA_CALL)
        bad = c->x[0] != r->x0 || c->x[1] != r->x1 || c->x[8] != r->fn || c->sp != F;
    if (bad && uqv_bad++ < 10)
        rt_log("[verify] ycUpdateQueue::Update's loop differs: act %d/%d flush %d/%d fn %#llx/%#llx x0 %#llx/%#llx x1 %#llx/%#llx\n",
               act, r->act, flush, r->flush, (unsigned long long)c->x[8], (unsigned long long)r->fn,
               (unsigned long long)c->x[0], (unsigned long long)r->x0, (unsigned long long)c->x[1],
               (unsigned long long)r->x1);
    if ((uqv_checked & 0x3ffff) == 0)
        rt_log("[verify] ycUpdateQueue::Update's loop: %llu items checked (%llu calls, %llu nothing to do, %llu put off, %llu removed, %llu pu_flush first), %llu differ\n",
               (unsigned long long)uqv_checked, (unsigned long long)uqv_calls, (unsigned long long)uqv_noop,
               (unsigned long long)uqv_defer, (unsigned long long)uqv_skip, (unsigned long long)uqv_flush,
               (unsigned long long)uqv_bad);
}
static void uq_update(Ctx *c);
/* MINA_UQ_AB=1 (Vita3K-icount.app): the loop before and the lean one by turns of a frame (picked
 * by a hash of its number), each queue run's loop in guest instructions with its callbacks and the
 * transforms put off (pu_flush) taken off: each call between two counter reads, the same code
 * around the calls in both loops (a flag tested at each call). The loops' own instructions an
 * item for each, logged every 1000 frames. */
static int uq_ab = -1, uqx_on;
static uint64_t uqx_cb, uqx_calls;             /* the run under way: its calls' instructions, calls */
static uint64_t uqx_own[2], uqx_items[2], uqx_ncalls[2], uqx_runs[2], uqx_k;
static uint32_t uqx_frame = ~0u, uqx_frame0;
#define CBX(x)                                                    \
    do {                                                          \
        if (uqx_on) {                                             \
            const uint64_t a_ = v3k_icount();                     \
            x;                                                    \
            uqx_cb += v3k_icount() - a_;                          \
            uqx_calls++;                                          \
        } else                                                    \
            x;                                                    \
    } while (0)
static void uqx_report(void)
{
    if (!uqx_items[0] || !uqx_items[1])
        return;
    const double a = (double)uqx_own[1] / uqx_items[1], b = (double)uqx_own[0] / uqx_items[0];
    rt_log("[uqab] the loops' own instructions an item: before %.1f (%llu runs, %llu items, %llu calls), lean %.1f (%llu runs, %llu items, %llu calls): %+.1f (%+.1f%%)\n",
           a, (unsigned long long)uqx_runs[1], (unsigned long long)uqx_items[1], (unsigned long long)uqx_ncalls[1],
           b, (unsigned long long)uqx_runs[0], (unsigned long long)uqx_items[0], (unsigned long long)uqx_ncalls[0],
           b - a, 100.0 * (b - a) / a);
    memset(uqx_own, 0, sizeof uqx_own);
    memset(uqx_items, 0, sizeof uqx_items);
    memset(uqx_ncalls, 0, sizeof uqx_ncalls);
    memset(uqx_runs, 0, sizeof uqx_runs);
}
void nat__ZN13ycUpdateQueue6UpdateEf(Ctx *c)
{
    THR_AUDIT(c);
    const uint32_t uq = rwt_uq_fn;
    uq_update(c);
    rwt_uq_fn = uq;
}
static const GuestFunc *uq_ic[256];     /* the callbacks' call cache (both loops) */
/* the lean loop's calls: with xq, bracketed for MINA_UQ_AB */
#define UQ_CB_(x)              \
    do {                       \
        if (xq)                \
            CBX(x);            \
        else                   \
            x;                 \
    } while (0)
#define UQ_FLUSH_() UQ_CB_(pu_flush(c, F))
#define UQ_IC_(t, slot) UQ_CB_(RT_CALL_IC(c, (t), (slot)))
/* the lean loop, made for each combination of MINA_UQ_ICOUNT and MINA_VERIFY_UQ_SEQ (constants
 * here: none of their code in the plain one) */
static inline __attribute__((always_inline)) void uq_loop(Ctx *c, uint8_t *gm_, uint64_t Q, uint64_t F, const int iq,
                                                          const int vq, const int xq, uint64_t *ilastp, int *icatp)
{
    const int ahead = g_ahead;
    uint64_t ilast = *ilastp;
    int icat = *icatp;
    UqRef ref;
    int fl = 0;
    uint32_t nitems = 0;
    for (uint64_t page = L64(Q + 0x28); page; page = L64(page + 8)) {
        if (iq)
            uqi_pages++;
        const uint8_t *const pcnt = GP(page + 0x10);
        uint64_t it = page + 0x18;
        for (uint32_t i = 0;; i++, it += 0x28) {
            const uint64_t cnt = rt_ld64(pcnt);
            if ((uint64_t)i >= cnt)
                break;
            UQI_MARK(icat);
            icat = UQI_SKIP;
            const uint8_t *const ip = GP(it);
            if (ahead) {
                AHEAD(ip + 0x28 * 6);
                if ((uint64_t)i + 2 < cnt)
                    uq_ahead(gm_, it + 0x28 * 2);
                if (g_core_pld && (uint64_t)i + 1 < cnt)
                    uq_ahead_core(gm_, it + 0x28);
            }
            if (vq) {
                uq_ref(gm_, Q, it, &ref);
                fl = 0;
            }
            if (rt_ld64(ip + 0x18)) {
                if (iq)
                    uqi_n[UQI_SKIP]++;
                if (vq)
                    uq_check(&ref, UQA_SKIP, 0, c, F);
                continue;
            }
            nitems++;
            const uint64_t obj = rt_ld64(ip), mp = rt_ld64(ip + 8), adj = rt_ld64(ip + 0x10);
            const uint64_t x0 = obj + (uint64_t)((int64_t)adj >> 1);
            const uint64_t fn = (adj & 1) ? L64(L64(x0) + (uint32_t)mp) : mp;
            const uint32_t fnl = (uint32_t)fn, fnh = (uint32_t)(fn >> 32);
            if (ahead) {
                uq_kind_mp[(uint32_t)mp >> 2 & 63] = (uint32_t)mp;
                uq_kind_fn[(uint32_t)mp >> 2 & 63] = fnl;
            }
            if (fnh == 0 && fnl == 0x19a7b04u) {
                /* GameAnim::PostUpdate */
                rwt_uq_fn = fnl;    /* (MINA_RWT_REPEAT's origin, also for the transforms put off) */
                const uint32_t af = rt_ld32(GP(x0 + 0x1e4));
                const int off = gameanim_uq_off;
                if (off == 0 && (af & 0x0c000030u) == 0) {
                    UQI_SET(UQI_PU_NOOP);   /* (nothing to do: not called) */
                    if (vq)
                        uq_check(&ref, UQA_NOOP, 0, c, F);
                    continue;
                }
                if (pu_par > 0 && off == 0 && pu_eligible(gm_, x0, af)) {
                    pu_obj[pu_n++] = (uint32_t)x0;      /* (done with the next ones: pu_flush) */
                    UQI_SET(UQI_PU_DEFER);
                    if (pu_n == PU_MAX) {
                        if (vq)
                            fl = 2;
                        UQI_MARK(icat);
                        UQ_FLUSH_();
                        UQI_MARK(UQI_FLUSH);
                    }
                    if (vq)
                        uq_check(&ref, UQA_DEFER, fl, c, F);
                    continue;
                }
                UQI_SET(UQI_PU_CALL);
                if (pu_n) {
                    if (vq)
                        fl = 1;
                    UQI_MARK(icat);
                    UQ_FLUSH_();
                    UQI_MARK(UQI_FLUSH);
                }
                c->x[0] = x0;
                c->x[1] = L64(Q + 0x38);
                c->x[8] = fn;
                c->sp = F;
                if (vq)
                    uq_check(&ref, UQA_CALL, fl, c, F);
                const uint64_t t = g_pu_timed ? now_us() : 0;
                UQI_MARK(icat);
                UQ_CB_(nat__ZN8GameAnim10PostUpdateEP20ycUpdateQueueContext(c));
                UQI_CB(icat);
                if (g_pu_timed) {
                    g_pu_us += now_us() - t;
                    g_pu_n++;
                }
                continue;
            }
            if (pu_n) {
                if (vq)
                    fl = 1;
                UQI_MARK(UQI_FLUSH);
                UQ_FLUSH_();         /* (the transforms waiting are done before any other callback) */
                UQI_MARK(UQI_FLUSH);
            }
            c->x[0] = x0;
            c->x[1] = L64(Q + 0x38);
            c->x[8] = fn;
            c->sp = F;
            rwt_uq_fn = fnl;
            if (vq)
                uq_check(&ref, UQA_CALL, fl, c, F);
            if (fnh == 0 && fnl == 0x19a7af0u) {
                UQI_SET(UQI_GA_UPD);
                UQI_MARK(icat);
#if defined(MINA_PROFILE)
                if (__builtin_expect(cpcb_fn != 0, 0) && cpcb_match(fn) && cpcb_window(c))
                    ;
                else
#endif
                UQ_CB_(nat__ZN8GameAnim6UpdateEP20ycUpdateQueueContext(c));
                UQI_CB(icat);
            } else if (fnh == 0 && fnl == 0x1981fc4u) {
                UQI_SET(UQI_CC_UPD);
                UQI_MARK(icat);
                UQ_CB_(nat__ZN10CombatCore6UpdateEP20ycUpdateQueueContext(c));
                UQI_CB(icat);
            } else {
                /* the callback through a cache of the last target per hash of its address */
                UQI_SET(UQI_IC);
                UQI_MARK(icat);
                if (iq && (!uq_ic[fnl >> 2 & 255] || uq_ic[fnl >> 2 & 255]->addr != fn))
                    uqi_icmiss++;
#if defined(MINA_PROFILE)
                if (__builtin_expect(cpcb_fn != 0, 0) && cpcb_match(fn) && cpcb_window(c))
                    ;
                else
#endif
                UQ_IC_(fn, uq_ic[fnl >> 2 & 255]);
                UQI_CB(icat);
            }
        }
    }
    g_calls[11] += nitems;
    *ilastp = ilast;
    *icatp = icat;
}
#define UQ_LOOP_FN(name, iq, vq, xq)                                                      \
    static __attribute__((noinline)) void name(Ctx *c, uint8_t *gm_, uint64_t Q, uint64_t F, uint64_t *il, int *ic) \
    {                                                                                     \
        uq_loop(c, gm_, Q, F, iq, vq, xq, il, ic);                                        \
    }
UQ_LOOP_FN(uq_loop_plain, 0, 0, 0)
UQ_LOOP_FN(uq_loop_iq, 1, 0, 0)
UQ_LOOP_FN(uq_loop_vq, 0, 1, 0)
UQ_LOOP_FN(uq_loop_iqvq, 1, 1, 0)
UQ_LOOP_FN(uq_loop_xq, 0, 0, 1)

static void uq_update(Ctx *c)
{
    if (g_pu_timed < 0)
        g_pu_timed = getenv("MINA_PU_TIME") != NULL;
    if (pu_par <= 0 && ++pu_runs == 600)
        pu_init();
    static int on = -1;
    if (on < 0)
        on = getenv("MINA_UQ_STATS") != NULL;
    static int orig = -1;
    if (orig < 0)
        orig = rt_native_off("__ZN13ycUpdateQueue6UpdateEf");
    if (!on) {
        static int zdepth;
        if (zones_on() && !zdepth) {
            zdepth = 1;
            const uint64_t t = now_us();
            f_1e5c84_orig(c);
            g_zone_us[5] += now_us() - t;
            zdepth = 0;
            return;
        }
        if (orig) {
            f_1e5c84_orig(c);
            return;
        }
    }
    GM_BEGIN;
    if (uqi_on < 0)
        uqi_init();
    const int iq = uqi_on && !on;
    uint64_t ilast = iq ? v3k_icount() : 0;
    int icat = UQI_SETUP;
    const uint64_t irun0 = ilast, ich0 = uqi_child;
    if (iq && g_frames_mono - uqi_frame0 >= 100)
        uqi_report();
    if (iq)
        uqi_runs++;
    const int bdt = bd_s && bd_depth < 3 && !on, bdl = bd_depth;
    BdQ *const bq = &bd_q[bd_fine][bdt ? bdl : 0];
    const int bdc = bdt && bd_fine;     /* callback by callback */
    uint64_t tq0 = 0, sq0 = 0;
    if (bdt) {
        bd_depth++;
        bd_cur = bdl;
        tq0 = bd_now();
        sq0 = bd_stamps;
    }
    const uint64_t t0 = on ? now_us() : 0;
    const uint64_t Q = c->x[0];
    float s8;
    memcpy(&s8, &c->v[0], 4);
    const uint64_t saved_sp = c->sp, F = saved_sp - 0xc0;
    c->sp = F;
    uint8_t *f = GP(F);
    memset(f + 0x10, 0, 0x30);
    const uint64_t g = L64(0x6053520);
    memset(f + 0x40, 0, 16);
    memset(f + 0x50, 0, 8);
    memcpy(f + 0x58, &g, 8);
    memset(f + 0x60, 0, 8);
    memcpy(f + 0x68, &g, 8);
    int stored = 1;
    if (g) {
        c->x[0] = g;
        rt_call(c, L64(L64(g) + 0x28));
        if ((uint32_t)c->x[0]) {
            c->x[0] = g;
            c->x[1] = g;
            rt_call(c, L64(L64(g) + 0x38));
            stored = 0;
        }
    }
    if (stored)
        memcpy(f + 0x58, &g, 8);
    f = GP(F);
    memcpy(f + 0x10, GP(0x1d4a0c0), 16);
    memcpy(f + 0x20, GP(0x1d4a0e0), 16);
    memcpy(f + 0x30, GP(0x1d4a0d0), 16);
    memset(f + 0x60, 0, 8);
    memcpy(f + 8, &s8, 4);
    memcpy(f, &Q, 8);
    memcpy(GP(Q + 0x38), &F, 8);
    if (uq_old < 0) {
        uq_old = getenv("MINA_UQ_OLD") != NULL;
        uq_vseq = getenv("MINA_VERIFY_UQ_SEQ") != NULL;
        rt_log("[uq] ycUpdateQueue::Update's loop: %s%s\n", uq_old ? "the one before (MINA_UQ_OLD)" : "lean",
               uq_vseq && !uq_old ? " (verified against the one before)" : "");
    }
    if (uq_ab < 0) {
        uq_ab = getenv("MINA_UQ_AB") && v3k_icount_on();
        if (uq_ab) {
            uint64_t k = ~0ull;
            for (int i = 0; i < 64; i++) {
                const uint64_t a = v3k_icount(), b = v3k_icount();
                if (b - a < k)
                    k = b - a;
            }
            uqx_k = k;
            rt_log("[uqab] the two loops by turns of a frame; one counter read: %llu instructions\n", (unsigned long long)k);
        }
    }
    const int xab = uq_ab && !on && !bdt && !iq && !uq_vseq;
    uint64_t x_cb0 = 0, x_calls0 = 0, x_i0 = 0, x_items = 0;
    int x_m = 0, x_on0 = 0;
    if (xab) {
        if (g_frames_mono != uqx_frame) {
            uqx_frame = g_frames_mono;
            uq_old = (g_frames_mono * 0x9e3779b1u) >> 31;
            if (g_frames_mono - uqx_frame0 >= 1000) {
                uqx_report();
                uqx_frame0 = g_frames_mono;
            }
        }
        x_m = uq_old;
        for (uint64_t page = L64(Q + 0x28); page; page = L64(page + 8))
            x_items += L64(page + 0x10);
        x_cb0 = uqx_cb;
        x_calls0 = uqx_calls;
        x_on0 = uqx_on;
        uqx_cb = uqx_calls = 0;
        uqx_on = 1;
        x_i0 = v3k_icount();
    }
    if (!on && !bdt && !uq_old) {
        if (xab)
            uq_loop_xq(c, gm_, Q, F, &ilast, &icat);
        else if (!iq && !uq_vseq)
            uq_loop_plain(c, gm_, Q, F, &ilast, &icat);
        else if (!uq_vseq)
            uq_loop_iq(c, gm_, Q, F, &ilast, &icat);
        else if (!iq)
            uq_loop_vq(c, gm_, Q, F, &ilast, &icat);
        else
            uq_loop_iqvq(c, gm_, Q, F, &ilast, &icat);
    } else
    for (uint64_t page = L64(Q + 0x28); page; page = L64(page + 8)) {
        if (iq)
            uqi_pages++;
        for (uint64_t i = 0; i < L64(page + 0x10); i++) {
            const uint64_t it = page + 0x18 + 0x28 * i;
            UQI_MARK(icat);
            icat = UQI_SKIP;
            if (g_ahead) {
                AHEAD(GP(it + 0x28 * 6));
                if (i + 2 < L64(page + 0x10))
                    uq_ahead(gm_, it + 0x28 * 2);
                if (g_core_pld && i + 1 < L64(page + 0x10))
                    uq_ahead_core(gm_, it + 0x28);
            }
            if (bdt)
                bq->items++;
            if (L64(it + 0x18)) {
                if (iq)
                    uqi_n[UQI_SKIP]++;
                continue;
            }
            const uint64_t obj = L64(it), mp = L64(it + 8), adj = L64(it + 0x10);
            const uint64_t x0 = obj + (uint64_t)((int64_t)adj >> 1);
            const uint64_t fn = (adj & 1) ? L64(L64(x0) + (uint32_t)mp) : mp;
            uq_kind_mp[(uint32_t)mp >> 2 & 63] = (uint32_t)mp;
            uq_kind_fn[(uint32_t)mp >> 2 & 63] = (uint32_t)fn;
            if (pu_n && fn != 0x19a7b04ull) {
                UQI_MARK(UQI_FLUSH);
                CBX(pu_flush(c, F));         /* (the transforms waiting are done before any other callback) */
                UQI_MARK(UQI_FLUSH);
            }
            c->x[0] = x0;
            c->x[1] = L64(Q + 0x38);
            c->x[8] = fn;
            c->sp = F;
            rwt_uq_fn = (uint32_t)fn;    /* (MINA_RWT_REPEAT's origin) */
            if (!on) {
                /* the callback through a cache of the last target per hash of its address */
                const GuestFunc **const ic = uq_ic;
                CALLS(11);
                const uint64_t tcb = bdc ? bd_now() : 0, sc0 = bd_stamps, fl0 = bq->flush_us, fs0 = bq->flush_stamps;
                uint32_t bfn = (uint32_t)fn;
                /* the most called callbacks straight to their natives */
                if (fn == 0x19a7af0ull) {
                    UQI_SET(UQI_GA_UPD);
                    UQI_MARK(icat);
#if defined(MINA_PROFILE)
                    if (__builtin_expect(cpcb_fn != 0, 0) && cpcb_match(fn) && cpcb_window(c))
                        ;
                    else
#endif
                    CBX(nat__ZN8GameAnim6UpdateEP20ycUpdateQueueContext(c));
                    UQI_CB(icat);
                } else if (fn == 0x19a7b04ull) {
                    /* PostUpdate with nothing to do (no transform asked for, not leaving its
                     * queue; bit 5 already clear): ~85% of its 700 calls a step */
                    const uint32_t af = rt_ld32(GP(x0 + 0x1e4));
                    if (gameanim_uq_off != 0 || (af & 0x0c000030u) != 0) {
                        if (pu_par > 0 && gameanim_uq_off == 0 && pu_eligible(gm_, x0, af)) {
                            pu_obj[pu_n++] = (uint32_t)x0;      /* (done with the next ones: pu_flush) */
                            UQI_SET(UQI_PU_DEFER);
                            if (pu_n == PU_MAX) {
                                UQI_MARK(icat);
                                CBX(pu_flush(c, F));
                                UQI_MARK(UQI_FLUSH);
                            }
                            if (bdt)
                                bq->defer++;
                            continue;
                        }
                        UQI_SET(UQI_PU_CALL);
                        if (pu_n) {
                            UQI_MARK(icat);
                            CBX(pu_flush(c, F));
                            UQI_MARK(UQI_FLUSH);
                            c->x[0] = x0;
                            c->x[1] = L64(Q + 0x38);
                            c->x[8] = fn;
                            c->sp = F;
                        }
                        const uint64_t t = g_pu_timed ? now_us() : 0;
                        UQI_MARK(icat);
                        CBX(nat__ZN8GameAnim10PostUpdateEP20ycUpdateQueueContext(c));
                        UQI_CB(icat);
                        if (g_pu_timed) {
                            g_pu_us += now_us() - t;
                            g_pu_n++;
                        }
                    } else {
                        bfn = 1;        /* (nothing to do: not called) */
                        UQI_SET(UQI_PU_NOOP);
                    }
                }
                else if (fn == 0x1981fc4ull) {
                    UQI_SET(UQI_CC_UPD);
                    UQI_MARK(icat);
                    CBX(nat__ZN10CombatCore6UpdateEP20ycUpdateQueueContext(c));
                    UQI_CB(icat);
                } else {
                    UQI_SET(UQI_IC);
                    UQI_MARK(icat);
#if defined(MINA_PROFILE)
                    if (__builtin_expect(cp_cb_on(fn), 0))
                        CBX(cp_cb_call(c, fn));
                    else if (__builtin_expect(cpcb_fn != 0, 0) && cpcb_match(fn) && cpcb_window(c))
                        ;
                    else
#endif
                    CBX(RT_CALL_IC(c, fn, ic[(uint32_t)fn >> 2 & 255]));
                    UQI_CB(icat);
                }
                if (bdc) {
                    const uint64_t us = bd_now() - tcb - (bq->flush_us - fl0), st = bd_stamps - sc0 - (bq->flush_stamps - fs0);
                    bd_cur = bdl;       /* (back from a callback running a queue of its own) */
                    bd_cb_note(bfn | (uint32_t)bdl << 30, us, st);
                    bq->cb_us += us;
                    bq->cb_stamps += st;
                    bq->called++;
                }
                continue;
            }
            const uint64_t t = now_us();
            uq_depth++;
            rt_call(c, fn);
            uq_depth--;
            uq_note((uint32_t)fn, now_us() - t);
        }
    }
    if (xab) {
        const uint64_t tot = v3k_icount() - x_i0;
        /* (each bracketed call: one read inside its bracket, one outside; the end's read) */
        uqx_own[x_m] += tot - uqx_cb - uqx_calls * uqx_k - uqx_k;
        uqx_items[x_m] += x_items;
        uqx_ncalls[x_m] += uqx_calls;
        uqx_runs[x_m]++;
        uqx_cb = x_cb0;
        uqx_calls = x_calls0;
        uqx_on = x_on0;
    }
    UQI_MARK(icat);
    if (pu_n) {
        pu_flush(c, F);
        UQI_MARK(UQI_FLUSH);
    }
    icat = UQI_TAIL;
    const uint64_t ttail = bdt ? bd_now() : 0;
    c->sp = F;
    const int batched = uq_remove_marked(c, Q, F);
    for (uint64_t pi = 0, ii = 0; !batched;) {
        if (pi >= L64(F + 0x60))
            break;
        const uint64_t pages = L64(F + 0x40);
        const uint64_t item = L64(pages + 8 * pi) + L64(F + 0x10) + L64(F + 0x18) * ii;
        c->x[0] = Q;
        c->x[1] = L64(item);
        c->x[2] = L64(item + 8);
        c->sp = F;
        f_1e5f8c(c);
        const uint64_t cnt = L64(L64(L64(F + 0x40) + 8 * pi));
        if (ii + 1 == cnt) {
            ii = 0;
            pi++;
        } else
            ii++;
    }
    memset(GP(Q + 0x38), 0, 8);
    c->x[0] = F + 0x10;
    c->sp = F;
    f_1e5e34(c);
    c->sp = saved_sp;
    UQI_MARK(icat);
    if (iq)
        uqi_child = ich0 + (ilast - irun0) + uqi_k;     /* (this run, for the call it is in) */
    if (bdt) {
        const uint64_t t = bd_now();
        bq->tail_us += t - ttail;
        bq->us += t - tq0;
        if (bdl == 1 && !bd_fine)
            bd_h(&bd_h_q1, t - tq0);
        bq->stamps += bd_stamps - sq0;
        bq->runs++;
        bd_depth--;
        bd_cur = bdl > 0 ? bdl - 1 : 0;
    }
    if (on && uq_depth == 0) {
        uq_total_us += now_us() - t0;
        if (++uq_runs == 300)
            uq_report();
    }
}

/* ---- MINA_ZONES=1: time spent in a few of the game's functions (ms per frame in the [fps] lines) */
uint64_t g_zone_us[8];
const char *const g_zone_name[8] = { "PaletteComp", "LayerTransform", "TileRenderObj", "MessagePrompt",
                                     "HUDCamera", "UpdateQueue", "RefreshWorldTransform", "GameRender" };
int g_zones = -1;
static inline int zones_on(void)
{
    if (g_zones < 0)
        g_zones = getenv("MINA_ZONES") != NULL;
    return g_zones;
}
#define ZONE_NATIVE(nat, orig, k)                                                                        \
    void orig(Ctx *c);                                                                                    \
    void nat(Ctx *c)                                                                                      \
    {                                                                                                     \
        if (!zones_on()) {                                                                                \
            orig(c);                                                                                      \
            return;                                                                                       \
        }                                                                                                 \
        const uint64_t t = now_us();                                                                      \
        orig(c);                                                                                          \
        g_zone_us[k] += now_us() - t;                                                                     \
    }
void f_1b156c_orig(Ctx *c);
static int pm_try(Ctx *c, float dt);
static void pm_after(Ctx *c, uint64_t comp);
static void pm_verify(Ctx *c, uint64_t comp, const uint8_t *ents, uint64_t ne);
static uint32_t pm_nan_turn;
static void pm_nan_trial(Ctx *c, uint64_t comp, float dt);
void nat__ZN18ycPaletteComponent6UpdateEf(Ctx *c)
{
    THR_AUDIT(c);
    CALLS(8);
    static int skip = -1;               /* (measurement) */
    if (skip < 0)
        skip = getenv("MINA_SKIP_PAL") != NULL;
    if (skip)
        return;
    static int off = -1;
    if (off < 0)
        off = rt_native_off("PaletteScope");
    const uint64_t t = zones_on() ? now_us() : 0;
    const int was = pal_scope;
    const uint32_t avoid = pal_avoid;
    if (!off) {
        GM_BEGIN;
        pal_scope = 1;
        pal_gen++;
        pal_avoid = (uint32_t)lp(lp(c->x[0] + 0x88) + 0x18);
    }
    const uint64_t comp = c->x[0];
    {
        /* a step that would give the same palette: only the entries' times advance (pm_try) */
        static int verify = -1;
        if (verify < 0)
            verify = getenv("MINA_VERIFY_PALSKIP") != NULL;
        GM_BEGIN;
        const uint64_t x0 = c->x[0];
        const V128 v0 = c->v[0];
        static uint8_t ents[16 * 0x58];
        const uint64_t vec = lp(comp + 0x198), ne = rt_ld64(GP(comp + 0x1a0));
        if (verify && ne <= 16)
            memcpy(ents, GP(vec), ne * 0x58);
        if (verify && ne && ne <= 16 && (++pm_nan_turn & 63) == 0 && c != g_par_wc)
            pm_nan_trial(c, comp, v0.f[0]);
        const int skip = pm_try(c, v0.f[0]);
        c->x[0] = x0;
        c->v[0] = v0;
        if (skip < 0) {             /* (not the memo's thread) */
            pal_scope = was;
            pal_avoid = avoid;
            f_1b156c_orig(c);
            return;
        }
        if (skip) {
            CALLS(17);
            if (verify && ne <= 16)
                pm_verify(c, comp, ents, ne);
            pal_scope = was;
            pal_avoid = avoid;
            pal_gen++;
            return;
        }
    }
    static int calls_on = -1;
    if (calls_on < 0)
        g_calls_on = calls_on = getenv("MINA_CALLS") != NULL;
    uint64_t t0 = 0;
    int ne = 0;
    if (calls_on) {
        GM_BEGIN;
        ne = rt_ld64(GP(comp + 0x1a0)) == 0;
        if (!*(uint8_t *)GP(comp + 0xd0) || !*(uint8_t *)GP(comp + 0xd1))
            CALLS(16);
        if (ne)
            CALLS(13);
        t0 = now_us();
    }
    f_1b156c_orig(c);
    if (calls_on)
        g_calls[ne ? 14 : 15] += (uint32_t)(now_us() - t0);
    pm_after(c, comp);
    if (calls_on) {
        /* (MINA_CALLS) the component's palette after it: the same as the last time? */
        GM_BEGIN;
        const uint64_t P = lp(comp + 0x88);
        uint32_t h = 2166136261u;
        if (P) {
            const uint32_t n = rt_ld32(GP(P + 0x28)) & 0x3ff;
            const uint8_t *cols = GP(lp(P + 0x18)), *idx = GP(lp(P + 0x10));
            for (uint32_t i = 0; i < n * 4; i++)
                h = (h ^ cols[i]) * 16777619u;
            if (lp(P + 0x10))
                for (uint32_t i = 0; i < n; i++)
                    h = (h ^ idx[i]) * 16777619u;
            h ^= (uint32_t)rt_ld64(GP(P));
        }
        static uint32_t key[1024], val[1024];
        const uint32_t k = ((uint32_t)comp >> 3) * 2654435761u >> 22;
        if (key[k] == (uint32_t)comp && val[k] == h)
            CALLS(12);
        key[k] = (uint32_t)comp;
        val[k] = h;
    }
    pal_scope = was;
    pal_avoid = avoid;
    pal_gen++;
    if (t)
        g_zone_us[0] += now_us() - t;
}
ZONE_NATIVE(nat__ZN18TileLevelComponent20UpdateLayerTransformEj, f_7beff4_orig, 1)
ZONE_NATIVE(nat__ZN18TileLevelComponent27UpdateTileLevelRenderObjectEj, f_7bf3b8_orig, 2)
ZONE_NATIVE(nat__ZN20MessagePromptManager6UpdateEf, f_439148_orig, 3)
ZONE_NATIVE(nat__ZN9HUDCamera6UpdateEv, f_9b30f0_orig, 4)
void f_9a0b2c_orig(Ctx *c);
void nat__ZN4Game6RenderEv(Ctx *c)
{
    THR_AUDIT(c);
    extern int g_rs_on;
    if (__builtin_expect(g_rs_on != 0, 0)) {
        if (g_rs_on < 0)
            g_rs_on = !getenv("MINA_RENDER_STATS") ? 0 : strcmp(getenv("MINA_RENDER_STATS"), "2") ? 1 : 2;
        if (g_rs_on > 0) {
            void rs_frame(uint64_t ins);
            extern uint64_t g_rs_start, g_rs_last;
            const uint64_t i0 = v3k_icount();
            g_rs_start = i0;
            g_rs_last = 0;
            f_9a0b2c_orig(c);
            rs_frame(v3k_icount() - i0);
            return;
        }
    }
    if (!zones_on() && bd_init() <= 0) {
        f_9a0b2c_orig(c);
        return;
    }
    GtMark gm;
    gt_in(c, &gm);
    const uint64_t t = now_us();
    f_9a0b2c_orig(c);
    const uint64_t us = now_us() - t;
    gt_out(c, &gm, 2);
    g_zone_us[7] += us;
    bd_render_us += us;
    bd_render_n++;
    if (g_bd > 0)
        bd_h(&bd_h_render, us);
    if (bd_in_update)
        bd_render_nested++;
}

/* ---- TileLevelRenderObject::Render (x0 the object O, x1 the render context): a draw call
 * on the guest stack, a copy of the context's template (+0xb0, 0x220 bytes); its pipeline
 * from a table by a few flags (Jenkins' final mix, open addressing); 256 bytes of constants
 * from the command list's allocator: the object's matrix (translation snapped to whole
 * pixels), its color / 255, its depth range; the palette (SetOnDrawCall); then one draw per
 * index range (+0xd0/+0xd8, +0xe0/+0xe8). */
void f_1b5b10(Ctx *c);
void f_1df70c(Ctx *c);
void f_701d88_orig(Ctx *c);
static inline uint32_t rol32(uint32_t v, int r) { return v << r | v >> (32 - r); }
/* MINA_RENDER_STATS: the parts of a call between marks (zones 11..15) */
#define TZ_MARK(i) do { if (__builtin_expect(g_rs_on == 1, 0)) { const uint64_t u_ = v3k_icount(); g_rsz[i][0]++; \
    g_rsz[i][1] += u_ - tz_; tz_ = v3k_icount(); } } while (0)
#define TZ_SKIP() do { if (__builtin_expect(g_rs_on == 1, 0)) tz_ = v3k_icount(); } while (0)
static void tile_render_old(Ctx *c)
{
    GM_BEGIN;
    uint64_t tz_ = g_rs_on == 1 ? v3k_icount() : 0;
    const uint64_t O = c->x[0], T = c->x[1] + 0xb0;
    if (!L8(O + 0xb4))
        return;
    {
        const uint64_t s = L64(O + 0x28);
        if (ldfp(s + 0xc) < 0.0f || ldfp(s + 0x10) < 0.0f || ldfp(s + 0x14) < 0.0f)
            return;
    }
    const uint64_t list = L64(c->x[1] + 0x10);
    const uint64_t saved_sp = c->sp, D = saved_sp - 0x270;
    TZ_MARK(11);
    RSZ(8, copy_dc(GP(D), GP(T)));             /* NEON (memcpy: the library's, a call and a loop) */
    TZ_SKIP();
    /* the pipeline */
    {
        const uint64_t pal = L64(O + 0x98);
        const int lt = L64(0x60210c0) == 0 || (int32_t)L32(pal + 0x30) < 0;
        uint32_t key = lt ? 8 : 0x18;
        if (!(L8(O + 0xb0) == 0xff && L8(O + 0xb1) == 0xff && L8(O + 0xb2) == 0xff && L8(O + 0xb3) == 0xff))
            key |= 1;
        if (ldfp(O + 0xc0) < ldfp(O + 0xc4))
            key |= ldfp(O + 0xc8) > ldfp(O + 0xcc) ? 4 : 2;
        uint32_t a = 0xdeadc42cu, b = 0x8ef4c855u;
        uint32_t w11 = ((key + a) ^ b) + 0x59bd5389u;
        uint32_t w9 = w11 ^ a;
        uint32_t w12 = w9 - rol32(w11, 25);          /* ror 7 */
        uint32_t w10 = (w12 ^ b) - rol32(w12, 16);
        w11 = (w10 ^ w11) - rol32(w10, 4);           /* ror 28 */
        w12 = w11 ^ w12;
        w11 = w12 - rol32(w11, 14);                  /* ror 18 */
        w10 = (w11 ^ w10) - (w11 >> 8);
        const uint64_t tab = L64(0x60204b0);
        uint64_t h = w10, idx;
        int probes = 0;
        do {
            idx = h & 0xff;
            h++;
            if (++probes > 256) {
                /* not in the table: the original would spin here */
                static int told;
                if (told++ < 8)
                    rt_log("[tile] pipeline key %#x not in table %#llx (hash %#x, O %#llx, pal %#llx +0x30 %#x, "
                           "50210c0 %#llx, color %#x, c0..cc %f %f %f %f)\n", key, (unsigned long long)tab, w10,
                           (unsigned long long)O, (unsigned long long)pal, L32(pal + 0x30),
                           (unsigned long long)L64(0x60210c0), L32(O + 0xb0), ldfp(O + 0xc0), ldfp(O + 0xc4),
                           ldfp(O + 0xc8), ldfp(O + 0xcc));
                c->x[0] = O;
                c->x[1] = T - 0xb0;
                f_701d88_orig(c);
                return;
            }
        } while (L32(tab + idx * 8) != key);
        const uint32_t pi = L32(tab + idx * 8 + 4);
        const uint64_t pipe = L64(0x5ea1670 + 8 * (uint64_t)pi);
        memcpy(GP(D), &pipe, 8);
    }
    TZ_MARK(12);
    /* 256 bytes of constants */
    uint64_t al = L64(0x6039f88), blk = L64(al + 0x50), cur;
    if (blk && (blk - L64(blk + 8)) + 0x80000 > 0xff) {
        cur = L64(blk + 8);
    } else {
        const uint64_t heap = L64(0x6039f60);
        c->x[0] = heap;
        c->x[1] = 0x80000;
        c->x[2] = 0x100;
        c->x[3] = 0;
        c->x[4] = 0;
        c->x[5] = 0;
        c->sp = D;
        rt_call(c, L64(L64(heap)));
        blk = c->x[0];
        const uint64_t z = 0, end = blk + 0x100;
        memcpy(GP(blk), &z, 8);
        memcpy(GP(blk + 8), &end, 8);
        memcpy(GP(blk + 0x10), &z, 8);
        const uint64_t tail = L64(al + 0x50);
        memcpy(GP(tail ? tail : al + 0x48), &blk, 8);
        memcpy(GP(al + 0x50), &blk, 8);
        cur = L64(blk + 8);
        al = L64(0x6039f88);
    }
    {
        const uint64_t nx = cur + 0x100, blk2 = L64(al + 0x50);
        memcpy(GP(blk + 8), &nx, 8);
        memcpy(GP(D + 0x50), &blk2, 8);
        memcpy(GP(D + 0x58), &cur, 8);
        memcpy(GP(D + 0x60), GP(0x1d4e160), 8);
    }
    TZ_MARK(13);
    {
        float *k = GP(cur);
        memcpy(k, GP(L64(O + 8)), 64);
        const float s0 = ldfp(0x6039f5c), s1 = ldfp(0x6039f58);
        k[12] = floorf(k[12] * s0 + 0.5f) * s1;
        k[13] = floorf(k[13] * s0 + 0.5f) * s1;
        for (int i = 0; i < 4; i++)
            k[16 + i] = (float)L8(O + 0xb0 + i) / 255.0f;
        memset(&k[20], 0, 16);
        const float c0 = ldfp(O + 0xc0), c4 = ldfp(O + 0xc4);
        if (c0 < c4) {
            k[28] = c0;
            k[29] = c4;
            const float c8 = ldfp(O + 0xc8), cc = ldfp(O + 0xcc);
            k[30] = c8 < cc ? c8 : cc;
            k[31] = c8 > cc ? c8 : cc;
        }
    }
    TZ_MARK(14);
    c->x[0] = L64(O + 0x98);
    c->x[1] = D;
    c->x[2] = cur + 0x60;
    c->sp = D;
    RSZ(9, f_1b5b10(c));
    TZ_SKIP();
    uint8_t *d = GP(D);
    d[0x1e9] = 0;
    {
        const uint64_t z = 0, a8 = L64(0x603a548), a9 = L64(O + 0xa8), a28 = L64(0x604dc38);
        memcpy(d + 0x18, &z, 8);
        memcpy(d + 0x20, &a8, 8);
        memcpy(d + 0x8, &a9, 8);
        memcpy(d + 0x10, &z, 8);
        memcpy(d + 0x28, &a28, 8);
    }
    const uint8_t stencil = L8(O + 0xbc);
    if (stencil) {
        const uint16_t two = 2, ff = 0xffff;
        d[0x206] = 1;
        memcpy(d + 0x1fe, &two, 2);
        memcpy(d + 0x202, &two, 2);
        memcpy(d + 0x1f9, &ff, 2);
        d[0x1fb] = stencil;
    }
    for (int r = 0; r < 2; r++) {
        const uint64_t base = O + (r ? 0xe0 : 0xd0);
        const uint32_t cnt = *(uint16_t *)GP(base + 8);
        if (!cnt)
            break;
        d = GP(D);
        const uint32_t w200 = 0x200, one = 1, first = *(uint16_t *)GP(base + 0xa);
        const uint64_t idxbuf = L64(base);
        const uint16_t h1 = 1;
        memcpy(d + 0xf8, &w200, 4);
        memcpy(d + 0x100, &idxbuf, 8);
        d[0x1b8] = L8(O + 0xbd) ^ 1;
        memcpy(d + 0x1b9, &h1, 2);
        d[0x1bb] = 0x80;
        memcpy(d + 0x210, &first, 4);
        memcpy(d + 0x214, &cnt, 4);
        memcpy(d + 0x218, &one, 4);
        uint32_t fl;
        memcpy(&fl, d + 0x21c, 4);
        fl |= 1;
        memcpy(d + 0x21c, &fl, 4);
        c->x[0] = list;
        c->x[1] = D;
        c->sp = D;
        TZ_MARK(15);
        RSZ(10, f_1df70c(c));
        TZ_SKIP();
    }
    TZ_MARK(15);
    c->sp = saved_sp;
}

/* The same in fewer instructions (MINA_NO_TILE_FAST=1: tile_render_old above). The draw call is
 * made in the command list's entry (cmdlist_alloc, as ycRenderCmdList::DrawCall makes it, at the
 * point the game's DrawCall would: after the constants' memory) instead of on the stack and then
 * copied. An object with a second index range (+0xe0: none in the climb nor in 21 levels of warp
 * tours, MINA_VERIFY_TILE's count) goes to tile_render_old, the native verified before. The pipeline's
 * hash of the key (a function of the key alone, 32 keys) from a table; the probing as the game's.
 * The matrix copied with NEON. The snap's floorf inline (exact: |x| < 2^23 by truncation and a step down, else the library's;
 * a zero as it is), the colours' / 255 from a table of (float)i / 255.0f. SetOnDrawCall native
 * directly. MINA_VERIFY_TILE=1: each call made by both (this one, then the original with its
 * draw calls recorded at DrawCall, not added), the draw calls (but their constants' block and
 * address) and the constants compared; the native's stay in the list. */
static uint32_t tile_hash[32];
static float tile_inv255[256];
static int tile_tabs;
static inline float floor_exact(float x)
{
    if (!(fabsf(x) < 8388608.0f) || x == 0.0f)
        return floorf(x);
    float t = (float)(int32_t)x;
    if (t > x)
        t -= 1.0f;
    return t;
}
void nat__ZNK16ycPaletteTexture13SetOnDrawCallEP16ycRenderDrawCallPf(Ctx *c);
static int tile_render_fast(Ctx *c, uint64_t ent[2])
{
    GM_BEGIN;
    uint64_t tz_ = g_rs_on == 1 ? v3k_icount() : 0;
    const uint64_t O = c->x[0], T = c->x[1] + 0xb0;
    if (!L8(O + 0xb4))
        return 0;
    {
        const uint64_t s = L64(O + 0x28);
        if (ldfp(s + 0xc) < 0.0f || ldfp(s + 0x10) < 0.0f || ldfp(s + 0x14) < 0.0f)
            return 0;
    }
    if (*(uint16_t *)GP(O + 0xd8) && *(uint16_t *)GP(O + 0xe8)) {    /* two index ranges (nothing written yet) */
        tile_render_old(c);
        return -1;
    }
    if (__builtin_expect(!tile_tabs, 0)) {
        for (uint32_t key = 0; key < 32; key++) {
            uint32_t a = 0xdeadc42cu, b = 0x8ef4c855u;
            uint32_t w11 = ((key + a) ^ b) + 0x59bd5389u;
            uint32_t w9 = w11 ^ a;
            uint32_t w12 = w9 - rol32(w11, 25);
            uint32_t w10 = (w12 ^ b) - rol32(w12, 16);
            w11 = (w10 ^ w11) - rol32(w10, 4);
            w12 = w11 ^ w12;
            w11 = w12 - rol32(w11, 14);
            tile_hash[key] = (w11 ^ w10) - (w11 >> 8);
        }
        for (int i = 0; i < 256; i++)
            tile_inv255[i] = (float)i / 255.0f;
        tile_tabs = 1;
    }
    const uint64_t list = L64(c->x[1] + 0x10);
    const uint64_t saved_sp = c->sp, D0 = saved_sp - 0x270;
    TZ_MARK(11);
    /* the pipeline (reads only: before anything is written) */
    uint64_t pipe;
    {
        const uint64_t pal = L64(O + 0x98);
        const int lt = L64(0x60210c0) == 0 || (int32_t)L32(pal + 0x30) < 0;
        uint32_t key = lt ? 8 : 0x18;
        if (!(L32(O + 0xb0) == 0xffffffffu))
            key |= 1;
        if (ldfp(O + 0xc0) < ldfp(O + 0xc4))
            key |= ldfp(O + 0xc8) > ldfp(O + 0xcc) ? 4 : 2;
        const uint64_t tab = L64(0x60204b0);
        uint32_t h = tile_hash[key];
        int probes = 0;
        while (L32(tab + (uint64_t)(h & 0xff) * 8) != key) {
            h++;
            if (++probes >= 256) {
                c->x[0] = O;
                c->x[1] = T - 0xb0;
                tile_render_old(c);    /* (it logs the key and runs the original) */
                return 0;
            }
        }
        pipe = L64(0x5ea1670 + 8 * (uint64_t)L32(tab + (uint64_t)(h & 0xff) * 8 + 4));
    }
    TZ_MARK(12);
    /* 256 bytes of constants */
    uint64_t al = L64(0x6039f88), blk = L64(al + 0x50), cur;
    if (blk && (blk - L64(blk + 8)) + 0x80000 > 0xff) {
        cur = L64(blk + 8);
    } else {
        const uint64_t heap = L64(0x6039f60);
        c->x[0] = heap;
        c->x[1] = 0x80000;
        c->x[2] = 0x100;
        c->x[3] = 0;
        c->x[4] = 0;
        c->x[5] = 0;
        c->sp = D0;
        rt_call(c, L64(L64(heap)));
        blk = c->x[0];
        const uint64_t z = 0, end = blk + 0x100;
        memcpy(GP(blk), &z, 8);
        memcpy(GP(blk + 8), &end, 8);
        memcpy(GP(blk + 0x10), &z, 8);
        const uint64_t tail = L64(al + 0x50);
        memcpy(GP(tail ? tail : al + 0x48), &blk, 8);
        memcpy(GP(al + 0x50), &blk, 8);
        cur = L64(blk + 8);
        al = L64(0x6039f88);
    }
    const uint64_t nx = cur + 0x100, blk2 = L64(al + 0x50);
    memcpy(GP(blk + 8), &nx, 8);
    /* the draw call's place: the list's entry when there is a draw */
    const uint16_t cnt0 = *(uint16_t *)GP(O + 0xd8);
    uint64_t D = D0, e = 0;
    c->sp = D0;
    if (cnt0) {
        e = cmdlist_alloc(c, list);
        memcpy(GP(e), GP(0x1d4e3b8), 8);
        D = e + 8;
    }
    TZ_MARK(13);
    RSZ(8, copy_dc(GP(D), GP(T)));
    TZ_SKIP();
    uint8_t *d = GP(D);
    memcpy(d, &pipe, 8);
    memcpy(d + 0x50, &blk2, 8);
    memcpy(d + 0x58, &cur, 8);
    memcpy(d + 0x60, GP(0x1d4e160), 8);
    {
        float *k = GP(cur);
        put_mat(k, GP(L64(O + 8)));      /* (NEON, the bytes as they are; memcpy: a word loop) */
        const float s0 = ldfp(0x6039f5c), s1 = ldfp(0x6039f58);
        k[12] = floor_exact(k[12] * s0 + 0.5f) * s1;
        k[13] = floor_exact(k[13] * s0 + 0.5f) * s1;
        const uint8_t *col = GP(O + 0xb0);
        for (int i = 0; i < 4; i++)
            k[16 + i] = tile_inv255[col[i]];
        memset(&k[20], 0, 16);
        const float c0 = ldfp(O + 0xc0), c4 = ldfp(O + 0xc4);
        if (c0 < c4) {
            k[28] = c0;
            k[29] = c4;
            const float c8 = ldfp(O + 0xc8), cc = ldfp(O + 0xcc);
            k[30] = c8 < cc ? c8 : cc;
            k[31] = c8 > cc ? c8 : cc;
        }
    }
    TZ_MARK(14);
    c->x[0] = L64(O + 0x98);
    c->x[1] = D;
    c->x[2] = cur + 0x60;
    c->sp = D0;
    RSZ(9, nat__ZNK16ycPaletteTexture13SetOnDrawCallEP16ycRenderDrawCallPf(c));
    TZ_SKIP();
    d = GP(D);
    d[0x1e9] = 0;
    {
        const uint64_t z = 0, a8 = L64(0x603a548), a9 = L64(O + 0xa8), a28 = L64(0x604dc38);
        memcpy(d + 0x18, &z, 8);
        memcpy(d + 0x20, &a8, 8);
        memcpy(d + 0x8, &a9, 8);
        memcpy(d + 0x10, &z, 8);
        memcpy(d + 0x28, &a28, 8);
    }
    const uint8_t stencil = L8(O + 0xbc);
    if (stencil) {
        const uint16_t two = 2, ff = 0xffff;
        d[0x206] = 1;
        memcpy(d + 0x1fe, &two, 2);
        memcpy(d + 0x202, &two, 2);
        memcpy(d + 0x1f9, &ff, 2);
        d[0x1fb] = stencil;
    }
    int n = 0;
    {   /* the first index range (the second's count is 0 here: no more draws) */
        const uint64_t base = O + 0xd0;
        const uint32_t cnt = *(uint16_t *)GP(base + 8);
        if (!cnt)
            goto done;
        d = GP(D);
        const uint32_t w200 = 0x200, one = 1, first = *(uint16_t *)GP(base + 0xa);
        const uint64_t idxbuf = L64(base);
        const uint16_t h1 = 1;
        memcpy(d + 0xf8, &w200, 4);
        memcpy(d + 0x100, &idxbuf, 8);
        d[0x1b8] = L8(O + 0xbd) ^ 1;
        memcpy(d + 0x1b9, &h1, 2);
        d[0x1bb] = 0x80;
        memcpy(d + 0x210, &first, 4);
        memcpy(d + 0x214, &cnt, 4);
        memcpy(d + 0x218, &one, 4);
        uint32_t fl;
        memcpy(&fl, d + 0x21c, 4);
        fl |= 1;
        memcpy(d + 0x21c, &fl, 4);
        if (ent)
            ent[n] = e;
        n++;
    }
done:
    TZ_MARK(15);
    c->sp = saved_sp;
    return n;
}
void nat__ZN21TileLevelRenderObject6RenderERKN14ycRenderObject9RenderCtxE(Ctx *c)
{
    THR_AUDIT(c);
    static int mode = -1;
    if (__builtin_expect(mode < 0, 0)) {
        mode = getenv("MINA_NO_TILE_FAST") ? 0 : getenv("MINA_VERIFY_TILE") ? 2 : 1;
        rt_log("[tile] TileLevelRenderObject::Render: %s\n", mode == 0 ? "as before" : mode == 2 ? "in the list's entries (verified)" : "in the list's entries");
    }
    if (mode == 1) {
        tile_render_fast(c, NULL);
        return;
    }
    if (mode == 0) {
        tile_render_old(c);
        return;
    }
    GM_BEGIN;
    static uint32_t checked, draws, bad;
    const Ctx save = *c;
    const uint64_t list = L64(c->x[1] + 0x10), O = c->x[0];
    uint64_t ent[2] = { 0, 0 };
    static uint32_t fell;
    const int n = tile_render_fast(c, ent);
    if (n < 0) {      /* (two index ranges: the previous native ran) */
        if (!fell++)
            rt_log("[verify] tile render: an object with two index ranges (%#llx): the previous native\n", (unsigned long long)O);
        return;
    }
    uint8_t mine[2][0x220], mk[2][0x100];
    for (int i = 0; i < n && i < 2; i++) {
        memcpy(mine[i], GP(ent[i] + 8), 0x220);
        uint64_t kp;
        memcpy(&kp, mine[i] + 0x58, 8);
        memcpy(mk[i], GP(kp), 0x100);
    }
    const Ctx after = *c;
    *c = save;
    tile_capture = 1;
    tile_cap_n = 0;
    f_701d88_orig(c);
    tile_capture = 0;
    *c = after;
    checked++;
    draws += (uint32_t)n;
    int differ = n != tile_cap_n;
    const int krange = ldfp(O + 0xc0) < ldfp(O + 0xc4);
    for (int i = 0; i < n && i < 2 && !differ; i++) {
        uint8_t *a = mine[i], *b = tile_cap_dc[i], *ka = mk[i], *kb = tile_cap_k[i];
        memset(a + 0x50, 0, 16);     /* the constants' block and address */
        memset(b + 0x50, 0, 16);
        memset(ka + 0x68, 0, 8);     /* written by neither */
        memset(kb + 0x68, 0, 8);
        if (!krange) {
            memset(ka + 0x70, 0, 16);
            memset(kb + 0x70, 0, 16);
        }
        memset(ka + 0x80, 0, 0x80);
        memset(kb + 0x80, 0, 0x80);
        if (memcmp(a, b, 0x220) || memcmp(ka, kb, 0x100) || tile_cap_list[i] != list) {
            differ = 1;
            int j = 0, m = 0;
            while (j < 0x220 && a[j] == b[j])
                j++;
            while (m < 0x100 && ka[m] == kb[m])
                m++;
            if (bad < 10)
                rt_log("[verify] tile render differs: object %#llx draw %d: draw call byte %#x (%#x/%#x), constants byte %#x\n",
                       (unsigned long long)O, i, j, j < 0x220 ? a[j] : 0, j < 0x220 ? b[j] : 0, m);
        }
    }
    if (differ && n != tile_cap_n && bad < 10)
        rt_log("[verify] tile render differs: object %#llx: %d draw calls / %d\n", (unsigned long long)O, n, tile_cap_n);
    bad += differ;
    if ((checked & 0xfff) == 0)
        rt_log("[verify] tile render: %u checked (%u draw calls; %u with two index ranges, by the previous native), %u differ\n", checked, draws, fell, bad);
}

/* ---- ycSysAllocator::Alloc / Free ------------------------------------------------------------
 * ycCutterAnimRenderObject::Render and ycDrawUtil::Render take 512 KiB of scratch
 * (align 256) from the system allocator for each render and give it back: ~25 such
 * blocks a second through newlib's heap, which cut its free space into thousands of
 * pieces until a 1.25 MiB block could not be found (Vita3K, a tour of 12 levels at
 * the console's speed; the console's crashes). Those blocks stay in a pool instead:
 * up to SCRATCH_POOL of them, made by the game's Alloc (its header intact), handed
 * out again by Alloc and taken back by Free. MINA_BIGLOG: blocks of 256 KiB or more. */
void f_1e4b08_orig(Ctx *c);
void f_1e4b5c_orig(Ctx *c);
#define SCRATCH_POOL 16
static uint32_t scratch_known[SCRATCH_POOL], scratch_free[SCRATCH_POOL];
static int nscratch_known, nscratch_free;
/* (Free, every call, any size: scratch_known only grows, an entry written before the count that
 * shows it (release store, acquire load): an address not among the known ones is the game's
 * Free's without the lock; a known one is taken back under it as before. A scratch block is
 * known before Alloc hands it out, so a Free of it never races its own entry. MINA_LK_AB bit 4:
 * the lock every time) */
static int scratch_is_known(uint32_t a)
{
    const int n = __atomic_load_n(&nscratch_known, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++)
        if (scratch_known[i] == a)
            return 1;
    return 0;
}
static pthread_mutex_t scratch_lock = PTHREAD_MUTEX_INITIALIZER;
void nat__ZN14ycSysAllocator5AllocEyy11ycAllocInfoPKcjy(Ctx *c)
{
    THR_AUDIT(c);
    static int on = -1;
    if (on < 0)
        on = getenv("MINA_BIGLOG") != NULL;
    if (on && c->x[1] >= (256u << 10)) {
        static int told;
        if (told++ < 60)
            rt_log("[big] ycSysAllocator::Alloc %llu align %llu\n", (unsigned long long)c->x[1],
                   (unsigned long long)c->x[2]);
    }
    const int scratch = c->x[1] == 0x80000 && c->x[2] == 0x100;
    if (scratch) {
        pthread_mutex_lock(&scratch_lock);
        const uint32_t a = nscratch_free ? scratch_free[--nscratch_free] : 0;
        pthread_mutex_unlock(&scratch_lock);
        if (a) {
            c->x[0] = a;
            return;
        }
    }
    f_1e4b08_orig(c);
    if (scratch && c->x[0]) {
        pthread_mutex_lock(&scratch_lock);
        if (nscratch_known < SCRATCH_POOL) {
            scratch_known[nscratch_known] = (uint32_t)c->x[0];
            __atomic_store_n(&nscratch_known, nscratch_known + 1, __ATOMIC_RELEASE);
        }
        pthread_mutex_unlock(&scratch_lock);
    }
}
static void ycsys_free(Ctx *c);
void nat__ZN14ycSysAllocator4FreeEPvy(Ctx *c)
{
    THR_AUDIT(c);
    extern int g_lk_ab;
    if (g_lk_ab) {                          /* (MINA_LK_AB: its instructions) */
        void lk_meas(int m, uint64_t i0);
        const uint64_t i0 = v3k_icount();
        ycsys_free(c);
        lk_meas(2, i0);
        return;
    }
    ycsys_free(c);
}
static void ycsys_free(Ctx *c)
{
    const uint32_t a = (uint32_t)c->x[1];
    extern int g_lk_old;
    if (a && ((g_lk_old & 4) || scratch_is_known(a))) {
        extern int g_lk_ab;
        if (g_lk_ab) {
            void lk_cnt(int k);
            lk_cnt(3);
        }
        pthread_mutex_lock(&scratch_lock);
        for (int i = 0; i < nscratch_known; i++)
            if (scratch_known[i] == a) {
                scratch_free[nscratch_free++] = a;
                pthread_mutex_unlock(&scratch_lock);
                return;
            }
        pthread_mutex_unlock(&scratch_lock);
    }
    f_1e4b5c_orig(c);
}

/* ---- Shop::IsOutOfStock (x0 the ShopDef, x1 its OutInfo out, 0x18 bytes) --------------------
 * NewShopSign::Update asks it every step for its shop (whether there is something new to buy):
 * ~2 ms each at 240 MHz (every item through linear searches of the 361 item definitions and
 * string hashes), 2 of the hub's 14 ms. For the signs the answer is kept per shop and asked
 * again every 30 steps (half a second at 60); any other caller (shop menus, merchants, buying)
 * gets the game's answer and drops the kept ones. MINA_NO_NATIVES=IsOutOfStock: always asked. */
void f_aa0ec4_orig(Ctx *c);
void f_39277c_orig(Ctx *c);
static int in_shop_sign;
typedef struct { uint64_t def, ret; uint8_t out[0x18]; uint32_t age; } ShopMemo;
static ShopMemo shop_memo[8];
static int shop_memo_n;
void nat__ZN11NewShopSign6UpdateEf(Ctx *c)
{
    THR_AUDIT(c);
    in_shop_sign++;
    f_39277c_orig(c);
    in_shop_sign--;
}
void nat__ZN4Shop12IsOutOfStockEPK7ShopDefRNS_7OutInfoE(Ctx *c)
{
    THR_AUDIT(c);
    static int off = -1;
    if (off < 0)
        off = rt_native_off("__ZN4Shop12IsOutOfStockEPK7ShopDefRNS_7OutInfoE");
    if (off || !in_shop_sign) {
        shop_memo_n = 0;
        f_aa0ec4_orig(c);
        return;
    }
    const uint64_t def = c->x[0], out = c->x[1];
    for (int i = 0; i < shop_memo_n; i++) {
        ShopMemo *m = &shop_memo[i];
        if (m->def == def && ++m->age < 30) {
            memcpy(G(out), m->out, sizeof m->out);
            c->x[0] = m->ret;
            return;
        }
    }
    f_aa0ec4_orig(c);
    int i = 0;
    while (i < shop_memo_n && shop_memo[i].def != def)
        i++;
    if (i == shop_memo_n) {
        if (shop_memo_n == 8)
            i = 0;
        else
            shop_memo_n++;
    }
    shop_memo[i].def = def;
    shop_memo[i].ret = (uint32_t)c->x[0];
    shop_memo[i].age = 0;
    memcpy(shop_memo[i].out, G(out), sizeof shop_memo[i].out);
}

/* ---- DarknessManager::Update / DarknessLight::GetPos --------------------------------------------
 * The darkness grid (mansion): Update recomputes every tile (CalcTile), and each tile asks every
 * light its position (GetPos: the light's or its entity's position, offsets, two fmodf to snap
 * it), tiles x lights times a step. Nothing moves between those calls (Update refreshes its own
 * entity first; CalcTile writes only the grid), so during an Update each light's answer (s0-s2)
 * is kept after its first call. MINA_NO_NATIVES=GetPos: always asked. */
void f_585794_orig(Ctx *c);
void f_5852e0_orig(Ctx *c);
typedef struct { uint64_t light; V128 v[3]; } LightPos;
static LightPos dm_pos[64];
static int dm_batch, dm_n;
static uint32_t dm_gen;          /* one per DarknessManager::Update: what CalcTile kept is for it */
static void darkness_update(Ctx *c);
void nat__ZN15DarknessManager6UpdateEP20ycUpdateQueueContext(Ctx *c)
{
    THR_AUDIT(c);
    static int off = -1, verify = -1;
    if (off < 0) {
        off = rt_native_off("__ZN15DarknessManager6UpdateEP20ycUpdateQueueContext");
        verify = getenv("MINA_VERIFY_DARK") != NULL;
    }
    dm_batch = 1;
    dm_n = 0;
    dm_gen++;
    if (off) {
        f_585794_orig(c);
    } else if (!verify) {
        darkness_update(c);
    } else {
        /* the grid, the sprites, the manager and its entity after each, compared */
        GM_BEGIN;
        static uint32_t checked, bad;
        const uint64_t M = c->x[0], E = lp(M + 0x10);
        const uint32_t n = rt_ld32(GP(M + 0x1ac));
        const uint64_t T = lp(M + 0x170), S = lp(M + 0x178);
        const size_t tn = T ? (size_t)n * 12 : 0, sn = S ? (size_t)n * 0x3e0 : 0;
        uint8_t *b = malloc(2 * (tn + sn + 0x1c0 + 0x100));
        if (!b) {
            f_585794_orig(c);
            dm_batch = 0;
            return;
        }
        uint8_t *mine = b + tn + sn + 0x1c0 + 0x100;
#define DK_TAKE(dst) do { uint8_t *p_ = (dst); memcpy(p_, GP(T), tn); memcpy(p_ + tn, GP(S), sn); \
        memcpy(p_ + tn + sn, GP(M), 0x1c0); memcpy(p_ + tn + sn + 0x1c0, GP(E), 0x100); } while (0)
#define DK_PUT(src) do { const uint8_t *p_ = (src); memcpy(GP(T), p_, tn); memcpy(GP(S), p_ + tn, sn); \
        memcpy(GP(M), p_ + tn + sn, 0x1c0); memcpy(GP(E), p_ + tn + sn + 0x1c0, 0x100); } while (0)
        DK_TAKE(b);
        const Ctx save = *c;
        darkness_update(c);
        DK_TAKE(mine);
        DK_PUT(b);
        *c = save;
        dm_n = 0;
        dm_gen++;
        f_585794_orig(c);
        DK_TAKE(b);
        checked++;
        const size_t all = tn + sn + 0x1c0 + 0x100;
        if (memcmp(b, mine, all) && bad++ < 10) {
            size_t i = 0;
            while (b[i] == mine[i]) i++;
            rt_log("[verify] DarknessManager::Update differs at %zu (grid %zu, sprites %zu, manager 0x1c0, entity): "
                   "%02x / %02x\n", i, tn, sn, mine[i], b[i]);
        }
        if ((checked & 0x3ff) == 0)
            rt_log("[verify] DarknessManager::Update: %u checked, %u differ\n", checked, bad);
        free(b);
    }
    dm_batch = 0;
}
void nat__ZNK13DarknessLight6GetPosEv(Ctx *c)
{
    THR_AUDIT(c);
    static int off = -1;
    if (off < 0)
        off = rt_native_off("__ZNK13DarknessLight6GetPosEv");
    if (!dm_batch || off) {
        f_5852e0_orig(c);
        return;
    }
    const uint64_t L = c->x[0];
    for (int i = 0; i < dm_n; i++)
        if (dm_pos[i].light == L) {
            c->v[0] = dm_pos[i].v[0];
            c->v[1] = dm_pos[i].v[1];
            c->v[2] = dm_pos[i].v[2];
            return;
        }
    f_5852e0_orig(c);
    if (dm_n < 64) {
        dm_pos[dm_n].light = L;
        dm_pos[dm_n].v[0] = c->v[0];
        dm_pos[dm_n].v[1] = c->v[1];
        dm_pos[dm_n].v[2] = c->v[2];
        dm_n++;
    }
}

/* ---- DarknessManager::CalcTile (x0 the manager M, w1 the tile, w2 force) -------------------------
 * The tile's center (its column and row - 1, x 0.8, + 0.4, from M's entity position) against
 * each light of M+0x180 (the brightest of: 1 inside its inner box, 0.5 inside its outer one in
 * x or y) and the first darkness area of the room (entity +0x50, +0x778) holding it (its
 * values into M+0x198; outside every area the tile is lit). The level (0 dark, 1 half, 2 lit)
 * into the grid M+0x170 (12 bytes a tile: target, level, fade). The game's comparisons, in
 * order (NaN goes where the game's flags send it). MINA_VERIFY_DARK=1 runs both, compares. */
void f_585f84_orig(Ctx *c);
void f_584ec8(Ctx *c);           /* DarknessArea::GetDarknessAABB */
static void calc_tile(Ctx *c)
{
    GM_BEGIN;
    const uint64_t M = c->x[0];
    const int32_t i = (int32_t)c->x[1];
    const uint32_t force = (uint32_t)c->x[2] & 1;
    const int32_t w = (int32_t)rt_ld32(GP(M + 0x1a4));
    const int32_t q = w ? i / w : 0;
    const float k8 = hexf(0x3f4ccccd), k4 = hexf(0x3ecccccd);
    const float s0 = (float)(int32_t)(i - q * w - 1) * k8 + k4;
    const float s1 = (float)(q - 1) * k8 + k4;
    const uint64_t E = lp(M + 0x10);
    const float s8 = ldfp(E + 0xdc) + s0, s9 = ldfp(E + 0xe0) + s1;
    float s11 = ldfp(E + 0xe4);
    uint32_t w24 = 0, w23 = 0;
    float s10 = 0.0f;
    /* in an Update: the lights' boxes, worked out once for all the tiles */
    static struct { uint64_t M; uint32_t gen; int n, ok; uint32_t w23, w24; uint8_t on[64]; float b[64][6]; } lc;
    if (dm_batch && (lc.M != M || lc.gen != dm_gen)) {
        lc.M = M;
        lc.gen = dm_gen;
        lc.n = 0;
        lc.ok = 1;
        lc.w23 = lc.w24 = 0;
        for (uint64_t node = lp(M + 0x180); node; node = lp(node + 0x18)) {
            if (lc.n == 64) {
                lc.ok = 0;
                break;
            }
            const uint64_t L = lp(node + 8);
            if (*(uint8_t *)GP(L + 0x98)) {
                lc.w24 = rt_ld32(GP(L + 0x9c));
                lc.w23 = 1;
            }
            const int k = lc.n++;
            lc.on[k] = *(uint8_t *)GP(L + 0x84) != 0;
            if (!lc.on[k])
                continue;
            c->x[0] = L;
            nat__ZNK13DarknessLight6GetPosEv(c);
            float s2 = ldfp(L + 0x6c), s3 = ldfp(L + 0x70), s4, s5;
            if (*(uint8_t *)GP(L + 0x87)) {
                const float a = ldfp(L + 0x78), b = ldfp(L + 0x7c);
                s2 = s2 - a;
                s3 = s3 - b;
                s5 = a + s2;
                s4 = b + s3;
            } else {
                const float kk = hexf(0xbba3d70a);
                s2 = s2 * 0.5f + kk;
                s3 = s3 * 0.5f + kk;
                s5 = (s2 + ldfp(L + 0x78)) + kk;
                s4 = (s3 + ldfp(L + 0x7c)) + kk;
            }
            float *b = lc.b[k];
            b[0] = c->v[0].f[0];
            b[1] = c->v[1].f[0];
            b[2] = s2;
            b[3] = s3;
            b[4] = s4;
            b[5] = s5;
        }
    }
    if (dm_batch && lc.ok) {
        w23 = lc.w23;
        w24 = lc.w24;
        /* s10 only grows, to at most 1 (s6 is 0, 0.5 or 1): once 1, the rest can't change it */
        for (int k = 0; k < lc.n && s10 != 1.0f; k++) {
            float s6 = 0.0f;
            if (lc.on[k]) {
                const float *b = lc.b[k];
                float d0 = b[0] - s8, d1 = b[1] - s9;
                if (d0 < 0.0f) d0 = -d0;
                if (d1 < 0.0f) d1 = -d1;
                if (d0 < b[2] && d1 < b[3])
                    s6 = 1.0f;
                else if (d0 <= b[5] && d1 <= b[3])
                    s6 = 0.5f;
                else
                    s6 = d0 <= b[2] && d1 <= b[4] ? 0.5f : 0.0f;
            }
            s10 = s10 > s6 ? s10 : s6;
        }
    } else
    for (uint64_t node = lp(M + 0x180); node; node = lp(node + 0x18)) {
        const uint64_t L = lp(node + 8);
        if (*(uint8_t *)GP(L + 0x98)) {
            w24 = rt_ld32(GP(L + 0x9c));
            w23 = 1;
        }
        float s6 = 0.0f;
        if (*(uint8_t *)GP(L + 0x84)) {
            c->x[0] = L;
            nat__ZNK13DarknessLight6GetPosEv(c);
            float d0 = c->v[0].f[0] - s8, d1 = c->v[1].f[0] - s9;
            if (d0 < 0.0f) d0 = -d0;
            if (d1 < 0.0f) d1 = -d1;
            float s2 = ldfp(L + 0x6c), s3 = ldfp(L + 0x70), s4, s5;
            if (*(uint8_t *)GP(L + 0x87)) {
                const float a = ldfp(L + 0x78), b = ldfp(L + 0x7c);
                s2 = s2 - a;
                s3 = s3 - b;
                s5 = a + s2;
                s4 = b + s3;
            } else {
                const float k = hexf(0xbba3d70a);
                s2 = s2 * 0.5f + k;
                s3 = s3 * 0.5f + k;
                s5 = (s2 + ldfp(L + 0x78)) + k;
                s4 = (s3 + ldfp(L + 0x7c)) + k;
            }
            if (d0 < s2 && d1 < s3)
                s6 = 1.0f;
            else if (d0 <= s5 && d1 <= s3)
                s6 = 0.5f;
            else
                s6 = d0 <= s2 && d1 <= s4 ? 0.5f : 0.0f;
        }
        s10 = s10 > s6 ? s10 : s6;
    }
    if (!lp(M + 0x180))
        s10 = 0.0f;
    float r = 1.0f;
    uint64_t an = lp(lp(E + 0x50) + 0x778);
    if (an) {
        s11 = s11 + 0.0f;
        const uint64_t saved_sp = c->sp, fr = saved_sp - 0x40;
        for (; an; an = lp(an + 0x18)) {
            const uint64_t A = lp(an + 8);
            if (!A || !*(uint8_t *)GP(A + 0x171))
                continue;
            /* its box: GetDarknessAABB keeps it itself (from the area's position), so in an
             * Update its first answer is every later one */
            static struct { uint64_t A; uint32_t gen; float b[6]; } ab[16];
            float bx[6];
            int k = 0;
            while (k < 16 && !(ab[k].A == A && ab[k].gen == dm_gen))
                k++;
            if (dm_batch && k < 16) {
                memcpy(bx, ab[k].b, sizeof bx);
            } else {
                c->sp = fr;
                c->x[0] = fr + 8;
                c->x[1] = A;
                f_584ec8(c);
                c->sp = saved_sp;
                memcpy(bx, GP(fr + 8), sizeof bx);
                if (dm_batch) {
                    k = (int)((A >> 4) & 15);
                    ab[k].A = A;
                    ab[k].gen = dm_gen;
                    memcpy(ab[k].b, bx, sizeof bx);
                }
            }
            const float c0 = bx[0], c1 = bx[1], c2 = bx[2];
            const float h0 = bx[3], h1 = bx[4], h2 = bx[5];
            if (s8 < c0 - h0 || s9 < c1 - h1)
                continue;
            if (!(s11 < c2 - h2) && s8 <= c0 + h0 && s9 <= c1 + h1 && !(s11 > c2 + h2)) {
                memcpy(GP(M + 0x198), GP(A + 0x174), 8);
                memcpy(GP(M + 0x1a0), GP(A + 0x17c), 4);
                r = s10;
                break;
            }
        }
        c->sp = saved_sp;
    }
    const uint32_t w11 = w23 & (w24 == 1);
    if (w11)
        r = 1.0f;
    const uint32_t lvl = (r < 1.0f || r != r) ? (r >= 0.5f) : 2;
    const uint64_t T = lp(M + 0x170) + (uint64_t)(int64_t)i * 12;
    if (force || w11) {
        rt_st32(GP(T), lvl);
        rt_st32(GP(T + 4), lvl);
        stfp(T + 8, 0.0f);
    } else if (rt_ld32(GP(T + 4)) != lvl) {
        rt_st32(GP(T + 4), lvl);
        rt_st32(GP(T + 8), 0x3d088889u);
    }
    if (w23 && w24 == 2)
        rt_st32(GP(T + 8), 0);
}
void nat__ZN15DarknessManager8CalcTileEib(Ctx *c)
{
    THR_AUDIT(c);
    static int off = -1, verify = -1;
    if (off < 0) {
        off = rt_native_off("__ZN15DarknessManager8CalcTileEib");
        verify = getenv("MINA_VERIFY_DARK") != NULL;
    }
    if (off) {
        f_585f84_orig(c);
        return;
    }
    if (!verify) {
        calc_tile(c);
        return;
    }
    GM_BEGIN;
    static uint32_t checked, bad;
    const uint64_t M = c->x[0];
    const uint64_t T = lp(M + 0x170) + (uint64_t)(int64_t)(int32_t)c->x[1] * 12;
    uint8_t t0[12], m0[12], t1[12], m1[12];
    memcpy(t0, GP(T), 12);
    memcpy(m0, GP(M + 0x198), 12);
    const Ctx save = *c;
    calc_tile(c);
    memcpy(t1, GP(T), 12);
    memcpy(m1, GP(M + 0x198), 12);
    memcpy(GP(T), t0, 12);
    memcpy(GP(M + 0x198), m0, 12);
    *c = save;
    f_585f84_orig(c);
    checked++;
    if ((memcmp(t1, GP(T), 12) || memcmp(m1, GP(M + 0x198), 12)) && bad++ < 10) {
        const uint32_t *a = (const uint32_t *)t1, *b = (const uint32_t *)GP(T);
        rt_log("[verify] CalcTile %d differs: %x %x %x / %x %x %x\n", (int32_t)save.x[1], a[0], a[1], a[2], b[0], b[1],
               b[2]);
    }
    if ((checked & 0xffff) == 0)
        rt_log("[verify] CalcTile: %u checked, %u differ\n", checked, bad);
}

/* ---- hashlittle (Bob Jenkins' lookup3; the game's ignores its initval: 1337 built in) ------------
 * Strings hashed everywhere (names of animations, properties, files): the byte-wise lookup3,
 * which gives the word-wise result on a little-endian machine. MINA_VERIFY_HASH=1 compares. */
void f_1b7b4c_orig(Ctx *c);
#define HL_ROT(x, k) (((x) << (k)) | ((x) >> (32 - (k))))
#define HL_MIX(a, b, c)                                                                                  \
    {                                                                                                    \
        a -= c; a ^= HL_ROT(c, 4); c += b;                                                               \
        b -= a; b ^= HL_ROT(a, 6); a += c;                                                               \
        c -= b; c ^= HL_ROT(b, 8); b += a;                                                               \
        a -= c; a ^= HL_ROT(c, 16); c += b;                                                              \
        b -= a; b ^= HL_ROT(a, 19); a += c;                                                              \
        c -= b; c ^= HL_ROT(b, 4); b += a;                                                               \
    }
#define HL_FINAL(a, b, c)                                                                                \
    {                                                                                                    \
        c ^= b; c -= HL_ROT(b, 14);                                                                      \
        a ^= c; a -= HL_ROT(c, 11);                                                                      \
        b ^= a; b -= HL_ROT(a, 25);                                                                      \
        c ^= b; c -= HL_ROT(b, 16);                                                                      \
        a ^= c; a -= HL_ROT(c, 4);                                                                       \
        b ^= a; b -= HL_ROT(a, 14);                                                                      \
        c ^= b; c -= HL_ROT(b, 24);                                                                      \
    }
static uint32_t hash_little(const uint8_t *k, uint32_t length)
{
    uint32_t a, b, c;
    a = b = c = 0xdeadbeefu + length + 1337u;
    while (length > 12) {
        uint32_t w[3];
        memcpy(w, k, 12);
        a += w[0];
        b += w[1];
        c += w[2];
        HL_MIX(a, b, c);
        length -= 12;
        k += 12;
    }
    switch (length) {
    case 12: c += (uint32_t)k[11] << 24; /* fall through */
    case 11: c += (uint32_t)k[10] << 16; /* fall through */
    case 10: c += (uint32_t)k[9] << 8;   /* fall through */
    case 9: c += k[8];                   /* fall through */
    case 8: b += (uint32_t)k[7] << 24;   /* fall through */
    case 7: b += (uint32_t)k[6] << 16;   /* fall through */
    case 6: b += (uint32_t)k[5] << 8;    /* fall through */
    case 5: b += k[4];                   /* fall through */
    case 4: a += (uint32_t)k[3] << 24;   /* fall through */
    case 3: a += (uint32_t)k[2] << 16;   /* fall through */
    case 2: a += (uint32_t)k[1] << 8;    /* fall through */
    case 1: a += k[0]; break;
    case 0: return c;
    }
    HL_FINAL(a, b, c);
    return c;
}
/* MINA_HASH_STATS=1 (the icount Vita3K): per thread, hashlittle's calls, those whose key is in the
 * binary's __TEXT (guest 0x1000000-0x1d98000: its strings and constants), and their instructions
 * (this native's), against the thread's instructions and the fixed updates since the last report */
static __thread uint64_t hs_ins, hs_t0, hs_calls, hs_ro;
static __thread uint32_t hs_fx0;
static __thread int hs_in;
static int hs_on = -1;
static void hash_stats(Ctx *c);
void nat__Z10hashlittlePKvmj(Ctx *c)
{
    THR_AUDIT(c);
    static int verify = -1, off = -1;
    if (off < 0) {
        off = rt_native_off("__Z10hashlittlePKvmj");
        verify = getenv("MINA_VERIFY_HASH") != NULL;
    }
    if (__builtin_expect(hs_on && !hs_in, 0)) {
        if (hs_on < 0)
            hs_on = getenv("MINA_HASH_STATS") != NULL && v3k_icount_on();
        if (hs_on) {
            hash_stats(c);
            return;
        }
    }
    if (off || c->x[1] >> 31) {
        f_1b7b4c_orig(c);
        return;
    }
    const uint32_t h = hash_little(G(c->x[0]), (uint32_t)c->x[1]);
    if (verify) {
        static uint32_t checked, bad;
        f_1b7b4c_orig(c);
        checked++;
        if ((uint32_t)c->x[0] != h && bad++ < 10)
            rt_log("[verify] hashlittle differs: %#x / %#x (length %u)\n", h, (uint32_t)c->x[0], (uint32_t)c->x[1]);
        if ((checked & 0xffff) == 0)
            rt_log("[verify] hashlittle: %u checked, %u differ\n", checked, bad);
        return;
    }
    c->x[0] = h;
}
static void hash_stats(Ctx *c)
{
    if (!hs_t0) {
        hs_t0 = v3k_icount();
        hs_fx0 = g_fixed_mono;
    }
    const uint32_t k = (uint32_t)c->x[0];
    hs_calls++;
    hs_ro += k >= 0x1000000u && k < 0x1d98000u;
    hs_in = 1;
    const uint64_t i0 = v3k_icount();
    nat__Z10hashlittlePKvmj(c);
    hs_ins += v3k_icount() - i0;
    hs_in = 0;
    const uint32_t fx = g_fixed_mono - hs_fx0;
    if (fx >= 1024) {
        const uint64_t all = v3k_icount() - hs_t0;
        rt_log("[hash] thread %p: %u fixed updates: hashlittle %.1f calls (%.1f with the key in __TEXT), %.0f instructions "
               "a fixed update, of the thread's %.0f: %.2f%%\n", (void *)c, fx, hs_calls / (double)fx, hs_ro / (double)fx,
               hs_ins / (double)fx, all / (double)fx, 100.0 * hs_ins / (double)all);
        hs_calls = hs_ro = hs_ins = 0;
        hs_t0 = v3k_icount();
        hs_fx0 = g_fixed_mono;
    }
}

/* ---- DarknessManager::Update (x0 the manager M, x1 the update context) ------------------------------
 * Its entity follows the camera in whole tiles of 0.8 (snapped toward the room's corner); when it
 * moves the grid (M+0x170, 12 bytes a tile) is shifted by whole rows/columns (that step runs the
 * game's code); every tile is then recomputed
 * (CalcTile) and fades toward its level by dt; each tile's sprite (M+0x178, 0x3e0 apart) shows
 * animation "0".."3" for (target, level), found by name hash in its animations. The game's code,
 * in order; MINA_VERIFY_DARK=1 compares the grid, sprites, manager and entity. */
void f_d3d2c(Ctx *c);            /* ycCutterAnimComponent::UpdateRenderFrame */
static void dk_calc(Ctx *c, uint64_t M, uint32_t i, uint32_t force)
{
    c->x[0] = M;
    c->x[1] = i;
    c->x[2] = force;
    nat__ZN15DarknessManager8CalcTileEib(c);
}
/* the inputs of every CalcTile of M (see darkness_update); 0 when they don't fit or a light's
 * mode makes CalcTile write whatever it finds */
static int dk_sig(uint8_t *gm_, uint64_t M, uint64_t E, uint8_t *buf, uint32_t *len)
{
    uint32_t n = 0;
    int ok = 1;
    uint32_t w23 = 0, w24 = 0;
#define DK_SIG(addr, l) do { if (n + (l) > 4096) ok = 0; else { memcpy(buf + n, GP(addr), (l)); n += (l); } } while (0)
    DK_SIG(M + 0x170, 0x40);                 /* grid, sprites, lists, 0x198 values, W, H, count */
    DK_SIG(E + 0xdc, 12);
    for (uint64_t node = lp(M + 0x180); node && ok; node = lp(node + 0x18)) {
        const uint64_t L = lp(node + 8);
        DK_SIG(node + 8, 4);
        DK_SIG(L + 0x58, 0x48);              /* owner, offsets, flags, boxes, 0x98/0x9c */
        if (*(uint8_t *)GP(L + 0x98)) {
            w23 = 1;
            w24 = rt_ld32(GP(L + 0x9c));
        }
        const uint64_t o = lp(L + 0x58);
        DK_SIG(o + 0x144, 4);
        DK_SIG(lp(o + 0x10) + 0xdc, 12);
    }
    const uint64_t E50 = lp(E + 0x50);
    DK_SIG(E50 + 0x778, 4);
    for (uint64_t an = lp(E50 + 0x778); an && ok; an = lp(an + 0x18)) {
        const uint64_t A = lp(an + 8);
        DK_SIG(an + 8, 4);
        if (!A)
            continue;
        DK_SIG(A + 0x170, 0x38);             /* flags, values, its box and the position it is for */
        DK_SIG(lp(A + 0x10) + 0xd0, 0x18);
    }
    DK_SIG(0x1e14e28, 4);
#undef DK_SIG
    *len = n;
    return ok && !(w23 && (w24 == 1 || w24 == 2));
}
static void darkness_update(Ctx *c)
{
    GM_BEGIN;
    const uint64_t M = c->x[0], Q = c->x[1];
    if (!*(uint8_t *)GP(M + 0x1b4))
        return;
    float s8 = ldfp(Q + 8);
    const uint64_t E = lp(M + 0x10);
    const float s9 = ldfp(E + 0x68);
    const uint64_t cam = lp(lp(E + 0x50) + 0x16c0);
    const float g = ldfp(0x1e14e28), k8 = hexf(0x3f4ccccd);
    float nx, ny;
    {
        const float c0x = ldfp(0x1d4f880), c0y = ldfp(0x1d4f884);
        float v0[2], v2[2];
        for (int k = 0; k < 2; k++) {
            v2[k] = ldfp(cam + 0x6a84 + 4 * k) - ldfp(cam + 0x6a74 + 4 * k);
            v0[k] = ldfp(cam + 0x6a18 + 4 * k) - ldfp(cam + 0x6a24 + 4 * k);
        }
        float v1[2] = { c0x * g, c0y * g };
        float r[2];
        for (int k = 0; k < 2; k++) {
            float t = v1[k] * 0.5f;
            t = v2[k] + t;
            t = t - v0[k];
            t = t / k8;
            t = floorf(t);
            t = t * k8;
            r[k] = v0[k] + t;
        }
        nx = r[0];
        ny = r[1];
    }
    const float ox = ldfp(E + 0xdc), oy = ldfp(E + 0xe0), oz = ldfp(E + 0xe4);
    /* the grid shifts (the camera crossed a tile): the game's code for that step (the shift
     * isn't exercised by the unattended checks, which don't move) */
    if (*(uint8_t *)GP(M + 0x1b5) && (!(nx == ox && ny == oy) || oz != 0.0f)) {
        c->x[0] = M;
        c->x[1] = Q;
        f_585794_orig(c);
        return;
    }
    stfp(E + 0x9c, nx);
    stfp(E + 0xa0, ny);
    rt_st32(GP(E + 0xa4), 0);
    c->x[0] = E;
    c->x[1] = Q;
    g_rwt_tag = "darkness update (native)";
    nat__ZN8ycEntity21RefreshWorldTransformEb(c);
    g_rwt_tag = NULL;
    if (!*(uint8_t *)GP(M + 0x1b5)) {
        for (uint32_t i = 0; (int32_t)i < (int32_t)rt_ld32(GP(M + 0x1ac)); i++)
            dk_calc(c, M, i, 1);
        *(uint8_t *)GP(M + 0x1b5) = 1;
    } else {
        /* what every CalcTile(i, false) reads: when it's all as at the last Update and the
         * grid's levels are the ones they wrote, they would write nothing */
        /* what every CalcTile(i, false) reads: when it's all as after the last Update's and the
         * grid's levels are the ones they wrote, they would write nothing (unless a light's mode
         * makes them write anyway: w23 with w24 1 or 2) */
        static uint8_t sig_old[4096], sig_cur[4096], lvl[4096];
        static uint32_t siglen, lvl_n;
        static uint64_t sigM;
        static int have;
        uint32_t n = 0;
        int ok = dk_sig(gm_, M, E, sig_cur, &n);
        const uint32_t cnt = rt_ld32(GP(M + 0x1ac));
        const uint64_t T = lp(M + 0x170);
        int same = ok && have && sigM == M && siglen == n && lvl_n == cnt && !memcmp(sig_cur, sig_old, n);
        for (uint32_t i = 0; same && i < cnt; i++)
            same = rt_ld32(GP(T + (uint64_t)i * 12 + 4)) == lvl[i];
        static int noskip = -1;
        if (noskip < 0)
            noskip = getenv("MINA_DARK_NOSKIP") != NULL;
        if (!same || noskip) {
            for (uint32_t i = 0; (int32_t)i < (int32_t)rt_ld32(GP(M + 0x1ac)); i++)
                dk_calc(c, M, i, 0);
            have = 0;
            const uint32_t cnt2 = rt_ld32(GP(M + 0x1ac));
            const uint64_t T2 = lp(M + 0x170);
            uint32_t m = 0;
            if (cnt2 <= sizeof lvl && dk_sig(gm_, M, E, sig_old, &m)) {
                for (uint32_t i = 0; i < cnt2; i++)
                    lvl[i] = (uint8_t)rt_ld32(GP(T2 + (uint64_t)i * 12 + 4));
                int fits = 1;
                for (uint32_t i = 0; i < cnt2; i++)
                    fits &= rt_ld32(GP(T2 + (uint64_t)i * 12 + 4)) == lvl[i];
                siglen = m;
                sigM = M;
                lvl_n = cnt2;
                have = fits;
            }
        }
    }
    /* each tile's fade and sprite */
    static uint32_t hname[4];
    if (!hname[0]) {
        static const char nm[4][2] = { "0", "1", "2", "3" };
        for (int k = 0; k < 4; k++)
            hname[k] = hash_little((const uint8_t *)nm[k], 1);
    }
    /* (target, level) -> animation, -1 none: the game's jump table */
    static const int8_t pick[22] = { 0, 1, 2, -1, -1, -1, -1, -1, -1, -1, 1, 2, 3, -1, -1, -1, -1, -1, -1, -1, 2, 3 };
    s8 = s8 * s9;
    for (uint64_t i = 0; (int64_t)i < (int64_t)(int32_t)rt_ld32(GP(M + 0x1ac)); i++) {
        const uint64_t T = lp(M + 0x170), S = lp(M + 0x178);
        const uint64_t A = S + i * 0x3e0;
        uint32_t w25 = 0;
        const uint64_t gs = lp(0x6051d08);
        if (!(*(uint8_t *)GP(gs + 1) && (*(uint8_t *)GP(lp(gs + 0x20) + 0x16) & 2))) {
            const uint64_t e = T + i * 12;
            float f = ldfp(e + 8);
            if (!(f < 0.0f || f != f)) {
                f = f - s8;
                stfp(e + 8, f);
                if (!(f > 0.0f || f != f))
                    rt_st32(GP(e), rt_ld32(GP(e + 4)));
            }
            const uint32_t idx = rt_ld32(GP(e)) * 10 + rt_ld32(GP(e + 4));
            if (idx <= 0x15 && pick[idx] >= 0) {
                const uint32_t h = hname[pick[idx]];
                const uint64_t lst = lp(lp(A + 0x40) + 0x10);
                const uint64_t nn = L64(lst + 0x28) >> 34;
                w25 = 1;
                if (nn) {
                    const uint64_t arr = lp(lst + 0x30);
                    uint32_t j = 0;
                    while ((uint64_t)j < nn && rt_ld32(GP(arr + (uint64_t)j * 0x38)) != h)
                        j++;
                    if ((uint64_t)j < nn && j != 0xffffffffu && rt_ld32(GP(A + 0x17c)) != j) {
                        rt_st32(GP(A + 0x17c), j);
                        memset(GP(A + 0x158), 0, 0x18);
                        rt_st32(GP(A + 0x170), 0xffffffffu);
                        rt_st32(GP(A + 0x178), 0x3f800000u);
                        *(uint8_t *)GP(A + 0x174) = 1;
                        c->x[0] = A;
                        f_d3d2c(c);
                    }
                }
            }
        }
        *(uint8_t *)GP(A + 0x28c) = (uint8_t)w25;
        uint8_t vis = (uint8_t)w25;
        const uint64_t par = lp(A + 0x200);
        if (par) {
            const uint32_t fl = rt_ld32(GP(A + 0x1f8));
            if (!(fl & 8) && w25)
                vis = *(uint8_t *)GP(par + 0xcc) != 0;
            else
                vis = (uint8_t)(w25 & (fl >> 3));
        }
        *(uint8_t *)GP(A + 0x155) = vis;
    }
}

/* ---- ycPaletteTexture::WriteFromBase (x0 P, x1 the source S, x2 the base B or null: P's group's) ---
 * P's colors from S by way of B: each of P's colors found in B (first match) takes S's color at
 * that index (wrapped into 1..n-1 past S's end); or, when B is P's group palette, by P's index
 * bytes; or, when S and B share P's source resource, P's own colors from it. Changed colors are
 * marked dirty and the texture queued for upload (once); then the dirty ones get their group
 * index (GetIndex). The game's order of reads and writes; the base's first-match search through a
 * small hash table instead of a scan per color (palettes of ~85 colors on hub_overworld_south:
 * ~3 ms a step). MINA_VERIFY_PAL=1 compares P's arrays and header with the game's. */
void f_1b5590_orig(Ctx *c);
void f_1b4d58(Ctx *c);           /* ycPaletteTexture::WriteSetup */
void f_a5580(Ctx *c);            /* ycRenderUpdateQueue::Add */
static inline uint32_t pal_count(uint8_t *gm_, uint64_t X)
{
    const uint64_t r = lp(X);
    if (r && *(uint8_t *)GP(X + 0x3e))
        return rt_ld32(GP(lp(r + 0x10) + 4));
    return rt_ld32(GP(X + 0x28));
}
static inline uint64_t pal_cols(uint8_t *gm_, uint64_t X)
{
    const uint64_t r = lp(X);
    if (r && *(uint8_t *)GP(X + 0x3e))
        return lp(lp(r + 0x10) + 0x10);
    return lp(X + 0x18);
}
static void pal_set(Ctx *c, uint8_t *gm_, uint64_t P, uint32_t i, uint32_t color)
{
    const uint64_t at = lp(P + 0x18) + (uint64_t)(int64_t)(int32_t)i * 4;
    if (rt_ld32(GP(at)) == color)
        return;
    *(uint8_t *)GP(lp(P + 0x20) + (uint64_t)(int64_t)(int32_t)i) = 1;
    rt_st32(GP(at), color);
    if (!*(uint8_t *)GP(P + 0x3c)) {
        *(uint8_t *)GP(P + 0x3c) = 1;
        const uint64_t saved_sp = c->sp, fr = saved_sp - 0x90;
        uint8_t *f = GP(fr);
        memcpy(f + 8, &P, 8);
        const uint64_t fn = 0x11b463c;
        memcpy(f + 0x10, &fn, 8);
        memset(f + 0x18, 0, 16);
        rt_st32(f + 0x28, 0x40);
        c->sp = fr;
        c->x[0] = fr + 8;
        f_a5580(c);
        c->sp = saved_sp;
    }
    *(uint8_t *)GP(P + 0x3d) = 1;
}
static void write_from_base(Ctx *c)
{
    GM_BEGIN;
    const uint64_t P = c->x[0], S = c->x[1];
    uint64_t B = c->x[2];
    const uint64_t tab = lp(0x60210b8);
    if (!B) {
        const int32_t g = (int32_t)rt_ld32(GP(P + 0x30));
        B = g < 0 ? 0 : tab + (uint64_t)(int64_t)g * 64;
    }
    c->x[0] = P;
    f_1b4d58(c);
    uint32_t nP = pal_count(gm_, P);
    const uint32_t nS = pal_count(gm_, S), nB = pal_count(gm_, B);
    const uint64_t cP = pal_cols(gm_, P), cB = pal_cols(gm_, B), cS = pal_cols(gm_, S);
    const uint64_t rS = lp(S), rB = lp(B);
    if (rS && *(uint8_t *)GP(S + 0x3e) && *(uint8_t *)GP(B + 0x3e) && rB == rS) {
        if ((int32_t)nP < 0)
            nP = rt_ld32(GP(lp(lp(P) + 0x10) + 4));
        for (uint32_t i = 0; (int32_t)i < (int32_t)nP; i++)
            pal_set(c, gm_, P, i, rt_ld32(GP(cP + (uint64_t)i * 4)));
    } else {
        const int32_t g = (int32_t)rt_ld32(GP(P + 0x30));
        const uint64_t T = g < 0 ? 0 : lp(0x60210b8) + (uint64_t)(int64_t)g * 64;
        if (B == T) {
            uint64_t ib = lp(P + 0x10);
            if (lp(P) && *(uint8_t *)GP(P + 0x3e))
                ib = lp(lp(lp(P) + 0x10) + 0x20);
            for (uint32_t i = 0; i != nP; i++) {
                const uint32_t k = *(uint8_t *)GP(ib + i);
                const uint32_t m = nS - 1;
                const uint32_t idx = nS > k ? k : (m ? k % m : k) + 1;
                pal_set(c, gm_, P, i, rt_ld32(GP(cS + (uint64_t)idx * 4)));
            }
        } else if (nP) {
            /* B's colors: the first index of each */
            static uint32_t hk[1024], hv[1024], hgen[1024], gen;
            const int hashed = nB <= 512;
            if (hashed) {
                gen++;
                for (uint32_t j = 0; j < nB; j++) {
                    const uint32_t col = rt_ld32(GP(cB + (uint64_t)j * 4));
                    uint32_t h = (col * 2654435761u) >> 22;
                    while (hgen[h] == gen && hk[h] != col)
                        h = (h + 1) & 1023;
                    if (hgen[h] != gen) {
                        hgen[h] = gen;
                        hk[h] = col;
                        hv[h] = j;
                    }
                }
            }
            for (uint32_t i = 0; i != nP; i++) {
                uint32_t col = rt_ld32(GP(cP + (uint64_t)i * 4));
                uint32_t j = nB;
                if (hashed) {
                    uint32_t h = (col * 2654435761u) >> 22;
                    while (hgen[h] == gen && hk[h] != col)
                        h = (h + 1) & 1023;
                    if (hgen[h] == gen)
                        j = hv[h];
                } else {
                    j = find_u32(GP(cB), nB, col);
                }
                if (j < nB) {
                    const uint32_t m = nS - 1;
                    const uint32_t idx = nS > j ? j : (m ? j % m : j) + 1;
                    col = rt_ld32(GP(cS + (uint64_t)idx * 4));
                }
                pal_set(c, gm_, P, i, col);
            }
        }
    }
    *(uint8_t *)GP(P + 0x3d) = 1;
    if (*(uint8_t *)GP(P + 0x3f))
        return;
    if ((int32_t)rt_ld32(GP(P + 0x30)) >= 0 && lp(0x60210c0)) {
        *(uint8_t *)GP(P + 0x3d) = 0;
        if (lp(P + 0x10)) {
            uint32_t n = rt_ld32(GP(P + 0x28));
            const uint64_t dirty = lp(P + 0x20);
            for (uint64_t i = 0; i < n; i++) {
                if (!*(uint8_t *)GP(dirty + i))
                    continue;
                const int32_t g = (int32_t)rt_ld32(GP(P + 0x30));
                const uint64_t G2 = g < 0 ? 0 : lp(0x60210b8) + (uint64_t)(int64_t)g * 64;
                const uint32_t col = rt_ld32(GP(lp(P + 0x18) + i * 4));
                const uint32_t r = pal_get_index(gm_, G2, col, 0);
                const uint8_t v = ((col >> 24) == 0 && (int32_t)r < 0) ? 0 : (uint8_t)r;
                *(uint8_t *)GP(lp(P + 0x10) + i) = v;
                *(uint8_t *)GP(lp(P + 0x20) + i) = 0;
                n = rt_ld32(GP(P + 0x28));
            }
        }
    }
    *(uint8_t *)GP(P + 0x3f) = 1;
}
void nat__ZN16ycPaletteTexture13WriteFromBaseEPKS_S1_(Ctx *c)
{
    THR_AUDIT(c);
    static int off = -1, verify = -1;
    if (off < 0) {
        off = rt_native_off("__ZN16ycPaletteTexture13WriteFromBaseEPKS_S1_");
        verify = getenv("MINA_VERIFY_PAL") != NULL;
    }
    if (off) {
        f_1b5590_orig(c);
        return;
    }
    if (!verify) {
        write_from_base(c);
        return;
    }
    GM_BEGIN;
    static uint32_t checked, bad;
    const uint64_t P = c->x[0];
    const uint32_t n = rt_ld32(GP(P + 0x28)) & 0xfff;
    static uint8_t b0[0x40 + 6 * 4096], b1[0x40 + 6 * 4096];
#define PV_TAKE(b) do { memcpy(b, GP(P), 0x40); if (lp(P + 0x18)) memcpy(b + 0x40, GP(lp(P + 0x18)), n * 4); \
        if (lp(P + 0x20)) memcpy(b + 0x40 + 4 * 4096, GP(lp(P + 0x20)), n); \
        if (lp(P + 0x10)) memcpy(b + 0x40 + 5 * 4096, GP(lp(P + 0x10)), n); } while (0)
#define PV_PUT(b) do { memcpy(GP(P), b, 0x40); if (lp(P + 0x18)) memcpy(GP(lp(P + 0x18)), b + 0x40, n * 4); \
        if (lp(P + 0x20)) memcpy(GP(lp(P + 0x20)), b + 0x40 + 4 * 4096, n); \
        if (lp(P + 0x10)) memcpy(GP(lp(P + 0x10)), b + 0x40 + 5 * 4096, n); } while (0)
    memset(b0, 0, sizeof b0);
    memset(b1, 0, sizeof b1);
    PV_TAKE(b0);
    const Ctx save = *c;
    write_from_base(c);
    static uint8_t mine[sizeof b0];
    memset(mine, 0, sizeof mine);
    PV_TAKE(mine);
    PV_PUT(b0);
    *c = save;
    f_1b5590_orig(c);
    PV_TAKE(b1);
    /* P+8..0x27: WriteSetup's buffers (it ran in both: new ones); their contents are compared */
    memset(mine + 8, 0, 0x20);
    memset(b1 + 8, 0, 0x20);
    checked++;
    if (memcmp(mine, b1, sizeof b1) && bad++ < 10) {
        size_t i = 0;
        while (mine[i] == b1[i]) i++;
        rt_log("[verify] WriteFromBase differs at %u (%u colors): %02x / %02x\n", (unsigned)i, n, mine[i], b1[i]);
    }
    if ((checked & 0xff) == 0)
        rt_log("[verify] WriteFromBase: %u checked, %u differ\n", checked, bad);
}

/* ---- ycPaletteAnimEntry::Update (x0 the entry E, s0 dt, x1 the UpdateInfo I) -------------------------
 * E: +0 its ycAnimDataLookup, +8 its resource, +0x10 a palette to write from, +0x18 a level,
 * +0x1c a mask of its sub-animations, +0x20 time, +0x24 duration, +0x28 rate, +0x2c loops left.
 * I: +0 the component's level, +8 a scratch palette, +0x10 the target palette, +0x18 a base,
 * +0x20 "target set up". The time advances (and loops); each sub-animation (0x48 bytes) of the
 * mask takes a frame (a palette resource) into the scratch palette, then copies a range of
 * colors (cycled by time) from it into the target, through FindFromBase against the base when
 * asked. Fields come through AnimateScalar (the game's). Returns 1 when its loops ran out.
 * The game's operations in order; the per-color loop is where the time went (~190 colors an
 * entry, ~5000 a step on hub_overworld_south). MINA_NO_NATIVES=PaletteAnimEntry: the game's. */
void f_1b18e8_orig(Ctx *c);
void f_a6c18(Ctx *c);            /* ycAnimDataLookup::AnimateScalar */
void f_a5ac8(Ctx *c);            /* ycRenderUpdateQueue::Remove */
void f_1b4294(Ctx *c);           /* ycPaletteResourceCache::ReleaseRef */
void f_1b4b5c(Ctx *c);           /* ycPaletteTexture::Write */
static inline int32_t fcvtzs32(float f)
{
    if (f != f)
        return 0;
    if (f >= 2147483648.0f)
        return INT32_MAX;
    if (f <= -2147483648.0f)
        return INT32_MIN;
    return (int32_t)f;
}
static inline int32_t posmod32(int32_t a, int32_t m)
{
    if (!m)
        return a;                                  /* sdiv by 0 is 0 on arm64 */
    if (m == -1)
        return 0;
    const int32_t r = a - (a / m) * m;
    return r + (m & (r >> 31));
}
typedef struct { Ctx *c; uint8_t *gm; uint64_t fr; } PaeCtx;
static uint64_t pae_scalar(PaeCtx *k, uint64_t look, uint64_t field, float t)
{
    Ctx *c = k->c;
    const uint64_t saved = c->sp;
    c->x[0] = look;
    c->x[1] = field;
    c->x[2] = k->fr + 0x58;
    c->v[0] = vset_f32(t);
    c->sp = k->fr;
    f_a6c18(c);
    c->sp = saved;
    return (uint32_t)c->x[0] ? k->fr + 0x58 : field;
}
static void pae_queue(PaeCtx *k, uint64_t P, void (*fn)(Ctx *))
{
    Ctx *c = k->c;
    uint8_t *gm_ = k->gm;
    uint8_t *f = GP(k->fr);
    const uint64_t cb = 0x11b463c;
    memcpy(f + 0x58, &P, 8);
    memcpy(f + 0x60, &cb, 8);
    memset(f + 0x68, 0, 16);
    rt_st32(f + 0x78, 0x40);
    const uint64_t saved = c->sp;
    c->sp = k->fr;
    c->x[0] = k->fr + 0x58;
    fn(c);
    c->sp = saved;
}
/* the scratch palette T takes resource R */
static int pae_released;          /* MINA_VERIFY_PAL: a resource let go (the run can't be undone) */
static uint64_t pae_ref_at[16];
static uint32_t pae_ref_was[16], pae_nref;
static void pae_take(PaeCtx *k, uint64_t T, uint64_t R)
{
    uint8_t *gm_ = k->gm;
    *(uint8_t *)GP(T + 0x3e) = 1;
    if (*(uint8_t *)GP(T + 0x3c)) {
        rt_st16(GP(T + 0x3c), 0);
        pae_queue(k, T, f_a5ac8);
    }
    const uint64_t old = L64(T);
    if (old == R)
        return;
    if (pae_nref < 16) {
        pae_ref_at[pae_nref] = R + 4;
        pae_ref_was[pae_nref++] = rt_ld32(GP(R + 4));
    }
    rt_st32(GP(R + 4), rt_ld32(GP(R + 4)) + 1);
    memcpy(GP(T), &R, 8);
    if (old) {
        pae_released = 1;
        const uint64_t saved = k->c->sp;
        k->c->sp = k->fr;
        k->c->x[0] = old;
        f_1b4294(k->c);
        k->c->sp = saved;
    }
    rt_st32(GP(T + 0x38), rt_ld32(GP(T + 0x38)) + 1);
}
/* color i of the target X (its own array) becomes v */
static void pae_put(PaeCtx *k, uint64_t X, uint64_t cols, int64_t i, uint32_t v)
{
    uint8_t *gm_ = k->gm;
    if (rt_ld32(GP(cols + (uint64_t)i * 4)) == v)
        return;
    *(uint8_t *)GP(lp(X + 0x20) + (uint64_t)i) = 1;
    rt_st32(GP(cols + (uint64_t)i * 4), v);
    if (!*(uint8_t *)GP(X + 0x3c)) {
        *(uint8_t *)GP(X + 0x3c) = 1;
        pae_queue(k, X, f_a5580);
    }
    *(uint8_t *)GP(X + 0x3d) = 1;
}
static void pae_setup(PaeCtx *k, uint64_t I)
{
    uint8_t *gm_ = k->gm;
    if (*(uint8_t *)GP(I + 0x20))
        return;
    *(uint8_t *)GP(I + 0x20) = 1;
    const uint64_t saved = k->c->sp;
    k->c->sp = k->fr;
    k->c->x[0] = lp(I + 0x10);
    f_1b4d58(k->c);
    k->c->sp = saved;
}
static uint32_t pal_anim_entry(Ctx *c)
{
    CALLS(9);
    GM_BEGIN;
    const uint64_t E = c->x[0], I = c->x[1];
    float dt = c->v[0].f[0];
    PaeCtx k = { c, gm_, c->sp - 0xf0 };
    const uint64_t look = L64(E), res = L64(E + 8);
    const uint64_t subv = lp(res + 0x10);
    uint32_t ret = 0;
    float t;
    int32_t loops = (int32_t)rt_ld32(GP(E + 0x2c));
    if (!loops) {
        t = ldfp(E + 0x20);
    } else {
        const float rate = ldfp(E + 0x28), dur = ldfp(E + 0x24);
        t = ldfp(E + 0x20) + rate * dt;
        stfp(E + 0x20, t);
        if (!(dur > 0.0f)) {
            /* b.le (or NaN): as is */
        } else if (rate >= 0.0f) {
            const float lim = dur + hexf(0xba83126fu);
            if (t >= lim) {
                for (;;) {
                    const int32_t l1 = loops - 1;
                    if (l1 >= 0) {
                        rt_st32(GP(E + 0x2c), (uint32_t)l1);
                        loops = l1;
                        if (l1 == 0) {
                            ret = 1;
                            stfp(E + 0x20, lim);
                            t = lim;
                            break;
                        }
                    }
                    t = t - dur;
                    if (t < lim || t != t) {
                        stfp(E + 0x20, t);
                        break;
                    }
                }
            }
        } else {
            const float lim = hexf(0x3a83126fu);
            if (!(t > lim || t != t)) {
                for (;;) {
                    const int32_t l1 = loops - 1;
                    if (l1 >= 0) {
                        rt_st32(GP(E + 0x2c), (uint32_t)l1);
                        loops = l1;
                        if (l1 == 0) {
                            ret = 1;
                            stfp(E + 0x20, 0.0f);
                            t = 0.0f;
                            break;
                        }
                    }
                    t = dur + t;
                    if (t > lim || t != t) {
                        stfp(E + 0x20, t);
                        break;
                    }
                }
            }
        }
    }
    if (!(L64(subv) >> 34))
        return ret;
    if ((int32_t)rt_ld32(GP(E + 0x18)) < (int32_t)rt_ld32(GP(I)))
        return ret;
    const uint64_t subs = L64(subv + 8);
    uint64_t acc = 0;
    for (uint64_t si = 0; si < (L64(subv) >> 34); si++) {
        const uint64_t sub = subs + si * 0x48;
        const uint64_t m = L64(sub + 0x10) >> 34;
        if (!((rt_ld32(GP(E + 0x1c)) >> ((uint32_t)si & 31)) & 1)) {
            acc += m;
            continue;
        }
        const int32_t first_frame = (int32_t)rt_ld32(GP(pae_scalar(&k, look, sub + 0x24, t)));
        const float fr_rate = ldfp(pae_scalar(&k, look, sub + 0x28, t));
        const int32_t fi = posmod32(first_frame + fcvtzs32(t * fr_rate), (int32_t)(uint32_t)m);
        const uint64_t R = L64(lp(L64(E + 8) + 0x18) + (acc + (uint64_t)(int64_t)fi) * 8);
        const uint32_t base_on = *(uint8_t *)GP(pae_scalar(&k, look, sub + 0x20, t));
        const uint64_t T = L64(I + 8);
        if (R) {
            pae_take(&k, T, R);
        } else if (base_on) {
            acc += m;
            continue;
        } else {
            const uint64_t X = L64(I + 0x10), RX = L64(X);
            if (RX && *(uint8_t *)GP(X + 0x3e)) {
                pae_take(&k, T, RX);
            } else {
                const uint64_t saved = c->sp;
                c->sp = k.fr;
                c->x[0] = T;
                c->x[1] = X;
                f_1b4b5c(c);
                c->sp = saved;
            }
        }
        const uint64_t wfb = L64(E + 0x10);
        if (wfb) {
            const uint64_t saved = c->sp;
            c->sp = k.fr;
            c->x[0] = L64(I + 8);
            c->x[1] = wfb;
            c->x[2] = 0;
            nat__ZN16ycPaletteTexture13WriteFromBaseEPKS_S1_(c);
            c->sp = saved;
        }
        const int32_t start = (int32_t)rt_ld32(GP(pae_scalar(&k, look, sub + 0x34, t)));
        const int32_t len = (int32_t)rt_ld32(GP(pae_scalar(&k, look, sub + 0x38, t)));
        int64_t i = (int64_t)(int32_t)rt_ld32(GP(pae_scalar(&k, look, sub + 0x2c, t)));
        const int32_t count = (int32_t)rt_ld32(GP(pae_scalar(&k, look, sub + 0x30, t)));
        const float off = ldfp(pae_scalar(&k, look, sub + 0x3c, t));
        const float speed = ldfp(pae_scalar(&k, look, sub + 0x40, t));
        const int use_base = base_on ? L64(I + 0x18) != 0 : 0;
        int32_t span = (int32_t)pal_count(gm_, L64(I + 8)) - start;
        span = (len < span && len != 0) ? len : span;
        int32_t end = (int32_t)pal_count(gm_, L64(I + 0x10));
        if (count >= 1) {
            const int32_t e2 = count + (int32_t)i;
            end = e2 < end ? e2 : end;
        }
        if ((int32_t)i >= end) {
            acc += m;
            continue;
        }
        int32_t pos = fcvtzs32(off + t * speed);
        uint32_t left = (uint32_t)(end - (int32_t)i);
        /* FindFromBase(scratch, color, base): both fixed through the loop (only the target is
         * written: checked per color against their colors) */
        PalHash *fb_h = NULL;
        uint32_t fb_n = 0, fb_cols = 0, fb_bn = 0, fb_bcols = 0;
        if (use_base) {
            pal_colors(gm_, L64(I + 8), &fb_n, &fb_cols);
            pal_colors(gm_, L64(I + 0x18), &fb_bn, &fb_bcols);
            fb_h = pal_table(gm_, fb_bcols, fb_bn);
        }
        for (; left; left--, i++, pos++) {
            uint64_t X = L64(I + 0x10);
            if (i >= (int64_t)(int32_t)pal_count(gm_, X))
                break;
            const int32_t idx = posmod32(pos, span) + start;
            if (use_base) {
                const uint64_t col = rt_ld32(GP(pal_cols(gm_, X) + (uint64_t)(int64_t)idx * 4));
                uint64_t own = lp(X + 0x18);
                uint32_t r;
                if (fb_h && own != fb_cols && own != fb_bcols) {
                    /* FindFromBase with the base's table resolved before the loop */
                    const uint32_t j = pal_lookup(fb_h, (uint32_t)col);
                    if (j == fb_bn)
                        r = (uint32_t)col;
                    else if (j < fb_n)
                        r = rt_ld32(GP(fb_cols + 4 * j));
                    else {
                        const uint32_t mm = fb_n - 1, q = mm ? j / mm : 0;
                        r = rt_ld32(GP(fb_cols + 4 * (j - q * mm + 1)));
                    }
                } else {
                    rt_st32(GP(k.fr + 0x50), (uint32_t)col);
                    r = pal_find_from_base(gm_, L64(I + 8), k.fr + 0x50, L64(I + 0x18));
                }
                if (!*(uint8_t *)GP(I + 0x20)) {
                    pae_setup(&k, I);
                    X = L64(I + 0x10);
                    own = lp(X + 0x18);
                }
                pae_put(&k, X, own, i, r);
            } else {
                const uint32_t col = rt_ld32(GP(pal_cols(gm_, L64(I + 8)) + (uint64_t)(int64_t)idx * 4));
                if (!*(uint8_t *)GP(I + 0x20)) {
                    pae_setup(&k, I);
                    X = L64(I + 0x10);
                }
                pae_put(&k, X, lp(X + 0x18), i, col);
            }
        }
        acc += m;
    }
    return ret;
}
void nat__ZN18ycPaletteAnimEntry6UpdateEfPNS_10UpdateInfoE(Ctx *c)
{
    THR_AUDIT(c);
    static int off = -1;
    if (off < 0)
        off = rt_native_off("__ZN18ycPaletteAnimEntry6UpdateEfPNS_10UpdateInfoE");
    if (off) {
        f_1b18e8_orig(c);
        return;
    }
    static int verify = -1;
    if (verify < 0)
        verify = getenv("MINA_VERIFY_PAL") != NULL;
    const uint64_t saved = c->sp;
    if (!verify) {
        const uint32_t r = pal_anim_entry(c);
        c->sp = saved;
        c->x[0] = r;
        return;
    }
    /* the entry, the info, the scratch and target palettes (headers, colors, dirty flags,
     * indices) after each; WriteSetup's buffers (P+8..0x27) by content */
    GM_BEGIN;
    static uint32_t checked, bad, skipped;
    const uint64_t E = c->x[0], I = c->x[1];
    const uint64_t T = L64(I + 8), X = L64(I + 0x10);
    static uint8_t s0[0x2000], s1[0x2000], s2[0x2000];
#define PAE_TAKE(b) do { uint8_t *p_ = (b); size_t o_ = 0; memset(p_, 0, sizeof s0); \
        memcpy(p_ + o_, GP(E), 0x58); o_ += 0x58; memcpy(p_ + o_, GP(I), 0x28); o_ += 0x28; \
        const uint64_t pp_[2] = { T, X }; \
        for (int q_ = 0; q_ < 2; q_++) { const uint64_t P_ = pp_[q_]; if (!P_) continue; \
            memcpy(p_ + o_, GP(P_), 0x40); o_ += 0x40; const uint32_t n_ = rt_ld32(GP(P_ + 0x28)) & 0x3ff; \
            if (lp(P_ + 0x18)) memcpy(p_ + o_, GP(lp(P_ + 0x18)), n_ * 4); o_ += 0x1000 / 2; \
            if (lp(P_ + 0x20)) memcpy(p_ + o_, GP(lp(P_ + 0x20)), n_); o_ += 0x400 / 2; \
            if (lp(P_ + 0x10)) memcpy(p_ + o_, GP(lp(P_ + 0x10)), n_); o_ += 0x400 / 2; } } while (0)
#define PAE_PUT(b) do { const uint8_t *p_ = (b); size_t o_ = 0; \
        memcpy(GP(E), p_ + o_, 0x58); o_ += 0x58; memcpy(GP(I), p_ + o_, 0x28); o_ += 0x28; \
        const uint64_t pp_[2] = { T, X }; \
        for (int q_ = 0; q_ < 2; q_++) { const uint64_t P_ = pp_[q_]; if (!P_) continue; \
            memcpy(GP(P_), p_ + o_, 0x40); o_ += 0x40; const uint32_t n_ = rt_ld32(GP(P_ + 0x28)) & 0x3ff; \
            if (lp(P_ + 0x18)) memcpy(GP(lp(P_ + 0x18)), p_ + o_, n_ * 4); o_ += 0x1000 / 2; \
            if (lp(P_ + 0x20)) memcpy(GP(lp(P_ + 0x20)), p_ + o_, n_); o_ += 0x400 / 2; \
            if (lp(P_ + 0x10)) memcpy(GP(lp(P_ + 0x10)), p_ + o_, n_); o_ += 0x400 / 2; } } while (0)
    PAE_TAKE(s0);
    const Ctx save = *c;
    pae_released = 0;
    pae_nref = 0;
    const uint32_t mine = pal_anim_entry(c);
    c->sp = saved;
    if (pae_released) {
        skipped++;
        c->x[0] = mine;
        return;
    }
    PAE_TAKE(s1);
    PAE_PUT(s0);
    for (uint32_t q = 0; q < pae_nref; q++)
        rt_st32(GP(pae_ref_at[q]), pae_ref_was[q]);
    *c = save;
    f_1b18e8_orig(c);
    PAE_TAKE(s2);
    const size_t hp = 0x58 + 0x28;
    for (int q = 0; q < 2; q++) {
        memset(s1 + hp + q * 0xc40 + 8, 0, 0x20);
        memset(s2 + hp + q * 0xc40 + 8, 0, 0x20);
    }
    checked++;
    if ((memcmp(s1, s2, sizeof s1) || mine != (uint32_t)c->x[0]) && bad++ < 10) {
        size_t i = 0;
        while (i < sizeof s1 && s1[i] == s2[i]) i++;
        rt_log("[verify] PaletteAnimEntry differs at %u: %02x / %02x, returns %u / %u\n", (unsigned)i,
               i < sizeof s1 ? s1[i] : 0, i < sizeof s1 ? s2[i] : 0, mine, (uint32_t)c->x[0]);
    }
    if ((checked & 0x3ff) == 0)
        rt_log("[verify] PaletteAnimEntry: %u checked, %u differ, %u skipped (a resource let go)\n", checked, bad,
               skipped);
}

/* ---- ycPaletteComponent::Update: a step that would give the same palette is skipped ----------
 * Each step the game resets the component's palette (x28 = comp+0x88) to its base (the resource
 * at comp+0x90 taken, or the palette at comp+0x90 written in), runs its animation entries (a frame
 * palette and a cycled range of colors each, ycPaletteAnimEntry::Update) over it, maps the colors
 * that changed to the global palette's indices and queues the texture's upload: ~150 us for each
 * of the 26 animated components on hub_overworld_south, where 92% end the step as they began it.
 * The result is a function of: the palette's state (header but its upload flags +0x3c/+0x3d,
 * colors, indices), the global palette (the table's entry +0x30) and the base, and per entry its
 * fields and what its time selects (frame, flags, range, offset of the cycle: the values
 * AnimateScalar gives at the new time). When all of them are as at the end of the last step that
 * ran (no color left dirty), that step's result is already there: only the entries' times (and
 * loop counts) advance, as the game's code would. Anything else (an entry running out of loops,
 * a slot or signature full) runs the game's code, which is then recorded.
 * MINA_NO_NATIVES=PalSkip. MINA_VERIFY_PALSKIP=1: a skip is checked against the game's code. */
#define PM_SLOTS 40
#define PM_SIG 384
#define PM_COLS 512
typedef struct {
    uint32_t comp, used, valid, nsig, n, gn, bn, dver;
    uint32_t sig[PM_SIG];
    uint8_t hdr[0x40], ghdr[0x40], bhdr[0x40];
    uint32_t cols[PM_COLS], gcols[PM_COLS], bcols[PM_COLS];
    uint8_t idx[PM_COLS];
} PalMemo;
static PalMemo pm_slot[PM_SLOTS];
/* equal / all zero, 16 bytes a step with no early out (equal is the usual case: newlib's
 * memcmp went a byte at a time, 5% of the hub's world step) */
static inline int pm_eq(const void *a_, const void *b_, size_t n)
{
    const uint8_t *a = a_, *b = b_;
    uint8x16_t acc = vdupq_n_u8(0);
    size_t i = 0;
    for (; i + 16 <= n; i += 16)
        acc = vorrq_u8(acc, veorq_u8(vld1q_u8(a + i), vld1q_u8(b + i)));
    const uint64x2_t w = vreinterpretq_u64_u8(acc);
    uint32_t r = (vgetq_lane_u64(w, 0) | vgetq_lane_u64(w, 1)) != 0;
    for (; i < n; i++)
        r |= a[i] ^ b[i];
    return !r;
}
static inline int pm_zero(const uint8_t *a, size_t n)
{
    uint8x16_t acc = vdupq_n_u8(0);
    size_t i = 0;
    for (; i + 16 <= n; i += 16)
        acc = vorrq_u8(acc, vld1q_u8(a + i));
    const uint64x2_t w = vreinterpretq_u64_u8(acc);
    uint32_t r = (vgetq_lane_u64(w, 0) | vgetq_lane_u64(w, 1)) != 0;
    for (; i < n; i++)
        r |= a[i];
    return !r;
}
static uint32_t pm_use;
static PalMemo *pm_find(uint32_t comp, int make)
{
    int lru = 0;
    for (int k = 0; k < PM_SLOTS; k++) {
        if (pm_slot[k].comp == comp)
            return &pm_slot[k];
        if (pm_slot[k].used < pm_slot[lru].used)
            lru = k;
    }
    if (!make)
        return NULL;
    PalMemo *m = &pm_slot[lru];
    m->comp = comp;
    m->valid = 0;
    return m;
}
static inline uint64_t pm_global(uint8_t *gm_, uint64_t P)
{
    const int32_t i = (int32_t)rt_ld32(GP(P + 0x30));
    return i < 0 ? 0 : rt_ld64(GP(0x60210b8)) + 0x40ull * (uint32_t)i;
}
/* the state compared (and recorded): x28's header (upload flags zeroed), own colors and indices;
 * the global palette's and the base's headers and colors. 0: doesn't fit. */
typedef struct { uint8_t hdr[0x40], ghdr[0x40], bhdr[0x40]; uint32_t n, gn, bn, ncol, gcol, bcol, idx; } PmState;
static int pm_state(uint8_t *gm_, uint64_t comp, PmState *s)
{
    const uint64_t P = lp(comp + 0x88), G = pm_global(gm_, P), B = comp + 0x90;
    memcpy(s->hdr, GP(P), 0x40);
    s->hdr[0x3c] = s->hdr[0x3d] = 0;
    memset(s->hdr + 0x38, 0, 4);          /* the version: advanced by the last step's delta instead */
    s->n = rt_ld32(GP(P + 0x28));
    s->ncol = (uint32_t)lp(P + 0x18);
    s->idx = (uint32_t)lp(P + 0x10);
    if (s->n > PM_COLS || (s->n && !s->ncol))
        return 0;
    memset(s->ghdr, 0, 0x40);
    s->gn = 0;
    s->gcol = 0;
    if (G) {
        memcpy(s->ghdr, GP(G), 0x40);
        s->ghdr[0x3c] = s->ghdr[0x3d] = 0;
        pal_colors(gm_, G, &s->gn, &s->gcol);
        if (s->gn > PM_COLS)
            return 0;
    }
    memcpy(s->bhdr, GP(B), 0x40);
    s->bhdr[0x3c] = s->bhdr[0x3d] = 0;
    pal_colors(gm_, B, &s->bn, &s->bcol);
    return s->bn <= PM_COLS;
}
/* the entries' signature at their new times (into sig, its length; -1: no skip possible) and the
 * times and loop counts they'd store */
typedef struct { float t; int32_t loops; } PmTime;
static int pm_signature(Ctx *c, uint8_t *gm_, uint64_t comp, float dt, uint32_t *sig, PmTime *tm, int maxe)
{
    const uint64_t vec = lp(comp + 0x198), ne = rt_ld64(GP(comp + 0x1a0));
    if (!ne || ne > (uint64_t)maxe)
        return -1;
    int32_t w26 = INT32_MIN;
    for (uint64_t j = 0; j < ne; j++) {
        const int32_t p = (int32_t)rt_ld32(GP(vec + 0x58 * j + 0x18));
        w26 = w26 > p ? w26 : p;
    }
    PaeCtx k = { c, gm_, c->sp - 0x100 };
    int n = 0;
#define PM_PUSH(v) do { if (n >= PM_SIG) return -1; sig[n++] = (uint32_t)(v); } while (0)
    for (uint64_t j = 0; j < ne; j++) {
        const uint64_t E = vec + 0x58 * j;
        /* the time, as pal_anim_entry advances it */
        float t;
        int32_t loops = (int32_t)rt_ld32(GP(E + 0x2c));
        if (!loops) {
            t = ldfp(E + 0x20);
        } else {
            const float rate = ldfp(E + 0x28), dur = ldfp(E + 0x24);
            t = ldfp(E + 0x20) + rate * dt;
            if (!(dur > 0.0f)) {
            } else if (rate >= 0.0f) {
                const float lim = dur + hexf(0xba83126fu);
                if (t >= lim) {
                    for (;;) {
                        const int32_t l1 = loops - 1;
                        if (l1 >= 0) {
                            loops = l1;
                            if (l1 == 0)
                                return -1;          /* runs out: the entry goes */
                        }
                        t = t - dur;
                        if (t < lim || t != t)
                            break;
                    }
                }
            } else {
                const float lim = hexf(0x3a83126fu);
                if (!(t > lim || t != t)) {
                    for (;;) {
                        const int32_t l1 = loops - 1;
                        if (l1 >= 0) {
                            loops = l1;
                            if (l1 == 0)
                                return -1;
                        }
                        t = dur + t;
                        if (t > lim || t != t)
                            break;
                    }
                }
            }
        }
        tm[j].t = t;
        tm[j].loops = loops;
        const uint64_t look = L64(E), res = L64(E + 8), subv = lp(res + 0x10), wfb = L64(E + 0x10);
        PM_PUSH(E);
        PM_PUSH(look);
        PM_PUSH(res);
        PM_PUSH(wfb);
        PM_PUSH(rt_ld32(GP(E + 0x18)));
        PM_PUSH(rt_ld32(GP(E + 0x1c)));
        PM_PUSH(*(uint8_t *)GP(E + 0x50));
        if (wfb) {
            /* the palette written from: its header and colors */
            uint32_t wn, wc;
            pal_colors(gm_, wfb, &wn, &wc);
            if (wn > PM_COLS)
                return -1;
            uint64_t h = 1469598103934665603ull;
            const uint8_t *p = GP(wfb);
            for (int q = 0; q < 0x40; q++)
                if (q != 0x3c && q != 0x3d)
                    h = (h ^ p[q]) * 1099511628211ull;
            p = GP(wc);
            for (uint32_t q = 0; q < wn * 4; q++)
                h = (h ^ p[q]) * 1099511628211ull;
            PM_PUSH(h);
            PM_PUSH(h >> 32);
        }
        const uint64_t nsub = L64(subv) >> 34;
        PM_PUSH(nsub);
        if (!nsub || (int32_t)rt_ld32(GP(E + 0x18)) < w26)
            continue;
        const uint64_t subs = L64(subv + 8);
        uint64_t acc = 0;
        for (uint64_t si = 0; si < nsub; si++) {
            const uint64_t sub = subs + si * 0x48;
            const uint64_t m = L64(sub + 0x10) >> 34;
            if (!((rt_ld32(GP(E + 0x1c)) >> ((uint32_t)si & 31)) & 1)) {
                acc += m;
                continue;
            }
            const int32_t first_frame = (int32_t)rt_ld32(GP(pae_scalar(&k, look, sub + 0x24, t)));
            const float fr_rate = ldfp(pae_scalar(&k, look, sub + 0x28, t));
            const int32_t fi = posmod32(first_frame + fcvtzs32(t * fr_rate), (int32_t)(uint32_t)m);
            const uint64_t R = L64(lp(res + 0x18) + (acc + (uint64_t)(int64_t)fi) * 8);
            PM_PUSH(si);
            PM_PUSH(R);
            PM_PUSH(R >> 32);
            PM_PUSH(*(uint8_t *)GP(pae_scalar(&k, look, sub + 0x20, t)));
            PM_PUSH(rt_ld32(GP(pae_scalar(&k, look, sub + 0x34, t))));
            PM_PUSH(rt_ld32(GP(pae_scalar(&k, look, sub + 0x38, t))));
            PM_PUSH(rt_ld32(GP(pae_scalar(&k, look, sub + 0x2c, t))));
            PM_PUSH(rt_ld32(GP(pae_scalar(&k, look, sub + 0x30, t))));
            const float off = ldfp(pae_scalar(&k, look, sub + 0x3c, t));
            const float speed = ldfp(pae_scalar(&k, look, sub + 0x40, t));
            PM_PUSH(fcvtzs32(off + t * speed));
            acc += m;
        }
    }
#undef PM_PUSH
    return n;
}
static uint32_t pm_why[8];
static uint32_t pm_res_skips;     /* (skips with the palette's +0x3e 0 before: the generalized ones) */
static int pm_res_on = 1;
static uint8_t pm_pre3e;
static uint32_t pm_hdr_diff[0x40];     /* (MINA_CALLS: the header bytes that differed) */
static int pm_same(uint8_t *gm_, const PalMemo *m, const PmState *s, uint64_t comp)
{
    if (!pm_eq(m->hdr, s->hdr, 0x40)) {
        pm_why[0]++;
        if (g_calls_on)
            for (int i = 0; i < 0x40; i++)
                pm_hdr_diff[i] += m->hdr[i] != s->hdr[i];
        return 0;
    }
    if (!pm_eq(m->ghdr, s->ghdr, 0x40) || m->gn != s->gn) {
        pm_why[1]++;
        return 0;
    }
    if (!pm_eq(m->bhdr, s->bhdr, 0x40) || m->n != s->n || m->bn != s->bn) {
        pm_why[2]++;
        return 0;
    }
    const uint64_t P = lp(comp + 0x88);
    if (s->n) {
        if (!pm_eq(m->cols, GP(s->ncol), s->n * 4)) {
            pm_why[3]++;
            return 0;
        }
        if (s->idx && !pm_eq(m->idx, GP(s->idx), s->n)) {
            pm_why[4]++;
            return 0;
        }
        const uint64_t dirty = lp(P + 0x20);
        if (dirty && !pm_zero(GP(dirty), s->n)) {
            pm_why[5]++;
            return 0;
        }
    }
    if (s->gn && !pm_eq(m->gcols, GP(s->gcol), s->gn * 4)) {
        pm_why[6]++;
        return 0;
    }
    if (s->bn && !pm_eq(m->bcols, GP(s->bcol), s->bn * 4))
        return 0;
    return 1;
}
static void pm_record(uint8_t *gm_, PalMemo *m, const PmState *s)
{
    memcpy(m->hdr, s->hdr, 0x40);
    memcpy(m->ghdr, s->ghdr, 0x40);
    memcpy(m->bhdr, s->bhdr, 0x40);
    m->n = s->n;
    m->gn = s->gn;
    m->bn = s->bn;
    if (s->n) {
        memcpy(m->cols, GP(s->ncol), s->n * 4);
        if (s->idx)
            memcpy(m->idx, GP(s->idx), s->n);
    }
    if (s->gn)
        memcpy(m->gcols, GP(s->gcol), s->gn * 4);
    if (s->bn)
        memcpy(m->bcols, GP(s->bcol), s->bn * 4);
}
/* 1: skipped (the entries' times advanced); 0: run the game's code and call pm_after */
static uint32_t pm_sig_tmp[PM_SIG];
static PmTime pm_tm[16];
static int pm_pending_sig = -1;
static PalMemo *pm_pending;
static int pm_try(Ctx *c, float dt)
{
    static int off = -1;
    if (off < 0)
        off = rt_native_off("PalSkip");
    if (off)
        return 0;
    /* the memo's state is one (static): its thread's only, the first that comes (the game thread's
     * update queue); any other (par_run's worker, a loader) runs the game's code, the memo untouched */
    static uint32_t owner;
    static int told;
    if (__builtin_expect(owner != c->thread_id, 0)) {
        if (!owner && c != g_par_wc) {
            owner = c->thread_id;
            rt_log("[pm] palette memo: thread %u\n", owner);
        } else {
            if (!told++)
                rt_log("[pm] ycPaletteComponent::Update on thread %u (the memo's %u): the game's code\n", c->thread_id, owner);
            return -1;
        }
    }
    pm_pending = NULL;
    if (__builtin_expect(pm_res_on == 1, 0))
        pm_res_on = getenv("MINA_NO_PALSKIP_RES") ? 0 : 2;     /* (MINA_NO_PALSKIP_RES=1: as before) */
    GM_BEGIN;
    const uint64_t comp = c->x[0];
    if (!*(uint8_t *)GP(comp + 0xd0) || !*(uint8_t *)GP(comp + 0xd1) || !lp(comp + 0x88))
        return 0;
    const int n = pm_signature(c, gm_, comp, dt, pm_sig_tmp, pm_tm, 16);
    if (n < 0)
        return 0;
    PalMemo *m = pm_find((uint32_t)comp, 1);
    m->used = ++pm_use;
    PmState s;
    if (m->valid && !((int)m->nsig == n && pm_eq(m->sig, pm_sig_tmp, n * 4)))
        pm_why[7]++;
    if (g_calls_on && (pm_use & 0x3fff) == 0)
        rt_log("[pm] not skipped: header %u, global %u, base %u, colors %u, indices %u, dirty %u, global colors %u, signature %u\n",
               pm_why[0], pm_why[1], pm_why[2], pm_why[3], pm_why[4], pm_why[5], pm_why[6], pm_why[7]);
    if (g_calls_on && (pm_use & 0x3fff) == 0) {
        char b[512];
        int o = 0;
        b[0] = 0;
        for (int i = 0; i < 0x40; i++)
            if (pm_hdr_diff[i])
                o += snprintf(b + o, sizeof b - (size_t)o, " +%#x %u", i, pm_hdr_diff[i]);
        rt_log("[pm] header bytes that differed:%s\n", b);
    }
    /* the base a resource (comp+0x90 and comp+0xce): the game's first store is the palette's +0x3e = 1
     * (its colors the resource's), before anything reads it, so the step does not depend on what it
     * was (it changes between the steps, e.g. ycPaletteComponent::Set making the colors its own copy):
     * not compared; a skip stores what the recorded step left there. With +0x3c set the game clears it
     * and queues the upload: not skipped then. MINA_NO_PALSKIP_RES=1: compared, as before */
    const int res = lp(comp + 0x90) && *(uint8_t *)GP(comp + 0xce);
    pm_pre3e = *(uint8_t *)GP(lp(comp + 0x88) + 0x3e);
    if (m->valid && (int)m->nsig == n && pm_eq(m->sig, pm_sig_tmp, n * 4) && pm_state(gm_, comp, &s) &&
        (!res || !pm_res_on || (!*(uint8_t *)GP(lp(comp + 0x88) + 0x3c) && ((s.hdr[0x3e] = m->hdr[0x3e]), 1))) && pm_same(gm_, m, &s, comp)) {
        const uint64_t P = lp(comp + 0x88);
        if (res && pm_res_on) {
            pm_res_skips += *(uint8_t *)GP(P + 0x3e) != m->hdr[0x3e];
            *(uint8_t *)GP(P + 0x3e) = m->hdr[0x3e];
        }
        rt_st32(GP(P + 0x38), rt_ld32(GP(P + 0x38)) + m->dver);
        const uint64_t vec = lp(comp + 0x198), ne = rt_ld64(GP(comp + 0x1a0));
        for (uint64_t j = 0; j < ne; j++) {
            const uint64_t E = vec + 0x58 * j;
            if (rt_ld32(GP(E + 0x2c))) {
                stfp(E + 0x20, pm_tm[j].t);
                rt_st32(GP(E + 0x2c), (uint32_t)pm_tm[j].loops);
            }
        }
        return 1;
    }
    m->valid = 0;
    memcpy(m->sig, pm_sig_tmp, n * 4);
    m->dver = rt_ld32(GP(lp(comp + 0x88) + 0x38));      /* (the version before: pm_after takes the delta) */
    pm_pending = m;
    pm_pending_sig = n;
    return 0;
}
/* after the game's code ran on a component pm_try let through: its result recorded */
static void pm_after(Ctx *c, uint64_t comp)
{
    PalMemo *m = pm_pending;
    pm_pending = NULL;
    if (!m || m->comp != (uint32_t)comp)
        return;
    GM_BEGIN;
    PmState s;
    if (!pm_state(gm_, comp, &s))
        return;
    pm_record(gm_, m, &s);
    m->dver = rt_ld32(GP(lp(comp + 0x88) + 0x38)) - m->dver;
    m->nsig = (uint32_t)pm_pending_sig;
    m->valid = 1;
}

/* MINA_VERIFY_PALSKIP: after a skip, the palette (header but upload flags, colors, indices) and
 * the entries as they are, against the game's code run from the entries as they were */
static void pm_verify(Ctx *c, uint64_t comp, const uint8_t *ents, uint64_t ne)
{
    GM_BEGIN;
    static uint32_t checked, bad;
    static uint8_t mine_e[16 * 0x58], mine_c[PM_COLS * 4], mine_i[PM_COLS], hdr[0x40];
    const uint64_t P = lp(comp + 0x88), vec = lp(comp + 0x198);
    const uint32_t n = rt_ld32(GP(P + 0x28));
    const uint64_t cols = lp(P + 0x18), idx = lp(P + 0x10);
    if (n > PM_COLS)
        return;
    memcpy(mine_e, GP(vec), ne * 0x58);
    memcpy(hdr, GP(P), 0x40);
    if (n && cols)
        memcpy(mine_c, GP(cols), n * 4);
    if (n && idx)
        memcpy(mine_i, GP(idx), n);
    memcpy(GP(vec), ents, ne * 0x58);
    *(uint8_t *)GP(P + 0x3e) = pm_pre3e;       /* (the generalized skip stored 1 there: the game's from what it was) */
    const uint64_t sp = c->sp;
    f_1b156c_orig(c);
    c->sp = sp;
    checked++;
    const char *what = NULL;
    uint8_t h2[0x40];
    memcpy(h2, GP(P), 0x40);
    hdr[0x3c] = hdr[0x3d] = h2[0x3c] = h2[0x3d] = 0;
    if (rt_ld64(GP(comp + 0x1a0)) != ne || memcmp(mine_e, GP(vec), ne * 0x58))
        what = "entries";
    else if (memcmp(hdr, h2, 0x40))
        what = "header";
    else if (n && cols && memcmp(mine_c, GP(cols), n * 4))
        what = "colors";
    else if (n && idx && memcmp(mine_i, GP(idx), n))
        what = "indices";
    if (what && bad++ < 20)
        rt_log("[verify] palette skip of %#llx differs: %s\n", (unsigned long long)comp, what);
    if ((checked & 0x3ff) == 0)
        rt_log("[verify] palette skips: %u checked (%u with the palette's +0x3e 0 before), %u differ\n", checked, pm_res_skips, bad);
}

/* MINA_VERIFY_PALSKIP: every 64th call, the same with a NaN or an infinity in an entry's time: when
 * pm_try skips, its result against the game's code from the same state; then all put back (and the
 * component's memo let go: the next call runs the game's code and records it) */
static uint32_t pm_nan_n, pm_nan_skips, pm_nan_bad;
static void pm_nan_trial(Ctx *c, uint64_t comp, float dt)
{
    GM_BEGIN;
    const uint64_t P = lp(comp + 0x88), vec = lp(comp + 0x198), ne = rt_ld64(GP(comp + 0x1a0));
    if (!P)
        return;
    const uint32_t n = rt_ld32(GP(P + 0x28));
    const uint64_t cols = lp(P + 0x18), idx = lp(P + 0x10), dirty = lp(P + 0x20);
    if (n > PM_COLS)
        return;
    static uint8_t e0[16 * 0x58], h0[0x40], c0[PM_COLS * 4], i0[PM_COLS], d0[PM_COLS];
    static uint8_t e1[16 * 0x58], h1[0x40], c1[PM_COLS * 4], i1[PM_COLS];
#define PMN_TAKE(e, h, cc, ii)                       \
    do {                                             \
        memcpy(e, GP(vec), ne * 0x58);               \
        memcpy(h, GP(P), 0x40);                      \
        if (n && cols)                               \
            memcpy(cc, GP(cols), n * 4);             \
        if (n && idx)                                \
            memcpy(ii, GP(idx), n);                  \
    } while (0)
#define PMN_PUT()                                    \
    do {                                             \
        memcpy(GP(vec), e0, ne * 0x58);              \
        memcpy(GP(P), h0, 0x40);                     \
        if (n && cols)                               \
            memcpy(GP(cols), c0, n * 4);             \
        if (n && idx)                                \
            memcpy(GP(idx), i0, n);                  \
        if (n && dirty)                              \
            memcpy(GP(dirty), d0, n);                \
    } while (0)
    PMN_TAKE(e0, h0, c0, i0);
    if (n && dirty)
        memcpy(d0, GP(dirty), n);
    /* (NaNs only: an infinity in a looping entry's time hangs the game's own code, t - dur staying
     * t for good in AnimEntry::Update's loop, and pm_signature's the same) */
    static const uint32_t odd[4] = { 0x7fc00000u, 0xffc00000u, 0x7f800001u, 0xffc00001u };
    const uint32_t at = (uint32_t)(vec + 0x58 * (pm_nan_n % ne) + 0x20), val = odd[pm_nan_n / 4 % 4];
    pm_nan_n++;
    const Ctx save = *c;
    rt_st32(GP(at), val);
    const int skip = pm_try(c, dt);
    pm_pending = NULL;
    if (skip) {
        pm_nan_skips++;
        PMN_TAKE(e1, h1, c1, i1);
        PMN_PUT();
        rt_st32(GP(at), val);
        *c = save;
        f_1b156c_orig(c);
        h1[0x3c] = h1[0x3d] = 0;
        uint8_t h2[0x40];
        memcpy(h2, GP(P), 0x40);
        h2[0x3c] = h2[0x3d] = 0;
        if ((memcmp(e1, GP(vec), ne * 0x58) || memcmp(h1, h2, 0x40) || (n && cols && memcmp(c1, GP(cols), n * 4)) ||
             (n && idx && memcmp(i1, GP(idx), n))) && pm_nan_bad++ < 10)
            rt_log("[verify] palette skip with a NaN in an entry's time differs (component %#llx)\n", (unsigned long long)comp);
    }
    PMN_PUT();
    *c = save;
    PalMemo *m = pm_find((uint32_t)comp, 0);
    if (m)
        m->valid = 0;
    if ((pm_nan_n & 63) == 0)
        rt_log("[verify] palette skip with a NaN in an entry's time: %u tried, %u skipped, %u differ\n", pm_nan_n,
               pm_nan_skips, pm_nan_bad);
#undef PMN_TAKE
#undef PMN_PUT
}

#if defined(__vita__)
#include <malloc.h>
#endif
/* ---- ycTextFont::GetFont: the Chinese, Japanese and Korean fonts on demand ----
 * Game::LoadUpdate loads all 14 fonts of its table (Mach-O 0x100e18f68: name, size, font;
 * 0x18 each) at boot: the six of fonts/japanese, korean, chineseSimplified and
 * chineseTraditional took 26 MiB of the heap for good (Unifontexmono alone ~20), in any
 * language. Their glyphs go into the per-size glyph caches the text draws from; nothing
 * reads their table entries. In another language they wait: loaded (into their entries)
 * when the language becomes one of them (ycTextLocalizer::ReloadLanguage) or the language
 * list opens (OptionsMenuLanguagePopup: the languages' names in their own scripts).
 * MINA_CJK_FONTS=1: all at boot, as the game does. MINA_FONTLOG=1: the fonts and their cost. */
void f_1c12c8_orig(Ctx *c);
#define FONT_TABLE 0x1e18f68u          /* guest address of the table */
#define S_LANGUAGE 0x5ea15d8u          /* (anonymous)::s_language */
static int cjk_waiting[16], ncjk_waiting, cjk_loaded;
static int font_is_cjk(const char *n)
{
    return strstr(n, "fonts/japanese/") || strstr(n, "fonts/korean/") || strstr(n, "fonts/chinese");
}
static int language_is_cjk(void)
{
    const uint32_t l = rt_ld32(G(S_LANGUAGE));
    return l == 5 || l == 6 || l == 9 || l == 10 || l == 11;
}
static void font_get(Ctx *c, uint64_t name, uint32_t size)
{
    c->x[0] = name;
    c->x[1] = size;
#if defined(__vita__)
    struct mallinfo mi0 = mallinfo();
    f_1c12c8_orig(c);
    struct mallinfo mi1 = mallinfo();
    const int d = mi1.uordblks - mi0.uordblks;
#else
    f_1c12c8_orig(c);
    const int d = 0;
#endif
    if (getenv("MINA_FONTLOG"))
        rt_log("[font] %s (%u): %+.1f MiB\n", name ? (const char *)G((uint32_t)name) : "-", size, d / 1048576.0);
}
/* the fonts left waiting, into their table entries (on the game thread) */
static void cjk_fonts_load(Ctx *c, const char *why)
{
    if (cjk_loaded || !ncjk_waiting)
        return;
    cjk_loaded = 1;
    const Ctx save = *c;
    for (int k = 0; k < ncjk_waiting; k++) {
        const uint32_t e = FONT_TABLE + 0x18u * (uint32_t)cjk_waiting[k];
        font_get(c, rt_ld64(G(e)), rt_ld32(G(e + 8)));
        rt_st64(G(e + 0x10), c->x[0]);
    }
    rt_log("[font] %d Chinese, Japanese and Korean fonts loaded (%s)\n", ncjk_waiting, why);
    *c = save;
}
void nat__ZN10ycTextFont7GetFontEPKcj(Ctx *c)
{
    THR_AUDIT(c);
    const uint64_t name = c->x[0];
    const uint32_t size = (uint32_t)c->x[1];
    static int all = -1;
    if (all < 0)
        all = getenv("MINA_CJK_FONTS") != NULL;
    if (name && !all && !cjk_loaded && !language_is_cjk() && font_is_cjk((const char *)G((uint32_t)name))) {
        for (int i = 0; i < 14; i++)
            if (rt_ld64(G(FONT_TABLE + 0x18u * (uint32_t)i)) == name && ncjk_waiting < 16) {
                cjk_waiting[ncjk_waiting++] = i;
                c->x[0] = 0;
                return;
            }
    }
    font_get(c, name, size);
}
void f_1c2190_orig(Ctx *c);        /* ycTextLocalizer::ReloadLanguage */
void nat__ZN15ycTextLocalizer14ReloadLanguageEv(Ctx *c)
{
    THR_AUDIT(c);
    if (language_is_cjk())
        cjk_fonts_load(c, "the language");
    f_1c2190_orig(c);
}
void f_77c45c_orig(Ctx *c);        /* OptionsMenuLanguagePopup::UpdateState */
void nat__ZN24OptionsMenuLanguagePopup11UpdateStateEv(Ctx *c)
{
    THR_AUDIT(c);
    cjk_fonts_load(c, "the language list");
    f_77c45c_orig(c);
}
void cjk_fonts_load_test(Ctx *c) { cjk_fonts_load(c, "test"); }

/* (MINA_STAGE_STATS) a texture upload's staging record: made (AllocStagingBuf), kept for
 * reuse by its texture ($_0) or let go ($_1) after the upload, on the render GC thread */
uint32_t g_stage_made, g_stage_kept, g_stage_gone;
void f_1eccbc_orig(Ctx *c);
void f_1ecd38_orig(Ctx *c);
void nat__ZZN9ycTexture6UploadEPvEN3__08__invokeES0_S0_(Ctx *c) { __atomic_add_fetch(&g_stage_kept, 1, __ATOMIC_RELAXED); f_1eccbc_orig(c); }
void nat__ZZN9ycTexture6UploadEPvEN3__18__invokeES0_S0_(Ctx *c) { __atomic_add_fetch(&g_stage_gone, 1, __ATOMIC_RELAXED); f_1ecd38_orig(c); }

/* ---- ycGpuBuffer::Upload ----------------------------------------------------------------
 * After the copy, a buffer with flag 2 (+0x14) has its upload record (and its 16 KiB staging
 * MTLBuffer) pushed onto a list of its own (+0x20) by the GC thread; nothing ever takes them
 * off it (ycGpuBuffer::Update makes a new one each time). ycDrawUtil's page buffers have it,
 * and here one commits every frame (the black borders around the picture): 60 records and
 * buffers a second, ~50 MiB an hour, the console's slow leak. Their upload goes the other way:
 * record and buffer let go once the copy is done. MINA_GPUBUF_KEEP=1: as the game does.
 * (MINA_STAGE_STATS: the uploads, by flags and size.) */
void f_1e833c_orig(Ctx *c);
void nat__ZN11ycGpuBuffer6UploadEPv(Ctx *c)
{
    THR_AUDIT(c);
    static int on = -1, keep = -1;
    if (on < 0) {
        on = getenv("MINA_STAGE_STATS") != NULL;
        keep = getenv("MINA_GPUBUF_KEEP") != NULL;
    }
    const uint32_t fa = (uint32_t)c->x[0] + 0x14;
    const uint8_t f0 = *(uint8_t *)G(fa);
    if (!keep && (f0 & 2)) {
        *(uint8_t *)G(fa) = f0 & ~2;
        f_1e833c_orig(c);
        *(uint8_t *)G(fa) = f0;
        return;
    }
    if (on) {
        static uint32_t n, kept;
        const uint64_t B = c->x[0];
        const uint8_t fl = *(uint8_t *)G((uint32_t)B + 0x14);
        kept += (fl >> 1) & 1;
        if ((++n % 600) == 0)
            rt_log("[gpubuf] %u uploads, %u kept for reuse (last: flags %#x, %u bytes, buffer %#llx)\n", n, kept, fl,
                   rt_ld32(G((uint32_t)B + 0x10)), (unsigned long long)B);
    }
    f_1e833c_orig(c);
}

/* ---- ycUpdateQueue::Remove(ycUpdateQueueItemInfo const&) (x0 the queue Q, x1 its page P, x2 the index) -----
 * The page's items after the index move down one (40 bytes each) and every moved item's info
 * (its page index) goes down by one: found through Q+0x38's paged table when the item has a
 * handle (+0x18, 1-based), else through Q's open hash by the item's key (+0): 64-bit mix,
 * linear probing up to Q+0x50 + 1 slots, values Q+0x70 (16 bytes, the index at +8). The count
 * (P+0x10) goes down; an emptied page is unlinked and freed: that case runs the game's code
 * (nothing moves then). The console's profile: this function in 195 of 459 game-update spikes
 * (a room's entities going at once: every removal moves the whole rest of the page). */
void f_1e5f8c_orig(Ctx *c);
void f_1e6520_orig(Ctx *c);
/* The moved items' positions in the hash are only read by Remove(callback): they are left as
 * they were (never below the real one: items only move down) and put right there, for the one
 * item asked for (uq_fix): its key is in its page once (MINA_VERIFY_UQ=1 checks). The items
 * marked during an update (a handle at +0x18) still get theirs at once. */
static int uq_lazy(void)
{
    static int on = -1;
    if (on < 0)
        on = !rt_native_off("__ZN13ycUpdateQueue6RemoveERK21ycUpdateQueueItemInfo") &&
             !rt_native_off("__ZN13ycUpdateQueue6RemoveERK21ycUpdateQueueCallback") && !getenv("MINA_UQ_EAGER");
    return on;
}
static uint32_t uq_hint_page, uq_hint_idx;     /* the last removal: the next is often beside it */
static void uq_fix(uint64_t Q, uint64_t key)
{
    GM_BEGIN;
    const uint64_t tbl = L64(Q + 0x40), cap = L64(Q + 0x48), C = 0xd6e8feb86659fd93ull;
    if (!key || !tbl || !cap)
        return;
    uint64_t h = key ^ (key >> 32);
    h *= C;
    h ^= h >> 32;
    h *= C;
    h ^= h >> 32;
    h &= cap - 1;
    for (uint64_t n = L64(Q + 0x50) + 1;; h = (h + 1) & (cap - 1)) {
        const uint64_t v = L64(tbl + h * 8);
        if (v == key)
            break;
        if (!v || !--n)
            return;
    }
    const uint64_t val = L64(Q + 0x70) + h * 16, P = L64(val), was = L64(val + 8);
    const uint32_t cnt = (uint32_t)L64(P + 0x10);
    const uint8_t *items = GP(P + 0x18);
#define UQ_IS(i) (rt_ld64(items + (size_t)(i) * 40) == key && !rt_ld64(items + (size_t)(i) * 40 + 0x18))
    int64_t at = -1;
    if (was < cnt && UQ_IS(was))
        at = (int64_t)was;
    if (at < 0 && uq_hint_page == (uint32_t)P) {
        const uint32_t lo = uq_hint_idx > 4 ? uq_hint_idx - 4 : 0;
        for (uint32_t i = lo; i < lo + 12 && i < cnt && i <= was; i++)
            if (UQ_IS(i)) {
                at = i;
                break;
            }
    }
    if (at < 0)
        for (int64_t i = (was < cnt ? (int64_t)was : (int64_t)cnt) - 1; i >= 0; i--)
            if (UQ_IS(i)) {
                at = i;
                break;
            }
    static int verify = -1;
    if (verify < 0)
        verify = getenv("MINA_VERIFY_UQ") != NULL;
    if (verify || at < 0) {
        static uint32_t n, bad;
        int same = 0;
        for (uint32_t i = 0; i < cnt; i++)
            same += UQ_IS(i);
        if (same != 1 || at < 0 || (uint64_t)at > was) {
            if (bad++ < 20)
                rt_log("[verify] update queue: %d items with key %#llx in a page of %u (kept %llu, found %lld)\n", same,
                       (unsigned long long)key, cnt, (unsigned long long)was, (long long)at);
        }
        if ((++n & 1023) == 0)
            rt_log("[verify] update queue: %u removals checked, %u wrong (page of %u)\n", n, bad, cnt);
    }
    if (at >= 0) {
        if ((uint64_t)at != was)
            rt_st64(GP(val + 8), (uint64_t)at);
        uq_hint_page = (uint32_t)P;
        uq_hint_idx = (uint32_t)at;
    }
#undef UQ_IS
}
void nat__ZN13ycUpdateQueue6RemoveERK21ycUpdateQueueCallback(Ctx *c)
{
    THR_AUDIT(c);
    const uint64_t t = g_sp_in ? now_us() : 0;
    if (uq_lazy())
        uq_fix(c->x[0], rt_ld64(G((uint32_t)c->x[1])));
    f_1e6520_orig(c);
    if (g_sp_in)
        spx_note(4, t);
}
/* (MINA_SPAWN_STATS's timing: the game's code) */
void f_1e60cc_orig(Ctx *c);
void nat__ZN13ycUpdateQueue3AddERK21ycUpdateQueueCallback(Ctx *c)
{
    THR_AUDIT(c);
    if (__builtin_expect(g_sp_in, 0)) {
        const uint64_t t = now_us();
        f_1e60cc_orig(c);
        spx_note(3, t);
        return;
    }
    f_1e60cc_orig(c);
}
void f_a94818_orig(Ctx *c);
void nat__ZN15ShadowComponentC2EP13GameComponentP8GameAnimPKcS5_b(Ctx *c)
{
    THR_AUDIT(c);
    if (__builtin_expect(g_sp_stats > 0, 0)) {
        spx_shadow[0]++;
        const uint32_t r0 = spx_shadow_rwt;
        spx_in_shadow++;
        if (g_sp_in) {
            const uint64_t t = now_us();
            f_a94818_orig(c);
            spx_note(6, t);
        } else
            f_a94818_orig(c);
        spx_in_shadow--;
        spx_shadow[1] += spx_shadow_rwt - r0;
        spx_shadow_uq[rwt_uq_fn == 0x1b66874]++;
        return;
    }
    if (__builtin_expect(g_sp_in, 0)) {
        const uint64_t t = now_us();
        f_a94818_orig(c);
        spx_note(6, t);
        return;
    }
    f_a94818_orig(c);
}
/* The items marked for removal during an update (its list at F+0x10: page, index), each page
 * compacted once instead of moved down for every one; a page left empty goes as in the game's
 * code, at its last item's turn. 0: not done (the caller's loop, one at a time). */
static int uq_remove_marked(Ctx *c, uint64_t Q, uint64_t F)
{
    GM_BEGIN;
    if (!uq_lazy() || !L64(F + 0x60))
        return !L64(F + 0x60);
    struct { uint32_t page, marked, left, alive; } pg[64];
    int npg = 0;
    for (int pass = 0; pass < 2; pass++) {
        const uint64_t tab = L64(F + 0x40), n = L64(F + 0x60), base = L64(F + 0x10), stride = L64(F + 0x18);
        for (uint64_t pi = 0; pi < n; pi++) {
            const uint64_t vp = L64(tab + 8 * pi), cnt = L64(vp);
            for (uint64_t ii = 0; ii < cnt; ii++) {
                const uint32_t P = (uint32_t)L64(vp + base + stride * ii);
                int k = npg - 1;
                while (k >= 0 && pg[k].page != P)
                    k--;
                if (!pass) {
                    if (k < 0) {
                        if (npg == 64)
                            return 0;
                        k = npg++;
                        pg[k].page = P;
                        pg[k].marked = 0;
                    }
                    pg[k].marked++;
                    continue;
                }
                if (pg[k].alive) {
                    if (!pg[k].left)
                        continue;            /* compacted at its first item */
                    pg[k].left = 0;
                    uint8_t *items = GP(P + 0x18);
                    const uint32_t have = (uint32_t)L64(P + 0x10);
                    uint32_t to = 0;
                    for (uint32_t i = 0; i < have; i++)
                        if (!rt_ld64(items + (size_t)i * 40 + 0x18)) {
                            if (to != i)
                                memcpy(items + (size_t)to * 40, items + (size_t)i * 40, 40);
                            to++;
                        }
                    rt_st64(GP(P + 0x10), to);
                } else if (--pg[k].left) {
                    rt_st64(GP(P + 0x10), pg[k].left);
                } else {
                    rt_st64(GP(P + 0x10), 1);
                    c->x[0] = Q;
                    c->x[1] = P;
                    c->x[2] = 0;
                    f_1e5f8c_orig(c);
                }
            }
        }
        if (!pass)
            for (int k = 0; k < npg; k++) {
                const uint8_t *items = GP(pg[k].page + 0x18);
                const uint32_t have = (uint32_t)L64(pg[k].page + 0x10);
                uint32_t m = 0;
                for (uint32_t i = 0; i < have; i++)
                    m += rt_ld64(items + (size_t)i * 40 + 0x18) != 0;
                if (m != pg[k].marked) {
                    static int told;
                    if (told++ < 8)
                        rt_log("[uq] a page has %u marked items, the list %u: one at a time\n", m, pg[k].marked);
                    return 0;
                }
                pg[k].left = m;
                pg[k].alive = have - m;
            }
    }
    return 1;
}
static void uq_remove_item(Ctx *c);
void nat__ZN13ycUpdateQueue6RemoveERK21ycUpdateQueueItemInfo(Ctx *c)
{
    THR_AUDIT(c);
    if (__builtin_expect(g_sp_in, 0)) {
        const uint64_t t = now_us();
        uq_remove_item(c);
        spx_note(5, t);
        return;
    }
    uq_remove_item(c);
}
static void uq_remove_item(Ctx *c)
{
    static int off = -1;
    if (off < 0)
        off = rt_native_off("__ZN13ycUpdateQueue6RemoveERK21ycUpdateQueueItemInfo");
    GM_BEGIN;
    const uint64_t Q = c->x[0], P = c->x[1];
    const uint64_t cnt = L64(P + 0x10);
    if (off || cnt <= 1) {
        f_1e5f8c_orig(c);
        return;
    }
    uint64_t idx = c->x[2];
    if (idx + 1 < cnt) {
        uint8_t *items = GP(P + 0x18);
        memmove(items + idx * 40, items + (idx + 1) * 40, (size_t)(cnt - idx - 1) * 40);
        const uint64_t T = L64(Q + 0x38);
        if (__builtin_expect(g_sp_stats > 0, 0)) {
            spx_mm_n[T != 0]++;
            spx_mm_b[T != 0] += (cnt - idx - 1) * 40;
            if ((cnt - idx - 1) * 40 > spx_mm_max)
                spx_mm_max = (uint32_t)((cnt - idx - 1) * 40);
        }
        const int lazy = uq_lazy();
        if (lazy && !T)         /* no update running: nothing marked */
            idx = cnt;
        const uint64_t tbl = L64(Q + 0x40), cap = L64(Q + 0x48), probes = L64(Q + 0x50) + 1, vals = L64(Q + 0x70);
        const uint64_t mask = cap - 1, C = 0xd6e8feb86659fd93ull;
        /* the handle table's shape, read once (a 64-bit division per item was a library call
         * on the console's 32-bit CPU) */
        const uint64_t per64 = T ? L64(T + 0x28) : 0, pages = T ? L64(T + 0x40) : 0;
        const uint64_t base = T ? L64(T + 0x10) : 0, stride = T ? L64(T + 0x18) : 0;
        const int small = per64 && per64 <= 0xffffffffu;
        const uint32_t per = (uint32_t)per64;
        const int pow2 = small && !(per & (per - 1));
        const int sh = pow2 ? __builtin_ctz(per) : 0;
        for (; idx + 1 < cnt; idx++) {
            const uint8_t *it = items + idx * 40;
            const uint64_t k = rt_ld64(it + 0x18);
            uint64_t at;
            if (!k && lazy)
                continue;
            if (k) {
                uint64_t pg, o;
                const uint64_t j = k - 1;
                if (pow2 && j <= 0xffffffffu) {
                    pg = (uint32_t)j >> sh;
                    o = (uint32_t)j & (per - 1);
                } else if (small && j <= 0xffffffffu) {
                    pg = (uint32_t)j / per;
                    o = (uint32_t)j - (uint32_t)pg * per;
                } else {
                    pg = j / per64;
                    o = j - pg * per64;
                }
                at = L64(pages + pg * 8) + base + stride * o + 8;
            } else {
                const uint64_t key = rt_ld64(it);
                uint64_t h = key ^ (key >> 32);
                h *= C;
                h ^= h >> 32;
                h *= C;
                h ^= h >> 32;
                h &= mask;
                if (tbl)
                    for (uint64_t n = probes;;) {
                        const uint64_t v = L64(tbl + h * 8);
                        if (!v || v == key)
                            break;
                        h = (h + 1) & mask;
                        if (!--n)
                            break;
                    }
                at = vals + h * 16 + 8;
            }
            rt_st64(GP(at), L64(at) - 1);
        }
    }
    rt_st64(GP(P + 0x10), cnt - 1);
}

#ifdef MINA_PROBE  /* (cmake -DMINA_PROBE=ON: runtime/natives_probe.txt) */
/* ---- MINA_ENEMY_STATS=1 (Vita3K-icount.app): EnemyComponent::Update(float) in guest instructions
 * by enemy (the component's vtable) and by the state it runs (its Update: the state machine's state
 * at +0x2c0, vtable +8, at the call), logged every 100 fixed updates. The game's code runs. */
void f_866828_orig(Ctx *c);
typedef struct { uint32_t vt, st, n; uint64_t ins; } EcEnt;
static EcEnt ec_t[512];
static uint32_t ec_fixed0;
static int ec_cmp(const void *a, const void *b)
{
    const EcEnt *x = a, *y = b;
    return x->ins < y->ins ? 1 : x->ins > y->ins ? -1 : 0;
}
void nat__ZN14EnemyComponent6UpdateEf(Ctx *c)
{
    THR_AUDIT(c);
    static int on = -1;
    if (on < 0)
        on = getenv("MINA_ENEMY_STATS") && v3k_icount_on();
    if (!on) {
        f_866828_orig(c);
        return;
    }
    GM_BEGIN;
    const uint64_t O = c->x[0];
    const uint32_t vt = (uint32_t)lp(O), S = (uint32_t)lp(O + 0x2c0);
    const uint32_t st = S ? (uint32_t)lp(lp(S) + 8) : 0;
    const uint64_t i0 = v3k_icount();
    f_866828_orig(c);
    const uint64_t d = v3k_icount() - i0;
    uint32_t h = (vt * 0x9e3779b1u ^ st * 0x85ebca6bu) >> 23;
    while (ec_t[h].n && (ec_t[h].vt != vt || ec_t[h].st != st))
        h = (h + 1) & 511;
    ec_t[h].vt = vt;
    ec_t[h].st = st;
    ec_t[h].n++;
    ec_t[h].ins += d;
    const uint32_t fx = g_fixed_mono - ec_fixed0;
    if (fx >= 100) {
        static EcEnt t[512];
        int n = 0;
        uint64_t all = 0, calls = 0;
        for (int i = 0; i < 512; i++)
            if (ec_t[i].n) {
                t[n++] = ec_t[i];
                all += ec_t[i].ins;
                calls += ec_t[i].n;
            }
        qsort(t, n, sizeof *t, ec_cmp);
        rt_log("[enemy] EnemyComponent::Update: %.1f calls, %.0f instructions a fixed update (%u fixed updates)\n",
               (double)calls / fx, (double)all / fx, fx);
        for (int i = 0; i < n && i < 16; i++)
            rt_log("[enemy]   vtable game %#llx state Update game %#llx: %.2f calls %.0f instr a fixed update (%.0f a call)\n",
                   (unsigned long long)t[i].vt + 0xff000000ull, (unsigned long long)t[i].st + 0xff000000ull,
                   (double)t[i].n / fx, (double)t[i].ins / fx, (double)t[i].ins / t[i].n);
        memset(ec_t, 0, sizeof ec_t);
        ec_fixed0 = g_fixed_mono;
    }
}

/* ---- MINA_PROBE=1 (Vita3K-icount.app): a few of the game's functions passed through with their
 * guest instructions counted: calls, inclusive and own (the probed functions they call taken off),
 * by fixed update, logged every 100 fixed updates. The game's code runs. */
typedef struct { const char *name; uint64_t n, ins, own; } Probe;
enum { PR_MAX = 72 };
static Probe pr_t[PR_MAX];
static uint64_t pr_child;
static int pr_on = -1;
static uint32_t pr_fixed0;
static int pr_cmp(const void *a, const void *b)
{
    const Probe *x = a, *y = b;
    return x->own < y->own ? 1 : x->own > y->own ? -1 : 0;
}
static void pq_report(uint32_t fx);
static void pr_report(void)
{
    const uint32_t fx = g_fixed_mono - pr_fixed0;
    static Probe t[PR_MAX];
    int n = 0;
    for (int i = 0; i < PR_MAX; i++)
        if (pr_t[i].n)
            t[n++] = pr_t[i];
    qsort(t, n, sizeof *t, pr_cmp);
    rt_log("[probe] %u fixed updates (own instructions: the probed calls inside taken off)\n", fx);
    for (int i = 0; i < n; i++)
        rt_log("[probe]   %-44s %8.2f calls, %9.0f instr incl, %9.0f own a fixed update (%.0f / %.0f a call)\n", t[i].name,
               (double)t[i].n / fx, (double)t[i].ins / fx, (double)t[i].own / fx, (double)t[i].ins / t[i].n,
               (double)t[i].own / t[i].n);
    pq_report(fx);
    for (int i = 0; i < PR_MAX; i++)
        pr_t[i].n = pr_t[i].ins = pr_t[i].own = 0;
    pr_fixed0 = g_fixed_mono;
}
/* Overlap (40) and Sweep (41) under MINA_PROBE: each query's inputs hashed (the call's registers,
 * its shapes and the boxes they point at, the segment, the listener's first 32 bytes); a query
 * whose inputs were already seen in the same fixed update is a repeat. By the probed function
 * that asked (the innermost one running): queries, repeats, their instructions. */
static int pr_cur = -1;
typedef struct { uint64_t n, rep, ins, rep_ins; } PqEnt;
static PqEnt pq_t[2][PR_MAX + 1];
static uint64_t pq_seen[512];
static uint32_t pq_seen_n, pq_fixed;
static uint64_t pq_mix(uint64_t h, const void *p, size_t n)
{
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++)
        h = (h ^ b[i]) * 0x100000001b3ull;
    return h;
}
static uint64_t pq_key(Ctx *c, int sweep)
{
    GM_BEGIN;
    uint64_t h = 0xcbf29ce484222325ull ^ (uint64_t)sweep;
    const uint64_t regs[6] = { c->x[0], c->x[1], c->x[2], c->x[3], c->x[4], c->x[5] };
    h = pq_mix(h, regs, sizeof regs);
    if (sweep)
        h = pq_mix(h, &c->x[6], 8);
    else
        for (int i = 0; i < 3; i++)
            h = pq_mix(h, &c->v[i], 4);
    const uint32_t shapes = (uint32_t)c->x[2], n = (uint32_t)c->x[3];
    for (uint32_t i = 0; i < n && i < 8; i++) {
        const uint32_t e = shapes + 40 * i;
        h = pq_mix(h, GP(e), 40);
    }
    if (sweep)
        h = pq_mix(h, GP((uint32_t)c->x[4]), 24);
    const uint32_t lis = (uint32_t)(sweep ? c->x[5] : c->x[4]);
    if (lis)
        h = pq_mix(h, GP(lis), 32);
    return h;
}
static uint64_t pq_loose(Ctx *c, int sweep)
{
    GM_BEGIN;
    uint64_t h = 0x84222325cbf29ce4ull ^ (uint64_t)sweep;
    const uint32_t r[4] = { (uint32_t)c->x[1], (uint32_t)c->x[3], (uint32_t)(sweep ? c->x[6] : c->x[5]), 0 };
    h = pq_mix(h, r, sizeof r);
    if (sweep)
        h = pq_mix(h, GP((uint32_t)c->x[4]), 24);
    else
        for (int i = 0; i < 3; i++)
            h = pq_mix(h, &c->v[i], 4);
    return h;
}
static uint64_t pq_lseen[512];
static uint32_t pq_lseen_n;
static uint64_t pq_lrep[2][PR_MAX + 1];
static void pq_note_loose(int sweep, int par, uint64_t key)
{
    if (pq_fixed != g_fixed_mono)
        pq_lseen_n = 0;
    for (uint32_t i = 0; i < pq_lseen_n; i++)
        if (pq_lseen[i] == key) {
            pq_lrep[sweep][par < 0 ? PR_MAX : par]++;
            return;
        }
    if (pq_lseen_n < 512)
        pq_lseen[pq_lseen_n++] = key;
}
static void pq_note(int sweep, int par, uint64_t key, uint64_t ins)
{
    if (pq_fixed != g_fixed_mono) {
        pq_fixed = g_fixed_mono;
        pq_seen_n = 0;
    }
    int rep = 0;
    for (uint32_t i = 0; i < pq_seen_n; i++)
        if (pq_seen[i] == key) {
            rep = 1;
            break;
        }
    if (!rep && pq_seen_n < 512)
        pq_seen[pq_seen_n++] = key;
    PqEnt *e = &pq_t[sweep][par < 0 ? PR_MAX : par];
    e->n++;
    e->ins += ins;
    if (rep) {
        e->rep++;
        e->rep_ins += ins;
    }
}
static void pq_report(uint32_t fx)
{
    for (int s = 0; s < 2; s++)
        for (int k = 0; k <= PR_MAX; k++) {
            PqEnt *e = &pq_t[s][k];
            if (!e->n)
                continue;
            rt_log("[probe]   %s asked by %-36s %6.2f a fixed update (%.0f instr), repeats %.2f (%.0f instr), same mask/count/position %.2f\n",
                   s ? "Sweep  " : "Overlap", k < PR_MAX && pr_t[k].name ? pr_t[k].name : "(no probe)",
                   (double)e->n / fx, (double)e->ins / fx, (double)e->rep / fx, (double)e->rep_ins / fx,
                   (double)pq_lrep[s][k] / fx);
            memset(e, 0, sizeof *e);
            pq_lrep[s][k] = 0;
        }
}
static inline void pr_run(Ctx *c, int k, const char *name, void (*orig)(Ctx *))
{
    if (pr_on < 0) {
        pr_on = getenv("MINA_PROBE") && v3k_icount_on();
        pr_fixed0 = g_fixed_mono;
    }
    if (!pr_on) {
        orig(c);
        return;
    }
    const uint64_t ch0 = pr_child;
    pr_child = 0;
    const int par = pr_cur;
    const uint64_t key = k == 40 || k == 41 ? pq_key(c, k == 41) : 0;
    if (k == 40 || k == 41)
        pq_note_loose(k == 41, par, pq_loose(c, k == 41));
    pr_cur = k;
    const uint64_t i0 = v3k_icount();
    orig(c);
    const uint64_t d = v3k_icount() - i0;
    pr_cur = par;
    if (k == 40 || k == 41)
        pq_note(k == 41, par, key, d);
    Probe *p = &pr_t[k];
    p->name = name;
    p->n++;
    p->ins += d;
    p->own += d - pr_child;
    pr_child = ch0 + d;
    if (g_fixed_mono - pr_fixed0 >= 100)
        pr_report();
}
void pr_probe(Ctx *c, int k, const char *name, void (*fn)(Ctx *))
{
    pr_run(c, k, name, fn);
}
int pr_live(void)
{
    if (pr_on < 0) {
        pr_on = getenv("MINA_PROBE") && v3k_icount_on();
        pr_fixed0 = g_fixed_mono;
    }
    return pr_on;
}
/* a part of a native counted as a probe of its own (not nested: the probes' own counts unchanged) */
void pr_seg(int k, const char *name, uint64_t d)
{
    Probe *p = &pr_t[k];
    p->name = name;
    p->n++;
    p->ins += d;
    p->own += d;
}
#define PROBE(k, sym, addr, name)                                  \
    void f_##addr##_orig(Ctx *c);                                  \
    void nat_##sym(Ctx *c) { pr_run(c, k, name, f_##addr##_orig); }
PROBE(0, _ZN19CombatTargetTracker9SearchDirEP13SearchDirInfo, 7dff94, "CombatTargetTracker::SearchDir")
PROBE(1, _ZN19CombatTargetTracker10FindTargetEb, 7dd2b0, "CombatTargetTracker::FindTarget")
PROBE(2, _ZN19CombatTargetTracker11FindClosestE6ycVec3, 7ddcb0, "CombatTargetTracker::FindClosest")
PROBE(3, _ZN19CombatTargetTracker14GetDirToTargetERK6ycVec3S2_S2_, 7df590, "CombatTargetTracker::GetDirToTarget")
PROBE(4, _ZN11PhysicsUtil14IsGroundAroundEP16PhysicsComponentRK6ycAABByy6ycVec3S5_RS5_Pjbj22CollisionLayerPriorityybbb, 97b8c4, "PhysicsUtil::IsGroundAround")
PROBE(5, _ZN14EnemyComponent11UpdateStateEv, 8613dc, "EnemyComponent::UpdateState")
PROBE(6, _ZN13GameComponent12UpdateFacingEv, 9aca34, "GameComponent::UpdateFacing")
PROBE(7, _ZN16FurryWalkerEnemy11UpdateStateEv, 506250, "FurryWalkerEnemy::UpdateState")
PROBE(8, _ZN13MandrakeEnemy11UpdateStateEv, 8b4940, "MandrakeEnemy::UpdateState")
PROBE(9, _ZN19CombatTargetTracker16IsTargetInGroundEf, 7dfbec, "CombatTargetTracker::IsTargetInGround")
PROBE(11, _ZN19CombatTargetTracker18IsTargetDetectableEv, 7dd84c, "CombatTargetTracker::IsTargetDetectable")
PROBE(12, _ZN19CombatTargetTracker19GetDistanceToTargetEbRK6ycVec3, 7dda4c, "CombatTargetTracker::GetDistanceToTarget")
PROBE(13, _ZN11PhysicsUtil11IsWallSweepEP16PhysicsComponenty6ycVec3S2_PS2_PfbP6ycAABBP20PhysicsQueryListener, 979c10, "PhysicsUtil::IsWallSweep")
PROBE(14, _ZN6Player16UpdateLocomotionEf, a2bb0c, "Player::UpdateLocomotion")
PROBE(15, _ZN12_GLOBAL__N_116IsGroundInternalERN11PhysicsUtil15IsGroundOptionsE, 97aac8, "IsGroundInternal")
PROBE(16, _ZNK6Player8IsInWallERNS_13IsInWallParamE, a1d404, "Player::IsInWall")
PROBE(17, _ZN6Player18UpdateInteractableEP17InteractComponent, a2f138, "Player::UpdateInteractable")
PROBE(18, _ZN11LongNoseNPC16IsInLongNoseDropEP5World6ycVec3, 333fe8, "LongNoseNPC::IsInLongNoseDrop")
PROBE(19, _ZNK16PhysicsComponent7GetAABBEbj, 96b63c, "PhysicsComponent::GetAABB")
PROBE(20, _ZN10AnimNumber12UpdateDigitsEb, 564c18, "AnimNumber::UpdateDigits")
/* (21, HealthBar::Update: a native of its own now, palset.c) */
PROBE(22, _ZN9PlayerHUD11UpdateMoneyEb, a45e3c, "PlayerHUD::UpdateMoney")
PROBE(23, _ZN9PlayerHUD16UpdateTwoSidearmEb, a467a8, "PlayerHUD::UpdateTwoSidearm")
PROBE(24, _ZN16PlayerHUDLevelUp13UpdateLevelUpEb, 60a160, "PlayerHUDLevelUp::UpdateLevelUp")
PROBE(25, _ZN8HUDTimer10UpdateTimeEv, 2f82d8, "HUDTimer::UpdateTime")
PROBE(26, _ZN13EquipmentSlot15UpdateItemShakeEf, 22da2c, "EquipmentSlot::UpdateItemShake")
PROBE(27, _ZN13EquipmentSlot15UpdateItemCountEb, 22cdf4, "EquipmentSlot::UpdateItemCount")
PROBE(28, _ZN13EquipmentSlot14UpdateItemTypeEb, 22bf74, "EquipmentSlot::UpdateItemType")
PROBE(29, _ZN9PlayerHUD18UpdateEquipmentPosEv, a460dc, "PlayerHUD::UpdateEquipmentPos")
PROBE(30, _ZN15ycTextComponent8SetTextFEPKcz, 1c0f74, "ycTextComponent::SetTextF")
PROBE(31, _ZN18ycTextRenderObject7SetTextEPKcij, 1c6604, "ycTextRenderObject::SetText")
PROBE(32, _ZN9PlayerHUD6UpdateEP20ycUpdateQueueContext, a41cf0, "PlayerHUD::Update")
PROBE(33, _ZN9PlayerHUD12UpdateWeaponEb, a47dac, "PlayerHUD::UpdateWeapon")
PROBE(34, _ZN9PlayerHUD11UpdateBeastEb, a46a8c, "PlayerHUD::UpdateBeast")
PROBE(35, _ZN6Player7CanJumpEb, a1dc44, "Player::CanJump")
PROBE(36, _ZN19CombatTargetTracker6UpdateEP20ycUpdateQueueContext, 7dc9a8, "CombatTargetTracker::Update")
PROBE(42, _ZN6Player15UpdateTowerMoveEv, a2f94c, "Player::UpdateTowerMove")
PROBE(43, _ZN6Player20ProcessBurrowWallHitEv, a3000c, "Player::ProcessBurrowWallHit")
PROBE(44, _ZNK6Player11GetInputDirEbRK6ycVec3, a08c18, "Player::GetInputDir")
PROBE(45, _ZN6Player18UpdateMoveTurnLerpE6ycVec3fffffbf, a1039c, "Player::UpdateMoveTurnLerp")
PROBE(46, _ZN19CombatTargetTracker15IsTargetInRangeERKNS_9AggroInfoEibb, 7dd074, "CombatTargetTracker::IsTargetInRange")
PROBE(47, _ZN19CombatTargetTracker15SetupAggroBoxesEP10SpawnPointPNS_9AggroInfoEPKcPb, 7dcb4c, "CombatTargetTracker::SetupAggroBoxes")
PROBE(48, _ZN9HealthBar12UpdateHealthEv, 2c079c, "HealthBar::UpdateHealth")
#endif
