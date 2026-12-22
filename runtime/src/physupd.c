/* ---- PhysicsManager::Update (0x9706d8) ---------------------------------------------------------
 * The game's function as tools/recomp/gen.py recompiles it (f_9706d8, copied as is: the same
 * operations, memory accesses and calls in the same order), with one change: its two scans of the
 * physics pools (12 buckets of pages of 64-slot words, a bit set in a word = a free slot) test the
 * slots one bit at a time, 64 steps a word whatever is in it; here a free slot goes on to the next
 * live one (or the word's end) at once, with the loop's registers (slot pointer or offset, index,
 * bit) as the game's loop leaves them there. The scans were ~half of the function's time in the
 * spark tower's climb.
 * Made from gen.py's output by: the body of f_9706d8 renamed phys_update, and its two tests
 *     L_970810:  fa = (x17 & x15);  if (fa != 0) goto L_9707fc;      (x14 slot, x16 index, x17 bit)
 *     L_9735fc:  fa = (x23 & x27);  if (fa != 0) goto L_9735ec;      (x28 offset, x23 bit)
 * replaced by the skips below ("PU:").
 * MINA_VERIFY_PHYSUPD=1 (a MINA_MEMTRACE build, run with MINA_NO_NATIVES=1
 * MINA_KEEP_NATIVES=4Game,LoadEvents,ycOggRead,PhysicsManager6Update so that every write is seen):
 * each call runs this one with its writes (its callees' too) logged with the bytes before, takes
 * them back, runs the game's code the same way and compares: every byte either wrote, after both,
 * and the registers. The game's outcome stays. A call that allocates or frees (the heap's state is
 * not in the log) keeps this one's outcome and counts as skipped. */
#include "funcs.h"
#include "thraudit.h"
#include "runtime.h"
#include <stdlib.h>
#include <string.h>

void f_9706d8_orig(Ctx *c);

#if defined(__vita__)
#include <psp2/kernel/processmgr.h>
static uint64_t pu_now_us(void) { return sceKernelGetProcessTimeWide(); }
#else
#include <time.h>
static uint64_t pu_now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}
#endif

/* the first live (clear) slot after slot p of a word of the free bitmap, 64: none */
static inline uint32_t pu_next_live(uint64_t freebits, uint32_t p)
{
    if (p >= 63)
        return 64;
    const uint64_t live = ~freebits & (~0ull << (p + 1));
    const uint32_t lo = (uint32_t)live, hi = (uint32_t)(live >> 32);
    if (lo)
        return (uint32_t)__builtin_ctz(lo);
    return hi ? 32 + (uint32_t)__builtin_ctz(hi) : 64;
}


/* MINA_PU_SLOW=1: each call's sub-calls, phases and loop counts timed; a call over 1 ms logged.
 * In Vita3K's speed mode a sub-call's time holds a limiter sleep (~1.3-1.5 ms, the emulated cost
 * of all the work since the last one) wherever the sleep falls: the per-site times are not the
 * sites' own costs, the call's instructions are */
static int pu_slow;
enum { PU_NSITE = 52 };
static const char *const pu_site_name[PU_NSITE] = {
    "ic@70",
    "f_977994",
    "f_2bdd18",
    "f_97777c",
    "f_9748c0",
    "f_96b63c",
    "f_977994",
    "f_97777c",
    "ic@1798",
    "f_7bdfe4",
    "ic@2207",
    "ic@2383",
    "f_7bdfe4",
    "ic@2804",
    "ic@2980",
    "f_97777c",
    "f_7bd5bc",
    "ic@3297",
    "ic@3553",
    "f_96bf2c",
    "ic@3733",
    "ic@3790",
    "ic@3844",
    "f_96b63c",
    "f_1f054c",
    "f_9748c0",
    "f_977994",
    "f_96ca64",
    "f_96cf90",
    "ic@4046",
    "f_96cf90",
    "f_96cf90",
    "f_97c47c",
    "f_97ea44",
    "f_97c47c",
    "f_97ea44",
    "f_96cf90",
    "f_96db3c",
    "f_96bf2c",
    "ic@4306",
    "f_1cb43c",
    "ic@4377",
    "ic@4480",
    "ic@4499",
    "ic@4510",
    "ic@4527",
    "ic@4536",
    "ic@4547",
    "f_9eb64",
    "f_9eb64",
    "f_977994",
    "f_9741b0"
};
static uint64_t pu_st[PU_NSITE], pu_tmark[5];
static uint32_t pu_sn[PU_NSITE], pu_star[PU_NSITE], pu_cnt[4];
/* pu_ci / pu_cn: each site's instructions (v3k_icount, the callee's whole work) and calls, summed
 * over all calls (logged per 512) */
static uint64_t pu_ci[PU_NSITE];
static uint32_t pu_cn[PU_NSITE];
#define PU_S0 const uint64_t pi0_ = pu_slow ? v3k_icount() : 0, pt0_ = pu_slow ? pu_now_us() : 0
#define PU_S1(k, tgt) do { if (pu_slow) { pu_st[k] += pu_now_us() - pt0_; pu_ci[k] += v3k_icount() - pi0_; \
        pu_cn[k]++; pu_sn[k]++; pu_star[k] = (uint32_t)(tgt); } } while (0)
#define PU_MARK(k) do { if (pu_slow && !pu_tmark[k]) pu_tmark[k] = pu_now_us(); } while (0)
#define PU_CNT(k) do { if (pu_slow) pu_cnt[k]++; } while (0)

#ifdef MINA_MEMTRACE
/* (a memory trace: in phase 3's loop each live slot's work a segment of its own, site 0xf0b000 and
 * the component, its ApplyMoveXY / ApplyMoveZ calls nested in it, 0xf0b001 / 0xf0b002: which
 * components' work shares words; memtrace.py TRACE pslot) */
void mt_enter(uint32_t site, int kind, uint64_t obj, uint64_t sp);
void mt_leave(int kind);
static int pmt_open;
#define PMT_SLOT(o) do { if (pmt_open) mt_leave(0); mt_enter(0xf0b000u, 0, (o), sp); pmt_open = 1; } while (0)
#define PMT_SLOT_END() do { if (pmt_open) { mt_leave(0); pmt_open = 0; } } while (0)
#define PMT_IN(k, o) mt_enter(0xf0b000u + (k), 0, (o), sp)
#define PMT_OUT() mt_leave(0)
#else
#define PMT_SLOT(o) ((void)0)
#define PMT_SLOT_END() ((void)0)
#define PMT_IN(k, o) ((void)0)
#define PMT_OUT() ((void)0)
#endif

static void phys_update(Ctx *c)
{
    uint8_t *const gm = g_mem; (void)gm;
    uint64_t x0 = 0, x1 = 0, x2 = c->x[2], x3 = c->x[3], x4 = c->x[4], x5 = 0, x6 = 0, x8 = 0, x9 = 0, x10 = 0, x11 = 0, x12 = 0, x13 = 0, x14 = 0, x15 = 0, x16 = 0, x17 = 0, x19 = 0, x20 = 0, x21 = 0, x22 = 0, x23 = 0, x24 = 0, x25 = 0, x26 = 0, x27 = 0, x28 = 0, x29 = c->x[29], x30 = c->x[30];
    uint64_t sp = c->sp;
    V128 v0 = vzero(), v1 = vzero(), v2 = vzero(), v3 = vzero(), v4 = c->v[4], v5 = c->v[5], v6 = c->v[6], v7 = c->v[7], v8 = vzero(), v9 = vzero(), v10 = vzero(), v11 = vzero(), v12 = vzero(), v13 = vzero(), v14 = vzero(), v15 = vzero(), v16 = vzero(), v17 = vzero(), v18 = vzero(), v19 = vzero(), v20 = vzero(), v21 = vzero(), v22 = vzero(), v23 = vzero(), v24 = vzero(), v25 = vzero(), v26 = vzero(), v27 = vzero(), v28 = vzero(), v29 = vzero(), v30 = vzero(), v31 = vzero();
    uint64_t fa = 0, fb = 0; double fda = 0, fdb = 0; float ffa = 0, ffb = 0; uint32_t nzcv = 0;
    (void)fa; (void)fb; (void)fda; (void)fdb; (void)ffa; (void)ffb; (void)nzcv;
    sp = (sp - 160);
    { uint64_t ea_ = (sp + 144);
    ST64(ea_, x29);
    ST64((ea_ + 8), x30);
    }
    x29 = sp + 0x90ull;
    x9 = (uint32_t)(0x2cd0u);
    x16 = 0x1d98000ull;
    x16 = LD64((x16 + 280));
    { uint64_t t_ = x16;
    x30 = 0x1970714ull;
    c->sp = sp;
    static const GuestFunc *ic_; PU_S0; RT_CALL_IC(c, t_, ic_); PU_S1(0, t_); }
    x0 = c->x[0]; x1 = c->x[1]; v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    sp = sp - 0x2000ull;
    sp = sp - 0xcd0ull;
    x8 = 0x1d98000ull;
    x8 = LD64((x8 + 304));
    x8 = LD64((x8));
    ST64((x29 - 168), x8);
    ST64((sp + 184), x0);
    x8 = (uint32_t)(LD8((x0 + 56)));
    if ((uint32_t)x8 == 0) goto L_973f94;
    x8 = 0x0ull;
    x10 = sp + 0x3c0ull;
    x9 = (uint32_t)(0x28e8u);
    x9 = x10 + x9;
    ST64((sp + 64), x9);
    x9 = (uint32_t)(0x28dcu);
    x9 = x10 + x9;
    ST64((sp + 152), x9);
    v0 = vop_movi(0x0ull, 1);
    x9 = (uint32_t)(0xff7fu);
    x9 = (uint32_t)(((uint32_t)x9 & 0xffffu) | 0xe1ff0000u);
    v1 = vop_movi(0x3f0000003f000000ull, 0);
    v2 = vset_u32(0x3f000000u) /* 0.5 */;
    goto L_97077c;
L_970770:
    x8 = x8 + 0x1ull;
    fa = x8; fb = 0xcull;
    if (fa == fb) goto L_970934;
L_97077c:
    x10 = LD64((sp + 184));
    x10 = x10 + ((uint64_t)(x8 << 5));
    x11 = LD64((x10 + 360));
    if (x11 == 0) goto L_970770;
    x12 = LD64((sp + 184));
    x16 = (uint32_t)(LD32((x12 + 740)));
    if ((uint32_t)x16 == 0) goto L_970770;
    x10 = LD64((x10 + 352));
    x11 = x10 + ((uint64_t)(x11 << 3));
    x15 = (uint32_t)(0x1u);
    goto L_9707b4;
L_9707a8:
    x10 = x10 + 0x8ull;
    fa = x10; fb = x11;
    if (fa == fb) goto L_970770;
L_9707b4:
    if ((uint32_t)x15 == 0) goto L_9707a8;
    x12 = (uint32_t)(0x0u);
    x13 = LD64((x10));
    x14 = LD64((x13 + 32));
    goto L_9707e0;
L_9707c8:
    x15 = LD64((sp + 184));
    x16 = (uint32_t)(LD32((x15 + 740)));
L_9707d0:
    x12 = (uint32_t)((uint32_t)x12 + 0x1u);
    x15 = x16;
    fa = (uint32_t)x12; fb = (uint32_t)x16;
    if ((uint32_t)fa == (uint32_t)fb) goto L_9707a8;
L_9707e0:
    x15 = LD64((x13));
    x15 = LD64((x15 + ((uint64_t)(uint32_t)x12 << 3)));
    fa = x15; fb = 0x1ull;
    if (cond_holds(flags_add64(fa, fb), 0)) goto L_97092c;
    x16 = (uint32_t)(0x0u);
    x17 = (uint32_t)(0x1u);
    goto L_970810;
L_9707fc:
    x16 = (uint32_t)((uint32_t)x16 + 0x1u);
    x14 = x14 + 0x40ull;
    x17 = (uint64_t)((x17 & 0x7fffffffffffffffull) << 1);
    fa = (uint32_t)x16; fb = 0x40u;
    if ((uint32_t)fa == (uint32_t)fb) goto L_9707c8;
L_970810:
    if (x17 & x15) {
        /* PU: the free slots from here to the next live one (or the word's end) at once */
        const uint32_t q_ = pu_next_live(x15, (uint32_t)x16);
        x14 = x14 + ((uint64_t)(q_ - (uint32_t)x16) << 6);
        x16 = q_;
        x17 = q_ < 64 ? 1ull << q_ : 0;
        if (q_ == 64) {
            fa = 0x40u; fb = 0x40u;
            goto L_9707c8;
        }
    }
    PU_CNT(0);
    x1 = (uint32_t)(LD32((x14 + 56)));
    if (((x1 >> 20) & 1)) goto L_9707fc;
    x0 = LD64((x14 + 32));
    x2 = (uint32_t)(LD8((x0 + 188)));
    if ((uint32_t)x2 != 0) goto L_970830;
    ST32((x0 + 180), 0u);
L_970830:
    ST8((x0 + 188), 0u);
    x2 = (uint32_t)(LD32((x0 + 440)));
    ST32((x0 + 444), (uint32_t)x2);
    x2 = x0 + 0x180ull;
    ST32((x0 + 448), 0u);
    ST64((x0 + 496), 0);
    { uint64_t ea_ = (x0 + 384);
    ST128(ea_, v0);
    ST128((ea_ + 16), v0);
    }
    ST128((x0 + 416), v0);
    ST128((x2 + 44), v0);
    x2 = (uint32_t)(LD8((x0 + 492)));
    ST8((x0 + 504), (uint32_t)x2);
    x2 = (uint32_t)(LD32((x0 + 452)));
    x3 = (uint32_t)((uint32_t)(((uint32_t)x2 >> 26) & 0x3fu));
    x2 = (uint32_t)(((uint32_t)x2 & (uint32_t)x9));
    x2 = (uint32_t)((uint32_t)(((uint32_t)x2 & 0xf7ffffffu) | (((uint32_t)x3 & 0x1u) << 27)));
    x3 = LD64((x0 + 248));
    ST32((x0 + 452), (uint32_t)x2);
    ST32((x3 + 56), (uint32_t)x2);
    x2 = LD64((x0 + 296));
    if (x2 == 0) goto L_9708a0;
L_970880:
    x3 = LD64((x2 + 8));
    x4 = (uint32_t)(LD32((x3 + 120)));
    ST32((x3 + 124), (uint32_t)x4);
    { uint64_t ea_ = (x3 + 64);
    ST128(ea_, v0);
    ST128((ea_ + 16), v0);
    }
    ST128((x3 + 96), v0);
    ST128((x3 + 108), v0);
    x2 = LD64((x2 + 24));
    if (x2 != 0) goto L_970880;
L_9708a0:
    if (((x1 >> 1) & 1)) goto L_9707fc;
    x1 = x0 + 0x94ull;
    v3 = vset_u32(LD32((x0 + 152)));
    x2 = LD64((x0 + 156));
    ST64((x0 + 168), x2);
    x2 = (uint32_t)(LD32((x0 + 164)));
    ST32((x0 + 176), (uint32_t)x2);
    v4 = vset_u32(LD32((x0 + 164)));
    v5 = vset_u32(LD32((x0 + 128)));
    v6 = vset_u32(LD32((x0 + 180)));
    v7 = vset_u32(LD32((x0 + 144)));
    v7 = vop_ins_elem(v7, v6, 1, 0, 32);
    v16 = vop_orr(v6, v6, 8, 16);
    { uint64_t ea_ = x1;
    v16 = vop_ins_gen(v16, LD32(ea_ + 0), 1, 32);
    }
    v7 = vop_fmul(v7, v16, 32, 2);
    v3 = vset_f32(v6.f[0] * v3.f[0]);
    v7 = vop_fmul(v7, v1, 32, 2);
    v3 = vset_f32(v3.f[0] * v2.f[0]);
    v16 = vset_u64(LD64((x0 + 156)));
    v16 = vop_fadd(v7, v16, 32, 2);
    v4 = vset_f32(v3.f[0] + v4.f[0]);
    v17 = vset_u64(LD64((x0 + 120)));
    v17 = vop_fadd(v16, v17, 32, 2);
    v5 = vset_f32(v4.f[0] + v5.f[0]);
    v17 = vop_fmul_elem(v17, v6, 0, 32, 2);
    v5 = vset_f32(v6.f[0] * v5.f[0]);
    ST64((x0 + 132), v17.d[0]);
    ST32((x0 + 140), v5.s[0]);
    v5 = vop_fadd(v7, v16, 32, 2);
    ST64((x0 + 156), v5.d[0]);
    v3 = vset_f32(v3.f[0] + v4.f[0]);
    ST32((x0 + 164), v3.s[0]);
    ST64((x0 + 120), 0);
    ST32((x0 + 128), 0u);
    goto L_9707fc;
L_97092c:
    x14 = x14 + 0x1000ull;
    goto L_9707d0;
L_970934:
    PU_MARK(1);
    x8 = LD64((sp + 184));
    x19 = LD64((x8 + 744));
    if (x19 == 0) goto L_971ae0;
    x22 = 0x14ull;
    x22 = (x22 & 0xffff0000ffffffffull) | 0x200000000000ull;
    x8 = (uint32_t)(0x28e8u);
    x9 = sp + 0x3c0ull;
    x8 = x9 + x8;
    ST64((sp + 112), x8);
    x8 = sp + 0x1b8ull;
    x8 = x8 + 0xcull;
    ST64((sp + 128), x8);
    v8 = vset_u32(0x3f000000u) /* 0.5 */;
    v9 = vop_movi(0x3f0000003f000000ull, 0);
    x27 = (uint32_t)(0xcccdu);
    x27 = (uint32_t)(((uint32_t)x27 & 0xffffu) | 0x3d4c0000u);
    v12 = vop_movi(0x0ull, 0);
    x26 = (uint32_t)(0x28u);
    goto L_9709f4;
L_970980:
    x8 = LD64((x23));
    x8 = LD64((x8 + 296));
    x8 = LD64((x8 + 8));
    x8 = LD64((x8 + 32));
    ST64((x8 + 12), v12.d[0]);
    ST32((x8 + 20), 0u);
    x8 = LD64((x23 + 8));
    x8 = LD64((x8 + 296));
    x8 = LD64((x8 + 8));
    x8 = LD64((x8 + 32));
    ST64((x8 + 12), v12.d[0]);
    ST32((x8 + 20), 0u);
    x8 = LD64((x23 + 16));
    x8 = LD64((x8 + 296));
    x8 = LD64((x8 + 8));
    x8 = LD64((x8 + 32));
    ST64((x8 + 12), v12.d[0]);
    ST32((x8 + 20), 0u);
    x8 = LD64((x23 + 24));
    x8 = LD64((x8 + 296));
    x8 = LD64((x8 + 8));
    x8 = LD64((x8 + 32));
    ST64((x8 + 12), v12.d[0]);
    ST32((x8 + 20), 0u);
L_9709e0:
    x0 = sp + 0x3c0ull;
    x30 = 0x19709e8ull;
    c->x[0] = x0; c->x[1] = x1; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->v[5] = v5; c->v[6] = v6; c->v[7] = v7; c->sp = sp;
    { PU_S0; f_977994(c); PU_S1(1, 0); }
    x0 = c->x[0]; x1 = c->x[1]; v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    v12 = vop_movi(0x0ull, 0);
L_9709ec:
    x19 = LD64((x19 + 24));
    if (x19 == 0) goto L_971ae0;
L_9709f4:
    PU_CNT(1);
    x8 = LD64((x19 + 8));
    x20 = LD64((x8));
    if (x20 == 0) goto L_9709ec;
    x23 = LD64((x8 + 8));
    if (x23 == 0) goto L_9709ec;
    x8 = LD64((x20 + 296));
    if (x8 == 0) goto L_970a14;
    x8 = LD64((x8 + 8));
L_970a14:
    x9 = (uint32_t)(LD32((x8 + 24)));
    fa = (uint32_t)x9; fb = 0x9u;
    if ((uint32_t)fa == (uint32_t)fb) goto L_970a64;
    fa = (uint32_t)x9; fb = 0x8u;
    if ((uint32_t)fa == (uint32_t)fb) goto L_970b00;
    fa = (uint32_t)x9; fb = 0x4u;
    if ((uint32_t)fa != (uint32_t)fb) goto L_970b1c;
    x9 = LD64((x8 + 32));
    v2 = vset_u64(LD64((x9)));
    v11 = vset_u32(LD32((x9 + 8)));
    v6 = vset_u64(LD64((x9 + 12)));
    v5 = vset_u32(LD32((x9 + 20)));
    x9 = LD64((x8));
    if (x9 == 0) goto L_970adc;
L_970a4c:
    v0 = vset_u64(LD64((x9 + 320)));
    v1 = vset_u32(LD32((x9 + 328)));
    v2 = vop_fadd(v2, v0, 32, 2);
    ST128((sp + 224), v2);
    v11 = vset_f32(v11.f[0] + v1.f[0]);
    goto L_970b40;
L_970a64:
    x9 = LD64((x8 + 32));
    v0 = vset_u32(LD32((x9 + 32)));
    v1 = vset_u32(LD32((x9 + 8)));
    ffa = v1.f[0]; ffb = v0.f[0];
    v2 = vset_u32((ffa < ffb) ? v1.s[0] : v0.s[0]);
    v0 = vset_u32((ffa > ffb) ? v1.s[0] : v0.s[0]);
    v1 = vset_u32(LD32((x9 + 20)));
    ffa = v1.f[0]; ffb = v2.f[0];
    v2 = vset_u32((ffa < ffb) ? v1.s[0] : v2.s[0]);
    ffa = v1.f[0]; ffb = v0.f[0];
    v0 = vset_u32((ffa > ffb) ? v1.s[0] : v0.s[0]);
    v0 = vset_f32(v0.f[0] - v2.f[0]);
    v5 = vset_f32(v0.f[0] * v8.f[0]);
    v11 = vset_f32(v2.f[0] + v5.f[0]);
    v0 = vset_u64(LD64((x9 + 24)));
    v1 = vset_u64(LD64((x9)));
    v2 = vop_fcmgt(v0, v1, 32, 2);
    v2 = vop_bsl(v2, v1, v0, 1);
    v3 = vop_fcmgt(v1, v0, 32, 2);
    v0 = vop_bit(v0, v1, v3, 1);
    v1 = vset_u64(LD64((x9 + 12)));
    v3 = vop_fcmgt(v2, v1, 32, 2);
    v2 = vop_bit(v2, v1, v3, 1);
    v3 = vop_fcmgt(v1, v0, 32, 2);
    v0 = vop_bit(v0, v1, v3, 1);
    v0 = vop_fsub(v0, v2, 32, 2);
    v6 = vop_fmul(v0, v9, 32, 2);
    v2 = vop_fadd(v2, v6, 32, 2);
    x9 = LD64((x8));
    if (x9 != 0) goto L_970a4c;
L_970adc:
    x9 = (uint32_t)(LD32((x8 + 40)));
    fa = (uint32_t)x9; fb = 0x9u;
    if (cond_holds(flags_add32((uint32_t)fa, (uint32_t)fb), 11)) goto L_970b3c;
    v0 = vset_u64(LD64((x8 + 48)));
    v2 = vop_fadd(v2, v0, 32, 2);
    ST128((sp + 224), v2);
    v0 = vop_movi(0x0ull, 0);
    v11 = vset_f32(v11.f[0] + v0.f[0]);
    goto L_970b40;
L_970b00:
    x9 = LD64((x8 + 32));
    v2 = vset_u64(LD64((x9)));
    { uint64_t ea_ = (x9 + 8);
    v11 = vset_u32(LD32(ea_));
    v5 = vset_u32(LD32((ea_ + 4)));
    }
    v6 = vop_dup_elem(v5, 0, 32, 2);
    x9 = LD64((x8));
    if (x9 != 0) goto L_970a4c;
    goto L_970adc;
L_970b1c:
    x9 = (uint32_t)(0xfe7fffffu);
    v6 = vop_dup_gen(x9, 32, 2);
    v11 = vop_movi(0x0ull, 0);
    v2 = vop_movi(0x0ull, 0);
    v5 = vset_u32((uint32_t)x9);
    x9 = LD64((x8));
    if (x9 != 0) goto L_970a4c;
    goto L_970adc;
L_970b3c:
    ST128((sp + 224), v2);
L_970b40:
    v10 = vop_dup_elem(v6, 1, 32, 1);
    x9 = LD64((x23));
    x8 = LD64((x20 + 320));
    x10 = (uint32_t)(LD32((x20 + 328)));
    ST32((x9 + 328), (uint32_t)x10);
    ST64((x9 + 320), x8);
    x8 = x20;
    { uint64_t ea_ = (x8 + 132);
    x10 = LD64(ea_);
    x8 = (x8 + 132);
    }
    x11 = (uint32_t)(LD32((x8 + 8)));
    ST32((x9 + 140), (uint32_t)x11);
    ST64((x9 + 132), x10);
    x10 = 0x6043000ull;
    x10 = x10 + 0xf60ull;
    v1 = vset_u64(LD64((x10)));
    v2 = vset_u32(LD32((x10 + 8)));
    v0 = vset_u32((uint32_t)x27);
    v0 = vset_f32(v6.f[0] + v0.f[0]);
    v1 = vop_fmul_elem(v1, v0, 0, 32, 2);
    v2 = vset_f32(v2.f[0] * v0.f[0]);
    v1 = vop_fadd(v1, v12, 32, 2);
    v3 = vop_movi(0x0ull, 0);
    v2 = vset_f32(v2.f[0] + v3.f[0]);
    v3 = vset_u32(LD32((x8 + 460)));
    v3 = vset_f32(v10.f[0] - v3.f[0]);
    x10 = LD64((x9 + 296));
    x10 = LD64((x10 + 8));
    x11 = LD64((x10 + 32));
    ST64((x11), v1.d[0]);
    ST32((x11 + 8), v2.s[0]);
    ST32((x11 + 12), (uint32_t)x27);
    { uint64_t ea_ = (x11 + 16);
    ST32(ea_, v3.s[0]);
    ST32((ea_ + 4), v5.s[0]);
    }
    { uint64_t ea_ = (x10 + 8);
    ST64(ea_, 0);
    ST64((ea_ + 8), 0);
    }
    x10 = LD64((x10));
    if (x10 == 0) goto L_970c0c;
    { uint64_t ea_ = (x10 + 456);
    ST64(ea_, 0);
    ST64((ea_ + 8), 0);
    }
    x11 = LD64((x10 + 296));
    if (x11 == 0) goto L_970bf8;
    x12 = x10 + 0x1c8ull;
    v1 = vop_movi(0x0ull, 1);
L_970bdc:
    x13 = LD64((x11 + 8));
    v2 = LD128((x13 + 8));
    v1 = vop_orr(v1, v2, 8, 16);
    x11 = LD64((x11 + 24));
    if (x11 != 0) goto L_970bdc;
    ST128((x12), v1);
    x11 = v1.d[0];
L_970bf8:
    x12 = LD64((x10 + 248));
    ST64((x12 + 40), x11);
    x11 = LD64((x10 + 464));
    x10 = LD64((x10 + 248));
    ST64((x10 + 48), x11);
L_970c0c:
    x28 = x20 + 0x140ull;
    x10 = (uint32_t)(LD32((x9 + 452)));
    x10 = (uint32_t)(((uint32_t)x10 & 0xfffffffeu));
    ST32((x9 + 452), (uint32_t)x10);
    x9 = LD64((x9 + 248));
    ST32((x9 + 56), (uint32_t)x10);
    x9 = LD64((x23 + 8));
    x10 = LD64((x28));
    x11 = (uint32_t)(LD32((x28 + 8)));
    ST32((x9 + 328), (uint32_t)x11);
    ST64((x9 + 320), x10);
    x10 = LD64((x8));
    x11 = (uint32_t)(LD32((x8 + 8)));
    ST32((x9 + 140), (uint32_t)x11);
    ST64((x9 + 132), x10);
    x10 = 0x6043000ull;
    x10 = x10 + 0xf6cull;
    v2 = vset_u64(LD64((x10)));
    v3 = vset_u32(LD32((x10 + 8)));
    v1 = vset_u32((uint32_t)x27);
    v1 = vset_f32(v10.f[0] + v1.f[0]);
    v2 = vop_fmul_elem(v2, v1, 0, 32, 2);
    v3 = vset_f32(v3.f[0] * v1.f[0]);
    v2 = vop_fadd(v2, v12, 32, 2);
    v4 = vop_movi(0x0ull, 0);
    v3 = vset_f32(v3.f[0] + v4.f[0]);
    v4 = vset_u32(LD32((x20 + 592)));
    v4 = vset_f32(v6.f[0] - v4.f[0]);
    x10 = LD64((x9 + 296));
    x10 = LD64((x10 + 8));
    x11 = LD64((x10 + 32));
    ST64((x11), v2.d[0]);
    ST32((x11 + 8), v3.s[0]);
    ST32((x11 + 12), v4.s[0]);
    ST32((x11 + 16), (uint32_t)x27);
    ST32((x11 + 20), v5.s[0]);
    { uint64_t ea_ = (x10 + 8);
    ST64(ea_, 0);
    ST64((ea_ + 8), 0);
    }
    x10 = LD64((x10));
    if (x10 == 0) goto L_970cec;
    { uint64_t ea_ = (x10 + 456);
    ST64(ea_, 0);
    ST64((ea_ + 8), 0);
    }
    x11 = LD64((x10 + 296));
    if (x11 == 0) goto L_970cd8;
    x12 = x10 + 0x1c8ull;
    v2 = vop_movi(0x0ull, 1);
L_970cbc:
    x13 = LD64((x11 + 8));
    v3 = LD128((x13 + 8));
    v2 = vop_orr(v2, v3, 8, 16);
    x11 = LD64((x11 + 24));
    if (x11 != 0) goto L_970cbc;
    ST128((x12), v2);
    x11 = v2.d[0];
L_970cd8:
    x12 = LD64((x10 + 248));
    ST64((x12 + 40), x11);
    x11 = LD64((x10 + 464));
    x10 = LD64((x10 + 248));
    ST64((x10 + 48), x11);
L_970cec:
    x10 = (uint32_t)(LD32((x9 + 452)));
    x10 = (uint32_t)(((uint32_t)x10 & 0xfffffffeu));
    ST32((x9 + 452), (uint32_t)x10);
    x9 = LD64((x9 + 248));
    ST32((x9 + 56), (uint32_t)x10);
    x9 = LD64((x23 + 16));
    x10 = LD64((x28));
    x11 = (uint32_t)(LD32((x28 + 8)));
    ST32((x9 + 328), (uint32_t)x11);
    ST64((x9 + 320), x10);
    x10 = LD64((x8));
    x11 = (uint32_t)(LD32((x8 + 8)));
    ST32((x9 + 140), (uint32_t)x11);
    ST64((x9 + 132), x10);
    x10 = 0x6043000ull;
    x10 = x10 + 0xf78ull;
    v2 = vset_u64(LD64((x10)));
    v3 = vset_u32(LD32((x10 + 8)));
    v2 = vop_fmul_elem(v2, v0, 0, 32, 2);
    v0 = vset_f32(v3.f[0] * v0.f[0]);
    v2 = vop_fadd(v2, v12, 32, 2);
    v3 = vop_movi(0x0ull, 0);
    v0 = vset_f32(v0.f[0] + v3.f[0]);
    v3 = vset_u32(LD32((x20 + 592)));
    v3 = vset_f32(v10.f[0] - v3.f[0]);
    x10 = LD64((x9 + 296));
    x10 = LD64((x10 + 8));
    x11 = LD64((x10 + 32));
    ST64((x11), v2.d[0]);
    ST32((x11 + 8), v0.s[0]);
    ST32((x11 + 12), (uint32_t)x27);
    ST32((x11 + 16), v3.s[0]);
    ST32((x11 + 20), v5.s[0]);
    { uint64_t ea_ = (x10 + 8);
    ST64(ea_, 0);
    ST64((ea_ + 8), 0);
    }
    x10 = LD64((x10));
    if (x10 == 0) goto L_970dc0;
    { uint64_t ea_ = (x10 + 456);
    ST64(ea_, 0);
    ST64((ea_ + 8), 0);
    }
    x11 = LD64((x10 + 296));
    if (x11 == 0) goto L_970dac;
    x12 = x10 + 0x1c8ull;
    v0 = vop_movi(0x0ull, 1);
L_970d90:
    x13 = LD64((x11 + 8));
    v2 = LD128((x13 + 8));
    v0 = vop_orr(v0, v2, 8, 16);
    x11 = LD64((x11 + 24));
    if (x11 != 0) goto L_970d90;
    ST128((x12), v0);
    x11 = v0.d[0];
L_970dac:
    x12 = LD64((x10 + 248));
    ST64((x12 + 40), x11);
    x11 = LD64((x10 + 464));
    x10 = LD64((x10 + 248));
    ST64((x10 + 48), x11);
L_970dc0:
    x10 = (uint32_t)(LD32((x9 + 452)));
    x10 = (uint32_t)(((uint32_t)x10 & 0xfffffffeu));
    ST32((x9 + 452), (uint32_t)x10);
    x9 = LD64((x9 + 248));
    ST32((x9 + 56), (uint32_t)x10);
    x9 = LD64((x23 + 24));
    x10 = LD64((x28));
    x11 = (uint32_t)(LD32((x28 + 8)));
    ST32((x9 + 328), (uint32_t)x11);
    ST64((x9 + 320), x10);
    x10 = LD64((x8));
    x8 = (uint32_t)(LD32((x8 + 8)));
    ST32((x9 + 140), (uint32_t)x8);
    ST64((x9 + 132), x10);
    x8 = 0x6043000ull;
    x8 = x8 + 0xf84ull;
    v0 = vset_u64(LD64((x8)));
    v2 = vset_u32(LD32((x8 + 8)));
    v0 = vop_fmul_elem(v0, v1, 0, 32, 2);
    v1 = vset_f32(v2.f[0] * v1.f[0]);
    v0 = vop_fadd(v0, v12, 32, 2);
    v2 = vop_movi(0x0ull, 0);
    v1 = vset_f32(v1.f[0] + v2.f[0]);
    v2 = vset_u32(LD32((x20 + 592)));
    { uint64_t ea_ = (sp + 240);
    ST128(ea_, v5);
    ST128((ea_ + 16), v6);
    }
    v2 = vset_f32(v6.f[0] - v2.f[0]);
    x8 = LD64((x9 + 296));
    x8 = LD64((x8 + 8));
    x10 = LD64((x8 + 32));
    ST64((x10), v0.d[0]);
    ST32((x10 + 8), v1.s[0]);
    ST32((x10 + 12), v2.s[0]);
    ST32((x10 + 16), (uint32_t)x27);
    ST32((x10 + 20), v5.s[0]);
    { uint64_t ea_ = (x8 + 8);
    ST64(ea_, 0);
    ST64((ea_ + 8), 0);
    }
    x8 = LD64((x8));
    if (x8 == 0) goto L_970e98;
    { uint64_t ea_ = (x8 + 456);
    ST64(ea_, 0);
    ST64((ea_ + 8), 0);
    }
    x10 = LD64((x8 + 296));
    if (x10 == 0) goto L_970e84;
    x11 = x8 + 0x1c8ull;
    v0 = vop_movi(0x0ull, 1);
L_970e68:
    x12 = LD64((x10 + 8));
    v1 = LD128((x12 + 8));
    v0 = vop_orr(v0, v1, 8, 16);
    x10 = LD64((x10 + 24));
    if (x10 != 0) goto L_970e68;
    ST128((x11), v0);
    x10 = v0.d[0];
L_970e84:
    x11 = LD64((x8 + 248));
    ST64((x11 + 40), x10);
    x10 = LD64((x8 + 464));
    x8 = LD64((x8 + 248));
    ST64((x8 + 48), x10);
L_970e98:
    x8 = (uint32_t)(LD32((x9 + 452)));
    x8 = (uint32_t)(((uint32_t)x8 & 0xfffffffeu));
    ST32((x9 + 452), (uint32_t)x8);
    x9 = LD64((x9 + 248));
    ST32((x9 + 56), (uint32_t)x8);
    x0 = sp + 0x3c0ull;
    x1 = x20;
    x30 = 0x1970eb8ull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[3] = x3; c->x[4] = x4; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->v[5] = v5; c->v[6] = v6; c->v[7] = v7; c->sp = sp;
    { PU_S0; f_2bdd18(c); PU_S1(2, 0); }
    x8 = LD64((sp + 112));
    x9 = (uint32_t)(0x1u);
    ST8((x8), (uint32_t)x9);
    v0 = vset_u32(LD32((x20 + 328)));
    v1 = vop_movi(0x0ull, 0);
    { uint64_t ea_ = (sp + 240);
    v2 = LD128(ea_);
    v5 = LD128((ea_ + 16));
    }
    v1 = vset_f32(v2.f[0] + v1.f[0]);
    v2 = vset_u32(LD32((x20 + 140)));
    v2 = vset_f32(v0.f[0] + v2.f[0]);
    v3 = vset_u64(LD64((x20 + 320)));
    x8 = (uint32_t)(0xcccdu);
    x8 = (uint32_t)(((uint32_t)x8 & 0xffffu) | 0x3dcc0000u);
    v4 = vop_dup_gen(x8, 32, 2);
    v4 = vop_fadd(v5, v4, 32, 2);
    v5 = vset_u64(LD64((x20 + 132)));
    v5 = vop_fadd(v3, v5, 32, 2);
    v6 = vop_fsub(v3, v4, 32, 2);
    v7 = vop_fsub(v5, v4, 32, 2);
    v16 = vop_fcmgt(v7, v6, 32, 2);
    v6 = vop_bif(v6, v7, v16, 1);
    v7 = vset_f32(v0.f[0] - v1.f[0]);
    v16 = vset_f32(v2.f[0] - v1.f[0]);
    ffa = v7.f[0]; ffb = v16.f[0];
    v7 = vset_u32((ffa < ffb) ? v7.s[0] : v16.s[0]);
    v0 = vset_f32(v0.f[0] + v1.f[0]);
    v1 = vset_f32(v1.f[0] + v2.f[0]);
    ffa = v0.f[0]; ffb = v1.f[0];
    v0 = vset_u32((ffa < ffb) ? v1.s[0] : v0.s[0]);
    v0 = vset_f32(v0.f[0] - v7.f[0]);
    v0 = vset_f32(v0.f[0] * v8.f[0]);
    ST32((sp + 316), v0.s[0]);
    v1 = vop_fadd(v3, v4, 32, 2);
    v2 = vop_fadd(v4, v5, 32, 2);
    v3 = vop_fcmgt(v2, v1, 32, 2);
    v1 = vop_bit(v1, v2, v3, 1);
    v1 = vop_fsub(v1, v6, 32, 2);
    v1 = vop_fmul(v1, v9, 32, 2);
    x8 = sp + 0x35ull;
    ST64((x8 + 255), v1.d[0]);
    v1 = vop_fadd(v6, v1, 32, 2);
    ST64((sp + 296), v1.d[0]);
    v0 = vset_f32(v7.f[0] + v0.f[0]);
    ST32((sp + 304), v0.s[0]);
    x8 = (uint32_t)(0x4u);
    ST32((sp + 400), (uint32_t)x8);
    x8 = sp + 0x128ull;
    ST64((sp + 408), x8);
    x0 = sp + 0x3c0ull;
    x30 = 0x1970f7cull;
    c->x[0] = x0; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->v[5] = v5; c->v[6] = v6; c->v[7] = v7; c->sp = sp;
    { PU_S0; f_97777c(c); PU_S1(3, 0); }
    { uint64_t ea_ = (x20 + 264);
    uint64_t l1_ = LD64(ea_), l2_ = LD64((ea_ + 8));
    x0 = l1_;
    x8 = l2_;
    }
    x3 = (uint32_t)(LD32((x8 + 348)));
    x8 = x22 + 0x3ull;
    ST64((sp + 440), x8);
    x8 = (uint32_t)(0x1400u);
    ST32((sp + 448), (uint32_t)x8);
    x8 = sp + 0x190ull;
    ST64((sp + 456), x8);
    x2 = sp + 0x1b8ull;
    v0 = vop_movi(0x0ull, 0);
    v1 = vop_movi(0x0ull, 0);
    v2 = vop_movi(0x0ull, 0);
    x4 = sp + 0x3c0ull;
    x1 = (uint32_t)(0x1u);
    x5 = (uint32_t)(0x1u);
    x30 = 0x1970fbcull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[3] = x3; c->x[4] = x4; c->x[5] = x5; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->sp = sp;
    { PU_S0; f_9748c0(c); PU_S1(4, 0); }
    x1 = c->x[1]; v0 = c->v[0]; v1 = c->v[1]; v3 = c->v[3];
    x8 = LD64((sp + 6208));
    v2 = LD128((sp + 256));
    if (x8 == 0) goto L_970980;
    x25 = 0x0ull;
    x24 = x20 + 0x144ull;
    { uint64_t ea_ = (sp + 224);
    v1 = LD128(ea_);
    v0 = LD128((ea_ + 16));
    }
    v13 = vop_fsub(v1, v2, 32, 2);
    v26 = vset_f32(v11.f[0] - v0.f[0]);
    v15 = vop_fadd(v1, v2, 32, 2);
    v11 = vset_f32(v11.f[0] + v0.f[0]);
    v0 = vop_dup_elem(v1, 1, 32, 1);
    v12 = vset_f32(v0.f[0] + v10.f[0]);
    v10 = vset_f32(v0.f[0] - v10.f[0]);
    ST32((sp + 136), v26.s[0]);
    goto L_971014;
L_970ff8:
    x8 = LD64((x9 + 8));
    x8 = LD64((x8 + 32));
    ST64((x8 + 16), 0);
    ST32((x8 + 12), 0u);
L_971008:
    x25 = x25 + 0x1ull;
    fa = x25; fb = 0x4ull;
    if (fa == fb) goto L_9709e0;
L_971014:
    x21 = LD64((x23 + (x25 << 3)));
    x9 = LD64((x21 + 296));
    if (x9 == 0) goto L_971028;
    x8 = LD64((x9 + 8));
    goto L_97102c;
L_971028:
    x8 = 0x0ull;
L_97102c:
    x10 = (uint32_t)(LD32((x8 + 24)));
    fa = (uint32_t)x10; fb = 0x9u;
    if ((uint32_t)fa == (uint32_t)fb) goto L_9711e0;
    fa = (uint32_t)x10; fb = 0x8u;
    if ((uint32_t)fa == (uint32_t)fb) goto L_971078;
    fa = (uint32_t)x10; fb = 0x4u;
    if ((uint32_t)fa != (uint32_t)fb) goto L_97125c;
    x10 = LD64((x8 + 32));
    v0 = vset_u64(LD64((x10)));
    v5 = vset_u32(LD32((x10 + 8)));
    v6 = vset_u64(LD64((x10 + 12)));
    v4 = vset_u32(LD32((x10 + 20)));
    x10 = LD64((x8));
    if (x10 == 0) goto L_971090;
L_971064:
    v1 = vset_u64(LD64((x10 + 320)));
    v2 = vset_u32(LD32((x10 + 328)));
    v0 = vop_fadd(v0, v1, 32, 2);
    v5 = vset_f32(v5.f[0] + v2.f[0]);
    goto L_9710ac;
L_971078:
    x10 = LD64((x8 + 32));
    v0 = vset_u64(LD64((x10)));
    { uint64_t ea_ = (x10 + 8);
    v5 = vset_u32(LD32(ea_));
    v4 = vset_u32(LD32((ea_ + 4)));
    }
    v6 = vop_dup_elem(v4, 0, 32, 2);
    x10 = LD64((x8));
    if (x10 != 0) goto L_971064;
L_971090:
    x10 = (uint32_t)(LD32((x8 + 40)));
    fa = (uint32_t)x10; fb = 0x9u;
    if (cond_holds(flags_add32((uint32_t)fa, (uint32_t)fb), 11)) goto L_9710ac;
    v1 = vset_u64(LD64((x8 + 48)));
    v0 = vop_fadd(v0, v1, 32, 2);
    v1 = vop_movi(0x0ull, 0);
    v5 = vset_f32(v5.f[0] + v1.f[0]);
L_9710ac:
    v7 = vset_u64(LD64((x20 + 132)));
    v16 = vset_u32(LD32((x20 + 140)));
    v1 = vop_dup_elem(v0, 1, 32, 1);
    ST64((sp + 272), 0);
    ST32((sp + 280), 0u);
    ST64((sp + 384), 0);
    ST32((sp + 392), 0u);
    x10 = (uint32_t)(((uint32_t)x25 & 0x1u));
    x12 = LD64((sp + 6208));
    if (x12 == 0) goto L_9711b4;
    x13 = (uint32_t)(0x0u);
    x15 = (uint32_t)(0x0u);
    x11 = (uint32_t)(0x0u);
    v2 = vset_f32(v5.f[0] - v4.f[0]);
    v3 = vset_f32(v5.f[0] + v4.f[0]);
    v5 = vset_f32(v5.f[0] + v16.f[0]);
    v16 = vset_f32(v5.f[0] - v4.f[0]);
    ffa = v16.f[0]; ffb = v2.f[0];
    v16 = vset_u32((ffa < ffb) ? v16.s[0] : v2.s[0]);
    v4 = vset_f32(v5.f[0] + v4.f[0]);
    ffa = v4.f[0]; ffb = v3.f[0];
    v4 = vset_u32((ffa < ffb) ? v3.s[0] : v4.s[0]);
    v4 = vset_f32(v4.f[0] - v16.f[0]);
    v17 = vset_f32(v4.f[0] * v8.f[0]);
    v20 = vset_f32(v16.f[0] + v17.f[0]);
    v5 = vop_fadd(v0, v7, 32, 2);
    v7 = vop_fsub(v5, v6, 32, 2);
    v4 = vop_fsub(v0, v6, 32, 2);
    v16 = vop_fcmgt(v4, v7, 32, 2);
    v7 = vop_bif(v7, v4, v16, 1);
    v16 = vop_fadd(v5, v6, 32, 2);
    v5 = vop_fadd(v0, v6, 32, 2);
    v18 = vop_fcmgt(v5, v16, 32, 2);
    v16 = vop_bit(v16, v5, v18, 1);
    v16 = vop_fsub(v16, v7, 32, 2);
    v21 = vop_fmul(v16, v9, 32, 2);
    v7 = vop_fadd(v7, v21, 32, 2);
    x14 = LD64((sp + 6200));
    v6 = vop_dup_elem(v6, 1, 32, 1);
    v16 = vset_f32(v1.f[0] + v6.f[0]);
    ST32((sp + 224), v16.s[0]);
    v6 = vset_f32(v1.f[0] - v6.f[0]);
    ST32((sp + 216), v6.s[0]);
    v18 = vop_fsub(v7, v21, 32, 2);
    v19 = vset_f32(v20.f[0] - v17.f[0]);
    v22 = vop_fadd(v7, v21, 32, 2);
    v23 = vset_f32(v20.f[0] + v17.f[0]);
    v6 = vop_dup_elem(v7, 1, 32, 1);
    v7 = vop_dup_elem(v21, 1, 32, 1);
    v16 = vset_f32(v6.f[0] + v7.f[0]);
    ST32((sp + 192), v16.s[0]);
    v6 = vset_f32(v6.f[0] - v7.f[0]);
    ST32((sp + 176), v6.s[0]);
    v7 = vop_movi(0x0ull, 0);
    v6 = vop_movi(0x0ull, 0);
    ST32((sp + 168), v6.s[0]);
    v6 = vop_movi(0x0ull, 0);
    ST32((sp + 160), v6.s[0]);
    v6 = vop_movi(0x0ull, 0);
    { uint64_t ea_ = (sp + 240);
    ST128(ea_, v7);
    ST128((ea_ + 16), v6);
    }
    v6 = vop_movi(0x0ull, 0);
    ST32((sp + 144), v6.s[0]);
    v6 = vop_movi(0x0ull, 0);
    v17 = vop_movi(0x0ull, 0);
    v20 = vop_movi(0x0ull, 0);
    goto L_97128c;
L_9711b4:
    x11 = (uint32_t)(0x0u);
    v17 = vop_movi(0x0ull, 0);
    v2 = vop_movi(0x0ull, 0);
    ST128((sp + 256), v2);
    v2 = vop_movi(0x0ull, 0);
    ST128((sp + 240), v2);
    v2 = vop_movi(0x0ull, 0);
    v20 = vop_movi(0x0ull, 0);
    v6 = vop_movi(0x0ull, 0);
    v5 = vop_movi(0x0ull, 0);
    goto L_971910;
L_9711e0:
    x10 = LD64((x8 + 32));
    v0 = vset_u32(LD32((x10 + 32)));
    v1 = vset_u32(LD32((x10 + 8)));
    ffa = v1.f[0]; ffb = v0.f[0];
    v2 = vset_u32((ffa < ffb) ? v1.s[0] : v0.s[0]);
    v0 = vset_u32((ffa > ffb) ? v1.s[0] : v0.s[0]);
    v1 = vset_u32(LD32((x10 + 20)));
    ffa = v1.f[0]; ffb = v2.f[0];
    v2 = vset_u32((ffa < ffb) ? v1.s[0] : v2.s[0]);
    ffa = v1.f[0]; ffb = v0.f[0];
    v0 = vset_u32((ffa > ffb) ? v1.s[0] : v0.s[0]);
    v0 = vset_f32(v0.f[0] - v2.f[0]);
    v4 = vset_f32(v0.f[0] * v8.f[0]);
    v5 = vset_f32(v2.f[0] + v4.f[0]);
    v0 = vset_u64(LD64((x10 + 24)));
    v1 = vset_u64(LD64((x10)));
    v2 = vop_fcmgt(v0, v1, 32, 2);
    v2 = vop_bsl(v2, v1, v0, 1);
    v3 = vop_fcmgt(v1, v0, 32, 2);
    v0 = vop_bit(v0, v1, v3, 1);
    v1 = vset_u64(LD64((x10 + 12)));
    v3 = vop_fcmgt(v2, v1, 32, 2);
    v2 = vop_bit(v2, v1, v3, 1);
    v3 = vop_fcmgt(v1, v0, 32, 2);
    v0 = vop_bit(v0, v1, v3, 1);
    v0 = vop_fsub(v0, v2, 32, 2);
    v6 = vop_fmul(v0, v9, 32, 2);
    v0 = vop_fadd(v2, v6, 32, 2);
    x10 = LD64((x8));
    if (x10 != 0) goto L_971064;
    goto L_971090;
L_97125c:
    x10 = (uint32_t)(0xfe7fffffu);
    v6 = vop_dup_gen(x10, 32, 2);
    v0 = vop_movi(0x0ull, 0);
    v5 = vop_movi(0x0ull, 0);
    v4 = vset_u32((uint32_t)x10);
    x10 = LD64((x8));
    if (x10 != 0) goto L_971064;
    goto L_971090;
L_97127c:
    v26 = vset_u32(LD32((sp + 136)));
L_971280:
    x15 = (uint32_t)((uint32_t)x15 + 0x1u);
    fa = x12; fb = x15;
    if (fa <= fb) goto L_9718e8;
L_97128c:
    x16 = 0 + (uint64_t)(int64_t)(int32_t)(uint32_t)x15 * (uint64_t)(int64_t)(int32_t)(uint32_t)x26;
    x16 = LD64((x14 + x16));
    if (x16 == 0) goto L_971354;
    x17 = LD64((x16 + 296));
    if (x17 == 0) goto L_9712d8;
    x0 = LD64((x17 + 8));
    x1 = (uint32_t)(LD32((x0 + 24)));
    fa = (uint32_t)x1; fb = 0x9u;
    if ((uint32_t)fa == (uint32_t)fb) goto L_9713e4;
    fa = (uint32_t)x1; fb = 0x8u;
    if ((uint32_t)fa == (uint32_t)fb) goto L_9713d0;
    fa = (uint32_t)x1; fb = 0x4u;
    if ((uint32_t)fa != (uint32_t)fb) goto L_971458;
    x0 = LD64((x0 + 32));
    v31 = vset_u64(LD64((x0)));
    v30 = vset_u32(LD32((x0 + 8)));
    v29 = vset_u64(LD64((x0 + 12)));
    v28 = vset_u32(LD32((x0 + 20)));
    goto L_9714d8;
L_9712d8:
    v29 = vop_movi(0x0ull, 0);
    v28 = vop_movi(0x0ull, 0);
    v30 = vop_movi(0x0ull, 0);
    v31 = vop_movi(0x0ull, 0);
L_9712e8:
    v7 = vset_u64(LD64((x16 + 320)));
    v7 = vop_fadd(v31, v7, 32, 2);
    v16 = vop_fsub(v7, v29, 32, 2);
    v24 = vop_fadd(v7, v29, 32, 2);
    v24 = vop_fcmgt(v13, v24, 32, 2);
    v16 = vop_fcmgt(v16, v15, 32, 2);
    v16 = vop_orr(v24, v16, 8, 8);
    x17 = (uint32_t)(v16.s[0]);
    if (((x17 >> 0) & 1)) goto L_971354;
    v16 = vset_u32(LD32((x16 + 328)));
    v16 = vset_f32(v30.f[0] + v16.f[0]);
    v24 = vset_f32(v16.f[0] - v28.f[0]);
    v16 = vset_f32(v16.f[0] + v28.f[0]);
    v7 = vop_dup_elem(v7, 1, 32, 1);
    v25 = vop_dup_elem(v29, 1, 32, 1);
    v27 = vset_f32(v7.f[0] - v25.f[0]);
    v7 = vset_f32(v7.f[0] + v25.f[0]);
    ffa = v10.f[0]; ffb = v7.f[0];
    nzcv = (!(ffa > ffb)) ? flags_fcmp(v27.f[0], v12.f[0]) : 0u;
    nzcv = (cond_holds(nzcv, 13)) ? flags_fcmp(v26.f[0], v16.f[0]) : 0u;
    nzcv = (cond_holds(nzcv, 13)) ? flags_fcmp(v24.f[0], v11.f[0]) : 0u;
    if (cond_holds(nzcv, 12)) goto L_971354;
    x17 = (uint32_t)(LD32((x16 + 452)));
    x17 = (uint32_t)(((uint32_t)x17 | 0x4000000u));
    ST32((x16 + 452), (uint32_t)x17);
    x16 = LD64((x16 + 248));
    ST32((x16 + 56), (uint32_t)x17);
L_971354:
    x15 = (uint64_t)((uint64_t)((int64_t)(x15 << 32) >> 32));
    x16 = x14 + x15 * x26;
    x16 = LD64((x16 + 8));
    if (x16 == 0) goto L_971280;
    x17 = (uint32_t)(LD8((x16 + 133)));
    if (!((x17 >> 2) & 1)) goto L_971280;
    x17 = LD64((x16 + 8));
    x0 = (x17 & 0x3ull);
    x17 = (x17 & x22);
    fa = x0; fb = 0x0ull;
    nzcv = (fa != fb) ? flags_sub64(x17, 0x0ull) : 0u;
    if (cond_holds(nzcv, 1)) goto L_971280;
    x17 = (uint32_t)(LD32((x16 + 24)));
    fa = (uint32_t)x17; fb = 0x9u;
    if ((uint32_t)fa == (uint32_t)fb) goto L_971720;
    fa = (uint32_t)x17; fb = 0x8u;
    if ((uint32_t)fa == (uint32_t)fb) goto L_9715a4;
    fa = (uint32_t)x17; fb = 0x4u;
    if ((uint32_t)fa != (uint32_t)fb) goto L_97179c;
    x17 = LD64((x16 + 32));
    v28 = vset_u64(LD64((x17)));
    v24 = vset_u32(LD32((x17 + 8)));
    v29 = vset_u64(LD64((x17 + 12)));
    v25 = vset_u32(LD32((x17 + 20)));
    x17 = LD64((x16));
    if (x17 == 0) goto L_9715bc;
L_9713bc:
    v7 = vset_u64(LD64((x17 + 320)));
    v16 = vset_u32(LD32((x17 + 328)));
    v28 = vop_fadd(v28, v7, 32, 2);
    v24 = vset_f32(v24.f[0] + v16.f[0]);
    goto L_9715d8;
L_9713d0:
    x0 = LD64((x0 + 32));
    v31 = vset_u64(LD64((x0)));
    { uint64_t ea_ = (x0 + 8);
    v30 = vset_u32(LD32(ea_));
    v28 = vset_u32(LD32((ea_ + 4)));
    }
    v29 = vop_dup_elem(v28, 0, 32, 2);
    goto L_9714d8;
L_9713e4:
    x0 = LD64((x0 + 32));
    v7 = vset_u32(LD32((x0 + 32)));
    v24 = vset_u32(LD32((x0 + 8)));
    ffa = v24.f[0]; ffb = v7.f[0];
    v25 = vset_u32((ffa < ffb) ? v24.s[0] : v7.s[0]);
    v7 = vset_u32((ffa > ffb) ? v24.s[0] : v7.s[0]);
    v24 = vset_u32(LD32((x0 + 20)));
    ffa = v24.f[0]; ffb = v25.f[0];
    v25 = vset_u32((ffa < ffb) ? v24.s[0] : v25.s[0]);
    ffa = v24.f[0]; ffb = v7.f[0];
    v7 = vset_u32((ffa > ffb) ? v24.s[0] : v7.s[0]);
    v7 = vset_f32(v7.f[0] - v25.f[0]);
    v28 = vset_f32(v7.f[0] * v8.f[0]);
    v30 = vset_f32(v25.f[0] + v28.f[0]);
    v7 = vset_u64(LD64((x0 + 24)));
    v24 = vset_u64(LD64((x0)));
    v25 = vop_fcmgt(v7, v24, 32, 2);
    v25 = vop_bsl(v25, v24, v7, 1);
    v27 = vop_fcmgt(v24, v7, 32, 2);
    v7 = vop_bit(v7, v24, v27, 1);
    v24 = vset_u64(LD64((x0 + 12)));
    v27 = vop_fcmgt(v25, v24, 32, 2);
    v25 = vop_bit(v25, v24, v27, 1);
    v27 = vop_fcmgt(v24, v7, 32, 2);
    v7 = vop_bit(v7, v24, v27, 1);
    v7 = vop_fsub(v7, v25, 32, 2);
    v29 = vop_fmul(v7, v9, 32, 2);
    v31 = vop_fadd(v25, v29, 32, 2);
    goto L_9714d8;
L_971458:
    x0 = (uint32_t)(0xfe7fffffu);
    v29 = vop_dup_gen(x0, 32, 2);
    v30 = vop_movi(0x0ull, 0);
    v31 = vop_movi(0x0ull, 0);
    v28 = vset_u32((uint32_t)x0);
    goto L_9714d8;
L_971470:
    x0 = LD64((x0 + 32));
    v27 = vset_u64(LD64((x0)));
    { uint64_t ea_ = (x0 + 8);
    v24 = vset_u32(LD32(ea_));
    v25 = vset_u32(LD32((ea_ + 4)));
    }
    v14 = vop_dup_elem(v25, 0, 32, 2);
L_971480:
    v7 = vset_f32(v30.f[0] - v28.f[0]);
    v16 = vset_f32(v24.f[0] - v25.f[0]);
    ffa = v7.f[0]; ffb = v16.f[0];
    v7 = vset_u32((ffa < ffb) ? v7.s[0] : v16.s[0]);
    v16 = vset_f32(v30.f[0] + v28.f[0]);
    v24 = vset_f32(v24.f[0] + v25.f[0]);
    ffa = v16.f[0]; ffb = v24.f[0];
    v16 = vset_u32((ffa < ffb) ? v24.s[0] : v16.s[0]);
    v16 = vset_f32(v16.f[0] - v7.f[0]);
    v28 = vset_f32(v16.f[0] * v8.f[0]);
    v16 = vop_fsub(v31, v29, 32, 2);
    v24 = vop_fsub(v27, v14, 32, 2);
    v25 = vop_fcmgt(v24, v16, 32, 2);
    v16 = vop_bif(v16, v24, v25, 1);
    v24 = vop_fadd(v31, v29, 32, 2);
    v25 = vop_fadd(v27, v14, 32, 2);
    v27 = vop_fcmgt(v25, v24, 32, 2);
    v24 = vop_bit(v24, v25, v27, 1);
    v24 = vop_fsub(v24, v16, 32, 2);
    v29 = vop_fmul(v24, v9, 32, 2);
    v31 = vop_fadd(v16, v29, 32, 2);
    v30 = vset_f32(v7.f[0] + v28.f[0]);
L_9714d8:
    x17 = LD64((x17 + 24));
    if (x17 == 0) goto L_9712e8;
    x0 = LD64((x17 + 8));
    x1 = (uint32_t)(LD32((x0 + 24)));
    fa = (uint32_t)x1; fb = 0x9u;
    if ((uint32_t)fa == (uint32_t)fb) goto L_971518;
    fa = (uint32_t)x1; fb = 0x8u;
    if ((uint32_t)fa == (uint32_t)fb) goto L_971470;
    fa = (uint32_t)x1; fb = 0x4u;
    if ((uint32_t)fa != (uint32_t)fb) goto L_97158c;
    x0 = LD64((x0 + 32));
    v27 = vset_u64(LD64((x0)));
    v24 = vset_u32(LD32((x0 + 8)));
    v14 = vset_u64(LD64((x0 + 12)));
    v25 = vset_u32(LD32((x0 + 20)));
    goto L_971480;
L_971518:
    x0 = LD64((x0 + 32));
    v7 = vset_u32(LD32((x0 + 32)));
    v24 = vset_u32(LD32((x0 + 8)));
    ffa = v24.f[0]; ffb = v7.f[0];
    v25 = vset_u32((ffa < ffb) ? v24.s[0] : v7.s[0]);
    v7 = vset_u32((ffa > ffb) ? v24.s[0] : v7.s[0]);
    v24 = vset_u32(LD32((x0 + 20)));
    ffa = v24.f[0]; ffb = v25.f[0];
    v27 = vset_u32((ffa < ffb) ? v24.s[0] : v25.s[0]);
    ffa = v24.f[0]; ffb = v7.f[0];
    v7 = vset_u32((ffa > ffb) ? v24.s[0] : v7.s[0]);
    v7 = vset_f32(v7.f[0] - v27.f[0]);
    v25 = vset_f32(v7.f[0] * v8.f[0]);
    v24 = vset_f32(v27.f[0] + v25.f[0]);
    v7 = vset_u64(LD64((x0 + 24)));
    v27 = vset_u64(LD64((x0)));
    v14 = vop_fcmgt(v7, v27, 32, 2);
    v14 = vop_bsl(v14, v27, v7, 1);
    v16 = vop_fcmgt(v27, v7, 32, 2);
    v7 = vop_bit(v7, v27, v16, 1);
    v16 = vset_u64(LD64((x0 + 12)));
    v27 = vop_fcmgt(v14, v16, 32, 2);
    v27 = vop_bsl(v27, v16, v14, 1);
    v14 = vop_fcmgt(v16, v7, 32, 2);
    v7 = vop_bit(v7, v16, v14, 1);
    v7 = vop_fsub(v7, v27, 32, 2);
    v14 = vop_fmul(v7, v9, 32, 2);
    v27 = vop_fadd(v27, v14, 32, 2);
    goto L_971480;
L_97158c:
    x0 = (uint32_t)(0xfe7fffffu);
    v14 = vop_dup_gen(x0, 32, 2);
    v24 = vop_movi(0x0ull, 0);
    v27 = vop_movi(0x0ull, 0);
    v25 = vset_u32((uint32_t)x0);
    goto L_971480;
L_9715a4:
    x17 = LD64((x16 + 32));
    v28 = vset_u64(LD64((x17)));
    { uint64_t ea_ = (x17 + 8);
    v24 = vset_u32(LD32(ea_));
    v25 = vset_u32(LD32((ea_ + 4)));
    }
    v29 = vop_dup_elem(v25, 0, 32, 2);
    x17 = LD64((x16));
    if (x17 != 0) goto L_9713bc;
L_9715bc:
    x17 = (uint32_t)(LD32((x16 + 40)));
    fa = (uint32_t)x17; fb = 0x9u;
    if (cond_holds(flags_add32((uint32_t)fa, (uint32_t)fb), 11)) goto L_9715d8;
    v7 = vset_u64(LD64((x16 + 48)));
    v28 = vop_fadd(v28, v7, 32, 2);
    v7 = vop_movi(0x0ull, 0);
    v24 = vset_f32(v24.f[0] + v7.f[0]);
L_9715d8:
    v30 = vop_fsub(v28, v29, 32, 2);
    v27 = vset_f32(v24.f[0] - v25.f[0]);
    v31 = vop_fadd(v28, v29, 32, 2);
    v24 = vset_f32(v24.f[0] + v25.f[0]);
    v7 = vop_fcmgt(v4, v31, 32, 2);
    v16 = vop_fcmgt(v30, v5, 32, 2);
    v7 = vop_orr(v7, v16, 8, 8);
    x16 = (uint32_t)(v7.s[0]);
    if (((x16 >> 0) & 1)) goto L_971628;
    v7 = vop_dup_elem(v28, 1, 32, 1);
    v16 = vop_dup_elem(v29, 1, 32, 1);
    v25 = vset_f32(v7.f[0] - v16.f[0]);
    v7 = vset_f32(v7.f[0] + v16.f[0]);
    v16 = vset_u32(LD32((sp + 216)));
    ffa = v16.f[0]; ffb = v7.f[0];
    v7 = vset_u32(LD32((sp + 224)));
    nzcv = (!(ffa > ffb)) ? flags_fcmp(v25.f[0], v7.f[0]) : 0u;
    nzcv = (cond_holds(nzcv, 13)) ? flags_fcmp(v2.f[0], v24.f[0]) : 0u;
    nzcv = (cond_holds(nzcv, 13)) ? flags_fcmp(v27.f[0], v3.f[0]) : 0u;
    if (cond_holds(nzcv, 13)) goto L_9717bc;
L_971628:
    v7 = vop_fcmgt(v18, v31, 32, 2);
    v16 = vop_fcmgt(v30, v22, 32, 2);
    v7 = vop_orr(v7, v16, 8, 8);
    x16 = (uint32_t)(v7.s[0]);
    if (((x16 >> 0) & 1)) goto L_971280;
    v7 = vop_dup_elem(v28, 1, 32, 1);
    v16 = vop_dup_elem(v29, 1, 32, 1);
    v21 = vset_f32(v7.f[0] - v16.f[0]);
    v7 = vset_f32(v7.f[0] + v16.f[0]);
    v16 = vset_u32(LD32((sp + 176)));
    ffa = v16.f[0]; ffb = v7.f[0];
    v7 = vset_u32(LD32((sp + 192)));
    nzcv = (!(ffa > ffb)) ? flags_fcmp(v21.f[0], v7.f[0]) : 0u;
    nzcv = (cond_holds(nzcv, 13)) ? flags_fcmp(v19.f[0], v24.f[0]) : 0u;
    nzcv = (cond_holds(nzcv, 13)) ? flags_fcmp(v27.f[0], v23.f[0]) : 0u;
    if (cond_holds(nzcv, 12)) goto L_971280;
    ffa = v19.f[0]; ffb = v27.f[0];
    v7 = vset_u32((ffa < ffb) ? v27.s[0] : v19.s[0]);
    ffa = v23.f[0]; ffb = v24.f[0];
    v16 = vset_u32((ffa < ffb) ? v23.s[0] : v24.s[0]);
    v16 = vset_f32(v16.f[0] - v7.f[0]);
    v27 = vset_f32(v16.f[0] * v8.f[0]);
    v25 = vset_f32(v7.f[0] + v27.f[0]);
    v7 = vop_fcmgt(v30, v18, 32, 2);
    v7 = vop_bsl(v7, v30, v18, 1);
    v16 = vop_fcmgt(v31, v22, 32, 2);
    v16 = vop_bsl(v16, v22, v31, 1);
    v16 = vop_fsub(v16, v7, 32, 2);
    v24 = vop_fmul(v16, v9, 32, 2);
    v7 = vop_fadd(v7, v24, 32, 2);
    if (!((x13 >> 0) & 1)) goto L_9718b4;
    v28 = vset_u32(LD32((sp + 168)));
    v29 = vset_u32(LD32((sp + 160)));
    v16 = vset_f32(v29.f[0] - v28.f[0]);
    v21 = vset_f32(v25.f[0] - v27.f[0]);
    ffa = v16.f[0]; ffb = v21.f[0];
    v16 = vset_u32((ffa < ffb) ? v16.s[0] : v21.s[0]);
    v21 = vset_f32(v29.f[0] + v28.f[0]);
    v25 = vset_f32(v25.f[0] + v27.f[0]);
    ffa = v21.f[0]; ffb = v25.f[0];
    v21 = vset_u32((ffa < ffb) ? v25.s[0] : v21.s[0]);
    v21 = vset_f32(v21.f[0] - v16.f[0]);
    v21 = vset_f32(v21.f[0] * v8.f[0]);
    ST32((sp + 168), v21.s[0]);
    v16 = vset_f32(v16.f[0] + v21.f[0]);
    ST32((sp + 160), v16.s[0]);
    { uint64_t ea_ = (sp + 240);
    v28 = LD128(ea_);
    v27 = LD128((ea_ + 16));
    }
    v16 = vop_fsub(v27, v28, 32, 2);
    v21 = vop_fsub(v7, v24, 32, 2);
    v25 = vop_fcmgt(v21, v16, 32, 2);
    v16 = vop_bif(v16, v21, v25, 1);
    v21 = vop_fadd(v27, v28, 32, 2);
    v7 = vop_fadd(v7, v24, 32, 2);
    v24 = vop_fcmgt(v7, v21, 32, 2);
    v7 = vop_bif(v7, v21, v24, 1);
    v7 = vop_fsub(v7, v16, 32, 2);
    v7 = vop_fmul(v7, v9, 32, 2);
    ST128((sp + 240), v7);
    v7 = vop_fadd(v16, v7, 32, 2);
    ST128((sp + 256), v7);
    x13 = (uint32_t)(0x1u);
    goto L_971280;
L_971720:
    x17 = LD64((x16 + 32));
    v7 = vset_u32(LD32((x17 + 32)));
    v16 = vset_u32(LD32((x17 + 8)));
    ffa = v16.f[0]; ffb = v7.f[0];
    v24 = vset_u32((ffa < ffb) ? v16.s[0] : v7.s[0]);
    v7 = vset_u32((ffa > ffb) ? v16.s[0] : v7.s[0]);
    v16 = vset_u32(LD32((x17 + 20)));
    ffa = v16.f[0]; ffb = v24.f[0];
    v24 = vset_u32((ffa < ffb) ? v16.s[0] : v24.s[0]);
    ffa = v16.f[0]; ffb = v7.f[0];
    v7 = vset_u32((ffa > ffb) ? v16.s[0] : v7.s[0]);
    v7 = vset_f32(v7.f[0] - v24.f[0]);
    v25 = vset_f32(v7.f[0] * v8.f[0]);
    v24 = vset_f32(v24.f[0] + v25.f[0]);
    v7 = vset_u64(LD64((x17 + 24)));
    v16 = vset_u64(LD64((x17)));
    v27 = vop_fcmgt(v7, v16, 32, 2);
    v27 = vop_bsl(v27, v16, v7, 1);
    v28 = vop_fcmgt(v16, v7, 32, 2);
    v7 = vop_bit(v7, v16, v28, 1);
    v16 = vset_u64(LD64((x17 + 12)));
    v28 = vop_fcmgt(v27, v16, 32, 2);
    v27 = vop_bit(v27, v16, v28, 1);
    v28 = vop_fcmgt(v16, v7, 32, 2);
    v7 = vop_bit(v7, v16, v28, 1);
    v7 = vop_fsub(v7, v27, 32, 2);
    v29 = vop_fmul(v7, v9, 32, 2);
    v28 = vop_fadd(v27, v29, 32, 2);
    x17 = LD64((x16));
    if (x17 != 0) goto L_9713bc;
    goto L_9715bc;
L_97179c:
    x17 = (uint32_t)(0xfe7fffffu);
    v29 = vop_dup_gen(x17, 32, 2);
    v28 = vop_movi(0x0ull, 0);
    v24 = vop_movi(0x0ull, 0);
    v25 = vset_u32((uint32_t)x17);
    x17 = LD64((x16));
    if (x17 != 0) goto L_9713bc;
    goto L_9715bc;
L_9717bc:
    ffa = v2.f[0]; ffb = v27.f[0];
    v7 = vset_u32((ffa < ffb) ? v27.s[0] : v2.s[0]);
    ffa = v3.f[0]; ffb = v24.f[0];
    v16 = vset_u32((ffa < ffb) ? v3.s[0] : v24.s[0]);
    v16 = vset_f32(v16.f[0] - v7.f[0]);
    v16 = vset_f32(v16.f[0] * v8.f[0]);
    v25 = vset_f32(v7.f[0] + v16.f[0]);
    v7 = vop_fcmgt(v30, v4, 32, 2);
    v7 = vop_bsl(v7, v30, v4, 1);
    v14 = vop_fcmgt(v31, v5, 32, 2);
    v14 = vop_bsl(v14, v5, v31, 1);
    v14 = vop_fsub(v14, v7, 32, 2);
    v14 = vop_fmul(v14, v9, 32, 2);
    x16 = sp + 0x190ull;
    ST64((x16 + 52), v14.d[0]);
    v7 = vop_fadd(v7, v14, 32, 2);
    ST64((sp + 440), v7.d[0]);
    x17 = LD64((sp + 128));
    v26 = vset_u32(LD32((x17 + (x10 << 2))));
    ST32((sp + 460), v16.s[0]);
    ST32((sp + 448), v25.s[0]);
    v16 = vset_f32(fneg_f32(v26.f[0]));
    fa = v26.s[0];
    v16 = vset_u32((((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u)) ? v26.s[0] : v16.s[0]);
    v25 = vset_u32(LD32((x20 + 592)));
    ffa = v16.f[0]; ffb = v25.f[0];
    if (ffa < ffb) goto L_97127c;
    v25 = vset_u64(LD64((x16 + 44)));
    if (!((x11 >> 0) & 1)) goto L_9718cc;
    ST32((sp + 120), v1.s[0]);
    v1 = vset_u32(v23.s[0]);
    v23 = vset_u32(v19.s[0]);
    v19 = vset_u32(v6.s[0]);
    v6 = vset_u32(LD32((sp + 144)));
    v16 = vset_f32(v6.f[0] - v19.f[0]);
    v26 = vop_fsub(v17, v20, 32, 2);
    v21 = vop_fsub(v7, v14, 32, 2);
    ffa = v16.f[0]; ffb = v21.f[0];
    v16 = vset_u32((ffa < ffb) ? v16.s[0] : v21.s[0]);
    v6 = vset_f32(v19.f[0] + v6.f[0]);
    v19 = vset_u32(v23.s[0]);
    v23 = vset_u32(v1.s[0]);
    v1 = vset_u32(LD32((sp + 120)));
    v17 = vop_fadd(v20, v17, 32, 2);
    v7 = vop_fadd(v7, v14, 32, 2);
    ffa = v6.f[0]; ffb = v7.f[0];
    v6 = vset_u32((ffa < ffb) ? v7.s[0] : v6.s[0]);
    v6 = vset_f32(v6.f[0] - v16.f[0]);
    v6 = vset_f32(v6.f[0] * v8.f[0]);
    v7 = vset_u64(LD64((sp + 456)));
    v20 = vop_fsub(v25, v7, 32, 2);
    v21 = vop_fcmgt(v20, v26, 32, 2);
    v21 = vop_bsl(v21, v26, v20, 1);
    v7 = vop_fadd(v25, v7, 32, 2);
    v20 = vop_fcmgt(v7, v17, 32, 2);
    v7 = vop_bif(v7, v17, v20, 1);
    v7 = vop_fsub(v7, v21, 32, 2);
    v20 = vop_fmul(v7, v9, 32, 2);
    v7 = vset_f32(v16.f[0] + v6.f[0]);
    ST32((sp + 144), v7.s[0]);
    v25 = vop_fadd(v21, v20, 32, 2);
    goto L_9718d8;
L_9718b4:
    x13 = (uint32_t)(0x1u);
    ST32((sp + 168), v27.s[0]);
    v16 = vset_u64(v24.d[0]);
    ST32((sp + 160), v25.s[0]);
    { uint64_t ea_ = (sp + 240);
    ST128(ea_, v16);
    ST128((ea_ + 16), v7);
    }
    goto L_971280;
L_9718cc:
    v20 = vset_u64(LD64((sp + 456)));
    v6 = vset_u32(v14.s[0]);
    ST32((sp + 144), v7.s[0]);
L_9718d8:
    v26 = vset_u32(LD32((sp + 136)));
    x11 = (uint32_t)(0x1u);
    v17 = vset_u64(v25.d[0]);
    goto L_971628;
L_9718e8:
    v2 = LD128((sp + 256));
    ST64((sp + 272), v2.d[0]);
    v2 = vset_u32(LD32((sp + 160)));
    ST32((sp + 280), v2.s[0]);
    v2 = LD128((sp + 240));
    ST64((sp + 384), v2.d[0]);
    v2 = vop_dup_elem(v20, 1, 32, 1);
    v3 = vset_u32(LD32((sp + 168)));
    ST32((sp + 392), v3.s[0]);
    v5 = vset_u32(LD32((sp + 144)));
L_971910:
    v4 = vset_u32((uint32_t)x27);
    fa = (uint32_t)x10; fb = 0x0u;
    v3 = vset_u32(((uint32_t)fa == (uint32_t)fb) ? v20.s[0] : v4.s[0]);
    v4 = vset_u32(((uint32_t)fa == (uint32_t)fb) ? v4.s[0] : v6.s[0]);
    v1 = vset_u32(((uint32_t)fa == (uint32_t)fb) ? v17.s[0] : v1.s[0]);
    v0 = vset_u32(((uint32_t)fa == (uint32_t)fb) ? v0.s[0] : v5.s[0]);
    if (!((x11 >> 0) & 1)) goto L_970ff8;
    v5 = vset_u32(LD32((x28)));
    v0 = vset_f32(v0.f[0] - v5.f[0]);
    x9 = LD64((x8 + 32));
    v5 = vset_u64(LD64((x24)));
    v17 = vop_ins_elem(v17, v1, 0, 0, 32);
    v1 = vop_fsub(v17, v5, 32, 2);
    ST32((x9), v0.s[0]);
    ST64((x9 + 4), v1.d[0]);
    ST32((x9 + 12), v4.s[0]);
    ST32((x9 + 16), v3.s[0]);
    ST32((x9 + 20), v2.s[0]);
    x9 = 0x1d4a000ull;
    v0 = LD128((x9 + 976));
    ST128((x8 + 8), v0);
    x8 = LD64((x8));
    if (x8 == 0) goto L_9719b0;
    { uint64_t ea_ = (x8 + 456);
    ST64(ea_, 0);
    ST64((ea_ + 8), 0);
    }
    x9 = LD64((x8 + 296));
    if (x9 == 0) goto L_97199c;
    x10 = x8 + 0x1c8ull;
    v0 = vop_movi(0x0ull, 1);
L_971980:
    x11 = LD64((x9 + 8));
    v1 = LD128((x11 + 8));
    v0 = vop_orr(v0, v1, 8, 16);
    x9 = LD64((x9 + 24));
    if (x9 != 0) goto L_971980;
    ST128((x10), v0);
    x9 = v0.d[0];
L_97199c:
    x10 = LD64((x8 + 248));
    ST64((x10 + 40), x9);
    x9 = LD64((x8 + 464));
    x8 = LD64((x8 + 248));
    ST64((x8 + 48), x9);
L_9719b0:
    x8 = (uint32_t)(LD32((x21 + 452)));
    x8 = (uint32_t)(((uint32_t)x8 | 0x1u));
    ST32((x21 + 452), (uint32_t)x8);
    x9 = LD64((x21 + 248));
    ST32((x9 + 56), (uint32_t)x8);
    { uint64_t ea_ = (x21 + 132);
    v0 = vset_u32(LD32(ea_));
    v1 = vset_u32(LD32((ea_ + 4)));
    }
    v0 = vset_f32(v0.f[0] * v0.f[0]);
    v1 = vset_f32(v1.f[0] * v1.f[0]);
    v1 = vset_f32(v0.f[0] + v1.f[0]);
    v0 = vset_u32(LD32((x21 + 140)));
    v2 = vset_f32(v0.f[0] * v0.f[0]);
    v1 = vset_f32(v1.f[0] + v2.f[0]);
    fa = v1.s[0];
    if (((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_971ad8;
    v14 = vset_f32(sqrtf(v1.f[0]));
    v1 = vset_u32(0x3f800000u) /* 1.0 */;
    v1 = vset_f32(v1.f[0] / v14.f[0]);
    v2 = vset_u64(LD64((x21 + 132)));
    v2 = vop_fmul_elem(v2, v1, 0, 32, 2);
    ST64((x21 + 132), v2.d[0]);
    v0 = vset_f32(v1.f[0] * v0.f[0]);
    ST32((x21 + 140), v0.s[0]);
L_971a08:
    x0 = sp + 0x1b8ull;
    x1 = x21;
    x2 = (uint32_t)(0x0u);
    x3 = (uint32_t)(0x0u);
    x30 = 0x1971a1cull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[3] = x3; c->v[0] = v0; c->v[1] = v1; c->v[3] = v3; c->sp = sp;
    { PU_S0; f_96b63c(c); PU_S1(5, 0); }
    x1 = c->x[1];
    x10 = sp + 0x1b8ull;
    x8 = x10 + 0xcull;
    v0 = vset_u32(LD32((x21 + 132)));
    v1 = vset_f32(fneg_f32(v0.f[0]));
    fa = v0.s[0];
    v1 = vset_u32((((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u)) ? v0.s[0] : v1.s[0]);
    v2 = vset_u64(LD64((sp + 456)));
    v3 = vset_u64(LD64((x21 + 136)));
    v4 = vop_fcmgtz(v3, 32, 2);
    v5 = vop_fneg(v3, 32, 2);
    v4 = vop_bsl(v4, v3, v5, 1);
    v2 = vop_fmul(v2, v4, 32, 2);
    x9 = sp + 0x190ull;
    v5 = vset_u64(LD64((x9 + 44)));
    v5 = vop_fmul(v3, v5, 32, 2);
    { uint64_t ea_ = (sp + 240);
    v7 = LD128(ea_);
    v16 = LD128((ea_ + 16));
    }
    { uint64_t ea_ = x8;
    v7 = vop_ins_gen(v7, LD32(ea_ + 0), 1, 32);
    }
    { uint64_t ea_ = x10;
    v16 = vop_ins_gen(v16, LD32(ea_ + 0), 1, 32);
    }
    x8 = sp + 0x85ull;
    v6 = vset_u64(LD64((x8 + 255)));
    v4 = vop_fmul(v6, v4, 32, 2);
    x8 = sp + 0x15ull;
    v6 = vset_u64(LD64((x8 + 255)));
    v6 = vop_fmul(v3, v6, 32, 2);
    v1 = vop_fmul_elem(v7, v1, 0, 32, 2);
    v7 = vop_zip1(v4, v2, 32, 2);
    v1 = vop_fadd(v1, v7, 32, 2);
    v2 = vop_zip2(v4, v2, 32, 2);
    v1 = vop_fadd(v1, v2, 32, 2);
    v0 = vop_fmul_elem(v16, v0, 0, 32, 2);
    v2 = vop_zip1(v6, v5, 32, 2);
    v0 = vop_fadd(v0, v2, 32, 2);
    v2 = vop_zip2(v6, v5, 32, 2);
    v0 = vop_fadd(v0, v2, 32, 2);
    v0 = vop_fadd(v1, v0, 32, 2);
    v1 = vop_dup_elem(v0, 1, 32, 1);
    v2 = vset_f32(v14.f[0] + v1.f[0]);
    v1 = vset_f32(v0.f[0] - v1.f[0]);
    ffa = v2.f[0]; ffb = v0.f[0];
    v0 = vset_u32((ffa > ffb) ? v1.s[0] : v14.s[0]);
    v1 = vset_u64(LD64((x21 + 132)));
    v1 = vop_fmul_elem(v1, v0, 0, 32, 2);
    ST64((x21 + 132), v1.d[0]);
    v0 = vop_fmul_elem(v0, v3, 1, 32, 1);
    ST32((x21 + 140), v0.s[0]);
    v26 = vset_u32(LD32((sp + 136)));
    goto L_971008;
L_971ad8:
    v14 = vop_movi(0x0ull, 0);
    goto L_971a08;
L_971ae0:
    PU_MARK(2);
    x8 = LD64((sp + 184));
    x8 = (uint32_t)(LD8((x8 + 57)));
    if ((uint32_t)x8 == 0) goto L_9734c8;
    x8 = LD64((sp + 184));
    x8 = LD64((x8 + 16));
    x8 = LD64((x8 + 80));
    x9 = LD64((x8 + 176));
    if (x9 == 0) goto L_9734c8;
    x27 = sp + 0x3c0ull;
    x10 = x27 + 0x68ull;
    x8 = (uint32_t)(0x1498u);
    x8 = x27 + x8;
    { uint64_t ea_ = (sp + 128);
    ST64(ea_, x8);
    ST64((ea_ + 8), x10);
    }
    x23 = sp + 0x1b8ull;
    x8 = x23 + 0x1c0ull;
    ST64((sp + 160), x8);
    x8 = x23 + 0x80ull;
    ST64((sp + 176), x8);
    x10 = x27 + 0x3cull;
    x8 = x27 + 0x48ull;
    ST64((sp + 240), x8);
    x8 = x27 + 0x2cull;
    { uint64_t ea_ = (sp + 216);
    ST64(ea_, x10);
    ST64((ea_ + 8), x8);
    }
    x10 = x27 + 0x78ull;
    x8 = (uint32_t)(0x14a8u);
    x8 = x27 + x8;
    { uint64_t ea_ = (sp + 112);
    ST64(ea_, x8);
    ST64((ea_ + 8), x10);
    }
    x8 = sp + 0x190ull;
    x8 = x8 + 0x10ull;
    ST64((sp + 72), x8);
    x8 = x23 + 0x90ull;
    ST64((sp + 48), x8);
    x8 = x23 + 0x8ull;
    ST64((sp + 32), x8);
    x8 = 0x1e0a000ull;
    x8 = x8 + 0xc20ull;
    x8 = x8 + 0x10ull;
    ST64((sp + 104), x8);
    x8 = 0x1d48000ull;
    v0 = LD128((x8 + 1600));
    ST128((sp + 80), v0);
    x28 = (uint32_t)(0x1u);
    v10 = vset_u32(0x3f800000u) /* 1.0 */;
    x8 = (uint32_t)(0xcccdu);
    x8 = (uint32_t)(((uint32_t)x8 & 0xffffu) | 0x3dcc0000u);
    v11 = vop_dup_gen(x8, 32, 2);
    x8 = 0x1d4c000ull;
    v0 = LD128((x8 + 736));
    ST128((sp + 192), v0);
    x26 = (uint32_t)(0x400u);
    x22 = (uint32_t)(0x28u);
    v12 = vset_u32(0x3f000000u) /* 0.5 */;
    v13 = vset_u32(0xbf000000u) /* -0.5 */;
    goto L_971bc4;
L_971bb8:
    x9 = LD64((sp));
    x9 = LD64((x9 + 24));
    if (x9 == 0) goto L_9734c8;
L_971bc4:
    ST64((sp), x9);
    x8 = LD64((x9 + 8));
L_971bcc:
    x9 = x8;
    x8 = LD64((x8 + 1104));
    if (x8 != 0) goto L_971bcc;
    x8 = LD64((x9 + 1080));
    if (x8 != 0) goto L_971bf0;
    goto L_971bb8;
L_971be4:
    x8 = LD64((sp + 8));
    x8 = LD64((x8 + 24));
    if (x8 == 0) goto L_971bb8;
L_971bf0:
    ST64((sp + 8), x8);
    x8 = LD64((x8 + 8));
    x9 = (uint32_t)(LD32((x8 + 880)));
    fa = (uint32_t)x9; fb = 0x5u;
    if ((uint32_t)fa != (uint32_t)fb) goto L_971be4;
    x24 = 0x0ull;
    x20 = LD64((x8 + 920));
    x11 = LD64((x20));
    ST64((sp + 144), x11);
    goto L_971c1c;
L_971c18:
    x24 = x24 + 0x1ull;
L_971c1c:
    x8 = LD64((x11 + 16));
    x8 = LD64((x8 + 56));
    fa = x24; fb = (x8 >> 34);
    if (fa >= fb) goto L_971be4;
    x9 = LD64((x20));
    x8 = LD64((x9 + 16));
    x8 = LD64((x8 + 64));
    x10 = (uint32_t)(0xa8u);
    x8 = x8 + x24 * x10;
    x8 = LD64((x8 + 96));
    if (x8 == 0) goto L_971c64;
    x9 = LD64((x9 + 176));
    x9 = (x8 & (uint64_t)~x9);
    fa = (x8 & 0x1ull);
    x10 = (uint32_t)((fa != 0) ? 0u : (uint32_t)(0u + 1));
    fa = (x9 & 0xfffffffffffffffeull);
    x8 = (uint32_t)((fa == 0) ? (uint32_t)x10 : (uint32_t)x8);
    if (!((x8 >> 0) & 1)) goto L_971c18;
L_971c64:
    x8 = LD64((x20 + 8));
    x8 = (uint32_t)(LD8((x8 + x24)));
    if ((uint32_t)x8 == 0) goto L_971c18;
    x8 = LD64((x11 + 64));
    x9 = (uint32_t)(0x1d8u);
    x8 = x8 + x24 * x9;
    v0 = vset_u64(LD64((x8 + 336)));
    v1 = vop_dup_elem(v0, 1, 32, 1);
    ST32((sp + 28), v1.s[0]);
    ST128((sp + 256), v0);
    fa = v0.s[0];
    if (!((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_971ca0;
    v0 = vset_u32(LD32((sp + 28)));
    fa = v0.s[0];
    if (((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_971c18;
L_971ca0:
    x10 = 0x0ull;
    v2 = LD128((sp + 256));
    v0 = vset_f32(fneg_f32(v2.f[0]));
    fa = v2.s[0];
    v1 = vset_u32((((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u)) ? v2.s[0] : v0.s[0]);
    v3 = vset_u32(LD32((sp + 28)));
    v0 = vset_f32(fneg_f32(v3.f[0]));
    fa = v3.s[0];
    v0 = vset_u32((((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u)) ? v3.s[0] : v0.s[0]);
    { uint64_t ea_ = (sp + 20);
    ST32(ea_, v0.s[0]);
    ST32((ea_ + 4), v1.s[0]);
    }
    v0 = vop_fmul(v2, v2, 32, 2);
    v1 = vset_f32(v3.f[0] * v3.f[0]);
    v0 = vset_f32(v0.f[0] + v1.f[0]);
    v1 = vop_movi(0x0ull, 0);
    v0 = vset_f32(v0.f[0] + v1.f[0]);
    v15 = vset_f32(sqrtf(v0.f[0]));
    v1 = vset_f32(v2.f[0] / v15.f[0]);
    v0 = vset_f32(v3.f[0] / v15.f[0]);
    { uint64_t ea_ = (sp + 56);
    ST32(ea_, v0.s[0]);
    ST32((ea_ + 4), v1.s[0]);
    }
    goto L_971d00;
L_971cf0:
    x10 = LD64((sp + 40));
    x10 = x10 + 0x1ull;
    fa = x10; fb = 0xcull;
    if (fa == fb) goto L_971c18;
L_971d00:
    x8 = LD64((sp + 184));
    x9 = (uint32_t)(0x18u);
    ST64((sp + 40), x10);
    x8 = x8 + x10 * x9;
    x10 = LD64((x8 + 64));
    if (x10 != 0) goto L_971d34;
    goto L_971cf0;
L_971d1c:
    x0 = sp + 0x3c0ull;
    x30 = 0x1971d24ull;
    c->x[0] = x0; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->sp = sp;
    { PU_S0; f_977994(c); PU_S1(6, 0); }
    x0 = c->x[0]; x1 = c->x[1]; v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    x11 = LD64((sp + 144));
    x10 = LD64((sp + 168));
L_971d2c:
    x10 = LD64((x10 + 24));
    if (x10 == 0) goto L_971cf0;
L_971d34:
    x19 = LD64((x10 + 8));
    x8 = LD64((x19 + 464));
    if (x8 == 0) goto L_971d2c;
    x8 = LD64((x11 + 16));
    x8 = LD64((x8 + 64));
    x9 = (uint32_t)(0xa8u);
    x8 = x8 + x24 * x9;
    x8 = (uint32_t)(LD32((x8 + 136)));
    x9 = LD64((x19 + 272));
    x9 = (uint32_t)(LD32((x9 + 348)));
    fa = (uint32_t)x8; fb = (uint32_t)x9;
    if ((uint32_t)fa != (uint32_t)fb) goto L_971d2c;
    ST64((sp + 168), x10);
    x8 = 0x1e0a000ull;
    x8 = x8 + 0xc10ull;
    ST64((sp + 960), x8);
    v0 = vop_movi(0xffffffff00000000ull, 0);
    ST64((sp + 1048), v0.d[0]);
    x8 = 0x6053000ull;
    x8 = LD64((x8 + 1312));
    x10 = LD64((sp + 104));
    ST64((sp + 1064), x10);
    ST64((sp + 1072), x8);
    x9 = LD64((sp + 136));
    ST64((sp + 6224), x9);
    x9 = LD64((sp + 120));
    ST64((sp + 6200), x9);
    v0 = LD128((sp + 80));
    ST128((sp + 6208), v0);
    ST64((sp + 6232), x10);
    ST64((sp + 6240), x8);
    x8 = LD64((sp + 128));
    ST64((sp + 11392), x8);
    x8 = LD64((sp + 112));
    ST64((sp + 11368), x8);
    ST128((sp + 11376), v0);
    x0 = sp + 0x3c0ull;
    x30 = 0x1971dccull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[3] = x3; c->x[4] = x4; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->v[5] = v5; c->v[6] = v6; c->v[7] = v7; c->sp = sp;
    { PU_S0; f_97777c(c); PU_S1(7, 0); }
    v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    ST64((sp + 1056), x19);
    x8 = (uint32_t)(LD32((x19 + 452)));
    if (!((x8 >> 23) & 1)) goto L_971de0;
    x9 = LD64((sp + 152));
    ST8((x9 + 13), 0u);
L_971de0:
    x9 = LD64((sp + 152));
    ST8((x9 + 12), (uint32_t)x28);
    x10 = 0x1de6000ull;
    x10 = x10 + 0x970ull;
    { uint64_t ea_ = (sp + 400);
    ST64(ea_, x10);
    ST64((ea_ + 8), x27);
    }
    x9 = (uint32_t)(LD8((x9)));
    v0 = vset_u32(LD32((sp + 11412)));
    fa = (uint32_t)x9; fb = 0x0u;
    v0 = vset_u32(((uint32_t)fa == (uint32_t)fb) ? v0.s[0] : v10.s[0]);
    ST32((sp + 416), v0.s[0]);
    ST32((sp + 420), 0u);
    x9 = (uint32_t)(0xffffffffu);
    ST32((sp + 428), (uint32_t)x9);
    ST64((sp + 432), 0);
    x9 = sp + 0x190ull;
    ST64((sp + 384), x9);
    x9 = LD64((sp + 72));
    ST64((sp + 392), x9);
    if (!((x8 >> 12) & 1)) goto L_9725d4;
    v8 = vset_u32(LD32((x19 + 328)));
    fa = v8.s[0];
    if (!(((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u) || ((((uint32_t)fa) & 0x7fffffffu) == 0))) goto L_9725d4;
    v9 = vset_u32(LD32((x19 + 140)));
    x0 = LD64((x19 + 280));
    v0 = vset_u32(v9.s[0]);
    if (x0 == 0) goto L_971e74;
    x8 = (uint32_t)(LD8((x0 + 8)));
    v0 = vset_u32(v9.s[0]);
    if (!((x8 >> 6) & 1)) goto L_971e74;
    x1 = x19 + 0x84ull;
    x8 = LD64((x0));
    x8 = LD64((x8 + 48));
    { uint64_t t_ = x8;
    x30 = 0x1971e64ull;
    c->x[0] = x0; c->x[1] = x1; c->x[8] = x8; c->v[0] = v0; c->sp = sp;
    static const GuestFunc *ic_; PU_S0; RT_CALL_IC(c, t_, ic_); PU_S1(8, t_); }
    x0 = c->x[0]; v2 = c->v[2]; v3 = c->v[3];
    v0 = vop_movi(0x0ull, 0);
    fa = (uint32_t)x0; fb = 0x1u;
    if ((uint32_t)fa == (uint32_t)fb) goto L_971ea8;
    v0 = vset_u32(LD32((x19 + 140)));
L_971e74:
    fa = v0.s[0];
    if (((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u)) goto L_971e8c;
    x8 = (uint32_t)(LD8((x19 + 444)));
    if (!((x8 >> 5) & 1)) goto L_971e8c;
    x8 = (uint32_t)(LD8((x19 + 453)));
    if (!((x8 >> 1) & 1)) goto L_971e9c;
L_971e8c:
    x8 = (uint32_t)(LD8((x19 + 452)));
    x9 = (uint32_t)(0xa0u);
    fa = ((uint32_t)x8 & (uint32_t)x9);
    if ((uint32_t)fa == 0) goto L_971ea4;
L_971e9c:
    v0 = vset_u32(LD32((x19 + 552)));
    goto L_971ea8;
L_971ea4:
    v0 = vop_movi(0x0ull, 0);
L_971ea8:
    v1 = vset_f32(v8.f[0] + v9.f[0]);
    v0 = vset_f32(v1.f[0] - v0.f[0]);
    fa = v0.s[0];
    if (!((((uint32_t)fa) > 0x80000000u && ((uint32_t)fa) <= 0xff800000u) || ((((uint32_t)fa) & 0x7fffffffu) == 0))) goto L_9725d4;
    x8 = LD64((sp + 184));
    ST64((sp + 968), x8);
    x8 = LD64((sp + 160));
    ST64((sp + 976), x8);
    ST64((sp + 992), 0);
    x8 = (uint32_t)(0x3f800000u);
    ST32((sp + 1000), (uint32_t)x8);
    x8 = LD64((sp + 176));
    ST64((sp + 984), x8);
    ST32((sp + 952), 0u);
    x8 = LD64((x19 + 296));
    if (x8 == 0) goto L_9725d4;
    x9 = (uint32_t)(0x0u);
    x10 = (uint32_t)(0x0u);
    goto L_971f00;
L_971ef4:
    x10 = x9;
L_971ef8:
    x8 = LD64((x8 + 24));
    if (x8 == 0) goto L_971f68;
L_971f00:
    x11 = LD64((x8 + 8));
    x12 = (uint32_t)(LD8((x11 + 133)));
    if (!((x12 >> 3) & 1)) goto L_971ef8;
    x10 = LD64((x11 + 16));
    x12 = x23 + (uint64_t)(int64_t)(int32_t)(uint32_t)x9 * (uint64_t)(int64_t)(int32_t)(uint32_t)x22;
    ST64((x12 + 128), x10);
    if (x10 == 0) goto L_971ef4;
    x9 = (uint64_t)((uint64_t)((int64_t)(x9 << 32) >> 32));
    x10 = (uint32_t)(LD32((x11 + 24)));
    x11 = LD64((x11 + 32));
    x9 = x23 + ((uint64_t)(x9 << 4));
    ST32((x9), (uint32_t)x10);
    ST64((x9 + 8), x11);
    x9 = (uint64_t)(int64_t)(int32_t)LD32((sp + 952));
    x10 = x23 + ((uint64_t)(x9 << 4));
    x11 = x23 + x9 * x22;
    ST64((x11 + 144), x10);
    x10 = LD64((x8 + 8));
    x12 = (uint32_t)(LD32((x10 + 132)));
    x12 = (uint32_t)(((uint32_t)x12 & 0x800u));
    ST32((x11 + 136), (uint32_t)x12);
    x11 = x23 + ((uint64_t)(x9 << 3));
    ST64((x11 + 448), x10);
    x9 = (uint32_t)((uint32_t)x9 + 0x1u);
    ST32((sp + 952), (uint32_t)x9);
    goto L_971ef4;
L_971f68:
    if ((uint32_t)x10 == 0) goto L_9725d4;
    fa = (uint32_t)x10; fb = 0x1u;
    if ((int32_t)(uint32_t)fa < (int32_t)(uint32_t)fb) goto L_972008;
    x25 = 0x0ull;
    x21 = x19 + 0x140ull;
    x27 = LD64((sp + 48));
L_971f80:
    x8 = LD64((x27 - 16));
    ST64((sp + 432), x8);
    x8 = (uint32_t)(0xa00u);
    ST32((sp + 420), (uint32_t)x8);
    ST32((sp + 428), (uint32_t)x25);
    x8 = LD64((x21));
    x9 = LD64((sp + 216));
    ST64((x9), x8);
    x8 = (uint32_t)(LD32((x21 + 8)));
    ST32((x9 + 8), (uint32_t)x8);
    ST64((sp + 1032), 0);
    ST32((sp + 1040), 0u);
    x8 = LD64((x27));
    x3 = (uint32_t)(LD32((x8)));
    x4 = LD64((x8 + 8));
    ST64((sp + 296), x20);
    ST32((sp + 324), (uint32_t)x24);
    x8 = LD64((x20));
    x8 = LD64((x8 + 16));
    x8 = LD64((x8 + 64));
    x9 = (uint32_t)(0xa8u);
    x8 = x8 + x24 * x9;
    x8 = (uint32_t)(LD32((x8 + 136)));
    ST32((sp + 320), (uint32_t)x8);
    x1 = sp + 0x128ull;
    x2 = sp + 0x180ull;
    x0 = x20;
    x5 = x21;
    x30 = 0x1971ff4ull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[3] = x3; c->x[4] = x4; c->x[5] = x5; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->sp = sp;
    { PU_S0; f_7bdfe4(c); PU_S1(9, 0); }
    v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    x25 = x25 + 0x1ull;
    x8 = (uint64_t)(int64_t)(int32_t)LD32((sp + 952));
    x27 = x27 + 0x28ull;
    fa = x25; fb = x8;
    if ((int64_t)fa < (int64_t)fb) goto L_971f80;
L_972008:
    x8 = LD64((sp + 6208));
    x27 = sp + 0x3c0ull;
    if (x8 == 0) goto L_9723b8;
    x9 = LD64((sp + 6200));
    x8 = x8 + ((uint64_t)(x8 << 2));
    x8 = (uint64_t)((x8 & 0x1fffffffffffffffull) << 3);
    x9 = x9 + 0x24ull;
L_972024:
    x10 = (uint32_t)(LD32((x9)));
    if ((uint32_t)x10 == 0) goto L_97203c;
    x9 = x9 + 0x28ull;
    fa = x8; fb = 0x28ull;
    x8 = x8 - 0x28ull;
    if (fa != fb) goto L_972024;
    goto L_97219c;
L_97203c:
    x8 = (uint32_t)(0xc5acu);
    x8 = (uint32_t)(((uint32_t)x8 & 0xffffu) | 0x37270000u);
    v0 = vset_u32((uint32_t)x8);
    v1 = vset_u32(LD32((sp + 24)));
    ffa = v1.f[0]; ffb = v0.f[0];
    if (!(ffa >= ffb)) goto L_9720e8;
    v0 = LD128((sp + 256));
    fa = v0.s[0];
    if (!(((uint32_t)fa) > 0x80000000u && ((uint32_t)fa) <= 0xff800000u)) goto L_97209c;
    v0 = vset_u32(LD32((x19 + 356)));
    fa = v0.s[0];
    if (((((uint32_t)fa) > 0x80000000u && ((uint32_t)fa) <= 0xff800000u) || ((((uint32_t)fa) & 0x7fffffffu) == 0))) goto L_9720d4;
    v1 = vset_u32(LD32((x19 + 368)));
    x8 = (uint32_t)(0xc5acu);
    x8 = (uint32_t)(((uint32_t)x8 & 0xffffu) | 0x37270000u);
    v2 = vset_u32((uint32_t)x8);
    ffa = v1.f[0]; ffb = v2.f[0];
    if (ffa <= ffb) goto L_9720d4;
    v2 = LD128((sp + 256));
    fa = v2.s[0];
    if (!((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u)) goto L_9720e8;
    fa = v0.s[0];
    if (!(((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u) || ((((uint32_t)fa) & 0x7fffffffu) == 0))) goto L_9720b0;
    goto L_9720c4;
L_97209c:
    if (!((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u)) goto L_9720e8;
    v0 = vset_u32(LD32((x19 + 356)));
    fa = v0.s[0];
    if ((((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u) || ((((uint32_t)fa) & 0x7fffffffu) == 0))) goto L_9720c4;
    v1 = vset_u32(LD32((x19 + 368)));
L_9720b0:
    x8 = (uint32_t)(0xc5acu);
    x8 = (uint32_t)(((uint32_t)x8 & 0xffffu) | 0xb7270000u);
    v2 = vset_u32((uint32_t)x8);
    ffa = v1.f[0]; ffb = v2.f[0];
    if (!(ffa >= ffb)) goto L_9720e8;
L_9720c4:
    v1 = LD128((sp + 256));
    ffa = v1.f[0]; ffb = v0.f[0];
    if (ffa > ffb) goto L_9720e0;
    goto L_9720e8;
L_9720d4:
    v1 = LD128((sp + 256));
    ffa = v1.f[0]; ffb = v0.f[0];
    if (!(ffa < ffb)) goto L_9720e8;
L_9720e0:
    v0 = LD128((sp + 256));
    ST32((x19 + 356), v0.s[0]);
L_9720e8:
    x8 = (uint32_t)(0xc5acu);
    x8 = (uint32_t)(((uint32_t)x8 & 0xffffu) | 0x37270000u);
    v0 = vset_u32((uint32_t)x8);
    v1 = vset_u32(LD32((sp + 20)));
    ffa = v1.f[0]; ffb = v0.f[0];
    if (!(ffa >= ffb)) goto L_97219c;
    v0 = vset_u32(LD32((sp + 28)));
    fa = v0.s[0];
    if (!(((uint32_t)fa) > 0x80000000u && ((uint32_t)fa) <= 0xff800000u)) goto L_97214c;
    x8 = x19 + 0x168ull;
    v0 = vset_u32(LD32((x19 + 360)));
    fa = v0.s[0];
    if (((((uint32_t)fa) > 0x80000000u && ((uint32_t)fa) <= 0xff800000u) || ((((uint32_t)fa) & 0x7fffffffu) == 0))) goto L_972188;
    v1 = vset_u32(LD32((x19 + 372)));
    x9 = (uint32_t)(0xc5acu);
    x9 = (uint32_t)(((uint32_t)x9 & 0xffffu) | 0x37270000u);
    v2 = vset_u32((uint32_t)x9);
    ffa = v1.f[0]; ffb = v2.f[0];
    if (ffa <= ffb) goto L_972188;
    v2 = vset_u32(LD32((sp + 28)));
    fa = v2.s[0];
    if (!((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u)) goto L_97219c;
    fa = v0.s[0];
    if (!(((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u) || ((((uint32_t)fa) & 0x7fffffffu) == 0))) goto L_972164;
    goto L_972178;
L_97214c:
    if (!((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u)) goto L_97219c;
    x8 = x19 + 0x168ull;
    v0 = vset_u32(LD32((x19 + 360)));
    fa = v0.s[0];
    if ((((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u) || ((((uint32_t)fa) & 0x7fffffffu) == 0))) goto L_972178;
    v1 = vset_u32(LD32((x19 + 372)));
L_972164:
    x9 = (uint32_t)(0xc5acu);
    x9 = (uint32_t)(((uint32_t)x9 & 0xffffu) | 0xb7270000u);
    v2 = vset_u32((uint32_t)x9);
    ffa = v1.f[0]; ffb = v2.f[0];
    if (!(ffa >= ffb)) goto L_97219c;
L_972178:
    v1 = vset_u32(LD32((sp + 28)));
    ffa = v1.f[0]; ffb = v0.f[0];
    if (ffa > ffb) goto L_972194;
    goto L_97219c;
L_972188:
    v1 = vset_u32(LD32((sp + 28)));
    ffa = v1.f[0]; ffb = v0.f[0];
    if (!(ffa < ffb)) goto L_97219c;
L_972194:
    v0 = vset_u32(LD32((sp + 28)));
    ST32((x8), v0.s[0]);
L_97219c:
    x8 = LD64((sp + 6208));
    if (x8 == 0) goto L_9723b8;
    x9 = LD64((sp + 6200));
    x8 = x8 + ((uint64_t)(x8 << 2));
    x21 = (uint64_t)((x8 & 0x1fffffffffffffffull) << 3);
    x25 = x9 + 0x14ull;
    goto L_9721c4;
L_9721b8:
    x25 = x25 + 0x28ull;
    fa = x21; fb = 0x28ull;
    x21 = x21 - 0x28ull;
    if (fa == fb) goto L_9723b8;
L_9721c4:
    x9 = LD64((x25 - 12));
    x10 = (uint64_t)(int64_t)(int32_t)LD32((x25 + 8));
    x8 = x23 + ((uint64_t)(x10 << 3));
    x8 = LD64((x8 + 448));
    x11 = LD64((sp + 984));
    x10 = x11 + x10 * x22;
    v1 = vset_u32(LD32((x25 - 4)));
    { uint64_t ea_ = (sp + 296);
    ST64(ea_, 0);
    ST64((ea_ + 8), x19);
    }
    v2 = vset_u32(LD32((x19 + 328)));
    v0 = vset_u64(LD64((x25)));
    { uint64_t ea_ = (sp + 312);
    ST64(ea_, x9);
    ST64((ea_ + 8), x8);
    }
    { uint64_t ea_ = (sp + 328);
    ST64(ea_, 0);
    ST64((ea_ + 8), x10);
    }
    ST32((sp + 344), v1.s[0]);
    v3 = vset_u64(LD64((x19 + 320)));
    v4 = vop_orr(v0, v0, 8, 16);
    v4 = vop_ins_elem(v4, v3, 1, 0, 64);
    x10 = sp + 0x5dull;
    ST128((x10 + 255), v4);
    ST32((sp + 364), v2.s[0]);
    ST64((sp + 376), x27);
    ST8((sp + 368), (uint32_t)x28);
    x10 = (uint32_t)(LD32((x25 + 16)));
    ST32((sp + 372), (uint32_t)x10);
    if (x8 == 0) goto L_97238c;
    fa = (uint32_t)x10; fb = 0x2u;
    if ((uint32_t)fa == (uint32_t)fb) goto L_97238c;
    if (x9 == 0) goto L_972308;
    x9 = LD64((x9 + 8));
    ffa = v0.f[0]; ffb = v12.f[0];
    if (!(ffa > ffb)) goto L_972250;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x1u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x48ull;
    goto L_972268;
L_972250:
    ffa = v0.f[0]; ffb = v13.f[0];
    if (!(ffa < ffb)) goto L_972274;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x2u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x50ull;
L_972268:
    x11 = LD64((x10));
    x11 = (x11 | x9);
    ST64((x10), x11);
L_972274:
    ffa = v1.f[0]; ffb = v12.f[0];
    if (!(ffa > ffb)) goto L_972290;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x4u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x58ull;
    goto L_9722a8;
L_972290:
    ffa = v1.f[0]; ffb = v13.f[0];
    if (!(ffa < ffb)) goto L_9722b4;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x8u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x60ull;
L_9722a8:
    x11 = LD64((x10));
    x11 = (x11 | x9);
    ST64((x10), x11);
L_9722b4:
    v0 = vop_dup_elem(v0, 1, 32, 1);
    ffa = v0.f[0]; ffb = v13.f[0];
    if (!(ffa < ffb)) goto L_9722d4;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x10u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x68ull;
    goto L_9722ec;
L_9722d4:
    ffa = v0.f[0]; ffb = v12.f[0];
    if (!(ffa > ffb)) goto L_9722f8;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x20u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x70ull;
L_9722ec:
    x11 = LD64((x10));
    x11 = (x11 | x9);
    ST64((x10), x11);
L_9722f8:
    x10 = LD64((x8 + 64));
    x9 = (x10 | x9);
    ST64((x8 + 64), x9);
    x10 = (uint32_t)(LD32((sp + 372)));
L_972308:
    x9 = (uint32_t)(LD32((x8 + 120)));
    x11 = (uint32_t)(LD32((x19 + 440)));
    x11 = (uint32_t)(((uint32_t)x11 | (uint32_t)x9));
    ST32((x19 + 440), (uint32_t)x11);
    if ((uint32_t)x10 != 0) goto L_972328;
    x10 = (uint32_t)(LD32((x19 + 448)));
    x9 = (uint32_t)(((uint32_t)x10 | (uint32_t)x9));
    ST32((x19 + 448), (uint32_t)x9);
L_972328:
    x9 = LD64((x8 + 72));
    { uint64_t ea_ = (x19 + 384);
    uint64_t l1_ = LD64(ea_), l2_ = LD64((ea_ + 8));
    x11 = l1_;
    x10 = l2_;
    }
    x9 = (x10 | x9);
    ST64((x19 + 392), x9);
    x9 = LD64((x8 + 80));
    { uint64_t ea_ = (x19 + 400);
    uint64_t l1_ = LD64(ea_), l2_ = LD64((ea_ + 8));
    x10 = l1_;
    x12 = l2_;
    }
    x9 = (x10 | x9);
    ST64((x19 + 400), x9);
    x9 = LD64((x8 + 88));
    x9 = (x12 | x9);
    ST64((x19 + 408), x9);
    x9 = LD64((x8 + 96));
    { uint64_t ea_ = (x19 + 416);
    uint64_t l1_ = LD64(ea_), l2_ = LD64((ea_ + 8));
    x10 = l1_;
    x12 = l2_;
    }
    x9 = (x10 | x9);
    ST64((x19 + 416), x9);
    x9 = LD64((x8 + 104));
    x9 = (x12 | x9);
    ST64((x19 + 424), x9);
    x9 = LD64((x8 + 112));
    x10 = LD64((x19 + 432));
    x9 = (x10 | x9);
    ST64((x19 + 432), x9);
    x8 = LD64((x8 + 64));
    x8 = (x11 | x8);
    ST64((x19 + 384), x8);
L_97238c:
    x8 = (uint32_t)(LD8((x19 + 453)));
    if (((x8 >> 7) & 1)) goto L_9721b8;
    x0 = LD64((x19 + 280));
    if (x0 == 0) goto L_9721b8;
    x8 = (uint32_t)(LD8((x0 + 8)));
    if (!((x8 >> 0) & 1)) goto L_9721b8;
    x8 = LD64((x0));
    x8 = LD64((x8 + 8));
    x1 = sp + 0x128ull;
    { uint64_t t_ = x8;
    x30 = 0x19723b4ull;
    c->x[0] = x0; c->x[1] = x1; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->sp = sp;
    static const GuestFunc *ic_; PU_S0; RT_CALL_IC(c, t_, ic_); PU_S1(10, t_); }
    v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    goto L_9721b8;
L_9723b8:
    x8 = LD64((sp + 11376));
    if (x8 == 0) goto L_9725d4;
    x9 = LD64((sp + 11368));
    x8 = x8 + ((uint64_t)(x8 << 2));
    x21 = (uint64_t)((x8 & 0x1fffffffffffffffull) << 3);
    x25 = x9 + 0x14ull;
    goto L_9723e0;
L_9723d4:
    x25 = x25 + 0x28ull;
    fa = x21; fb = 0x28ull;
    x21 = x21 - 0x28ull;
    if (fa == fb) goto L_9725d4;
L_9723e0:
    x9 = LD64((x25 - 12));
    x10 = (uint64_t)(int64_t)(int32_t)LD32((x25 + 8));
    x8 = x23 + ((uint64_t)(x10 << 3));
    x8 = LD64((x8 + 448));
    x11 = LD64((sp + 984));
    x10 = x11 + x10 * x22;
    v1 = vset_u32(LD32((x25 - 4)));
    { uint64_t ea_ = (sp + 296);
    ST64(ea_, 0);
    ST64((ea_ + 8), x19);
    }
    v2 = vset_u32(LD32((x19 + 328)));
    v0 = vset_u64(LD64((x25)));
    { uint64_t ea_ = (sp + 312);
    ST64(ea_, x9);
    ST64((ea_ + 8), x8);
    }
    { uint64_t ea_ = (sp + 328);
    ST64(ea_, 0);
    ST64((ea_ + 8), x10);
    }
    ST32((sp + 344), v1.s[0]);
    v3 = vset_u64(LD64((x19 + 320)));
    v4 = vop_orr(v0, v0, 8, 16);
    v4 = vop_ins_elem(v4, v3, 1, 0, 64);
    x10 = sp + 0x5dull;
    ST128((x10 + 255), v4);
    ST32((sp + 364), v2.s[0]);
    ST64((sp + 376), x27);
    ST8((sp + 368), (uint32_t)x28);
    x10 = (uint32_t)(LD32((x25 + 16)));
    ST32((sp + 372), (uint32_t)x10);
    if (x8 == 0) goto L_9725a8;
    fa = (uint32_t)x10; fb = 0x2u;
    if ((uint32_t)fa == (uint32_t)fb) goto L_9725a8;
    if (x9 == 0) goto L_972524;
    x9 = LD64((x9 + 8));
    ffa = v0.f[0]; ffb = v12.f[0];
    if (!(ffa > ffb)) goto L_97246c;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x1u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x48ull;
    goto L_972484;
L_97246c:
    ffa = v0.f[0]; ffb = v13.f[0];
    if (!(ffa < ffb)) goto L_972490;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x2u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x50ull;
L_972484:
    x11 = LD64((x10));
    x11 = (x11 | x9);
    ST64((x10), x11);
L_972490:
    ffa = v1.f[0]; ffb = v12.f[0];
    if (!(ffa > ffb)) goto L_9724ac;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x4u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x58ull;
    goto L_9724c4;
L_9724ac:
    ffa = v1.f[0]; ffb = v13.f[0];
    if (!(ffa < ffb)) goto L_9724d0;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x8u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x60ull;
L_9724c4:
    x11 = LD64((x10));
    x11 = (x11 | x9);
    ST64((x10), x11);
L_9724d0:
    v0 = vop_dup_elem(v0, 1, 32, 1);
    ffa = v0.f[0]; ffb = v13.f[0];
    if (!(ffa < ffb)) goto L_9724f0;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x10u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x68ull;
    goto L_972508;
L_9724f0:
    ffa = v0.f[0]; ffb = v12.f[0];
    if (!(ffa > ffb)) goto L_972514;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x20u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x70ull;
L_972508:
    x11 = LD64((x10));
    x11 = (x11 | x9);
    ST64((x10), x11);
L_972514:
    x10 = LD64((x8 + 64));
    x9 = (x10 | x9);
    ST64((x8 + 64), x9);
    x10 = (uint32_t)(LD32((sp + 372)));
L_972524:
    x9 = (uint32_t)(LD32((x8 + 120)));
    x11 = (uint32_t)(LD32((x19 + 440)));
    x11 = (uint32_t)(((uint32_t)x11 | (uint32_t)x9));
    ST32((x19 + 440), (uint32_t)x11);
    if ((uint32_t)x10 != 0) goto L_972544;
    x10 = (uint32_t)(LD32((x19 + 448)));
    x9 = (uint32_t)(((uint32_t)x10 | (uint32_t)x9));
    ST32((x19 + 448), (uint32_t)x9);
L_972544:
    x9 = LD64((x8 + 72));
    { uint64_t ea_ = (x19 + 384);
    uint64_t l1_ = LD64(ea_), l2_ = LD64((ea_ + 8));
    x11 = l1_;
    x10 = l2_;
    }
    x9 = (x10 | x9);
    ST64((x19 + 392), x9);
    x9 = LD64((x8 + 80));
    { uint64_t ea_ = (x19 + 400);
    uint64_t l1_ = LD64(ea_), l2_ = LD64((ea_ + 8));
    x10 = l1_;
    x12 = l2_;
    }
    x9 = (x10 | x9);
    ST64((x19 + 400), x9);
    x9 = LD64((x8 + 88));
    x9 = (x12 | x9);
    ST64((x19 + 408), x9);
    x9 = LD64((x8 + 96));
    { uint64_t ea_ = (x19 + 416);
    uint64_t l1_ = LD64(ea_), l2_ = LD64((ea_ + 8));
    x10 = l1_;
    x12 = l2_;
    }
    x9 = (x10 | x9);
    ST64((x19 + 416), x9);
    x9 = LD64((x8 + 104));
    x9 = (x12 | x9);
    ST64((x19 + 424), x9);
    x9 = LD64((x8 + 112));
    x10 = LD64((x19 + 432));
    x9 = (x10 | x9);
    ST64((x19 + 432), x9);
    x8 = LD64((x8 + 64));
    x8 = (x11 | x8);
    ST64((x19 + 384), x8);
L_9725a8:
    x8 = (uint32_t)(LD8((x19 + 453)));
    if (((x8 >> 7) & 1)) goto L_9723d4;
    x0 = LD64((x19 + 280));
    if (x0 == 0) goto L_9723d4;
    x8 = (uint32_t)(LD8((x0 + 8)));
    if (!((x8 >> 0) & 1)) goto L_9723d4;
    x8 = LD64((x0));
    x8 = LD64((x8 + 8));
    x1 = sp + 0x128ull;
    { uint64_t t_ = x8;
    x30 = 0x19725d0ull;
    c->x[0] = x0; c->x[1] = x1; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->sp = sp;
    static const GuestFunc *ic_; PU_S0; RT_CALL_IC(c, t_, ic_); PU_S1(11, t_); }
    v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    goto L_9723d4;
L_9725d4:
    v0 = vset_u32(LD32((x19 + 532)));
    fa = v0.s[0];
    if (!((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_9725f8;
    v0 = vset_u32(LD32((x19 + 536)));
    fa = v0.s[0];
    if (!((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_9725f8;
    v0 = vset_u32(LD32((x19 + 540)));
    fa = v0.s[0];
    if (((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_972d7c;
L_9725f8:
    x8 = LD64((sp + 184));
    ST64((sp + 968), x8);
    x8 = LD64((sp + 160));
    ST64((sp + 976), x8);
    ST64((sp + 992), 0);
    x8 = (uint32_t)(0x3f800000u);
    ST32((sp + 1000), (uint32_t)x8);
    x8 = LD64((sp + 176));
    ST64((sp + 984), x8);
    ST32((sp + 952), 0u);
    x8 = LD64((x19 + 296));
    if (x8 == 0) goto L_972d7c;
    x9 = (uint32_t)(0x0u);
    x10 = (uint32_t)(0x0u);
    goto L_972640;
L_972634:
    x10 = x9;
L_972638:
    x8 = LD64((x8 + 24));
    if (x8 == 0) goto L_9726a8;
L_972640:
    x11 = LD64((x8 + 8));
    x12 = (uint32_t)(LD8((x11 + 133)));
    if (!((x12 >> 2) & 1)) goto L_972638;
    x10 = LD64((x11 + 16));
    x12 = x23 + (uint64_t)(int64_t)(int32_t)(uint32_t)x9 * (uint64_t)(int64_t)(int32_t)(uint32_t)x22;
    ST64((x12 + 128), x10);
    if (x10 == 0) goto L_972634;
    x9 = (uint64_t)((uint64_t)((int64_t)(x9 << 32) >> 32));
    x10 = (uint32_t)(LD32((x11 + 24)));
    x11 = LD64((x11 + 32));
    x9 = x23 + ((uint64_t)(x9 << 4));
    ST32((x9), (uint32_t)x10);
    ST64((x9 + 8), x11);
    x9 = (uint64_t)(int64_t)(int32_t)LD32((sp + 952));
    x10 = x23 + ((uint64_t)(x9 << 4));
    x11 = x23 + x9 * x22;
    ST64((x11 + 144), x10);
    x10 = LD64((x8 + 8));
    x12 = (uint32_t)(LD32((x10 + 132)));
    x12 = (uint32_t)(((uint32_t)x12 & 0x400u));
    ST32((x11 + 136), (uint32_t)x12);
    x11 = x23 + ((uint64_t)(x9 << 3));
    ST64((x11 + 448), x10);
    x9 = (uint32_t)((uint32_t)x9 + 0x1u);
    ST32((sp + 952), (uint32_t)x9);
    goto L_972634;
L_9726a8:
    if ((uint32_t)x10 == 0) goto L_972d7c;
    fa = (uint32_t)x10; fb = 0x1u;
    if ((int32_t)(uint32_t)fa < (int32_t)(uint32_t)fb) goto L_9727ac;
    x25 = 0x0ull;
    x21 = x19 + 0x140ull;
    x27 = LD64((sp + 32));
    x28 = LD64((sp + 176));
L_9726c4:
    x8 = LD64((x27));
    v0 = LD128((x8));
    x8 = LD64((x8 + 16));
    ST64((sp + 288), x8);
    ST128((sp + 272), v0);
    v0 = vset_u32(LD32((x19 + 532)));
    v1 = vset_f32(fneg_f32(v0.f[0]));
    fa = v0.s[0];
    v1 = vset_u32(((((uint32_t)fa) > 0x80000000u && ((uint32_t)fa) <= 0xff800000u)) ? v1.s[0] : v0.s[0]);
    v2 = vset_u64(LD64((x19 + 536)));
    v3 = vop_fcmltz(v2, 32, 2);
    v4 = vop_fneg(v2, 32, 2);
    v3 = vop_bsl(v3, v4, v2, 1);
    v3 = vop_fmul(v3, v11, 32, 2);
    v4 = vset_u64(LD64((sp + 288)));
    v3 = vop_fadd(v3, v4, 32, 2);
    v0 = vop_ext(v0, v0, 4, 1);
    v0 = vop_ext(v0, v2, 12, 1);
    v0 = vop_ins_elem(v0, v1, 3, 0, 32);
    ST64((sp + 288), v3.d[0]);
    v1 = LD128((sp + 192));
    v0 = vop_fmul(v0, v1, 32, 4);
    v1 = LD128((sp + 272));
    v0 = vop_fadd(v0, v1, 32, 4);
    ST128((sp + 272), v0);
    x8 = LD64((x28));
    ST64((sp + 432), x8);
    ST32((sp + 420), (uint32_t)x26);
    ST32((sp + 428), (uint32_t)x25);
    x8 = LD64((x21));
    x9 = LD64((sp + 216));
    ST64((x9), x8);
    x8 = (uint32_t)(LD32((x21 + 8)));
    ST32((x9 + 8), (uint32_t)x8);
    ST64((sp + 1032), 0);
    ST32((sp + 1040), 0u);
    ST64((sp + 296), x20);
    ST32((sp + 324), (uint32_t)x24);
    x8 = LD64((x20));
    x8 = LD64((x8 + 16));
    x8 = LD64((x8 + 64));
    x9 = (uint32_t)(0xa8u);
    x8 = x8 + x24 * x9;
    x8 = (uint32_t)(LD32((x8 + 136)));
    ST32((sp + 320), (uint32_t)x8);
    x1 = sp + 0x128ull;
    x2 = sp + 0x180ull;
    x4 = sp + 0x110ull;
    x0 = x20;
    x3 = (uint32_t)(0x4u);
    x5 = x21;
    x30 = 0x1972794ull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[3] = x3; c->x[4] = x4; c->x[5] = x5; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->sp = sp;
    { PU_S0; f_7bdfe4(c); PU_S1(12, 0); }
    v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    x25 = x25 + 0x1ull;
    x8 = (uint64_t)(int64_t)(int32_t)LD32((sp + 952));
    x28 = x28 + 0x28ull;
    x27 = x27 + 0x10ull;
    fa = x25; fb = x8;
    if ((int64_t)fa < (int64_t)fb) goto L_9726c4;
L_9727ac:
    x8 = LD64((sp + 6208));
    x27 = sp + 0x3c0ull;
    x28 = (uint32_t)(0x1u);
    if (x8 == 0) goto L_972b60;
    x9 = LD64((sp + 6200));
    x8 = x8 + ((uint64_t)(x8 << 2));
    x8 = (uint64_t)((x8 & 0x1fffffffffffffffull) << 3);
    x9 = x9 + 0x24ull;
L_9727cc:
    x10 = (uint32_t)(LD32((x9)));
    if ((uint32_t)x10 == 0) goto L_9727e4;
    x9 = x9 + 0x28ull;
    fa = x8; fb = 0x28ull;
    x8 = x8 - 0x28ull;
    if (fa != fb) goto L_9727cc;
    goto L_972944;
L_9727e4:
    x8 = (uint32_t)(0xc5acu);
    x8 = (uint32_t)(((uint32_t)x8 & 0xffffu) | 0x37270000u);
    v0 = vset_u32((uint32_t)x8);
    v1 = vset_u32(LD32((sp + 24)));
    ffa = v1.f[0]; ffb = v0.f[0];
    if (!(ffa >= ffb)) goto L_972890;
    v0 = LD128((sp + 256));
    fa = v0.s[0];
    if (!(((uint32_t)fa) > 0x80000000u && ((uint32_t)fa) <= 0xff800000u)) goto L_972844;
    v0 = vset_u32(LD32((x19 + 356)));
    fa = v0.s[0];
    if (((((uint32_t)fa) > 0x80000000u && ((uint32_t)fa) <= 0xff800000u) || ((((uint32_t)fa) & 0x7fffffffu) == 0))) goto L_97287c;
    v1 = vset_u32(LD32((x19 + 368)));
    x8 = (uint32_t)(0xc5acu);
    x8 = (uint32_t)(((uint32_t)x8 & 0xffffu) | 0x37270000u);
    v2 = vset_u32((uint32_t)x8);
    ffa = v1.f[0]; ffb = v2.f[0];
    if (ffa <= ffb) goto L_97287c;
    v2 = LD128((sp + 256));
    fa = v2.s[0];
    if (!((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u)) goto L_972890;
    fa = v0.s[0];
    if (!(((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u) || ((((uint32_t)fa) & 0x7fffffffu) == 0))) goto L_972858;
    goto L_97286c;
L_972844:
    if (!((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u)) goto L_972890;
    v0 = vset_u32(LD32((x19 + 356)));
    fa = v0.s[0];
    if ((((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u) || ((((uint32_t)fa) & 0x7fffffffu) == 0))) goto L_97286c;
    v1 = vset_u32(LD32((x19 + 368)));
L_972858:
    x8 = (uint32_t)(0xc5acu);
    x8 = (uint32_t)(((uint32_t)x8 & 0xffffu) | 0xb7270000u);
    v2 = vset_u32((uint32_t)x8);
    ffa = v1.f[0]; ffb = v2.f[0];
    if (!(ffa >= ffb)) goto L_972890;
L_97286c:
    v1 = LD128((sp + 256));
    ffa = v1.f[0]; ffb = v0.f[0];
    if (ffa > ffb) goto L_972888;
    goto L_972890;
L_97287c:
    v1 = LD128((sp + 256));
    ffa = v1.f[0]; ffb = v0.f[0];
    if (!(ffa < ffb)) goto L_972890;
L_972888:
    v0 = LD128((sp + 256));
    ST32((x19 + 356), v0.s[0]);
L_972890:
    x8 = (uint32_t)(0xc5acu);
    x8 = (uint32_t)(((uint32_t)x8 & 0xffffu) | 0x37270000u);
    v0 = vset_u32((uint32_t)x8);
    v1 = vset_u32(LD32((sp + 20)));
    ffa = v1.f[0]; ffb = v0.f[0];
    if (!(ffa >= ffb)) goto L_972944;
    v0 = vset_u32(LD32((sp + 28)));
    fa = v0.s[0];
    if (!(((uint32_t)fa) > 0x80000000u && ((uint32_t)fa) <= 0xff800000u)) goto L_9728f4;
    x8 = x19 + 0x168ull;
    v0 = vset_u32(LD32((x19 + 360)));
    fa = v0.s[0];
    if (((((uint32_t)fa) > 0x80000000u && ((uint32_t)fa) <= 0xff800000u) || ((((uint32_t)fa) & 0x7fffffffu) == 0))) goto L_972930;
    v1 = vset_u32(LD32((x19 + 372)));
    x9 = (uint32_t)(0xc5acu);
    x9 = (uint32_t)(((uint32_t)x9 & 0xffffu) | 0x37270000u);
    v2 = vset_u32((uint32_t)x9);
    ffa = v1.f[0]; ffb = v2.f[0];
    if (ffa <= ffb) goto L_972930;
    v2 = vset_u32(LD32((sp + 28)));
    fa = v2.s[0];
    if (!((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u)) goto L_972944;
    fa = v0.s[0];
    if (!(((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u) || ((((uint32_t)fa) & 0x7fffffffu) == 0))) goto L_97290c;
    goto L_972920;
L_9728f4:
    if (!((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u)) goto L_972944;
    x8 = x19 + 0x168ull;
    v0 = vset_u32(LD32((x19 + 360)));
    fa = v0.s[0];
    if ((((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u) || ((((uint32_t)fa) & 0x7fffffffu) == 0))) goto L_972920;
    v1 = vset_u32(LD32((x19 + 372)));
L_97290c:
    x9 = (uint32_t)(0xc5acu);
    x9 = (uint32_t)(((uint32_t)x9 & 0xffffu) | 0xb7270000u);
    v2 = vset_u32((uint32_t)x9);
    ffa = v1.f[0]; ffb = v2.f[0];
    if (!(ffa >= ffb)) goto L_972944;
L_972920:
    v1 = vset_u32(LD32((sp + 28)));
    ffa = v1.f[0]; ffb = v0.f[0];
    if (ffa > ffb) goto L_97293c;
    goto L_972944;
L_972930:
    v1 = vset_u32(LD32((sp + 28)));
    ffa = v1.f[0]; ffb = v0.f[0];
    if (!(ffa < ffb)) goto L_972944;
L_97293c:
    v0 = vset_u32(LD32((sp + 28)));
    ST32((x8), v0.s[0]);
L_972944:
    x8 = LD64((sp + 6208));
    if (x8 == 0) goto L_972b60;
    x9 = LD64((sp + 6200));
    x8 = x8 + ((uint64_t)(x8 << 2));
    x21 = (uint64_t)((x8 & 0x1fffffffffffffffull) << 3);
    x25 = x9 + 0x14ull;
    goto L_97296c;
L_972960:
    x25 = x25 + 0x28ull;
    fa = x21; fb = 0x28ull;
    x21 = x21 - 0x28ull;
    if (fa == fb) goto L_972b60;
L_97296c:
    x9 = LD64((x25 - 12));
    x10 = (uint64_t)(int64_t)(int32_t)LD32((x25 + 8));
    x8 = x23 + ((uint64_t)(x10 << 3));
    x8 = LD64((x8 + 448));
    x11 = LD64((sp + 984));
    x10 = x11 + x10 * x22;
    v1 = vset_u32(LD32((x25 - 4)));
    { uint64_t ea_ = (sp + 296);
    ST64(ea_, 0);
    ST64((ea_ + 8), x19);
    }
    v2 = vset_u32(LD32((x19 + 328)));
    v0 = vset_u64(LD64((x25)));
    { uint64_t ea_ = (sp + 312);
    ST64(ea_, x9);
    ST64((ea_ + 8), x8);
    }
    { uint64_t ea_ = (sp + 328);
    ST64(ea_, 0);
    ST64((ea_ + 8), x10);
    }
    ST32((sp + 344), v1.s[0]);
    v3 = vset_u64(LD64((x19 + 320)));
    v4 = vop_orr(v0, v0, 8, 16);
    v4 = vop_ins_elem(v4, v3, 1, 0, 64);
    x10 = sp + 0x5dull;
    ST128((x10 + 255), v4);
    ST32((sp + 364), v2.s[0]);
    ST64((sp + 376), x27);
    ST8((sp + 368), (uint32_t)x28);
    x10 = (uint32_t)(LD32((x25 + 16)));
    ST32((sp + 372), (uint32_t)x10);
    if (x8 == 0) goto L_972b34;
    fa = (uint32_t)x10; fb = 0x2u;
    if ((uint32_t)fa == (uint32_t)fb) goto L_972b34;
    if (x9 == 0) goto L_972ab0;
    x9 = LD64((x9 + 8));
    ffa = v0.f[0]; ffb = v12.f[0];
    if (!(ffa > ffb)) goto L_9729f8;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x1u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x48ull;
    goto L_972a10;
L_9729f8:
    ffa = v0.f[0]; ffb = v13.f[0];
    if (!(ffa < ffb)) goto L_972a1c;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x2u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x50ull;
L_972a10:
    x11 = LD64((x10));
    x11 = (x11 | x9);
    ST64((x10), x11);
L_972a1c:
    ffa = v1.f[0]; ffb = v12.f[0];
    if (!(ffa > ffb)) goto L_972a38;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x4u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x58ull;
    goto L_972a50;
L_972a38:
    ffa = v1.f[0]; ffb = v13.f[0];
    if (!(ffa < ffb)) goto L_972a5c;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x8u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x60ull;
L_972a50:
    x11 = LD64((x10));
    x11 = (x11 | x9);
    ST64((x10), x11);
L_972a5c:
    v0 = vop_dup_elem(v0, 1, 32, 1);
    ffa = v0.f[0]; ffb = v13.f[0];
    if (!(ffa < ffb)) goto L_972a7c;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x10u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x68ull;
    goto L_972a94;
L_972a7c:
    ffa = v0.f[0]; ffb = v12.f[0];
    if (!(ffa > ffb)) goto L_972aa0;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x20u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x70ull;
L_972a94:
    x11 = LD64((x10));
    x11 = (x11 | x9);
    ST64((x10), x11);
L_972aa0:
    x10 = LD64((x8 + 64));
    x9 = (x10 | x9);
    ST64((x8 + 64), x9);
    x10 = (uint32_t)(LD32((sp + 372)));
L_972ab0:
    x9 = (uint32_t)(LD32((x8 + 120)));
    x11 = (uint32_t)(LD32((x19 + 440)));
    x11 = (uint32_t)(((uint32_t)x11 | (uint32_t)x9));
    ST32((x19 + 440), (uint32_t)x11);
    if ((uint32_t)x10 != 0) goto L_972ad0;
    x10 = (uint32_t)(LD32((x19 + 448)));
    x9 = (uint32_t)(((uint32_t)x10 | (uint32_t)x9));
    ST32((x19 + 448), (uint32_t)x9);
L_972ad0:
    x9 = LD64((x8 + 72));
    { uint64_t ea_ = (x19 + 384);
    uint64_t l1_ = LD64(ea_), l2_ = LD64((ea_ + 8));
    x11 = l1_;
    x10 = l2_;
    }
    x9 = (x10 | x9);
    ST64((x19 + 392), x9);
    x9 = LD64((x8 + 80));
    { uint64_t ea_ = (x19 + 400);
    uint64_t l1_ = LD64(ea_), l2_ = LD64((ea_ + 8));
    x10 = l1_;
    x12 = l2_;
    }
    x9 = (x10 | x9);
    ST64((x19 + 400), x9);
    x9 = LD64((x8 + 88));
    x9 = (x12 | x9);
    ST64((x19 + 408), x9);
    x9 = LD64((x8 + 96));
    { uint64_t ea_ = (x19 + 416);
    uint64_t l1_ = LD64(ea_), l2_ = LD64((ea_ + 8));
    x10 = l1_;
    x12 = l2_;
    }
    x9 = (x10 | x9);
    ST64((x19 + 416), x9);
    x9 = LD64((x8 + 104));
    x9 = (x12 | x9);
    ST64((x19 + 424), x9);
    x9 = LD64((x8 + 112));
    x10 = LD64((x19 + 432));
    x9 = (x10 | x9);
    ST64((x19 + 432), x9);
    x8 = LD64((x8 + 64));
    x8 = (x11 | x8);
    ST64((x19 + 384), x8);
L_972b34:
    x8 = (uint32_t)(LD8((x19 + 453)));
    if (((x8 >> 7) & 1)) goto L_972960;
    x0 = LD64((x19 + 280));
    if (x0 == 0) goto L_972960;
    x8 = (uint32_t)(LD8((x0 + 8)));
    if (!((x8 >> 0) & 1)) goto L_972960;
    x8 = LD64((x0));
    x8 = LD64((x8 + 8));
    x1 = sp + 0x128ull;
    { uint64_t t_ = x8;
    x30 = 0x1972b5cull;
    c->x[0] = x0; c->x[1] = x1; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->sp = sp;
    static const GuestFunc *ic_; PU_S0; RT_CALL_IC(c, t_, ic_); PU_S1(13, t_); }
    v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    goto L_972960;
L_972b60:
    x8 = LD64((sp + 11376));
    if (x8 == 0) goto L_972d7c;
    x9 = LD64((sp + 11368));
    x8 = x8 + ((uint64_t)(x8 << 2));
    x21 = (uint64_t)((x8 & 0x1fffffffffffffffull) << 3);
    x25 = x9 + 0x14ull;
    goto L_972b88;
L_972b7c:
    x25 = x25 + 0x28ull;
    fa = x21; fb = 0x28ull;
    x21 = x21 - 0x28ull;
    if (fa == fb) goto L_972d7c;
L_972b88:
    x9 = LD64((x25 - 12));
    x10 = (uint64_t)(int64_t)(int32_t)LD32((x25 + 8));
    x8 = x23 + ((uint64_t)(x10 << 3));
    x8 = LD64((x8 + 448));
    x11 = LD64((sp + 984));
    x10 = x11 + x10 * x22;
    v1 = vset_u32(LD32((x25 - 4)));
    { uint64_t ea_ = (sp + 296);
    ST64(ea_, 0);
    ST64((ea_ + 8), x19);
    }
    v2 = vset_u32(LD32((x19 + 328)));
    v0 = vset_u64(LD64((x25)));
    { uint64_t ea_ = (sp + 312);
    ST64(ea_, x9);
    ST64((ea_ + 8), x8);
    }
    { uint64_t ea_ = (sp + 328);
    ST64(ea_, 0);
    ST64((ea_ + 8), x10);
    }
    ST32((sp + 344), v1.s[0]);
    v3 = vset_u64(LD64((x19 + 320)));
    v4 = vop_orr(v0, v0, 8, 16);
    v4 = vop_ins_elem(v4, v3, 1, 0, 64);
    x10 = sp + 0x5dull;
    ST128((x10 + 255), v4);
    ST32((sp + 364), v2.s[0]);
    ST64((sp + 376), x27);
    ST8((sp + 368), (uint32_t)x28);
    x10 = (uint32_t)(LD32((x25 + 16)));
    ST32((sp + 372), (uint32_t)x10);
    if (x8 == 0) goto L_972d50;
    fa = (uint32_t)x10; fb = 0x2u;
    if ((uint32_t)fa == (uint32_t)fb) goto L_972d50;
    if (x9 == 0) goto L_972ccc;
    x9 = LD64((x9 + 8));
    ffa = v0.f[0]; ffb = v12.f[0];
    if (!(ffa > ffb)) goto L_972c14;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x1u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x48ull;
    goto L_972c2c;
L_972c14:
    ffa = v0.f[0]; ffb = v13.f[0];
    if (!(ffa < ffb)) goto L_972c38;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x2u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x50ull;
L_972c2c:
    x11 = LD64((x10));
    x11 = (x11 | x9);
    ST64((x10), x11);
L_972c38:
    ffa = v1.f[0]; ffb = v12.f[0];
    if (!(ffa > ffb)) goto L_972c54;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x4u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x58ull;
    goto L_972c6c;
L_972c54:
    ffa = v1.f[0]; ffb = v13.f[0];
    if (!(ffa < ffb)) goto L_972c78;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x8u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x60ull;
L_972c6c:
    x11 = LD64((x10));
    x11 = (x11 | x9);
    ST64((x10), x11);
L_972c78:
    v0 = vop_dup_elem(v0, 1, 32, 1);
    ffa = v0.f[0]; ffb = v13.f[0];
    if (!(ffa < ffb)) goto L_972c98;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x10u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x68ull;
    goto L_972cb0;
L_972c98:
    ffa = v0.f[0]; ffb = v12.f[0];
    if (!(ffa > ffb)) goto L_972cbc;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x20u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x70ull;
L_972cb0:
    x11 = LD64((x10));
    x11 = (x11 | x9);
    ST64((x10), x11);
L_972cbc:
    x10 = LD64((x8 + 64));
    x9 = (x10 | x9);
    ST64((x8 + 64), x9);
    x10 = (uint32_t)(LD32((sp + 372)));
L_972ccc:
    x9 = (uint32_t)(LD32((x8 + 120)));
    x11 = (uint32_t)(LD32((x19 + 440)));
    x11 = (uint32_t)(((uint32_t)x11 | (uint32_t)x9));
    ST32((x19 + 440), (uint32_t)x11);
    if ((uint32_t)x10 != 0) goto L_972cec;
    x10 = (uint32_t)(LD32((x19 + 448)));
    x9 = (uint32_t)(((uint32_t)x10 | (uint32_t)x9));
    ST32((x19 + 448), (uint32_t)x9);
L_972cec:
    x9 = LD64((x8 + 72));
    { uint64_t ea_ = (x19 + 384);
    uint64_t l1_ = LD64(ea_), l2_ = LD64((ea_ + 8));
    x11 = l1_;
    x10 = l2_;
    }
    x9 = (x10 | x9);
    ST64((x19 + 392), x9);
    x9 = LD64((x8 + 80));
    { uint64_t ea_ = (x19 + 400);
    uint64_t l1_ = LD64(ea_), l2_ = LD64((ea_ + 8));
    x10 = l1_;
    x12 = l2_;
    }
    x9 = (x10 | x9);
    ST64((x19 + 400), x9);
    x9 = LD64((x8 + 88));
    x9 = (x12 | x9);
    ST64((x19 + 408), x9);
    x9 = LD64((x8 + 96));
    { uint64_t ea_ = (x19 + 416);
    uint64_t l1_ = LD64(ea_), l2_ = LD64((ea_ + 8));
    x10 = l1_;
    x12 = l2_;
    }
    x9 = (x10 | x9);
    ST64((x19 + 416), x9);
    x9 = LD64((x8 + 104));
    x9 = (x12 | x9);
    ST64((x19 + 424), x9);
    x9 = LD64((x8 + 112));
    x10 = LD64((x19 + 432));
    x9 = (x10 | x9);
    ST64((x19 + 432), x9);
    x8 = LD64((x8 + 64));
    x8 = (x11 | x8);
    ST64((x19 + 384), x8);
L_972d50:
    x8 = (uint32_t)(LD8((x19 + 453)));
    if (((x8 >> 7) & 1)) goto L_972b7c;
    x0 = LD64((x19 + 280));
    if (x0 == 0) goto L_972b7c;
    x8 = (uint32_t)(LD8((x0 + 8)));
    if (!((x8 >> 0) & 1)) goto L_972b7c;
    x8 = LD64((x0));
    x8 = LD64((x8 + 8));
    x1 = sp + 0x128ull;
    { uint64_t t_ = x8;
    x30 = 0x1972d78ull;
    c->x[0] = x0; c->x[1] = x1; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->sp = sp;
    static const GuestFunc *ic_; PU_S0; RT_CALL_IC(c, t_, ic_); PU_S1(14, t_); }
    v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    goto L_972b7c;
L_972d7c:
    x0 = sp + 0x3c0ull;
    x30 = 0x1972d84ull;
    c->x[0] = x0; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->sp = sp;
    { PU_S0; f_97777c(c); PU_S1(15, 0); }
    v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    x26 = (uint32_t)(0x1u);
    x28 = sp + 0x3c0ull;
    x8 = LD64((sp + 184));
    ST64((sp + 968), x8);
    x8 = LD64((sp + 160));
    ST64((sp + 976), x8);
    x8 = LD64((sp + 176));
    ST64((sp + 984), x8);
    ST32((sp + 952), 0u);
    x8 = LD64((x19 + 296));
    if (x8 == 0) goto L_972f54;
    x9 = (uint32_t)(0x0u);
    x10 = (uint32_t)(0x0u);
    goto L_972dc8;
L_972dbc:
    x10 = x9;
L_972dc0:
    x8 = LD64((x8 + 24));
    if (x8 == 0) goto L_972e34;
L_972dc8:
    x11 = LD64((x8 + 8));
    x12 = (uint32_t)(LD8((x11 + 133)));
    fa = ((uint32_t)x12 & 0x6u);
    if ((uint32_t)fa == 0) goto L_972dc0;
    x10 = LD64((x11 + 16));
    x12 = x23 + (uint64_t)(int64_t)(int32_t)(uint32_t)x9 * (uint64_t)(int64_t)(int32_t)(uint32_t)x22;
    ST64((x12 + 128), x10);
    if (x10 == 0) goto L_972dbc;
    x9 = (uint64_t)((uint64_t)((int64_t)(x9 << 32) >> 32));
    x10 = (uint32_t)(LD32((x11 + 24)));
    x11 = LD64((x11 + 32));
    x9 = x23 + ((uint64_t)(x9 << 4));
    ST32((x9), (uint32_t)x10);
    ST64((x9 + 8), x11);
    x9 = (uint64_t)(int64_t)(int32_t)LD32((sp + 952));
    x10 = x23 + ((uint64_t)(x9 << 4));
    x11 = x23 + x9 * x22;
    ST64((x11 + 144), x10);
    x10 = LD64((x8 + 8));
    x12 = (uint32_t)(LD32((x10 + 132)));
    x12 = (uint32_t)(((uint32_t)x12 & 0x600u));
    ST32((x11 + 136), (uint32_t)x12);
    x11 = x23 + ((uint64_t)(x9 << 3));
    ST64((x11 + 448), x10);
    x9 = (uint32_t)((uint32_t)x9 + 0x1u);
    ST32((sp + 952), (uint32_t)x9);
    goto L_972dbc;
L_972e34:
    fa = (uint32_t)x10; fb = 0x1u;
    if ((int32_t)(uint32_t)fa < (int32_t)(uint32_t)fb) goto L_972f54;
    x25 = 0x0ull;
    x21 = x19 + 0x140ull;
    x27 = LD64((sp + 48));
L_972e48:
    x8 = LD64((x27 - 16));
    ST64((sp + 432), x8);
    x8 = (uint32_t)(LD32((x27 - 8)));
    ST32((sp + 428), (uint32_t)x25);
    ST32((sp + 420), (uint32_t)x8);
    v3 = vset_u64(LD64((x19 + 320)));
    v0 = LD128((sp + 256));
    v0 = vop_fadd(v3, v0, 32, 2);
    v4 = vset_u32(LD32((x19 + 328)));
    v2 = vop_movi(0x0ull, 0);
    v1 = vset_f32(v4.f[0] + v2.f[0]);
    v4 = vset_f32(v4.f[0] - v1.f[0]);
    x9 = sp + 0x3c0ull;
    ST64((x9 + 60), v0.d[0]);
    ST32((sp + 1028), v1.s[0]);
    v3 = vop_fsub(v3, v0, 32, 2);
    ST64((sp + 1032), v3.d[0]);
    ST32((sp + 1040), v4.s[0]);
    x10 = LD64((sp + 240));
    x8 = LD64((x10));
    x11 = LD64((sp + 224));
    ST64((x11), x8);
    x8 = (uint32_t)(LD32((x10 + 8)));
    ST32((x11 + 8), (uint32_t)x8);
    v3 = vset_u32(LD32((sp + 1004)));
    v4 = vset_u32(LD32((sp + 1008)));
    v3 = vset_f32(v3.f[0] * v3.f[0]);
    v4 = vset_f32(v4.f[0] * v4.f[0]);
    v4 = vset_f32(v3.f[0] + v4.f[0]);
    v3 = vset_u32(LD32((sp + 1012)));
    v5 = vset_f32(v3.f[0] * v3.f[0]);
    v4 = vset_f32(v4.f[0] + v5.f[0]);
    fa = v4.s[0];
    if (((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_972eec;
    v2 = vset_f32(sqrtf(v4.f[0]));
    v4 = vset_f32(v10.f[0] / v2.f[0]);
    v5 = vset_u64(LD64((x9 + 44)));
    v5 = vop_fmul_elem(v5, v4, 0, 32, 2);
    ST64((x9 + 44), v5.d[0]);
    v3 = vset_f32(v4.f[0] * v3.f[0]);
    ST32((sp + 1012), v3.s[0]);
L_972eec:
    ST32((sp + 1016), v2.s[0]);
    x8 = LD64((x27));
    x3 = (uint32_t)(LD32((x8)));
    x4 = LD64((x8 + 8));
    ST64((sp + 272), v0.d[0]);
    ST32((sp + 280), v1.s[0]);
    ST64((sp + 296), x20);
    ST32((sp + 324), (uint32_t)x24);
    x8 = LD64((x20));
    x8 = LD64((x8 + 16));
    x8 = LD64((x8 + 64));
    x9 = (uint32_t)(0xa8u);
    x8 = x8 + x24 * x9;
    x8 = (uint32_t)(LD32((x8 + 136)));
    ST32((sp + 320), (uint32_t)x8);
    x1 = sp + 0x128ull;
    x2 = sp + 0x180ull;
    x5 = sp + 0x110ull;
    x0 = x20;
    x6 = x21;
    x30 = 0x1972f40ull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[3] = x3; c->x[4] = x4; c->x[5] = x5; c->x[6] = x6; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->v[5] = v5; c->sp = sp;
    { PU_S0; f_7bd5bc(c); PU_S1(16, 0); }
    v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    x25 = x25 + 0x1ull;
    x8 = (uint64_t)(int64_t)(int32_t)LD32((sp + 952));
    x27 = x27 + 0x28ull;
    fa = x25; fb = x8;
    if ((int64_t)fa < (int64_t)fb) goto L_972e48;
L_972f54:
    x8 = LD64((sp + 6208));
    if (x8 == 0) goto L_9732a0;
    x25 = (uint32_t)(0x0u);
    fa = v15.s[0];
    v0 = vop_movi(0x0ull, 0);
    v1 = vset_u32(LD32((sp + 60)));
    v9 = vset_u32((!((((uint32_t)fa) & 0x7fffffffu) == 0)) ? v1.s[0] : v0.s[0]);
    v1 = vset_u32(LD32((sp + 56)));
    v8 = vset_u32((!((((uint32_t)fa) & 0x7fffffffu) == 0)) ? v1.s[0] : v0.s[0]);
    v0 = vset_u32(LD32((sp + 11412)));
    v0 = vset_f32(v10.f[0] - v0.f[0]);
    v14 = vset_f32(v15.f[0] * v0.f[0]);
    x21 = LD64((sp + 6200));
    x27 = x21 + x8 * x22;
    goto L_972fa8;
L_972f90:
    x8 = (uint32_t)(LD32((x21 + 36)));
    fa = (uint32_t)x8; fb = 0x0u;
    x25 = (uint32_t)(((uint32_t)fa != (uint32_t)fb) ? 0u : (uint32_t)(0u + 1));
    x21 = x21 + 0x28ull;
    fa = x21; fb = x27;
    if (fa == fb) goto L_9731b0;
L_972fa8:
    x9 = LD64((x21 + 8));
    x10 = (uint64_t)(int64_t)(int32_t)LD32((x21 + 28));
    x8 = x23 + ((uint64_t)(x10 << 3));
    x8 = LD64((x8 + 448));
    x11 = LD64((sp + 984));
    x10 = x11 + x10 * x22;
    v1 = vset_u32(LD32((x21 + 16)));
    { uint64_t ea_ = (sp + 296);
    ST64(ea_, 0);
    ST64((ea_ + 8), x19);
    }
    v2 = vset_u32(LD32((x19 + 328)));
    v0 = vset_u64(LD64((x21 + 20)));
    { uint64_t ea_ = (sp + 312);
    ST64(ea_, x9);
    ST64((ea_ + 8), x8);
    }
    { uint64_t ea_ = (sp + 328);
    ST64(ea_, 0);
    ST64((ea_ + 8), x10);
    }
    ST32((sp + 344), v1.s[0]);
    v3 = vset_u64(LD64((x19 + 320)));
    v4 = vop_orr(v0, v0, 8, 16);
    v4 = vop_ins_elem(v4, v3, 1, 0, 64);
    x10 = sp + 0x5dull;
    ST128((x10 + 255), v4);
    ST32((sp + 364), v2.s[0]);
    ST64((sp + 376), x28);
    ST8((sp + 368), (uint32_t)x26);
    x10 = (uint32_t)(LD32((x21 + 36)));
    ST32((sp + 372), (uint32_t)x10);
    if (x8 == 0) goto L_973170;
    fa = (uint32_t)x10; fb = 0x2u;
    if ((uint32_t)fa == (uint32_t)fb) goto L_973170;
    if (x9 == 0) goto L_9730ec;
    x9 = LD64((x9 + 8));
    ffa = v0.f[0]; ffb = v12.f[0];
    if (!(ffa > ffb)) goto L_973034;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x1u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x48ull;
    goto L_97304c;
L_973034:
    ffa = v0.f[0]; ffb = v13.f[0];
    if (!(ffa < ffb)) goto L_973058;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x2u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x50ull;
L_97304c:
    x11 = LD64((x10));
    x11 = (x11 | x9);
    ST64((x10), x11);
L_973058:
    ffa = v1.f[0]; ffb = v12.f[0];
    if (!(ffa > ffb)) goto L_973074;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x4u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x58ull;
    goto L_97308c;
L_973074:
    ffa = v1.f[0]; ffb = v13.f[0];
    if (!(ffa < ffb)) goto L_973098;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x8u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x60ull;
L_97308c:
    x11 = LD64((x10));
    x11 = (x11 | x9);
    ST64((x10), x11);
L_973098:
    v0 = vop_dup_elem(v0, 1, 32, 1);
    ffa = v0.f[0]; ffb = v13.f[0];
    if (!(ffa < ffb)) goto L_9730b8;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x10u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x68ull;
    goto L_9730d0;
L_9730b8:
    ffa = v0.f[0]; ffb = v12.f[0];
    if (!(ffa > ffb)) goto L_9730dc;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x20u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x70ull;
L_9730d0:
    x11 = LD64((x10));
    x11 = (x11 | x9);
    ST64((x10), x11);
L_9730dc:
    x10 = LD64((x8 + 64));
    x9 = (x10 | x9);
    ST64((x8 + 64), x9);
    x10 = (uint32_t)(LD32((sp + 372)));
L_9730ec:
    x9 = (uint32_t)(LD32((x8 + 120)));
    x11 = (uint32_t)(LD32((x19 + 440)));
    x11 = (uint32_t)(((uint32_t)x11 | (uint32_t)x9));
    ST32((x19 + 440), (uint32_t)x11);
    if ((uint32_t)x10 != 0) goto L_97310c;
    x10 = (uint32_t)(LD32((x19 + 448)));
    x9 = (uint32_t)(((uint32_t)x10 | (uint32_t)x9));
    ST32((x19 + 448), (uint32_t)x9);
L_97310c:
    x9 = LD64((x8 + 72));
    { uint64_t ea_ = (x19 + 384);
    uint64_t l1_ = LD64(ea_), l2_ = LD64((ea_ + 8));
    x11 = l1_;
    x10 = l2_;
    }
    x9 = (x10 | x9);
    ST64((x19 + 392), x9);
    x9 = LD64((x8 + 80));
    { uint64_t ea_ = (x19 + 400);
    uint64_t l1_ = LD64(ea_), l2_ = LD64((ea_ + 8));
    x10 = l1_;
    x12 = l2_;
    }
    x9 = (x10 | x9);
    ST64((x19 + 400), x9);
    x9 = LD64((x8 + 88));
    x9 = (x12 | x9);
    ST64((x19 + 408), x9);
    x9 = LD64((x8 + 96));
    { uint64_t ea_ = (x19 + 416);
    uint64_t l1_ = LD64(ea_), l2_ = LD64((ea_ + 8));
    x10 = l1_;
    x12 = l2_;
    }
    x9 = (x10 | x9);
    ST64((x19 + 416), x9);
    x9 = LD64((x8 + 104));
    x9 = (x12 | x9);
    ST64((x19 + 424), x9);
    x9 = LD64((x8 + 112));
    x10 = LD64((x19 + 432));
    x9 = (x10 | x9);
    ST64((x19 + 432), x9);
    x8 = LD64((x8 + 64));
    x8 = (x11 | x8);
    ST64((x19 + 384), x8);
L_973170:
    x8 = (uint32_t)(LD8((x19 + 453)));
    if (((x8 >> 7) & 1)) goto L_973198;
    x0 = LD64((x19 + 280));
    if (x0 == 0) goto L_973198;
    x8 = (uint32_t)(LD8((x0 + 8)));
    if (!((x8 >> 0) & 1)) goto L_973198;
    x8 = LD64((x0));
    x8 = LD64((x8 + 8));
    x1 = sp + 0x128ull;
    { uint64_t t_ = x8;
    x30 = 0x1973198ull;
    c->x[0] = x0; c->x[1] = x1; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->sp = sp;
    static const GuestFunc *ic_; PU_S0; RT_CALL_IC(c, t_, ic_); PU_S1(17, t_); }
    v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
L_973198:
    if (!((x25 >> 0) & 1)) goto L_972f90;
    x21 = x21 + 0x28ull;
    x25 = (uint32_t)(0x1u);
    fa = x21; fb = x27;
    if (fa != fb) goto L_972fa8;
    goto L_9731b4;
L_9731b0:
    if ((uint32_t)x8 != 0) goto L_9732a0;
L_9731b4:
    v1 = vset_f32(v9.f[0] * v14.f[0]);
    x8 = (uint32_t)(0x126fu);
    x8 = (uint32_t)(((uint32_t)x8 & 0xffffu) | 0x3a030000u);
    v0 = vset_u32((uint32_t)x8);
    v2 = vset_f32(v9.f[0] * v0.f[0]);
    v1 = vset_f32(v2.f[0] + v1.f[0]);
    v2 = vset_f32(fneg_f32(v1.f[0]));
    fa = v1.s[0];
    v2 = vset_u32((((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u)) ? v1.s[0] : v2.s[0]);
    x8 = (uint32_t)(0xc5acu);
    x8 = (uint32_t)(((uint32_t)x8 & 0xffffu) | 0x37270000u);
    v3 = vset_u32((uint32_t)x8);
    ffa = v2.f[0]; ffb = v3.f[0];
    if (!(ffa >= ffb)) goto L_973230;
    v2 = vset_u32(LD32((x19 + 344)));
    fa = v1.s[0];
    if (!(((uint32_t)fa) > 0x80000000u && ((uint32_t)fa) <= 0xff800000u)) goto L_973204;
    fa = v2.s[0];
    if (((((uint32_t)fa) > 0x80000000u && ((uint32_t)fa) <= 0xff800000u) || ((((uint32_t)fa) & 0x7fffffffu) == 0))) goto L_973224;
    fa = v1.s[0];
L_973204:
    if (!((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u)) goto L_97321c;
    fa = v2.s[0];
    if (!(((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u) || ((((uint32_t)fa) & 0x7fffffffu) == 0))) goto L_97321c;
    ffa = v1.f[0]; ffb = v2.f[0];
    if (ffa > ffb) goto L_97322c;
    goto L_973230;
L_97321c:
    v1 = vset_f32(v1.f[0] + v2.f[0]);
    goto L_97322c;
L_973224:
    ffa = v1.f[0]; ffb = v2.f[0];
    if (!(ffa < ffb)) goto L_973230;
L_97322c:
    ST32((x19 + 344), v1.s[0]);
L_973230:
    v1 = vset_f32(v8.f[0] * v14.f[0]);
    v0 = vset_f32(v8.f[0] * v0.f[0]);
    v0 = vset_f32(v0.f[0] + v1.f[0]);
    v1 = vset_f32(fneg_f32(v0.f[0]));
    fa = v0.s[0];
    v1 = vset_u32((((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u)) ? v0.s[0] : v1.s[0]);
    x8 = (uint32_t)(0xc5acu);
    x8 = (uint32_t)(((uint32_t)x8 & 0xffffu) | 0x37270000u);
    v2 = vset_u32((uint32_t)x8);
    ffa = v1.f[0]; ffb = v2.f[0];
    if (!(ffa >= ffb)) goto L_9732a0;
    v1 = vset_u32(LD32((x19 + 348)));
    fa = v0.s[0];
    if (!(((uint32_t)fa) > 0x80000000u && ((uint32_t)fa) <= 0xff800000u)) goto L_973274;
    fa = v1.s[0];
    if (((((uint32_t)fa) > 0x80000000u && ((uint32_t)fa) <= 0xff800000u) || ((((uint32_t)fa) & 0x7fffffffu) == 0))) goto L_973294;
    fa = v0.s[0];
L_973274:
    if (!((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u)) goto L_97328c;
    fa = v1.s[0];
    if (!(((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u) || ((((uint32_t)fa) & 0x7fffffffu) == 0))) goto L_97328c;
    ffa = v0.f[0]; ffb = v1.f[0];
    if (ffa > ffb) goto L_97329c;
    goto L_9732a0;
L_97328c:
    v0 = vset_f32(v0.f[0] + v1.f[0]);
    goto L_97329c;
L_973294:
    ffa = v0.f[0]; ffb = v1.f[0];
    if (!(ffa < ffb)) goto L_9732a0;
L_97329c:
    ST32((x19 + 348), v0.s[0]);
L_9732a0:
    x8 = LD64((sp + 11376));
    x27 = sp + 0x3c0ull;
    x28 = (uint32_t)(0x1u);
    x26 = (uint32_t)(0x400u);
    if (x8 == 0) goto L_971d1c;
    x9 = LD64((sp + 11368));
    x8 = x8 + ((uint64_t)(x8 << 2));
    x21 = (uint64_t)((x8 & 0x1fffffffffffffffull) << 3);
    x25 = x9 + 0x14ull;
    goto L_9732d4;
L_9732c8:
    x25 = x25 + 0x28ull;
    fa = x21; fb = 0x28ull;
    x21 = x21 - 0x28ull;
    if (fa == fb) goto L_971d1c;
L_9732d4:
    x9 = LD64((x25 - 12));
    x10 = (uint64_t)(int64_t)(int32_t)LD32((x25 + 8));
    x8 = x23 + ((uint64_t)(x10 << 3));
    x8 = LD64((x8 + 448));
    x11 = LD64((sp + 984));
    x10 = x11 + x10 * x22;
    v1 = vset_u32(LD32((x25 - 4)));
    { uint64_t ea_ = (sp + 296);
    ST64(ea_, 0);
    ST64((ea_ + 8), x19);
    }
    v2 = vset_u32(LD32((x19 + 328)));
    v0 = vset_u64(LD64((x25)));
    { uint64_t ea_ = (sp + 312);
    ST64(ea_, x9);
    ST64((ea_ + 8), x8);
    }
    { uint64_t ea_ = (sp + 328);
    ST64(ea_, 0);
    ST64((ea_ + 8), x10);
    }
    ST32((sp + 344), v1.s[0]);
    v3 = vset_u64(LD64((x19 + 320)));
    v4 = vop_orr(v0, v0, 8, 16);
    v4 = vop_ins_elem(v4, v3, 1, 0, 64);
    x10 = sp + 0x5dull;
    ST128((x10 + 255), v4);
    ST32((sp + 364), v2.s[0]);
    ST64((sp + 376), x27);
    ST8((sp + 368), (uint32_t)x28);
    x10 = (uint32_t)(LD32((x25 + 16)));
    ST32((sp + 372), (uint32_t)x10);
    if (x8 == 0) goto L_97349c;
    fa = (uint32_t)x10; fb = 0x2u;
    if ((uint32_t)fa == (uint32_t)fb) goto L_97349c;
    if (x9 == 0) goto L_973418;
    x9 = LD64((x9 + 8));
    ffa = v0.f[0]; ffb = v12.f[0];
    if (!(ffa > ffb)) goto L_973360;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x1u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x48ull;
    goto L_973378;
L_973360:
    ffa = v0.f[0]; ffb = v13.f[0];
    if (!(ffa < ffb)) goto L_973384;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x2u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x50ull;
L_973378:
    x11 = LD64((x10));
    x11 = (x11 | x9);
    ST64((x10), x11);
L_973384:
    ffa = v1.f[0]; ffb = v12.f[0];
    if (!(ffa > ffb)) goto L_9733a0;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x4u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x58ull;
    goto L_9733b8;
L_9733a0:
    ffa = v1.f[0]; ffb = v13.f[0];
    if (!(ffa < ffb)) goto L_9733c4;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x8u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x60ull;
L_9733b8:
    x11 = LD64((x10));
    x11 = (x11 | x9);
    ST64((x10), x11);
L_9733c4:
    v0 = vop_dup_elem(v0, 1, 32, 1);
    ffa = v0.f[0]; ffb = v13.f[0];
    if (!(ffa < ffb)) goto L_9733e4;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x10u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x68ull;
    goto L_9733fc;
L_9733e4:
    ffa = v0.f[0]; ffb = v12.f[0];
    if (!(ffa > ffb)) goto L_973408;
    x10 = (uint32_t)(LD32((x8 + 120)));
    x10 = (uint32_t)(((uint32_t)x10 | 0x20u));
    ST32((x8 + 120), (uint32_t)x10);
    x10 = x8 + 0x70ull;
L_9733fc:
    x11 = LD64((x10));
    x11 = (x11 | x9);
    ST64((x10), x11);
L_973408:
    x10 = LD64((x8 + 64));
    x9 = (x10 | x9);
    ST64((x8 + 64), x9);
    x10 = (uint32_t)(LD32((sp + 372)));
L_973418:
    x9 = (uint32_t)(LD32((x8 + 120)));
    x11 = (uint32_t)(LD32((x19 + 440)));
    x11 = (uint32_t)(((uint32_t)x11 | (uint32_t)x9));
    ST32((x19 + 440), (uint32_t)x11);
    if ((uint32_t)x10 != 0) goto L_973438;
    x10 = (uint32_t)(LD32((x19 + 448)));
    x9 = (uint32_t)(((uint32_t)x10 | (uint32_t)x9));
    ST32((x19 + 448), (uint32_t)x9);
L_973438:
    x9 = LD64((x8 + 72));
    { uint64_t ea_ = (x19 + 384);
    uint64_t l1_ = LD64(ea_), l2_ = LD64((ea_ + 8));
    x11 = l1_;
    x10 = l2_;
    }
    x9 = (x10 | x9);
    ST64((x19 + 392), x9);
    x9 = LD64((x8 + 80));
    { uint64_t ea_ = (x19 + 400);
    uint64_t l1_ = LD64(ea_), l2_ = LD64((ea_ + 8));
    x10 = l1_;
    x12 = l2_;
    }
    x9 = (x10 | x9);
    ST64((x19 + 400), x9);
    x9 = LD64((x8 + 88));
    x9 = (x12 | x9);
    ST64((x19 + 408), x9);
    x9 = LD64((x8 + 96));
    { uint64_t ea_ = (x19 + 416);
    uint64_t l1_ = LD64(ea_), l2_ = LD64((ea_ + 8));
    x10 = l1_;
    x12 = l2_;
    }
    x9 = (x10 | x9);
    ST64((x19 + 416), x9);
    x9 = LD64((x8 + 104));
    x9 = (x12 | x9);
    ST64((x19 + 424), x9);
    x9 = LD64((x8 + 112));
    x10 = LD64((x19 + 432));
    x9 = (x10 | x9);
    ST64((x19 + 432), x9);
    x8 = LD64((x8 + 64));
    x8 = (x11 | x8);
    ST64((x19 + 384), x8);
L_97349c:
    x8 = (uint32_t)(LD8((x19 + 453)));
    if (((x8 >> 7) & 1)) goto L_9732c8;
    x0 = LD64((x19 + 280));
    if (x0 == 0) goto L_9732c8;
    x8 = (uint32_t)(LD8((x0 + 8)));
    if (!((x8 >> 0) & 1)) goto L_9732c8;
    x8 = LD64((x0));
    x8 = LD64((x8 + 8));
    x1 = sp + 0x128ull;
    { uint64_t t_ = x8;
    x30 = 0x19734c4ull;
    c->x[0] = x0; c->x[1] = x1; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->sp = sp;
    static const GuestFunc *ic_; PU_S0; RT_CALL_IC(c, t_, ic_); PU_S1(18, t_); }
    v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    goto L_9732c8;
L_9734c8:
    x9 = 0x0ull;
    x22 = (uint32_t)(0x2u);
    x22 = (uint32_t)(((uint32_t)x22 & 0xffffu) | 0x100000u);
    v10 = vop_movi(0x0ull, 0);
    v11 = vop_movi(0x0ull, 0);
    v12 = vset_u32(0x3f800000u) /* 1.0 */;
    goto L_9734f4;
L_9734e4:
    x9 = LD64((sp + 168));
    x9 = x9 + 0x1ull;
    fa = x9; fb = 0xcull;
    if (fa == fb) goto L_973f80;
L_9734f4:
    x8 = LD64((sp + 184));
    ST64((sp + 168), x9);
    x10 = x8 + ((uint64_t)(x9 << 5));
    x9 = LD64((x10 + 360));
    if (x9 == 0) goto L_9734e4;
    x8 = LD64((sp + 184));
    x8 = (uint32_t)(LD32((x8 + 740)));
    if ((uint32_t)x8 == 0) goto L_9734e4;
    x10 = LD64((x10 + 352));
    x9 = x10 + ((uint64_t)(x9 << 3));
    ST64((sp + 176), x9);
    x9 = (uint32_t)(0x1u);
    goto L_97353c;
L_973528:
    PU_MARK(3);
    x10 = LD64((sp + 192));
    x10 = x10 + 0x8ull;
    x11 = LD64((sp + 176));
    fa = x10; fb = x11;
    if (fa == fb) goto L_9734e4;
L_97353c:
    ST64((sp + 192), x10);
    if ((uint32_t)x9 == 0) goto L_973528;
    x11 = (uint32_t)(0x0u);
    x9 = LD64((x10));
    ST64((sp + 216), x9);
    x24 = LD64((x9 + 32));
    goto L_973578;
L_973558:
    x8 = LD64((sp + 184));
    x8 = (uint32_t)(LD32((x8 + 740)));
    x24 = x24 + x28;
    x11 = (uint32_t)(LD32((sp + 224)));
L_973568:
    x11 = (uint32_t)((uint32_t)x11 + 0x1u);
    x9 = x8;
    fa = (uint32_t)x11; fb = (uint32_t)x8;
    if ((uint32_t)fa == (uint32_t)fb) goto L_973528;
L_973578:
    x9 = LD64((sp + 216));
    x9 = LD64((x9));
    x27 = LD64((x9 + ((uint64_t)(uint32_t)x11 << 3)));
    fa = x27; fb = 0x1ull;
    if (cond_holds(flags_add64(fa, fb), 0)) goto L_973f78;
    ST32((sp + 224), (uint32_t)x11);
    x28 = 0x0ull;
    x23 = (uint32_t)(0x1u);
    ST64((sp + 240), x24);
    goto L_9735fc;
L_9735a0:
    x8 = x20 + 0x158ull;
    x9 = LD64((x24));
    ST64((x20 + 368), x9);
    x9 = (uint32_t)(LD32((x24 + 8)));
    ST32((x20 + 376), (uint32_t)x9);
    ST64((x24), v11.d[0]);
    ST32((x20 + 364), 0u);
    x9 = LD64((x24));
    ST64((x8), x9);
    x9 = (uint32_t)(LD32((x24 + 8)));
    ST32((x8 + 8), (uint32_t)x9);
    x8 = (uint32_t)(LD32((x20 + 452)));
    x8 = (uint32_t)(((uint32_t)x8 & 0xfffdffffu));
    ST32((x20 + 452), (uint32_t)x8);
    x9 = LD64((x20 + 248));
    ST32((x9 + 56), (uint32_t)x8);
    ST64((x20 + 576), v11.d[0]);
    ST32((x20 + 584), 0u);
    x24 = LD64((sp + 240));
L_9735ec:
    PMT_SLOT_END();
    x23 = (uint64_t)((x23 & 0x7fffffffffffffffull) << 1);
    x28 = x28 + 0x40ull;
    fa = (uint32_t)x28; fb = 0x1000u;
    if ((uint32_t)fa == (uint32_t)fb) goto L_973558;
L_9735fc:
    if (x23 & x27) {
        /* PU: the free slots from here to the next live one (or the word's end) at once */
        const uint32_t q_ = pu_next_live(x27, (uint32_t)x28 >> 6);
        x28 = (uint64_t)q_ << 6;
        x23 = q_ < 64 ? 1ull << q_ : 0;
        if (q_ == 64) {
            fa = 0x1000u; fb = 0x1000u;
            goto L_973558;
        }
    }
    PU_CNT(2);
    x8 = x24 + x28;
    x20 = LD64((x8 + 32));
    PMT_SLOT(x20);
    x25 = x20 + 0x14cull;
    x8 = (uint32_t)(LD32((x8 + 56)));
    fa = ((uint32_t)x8 & (uint32_t)x22);
    if ((uint32_t)fa == 0) goto L_9736f0;
    if (!((x8 >> 17) & 1)) goto L_9735ec;
    v0 = vset_u32(LD32((x20 + 572)));
    v1 = vset_u64(LD64((x25 + 232)));
    v2 = vset_u32(LD32((x20 + 328)));
    v3 = vset_u64(LD64((x20 + 320)));
    ST64((x25 + 232), v3.d[0]);
    ST32((x20 + 572), v2.s[0]);
    v1 = vop_fsub(v3, v1, 32, 2);
    v0 = vset_f32(v2.f[0] - v0.f[0]);
    ST64((x25), v1.d[0]);
    ST32((x20 + 340), v0.s[0]);
    x8 = LD64((x25));
    ST64((sp + 960), x8);
    x8 = (uint32_t)(LD32((x25 + 8)));
    ST32((sp + 968), (uint32_t)x8);
    v0 = vset_u32(LD32((x20 + 576)));
    fa = v0.s[0];
    if (!((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_97367c;
    v0 = vset_u32(LD32((x20 + 580)));
    fa = v0.s[0];
    if (!((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_97367c;
    v0 = vset_u32(LD32((x20 + 584)));
    fa = v0.s[0];
    if (((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_973690;
L_97367c:
    x8 = x20 + 0x240ull;
    x9 = LD64((x8));
    ST64((x25), x9);
    x8 = (uint32_t)(LD32((x8 + 8)));
    ST32((x25 + 8), (uint32_t)x8);
L_973690:
    x0 = x20;
    x30 = 0x1973698ull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[3] = x3; c->x[4] = x4; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->v[5] = v5; c->v[6] = v6; c->v[7] = v7; c->sp = sp;
    { PU_S0; f_96bf2c(c); PU_S1(19, 0); }
    x0 = c->x[0]; x1 = c->x[1]; v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    x8 = LD64((x25 + 24));
    ST64((x20 + 368), x8);
    x8 = (uint32_t)(LD32((x25 + 32)));
    ST32((x20 + 376), (uint32_t)x8);
    ST64((x25 + 24), v11.d[0]);
    ST32((x20 + 364), 0u);
    x8 = LD64((x25 + 24));
    ST64((x20 + 344), x8);
    x8 = (uint32_t)(LD32((x25 + 32)));
    ST32((x20 + 352), (uint32_t)x8);
    x8 = (uint32_t)(LD32((x20 + 452)));
    x8 = (uint32_t)(((uint32_t)x8 & 0xfffdffffu));
    ST32((x20 + 452), (uint32_t)x8);
    x9 = LD64((x20 + 248));
    ST32((x9 + 56), (uint32_t)x8);
    ST64((x20 + 576), v11.d[0]);
    ST32((x20 + 584), 0u);
    x8 = LD64((sp + 960));
    ST64((x25), x8);
    x8 = (uint32_t)(LD32((sp + 968)));
    ST32((x25 + 8), (uint32_t)x8);
    goto L_9735ec;
L_9736f0:
    x26 = (uint32_t)(LD8((x20 + 189)));
    v13 = vset_u64(LD64((x20 + 320)));
    v14 = vset_u32(LD32((x20 + 328)));
    ST64((x25 + 232), v13.d[0]);
    ST32((x20 + 572), v14.s[0]);
    if ((uint32_t)x26 != 0) goto L_973790;
    x21 = LD64((x20 + 96));
    if (x21 == 0) goto L_973748;
    x8 = LD64((x21));
    x8 = LD64((x8 + 16));
    x0 = x21;
    { uint64_t t_ = x8;
    x30 = 0x1973720ull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[3] = x3; c->x[4] = x4; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->v[5] = v5; c->v[6] = v6; c->v[7] = v7; c->sp = sp;
    static const GuestFunc *ic_; PU_S0; RT_CALL_IC(c, t_, ic_); PU_S1(20, t_); }
    x0 = c->x[0]; x1 = c->x[1]; v3 = c->v[3];
    x8 = 0x877eull;
    x8 = (x8 & 0xffffffff0000ffffull) | 0xe35e0000ull;
    x8 = (x8 & 0xffff0000ffffffffull) | 0xa15500000000ull;
    x8 = (x8 & 0xffffffffffffull) | 0x9e39000000000000ull;
    fa = x0; fb = x8;
    if (fa != fb) goto L_973758;
    x8 = x21 + 0x14cull;
    x9 = x21 + 0x150ull;
    x10 = x21 + 0x154ull;
    goto L_973768;
L_973748:
    v0 = vop_movi(0x0ull, 0);
    v2 = vop_movi(0x0ull, 0);
    v1 = vop_movi(0x0ull, 0);
    goto L_973774;
L_973758:
    x10 = LD64((x20 + 96));
    x8 = x10 + 0x84ull;
    x9 = x10 + 0x88ull;
    x10 = x10 + 0x8cull;
L_973768:
    v2 = vset_u32(LD32((x9)));
    v0 = vset_u32(LD32((x8)));
    v1 = vset_u32(LD32((x10)));
L_973774:
    v0 = vop_ins_elem(v0, v2, 1, 0, 32);
    v2 = vset_u64(LD64((x20 + 132)));
    v0 = vop_fadd(v2, v0, 32, 2);
    ST64((x20 + 132), v0.d[0]);
    v0 = vset_u32(LD32((x20 + 140)));
    v0 = vset_f32(v1.f[0] + v0.f[0]);
    ST32((x20 + 140), v0.s[0]);
L_973790:
    x8 = (uint32_t)(LD32((x20 + 452)));
    x8 = (uint32_t)(((uint32_t)x8 & 0xfeffffffu));
    x9 = LD64((x20 + 248));
    x8 = (uint32_t)(((uint32_t)x8 | 0x20000000u));
    ST32((x20 + 452), (uint32_t)x8);
    ST32((x9 + 56), (uint32_t)x8);
    x8 = (uint32_t)(LD8((x20 + 200)));
    if ((uint32_t)x8 == 0) goto L_9739d4;
    x21 = LD64((x20 + 272));
    x19 = (uint32_t)(LD32((x20 + 216)));
    ST32((x21 + 348), (uint32_t)x19);
    x0 = LD64((x21 + 176));
    if (x0 == 0) goto L_9737f8;
    x8 = LD64((x0));
    x8 = LD64((x8 + 24));
    x1 = 0x877eull;
    x1 = (x1 & 0xffffffff0000ffffull) | 0xe35e0000ull;
    x1 = (x1 & 0xffff0000ffffffffull) | 0xa15500000000ull;
    x1 = (x1 & 0xffffffffffffull) | 0x9e39000000000000ull;
    { uint64_t t_ = x8;
    x30 = 0x19737e0ull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[3] = x3; c->x[4] = x4; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->v[5] = v5; c->v[6] = v6; c->v[7] = v7; c->sp = sp;
    static const GuestFunc *ic_; PU_S0; RT_CALL_IC(c, t_, ic_); PU_S1(21, t_); }
    x0 = c->x[0]; v3 = c->v[3];
    if ((uint32_t)x0 == 0) goto L_9737f8;
    x8 = LD64((x21 + 176));
    if (x8 == 0) goto L_9737f8;
    ST32((x8 + 488), (uint32_t)x19);
    x8 = LD64((x8 + 248));
    ST32((x8 + 60), (uint32_t)x19);
L_9737f8:
    v0 = vset_u32(LD32((x20 + 180)));
    v1 = vset_u32(LD32((x20 + 244)));
    v0 = vset_f32(v0.f[0] + v1.f[0]);
    ST32((x20 + 244), v0.s[0]);
    v8 = vset_u32(LD32((x20 + 328)));
    x8 = (uint32_t)(0xcccdu);
    x8 = (uint32_t)(((uint32_t)x8 & 0xffffu) | 0x3dcc0000u);
    v1 = vset_u32((uint32_t)x8);
    v0 = vset_f32(v0.f[0] / v1.f[0]);
    v1 = vset_f32(fmin_f32(v0.f[0], v12.f[0]));
    v0 = vop_movi(0x0ull, 0);
    v1 = vset_f32(fmax_f32(v1.f[0], v0.f[0]));
    v9 = vset_u64(LD64((x20 + 320)));
    v2 = vset_u64(LD64((x20 + 204)));
    v2 = vop_fsub(v2, v9, 32, 2);
    v1 = vop_fmul_elem(v2, v1, 0, 32, 2);
    v1 = vop_fadd(v9, v1, 32, 2);
    v15 = vop_fsub(v1, v9, 32, 2);
    v1 = vop_fmul(v15, v15, 32, 2);
    v1 = vop_faddp_scalar(v1, 32);
    v1 = vset_f32(v1.f[0] + v0.f[0]);
    v1 = vset_f32(sqrtf(v1.f[0]));
    v2 = vop_movi(0x3400000034000000ull, 0);
    ffa = v1.f[0]; ffb = v2.f[0];
    if (ffa < ffb) goto L_973878;
    x8 = (uint32_t)(0x999au);
    x8 = (uint32_t)(((uint32_t)x8 & 0xffffu) | 0x3e990000u);
    v0 = vset_u32((uint32_t)x8);
    v0 = vset_f32(fmin_f32(v1.f[0], v0.f[0]));
    v0 = vset_f32(v0.f[0] / v1.f[0]);
    v15 = vop_fmul_elem(v15, v0, 0, 32, 2);
    v0 = vset_f32(v0.f[0] * v10.f[0]);
L_973878:
    ST64((sp + 384), v15.d[0]);
    ST32((sp + 392), v0.s[0]);
    x0 = LD64((x20 + 280));
    if (x0 == 0) goto L_9738a0;
    x8 = (uint32_t)(LD8((x0 + 9)));
    if (!((x8 >> 1) & 1)) goto L_9738a0;
    x8 = LD64((x0));
    x8 = LD64((x8 + 32));
    x1 = sp + 0x180ull;
    { uint64_t t_ = x8;
    x30 = 0x19738a0ull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[3] = x3; c->x[4] = x4; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->v[5] = v5; c->v[6] = v6; c->v[7] = v7; c->sp = sp;
    static const GuestFunc *ic_; PU_S0; RT_CALL_IC(c, t_, ic_); PU_S1(22, t_); }
    v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
L_9738a0:
    v9 = vop_fadd(v9, v15, 32, 2);
    ST64((x20 + 320), v9.d[0]);
    ST32((x20 + 328), v8.s[0]);
    x8 = LD64((x20 + 248));
    ST64((x8 + 16), v9.d[0]);
    ST32((x8 + 24), v8.s[0]);
    x0 = sp + 0x190ull;
    x1 = x20;
    x2 = (uint32_t)(0x1u);
    x3 = (uint32_t)(0x400u);
    x30 = 0x19738ccull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[3] = x3; c->v[0] = v0; c->v[1] = v1; c->v[3] = v3; c->sp = sp;
    { PU_S0; f_96b63c(c); PU_S1(23, 0); }
    x8 = LD64((x20 + 272));
    x9 = LD64((x8 + 16));
    if (x9 == 0) goto L_9738e0;
    x19 = LD64((x9 + 80));
    goto L_9738e4;
L_9738e0:
    x19 = 0x0ull;
L_9738e4:
    v0 = vset_u64(LD64((sp + 400)));
    v1 = vop_fadd(v9, v0, 32, 2);
    ST128((sp + 256), v1);
    v0 = vset_u32(LD32((sp + 408)));
    v15 = vset_u32(LD32((sp + 420)));
    v8 = vset_f32(v8.f[0] + v0.f[0]);
    x22 = LD64((x20 + 464));
    x21 = (uint32_t)(LD32((x8 + 348)));
    v9 = vop_dup_elem(v1, 1, 32, 1);
    x0 = sp + 0x3c0ull;
    x30 = 0x1973910ull;
    c->x[0] = x0; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->sp = sp;
    { PU_S0; f_1f054c(c); PU_S1(24, 0); }
    x8 = LD64((sp + 64));
    x9 = (uint32_t)(0x1u);
    ST8((x8), (uint32_t)x9);
    x9 = (uint32_t)(0x7f80u);
    ST16((x8 + 2), (uint32_t)x9);
    ST64((sp + 296), 0);
    ST32((sp + 304), 0u);
    x8 = sp + 0x190ull;
    v0 = vset_u64(LD64((x8 + 12)));
    x8 = sp + 0x35ull;
    ST64((x8 + 255), v0.d[0]);
    ST32((sp + 316), v15.s[0]);
    x8 = (uint32_t)(0x4u);
    ST32((sp + 272), (uint32_t)x8);
    x8 = sp + 0x128ull;
    ST64((sp + 280), x8);
    x0 = LD64((x19 + 5864));
    ST64((sp + 440), x22);
    x8 = (uint32_t)(0x400u);
    ST32((sp + 448), (uint32_t)x8);
    x8 = sp + 0x110ull;
    ST64((sp + 456), x8);
    x2 = sp + 0x1b8ull;
    x4 = sp + 0x3c0ull;
    x1 = (uint32_t)(0x1u);
    x3 = x21;
    v0 = LD128((sp + 256));
    v1 = vset_u32(v9.s[0]);
    v2 = vset_u32(v8.s[0]);
    x5 = (uint32_t)(0x1u);
    x30 = 0x197398cull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[3] = x3; c->x[4] = x4; c->x[5] = x5; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->sp = sp;
    { PU_S0; f_9748c0(c); PU_S1(25, 0); }
    x19 = LD64((sp + 6208));
    x0 = sp + 0x3c0ull;
    x30 = 0x1973998ull;
    c->x[0] = x0; c->sp = sp;
    { PU_S0; f_977994(c); PU_S1(26, 0); }
    x1 = c->x[1]; v2 = c->v[2]; v3 = c->v[3];
    if (x19 == 0) goto L_9739c8;
    v0 = vset_u32(LD32((x20 + 244)));
    x8 = (uint32_t)(0xcccdu);
    x8 = (uint32_t)(((uint32_t)x8 & 0xffffu) | 0x3dcc0000u);
    v1 = vset_u32((uint32_t)x8);
    ffa = v0.f[0]; ffb = v1.f[0];
    x22 = (uint32_t)(0x2u);
    x22 = (uint32_t)(((uint32_t)x22 & 0xffffu) | 0x100000u);
    if (!(ffa >= ffb)) goto L_9739d4;
    x0 = x20;
    x30 = 0x19739c4ull;
    c->x[0] = x0; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->sp = sp;
    { PU_S0; f_96ca64(c); PU_S1(27, 0); }
    x1 = c->x[1]; v2 = c->v[2]; v3 = c->v[3];
    goto L_9739d4;
L_9739c8:
    ST8((x20 + 200), 0u);
    x22 = (uint32_t)(0x2u);
    x22 = (uint32_t)(((uint32_t)x22 & 0xffffu) | 0x100000u);
L_9739d4:
    v0 = vset_u32(LD32((x20 + 344)));
    fa = v0.s[0];
    if (!((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_9739f8;
    v1 = vset_u32(LD32((x20 + 348)));
    fa = v1.s[0];
    if (!((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_9739f8;
    v1 = vset_u32(LD32((x20 + 352)));
    fa = v1.s[0];
    if (((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_973f5c;
L_9739f8:
    v1 = vset_u32(LD32((x20 + 356)));
    fa = v1.s[0];
    if (!((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_973a1c;
    v2 = vset_u32(LD32((x20 + 360)));
    fa = v2.s[0];
    if (!((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_973a1c;
    v2 = vset_u32(LD32((x20 + 364)));
    fa = v2.s[0];
    if (((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_973aa8;
L_973a1c:
    fa = v1.s[0];
    if (!(((uint32_t)fa) > 0x80000000u && ((uint32_t)fa) <= 0xff800000u)) goto L_973a38;
    fa = v0.s[0];
    if (!(((uint32_t)fa) > 0x80000000u && ((uint32_t)fa) <= 0xff800000u)) goto L_973a38;
    ffa = v0.f[0]; ffb = v1.f[0];
    x8 = (uint32_t)((!(ffa < ffb)) ? 0u : (uint32_t)(0u + 1));
    goto L_973a50;
L_973a38:
    fa = v1.s[0];
    if (!((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u)) goto L_973a60;
    fa = v0.s[0];
    if (!((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u)) goto L_973a60;
    ffa = v0.f[0]; ffb = v1.f[0];
    x8 = (uint32_t)((!(ffa > ffb)) ? 0u : (uint32_t)(0u + 1));
L_973a50:
    fa = (uint32_t)x8; fb = 0x0u;
    v0 = vset_u32(((uint32_t)fa != (uint32_t)fb) ? v0.s[0] : v1.s[0]);
    ST32((x20 + 344), v0.s[0]);
    ST32((x20 + 356), 0u);
L_973a60:
    v0 = vset_u32(LD32((x20 + 360)));
    fa = v0.s[0];
    if (!(((uint32_t)fa) > 0x80000000u && ((uint32_t)fa) <= 0xff800000u)) goto L_973a84;
    v1 = vset_u32(LD32((x20 + 348)));
    fa = v1.s[0];
    if (!(((uint32_t)fa) > 0x80000000u && ((uint32_t)fa) <= 0xff800000u)) goto L_973a84;
    ffa = v1.f[0]; ffb = v0.f[0];
    v0 = vset_u32((ffa < ffb) ? v1.s[0] : v0.s[0]);
    goto L_973aa0;
L_973a84:
    fa = v0.s[0];
    if (!((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u)) goto L_973aa8;
    v1 = vset_u32(LD32((x20 + 348)));
    fa = v1.s[0];
    if (!((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u)) goto L_973aa8;
    ffa = v1.f[0]; ffb = v0.f[0];
    v0 = vset_u32((ffa > ffb) ? v1.s[0] : v0.s[0]);
L_973aa0:
    ST32((x20 + 348), v0.s[0]);
    ST32((x20 + 360), 0u);
L_973aa8:
    v8 = vset_u32(LD32((x20 + 556)));
    x8 = (uint32_t)(0xc0000000u);
    ST32((x20 + 556), (uint32_t)x8);
    x19 = (uint32_t)(LD32((x20 + 452)));
    x21 = (uint32_t)(0xffbfu);
    x21 = (uint32_t)(((uint32_t)x21 & 0xffffu) | 0xbfff0000u);
    x8 = (uint32_t)(((uint32_t)x19 & (uint32_t)x21));
    x9 = LD64((x20 + 248));
    x8 = (uint32_t)(((uint32_t)x8 | 0x40000000u));
    ST32((x20 + 452), (uint32_t)x8);
    ST32((x9 + 56), (uint32_t)x8);
    v0 = vset_u64(LD64((x20 + 344)));
    v1 = vset_u32(LD32((x20 + 352)));
    x0 = x20;
    x30 = 0x1973ae4ull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[3] = x3; c->x[4] = x4; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->v[5] = v5; c->v[6] = v6; c->v[7] = v7; c->sp = sp;
    PMT_IN(1, x20); { PU_S0; f_96cf90(c); PU_S1(28, 0); } PMT_OUT();
    x1 = c->x[1]; v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    x8 = (uint32_t)(LD32((x20 + 452)));
    x9 = (uint32_t)(((uint32_t)x8 & (uint32_t)x21));
    x8 = LD64((x20 + 248));
    x10 = (uint32_t)(0x40u);
    x10 = (uint32_t)(((uint32_t)x10 & 0xffffu) | 0x40000000u);
    x10 = (uint32_t)(((uint32_t)x19 & (uint32_t)x10));
    x9 = (uint32_t)(((uint32_t)x9 | (uint32_t)x10));
    ST32((x8 + 56), (uint32_t)x9);
    ST32((x20 + 556), v8.s[0]);
L_973b08:
    x9 = (uint32_t)(((uint32_t)x9 & 0xdfffffffu));
    ST32((x20 + 452), (uint32_t)x9);
    ST32((x8 + 56), (uint32_t)x9);
    x8 = LD64((x20 + 132));
    ST64((sp + 960), x8);
    x8 = (uint32_t)(LD32((x20 + 140)));
    ST32((sp + 968), (uint32_t)x8);
    x0 = LD64((x20 + 280));
    if (x0 == 0) goto L_973b50;
    x8 = (uint32_t)(LD8((x0 + 8)));
    if (!((x8 >> 6) & 1)) goto L_973b50;
    x8 = LD64((x0));
    x8 = LD64((x8 + 48));
    x1 = sp + 0x3c0ull;
    { uint64_t t_ = x8;
    x30 = 0x1973b44ull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[3] = x3; c->x[4] = x4; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->v[5] = v5; c->v[6] = v6; c->v[7] = v7; c->sp = sp;
    static const GuestFunc *ic_; PU_S0; RT_CALL_IC(c, t_, ic_); PU_S1(29, t_); }
    x0 = c->x[0]; x1 = c->x[1]; v2 = c->v[2]; v3 = c->v[3];
    v9 = vop_movi(0x0ull, 0);
    fa = (uint32_t)x0; fb = 0x1u;
    if ((uint32_t)fa == (uint32_t)fb) goto L_973b90;
L_973b50:
    v0 = vset_u32(LD32((sp + 968)));
    fa = v0.s[0];
    if (((int32_t)((uint32_t)fa) > 0 && ((uint32_t)fa) <= 0x7f800000u)) goto L_973b6c;
    x8 = (uint32_t)(LD8((x20 + 444)));
    if (!((x8 >> 5) & 1)) goto L_973b6c;
    x8 = (uint32_t)(LD8((x20 + 453)));
    if (!((x8 >> 1) & 1)) goto L_973b7c;
L_973b6c:
    x8 = (uint32_t)(LD8((x20 + 452)));
    x9 = (uint32_t)(0xa0u);
    fa = ((uint32_t)x8 & (uint32_t)x9);
    if ((uint32_t)fa == 0) goto L_973b8c;
L_973b7c:
    v9 = vset_u32(LD32((x20 + 552)));
    v0 = vset_f32(v0.f[0] - v9.f[0]);
    ST32((sp + 968), v0.s[0]);
    goto L_973b90;
L_973b8c:
    v9 = vop_movi(0x0ull, 0);
L_973b90:
    x24 = x25;
    { uint64_t ea_ = (x24 + 24);
    v0 = vset_u32(LD32(ea_));
    x24 = (x24 + 24);
    }
    fa = v0.s[0];
    if (!((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_973bb8;
    v0 = vset_u32(LD32((x20 + 360)));
    fa = v0.s[0];
    if (!((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_973bb8;
    v0 = vset_u32(LD32((x20 + 364)));
    fa = v0.s[0];
    if (((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_973c20;
L_973bb8:
    v8 = vset_u32(LD32((x20 + 328)));
    x19 = (uint32_t)(LD32((x20 + 452)));
    x8 = (uint32_t)((uint32_t)(((uint32_t)x19 >> 21) & 0x7ffu));
    x9 = x19;
    x9 = (uint32_t)((uint32_t)(((uint32_t)x9 & 0xffffffbfu) | (((uint32_t)x8 & 0x1u) << 6)));
    x8 = (uint32_t)(((uint32_t)x9 ^ 0x40u));
    ST32((x20 + 452), (uint32_t)x8);
    x9 = LD64((x20 + 248));
    v15 = vset_u64(LD64((x20 + 320)));
    ST32((x9 + 56), (uint32_t)x8);
    v0 = vset_u64(LD64((x24)));
    v1 = vop_movi(0x0ull, 0);
    x0 = x20;
    x30 = 0x1973bf0ull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[3] = x3; c->x[4] = x4; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->v[5] = v5; c->v[6] = v6; c->v[7] = v7; c->sp = sp;
    PMT_IN(1, x20); { PU_S0; f_96cf90(c); PU_S1(30, 0); } PMT_OUT();
    x1 = c->x[1]; v2 = c->v[2]; v3 = c->v[3];
    x8 = (uint32_t)(LD32((x20 + 452)));
    x9 = (uint32_t)((uint32_t)(((uint32_t)x19 >> 6) & 0x3ffffffu));
    x8 = (uint32_t)((uint32_t)(((uint32_t)x8 & 0xffffffbfu) | (((uint32_t)x9 & 0x1u) << 6)));
    ST32((x20 + 452), (uint32_t)x8);
    x9 = LD64((x20 + 248));
    ST32((x9 + 56), (uint32_t)x8);
    v0 = vset_u64(LD64((x20 + 320)));
    v1 = vset_u32(LD32((x20 + 328)));
    v0 = vop_fsub(v0, v15, 32, 2);
    v1 = vset_f32(v1.f[0] - v8.f[0]);
    ST64((x24), v0.d[0]);
    ST32((x20 + 364), v1.s[0]);
L_973c20:
    x8 = LD64((x20 + 288));
    if (x8 == 0) goto L_973cd8;
    x9 = (uint32_t)(LD32((x8 + 84)));
    fa = (uint32_t)x9; fb = 0x2u;
    if ((uint32_t)fa != (uint32_t)fb) goto L_973cd8;
    { uint64_t ea_ = (x8 + 144);
    v0 = vset_u32(LD32(ea_));
    v1 = vset_u32(LD32((ea_ + 4)));
    }
    v2 = vset_u32(LD32((x8 + 152)));
    fa = v0.s[0];
    if (!((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_973c54;
    fa = v1.s[0];
    if (!((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_973c54;
    fa = v2.s[0];
    if (((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_973cd8;
L_973c54:
    v3 = vset_f32(v0.f[0] * v0.f[0]);
    v4 = vset_f32(v1.f[0] * v1.f[0]);
    v3 = vset_f32(v3.f[0] + v4.f[0]);
    v4 = vset_f32(v2.f[0] * v2.f[0]);
    v3 = vset_f32(v3.f[0] + v4.f[0]);
    fa = v3.s[0];
    if (((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_973f68;
    v4 = vset_f32(fneg_f32(v2.f[0]));
    v1 = vset_f32(fneg_f32(v1.f[0]));
    v0 = vset_f32(fneg_f32(v0.f[0]));
    v2 = vset_f32(sqrtf(v3.f[0]));
    v3 = vset_f32(v12.f[0] / v2.f[0]);
    v2 = vset_f32(v3.f[0] * v0.f[0]);
    v1 = vset_f32(v3.f[0] * v1.f[0]);
    v0 = vset_f32(v3.f[0] * v4.f[0]);
L_973c90:
    v3 = vset_u32(LD32((sp + 960)));
    v4 = vset_u32(LD32((sp + 964)));
    v5 = vset_f32(v2.f[0] * v3.f[0]);
    v6 = vset_f32(v1.f[0] * v4.f[0]);
    v5 = vset_f32(v5.f[0] + v6.f[0]);
    v6 = vset_u32(LD32((sp + 968)));
    v7 = vset_f32(v0.f[0] * v6.f[0]);
    v5 = vset_f32(v5.f[0] + v7.f[0]);
    v5 = vset_f32(fmax_f32(v5.f[0], v10.f[0]));
    v2 = vset_f32(v2.f[0] * v5.f[0]);
    v1 = vset_f32(v1.f[0] * v5.f[0]);
    v0 = vset_f32(v0.f[0] * v5.f[0]);
    v2 = vset_f32(v3.f[0] - v2.f[0]);
    v1 = vset_f32(v4.f[0] - v1.f[0]);
    v0 = vset_f32(v6.f[0] - v0.f[0]);
    ST32((sp + 960), v2.s[0]);
    ST32((sp + 964), v1.s[0]);
    ST32((sp + 968), v0.s[0]);
L_973cd8:
    v0 = vset_u64(LD64((sp + 960)));
    v1 = vop_movi(0x0ull, 0);
    x0 = x20;
    x30 = 0x1973ce8ull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[3] = x3; c->x[4] = x4; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->v[5] = v5; c->v[6] = v6; c->v[7] = v7; c->sp = sp;
    PMT_IN(1, x20); { PU_S0; f_96cf90(c); PU_S1(31, 0); } PMT_OUT();
    v3 = c->v[3];
    x21 = LD64((x20 + 288));
    if (x21 == 0) goto L_973e00;
    x8 = (uint32_t)(LD32((x21 + 84)));
    fa = (uint32_t)x8; fb = 0x2u;
    if ((uint32_t)fa != (uint32_t)fb) goto L_973d28;
    v0 = vset_u32(LD32((x20 + 180)));
    x19 = x21;
    { uint64_t ea_ = (x19 + 144);
    v1 = vset_u32(LD32(ea_));
    x19 = (x19 + 144);
    }
    fa = v1.s[0];
    if (!((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_973d38;
    v1 = vset_u32(LD32((x21 + 148)));
    fa = v1.s[0];
    if (!((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_973d38;
    v1 = vset_u32(LD32((x21 + 152)));
    fa = v1.s[0];
    if (!((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_973d38;
L_973d28:
    v0 = vop_movi(0x0ull, 0);
    v2 = vop_movi(0x0ull, 0);
    v1 = vop_movi(0x0ull, 0);
    goto L_973df4;
L_973d38:
    v1 = vset_u32(LD32((x21 + 100)));
    x8 = (uint32_t)(0xaaabu);
    x8 = (uint32_t)(((uint32_t)x8 & 0xffffu) | 0x3daa0000u);
    v2 = vset_u32((uint32_t)x8);
    v1 = vset_f32(v1.f[0] / v2.f[0]);
    v1 = vset_f32(fmin_f32(v1.f[0], v12.f[0]));
    v1 = vset_f32(fmax_f32(v1.f[0], v10.f[0]));
    v2 = vset_u32(0x41700000u) /* 15.0 */;
    v1 = vset_f32(v1.f[0] * v2.f[0]);
    v2 = vset_u32(0x40a00000u) /* 5.0 */;
    v1 = vset_f32(v1.f[0] + v2.f[0]);
    v8 = vset_f32(v1.f[0] * v0.f[0]);
    x0 = LD64((x21 + 136));
    x8 = LD64((x0 + 464));
    x2 = (x8 & 0xfffdffffffffffffull);
    x1 = x19;
    v0 = vset_u32(v8.s[0]);
    x30 = 0x1973d80ull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->sp = sp;
    { PU_S0; f_97c47c(c); PU_S1(32, 0); }
    x0 = c->x[0];
    x22 = x0;
    fa = (uint32_t)x22; fb = 0x2u;
    if ((uint32_t)fa != (uint32_t)fb) goto L_973dc8;
    x0 = LD64((x21 + 136));
    x1 = x19;
    x30 = 0x1973d98ull;
    c->x[0] = x0; c->x[1] = x1; c->sp = sp;
    { PU_S0; f_97ea44(c); PU_S1(33, 0); }
    x0 = LD64((x21 + 136));
    x8 = LD64((x0 + 464));
    x2 = (x8 & 0xfffdffffffffffffull);
    x1 = x19;
    v0 = vset_u32(v8.s[0]);
    x30 = 0x1973db0ull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[8] = x8; c->v[0] = v0; c->sp = sp;
    { PU_S0; f_97c47c(c); PU_S1(34, 0); }
    x0 = c->x[0];
    x22 = x0;
    fa = (uint32_t)x22; fb = 0x2u;
    if ((uint32_t)fa != (uint32_t)fb) goto L_973dc8;
    x0 = LD64((x21 + 136));
    x1 = x19;
    x30 = 0x1973dc8ull;
    c->x[0] = x0; c->x[1] = x1; c->sp = sp;
    { PU_S0; f_97ea44(c); PU_S1(35, 0); }
L_973dc8:
    x8 = (uint64_t)((x22 >> 32) & 0xffffffffull);
    v0 = vset_u32((uint32_t)x8);
    ffa = v8.f[0]; ffb = v0.f[0];
    v1 = vset_u32((ffa < ffb) ? v8.s[0] : v0.s[0]);
    { uint64_t ea_ = (x21 + 144);
    v0 = vset_u32(LD32(ea_));
    v2 = vset_u32(LD32((ea_ + 4)));
    }
    v0 = vset_f32(v1.f[0] * v0.f[0]);
    v2 = vset_f32(v1.f[0] * v2.f[0]);
    v3 = vset_u32(LD32((x21 + 152)));
    v1 = vset_f32(v1.f[0] * v3.f[0]);
    x22 = (uint32_t)(0x2u);
    x22 = (uint32_t)(((uint32_t)x22 & 0xffffu) | 0x100000u);
L_973df4:
    v0 = vop_ins_elem(v0, v2, 1, 0, 32);
    x0 = x20;
    x30 = 0x1973e00ull;
    c->x[0] = x0; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->sp = sp;
    PMT_IN(1, x20); { PU_S0; f_96cf90(c); PU_S1(36, 0); } PMT_OUT();
L_973e00:
    v0 = vset_u32(LD32((sp + 968)));
    x0 = x20;
    x30 = 0x1973e0cull;
    c->x[0] = x0; c->v[0] = v0; c->sp = sp;
    PMT_IN(2, x20); { PU_S0; f_96db3c(c); PU_S1(37, 0); } PMT_OUT();
    x0 = c->x[0];
    v0 = vset_u32(LD32((x20 + 328)));
    if ((uint32_t)x0 != 0) goto L_973e24;
    fa = v9.s[0];
    if (((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_973e24;
    v0 = vset_f32(v9.f[0] + v0.f[0]);
    ST32((x20 + 328), v0.s[0]);
L_973e24:
    v0 = vset_f32(v0.f[0] - v14.f[0]);
    v1 = vset_u64(LD64((x20 + 320)));
    v1 = vop_fsub(v1, v13, 32, 2);
    ST64((x25), v1.d[0]);
    ST32((x20 + 340), v0.s[0]);
    x0 = x20;
    x30 = 0x1973e40ull;
    c->x[0] = x0; c->v[0] = v0; c->v[1] = v1; c->sp = sp;
    { PU_S0; f_96bf2c(c); PU_S1(38, 0); }
    x0 = c->x[0]; x1 = c->x[1]; v3 = c->v[3];
    v0 = vset_u32(LD32((x20 + 328)));
    v1 = vset_u64(LD64((x20 + 320)));
    v1 = vop_fsub(v1, v13, 32, 2);
    v0 = vset_f32(v0.f[0] - v14.f[0]);
    ST64((x25), v1.d[0]);
    ST32((x20 + 340), v0.s[0]);
    if ((uint32_t)x26 == 0) goto L_973ee4;
    x21 = LD64((x20 + 96));
    if (x21 == 0) goto L_973e9c;
    x8 = LD64((x21));
    x8 = LD64((x8 + 16));
    x0 = x21;
    { uint64_t t_ = x8;
    x30 = 0x1973e74ull;
    c->x[0] = x0; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->sp = sp;
    static const GuestFunc *ic_; PU_S0; RT_CALL_IC(c, t_, ic_); PU_S1(39, t_); }
    x0 = c->x[0]; x1 = c->x[1];
    x8 = 0x877eull;
    x8 = (x8 & 0xffffffff0000ffffull) | 0xe35e0000ull;
    x8 = (x8 & 0xffff0000ffffffffull) | 0xa15500000000ull;
    x8 = (x8 & 0xffffffffffffull) | 0x9e39000000000000ull;
    fa = x0; fb = x8;
    if (fa != fb) goto L_973eac;
    x8 = x21 + 0x14cull;
    x9 = x21 + 0x150ull;
    x10 = x21 + 0x154ull;
    goto L_973ebc;
L_973e9c:
    v1 = vop_movi(0x0ull, 0);
    v3 = vop_movi(0x0ull, 0);
    v2 = vop_movi(0x0ull, 0);
    goto L_973ecc;
L_973eac:
    x10 = LD64((x20 + 96));
    x8 = x10 + 0x84ull;
    x9 = x10 + 0x88ull;
    x10 = x10 + 0x8cull;
L_973ebc:
    v3 = vset_u32(LD32((x9)));
    v1 = vset_u32(LD32((x8)));
    v2 = vset_u32(LD32((x10)));
    v0 = vset_u32(LD32((x20 + 340)));
L_973ecc:
    v4 = vset_u64(LD64((x25)));
    v1 = vop_ins_elem(v1, v3, 1, 0, 32);
    v1 = vop_fadd(v4, v1, 32, 2);
    ST64((x25), v1.d[0]);
    v0 = vset_f32(v2.f[0] + v0.f[0]);
    ST32((x20 + 340), v0.s[0]);
L_973ee4:
    v2 = vop_fcmeqz(v1, 32, 2);
    x8 = (uint32_t)(v2.s[0]);
    if (!((x8 >> 0) & 1)) goto L_973f00;
    x8 = (uint32_t)(vget(v2, 32, 1));
    if (!((x8 >> 0) & 1)) goto L_973f00;
    fa = v0.s[0];
    if (((((uint32_t)fa) & 0x7fffffffu) == 0)) goto L_9735a0;
L_973f00:
    x8 = (uint32_t)(LD8((x20 + 452)));
    if (((x8 >> 3) & 1)) goto L_973f38;
    x0 = LD64((x20 + 16));
    v2 = vset_u64(LD64((x0 + 220)));
    v3 = vset_u32(LD32((x0 + 228)));
    v0 = vset_f32(v3.f[0] + v0.f[0]);
    v1 = vop_fadd(v1, v2, 32, 2);
    v2 = LD128((x0 + 192));
    ST128((x0 + 128), v2);
    v2 = LD128((x0 + 204));
    ST128((x0 + 140), v2);
    ST64((x0 + 156), v1.d[0]);
    ST32((x0 + 164), v0.s[0]);
    x30 = 0x1973f38ull;
    c->x[0] = x0; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->sp = sp;
    { PU_S0; f_1cb43c(c); PU_S1(40, 0); }
    x1 = c->x[1]; v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
L_973f38:
    x0 = LD64((x20 + 280));
    if (x0 == 0) goto L_9735a0;
    x8 = (uint32_t)(LD8((x0 + 8)));
    if (!((x8 >> 4) & 1)) goto L_9735a0;
    x8 = LD64((x0));
    x8 = LD64((x8 + 24));
    x1 = x20;
    { uint64_t t_ = x8;
    x30 = 0x1973f58ull;
    c->x[0] = x0; c->x[1] = x1; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->sp = sp;
    static const GuestFunc *ic_; PU_S0; RT_CALL_IC(c, t_, ic_); PU_S1(41, t_); }
    x0 = c->x[0]; x1 = c->x[1]; v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    goto L_9735a0;
L_973f5c:
    x9 = (uint32_t)(LD32((x20 + 452)));
    x8 = LD64((x20 + 248));
    goto L_973b08;
L_973f68:
    v0 = vop_movi(0x0ull, 0);
    v1 = vop_movi(0x0ull, 0);
    v2 = vop_movi(0x0ull, 0);
    goto L_973c90;
L_973f78:
    x24 = x24 + 0x1000ull;
    goto L_973568;
L_973f80:
    x8 = LD64((sp + 184));
    x8 = LD64((x8 + 16));
    x8 = LD64((x8 + 80));
    x8 = LD64((x8 + 176));
    if (x8 != 0) goto L_973fe8;
L_973f94:
    PMT_SLOT_END();
    PU_MARK(4);
    x8 = LD64((x29 - 168));
    x9 = 0x1d98000ull;
    x9 = LD64((x9 + 304));
    x9 = LD64((x9));
    fa = x9; fb = x8;
    if (fa != fb) goto L_974054;
    sp = sp + 0x2000ull;
    sp = sp + 0xcd0ull;
    { uint64_t ea_ = (sp + 144);
    uint64_t l1_ = LD64(ea_), l2_ = LD64((ea_ + 8));
    x29 = l1_;
    x30 = l2_;
    }
    sp = (sp + 160);
    c->x[0] = x0; c->x[1] = x1; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3;
    return;
L_973fe0:
    x8 = LD64((x8 + 24));
    if (x8 == 0) goto L_973f94;
L_973fe8:
    x9 = LD64((x8 + 8));
L_973fec:
    x10 = x9;
    x9 = LD64((x9 + 1104));
    if (x9 != 0) goto L_973fec;
    x9 = LD64((x10 + 1080));
    if (x9 != 0) goto L_97400c;
    goto L_973fe0;
L_974004:
    x9 = LD64((x9 + 24));
    if (x9 == 0) goto L_973fe0;
L_97400c:
    x12 = LD64((x9 + 8));
    x10 = (uint32_t)(LD32((x12 + 880)));
    fa = (uint32_t)x10; fb = 0x5u;
    if ((uint32_t)fa != (uint32_t)fb) goto L_974004;
    x10 = 0x0ull;
    x11 = (uint32_t)(0x150u);
L_974024:
    x12 = LD64((x12 + 912));
    x13 = LD64((x12 + 16));
    x13 = LD64((x13 + 56));
    fa = x10; fb = (x13 >> 34);
    if (fa >= fb) goto L_974004;
    x12 = LD64((x12 + 64));
    x12 = x12 + x11;
    ST64((x12), 0);
    x10 = x10 + 0x1ull;
    x12 = LD64((x9 + 8));
    x11 = x11 + 0x1d8ull;
    goto L_974024;
L_974054:
    x30 = 0x1974058ull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[3] = x3; c->x[4] = x4; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->v[5] = v5; c->v[6] = v6; c->v[7] = v7; c->sp = sp;
    IMPORT_CALL(c, 301); /* ___stack_chk_fail */
    x0 = c->x[0];
    goto L_97419c;
    goto L_97419c;
    goto L_97419c;
    goto L_97419c;
    goto L_97419c;
    goto L_97419c;
    goto L_97419c;
    x19 = x0;
    x8 = LD64((sp + 11384));
    if (x8 == 0) goto L_9740b0;
    x20 = LD64((sp + 11368));
    ST64((sp + 11368), 0);
    ST64((sp + 11384), 0);
    x0 = LD64((sp + 11392));
    if (x0 != 0) goto L_97413c;
L_974094:
    if (x20 == 0) goto L_9740b0;
    x0 = LD64((sp + 11392));
    x8 = LD64((x0));
    x8 = LD64((x8 + 8));
    x1 = x20;
    x2 = 0x0ull;
    { uint64_t t_ = x8;
    x30 = 0x19740b0ull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[8] = x8; c->sp = sp;
    static const GuestFunc *ic_; PU_S0; RT_CALL_IC(c, t_, ic_); PU_S1(42, t_); }
L_9740b0:
    ST64((sp + 11376), 0);
    x8 = 0x1d9c000ull;
    x8 = x8 + 0xb70ull;
    ST64((sp + 6232), x8);
    x8 = LD64((sp + 6216));
    if (x8 == 0) goto L_9741a8;
    x20 = LD64((sp + 6200));
    ST64((sp + 6200), 0);
    ST64((sp + 6216), 0);
    x0 = LD64((sp + 6224));
    if (x0 == 0) goto L_97411c;
    x8 = LD64((x0));
    x8 = LD64((x8 + 48));
    x1 = 0x0ull;
    { uint64_t t_ = x8;
    x30 = 0x19740ecull;
    c->x[0] = x0; c->x[1] = x1; c->x[8] = x8; c->sp = sp;
    static const GuestFunc *ic_; PU_S0; RT_CALL_IC(c, t_, ic_); PU_S1(43, t_); }
    x0 = c->x[0];
    if ((uint32_t)x0 == 0) goto L_97411c;
    x0 = LD64((sp + 6224));
    x1 = LD64((sp + 6200));
    x8 = LD64((x0));
    x8 = LD64((x8 + 16));
    x2 = (uint32_t)(0x10u);
    { uint64_t t_ = x8;
    x30 = 0x1974108ull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[8] = x8; c->sp = sp;
    static const GuestFunc *ic_; PU_S0; RT_CALL_IC(c, t_, ic_); PU_S1(44, t_); }
    x0 = c->x[0];
    x8 = 0xccccccccccccccccull;
    x8 = (x8 & 0xffffffffffff0000ull) | 0xcccdull;
    x8 = umulh64(x0, x8);
    x8 = (uint64_t)((x8 >> 5) & 0x7ffffffffffffffull);
    ST64((sp + 6216), x8);
L_97411c:
    if (x20 == 0) goto L_9741a8;
    x0 = LD64((sp + 6224));
    x8 = LD64((x0));
    x8 = LD64((x8 + 8));
    x1 = x20;
    x2 = 0x0ull;
    { uint64_t t_ = x8;
    x30 = 0x1974138ull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[8] = x8; c->sp = sp;
    static const GuestFunc *ic_; PU_S0; RT_CALL_IC(c, t_, ic_); PU_S1(45, t_); }
    goto L_9741a8;
L_97413c:
    x8 = LD64((x0));
    x8 = LD64((x8 + 48));
    x1 = 0x0ull;
    { uint64_t t_ = x8;
    x30 = 0x197414cull;
    c->x[0] = x0; c->x[1] = x1; c->x[8] = x8; c->sp = sp;
    static const GuestFunc *ic_; PU_S0; RT_CALL_IC(c, t_, ic_); PU_S1(46, t_); }
    x0 = c->x[0];
    if ((uint32_t)x0 == 0) goto L_974094;
    x0 = LD64((sp + 11392));
    x1 = LD64((sp + 11368));
    x8 = LD64((x0));
    x8 = LD64((x8 + 16));
    x2 = (uint32_t)(0x10u);
    { uint64_t t_ = x8;
    x30 = 0x1974168ull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[8] = x8; c->sp = sp;
    static const GuestFunc *ic_; PU_S0; RT_CALL_IC(c, t_, ic_); PU_S1(47, t_); }
    x0 = c->x[0];
    x8 = 0xccccccccccccccccull;
    x8 = (x8 & 0xffffffffffff0000ull) | 0xcccdull;
    x8 = umulh64(x0, x8);
    x8 = (uint64_t)((x8 >> 5) & 0x7ffffffffffffffull);
    ST64((sp + 11384), x8);
    goto L_974094;
    x30 = 0x1974184ull;
    c->sp = sp;
    { PU_S0; f_9eb64(c); PU_S1(48, 0); }
    x30 = 0x1974188ull;
    c->sp = sp;
    { PU_S0; f_9eb64(c); PU_S1(49, 0); }
    x0 = c->x[0];
    goto L_97419c;
    goto L_97419c;
    goto L_97419c;
    goto L_97419c;
    goto L_97419c;
L_97419c:
    x19 = x0;
    x0 = sp + 0x3c0ull;
    x30 = 0x19741a8ull;
    c->x[0] = x0; c->sp = sp;
    { PU_S0; f_977994(c); PU_S1(50, 0); }
L_9741a8:
    x0 = x19;
    x30 = 0x19741b0ull;
    c->x[0] = x0; c->x[8] = x8; c->sp = sp;
    IMPORT_CALL(c, 289); /* __Unwind_Resume */
    /* falls into the next function */
    c->sp = sp;
    { PU_S0; f_9741b0(c); PU_S1(51, 0); }
    return;
}

#ifdef MINA_MEMTRACE
void mt_ulog_begin(void);
const uint8_t *mt_ulog_end(size_t *len);

/* sets of byte addresses: a bitmap per 4 KB page, the pages in an open-addressed table (up to 512
 * pages, 0.5 MiB of bitmaps a set: on the Vita the host heap is the guest's; more pages: the call
 * is skipped) */
enum { PU_HBITS = 10, PU_HSIZE = 1 << PU_HBITS };
typedef struct {
    uint32_t key[PU_HSIZE];     /* page + 1 */
    uint8_t (*bits)[512];
    uint32_t n;
} PuSet;
static uint8_t *pu_set_page(PuSet *s, uint32_t a, int add)
{
    const uint32_t pg = a >> 12;
    uint32_t h = (pg * 2654435761u) >> (32 - PU_HBITS);
    while (s->key[h] && s->key[h] != pg + 1)
        h = (h + 1) & (PU_HSIZE - 1);
    if (!s->key[h]) {
        if (!add || s->n >= PU_HSIZE / 2)
            return NULL;
        s->key[h] = pg + 1;
        memset(s->bits[h], 0, 512);
        s->n++;
    }
    return s->bits[h];
}
static void pu_set_clear(PuSet *s)
{
    memset(s->key, 0, sizeof s->key);
    s->n = 0;
}
/* records (address u32, size u32, bytes): their offsets */
static uint32_t pu_index(const uint8_t *log, size_t len, size_t **offs, size_t *cap)
{
    uint32_t k = 0;
    for (size_t o = 0; o < len;) {
        uint32_t n;
        memcpy(&n, log + o + 4, 4);
        if (k == *cap) {
            *cap = *cap ? *cap * 2 : 4096;
            size_t *const no = realloc(*offs, *cap * sizeof **offs);
            if (!no) {
                free(*offs);
                *offs = NULL;
                return 0;
            }
            *offs = no;
        }
        (*offs)[k++] = o;
        o += 8 + n;
    }
    return k;
}

static void pu_verify(Ctx *c)
{
    static uint32_t checked, bad, skipped;
    static uint8_t *l2, *after2;
    static size_t l2cap, *offs, offcap;
    static PuSet *w2, *s1;
    if (!w2) {
        w2 = calloc(1, sizeof *w2);
        s1 = calloc(1, sizeof *s1);
        w2->bits = malloc((size_t)PU_HSIZE * 512);
        s1->bits = malloc((size_t)PU_HSIZE * 512);
    }
    if (!w2->bits || !s1->bits) {
        static int told;
        if (!told++)
            rt_log("[verify] PhysicsManager::Update: no memory for the checks: not checked\n");
        phys_update(c);
        return;
    }
    extern uint32_t g_heap_ops;
    const Ctx save = *c;
    const uint32_t h0 = g_heap_ops;
    /* this one, logged */
    mt_ulog_begin();
    phys_update(c);
    size_t n2;
    const uint8_t *lg = mt_ulog_end(&n2);
    /* a call that went to the heap (a pool's new page, a freed one) cannot be taken back (the
       heap's own state is not in the log): its outcome stays, unchecked */
    if (!lg || g_heap_ops != h0) {
        skipped++;
        return;
    }
    const Ctx mine = *c;
    if (n2 > l2cap) {
        free(l2);
        free(after2);
        l2cap = n2 * 2;
        l2 = malloc(l2cap);
        after2 = malloc(l2cap);
        if (!l2 || !after2) {   /* no room to check this call: its outcome stays */
            free(l2);
            free(after2);
            l2 = after2 = NULL;
            l2cap = 0;
            skipped++;
            return;
        }
    }
    memcpy(l2, lg, n2);
    const uint32_t k2 = pu_index(l2, n2, &offs, &offcap);
    if (!offs) {
        offcap = 0;
        skipped++;
        return;
    }
    /* its outcome, then taken back */
    pu_set_clear(w2);
    int toomany = 0;
    for (uint32_t i = 0; i < k2; i++) {
        uint32_t a, n;
        memcpy(&a, l2 + offs[i], 4);
        memcpy(&n, l2 + offs[i] + 4, 4);
        memcpy(after2 + offs[i] + 8, G(a), n);
        for (uint32_t b = 0; b < n; b++) {
            uint8_t *bm = pu_set_page(w2, a + b, 1);
            if (!bm)
                toomany = 1;
            else
                bm[((a + b) & 0xfff) >> 3] |= 1u << ((a + b) & 7);
        }
    }
    for (uint32_t i = k2; i-- > 0;) {
        uint32_t a, n;
        memcpy(&a, l2 + offs[i], 4);
        memcpy(&n, l2 + offs[i] + 4, 4);
        memcpy(G(a), l2 + offs[i] + 8, n);
    }
    /* the game's code, logged: its outcome stays */
    *c = save;
    mt_ulog_begin();
    f_9706d8_orig(c);
    size_t n1;
    const uint8_t *l1 = mt_ulog_end(&n1);
    if (!l1 || toomany) {
        skipped++;
        return;
    }
    checked++;
    uint32_t nd = 0, first = 0, fm = 0, fg = 0;
    /* what this one wrote: as the game's code left it */
    for (uint32_t i = 0; i < k2; i++) {
        uint32_t a, n;
        memcpy(&a, l2 + offs[i], 4);
        memcpy(&n, l2 + offs[i] + 4, 4);
        const uint8_t *m = after2 + offs[i] + 8, *g = G(a);
        for (uint32_t b = 0; b < n; b++)
            if (m[b] != g[b] && !nd++) {
                first = a + b;
                fm = m[b];
                fg = g[b];
            }
    }
    /* what the game's code wrote and this one did not: as it was before */
    pu_set_clear(s1);
    for (size_t o = 0; o < n1;) {
        uint32_t a, n;
        memcpy(&a, l1 + o, 4);
        memcpy(&n, l1 + o + 4, 4);
        const uint8_t *pre = l1 + o + 8, *g = G(a);
        for (uint32_t b = 0; b < n; b++) {
            const uint32_t x = a + b;
            const uint8_t *bw = pu_set_page(w2, x, 0);
            if (bw && (bw[(x & 0xfff) >> 3] >> (x & 7) & 1))
                continue;
            uint8_t *bs = pu_set_page(s1, x, 1);
            if (!bs || (bs[(x & 0xfff) >> 3] >> (x & 7) & 1))
                continue;
            bs[(x & 0xfff) >> 3] |= 1u << (x & 7);
            if (pre[b] != g[b] && !nd++) {
                first = x;
                fm = pre[b];
                fg = g[b];
            }
        }
        o += 8 + n;
    }
    int regs = memcmp(mine.x, c->x, sizeof c->x) || mine.sp != c->sp || memcmp(mine.v, c->v, sizeof c->v);
    if ((nd || regs) && bad++ < 20)
        rt_log("[verify] PhysicsManager::Update differs (%u of %u): %u bytes (first %#x: mine %02x, game %02x), "
               "registers %s; %u / %u bytes written\n",
               bad, checked, nd, first, fm, fg, regs ? "differ" : "same", (unsigned)n2, (unsigned)n1);
    if ((checked & 0xff) == 0 || (checked & (checked - 1)) == 0)
        rt_log("[verify] PhysicsManager::Update: %u checked, %u differ, %u skipped (last: %u / %u bytes of records)\n",
               checked, bad, skipped, (unsigned)n2, (unsigned)n1);
}
#endif

void nat__ZN14PhysicsManager6UpdateEP20ycUpdateQueueContext(Ctx *c)
{
    THR_AUDIT(c);
    static int verify = -1;
    if (verify < 0) {
        verify = getenv("MINA_VERIFY_PHYSUPD") != NULL;
#ifndef MINA_MEMTRACE
        if (verify)
            rt_log("[verify] MINA_VERIFY_PHYSUPD needs a MINA_MEMTRACE build: not checked\n");
        verify = 0;
#endif
    }
#ifdef MINA_MEMTRACE
    if (verify) {
        pu_verify(c);
        return;
    }
#endif
    static int slow = -1;
    if (slow < 0)
        slow = getenv("MINA_PU_SLOW") != NULL;
    if (slow) {
        extern uint32_t g_fixed_updates;
        static uint32_t calls, nslow, hist[8];   /* hist: <0.1, <0.3, <1, <3, <10, <30, <100 ms, more */
        static uint64_t tot, totslow, itot;
        memset(pu_st, 0, sizeof pu_st);
        memset(pu_sn, 0, sizeof pu_sn);
        memset(pu_tmark, 0, sizeof pu_tmark);
        memset(pu_cnt, 0, sizeof pu_cnt);
        pu_slow = 1;
        extern uint32_t g_phys_q_total;
        const uint32_t q0 = g_phys_q_total;
        const uint64_t i0 = v3k_icount();
        const uint64_t t0 = pu_now_us();
        phys_update(c);
        const uint64_t t1 = pu_now_us(), dt = t1 - t0;
        const uint64_t di = v3k_icount() - i0;   /* guest instructions (Vita3K; 0 elsewhere) */
        itot += di;
        pu_slow = 0;
        {   /* a probe: the same fixed work each call (a loop of 10000 steps), timed the same way.
               In Vita3K's speed mode the time is host speed or that plus one of the limiter's
               sleeps (~1.3-1.5 ms, the emulated cost paid at once), so a single call's time says
               little; its mean over many runs, or its instructions (constant), is the measure */
            static uint32_t pn, plong, phist[8];
            static uint64_t ptot, pimin = ~0ull, pimax;
            volatile uint32_t sink = 0;
            const uint64_t pi0 = v3k_icount();
            const uint64_t p0 = pu_now_us();
            for (uint32_t i = 0; i < 10000; i++)
                sink += i;
            const uint64_t pd = pu_now_us() - p0;
            const uint64_t pi = v3k_icount() - pi0;
            pimin = pi < pimin ? pi : pimin;
            pimax = pi > pimax ? pi : pimax;
            (void)sink;
            pn++;
            ptot += pd;
            plong += pd >= 1000;
            phist[pd < 300 ? 0 : pd < 500 ? 1 : pd < 1000 ? 2 : pd < 2000 ? 3 : 4]++;
            if ((pn & 511) == 0)
                rt_log("[puslow] probe (10000 steps): %u runs, mean %.0f us; <0.3 ms %u, <0.5 %u, <1 %u, <2 %u, "
                       "more %u; instructions min %llu max %llu\n", pn, ptot / (double)pn, phist[0], phist[1], phist[2],
                       phist[3], phist[4], (unsigned long long)pimin, (unsigned long long)pimax);
        }
        calls++;
        tot += dt;
        static const uint32_t lim[7] = {100, 300, 1000, 3000, 10000, 30000, 100000};
        int h = 0;
        while (h < 7 && dt >= lim[h])
            h++;
        hist[h]++;
        if (dt >= 1000) {
            nslow++;
            totslow += dt;
            /* the phases: start, end of 1 (L_970934), of 2 (L_971ae0), 3's first word (L_973528), end */
            uint64_t m[6] = {t0, pu_tmark[1], pu_tmark[2], pu_tmark[3], pu_tmark[4], t1};
            for (int k = 1; k < 5; k++)
                if (!m[k])
                    m[k] = m[k - 1];
            char sites[512];
            int o = 0;
            for (int pass = 0; pass < 6; pass++) {   /* the 6 costliest sites */
                int best = -1;
                for (int k = 0; k < PU_NSITE; k++)
                    if (pu_st[k] >= 100 && (best < 0 || pu_st[k] > pu_st[best]))
                        best = k;
                if (best < 0)
                    break;
                o += snprintf(sites + o, sizeof sites - (size_t)o, " %s(%#x) %llu us/%u", pu_site_name[best],
                              pu_star[best], (unsigned long long)pu_st[best], pu_sn[best]);
                pu_st[best] = 0;
                if (o >= (int)sizeof sites - 64)
                    break;
            }
            sites[o] = 0;
            rt_log("[puslow] fixed update %u: %.1f ms, %llu instructions (phase 1 %.1f, 2 %.1f, 2b %.1f, 3 %.1f, rest %.1f); "
                   "live slots p1 %u p3 %u, pairs %u, queries %u;%s\n", g_fixed_updates, dt / 1000.0,
                   (unsigned long long)di,
                   (m[1] - m[0]) / 1000.0, (m[2] - m[1]) / 1000.0, (m[3] - m[2]) / 1000.0,
                   (m[4] - m[3]) / 1000.0, (m[5] - m[4]) / 1000.0, pu_cnt[0], pu_cnt[2], pu_cnt[1], g_phys_q_total - q0, sites);
        }
        if ((calls & 511) == 0 && v3k_icount_on()) {   /* the 10 sites with most instructions */
            uint64_t ci[PU_NSITE];
            memcpy(ci, pu_ci, sizeof ci);
            char sites[640];
            int o = 0;
            for (int pass = 0; pass < 10; pass++) {
                int best = -1;
                for (int k = 0; k < PU_NSITE; k++)
                    if (ci[k] && (best < 0 || ci[k] > ci[best]))
                        best = k;
                if (best < 0)
                    break;
                o += snprintf(sites + o, sizeof sites - (size_t)o, " %s(%#x) %.0f/call x%.1f", pu_site_name[best],
                              pu_star[best], ci[best] / (double)calls, pu_cn[best] / (double)calls);
                ci[best] = 0;
                if (o >= (int)sizeof sites - 64)
                    break;
            }
            sites[o] = 0;
            rt_log("[puslow] instructions by site, per PM::Update call (%u calls, %.0f in all):%s\n", calls,
                   itot / (double)calls, sites);
        }
        if ((calls & 511) == 0)
            rt_log("[puslow] %u calls, %.1f ms in all, %u over 1 ms (%.1f ms); by time <0.1 %u, <0.3 %u, <1 %u, "
                   "<3 %u, <10 %u, <30 %u, <100 %u, more %u; %.0f instructions a call\n", calls, tot / 1000.0, nslow,
                   totslow / 1000.0, hist[0], hist[1], hist[2], hist[3], hist[4], hist[5], hist[6], hist[7],
                   itot / (double)calls);
        return;
    }
    static int ab = -1;
    if (ab < 0)
        ab = getenv("MINA_PU_AB") != NULL;
    if (ab) {   /* timed A/B on the game's clock, call by call: the game's code or this, the side drawn
                 * at random (one call a fixed update: by turns would give each side one of the two
                 * fixed updates of a frame). Logged: the mean and the median of each, and the mean
                 * instructions (v3k_icount). In Vita3K's speed mode the mean time is the emulated
                 * cost (the limiter's sleeps included); the median of short calls is the host's
                 * speed only. Compare instructions first */
        enum { PU_HB = 8192 };
        static uint32_t rnd = 0x9e3779b9u, n[2], hist[2][PU_HB + 1];
        static uint64_t us[2], ins[2];
        rnd ^= rnd << 13;
        rnd ^= rnd >> 17;
        rnd ^= rnd << 5;
        const int orig = rnd >> 31;
        const uint64_t i0 = v3k_icount();
        const uint64_t t0 = pu_now_us();
        if (orig)
            f_9706d8_orig(c);
        else
            phys_update(c);
        const uint64_t dt = pu_now_us() - t0;
        ins[orig] += v3k_icount() - i0;
        us[orig] += dt;
        hist[orig][dt < PU_HB ? dt : PU_HB]++;
        if ((++n[orig] & 1023) == 0 && n[!orig] >= 1024) {
            uint32_t med[2];
            for (int k = 0; k < 2; k++) {
                uint32_t acc = 0, b = 0;
                while (b < PU_HB && (acc += hist[k][b]) * 2 < n[k])
                    b++;
                med[k] = b;
            }
            rt_log("[pu] PhysicsManager::Update, %u / %u calls: the game's code mean %.1f us, median %u, "
                   "%.0f instructions; this mean %.1f us, median %u, %.0f instructions\n", n[1], n[0],
                   us[1] / (double)n[1], med[1], ins[1] / (double)n[1], us[0] / (double)n[0], med[0],
                   ins[0] / (double)n[0]);
        }
        return;
    }
    phys_update(c);
}
