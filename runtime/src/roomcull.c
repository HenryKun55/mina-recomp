/* RoomManager::UpdateState's last part in native C (0x100a6b9d0-0x100a6bc24, a hook of
 * runtime/hooks.txt): the spawn components outside their room's camera bounds culled.
 *
 * For each region of the list (x19, next at +0x18) whose room (region+8 -> +0x3a0) is active
 * (+0xfd) and has a camera (+0x108 -> +0x50 -> +0x16c0) and spawn components (+0x58), the bounds
 * are made from the camera (its size +0x134/+0x138, +0x1bc/+0x1c0, its position at +0x6aac, a margin
 * of 0.6) and the room (+0xec/+0xf0/+0xf4); each of the room's components (a list, next at +0x18,
 * the GameComponent at +8) whose point (its combat shape's, or its entity's position) is outside
 * gets SpawnComponent::Cull(true). The arm64 code's float operations in its order (no contraction:
 * -ffp-contract=off) and its compares as fcmp/fccmp flags (flags_fcmp, cond_holds): a NaN goes the
 * way it went. The next component is read before the call, as there.
 * In the climb the loop is ~97% of UpdateState's instructions (the Vita3K profile): ~700 components
 * walked a fixed update, each a dozen dependent loads.
 * MINA_NO_RMCULL=1: the game's code. MINA_RMCULL_AB=1 (Vita3K-icount): by turns of 64 calls, the
 * instructions of RoomManager::Update both ways. MINA_VERIFY_RMCULL=1: each call's decisions made
 * here without the calls, then the game's code runs with SpawnComponent::Cull's calls from this
 * loop recorded (its native): the two lists compared (the components and their order).
 * MINA_VERIFY_RMCULL=2: also, every 4th call, a NaN or an infinity (+-NaN, +-inf by turns) put for
 * the call in one of the floats the loop reads (the camera's, the room's, a component's point),
 * the game's Cull calls then only recorded (not made: no entity culled for it), the float put back
 * after; the frame's culling waits for the next call. */
#include "runtime.h"
#include "thraudit.h"

#include <stdlib.h>
#include <string.h>

#define GM_BEGIN uint8_t *const gm_ = g_mem
#define GP(a) ((void *)(gm_ + (uint32_t)(a)))
#define L64(a) rt_ld64(GP(a))
#define L32(a) rt_ld32(GP(a))
#define L8(a) (*(const uint8_t *)GP(a))
#define LF(a) ({ float f_; memcpy(&f_, GP(a), 4); f_; })

void f_ac288c(Ctx *c);          /* SpawnComponent::Cull(bool) */
void f_ac288c_orig(Ctx *c);

static int rmc_mode = -1;       /* 0 the game's, 1 native, 2 verify */
static int rmc_ab;
int g_rmc_turn;                 /* (MINA_RMCULL_AB: this call's way, read by RoomManager::Update's native) */
/* verify: the components culled, as decided here (dry) and as the game's code did */
#define RMC_MAX 512
static uint32_t rmc_dry[RMC_MAX], rmc_got[RMC_MAX];
static int rmc_ndry, rmc_ngot, rmc_rec;
static uint32_t rmc_checked, rmc_bad, rmc_culls, rmc_inj, rmc_injn;
static uint32_t rmc_inj_a, rmc_inj_old;     /* (the float put in, its value before) */
/* (verify 2) the floats the loop reads for its first region and up to 8 of its components */
static int rmc_cands(uint8_t *gm_, uint64_t R, uint32_t *a, int max)
{
    int n = 0;
    for (; R && !n; R = L64(R + 0x18)) {
        const uint64_t X9 = L64(L64(R + 8) + 0x3a0);
        const uint64_t X8 = L64(L64(L64(X9 + 0x108) + 0x50) + 0x16c0);
        if (!L8(X9 + 0xfd) || !X8 || !L64(X9 + 0x58))
            continue;
        static const uint16_t cam[] = { 0x134, 0x138, 0x1bc, 0x1c0 }, room[] = { 0xec, 0xf0, 0xf4 };
        for (int i = 0; i < 4; i++)
            a[n++] = (uint32_t)(X8 + cam[i]);
        for (int i = 0; i < 3; i++)
            a[n++] = (uint32_t)(X8 + 0x6aac + 4 * i);
        for (int i = 0; i < 3; i++)
            a[n++] = (uint32_t)(X9 + room[i]);
        int k = 0;
        for (uint64_t N = L64(X9 + 0x58); N && k < 8 && n + 8 <= max; N = L64(N + 0x18), k++) {
            const uint64_t X0 = L64(N + 8), Y = L64(X0 + 0x40);
            if (Y && L8(Y + 0xbc)) {
                const uint64_t Z = L64(Y + 0x30);
                for (int i = 0; i < 3; i++)
                    a[n++] = (uint32_t)(Z + 0x10 + 4 * i);
            } else {
                a[n++] = (uint32_t)(L64(X0 + 0x10) + 0xdc);
                a[n++] = (uint32_t)(L64(X0 + 0x10) + 0xe0);
            }
            if (Y && L8(Y + 0xba))
                for (int i = 0; i < 4; i++)
                    a[n++] = (uint32_t)(L64(Y + 0x30) + 0x1c + 4 * i);
        }
    }
    return n;
}

static inline uint32_t fccmp(uint32_t f, float a, float b, uint32_t nzcv, int cond)
{
    return cond_holds(f, cond) ? flags_fcmp(a, b) : nzcv;
}
enum { PL = 5, LE = 13, GT = 12 };

/* one call's work; dry: the decisions listed, no call made */
static void rm_cull(Ctx *c, uint8_t *gm_, uint64_t R, uint64_t sp, int dry)
{
    const float k = u2f(0x3f19999au), half = 0.5f;
    const float lo = u2f(0xff7fffffu), hi = u2f(0x7f7fffffu);
    for (; R; R = L64(R + 0x18)) {
        const uint64_t X9 = L64(L64(R + 8) + 0x3a0);
        const uint64_t X8 = L64(L64(L64(X9 + 0x108) + 0x50) + 0x16c0);
        if (!L8(X9 + 0xfd) || !X8)
            continue;
        uint64_t N = L64(X9 + 0x58);
        if (!N)
            continue;
        const uint64_t X10 = X8 + 0x6aac;
        const float r1 = LF(X9 + 0xf0), r0 = LF(X9 + 0xf4), r2 = LF(X9 + 0xec);
        float s3 = LF(X8 + 0x134) * half;
        float s4 = LF(X8 + 0x138) * half;
        const float s5a = LF(X8 + 0x1bc), s6a = LF(X8 + 0x1c0);
        float s7 = (s5a + s6a) * half;
        s4 = s4 + s7;
        const float v3a = s3 + k, v3b = s4 + k;             /* fadd.2s with {0.6, 0.6} */
        float s5 = (s5a - s6a) * half;
        const float p1 = LF(X10 + 4), p2 = LF(X10 + 8), p0 = LF(X10);
        s5 = p1 + s5;
        const float s12 = p0 - v3a, s13 = p0 + v3a, s14 = s5 + v3b, s15 = s5 - v3b;
        const float m30 = p0 - r2, m28 = p2 - r0;           /* (sp+0x30, sp+0x28) */
        const float s10 = p0 + r2, s11 = s5 + r1, s9 = p2 + r0, s8 = s5 - r1;
        while (N) {
            const uint64_t X0 = L64(N + 8);
            const uint64_t Y = L64(X0 + 0x40);
            float q2, q1, q0;
            if (Y && L8(Y + 0xbc)) {
                const uint64_t X11 = L64(Y + 0x30);
                q2 = LF(X11 + 0x10);
                q1 = LF(X11 + 0x14);
                q0 = LF(X11 + 0x18);
            } else {
                const uint64_t X10n = L64(X0 + 0x10);
                q2 = LF(X10n + 0xdc);
                q1 = LF(X10n + 0xe0);
                q0 = 0.0f;
            }
            N = L64(N + 0x18);
            const uint32_t w9 = L32(X0 + 0x70);
            int cull = 0;
            if (w9 == 5) {
                uint32_t f = flags_fcmp(q2, s12);
                f = fccmp(f, q1, s15, 8, PL);
                f = fccmp(f, q0, -1.0f, 8, PL);
                f = fccmp(f, q2, s13, 0, PL);
                f = fccmp(f, q1, s14, 0, LE);
                f = fccmp(f, q0, 1.0f, 0, LE);
                if (!cond_holds(f, LE))
                    cull = 1;
            } else if ((int32_t)w9 < 4)
                continue;
            if (!cull) {                                     /* 0x100a6bb38 */
                if (!Y) {                                    /* 0x100a6bba4 */
                    uint32_t f = flags_fcmp(q2, m30);
                    f = fccmp(f, q1, s8, 8, PL);
                    f = fccmp(f, q0, m28, 8, PL);
                    f = fccmp(f, q2, s10, 0, PL);
                    f = fccmp(f, q1, s11, 0, LE);
                    f = fccmp(f, q0, s9, 0, LE);
                    cull = cond_holds(f, GT);
                } else if (L8(Y + 0xba)) {                   /* 0x100a6bb3c */
                    const uint64_t Z = L64(Y + 0x30);
                    const float a = LF(Z + 0x1c), b = LF(Z + 0x20);
                    float t2 = a + q2;
                    t2 = t2 + b;
                    const float e3 = LF(Z + 0x24), e4 = LF(Z + 0x28);
                    const float t4 = t2 - e3;
                    const float t5 = q0 + lo;
                    t2 = t2 + e3;
                    const float t0 = q0 + hi;
                    uint32_t f = flags_fcmp(m30, t2);
                    f = fccmp(f, t4, s10, 0, LE);
                    const float t3 = q1 - e4, t1 = q1 + e4;
                    f = fccmp(f, s8, t1, 0, LE);
                    f = fccmp(f, t3, s11, 0, LE);
                    f = fccmp(f, m28, t0, 0, LE);
                    f = fccmp(f, t5, s9, 0, LE);
                    cull = cond_holds(f, GT);
                } else {                                     /* 0x100a6bbcc */
                    uint32_t f = flags_fcmp(q2, m30);
                    f = fccmp(f, q1, s8, 8, PL);
                    f = fccmp(f, q0, m28, 8, PL);
                    f = fccmp(f, q2, s10, 0, PL);
                    f = fccmp(f, q1, s11, 0, LE);
                    f = fccmp(f, q0, s9, 0, LE);
                    if (!cond_holds(f, LE)) {
                        if (L8(Y + 0xbc))
                            cull = 1;
                        else {                               /* 0x100a6bbf8 */
                            const uint64_t Z = L64(Y + 0x30);
                            const float z0 = LF(Z + 0x18), z1 = LF(Z + 0x10), z2 = LF(Z + 0x14);
                            f = flags_fcmp(z1, m30);
                            f = fccmp(f, z2, s8, 8, PL);
                            f = fccmp(f, z0, m28, 8, PL);
                            f = fccmp(f, z1, s10, 0, PL);
                            f = fccmp(f, z2, s11, 0, LE);
                            f = fccmp(f, z0, s9, 0, LE);
                            cull = cond_holds(f, GT);
                        }
                    }
                }
            }
            if (!cull)
                continue;
            if (dry) {
                if (rmc_ndry < RMC_MAX)
                    rmc_dry[rmc_ndry] = (uint32_t)X0;
                rmc_ndry++;
                continue;
            }
            rmc_culls++;
            c->x[0] = X0;
            c->x[1] = 1;
            c->sp = sp;
            f_ac288c(c);
        }
    }
}

/* SpawnComponent::Cull(bool): recorded while the game's loop runs (verify) */
void nat__ZN14SpawnComponent4CullEb(Ctx *c)
{
    THR_AUDIT(c);
    if (__builtin_expect(rmc_rec, 0)) {
        if (rmc_ngot < RMC_MAX)
            rmc_got[rmc_ngot] = (uint32_t)c->x[0];
        rmc_ngot++;
        if (rmc_rec == 2)       /* (a float put in: recorded only) */
            return;
    }
    f_ac288c_orig(c);
}

int rm_cull_hook(Ctx *c, uint64_t R, uint64_t sp)
{
    GM_BEGIN;
    if (__builtin_expect(rmc_mode < 0, 0)) {
        const char *v = getenv("MINA_VERIFY_RMCULL");
        rmc_mode = getenv("MINA_NO_RMCULL") ? 0 : v ? (atoi(v) == 2 ? 3 : 2) : 1;
        rmc_ab = getenv("MINA_RMCULL_AB") && v3k_icount_on();
        rt_log("[rmcull] RoomManager::UpdateState's culling: %s%s\n",
               rmc_mode == 0 ? "the game's (MINA_NO_RMCULL)" : rmc_mode == 3 ? "checked, NaNs put in (MINA_VERIFY_RMCULL=2)"
               : rmc_mode == 2 ? "checked (MINA_VERIFY_RMCULL)" : "native",
               rmc_ab ? ", by turns (MINA_RMCULL_AB)" : "");
    }
    if (rmc_mode == 0 || (rmc_ab && g_rmc_turn))
        return 0;
    if (rmc_mode == 1) {
        rm_cull(c, gm_, R, sp, 0);
        return 1;
    }
    /* verify: the decisions here, then the game's code with its calls recorded (rm_cull_done) */
    rmc_ndry = rmc_ngot = 0;
    int inj = 0;
    if (rmc_mode == 3 && (rmc_checked & 3) == 3) {
        uint32_t a[48];
        const int n = rmc_cands(gm_, R, a, 48);
        if (n) {
            static const uint32_t val[4] = { 0x7fc00000u, 0xffc00001u, 0x7f800000u, 0xff800000u };
            rmc_inj_a = a[rmc_injn % (uint32_t)n];
            rmc_inj_old = rt_ld32(GP(rmc_inj_a));
            rt_st32(GP(rmc_inj_a), val[rmc_injn / (uint32_t)n & 3]);
            rmc_injn++;
            inj = 1;
        }
    }
    rm_cull(c, gm_, R, sp, 1);
    rmc_rec = inj ? 2 : 1;
    return 0;
}
/* (verify) after RoomManager::Update: the game's calls against the decisions */
void rm_cull_done(void)
{
    if (!rmc_rec)
        return;
    if (rmc_rec == 2) {
        uint8_t *const gm_ = g_mem;
        rt_st32(GP(rmc_inj_a), rmc_inj_old);
        rmc_inj++;
    } else
        rmc_culls += (uint32_t)rmc_ngot;
    rmc_rec = 0;
    int bad = rmc_ndry != rmc_ngot;
    for (int i = 0; !bad && i < rmc_ndry && i < RMC_MAX; i++)
        bad = rmc_dry[i] != rmc_got[i];
    rmc_checked++;
    if (bad && rmc_bad++ < 10)
        rt_log("[verify] RoomManager culling differs: %d decided here, the game culled %d\n", rmc_ndry, rmc_ngot);
    if ((rmc_checked & 0x1ff) == 0)
        rt_log("[verify] RoomManager culling: %u calls checked, %u differ (%u components culled; %u with a NaN or an "
               "infinity put in)\n", rmc_checked, rmc_bad, rmc_culls, rmc_inj);
}

/* RoomManager::Update (the update queue's callback): MINA_RMCULL_AB's turns and counts, the
 * verify's comparison after it */
void f_a711fc_orig(Ctx *c);
void nat__ZN11RoomManager6UpdateEP20ycUpdateQueueContext(Ctx *c)
{
    THR_AUDIT(c);
    if (__builtin_expect(rmc_ab > 0, 0)) {
        static uint64_t ic[2], n[2];
        static uint32_t calls;
        g_rmc_turn = (int)(calls++ >> 6 & 1);
        const uint64_t a = v3k_icount();
        f_a711fc_orig(c);
        ic[g_rmc_turn] += v3k_icount() - a;
        n[g_rmc_turn]++;
        if ((calls & 0x3ff) == 0)
            rt_log("[rmcullab] instructions per RoomManager::Update: native culling %.0f (%llu), the game's %.0f (%llu)\n",
                   n[0] ? (double)ic[0] / n[0] : 0.0, (unsigned long long)n[0], n[1] ? (double)ic[1] / n[1] : 0.0,
                   (unsigned long long)n[1]);
        rm_cull_done();
        return;
    }
    f_a711fc_orig(c);
    rm_cull_done();
}
