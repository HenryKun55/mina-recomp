/* Memory trace of the game thread (built only with -DMINA_MEMTRACE=ON), after BLACK's
 * (black-xberecomp vita/runtime/memtrace.cpp): which parts of a frame read and write which words, to
 * find work that can run on another core without changing anything.
 *
 * MINA_MEMTRACE=<first>,<every>,<last> (first -1: from when ux0:data/mina/memtrace.go appears, last
 * then counted from there): the fixed updates f and f + 1 for f = first, first + every, ...
 * <= last (counted by Game::FixedUpdate's calls) are traced to ux0:data/mina/memtrace.bin, a segment
 * at a time. The segments are the calls of the functions runtime/memtrace.txt lists with kind 0 (the
 * outermost one: a call inside another traced call stays in its segment), and the game's code
 * between them (site 0). Kind 1 functions mark a frame's parts (Game::FixedUpdate, Game::Update): their
 * start ends the segment before.
 *
 * A segment is a MtHead and its pages: in a page (4 KB), word w's bit in r is set when the segment
 * read it before writing it, in w when it wrote it; a write of less than a word counts as a read too.
 * Seen: the recompiled code's loads and stores (recomp.h), the natives' rt_ld / rt_st, the game's
 * memcpy, memmove, memset and bzero (libc.c). Not seen: the natives' own memcpy and pointer accesses,
 * the runtime's C code (objc, libc's string functions, Metal): run with MINA_NO_NATIVES=1
 * (MINA_KEEP_NATIVES=a,b keeps some), so that the recompiled code does the game's work.
 * tools/vita/memtrace.py reads the file. */
#include "recomp.h"
#include "runtime.h"

#ifdef MINA_MEMTRACE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__vita__)
#include <psp2/io/stat.h>
#endif

volatile int mt_on;                 /* tracing now (any thread checks it first) */
/* the traced thread (its TLS register's value: __thread variables were not the thread's own here) */
static volatile uintptr_t mt_tid, g_game_tid;   /* traced now; the game thread (Game::FixedUpdate's) */
static inline uintptr_t tid(void)
{
#if defined(__vita__)
    uintptr_t t;
    __asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(t));
    return t;
#else
    return 1;
#endif
}

typedef struct {
    uint32_t no;
    uint32_t r[32], w[32];
} MtPage;
typedef struct {
    uint32_t magic, frame, site, kind, obj, sp, seq, pages;
} MtHead;

/* the segment's pages by number: open addressing (a segment touches a few thousand pages at most) */
enum { HBITS = 15, HSIZE = 1 << HBITS };
static uint32_t g_hkey[HSIZE], g_hval[HSIZE];   /* page number + 1, index + 1 into g_pool */
static MtPage *g_pool;
static uint32_t g_pool_n, g_pool_cap;
static MtHead g_seg;
static FILE *g_out;
static int g_first = -1, g_every = 100, g_last = -1;
static uint32_t g_frame, g_seq;
static int g_depth;                 /* traced (kind 0) calls open */
static uint32_t g_stack_site[256], g_stack_obj[256];   /* their sites: the rest of a call after an inner one returns is a segment of its site too */
static int g_tracing;               /* the game thread: this frame is traced */
static int g_armed;                 /* MINA_MEMTRACE given */

static MtPage *page_of(uint32_t no)
{
    uint32_t h = (no * 2654435761u) >> (32 - HBITS);
    while (g_hkey[h] && g_hkey[h] != no + 1)
        h = (h + 1) & (HSIZE - 1);
    if (g_hkey[h])
        return &g_pool[g_hval[h] - 1];
    if (g_pool_n >= HSIZE / 2)
        return NULL;                    /* (not seen: the segment is cut short) */
    if (g_pool_n == g_pool_cap) {
        g_pool_cap = g_pool_cap ? g_pool_cap * 2 : 1024;
        MtPage *np = realloc(g_pool, g_pool_cap * sizeof *g_pool);
        if (!np)
            return NULL;
        g_pool = np;
    }
    memset(&g_pool[g_pool_n], 0, sizeof *g_pool);
    g_pool[g_pool_n].no = no;
    g_hkey[h] = no + 1;
    g_hval[h] = ++g_pool_n;
    return &g_pool[g_pool_n - 1];
}

/* The undo log of the verify modes (mt_ulog_begin / mt_ulog_end): every write of the calling
 * thread while it is on, as (address, size, the bytes before) records, so that a call's effects
 * can be taken back and compared with another's (MINA_VERIFY_PHYSUPD, runtime/src/physupd.c). */
static uint8_t *g_ulog;
static size_t g_ulog_n, g_ulog_cap;
static int g_ulog_on, g_ulog_full, g_ulog_saved_on;
static uintptr_t g_ulog_saved_tid;
static void ulog_write(uint32_t a, unsigned n)
{
    const size_t need = g_ulog_n + 8 + n;
    if (need > g_ulog_cap) {
        size_t cap = g_ulog_cap ? g_ulog_cap * 2 : (1u << 20);
        while (cap < need)
            cap *= 2;
        uint8_t *nb = realloc(g_ulog, cap);
        if (!nb) {
            g_ulog_full = 1;
            return;
        }
        g_ulog = nb;
        g_ulog_cap = cap;
    }
    memcpy(g_ulog + g_ulog_n, &a, 4);
    memcpy(g_ulog + g_ulog_n + 4, &n, 4);
    memcpy(g_ulog + g_ulog_n + 8, g_mem + a, n);
    g_ulog_n = need;
}
void mt_ulog_begin(void)
{
    g_ulog_saved_on = mt_on;
    g_ulog_saved_tid = mt_tid;
    g_ulog_n = 0;
    g_ulog_full = 0;
    g_ulog_on = 1;
    mt_tid = tid();
    mt_on = 1;
}
/* the records (address u32, size u32, bytes) in order; NULL when one could not be kept */
const uint8_t *mt_ulog_end(size_t *len)
{
    g_ulog_on = 0;
    mt_on = g_ulog_saved_on;
    mt_tid = g_ulog_saved_tid;
    *len = g_ulog_n;
    return g_ulog_full ? NULL : g_ulog;
}

/* ---- MINA_SLOTWATCH=1 (a MINA_MEMTRACE build, natives off: MINA_NO_NATIVES=1
 * MINA_KEEP_NATIVES=PhysicsManager7Overlap): every write, from any thread, into PhysicsManager's
 * slot pools (the 64-byte slots PhysicsManager::Overlap scans, and the pools' live bitmaps) counted
 * by the host code that made it (the return address into the recompiled function or native that
 * stored) and the slot field (offset in the slot, 0x40 for a bitmap word). The pools are taken from
 * the PhysicsManager each Overlap call is given (sw_pools, from Overlap's native). Logged every 600
 * fixed updates as "[slotwatch]" lines; tools: nm on the ELF maps the addresses. */
static int g_sw_on = -1;
static uint8_t *g_sw_page;          /* guest 4 KB pages holding a pool part: bit per page */
typedef struct { uint32_t a, len, kind; uint8_t *shadow; uint32_t *seen; } SwRange;     /* kind 0: slots, 1: bitmap */
static SwRange g_sw_r[256];
static int g_sw_n;
static uint32_t g_sw_T;
enum { SWH = 4096 };
static uint32_t g_sw_key_ra[SWH], g_sw_key_f[SWH], g_sw_cnt[SWH];
static uint32_t g_sw_lost, g_sw_writes, g_sw_frames;
/* the check that nothing writes unseen (a native's own stores): at each Overlap call, every word of
 * the pools compared with its copy from the call before; a word that changed with no store seen
 * into it in between is counted by field ("unseen"). The copies are made again when the pools
 * change (that call not compared). */
static uint64_t g_sw_cmp, g_sw_changed, g_sw_unseen;
static uint32_t g_sw_unseen_f[0x41];
static volatile int g_sw_lock;
static void sw_mark(uint32_t a, uint32_t len, uint32_t kind)
{
    if (g_sw_n >= 256 || !len)
        return;
    uint8_t *sh = malloc(len);
    uint32_t *sn = calloc((len / 4 + 31) / 32, 4);
    if (!sh || !sn) {
        free(sh);
        free(sn);
        return;
    }
    memcpy(sh, g_mem + a, len);
    g_sw_r[g_sw_n++] = (SwRange){ a, len, kind, sh, sn };
    for (uint32_t pg = a >> 12; pg <= (a + len - 1) >> 12; pg++)
        g_sw_page[pg >> 3] |= 1u << (pg & 7);
}
static inline uint64_t swl64(uint32_t a) { uint64_t v; memcpy(&v, g_mem + a, 8); return v; }
static inline uint32_t swl32(uint32_t a) { uint32_t v; memcpy(&v, g_mem + a, 4); return v; }
/* the pools of PhysicsManager T, as Overlap walks them (12 buckets of pools; nw words of 64 slots) */
void sw_pools(uint64_t T)
{
    if (g_sw_on < 0) {
        const char *e = getenv("MINA_SLOTWATCH");
        g_sw_on = e && *e == '1';
        if (g_sw_on) {
            g_sw_page = calloc(1, 1u << 17);
            g_sw_on = g_sw_page != NULL;
            rt_log("[slotwatch] %s\n", g_sw_on ? "on" : "off (no memory)");
            if (g_sw_on)
                mt_on = 1;
        }
    }
    if (!g_sw_on)
        return;
    while (__atomic_exchange_n(&g_sw_lock, 1, __ATOMIC_ACQUIRE))
        ;
    /* the pools as they are now: the same ranges as before? */
    SwRange now[256];
    int nn = 0;
    const uint32_t nw = swl32((uint32_t)T + 0x2e4);
    for (uint32_t b = 0; b < 12; b++) {
        const uint32_t bk = (uint32_t)T + b * 32;
        const uint64_t cnt = swl64(bk + 0x168);
        const uint32_t arr = (uint32_t)swl64(bk + 0x160);
        for (uint64_t i = 0; i < cnt && i < 64 && nn < 254; i++) {
            const uint32_t pool = (uint32_t)swl64(arr + (uint32_t)i * 8);
            now[nn++] = (SwRange){ (uint32_t)swl64(pool + 0x20), nw * 0x1000, 0, NULL, NULL };
            now[nn++] = (SwRange){ (uint32_t)swl64(pool), nw * 8, 1, NULL, NULL };
        }
    }
    int same = (uint32_t)T == g_sw_T && nn == g_sw_n;
    for (int i = 0; same && i < nn; i++)
        same = now[i].a == g_sw_r[i].a && now[i].len == g_sw_r[i].len;
    if (same) {
        g_sw_cmp++;
        for (int i = 0; i < g_sw_n; i++) {
            SwRange *r = &g_sw_r[i];
            const uint8_t *m = g_mem + r->a;
            for (uint32_t w = 0; w < r->len / 4; w++) {
                uint32_t x, y;
                memcpy(&x, m + 4 * w, 4);
                memcpy(&y, r->shadow + 4 * w, 4);
                if (x == y)
                    continue;
                g_sw_changed++;
                if (!(r->seen[w >> 5] & (1u << (w & 31)))) {
                    g_sw_unseen++;
                    g_sw_unseen_f[r->kind ? 0x40 : ((4 * w) & 63)]++;
                }
                memcpy(r->shadow + 4 * w, &x, 4);
            }
            memset(r->seen, 0, ((r->len / 4 + 31) / 32) * 4);
        }
        __atomic_store_n(&g_sw_lock, 0, __ATOMIC_RELEASE);
        return;
    }
    for (int i = 0; i < g_sw_n; i++) {
        free(g_sw_r[i].shadow);
        free(g_sw_r[i].seen);
    }
    g_sw_T = (uint32_t)T;
    memset(g_sw_page, 0, 1u << 17);
    g_sw_n = 0;
    for (uint32_t b = 0; b < 12; b++) {
        const uint32_t bk = (uint32_t)T + b * 32;
        const uint64_t cnt = swl64(bk + 0x168);
        const uint32_t arr = (uint32_t)swl64(bk + 0x160);
        for (uint64_t i = 0; i < cnt && i < 64 && g_sw_n < 254; i++) {
            const uint32_t pool = (uint32_t)swl64(arr + (uint32_t)i * 8);
            sw_mark((uint32_t)swl64(pool + 0x20), nw * 0x1000, 0);
            sw_mark((uint32_t)swl64(pool), nw * 8, 1);
        }
    }
    __atomic_store_n(&g_sw_lock, 0, __ATOMIC_RELEASE);
}
static void sw_report(void)
{
    rt_log("[slotwatch] %u fixed updates: %u writes into the pools (%u not counted: table full)\n", g_sw_frames,
           g_sw_writes, g_sw_lost);
    rt_log("[slotwatch] unseen: %llu Overlap calls compared, %llu words changed, %llu with no store seen\n",
           (unsigned long long)g_sw_cmp, (unsigned long long)g_sw_changed, (unsigned long long)g_sw_unseen);
    for (int f = 0; f <= 0x40; f += 4)
        if (g_sw_unseen_f[f])
            rt_log("[slotwatch]   unseen field %02x: %u\n", f, g_sw_unseen_f[f]);
    for (int i = 0; i < SWH; i++)
        if (g_sw_cnt[i])
            rt_log("[slotwatch]   %08x field %02x: %u\n", g_sw_key_ra[i], g_sw_key_f[i], g_sw_cnt[i]);
}
static void sw_access(uint32_t a, unsigned n, uint32_t ra)
{
    if (!(g_sw_page[a >> 15] & (1u << ((a >> 12) & 7))) &&
        !(g_sw_page[(a + n - 1) >> 15] & (1u << (((a + n - 1) >> 12) & 7))))
        return;
    while (__atomic_exchange_n(&g_sw_lock, 1, __ATOMIC_ACQUIRE))
        ;
    for (int i = 0; i < g_sw_n; i++) {
        const SwRange *r = &g_sw_r[i];
        if (a + n <= r->a || a >= r->a + r->len)
            continue;
        for (uint32_t b = (a < r->a ? r->a : a) & ~3u; b < a + n && b < r->a + r->len; b += 4)
            r->seen[(b - r->a) >> 7] |= 1u << (((b - r->a) >> 2) & 31);
        /* each field touched: by slot offset (the first byte's, and the last's if another) */
        for (uint32_t b = a < r->a ? r->a : a; b < a + n && b < r->a + r->len; b += 4) {
            const uint32_t f = r->kind ? 0x40 : ((b - r->a) & 63) & ~3u;
            uint32_t h = (ra * 2654435761u ^ f * 40503u) & (SWH - 1), k = 0;
            while (g_sw_cnt[h] && (g_sw_key_ra[h] != ra || g_sw_key_f[h] != f) && k++ < SWH)
                h = (h + 1) & (SWH - 1);
            if (k >= SWH) {
                g_sw_lost++;
                continue;
            }
            g_sw_key_ra[h] = ra;
            g_sw_key_f[h] = f;
            g_sw_cnt[h]++;
        }
        g_sw_writes++;
        break;
    }
    __atomic_store_n(&g_sw_lock, 0, __ATOMIC_RELEASE);
}
void sw_frame(void)
{
    if (g_sw_on > 0 && ++g_sw_frames % 600 == 0)
        sw_report();
}

void mt_access(const void *p, unsigned n, int write)
{
    if (g_sw_on > 0) {
        if (write && n)
            sw_access((uint32_t)((const uint8_t *)p - g_mem), n, (uint32_t)(uintptr_t)__builtin_return_address(0));
        if (!g_armed)
            return;
    }
    if (!n || tid() != mt_tid)
        return;
    if (g_ulog_on) {
        if (write)
            ulog_write((uint32_t)((const uint8_t *)p - g_mem), n);
        return;
    }
    const uint32_t a = (uint32_t)((const uint8_t *)p - g_mem);
    const int partial = write && ((a & 3) || (n & 3));
    for (uint32_t wd = a >> 2, end = (a + n - 1) >> 2; wd <= end; wd++) {
        MtPage *pg = page_of(wd >> 10);
        if (!pg)
            return;
        const uint32_t i = (wd >> 5) & 31, bit = 1u << (wd & 31);
        if (write) {
            if (partial && !(pg->w[i] & bit))
                pg->r[i] |= bit;
            pg->w[i] |= bit;
        } else if (!(pg->w[i] & bit)) {
            pg->r[i] |= bit;
        }
    }
}

static void flush(void)
{
    if (!g_out)
        return;
    g_seg.pages = g_pool_n;
    if (g_pool_n || g_seg.site) {
        fwrite(&g_seg, sizeof g_seg, 1, g_out);
        if (g_pool_n)
            fwrite(g_pool, sizeof *g_pool, g_pool_n, g_out);
    }
    if (g_pool_n)
        memset(g_hkey, 0, sizeof g_hkey);
    g_pool_n = 0;
}

static void start(uint32_t site, int kind, uint64_t obj, uint64_t sp)
{
    g_seg = (MtHead){ 0x4d54524d, g_frame, site, (uint32_t)kind, (uint32_t)obj, (uint32_t)sp, g_seq++, 0 };
}

static int traced(uint32_t f)
{
    if (g_first < 0 || f < (uint32_t)g_first || (g_last >= 0 && f > (uint32_t)g_last + 1))
        return 0;
    const uint32_t k = (f - (uint32_t)g_first) % (uint32_t)(g_every > 0 ? g_every : 1);
    return k == 0 || k == 1;
}

void mt_enter(uint32_t site, int kind, uint64_t obj, uint64_t sp)
{
    static int init;
    if (!init) {
        init = 1;
        const char *v = getenv("MINA_MEMTRACE");
        if (v)
            sscanf(v, "%d,%d,%d", &g_first, &g_every, &g_last);
        g_armed = v != NULL;
        rt_log("[memtrace] fixed updates from %d, every %d, to %d\n", g_first, g_every, g_last);
    }
    if (kind == 1 && site == 0x99f430u && g_armed && g_first < 0 && !(g_frame & 31)) {
        /* first -1: from the fixed update after ux0:data/mina/memtrace.go appears (first, last
         * then counted from there) */
#if defined(__vita__)
        SceIoStat st;
        if (sceIoGetstat("ux0:data/mina/memtrace.go", &st) >= 0) {
            g_first = (int)g_frame + 2;
            g_last = g_last < 0 ? -1 : g_first + g_last;
            rt_log("[memtrace] go: from fixed update %d to %d\n", g_first, g_last);
        }
#endif
    }
    if (kind == 1 && site == 0x99f430u && g_first < 0) {
        g_frame++;
        sw_frame();
    }
    if (g_first < 0)
        return;
    if (kind == 1) {
        g_game_tid = tid();
        if (site == 0x99f430u)        /* (Game::FixedUpdate: the frame's number) */
            g_frame++;
        const int t = traced(g_frame);
        if (t && !g_out) {
            g_out = fopen("ux0:data/mina/memtrace.bin", "wb");
            rt_log("[memtrace] tracing to ux0:data/mina/memtrace.bin: %s\n", g_out ? "open" : "FAILED");
        }
        if (g_tracing || t) {
            flush();
            start(site, 1, obj, sp);
        }
        g_tracing = t && g_out;
        mt_tid = g_tracing ? tid() : 0;
        mt_on = g_tracing;
        if (!t && g_out && g_last >= 0 && g_frame > (uint32_t)g_last + 1) {
            fclose(g_out);
            g_out = NULL;
            rt_log("[memtrace] done at fixed update %u\n", g_frame);
        }
        return;
    }
    if (tid() != g_game_tid)
        return;
    if (g_depth < 256) {
        g_stack_site[g_depth] = site;
        g_stack_obj[g_depth] = (uint32_t)obj;
    }
    g_depth++;
    if (g_tracing) {
        flush();
        start(site, 0, obj, sp);
    }
}

void mt_leave(int kind)
{
    if (kind == 1 || g_first < 0)
        return;
    if (tid() != g_game_tid)
        return;
    if (g_depth > 0)
        g_depth--;
    if (g_tracing) {
        flush();
        /* the caller's rest: kind 2, its site (0 outside any traced call) */
        const int d = g_depth - 1;
        start(d >= 0 && d < 256 ? g_stack_site[d] : 0, 2, d >= 0 && d < 256 ? g_stack_obj[d] : 0, 0);
    }
}
#endif
