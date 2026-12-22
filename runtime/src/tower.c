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
#include "thraudit.h"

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
    THR_AUDIT(c);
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
    static uint32_t checked_[2], bad_[2];
    static int injs[THR_SLOTS];     /* (each guest thread its own: thr_slot) */
    int *const injp = &injs[thr_slot(c)];
#define inj (*injp)
    GM_BEGIN;
    const uint32_t P = (uint32_t)c->x[3], ANG = (uint32_t)c->x[4], OI = (uint32_t)c->x[5], OB = (uint32_t)c->x[6];
    {
        /* MINA_VERIFY_NANBOX=1: every 8th call first made (and compared) with a NaN or an
         * infinity in the position's x, y or z or in s0, by turns; what it wrote put back after */
        static int nb = -1;
        static uint32_t nb_calls;
        if (nb < 0)
            nb = getenv("MINA_VERIFY_NANBOX") != NULL;
        if (nb && !inj && (__atomic_fetch_add(&nb_calls, 1, __ATOMIC_RELAXED) & 7) == 0) {
            static const uint32_t val[] = { 0xffc00000u, 0x7fc00000u, 0xffc12345u, 0x7fc00abcu, 0xff800001u,
                                            0x7f800000u, 0xff800000u };
            const uint32_t t = __atomic_load_n(&checked_[1], __ATOMIC_RELAXED);
            uint8_t keep[4][12];
            const uint32_t kat[4] = { P, ANG, OI, OB }, kn[4] = { 12, ANG ? 4u : 0u, 4, 1 };
            for (int k = 0; k < 4; k++)
                memcpy(keep[k], GP(kat[k]), kn[k]);
            const Ctx save = *c;
            if (t % 4 == 3)
                c->v[0].s[0] = val[(t / 4) % 7];
            else
                rt_st32(GP(P + 4 * (t % 4)), val[(t / 4) % 7]);
            inj = 1;
            nat__ZN16TowerScrollingBg31GetPerspectiveSkewedPosAndAngleEP8GameAnimbP6ycVec3PfPiPbf(c);
            inj = 0;
            *c = save;
            for (int k = 3; k >= 0; k--)
                memcpy(GP(kat[k]), keep[k], kn[k]);
        }
    }
    uint32_t *const checked = &checked_[inj], *const bad_p = &bad_[inj];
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
    const uint32_t ck = __atomic_add_fetch(checked, 1, __ATOMIC_RELAXED);
    if (diff) {
        const uint32_t nb = __atomic_add_fetch(bad_p, 1, __ATOMIC_RELAXED);
        if (nb <= 10)
            rt_log("[verify] tower skew%s differs: tower %#x anim %#x b %u pos %#x: x %08x/%08x y %08x/%08x ang %08x/%08x int %d/%d bool %u/%u\n",
                   inj ? " with a NaN put in" : "", (uint32_t)in.x[0], (uint32_t)in.x[1], (uint32_t)in.x[2] & 0xff, P,
                   *(uint32_t *)mine[0], *(uint32_t *)theirs[0], *(uint32_t *)(mine[0] + 4), *(uint32_t *)(theirs[0] + 4),
                   ANG ? *(uint32_t *)mine[1] : 0, ANG ? *(uint32_t *)theirs[1] : 0,
                   *(int32_t *)mine[2], *(int32_t *)theirs[2], mine[3][0], theirs[3][0]);
    }
    if (ck % (inj ? 512u : 4096u) == 0)
        rt_log("[verify] tower skew%s: %u checked, %u differ (memo: %u of %u hits)\n", inj ? " with a NaN put in" : "", ck,
               __atomic_load_n(bad_p, __ATOMIC_RELAXED),
               sk_hits[0] + sk_hits[1] + sk_hits[2], sk_calls[0] + sk_calls[1] + sk_calls[2]);
}
#undef inj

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

/* fmodf, the same result in fewer instructions: fmod's result is exact (always representable), so
 * any way that gets the exact value gets fmodf's bits. In double: q = trunc(|x| / |y|) (off by at
 * most one, fixed after), |x| - q|y| exact (q < 2^28 and |y|'s 24 bits: the product fits 53 bits;
 * the difference is a multiple of |y|'s last bit below 2|y|: it fits too), the sign x's. Anything
 * else (x or y not finite, y zero or so small the result could be subnormal, a quotient from 2^28
 * on) goes to fmodf itself. ~20 instructions where newlib's fmodf (a loop on the bits, one step a
 * bit of exponent between them) was ~90 in the climb's calls: two a thing in the remapping.
 * (Checked on the Mac against libm's fmodf: 400M pairs (random bits, the tower's ranges, near
 * multiples), 0 differ.) MINA_NO_TOWER_FMOD=1: fmodf. MINA_VERIFY_TOWER_FMOD=1: each call both
 * ways, the bits compared. */
static inline float tw_fmodf(float x, float y)
{
    const uint32_t ux = f2u(x) & 0x7fffffffu, uy = f2u(y) & 0x7fffffffu;
    if (ux >= 0x7f800000u || uy >= 0x7f800000u || uy < 0x0c800000u)
        return fmodf(x, y);
    if (ux < uy)
        return x;
    const double ax = (double)u2f(ux), ay = (double)u2f(uy);
    const double qd = ax / ay;
    if (!(qd < 268435456.0))
        return fmodf(x, y);
    const double q = (double)(int32_t)qd;
    double r = ax - q * ay;
    if (r < 0.0)
        r += ay;
    else if (r >= ay)
        r -= ay;
    return u2f(f2u((float)r) | (f2u(x) & 0x80000000u));
}
static int twf_on = -1, twf_verify;
static uint32_t twf_calls, twf_bad, twf_odd;
static float rm_fmod(float x, float y)
{
    if (__builtin_expect(twf_on <= 0 || twf_verify, 0)) {
        if (twf_on < 0) {
            twf_on = getenv("MINA_NO_TOWER_FMOD") == NULL;
            twf_verify = twf_on && getenv("MINA_VERIFY_TOWER_FMOD") != NULL;
            rt_log("[tower] the remapping's fmodf: %s\n", !twf_on ? "newlib's" : twf_verify ? "in double, verified" : "in double");
        }
        if (!twf_on)
            return fmodf(x, y);
        if (twf_verify) {
            const float a = fmodf(x, y), b = tw_fmodf(x, y);
            const uint32_t n = ++twf_calls;
            if (f2u(a) != f2u(b) && !(a != a && b != b) && ++twf_bad <= 10)
                rt_log("[verify] tower fmodf differs: %#x %#x: %#x, fmodf's %#x\n", f2u(x), f2u(y), f2u(b), f2u(a));
            if ((n & 63) == 0) {
                /* (and with this call's x, y made NaN, inf, zero, -0, tiny: compared, not used) */
                static const uint32_t odd[] = { 0x7fc00000u, 0xffc00001u, 0x7f800000u, 0xff800000u, 0, 0x80000000u, 1, 0x00800000u, 0x0c7fffffu };
                for (unsigned i = 0; i < sizeof odd / sizeof odd[0]; i++)
                    for (int w = 0; w < 2; w++) {
                        const float xx = w ? x : u2f(odd[i]), yy = w ? u2f(odd[i]) : y;
                        const float a2 = fmodf(xx, yy), b2 = tw_fmodf(xx, yy);
                        twf_odd++;
                        if (f2u(a2) != f2u(b2) && !(a2 != a2 && b2 != b2) && ++twf_bad <= 10)
                            rt_log("[verify] tower fmodf differs: %#x %#x: %#x, fmodf's %#x\n", f2u(xx), f2u(yy), f2u(b2), f2u(a2));
                    }
            }
            if ((n & 0xffff) == 0)
                rt_log("[verify] tower fmodf: %u calls checked (and %u with NaN, inf, zeros, tiny), %u differ\n", n, twf_odd, twf_bad);
            return a;
        }
    }
    return tw_fmodf(x, y);
}

/* the new position (pure): the tower O, the call's s0, s1 (lo, hi), s2 and d3's lanes */
static void rm_pos_v(uint8_t *gm_, uint32_t O, float lo, float hi, float s2, float s3a, float s3b, float *xn, float *y2,
                     float *z2)
{
    const float a = ldf(O + 2104) + s2;
    *y2 = ldf(O + 2108) + s3a;
    *z2 = ldf(O + 2112) + s3b;
    const float r = rm_fmod(a - lo, hi - lo);
    const float xw = r + (!(pos_nz(r) || is_zero(r)) ? hi : lo);
    const float r2 = rm_fmod(xw - s2, K_0_4);
    *xn = xw - (r2 + (!(pos_nz(r2) || is_zero(r2)) ? K_0_4 : 0.0f));
}
static void rm_pos(uint8_t *gm_, const Ctx *c, float *xn, float *y2, float *z2)
{
    rm_pos_v(gm_, (uint32_t)c->x[0], c->v[0].f[0], c->v[1].f[0], c->v[2].f[0], c->v[3].f[0], c->v[3].f[1], xn, y2, z2);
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
uint64_t g_ts_wt[3];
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
    {
        extern uint64_t g_rwtseg[6];
        rt_log("[tower]   its things' world transforms: %.1f unchanged, %.1f only moved, %.1f more; GameAnim::RecalcWorldTransform "
               "under them %.1f calls: start %.0f, calc_transform_x %.0f, render position hook %.0f, matrix %.0f, update_bounds %.0f "
               "instructions\n", g_ts_wt[0] / n, g_ts_wt[1] / n, g_ts_wt[2] / n, g_rwtseg[0] / n, g_rwtseg[1] / n, g_rwtseg[2] / n,
               g_rwtseg[3] / n, g_rwtseg[4] / n, g_rwtseg[5] / n);
        memset(g_rwtseg, 0, sizeof g_rwtseg);
        memset(g_ts_wt, 0, sizeof g_ts_wt);
    }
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
    THR_AUDIT(c);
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
static int rmp_armed, rmp_n, rmp_cur;
static int rmp_init(void);
void nat__ZN16TowerScrollingBg22ApplyPositionRemappingERK6ycVec3b(Ctx *c)
{
    THR_AUDIT(c);
    rmp_armed = rmp_init();
    rmp_n = rmp_cur = 0;
    if (!ts_on()) {
        f_720d98_orig(c);
        rmp_armed = rmp_n = 0;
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
    rmp_armed = rmp_n = 0;
}
#ifdef MINA_MEMTRACE
/* (a memory trace: the bit 6 case's parts as segments of their own, sites 0xf0a001.., to see which
 * part of a call shares words with the other calls) */
void mt_enter(uint32_t site, int kind, uint64_t obj, uint64_t sp);
void mt_leave(int kind);
void mt_access(const void *p, unsigned n, int write);
#define RM_IN(k, o) mt_enter(0xf0a000u + (k), 0, (o), c->sp)
#define RM_OUT() mt_leave(0)
#define RM_ACC(a, n, w) mt_access(GP(a), (n), (w))
#else
#define RM_IN(k, o) ((void)0)
#define RM_OUT() ((void)0)
#define RM_ACC(a, n, w) ((void)0)
#endif

/* ---- the moved things' world transforms on two cores -----------------------------------------
 * The whole set's ApplyPositionRemapping(ycVec3 const&, bool) (0x100720d98) calls the per-thing
 * one for each of its slots in turn; in the bit 6 case (remap_b6) a call's first part is the
 * thing's new position and, when it moved, its entity's RefreshWorldTransform (~5k instructions,
 * ~200 a fixed update in the climb's heavy stretch: the most of the remapping's cost). The memory
 * trace of the climb (runtime/memtrace.txt: the per-thing calls; in a MINA_MEMTRACE build remap_b6's
 * parts are segments of their own, sites 0xf0a001.., with its own reads and writes of the entity's
 * position; tools/vita/memtrace.py): no word this first part reads or writes is written by any
 * part of another call or by the loop's code between the calls, and no two calls have the same
 * entity (the calls that share words do so in their palette, bit 14, and bit 5 parts). So at the
 * slot loop's first call (rmp_prepass: a call whose flags are not on the stack) the first parts of
 * all the set's bit 6 calls are done, in the loop's order, the moved ones split between the game
 * thread and the worker (par_run, RMP_CHUNK at a time): the slots walked as the loop walks them,
 * each position worked out from what the loop will pass (the same lo, hi; the slot's s2, s3); each
 * bit 6 call then starts at its second part. An empty slot (~40% of the sets in the climb): the loop
 * removes it (0x7218ec: the last slot's thing and data moved into it, the counts and pages fixed) and
 * looks at it again, so the slots from it on are not walked: the ones before it are done first (the
 * removal touches only that slot and the last; their calls come before it), the rest in their places
 * (MINA_NO_TOWER_RMP_HEAD=1: none of that set first). Not done (the calls as before) when the first
 * slot is empty, two calls have the same entity, the slots are not found
 * as the loop finds them, or more than RMP_MAX. On by default (guest code on the worker: memtrace.py
 * TRACE rmp finds no word a first part shares with what it is moved ahead of or alongside in the
 * traced climbs). MINA_NO_TOWER_RMP=1 turns it off (the calls exactly as before), as do
 * MINA_NO_TOWER_REMAP and MINA_VERIFY_TOWER_REMAP. MINA_VERIFY_TOWER_RMP=1:
 * each call checks that its slot, thing, entity, kind and position are those the prepass used and
 * that the entity holds that position.
 * The bit 0 calls (remap_wrap: 0x2f, and 0x82f when the set moves, each with its thing's
 * RefreshWorldTransform) too: their first part (the shift, the wrap, their RefreshWorldTransforms)
 * from the slot's flags as the loop will pass them (bit 11 when the shift is not 0: the loop sets it
 * before the call and clears it after) and the entity's position as it is at the loop's first call.
 * memtrace.py TRACE rmp (both kinds' first parts site 0xf0a001): the one word a bit 0 first part
 * reads that the loop writes ahead of it is that flags word (written again right after the call),
 * which the prepass works out as the loop will; nothing else shared. MINA_NO_TOWER_RMP_WRAP=1: the
 * bit 0 calls in their place (bit 6's still first). */
/* ---- the flags with bit 0 and bit 3 and none of 4, 6, 7, 8, 10 (and bit 11 only without bit 9): 0x2f
 * (~40 calls a fixed update in the climb) and, when the set moves (a shift: bit 11 set by the set's
 * loop), 0x82f (~36, each with its thing's RefreshWorldTransform: the most of the "others" in the
 * heavy stretch). With bit 11 the shift (x4) added to the thing's position (T+0xdc..+0xe4: x + sx,
 * y + sy, z + sz), the three set at T+0x9c (the game copies T+0x80..+0x9c back as they were) and T's
 * RefreshWorldTransform (x1 = C). Then x (that one, or T+0xdc's without bit 11) wrapped into [lo, hi)
 * (s0, s1): fmodf(x - lo, hi - lo) plus hi when below zero (or unordered), else lo; not the same: x
 * and the same y, z set at T+0x9c and RefreshWorldTransform again (x1 as the last call left it). Then
 * the 0x20c case's part with that x. The recompiled original (0x100721200..0x721490) the same way: its
 * loads, compares and stores in its order; x0, x1 at the end as its. In a MINA_MEMTRACE build the part
 * up to the 0x20c case's is a segment of its own (site 0xf0a001, as bit 6's first part), the rest
 * another (0xf0a003). */
typedef struct {
    uint32_t T, shift, moved;
    float xs, xf;          /* x after the shift (or as it was), x at the end */
    uint32_t ys, zs;       /* y, z after the shift (or as they were) */
} WrapPos;
static inline int remap_is_wrap(uint32_t fl)
{
    return (fl & 0x9) == 0x9 && !(fl & (0x10 | 0x40 | 0x80 | 0x100 | 0x400)) && (fl & 0xa00) != 0xa00;
}
/* (pure: reads only) */
static void wrap_pos(uint8_t *gm_, uint32_t T, float lo, float hi, uint32_t fl, uint32_t V, WrapPos *w)
{
    w->T = T;
    w->shift = (fl & 0x800) != 0;
    w->xs = u2f(rt_ld32(GP(T + 220)));
    w->ys = rt_ld32(GP(T + 224));
    w->zs = rt_ld32(GP(T + 228));
    if (w->shift) {
        w->zs = f2u(u2f(w->zs) + u2f(rt_ld32(GP(V + 8))));
        w->xs = w->xs + u2f(rt_ld32(GP(V)));
        w->ys = f2u(u2f(w->ys) + u2f(rt_ld32(GP(V + 4))));
    }
    const float r = rm_fmod(w->xs - lo, hi - lo);
    const float xw = r + (!(pos_nz(r) || is_zero(r)) ? hi : lo);
    w->moved = !(xw == w->xs);
    w->xf = w->moved ? xw : w->xs;
}
/* the stores and RefreshWorldTransforms (c: sp the call's; x1 in: C; out: as the last call left it) */
static void wrap_apply(Ctx *c, uint8_t *gm_, uint32_t C, const WrapPos *w, const char *tag)
{
    const uint64_t sp = c->sp;
    c->x[1] = C;
    for (int k = 0; k < 2; k++) {
        if (!(k ? w->moved : w->shift))
            continue;
        const float x = k ? w->xf : w->xs;
        rt_st32(GP(w->T + 160), w->ys);
        rt_st32(GP(w->T + 164), w->zs);
        rt_st32(GP(w->T + 156), f2u(x));
        c->x[0] = w->T;
        c->sp = sp - 0xc0;
        if (tag)
            g_rwt_tag = tag;
        f_1cb43c(c);
        if (tag)
            g_rwt_tag = NULL;
        c->sp = sp;
    }
}
enum { RMP_MAX = 1024, RMP_CHUNK = 4, RMP_HASH = 4096 };
typedef struct {
    uint32_t F, C, T, b6, moved;
    float xn, y2, z2;      /* (bit 6) */
    uint32_t wrap;         /* (bit 0: its position, x1 after its RefreshWorldTransforms) */
    WrapPos w;
    uint64_t x1;
} RmpRec;
static RmpRec rmp_rec[RMP_MAX];
static uint16_t rmp_job[RMP_MAX];
static int rmp_jobs, rmp_on = -1, rmp_verify, rmp_wrap, rmp_head;
static uint32_t rmp_e_used;     /* (sets done up to an empty slot) */
static uint32_t rmp_sets, rmp_used, rmp_calls, rmp_moved, rmp_checked, rmp_bad;
static uint32_t rmp_hkey[RMP_HASH], rmp_hgen[RMP_HASH], rmp_gen;
void rt_par_run(Ctx *c, void (*fn)(Ctx *c, int i, int thr), int n, int kind);
static int rmp_init(void)
{
    if (__builtin_expect(rmp_on < 0, 0)) {
#ifdef MINA_MEMTRACE
        rmp_on = 0;        /* (the trace sees the calls as the game makes them) */
#else
        rmp_on = !getenv("MINA_NO_TOWER_RMP") && !getenv("MINA_NO_TOWER_REMAP") && !getenv("MINA_VERIFY_TOWER_REMAP");
#endif
        rmp_verify = rmp_on && getenv("MINA_VERIFY_TOWER_RMP") != NULL;
        rmp_wrap = rmp_on && getenv("MINA_NO_TOWER_RMP_WRAP") == NULL;
        rmp_head = rmp_on && getenv("MINA_NO_TOWER_RMP_HEAD") == NULL;
        rt_log("[tower] remapped things' world transforms: %s%s\n", !rmp_on ? "in their calls" : rmp_verify ? "first, on two cores (verified)" : "first, on two cores",
               rmp_on && !rmp_wrap ? " (bit 6 only)" : "");
    }
    return rmp_on;
}
static void rmp_unit(Ctx *c, int i, int thr)
{
    (void)thr;
    GM_BEGIN;
    const uint64_t sp = c->sp;
    const int end = (i + 1) * RMP_CHUNK < rmp_jobs ? (i + 1) * RMP_CHUNK : rmp_jobs;
    for (int k = i * RMP_CHUNK; k < end; k++) {
        RmpRec *r = &rmp_rec[rmp_job[k]];
        if (r->wrap) {
            c->sp = sp;
            wrap_apply(c, gm_, r->C, &r->w, NULL);
            r->x1 = c->x[1];
            continue;
        }
        stf(r->T + 160, r->y2);
        stf(r->T + 164, r->z2);
        stf(r->T + 156, r->xn);
        c->x[0] = r->T;
        c->x[1] = r->C;
        c->sp = sp - 0xc0;
        f_1cb43c(c);
    }
    c->sp = sp;
}
/* the slots' list as the whole set's head finds it (its search by the id), 0 if none */
static uint32_t rmp_find(uint8_t *gm_, uint32_t O)
{
    const uint32_t a = (uint32_t)rt_ld64(GP(O + 168));
    if (!a)
        return 0;
    const uint32_t b = (uint32_t)rt_ld64(GP(a + 64));
    if (!b)
        return 0;
    const uint32_t m = (uint32_t)rt_ld64(GP(rt_ld64(GP(O + 360)) + 1032));
    const uint32_t q = (uint32_t)rt_ld64(GP(b));
    const uint32_t id = q ? rt_ld32(GP(q + 48)) : 0;
    for (uint32_t pg = (uint32_t)rt_ld64(GP(m + 112)); pg; pg = (uint32_t)rt_ld64(GP(pg + 8))) {
        const uint64_t n = rt_ld64(GP(pg + 16));
        if (!n)
            return 0;
        for (uint64_t i = 0; i < n; i++) {
            const uint32_t e = (uint32_t)(pg + rt_ld64(GP(m + 64)) + rt_ld64(GP(m + 72)) * i);
            if (rt_ld32(GP(e)) == id)
                return e;
        }
    }
    return 0;
}
static uint32_t rmp_why[6];   /* (MINA_VERIFY_TOWER_RMP: why a set was not done first) */
/* (MINA_VERIFY_TOWER_RMP: in the sets left out for an empty slot, the calls that would move their thing:
 * all of them, those before the first empty slot (head: the slot index), and the empty slots) */
static uint32_t rmp_e_moved, rmp_e_head, rmp_e_empty, rmp_e_slots;
static void rmp_empty_count(uint8_t *gm_, uint32_t S, uint32_t O, float lo, float hi, uint32_t x27, uint32_t V, int head)
{
    const uint64_t l1 = rt_ld64(GP(S + 248)), l2 = rt_ld64(GP(S + 256));
    int k = 0;
    for (uint32_t pg = (uint32_t)rt_ld64(GP(S + 296)); pg; pg = (uint32_t)rt_ld64(GP(pg + 8))) {
        const uint64_t cnt = rt_ld64(GP(pg + 16));
        for (uint64_t i = 0; i < cnt; i++, k++) {
            const uint32_t e = (uint32_t)(pg + l1 + l2 * i);
            const uint64_t C = rt_ld64(GP(e));
            rmp_e_slots++;
            if (!C) {
                rmp_e_empty++;
                continue;
            }
            const uint32_t fl = rt_ld32(GP(e + 24)) | x27, T = lp(C + 16);
            int mv = 0;
            if (fl & 0x40) {
                float xn, y2, z2;
                rm_pos_v(gm_, O, lo, hi, ldf(e + 28), ldf(e + 32), ldf(e + 36), &xn, &y2, &z2);
                mv = !(ldf(T + 220) == xn);
            } else if (rmp_wrap && remap_is_wrap(fl)) {
                WrapPos w;
                wrap_pos(gm_, T, lo, hi, fl, V, &w);
                mv = w.shift || w.moved;
            }
            rmp_e_moved += (uint32_t)mv;
            rmp_e_head += (uint32_t)(mv && k < head);
        }
    }
}
static void rmp_prepass(Ctx *c, uint8_t *gm_, uint32_t O, uint32_t F)
{
    rmp_armed = 0;
    rmp_n = rmp_cur = rmp_jobs = 0;
    rmp_sets++;
    const uint32_t S = rmp_find(gm_, O);
    if (!S) {
        rmp_why[0]++;
        return;
    }
    const uint64_t l1 = rt_ld64(GP(S + 248)), l2 = rt_ld64(GP(S + 256));
    const float lo = c->v[0].f[0], hi = c->v[1].f[0];
    /* the set's loop sets bit 11 in each slot's flags for its call when the shift (x4) is not 0 */
    const uint32_t V = (uint32_t)c->x[4];
    const uint32_t x27 = is_zero(ldf(V + 8)) && ldf(V + 4) == 0.0f && ldf(V) == 0.0f ? 0u : 0x800u;
    if (++rmp_gen == 0) {
        memset(rmp_hgen, 0, sizeof rmp_hgen);
        rmp_gen = 1;
    }
    int n = 0, jobs = 0;
    for (uint32_t pg = (uint32_t)rt_ld64(GP(S + 296)); pg; pg = (uint32_t)rt_ld64(GP(pg + 8))) {
        const uint64_t cnt = rt_ld64(GP(pg + 16));
        if (!cnt) {
            rmp_why[1]++;
            return;
        }
        for (uint64_t i = 0; i < cnt; i++) {
            const uint32_t e = (uint32_t)(pg + l1 + l2 * i);
            const uint64_t C = rt_ld64(GP(e));
            if (!C || n == RMP_MAX) {
                rmp_why[C ? 3 : 2]++;
                if (!C && rmp_verify)
                    rmp_empty_count(gm_, S, O, lo, hi, x27, V, n);
                /* an empty slot: the slots before it (the loop's removal changes only that slot and the
                 * ones after it, whose calls come after it, in their places) */
                if (!C && n && rmp_head) {
                    rmp_e_used++;
                    goto walked;
                }
                return;
            }
            RmpRec *r = &rmp_rec[n++];
            r->F = e + 24;
            r->C = (uint32_t)C;
            const uint32_t fl = rt_ld32(GP(e + 24)) | x27;
            r->b6 = (fl & 0x40) != 0;
            r->wrap = rmp_wrap && !r->b6 && remap_is_wrap(fl);
            r->moved = 0;
            if (!r->b6 && !r->wrap)
                continue;
            r->T = lp(C + 16);
            uint32_t h = (r->T * 2654435761u) >> 20;
            while (rmp_hgen[h] == rmp_gen) {
                if (rmp_hkey[h] == r->T) {
                    rmp_why[4]++;
                    return;            /* (two calls with one entity) */
                }
                h = (h + 1) & (RMP_HASH - 1);
            }
            rmp_hgen[h] = rmp_gen;
            rmp_hkey[h] = r->T;
            if (r->wrap) {
                wrap_pos(gm_, r->T, lo, hi, fl, V, &r->w);
                r->x1 = r->C;
                if (r->w.shift || r->w.moved) {
                    r->moved = 1;
                    rmp_job[jobs++] = (uint16_t)(n - 1);
                }
                continue;
            }
            rm_pos_v(gm_, O, lo, hi, ldf(e + 28), ldf(e + 32), ldf(e + 36), &r->xn, &r->y2, &r->z2);
            if (!(ldf(r->T + 220) == r->xn)) {
                r->moved = 1;
                rmp_job[jobs++] = (uint16_t)(n - 1);
            }
        }
    }
walked:
    if (!n || rmp_rec[0].F != F) {
        rmp_why[5]++;
        return;
    }
    rmp_used++;
    rmp_calls += (uint32_t)n;
    rmp_moved += (uint32_t)jobs;
    if (rmp_verify && rmp_sets % 256 == 0)
        rt_log("[verify] tower remap prepass: %u sets, %u done first (%u calls, %u moved); not: no list %u, an empty page %u, an empty slot %u, "
               "too many %u, two calls with one entity %u, not the first slot %u; %u calls checked, %u differ\n", rmp_sets, rmp_used, rmp_calls,
               rmp_moved, rmp_why[0], rmp_why[1], rmp_why[2], rmp_why[3], rmp_why[4], rmp_why[5], rmp_checked, rmp_bad);
    if (rmp_verify && rmp_sets % 256 == 0)
        rt_log("[verify] tower remap prepass, the sets with an empty slot: %u slots, %u empty; %u calls would move their thing, "
               "%u of them before the first empty slot; %u sets done up to it\n", rmp_e_slots, rmp_e_empty, rmp_e_moved, rmp_e_head, rmp_e_used);
    rmp_n = n;
    rmp_jobs = jobs;
    if (!jobs)
        return;
    static Ctx save;
    save = *c;
    g_rwt_tag = "TowerScrollingBg::ApplyPositionRemapping (native, first)";
    const uint64_t i0 = g_ts_on > 0 ? v3k_icount() : 0;
    rt_par_run(c, rmp_unit, (jobs + RMP_CHUNK - 1) / RMP_CHUNK, 2);
    if (g_ts_on > 0) {
        g_ts[TS_B6_MOVED] += (uint64_t)jobs;
        g_ts[TS_RWT_I] += v3k_icount() - i0;
    }
    g_rwt_tag = NULL;
    *c = save;
}

static void remap_b6(Ctx *c, const RmpRec *pre)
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
    if (pre) {
        if (rmp_verify) {
            rmp_checked++;
            const int ok = pre->T == T && pre->C == C && pre->F == F && f2u(pre->xn) == f2u(xn) && f2u(pre->y2) == f2u(y2) &&
                           f2u(pre->z2) == f2u(z2) &&
                           (!pre->moved || (f2u(ldf(T + 156)) == f2u(xn) && f2u(ldf(T + 160)) == f2u(y2) && f2u(ldf(T + 164)) == f2u(z2))) &&
                           (pre->moved || ldf(T + 220) == xn);
            if (!ok && ++rmp_bad <= 10)
                rt_log("[verify] tower remap prepass differs: thing %#x entity %#x/%#x position %f %f %f / %f %f %f moved %u\n", C, T, pre->T,
                       xn, y2, z2, pre->xn, pre->y2, pre->z2, pre->moved);
        }
        goto skew;
    }
    RM_IN(1, T);
    RM_ACC(T + 220, 4, 0);
    if (!(ldf(T + 220) == xn)) {
        stf(T + 160, y2);
        stf(T + 164, z2);
        stf(T + 156, xn);
        RM_ACC(T + 156, 12, 1);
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
    RM_OUT();
skew:
    RM_IN(2, C);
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
    RM_OUT();
    RM_IN(3, C);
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
    RM_OUT();
    RM_IN(fl & 0x4000 ? 4 : fl & 0x10 ? 5 : 6, C);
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
    RM_OUT();
    RM_IN(7, C);
    const uint32_t f2 = rt_ld32(GP(F));
    if ((f2 & 0x22) == 2) {
        rt_st32(GP(F), f2 | 0x20);
        c->x[0] = C;
        c->x[1] = rt_ld64(GP(O + 376));
        rm_call(c, sp, lp(lp(C) + 152), 4, &r0, &r1);
    }
    RM_OUT();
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

/* the 0x20c case's part (and the bit 0 case's after its x): the side from x to C+0x15c, C+0xb0's IsA
 * and its +0x1e8 and +0xf8's +0x3c, the flags' bit 5 */
static void remap_common(Ctx *c, uint8_t *gm_, uint32_t O, uint32_t C, uint32_t F, float x)
{
    const uint64_t sp = c->sp - 0xc0;
    const int32_t side = remap_side(gm_, O, x);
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
}

/* (pre: its first part done by the prepass, x1 as its last RefreshWorldTransform left it) */
static void remap_wrap(Ctx *c, uint8_t *gm_, const WrapPos *pre, uint64_t pre_x1)
{
    const uint32_t O = (uint32_t)c->x[0], C = (uint32_t)c->x[1], F = (uint32_t)c->x[3];
    float x;
    if (pre) {
        x = pre->xf;
        c->x[1] = pre_x1;
    } else {
        RM_IN(1, lp(C + 16));
        WrapPos w;
        wrap_pos(gm_, lp(C + 16), c->v[0].f[0], c->v[1].f[0], rt_ld32(GP(F)), (uint32_t)c->x[4], &w);
        wrap_apply(c, gm_, C, &w, "TowerScrollingBg::ApplyPositionRemapping (native, bit 0)");
        x = w.xf;
        RM_OUT();
    }
    RM_IN(3, C);
    remap_common(c, gm_, O, C, F, x);
    RM_OUT();
}
/* MINA_VERIFY_TOWER_REMAP for it: the native's outcome worked out from the same memory, the game's
 * code run (its RefreshWorldTransforms recorded), then compared: T+0x9c..+0xa8 (when set), the
 * RefreshWorldTransform calls (on T: one for the shift, one when wrapped), C+0x15c */
static void remap_wrap_verify(Ctx *c, uint32_t *checked, uint32_t *bad, uint32_t *shifted, uint32_t *wrapped)
{
    GM_BEGIN;
    const uint32_t O = (uint32_t)c->x[0], C = (uint32_t)c->x[1], F = (uint32_t)c->x[3];
    WrapPos w;
    wrap_pos(gm_, lp(C + 16), c->v[0].f[0], c->v[1].f[0], rt_ld32(GP(F)), (uint32_t)c->x[4], &w);
    const int32_t side = remap_side(gm_, O, w.xf);
    g_rm_n = 0;
    g_rm_on = 1;
    f_721200_orig(c);
    g_rm_on = 0;
    (*checked)++;
    *shifted += w.shift;
    *wrapped += w.moved;
    uint32_t nr = 0, other = 0;
    for (uint32_t k = 0; k < g_rm_n && k < 64; k++)
        if (g_rm_ev[k].k == 'R')
            nr += g_rm_ev[k].a == w.T ? 1 : 0, other += g_rm_ev[k].a != w.T;
    const char *why = NULL;
    if ((int32_t)rt_ld32(GP(C + 348)) != side)
        why = "the side";
    else if (nr != w.shift + w.moved || other)
        why = "RefreshWorldTransform";
    else if ((w.shift || w.moved) &&
             (rt_ld32(GP(w.T + 156)) != f2u(w.xf) || rt_ld32(GP(w.T + 160)) != w.ys || rt_ld32(GP(w.T + 164)) != w.zs))
        why = "the position";
    if (why && ++*bad <= 10)
        rt_log("[verify] tower remap (bit 0) differs: %s: tower %#x thing %#x x %#x shift %u moved %u side %d / the game's %d, %u RefreshWorldTransform\n",
               why, O, C, f2u(w.xf), w.shift, w.moved, side, (int32_t)rt_ld32(GP(C + 348)), nr);
}

/* MINA_VERIFY_TOWER_RMP for a bit 0 call done first: its slot's thing's entity the prepass's; set
 * (shift or wrapped): the entity holds what the prepass set; not: worked out again now, the same */
static void rmp_wrap_check(Ctx *c, uint8_t *gm_, const RmpRec *pre)
{
    const uint32_t C = (uint32_t)c->x[1], F = (uint32_t)c->x[3], T = lp(C + 16);
    const WrapPos *w = &pre->w;
    int ok = w->T == T;
    if (ok && (w->shift || w->moved))
        ok = rt_ld32(GP(T + 156)) == f2u(w->xf) && rt_ld32(GP(T + 160)) == w->ys && rt_ld32(GP(T + 164)) == w->zs;
    else if (ok) {
        WrapPos now;
        wrap_pos(gm_, T, c->v[0].f[0], c->v[1].f[0], rt_ld32(GP(F)), (uint32_t)c->x[4], &now);
        ok = !now.shift && !now.moved && f2u(now.xf) == f2u(w->xf);
    }
    rmp_checked++;
    if (!ok && ++rmp_bad <= 10)
        rt_log("[verify] tower remap prepass differs (bit 0): thing %#x entity %#x/%#x x %#x shift %u moved %u\n", C, T, w->T, f2u(w->xf), w->shift,
               w->moved);
}

void nat__ZN16TowerScrollingBg22ApplyPositionRemappingEffP13GameComponentP18TowerScrollingInfoRK6ycVec3RjS6_(Ctx *c)
{
    THR_AUDIT(c);
    static int on = -1, verify;
    static uint32_t checked, bad, fast, all;
    if (on < 0) {
        verify = getenv("MINA_VERIFY_TOWER_REMAP") != NULL;
        on = getenv("MINA_NO_TOWER_REMAP") == NULL;
        rt_log("[tower] ApplyPositionRemapping: %s\n", !on ? "the original" : verify ? "native 0x20c, bit 6 and bit 0 cases, verified" : "native 0x20c, bit 6 and bit 0 cases");
    }
    GM_BEGIN;
    const uint32_t O = (uint32_t)c->x[0], C = (uint32_t)c->x[1], F = (uint32_t)c->x[3];
    const uint32_t fl = rt_ld32(GP(F));
    const int common = on && (fl & 0x8) && !(fl & (0x1 | 0x10 | 0x40 | 0x80 | 0x100 | 0x800));
    const int b6 = on && (fl & 0x40);
    const int wrap = on && !b6 && remap_is_wrap(fl);
    static uint32_t checked6, bad6, checkedw, badw, shw, mvw;
    if (verify) {
        all++;
        if (b6)
            remap_b6_verify(c, &checked6, &bad6);
        else if (wrap)
            remap_wrap_verify(c, &checkedw, &badw, &shw, &mvw);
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
            rt_log("[verify] tower remap: %u calls, %u of the 0x20c case checked, %u differ; %u of the bit 6 case checked, %u differ; %u of the bit 0 case checked (%u shifted, %u wrapped), %u differ\n",
                   all, checked, bad, checked6, bad6, checkedw, shw, mvw, badw);
            for (int i = 0; i < N && cnt[i]; i++)
                rt_log("[tower] remap flags %#x: %u calls\n", key[i], cnt[i]);
        }
        return;
    }
    const RmpRec *pre = NULL;
    if (rmp_armed && F - (uint32_t)c->sp >= 0x10000u)    /* (the slot loop's first call: the flags not on the stack) */
        rmp_prepass(c, gm_, O, F);
    if (rmp_cur < rmp_n) {
        const RmpRec *r = &rmp_rec[rmp_cur++];
        if (r->F != F || r->C != C || r->b6 != (uint32_t)b6 || r->wrap != (uint32_t)(wrap && rmp_wrap)) {
            rt_log("[tower] remap prepass: call %d is slot %#x thing %#x bit 6 %d bit 0 %d, not %#x %#x %u %u\n", rmp_cur - 1, F, C, b6, wrap,
                   r->F, r->C, r->b6, r->wrap);
            if (rmp_jobs)       /* (some world transforms already done: the calls cannot be made as the game's) */
                rt_fatal("tower remap prepass: the calls are not the slots it walked");
            rmp_n = 0;
        } else if (b6 || r->wrap)
            pre = r;
    }
    const uint64_t ti = g_ts_on > 0 ? v3k_icount() : 0;
    if (b6) {
        remap_b6(c, pre);
        if (g_ts_on > 0) {
            g_ts[TS_B6]++;
            g_ts[TS_B6_I] += v3k_icount() - ti;
        }
        return;
    }
    if (wrap) {
        if (pre && rmp_verify)
            rmp_wrap_check(c, gm_, pre);
        remap_wrap(c, gm_, pre ? &pre->w : NULL, pre ? pre->x1 : 0);
        if (g_ts_on > 0) {
            g_ts[TS_OTHER]++;
            g_ts[TS_OTHER_I] += v3k_icount() - ti;
            ts_k(ts_fl, fl, v3k_icount() - ti);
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
    remap_common(c, gm_, O, C, F, ldf(lp(C + 16) + 220));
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
    THR_AUDIT(c);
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
    THR_AUDIT(c);
    if (__builtin_expect(g_rm_on, 0))
        rm_ev('S', (uint32_t)c->x[0], (uint32_t)c->x[1], 0, 0, 0, 0);
    f_1b2c80_orig(c);
}
void nat__ZN18ycPaletteComponent10SetDefaultEv(Ctx *c)
{
    THR_AUDIT(c);
    if (__builtin_expect(g_rm_on, 0))
        rm_ev('D', (uint32_t)c->x[0], 0, 0, 0, 0, 0);
    f_1b2c38_orig(c);
}
