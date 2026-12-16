/* The draw path's "do these bytes differ" (memcmp(a, b, n) != 0; only equality is asked at its
 * sites, never the order), inline where it is asked:
 *  - n a constant up to 16 (the depth and stencil memo's 16 bytes): words in core registers, no
 *    NEON (a NEON to core transfer would stall the Cortex-A9 longer than the compare takes);
 *  - else NEON, 32 bytes a step at any alignment (vld1.8), the differences OR-ed together and
 *    moved to a core register once at the end (the C library's memcmp: some 21 instructions per
 *    16 bytes).
 * A byte differs iff its XOR is not 0: the answer is memcmp's != 0.
 * dc_ne: mem_ne, or metal_dc_ne (metal_enc.c, out of line) when MINA_VERIFY_NE (every answer
 * compared with memcmp's) or a MINA_DC_AB turn that runs a piece as before (g_dc_old) asks for it. */
#ifndef MEM_NE_H
#define MEM_NE_H
#include <stdint.h>
#include <string.h>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

static inline __attribute__((always_inline)) int mem_ne(const void *a, const void *b, uint32_t n)
{
    const uint8_t *x = a, *y = b;
    if (__builtin_constant_p(n) && n <= 16) {
        uint32_t t = 0, u, v;
        uint32_t k = 0;
        for (; k + 4 <= n; k += 4) {
            memcpy(&u, x + k, 4);
            memcpy(&v, y + k, 4);
            t |= u ^ v;
        }
        for (; k < n; k++)
            t |= (uint32_t)(x[k] ^ y[k]);
        return t != 0;
    }
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    uint8x16_t acc = vdupq_n_u8(0);
    for (; n >= 32; n -= 32, x += 32, y += 32) {
        acc = vorrq_u8(acc, veorq_u8(vld1q_u8(x), vld1q_u8(y)));
        acc = vorrq_u8(acc, veorq_u8(vld1q_u8(x + 16), vld1q_u8(y + 16)));
    }
    if (n >= 16) {
        acc = vorrq_u8(acc, veorq_u8(vld1q_u8(x), vld1q_u8(y)));
        x += 16, y += 16, n -= 16;
    }
    uint8x8_t h = vorr_u8(vget_low_u8(acc), vget_high_u8(acc));
    if (n >= 8) {
        h = vorr_u8(h, veor_u8(vld1_u8(x), vld1_u8(y)));
        x += 8, y += 8, n -= 8;
    }
    const uint32x2_t w = vreinterpret_u32_u8(h);
    uint32_t t = vget_lane_u32(w, 0) | vget_lane_u32(w, 1);
    for (; n; n--)
        t |= (uint32_t)(*x++ ^ *y++);
    return t != 0;
#else
    return memcmp(a, b, n) != 0;
#endif
}

extern int g_dc_old;        /* MINA_DC_AB (metal_natives.c): the pieces of the turn as before */
extern int g_verify_ne;     /* MINA_VERIFY_NE */
int metal_dc_ne(const void *a, const void *b, uint32_t n);
void metal_ne_check(const void *a, const void *b, uint32_t n, int r);
void metal_dc_ne_init(void);
static inline __attribute__((always_inline)) int dc_ne(const void *a, const void *b, uint32_t n)
{
    if (__builtin_expect((g_dc_old & 12) | g_verify_ne, 0)) {
        if (g_dc_old & 12)
            return metal_dc_ne(a, b, n);
        const int r = mem_ne(a, b, n);
        metal_ne_check(a, b, n, r);
        return r;
    }
    return mem_ne(a, b, n);
}
#endif
