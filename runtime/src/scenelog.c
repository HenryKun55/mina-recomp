/* MINA_SCENELOG=K (Vita): every K-th presented frame, the GXM scenes our GL calls make, as vitaGL
 * starts them (a draw or clear into another framebuffer than the last one, or after
 * vglRestartScene): one line per frame, each scene with its framebuffer, the viewport its first
 * draw had, its draws and clears. For matching Vita3K's GPU model (GPU_LOG=2) scene by scene.
 * The GL calls are wrapped at link time (CMakeLists.txt: --wrap). */
#if defined(__vita__)
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vitaGL.h>
#include "runtime.h"

void __real_glBindFramebuffer(GLenum target, GLuint fb);
void __real_glViewport(GLint x, GLint y, GLsizei w, GLsizei h);
void __real_vglRestartScene(void);
void __real_glDrawArrays(GLenum mode, GLint first, GLsizei count);
void __real_glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *idx);
void __real_glDrawArraysInstanced(GLenum mode, GLint first, GLsizei count, GLsizei n);
void __real_glDrawElementsInstanced(GLenum mode, GLsizei count, GLenum type, const void *idx, GLsizei n);
void __real_glClear(GLbitfield mask);

static int every = -1, logging;
static GLuint active, in_use;
static int dirty, vp_w, vp_h, vp_pending;
static char line[2048];
static int len, draws, clears;

static void scene_close(void)
{
    if ((draws || clears) && len < (int)sizeof line - 48)
        len += snprintf(line + len, sizeof line - len, " %ud %uc |", draws, clears);
    draws = clears = 0;
}
static void scene_note(int is_clear)
{
    if (!logging)
        return;
    if (active != in_use || dirty) {
        scene_close();
        in_use = active;
        dirty = 0;
        if (len < (int)sizeof line - 48)
            len += snprintf(line + len, sizeof line - len, " %s%x %dx%d:", active ? "fb" : "screen", (unsigned)active,
                            vp_w, vp_h);
    }
    if (is_clear)
        clears++;
    else
        draws++;
}

/* MINA_VGLCOUNT=1: the renderer's instructions in vitaGL's glDraw* (its own code and what it calls
 * of ours: gxd.c, memcpy; not the imports' work, which the count leaves out), by Vita3K's count
 * (v3k_icount, an import each side of the call), and the sceGxmSetVertexStream vitaGL asks for
 * (gxd.c's count: before gxd leaves any out), by the A/B turn of the frame (MINA_GXD_AB,
 * MINA_PACK_AB: turn 0, turn 1), logged every 300 frames */
static int vglc = -1;
static uint64_t vgl_ic[2], vgl_n[2];
extern uint64_t g_gxd_streams[4];
extern uint32_t g_gxd_frame;
int gxd_turn_of(uint32_t frame);
static inline int vglc_on(void)
{
    if (vglc < 0)
    {
        extern int g_gxd_count;
        vglc = g_gxd_count = getenv("MINA_VGLCOUNT") != NULL && v3k_icount_on();
    }
    return vglc;
}
#define VGL_COUNTED(call)                                                                          \
    do {                                                                                           \
        if (vglc_on()) {                                                                           \
            const int k_ = gxd_turn_of(g_gxd_frame);                                               \
            const uint64_t a_ = v3k_icount();                                                      \
            call;                                                                                  \
            vgl_ic[k_] += v3k_icount() - a_;                                                       \
            vgl_n[k_]++;                                                                           \
        } else                                                                                     \
            call;                                                                                  \
    } while (0)

/* MINA_VGLMARKS=1 (with MINA_VGLCOUNT): the instructions between the marks in vitaGL's
 * _glDrawElements_CustomShadersIMPL (runtime/vitagl/vglcount-marks.patch), summed by the later
 * mark (1 textures and fragment program, 2 the attributes' layout, 3 the highest index, 4 the
 * attributes' data, 5 index sources, 6 the vertex program, 7 uniforms, 8 streams), by A/B turn.
 * Each mark is an import and some instructions: an empty stretch (MINA_VGLMARKS=2 marks twice at
 * 8, the second's count in 9) is what a mark adds. Within the first: 10 the fragment program,
 * 11 a fragment texture unit's work, 12 its sceGxmSetFragmentTexture (through gxd), 1 the rest.
 * Within the vertex program's: 13 the packed stream's decision, 14 vglCreateVertexProgram, 6 its
 * sceGxmSetVertexProgram (through gxd) */
int mina_vgl_marks;
static uint64_t mk_ic[2][18], mk_c[2][18], mk_n[2], mk_last;
uint32_t mina_ubo_draws;
void mina_vgl_mark(int k)
{
    const uint64_t t = v3k_icount();
    const int turn = gxd_turn_of(g_gxd_frame);
    if (k == 0)
        mk_n[turn]++;
    else
        mk_ic[turn][k] += t - mk_last, mk_c[turn][k]++;
    mk_last = t;
    if (k == 8 && mina_vgl_marks == 2) {
        const uint64_t t2 = v3k_icount();
        mk_ic[turn][9] += t2 - mk_last;
        mk_last = t2;
    }
}

/* metal_present: a frame ends */
void scenelog_frame(int frame)
{
    if (vglc < 0 && frame == 1) {
        (void)vglc_on();
        const char *m = getenv("MINA_VGLMARKS");
        mina_vgl_marks = vglc > 0 && m ? atoi(m) : 0;
    }
    if (vglc > 0 && mina_vgl_marks && frame % 300 == 0) {
        for (int t = 0; t < 2; t++) {
            const double n = mk_n[t] ? (double)mk_n[t] : 1;
            rt_log("[vgl] turn %d, glDrawElements' stages a draw (%llu draws): textures %.0f, layout %.0f, top index %.0f, "
                   "data %.0f, index sources %.0f, vertex program %.0f, uniforms %.0f, streams %.0f; a mark %.0f\n", t,
                   (unsigned long long)mk_n[t], mk_ic[t][1] / n, mk_ic[t][2] / n, mk_ic[t][3] / n, mk_ic[t][4] / n,
                   mk_ic[t][5] / n, mk_ic[t][6] / n, mk_ic[t][7] / n, mk_ic[t][8] / n, mk_ic[t][9] / n);
            const double u = mk_c[t][12] ? (double)mk_c[t][12] : 1;
            rt_log("[vgl] turn %d, the first stage: fragment program %.0f a draw; %.2f fragment textures a draw, each %.0f "
                   "before its sceGxmSetFragmentTexture and %.0f in it; the rest %.0f a draw\n", t, mk_ic[t][10] / n,
                   mk_c[t][12] / n, mk_ic[t][11] / u, mk_ic[t][12] / u, mk_ic[t][1] / n);
            {
                extern uint32_t vgl_dbg_copies[4], vgl_dbg_bytes[4];
                const double v = mk_c[t][15] ? (double)mk_c[t][15] : 1, f = mk_c[t][17] ? (double)mk_c[t][17] : 1;
                rt_log("[vgl] turn %d, uniforms: %.2f vertex buffers a draw, reserve %.0f, copy %.0f (%.0f bytes); %.2f fragment, "
                       "reserve %.0f; the fragment copy and the rest %.0f a draw (%.0f bytes); %u draws with uniform blocks\n", t,
                       mk_c[t][15] / n, mk_ic[t][15] / v, mk_ic[t][16] / v,
                       vgl_dbg_copies[2] ? (double)vgl_dbg_bytes[2] / vgl_dbg_copies[2] : 0, mk_c[t][17] / n, mk_ic[t][17] / f,
                       mk_ic[t][7] / n, vgl_dbg_copies[3] ? (double)vgl_dbg_bytes[3] / vgl_dbg_copies[3] : 0, mina_ubo_draws);
            }
            rt_log("[vgl] turn %d, the vertex program stage: the packed stream's decision %.0f, vglCreateVertexProgram %.0f, "
                   "sceGxmSetVertexProgram %.0f a draw\n", t, mk_ic[t][13] / n, mk_ic[t][14] / n, mk_ic[t][6] / n);
        }
    }
    if (vglc > 0 && frame % 300 == 0) {
        double d[2];
        for (int k = 0; k < 2; k++)
            d[k] = vgl_n[k] ? (double)vgl_n[k] : 1;
        rt_log("[vgl] glDraw* so far, by turns (0, 1): %.0f, %.0f instructions a draw; %.2f, %.2f vertex streams asked, %.2f, %.2f made "
               "a draw (%llu, %llu draws)\n", vgl_ic[0] / d[0], vgl_ic[1] / d[1], g_gxd_streams[0] / d[0],
               g_gxd_streams[1] / d[1], g_gxd_streams[2] / d[0], g_gxd_streams[3] / d[1], (unsigned long long)vgl_n[0], (unsigned long long)vgl_n[1]);
        extern uint32_t g_vp_creates, g_vp_programs[2], g_vp_untracked;
        rt_log("[vgl] vertex programs: %u asked of the shader patcher, %u programs (%u with one stream, %u past the table)\n",
               g_vp_creates, g_vp_programs[0] + g_vp_programs[1], g_vp_programs[1], g_vp_untracked);
    }
    if (every < 0) {
        const char *v = getenv("MINA_SCENELOG");
        every = v ? atoi(v) : 0;
    }
    if (logging) {
        scene_close();
        rt_log("[scene] frame %d:%s\n", frame - 1, line);
    }
    logging = every > 0 && frame % every == 0;
    len = 0;
    line[0] = 0;
    dirty = 1;           /* the display's scene ends at the swap */
}

void __wrap_glBindFramebuffer(GLenum target, GLuint fb)
{
    if (target != GL_READ_FRAMEBUFFER) {
        active = fb;
        vp_pending = 1;
    }
    __real_glBindFramebuffer(target, fb);
}
void __wrap_glViewport(GLint x, GLint y, GLsizei w, GLsizei h)
{
    if (vp_pending) {
        vp_w = w;
        vp_h = h;
        vp_pending = 0;
    }
    __real_glViewport(x, y, w, h);
}
void __wrap_vglRestartScene(void)
{
    dirty = 1;
    __real_vglRestartScene();
}
void __wrap_glDrawArrays(GLenum mode, GLint first, GLsizei count)
{
    scene_note(0);
    VGL_COUNTED(__real_glDrawArrays(mode, first, count));
}
void __wrap_glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *idx)
{
    scene_note(0);
    VGL_COUNTED(__real_glDrawElements(mode, count, type, idx));
}
void __wrap_glDrawArraysInstanced(GLenum mode, GLint first, GLsizei count, GLsizei n)
{
    scene_note(0);
    VGL_COUNTED(__real_glDrawArraysInstanced(mode, first, count, n));
}
void __wrap_glDrawElementsInstanced(GLenum mode, GLsizei count, GLenum type, const void *idx, GLsizei n)
{
    scene_note(0);
    VGL_COUNTED(__real_glDrawElementsInstanced(mode, count, type, idx, n));
}
void __wrap_glClear(GLbitfield mask)
{
    scene_note(1);
    __real_glClear(mask);
}
#endif
