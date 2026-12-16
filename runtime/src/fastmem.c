/*
 * memcpy, memmove and memset for the Vita build. The vitasdk newlib's are a
 * branch to SceLibKernel's sceClib* (an import: in Vita3K each call is an HLE
 * call, ~10 us, and the renderer copies a uniform block per draw), so these
 * replace them: the linker takes ours and leaves newlib's members out.
 * NEON, unaligned loads and stores (Cortex-A9, normal memory).
 */
#ifdef __vita__
#include <arm_neon.h>
#include <stddef.h>
#include <stdint.h>

/* no loop here is turned back into a call to memcpy/memset */
#define FASTMEM __attribute__((optimize("no-tree-loop-distribute-patterns"), used))

typedef uint32_t u32u __attribute__((aligned(1), may_alias));
typedef uint16_t u16u __attribute__((aligned(1), may_alias));

static inline __attribute__((always_inline)) void copy_fwd(uint8_t *d, const uint8_t *s, size_t n)
{
    /* 64 bytes: loaded whole, then stored (4 instructions: GCC made 15 of the intrinsics) */
    while (n >= 64) {
        __asm__ volatile("vld1.8 {d16-d19}, [%0]!\n\t"
                         "vld1.8 {d20-d23}, [%0]!\n\t"
                         "vst1.8 {d16-d19}, [%1]!\n\t"
                         "vst1.8 {d20-d23}, [%1]!"
                         : "+r"(s), "+r"(d)
                         :
                         : "d16", "d17", "d18", "d19", "d20", "d21", "d22", "d23", "memory");
        n -= 64;
    }
    while (n >= 16) {
        vst1q_u8(d, vld1q_u8(s));
        s += 16; d += 16; n -= 16;
    }
    if (n >= 8) {
        vst1_u8(d, vld1_u8(s));
        s += 8; d += 8; n -= 8;
    }
    if (n >= 4) {
        *(u32u *)d = *(const u32u *)s;
        s += 4; d += 4; n -= 4;
    }
    if (n >= 2) {
        *(u16u *)d = *(const u16u *)s;
        s += 2; d += 2; n -= 2;
    }
    if (n)
        *d = *s;
}

#ifdef MINA_FASTMEM_AB
static inline __attribute__((always_inline)) void copy_fwd_old(uint8_t *d, const uint8_t *s, size_t n)
{
    while (n >= 64) {
        uint8x16_t a = vld1q_u8(s), b = vld1q_u8(s + 16), c = vld1q_u8(s + 32), e = vld1q_u8(s + 48);
        vst1q_u8(d, a); vst1q_u8(d + 16, b); vst1q_u8(d + 32, c); vst1q_u8(d + 48, e);
        s += 64; d += 64; n -= 64;
    }
    while (n >= 16) {
        vst1q_u8(d, vld1q_u8(s));
        s += 16; d += 16; n -= 16;
    }
    if (n >= 8) {
        vst1_u8(d, vld1_u8(s));
        s += 8; d += 8; n -= 8;
    }
    if (n >= 4) {
        *(u32u *)d = *(const u32u *)s;
        s += 4; d += 4; n -= 4;
    }
    if (n >= 2) {
        *(u16u *)d = *(const u16u *)s;
        s += 2; d += 2; n -= 2;
    }
    if (n)
        *d = *s;
}

/* memcpy is memmove: the game's code comes from macOS, where memcpy copies
 * overlapping ranges right (and the game relies on it) */
static FASTMEM __attribute__((noinline)) void *memmove_old(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    /* forward is safe below the source (each block is loaded before stored) */
    if (d <= s || d >= s + n) {
        copy_fwd_old(d, s, n);
        return dst;
    }
    d += n; s += n;
    while (n >= 16) {
        s -= 16; d -= 16; n -= 16;
        vst1q_u8(d, vld1q_u8(s));
    }
    while (n) {
        *--d = *--s;
        n--;
    }
    return dst;
}

static FASTMEM __attribute__((noinline)) void *memcpy_old(void *dst, const void *src, size_t n)
{
    const uint8_t *d = (const uint8_t *)dst, *s = (const uint8_t *)src;
    if (d <= s || d >= s + n) {
        copy_fwd_old((uint8_t *)dst, s, n);
        return dst;
    }
    return memmove_old(dst, src, n);
}

static FASTMEM __attribute__((noinline)) int memcmp_old(const void *a, const void *b, size_t n)
{
    const uint8_t *p = (const uint8_t *)a, *q = (const uint8_t *)b;
    while (n >= 4 && *(const u32u *)p == *(const u32u *)q) {
        p += 4; q += 4; n -= 4;
    }
    for (; n; n--, p++, q++)
        if (*p != *q)
            return *p - *q;
    return 0;
}

static FASTMEM __attribute__((noinline)) void *memset_old(void *dst, int c, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8x16_t v = vdupq_n_u8((uint8_t)c);
    while (n >= 64) {
        vst1q_u8(d, v); vst1q_u8(d + 16, v); vst1q_u8(d + 32, v); vst1q_u8(d + 48, v);
        d += 64; n -= 64;
    }
    while (n >= 16) {
        vst1q_u8(d, v);
        d += 16; n -= 16;
    }
    const uint32_t w = (uint8_t)c * 0x01010101u;
    while (n >= 4) {
        *(u32u *)d = w;
        d += 4; n -= 4;
    }
    while (n) {
        *d++ = (uint8_t)c;
        n--;
    }
    return dst;
}
/* memcpy is memmove: the game's code comes from macOS, where memcpy copies
 * overlapping ranges right (and the game relies on it) */
static FASTMEM __attribute__((noinline)) void *memmove_new(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    /* forward is safe below the source (each block is loaded before stored) */
    if (d <= s || d >= s + n) {
        copy_fwd(d, s, n);
        return dst;
    }
    d += n; s += n;
    /* (the destination above the source: each block loaded before it is stored, the lower ones
     * after) */
    while (n >= 64) {
        s -= 64; d -= 64; n -= 64;
        __asm__ volatile("vld1.8 {d16-d19}, [%0]!\n\t"
                         "vld1.8 {d20-d23}, [%0]\n\t"
                         "vst1.8 {d16-d19}, [%1]!\n\t"
                         "vst1.8 {d20-d23}, [%1]"
                         : "+r"(s), "+r"(d)
                         :
                         : "d16", "d17", "d18", "d19", "d20", "d21", "d22", "d23", "memory");
        s -= 32; d -= 32;
    }
    while (n >= 16) {
        s -= 16; d -= 16; n -= 16;
        vst1q_u8(d, vld1q_u8(s));
    }
    while (n) {
        *--d = *--s;
        n--;
    }
    return dst;
}

static FASTMEM __attribute__((noinline)) void *memcpy_new(void *dst, const void *src, size_t n)
{
    const uint8_t *d = (const uint8_t *)dst, *s = (const uint8_t *)src;
    if (d <= s || d >= s + n) {
        copy_fwd((uint8_t *)dst, s, n);
        return dst;
    }
    return memmove_new(dst, src, n);
}

static FASTMEM __attribute__((noinline)) int memcmp_new(const void *a, const void *b, size_t n)
{
    const uint8_t *p = (const uint8_t *)a, *q = (const uint8_t *)b;
    /* the first word alone (most that differ do there), then 16 bytes at a time while equal
     * (core registers: a NEON result read back stalls the A9) */
    if (n >= 4 && *(const u32u *)p != *(const u32u *)q) {
        n = 4;               /* (the bytes below find it) */
    } else {
        while (n >= 16) {
            const uint32_t x = (*(const u32u *)p ^ *(const u32u *)q) |
                               (*(const u32u *)(p + 4) ^ *(const u32u *)(q + 4)) |
                               (*(const u32u *)(p + 8) ^ *(const u32u *)(q + 8)) |
                               (*(const u32u *)(p + 12) ^ *(const u32u *)(q + 12));
            if (x)
                break;
            p += 16; q += 16; n -= 16;
        }
    }
    while (n >= 4 && *(const u32u *)p == *(const u32u *)q) {
        p += 4; q += 4; n -= 4;
    }
    for (; n; n--, p++, q++)
        if (*p != *q)
            return *p - *q;
    return 0;
}

static FASTMEM __attribute__((noinline)) void *memset_new(void *dst, int c, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8x16_t v = vdupq_n_u8((uint8_t)c);
    while (n >= 64) {
        vst1q_u8(d, v); vst1q_u8(d + 16, v); vst1q_u8(d + 32, v); vst1q_u8(d + 48, v);
        d += 64; n -= 64;
    }
    while (n >= 16) {
        vst1q_u8(d, v);
        d += 16; n -= 16;
    }
    const uint32_t w = (uint8_t)c * 0x01010101u;
    while (n >= 4) {
        *(u32u *)d = w;
        d += 4; n -= 4;
    }
    while (n) {
        *d++ = (uint8_t)c;
        n--;
    }
    return dst;
}
/* MINA_FASTMEM_AB (a build option): the versions before (_old) and these (_new) by turns of 32
 * presented frames, each its own symbol in the profile */
extern int g_present_frames;
#define FM_OLD ((g_present_frames >> 5) & 1)
FASTMEM void *memmove(void *d, const void *s, size_t n) { return FM_OLD ? memmove_old(d, s, n) : memmove_new(d, s, n); }
FASTMEM void *memcpy(void *d, const void *s, size_t n) { return FM_OLD ? memcpy_old(d, s, n) : memcpy_new(d, s, n); }
FASTMEM int memcmp(const void *a, const void *b, size_t n) { return FM_OLD ? memcmp_old(a, b, n) : memcmp_new(a, b, n); }
FASTMEM void *memset(void *d, int c, size_t n) { return FM_OLD ? memset_old(d, c, n) : memset_new(d, c, n); }
#else
/* memcpy is memmove: the game's code comes from macOS, where memcpy copies
 * overlapping ranges right (and the game relies on it) */
FASTMEM void *memmove(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    /* forward is safe below the source (each block is loaded before stored) */
    if (d <= s || d >= s + n) {
        copy_fwd(d, s, n);
        return dst;
    }
    d += n; s += n;
    /* (the destination above the source: each block loaded before it is stored, the lower ones
     * after) */
    while (n >= 64) {
        s -= 64; d -= 64; n -= 64;
        __asm__ volatile("vld1.8 {d16-d19}, [%0]!\n\t"
                         "vld1.8 {d20-d23}, [%0]\n\t"
                         "vst1.8 {d16-d19}, [%1]!\n\t"
                         "vst1.8 {d20-d23}, [%1]"
                         : "+r"(s), "+r"(d)
                         :
                         : "d16", "d17", "d18", "d19", "d20", "d21", "d22", "d23", "memory");
        s -= 32; d -= 32;
    }
    while (n >= 16) {
        s -= 16; d -= 16; n -= 16;
        vst1q_u8(d, vld1q_u8(s));
    }
    while (n) {
        *--d = *--s;
        n--;
    }
    return dst;
}

FASTMEM void *memcpy(void *dst, const void *src, size_t n)
{
    const uint8_t *d = (const uint8_t *)dst, *s = (const uint8_t *)src;
    if (d <= s || d >= s + n) {
        copy_fwd((uint8_t *)dst, s, n);
        return dst;
    }
    return memmove(dst, src, n);
}

FASTMEM int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *p = (const uint8_t *)a, *q = (const uint8_t *)b;
    /* the first word alone (most that differ do there), then 16 bytes at a time while equal
     * (core registers: a NEON result read back stalls the A9) */
    if (n >= 4 && *(const u32u *)p != *(const u32u *)q) {
        n = 4;               /* (the bytes below find it) */
    } else {
        while (n >= 16) {
            const uint32_t x = (*(const u32u *)p ^ *(const u32u *)q) |
                               (*(const u32u *)(p + 4) ^ *(const u32u *)(q + 4)) |
                               (*(const u32u *)(p + 8) ^ *(const u32u *)(q + 8)) |
                               (*(const u32u *)(p + 12) ^ *(const u32u *)(q + 12));
            if (x)
                break;
            p += 16; q += 16; n -= 16;
        }
    }
    while (n >= 4 && *(const u32u *)p == *(const u32u *)q) {
        p += 4; q += 4; n -= 4;
    }
    for (; n; n--, p++, q++)
        if (*p != *q)
            return *p - *q;
    return 0;
}

FASTMEM void *memset(void *dst, int c, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8x16_t v = vdupq_n_u8((uint8_t)c);
    while (n >= 64) {
        vst1q_u8(d, v); vst1q_u8(d + 16, v); vst1q_u8(d + 32, v); vst1q_u8(d + 48, v);
        d += 64; n -= 64;
    }
    while (n >= 16) {
        vst1q_u8(d, v);
        d += 16; n -= 16;
    }
    const uint32_t w = (uint8_t)c * 0x01010101u;
    while (n >= 4) {
        *(u32u *)d = w;
        d += 4; n -= 4;
    }
    while (n) {
        *d++ = (uint8_t)c;
        n--;
    }
    return dst;
}
#endif
/* MINA_VERIFY_FASTMEM=1 (at boot): memcpy, memmove, memset and memcmp against byte loops, every
 * size to 300 and some larger, every source and destination offset to 16 (memmove: overlapping
 * both ways), the bytes around the destination included */
#include <stdlib.h>
void rt_log(const char *fmt, ...);
static uint32_t fm_seed = 12345;
static uint8_t fm_rand(void) { fm_seed = fm_seed * 1103515245u + 12345u; return (uint8_t)(fm_seed >> 16); }
FASTMEM void fastmem_selftest(void)
{
    /* through pointers: the calls are ours, not the compiler's own expansions */
    void *(*volatile cpy)(void *, const void *, size_t) = memcpy, *(*volatile mov)(void *, const void *, size_t) = memmove;
    void *(*volatile set)(void *, int, size_t) = memset;
    int (*volatile cmp)(const void *, const void *, size_t) = memcmp;
    if (!getenv("MINA_VERIFY_FASTMEM"))
        return;
    enum { L = 4096 + 64 };
    static uint8_t buf[2 * L], ref[2 * L], src[L];
    static const uint32_t big[] = { 511, 512, 513, 1000, 1024, 2047, 3000, 4000 };
    uint32_t cases = 0, bad = 0;
    for (uint32_t si = 0; si < 300 + sizeof big / sizeof *big; si++) {
        const uint32_t n = si < 300 ? si : big[si - 300];
        const uint32_t lim = n + 700 < 2 * L ? n + 700 : 2 * L;     /* the bytes looked at */
        for (uint32_t i = 0; i < L; i++)
            src[i] = fm_rand();
        for (uint32_t so = 0; so < 16; so += 1 + (so & 1))
            for (uint32_t dof = 0; dof < 16; dof++) {
                /* memcpy, apart */
                for (uint32_t i = 0; i < lim; i++)
                    buf[i] = ref[i] = (uint8_t)i;
                cpy(buf + dof + 16, src + so, n);
                for (uint32_t i = 0; i < n; i++)
                    ref[dof + 16 + i] = src[so + i];
                cases++;
                for (uint32_t i = 0; i < lim; i++)
                    if (buf[i] != ref[i]) {
                        if (bad++ < 10)
                            rt_log("[verify] fastmem memcpy differs: n %u src +%u dst +%u at %u\n", n, so, dof, i);
                        break;
                    }
                /* memmove (and memcpy, which is memmove when they overlap): the destination below
                 * and above the source by a few bytes */
                for (int dir = 0; dir < 4; dir++) {
                    const int32_t delta = dir == 0 ? -(int32_t)(dof + 1) : dir == 1 ? (int32_t)(dof + 1) :
                                          dir == 2 ? -(int32_t)(dof + 40) : (int32_t)(dof + 40);
                    for (uint32_t i = 0; i < lim; i++)
                        buf[i] = ref[i] = src[i % L] ^ (uint8_t)(i >> 8);
                    const uint32_t from = 300 + so, to = (uint32_t)((int32_t)from + delta);
                    if (dir & 1)
                        cpy(buf + to, buf + from, n);
                    else
                        mov(buf + to, buf + from, n);
                    static uint8_t tmp[L];
                    for (uint32_t i = 0; i < n; i++)
                        tmp[i] = ref[from + i];
                    for (uint32_t i = 0; i < n; i++)
                        ref[to + i] = tmp[i];
                    cases++;
                    for (uint32_t i = 0; i < lim; i++)
                        if (buf[i] != ref[i]) {
                            if (bad++ < 10)
                                rt_log("[verify] fastmem memmove differs: n %u from %u to %u at %u\n", n, from, to, i);
                            break;
                        }
                }
                /* memset */
                for (uint32_t i = 0; i < lim; i++)
                    buf[i] = ref[i] = (uint8_t)i;
                set(buf + dof + 16, (int)(so * 17 + 1), n);
                for (uint32_t i = 0; i < n; i++)
                    ref[dof + 16 + i] = (uint8_t)(so * 17 + 1);
                cases++;
                for (uint32_t i = 0; i < lim; i++)
                    if (buf[i] != ref[i]) {
                        if (bad++ < 10)
                            rt_log("[verify] fastmem memset differs: n %u at %u\n", n, i);
                        break;
                    }
                /* memcmp: equal, and one byte changed at each of a few places */
                for (uint32_t i = 0; i < n; i++)
                    buf[dof + i] = src[so + i];
                for (int k = -1; k < 6; k++) {
                    uint32_t at = 0;
                    if (k >= 0) {
                        if (!n)
                            break;
                        at = k == 0 ? 0 : k == 1 ? n - 1 : (uint32_t)fm_rand() * 977u % n;
                        buf[dof + at] = (uint8_t)(src[so + at] + 1 + (fm_rand() & 0x7f));
                    }
                    int want = 0;
                    for (uint32_t i = 0; i < n; i++)
                        if (buf[dof + i] != src[so + i]) {
                            want = buf[dof + i] - src[so + i];
                            break;
                        }
                    const int got = cmp(buf + dof, src + so, n);
                    cases++;
                    if ((got > 0) != (want > 0) || (got < 0) != (want < 0)) {
                        if (bad++ < 10)
                            rt_log("[verify] fastmem memcmp differs: n %u at %u: %d / %d\n", n, at, got, want);
                    }
                    if (k >= 0)
                        buf[dof + at] = src[so + at];
                }
            }
    }
    rt_log("[verify] fastmem: %u cases checked, %u differ\n", cases, bad);
}
#else
void fastmem_selftest(void) {}
#endif
