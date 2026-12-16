/* vitaGL's calls into sceGxm that set what the context already holds, not made (each is an import
 * call: a JIT exit in Vita3K, a library call on the console). vitaGL's archive is linked with its
 * references to the functions below renamed to gxd_* (runtime/gxd.syms, objcopy --redefine-syms:
 * CMakeLists.txt), so only vitaGL's calls come here.
 *
 * Each setter kept is a pure one: it stores its arguments in the context and nothing reads them
 * but a draw (Vita3K: modules/SceGxm/SceGxm.cpp, the same assignments; a texture is copied, so it
 * is compared by value). Each has a slot here (its words: a stream's address, a texture's four
 * control words, a program, a default uniform buffer, a fixed-function setter's arguments). A
 * call is left out when its slot holds the same words from a call made successfully since gxd
 * last forgot: everything at sceGxmBeginScene and sceGxmEndScene (a scene starts with every
 * setter made again); the textures also when we upload, make or delete one (glTex*Image2D,
 * glGenerateMipmap, glDeleteTextures: a texture can then hold other texels under the same control
 * words); the programs when the shader patcher makes or unregisters one (a new program can take a
 * freed one's address); a default uniform buffer when one is reserved (the reserve sets it).
 * sceGxmProgramParameterGetType: its answers kept by parameter (the program's constant data), with
 * the parameter's word they come from. sceClibMemcmp: vitaGL compares vertex program keys with it
 * (== 0); our memcmp instead.
 *
 * vitaGL's other sceGxm calls and why none changes a slot here (their slots are their own; the
 * list: nm -u of the renamed archive): sceGxmDraw, sceGxmDrawInstanced (read the state: no
 * assignment in Vita3K's draw); sceGxmSetVertexUniformBuffer, sceGxmSetFragmentUniformBuffer
 * (buffers 1..14 of the container: the default one is slot 0); sceGxmSetUniformDataF (writes a
 * uniform buffer's memory, not the context); sceGxmSetFront/BackPointLineWidth,
 * sceGxmSetFront/BackVisibilityTest*, sceGxmSetVisibilityBuffer (their own state); sceGxmTexture*
 * (a texture struct in vitaGL's memory, compared by value when set); sceGxmColorSurface*,
 * sceGxmDepthStencilSurface*, sceGxmCreateRenderTarget/DestroyRenderTarget (surfaces and targets,
 * given to sceGxmBeginScene); sceGxmShaderPatcher* other than the ones above, sceGxmProgram*
 * (programs' data); sceGxmDisplayQueueAddEntry, sceGxmFinish, sceGxmNotificationWait,
 * sceGxmGetNotificationRegion, sceGxmTransfer*, sceGxmPush/PopUserMarker, sceGxmSyncObjectCreate,
 * sceGxmMap..., sceGxmUnmap..., sceGxmCreateContext, sceGxmVshInitialize (no context state). No
 * precomputed draws, mid-scene flushes or command lists are made.
 *
 * MINA_NO_GXD=1: every call made. MINA_GXD_AB=1: by turns of MINA_GXD_TURN frames (32; made,
 * left out), for an A/B in the same run (frames alternate in their work: not frame by frame).
 * MINA_VERIFY_GXD=1: every call made, and what gxd would have left the context holding (the calls
 * it would make) compared with what it holds (all of them) at each draw, slot by slot, and each
 * kept parameter type with sceGxmProgramParameterGetType's. */
#if defined(__vita__) && defined(MINA_GXD)
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <psp2/gxm.h>
#include <psp2/kernel/clib.h>
#include <psp2/io/fcntl.h>
#include <stdio.h>
#include "runtime.h"

static int gxd_mode = -1;                       /* 0 every call, 1 left out, 2 by turns, 3 verify */
static uint32_t gxd_turn = 32;
uint32_t g_gxd_frame;                           /* the renderer's presents (metal.c) */
uint32_t g_gxd_skipped;
uint64_t g_gxd_ic[2], g_gxd_frames[2], g_gxd_other_us[2];
static void init(void)
{
    const char *e = getenv("MINA_NO_GXD"), *ab = getenv("MINA_GXD_AB"), *v = getenv("MINA_VERIFY_GXD"),
               *t = getenv("MINA_GXD_TURN");
    gxd_mode = v && *v && *v != '0' ? 3 : e && *e && *e != '0' ? 0 : ab && *ab && *ab != '0' ? 2 : 1;
    if (t && atoi(t) > 0)
        gxd_turn = (uint32_t)atoi(t);
    static const char *const what[] = { "all made (MINA_NO_GXD)", "left out", "left out by turns (MINA_GXD_AB)",
                                        "all made, checked (MINA_VERIFY_GXD)" };
    rt_log("[gxd] redundant sceGxm setters %s; turns of %u frames\n", what[gxd_mode], (unsigned)gxd_turn);
}
/* 1 when this frame leaves calls out */
static inline int on(void)
{
    if (gxd_mode < 0)
        init();
    return gxd_mode == 1 || (gxd_mode == 2 && (g_gxd_frame / gxd_turn & 1));
}
int gxd_frame_leaves_out(void)
{
    return on();
}
/* the turn (0, 1) of a frame by its number (metal.c's A/B sums) */
int gxd_turn_of(uint32_t frame)
{
    if (gxd_mode < 0)
        init();
    return (int)(frame / gxd_turn & 1);
}
/* MINA_GXD_TAG=1 (with MINA_GXD_AB): at each turn's first frame, ux0:data/mina/gxd_turn.txt holds
 * the turn's number and whether it leaves calls out (a capture taken outside that finds the same
 * turn before and after it is of that turn's frames). Called by metal.c after each present. */
void gxd_turn_tag(void)
{
    static int tag = -1;
    if (tag < 0)
        tag = getenv("MINA_GXD_TAG") != NULL;
    if (!tag || gxd_mode != 2 || g_gxd_frame % gxd_turn)
        return;
    char b[48];
    int n = snprintf(b, sizeof b, "%u %s\n", (unsigned)(g_gxd_frame / gxd_turn), on() ? "leftout" : "made");
    SceUID fd = sceIoOpen("ux0:data/mina/gxd_turn.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (fd >= 0) {
        sceIoWrite(fd, b, n);
        sceIoClose(fd);
    }
}
static inline int verifying(void)
{
    if (gxd_mode < 0)
        init();
    return gxd_mode == 3;
}

/* the slots */
enum {
    S_STREAM = 0,                               /* 16 vertex streams */
    S_FTEX = S_STREAM + SCE_GXM_MAX_VERTEX_STREAMS, /* 16 fragment textures */
    S_VTEX = S_FTEX + SCE_GXM_MAX_TEXTURE_UNITS, /* 16 vertex textures */
    S_VPROG = S_VTEX + SCE_GXM_MAX_TEXTURE_UNITS, S_FPROG, S_VDUB, S_FDUB,
    S_FSTENCILFUNC, S_BSTENCILFUNC, S_FSTENCILREF, S_BSTENCILREF, S_FDEPTHFUNC, S_BDEPTHFUNC,
    S_FDEPTHWRITE, S_BDEPTHWRITE, S_FDEPTHBIAS, S_BDEPTHBIAS, S_FPOLYMODE, S_BPOLYMODE,
    S_FFRAGENABLE, S_BFRAGENABLE, S_CULL, S_VIEWPORT, S_REGIONCLIP, S_TWOSIDED, S_COUNT
};
typedef struct State {
    uint32_t v[S_COUNT][6];
    uint8_t ok[S_COUNT];
} State;
/* K: what gxd knows (it decides with it; forgotten at times). Verifying, also A: what the context
 * would hold with gxd (the calls it would make), and R: what it holds (every call) */
static State K, A, R;
static SceGxmContext *ctx_;

static void forget_range(int a, int b)
{
    memset(K.ok + a, 0, (size_t)(b - a));
}
static void forget(void)
{
    forget_range(0, S_COUNT);
}
/* another context: nothing known of it */
static inline void same_ctx(SceGxmContext *c)
{
    if (c != ctx_) {
        ctx_ = c;
        memset(K.ok, 0, sizeof K.ok);
        memset(A.ok, 0, sizeof A.ok);
        memset(R.ok, 0, sizeof R.ok);
    }
}
static inline int holds(const State *s, int slot, const uint32_t *a, int n)
{
    return s->ok[slot] && !memcmp(s->v[slot], a, (size_t)n * 4);
}
static inline void put(State *s, int slot, const uint32_t *a, int n, int good)
{
    if (good) {
        memcpy(s->v[slot], a, (size_t)n * 4);
        s->ok[slot] = 1;
    } else
        s->ok[slot] = 0;
}
/* before a setter: 1 to leave it out */
static int left_out(int slot, const uint32_t *a, int n, int *would)
{
    *would = holds(&K, slot, a, n);
    if (*would && on()) {
        g_gxd_skipped++;
        return 1;
    }
    return 0;
}
/* after a setter made (good: it succeeded) */
static void after_made(int slot, const uint32_t *a, int n, int good, int would)
{
    if (verifying()) {
        if (!would)
            put(&K, slot, a, n, good), put(&A, slot, a, n, good);
        put(&R, slot, a, n, good);
    } else
        put(&K, slot, a, n, good);
}
#define SETTER(slot, n, call, ret, ...)                                                            \
    do {                                                                                           \
        const uint32_t a_[] = { __VA_ARGS__ };                                                     \
        int would_;                                                                                \
        if (left_out(slot, a_, n, &would_))                                                        \
            return ret;                                                                            \
        call;                                                                                      \
        after_made(slot, a_, n, good_, would_);                                                          \
    } while (0)

int gxd_SetVertexStream(SceGxmContext *c, unsigned int i, const void *p)
{
    same_ctx(c);
    if (i >= SCE_GXM_MAX_VERTEX_STREAMS)
        return sceGxmSetVertexStream(c, i, p);
    int r, good_;
    SETTER(S_STREAM + (int)i, 1, (r = sceGxmSetVertexStream(c, i, p), good_ = r == 0), 0, (uint32_t)p);
    return r;
}
static inline void tex_words(uint32_t *w, const SceGxmTexture *t)
{
    memcpy(w, t, 16);
}
int gxd_SetFragmentTexture(SceGxmContext *c, unsigned int i, const SceGxmTexture *t)
{
    same_ctx(c);
    if (i >= SCE_GXM_MAX_TEXTURE_UNITS || !t)
        return sceGxmSetFragmentTexture(c, i, t);
    uint32_t w[4];
    tex_words(w, t);
    int r, good_;
    SETTER(S_FTEX + (int)i, 4, (r = sceGxmSetFragmentTexture(c, i, t), good_ = r == 0), 0, w[0], w[1], w[2], w[3]);
    return r;
}
int gxd_SetVertexTexture(SceGxmContext *c, unsigned int i, const SceGxmTexture *t)
{
    same_ctx(c);
    if (i >= SCE_GXM_MAX_TEXTURE_UNITS || !t)
        return sceGxmSetVertexTexture(c, i, t);
    uint32_t w[4];
    tex_words(w, t);
    int r, good_;
    SETTER(S_VTEX + (int)i, 4, (r = sceGxmSetVertexTexture(c, i, t), good_ = r == 0), 0, w[0], w[1], w[2], w[3]);
    return r;
}
void gxd_SetVertexProgram(SceGxmContext *c, const SceGxmVertexProgram *p)
{
    same_ctx(c);
    int good_;
    SETTER(S_VPROG, 1, (sceGxmSetVertexProgram(c, p), good_ = p != NULL), , (uint32_t)p);
}
void gxd_SetFragmentProgram(SceGxmContext *c, const SceGxmFragmentProgram *p)
{
    same_ctx(c);
    int good_;
    SETTER(S_FPROG, 1, (sceGxmSetFragmentProgram(c, p), good_ = p != NULL), , (uint32_t)p);
}
int gxd_SetVertexDefaultUniformBuffer(SceGxmContext *c, const void *b)
{
    same_ctx(c);
    int r, good_;
    SETTER(S_VDUB, 1, (r = sceGxmSetVertexDefaultUniformBuffer(c, b), good_ = r == 0), 0, (uint32_t)b);
    return r;
}
int gxd_SetFragmentDefaultUniformBuffer(SceGxmContext *c, const void *b)
{
    same_ctx(c);
    int r, good_;
    SETTER(S_FDUB, 1, (r = sceGxmSetFragmentDefaultUniformBuffer(c, b), good_ = r == 0), 0, (uint32_t)b);
    return r;
}
/* a reserve sets the default uniform buffer itself: to an address we do not see, so unknown */
int gxd_ReserveVertexDefaultUniformBuffer(SceGxmContext *c, void **b)
{
    same_ctx(c);
    K.ok[S_VDUB] = A.ok[S_VDUB] = R.ok[S_VDUB] = 0;
    return sceGxmReserveVertexDefaultUniformBuffer(c, b);
}
int gxd_ReserveFragmentDefaultUniformBuffer(SceGxmContext *c, void **b)
{
    same_ctx(c);
    K.ok[S_FDUB] = A.ok[S_FDUB] = R.ok[S_FDUB] = 0;
    return sceGxmReserveFragmentDefaultUniformBuffer(c, b);
}
int gxd_BeginScene(SceGxmContext *c, unsigned int f, const SceGxmRenderTarget *rt, const SceGxmValidRegion *vr,
                   SceGxmSyncObject *vs, SceGxmSyncObject *fs, const SceGxmColorSurface *cs,
                   const SceGxmDepthStencilSurface *ds)
{
    same_ctx(c);
    forget();
    return sceGxmBeginScene(c, f, rt, vr, vs, fs, cs, ds);
}
int gxd_EndScene(SceGxmContext *c, const SceGxmNotification *v, const SceGxmNotification *fr)
{
    same_ctx(c);
    forget();
    return sceGxmEndScene(c, v, fr);
}
/* a program made or unregistered: another can now have a known one's address */
static void forget_programs(void)
{
    K.ok[S_VPROG] = K.ok[S_FPROG] = 0;
}
int gxd_ShaderPatcherCreateVertexProgram(SceGxmShaderPatcher *sp, SceGxmShaderPatcherId id, const SceGxmVertexAttribute *at,
                                         unsigned int na, const SceGxmVertexStream *st, unsigned int ns,
                                         SceGxmVertexProgram **out)
{
    forget_programs();
    return sceGxmShaderPatcherCreateVertexProgram(sp, id, at, na, st, ns, out);
}
int gxd_ShaderPatcherCreateFragmentProgram(SceGxmShaderPatcher *sp, SceGxmShaderPatcherId id, SceGxmOutputRegisterFormat of,
                                           SceGxmMultisampleMode ms, const SceGxmBlendInfo *bi, const SceGxmProgram *vp,
                                           SceGxmFragmentProgram **out)
{
    forget_programs();
    return sceGxmShaderPatcherCreateFragmentProgram(sp, id, of, ms, bi, vp, out);
}
int gxd_ShaderPatcherCreateMaskUpdateFragmentProgram(SceGxmShaderPatcher *sp, SceGxmFragmentProgram **out)
{
    forget_programs();
    return sceGxmShaderPatcherCreateMaskUpdateFragmentProgram(sp, out);
}
int gxd_ShaderPatcherForceUnregisterProgram(SceGxmShaderPatcher *sp, SceGxmShaderPatcherId id)
{
    forget_programs();
    return sceGxmShaderPatcherForceUnregisterProgram(sp, id);
}

/* the fixed-function setters */
static inline uint32_t fw(float f)
{
    uint32_t w;
    memcpy(&w, &f, 4);
    return w;
}
#define FF(name, slot, params, n, args, ...)                                                       \
    void gxd_##name params                                                                         \
    {                                                                                              \
        same_ctx(c);                                                                               \
        int good_;                                                                                 \
        SETTER(slot, n, (sceGxm##name args, good_ = 1), , __VA_ARGS__);                            \
    }
FF(SetFrontStencilFunc, S_FSTENCILFUNC,
   (SceGxmContext * c, SceGxmStencilFunc f, SceGxmStencilOp sf, SceGxmStencilOp df, SceGxmStencilOp dp, unsigned char cm,
    unsigned char wm), 6, (c, f, sf, df, dp, cm, wm), (uint32_t)f, (uint32_t)sf, (uint32_t)df, (uint32_t)dp, cm, wm)
FF(SetBackStencilFunc, S_BSTENCILFUNC,
   (SceGxmContext * c, SceGxmStencilFunc f, SceGxmStencilOp sf, SceGxmStencilOp df, SceGxmStencilOp dp, unsigned char cm,
    unsigned char wm), 6, (c, f, sf, df, dp, cm, wm), (uint32_t)f, (uint32_t)sf, (uint32_t)df, (uint32_t)dp, cm, wm)
FF(SetFrontStencilRef, S_FSTENCILREF, (SceGxmContext * c, unsigned int r), 1, (c, r), r)
FF(SetBackStencilRef, S_BSTENCILREF, (SceGxmContext * c, unsigned int r), 1, (c, r), r)
FF(SetFrontDepthFunc, S_FDEPTHFUNC, (SceGxmContext * c, SceGxmDepthFunc f), 1, (c, f), (uint32_t)f)
FF(SetBackDepthFunc, S_BDEPTHFUNC, (SceGxmContext * c, SceGxmDepthFunc f), 1, (c, f), (uint32_t)f)
FF(SetFrontDepthWriteEnable, S_FDEPTHWRITE, (SceGxmContext * c, SceGxmDepthWriteMode e), 1, (c, e), (uint32_t)e)
FF(SetBackDepthWriteEnable, S_BDEPTHWRITE, (SceGxmContext * c, SceGxmDepthWriteMode e), 1, (c, e), (uint32_t)e)
FF(SetFrontDepthBias, S_FDEPTHBIAS, (SceGxmContext * c, int f, int u), 2, (c, f, u), (uint32_t)f, (uint32_t)u)
FF(SetBackDepthBias, S_BDEPTHBIAS, (SceGxmContext * c, int f, int u), 2, (c, f, u), (uint32_t)f, (uint32_t)u)
FF(SetFrontPolygonMode, S_FPOLYMODE, (SceGxmContext * c, SceGxmPolygonMode m), 1, (c, m), (uint32_t)m)
FF(SetBackPolygonMode, S_BPOLYMODE, (SceGxmContext * c, SceGxmPolygonMode m), 1, (c, m), (uint32_t)m)
FF(SetFrontFragmentProgramEnable, S_FFRAGENABLE, (SceGxmContext * c, SceGxmFragmentProgramMode e), 1, (c, e), (uint32_t)e)
FF(SetBackFragmentProgramEnable, S_BFRAGENABLE, (SceGxmContext * c, SceGxmFragmentProgramMode e), 1, (c, e), (uint32_t)e)
FF(SetCullMode, S_CULL, (SceGxmContext * c, SceGxmCullMode m), 1, (c, m), (uint32_t)m)
FF(SetViewport, S_VIEWPORT, (SceGxmContext * c, float xo, float xs, float yo, float ys, float zo, float zs), 6, (c, xo, xs, yo, ys, zo, zs), fw(xo), fw(xs), fw(yo), fw(ys), fw(zo), fw(zs))
FF(SetRegionClip, S_REGIONCLIP,
   (SceGxmContext * c, SceGxmRegionClipMode m, unsigned int x0, unsigned int y0, unsigned int x1, unsigned int y1), 5, (c, m, x0, y0, x1, y1), (uint32_t)m, x0, y0, x1, y1)
FF(SetTwoSidedEnable, S_TWOSIDED, (SceGxmContext * c, SceGxmTwoSidedMode e), 1, (c, e), (uint32_t)e)

/* MINA_VERIFY_GXD: at each draw, the context gxd would leave against the one made */
static uint64_t v_draws, v_slots, v_bad, v_types, v_types_bad;
static void verify_draw(void)
{
    int bad = 0;
    for (int s = 0; s < S_COUNT; s++) {
        if (!R.ok[s])
            continue;
        v_slots++;
        if (!A.ok[s] || memcmp(A.v[s], R.v[s], sizeof R.v[s])) {
            if (v_bad + bad < 8)
                rt_log("[verify] gxd: slot %d differs at draw %llu (gxd's %s %08x, made %08x)\n", s,
                       (unsigned long long)v_draws, A.ok[s] ? "holds" : "has none", (unsigned)A.v[s][0],
                       (unsigned)R.v[s][0]);
            bad++;
        }
    }
    v_bad += (uint64_t)bad;
    if (++v_draws % 8192 == 0)
        rt_log("[verify] gxd: %llu draws checked (%llu slots), %llu differ; %llu parameter types checked, %llu differ\n",
               (unsigned long long)v_draws, (unsigned long long)v_slots, (unsigned long long)v_bad,
               (unsigned long long)v_types, (unsigned long long)v_types_bad);
}
int gxd_Draw(SceGxmContext *c, SceGxmPrimitiveType pt, SceGxmIndexFormat it, const void *ix, unsigned int n)
{
    if (verifying()) {
        same_ctx(c);
        verify_draw();
    }
    return sceGxmDraw(c, pt, it, ix, n);
}
int gxd_DrawInstanced(SceGxmContext *c, SceGxmPrimitiveType pt, SceGxmIndexFormat it, const void *ix, unsigned int n,
                      unsigned int wrap)
{
    if (verifying()) {
        same_ctx(c);
        verify_draw();
    }
    return sceGxmDrawInstanced(c, pt, it, ix, n, wrap);
}

/* the parameter's type by its address and the word it is read from */
enum { PT = 256 };
static const SceGxmProgramParameter *pt_p[PT];
static uint16_t pt_w[PT];
static uint8_t pt_t[PT];
SceGxmParameterType gxd_ProgramParameterGetType(const SceGxmProgramParameter *p)
{
    if (!p || !(on() || verifying()))
        return sceGxmProgramParameterGetType(p);
    const uint32_t h = ((uintptr_t)p >> 2) * 2654435761u >> 24;
    uint16_t w;
    memcpy(&w, (const uint8_t *)p + 4, 2);
    if (pt_p[h] == p && pt_w[h] == w) {
        if (!verifying()) {
            g_gxd_skipped++;
            return (SceGxmParameterType)pt_t[h];
        }
        const SceGxmParameterType t = sceGxmProgramParameterGetType(p);
        v_types++;
        if ((uint8_t)t != pt_t[h] && v_types_bad++ < 8)
            rt_log("[verify] gxd: parameter %p's type %d, kept %d\n", (const void *)p, (int)t, (int)pt_t[h]);
        return t;
    }
    const SceGxmParameterType t = sceGxmProgramParameterGetType(p);
    pt_p[h] = p;
    pt_w[h] = w;
    pt_t[h] = (uint8_t)t;
    return t;
}
int gxd_ClibMemcmp(const void *a, const void *b, SceSize n)
{
    if (!on())
        return sceClibMemcmp(a, b, n);
    g_gxd_skipped++;
    return memcmp(a, b, n);
}

/* our uploads (metal.c): the textures known forgotten first */
#include <vitaGL.h>
static inline void forget_textures(void)
{
    forget_range(S_FTEX, S_VPROG);
}
void __real_glTexSubImage2D(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const GLvoid *);
void __wrap_glTexSubImage2D(GLenum t, GLint l, GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum ty, const GLvoid *p)
{
    forget_textures();
    __real_glTexSubImage2D(t, l, x, y, w, h, f, ty, p);
}
void __real_glTexImage2D(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const GLvoid *);
void __wrap_glTexImage2D(GLenum t, GLint l, GLint i, GLsizei w, GLsizei h, GLint b, GLenum f, GLenum ty, const GLvoid *p)
{
    forget_textures();
    __real_glTexImage2D(t, l, i, w, h, b, f, ty, p);
}
void __real_glCompressedTexImage2D(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void *);
void __wrap_glCompressedTexImage2D(GLenum t, GLint l, GLenum i, GLsizei w, GLsizei h, GLint b, GLsizei n, const void *p)
{
    forget_textures();
    __real_glCompressedTexImage2D(t, l, i, w, h, b, n, p);
}
void __real_glGenerateMipmap(GLenum);
void __wrap_glGenerateMipmap(GLenum t)
{
    forget_textures();
    __real_glGenerateMipmap(t);
}
void __real_glDeleteTextures(GLsizei, const GLuint *);
void __wrap_glDeleteTextures(GLsizei n, const GLuint *t)
{
    forget_textures();
    __real_glDeleteTextures(n, t);
}
#endif
