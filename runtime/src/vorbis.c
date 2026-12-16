/* libvorbis natives: the two hottest functions of the audio decoder threads at the boot
 * (the sound banks' short sounds are decoded whole at load, audio.c bank_no_predecode).
 *
 * decode_packed_entry_number (codebook.c, 0x10008c24c): libogg's oggpack_look/oggpack_adv
 * inlined, the codeword's lookup in the first table or the bisection of the sorted list.
 * mapping0_inverse (mapping0.c, 0x10008e6b0): the floor and residue stay the game's (guest
 * calls through _floor_P/_residue_P), the channel coupling and mdct_backward (inlined there) run
 * here, the same float operations in the same order as libvorbis 1.3.7's source (-ffp-contract=off).
 *
 * MINA_VORBIS=0: the game's code for both. MINA_VERIFY_VORBIS=1: both run, the native first, the
 * state restored, then the game's (whose result stays); compared: the return value and the
 * bitstream state (decode_packed_entry_number), the vorbis_block, every
 * channel's n PCM floats and the block's local store used by the call (mapping0_inverse). */
#include "runtime.h"

#include <stdlib.h>
#include <string.h>

void f_8c24c_orig(Ctx *c);
void f_8e6b0_orig(Ctx *c);

#define GADDR(mac) ((uint64_t)GUEST_IMAGE_BASE + (uint32_t)((mac) - GUEST_ORIG_BASE))
#define FLOOR_P   GADDR(0x100d9bbd0ull)
#define RESIDUE_P GADDR(0x100d9bca0ull)

static int vorbis_mode(void)           /* 0: the game's, 1: native, 2: native and checked */
{
    static int mode = -1;
    if (mode < 0) {
        const char *v = getenv("MINA_VORBIS");
        mode = v && !atoi(v) ? 0 : getenv("MINA_VERIFY_VORBIS") ? 2 : 1;
        rt_log("[vorbis] decode_packed_entry_number, mapping0_inverse: %s\n",
               mode == 0 ? "the game's" : mode == 1 ? "native" : "native, checked");
    }
    return mode;
}

/* MINA_VORBIS_AB=1: the calls alternate between the game's code and the native, and each side's
 * guest instructions are summed (our Vita3K fork, Vita3K-icount.app: sceKernelGetThreadCpuAffinityMask
 * answers the UID 0x56334B21 with the calling thread's executed instructions, as v3k_icount in
 * e5b5c7b; 0 elsewhere, and no count is asked for unless the probe answers) */
#if defined(__vita__)
extern uint64_t vb_affinity_call(int32_t uid, uint32_t arg) __asm__("sceKernelGetThreadCpuAffinityMask");
static uint64_t vb_icount(void)
{
    static int on = -1;
    if (on < 0)
        on = (uint32_t)vb_affinity_call(0x56334B21, 0x50524F42) == 0x56334B21u;
    return on ? vb_affinity_call(0x56334B21, 0) : 0;
}
#else
static uint64_t vb_icount(void) { return 0; }
#endif
static int vorbis_ab(void)
{
    static int ab = -1;
    if (ab < 0)
        ab = getenv("MINA_VORBIS_AB") && atoi(getenv("MINA_VORBIS_AB"));
    return ab;
}
typedef struct { uint64_t ins[2], calls[2], turn; } AB;
static AB ab_dpen, ab_m0;
/* side 0 the game's, 1 the native; the sums are only touched with atomics (several decoder threads) */
static int ab_side(AB *a) { return (int)(__atomic_fetch_add(&a->turn, 1, __ATOMIC_RELAXED) & 1); }
static void ab_add(AB *a, const char *name, int side, uint64_t ins, uint32_t every)
{
    __atomic_add_fetch(&a->ins[side], ins, __ATOMIC_RELAXED);
    const uint64_t n = __atomic_add_fetch(&a->calls[side], 1, __ATOMIC_RELAXED);
    if (side == 1 && n % every == 0) {
        const uint64_t g = __atomic_load_n(&a->ins[0], __ATOMIC_RELAXED), gc = __atomic_load_n(&a->calls[0], __ATOMIC_RELAXED);
        const uint64_t m = __atomic_load_n(&a->ins[1], __ATOMIC_RELAXED);
        rt_log("[vorbis-ab] %s: the game's %llu instructions / %llu calls (%.1f a call), native %llu / %llu (%.1f a call)\n",
               name, (unsigned long long)g, (unsigned long long)gc, gc ? (double)g / gc : 0.0,
               (unsigned long long)m, (unsigned long long)n, (double)m / n);
    }
}

static inline uint64_t ld64(uint64_t a) { return rt_ld64((const uint8_t *)G(a)); }
static inline int32_t ld32s(uint64_t a) { return (int32_t)rt_ld32((const uint8_t *)G(a)); }
static inline void st64(uint64_t a, uint64_t v) { rt_st64((uint8_t *)G(a), v); }
static inline void st32(uint64_t a, uint32_t v) { rt_st32((uint8_t *)G(a), v); }

/* ---- decode_packed_entry_number ------------------------------------------------------------ */

/* oggpack_buffer: +0 long endbyte, +8 int endbit, +0x10 buffer, +0x18 ptr, +0x20 long storage */
static long opb_look(uint64_t b, int bits)
{
    if (bits < 0 || bits > 32)
        return -1;
    const uint64_t m = bits == 32 ? 0xffffffffull : (1ull << bits) - 1;
    const int endbit = ld32s(b + 8);
    const int64_t endbyte = (int64_t)ld64(b), storage = (int64_t)ld64(b + 0x20);
    bits += endbit;
    if (endbyte >= storage - 4) {
        if (endbyte > storage - ((bits + 7) >> 3))
            return -1;
        else if (!bits)
            return 0;
    }
    const uint8_t *p = (const uint8_t *)G(ld64(b + 0x18));
    uint32_t ret = (uint32_t)p[0] >> endbit;
    if (bits > 8) {
        ret |= (uint32_t)p[1] << (8 - endbit);
        if (bits > 16) {
            ret |= (uint32_t)p[2] << (16 - endbit);
            if (bits > 24) {
                ret |= (uint32_t)p[3] << (24 - endbit);
                if (bits > 32 && endbit)
                    ret |= (uint32_t)p[4] << (32 - endbit);
            }
        }
    }
    /* ret is an int there: sign-extended to the unsigned long before the mask */
    return (long)(m & (uint64_t)(int64_t)(int32_t)ret);
}
static void opb_adv(uint64_t b, int bits)
{
    bits += ld32s(b + 8);
    const int64_t endbyte = (int64_t)ld64(b), storage = (int64_t)ld64(b + 0x20);
    if (endbyte > storage - ((bits + 7) >> 3)) {
        st64(b + 0x18, 0);
        st64(b, (uint64_t)storage);
        st32(b + 8, 1);
        return;
    }
    st64(b + 0x18, ld64(b + 0x18) + (uint64_t)(int64_t)(bits / 8));
    st64(b, (uint64_t)(endbyte + bits / 8));
    st32(b + 8, (uint32_t)(bits & 7));
}
static inline uint32_t bitrev32(uint32_t x)
{
    x = ((x >> 16) & 0x0000ffffu) | ((x << 16) & 0xffff0000u);
    x = ((x >> 8) & 0x00ff00ffu) | ((x << 8) & 0xff00ff00u);
    x = ((x >> 4) & 0x0f0f0f0fu) | ((x << 4) & 0xf0f0f0f0u);
    x = ((x >> 2) & 0x33333333u) | ((x << 2) & 0xccccccccu);
    return ((x >> 1) & 0x55555555u) | ((x << 1) & 0xaaaaaaaau);
}
/* codebook: +0x10 long used_entries, +0x28 u32 *codelist, +0x38 char *dec_codelengths,
 * +0x40 u32 *dec_firsttable, +0x48 int dec_firsttablen, +0x4c int dec_maxlength */
static long dpen_native(uint64_t book, uint64_t b)
{
    int read = ld32s(book + 0x4c);
    long lo, hi;
    long lok = opb_look(b, ld32s(book + 0x48));
    const uint64_t codelengths = ld64(book + 0x38);
    if (lok >= 0) {
        const uint32_t entry = rt_ld32((const uint8_t *)G(ld64(book + 0x40) + (uint64_t)lok * 4));
        if (entry & 0x80000000u) {
            lo = (entry >> 15) & 0x7fff;
            hi = (long)ld64(book + 0x10) - (entry & 0x7fff);
        } else {
            opb_adv(b, *(const int8_t *)G(codelengths + entry - 1));
            return (long)entry - 1;
        }
    } else {
        lo = 0;
        hi = (long)ld64(book + 0x10);
    }
    lok = opb_look(b, read);
    while (lok < 0 && read > 1)
        lok = opb_look(b, --read);
    if (lok < 0)
        return -1;
    {
        const uint32_t testword = bitrev32((uint32_t)lok);
        const uint8_t *codelist = (const uint8_t *)G(ld64(book + 0x28));
        while (hi - lo > 1) {
            const long p = (hi - lo) >> 1;
            const long test = rt_ld32(codelist + (lo + p) * 4) > testword;
            lo += p & (test - 1);
            hi -= p & (-test);
        }
        const int len = *(const int8_t *)G(codelengths + (uint64_t)lo);
        if (len <= read) {
            opb_adv(b, len);
            return lo;
        }
    }
    opb_adv(b, read);
    return -1;
}

static uint32_t dpen_checked, dpen_differ;
void nat_decode_packed_entry_number(Ctx *c)
{
    const int mode = vorbis_mode();
    if (mode == 1 && vorbis_ab()) {
        const int side = ab_side(&ab_dpen);
        const uint64_t i0 = vb_icount();
        if (side)
            RET(dpen_native(A0, A1));
        else
            f_8c24c_orig(c);
        ab_add(&ab_dpen, "decode_packed_entry_number", side, vb_icount() - i0, 1u << 20);
        return;
    }
    if (mode == 1) {
        RET(dpen_native(A0, A1));
        return;
    }
    if (mode == 0) {
        f_8c24c_orig(c);
        return;
    }
    const uint64_t book = A0, b = A1;
    uint8_t before[0x28], mine[0x28];
    memcpy(before, G(b), sizeof before);
    const long r = dpen_native(book, b);
    memcpy(mine, G(b), sizeof mine);
    memcpy(G(b), before, sizeof before);
    c->x[0] = book;
    c->x[1] = b;
    f_8c24c_orig(c);
    const int bad = (uint64_t)r != c->x[0] || memcmp(mine, G(b), sizeof mine) != 0;
    const uint32_t n = __atomic_add_fetch(&dpen_checked, 1, __ATOMIC_RELAXED);
    const uint32_t d = bad ? __atomic_add_fetch(&dpen_differ, 1, __ATOMIC_RELAXED)
                           : __atomic_load_n(&dpen_differ, __ATOMIC_RELAXED);
    if (bad && d <= 8)
        rt_log("[verify] decode_packed_entry_number differs: native %ld, game %ld\n", r, (long)c->x[0]);
    if (bad || (n & 0xfffff) == 0)
        rt_log("[verify] decode_packed_entry_number: %u checked, %u differ\n", n, d);
}

/* ---- mapping0_inverse ------------------------------------------------------------------- */

/* libvorbis 1.3.7 mdct.c, float build: DATA_TYPE and REG_TYPE float, MULT_NORM(x) x,
 * HALVE(x) x*.5f */
#define cPI3_8 .38268343236508977175F
#define cPI2_8 .70710678118654752441F
#define cPI1_8 .92387953251128675613F

static void mdct_butterfly_8(float *x)
{
    float r0 = x[6] + x[2];
    float r1 = x[6] - x[2];
    float r2 = x[4] + x[0];
    float r3 = x[4] - x[0];
    x[6] = r0 + r2;
    x[4] = r0 - r2;
    r0 = x[5] - x[1];
    r2 = x[7] - x[3];
    x[0] = r1 + r0;
    x[2] = r1 - r0;
    r0 = x[5] + x[1];
    r1 = x[7] + x[3];
    x[3] = r2 + r3;
    x[1] = r2 - r3;
    x[7] = r1 + r0;
    x[5] = r1 - r0;
}
static void mdct_butterfly_16(float *x)
{
    float r0 = x[1] - x[9];
    float r1 = x[0] - x[8];
    x[8] += x[0];
    x[9] += x[1];
    x[0] = ((r0 + r1) * cPI2_8);
    x[1] = ((r0 - r1) * cPI2_8);
    r0 = x[3] - x[11];
    r1 = x[10] - x[2];
    x[10] += x[2];
    x[11] += x[3];
    x[2] = r0;
    x[3] = r1;
    r0 = x[12] - x[4];
    r1 = x[13] - x[5];
    x[12] += x[4];
    x[13] += x[5];
    x[4] = ((r0 - r1) * cPI2_8);
    x[5] = ((r0 + r1) * cPI2_8);
    r0 = x[14] - x[6];
    r1 = x[15] - x[7];
    x[14] += x[6];
    x[15] += x[7];
    x[6] = r0;
    x[7] = r1;
    mdct_butterfly_8(x);
    mdct_butterfly_8(x + 8);
}
static void mdct_butterfly_32(float *x)
{
    float r0 = x[30] - x[14];
    float r1 = x[31] - x[15];
    x[30] += x[14];
    x[31] += x[15];
    x[14] = r0;
    x[15] = r1;
    r0 = x[28] - x[12];
    r1 = x[29] - x[13];
    x[28] += x[12];
    x[29] += x[13];
    x[12] = (r0 * cPI1_8 - r1 * cPI3_8);
    x[13] = (r0 * cPI3_8 + r1 * cPI1_8);
    r0 = x[26] - x[10];
    r1 = x[27] - x[11];
    x[26] += x[10];
    x[27] += x[11];
    x[10] = ((r0 - r1) * cPI2_8);
    x[11] = ((r0 + r1) * cPI2_8);
    r0 = x[24] - x[8];
    r1 = x[25] - x[9];
    x[24] += x[8];
    x[25] += x[9];
    x[8] = (r0 * cPI3_8 - r1 * cPI1_8);
    x[9] = (r1 * cPI3_8 + r0 * cPI1_8);
    r0 = x[22] - x[6];
    r1 = x[7] - x[23];
    x[22] += x[6];
    x[23] += x[7];
    x[6] = r1;
    x[7] = r0;
    r0 = x[4] - x[20];
    r1 = x[5] - x[21];
    x[20] += x[4];
    x[21] += x[5];
    x[4] = (r1 * cPI1_8 + r0 * cPI3_8);
    x[5] = (r1 * cPI3_8 - r0 * cPI1_8);
    r0 = x[2] - x[18];
    r1 = x[3] - x[19];
    x[18] += x[2];
    x[19] += x[3];
    x[2] = ((r1 + r0) * cPI2_8);
    x[3] = ((r1 - r0) * cPI2_8);
    r0 = x[0] - x[16];
    r1 = x[1] - x[17];
    x[16] += x[0];
    x[17] += x[1];
    x[0] = (r1 * cPI3_8 + r0 * cPI1_8);
    x[1] = (r1 * cPI1_8 - r0 * cPI3_8);
    mdct_butterfly_16(x);
    mdct_butterfly_16(x + 16);
}
static void mdct_butterfly_first(const float *T, float *x, int points)
{
    float *x1 = x + points - 8;
    float *x2 = x + (points >> 1) - 8;
    float r0, r1;
    do {
        r0 = x1[6] - x2[6];
        r1 = x1[7] - x2[7];
        x1[6] += x2[6];
        x1[7] += x2[7];
        x2[6] = (r1 * T[1] + r0 * T[0]);
        x2[7] = (r1 * T[0] - r0 * T[1]);
        r0 = x1[4] - x2[4];
        r1 = x1[5] - x2[5];
        x1[4] += x2[4];
        x1[5] += x2[5];
        x2[4] = (r1 * T[5] + r0 * T[4]);
        x2[5] = (r1 * T[4] - r0 * T[5]);
        r0 = x1[2] - x2[2];
        r1 = x1[3] - x2[3];
        x1[2] += x2[2];
        x1[3] += x2[3];
        x2[2] = (r1 * T[9] + r0 * T[8]);
        x2[3] = (r1 * T[8] - r0 * T[9]);
        r0 = x1[0] - x2[0];
        r1 = x1[1] - x2[1];
        x1[0] += x2[0];
        x1[1] += x2[1];
        x2[0] = (r1 * T[13] + r0 * T[12]);
        x2[1] = (r1 * T[12] - r0 * T[13]);
        x1 -= 8;
        x2 -= 8;
        T += 16;
    } while (x2 >= x);
}
static void mdct_butterfly_generic(const float *T, float *x, int points, int trigint)
{
    float *x1 = x + points - 8;
    float *x2 = x + (points >> 1) - 8;
    float r0, r1;
    do {
        r0 = x1[6] - x2[6];
        r1 = x1[7] - x2[7];
        x1[6] += x2[6];
        x1[7] += x2[7];
        x2[6] = (r1 * T[1] + r0 * T[0]);
        x2[7] = (r1 * T[0] - r0 * T[1]);
        T += trigint;
        r0 = x1[4] - x2[4];
        r1 = x1[5] - x2[5];
        x1[4] += x2[4];
        x1[5] += x2[5];
        x2[4] = (r1 * T[1] + r0 * T[0]);
        x2[5] = (r1 * T[0] - r0 * T[1]);
        T += trigint;
        r0 = x1[2] - x2[2];
        r1 = x1[3] - x2[3];
        x1[2] += x2[2];
        x1[3] += x2[3];
        x2[2] = (r1 * T[1] + r0 * T[0]);
        x2[3] = (r1 * T[0] - r0 * T[1]);
        T += trigint;
        r0 = x1[0] - x2[0];
        r1 = x1[1] - x2[1];
        x1[0] += x2[0];
        x1[1] += x2[1];
        x2[0] = (r1 * T[1] + r0 * T[0]);
        x2[1] = (r1 * T[0] - r0 * T[1]);
        T += trigint;
        x1 -= 8;
        x2 -= 8;
    } while (x2 >= x);
}
static void mdct_butterflies(int log2n, const float *trig, float *x, int points)
{
    const float *T = trig;
    int stages = log2n - 5;
    int i, j;
    if (--stages > 0)
        mdct_butterfly_first(T, x, points);
    for (i = 1; --stages > 0; i++) {
        if (i >= 31)
            continue;               /* (1<<i) is negative there: no butterflies (the game's code) */
        for (j = 0; j < (1 << i); j++)
            mdct_butterfly_generic(T, x + (points >> i) * j, points >> i, 4 << i);
    }
    for (j = 0; j < points; j += 32)
        mdct_butterfly_32(x + j);
}
static void mdct_bitreverse(int n, const int32_t *bit, const float *trig, float *x)
{
    float *w0 = x;
    float *w1 = x = w0 + (n >> 1);
    const float *T = trig + n;
    do {
        const float *x0 = x + bit[0];
        const float *x1 = x + bit[1];
        float r0 = x0[1] - x1[1];
        float r1 = x0[0] + x1[0];
        float r2 = (r1 * T[0] + r0 * T[1]);
        float r3 = (r1 * T[1] - r0 * T[0]);
        w1 -= 4;
        r0 = ((x0[1] + x1[1]) * .5f);
        r1 = ((x0[0] - x1[0]) * .5f);
        w0[0] = r0 + r2;
        w1[2] = r0 - r2;
        w0[1] = r1 + r3;
        w1[3] = r3 - r1;
        x0 = x + bit[2];
        x1 = x + bit[3];
        r0 = x0[1] - x1[1];
        r1 = x0[0] + x1[0];
        r2 = (r1 * T[2] + r0 * T[3]);
        r3 = (r1 * T[3] - r0 * T[2]);
        r0 = ((x0[1] + x1[1]) * .5f);
        r1 = ((x0[0] - x1[0]) * .5f);
        w0[2] = r0 + r2;
        w1[0] = r0 - r2;
        w0[3] = r1 + r3;
        w1[1] = r3 - r1;
        T += 4;
        bit += 4;
        w0 += 4;
    } while (w0 < w1);
}
/* mdct_lookup: +0 int n, +4 int log2n, +8 float *trig, +0x10 int *bitrev */
static void mdct_backward(uint64_t init, float *in, float *out)
{
    const int n = ld32s(init), log2n = ld32s(init + 4);
    const float *trig = (const float *)G(ld64(init + 8));
    const int32_t *bitrev = (const int32_t *)G(ld64(init + 0x10));
    int n2 = n >> 1;
    int n4 = n >> 2;

    float *iX = in + n2 - 7;
    float *oX = out + n2 + n4;
    const float *T = trig + n4;
    do {
        oX -= 4;
        oX[0] = (-iX[2] * T[3] - iX[0] * T[2]);
        oX[1] = (iX[0] * T[3] - iX[2] * T[2]);
        oX[2] = (-iX[6] * T[1] - iX[4] * T[0]);
        oX[3] = (iX[4] * T[1] - iX[6] * T[0]);
        iX -= 8;
        T += 4;
    } while (iX >= in);

    iX = in + n2 - 8;
    oX = out + n2 + n4;
    T = trig + n4;
    do {
        T -= 4;
        oX[0] = (iX[4] * T[3] + iX[6] * T[2]);
        oX[1] = (iX[4] * T[2] - iX[6] * T[3]);
        oX[2] = (iX[0] * T[1] + iX[2] * T[0]);
        oX[3] = (iX[0] * T[0] - iX[2] * T[1]);
        iX -= 8;
        oX += 4;
    } while (iX >= in);

    mdct_butterflies(log2n, trig, out + n2, n2);
    mdct_bitreverse(n, bitrev, trig, out);

    {
        float *oX1 = out + n2 + n4;
        float *oX2 = out + n2 + n4;
        float *iX = out;
        T = trig + n2;
        do {
            oX1 -= 4;
            oX1[3] = (iX[0] * T[1] - iX[1] * T[0]);
            oX2[0] = -(iX[0] * T[0] + iX[1] * T[1]);
            oX1[2] = (iX[2] * T[3] - iX[3] * T[2]);
            oX2[1] = -(iX[2] * T[2] + iX[3] * T[3]);
            oX1[1] = (iX[4] * T[5] - iX[5] * T[4]);
            oX2[2] = -(iX[4] * T[4] + iX[5] * T[5]);
            oX1[0] = (iX[6] * T[7] - iX[7] * T[6]);
            oX2[3] = -(iX[6] * T[6] + iX[7] * T[7]);
            oX2 += 4;
            iX += 8;
            T += 8;
        } while (iX < oX1);

        iX = out + n2 + n4;
        oX1 = out + n4;
        oX2 = oX1;
        do {
            oX1 -= 4;
            iX -= 4;
            oX2[0] = -(oX1[3] = iX[3]);
            oX2[1] = -(oX1[2] = iX[2]);
            oX2[2] = -(oX1[1] = iX[1]);
            oX2[3] = -(oX1[0] = iX[0]);
            oX2 += 4;
        } while (oX2 < iX);

        iX = out + n2 + n4;
        oX1 = out + n2 + n4;
        oX2 = out + n2;
        do {
            oX1 -= 4;
            oX1[0] = iX[3];
            oX1[1] = iX[2];
            oX1[2] = iX[1];
            oX1[3] = iX[0];
            iX += 4;
        } while (oX1 > oX2);
    }
}

/* vorbis_block: +0 float **pcm, +8 oggpack_buffer opb, +0x38 long W, +0x48 int pcmend,
 * +0x68 vd, +0x70 localstore, +0x78 localtop. vd: +8 vi, +0x88 backend_state (private_state:
 * +0x10 transform[2], +0x58 flr, +0x60 residue). vi: +4 channels, +0x30 codec_setup (ci:
 * +0 long blocksizes[2], +0x528 floor_type[], +0x828 residue_type[]). info
 * (vorbis_info_mapping0): +0 submaps, +4 chmuxlist[256], +0x404 floorsubmap[16],
 * +0x444 residuesubmap[16], +0x484 coupling_steps, +0x488 coupling_mag[256],
 * +0x888 coupling_ang[256]. vorbis_func_floor: +0x28 inverse1, +0x30 inverse2;
 * vorbis_func_residue: +0x38 inverse. */
#define M0_MAXCH 256
static void m0_native(Ctx *c)
{
    const uint64_t vb = A0, info = A1;
    const uint64_t vd = ld64(vb + 0x68), vi = ld64(vd + 8), ci = ld64(vi + 0x30), bs = ld64(vd + 0x88);
    const int32_t pcmend = (int32_t)ld64(ci + ld64(vb + 0x38) * 8);
    st32(vb + 0x48, (uint32_t)pcmend);
    const long n = pcmend;
    const int channels = ld32s(vi + 4);
    if (channels > M0_MAXCH)
        rt_fatal("mapping0_inverse: %d channels", channels);
    int nonzero[M0_MAXCH];
    uint64_t floormemo[M0_MAXCH];

    /* pcmbundle and zerobundle go to the residue's guest code: on the guest stack */
    const uint64_t sp0 = c->sp;
    const uint64_t gs = (sp0 - (uint64_t)(12 * channels + 32)) & ~15ull;
    const uint64_t pcmbundle = gs, zerobundle = gs + 8 * (uint64_t)channels;
    c->sp = gs;

    int i, j;
    for (i = 0; i < channels; i++) {
        const int submap = ld32s(info + 4 + 4 * (uint64_t)i);
        const int fsm = ld32s(info + 0x404 + 4 * (int64_t)submap);
        const uint64_t fp = ld64(FLOOR_P + 8 * (int64_t)ld32s(ci + 0x528 + 4 * (int64_t)fsm));
        floormemo[i] = guest_call(c, ld64(fp + 0x28), 2, vb, ld64(ld64(bs + 0x58) + 8 * (int64_t)fsm));
        nonzero[i] = floormemo[i] ? 1 : 0;
        memset(G(ld64(ld64(vb) + 8 * (uint64_t)i)), 0, (size_t)(4 * n / 2));
    }
    const int steps = ld32s(info + 0x484);
    for (i = 0; i < steps; i++) {
        const int mag = ld32s(info + 0x488 + 4 * (uint64_t)i), ang = ld32s(info + 0x888 + 4 * (uint64_t)i);
        if (nonzero[mag] || nonzero[ang]) {
            nonzero[mag] = 1;
            nonzero[ang] = 1;
        }
    }
    const int submaps = ld32s(info);
    for (i = 0; i < submaps; i++) {
        int ch_in_bundle = 0;
        for (j = 0; j < channels; j++) {
            if (ld32s(info + 4 + 4 * (uint64_t)j) == i) {
                st32(zerobundle + 4 * (uint64_t)ch_in_bundle, nonzero[j] ? 1 : 0);
                st64(pcmbundle + 8 * (uint64_t)ch_in_bundle, ld64(ld64(vb) + 8 * (uint64_t)j));
                ch_in_bundle++;
            }
        }
        const int rsm = ld32s(info + 0x444 + 4 * (uint64_t)i);
        const uint64_t rp = ld64(RESIDUE_P + 8 * (int64_t)ld32s(ci + 0x828 + 4 * (int64_t)rsm));
        guest_call(c, ld64(rp + 0x38), 5, vb, ld64(ld64(bs + 0x60) + 8 * (int64_t)rsm), pcmbundle, zerobundle,
                   (uint64_t)(int64_t)ch_in_bundle);
    }
    for (i = steps - 1; i >= 0; i--) {
        float *pcmM = (float *)G(ld64(ld64(vb) + 8 * (int64_t)ld32s(info + 0x488 + 4 * (uint64_t)i)));
        float *pcmA = (float *)G(ld64(ld64(vb) + 8 * (int64_t)ld32s(info + 0x888 + 4 * (uint64_t)i)));
        for (j = 0; j < n / 2; j++) {
            const float mag = pcmM[j];
            const float ang = pcmA[j];
            if (mag > 0)
                if (ang > 0) {
                    pcmM[j] = mag;
                    pcmA[j] = mag - ang;
                } else {
                    pcmA[j] = mag;
                    pcmM[j] = mag + ang;
                }
            else if (ang > 0) {
                pcmM[j] = mag;
                pcmA[j] = mag + ang;
            } else {
                pcmA[j] = mag;
                pcmM[j] = mag - ang;
            }
        }
    }
    for (i = 0; i < channels; i++) {
        const uint64_t pcm = ld64(ld64(vb) + 8 * (uint64_t)i);
        const int submap = ld32s(info + 4 + 4 * (uint64_t)i);
        const int fsm = ld32s(info + 0x404 + 4 * (int64_t)submap);
        const uint64_t fp = ld64(FLOOR_P + 8 * (int64_t)ld32s(ci + 0x528 + 4 * (int64_t)fsm));
        guest_call(c, ld64(fp + 0x30), 4, vb, ld64(ld64(bs + 0x58) + 8 * (int64_t)fsm), floormemo[i], pcm);
    }
    for (i = 0; i < channels; i++) {
        float *pcm = (float *)G(ld64(ld64(vb) + 8 * (uint64_t)i));
        mdct_backward(ld64(ld64(bs + 0x10 + 8 * ld64(vb + 0x38))), pcm, pcm);
    }
    c->sp = sp0;
    RET(0);
}

#define VB_SIZE 0xc0
static uint32_t m0_checked, m0_differ, m0_skipped;
void nat_mapping0_inverse(Ctx *c)
{
    const int mode = vorbis_mode();
    if (mode == 1 && vorbis_ab()) {
        /* the floor and residue it calls are the game's either way (their decode_packed_entry_number
         * calls alternate on their own) */
        const int side = ab_side(&ab_m0);
        const uint64_t i0 = vb_icount();
        if (side)
            m0_native(c);
        else
            f_8e6b0_orig(c);
        ab_add(&ab_m0, "mapping0_inverse", side, vb_icount() - i0, 1024);
        return;
    }
    if (mode == 1) {
        m0_native(c);
        return;
    }
    if (mode == 0) {
        f_8e6b0_orig(c);
        return;
    }
    const uint64_t vb = A0, info = A1;
    const uint64_t vd = ld64(vb + 0x68), vi = ld64(vd + 8), ci = ld64(vi + 0x30);
    const int channels = ld32s(vi + 4);
    const long n = (int32_t)ld64(ci + ld64(vb + 0x38) * 8);
    if (channels < 1 || channels > 8 || n < 64 || n > 8192) {
        __atomic_add_fetch(&m0_skipped, 1, __ATOMIC_RELAXED);
        f_8e6b0_orig(c);
        return;
    }
    const size_t pcmbytes = (size_t)n * 4;
    uint8_t vb0[VB_SIZE], vbn[VB_SIZE];
    float *pcm0 = malloc(pcmbytes * channels), *pcmn = malloc(pcmbytes * channels);
    uint64_t pcmp[8];
    memcpy(vb0, G(vb), VB_SIZE);
    for (int i = 0; i < channels; i++) {
        pcmp[i] = ld64(ld64(vb) + 8 * (uint64_t)i);
        memcpy((uint8_t *)pcm0 + i * pcmbytes, G(pcmp[i]), pcmbytes);
    }
    const uint64_t store0 = ld64(vb + 0x70), top0 = ld64(vb + 0x78);
    const uint64_t sp = c->sp;
    m0_native(c);
    const uint64_t rn = c->x[0];
    memcpy(vbn, G(vb), VB_SIZE);
    for (int i = 0; i < channels; i++)
        memcpy((uint8_t *)pcmn + i * pcmbytes, G(pcmp[i]), pcmbytes);
    const uint64_t topn = ld64(vb + 0x78);
    const int same_store = ld64(vb + 0x70) == store0 && topn >= top0 && topn - top0 < (1u << 20);
    uint8_t *localn = NULL;
    if (same_store) {
        localn = malloc((size_t)(topn - top0) + 1);
        memcpy(localn, G(store0 + top0), (size_t)(topn - top0));
    }
    /* the game's, from the same state */
    memcpy(G(vb), vb0, VB_SIZE);
    for (int i = 0; i < channels; i++)
        memcpy(G(pcmp[i]), (uint8_t *)pcm0 + i * pcmbytes, pcmbytes);
    c->sp = sp;
    c->x[0] = vb;
    c->x[1] = info;
    f_8e6b0_orig(c);
    if (!same_store || ld64(vb + 0x70) != store0) {
        /* the local store grew (a new chunk malloc'ed): its addresses differ between the runs */
        __atomic_add_fetch(&m0_skipped, 1, __ATOMIC_RELAXED);
    } else {
        /* where: 2 the vorbis_block (byte at), 3 a channel's PCM (float at),
         * 4 the local store (byte at) */
        int bad = 0, badch = -1;
        long at = -1;
        const uint8_t *vg = (const uint8_t *)G(vb);
        /* no return value compared: the game's code leaves a pointer in x0 (clang knew it
         * returns 0 and dropped it), and its only caller (_fetch_and_process_packet's bl at
         * 0x10009e880) overwrites x0 before reading it */
        for (int k = 0; k < VB_SIZE && !bad; k++)
            if (vbn[k] != vg[k])
                bad = 2, at = k;
        for (int i = 0; i < channels && !bad; i++) {
            const uint32_t *a = (const uint32_t *)((uint8_t *)pcmn + i * pcmbytes), *g = (const uint32_t *)G(pcmp[i]);
            for (long k = 0; k < n && !bad; k++)
                if (a[k] != g[k])
                    bad = 3, badch = i, at = k;
        }
        if (!bad && ld64(vb + 0x78) == topn) {
            const uint8_t *g = (const uint8_t *)G(store0 + top0);
            for (uint64_t k = 0; k < topn - top0 && !bad; k++)
                if (localn[k] != g[k])
                    bad = 4, at = (long)k;
        }
        const uint32_t k = __atomic_add_fetch(&m0_checked, 1, __ATOMIC_RELAXED);
        const uint32_t d = bad ? __atomic_add_fetch(&m0_differ, 1, __ATOMIC_RELAXED)
                               : __atomic_load_n(&m0_differ, __ATOMIC_RELAXED);
        if (bad && d <= 8)
            rt_log("[verify] mapping0_inverse differs (%d): n %ld, %d channels, channel %d, at %ld (native %#llx, game %#llx)\n",
                   bad, n, channels, badch, at, (unsigned long long)rn, (unsigned long long)c->x[0]);
        if (bad || (k & 0x3ff) == 0)
            rt_log("[verify] mapping0_inverse: %u checked, %u differ, %u skipped\n", k, d,
                   __atomic_load_n(&m0_skipped, __ATOMIC_RELAXED));
    }
    free(localn);
    free(pcm0);
    free(pcmn);
}
