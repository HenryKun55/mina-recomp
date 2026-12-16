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

#define K_0_4 u2f(0x3ecccccdu)
#define K_1_6 u2f(0x3fcccccdu)
#define K_0_1 u2f(0x3dcccccdu)
#define K_1_2 u2f(0x3f99999au)
#define K_0_8 u2f(0x3f4ccccdu)

enum { BAND_TABLE = 0x1d42668u };

static void skew(Ctx *c)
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
            v0 = roundf(v0);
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
        v2 = roundf(v2);
        v1 = v2 * K_0_4;
        v4 = v1 / K_1_6;
        v4 = fmin_f32(v4, 1.0f);
        v2 = v4 * K_1_6;
        v2 = v1 - v2;
        r = 0.0f + v4;
        if (neg_nz(v2) || is_zero(v2))
            goto tail;
        v2 = v2 / K_0_4;
        v2 = roundf(v2);
        v2 = v2 * K_0_4;
        v3 = fmin_f32(v2 / K_1_2, 1.0f);
        v4 = v3 * K_1_2;
        v2 = v2 - v4;
        r = r + v3;
        if (neg_nz(v2) || is_zero(v2))
            goto tail;
        v2 = v2 / K_0_4;
        v2 = roundf(v2);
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
done:
    if (neg_nz(v8))
        rt_st32(GP(OI), 0u - rt_ld32(GP(OI)));
}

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
        skew(c);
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
    skew(c);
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
        rt_log("[verify] tower skew: %u checked, %u differ\n", ck, __atomic_load_n(&bad, __ATOMIC_RELAXED));
}
