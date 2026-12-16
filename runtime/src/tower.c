/* The spark tower's scrolling background (TowerScrollingBg) in native C.
 *
 * TowerScrollingBg::GetPerspectiveSkewedPosAndAngle(GameAnim*, bool, ycVec3*, float*, int*, bool*,
 * float) (0x100721a4c): where a thing at a distance from the tower's middle is drawn (the tower's
 * side bends away), and how far it is turned. Called by every GameAnim with the tower's render
 * position modifier (TowerScrollingGameAnimRenderPosModifier::ModifyRenderPos, on both cores in
 * PostUpdate's split) and by ApplyPositionRemapping. Arithmetic, the band table at 0x101d42668
 * (9 entries {float width; int turn; int frame}) and sinf: the same float operations in the same
 * order as the recompiled original (no contraction: -ffp-contract=off for the runtime), the same
 * roundf/sinf, fmin as the arm64 FMIN (fmin_f32). Arguments: x0 the tower, x1 the GameAnim (or 0),
 * w2 the bool, x3 the position (x, y read and written), x4 the angle (+= when not 0), x5 the int,
 * x6 the bool out, s0 a shift of the middle.
 * MINA_NO_TOWER_SKEW=1: the recompiled original. MINA_VERIFY_TOWER_SKEW=1: each call done by both
 * (from the same memory), the four outputs compared byte for byte. */
#include "runtime.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

void f_721a4c_orig(Ctx *c);

#define GM_BEGIN uint8_t *const gm_ = g_mem
#define GP(a) ((void *)(gm_ + (uint32_t)(a)))
#define lp(a) ((uint64_t)rt_ld32(GP(a)))
#define ldf(a) ({ float f_; memcpy(&f_, GP(a), 4); f_; })
#define stf(a, v) do { float f_ = (v); memcpy(GP(a), &f_, 4); } while (0)

/* the sign tests of the arm64 code (fcmp against 0 with the conditions it used) */
static inline int pos_nz(float f) { const uint32_t u = f2u(f); return (int32_t)u > 0 && u <= 0x7f800000u; }
static inline int neg_nz(float f) { const uint32_t u = f2u(f); return u > 0x80000000u && u <= 0xff800000u; }
static inline int is_zero(float f) { return (f2u(f) & 0x7fffffffu) == 0; }
/* roundf (the arm64 FRINTA: to nearest, ties away from zero) on the bits, inline: newlib's roundf
 * as a call was ~1/5 of GetPerspectiveSkewedPosAndAngle's instructions (up to 12 calls). The same
 * steps as newlib's s_roundf.c; the result is roundf's by definition (exact) */
static inline float round_away(float x)
{
    uint32_t w = f2u(x);
    const int32_t e = (int32_t)((w >> 23) & 0xff) - 127;
    if (e < 23) {
        if (e < 0) {
            w &= 0x80000000u;
            if (e == -1)
                w |= 127u << 23;
        } else {
            const uint32_t m = 0x007fffffu >> e;
            if (!(w & m))
                return x;
            w += 0x00400000u >> e;
            w &= ~m;
        }
        return u2f(w);
    }
    return e == 128 ? x + x : x;
}

#define K_0_4 u2f(0x3ecccccdu)
#define K_1_6 u2f(0x3fcccccdu)
#define K_0_1 u2f(0x3dcccccdu)
#define K_1_2 u2f(0x3f99999au)
#define K_0_8 u2f(0x3f4ccccdu)

enum { BAND_TABLE = 0x1d42668u };

/* returns 1 when it went the whole way (the position, the angle and v0 set; *rr the turn), 0 when
 * it stopped early (only the int and the bool, 0) */
static int skew(Ctx *c, float *rr)
{
    GM_BEGIN;
    const uint32_t O = (uint32_t)c->x[0], A = (uint32_t)c->x[1], P = (uint32_t)c->x[3];
    const uint32_t ANG = (uint32_t)c->x[4], OI = (uint32_t)c->x[5], OB = (uint32_t)c->x[6];
    const uint64_t b = c->x[2];
    float a0 = c->v[0].f[0];
    if (is_zero(a0))
        a0 = u2f(0x80000000u);
    const float v9 = a0 + ldf(lp(O + 16) + 220);
    float v0 = ldf(P) - v9;
    const float v8 = (pos_nz(v0) || is_zero(v0)) ? 1.0f : -1.0f;
    float v1 = (float)rt_ld32(GP(O + 2044)) * K_1_6;
    const float v10 = v1 * 0.5f;
    if (!pos_nz(v0))
        v0 = u2f(f2u(v0) ^ 0x80000000u);
    const float v11 = v0 - v10;
    const float v12 = A ? ldf(lp(A + 16) + 228) : 0.0f;
    rt_st8(GP(OB), 0);
    rt_st32(GP(OI), 0);
    if (!pos_nz(v11))
        goto done;
    float v13 = 0.0f, v2, v3, v4;
    uint32_t out = 0;
    if (b & 1) {
        v0 = v11;
        for (uint32_t i = 0;; i++) {
            const uint32_t e = BAND_TABLE + 12 * i;
            v2 = ldf(e);
            const int32_t turn = (int32_t)rt_ld32(GP(e + 4));
            out = rt_ld32(GP(e + 8));
            if (turn < 0)
                rt_st8(GP(OB), 1);
            v0 = v0 / K_0_4;
            v0 = round_away(v0);
            v3 = v0 * K_0_4;
            v0 = v3 / v2;
            v4 = fmin_f32(v0, 1.0f);
            v0 = v2 * v4;
            v0 = v3 - v0;
            v4 = v4 * (float)turn;
            v13 = v13 + v4;
            if (v3 <= v2 || i >= 8)
                break;
        }
    } else {
        v2 = v11;
        for (uint32_t i = 0;; i++) {
            const uint32_t e = BAND_TABLE + 12 * i;
            v3 = ldf(e);
            const int32_t turn = (int32_t)rt_ld32(GP(e + 4));
            if (turn < 0)
                rt_st8(GP(OB), 1);
            v0 = v2 / v3;
            v4 = fmin_f32(v0, 1.0f);
            v0 = v3 * v4;
            v0 = v2 - v0;
            v4 = v4 * (float)turn;
            v13 = v13 + v4;
            if (v2 <= v3 || i >= 8) {
                out = rt_ld32(GP(e + 8));
                break;
            }
            v2 = v0;
        }
    }
    rt_st32(GP(OI), out);
    if (pos_nz(v0)) {
        v1 = (float)rt_ld32(GP(O + 2052)) * 0.5f;
        v1 = v1 * K_1_6;
        v2 = v10 + u2f(0x4119999au);
        v1 = v1 - v2;
        if (v1 > u2f(0x38d1b717u)) {
            v2 = v10 / K_0_1;
            v2 = v2 + 12.0f;
            v0 = v0 / v1;
            v0 = v2 * v0;
            v13 = v13 - v0;
        }
    }
    v0 = v11 * u2f(0x3fc90fdbu);
    v0 = v0 / u2f(0x40b33334u);
    v0 = fmin_f32(v0, u2f(0x40490fdbu));
    v0 = sinf(v0);
    v0 = v12 * v0;
    v0 = v0 / K_0_1;
    v0 = v13 + v0;
    float r;    /* v1: the turn */
    if ((uint32_t)b != 0) {
        v2 = v11 / K_0_4;
        v2 = round_away(v2);
        v1 = v2 * K_0_4;
        v4 = v1 / K_1_6;
        v4 = fmin_f32(v4, 1.0f);
        v2 = v4 * K_1_6;
        v2 = v1 - v2;
        r = 0.0f + v4;
        if (neg_nz(v2) || is_zero(v2))
            goto tail;
        v2 = v2 / K_0_4;
        v2 = round_away(v2);
        v2 = v2 * K_0_4;
        v3 = fmin_f32(v2 / K_1_2, 1.0f);
        v4 = v3 * K_1_2;
        v2 = v2 - v4;
        r = r + v3;
        if (neg_nz(v2) || is_zero(v2))
            goto tail;
        v2 = v2 / K_0_4;
        v2 = round_away(v2);
        v2 = v2 * K_0_4;
    } else {
        v4 = fmin_f32(v11 / K_1_6, 1.0f);
        v1 = v4 * K_1_6;
        v2 = v11 - v1;
        r = 0.0f + v4;
        if (neg_nz(v2) || is_zero(v2))
            goto tail;
        v3 = fmin_f32(v2 / K_1_2, 1.0f);
        v4 = v3 * K_1_2;
        v2 = v2 - v4;
        r = r + v3;
        if (neg_nz(v2) || is_zero(v2))
            goto tail;
    }
    v4 = fmin_f32(v2 / K_0_8, 1.0f);
    v3 = v4 * K_0_8;
    v2 = v2 - v3;
    r = r + v4;
tail:
    v2 = v2 / K_0_4;
    r = r + v2;
    v0 = v0 * K_0_1;
    v0 = v10 + v0;
    v0 = v8 * v0;
    v0 = v9 + v0;
    v2 = r * K_0_1;
    v2 = ldf(P + 4) + v2;
    stf(P, v0);
    stf(P + 4, v2);
    if (ANG)
        stf(ANG, r + ldf(ANG));
    c->v[0].f[0] = v0;
    *rr = r;
    if (neg_nz(v8))
        rt_st32(GP(OI), 0u - rt_ld32(GP(OI)));
    return 1;
done:
    if (neg_nz(v8))
        rt_st32(GP(OI), 0u - rt_ld32(GP(OI)));
    return 0;
}

/* ---- a memo of the skew -----------------------------------------------------------------------
 * Its outputs are a function of what it reads: the tower and the anim (the pointers), the bool's
 * word, the position's x and y, s0, the tower's (+16 -> +220), +2044, +2052, the anim's (+16 ->
 * +228), whether there is an angle, and the band table (constant). The things wrapped round the
 * tower that did not move (most of ApplyPositionRemapping's calls in the climb) ask the same again
 * each fixed update. A hit writes what the run wrote, in its order: the bool, the int, the position
 * (x, y), the angle (the turn added to its value now, as the run adds), v0's lane 0. Not when the
 * outputs overlap the position or each other (then the order of the run's reads and writes would
 * matter). Tables: the game thread's for the calls without an anim (ApplyPositionRemapping's, ~270
 * a call of the set) and with one (the render position modifier's, more than 1000 a frame), and
 * one of PostUpdate's worker (it runs the modifier too); one slot per hash of the key.
 * MINA_NO_SKEW_MEMO=1: off. MINA_VERIFY_TOWER_SKEW checks it (the memo against the original). */
enum { SK_REMAP = 2048, SK_ANIM = 2048, SK_WORKER = 256 };
typedef struct {
    uint32_t key[11];
    uint32_t full, x, y, oi, turn;
    uint8_t ob;
} SkEnt;
static SkEnt sk_remap[SK_REMAP], sk_anim[SK_ANIM], sk_worker[SK_WORKER];
static uint32_t sk_calls[3], sk_hits[3];
Ctx *par_worker_ctx(void);
static inline int sk_apart(uint32_t a, uint32_t na, uint32_t b, uint32_t nb)
{
    return a - b >= nb && b - a >= na;
}
static void skew_memo(Ctx *c)
{
    static int on = -1;
    if (__builtin_expect(on < 0, 0)) {
        on = getenv("MINA_NO_SKEW_MEMO") == NULL;
        rt_log("[tower] the skew's memo: %s\n", on ? "on" : "off");
    }
    float rr = 0.0f;
    if (!on) {
        skew(c, &rr);
        return;
    }
    GM_BEGIN;
    const uint32_t O = (uint32_t)c->x[0], A = (uint32_t)c->x[1], P = (uint32_t)c->x[3];
    const uint32_t ANG = (uint32_t)c->x[4], OI = (uint32_t)c->x[5], OB = (uint32_t)c->x[6];
    if (!sk_apart(OI, 4, P, 8) || !sk_apart(OB, 1, P, 8) || !sk_apart(OB, 1, OI, 4) ||
        (ANG && (!sk_apart(ANG, 4, P, 8) || !sk_apart(ANG, 4, OI, 4) || !sk_apart(ANG, 1, OB, 1)))) {
        skew(c, &rr);
        return;
    }
    uint32_t k[11];
    k[0] = O;
    k[1] = A;
    k[2] = (uint32_t)c->x[2];
    k[3] = rt_ld32(GP(P));
    k[4] = rt_ld32(GP(P + 4));
    k[5] = c->v[0].s[0];
    k[6] = rt_ld32(GP(lp(O + 16) + 220));
    k[7] = rt_ld32(GP(O + 2044));
    k[8] = rt_ld32(GP(O + 2052));
    k[9] = A ? rt_ld32(GP(lp(A + 16) + 228)) : 0;
    k[10] = ANG != 0;
    uint32_t h = 0x811c9dc5u;
    for (int i = 0; i < 11; i++)
        h = (h ^ k[i]) * 0x01000193u;
    h ^= h >> 15;
    const int kind = c == par_worker_ctx() ? 2 : A != 0;
    SkEnt *e = kind == 2 ? &sk_worker[h & (SK_WORKER - 1)] : kind ? &sk_anim[h & (SK_ANIM - 1)] : &sk_remap[h & (SK_REMAP - 1)];
    sk_calls[kind]++;
    uint32_t d = 0;     /* (no memcmp: newlib's goes byte by byte) */
    for (int i = 0; i < 11; i++)
        d |= e->key[i] ^ k[i];
    if (!d) {
        sk_hits[kind]++;
        rt_st8(GP(OB), e->ob);
        rt_st32(GP(OI), e->oi);
        if (e->full) {
            rt_st32(GP(P), e->x);
            rt_st32(GP(P + 4), e->y);
            if (ANG)
                stf(ANG, u2f(e->turn) + ldf(ANG));
            c->v[0].s[0] = e->x;
        }
        return;
    }
    const int full = skew(c, &rr);
    for (int i = 0; i < 11; i++)
        e->key[i] = k[i];
    e->full = (uint32_t)full;
    e->x = full ? rt_ld32(GP(P)) : 0;
    e->y = full ? rt_ld32(GP(P + 4)) : 0;
    e->turn = f2u(rr);
    e->oi = rt_ld32(GP(OI));
    e->ob = rt_ld8(GP(OB));
}

int g_rm_on;
static void rm_ev(char k, uint32_t a, uint32_t b, uint32_t cc, uint32_t d, uint32_t e, uint32_t f);
void nat__ZN16TowerScrollingBg31GetPerspectiveSkewedPosAndAngleEP8GameAnimbP6ycVec3PfPiPbf(Ctx *c)
{
    static int on = -1, verify;
    if (on < 0) {
        verify = getenv("MINA_VERIFY_TOWER_SKEW") != NULL;
        on = getenv("MINA_NO_TOWER_SKEW") == NULL;
        rt_log("[tower] GetPerspectiveSkewedPosAndAngle: %s\n", !on ? "the original" : verify ? "native, verified" : "native");
    }
    if (!on) {
        f_721a4c_orig(c);
        return;
    }
    if (!verify) {
        if (__builtin_expect(g_rm_on, 0)) {
            GM_BEGIN;
            const uint32_t P = (uint32_t)c->x[3], OI = (uint32_t)c->x[5], OB = (uint32_t)c->x[6];
            const uint32_t px = rt_ld32(GP(P)), py = rt_ld32(GP(P + 4)), pz = rt_ld32(GP(P + 8));
            float rr;
            skew(c, &rr);
            rm_ev('G', px, py, pz, rt_ld32(GP(OI)), rt_ld8(GP(OB)), (uint32_t)c->x[1] | ((uint32_t)c->x[2] & 1) << 31);
            return;
        }
        skew_memo(c);
        return;
    }
    /* both, from the same memory: the position (x, y), the angle, the int, the bool */
    static uint32_t checked, bad;
    GM_BEGIN;
    const uint32_t P = (uint32_t)c->x[3], ANG = (uint32_t)c->x[4], OI = (uint32_t)c->x[5], OB = (uint32_t)c->x[6];
    uint8_t pre[4][8], mine[4][8], theirs[4][8];
    const uint32_t at[4] = { P, ANG, OI, OB };
    const uint32_t n[4] = { 8, ANG ? 4u : 0u, 4, 1 };
    for (int k = 0; k < 4; k++)
        memcpy(pre[k], GP(at[k]), n[k]);
    const Ctx in = *c;
    skew_memo(c);
    for (int k = 0; k < 4; k++)
        memcpy(mine[k], GP(at[k]), n[k]);
    for (int k = 3; k >= 0; k--)
        memcpy(GP(at[k]), pre[k], n[k]);
    Ctx o = in;
    f_721a4c_orig(&o);
    int diff = 0;
    for (int k = 0; k < 4; k++) {
        memcpy(theirs[k], GP(at[k]), n[k]);
        diff |= memcmp(mine[k], theirs[k], n[k]) != 0;
    }
    const uint32_t ck = __atomic_add_fetch(&checked, 1, __ATOMIC_RELAXED);
    if (diff) {
        const uint32_t nb = __atomic_add_fetch(&bad, 1, __ATOMIC_RELAXED);
        if (nb <= 10)
            rt_log("[verify] tower skew differs: tower %#x anim %#x b %u pos %#x: x %08x/%08x y %08x/%08x ang %08x/%08x int %d/%d bool %u/%u\n",
                   (uint32_t)in.x[0], (uint32_t)in.x[1], (uint32_t)in.x[2] & 0xff, P,
                   *(uint32_t *)mine[0], *(uint32_t *)theirs[0], *(uint32_t *)(mine[0] + 4), *(uint32_t *)(theirs[0] + 4),
                   ANG ? *(uint32_t *)mine[1] : 0, ANG ? *(uint32_t *)theirs[1] : 0,
                   *(int32_t *)mine[2], *(int32_t *)theirs[2], mine[3][0], theirs[3][0]);
    }
    if (ck % 4096 == 0)
        rt_log("[verify] tower skew: %u checked, %u differ (memo: %u of %u hits)\n", ck, __atomic_load_n(&bad, __ATOMIC_RELAXED),
               sk_hits[0] + sk_hits[1] + sk_hits[2], sk_calls[0] + sk_calls[1] + sk_calls[2]);
}

/* ---- TowerScrollingBg::ApplyPositionRemapping(float, float, GameComponent*, TowerScrollingInfo*,
 * ycVec3 const&, unsigned&, ycVec3 const&) (0x100721200), the common case natively: the flags
 * (x3) with bit 3 and none of bits 0, 4, 6, 7, 8, 11 (the tower itself and the players: 0x20c),
 * where it only decides which way the thing faces: +1 or -1 from its distance to the tower's
 * middle (|x - the tower's x| - its half width, cut in 0.4 steps through the bands 0.4, 0.4,
 * 2.4, 0.4, 1.2, 0.4, 0.4), written to C+0x15c; then, as the game's: C+0xb0's IsA (vtable +0x18)
 * and, when it says so, its +0x1e8 and +0xf8's +0x3c; then the flags' bit 5 (with bit 1 and
 * without 5: set, C's vtable +0x98 with the tower's +0x178). Other flags: the recompiled original.
 * MINA_NO_TOWER_REMAP=1: always the original. MINA_VERIFY_TOWER_REMAP=1: the original runs, the
 * C+0x15c it wrote compared with the native's decision. */
void f_721200_orig(Ctx *c);

static int32_t remap_side(uint8_t *gm_, uint32_t O, float x)
{
    float v0 = x - ldf(lp(O + 16) + 220);
    float v1 = (float)rt_ld32(GP(O + 2044)) * u2f(0xbfcccccdu);
    v1 = v1 * 0.5f;
    if (!pos_nz(v0))
        v0 = u2f(f2u(v0) ^ 0x80000000u);
    v0 = v0 + v1;
    if (!pos_nz(v0))
        return 1;
    const float K = K_0_4;
    /* the bands after the first 0.4: each takes up to its width (fmin(r / w, 1) * w) of what is left */
    static const uint32_t band[6] = { 0x3ecccccdu, 0x4019999au, 0x3ecccccdu, 0x3f99999au, 0x3ecccccdu, 0x3ecccccdu };
    float r = round_away(v0 / K) * K;
    if (r <= K)
        return 1;
    float w = K;    /* the band being taken */
    for (int i = 0; i < 6; i++) {
        const float t = fmin_f32(r / w, 1.0f) * w;
        r = round_away((r - t) / K) * K;
        w = u2f(band[i]);
        if (r <= w)
            return 1;
    }
    return -1;
}

static const GuestFunc *remap_ic[2];
static void remap_call(Ctx *c, uint64_t sp, uint64_t fn, int site)
{
    c->sp = sp;
    RT_CALL_IC(c, fn, remap_ic[site]);
}


/* ---- the flags with bit 6 (0x6f, 0x507f, 0x86f, 0x587f: ~95% of the calls in the climb): the
 * thing wraps around the tower. Its x: the tower's accumulated shift (+0x838) plus s2, wrapped into
 * [lo, hi) (fmodf), then down to a 0.4 step (fmodf); y, z: the shift's (+0x83c, +0x840) plus s3's
 * lanes. A new x: the three set at T+0x9c (T = C+0x10) and T's RefreshWorldTransform (x1 = C as
 * the game's). Then GetPerspectiveSkewedPosAndAngle (x0 the tower, no anim, true, that position,
 * an angle 0, an int 0, a bool) on the stack as the game's; the flags read again: bit 3 the side
 * from the bool to C+0x15c and C+0xb0's (IsA) +0x1e8 and +0xf8's +0x3c; bit 14 the |int| to the
 * info's +0x48, C+0x120's +0x155, the palette (C+0x184, C+0x128: Set with the tower's +0x7e8
 * table's entry, or SetDefault); bit 4 alone C's vtable +0x78 with the int; else the int (bit 13:
 * negated, both clamped to [-4, 4]) + 4 to the info's +0x48 and, when it changed, C+0x118's
 * listeners (vtable +8) or C+0x120's vtable +0x68; last the flags' bit 5 as the 0x20c case. */
static const GuestFunc *rm_ic[8];
static void rm_call(Ctx *c, uint64_t sp, uint64_t fn, int site, uint64_t *r0, uint64_t *r1)
{
    c->sp = sp;
    RT_CALL_IC(c, fn, rm_ic[site]);
    *r0 = c->x[0];
    *r1 = c->x[1];
}
void f_1cb43c(Ctx *c);
extern const char *g_rwt_tag;     /* (game.c: MINA_RWT_REPEAT's origin of a native's call) */
void f_721a4c(Ctx *c);
void f_1b2c80(Ctx *c);
void f_1b2c38(Ctx *c);

/* the new position (pure) */
static void rm_pos(uint8_t *gm_, const Ctx *c, float *xn, float *y2, float *z2)
{
    const uint32_t O = (uint32_t)c->x[0];
    const float lo = c->v[0].f[0], hi = c->v[1].f[0], s2 = c->v[2].f[0];
    const float a = ldf(O + 2104) + s2;
    *y2 = ldf(O + 2108) + c->v[3].f[0];
    *z2 = ldf(O + 2112) + c->v[3].f[1];
    const float r = fmodf(a - lo, hi - lo);
    const float xw = r + (!(pos_nz(r) || is_zero(r)) ? hi : lo);
    const float r2 = fmodf(xw - s2, K_0_4);
    *xn = xw - (r2 + (!(pos_nz(r2) || is_zero(r2)) ? K_0_4 : 0.0f));
}

/* MINA_TOWER_STATS=1: per fixed update (every 120), the tower's remapping in calls and guest
 * instructions (v3k_icount: the icount Vita3K; 0 elsewhere): UpdateApplyPositionRemapping, the
 * whole-set ApplyPositionRemapping(ycVec3 const&, bool) with its shift, the per-thing calls by kind
 * (bit 6: wrapped round the tower, moved or not; 0x20c; others), their RefreshWorldTransform and
 * GetPerspectiveSkewedPosAndAngle, the Composite and UpdateBounds calls inside; Update's calls
 * with nothing moved and the others (game.c) */
int g_ts_on = -1;
uint64_t g_ts[32];
enum { TS_UAPR, TS_UAPR_I, TS_SET, TS_SET_I, TS_SHIFT0, TS_B6, TS_B6_MOVED, TS_B6_I, TS_RWT_I, TS_SKEW_I, TS_COMMON,
       TS_COMMON_I, TS_OTHER, TS_OTHER_I, TS_COMP, TS_BOUNDS, TS_UPD_HIT, TS_UPD_HIT_I, TS_UPD_MISS, TS_UPD_MISS_I, TS_N };
static inline int ts_on(void)
{
    if (g_ts_on < 0)
        g_ts_on = getenv("MINA_TOWER_STATS") != NULL;
    return g_ts_on;
}
/* the components' RecalcWorldTransform under the tower's RefreshWorldTransform, and the "others"
 * flags, by function / flags: calls and instructions */
typedef struct { uint32_t k; uint32_t n; uint64_t ins; } TsK;
static TsK ts_comp[32], ts_fl[32];
static void ts_k(TsK *t, uint32_t k, uint64_t ins)
{
    for (int i = 0; i < 32; i++)
        if (t[i].k == k || !t[i].n) {
            t[i].k = k;
            t[i].n++;
            t[i].ins += ins;
            return;
        }
}
void ts_comp_note(uint32_t fn, uint64_t ins)
{
    ts_k(ts_comp, fn, ins);
}
extern int g_ts_rwt;
static void ts_report(void)
{
    extern uint32_t g_fixed_updates;
    static uint32_t last_fu, total_fu;
    const uint32_t fu = g_fixed_updates;
    total_fu += fu >= last_fu ? fu - last_fu : fu;
    last_fu = fu;
    if (total_fu < 60)
        return;
    const double n = total_fu;
    rt_log("[tower] per fixed update (%u): UpdateApplyPositionRemapping %.2f calls %.0f instructions; whole set %.2f calls (%.2f with no shift) %.0f instr.;"
           " bit 6 %.1f calls (%.1f moved) %.0f instr. (RefreshWorldTransform %.0f, skew %.0f); 0x20c %.1f %.0f instr.; others %.1f %.0f instr.;"
           " Composite %.1f, UpdateBounds %.1f; Update: nothing moved %.2f (%.0f instr.), moved %.2f (%.0f instr.)\n",
           total_fu, g_ts[TS_UAPR] / n, g_ts[TS_UAPR_I] / n, g_ts[TS_SET] / n, g_ts[TS_SHIFT0] / n, g_ts[TS_SET_I] / n,
           g_ts[TS_B6] / n, g_ts[TS_B6_MOVED] / n, g_ts[TS_B6_I] / n, g_ts[TS_RWT_I] / n, g_ts[TS_SKEW_I] / n, g_ts[TS_COMMON] / n,
           g_ts[TS_COMMON_I] / n, g_ts[TS_OTHER] / n, g_ts[TS_OTHER_I] / n, g_ts[TS_COMP] / n, g_ts[TS_BOUNDS] / n,
           g_ts[TS_UPD_HIT] / n, g_ts[TS_UPD_HIT_I] / n, g_ts[TS_UPD_MISS] / n, g_ts[TS_UPD_MISS_I] / n);
    rt_log("[tower]   Update: %.1f UpdateRenderFrame calls (%.0f instructions), %.1f palette sets (%.0f instructions); bit 6: position %.0f "
           "instructions, IsA %.1f calls %.0f instructions\n", g_ts[20] / n, g_ts[23] / n, g_ts[21] / n, g_ts[22] / n, g_ts[24] / n,
           g_ts[26] / n, g_ts[25] / n);
    if (g_ts[27] + g_ts[28])
        rt_log("[tower]   Update's calls where something moved: the game's %.2f (%.0f instructions of its own a call), native %.2f (%.0f)\n",
               g_ts[27] / n, g_ts[27] ? (double)g_ts[29] / g_ts[27] : 0.0, g_ts[28] / n, g_ts[28] ? (double)g_ts[30] / g_ts[28] : 0.0);
    { extern uint32_t tf_double; rt_log("[tower]   anims given a new frame twice in a row in one Update (the frame search, then the quarter): %.1f\n", tf_double / n); tf_double = 0; }
    rt_log("[tower]   skew memo (all calls since the start): remap %u of %u hits, anims %u of %u, worker %u of %u\n", sk_hits[0], sk_calls[0],
           sk_hits[1], sk_calls[1], sk_hits[2], sk_calls[2]);
    for (int i = 0; i < 32 && ts_comp[i].n; i++)
        rt_log("[tower]   component RecalcWorldTransform 0x1%08x: %.1f calls, %.0f instructions\n", ts_comp[i].k - 0x1000000u,
               ts_comp[i].n / n, ts_comp[i].ins / n);
    for (int i = 0; i < 32 && ts_fl[i].n; i++)
        rt_log("[tower]   other flags %#x: %.1f calls, %.0f instructions\n", ts_fl[i].k, ts_fl[i].n / n, ts_fl[i].ins / n);
    memset(ts_comp, 0, sizeof ts_comp);
    memset(ts_fl, 0, sizeof ts_fl);
    memset(g_ts, 0, sizeof g_ts);
    total_fu = 0;
}
void f_71fab4_orig(Ctx *c);
void nat__ZN16TowerScrollingBg28UpdateApplyPositionRemappingEP20ycUpdateQueueContext(Ctx *c)
{
    if (!ts_on()) {
        f_71fab4_orig(c);
        return;
    }
    ts_report();
    const uint64_t i0 = v3k_icount();
    f_71fab4_orig(c);
    g_ts[TS_UAPR]++;
    g_ts[TS_UAPR_I] += v3k_icount() - i0;
}
void f_720d98_orig(Ctx *c);
void nat__ZN16TowerScrollingBg22ApplyPositionRemappingERK6ycVec3b(Ctx *c)
{
    if (!ts_on()) {
        f_720d98_orig(c);
        return;
    }
    GM_BEGIN;
    extern uint32_t g_composites, g_bounds;
    const uint32_t c0 = g_composites, b0 = g_bounds;
    const uint32_t V = (uint32_t)c->x[1];
    if (!f2u(ldf(V)) && !f2u(ldf(V + 4)) && !f2u(ldf(V + 8)))
        g_ts[TS_SHIFT0]++;
    const uint64_t i0 = v3k_icount();
    f_720d98_orig(c);
    g_ts[TS_SET]++;
    g_ts[TS_SET_I] += v3k_icount() - i0;
    g_ts[TS_COMP] += g_composites - c0;
    g_ts[TS_BOUNDS] += g_bounds - b0;
}
static void remap_b6(Ctx *c)
{
    GM_BEGIN;
    const uint32_t O = (uint32_t)c->x[0], C = (uint32_t)c->x[1], I = (uint32_t)c->x[2], F = (uint32_t)c->x[3];
    const uint64_t sp = c->sp - 0xc0;
    const uint32_t T = lp(C + 16);
    float xn, y2, z2;
    const uint64_t ip = g_ts_on > 0 ? v3k_icount() : 0;
    rm_pos(gm_, c, &xn, &y2, &z2);
    if (g_ts_on > 0)
        g_ts[24] += v3k_icount() - ip;
    uint64_t r0 = c->x[0], r1 = c->x[1];
    if (!(ldf(T + 220) == xn)) {
        stf(T + 160, y2);
        stf(T + 164, z2);
        stf(T + 156, xn);
        c->x[0] = T;
        c->x[1] = C;
        c->sp = sp;
        g_rwt_tag = "TowerScrollingBg::ApplyPositionRemapping (native)";
        const uint64_t i0 = g_ts_on > 0 ? v3k_icount() : 0;
        if (g_ts_on > 0)
            g_ts_rwt = 1;
        f_1cb43c(c);
        g_ts_rwt = 0;
        if (g_ts_on > 0) {
            g_ts[TS_B6_MOVED]++;
            g_ts[TS_RWT_I] += v3k_icount() - i0;
        }
        g_rwt_tag = NULL;
        r0 = c->x[0];
        r1 = c->x[1];
    }
    stf(sp + 48, xn);
    stf(sp + 52, y2);
    stf(sp + 56, z2);
    rt_st32(GP(sp + 28), 0);
    rt_st32(GP(sp + 20), 0);
    c->x[0] = O;
    c->x[1] = 0;
    c->x[2] = 1;
    c->x[3] = sp + 48;
    c->x[4] = sp + 20;
    c->x[5] = sp + 28;
    c->x[6] = sp + 27;
    c->v[0] = (V128){ 0 };
    c->sp = sp;
    const uint64_t i1 = g_ts_on > 0 ? v3k_icount() : 0;
    f_721a4c(c);
    if (g_ts_on > 0)
        g_ts[TS_SKEW_I] += v3k_icount() - i1;
    r0 = c->x[0];
    r1 = c->x[1];
    uint32_t fl = rt_ld32(GP(F));
    if (fl & 8) {
        const int32_t side = rt_ld8(GP(sp + 27)) == 0 ? 1 : -1;
        rt_st32(GP(C + 348), (uint32_t)side);
        const uint64_t a = rt_ld64(GP(C + 176));
        r0 = a;
        if (a) {
            c->x[0] = a;
            c->x[1] = 0x9e39a155e35e877eull;
            const uint64_t ia = g_ts_on > 0 ? v3k_icount() : 0;
            rm_call(c, sp, lp(lp(a) + 24), 0, &r0, &r1);
            if (g_ts_on > 0) {
                g_ts[25] += v3k_icount() - ia;
                g_ts[26]++;
            }
            const uint32_t a2 = lp(C + 176);
            if ((uint32_t)r0 != 0 && a2) {
                rt_st32(GP(a2 + 488), (uint32_t)side);
                rt_st32(GP(lp(a2 + 248) + 60), (uint32_t)side);
            }
        }
        fl = rt_ld32(GP(F));
    }
    if (fl & 0x4000) {
        const uint32_t i = rt_ld32(GP(sp + 28));
        const uint32_t u = (int32_t)i >= 0 ? i : 0u - i;
        if (u == rt_ld32(GP(I + 72)))
            goto tail;
        rt_st32(GP(I + 72), u);
        const uint32_t b = rt_ld8(GP(sp + 27));
        rt_st8(GP(lp(C + 288) + 341), rt_ld32(GP(C + 348)) == 1);
        if (b || rt_ld8(GP(C + 380)))
            goto tail;
        const uint32_t m = rt_ld32(GP(O + 2040));
        const uint32_t x10 = (int32_t)u < (int32_t)m ? u : m, x8 = x10 + 11;
        const uint32_t cur = rt_ld32(GP(C + 388));
        if (cur == x8)
            goto tail;
        if ((int32_t)x10 > 4 || x10 == 0) {
            if (cur == 0xffffffffu)
                goto tail;
            rt_st32(GP(C + 388), 0xffffffffu);
            c->x[0] = rt_ld64(GP(C + 296));
            c->sp = sp;
            f_1b2c38(c);
        } else {
            rt_st32(GP(C + 388), x8);
            c->x[0] = rt_ld64(GP(C + 296));
            c->x[1] = rt_ld64(GP(lp(lp(O + 2024)) + (uint32_t)((int64_t)(int32_t)x8 << 3)));
            c->sp = sp;
            f_1b2c80(c);
        }
        r0 = c->x[0];
        r1 = c->x[1];
    } else if (fl & 0x10) {
        c->x[0] = C;
        c->x[1] = rt_ld32(GP(sp + 28));
        c->x[2] = I;
        rm_call(c, sp, lp(lp(C) + 120), 1, &r0, &r1);
    } else {
        const uint32_t x9 = rt_ld32(GP(sp + 28));
        uint32_t x11 = (int32_t)x9 < 4 ? x9 : 4u;
        x11 = (int32_t)x11 > -4 ? x11 : 0xfffffffcu;
        uint32_t x8 = (fl & 0x2000) == 0 ? x9 : 0u - x11;
        x8 = (int32_t)x8 < 4 ? x8 : 4u;
        x8 = (int32_t)x8 > -4 ? x8 : 0xfffffffcu;
        x8 += 4;
        if (x8 == rt_ld32(GP(I + 72)))
            goto tail;
        rt_st32(GP(I + 72), x8);
        const uint32_t p = lp(C + 280);
        if (!p) {
            const uint64_t x0 = rt_ld64(GP(C + 288));
            r0 = x0;
            if (x0) {
                c->x[0] = x0;
                rm_call(c, sp, lp(lp(x0) + 104), 2, &r0, &r1);
            }
            goto tail;
        }
        for (uint32_t q = lp(p + 56); q; q = lp(q + 24)) {
            c->x[0] = rt_ld64(GP(q + 8));
            rm_call(c, sp, lp(lp(c->x[0]) + 8), 3, &r0, &r1);
        }
    }
tail:;
    const uint32_t f2 = rt_ld32(GP(F));
    if ((f2 & 0x22) == 2) {
        rt_st32(GP(F), f2 | 0x20);
        c->x[0] = C;
        c->x[1] = rt_ld64(GP(O + 376));
        rm_call(c, sp, lp(lp(C) + 152), 4, &r0, &r1);
    }
    c->x[0] = r0;
    c->x[1] = r1;
}

/* (g_rm_on above) MINA_VERIFY_TOWER_REMAP for the bit 6 case: the game's code runs (its calls cannot run twice);
 * beforehand the native's outcome is worked out from the same memory (the position, the
 * GetPerspectiveSkewedPosAndAngle call on a scratch copy, the side, the info's +0x48, the palette
 * choice); while the game's runs, the calls it makes to RefreshWorldTransform,
 * GetPerspectiveSkewedPosAndAngle (its inputs and outputs) and the palette's Set/SetDefault are
 * recorded; afterwards everything is compared: T+0x9c..+0xa8, C+0x15c, C+0xb0's +0x1e8 and +0xf8's
 * +0x3c (by its IsA, asked again), the info's +0x48, C+0x120's +0x155, C+0x184, the flags, the
 * calls in order. */
typedef struct { char k; uint32_t a, b, c, d, e, f; } RmEv;
static RmEv g_rm_ev[64];
static uint32_t g_rm_n;
static void rm_ev(char k, uint32_t a, uint32_t b, uint32_t cc, uint32_t d, uint32_t e, uint32_t f)
{
    if (g_rm_n < 64)
        g_rm_ev[g_rm_n] = (RmEv){ k, a, b, cc, d, e, f };
    g_rm_n++;
}
void rm_trace_rwt(uint32_t x0) { if (g_rm_on) rm_ev('R', x0, 0, 0, 0, 0, 0); }

static void remap_b6_verify(Ctx *c, uint32_t *checked, uint32_t *bad)
{
    GM_BEGIN;
    const uint32_t O = (uint32_t)c->x[0], C = (uint32_t)c->x[1], I = (uint32_t)c->x[2], F = (uint32_t)c->x[3];
    const uint32_t T = lp(C + 16);
    const uint32_t fl0 = rt_ld32(GP(F));
    /* the native's outcome, worked out */
    float xn, y2, z2;
    rm_pos(gm_, c, &xn, &y2, &z2);
    const int set = !(ldf(T + 220) == xn);
    uint8_t posb[12];
    memcpy(posb, GP(T + 156), 12);
    if (set) {
        memcpy(posb + 0, &xn, 4);
        memcpy(posb + 4, &y2, 4);
        memcpy(posb + 8, &z2, 4);
    }
    const uint64_t scr = c->sp - 0x400;     /* below anything of this call's */
    stf(scr + 48, xn);
    stf(scr + 52, y2);
    stf(scr + 56, z2);
    rt_st32(GP(scr + 28), 0);
    rt_st32(GP(scr + 20), 0);
    Ctx g = *c;
    g.x[0] = O; g.x[1] = 0; g.x[2] = 1; g.x[3] = scr + 48; g.x[4] = scr + 20; g.x[5] = scr + 28; g.x[6] = scr + 27;
    g.v[0] = (V128){ 0 };
    g.sp = scr;
    f_721a4c(&g);
    const uint32_t gi = rt_ld32(GP(scr + 28)), gb = rt_ld8(GP(scr + 27));
    const uint32_t a = lp(C + 176), a2e = a ? rt_ld32(GP(a + 488)) : 0, a2f = a ? rt_ld32(GP(lp(a + 248) + 60)) : 0;
    int32_t side = (int32_t)rt_ld32(GP(C + 348));
    if (fl0 & 8)
        side = gb == 0 ? 1 : -1;
    uint32_t i72 = rt_ld32(GP(I + 72));
    const uint32_t c288 = lp(C + 288);
    uint32_t c341 = c288 ? rt_ld8(GP(c288 + 341)) : 0, c388 = rt_ld32(GP(C + 388));
    char pal = 0;
    uint32_t palarg0 = 0, palarg1 = 0;
    int path;
    if (fl0 & 0x4000) {
        path = 14;
        const uint32_t u = (int32_t)gi >= 0 ? gi : 0u - gi;
        if (u != i72) {
            i72 = u;
            c341 = side == 1;
            if (!gb && !rt_ld8(GP(C + 380))) {
                const uint32_t m = rt_ld32(GP(O + 2040));
                const uint32_t x10 = (int32_t)u < (int32_t)m ? u : m, x8 = x10 + 11;
                if (c388 != x8) {
                    if ((int32_t)x10 > 4 || x10 == 0) {
                        if (c388 != 0xffffffffu) {
                            c388 = 0xffffffffu;
                            pal = 'D';
                            palarg0 = lp(C + 296);
                        }
                    } else {
                        c388 = x8;
                        pal = 'S';
                        palarg0 = lp(C + 296);
                        palarg1 = lp(lp(lp(O + 2024)) + (uint32_t)((int64_t)(int32_t)x8 << 3));
                    }
                }
            }
        }
    } else if (fl0 & 0x10) {
        path = 4;
    } else {
        path = 0;
        uint32_t x11 = (int32_t)gi < 4 ? gi : 4u;
        x11 = (int32_t)x11 > -4 ? x11 : 0xfffffffcu;
        uint32_t x8 = (fl0 & 0x2000) == 0 ? gi : 0u - x11;
        x8 = (int32_t)x8 < 4 ? x8 : 4u;
        x8 = (int32_t)x8 > -4 ? x8 : 0xfffffffcu;
        i72 = x8 + 4;
    }
    const uint32_t fl_end = (fl0 & 0x22) == 2 ? fl0 | 0x20 : fl0;
    /* the game's */
    g_rm_n = 0;
    g_rm_on = 1;
    f_721200_orig(c);
    g_rm_on = 0;
    /* its IsA, asked again (a const query) */
    int isa = 0;
    if (a) {
        Ctx q = *c;
        q.x[0] = a;
        q.x[1] = 0x9e39a155e35e877eull;
        q.sp = c->sp - 0x400;
        static const GuestFunc *ic;
        RT_CALL_IC(&q, lp(lp(a) + 24), ic);
        isa = (uint32_t)q.x[0] != 0;
    }
    const char *why = NULL;
    uint32_t k = 0;
    if (set && (k >= g_rm_n || g_rm_ev[k].k != 'R' || g_rm_ev[k].a != T))
        why = "RefreshWorldTransform";
    k += set;
    /* (a RefreshWorldTransform may run the thing's render position modifier: a
     * GetPerspectiveSkewedPosAndAngle of its own, with its anim and false; the call of this
     * function's is the one without an anim and with true) */
    while (k < g_rm_n && g_rm_ev[k].k == 'G' && g_rm_ev[k].f != 0x80000000u)
        k++;
    if (!why && (k >= g_rm_n || g_rm_ev[k].k != 'G' || g_rm_ev[k].a != f2u(xn) || g_rm_ev[k].b != f2u(y2) || g_rm_ev[k].c != f2u(z2) ||
                 g_rm_ev[k].d != gi || g_rm_ev[k].e != gb))
        why = "GetPerspectiveSkewedPosAndAngle's call";
    k++;
    if (!why && memcmp(GP(T + 156), posb, 12))
        why = "position";
    if (!why && (int32_t)rt_ld32(GP(C + 348)) != side)
        why = "side";
    if (!why && a && (fl0 & 8) && isa && (rt_ld32(GP(a + 488)) != (uint32_t)side || rt_ld32(GP(lp(a + 248) + 60)) != (uint32_t)side))
        why = "IsA's fields";
    if (!why && a && (!(fl0 & 8) || !isa) && (rt_ld32(GP(a + 488)) != a2e || rt_ld32(GP(lp(a + 248) + 60)) != a2f))
        why = "IsA's fields (untouched)";
    if (!why && path != 4 && rt_ld32(GP(I + 72)) != i72)
        why = "info +0x48";
    if (!why && path == 14 && c288 && rt_ld8(GP(c288 + 341)) != c341)
        why = "C+0x120 +0x155";
    if (!why && path == 14 && rt_ld32(GP(C + 388)) != c388)
        why = "C+0x184";
    if (!why && path == 14) {
        /* the palette call: the next event after GetPerspective's (IsA makes none) */
        const int has = k < g_rm_n && (g_rm_ev[k].k == 'S' || g_rm_ev[k].k == 'D');
        if (pal ? !has || g_rm_ev[k].k != pal || g_rm_ev[k].a != palarg0 || (pal == 'S' && g_rm_ev[k].b != palarg1) : has)
            why = "palette call";
    }
    if (!why && rt_ld32(GP(F)) != fl_end)
        why = "flags";
    (*checked)++;
    if (why && ++*bad <= 20) {
        rt_log("[verify] tower remap (bit 6) differs: %s; tower %#x thing %#x flags %#x set %d xn %08x side %d int %d bool %u path %d events %u; "
               "predicted palette %c %#x %#x, +0x48 %u, +0x184 %#x\n",
               why, O, C, fl0, set, f2u(xn), side, (int32_t)gi, gb, path, g_rm_n, pal ? pal : '-', palarg0, palarg1, i72, c388);
        for (uint32_t e = 0; e < g_rm_n && e < 8; e++)
            rt_log("[verify]   event %u: %c %#x %#x %#x %#x %#x\n", e, g_rm_ev[e].k, g_rm_ev[e].a, g_rm_ev[e].b, g_rm_ev[e].c, g_rm_ev[e].d, g_rm_ev[e].e);
    }
}

void nat__ZN16TowerScrollingBg22ApplyPositionRemappingEffP13GameComponentP18TowerScrollingInfoRK6ycVec3RjS6_(Ctx *c)
{
    static int on = -1, verify;
    static uint32_t checked, bad, fast, all;
    if (on < 0) {
        verify = getenv("MINA_VERIFY_TOWER_REMAP") != NULL;
        on = getenv("MINA_NO_TOWER_REMAP") == NULL;
        rt_log("[tower] ApplyPositionRemapping: %s\n", !on ? "the original" : verify ? "native 0x20c and bit 6 cases, verified" : "native 0x20c and bit 6 cases");
    }
    GM_BEGIN;
    const uint32_t O = (uint32_t)c->x[0], C = (uint32_t)c->x[1], F = (uint32_t)c->x[3];
    const uint32_t fl = rt_ld32(GP(F));
    const int common = on && (fl & 0x8) && !(fl & (0x1 | 0x10 | 0x40 | 0x80 | 0x100 | 0x800));
    const int b6 = on && (fl & 0x40);
    static uint32_t checked6, bad6;
    if (verify) {
        all++;
        if (b6)
            remap_b6_verify(c, &checked6, &bad6);
        else if (common) {
            const int32_t mine = remap_side(gm_, O, ldf(lp(C + 16) + 220));
            f_721200_orig(c);
            checked++;
            const int32_t theirs = (int32_t)rt_ld32(GP(C + 348));
            if (mine != theirs && ++bad <= 10)
                rt_log("[verify] tower remap differs: tower %#x thing %#x flags %#x: %d / %d\n", O, C, fl, mine, theirs);
        } else
            f_721200_orig(c);
        enum { N = 32 };
        static uint32_t key[N], cnt[N];
        for (int i = 0; i < N; i++)
            if (cnt[i] == 0 || key[i] == fl) {
                key[i] = fl;
                cnt[i]++;
                break;
            }
        if (all % 4096 == 0) {
            rt_log("[verify] tower remap: %u calls, %u of the 0x20c case checked, %u differ; %u of the bit 6 case checked, %u differ\n", all, checked,
                   bad, checked6, bad6);
            for (int i = 0; i < N && cnt[i]; i++)
                rt_log("[tower] remap flags %#x: %u calls\n", key[i], cnt[i]);
        }
        return;
    }
    const uint64_t ti = g_ts_on > 0 ? v3k_icount() : 0;
    if (b6) {
        remap_b6(c);
        if (g_ts_on > 0) {
            g_ts[TS_B6]++;
            g_ts[TS_B6_I] += v3k_icount() - ti;
        }
        return;
    }
    if (!common) {
        f_721200_orig(c);
        if (g_ts_on > 0) {
            g_ts[TS_OTHER]++;
            g_ts[TS_OTHER_I] += v3k_icount() - ti;
            ts_k(ts_fl, fl, v3k_icount() - ti);
        }
        return;
    }
    const uint64_t sp = c->sp - 0xc0;
    const int32_t side = remap_side(gm_, O, ldf(lp(C + 16) + 220));
    uint64_t x0, x1 = c->x[1];
    rt_st32(GP(C + 348), (uint32_t)side);
    x0 = rt_ld64(GP(C + 176));
    if (x0) {
        c->x[0] = x0;
        c->x[1] = 0x9e39a155e35e877eull;
        remap_call(c, sp, lp(lp(x0) + 24), 0);
        x0 = c->x[0];
        x1 = c->x[1];
        const uint32_t a = lp(C + 176);
        if ((uint32_t)x0 != 0 && a) {
            rt_st32(GP(a + 488), (uint32_t)side);
            rt_st32(GP(lp(a + 248) + 60), (uint32_t)side);
        }
    }
    const uint32_t f2 = rt_ld32(GP(F));
    if ((f2 & 0x22) == 2) {
        rt_st32(GP(F), f2 | 0x20);
        c->x[0] = C;
        c->x[1] = rt_ld64(GP(O + 376));
        remap_call(c, sp, lp(lp(C) + 152), 1);
        x0 = c->x[0];
        x1 = c->x[1];
    }
    c->x[0] = x0;
    c->x[1] = x1;
    if (g_ts_on > 0) {
        g_ts[TS_COMMON]++;
        g_ts[TS_COMMON_I] += v3k_icount() - ti;
    }
}

/* ycPaletteTexture::Set(char const*) (0x1001b4914): the original, counted while MINA_VERIFY_TOWER
 * traces TowerScrollingBg::Update's calls (game.c) */
void f_1b4914_orig(Ctx *c);
extern int g_tw_trace_on;
extern uint32_t g_tw_pal_n;
extern int g_tw_stub, g_tw_rec;
void tw_stub_ev(uint32_t k, uint32_t a, uint32_t b, uint32_t c3, uint32_t d, uint32_t e);
void nat__ZN16ycPaletteTexture3SetEPKc(Ctx *c)
{
    if (__builtin_expect(g_tw_stub | g_tw_rec, 0)) {
        tw_stub_ev('S', (uint32_t)c->x[0], (uint32_t)c->x[1], (uint32_t)(c->x[0] >> 32), (uint32_t)(c->x[1] >> 32), 0);
        if (g_tw_stub)
            return;
    }
    if (__builtin_expect(g_tw_trace_on, 0))
        g_tw_pal_n++;
    extern int g_ts_on;
    extern uint64_t g_ts[32];
    const uint64_t i0 = g_ts_on > 0 && g_tw_trace_on ? v3k_icount() : 0;
    f_1b4914_orig(c);
    if (g_ts_on > 0 && g_tw_trace_on)
        g_ts[22] += v3k_icount() - i0;
}

/* ycPaletteComponent::Set / SetDefault (0x1001b2c80 / 0x1001b2c38): the originals, recorded while
 * MINA_VERIFY_TOWER_REMAP traces ApplyPositionRemapping's calls */
void f_1b2c80_orig(Ctx *c);
void f_1b2c38_orig(Ctx *c);
void nat__ZN18ycPaletteComponent3SetEP17ycPaletteResource(Ctx *c)
{
    if (__builtin_expect(g_rm_on, 0))
        rm_ev('S', (uint32_t)c->x[0], (uint32_t)c->x[1], 0, 0, 0, 0);
    f_1b2c80_orig(c);
}
void nat__ZN18ycPaletteComponent10SetDefaultEv(Ctx *c)
{
    if (__builtin_expect(g_rm_on, 0))
        rm_ev('D', (uint32_t)c->x[0], 0, 0, 0, 0, 0);
    f_1b2c38_orig(c);
}
