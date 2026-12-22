/* ycPaletteComponent::Set(ycPaletteTexture*) (0x1001b2358): a call's own part skipped when it is
 * known to change nothing; the children's calls made as the game makes them.
 *
 * Set(X) on a component N: its texture T (N+0x88) made X (copy 1), its render texture (N+0x90) made
 * T (copy 2), Update(0), then Set(X) on each child (the list at N+0x1e8, next at +0x18, the
 * component at +8, skipped when its +0x1c0 has bit 2). SetNormal(tex) (0x1001b2ad4), as in
 * Player::UpdatePal each fixed update, runs SetNormal() (Set on its own normal, then SetNormal() on
 * each child) and then SetNormal(tex) on each child: a node at depth k gets Set k + 1 times or more,
 * the same textures over and over (7 nodes, ~22 Set a fixed update for the player).
 *
 * A copy (dst, src) of the game's code (the copy inlined in Set, and Update's) is:
 *  - src backed by a resource (its pointer +0 set and +0x3e): dst+0x3e = 1; when dst+0x3c, it is
 *    cleared with +0x3d and dst taken off the render update queue; when dst's resource is not
 *    src's: a reference taken, dst's released, dst+0x38 counted up. Nothing at all when dst+0x3e is
 *    1, dst+0x3c 0 and the resources the same.
 *  - else ycPaletteTexture::Write(dst, src): WriteSetup (when dst+0x3c is 0: set, dst put on the
 *    queue; dst+0x3d = 1; when dst+0x3e: dst's colors made its own (a copy), +0x3e 0; dst+0x3f = 0),
 *    the count (+0x28) stored, each color (+0x18) that differs written (its dirty byte, +0x20, set,
 *    dst queued when +0x3c is 0, +0x3d = 1), then, +0x3f being 0: when +0x3d and dst+0x30 >= 0 and
 *    the palette table (0x60210c0) is set, +0x3d = 0 and each dirty color's index (+0x10) made again
 *    (ycPaletteTexture::GetIndex) and its dirty byte cleared; +0x3f = 1. Nothing at all when
 *    dst+0x3c is set, dst+0x3e 0, dst+0x3f 1, the counts the same, the colors the same and, that last
 *    step taken, dst+0x3d 0 and no dirty byte (with an index array and a count), else dst+0x3d 1.
 * Update(0) (0x1001b156c) returns at once when N+0xd0 or N+0xd1 is 0.
 * When both copies are nothing and Update returns at once, the call's own part writes nothing and
 * calls nothing: skipped (its stack frame aside). Anything else: the game's code (its children's
 * calls come back here).
 * Not skipped (not provably nothing): a repeated Set whose Update(0) runs (N+0xd0 and +0xd1: a
 * palette anim playing): the copy back from the render texture takes T off the render update queue
 * (it was put on by the anim's writes) and the anim's writes put it on again, and Add appends a new
 * item to the queue's paged list (the removed one stays): the queue's memory grows with each
 * repetition. In the climb (Player::UpdatePal, a -DMINA_PROFILE=ON build's call profile): 22 Set and
 * 22 Update(0) a call, ~124 k instructions, of them ~73 k in Update(0) (its anims, GetIndex) and
 * ~56 k in PhysicsManager::Overlap; the own parts skipped here are ~43% of the Sets, the cheap ones:
 * a call of Set from outside ~4180 -> ~3880 instructions.
 * On by default; MINA_NO_PALSET=1: the game's code. MINA_VERIFY_PALSET=1: each own part skipped is run by the game's
 * code too (the component's children list cut for it, put back after) and all it could have
 * changed compared byte for byte before and after: the component from +0x48 to +0x1f0 (its normal
 * texture, T's pointer, the render texture, the update flags, the anims' vector), T's 0x40 bytes,
 * the two textures' color, index and dirty arrays, the reference counts of the resources of X, T
 * and the render texture. MINA_PALSET_STATS=1: the calls, the own parts skipped, and (Vita3K-icount)
 * the instructions of the calls made from outside (children included) by turns of 256 such calls
 * on and off. */
#include "runtime.h"
#include "thraudit.h"

#include <stdlib.h>
#include <string.h>

#define GM_BEGIN uint8_t *const gm_ = g_mem
#define GP(a) ((void *)(gm_ + (uint32_t)(a)))
#define L64(a) rt_ld64(GP(a))
#define L32(a) rt_ld32(GP(a))
#define L8(a) (*(const uint8_t *)GP(a))

void f_1b2358(Ctx *c);
void f_1b2358_orig(Ctx *c);
int rt_native_off(const char *name);
uint64_t v3k_icount(void);

enum { PS_MAXN = 4096 };

/* the copy (dst, src) writes nothing and calls nothing */
static int copy_nothing(uint8_t *gm_, uint64_t dst, uint64_t src)
{
    const uint64_t sres = L64(src);
    if (sres && L8(src + 0x3e))
        return L8(dst + 0x3e) == 1 && L8(dst + 0x3c) == 0 && L64(dst) == sres;
    if (!L8(dst + 0x3c) || L8(dst + 0x3e) || L8(dst + 0x3f) != 1)
        return 0;
    const uint32_t n = L32(src + 0x28);
    if (L32(dst + 0x28) != n || n > PS_MAXN)
        return 0;
    if (n && memcmp(GP(L64(dst + 0x18)), GP(L64(src + 0x18)), 4u * n))
        return 0;
    const int last = (int32_t)L32(dst + 0x30) >= 0 && L64(0x60210c0) != 0;
    if (!last)
        return L8(dst + 0x3d) == 1;
    if (L8(dst + 0x3d))
        return 0;
    if (L64(dst + 0x10) && n) {
        const uint8_t *d = GP(L64(dst + 0x20));
        for (uint32_t i = 0; i < n; i++)
            if (d[i])
                return 0;
    }
    return 1;
}

static int own_nothing(uint8_t *gm_, uint64_t N, uint64_t X)
{
    const uint64_t T = L64(N + 0x88);
    return (!L8(N + 0xd0) || !L8(N + 0xd1)) && copy_nothing(gm_, T, X) && copy_nothing(gm_, N + 0x90, T);
}

static int ps_mode = -1;        /* 0 the game's, 1 on, 2 verify */
static int ps_stats;
static uint32_t ps_calls, ps_skips, ps_checked, ps_bad;
static uint64_t ps_ins[2], ps_n[2];
static uint32_t ps_turn;
static __thread int ps_depth;

/* (verify) the memory the own part could change */
typedef struct { uint64_t at; uint32_t n; } Rgn;
static int ps_regions(uint8_t *gm_, uint64_t N, uint64_t X, Rgn *r)
{
    int k = 0;
    const uint64_t T = L64(N + 0x88);
    r[k++] = (Rgn){ N + 0x48, 0x1f0 - 0x48 };
    r[k++] = (Rgn){ T, 0x40 };
    const uint64_t tex[2] = { T, N + 0x90 };
    for (int i = 0; i < 2; i++) {
        const uint32_t n = L32(tex[i] + 0x28);
        if (L64(tex[i] + 0x18))
            r[k++] = (Rgn){ L64(tex[i] + 0x18), 4 * n };
        if (L64(tex[i] + 0x10))
            r[k++] = (Rgn){ L64(tex[i] + 0x10), n };
        if (L64(tex[i] + 0x20))
            r[k++] = (Rgn){ L64(tex[i] + 0x20), n };
        if (L64(tex[i]))
            r[k++] = (Rgn){ L64(tex[i]) + 4, 4 };
    }
    if (L64(X))
        r[k++] = (Rgn){ L64(X) + 4, 4 };
    return k;
}

static void ps_verify(Ctx *c, uint64_t N, uint64_t X)
{
    GM_BEGIN;
    Rgn r[12];
    const int k = ps_regions(gm_, N, X, r);
    static uint8_t *buf;
    static uint32_t cap;
    uint32_t need = 0;
    for (int i = 0; i < k; i++)
        need += r[i].n;
    if (need > cap) {
        free(buf);
        cap = need * 2;
        buf = malloc(cap);
    }
    uint32_t o = 0;
    for (int i = 0; i < k; i++, o += r[i - 1].n)
        memcpy(buf + o, GP(r[i].at), r[i].n);
    /* the game's code for the own part: the children's list cut */
    const uint64_t kids = L64(N + 0x1e8);
    memset(GP(N + 0x1e8), 0, 8);
    const uint64_t sp = c->sp;
    c->x[0] = N;
    c->x[1] = X;
    f_1b2358_orig(c);
    c->sp = sp;
    memcpy(GP(N + 0x1e8), &kids, 8);
    int bad = 0;
    o = 0;
    for (int i = 0; i < k; i++) {
        if (memcmp(buf + o, GP(r[i].at), r[i].n)) {
            bad = 1;
            if (ps_bad < 20)
                rt_log("[verify] palette Set: own part skipped but the game's code changed region %d (%#llx, %u bytes) of "
                       "component %#llx, texture %#llx\n", i, (unsigned long long)r[i].at, r[i].n, (unsigned long long)N,
                       (unsigned long long)X);
        }
        o += r[i].n;
    }
    /* (the copy's own part ran: what it wrote stays, the game's) */
    ps_checked++;
    ps_bad += bad;
    if ((ps_checked & 0x3fff) == 0)
        rt_log("[verify] palette Set: %u own parts skipped checked, %u differ\n", ps_checked, ps_bad);
}

static void ps_report(void)
{
    rt_log("[palset] %u calls, %u own parts skipped", ps_calls, ps_skips);
    if (ps_n[0] && ps_n[1])
        rt_log("; calls from outside: on %.0f, off %.0f instructions each (%llu, %llu calls)\n", (double)ps_ins[1] / ps_n[1],
               (double)ps_ins[0] / ps_n[0], (unsigned long long)ps_n[1], (unsigned long long)ps_n[0]);
    else
        rt_log("\n");
}

static void ps_run(Ctx *c, int on)
{
    GM_BEGIN;
    const uint64_t N = c->x[0], X = c->x[1];
    ps_calls++;
    if (!on || !own_nothing(gm_, N, X)) {
        f_1b2358_orig(c);
        return;
    }
    ps_skips++;
    if (ps_mode == 2)
        ps_verify(c, N, X);
    const uint64_t sp = c->sp;
    for (uint64_t e = L64(N + 0x1e8); e; e = L64(e + 0x18)) {
        const uint64_t k = L64(e + 8);
        if (L8(k + 0x1c0) & 4)
            continue;
        c->x[0] = k;
        c->x[1] = X;
        f_1b2358(c);
        c->sp = sp;
    }
}

void nat__ZN18ycPaletteComponent3SetEP16ycPaletteTexture(Ctx *c)
{
    THR_AUDIT(c);
    if (__builtin_expect(ps_mode < 0, 0)) {
        ps_mode = rt_native_off("__ZN18ycPaletteComponent3SetEP16ycPaletteTexture") ? 0
                  : getenv("MINA_NO_PALSET")                                        ? 0
                  : getenv("MINA_VERIFY_PALSET")                                    ? 2
                                                                                    : 1;
        ps_stats = getenv("MINA_PALSET_STATS") != NULL;
        rt_log("[palset] ycPaletteComponent::Set's own parts that change nothing: %s\n",
               ps_mode == 2 ? "skipped, verified" : ps_mode ? "skipped" : "run (the game's code)");
    }
    if (!ps_stats) {
        ps_run(c, ps_mode != 0);
        return;
    }
    if (ps_depth) {
        ps_run(c, ps_mode != 0 && (ps_turn & 256));
        return;
    }
    const int on = ps_mode != 0 && (++ps_turn & 256);
    ps_depth++;
    const uint64_t t0 = v3k_icount();
    ps_run(c, on);
    ps_ins[on] += v3k_icount() - t0;
    ps_n[on]++;
    ps_depth--;
    if ((ps_turn & 8191) == 0)
        ps_report();
}

/* Player::UpdatePal (0x100a259dc): the game's code; in a -DMINA_PROFILE=ON build (the icount
 * Vita3K) with MINA_CP_PAL=1 (and MINA_CP=-1: the call profile on, no spawn type) each call is a
 * call profile window, on and off by turns. */
void f_a259dc_orig(Ctx *c);
void nat__ZN6Player9UpdatePalEv(Ctx *c)
{
    THR_AUDIT(c);
#if defined(MINA_PROFILE)
    int cp_window(Ctx *c, const char *what, void (*fn)(Ctx *));
    static int on = -1;
    if (on < 0)
        on = getenv("MINA_CP_PAL") != NULL;
    if (on && cp_window(c, "Player::UpdatePal", f_a259dc_orig))
        return;
#endif
    f_a259dc_orig(c);
}

/* HealthBar::Update(float) (0x1002c2004): the game's code; with MINA_CP_HB=1 in a -DMINA_PROFILE=ON
 * build (MINA_CP=-1) each call is a call profile window, as Player::UpdatePal's above. */
void f_2c2004_orig(Ctx *c);
void nat__ZN9HealthBar6UpdateEf(Ctx *c)
{
    THR_AUDIT(c);
#if defined(MINA_PROFILE)
    int cp_window(Ctx *c, const char *what, void (*fn)(Ctx *));
    static int on = -1;
    if (on < 0)
        on = getenv("MINA_CP_HB") != NULL;
    if (on && cp_window(c, "HealthBar::Update", f_2c2004_orig))
        return;
#endif
    f_2c2004_orig(c);
}
