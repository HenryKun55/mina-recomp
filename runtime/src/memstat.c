/* Who calls memcpy, memmove and memset (built only with -DMINA_MEMSTAT=ON: the link wraps them):
 * per return address, the calls, the bytes and the sizes; every 1 << 20 calls the biggest callers
 * logged ("[memstat]") and the counts cleared. The addresses are the ELF's (addr2line). */
#ifdef MINA_MEMSTAT
#include "runtime.h"
#include <stddef.h>
#include <stdint.h>

void *__real_memcpy(void *d, const void *s, size_t n);
void *__real_memmove(void *d, const void *s, size_t n);
void *__real_memset(void *d, int v, size_t n);

enum { MS_N = 2048 };
typedef struct { uint32_t ra, kind, tls, calls, small, mid, big; uint64_t bytes; uint32_t mn, mx; } MsEnt;
static MsEnt ms[MS_N];
static volatile int ms_busy;
static uint32_t ms_calls;
static const char *const ms_kind[3] = { "memcpy", "memmove", "memset" };

static void ms_dump(void)
{
    /* the 30 biggest by an estimate of time: 12 cycles a call and a byte every 4 cycles... in
     * Vita3K's count: ~10 instructions a call, a word of 4 bytes an instruction or so */
    static uint8_t taken[MS_N];
    __real_memset(taken, 0, sizeof taken);
    uint64_t all = 0;
    for (int i = 0; i < MS_N; i++)
        if (ms[i].calls)
            all += ms[i].calls * 10ull + ms[i].bytes / 4;
    rt_log("[memstat] %u calls; by cost (calls*10 + bytes/4), all %llu:\n", ms_calls, (unsigned long long)all);
    for (int k = 0; k < 60; k++) {
        int best = -1;
        uint64_t bc = 0;
        for (int i = 0; i < MS_N; i++) {
            if (!ms[i].calls || taken[i])
                continue;
            const uint64_t cost = ms[i].calls * 10ull + ms[i].bytes / 4;
            if (cost > bc) {
                bc = cost;
                best = i;
            }
        }
        if (best < 0)
            break;
        taken[best] = 1;
        const MsEnt *e = &ms[best];
        rt_log("[memstat]   %5.1f%% thread %#x %s from %#x: %u calls, %llu bytes (%u..%u; <=16 %u, <=128 %u, more %u)\n",
               all ? 100.0 * bc / all : 0.0, e->tls, ms_kind[e->kind], e->ra, e->calls, (unsigned long long)e->bytes, e->mn,
               e->mx, e->small, e->mid, e->big);
    }
    __real_memset(ms, 0, sizeof ms);
    ms_calls = 0;
}
static inline uint32_t ms_thread(void)
{
#if defined(__arm__)
    uint32_t v;
    __asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(v));    /* TPIDRURO: the thread's */
    return v;
#else
    return 0;
#endif
}
static inline void ms_note(uint32_t ra, uint32_t kind, size_t n)
{
    /* (a call of its own inside: rt_log's; other threads go on: the table's counts are
     * approximate when two update the same entry at once) */
    const uint32_t tls = ms_thread();
    if (ms_busy == (int)(tls | 1))
        return;
    ms_busy = (int)(tls | 1);
    uint32_t h = ((ra >> 1) * 2654435761u + kind + tls * 40503u) & (MS_N - 1);
    for (int p = 0; p < MS_N; p++, h = (h + 1) & (MS_N - 1)) {
        MsEnt *e = &ms[h];
        if (e->calls && (e->ra != ra || e->kind != kind || e->tls != tls))
            continue;
        if (!e->calls) {
            e->ra = ra;
            e->kind = kind;
            e->tls = tls;
            e->mn = (uint32_t)n;
        }
        e->calls++;
        e->bytes += n;
        if (n < e->mn)
            e->mn = (uint32_t)n;
        if (n > e->mx)
            e->mx = (uint32_t)n;
        if (n <= 16)
            e->small++;
        else if (n <= 128)
            e->mid++;
        else
            e->big++;
        break;
    }
    if (++ms_calls == 1u << 20)
        ms_dump();
    ms_busy = 0;
}
void *__wrap_memcpy(void *d, const void *s, size_t n)
{
    ms_note((uint32_t)(uintptr_t)__builtin_return_address(0), 0, n);
    return __real_memcpy(d, s, n);
}
void *__wrap_memmove(void *d, const void *s, size_t n)
{
    ms_note((uint32_t)(uintptr_t)__builtin_return_address(0), 1, n);
    return __real_memmove(d, s, n);
}
void *__wrap_memset(void *d, int v, size_t n)
{
    ms_note((uint32_t)(uintptr_t)__builtin_return_address(0), 2, n);
    return __real_memset(d, v, n);
}
#endif
