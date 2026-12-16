/* ---- ycRenderPass::Render(ycRenderCmdList*, ycRenderDrawCall const*, view) ------------------------
 * Called by Game::Render for each render pass and each of its 5 views (135 call sites). With the
 * view's camera (RP+0x10+8v) and visible objects (count RP+0x1c8+8v): the render context on the
 * guest stack where the game's code has it (sp - 0x340: the pass, the camera, the list, the light
 * world RP+0x250, the view, the pass's flags, the camera's two matrices, the draw call template),
 * the view's viewport/scissor command (RP+0x38+0x18v) in the command list, the view constants
 * (flag 2: the matrices, the camera's position, 0x100 bytes) and the light constants (flag 4: the
 * ambient terms, grey when W+7, up to W+0x100b4 lights of positive intensity from the 512 at
 * W+0x60b0) from the list's constant blocks, then each visible object's Render (vtable +0x10).
 * The same operations as the game's code, in its order. MINA_NO_NATIVES=ycRenderPass runs it.
 *
 * MINA_VERIFY_RPRENDER=1: each call that needs no new block also runs the game's code with the
 * objects left out (one object whose Render is ycRenderPass::NullSort, a `return 0`) after the
 * native's writes were taken back, and compares the context, the command, the constants, the
 * list's and the block's headers byte for byte (and the global list pointer: the list, 0 after); the objects then
 * render from the game's context.
 * MINA_RP_STATS=1: per 600 calls, how many did each part, objects and lights looked at.
 * MINA_RP_AB=1: the game's code and this by turns of 4096 calls (both in one profile). */
#include "runtime.h"

#include <arm_neon.h>
#include <stdlib.h>
#include <string.h>

#define GM_BEGIN uint8_t *const gm_ = g_mem
#define GP(a) ((void *)(gm_ + (uint32_t)(a)))
#define lp(a) ((uint64_t)rt_ld32(GP(a)))

void f_1e1fd8_orig(Ctx *c);

enum {
    CUR_LIST = 0x6039f88,       /* the command list being filled (ycRenderPass::Render sets it) */
    CONST_ALLOC = 0x6039f60,    /* the allocator of the constant blocks */
    HDR_VIEWPORT1 = 0x1d4e3c0,  /* command headers: viewport (mode 1) / scissor, view constants */
    HDR_VIEWPORT = 0x1d4e3a8,
    HDR_VIEWCONST = 0x1d4e3c8,
    NULL_SORT = 0x11e0ae4,      /* ycRenderPass::NullSort: mov w0, #0; ret */
};

static inline uint64_t ld64(const uint8_t *gm_, uint64_t a) { return rt_ld64(GP(a)); }
static inline void st64(uint8_t *gm_, uint64_t a, uint64_t v) { rt_st64(GP(a), v); }
static inline void copy16(void *d, const void *s) { vst1q_u8(d, vld1q_u8(s)); }
static inline void copyn(void *d_, const void *s_, uint32_t n)       /* n a multiple of 16 */
{
    uint8_t *d = d_;
    const uint8_t *s = s_;
    for (uint32_t i = 0; i < n; i += 16)
        copy16(d + i, s + i);
}

/* the guest allocator (x0 its object, vtable +0) */
static uint64_t guest_alloc(Ctx *c, uint64_t alloc, uint64_t size, uint64_t align, uint64_t sp)
{
    GM_BEGIN;
    c->x[0] = alloc;
    c->x[1] = size;
    c->x[2] = align;
    c->x[3] = 0;
    c->x[4] = 0;
    c->x[5] = 0;
    c->sp = sp;
    static const GuestFunc *ic;
    RT_CALL_IC(c, lp(lp(alloc)), ic);
    return c->x[0];
}

/* size bytes of the command list L's current block (the next block, or a new one, when it is full):
 * the game's inlined ycRenderCmdList allocation */
static uint64_t cmd_alloc(Ctx *c, uint64_t L, uint64_t size, uint64_t sp)
{
    GM_BEGIN;
    uint64_t e, left = ld64(gm_, L + 0x28);
    if (left >= size) {
        e = ld64(gm_, L + 0x20);
        st64(gm_, L + 0x20, e + size);
    } else {
        uint64_t cur = ld64(gm_, L + 0x18), bsize = ld64(gm_, L + 0x30);
        e = cur ? ld64(gm_, cur + bsize - 8) : 0;
        if (!e) {
            e = guest_alloc(c, ld64(gm_, L + 8), bsize, 0x40, sp);
            bsize = ld64(gm_, L + 0x30);
            st64(gm_, e + bsize - 8, 0);
            cur = ld64(gm_, L + 0x18);
        }
        if (!cur) {
            st64(gm_, L + 0x10, e);
        } else {
            const uint64_t at = ld64(gm_, L + 0x20);
            st64(gm_, at, 0);
            st64(gm_, at + 8, e);
            st64(gm_, cur + bsize - 8, e);
        }
        st64(gm_, L + 0x18, e);
        st64(gm_, L + 0x20, e + size);
        left = ld64(gm_, L + 0x38);
    }
    st64(gm_, L + 0x28, left - size);
    return e;
}

/* size bytes of the current list's constant blocks (a new 512 KiB block when they do not fit);
 * *blk_out: the list's current block after it */
static uint64_t const_alloc(Ctx *c, uint64_t size, uint64_t sp, uint64_t *blk_out)
{
    GM_BEGIN;
    uint64_t L = ld64(gm_, CUR_LIST), blk = ld64(gm_, L + 0x50), cb = 0;
    if (blk) {
        cb = ld64(gm_, blk + 8);
        if (blk - cb + 0x80000 < size)
            blk = 0;
    }
    if (!blk) {
        blk = guest_alloc(c, ld64(gm_, CONST_ALLOC), 0x80000, 0x100, sp);
        st64(gm_, blk, 0);
        st64(gm_, blk + 8, blk + 0x100);
        st64(gm_, blk + 0x10, 0);
        const uint64_t last = ld64(gm_, L + 0x50);
        st64(gm_, last ? last : L + 0x48, blk);
        st64(gm_, L + 0x50, blk);
        cb = ld64(gm_, blk + 8);
        L = ld64(gm_, CUR_LIST);
    }
    st64(gm_, blk + 8, cb + size);
    *blk_out = ld64(gm_, L + 0x50);
    return cb;
}

static int rp_stats = -1;
static uint32_t st_calls, st_early, st_vp, st_view, st_light, st_objs, st_scan, st_lights;

/* everything before the objects' Render; S the context's guest address */
static void rp_prologue(Ctx *c, uint64_t RP, uint64_t L, uint64_t T, uint64_t v, uint64_t cam, uint64_t S)
{
    GM_BEGIN;
    uint8_t *s = GP(S);
    st64(gm_, CUR_LIST, L);
    st64(gm_, S, RP);
    st64(gm_, S + 8, cam);
    st64(gm_, S + 0x10, L);
    st64(gm_, S + 0x18, ld64(gm_, RP + 0x250));
    st64(gm_, S + 0x20, v);
    st64(gm_, S + 0x28, ld64(gm_, RP));
    copyn(s + 0x30, GP(cam), 0x80);
    copyn(s + 0xb0, GP(T), 0x220);
    /* the viewport / scissor */
    const uint64_t VP = RP + v * 0x18;
    if (rt_ld32(GP(VP + 0x48)) || rt_ld32(GP(VP + 0x4c))) {
        const uint64_t hdr = ld64(gm_, VP + 0x38) == 1 ? HDR_VIEWPORT1 : HDR_VIEWPORT;
        uint8_t body[16];
        memcpy(body, GP(VP + 0x40), 16);
        const uint64_t e = cmd_alloc(c, L, 0x18, S);
        st64(gm_, e, ld64(gm_, hdr));
        memcpy(GP(e + 8), body, 16);
        if (rp_stats > 0)
            st_vp++;
    }
    uint64_t flags = ld64(gm_, RP);
    if (flags & 2) {            /* the view constants */
        uint64_t blk;
        const uint64_t cb = const_alloc(c, 0x100, S, &blk);
        st64(gm_, S + 0xe8, blk);
        st64(gm_, S + 0xf0, cb);
        st64(gm_, S + 0xf8, ld64(gm_, HDR_VIEWCONST));
        uint8_t *k = GP(cb);
        copyn(k, s + 0x30, 0x80);
        const uint64_t cm = ld64(gm_, S + 8);
        memcpy(k + 0x80, GP(cm + 0x100), 12);
        rt_st32(k + 0x8c, 0);
        flags = ld64(gm_, RP);
        if (rp_stats > 0)
            st_view++;
    }
    if (flags & 4) {            /* the lights */
        const uint64_t W = ld64(gm_, RP + 0x250);
        const uint32_t n4 = (rt_ld32(GP(W + 0x100b4)) << 2) + 7;
        const uint64_t size = (((uint64_t)n4 << 4) + 0xff) & 0x1fffffff00ull;
        uint64_t blk;
        const uint64_t cb = const_alloc(c, size, S, &blk);
        st64(gm_, S + 0x118, blk);
        st64(gm_, S + 0x120, cb);
        rt_st32(GP(S + 0x128), n4);
        rt_st32(GP(S + 0x12c), 2);
        const uint8_t *w = GP(W);
        float a[12];            /* W+0x1c.., +0x2c.., +0x3c.., +0x4c.. (3 each) */
        memcpy(a + 0, w + 0x1c, 12);
        memcpy(a + 3, w + 0x2c, 12);
        memcpy(a + 6, w + 0x3c, 12);
        memcpy(a + 9, w + 0x4c, 12);
        if (w[7]) {             /* grey: Rec. 709 luma, the game's order of operations */
            float k0, k1, k2;
            { const uint32_t u = 0x3e59be0au; memcpy(&k0, &u, 4); }
            { const uint32_t u = 0x3f371551u; memcpy(&k1, &u, 4); }
            { const uint32_t u = 0x3d93d966u; memcpy(&k2, &u, 4); }
            for (int i = 0; i < 12; i += 3) {
                volatile float p0 = a[i] * k0, p1 = a[i + 1] * k1;
                volatile float s01 = p0 + p1, p2 = a[i + 2] * k2;
                const float g = s01 + p2;
                a[i] = a[i + 1] = a[i + 2] = g;
            }
        }
        if (!w[5])
            for (int i = 3; i < 12; i++)
                a[i] = 0.0f;
        if (!w[4])
            for (int i = 0; i < 3; i++)
                a[i] = 0.0f;
        uint8_t *k = GP(cb);
        memcpy(k, w + 0xc, 16);
        memcpy(k + 0x10, a + 0, 12);
        memcpy(k + 0x1c, w + 0x28, 4);
        memcpy(k + 0x20, a + 3, 12);
        memcpy(k + 0x2c, w + 0x38, 4);
        memcpy(k + 0x30, a + 6, 12);
        memcpy(k + 0x3c, w + 0x48, 4);
        memcpy(k + 0x40, a + 9, 12);
        memcpy(k + 0x4c, w + 0x58, 4);
        rt_st32(k + 0x5c, 0);
        memcpy(k + 0x60, w + 0x5c, 12);
        if (w[8])
            memcpy(k + 0x6c, w + 0x68, 4);
        else
            rt_st32(k + 0x6c, 0);
        /* the lights of positive intensity (not NaN), up to the count, of the 512 */
        const int32_t n = (int32_t)rt_ld32(GP(W + 0x100b4));
        const uint8_t *E = w + 0x60b0;
        int32_t j = 0;
        uint32_t i = 0;
        for (; i < 0x200 && j < n; i++, E += 0x50) {
            float in;
            memcpy(&in, E + 0x4c, 4);
            if (!(in > 0.0f))
                continue;
            uint8_t *d = k + 0x70 + ((int64_t)j << 6);
            memcpy(d, E, 16);
            memcpy(d + 0x10, E + 0x14, 12);
            memcpy(d + 0x1c, E + 0x10, 4);
            memcpy(d + 0x20, E + 0x28, 12);
            uint32_t u;
            memcpy(&u, E + 0x20, 4);
            float f = (float)u;
            f = f * 0x1p-32f;
            memcpy(d + 0x30, &f, 4);
            memcpy(d + 0x34, E + 0x34, 8);
            memcpy(d + 0x3c, E + 0x24, 4);
            j++;
        }
        if (rp_stats > 0) {
            st_light++;
            st_scan += i;
            st_lights += j;
        }
    }
}

/* each visible object's Render(obj, ctx), the context at S (the guest sp of the calls) */
static void rp_objects(Ctx *c, uint64_t RP, uint64_t v, uint64_t S)
{
    GM_BEGIN;
    uint64_t n = ld64(gm_, RP + 0x1c8 + 8 * v);
    if (n) {
        uint64_t o = ld64(gm_, RP + 0x218 + 8 * v);
        if (rp_stats > 0)
            st_objs += (uint32_t)n;
        /* a direct-mapped cache of the targets (the game's site has one entry for every kind) */
        static const GuestFunc *ic[16];
        do {
            const uint64_t obj = ld64(gm_, o);
            o += 8;
            const uint64_t fn = ld64(gm_, ld64(gm_, obj) + 0x10);
            c->x[0] = obj;
            c->x[1] = S;
            c->x[8] = fn;       /* as the game's call site leaves it */
            c->sp = S;
            RT_CALL_IC(c, fn, ic[(fn >> 2) & 15]);
        } while (--n);
    }
    st64(gm_, CUR_LIST, 0);
}

static void rp_stats_tick(void)
{
    if (++st_calls % 600)
        return;
    extern uint32_t g_fixed_updates;
    static uint32_t fu0;
    const uint32_t fu = g_fixed_updates - fu0;
    fu0 = g_fixed_updates;
    rt_log("[rp] 600 calls over %u fixed updates: %u early out, %u viewports, %u view constants, %u lights "
           "(%.1f entries looked at, %.1f lights each), %.1f objects a call that renders\n",
           fu, st_early, st_vp, st_view, st_light, st_light ? (double)st_scan / st_light : 0.0,
           st_light ? (double)st_lights / st_light : 0.0, 600 - st_early ? (double)st_objs / (600 - st_early) : 0.0);
    st_early = st_vp = st_view = st_light = st_objs = st_scan = st_lights = 0;
}

/* verify: the constant space the call takes, 0 when it needs a new block (not checked then) */
static int rp_fits(uint64_t RP, uint64_t L, uint64_t v, uint64_t *need)
{
    GM_BEGIN;
    const uint64_t VP = RP + v * 0x18;
    if ((rt_ld32(GP(VP + 0x48)) || rt_ld32(GP(VP + 0x4c))) && ld64(gm_, L + 0x28) < 0x18)
        return 0;
    const uint64_t flags = ld64(gm_, RP);
    uint64_t sz = 0;
    if (flags & 2)
        sz += 0x100;
    if (flags & 4) {
        const uint32_t n4 = (rt_ld32(GP(ld64(gm_, RP + 0x250) + 0x100b4)) << 2) + 7;
        sz += (((uint64_t)n4 << 4) + 0xff) & 0x1fffffff00ull;
    }
    *need = sz;
    if (!sz)
        return 1;
    const uint64_t blk = ld64(gm_, L + 0x50);
    if (!blk)
        return 0;
    const uint64_t cb = ld64(gm_, blk + 8);
    return blk - cb + 0x80000 >= sz;
}

static void rp_verify(Ctx *c, uint64_t RP, uint64_t L, uint64_t T, uint64_t v, uint64_t cam, uint64_t S)
{
    GM_BEGIN;
    static uint32_t checked, bad, skipped;
    uint64_t need = 0;
    if (!rp_fits(RP, L, v, &need)) {
        skipped++;
        rp_prologue(c, RP, L, T, v, cam, S);
        rp_objects(c, RP, v, S);
        return;
    }
    const uint64_t sp0 = c->sp;
    const uint64_t blk = ld64(gm_, L + 0x50), cb = blk ? ld64(gm_, blk + 8) : 0, at = ld64(gm_, L + 0x20);
    static uint8_t snap_l[0x58], snap_at[0x18], snap_blk[8], snap_g[8], snap_k[0x10000];
    static uint8_t nat_ctx[0x2d0], nat_l[0x58], nat_at[0x18], nat_blk[8], nat_g[8], nat_k[0x10000];
    if (need > sizeof snap_k) {
        skipped++;
        rp_prologue(c, RP, L, T, v, cam, S);
        rp_objects(c, RP, v, S);
        return;
    }
    memcpy(snap_l, GP(L), 0x58);
    memcpy(snap_at, GP(at), 0x18);
    if (blk)
        memcpy(snap_blk, GP(blk + 8), 8);
    memcpy(snap_g, GP(CUR_LIST), 8);
    if (need)
        memcpy(snap_k, GP(cb), need);
    /* the native's */
    rp_prologue(c, RP, L, T, v, cam, S);
    memcpy(nat_ctx, GP(S), 0x2d0);
    memcpy(nat_l, GP(L), 0x58);
    memcpy(nat_at, GP(at), 0x18);
    if (blk)
        memcpy(nat_blk, GP(blk + 8), 8);
    memcpy(nat_g, GP(CUR_LIST), 8);
    if (need)
        memcpy(nat_k, GP(cb), need);
    /* taken back */
    memcpy(GP(L), snap_l, 0x58);
    memcpy(GP(at), snap_at, 0x18);
    if (blk)
        memcpy(GP(blk + 8), snap_blk, 8);
    memcpy(GP(CUR_LIST), snap_g, 8);
    if (need)
        memcpy(GP(cb), snap_k, need);
    memset(GP(S), 0xa5, 0x2d0);
    /* the game's, with one object that does nothing: a list, an object and a vtable below the frame */
    const uint64_t F = S - 0x40, n_at = RP + 0x1c8 + 8 * v, l_at = RP + 0x218 + 8 * v;
    const uint64_t n_was = ld64(gm_, n_at), l_was = ld64(gm_, l_at);
    st64(gm_, F, F + 8);            /* the list: the object at F+8 */
    st64(gm_, F + 8, F + 0x10);     /* the object: its vtable at F+0x10 */
    st64(gm_, F + 0x20, NULL_SORT); /* vtable +0x10 */
    st64(gm_, n_at, 1);
    st64(gm_, l_at, F);
    c->x[0] = RP;
    c->x[1] = L;
    c->x[2] = T;
    c->x[3] = v;
    c->sp = sp0;
    f_1e1fd8_orig(c);
    st64(gm_, n_at, n_was);
    st64(gm_, l_at, l_was);
    checked++;
    const int dctx = memcmp(nat_ctx, GP(S), 0x2d0), dl = memcmp(nat_l, GP(L), 0x58),
              dat = memcmp(nat_at, GP(at), 0x18), dblk = blk && memcmp(nat_blk, GP(blk + 8), 8),
              dg = ld64(gm_, CUR_LIST) != 0 || memcmp(nat_g, &L, 8) != 0, dk = need && memcmp(nat_k, GP(cb), need);
    if (dctx || dl || dat || dblk || dg || dk) {
        if (bad++ < 10) {
            int i = 0;
            while (i < 0x2d0 && nat_ctx[i] == ((uint8_t *)GP(S))[i])
                i++;
            uint32_t j = 0;
            while (j < need && nat_k[j] == ((uint8_t *)GP(cb))[j])
                j++;
            rt_log("[verify] render pass %#x view %u differs: ctx %d (byte %#x), list %d, command %d, block %d, "
                   "global %d, constants %d (byte %#x of %#x)\n",
                   (uint32_t)RP, (uint32_t)v, dctx, i, dl, dat, dblk, dg, dk, j, (uint32_t)need);
        }
    }
    if ((checked & 0x3ff) == 0)
        rt_log("[verify] render pass render: %u checked, %u differ, %u not checked (a new block)\n", checked, bad,
               skipped);
    /* the objects, from the game's context */
    st64(gm_, CUR_LIST, L);
    rp_objects(c, RP, v, S);
    c->sp = sp0;
}

void nat__ZN12ycRenderPass6RenderEP15ycRenderCmdListPK16ycRenderDrawCally(Ctx *c)
{
    GM_BEGIN;
    static int verify = -1, ab;
    if (verify < 0) {
        verify = getenv("MINA_VERIFY_RPRENDER") != NULL;
        rp_stats = getenv("MINA_RP_STATS") != NULL;
        ab = getenv("MINA_RP_AB") != NULL;
    }
    if (ab) {               /* by turns of 4096 calls (~40 frames): the game's code, then this */
        static uint32_t n;
        if (n++ & 4096) {
            f_1e1fd8_orig(c);
            return;
        }
    }
    const uint64_t RP = c->x[0], L = c->x[1], T = c->x[2], v = c->x[3];
    const uint64_t cam = ld64(gm_, RP + 8 * v + 0x10);
    if (!cam || !ld64(gm_, RP + 8 * v + 0x1c8) || !*(uint8_t *)GP(RP + 0x258)) {
        if (rp_stats > 0) {
            st_early++;
            rp_stats_tick();
        }
        return;
    }
    const uint64_t sp0 = c->sp, S = sp0 - 0x340;
    if (verify)
        rp_verify(c, RP, L, T, v, cam, S);
    else {
        rp_prologue(c, RP, L, T, v, cam, S);
        rp_objects(c, RP, v, S);
    }
    c->sp = sp0;
    if (rp_stats > 0)
        rp_stats_tick();
}
