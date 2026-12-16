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

void mt_access(const void *p, unsigned n, int write)
{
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
    if (kind == 1 && site == 0x99f430u && g_first < 0)
        g_frame++;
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
