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

/* metal_present: a frame ends */
void scenelog_frame(int frame)
{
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
    __real_glDrawArrays(mode, first, count);
}
void __wrap_glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *idx)
{
    scene_note(0);
    __real_glDrawElements(mode, count, type, idx);
}
void __wrap_glDrawArraysInstanced(GLenum mode, GLint first, GLsizei count, GLsizei n)
{
    scene_note(0);
    __real_glDrawArraysInstanced(mode, first, count, n);
}
void __wrap_glDrawElementsInstanced(GLenum mode, GLsizei count, GLenum type, const void *idx, GLsizei n)
{
    scene_note(0);
    __real_glDrawElementsInstanced(mode, count, type, idx, n);
}
void __wrap_glClear(GLbitfield mask)
{
    scene_note(1);
    __real_glClear(mask);
}
#endif
