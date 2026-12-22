/* The cutter anims' per-frame path in native C.
 *
 * ycCutterAnimFrame::InitVerts (0x1000d22f0): a frame's quads (4 vertices of 20 bytes each: x, y,
 * 0, u, v) from its pieces, once (flag 2 of +0x40 set at the end; set: nothing to do). Called by
 * UpdateRenderFrame (twice, the second always finds the flag) and by the code that inlined it
 * (ShadowComponent::Update). The float operations of the arm64 code in its order (fp-contract
 * off for the runtime): x and y times 0.1 / -0.1, the texture coordinates (piece + or - 0.0015)
 * times 1 / the texture's size.
 *
 * ycCutterAnimComponent::UpdateRenderFrame when the frame shown changes (anim_render_change,
 * called by the native in game.c with the frame checked in range and its texture set up, flag 4):
 * the frame and its index stored, InitVerts, the frame's vertex start and count, the frame's
 * texture, then UpdateBounds (the native).
 *
 * MINA_VERIFY_INITVERTS=1: each InitVerts with work to do done by both from the same memory (the
 * frame and its vertices), compared byte for byte. MINA_VERIFY_URF=1: each frame change done by
 * both (the component, the frame, its vertices, the 4 boxes). MINA_NO_NATIVES=AnimRender: the
 * game's code for both. MINA_ANIM_AB=1: the game's code and these by turns (one profile). */
#include "runtime.h"
#include "thraudit.h"

#include <stdlib.h>
#include <string.h>

#define GM_BEGIN uint8_t *const gm_ = g_mem
#define GP(a) ((void *)(gm_ + (uint32_t)(a)))
#define lp(a) ((uint64_t)rt_ld32(GP(a)))
#define ldf(a) ({ float f_; memcpy(&f_, GP(a), 4); f_; })
#define stf(a, v) do { float f_ = (v); memcpy(GP(a), &f_, 4); } while (0)

int rt_native_off(const char *name);
void f_d22f0_orig(Ctx *c);       /* ycCutterAnimFrame::InitVerts */
void f_d3d2c_orig(Ctx *c);       /* ycCutterAnimComponent::UpdateRenderFrame */
void nat__ZN21ycCutterAnimComponent12UpdateBoundsEv(Ctx *c);

static int anim_off = -1;
static int g_iv_orig;         /* InitVerts runs the game's code (a check of UpdateRenderFrame) */
static int anim_ab;           /* MINA_ANIM_AB=1: the game's code and these by turns of 4096 calls */
static uint32_t anim_turn;
static inline int off(void)
{
    if (__builtin_expect(anim_off < 0, 0)) {
        anim_ab = getenv("MINA_ANIM_AB") != NULL;
        anim_off = rt_native_off("AnimRender");
    }
    return anim_off || (anim_ab && (++anim_turn & 4096));
}

/* the frame F's quads (flag 2 clear) */
static void init_verts(uint8_t *gm_, uint32_t F)
{
    const uint32_t fl = rt_ld32(GP(F + 0x40));
    const uint32_t P = (uint32_t)lp(F + 0x48);          /* the pieces */
    const uint32_t tex = (uint32_t)lp(lp(F + 0x8) + 0x50) + 32u * rt_ld32(GP(P));
    const uint32_t tw = rt_ld32(GP(tex)), th = rt_ld32(GP(tex + 4));
    rt_st32(GP(F + 0x2c), rt_ld32(GP(P + 0x1c)) & ~3u);
    uint32_t w8 = rt_ld32(GP(F + 0x28));
    if (!(rt_ld64(GP(P + 0x18)) >> 34)) {
        rt_st32(GP(F + 0x40), fl | 2);
        return;
    }
    const float iu = 1.0f / (float)tw, iv = 1.0f / (float)th;
    const float k01 = u2f(0x3dcccccdu), km01 = u2f(0xbdcccccdu), ke = u2f(0x3ac49ba6u), kme = u2f(0xbac49ba6u);
    uint32_t p = P;
    for (uint64_t i = 0;;) {
        const uint32_t r = (uint32_t)lp(p + 0x20) + 24u * (uint32_t)i;
        const float a = ldf(r + 8), b = ldf(r + 0xc), cu = ldf(r + 0x10), cv = ldf(r + 0x14);
        const float xi = (float)(int32_t)rt_ld32(GP(r)), yi = (float)(int32_t)rt_ld32(GP(r + 4));
        const float x0 = a * k01, y0 = b * km01;
        const float u0 = iu * (cu + ke), v0 = iv * (cv + ke);
        const float x1 = (a + xi) * k01, y1 = (b + yi) * km01;
        const float u1 = iu * ((cu + xi) + kme), v1 = iv * ((cv + yi) + kme);
        const float q[4][4] = { { x0, y0, u0, v0 }, { x1, y0, u1, v0 }, { x0, y1, u0, v1 }, { x1, y1, u1, v1 } };
        for (int k = 0; k < 4; k++) {
            const uint32_t v = (uint32_t)lp(F + 0x50) + 20u * (w8 + (uint32_t)k);
            stf(v, q[k][0]);
            stf(v + 4, q[k][1]);
            rt_st32(GP(v + 8), 0);
            stf(v + 0xc, q[k][2]);
            stf(v + 0x10, q[k][3]);
        }
        w8 += 4;
        i++;
        p = (uint32_t)lp(F + 0x48);
        if (!(i < (rt_ld64(GP(p + 0x18)) >> 34)))
            break;
    }
    rt_st32(GP(F + 0x40), rt_ld32(GP(F + 0x40)) | 2);
}

/* ---- the check: regions saved, the native run, its bytes kept, the regions put back, the
 * game's code run, compared ---- */
typedef struct Reg {
    uint32_t a, n;
} Reg;
enum { SNAP_MAX = 0x4000 };
typedef struct Snap {
    int nr;
    Reg r[12];
    uint32_t used;
    uint8_t b[SNAP_MAX];
} Snap;
static int snap_add(Snap *s, uint32_t a, uint32_t n)
{
    if (s->nr == 12 || s->used + n > SNAP_MAX || !guest_ptr_ok(a) || !guest_ptr_ok(a + n - 1))
        return 0;
    s->r[s->nr++] = (Reg){ a, n };
    s->used += n;
    return 1;
}
static void snap_take(uint8_t *gm_, Snap *s)
{
    uint32_t o = 0;
    for (int i = 0; i < s->nr; i++) {
        memcpy(s->b + o, GP(s->r[i].a), s->r[i].n);
        o += s->r[i].n;
    }
}
static void snap_put(uint8_t *gm_, const Snap *s)
{
    uint32_t o = 0;
    for (int i = 0; i < s->nr; i++) {
        memcpy(GP(s->r[i].a), s->b + o, s->r[i].n);
        o += s->r[i].n;
    }
}
/* first differing byte (region, offset) or -1 */
static int snap_diff(uint8_t *gm_, const Snap *s, uint32_t *at)
{
    uint32_t o = 0;
    for (int i = 0; i < s->nr; i++) {
        const uint8_t *g = GP(s->r[i].a), *m = s->b + o;
        if (memcmp(g, m, s->r[i].n)) {
            uint32_t k = 0;
            while (g[k] == m[k])
                k++;
            *at = s->r[i].a + k;
            return i;
        }
        o += s->r[i].n;
    }
    return -1;
}
/* the frame's vertices InitVerts writes (0 if its flag says it writes none) */
static int add_verts(uint8_t *gm_, Snap *s, uint32_t F)
{
    if (rt_ld32(GP(F + 0x40)) & 2)
        return 1;
    const uint32_t P = (uint32_t)lp(F + 0x48);
    const uint64_t n = rt_ld64(GP(P + 0x18)) >> 34;
    if (!n)
        return 1;
    return snap_add(s, (uint32_t)lp(F + 0x50) + 20u * rt_ld32(GP(F + 0x28)), (uint32_t)(80 * n));
}
/* what UpdateRenderFrame writes (only that: the worker of PostUpdate's split may be changing other
 * fields of the object meanwhile, e.g. +0x1e0 for the duration of a transform): the component's
 * frame, texture and vertex fields, the frame (InitVerts: +0x2c, +0x40), its vertices, the boxes */
static int add_urf(uint8_t *gm_, Snap *s, uint32_t O, uint32_t F)
{
    int ok = snap_add(s, O + 0x48, 8) && snap_add(s, O + 0x110, 0x18) && snap_add(s, O + 0x1bc, 8) &&
             snap_add(s, F, 0x58) && add_verts(gm_, s, F);
    for (int k = 0; ok && k < 4; k++) {
        const uint32_t b = (uint32_t)lp(O + 0x80 + 8 * k);
        if (!b)
            break;
        ok = snap_add(s, b, 24);
    }
    return ok;
}

void nat__ZN17ycCutterAnimFrame9InitVertsEv(Ctx *c)
{
    THR_AUDIT(c);
    GM_BEGIN;
    const uint32_t F = (uint32_t)c->x[0];
    if (rt_ld32(GP(F + 0x40)) & 2)
        return;
    static int verify = -1;
    if (verify < 0)
        verify = getenv("MINA_VERIFY_INITVERTS") != NULL;
    if (off() || g_iv_orig) {
        f_d22f0_orig(c);
        return;
    }
    if (!verify) {
        init_verts(gm_, F);
        return;
    }
    /* (each guest thread its own, on the heap: par_run's worker runs this too; thr_slot, as
     * __thread is one copy on the Vita) */
    static Snap *snapss_[THR_SLOTS];
    Snap **const snapsp_ = &snapss_[thr_slot(c)];
    if (!*snapsp_)
        *snapsp_ = malloc(2 * sizeof(Snap));
    Snap *const snaps_ = *snapsp_;
#define before (snaps_[0])
#define mine (snaps_[1])
    static uint32_t checked, bad, skipped;
    before.nr = 0;
    before.used = 0;
    if (!snap_add(&before, F, 0x58) || !add_verts(gm_, &before, F)) {
        skipped++;
        f_d22f0_orig(c);
        return;
    }
    snap_take(gm_, &before);
    const Ctx save = *c;
    init_verts(gm_, F);
    mine = before;
    snap_take(gm_, &mine);
    snap_put(gm_, &before);
    *c = save;
    f_d22f0_orig(c);
    checked++;
    uint32_t at;
    const int d = snap_diff(gm_, &mine, &at);
    if (d >= 0 && bad++ < 10)
        rt_log("[verify] InitVerts differs: frame %#x, region %d, byte %#x (the game's %02x)\n", F, d, at,
               *(uint8_t *)GP(at));
    if ((checked & 0xff) == 0)
        rt_log("[verify] InitVerts: %u checked, %u differ, %u not checked\n", checked, bad, skipped);
}
#undef before
#undef mine

/* UpdateRenderFrame's change: O the component, F its frame (index f), texture set up */
static void render_change(Ctx *c, uint8_t *gm_, uint32_t O, uint64_t F64, uint32_t f)
{
    const uint32_t F = (uint32_t)F64;
    const uint64_t tex = rt_ld64(GP(F + 0x10));
    rt_st64(GP(O + 0x48), F64);
    rt_st32(GP(O + 0x1bc), f);
    rt_st32(GP(O + 0x1c0), rt_ld32(GP(O + 0x158)));
    rt_st64(GP(O + 0x118), rt_ld64(GP(lp(O + 0x40) + 0x20)));
    if (!(rt_ld32(GP(F + 0x40)) & 2))
        init_verts(gm_, F);
    rt_st32(GP(O + 0x120), rt_ld32(GP(F + 0x28)));
    rt_st32(GP(O + 0x124), rt_ld32(GP(F + 0x2c)));
    rt_st64(GP(O + 0x110), tex);
    c->x[0] = O;
    nat__ZN21ycCutterAnimComponent12UpdateBoundsEv(c);
}

/* 1: done (c->x[0] = O); 0: the caller runs the game's code */
int anim_render_change(Ctx *c, uint32_t O, uint32_t f)
{
    GM_BEGIN;
    if (off())
        return 0;
    /* the frame as the game's code has it: the frames' 64-bit pointer + 0x58 x the index sign-extended */
    const uint64_t F64 = rt_ld64(GP(lp(O + 0x40) + 0x28)) + 0x58 * (uint64_t)(int64_t)(int32_t)f;
    const uint32_t F = (uint32_t)F64;
    static int verify = -1;
    if (verify < 0)
        verify = getenv("MINA_VERIFY_URF") != NULL;
    if (!verify) {
        render_change(c, gm_, O, F64, f);
        c->x[0] = O;
        return 1;
    }
    /* (each guest thread its own, on the heap: par_run's worker runs this too; thr_slot, as
     * __thread is one copy on the Vita) */
    static Snap *snapss_[THR_SLOTS];
    Snap **const snapsp_ = &snapss_[thr_slot(c)];
    if (!*snapsp_)
        *snapsp_ = malloc(2 * sizeof(Snap));
    Snap *const snaps_ = *snapsp_;
#define before (snaps_[0])
#define mine (snaps_[1])
    static uint32_t checked, bad, skipped;
    before.nr = 0;
    before.used = 0;
    if (!add_urf(gm_, &before, O, F)) {
        skipped++;
        return 0;
    }
    snap_take(gm_, &before);
    const Ctx save = *c;
    render_change(c, gm_, O, F64, f);
    mine = before;
    snap_take(gm_, &mine);
    snap_put(gm_, &before);
    *c = save;
    c->x[0] = O;
    g_iv_orig = 1;            /* the game's InitVerts inside the game's UpdateRenderFrame */
    f_d3d2c_orig(c);
    g_iv_orig = 0;
    checked++;
    uint32_t at;
    const int d = snap_diff(gm_, &mine, &at);
    if (d >= 0 && bad++ < 10)
        rt_log("[verify] UpdateRenderFrame (frame change) differs: component %#x, frame %#x, region %d, byte %#x\n", O,
               F, d, at);
    if ((checked & 0xff) == 0)
        rt_log("[verify] UpdateRenderFrame frame changes: %u checked, %u differ, %u not checked\n", checked, bad,
               skipped);
    c->x[0] = O;
    return 1;
}
#undef before
#undef mine

/* the tower's UpdateRenderFrames on two cores (game.c, tfp_*): these natives on, no A/B by turns */
int anim_par_ok(void)
{
    if (anim_off < 0) {
        anim_ab = getenv("MINA_ANIM_AB") != NULL;
        anim_off = rt_native_off("AnimRender");
    }
    return !anim_off && !anim_ab;
}
/* render_change on either thread (its frame's quads made already: no InitVerts), not verified */
void anim_render_change_par(Ctx *c, uint32_t O, uint64_t F64, uint32_t f)
{
    GM_BEGIN;
    render_change(c, gm_, O, F64, f);
    c->x[0] = O;
}

/* MINA_VERIFY_URF=1, the native's "same frame" return (it writes nothing): the game's code run on
 * the same component, what it would write (add_urf) compared with before */
int anim_verify_urf(void)
{
    static int v = -1;
    if (v < 0)
        if (v < 0) {
        const char *s = getenv("MINA_VERIFY_URF");
        v = s ? (atoi(s) > 1 ? atoi(s) : 1) : 0;
    }
    return v;
}
extern volatile int g_par_active;
static void urf_orig(Ctx *c, uint32_t O)
{
    const Ctx save = *c;
    c->x[0] = O;
    g_iv_orig = 1;
    f_d3d2c_orig(c);
    g_iv_orig = 0;
    *c = save;        /* (a void function: x0 is what InitTexture left, the frame; not compared) */
}
/* MINA_VERIFY_URF=2: the component's first 0x200 bytes, the frame and the boxes compared (all of
 * them, not only what UpdateRenderFrame writes); a byte that differs: the game's code run again
 * from the same state (before), alone: the same change again is the game's code's, none is a write
 * by someone else during the first run; the change seen kept */
void anim_verify_same(Ctx *c, uint32_t O, uint32_t F)
{
    GM_BEGIN;
    /* (each guest thread its own, on the heap: par_run's worker runs this too; thr_slot, as
     * __thread is one copy on the Vita) */
    static Snap *snapss_[THR_SLOTS];
    Snap **const snapsp_ = &snapss_[thr_slot(c)];
    if (!*snapsp_)
        *snapsp_ = malloc(2 * sizeof(Snap));
    Snap *const snaps_ = *snapsp_;
#define before (snaps_[0])
#define after (snaps_[1])
    static uint32_t checked, bad, skipped, in_par, again, not_again;
    const int wide = anim_verify_urf() == 2;
    before.nr = 0;
    before.used = 0;
    int ok;
    if (wide) {
        ok = snap_add(&before, O, 0x200) && snap_add(&before, F, 0x58);
        for (int k = 0; ok && k < 4; k++) {
            const uint32_t b = (uint32_t)lp(O + 0x80 + 8 * k);
            if (!b)
                break;
            ok = snap_add(&before, b, 24);
        }
    } else {
        ok = add_urf(gm_, &before, O, F);
    }
    if (!ok) {
        skipped++;
        return;
    }
    const int par = g_par_active;
    in_par += par != 0;
    snap_take(gm_, &before);
    urf_orig(c, O);
    checked++;
    uint32_t at = 0;
    const int d = snap_diff(gm_, &before, &at);
    if (d >= 0) {
        bad++;
        after = before;
        snap_take(gm_, &after);
        uint32_t o = 0;
        for (int i = 0; i < d; i++)
            o += before.r[i].n;
        const uint32_t k = o + (at - before.r[d].a) - ((at - before.r[d].a) & 3);
        const uint32_t w0 = rt_ld32(before.b + k), w1 = rt_ld32(after.b + k);
        snap_put(gm_, &before);
        urf_orig(c, O);
        uint32_t at2 = 0;
        const int d2 = snap_diff(gm_, &before, &at2);
        if (d2 >= 0)
            again++;
        else
            not_again++;
        if (bad <= 20)
            rt_log("[verify] UpdateRenderFrame (same frame) differs: component %#x (+%#x), region %d, byte %#x, word "
                   "%08x -> %08x; worker running: %d; the game's code again from before: %s\n",
                   O, at - O, d, at, w0, w1, par, d2 >= 0 ? "the same change (the game's code)" : "no change");
        snap_put(gm_, &after);
    }
    if ((checked & 0xfff) == 0 || (d >= 0 && bad <= 20))
        rt_log("[verify] UpdateRenderFrame same frame%s: %u checked, %u differ (%u again from before, %u not), "
               "%u not checked, %u while the worker runs\n",
               wide ? " (wide)" : "", checked, bad, again, not_again, skipped, in_par);
}
#undef before
#undef after
