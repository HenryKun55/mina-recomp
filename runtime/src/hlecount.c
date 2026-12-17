/* MINA_HLECOUNT (cmake, off; a measurement): every call into the system's libraries (the SDK's
 * import stubs listed in runtime/hlecount.txt, linked with --wrap) counted for the renderer and
 * the game thread, and the calls marked "t" there also timed. Each wrapper (ARM, no stack of its
 * own beyond 12 bytes it gives back) tells the threads apart by TPIDRURO and branches on to the
 * import, so the arguments, the stack and the return are the import's own. MINA_BREAKDOWN logs
 * the counts per presented frame (hle_report, called by the renderer at its report). */
#if defined(__vita__) && defined(MINA_HLECOUNT)
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <psp2/gxm.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>
#include "runtime.h"

uint32_t g_hle_tp[2];                          /* TPIDRURO of the renderer, of the game thread */
uint32_t g_hle_n[2][1024];

static const char *const hle_names[] = {
#define HLE(i, n) #n,
#define HLE_T(i, n) #n,
#include "hlecount_list.h"
#undef HLE
#undef HLE_T
    "(c)__getreent",                           /* not an import: the C library's, which asks for the TLS */
    "(c)free",
    "(c)free(NULL)",
    "(c)vitasdk_get_tls_data",                 /* (pthread-embedded's TLS: pthread_getspecific / setspecific) */
    "(c)vitasdk_get_pthread_data",
    "(c)pthread_getspecific",
    "(c)pthread_self",
    "(c)getenv",
    "(c)snprintf",
};
enum {
    HLE_COUNT = sizeof hle_names / sizeof hle_names[0],
    HLE_GETREENT = HLE_COUNT - 9,
    HLE_FREE,
    HLE_FREE0,
    HLE_TLSDATA,
    HLE_PTHDATA,
    HLE_GETSPEC,
    HLE_SELF,
    HLE_GETENV,
    HLE_SNPRINTF
};

/* the renderer's (and, for the C library's calls, the game thread's) calls by call site (the
 * return address): an open-addressed table each */
enum { SITES = 4096 };
static uint32_t site_lr[2][SITES], site_i[2][SITES], site_n[2][SITES], site_prev[2][SITES];
static void hle_rec_k(int w, uint32_t lr, uint32_t i)
{
    g_hle_n[w][i]++;
    uint32_t h = (lr * 2654435761u) >> 20;
    for (int k = 0; k < 64; k++, h = (h + 1) & (SITES - 1)) {
        if (site_lr[w][h] == lr && site_i[w][h] == i) {
            site_n[w][h]++;
            return;
        }
        if (!site_lr[w][h]) {
            site_lr[w][h] = lr;
            site_i[w][h] = i;
            site_n[w][h] = 1;
            return;
        }
    }
}
void hle_rec(uint32_t lr, uint32_t i) { hle_rec_k(0, lr, i); }
#define S_(x) #x
#define S(x) S_(x)
#define HLE(i, n)                                                                                   \
    __asm__(".text\n.arm\n.align 2\n.global __wrap_" #n "\n.type __wrap_" #n ", %function\n"         \
            "__wrap_" #n ":\n"                                                                      \
            "  push {r0, r1, r2}\n"                                                                 \
            "  mrc p15, 0, r0, c13, c0, 3\n"                                                        \
            "  ldr r2, =g_hle_tp\n"                                                                 \
            "  ldr r1, [r2]\n"                                                                      \
            "  cmp r0, r1\n"                                                                        \
            "  beq 4f\n"                                                                            \
            "  ldr r1, [r2, #4]\n"                                                                  \
            "  cmp r0, r1\n"                                                                        \
            "  bne 3f\n"                                                                            \
            "  ldr r2, =g_hle_n + 4096\n"                                                           \
            "2:ldr r0, [r2, #" S(i) " * 4]\n"                                                       \
            "  add r0, r0, #1\n"                                                                    \
            "  str r0, [r2, #" S(i) " * 4]\n"                                                       \
            "3:pop {r0, r1, r2}\n"                                                                  \
            "  b __real_" #n "\n"                                                                   \
            "4:pop {r0, r1, r2}\n"                                                                  \
            "  push {r0, r1, r2, r3, r12, lr}\n"                                                    \
            "  mov r0, lr\n"                                                                        \
            "  mov r1, #" S(i) "\n"                                                                 \
            "  bl hle_rec\n"                                                                        \
            "  pop {r0, r1, r2, r3, r12, lr}\n"                                                     \
            "  b __real_" #n "\n"                                                                   \
            "  .ltorg\n");
#define HLE_T(i, n)
#include "hlecount_list.h"
#undef HLE
#undef HLE_T

static inline uint32_t tp(void)
{
    uint32_t v;
    __asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(v));
    return v;
}
extern SceUInt64 __real_sceKernelGetProcessTimeWide(void);
/* the timed ones: the time inside them, renderer / game thread */
uint64_t g_hle_us[2][1024];
static inline int who(void)
{
    const uint32_t t = tp();
    return t == g_hle_tp[0] ? 0 : t == g_hle_tp[1] ? 1 : -1;
}
#define TIMED(idx, call)                                                                            \
    const int w_ = who();                                                                           \
    if (w_ < 0)                                                                                     \
        return call;                                                                                \
    const uint64_t t0_ = __real_sceKernelGetProcessTimeWide();                                     \
    const int r_ = call;                                                                            \
    g_hle_us[w_][idx] += __real_sceKernelGetProcessTimeWide() - t0_;                               \
    if (w_ == 0)                                                                                    \
        hle_rec((uint32_t)__builtin_return_address(0), idx);                                        \
    else                                                                                            \
        g_hle_n[w_][idx]++;                                                                         \
    return r_;

enum {
#define HLE(i, n) HI_##n = i,
#define HLE_T(i, n) HI_##n = i,
#include "hlecount_list.h"
#undef HLE
#undef HLE_T
};
int __real_sceGxmBeginScene(SceGxmContext *, unsigned int, const SceGxmRenderTarget *, const SceGxmValidRegion *,
                            SceGxmSyncObject *, SceGxmSyncObject *, const SceGxmColorSurface *,
                            const SceGxmDepthStencilSurface *);
int __wrap_sceGxmBeginScene(SceGxmContext *c, unsigned int f, const SceGxmRenderTarget *rt, const SceGxmValidRegion *vr,
                            SceGxmSyncObject *vs, SceGxmSyncObject *fs, const SceGxmColorSurface *cs,
                            const SceGxmDepthStencilSurface *ds)
{
    TIMED(HI_sceGxmBeginScene, __real_sceGxmBeginScene(c, f, rt, vr, vs, fs, cs, ds))
}
int __real_sceGxmEndScene(SceGxmContext *, const SceGxmNotification *, const SceGxmNotification *);
int __wrap_sceGxmEndScene(SceGxmContext *c, const SceGxmNotification *v, const SceGxmNotification *f)
{
    TIMED(HI_sceGxmEndScene, __real_sceGxmEndScene(c, v, f))
}
int __real_sceGxmDisplayQueueAddEntry(SceGxmSyncObject *, SceGxmSyncObject *, const void *);
int __wrap_sceGxmDisplayQueueAddEntry(SceGxmSyncObject *o, SceGxmSyncObject *n, const void *d)
{
    TIMED(HI_sceGxmDisplayQueueAddEntry, __real_sceGxmDisplayQueueAddEntry(o, n, d))
}
int __real_sceKernelWaitSema(SceUID, int, SceUInt *);
int __wrap_sceKernelWaitSema(SceUID s, int n, SceUInt *t)
{
    TIMED(HI_sceKernelWaitSema, __real_sceKernelWaitSema(s, n, t))
}
int __real_sceGxmNotificationWait(const SceGxmNotification *);
int __wrap_sceGxmNotificationWait(const SceGxmNotification *n)
{
    TIMED(HI_sceGxmNotificationWait, __real_sceGxmNotificationWait(n))
}
int __real_sceKernelLockLwMutex(SceKernelLwMutexWork *, int, unsigned int *);
int __wrap_sceKernelLockLwMutex(SceKernelLwMutexWork *m, int n, unsigned int *t)
{
    TIMED(HI_sceKernelLockLwMutex, __real_sceKernelLockLwMutex(m, n, t))
}

struct _reent;
struct _reent *__real___getreent(void);
struct _reent *__wrap___getreent(void)
{
    const int w = who();
    if (w >= 0)
        hle_rec_k(w, (uint32_t)__builtin_return_address(0), HLE_GETREENT);
    struct _reent *mina_getreent(void);
    return mina_getreent();
}
void __real_free(void *);
void __wrap_free(void *p)
{
    const int w = who();
    if (w >= 0)
        hle_rec_k(w, (uint32_t)__builtin_return_address(0), p ? HLE_FREE : HLE_FREE0);
    __real_free(p);
}
void *__real_vitasdk_get_tls_data(void *);
void *__wrap_vitasdk_get_tls_data(void *t)
{
    const int w = who();
    if (w >= 0)
        hle_rec_k(w, (uint32_t)__builtin_return_address(0), HLE_TLSDATA);
    return __real_vitasdk_get_tls_data(t);
}
void *__real_vitasdk_get_pthread_data(void *);
void *__wrap_vitasdk_get_pthread_data(void *t)
{
    const int w = who();
    if (w >= 0)
        hle_rec_k(w, (uint32_t)__builtin_return_address(0), HLE_PTHDATA);
    return __real_vitasdk_get_pthread_data(t);
}
void *__real_pthread_getspecific(unsigned);
void *__wrap_pthread_getspecific(unsigned k)
{
    const int w = who();
    if (w >= 0)
        hle_rec_k(w, (uint32_t)__builtin_return_address(0), HLE_GETSPEC);
    return __real_pthread_getspecific(k);
}
char *__real_getenv(const char *);
char *__wrap_getenv(const char *n)
{
    const int w = who();
    if (w >= 0)
        hle_rec_k(w, (uint32_t)__builtin_return_address(0), HLE_GETENV);
    return __real_getenv(n);
}
#include <stdarg.h>
int __wrap_snprintf(char *o, size_t n, const char *f, ...)
{
    const int w = who();
    if (w >= 0)
        hle_rec_k(w, (uint32_t)__builtin_return_address(0), HLE_SNPRINTF);
    va_list ap;
    va_start(ap, f);
    const int r = vsnprintf(o, n, f, ap);
    va_end(ap);
    return r;
}
unsigned __real_pthread_self(void);
unsigned __wrap_pthread_self(void)
{
    const int w = who();
    if (w >= 0)
        hle_rec_k(w, (uint32_t)__builtin_return_address(0), HLE_SELF);
    unsigned mina_pthread_self(void);
    return mina_pthread_self();
}
void hle_set_thread(int k)
{
    g_hle_tp[k] = tp();
    rt_log("[hle] %s: TPIDRURO 0x%08x\n", k ? "game thread" : "renderer", (unsigned)g_hle_tp[k]);
}

/* the calls per presented frame since the last report, the most first */
void hle_report(int frames)
{
    static uint32_t prev[2][1024];
    static uint64_t prev_us[2][1024];
    for (int k = 0; k < 2; k++) {
        uint32_t d[HLE_COUNT];
        uint64_t du[HLE_COUNT];
        int idx[HLE_COUNT], m = 0;
        uint64_t total = 0;
        for (int i = 0; i < HLE_COUNT; i++) {
            d[i] = g_hle_n[k][i] - prev[k][i];
            du[i] = g_hle_us[k][i] - prev_us[k][i];
            prev[k][i] = g_hle_n[k][i];
            prev_us[k][i] = g_hle_us[k][i];
            total += d[i];
            if (d[i])
                idx[m++] = i;
        }
        for (int a = 1; a < m; a++)
            for (int b = a; b > 0 && d[idx[b]] > d[idx[b - 1]]; b--) {
                const int t = idx[b];
                idx[b] = idx[b - 1];
                idx[b - 1] = t;
            }
        char line[2048];
        int o = snprintf(line, sizeof line, "[hle] %s per presented frame: %.1f calls =", k ? "game thread" : "renderer",
                         total / (double)frames);
        for (int j = 0; j < m && o < (int)sizeof line - 80; j++) {
            const int i = idx[j];
            o += snprintf(line + o, sizeof line - o, " %s %.1f", hle_names[i] + 3, d[i] / (double)frames);
            if (du[i])
                o += snprintf(line + o, sizeof line - o, " (%.2f ms)", du[i] / 1000.0 / frames);
            o += snprintf(line + o, sizeof line - o, ",");
        }
        rt_log("%s\n", line);
    }
    /* each thread's 60 busiest call sites (the game thread: the C library's calls only) */
    for (int w = 0; w < 2; w++) {
        static uint32_t d[SITES];
        int top[60], m = 0;
        for (int h = 0; h < SITES; h++) {
            d[h] = site_n[w][h] - site_prev[w][h];
            site_prev[w][h] = site_n[w][h];
        }
        for (int j = 0; j < 60; j++) {
            int b = -1;
            for (int h = 0; h < SITES; h++) {
                int used = 0;
                for (int q = 0; q < m; q++)
                    used |= top[q] == h;
                if (!used && d[h] && (b < 0 || d[h] > d[b]))
                    b = h;
            }
            if (b < 0)
                break;
            top[m++] = b;
        }
        char line[3072];
        int o = snprintf(line, sizeof line, "[hle] %s's call sites per presented frame:", w ? "game thread" : "renderer");
        for (int j = 0; j < m && o < (int)sizeof line - 80; j++)
            o += snprintf(line + o, sizeof line - o, " %08x %s %.1f,", (unsigned)site_lr[w][top[j]],
                          hle_names[site_i[w][top[j]]] + 3, d[top[j]] / (double)frames);
        rt_log("%s\n", line);
    }
}
#else
void hle_set_thread(int k) { (void)k; }
void hle_report(int frames) { (void)frames; }
#endif
