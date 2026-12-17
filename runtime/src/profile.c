/*
 * Sampling profiler for builds made with -DMINA_PROFILE=ON (gen.py --profile):
 * every recompiled function keeps its index in its thread's Ctx.cur_fn while
 * it runs. With MINA_PROFILE=1 at run time, a thread looks at every guest
 * thread's cur_fn each millisecond and counts it; every 5 s the log gets, per
 * busy thread, the functions it was found in most (their own time, natives
 * included: a native runs under the function it replaces).
 * Unlike timing calls, it costs the measured code two stores per call, so the
 * shares hold on the device too.
 */
#include "runtime.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#if defined(__vita__)
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>
#endif

#if defined(MINA_PROFILE)

int rt_all_ctx(Ctx ***out);
void rt_log_flush(void);

#define SLOTS 16             /* threads profiled: the first ones seen working */
#define MAXT 128
#define PERIOD_US 1000
#define REPORT_US 5000000
#define TOP 25

static uint16_t *counts;     /* [SLOTS][g_guest_func_count] */
static uint32_t totals[SLOTS];
static int slot_of[MAXT];    /* thread (index in rt_all_ctx) -> slot + 1 (0: none yet) */
static int slot_thread[SLOTS], nslots;
static uint32_t last_fn[MAXT], changes[MAXT];

static void report(void)
{
    Ctx **ctx;
    rt_all_ctx(&ctx);
    for (int s = 0; s < nslots; s++) {
        if (totals[s] < 200)
            continue;
        uint16_t *cnt = counts + (size_t)s * g_guest_func_count;
        rt_log("[prof] thread %u: %u samples\n", ctx[slot_thread[s]]->thread_id, totals[s]);
        for (int k = 0; k < TOP; k++) {
            uint32_t best = 0;
            for (uint32_t f = 1; f < g_guest_func_count; f++)
                if (cnt[f] > cnt[best])
                    best = f;
            if (!cnt[best])
                break;
            rt_log("[prof]   %5.1f%%  %s\n", 100.0 * cnt[best] / totals[s], g_guest_func_names[best]);
            cnt[best] = 0;
        }
        memset(cnt, 0, g_guest_func_count * sizeof *cnt);
        totals[s] = 0;
    }
    rt_log_flush();
}

/* The game thread's samples of the last ~second (time, function), for the
 * [spike] lines: where a long game update spent its time */
uint32_t g_game_tid;
#define SPK_RING 1024
static struct { uint64_t t; uint32_t fn; } spk_ring[SPK_RING];
static volatile uint32_t spk_head;
static uint64_t spk_now(void)
{
#if defined(__vita__)
    return sceKernelGetProcessTimeWide();
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
#endif
}
void rt_profile_spike(uint64_t t0, uint64_t t1)
{
    if (!counts)
        return;
    uint32_t fn[16], n[16], k = 0, total = 0;
    const uint32_t head = spk_head;
    for (uint32_t i = 0; i < SPK_RING && i < head; i++) {
        const uint32_t j = (head - 1 - i) % SPK_RING;
        if (spk_ring[j].t < t0)
            break;
        if (spk_ring[j].t > t1)
            continue;
        total++;
        uint32_t m = 0;
        while (m < k && fn[m] != spk_ring[j].fn)
            m++;
        if (m == k && k < 16) {
            fn[k] = spk_ring[j].fn;
            n[k++] = 0;
        }
        if (m < k)
            n[m]++;
    }
    char b[1024];
    int len = 0;
    for (int r = 0; r < 6 && total; r++) {
        uint32_t best = 0;
        for (uint32_t m = 1; m < k; m++)
            if (n[m] > n[best])
                best = m;
        if (!n[best])
            break;
        len += snprintf(b + len, sizeof b - (size_t)len, " %u%% %s", 100 * n[best] / total,
                        fn[best] < g_guest_func_count ? g_guest_func_names[fn[best]] : "?");
        n[best] = 0;
        if (len > 900)
            break;
    }
    rt_log("[spike]   in (%u samples):%s\n", total, total ? b : " -");
}

static void sample_loop(void)
{
    uint32_t since = 0;
    for (;;) {
#if defined(__vita__)
        sceKernelDelayThread(PERIOD_US);
#else
        usleep(PERIOD_US);
#endif
        Ctx **ctx;
        int n = rt_all_ctx(&ctx);
        const uint64_t now = spk_now();
        for (int t = 0; t < n && t < MAXT; t++) {
            const uint32_t f = __atomic_load_n(&ctx[t]->cur_fn, __ATOMIC_RELAXED);
            if (g_game_tid && ctx[t]->thread_id == g_game_tid) {
                const uint32_t h = spk_head;
                spk_ring[h % SPK_RING].t = now;
                spk_ring[h % SPK_RING].fn = f;
                spk_head = h + 1;
            }
            if (f != last_fn[t]) {           /* working: what it runs changes */
                last_fn[t] = f;
                if (++changes[t] == 50 && !slot_of[t] && nslots < SLOTS) {
                    slot_thread[nslots] = t;
                    slot_of[t] = ++nslots;
                }
            }
            const int s = slot_of[t] - 1;
            if (s >= 0 && f < g_guest_func_count) {
                uint16_t *c = &counts[(size_t)s * g_guest_func_count + f];
                if (*c < 0xffff)
                    (*c)++;
                totals[s]++;
            }
        }
        since += PERIOD_US;
        if (since >= REPORT_US) {
            since = 0;
            report();
        }
    }
}
#if defined(__vita__)
/* a kernel thread of the lowest priority: the Vita does not share a core
 * between threads of one priority, so it must never stand in the game's way */
static int sampler_entry(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    sample_loop();
    return 0;
}
#else
static void *sampler(void *arg)
{
    (void)arg;
    sample_loop();
    return NULL;
}
#endif

void rt_profile_start(void)
{
    if (!getenv("MINA_PROFILE"))
        return;
    counts = calloc((size_t)SLOTS * g_guest_func_count, sizeof *counts);
    if (!counts)
        return;
#if defined(__vita__)
    SceUID t = sceKernelCreateThread("mina_profiler", sampler_entry, 191, 0x10000, 0, SCE_KERNEL_CPU_MASK_USER_ALL, NULL);
    if (t >= 0)
        sceKernelStartThread(t, 0, NULL);
#else
    pthread_t t;
    pthread_create(&t, NULL, sampler, NULL);
#endif
    rt_log("[prof] sampling every %d us, reports every %d s\n", PERIOD_US, REPORT_US / 1000000);
}

/* ---- the call profile of one native's window (MINA_CP=<spawn type>, the icount Vita3K) ----------
 * While g_cp_ctx is a thread's Ctx, every recompiled function that thread runs goes through
 * cp_call (gen.py --profile): its guest instructions with its callees (incl) and without them
 * (self: its own code, and the natives and imports it calls). A window (cp_window: here, the spawn
 * manager's SpawnPoint::Spawn of one spawn type) runs with it on or off by turns: the off turns give
 * the window's true cost, the difference the counting's own (the reads of the counter and the
 * bookkeeping, billed to the caller's self). Logged every 32 windows on (MINA_CP_WINDOWS). */
Ctx *volatile g_cp_ctx;
/* the turn a window takes, when its caller gives it (cp_cb_call: by fixed update, a callback called
 * more than once in one being heavy in one call only); -1: by turns of windows */
int g_cp_arm = -1;
static uint64_t *cp_self, *cp_incl;
static uint32_t *cp_n;
static uint64_t cp_child;
static uint64_t cp_win_ic[2], cp_win_n[2], cp_calls;
/* the windows by their instructions (both turns; the counted ones less the counting): 2^k .. 2^(k+1) */
static uint32_t cp_hist[32];
static uint64_t cp_hist_ic[32];
void cp_call(Ctx *c, uint32_t k, void (*fn)(Ctx *))
{
    const uint64_t ch0 = cp_child;
    cp_child = 0;
    const uint64_t i0 = v3k_icount();
    fn(c);
    const uint64_t d = v3k_icount() - i0;
    cp_incl[k] += d;
    cp_self[k] += d - cp_child;
    cp_n[k]++;
    cp_calls++;
    cp_child = ch0 + d;
}
static void cp_report(const char *what)
{
    const double w = (double)cp_win_n[1];
    rt_log("[cp] %s: %llu windows counted, %.0f instructions each; %llu not counted, %.0f each "
           "(the counting: %.1f instructions a call, %.1f calls a window)\n", what,
           (unsigned long long)cp_win_n[1], cp_win_ic[1] / w, (unsigned long long)cp_win_n[0],
           cp_win_n[0] ? (double)cp_win_ic[0] / cp_win_n[0] : 0.0,
           cp_win_n[0] && cp_calls ? (cp_win_ic[1] / w - (double)cp_win_ic[0] / cp_win_n[0]) / (cp_calls / w) : 0.0,
           cp_calls / w);
    static int rows = 0;
    if (!rows) {
        const char *e = getenv("MINA_CP_ROWS");     /* (rows of each list: 40 by self, 25 by incl) */
        rows = e && atoi(e) > 0 ? atoi(e) : 40;
    }
    for (int r = 0; r < rows; r++) {
        uint32_t best = 0;
        for (uint32_t f = 1; f < g_guest_func_count; f++)
            if (cp_self[f] > cp_self[best])
                best = f;
        if (!cp_self[best])
            break;
        rt_log("[cp]   self %8.0f  incl %8.0f  calls %6.2f  %s\n", cp_self[best] / w, cp_incl[best] / w,
               cp_n[best] / w, g_guest_func_names[best]);
        cp_self[best] = 0;
    }
    /* the biggest by incl too (the subtrees) */
    for (int r = 0; r < (rows == 40 ? 25 : rows); r++) {
        uint32_t best = 0;
        for (uint32_t f = 1; f < g_guest_func_count; f++)
            if (cp_incl[f] > cp_incl[best])
                best = f;
        if (!cp_incl[best])
            break;
        rt_log("[cp]   incl %8.0f  calls %6.2f  %s\n", cp_incl[best] / w, cp_n[best] / w, g_guest_func_names[best]);
        cp_incl[best] = 0;
    }
    memset(cp_self, 0, g_guest_func_count * sizeof *cp_self);
    memset(cp_incl, 0, g_guest_func_count * sizeof *cp_incl);
    memset(cp_n, 0, g_guest_func_count * sizeof *cp_n);
    {
        char b[600];
        int n = 0;
        for (int k = 0; k < 32; k++)
            if (cp_hist[k])
                n += snprintf(b + n, sizeof b - (size_t)n, " 2^%d: %u (mean %.0f);", k, cp_hist[k],
                              (double)cp_hist_ic[k] / cp_hist[k]);
        rt_log("[cp]   windows by instructions (uncounted ones):%s\n", b);
        memset(cp_hist, 0, sizeof cp_hist);
        memset(cp_hist_ic, 0, sizeof cp_hist_ic);
    }
    cp_win_ic[0] = cp_win_ic[1] = cp_win_n[0] = cp_win_n[1] = cp_calls = 0;
}
/* fn(c) as a window when on (MINA_CP set and the icount Vita3K): returns 0 when off (not run) */
int cp_window(Ctx *c, const char *what, void (*fn)(Ctx *))
{
    static int on = -1, turn;
    if (on < 0) {
        on = (getenv("MINA_CP") || getenv("MINA_CP_CB")) && v3k_icount_on();
        if (on) {
            cp_self = calloc(g_guest_func_count, sizeof *cp_self);
            cp_incl = calloc(g_guest_func_count, sizeof *cp_incl);
            cp_n = calloc(g_guest_func_count, sizeof *cp_n);
            on = cp_self && cp_incl && cp_n;
            rt_log("[cp] call profile %s\n", on ? "on" : "off (no memory)");
        }
    }
    if (!on)
        return 0;
    const int arm = g_cp_arm >= 0 ? g_cp_arm : (turn ^= 1);
    if (arm)
        g_cp_ctx = c;
    const uint64_t i0 = v3k_icount();
    fn(c);
    const uint64_t d = v3k_icount() - i0;
    g_cp_ctx = NULL;
    cp_win_ic[arm] += d;
    if (!arm) {
        const int k = d ? 63 - __builtin_clzll(d) : 0;
        cp_hist[k < 32 ? k : 31]++;
        cp_hist_ic[k < 32 ? k : 31] += d;
    }
    cp_win_n[arm]++;
    static uint64_t per = 0;
    if (!per) {
        const char *e = getenv("MINA_CP_WINDOWS");
        per = e ? strtoull(e, NULL, 0) : 32;
        if (!per)
            per = 32;
    }
    if (cp_win_n[1] >= per)
        cp_report(what);
    return 1;
}

#else
void rt_profile_start(void) {}
uint32_t g_game_tid;
void rt_profile_spike(uint64_t t0, uint64_t t1) { (void)t0; (void)t1; }
#endif
