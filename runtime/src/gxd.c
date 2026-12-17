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
static int turn_bit;                            /* g_gxd_frame's A/B turn (0, 1), set after each present */
static int fast_ab;                             /* MINA_GXD_FAST_AB: gxd_SetFragmentTexture's own path by turns */
static int fast_verify;                         /* MINA_VERIFY_FAST */
/* runtime/vitagl/vprog-memo.patch: on in this frame (set after each present), checked; its entries'
 * generation (vitaGL's links and shader releases, and here a program unregistered) */
int mina_vpm_on, mina_vpm_verify;
uint32_t g_gxd_vpm_gen;
static int vpm_mode = -1, vpm_ab;
/* vitaGL's packed attributes in a buffer: the stream at the first one's bytes, the others' offsets
 * from them (runtime/vitagl/vbo-offset.patch; MINA_NO_VBOREL: absolute, vitaGL's way; MINA_VERIFY_VBO:
 * each attribute's address checked). The batches' vertices written in the vertex ring (metal_enc.c;
 * MINA_NO_RINGB: in memory, copied by vitaGL; MINA_RINGB_AB: by turns; MINA_VERIFY_RINGB) */
int mina_vbo_rel = 1, mina_vbo_verify, mina_ringb_on = 1, mina_ringb_verify;
static int ringb_mode = -1, ringb_ab;
static int dckey_ab = -1;   /* MINA_DCKEY_AB=1: DrawCall's pieces of g_dc_old 32 and up (metal_natives.c) as before on even turns */
static uint64_t vbo_checked, vbo_bad;
static uint64_t vpm_checked, vpm_bad;
static uint64_t fv_left, fv_bad;
int g_gxd_count;                                /* MINA_VGLCOUNT on (scenelog.c): gxd counts the streams */
uint32_t g_gxd_skipped;
uint64_t g_gxd_ic[2], g_gxd_frames[2], g_gxd_other_us[2];
static void init(void)
{
    const char *e = getenv("MINA_NO_GXD"), *ab = getenv("MINA_GXD_AB"), *v = getenv("MINA_VERIFY_GXD"),
               *t = getenv("MINA_GXD_TURN");
    gxd_mode = v && *v && *v != '0' ? 3 : e && *e && *e != '0' ? 0 : ab && *ab && *ab != '0' ? 2 : 1;
    if (t && atoi(t) > 0)
        gxd_turn = (uint32_t)atoi(t);
    const char *fab = getenv("MINA_GXD_FAST_AB");
    fast_ab = fab && *fab && *fab != '0';
    fast_verify = gxd_mode == 1 && getenv("MINA_VERIFY_FAST") != NULL;
    static const char *const what[] = { "all made (MINA_NO_GXD)", "left out", "left out by turns (MINA_GXD_AB)",
                                        "all made, checked (MINA_VERIFY_GXD)" };
    rt_log("[gxd] redundant sceGxm setters %s; turns of %u frames%s\n", what[gxd_mode], (unsigned)gxd_turn,
           fast_ab ? "; sceGxmSetFragmentTexture's own path by turns (MINA_GXD_FAST_AB)" : "");
    if (fast_verify)
        rt_log("[gxd] MINA_VERIFY_FAST: each setter left out checked against the calls made\n");
}
/* 1 when this frame leaves calls out */
static inline int on(void)
{
    if (gxd_mode < 0)
        init();
    return gxd_mode == 1 || (gxd_mode == 2 && turn_bit);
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
    if (gxd_mode < 0)
        init();
    turn_bit = (int)(g_gxd_frame / gxd_turn & 1);
    static int tag = -1;
    if (tag < 0)
        tag = getenv("MINA_GXD_TAG") != NULL;
    int mina_pack_mode(void);
    extern int g_pack_ab;
    (void)mina_pack_mode();
    if (vpm_mode < 0) {
        const char *e = getenv("MINA_NO_VPM"), *ab = getenv("MINA_VPM_AB");
        vpm_ab = ab && *ab && *ab != '0';
        vpm_mode = e && *e && *e != '0' ? 0 : 1;
        mina_vpm_verify = getenv("MINA_VERIFY_VPM") != NULL;
        rt_log("[vpm] glDrawElements' vertex program %s%s\n",
               !vpm_mode ? "asked of vitaGL each draw (MINA_NO_VPM)" : vpm_ab ? "kept by turns (MINA_VPM_AB)" : "kept per program",
               mina_vpm_verify ? "; checked (MINA_VERIFY_VPM)" : "");
    }
    mina_vpm_on = vpm_mode && (!vpm_ab || turn_bit);
    if (ringb_mode < 0) {
        const char *e = getenv("MINA_NO_RINGB"), *ab = getenv("MINA_RINGB_AB"), *r = getenv("MINA_NO_VBOREL");
        ringb_ab = ab && *ab && *ab != '0';
        ringb_mode = e && *e && *e != '0' ? 0 : 1;
        mina_vbo_rel = !(r && *r && *r != '0');
        mina_vbo_verify = getenv("MINA_VERIFY_VBO") != NULL;
        mina_ringb_verify = getenv("MINA_VERIFY_RINGB") != NULL;
        rt_log("[ringb] the batches' vertices %s; packed attributes in a buffer %s%s%s\n",
               !ringb_mode ? "in memory (MINA_NO_RINGB)" : ringb_ab ? "in the ring by turns (MINA_RINGB_AB)" : "in the vertex ring",
               mina_vbo_rel ? "from the first one's bytes" : "at absolute offsets (MINA_NO_VBOREL)",
               mina_vbo_verify ? "; addresses checked (MINA_VERIFY_VBO)" : "",
               mina_ringb_verify ? "; the ring checked (MINA_VERIFY_RINGB)" : "");
    }
    mina_ringb_on = ringb_mode && (!ringb_ab || turn_bit);
    if (dckey_ab < 0) {
        const char *ab = getenv("MINA_DCKEY_AB");
        dckey_ab = ab && *ab && *ab != '0';
        if (dckey_ab)
            rt_log("[dc] DrawCall's newest pieces by turns (MINA_DCKEY_AB): as before on even turns\n");
    }
    if (dckey_ab) {
        extern int g_dc_old;
        g_dc_old = turn_bit ? 0 : ~31;
    }
    if (!tag || (gxd_mode != 2 && !g_pack_ab && !fast_ab && !vpm_ab && !ringb_ab && !dckey_ab) || g_gxd_frame % gxd_turn)
        return;
    char b[48];
    int n = snprintf(b, sizeof b, "%u %s\n", (unsigned)(g_gxd_frame / gxd_turn),
                     dckey_ab ? (turn_bit ? "dcnew" : "dcold")
                     : ringb_ab ? (mina_ringb_on ? "ring" : "memory")
                     : vpm_ab ? (mina_vpm_on ? "leftout" : "made")
                     : fast_ab ? (turn_bit ? "leftout" : "made")
                     : g_pack_ab ? (mina_pack_mode() ? "packed" : "made") : on() ? "leftout" : "made");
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
static inline __attribute__((always_inline)) int holds(const State *s, int slot, const uint32_t *a, int n)
{
    if (!s->ok[slot])
        return 0;
    for (int k = 0; k < n; k++)
        if (s->v[slot][k] != a[k])
            return 0;
    return 1;
}
static inline __attribute__((always_inline)) void put(State *s, int slot, const uint32_t *a, int n, int good)
{
    if (good) {
        for (int k = 0; k < n; k++)
            s->v[slot][k] = a[k];
        s->ok[slot] = 1;
    } else
        s->ok[slot] = 0;
}
/* before a setter: 1 to leave it out */
static inline __attribute__((always_inline)) int left_out(int slot, const uint32_t *a, int n, int *would)
{
    *would = holds(&K, slot, a, n);
    if (*would && on()) {
        g_gxd_skipped++;
        return 1;
    }
    return 0;
}
/* after a setter made (good: it succeeded) */
static inline __attribute__((always_inline)) void after_made(int slot, const uint32_t *a, int n, int good, int would)
{
    if (verifying()) {
        if (!would)
            put(&K, slot, a, n, good), put(&A, slot, a, n, good);
        put(&R, slot, a, n, good);
    } else
        put(&K, slot, a, n, good);
}
/* MINA_VERIFY_FAST (with gxd's calls left out, by turns of its own path or not): R records every
 * setter made (all of vitaGL's pass here, and a reserve makes its slot unknown: what the context
 * holds); each one left out has to find there the words it was given */
static void fast_check(int slot, const uint32_t *w, int n)
{
    fv_left++;
    if (!holds(&R, slot, w, n) && fv_bad++ < 8)
        rt_log("[verify] fast: slot %d left out with words %08x %08x the context does not hold\n", slot, (unsigned)w[0],
               n > 1 ? (unsigned)w[1] : 0u);
    if ((fv_left & 65535) == 0)
        rt_log("[verify] fast: %llu setters left out checked, %llu differ\n", (unsigned long long)fv_left,
               (unsigned long long)fv_bad);
}
/* gxd's own path: calls left out, nothing checked (gxd_mode 1; MINA_GXD_FAST_AB=1: in one turn of
 * two): SETTER's decision and record without the mode tests */
static inline __attribute__((always_inline)) int fast_path(void)
{
    return gxd_mode == 1 && (!fast_ab || turn_bit);
}
#define SETTER(slot, n, call, ret, ...)                                                            \
    do {                                                                                           \
        const uint32_t a_[] = { __VA_ARGS__ };                                                     \
        if (fast_path()) {                                                                         \
            if (holds(&K, slot, a_, n)) {                                                          \
                g_gxd_skipped++;                                                                   \
                if (fast_verify)                                                                   \
                    fast_check(slot, a_, n);                                                       \
                return ret;                                                                        \
            }                                                                                      \
            call;                                                                                  \
            put(&K, slot, a_, n, good_);                                                           \
        } else {                                                                                   \
            int would_;                                                                            \
            if (left_out(slot, a_, n, &would_))                                                    \
                return ret;                                                                        \
            call;                                                                                  \
            after_made(slot, a_, n, good_, would_);                                                \
        }                                                                                          \
        if (fast_verify)                                                                           \
            put(&R, slot, a_, n, good_);                                                           \
    } while (0)

uint64_t g_gxd_streams[4];                      /* the streams vitaGL asks for, made: by A/B turn (scenelog.c) */
static const void *pk_stream[SCE_GXM_MAX_VERTEX_STREAMS];   /* MINA_VERIFY_PACK: what the context holds */
static const SceGxmVertexProgram *pk_vprog;
int gxd_SetVertexStream(SceGxmContext *c, unsigned int i, const void *p)
{
    same_ctx(c);
    if (i < SCE_GXM_MAX_VERTEX_STREAMS)
        pk_stream[i] = p;
    if (g_gxd_count)
        g_gxd_streams[turn_bit]++;
    if (i >= SCE_GXM_MAX_VERTEX_STREAMS)
        return sceGxmSetVertexStream(c, i, p);
    int r, good_;
    SETTER(S_STREAM + (int)i, 1, (r = sceGxmSetVertexStream(c, i, p), good_ = r == 0, g_gxd_count ? (void)g_gxd_streams[2 + turn_bit]++ : (void)0), 0, (uint32_t)p);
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
    if (fast_path()) {
        /* left out, nothing checked: SETTER's work with the words read once and no mode tests
         * (~3 a draw; MINA_GXD_FAST_AB=1: by turns, SETTER's in the others) */
        const uint32_t *tw = (const uint32_t *)t;
        const int slot = S_FTEX + (int)i;
        uint32_t *k = K.v[slot];
        if (K.ok[slot] && k[0] == tw[0] && k[1] == tw[1] && k[2] == tw[2] && k[3] == tw[3]) {
            g_gxd_skipped++;
            if (fast_verify)
                fast_check(slot, tw, 4);
            return 0;
        }
        const int r = sceGxmSetFragmentTexture(c, i, t);
        if (r == 0)
            k[0] = tw[0], k[1] = tw[1], k[2] = tw[2], k[3] = tw[3], K.ok[slot] = 1;
        else
            K.ok[slot] = 0;
        if (fast_verify)
            put(&R, slot, tw, 4, r == 0);
        return r;
    }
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
    pk_vprog = p;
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
/* The packed stream (runtime/vitagl/packed-stream.patch, vitaGL's draws): attributes that vitaGL
 * reads from one buffer at one stride through a stream each (each set to the same address) read
 * through stream 0 alone, one sceGxmSetVertexStream a draw. mina_pack_mode(): 1 one stream;
 * MINA_NO_PACK=1 0 (vitaGL's way); MINA_PACK_AB=1 by turns of MINA_GXD_TURN frames (a stream each,
 * one stream). MINA_VERIFY_PACK=1: at each of those draws vitaGL tells (mina_pack_ref) what each
 * attribute would read a stream an attribute (the address, the stride, the index source, its
 * format, size and register); at sceGxmDraw that is compared with what it reads: the attributes and
 * streams the bound vertex program was made with (kept at sceGxmShaderPatcherCreateVertexProgram)
 * and the addresses the streams were set to. */
int g_pack_ab;
int mina_pack_verify;
static int pack_mode_ = -1;
uint32_t g_pack_draws, g_pack_one;              /* the draws that told, those with one stream */
int mina_pack_mode(void)
{
    if (pack_mode_ < 0) {
        const char *e = getenv("MINA_NO_PACK"), *ab = getenv("MINA_PACK_AB");
        mina_pack_verify = getenv("MINA_VERIFY_PACK") != NULL;
        g_pack_ab = ab && *ab && *ab != '0';
        pack_mode_ = e && *e && *e != '0' ? 0 : 1;
        if (gxd_mode < 0)
            init();
        rt_log("[pack] packed attributes %s%s\n", !pack_mode_ ? "a stream each (MINA_NO_PACK)" : g_pack_ab ? "by turns (MINA_PACK_AB: a stream each, one)" : "through one stream",
               mina_pack_verify ? "; checked (MINA_VERIFY_PACK)" : "");
    }
    if (pack_mode_ && g_pack_ab)
        return turn_bit;
    return pack_mode_;
}
/* the vertex programs' layouts, by address */
enum { PL = 512 };
typedef struct {
    const SceGxmVertexProgram *p;
    SceGxmShaderPatcherId id;
    uint8_t na, ns;
    SceGxmVertexAttribute at[16];
    SceGxmVertexStream st[16];
} Layout;
static Layout pl[PL];
static Layout *pl_find(const SceGxmVertexProgram *p, int add)
{
    uint32_t h = ((uint32_t)p >> 4) * 2654435761u >> 23;      /* 9 bits */
    for (int k = 0; k < PL; k++, h = (h + 1) & (PL - 1)) {
        if (pl[h].p == p)
            return &pl[h];
        if (!pl[h].p)
            return add ? &pl[h] : NULL;
    }
    return NULL;
}
typedef struct {
    uint32_t addr, stride, src, fmt, comps, reg;
} Fetch;
static Fetch pk_ref[16];
static int pk_ref_n = -1;
static uint64_t pk_checked, pk_attrs, pk_bad, pk_unknown;
void mina_pack_ref(const SceGxmVertexAttribute *at, const SceGxmVertexStream *st, int n, void *const *bases)
{
    g_pack_draws++;
    if (n > 16)
        n = 16;
    for (int i = 0; i < n; i++)
        pk_ref[i] = (Fetch){ (uint32_t)bases[i] + at[i].offset, st[i].stride, st[i].indexSource, at[i].format,
                             at[i].componentCount, at[i].regIndex };
    pk_ref_n = n;
}
static void pack_check(void)
{
    if (pk_ref_n < 0)
        return;
    const Layout *l = pl_find(pk_vprog, 0);
    if (!l || l->na != pk_ref_n) {
        if (pk_unknown++ < 4)
            rt_log("[verify] pack: vertex program %p %s\n", (const void *)pk_vprog, l ? "with another attribute count" : "not seen made");
    } else {
        pk_checked++;
        if (l->ns == 1)
            g_pack_one++;
        for (int i = 0; i < l->na; i++) {
            const SceGxmVertexAttribute *a = &l->at[i];
            const int s = a->streamIndex;
            const Fetch f = { (uint32_t)pk_stream[s & 15] + a->offset, l->st[s & 15].stride, l->st[s & 15].indexSource,
                              a->format, a->componentCount, a->regIndex };
            pk_attrs++;
            if (s >= l->ns || memcmp(&f, &pk_ref[i], sizeof f)) {
                if (pk_bad++ < 8)
                    rt_log("[verify] pack: draw %llu attribute %d reads %08x stride %u (stream %d), vitaGL's way %08x stride %u\n",
                           (unsigned long long)pk_checked, i, (unsigned)f.addr, (unsigned)f.stride, s, (unsigned)pk_ref[i].addr,
                           (unsigned)pk_ref[i].stride);
            }
        }
    }
    pk_ref_n = -1;
    if ((pk_checked & 8191) == 0 && pk_checked)
        rt_log("[verify] pack: %llu draws checked (%llu attributes, %llu with one stream), %llu differ; %llu with a program not known\n",
               (unsigned long long)pk_checked, (unsigned long long)pk_attrs, (unsigned long long)g_pack_one,
               (unsigned long long)pk_bad, (unsigned long long)pk_unknown);
}
/* The vertex programs: sceGxmShaderPatcherCreateVertexProgram's calls (vitaGL's table missed),
 * the programs it gave (by address: [0] several streams, [1] one), those past the table (PL) */
uint32_t g_vp_creates, g_vp_programs[2], g_vp_untracked;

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
    if (pack_mode_ < 0)
        (void)mina_pack_mode();
    const int r = sceGxmShaderPatcherCreateVertexProgram(sp, id, at, na, st, ns, out);
    g_vp_creates++;
    if (r == 0 && out && *out && na <= 16 && ns <= 16) {
        Layout *l = pl_find(*out, 1);
        if (!l)
            g_vp_untracked++;
        else {
            if (l->p != *out)
                g_vp_programs[ns == 1]++;
            l->p = *out;
            l->id = id;
            l->na = (uint8_t)na;
            l->ns = (uint8_t)ns;
            memcpy(l->at, at, na * sizeof *at);
            memcpy(l->st, st, ns * sizeof *st);
        }
    }
    return r;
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
    g_gxd_vpm_gen++;
    return sceGxmShaderPatcherForceUnregisterProgram(sp, id);
}
/* MINA_VERIFY_VPM: at a draw the memo serves, what vitaGL picks all the same */
void mina_vpm_check(const SceGxmVertexProgram *memo, int memo_one, const SceGxmVertexProgram *made, int made_one)
{
    vpm_checked++;
    if ((memo != made || memo_one != made_one) && vpm_bad++ < 8)
        rt_log("[verify] vpm: draw %llu: the memo's program %p (%s stream), vitaGL's %p (%s)\n",
               (unsigned long long)vpm_checked, (const void *)memo, memo_one ? "one" : "a stream an attribute",
               (const void *)made, made_one ? "one" : "a stream an attribute");
    if ((vpm_checked & 65535) == 0)
        rt_log("[verify] vpm: %llu draws checked, %llu differ\n", (unsigned long long)vpm_checked,
               (unsigned long long)vpm_bad);
}

/* MINA_VERIFY_VBO: the address a packed attribute in a buffer reads its first vertex from (the
 * stream's and its offset, as set) against the buffer's and the attribute's offset in it (GL's) */
void mina_vbo_check(uint32_t want, uint32_t got)
{
    vbo_checked++;
    if (want != got && vbo_bad++ < 8)
        rt_log("[verify] vbo: attribute %llu reads at %08x, its bytes are at %08x\n", (unsigned long long)vbo_checked,
               (unsigned)got, (unsigned)want);
    if ((vbo_checked & 65535) == 0)
        rt_log("[verify] vbo: %llu attributes checked, %llu differ\n", (unsigned long long)vbo_checked,
               (unsigned long long)vbo_bad);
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
    if (mina_pack_verify)
        pack_check();
    return sceGxmDraw(c, pt, it, ix, n);
}
int gxd_DrawInstanced(SceGxmContext *c, SceGxmPrimitiveType pt, SceGxmIndexFormat it, const void *ix, unsigned int n,
                      unsigned int wrap)
{
    if (verifying()) {
        same_ctx(c);
        verify_draw();
    }
    if (mina_pack_verify)
        pack_check();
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
