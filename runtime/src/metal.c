/*
 * Metal on OpenGL. See runtime/include/metal_gl.h for the model.
 *
 * Encoders execute GL immediately (holding the GPU lock from creation to
 * endEncoding); command buffers only run their completion handlers and
 * present their drawable at commit.
 */
#include <ctype.h>
#include "metal_gl.h"
#include <arm_neon.h>
#if defined(__vita__)
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#endif

#include <SDL.h>
#include <pthread.h>
#include <malloc.h>
#include <string.h>

SDL_Window *sdl_main_window(void);
SDL_GLContext sdl_gl_context(void);
const char *ns_cstr(uint64_t s);
uint64_t ns_string_auto(const char *s);
uint64_t ns_array_new(void);
void ns_array_add(uint64_t arr, uint64_t item);

/* ---- GPU lock -------------------------------------------------------------------- */

static pthread_mutex_t gpu_mutex = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static pthread_t gl_owner;
static int gl_owned;
static SDL_Window *gl_window;

#if defined(__vita__)
static void stage_vram_reserve(void);
#endif
#if defined(__vita__) && !defined(MINA_NULL_GL)
/* vitaGL starts on the main thread at boot, before the game takes memory */
#include <vitashark.h>
static void shark_log(const char *msg, shark_log_level level, int line)
{
    static int n;
    if (n++ < 200)
        rt_log("[shacccg] %s (line %d): %s\n", level == SHARK_LOG_ERROR ? "error" : level == SHARK_LOG_WARNING ? "warning" : "info",
               line, msg);
}

/* The shaders compiled by vitaGL are kept (HAVE_SHADER_CACHE): a compile
 * holds the renderer 1-3 s. The VPK carries the ones a run through the game
 * made (app0:shader_cache, tools/vita/pull_shader_cache.sh); the first boot
 * copies those not on the card yet, so even the first run compiles none. */
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/io/dirent.h>
#define SHADER_CACHE "ux0:data/mina_shader_cache"
static int seed_errors;
static int shader_cache_seed(const char *from, const char *to)
{
    SceUID d = sceIoDopen(from);
    if (d < 0) {
        if (seed_errors++ < 4)
            rt_log("[shader] cache: cannot open %s (%#x)\n", from, (unsigned)d);
        return 0;
    }
    sceIoMkdir(to, 0777);
    int copied = 0;
    SceIoDirent ent;
    static uint8_t buf[64 * 1024];
    while (sceIoDread(d, &ent) > 0) {
        if (ent.d_name[0] == '.')
            continue;
        char src[256], dst[256];
        snprintf(src, sizeof src, "%s/%s", from, ent.d_name);
        snprintf(dst, sizeof dst, "%s/%s", to, ent.d_name);
        /* a directory by its mode or by its attributes (the console fills
         * the one, Vita3K the other: the first boot on the console copied
         * nothing; opening a file as a directory kills Vita3K) */
        if (SCE_S_ISDIR(ent.d_stat.st_mode) || (ent.d_stat.st_attr & SCE_SO_IFDIR)) {
            copied += shader_cache_seed(src, dst);
            continue;
        }
        SceIoStat st;
        if (sceIoGetstat(dst, &st) >= 0 && st.st_size == ent.d_stat.st_size)
            continue;
        SceUID in = sceIoOpen(src, SCE_O_RDONLY, 0);
        SceUID out = in >= 0 ? sceIoOpen(dst, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777) : -1;
        if ((in < 0 || out < 0) && seed_errors++ < 4)
            rt_log("[shader] cache: %s -> %s: %#x %#x (mode %#x attr %#x)\n", src, dst, (unsigned)in, (unsigned)out,
                   (unsigned)ent.d_stat.st_mode, (unsigned)ent.d_stat.st_attr);
        int n;
        while (out >= 0 && (n = sceIoRead(in, buf, sizeof buf)) > 0)
            sceIoWrite(out, buf, n);
        if (out >= 0)
            sceIoClose(out);
        if (in >= 0)
            sceIoClose(in);
        copied += out >= 0;
    }
    sceIoDclose(d);
    return copied;
}

/* MINA_WARM_SHADERS=1 (a run in Vita3K, then tools/vita/pull_shader_cache.sh):
 * every shader of the game compiled once, with a partner of its family
 * ("cutteranim_PALETTE.frag" with "cutteranim.vert"), and each vertex
 * shader's batching variant: the shader cache the VPK carries then holds
 * them all, and no compile ever holds the renderer. */
static void link_program(MPipeline *p);
static char *batch_vsrc(const char *src, int *rows);
static int name_family(const char *n, char *fam, size_t cap)
{
    size_t k = 0;
    while (n[k] && n[k] != '_' && n[k] != '.' && k + 1 < cap) {
        fam[k] = n[k];
        k++;
    }
    fam[k] = 0;
    return (int)k;
}
/* every _DEFINE of a (the part between the family and the extension) is in b */
static int defines_within(const char *a, const char *b)
{
    char fa[64], fb[64];
    const int la = name_family(a, fa, sizeof fa), lb = name_family(b, fb, sizeof fb);
    const char *ea = strrchr(a, '.'), *eb = strrchr(b, '.');
    if (!ea || !eb)
        return 0;
    for (const char *t = a + la; t < ea && *t == '_';) {
        const char *u = strchr(t + 1, '_');
        if (!u || u > ea)
            u = ea;
        char tok[64];
        const size_t tl = (size_t)(u - t);
        if (tl >= sizeof tok)
            return 0;
        memcpy(tok, t, tl);            /* "_PALETTE" */
        tok[tl] = 0;
        const char *hit = b + lb;
        int found = 0;
        while ((hit = strstr(hit, tok)) != NULL && hit < eb) {
            if (hit[tl] == '_' || hit + tl == eb) {
                found = 1;
                break;
            }
            hit += tl;
        }
        if (!found)
            return 0;
        t = u;
    }
    return 1;
}
static void warm_link(int vs, int fs, const char *vsrc, int rows)
{
    MPipeline t;
    memset(&t, 0, sizeof t);
    t.vs = vs;
    t.fs = fs;
    t.vsrc_override = vsrc;
    t.batch_rows = rows;
    gpu_lock();
    link_program(&t);
    if (t.vao)
        glDeleteVertexArrays(1, &t.vao);
    gpu_unlock();
}
static void warm_shaders(void)
{
    if (!g_shader_names[0] || !g_shader_names[0][0]) {
        rt_log("[warm] no shader names (air2glsl did not find them)\n");
        return;
    }
    const uint64_t t0 = sceKernelGetProcessTimeWide();
    int linked = 0, variants = 0;
    for (int i = 0; i < g_shader_count; i++) {
        char fam[64], fam2[64];
        /* (the MSAA outline: the compiler faults on it with this partner; it
         * is compiled where the pause menu first draws it) */
        if (strstr(g_shader_names[i], "_MSAA")) {
            rt_log("[warm] %s: skipped\n", g_shader_names[i]);
            continue;
        }
        name_family(g_shader_names[i], fam, sizeof fam);
        const int vert = g_shaders[i].stage == 0;
        int best = -1;
        size_t best_len = 0;
        for (int j = 0; j < g_shader_count; j++) {
            if (g_shaders[j].stage == g_shaders[i].stage)
                continue;
            name_family(g_shader_names[j], fam2, sizeof fam2);
            if (strcmp(fam, fam2))
                continue;
            const char *v = vert ? g_shader_names[i] : g_shader_names[j], *f = vert ? g_shader_names[j] : g_shader_names[i];
            const int fits = defines_within(v, f);
            if (best < 0 || (fits && (vert ? best_len == 0 : strlen(v) > best_len))) {
                best = j;
                best_len = fits ? (vert ? 1 : strlen(v)) : 0;
            }
        }
        if (best < 0) {
            rt_log("[warm] %s: no partner\n", g_shader_names[i]);
            continue;
        }
        const int vs = vert ? i : best, fs = vert ? best : i;
        warm_link(vs, fs, NULL, 0);
        linked++;
        if (vert) {
            int rows = 0;
            char *src = batch_vsrc(g_shaders[vs].glsl, &rows);
            if (src) {
                warm_link(vs, fs, src, rows);
                free(src);
                variants++;
            }
        }
        rt_log("[warm] %d/%d %s with %s\n", i + 1, g_shader_count, g_shader_names[vs], g_shader_names[fs]);
    }
    rt_log("[warm] %d pairs and %d batching variants linked in %.1f s\n", linked, variants,
           (sceKernelGetProcessTimeWide() - t0) / 1e6);
}

void metal_vita_init(void)
{
    void mem_free_report(void);
    mem_free_report();           /* before vitaGL takes its share */
    const int copied = shader_cache_seed("app0:shader_cache", SHADER_CACHE);
    /* none on the card (the copy failed): vitaGL reads the VPK's own (app0:
     * is read-only: a shader the VPK lacks is compiled each run) */
    SceIoStat ast;
    const int in_vpk = sceIoGetstat("app0:shader_cache/v2/v", &ast) >= 0;
    const int failed = in_vpk && copied == 0 && seed_errors > 0;
    const char *cache = failed ? "app0:shader_cache" : SHADER_CACHE;
    rt_log("[shader] cache: %d compiled shaders copied from the VPK (%d errors, in the vpk %d): %s\n", copied,
           seed_errors, in_vpk, cache);
    vglSetShaderCachePath(cache);
    {
        int rt_background_cores(void);
        const int bg = rt_background_cores();
        if (bg)      /* its default: any of the three cores, the game's too */
            vglSetupGarbageCollector(0x10000100, bg);
        rt_log("[thread] fourth core (CapUnlocker): %s\n", bg ? "yes" : "no");
    }
    vglInitExtended(0x800000, 960, 544, 0x1000000, SCE_GXM_MULTISAMPLE_NONE);
    shark_install_log_cb(shark_log);
    shark_set_warnings_level(SHARK_WARN_HIGH);
    if (getenv("MINA_WARM_SHADERS"))
        warm_shaders();
    static const char *names[] = { "vram", "ram", "phycont", "cdlg", "newlib" };
    for (int k = 0; k < 5; k++)
        rt_log("[vgl] %s: %.1f of %.1f MiB free\n", names[k], vglMemFree((vglMemType)k) / 1048576.0,
               vglMemTotal((vglMemType)k) / 1048576.0);
    stage_vram_reserve();
    mem_free_report();
}
#endif

uint64_t g_spk_lock_us[32], g_spk_tex_us[32];
static uint64_t spk_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}
static inline uint32_t spk_tid(void)
{
    Ctx *thread_ctx(void);
    Ctx *tc = thread_ctx();
    return tc && tc->thread_id < 32 ? tc->thread_id : 0;
}
/* Textures made while another thread holds the GPU lock (the renderer, for a whole frame)
 * wait here for their GL texture: made by the next thread that takes the lock, before it
 * does anything else (GL is used only under the lock). The game thread made them itself
 * and waited: hub_overworld_south's animation frames (ycCutterAnimFrame::InitTexture),
 * ~700 ms in 30 s, up to tens of ms at once. MINA_TEX_SYNC=1: made at once, as before. */
static void tex_create_gl(MTexture *t);
#define TEXQ_MAX 512
static MTexture *texq[TEXQ_MAX];
static int ntexq, texq_draining;
static pthread_mutex_t texq_lock = PTHREAD_MUTEX_INITIALIZER;
static void texq_drain(void)          /* with the GPU lock */
{
    if (texq_draining)
        return;
    texq_draining = 1;
    for (;;) {
        pthread_mutex_lock(&texq_lock);
        MTexture *t = ntexq ? texq[--ntexq] : NULL;
        pthread_mutex_unlock(&texq_lock);
        if (!t)
            break;
        tex_create_gl(t);
    }
    texq_draining = 0;
}
/* MINA_LOCKSITES=1: where threads waited for the GPU lock (host return addresses), every 30 s */
static struct { const void *ra; uint32_t tid; uint64_t us; uint32_t n; } locksite[64];
static int locksites = -1;
static void locksite_note(const void *ra, uint32_t tid, uint64_t us)
{
    for (int i = 0; i < 64; i++) {
        if (locksite[i].ra == ra && locksite[i].tid == tid) {
            locksite[i].us += us;
            locksite[i].n++;
            return;
        }
        if (!locksite[i].ra) {
            locksite[i].ra = ra;
            locksite[i].tid = tid;
            locksite[i].us = us;
            locksite[i].n = 1;
            return;
        }
    }
}
void gpu_locksites_report(void)
{
    if (locksites <= 0)
        return;
    for (int i = 0; i < 64 && locksite[i].ra; i++)
        if (locksite[i].us > 20000)
            rt_log("[locksite] thread %u waited %.1f ms in %u waits at %p\n", locksite[i].tid, locksite[i].us / 1000.0,
                   locksite[i].n, locksite[i].ra);
    memset(locksite, 0, sizeof locksite);
}
/* the watchdog's view: the GPU lock's holder (its guest thread id + 1, 0x100 + 0 for a thread
 * without a guest context; 0 free) and where it took it, and where each thread waits for it */
volatile uint32_t g_gpu_owner;
void *volatile g_gpu_owner_ra;
void *volatile g_gpu_wait_ra[32];
static int gpu_depth;
void gpu_lock(void)
{
    if (pthread_mutex_trylock(&gpu_mutex) != 0) {
        const uint64_t t0 = spk_now();
        g_gpu_wait_ra[spk_tid()] = __builtin_return_address(0);
        pthread_mutex_lock(&gpu_mutex);
        g_gpu_wait_ra[spk_tid()] = NULL;
        const uint64_t dt = spk_now() - t0;
        g_spk_lock_us[spk_tid()] += dt;
        if (locksites < 0)
            locksites = getenv("MINA_LOCKSITES") != NULL;
        if (locksites)
            locksite_note(__builtin_return_address(0), spk_tid(), dt);
    }
    if (gpu_depth++ == 0) {
        Ctx *thread_ctx(void);
        g_gpu_owner = thread_ctx() ? spk_tid() + 1 : 0x100;
        g_gpu_owner_ra = __builtin_return_address(0);
    }
    if (__atomic_load_n(&ntexq, __ATOMIC_ACQUIRE))
        texq_drain();
#if defined(__vita__)
#if !defined(MINA_NULL_GL)
#endif
    return;
#endif
    SDL_Window *w = sdl_main_window();
    if (!gl_owned || !pthread_equal(gl_owner, pthread_self()) || w != gl_window) {
        gl_window = w;
        if (SDL_GL_MakeCurrent(sdl_main_window(), sdl_gl_context()) != 0)
            rt_fatal("SDL_GL_MakeCurrent: %s", SDL_GetError());
        gl_owner = pthread_self();
        gl_owned = 1;
    }
}
void gpu_unlock(void)
{
    if (--gpu_depth == 0) {
        g_gpu_owner = 0;
        g_gpu_owner_ra = NULL;
    }
    pthread_mutex_unlock(&gpu_mutex);
}

/* ---- property bags --------------------------------------------------------------------- */

static Class cls_PropBag;

static PropBag *bag(uint64_t obj) { return objc_host(obj); }

/* Interned strings: one permanent copy of each key. Insert-only, so readers need
 * no lock (an entry's string is published before its hash). */
#define INTERN_CAP 4096
static struct { uint32_t hash; const char *s; } interned[INTERN_CAP];
static pthread_mutex_t intern_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t str_hash(const char *s, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++)
        h = (h ^ (uint8_t)s[i]) * 16777619u;
    return h | 1;
}
static const char *intern_n(const char *s, size_t n)
{
    uint32_t h = str_hash(s, n);
    for (int locked = 0;; locked = 1) {
        uint32_t i = h & (INTERN_CAP - 1);
        for (uint32_t eh; (eh = __atomic_load_n(&interned[i].hash, __ATOMIC_ACQUIRE)); i = (i + 1) & (INTERN_CAP - 1))
            if (eh == h && strncmp(interned[i].s, s, n) == 0 && interned[i].s[n] == 0) {
                if (locked)
                    pthread_mutex_unlock(&intern_lock);
                return interned[i].s;
            }
        if (locked) {
            char *copy = malloc(n + 1);
            memcpy(copy, s, n);
            copy[n] = 0;
            interned[i].s = copy;
            __atomic_store_n(&interned[i].hash, h, __ATOMIC_RELEASE);
            pthread_mutex_unlock(&intern_lock);
            return copy;
        }
        pthread_mutex_lock(&intern_lock);
    }
}
static const char *intern(const char *s) { return intern_n(s, strlen(s)); }

const char *pb_key(const char *s) { return intern(s); }

/* "@<n>" and "<n>" without printf; "@0".."@63" kept */
static const char *index_key_slow(const char *prefix, uint64_t n);
static const char *index_key(const char *prefix, uint64_t n)
{
    static const char *at[64];
    if (prefix[0] == '@' && !prefix[1] && n < 64) {
        const char *k = __atomic_load_n(&at[n], __ATOMIC_ACQUIRE);
        if (!k)
            __atomic_store_n(&at[n], k = index_key_slow(prefix, n), __ATOMIC_RELEASE);
        return k;
    }
    return index_key_slow(prefix, n);
}
static const char *index_key_slow(const char *prefix, uint64_t n)
{
    char k[32], *q = k + sizeof k;
    *--q = 0;
    do
        *--q = (char)('0' + n % 10);
    while (n /= 10);
    for (size_t pl = strlen(prefix); pl; pl--)
        *--q = prefix[pl - 1];
    return intern(q);
}

static int pb_find(PropBag *b, const char *key)
{
    for (int i = 0; i < b->n; i++)
        if (b->p[i].key == key)      /* interned */
            return i;
    return -1;
}
/* bumped by every write to any bag: a reader's cache of descriptor values
 * holds while it has not changed (metal_natives.c: the pass descriptor's) */
uint32_t g_pb_gen;
static int pb_slot(PropBag *b, const char *key)
{
    g_pb_gen++;
    int i = pb_find(b, key);
    if (i >= 0)
        return i;
    if (b->n >= PB_MAX)
        rt_fatal("property bag full (%s)", key);
    i = b->n++;
    b->p[i].key = key;                   /* interned by the caller */
    b->p[i].v = 0;
    b->di[i] = -1;
    return i;
}
static double *pb_dslot(PropBag *b, int i)
{
    if (b->di[i] < 0) {
        if (b->nd >= PB_MAX_D)
            rt_fatal("property bag: too many floating-point properties (%s)", b->p[i].key);
        b->di[i] = (int8_t)b->nd++;
    }
    return b->d[b->di[i]];
}
uint64_t pb_get_k(uint64_t obj, const char *key, uint64_t def)
{
    PropBag *b = obj ? bag(obj) : NULL;
    int i = b ? pb_find(b, key) : -1;
    return i < 0 ? def : b->p[i].v;
}
double pb_getd_k(uint64_t obj, const char *key, int k, double def)
{
    PropBag *b = obj ? bag(obj) : NULL;
    int i = b ? pb_find(b, key) : -1;
    return i < 0 ? def : b->di[i] < 0 ? 0.0 : b->d[b->di[i]][k];
}
void pb_set_k(uint64_t obj, const char *key, uint64_t v)
{
    PropBag *b = bag(obj);
    b->p[pb_slot(b, key)].v = v;
}

static void bag_dealloc(void *h)
{
    PropBag *b = h;
    for (int i = 0; i < b->n; i++)
        if (b->p[i].key[0] == '@' || (b->held >> i & 1))
            objc_release_obj(b->p[i].v);
}

/* What a selector means to a bag, worked out once per selector (insert-only
 * table keyed by the selector's address, readers without a lock). */
enum { SEL_GET, SEL_SET, SEL_SET_F64, SEL_SET_F32, SEL_OTHER };
#define SELMAP_CAP 2048
static struct { uint32_t sel; uint8_t kind; int8_t child; const char *key; } selmap[SELMAP_CAP];
static pthread_mutex_t selmap_lock = PTHREAD_MUTEX_INITIALIZER;
static const char *const fp_props[] = { "clearColor", "clearDepth", "lodMinClamp", "lodMaxClamp", NULL };

static int child_of_key(const char *key);
static int sel_info_at(uint64_t sel_addr, const char **key, int *child)
{
    uint32_t a = (uint32_t)sel_addr, i = (a * 0x9E3779B1u >> 21) & (SELMAP_CAP - 1);
    for (uint32_t e; (e = __atomic_load_n(&selmap[i].sel, __ATOMIC_ACQUIRE)); i = (i + 1) & (SELMAP_CAP - 1))
        if (e == a) {
            *key = selmap[i].key;
            if (child)
                *child = selmap[i].child;
            return selmap[i].kind;
        }
    /* setFoo: / isFoo / foo */
    const char *sel = gstr(sel_addr);
    size_t n = strlen(sel);
    int kind;
    const char *k;
    if (strncmp(sel, "set", 3) == 0 && n > 4 && strchr(sel, ':') == sel + n - 1) {
        char buf[96];
        size_t kl = n - 4 < sizeof buf ? n - 4 : sizeof buf - 1;
        memcpy(buf, sel + 3, kl);
        buf[kl] = 0;
        buf[0] += ('a' - 'A') * (buf[0] >= 'A' && buf[0] <= 'Z');
        k = intern(buf);
        kind = SEL_SET;
        for (const char *const *p = fp_props; *p; p++)
            if (strcmp(*p, k) == 0)
                kind = strncmp(k, "lod", 3) == 0 ? SEL_SET_F32 : SEL_SET_F64;
    } else if (strchr(sel, ':')) {
        k = sel;
        kind = SEL_OTHER;
    } else if (strncmp(sel, "is", 2) == 0 && sel[2] >= 'A' && sel[2] <= 'Z') {
        char buf[96];
        size_t kl = n - 2 < sizeof buf ? n - 2 : sizeof buf - 1;
        memcpy(buf, sel + 2, kl);
        buf[kl] = 0;
        buf[0] += 'a' - 'A';
        k = intern(buf);
        kind = SEL_GET;
    } else {
        k = intern(sel);
        kind = SEL_GET;
    }
    pthread_mutex_lock(&selmap_lock);
    for (uint32_t e; (e = selmap[i].sel) && e != a; i = (i + 1) & (SELMAP_CAP - 1))
        ;
    const int ch = kind == SEL_GET ? child_of_key(k) : -1;
    if (!selmap[i].sel) {
        selmap[i].kind = (uint8_t)kind;
        selmap[i].child = (int8_t)ch;
        selmap[i].key = k;
        __atomic_store_n(&selmap[i].sel, a, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&selmap_lock);
    *key = k;
    if (child)
        *child = ch;
    return kind;
}
static int sel_info(uint64_t sel_addr, const char **key) { return sel_info_at(sel_addr, key, NULL); }

static int seq_left = -1;              /* MINA_SEQLOG: messages logged after a stencil REPLACE */
static void seq_log(Ctx *c, const char *where)
{
    if (seq_left < 0)
        seq_left = getenv("MINA_SEQLOG") ? 0 : -2;
    if (seq_left <= 0)
        return;
    Class *k = objc_class_of(SELF);
    if (!k || !strstr(k->name, "Stencil"))
        return;
    seq_left--;
    rt_log("[seq] %s %s %#llx %s %#llx\n", where, k ? k->name : "?", (unsigned long long)SELF, gstr(c->x[1]),
           (unsigned long long)MARG(0));
}
static int bag_debug = -1;            /* MINA_SEQLOG or MINA_BAGLOG */
static void bag_message(Ctx *c, int kind, const char *key);
/* the debug logs of a message to a bag */
static void bag_fallback_debug(Ctx *c)
{
    if (seq_left == 0 && strcmp(gstr(c->x[1]), "setDepthStencilPassOperation:") == 0 &&
        MARG(0) == 2) {
        static int once;
        if (!once++)
            seq_left = 400;
    }
    seq_log(c, "set");
    const char *key;
    int kind = sel_info(c->x[1], &key);
    PropBag *b = bag(SELF);
    {   /* MINA_BAGLOG=name: the messages to bags of classes whose name contains it */
        static const char *bl = (const char *)1;
        if (bl == (const char *)1)
            bl = getenv("MINA_BAGLOG");
        static struct { uint32_t sel; uint64_t arg; } seen[256];
        static int n;
        if (bl) {
            Class *k = objc_class_of(SELF);
            if (k && strstr(k->name, bl)) {
                int dup = 0;
                for (int i = 0; i < n && !dup; i++)
                    dup = seen[i].sel == (uint32_t)c->x[1] && seen[i].arg == MARG(0);
                if (!dup && n < 256) {
                    seen[n].sel = (uint32_t)c->x[1];
                    seen[n++].arg = MARG(0);
                    rt_log("[bag] %s %s %#llx\n", k->name, gstr(c->x[1]), (unsigned long long)MARG(0));
                }
            }
        }
    }
    (void)kind;
    (void)b;
}
/* as a Metal descriptor does, an object set is retained until it is
 * replaced or the bag goes (a function the game released after setting it
 * was still read from the descriptor) */
static void bag_set_value(PropBag *b, const char *key, uint64_t v)
{
    const int i = pb_slot(b, key);
    const uint64_t old = b->p[i].v, bit = 1ull << i;
    /* (most values are enums and sizes: no object lives in the first 64 KiB) */
    const int had = (b->held & bit) != 0, obj = v >= 0x10000 && objc_obj(v) != NULL;
    if (obj)
        objc_retain_obj(v);
    b->p[i].v = v;
    b->held = obj ? b->held | bit : b->held & ~bit;
    if (had)
        objc_release_obj(old);
}
static void bag_message(Ctx *c, int kind, const char *key)
{
    PropBag *b = bag(SELF);
    switch (kind) {
    case SEL_SET:
        bag_set_value(b, key, MARG(0));
        return;
    case SEL_SET_F64:
    case SEL_SET_F32: {
        double *d = pb_dslot(b, pb_slot(b, key));
        for (int k = 0; k < 4; k++)
            d[k] = kind == SEL_SET_F32 ? (double)c->v[k].f[0] : c->v[k].df[0];
        return;
    }
    case SEL_OTHER:
        rt_log("metal: unhandled %s on %s\n", key, objc_class_of(SELF)->name);
        RET(0);
        return;
    }
    int i = pb_find(b, key);
    RET(i < 0 ? 0 : b->p[i].v);
    if (i >= 0 && b->di[i] >= 0)
        for (int k = 0; k < 4; k++)
            c->v[k] = vset_f64(b->d[b->di[i]][k]);
}

/* children: getters that return a sub-descriptor */
typedef struct ChildDef {
    Class *owner;
    const char *key;
    Class *child;
    Class *elem;             /* for arrays */
    const char *at_key;      /* "@<key>", interned */
} ChildDef;
static ChildDef children[32];
static int nchildren;

uint64_t pb_child_at(uint64_t obj, const char *at_key, Class *cls)
{
    PropBag *b = bag(obj);
    int i = pb_find(b, at_key);
    if (i >= 0)
        return b->p[i].v;
    uint64_t ch = objc_new_object(cls);
    b->p[pb_slot(b, at_key)].v = ch;
    return ch;
}
static const char *at_key(const char *key)
{
    char k[64];
    k[0] = '@';
    size_t n = strlen(key);
    if (n > sizeof k - 2)
        n = sizeof k - 2;
    memcpy(k + 1, key, n);
    k[n + 1] = 0;
    return intern(k);
}

static int child_of_key(const char *key)
{
    for (int i = 0; i < nchildren; i++)
        if (children[i].key == key)
            return i;
    return -1;
}
/* the sub-descriptor key names on obj's class, made on first use */
static int bag_child(uint64_t obj, const char *key, int first, uint64_t *out)
{
    Obj *self_o = objc_obj_tagged(obj);
    Class *k = self_o ? self_o->cls : objc_class_of(obj);
    for (int i = first; i < nchildren; i++) {
        if (children[i].key != key)
            continue;
        for (Class *o = k; o; o = o->super)
            if (children[i].owner == o) {
                uint64_t ch = pb_child_at(obj, children[i].at_key, children[i].child);
                if (children[i].elem && !bag(ch)->n)    /* a new array */
                    pb_set(ch, "__elem", (uint64_t)(uintptr_t)children[i].elem);
                *out = ch;
                return 1;
            }
    }
    return 0;
}

/* For natives that read and write descriptors as the game's messages would
 * (metal_natives.c); keys are interned (PB_K) */
uint64_t md_get(uint64_t obj, const char *key) { return obj ? pb_get_k(obj, key, 0) : 0; }
void md_set(uint64_t obj, const char *key, uint64_t v)
{
    if (obj)
        bag_set_value(bag(obj), key, v);
}
uint64_t md_child(uint64_t obj, const char *key)
{
    uint64_t ch;
    if (!obj)
        return 0;
    return bag_child(obj, key, child_of_key(key), &ch) ? ch : pb_get_k(obj, key, 0);
}
uint64_t md_elem(uint64_t arr, uint64_t i)
{
    if (!arr)
        return 0;
    Class *elem = (Class *)(uintptr_t)pb_get(arr, "__elem", 0);
    return pb_child_at(arr, index_key("@", i), elem);
}
static uint64_t bag_hash_of(uint64_t obj, int depth);
uint64_t md_hash(uint64_t obj) { return obj ? bag_hash_of(obj, 0) : 0; }

static void bag_child_getter(Ctx *c)
{
    if (bag_debug < 0)
        bag_debug = getenv("MINA_SEQLOG") || getenv("MINA_BAGLOG");
    if (bag_debug)
        seq_log(c, "get");
    const char *key;
    int first;
    const int kind = sel_info_at(c->x[1], &key, &first);
    uint64_t ch;
    if (kind == SEL_GET && first >= 0 && bag_child(SELF, key, first, &ch)) {     /* a sub-descriptor getter */
        RET(ch);
        return;
    }
    if (bag_debug)
        bag_fallback_debug(c);
    bag_message(c, kind, key);
}

static void array_object_at(Ctx *c)
{
    Class *elem = (Class *)(uintptr_t)pb_get(SELF, "__elem", 0);
    RET(pb_child_at(SELF, index_key("@", MARG(0)), elem));
}
static void array_set_object(Ctx *c)
{
    PropBag *b = bag(SELF);
    int i = pb_slot(b, index_key("@", MARG(1)));
    objc_retain_obj(MARG(0));
    if (b->p[i].v)
        objc_release_obj(b->p[i].v);
    b->p[i].v = MARG(0);
}

/* element of a descriptor array if it exists (no creation) */
static uint64_t pb_elem(uint64_t arr, int i) { return arr ? pb_get_k(arr, index_key("@", (uint64_t)i), 0) : 0; }
#define pb_existing_child(obj, key) ((obj) ? pb_get_k(obj, PB_K("@" key), 0) : 0)

/* -hash and -isEqual: by content, as Metal's descriptors have them: the game
 * keeps one depth/stencil descriptor, changes it per draw and makes a new
 * state only when its hash changes (ycRenderDevice::DrawCall); hashed by
 * address, every draw of a pass got the state of its first one */
static uint64_t bag_hash_of(uint64_t obj, int depth)
{
    PropBag *b = bag(obj);
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < b->n; i++) {
        uint64_t v = b->p[i].v;
        if (b->p[i].key[0] == '@' && v && depth < 4)
            v = bag_hash_of(v, depth + 1);
        const uint64_t kh = (uint64_t)(uintptr_t)b->p[i].key;     /* interned */
        /* order-independent: the same properties set in another order hash the same */
        uint64_t x = (kh * 0x9E3779B97F4A7C15ull) ^ (v * 0xC2B2AE3D27D4EB4Full);
        x ^= x >> 29;
        h += x * 0xBF58476D1CE4E5B9ull;
        if (b->di[i] >= 0)
            for (int k = 0; k < 4; k++) {
                uint64_t d;
                memcpy(&d, &b->d[b->di[i]][k], 8);
                h += (d ^ kh) * 0x94D049BB133111EBull;
            }
    }
    return h;
}
static void bag_hash(Ctx *c) { RET(bag_hash_of(SELF, 0)); }
static void bag_is_equal(Ctx *c)
{
    uint64_t o = MARG(0);
    Class *a = objc_class_of(SELF), *b = o ? objc_class_of(o) : NULL;
    RET(o == SELF || (a && a == b && bag_hash_of(SELF, 0) == bag_hash_of(o, 0)));
}
static const Method bag_methods[] = { { "hash", bag_hash }, { "isEqual:", bag_is_equal }, { NULL, NULL } };
static const Method array_methods[] = {
    { "objectAtIndexedSubscript:", array_object_at }, { "setObject:atIndexedSubscript:", array_set_object },
    { NULL, NULL },
};
static Class cls_PropBag = { "MTLPropBag", "NSObject", bag_methods, NULL, sizeof(PropBag), bag_dealloc, bag_child_getter,
                              .host_zero = offsetof(PropBag, p), .poolable = 1 };
static Class cls_BagArray = { "MTLBagArray", "MTLPropBag", array_methods, NULL, 0, NULL };

#define BAG_CLASS(var, name) static Class var = { name, "MTLPropBag", NULL, NULL, 0, NULL }
BAG_CLASS(cls_TextureDesc, "MTLTextureDescriptor");
BAG_CLASS(cls_SamplerDesc, "MTLSamplerDescriptor");
BAG_CLASS(cls_DepthStencilDesc, "MTLDepthStencilDescriptor");
BAG_CLASS(cls_StencilDesc, "MTLStencilDescriptor");
BAG_CLASS(cls_PipelineDesc, "MTLRenderPipelineDescriptor");
BAG_CLASS(cls_PipelineColorDesc, "MTLRenderPipelineColorAttachmentDescriptor");
BAG_CLASS(cls_VertexDesc, "MTLVertexDescriptor");
BAG_CLASS(cls_VertexAttrDesc, "MTLVertexAttributeDescriptor");
BAG_CLASS(cls_VertexLayoutDesc, "MTLVertexBufferLayoutDescriptor");
BAG_CLASS(cls_PipelineBufferDesc, "MTLPipelineBufferDescriptor");
BAG_CLASS(cls_PassDesc, "MTLRenderPassDescriptor");
BAG_CLASS(cls_PassColorDesc, "MTLRenderPassColorAttachmentDescriptor");
BAG_CLASS(cls_PassDepthDesc, "MTLRenderPassDepthAttachmentDescriptor");
BAG_CLASS(cls_PassStencilDesc, "MTLRenderPassStencilAttachmentDescriptor");

static void define_children(void)
{
    ChildDef defs[] = {
        { &cls_DepthStencilDesc, "frontFaceStencil", &cls_StencilDesc, NULL },
        { &cls_DepthStencilDesc, "backFaceStencil", &cls_StencilDesc, NULL },
        { &cls_PipelineDesc, "vertexDescriptor", &cls_VertexDesc, NULL },
        { &cls_PipelineDesc, "colorAttachments", &cls_BagArray, &cls_PipelineColorDesc },
        /* their mutability: the game sets it when it is not immutable yet, and
         * makes a new pipeline state when it sets anything (nil here, every draw) */
        { &cls_PipelineDesc, "vertexBuffers", &cls_BagArray, &cls_PipelineBufferDesc },
        { &cls_PipelineDesc, "fragmentBuffers", &cls_BagArray, &cls_PipelineBufferDesc },
        { &cls_VertexDesc, "attributes", &cls_BagArray, &cls_VertexAttrDesc },
        { &cls_VertexDesc, "layouts", &cls_BagArray, &cls_VertexLayoutDesc },
        { &cls_PassDesc, "colorAttachments", &cls_BagArray, &cls_PassColorDesc },
        { &cls_PassDesc, "depthAttachment", &cls_PassDepthDesc, NULL },
        { &cls_PassDesc, "stencilAttachment", &cls_PassStencilDesc, NULL },
    };
    memcpy(children, defs, sizeof defs);
    nchildren = (int)(sizeof defs / sizeof defs[0]);
    for (int i = 0; i < nchildren; i++) {
        children[i].key = intern(children[i].key);    /* compared with sel_info's keys */
        children[i].at_key = at_key(children[i].key);
    }
}

/* +[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:width:height:mipmapped:] */
static void td_texture2D(Ctx *c)
{
    uint64_t d = objc_new_object(&cls_TextureDesc);
    pb_set(d, "pixelFormat", MARG(0));
    pb_set(d, "width", MARG(1));
    pb_set(d, "height", MARG(2));
    uint32_t mips = 1;
    if (MARG(3) & 1) {
        uint64_t m = MARG(1) > MARG(2) ? MARG(1) : MARG(2);
        while (m > 1) { m >>= 1; mips++; }
    }
    pb_set(d, "mipmapLevelCount", mips);
    RET(objc_autorelease_obj(d));
}
static void pd_renderPassDescriptor(Ctx *c) { RET(objc_autorelease_obj(objc_new_object(&cls_PassDesc))); }
static const Method td_cmethods[] = {
    { "texture2DDescriptorWithPixelFormat:width:height:mipmapped:", td_texture2D }, { NULL, NULL },
};
static const Method pd_cmethods[] = { { "renderPassDescriptor", pd_renderPassDescriptor }, { NULL, NULL } };

/* ---- formats ----------------------------------------------------------------------------- */

typedef struct GLFmt {
    GLenum internal, format, type;
    int bpp;                 /* bytes per pixel (0: block compressed) */
    int block_bytes;         /* bytes per 4x4 block */
    int depth, stencil, srgb;
} GLFmt;

#ifndef GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
#define GL_COMPRESSED_RGBA_S3TC_DXT1_EXT 0x83F1
#define GL_COMPRESSED_RGBA_S3TC_DXT3_EXT 0x83F2
#define GL_COMPRESSED_RGBA_S3TC_DXT5_EXT 0x83F3
#endif
#ifndef GL_COMPRESSED_RGBA_BPTC_UNORM
#define GL_COMPRESSED_RGBA_BPTC_UNORM 0x8E8C
#endif

static int gl_format(uint32_t mtl, GLFmt *f)
{
    memset(f, 0, sizeof *f);
    switch (mtl) {
#if defined(__vita__)
    /* vitaGL makes GL_R8 a U8_R texture that glTexSubImage2D cannot write:
     * U8_RRRR (every channel = the value) samples the same for .r and .a */
    case 1:   *f = (GLFmt){ GL_INTENSITY, GL_RED, GL_UNSIGNED_BYTE, 1 }; return 1;    /* A8Unorm */
    case 10:  *f = (GLFmt){ GL_INTENSITY, GL_RED, GL_UNSIGNED_BYTE, 1 }; return 1;   /* R8Unorm */
#else
    case 1:   *f = (GLFmt){ GL_R8, GL_RED, GL_UNSIGNED_BYTE, 1 }; return 1;           /* A8Unorm */
    case 10:  *f = (GLFmt){ GL_R8, GL_RED, GL_UNSIGNED_BYTE, 1 }; return 1;
#endif
    case 25:  *f = (GLFmt){ GL_R16F, GL_RED, GL_HALF_FLOAT, 2 }; return 1;
    case 30:  *f = (GLFmt){ GL_RG8, GL_RG, GL_UNSIGNED_BYTE, 2 }; return 1;
    case 55:  *f = (GLFmt){ GL_R32F, GL_RED, GL_FLOAT, 4 }; return 1;
    case 65:  *f = (GLFmt){ GL_RG16F, GL_RG, GL_HALF_FLOAT, 4 }; return 1;
    case 70:  *f = (GLFmt){ GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 4 }; return 1;
    case 71:  *f = (GLFmt){ GL_SRGB8_ALPHA8, GL_RGBA, GL_UNSIGNED_BYTE, 4, 0, 0, 0, 1 }; return 1;
    case 80:  *f = (GLFmt){ GL_RGBA8, GL_BGRA, GL_UNSIGNED_BYTE, 4 }; return 1;
    case 81:  *f = (GLFmt){ GL_SRGB8_ALPHA8, GL_BGRA, GL_UNSIGNED_BYTE, 4, 0, 0, 0, 1 }; return 1;
    case 90:  *f = (GLFmt){ GL_RGB10_A2, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, 4 }; return 1;
    case 92:  *f = (GLFmt){ GL_R11F_G11F_B10F, GL_RGB, GL_UNSIGNED_INT_10F_11F_11F_REV, 4 }; return 1;
    case 105: *f = (GLFmt){ GL_RG32F, GL_RG, GL_FLOAT, 8 }; return 1;
    case 110: *f = (GLFmt){ GL_RGBA16, GL_RGBA, GL_UNSIGNED_SHORT, 8 }; return 1;
    case 115: *f = (GLFmt){ GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, 8 }; return 1;
    case 125: *f = (GLFmt){ GL_RGBA32F, GL_RGBA, GL_FLOAT, 16 }; return 1;
    case 130: case 131: *f = (GLFmt){ GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, 0, 0, 0, 8 }; return 1;
    case 132: case 133: *f = (GLFmt){ GL_COMPRESSED_RGBA_S3TC_DXT3_EXT, 0, 0, 0, 16 }; return 1;
    case 134: case 135: *f = (GLFmt){ GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 0, 0, 0, 16 }; return 1;
    case 152: case 153: *f = (GLFmt){ GL_COMPRESSED_RGBA_BPTC_UNORM, 0, 0, 0, 16 }; return 1;
    case 250: *f = (GLFmt){ GL_DEPTH_COMPONENT16, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, 2, 0, 1 }; return 1;
    case 252: *f = (GLFmt){ GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT, 4, 0, 1 }; return 1;
    case 253: *f = (GLFmt){ GL_DEPTH24_STENCIL8, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, 4, 0, 1, 1 }; return 1;
    case 255: *f = (GLFmt){ GL_DEPTH24_STENCIL8, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, 4, 0, 1, 1 }; return 1;
    case 260: *f = (GLFmt){ GL_DEPTH32F_STENCIL8, GL_DEPTH_STENCIL, GL_FLOAT_32_UNSIGNED_INT_24_8_REV, 8, 0, 1, 1 }; return 1;
    }
    return 0;
}

/* ---- device ------------------------------------------------------------------------------- */

static Class cls_Device, cls_Queue, cls_CmdBuf, cls_Buffer, cls_Texture,
    cls_Sampler, cls_DepthStencil, cls_Library, cls_Function, cls_Pipeline, cls_Layer, cls_Drawable;

static uint64_t device;

static void imp_MTLCreateSystemDefaultDevice(Ctx *c)
{
    if (!device)
        device = objc_new_object(&cls_Device);
    RET(objc_retain_obj(device));
}

static void d_name(Ctx *c) { RET(ns_string_auto("OpenGL (mina-recomp)")); }
static void d_newCommandQueue(Ctx *c) { RET(objc_new_object(&cls_Queue)); }
#if defined(__vita__)
static void d_supportsSampleCount(Ctx *c) { RET(MARG(0) == 1); }
#else
static void d_supportsSampleCount(Ctx *c) { RET(MARG(0) == 1 || MARG(0) == 2 || MARG(0) == 4); }
#endif
static void d_true(Ctx *c) { RET(1); }
static void d_maxBufferLength(Ctx *c) { RET(256u << 20); }

#define TILE_STAGING_LEN 0x13ffb0u   /* ycGpuBuffer of a tile level (WorldRegion::StartRunning) */
/* live buffers, for the memory report */
static MBuffer *live_bufs[8192];
static int nlive_bufs;
static pthread_mutex_t bufs_lock = PTHREAD_MUTEX_INITIALIZER;
/* the tile staging buffers that still have their memory (with bufs_lock) */
static MBuffer *stage_live[256];
static int nstage_live;
static uint32_t bufage_frame;
static int bufage = -1;
static void buf_track(MBuffer *b, int add)
{
    if (add) {
        if (bufage < 0)
            bufage = getenv("MINA_BUFAGE") != NULL;
        b->born = bufage_frame;
        if (bufage) {      /* the first recompiled function on the host stack */
            const char *guest_func_at_host(const void *pc);
            const uintptr_t lo = (uintptr_t)&buf_track - 0x3000000u, hi = (uintptr_t)&buf_track + 0x3000000u;
            const uint32_t *st = (const uint32_t *)__builtin_frame_address(0);
            b->maker_fn = "?";
            for (int i = 0; i < 512; i++) {
                const uintptr_t w = st[i];
                if (!(w & 1) || w < lo || w > hi)
                    continue;
                const char *f = guest_func_at_host((const void *)w);
                if (f && f[0] != '?' && !strstr(f, "objc_msgSend")) {
                    b->maker_fn = f;
                    break;
                }
            }
        }
    }
    pthread_mutex_lock(&bufs_lock);
    if (add) {
        if (nlive_bufs < 8192)
            live_bufs[nlive_bufs++] = b;
        if (b->length == TILE_STAGING_LEN && b->contents && nstage_live < 256)
            stage_live[nstage_live++] = b;
    } else {
        if (b->length == TILE_STAGING_LEN)
            for (int i = 0; i < nstage_live; i++)
                if (stage_live[i] == b) {
                    stage_live[i] = stage_live[--nstage_live];
                    break;
                }
        for (int i = 0; i < nlive_bufs; i++)
            if (live_bufs[i] == b) {
                live_bufs[i] = live_bufs[--nlive_bufs];
                break;
            }
    }
    pthread_mutex_unlock(&bufs_lock);
}

/* MINA_MEMSTAT (any build): the live buffers' guest memory by kind */
/* the textures with GL memory and the bytes they asked for (MINA_MEMSTAT's [mtl] line) */
static uint64_t tex_gl_bytes;
static uint32_t tex_gl_count;
void metal_buffers_summary(void)
{
    pthread_mutex_lock(&bufs_lock);
    uint64_t shared = 0, kept = 0, given = 0, saved = 0, gl = 0;
    int nshared = 0, nbig = 0, ngiven = 0, nprivate = 0;
    for (int i = 0; i < nlive_bufs; i++) {
        const MBuffer *b = live_bufs[i];
        if (b->gl)
            gl += b->gl_size;
        if (b->gpu_only) {
            nprivate++;
            continue;
        }
        if (b->contents) {
            shared += b->length;
            nshared++;
            if (b->length >= (512u << 10))
                nbig++;
            if (b->keep_contents)
                kept += b->length;
        } else if (b->given_back) {
            ngiven++;
            saved += b->saved_len;
        }
    }
    rt_log("[mtl] %d buffers: %d with guest memory %.1f MiB (%d of 512 KiB+, %.1f MiB kept), %d given back (%.1f MiB "
           "saved), %d private (GL buffers %.1f MiB); %u textures with GL memory %.1f MiB\n", nlive_bufs, nshared,
           shared / 1048576.0, nbig, kept / 1048576.0, ngiven, saved / 1048576.0, nprivate, gl / 1048576.0,
           __atomic_load_n(&tex_gl_count, __ATOMIC_RELAXED),
           __atomic_load_n(&tex_gl_bytes, __ATOMIC_RELAXED) / 1048576.0);
    pthread_mutex_unlock(&bufs_lock);
}

#if !defined(__vita__)
#include <sys/mman.h>
void metal_buffers_report(void)
{
    pthread_mutex_lock(&bufs_lock);
    uint64_t total = 0, touched = 0, big = 0, big_touched = 0;
    for (int i = 0; i < nlive_bufs; i++) {
        MBuffer *b = live_bufs[i];
        if (b->gpu_only)
            continue;
        uint64_t lo = (uint64_t)(uintptr_t)G(b->contents) & ~16383ull;
        uint64_t hi = ((uint64_t)(uintptr_t)G(b->contents) + b->length + 16383) & ~16383ull;
        unsigned char vec[4096];
        uint64_t res = 0;
        int first = -1, last = -1, holes = 0;
        if (hi - lo <= 4096ull * 16384 && mincore((void *)(uintptr_t)lo, (size_t)(hi - lo), (char *)vec) == 0)
            for (uint64_t k = 0; k < (hi - lo) / 16384; k++) {
                if (vec[k] & 1) {
                    res += 16384;
                    if (first < 0) first = (int)k;
                    if (last >= 0 && (int)k > last + 1) holes++;
                    last = (int)k;
                }
            }
        if (res > b->length) res = b->length;
        total += b->length;
        touched += res;
        if (b->length >= (512u << 10)) {
            big += b->length;
            big_touched += res;
            rt_log("[mtl]   buffer %7.1f KiB touched %7.1f KiB pages %d..%d holes %d contents asked %d opt %#x\n",
                   b->length / 1024.0, res / 1024.0, first, last, holes, b->contents_asked, b->options);
        }
    }
    rt_log("[mtl] %d buffers %.1f MiB (touched %.1f), >=512K: %.1f MiB (touched %.1f)\n", nlive_bufs,
           total / 1048576.0, touched / 1048576.0, big / 1048576.0, big_touched / 1048576.0);
    pthread_mutex_unlock(&bufs_lock);
}
#endif

/* The tile levels' staging buffers (1.25 MiB, given back after their upload
 * and made again when asked for) went to newlib's heap and back all the time:
 * with the heap ~90% used, its free space ended in thousands of pieces and a
 * 1.25 MiB block could not be found (the console's crash: 23 MiB free in
 * 20745 pieces). Their memory stays in a pool instead (up to STAGE_POOL
 * blocks), cleared when taken again. */
#define STAGE_POOL 16
static uint32_t stage_pool[STAGE_POOL];
static int nstage_pool;
static pthread_mutex_t stage_lock = PTHREAD_MUTEX_INITIALIZER;
/* the blocks stage_alloc made: only those go to the pool (a buffer's memory may
 * be the game's own data, read-only on the console: zeroing it crashed there) */
#define STAGE_KNOWN 64
static uint32_t stage_known[STAGE_KNOWN];
static int nstage_known;
/* Vita: the system's spare main memory (outside newlib's heap: what vitaGL and the thread
 * stacks left, ~16 MiB on the console) holds these blocks first, keeping them off the heap
 * (a room's ~26 at once ran it out: 245 of 272 MiB, the rest in 46k pieces). Taken at the
 * first staging buffer, leaving 6 MiB to the system. Guest addresses reach any host memory
 * (they wrap around g_mem). */
#define STAGE_ARENA_MAX 64
static uint32_t stage_arena[STAGE_ARENA_MAX], stage_arena_free[STAGE_ARENA_MAX];
static int nstage_arena, nstage_arena_free, stage_arena_tried;
static uint8_t stage_arena_clean[STAGE_ARENA_MAX];   /* all zero (since it went back), not a pak's bytes */
#if defined(__vita__)
#include <psp2/kernel/sysmem.h>
static void stage_arena_init(void)
{
    stage_arena_tried = 1;
    const char *v = getenv("MINA_STAGE_ARENA");
    if (v && !atoi(v))
        return;
    SceKernelFreeMemorySizeInfo info;
    info.size = sizeof info;
    if (sceKernelGetFreeMemorySize(&info) != 0)
        return;
    const uint32_t blk = 0x140000;               /* TILE_STAGING_LEN rounded to 64 KiB */
    const int64_t spare = (int64_t)info.size_user - (6 << 20);
    int n = spare > 0 ? (int)(spare / blk) : 0;
    if (n > 24)
        n = 24;
    while (n > 0) {
        const SceUID id = sceKernelAllocMemBlock("mina_staging", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, (SceSize)n * blk, NULL);
        if (id >= 0) {
            void *base = NULL;
            sceKernelGetMemBlockBase(id, &base);
            memset(base, 0, (size_t)n * blk);
            for (int i = 0; i < n && nstage_arena < STAGE_ARENA_MAX; i++) {
                stage_arena[nstage_arena++] = guest_addr((uint8_t *)base + (size_t)i * blk);
                stage_arena_free[nstage_arena_free++] = stage_arena[nstage_arena - 1];
            }
            break;
        }
        n--;
    }
    rt_log("[mem] staging arena: %d blocks (%.1f MiB) from the system's %.1f MiB free\n", n,
           n * (blk / 1048576.0), info.size_user / 1048576.0);
}
/* Video memory as staging blocks: vitaGL's CDRAM pool had 73 of 96 MiB free after its
 * init on the console, while the system's spare main memory was 5 MiB (no blocks): a
 * room's blocks past the pak's 17 came from the heap and stayed there (8, 10 MiB of
 * 272, the heap at 257). Reserved once, at the GL init (one thread), keeping 48 MiB of
 * the pool for textures; the CPU writes it (write-combined) and our uploads read it.
 * MINA_STAGE_VRAM=n blocks (default 8, 0: none). */
static void stage_vram_reserve(void)
{
    const char *v = getenv("MINA_STAGE_VRAM");
    int n = v ? atoi(v) : 0;     /* default none: the console faulted writing one (Vita3K does not) */
    const uint32_t blk = 0x140000;
    const size_t keep = (size_t)48 << 20;
    while (!v && n > 0 && vglMemFree(VGL_MEM_VRAM) < keep + (size_t)n * blk)
        n--;                /* (a count asked for is taken as is: Vita3K reports no free video memory) */
    uint8_t *base = NULL;
    while (n > 0 && !(base = vglAlloc((uint32_t)n * blk, VGL_MEM_VRAM)))
        n--;
    if (base) {
        memset(base, 0, (size_t)n * blk);
        pthread_mutex_lock(&stage_lock);
        for (int i = 0; i < n && nstage_arena < STAGE_ARENA_MAX; i++) {
            stage_arena[nstage_arena++] = guest_addr(base + (size_t)i * blk);
            stage_arena_free[nstage_arena_free++] = stage_arena[nstage_arena - 1];
        }
        pthread_mutex_unlock(&stage_lock);
    }
    rt_log("[mem] staging arena: %d blocks (%.1f MiB) from video memory, %.1f MiB of it left\n", n,
           n * (blk / 1048576.0), vglMemFree(VGL_MEM_VRAM) / 1048576.0);
}
#else
static void stage_arena_init(void) { stage_arena_tried = 1; }
#endif
/* memory the game never touches again (libc.c: a pak's files for other platforms) as staging
 * blocks: taken at the first staging buffer (a level), not before: the game post-processes every
 * file of a pak after reading it (PostProcessFileJob) */
static uint32_t donate_at[4], donate_len[4];
static int ndonate;
void metal_stage_donate(uint32_t a, uint32_t n)
{
    pthread_mutex_lock(&stage_lock);
    if (ndonate < 4) {
        donate_at[ndonate] = a;
        donate_len[ndonate++] = n;
    }
    pthread_mutex_unlock(&stage_lock);
}
static void stage_take_donations(void)     /* with stage_lock */
{
    const uint32_t blk = 0x140000;
    for (int i = 0; i < ndonate; i++) {
        const uint32_t a = donate_at[i], n = donate_len[i];
        uint32_t p = (a + 255u) & ~255u;
        int got = 0;
        while (p + (uint64_t)blk <= (uint64_t)a + n && nstage_arena < STAGE_ARENA_MAX) {
            stage_arena[nstage_arena++] = p;
            stage_arena_free[nstage_arena_free++] = p;
            p += blk;
            got++;
        }
        rt_log("[mem] staging arena: %d blocks from a pak's unused file (%d in all)\n", got, nstage_arena);
    }
    ndonate = 0;
}
static int stage_in_arena(uint32_t a)
{
    for (int i = 0; i < nstage_arena; i++)
        if (stage_arena[i] == a)
            return 1 + i;
    return 0;
}
static uint32_t used_len(uint32_t a, uint32_t len);
static uint32_t stage_alloc(uint32_t len)
{
    if (len == TILE_STAGING_LEN) {
        pthread_mutex_lock(&stage_lock);
        if (!stage_arena_tried) {
            stage_arena_init();
            stage_take_donations();
        }
        uint32_t a = nstage_arena_free ? stage_arena_free[--nstage_arena_free] : 0;
        if (!a)
            a = nstage_pool ? stage_pool[--nstage_pool] : 0;
        pthread_mutex_unlock(&stage_lock);
        if (a) {
            static int verify = -1;
            if (verify < 0)
                verify = getenv("MINA_VERIFY_STAGE") != NULL;
            if (verify) {
                static uint32_t n, bad;
                const uint32_t u = used_len(a, len);
                bad += u != 0;
                if (u || (++n & 63) == 0)
                    rt_log("[verify] staging blocks taken again: %u, %u written after they went back (%u bytes)\n", n, bad, u);
            }
            /* cleared when it went back (1.2 ms here on the console, on the game thread; nothing
             * was found written after that: MINA_VERIFY_STAGE); a pak's bytes the first time */
            const int k = stage_in_arena(a);
            if (verify || (k && !stage_arena_clean[k - 1]))
                memset(G(a), 0, len);
            return a;
        }
        const uint32_t b = gcalloc(1, len);
        if (b) {
            pthread_mutex_lock(&stage_lock);
            if (nstage_known < STAGE_KNOWN)
                stage_known[nstage_known++] = b;
            pthread_mutex_unlock(&stage_lock);
        }
        return b;
    }
    return gcalloc(1, len ? len : 16);
}
static int stage_is_known(uint32_t a)
{
    for (int i = 0; i < nstage_known; i++)
        if (stage_known[i] == a)
            return 1;
    return 0;
}
/* used: the bytes up to the last nonzero one (the rest is zero already) */
static void stage_free(uint32_t a, uint32_t len, uint32_t used)
{
    if (len == TILE_STAGING_LEN && stage_in_arena(a)) {
        memset(G(a), 0, used);
        pthread_mutex_lock(&stage_lock);
        stage_arena_clean[stage_in_arena(a) - 1] = 1;
        stage_arena_free[nstage_arena_free++] = a;
        pthread_mutex_unlock(&stage_lock);
        return;
    }
    if (len == TILE_STAGING_LEN) {
        pthread_mutex_lock(&stage_lock);
        const int room = nstage_pool < STAGE_POOL && stage_is_known(a);
        pthread_mutex_unlock(&stage_lock);
        if (room) {
            memset(G(a), 0, used);
            pthread_mutex_lock(&stage_lock);
            if (nstage_pool < STAGE_POOL) {
                stage_pool[nstage_pool++] = a;
                a = 0;
            }
            pthread_mutex_unlock(&stage_lock);
            if (!a)
                return;
        }
    }
    gfree(a);
}
/* A tile staging buffer has a few KiB written at its start: scanning back from the end, 8
 * bytes at a time, read the whole 1.25 MiB against the prefetcher (the console: 15 ms of each
 * give-back, 17 ms a new buffer, 40 in a load and several at a room's change). Forward, 256
 * bytes a step with NEON, remembering the last block with a nonzero byte; then bytes. */
static uint32_t used_len(uint32_t a, uint32_t len)
{
    const uint8_t *m = G(a);
    uint32_t last = 0;          /* end of the last 256-byte block with data */
    uint32_t i = 0;
    /* every 32-byte line asked for 1 KiB ahead (the console read this memory at ~125 MB/s, a cache
     * miss at a time: 10 ms a buffer with one prefetch per 256 bytes) */
    for (uint32_t k = 0; k < 1024 && k < len; k += 32)
        __builtin_prefetch(m + k);
    for (; i + 256 <= len; i += 256) {
        for (int k = 0; k < 256; k += 32)
            __builtin_prefetch(m + i + 1024 + k);
        uint8x16_t acc = vld1q_u8(m + i);
        for (int k = 16; k < 256; k += 16)
            acc = vorrq_u8(acc, vld1q_u8(m + i + k));
        const uint64x2_t w = vreinterpretq_u64_u8(acc);
        if (vgetq_lane_u64(w, 0) | vgetq_lane_u64(w, 1))
            last = i + 256;
    }
    for (; i < len; i++)
        if (m[i])
            last = i + 1;
    while (last && m[last - 1] == 0)
        last--;
    return last;
}
/* ---- the staging worker (Vita) ----------------------------------------------------------
 * Giving back a tile staging buffer reads, copies and clears up to 1.25 MiB: 7 ms on the
 * console, on the game thread once a room's layers had used the spare blocks (42% of all its
 * spike time; a room change 510 ms, 85% here) and on the renderer after each upload. A thread
 * of its own does it, on the cores the game and the renderer do not use (rt_background_cores):
 * the buffers whose maker went on to a newer one as soon as blocks run low, the uploaded ones
 * always, and the memory of those the game let go. Above the music decoders (167), below the
 * mixer (159): under them its scan took up to 43 ms and the game waited for it. MINA_NO_STAGE_WORKER: as before. */
#if defined(__vita__)
static SceUID sw_sema = -1;
static int sw_on = -1;
static uint32_t sw_dirty[STAGE_ARENA_MAX];
static int nsw_dirty;
static volatile int sw_busy;
static uint32_t sw_done[3], sw_waits, sw_heap;      /* buffers given back, blocks cleaned; waits and heap blocks of the makers */
static int stage_spare(void)
{
    pthread_mutex_lock(&stage_lock);
    const int n = stage_arena_tried ? nstage_arena_free + nstage_pool : 99;
    pthread_mutex_unlock(&stage_lock);
    return n;
}
static int sw_main(SceSize n_, void *a_)
{
    (void)n_;
    (void)a_;
    for (;;) {
        sceKernelWaitSema(sw_sema, 1, NULL);
        sw_busy = 1;
        for (;;) {
            pthread_mutex_lock(&stage_lock);
            const uint32_t d = nsw_dirty ? sw_dirty[--nsw_dirty] : 0;
            pthread_mutex_unlock(&stage_lock);
            if (d) {
                stage_free(d, TILE_STAGING_LEN, TILE_STAGING_LEN);
                sw_done[1]++;
                continue;
            }
            const int low = stage_spare() < 9;
            MBuffer *b = NULL;
            pthread_mutex_lock(&bufs_lock);
            for (int i = 0; i < nstage_live && !b; i++) {
                MBuffer *x = stage_live[i];
                if (x->contents && !x->reading && (x->retire == 2 || (x->retire == 1 && low && x->contents_asked == 1))) {
                    b = x;
                    b->pinned = 1;
                }
            }
            pthread_mutex_unlock(&bufs_lock);
            if (!b)
                break;
            const int ok = metal_buf_give_back(b);
            pthread_mutex_lock(&bufs_lock);
            if (ok) {
                sw_done[0]++;
                for (int i = 0; i < nstage_live; i++)
                    if (stage_live[i] == b) {
                        stage_live[i] = stage_live[--nstage_live];
                        break;
                    }
            } else {
                b->retire = 0;       /* in use: its upload or its end comes back to it */
            }
            b->pinned = 0;
            pthread_mutex_unlock(&bufs_lock);
        }
        sw_busy = 0;
    }
    return 0;
}
static int sw_start(void)
{
    static pthread_mutex_t l = PTHREAD_MUTEX_INITIALIZER;
    if (sw_on >= 0)
        return sw_on;
    pthread_mutex_lock(&l);
    if (sw_on < 0) {
        int rt_background_cores(void);
        const int cores = rt_background_cores() ? rt_background_cores() : SCE_KERNEL_CPU_MASK_USER_2;
        int on = 0;
        if (!getenv("MINA_NO_STAGE_WORKER") && !getenv("MINA_KEEP_STAGING")) {
            sw_sema = sceKernelCreateSema("mina_staging", 0, 0, 0x7fffffff, NULL);
            const SceUID t = sceKernelCreateThread("mina_staging", sw_main, 162, 0x10000, 0, cores, NULL);
            on = sw_sema >= 0 && t >= 0 && sceKernelStartThread(t, 0, NULL) >= 0;
        }
        rt_log("[thread] staging worker: %s, cores %#x\n", on ? "on" : "off", cores);
        sw_on = on;
    }
    pthread_mutex_unlock(&l);
    return sw_on;
}
/* a new staging buffer is about to be made by this thread: its older ones can go back */
static void sw_next(const void *maker)
{
    int mine = 0;
    pthread_mutex_lock(&bufs_lock);
    for (int i = 0; i < nstage_live; i++) {
        MBuffer *x = stage_live[i];
        if (x->maker == maker && !x->retire)
            x->retire = 1;
        mine += x->retire && x->contents_asked == 1;
    }
    pthread_mutex_unlock(&bufs_lock);
    const int spare = stage_spare();
    if (spare < 9 && mine)
        sceKernelSignalSema(sw_sema, 1);
    if (spare == 0) {
        pthread_mutex_lock(&stage_lock);
        const int heap_ok = nstage_known < 6;      /* 7.5 MiB more of the heap, then kept as blocks */
        pthread_mutex_unlock(&stage_lock);
        if (heap_ok) {
            sw_heap++;
        } else if (mine || sw_busy) {
            sw_waits++;
            for (int i = 0; i < 40 && stage_spare() == 0; i++)
                sceKernelDelayThread(500);
        }
    }
    static uint32_t n;
    if ((++n & 255) == 0)
        rt_log("[stage] %u made: worker gave back %u, cleaned %u; the makers waited %u times, took %u from the heap\n", n,
               sw_done[0], sw_done[1], sw_waits, sw_heap);
}
int metal_stage_uploaded(MBuffer *b)
{
    if (b->length != TILE_STAGING_LEN || !sw_start())
        return 0;
    pthread_mutex_lock(&bufs_lock);
    b->retire = 2;
    pthread_mutex_unlock(&bufs_lock);
    sceKernelSignalSema(sw_sema, 1);
    return 1;
}
/* the memory of a staging buffer that is gone */
static int sw_clean(uint32_t a)
{
    if (!sw_start())
        return 0;
    pthread_mutex_lock(&stage_lock);
    const int ok = nsw_dirty < STAGE_ARENA_MAX && (stage_in_arena(a) || stage_is_known(a));
    if (ok)
        sw_dirty[nsw_dirty++] = a;
    pthread_mutex_unlock(&stage_lock);
    if (ok)
        sceKernelSignalSema(sw_sema, 1);
    return ok;
}
#else
int metal_stage_uploaded(MBuffer *b) { (void)b; return 0; }
static int sw_clean(uint32_t a) { (void)a; return 0; }
#endif
static void buf_dealloc(void *h)
{
    MBuffer *b = h;
    buf_track(b, 0);
#if defined(__vita__)
    while (b->pinned)
        sceKernelDelayThread(200);
#endif
    if (b->gl) {
        gpu_lock();
        glDeleteBuffers(1, &b->gl);
        gpu_unlock();
    }
    free(b->shadow);
    free(b->saved);
    if (!b->fresh && !b->gpu_only && b->contents &&
        !(b->length == TILE_STAGING_LEN && sw_clean(b->contents)))
        stage_free(b->contents, b->length,
                   b->length == TILE_STAGING_LEN ? used_len(b->contents, b->length) : 0);
}
static void d_newBufferWithLength(Ctx *c)
{
    uint64_t o = objc_new_object(&cls_Buffer);
    MBuffer *b = objc_host(o);
    b->length = (uint32_t)MARG(0);
    b->options = (uint32_t)MARG(1);
    {
        static int ntraced;
        char bt[512];
        const char *len_only = getenv("MINA_BUFTRACE_LEN");     /* only buffers of this length */
        if (b->length >= (1u << 20) && getenv("MINA_BUFTRACE") && ntraced < 3 &&
            (!len_only || (uint32_t)atoi(len_only) == b->length) &&
            (!getenv("MINA_BUFTRACE_SHARED") || (b->options & 0xF0) != 0x20) &&
            (guest_backtrace(bt, sizeof bt, 8), strstr(bt, getenv("MINA_BUFTRACE")))) {
            ntraced++;
            Obj *ob = objc_obj(o);
            ob->traced = 1;
            objc_trace_ref(ob, "new");
        }
    }
    /* MTLStorageModePrivate: GPU memory only (filled by blits), no guest copy */
    if ((b->options & 0xF0) == 0x20 && !getenv("MINA_NO_PRIVATE")) {
        b->gpu_only = 1;
        if (b->length <= (256u << 10))
            b->shadow = calloc(1, b->length ? b->length : 16);
        buf_track(b, 1);
        RET(o);
        return;
    }
    /* A tile level's staging buffer (only that size: texture staging buffers
     * are written again through the pointer the game keeps): the ones this thread
     * made before are written by now (made, filled, queued for upload, the
     * next one made), so their memory goes, their bytes kept for the upload:
     * a region's layers would take 1.25 MiB each at once. */
    uint64_t a_now(void);
    const uint64_t t0 = a_now();
    uint64_t t1 = t0;
    b->maker = thread_ctx();
#if defined(__vita__)
    if (b->length == TILE_STAGING_LEN && sw_start()) {
        sw_next(b->maker);
        t1 = a_now();
    } else
#endif
    if (b->length == TILE_STAGING_LEN) {
        static int keep = -1;
        if (keep < 0)
            keep = getenv("MINA_KEEP_STAGING") != NULL;
        /* only when the staging blocks run short: with spare ones, the older buffers go
         * back after their upload (the renderer, within a frame), not here on the game
         * thread (a copy of each: 8-15 ms on the console) */
        pthread_mutex_lock(&stage_lock);
        const int spare = !stage_arena_tried || nstage_arena_free + nstage_pool >= 3;
        pthread_mutex_unlock(&stage_lock);
        pthread_mutex_lock(&bufs_lock);
        for (int i = 0; i < nlive_bufs && !keep && !spare; i++) {
            MBuffer *x = live_bufs[i];
            /* one a call: enough to keep a block spare (all at once: 137 ms in a warp) */
            if (x->length == TILE_STAGING_LEN && x->maker == b->maker && x->contents && x->contents_asked == 1 &&
                metal_buf_give_back(x))
                break;
        }
        pthread_mutex_unlock(&bufs_lock);
        t1 = a_now();
    }
#if !defined(__vita__)
    uint32_t gmalloc_fresh(uint64_t size);
    if (getenv("MINA_FRESH_BUFFERS")) {
        b->contents = gmalloc_fresh(b->length ? b->length : 16);
        b->fresh = 1;
    } else
#endif
    b->contents = stage_alloc(b->length);
    buf_track(b, 1);
    const uint64_t t2 = a_now();
    if (t2 - t0 > 8000) {          /* where a slow one went (the console's spikes) */
        static int told;
        extern uint64_t g_gb_us[5];
        if (told++ < 400)
            rt_log("[buf] new %u-byte buffer: %.1f ms (giving back older ones %.1f: lock %.1f scan %.1f copy %.1f "
                   "lock %.1f clear %.1f; its memory %.1f)\n", b->length, (t2 - t0) / 1000.0, (t1 - t0) / 1000.0,
                   g_gb_us[0] / 1000.0, g_gb_us[1] / 1000.0, g_gb_us[2] / 1000.0, g_gb_us[3] / 1000.0,
                   g_gb_us[4] / 1000.0, (t2 - t1) / 1000.0);
    }
    RET(o);
}
static void d_newBufferWithBytes(Ctx *c)
{
    uint64_t o = objc_new_object(&cls_Buffer);
    MBuffer *b = objc_host(o);
    b->length = (uint32_t)MARG(1);
    b->options = (uint32_t)MARG(2);
    b->contents = gcalloc(1, b->length ? b->length : 16);
    memcpy(G(b->contents), G(MARG(0)), b->length);
    buf_track(b, 1);
    RET(o);
}

int metal_texlog(void)
{   /* MINA_TEXLOG: textures made and deleted, copies between them (debug) */
    static int on = -1;
    if (on < 0)
        on = getenv("MINA_TEXLOG") != NULL;
    return on;
}
static void fbo_forget(GLuint gl);
static void tex_gl_made(MTexture *t, uint64_t bytes)
{
    t->gl_bytes = (uint32_t)bytes;
    __atomic_add_fetch(&tex_gl_bytes, bytes, __ATOMIC_RELAXED);
    __atomic_add_fetch(&tex_gl_count, 1, __ATOMIC_RELAXED);
}
static void tex_dealloc(void *h)
{
    MTexture *t = h;
    gpu_lock();
    if (metal_texlog())
        rt_log("[tex] delete %ux%u fmt %u gl %u fbo %u\n", t->width, t->height, t->format, t->gl, t->fbo_cache);
    metal_fold_forget(t);
    fbo_forget(t->gl);
    if (t->gl) {
        __atomic_sub_fetch(&tex_gl_bytes, t->gl_bytes, __ATOMIC_RELAXED);
        __atomic_sub_fetch(&tex_gl_count, 1, __ATOMIC_RELAXED);
    }
    if (t->gl && t->is_rb) glDeleteRenderbuffers(1, &t->gl);
    else if (t->gl) glDeleteTextures(1, &t->gl);
    if (t->fbo_cache) glDeleteFramebuffers(1, &t->fbo_cache);
    gpu_unlock();
    gfree(t->staging);
}

static GLenum tex_target(const MTexture *t)
{
    if (t->type == 4) return GL_TEXTURE_2D_MULTISAMPLE;
    if (t->type == 5) return GL_TEXTURE_CUBE_MAP;
    if (t->type == 3) return GL_TEXTURE_2D_ARRAY;
    return GL_TEXTURE_2D;
}

static void tex_create_gl(MTexture *t)
{
    GL_DIRTY();
    GLFmt f;
    if (!gl_format(t->format, &f))
        rt_fatal("metal: unsupported pixel format %u", t->format);
    GLenum target = tex_target(t);
#if defined(__vita__)
    if (f.depth) {
        /* depth/stencil attachments are renderbuffers (they are never sampled) */
        glGenRenderbuffers(1, &t->gl);
        glBindRenderbuffer(GL_RENDERBUFFER, t->gl);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, (GLsizei)t->width, (GLsizei)t->height);
        t->is_rb = 1;
        tex_gl_made(t, (uint64_t)t->width * t->height * 4);
        if (t->usage & 1) {      /* MTLTextureUsageShaderRead: shaders read the depth */
            void vglTexImageRenderbufferDepth(GLuint rb, GLsizei width, GLsizei height);   /* deps/vitaGL patch */
            glGenTextures(1, &t->depth_tex);
            glBindTexture(GL_TEXTURE_2D, t->depth_tex);
            vglTexImageRenderbufferDepth(t->gl, (GLsizei)t->width, (GLsizei)t->height);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        }
        return;
    }
#endif
    glGenTextures(1, &t->gl);
    glBindTexture(target, t->gl);
    if (target == GL_TEXTURE_2D_MULTISAMPLE) {
        glTexImage2DMultisample(target, (GLsizei)t->samples, f.internal, (GLsizei)t->width, (GLsizei)t->height, GL_TRUE);
        tex_gl_made(t, (uint64_t)t->width * t->height * (uint32_t)f.bpp * t->samples);
        return;
    }
    if (target == GL_TEXTURE_2D_ARRAY)
        rt_fatal("metal: 2D array textures are not supported yet");
#if defined(__vita__)
    /* the GPU takes at most 4096 per side: bigger textures that are only
     * sampled (atlases) are kept halved; the game still sees its size */
    if (!(t->usage & 4) && !f.block_bytes)
        while ((t->width >> t->shift) > 4096 || (t->height >> t->shift) > 4096)
            t->shift++;
    if (t->shift)
        rt_log("[tex] %ux%u texture (format %u) kept at 1/%u\n", t->width, t->height, t->format, 1u << t->shift);
#endif
    uint64_t bytes = 0;
    for (uint32_t level = 0; level < t->mips; level++) {
        uint32_t lw = t->width >> t->shift, lh = t->height >> t->shift;
        GLsizei w = (GLsizei)(lw >> level ? lw >> level : 1);
        GLsizei h = (GLsizei)(lh >> level ? lh >> level : 1);
        int faces = target == GL_TEXTURE_CUBE_MAP ? 6 : 1;
        for (int face = 0; face < faces; face++) {
            GLenum tt = target == GL_TEXTURE_CUBE_MAP ? (GLenum)(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face) : target;
            if (f.block_bytes) {
                GLsizei size = ((w + 3) / 4) * ((h + 3) / 4) * f.block_bytes;
                glCompressedTexImage2D(tt, (GLint)level, f.internal, w, h, 0, size, NULL);
                bytes += (uint64_t)size;
            } else {
                glTexImage2D(tt, (GLint)level, (GLint)f.internal, w, h, 0, f.format, f.type, NULL);
                bytes += (uint64_t)w * h * (uint32_t)f.bpp;
            }
        }
    }
    tex_gl_made(t, bytes);
    glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, (GLint)(t->mips - 1));
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
}

uint64_t metal_new_texture(uint32_t type, uint32_t fmt, uint32_t w, uint32_t h, uint32_t mips, uint32_t samples,
                           uint32_t usage, uint32_t storage)
{
    uint64_t o = objc_new_object(&cls_Texture);
    MTexture *t = objc_host(o);
    t->type = type;
    t->format = fmt;
    t->width = w ? w : 1;
    t->height = h ? h : 1;
    t->depth = 1;
    t->mips = mips ? mips : 1;
    t->samples = samples ? samples : 1;
    t->usage = usage;
    t->storage = storage;
    if (t->samples > 1 && t->type == 2)
        t->type = 4;
    static int sync = -1;
    if (sync < 0)
        sync = getenv("MINA_TEX_SYNC") != NULL;
    /* Always queued (the next GPU lock holder makes it, the renderer within a frame): the
     * game thread that found the lock free made it, and every queued one, itself (the
     * console's profile: newTextureWithDescriptor in 58 game-update spikes). */
    if (!sync) {
        pthread_mutex_lock(&texq_lock);
        const int queued = ntexq < TEXQ_MAX;
        if (queued)
            texq[ntexq++] = t;
        pthread_mutex_unlock(&texq_lock);
        if (queued)
            return o;
    }
    gpu_lock();
    tex_create_gl(t);
    if (metal_texlog() && t->width >= 64)
        rt_log("[tex] new %ux%u fmt %u gl %u\n", t->width, t->height, t->format, t->gl);
    gpu_unlock();
    return o;
}

static void d_newTextureWithDescriptor(Ctx *c)
{
    uint64_t d = MARG(0);
    RET(metal_new_texture((uint32_t)pb_get(d, "textureType", 2), (uint32_t)pb_get(d, "pixelFormat", 70),
                          (uint32_t)pb_get(d, "width", 1), (uint32_t)pb_get(d, "height", 1),
                          (uint32_t)pb_get(d, "mipmapLevelCount", 1), (uint32_t)pb_get(d, "sampleCount", 1),
                          (uint32_t)pb_get(d, "usage", 1), (uint32_t)pb_get(d, "storageMode", 0)));
}

static GLint gl_wrap(uint32_t m)
{
    switch (m) {
    case 2: return GL_REPEAT;
    case 3: return GL_MIRRORED_REPEAT;
    case 4: case 5: return GL_CLAMP_TO_BORDER;
    default: return GL_CLAMP_TO_EDGE;
    }
}
static GLenum gl_compare(uint32_t f)
{
    static const GLenum t[] = { GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS };
    return f < 8 ? t[f] : GL_ALWAYS;
}

static void sampler_dealloc(void *h)
{
    MSampler *s = h;
    gpu_lock();
    if (s->gl) glDeleteSamplers(1, &s->gl);
    gpu_unlock();
}
/* Metal hands out one sampler (and depth/stencil) state object per distinct
 * descriptor, and keeps it: the game relies on that (it keeps using a sampler
 * after releasing what it asked for, once another asked for the same one).
 * The states made here are kept the same way: one per descriptor, never freed. */
static pthread_mutex_t state_lock = PTHREAD_MUTEX_INITIALIZER;
#define MAX_STATES 256
static struct { MSampler key; uint64_t obj; } samplers_made[MAX_STATES];
static struct { MDepthStencil key; uint64_t obj; } ds_made[MAX_STATES];
static int nsamplers_made, nds_made;

static void d_newSamplerState(Ctx *c)
{
    uint64_t d = MARG(0);
    MSampler k;
    memset(&k, 0, sizeof k);
    k.minf = (uint32_t)pb_get(d, "minFilter", 0);
    k.magf = (uint32_t)pb_get(d, "magFilter", 0);
    k.mipf = (uint32_t)pb_get(d, "mipFilter", 0);
    k.s = (uint32_t)pb_get(d, "sAddressMode", 0);
    k.t = (uint32_t)pb_get(d, "tAddressMode", 0);
    k.r = (uint32_t)pb_get(d, "rAddressMode", 0);
    k.aniso = (uint32_t)pb_get(d, "maxAnisotropy", 1);
    k.compare = (uint32_t)pb_get(d, "compareFunction", 0);
    k.lod_min = (float)pb_getd(d, "lodMinClamp", 0, 0.0);
    k.lod_max = (float)pb_getd(d, "lodMaxClamp", 0, 1000.0);
    pthread_mutex_lock(&state_lock);
    for (int i = 0; i < nsamplers_made; i++)
        if (!memcmp(&samplers_made[i].key, &k, sizeof k)) {
            uint64_t o = samplers_made[i].obj;
            pthread_mutex_unlock(&state_lock);
            RET(objc_retain_obj(o));
            return;
        }
    pthread_mutex_unlock(&state_lock);
    uint64_t o = objc_new_object(&cls_Sampler);
    MSampler *s = objc_host(o);
    s->minf = (uint32_t)pb_get(d, "minFilter", 0);
    s->magf = (uint32_t)pb_get(d, "magFilter", 0);
    s->mipf = (uint32_t)pb_get(d, "mipFilter", 0);
    s->s = (uint32_t)pb_get(d, "sAddressMode", 0);
    s->t = (uint32_t)pb_get(d, "tAddressMode", 0);
    s->r = (uint32_t)pb_get(d, "rAddressMode", 0);
    s->aniso = (uint32_t)pb_get(d, "maxAnisotropy", 1);
    s->compare = (uint32_t)pb_get(d, "compareFunction", 0);
    s->lod_min = (float)pb_getd(d, "lodMinClamp", 0, 0.0);
    s->lod_max = (float)pb_getd(d, "lodMaxClamp", 0, 1000.0);
    gpu_lock();
    glGenSamplers(1, &s->gl);
    GLint minf;
    if (s->mipf == 0) minf = s->minf ? GL_LINEAR : GL_NEAREST;
    else if (s->mipf == 1) minf = s->minf ? GL_LINEAR_MIPMAP_NEAREST : GL_NEAREST_MIPMAP_NEAREST;
    else minf = s->minf ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_LINEAR;
    glSamplerParameteri(s->gl, GL_TEXTURE_MIN_FILTER, minf);
    glSamplerParameteri(s->gl, GL_TEXTURE_MAG_FILTER, s->magf ? GL_LINEAR : GL_NEAREST);
    glSamplerParameteri(s->gl, GL_TEXTURE_WRAP_S, gl_wrap(s->s));
    glSamplerParameteri(s->gl, GL_TEXTURE_WRAP_T, gl_wrap(s->t));
    glSamplerParameteri(s->gl, GL_TEXTURE_WRAP_R, gl_wrap(s->r));
    if (s->lod_max > 0)
        glSamplerParameterf(s->gl, GL_TEXTURE_MAX_LOD, s->lod_max);
    glSamplerParameterf(s->gl, GL_TEXTURE_MIN_LOD, s->lod_min);
    if (s->compare) {
        glSamplerParameteri(s->gl, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
        glSamplerParameteri(s->gl, GL_TEXTURE_COMPARE_FUNC, (GLint)gl_compare(s->compare));
    }
    gpu_unlock();
    pthread_mutex_lock(&state_lock);
    if (nsamplers_made < MAX_STATES) {
        samplers_made[nsamplers_made].key = k;
        samplers_made[nsamplers_made++].obj = objc_retain_obj(o);     /* kept */
    }
    pthread_mutex_unlock(&state_lock);
    RET(o);
}

static void read_stencil(uint64_t d, MStencil *s)
{
    s->compare = (uint32_t)pb_get(d, "stencilCompareFunction", 7);
    s->fail = (uint32_t)pb_get(d, "stencilFailureOperation", 0);
    s->depth_fail = (uint32_t)pb_get(d, "depthFailureOperation", 0);
    s->pass = (uint32_t)pb_get(d, "depthStencilPassOperation", 0);
    s->read_mask = (uint32_t)pb_get(d, "readMask", 0xFFFFFFFFu);
    s->write_mask = (uint32_t)pb_get(d, "writeMask", 0xFFFFFFFFu);
}
static void d_newDepthStencilState(Ctx *c)
{
    uint64_t d = MARG(0);
    if (seq_left > 0)
        rt_log("[seq] newDepthStencilState with %#llx (front %#llx back %#llx)\n", (unsigned long long)d,
               (unsigned long long)pb_existing_child(d, "frontFaceStencil"), (unsigned long long)pb_existing_child(d, "backFaceStencil"));
    MDepthStencil k;
    memset(&k, 0, sizeof k);
    k.compare = (uint32_t)pb_get(d, "depthCompareFunction", 7);
    k.write = (uint32_t)pb_get(d, "depthWriteEnabled", 0) & 1;
    uint64_t f = pb_existing_child(d, "frontFaceStencil"), b = pb_existing_child(d, "backFaceStencil");
    static int dslog = -1;
    if (dslog < 0)
        dslog = getenv("MINA_DSLOG") != NULL;
    if (dslog) {                         /* each distinct descriptor content once: keys, values */
        char line[1024];
        int n = 0;
        PropBag *bg = bag(d);
        for (int i = 0; i < bg->n && n < 900; i++) {
            uint64_t v = bg->p[i].v;
            Obj *o = v ? objc_obj(v) : NULL;
            if (o && strstr(o->cls->name, "Stencil")) {
                PropBag *sb = bag(v);
                n += snprintf(line + n, sizeof line - n, " %s{", bg->p[i].key);
                for (int j = 0; j < sb->n && n < 900; j++)
                    n += snprintf(line + n, sizeof line - n, "%s=%llx ", sb->p[j].key, (unsigned long long)sb->p[j].v);
                n += snprintf(line + n, sizeof line - n, "}");
            } else {
                n += snprintf(line + n, sizeof line - n, " %s=%llx", bg->p[i].key, (unsigned long long)v);
            }
        }
        static char seen[64][1024];
        static int nseen;
        int dup = 0;
        for (int i = 0; i < nseen && !dup; i++)
            dup = strcmp(seen[i], line) == 0;
        if (!dup && nseen < 64) {
            strcpy(seen[nseen++], line);
            rt_log("[ds]%s\n", line);
        }
    }
    k.stencil_enabled = f || b;
    read_stencil(f, &k.front);
    read_stencil(b ? b : f, &k.back);
    if (dslog) {                         /* each distinct state built */
        static MDepthStencil seen[64];
        static int nseen;
        int dup = 0;
        for (int i = 0; i < nseen && !dup; i++)
            dup = !memcmp(&seen[i], &k, sizeof k);
        if (!dup && nseen < 64) {
            seen[nseen++] = k;
            rt_log("[dsk] cmp %u w %u st %d front %u/%u/%u/%u rm %x wm %x back %u/%u/%u/%u (f %#llx b %#llx)\n", k.compare,
                   k.write, k.stencil_enabled, k.front.compare, k.front.pass, k.front.fail, k.front.depth_fail,
                   k.front.read_mask, k.front.write_mask, k.back.compare, k.back.pass, k.back.fail, k.back.depth_fail,
                   (unsigned long long)f, (unsigned long long)b);
        }
    }
    pthread_mutex_lock(&state_lock);
    for (int i = 0; i < nds_made; i++)
        if (!memcmp(&ds_made[i].key, &k, sizeof k)) {
            uint64_t o = ds_made[i].obj;
            pthread_mutex_unlock(&state_lock);
            RET(objc_retain_obj(o));
            return;
        }
    uint64_t o = objc_new_object(&cls_DepthStencil);
    *(MDepthStencil *)objc_host(o) = k;
    if (nds_made < MAX_STATES) {
        ds_made[nds_made].key = k;
        ds_made[nds_made++].obj = objc_retain_obj(o);     /* kept */
    }
    pthread_mutex_unlock(&state_lock);
    RET(o);
}

/* ---- libraries, functions, pipelines -------------------------------------------------------- */

typedef struct MLib {
    int vs, fs;              /* shader indices found in this library (-1: none) */
} MLib;
typedef struct MFunc {
    int shader;
    int stage;
} MFunc;

static uint64_t fnv64(const uint8_t *p, size_t n)
{
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++)
        h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

static void d_newLibraryWithData(Ctx *c)
{
    /* dispatch_data_t from dispatch_data_create: +16 bytes, +24 size */
    uint64_t data = MARG(0);
    uint32_t bytes = (uint32_t)rt_ld64(G(data + 16));
    uint32_t size = (uint32_t)rt_ld64(G(data + 24));
    uint64_t h = fnv64(G(bytes), size);
    uint64_t o = objc_new_object(&cls_Library);
    MLib *l = objc_host(o);
    l->vs = l->fs = -1;
    for (int i = 0; i < g_shader_count; i++)
        if (g_shaders[i].hash == h) {
            if (g_shaders[i].stage == 0) l->vs = i;
            else l->fs = i;
        }
    if (l->vs < 0 && l->fs < 0)
        rt_log("metal: library %016llx (%u bytes) has no translated shader\n", (unsigned long long)h, size);
    RET(o);
}
static void lib_newFunctionWithName(Ctx *c)
{
    MLib *l = objc_host(SELF);
    const char *name = ns_cstr(MARG(0));
    int vertex = name && strstr(name, "vertex") != NULL;
    int idx = vertex ? l->vs : l->fs;
    if (idx < 0) {
        static int told;
        if (told++ < 8)
            rt_log("metal: function %s of a library without a translated shader: nil\n", name ? name : "?");
        RET(0);
        return;
    }
    uint64_t o = objc_new_object(&cls_Function);
    MFunc *f = objc_host(o);
    f->shader = idx;
    f->stage = vertex ? 0 : 1;
    RET(o);
}

static GLuint compile(GLenum type, const char *src, int index)
{
#if defined(__vita__)
    if (getenv("MINA_SHADER_MARKS")) {
        /* the emulator logs every open: the marks place a compiler crash */
        char mark[96];
        snprintf(mark, sizeof mark, "ux0:data/mina/mark_%s_%d", type == GL_VERTEX_SHADER ? "vs" : "fs", index);
        FILE *m = fopen(mark, "rb");
        if (m)
            fclose(m);
    }
#endif
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[4096];
        glGetShaderInfoLog(s, sizeof log, NULL, log);
        rt_fatal("shader %d does not compile:\n%s\n%s", index, log, src);
    }
    return s;
}

static void link_program(MPipeline *p);
static void pipe_dealloc(void *h)
{
    MPipeline *p = h;
    gpu_lock();
    if (p->prog && !p->shared_prog) glDeleteProgram(p->prog);
    if (p->vao) glDeleteVertexArrays(1, &p->vao);
    if (p->batch) {
        void metal_batch_forget(MPipeline *bp);
        metal_batch_forget(p->batch);       /* (a batch held with it is drawn first) */
        if (p->batch->vao) glDeleteVertexArrays(1, &p->batch->vao);
        free(p->batch->bplan);
        free(p->batch);
    }
    gpu_unlock();
}

#if defined(__vita__)
/* The vertex shader with vcb1[k].xyzw (k < 4) read from attribute mina_b<k>
 * instead: NULL when it reads vcb1 any other way (or not at all). */
static char *batch_vsrc(const char *src, int *rows)
{
    const char *decl = strstr(src, "uniform float4 vcb1[");
    const char *mainp = strstr(src, "void main(\n");
    if (!decl || !mainp || mainp < decl)
        return NULL;
    const char *decl_end = strchr(decl, '\n');
    const char *body = strstr(mainp, "\n{\n");
    const char *first_out = strstr(mainp, "\n    out ");
    if (!decl_end || !body || !first_out || first_out > body)
        return NULL;
    first_out++;
    size_t cap = strlen(src) + 512, n = 0;
    char *out = malloc(cap);
    int used = 0;
    for (const char *q = src; *q;) {
        if (q == decl) {                     /* the declaration goes */
            q = decl_end + 1;
            continue;
        }
        if (q == first_out) {
            /* after the shader's own inputs: vitaGL takes a program's first
             * attribute for the one at the lowest offset of a vertex */
            const char *ins = "    float4 mina_b0,\n    float4 mina_b1,\n    float4 mina_b2,\n    float4 mina_b3,\n";
            size_t l = strlen(ins);
            memcpy(out + n, ins, l);
            n += l;
        }
        if (!strncmp(q, "vcb1[", 5)) {
            int k = -1, len = 0;
            if (sscanf(q, "vcb1[%d].xyzw%n", &k, &len) != 1 || len == 0 || k < 0 || k > 3) {
                free(out);
                return NULL;
            }
            n += (size_t)sprintf(out + n, "mina_b%d", k);
            used |= 1 << k;
            q += len;
            continue;
        }
        if (n + 64 >= cap) {
            cap *= 2;
            out = realloc(out, cap);
        }
        out[n++] = *q++;
    }
    out[n] = 0;
    if (!used) {
        free(out);
        return NULL;
    }
    *rows = 4;
    return out;
}

/* The components each <prefix>N[R] row a shader reads, as bits of m[N][R].
 * The translated shaders load a row whole into a temporary ("t21 = fcb1[6].xyzw;")
 * and read its components ("t21.x"), or copy it ("t29 = t21;"): the components
 * read through those; anything else (an index that is not a number, a
 * temporary used whole) counts as all of them. */
static unsigned swz_bits(const char *q)
{
    unsigned m = 0;
    for (; *q == 'x' || *q == 'y' || *q == 'z' || *q == 'w' || *q == 'r' || *q == 'g' || *q == 'b' || *q == 'a'; q++)
        m |= 1u << (*q == 'x' || *q == 'r' ? 0 : *q == 'y' || *q == 'g' ? 1 : *q == 'z' || *q == 'b' ? 2 : 3);
    return m ? m : 15;
}
static int ident_at(const char *src, const char *q, size_t len)
{
    return (q == src || !(isalnum((unsigned char)q[-1]) || q[-1] == '_')) &&
           !(isalnum((unsigned char)q[len]) || q[len] == '_');
}
/* the components of temporary <name> read (depth: copies followed) */
static unsigned temp_reads(const char *src, const char *name, int depth)
{
    const size_t nl = strlen(name);
    unsigned m = 0;
    for (const char *q = src; (q = strstr(q, name)) != NULL; q += nl) {
        if (!ident_at(src, q, nl))
            continue;
        const char *after = q + nl;
        /* its definition ("    tN = ...;" or a declaration "float4 tN;") */
        const char *ls = q;
        while (ls > src && ls[-1] != '\n')
            ls--;
        while (*ls == ' ')
            ls++;
        if (ls == q && after[0] == ' ' && after[1] == '=' && after[2] == ' ')
            continue;
        if (*after == ';' && q > src && q[-1] == ' ' && ls != q)
            if (!strncmp(ls, "float", 5) || !strncmp(ls, "int", 3) || !strncmp(ls, "bool", 4))
                continue;
        if (*after == '.') {
            m |= swz_bits(after + 1);
            continue;
        }
        /* "tM = tN;": what tM reads */
        if (*after == ';' && q - ls > 4 && q[-3] == ' ' && q[-2] == '=' && q[-1] == ' ' && depth < 8) {
            char other[32];
            int ol = 0;
            while (ls + ol < q - 3 && ol < 31 && ls[ol] != ' ')
                ol++;
            memcpy(other, ls, (size_t)ol);
            other[ol] = 0;
            if (ol && ls + ol == q - 3) {
                m |= temp_reads(src, other, depth + 1);
                continue;
            }
        }
        return 15;
    }
    return m;
}
static void used_comps(const char *src, const char *prefix, uint8_t m[MAX_VBUF][32])
{
    const size_t pl = strlen(prefix);
    for (const char *q = src; (q = strstr(q, prefix)) != NULL; q += pl) {
        if (q > src && (isalnum((unsigned char)q[-1]) || q[-1] == '_'))
            continue;
        int n = 0, r = 0, len = 0, len2 = 0;
        if (sscanf(q + pl, "%d[%n", &n, &len) != 1 || len == 0 || n < 0 || n >= MAX_VBUF)
            continue;
        if (sscanf(q + pl + len, "%d]%n", &r, &len2) != 1 || len2 == 0 || r < 0 || r >= 32) {
            memset(m[n], 15, 32);            /* an index that is not a number: all of it */
            continue;
        }
        const char *after = q + pl + len + len2;
        unsigned c = 15;
        if (*after == '.') {
            c = swz_bits(after + 1);
            /* "    tN = <row>.xyzw;": what tN reads */
            const char *ls = q;
            while (ls > src && ls[-1] != '\n')
                ls--;
            while (*ls == ' ')
                ls++;
            const char *end = after + 1;
            while (isalpha((unsigned char)*end))
                end++;
            char name[32];
            int nl = 0;
            while (ls + nl < q && nl < 31 && ls[nl] != ' ')
                nl++;
            if (c == 15 && *end == ';' && nl && !strncmp(ls + nl, " = ", 3) && ls + nl + 3 == q) {
                memcpy(name, ls, (size_t)nl);
                name[nl] = 0;
                c = temp_reads(src, name, 0);
            }
        }
        m[n][r] |= (uint8_t)c;
    }
}

MPipeline *metal_batch_pipeline(MPipeline *p)
{
    if (p->batch || p->batch_tried)
        return p->batch;
    p->batch_tried = 1;
    if (p->vs < 0 || (p->attr_mask & 0xf000u) || getenv("MINA_NO_BATCH"))
        return NULL;
    /* one program per shader pair, as for the pipelines */
    static struct { int vs, fs; MPipeline t; } progs[256];
    static int nprogs;
    int i = 0;
    while (i < nprogs && !(progs[i].vs == p->vs && progs[i].fs == p->fs))
        i++;
    if (i == nprogs) {
        int rows = 0;
        char *src = batch_vsrc(g_shaders[p->vs].glsl, &rows);
        if (!src || nprogs == (int)(sizeof progs / sizeof progs[0])) {
            free(src);
            return NULL;
        }
        MPipeline *t = &progs[nprogs].t;
        memset(t, 0, sizeof *t);
        t->vs = p->vs;
        t->fs = p->fs;
        t->vsrc_override = src;
        t->batch_rows = rows;
        t->bmask = calloc(1, sizeof *t->bmask);
        used_comps(g_shaders[p->vs].glsl, "vcb", t->bmask->v);
        if (p->fs >= 0)
            used_comps(g_shaders[p->fs].glsl, "fcb", t->bmask->f);
        gpu_lock();
        link_program(t);
        gpu_unlock();
        progs[nprogs].vs = p->vs;
        progs[nprogs].fs = p->fs;
        nprogs++;
        rt_log("[batch] vs %d fs %d: a batching program (%u)\n", p->vs, p->fs, t->prog);
    }
    const MPipeline *t = &progs[i].t;
    MPipeline *b = malloc(sizeof *b);
    *b = *p;
    b->prog = t->prog;
    memcpy(b->vcb, t->vcb, sizeof b->vcb);
    memcpy(b->fcb, t->fcb, sizeof b->fcb);
    memcpy(b->vcb_size, t->vcb_size, sizeof b->vcb_size);
    memcpy(b->fcb_size, t->fcb_size, sizeof b->fcb_size);
    b->cb_ok = 0;
    memcpy(b->texb, t->texb, sizeof b->texb);
    b->ntex = t->ntex;
    b->yflip_loc = t->yflip_loc;
    b->depth_cmp_loc = t->depth_cmp_loc;
    b->dst_xform_loc = t->dst_xform_loc;
    b->dst_depth_unit = t->dst_depth_unit;
    b->shared_prog = 1;
    b->vsrc_override = t->vsrc_override;
    b->batch_rows = t->batch_rows;
    b->bmask = t->bmask;
    b->batch = NULL;
    b->batch_tried = 1;
    gpu_lock();
    glGenVertexArrays(1, &b->vao);
    gpu_unlock();
    p->batch = b;
    return b;
}
#else
MPipeline *metal_batch_pipeline(MPipeline *p) { (void)p; return NULL; }
void metal_batch_forget(MPipeline *bp) { (void)bp; }
#endif

/* GLSL 3.30 wants the interpolation qualifiers of the two stages to match:
 * copy the fragment shader's (flat / noperspective) onto the vertex outputs. */
static char *patch_vertex_outputs(const char *vs, const char *fs)
{
    size_t cap = strlen(vs) + 1024;
    char *out = malloc(cap);
    strcpy(out, vs);
    const char *quals[] = { "flat ", "noperspective " };
    for (int q = 0; q < 2; q++) {
        const char *p = fs;
        while ((p = strstr(p, quals[q])) != NULL) {
            const char *in = p + strlen(quals[q]);
            if (strncmp(in, "in ", 3) != 0) { p = in; continue; }
            const char *nm = strstr(in, "v_");
            const char *end = nm ? strchr(nm, ';') : NULL;
            if (!nm || !end) break;
            char name[96];
            snprintf(name, sizeof name, "%.*s;", (int)(end - nm), nm);
            /* find "out <type> name;" in the vertex shader */
            char *o = out;
            while ((o = strstr(o, "out ")) != NULL) {
                char *semi = strchr(o, ';');
                char *v = strstr(o, " v_");
                if (semi && v && v < semi && strncmp(v + 1, name, strlen(name)) == 0 &&
                    (o == out || o[-1] == '\n')) {
                    size_t ql = strlen(quals[q]);
                    memmove(o + ql, o, strlen(o) + 1);
                    memcpy(o, quals[q], ql);
                    break;
                }
                o += 4;
            }
            p = end;
        }
    }
    return out;
}

#if defined(__vita__)
/* The shader compiler (vitaShaRK, from glLinkProgram/glShaderSource) needs far
 * more stack than the game's threads have (512 KiB): run past their end, it
 * wrote over the heap (objects freed early, pointers like 0xd00000000). It
 * runs here, on one thread with a stack of its own, while the caller waits
 * (holding the GPU lock as before). */
#define BIG_STACK (4u << 20)
/* a Vita thread with Vita semaphores: a pthread for it never ran on the device
 * (the game stopped at its first shader) */
static SceUID big_work = -1, big_done = -1;
static void (*big_fn)(void *);
static void *big_arg;
static int big_worker(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    /* the stack below here painted: MINA_STACK_LOG logs the most the compiler used */
    uint8_t here;
    uint8_t *const top = &here - 256, *const lo = top - (BIG_STACK - 64 * 1024);
    const int measure = getenv("MINA_STACK_LOG") != NULL;
    if (measure)
        memset(lo, 0xA5, (size_t)(top - lo));
    size_t most = 0;
    for (;;) {
        sceKernelWaitSema(big_work, 1, NULL);
        big_fn(big_arg);
        if (measure) {
            const uint8_t *q = lo;
            while (q < top && *q == 0xA5)
                q++;
            const size_t used = (size_t)(top - q);
            if (used > most) {
                most = used;
                rt_log("[shader] the compiler used %u KiB of its stack (%u KiB never touched)\n", (unsigned)(used >> 10),
                       (unsigned)((size_t)(q - lo) >> 10));
            }
        }
        sceKernelSignalSema(big_done, 1);
    }
    return 0;
}
static void run_on_big_stack(void (*fn)(void *), void *arg)
{
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&lock);
    if (big_work < 0) {
        big_work = sceKernelCreateSema("mina_shc_work", 0, 0, 1, NULL);
        big_done = sceKernelCreateSema("mina_shc_done", 0, 0, 1, NULL);
        SceUID t = sceKernelCreateThread("mina_shader_compiler", big_worker, 0x10000100, BIG_STACK, 0,
                                         SCE_KERNEL_CPU_MASK_USER_ALL, NULL);
        if (big_work < 0 || big_done < 0 || t < 0 || sceKernelStartThread(t, 0, NULL) < 0)
            rt_fatal("metal: no thread for the shader compiler (%#x %#x %#x)", big_work, big_done, t);
        rt_log("[shader] compiler thread with a %u KiB stack\n", BIG_STACK >> 10);
    }
    big_fn = fn;
    big_arg = arg;
    sceKernelSignalSema(big_work, 1);
    sceKernelWaitSema(big_done, 1, NULL);
    pthread_mutex_unlock(&lock);
}
#endif

static void link_program_here(MPipeline *p);
static void link_program_cb(void *p) { link_program_here(p); }
static void link_program(MPipeline *p)
{
#if defined(__vita__)
    run_on_big_stack(link_program_cb, p);
#else
    link_program_here(p);
#endif
}
static void link_program_here(MPipeline *p)
{
    GL_DIRTY();
#if defined(__vita__)
    const char *fsrc = p->fs >= 0 ? g_shaders[p->fs].glsl : "void main(out float4 o0 : COLOR) { o0 = float4(0, 0, 0, 0); }\n";
    char *vsrc = strdup(p->vsrc_override ? p->vsrc_override : g_shaders[p->vs].glsl);
#else
    const char *fsrc = p->fs >= 0 ? g_shaders[p->fs].glsl : "#version 330 core\nvoid main() {}\n";
    if (getenv("MINA_DEBUG_FS"))
        fsrc = "#version 330 core\nlayout(location = 0) out vec4 o0;\nvoid main() { o0 = vec4(1.0, 0.0, 1.0, 1.0); }\n";
    char *vsrc = patch_vertex_outputs(g_shaders[p->vs].glsl, fsrc);
#endif
    GLuint vs = compile(GL_VERTEX_SHADER, vsrc, p->vs);
    GLuint fs = compile(GL_FRAGMENT_SHADER, fsrc, p->fs);
    free(vsrc);
    p->prog = glCreateProgram();
    glAttachShader(p->prog, vs);
    glAttachShader(p->prog, fs);
#if defined(__vita__)
    /* CG attributes are bound by name (a<N> is attribute N); vitaGL holds 16
     * bindings a program: a batching variant's 12..15 are its mina_b<k> */
    for (int i = 0; i < (p->vsrc_override ? 12 : MAX_ATTRS); i++) {
        char an[8];
        snprintf(an, sizeof an, "a%d", i);
        glBindAttribLocation(p->prog, (GLuint)i, an);
    }
    for (int k = 0; p->vsrc_override && k < p->batch_rows; k++) {
        char an[12];
        snprintf(an, sizeof an, "mina_b%d", k);
        glBindAttribLocation(p->prog, (GLuint)(12 + k), an);
    }
#endif
    glLinkProgram(p->prog);
    GLint ok;
    glGetProgramiv(p->prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[4096];
        glGetProgramInfoLog(p->prog, sizeof log, NULL, log);
        rt_fatal("program (vs %d, fs %d) does not link:\n%s", p->vs, p->fs, log);
    }
#if !defined(__vita__)
    /* vitaGL frees a deleted shader at once, even when a program uses it */
    glDeleteShader(vs);
    glDeleteShader(fs);
#endif
    for (int i = 0; i < MAX_VBUF; i++)
        p->vcb[i] = p->fcb[i] = -1;
    p->cb_ok = 0;
    p->ntex = 0;
    /* uniforms, read from the sources (GLSL or CG): "uniform <type> vcb<N>[K];",
     * "uniform <sampler> ftex<T>_s<S>;" (_r: texelFetch only, _ms: multisampled) */
    glUseProgram(p->prog);
    const char *srcs[2] = { g_shaders[p->vs].glsl, p->fs >= 0 ? g_shaders[p->fs].glsl : "" };
    for (int st = 0; st < 2; st++) {
        for (const char *q = srcs[st]; (q = strstr(q, "uniform ")) != NULL; q += 8) {
            char type[32], name[64];
            int count = 1;
            if (sscanf(q, "uniform %31s %63[A-Za-z0-9_][%d]", type, name, &count) < 2)
                continue;
            GLint loc = glGetUniformLocation(p->prog, name);
            if (loc < 0)
                continue;          /* optimized away */
            int n;
            if (sscanf(name, "vcb%d", &n) == 1 && n < MAX_VBUF) {
                p->vcb[n] = loc;
                p->vcb_size[n] = count;
            } else if (sscanf(name, "fcb%d", &n) == 1 && n < MAX_VBUF) {
                p->fcb[n] = loc;
                p->fcb_size[n] = count;
            } else if (strstr(name, "_texsize") && (name[0] == 'v' || name[0] == 'f') &&
                       sscanf(name + 1, "tex%d", &n) == 1) {
                for (int k = 0; k < p->ntex; k++)
                    if (p->texb[k].stage == (name[0] == 'f') && p->texb[k].tex == n)
                        p->texb[k].size_loc = loc;
            } else if ((name[0] == 'v' || name[0] == 'f') && sscanf(name + 1, "tex%d", &n) == 1 && p->ntex < 16) {
                const char *us = strchr(name, '_');
                int sm = (us && us[1] == 's') ? atoi(us + 2) : -1;
                int k = p->ntex++;
                p->texb[k].stage = name[0] == 'f';
                p->texb[k].tex = n;
                p->texb[k].samp = sm;
                p->texb[k].unit = k;
                p->texb[k].size_loc = -1;
                glUniform1i(loc, k);
            }
        }
    }
    glGenVertexArrays(1, &p->vao);
    p->yflip_loc = glGetUniformLocation(p->prog, "mina_yflip");
    p->depth_cmp_loc = glGetUniformLocation(p->prog, "mina_depth_cmp");
    p->dst_xform_loc = glGetUniformLocation(p->prog, "mina_dst_xform");
    p->dst_depth_unit = -1;
    GLint dl = glGetUniformLocation(p->prog, "mina_dst_depth");
    if (dl >= 0 && p->depth_cmp_loc >= 0) {
        p->dst_depth_unit = p->ntex;
        glUniform1i(dl, p->ntex);
    }
}

/* ---- pipeline reflection: what the engine binds per draw ---------------------------- */

typedef struct MArg {
    uint32_t type, index, size;     /* type: 0 buffer, 2 texture, 3 sampler */
} MArg;
typedef struct MRefl {
    uint64_t vargs, fargs;          /* NSArray of MTLArgument */
    /* the same as masks (md_refl_masks): buffers and textures by stage, a buffer over 4 KiB */
    uint64_t vbuf, vtex, fbuf, ftex;
    int big;
} MRefl;
static Class cls_Refl, cls_Arg;

static void arg_isActive(Ctx *c) { RET(1); }
static void arg_type(Ctx *c) { RET(((MArg *)objc_host(SELF))->type); }
static void arg_index(Ctx *c) { RET(((MArg *)objc_host(SELF))->index); }
static void arg_size(Ctx *c) { RET(((MArg *)objc_host(SELF))->size); }
static void arg_name(Ctx *c) { RET(ns_string_auto("arg")); }
static void refl_dealloc(void *h)
{
    objc_release_obj(((MRefl *)h)->vargs);
    objc_release_obj(((MRefl *)h)->fargs);
}
static void refl_vargs(Ctx *c) { RET(((MRefl *)objc_host(SELF))->vargs); }
static void refl_fargs(Ctx *c) { RET(((MRefl *)objc_host(SELF))->fargs); }
static const Method arg_m[] = {
    { "isActive", arg_isActive }, { "type", arg_type }, { "index", arg_index },
    { "bufferDataSize", arg_size }, { "name", arg_name }, { NULL, NULL },
};
static const Method refl_m[] = {
    { "vertexArguments", refl_vargs }, { "fragmentArguments", refl_fargs }, { NULL, NULL },
};
static Class cls_Arg = { "MTLArgument_GL", "NSObject", arg_m, NULL, sizeof(MArg), NULL };
static Class cls_Refl = { "MTLRenderPipelineReflection_GL", "NSObject", refl_m, NULL, sizeof(MRefl), refl_dealloc };

static void add_arg(uint64_t arr, uint32_t type, uint32_t index, uint32_t size)
{
    uint64_t a = objc_new_object(&cls_Arg);
    MArg *m = objc_host(a);
    m->type = type;
    m->index = index;
    m->size = size;
    ns_array_add(arr, a);
    objc_release_obj(a);
}

static uint64_t make_reflection(const MPipeline *p)
{
    uint64_t r = objc_new_object(&cls_Refl);
    MRefl *m = objc_host(r);
    m->vargs = ns_array_new();
    m->fargs = ns_array_new();
    for (int i = 0; i < MAX_VBUF; i++) {
        if (p->vcb[i] >= 0) {
            add_arg(m->vargs, 0, (uint32_t)i, (uint32_t)p->vcb_size[i] * 16);
            m->vbuf |= 1ull << (i & 63);
            m->big |= p->vcb_size[i] * 16 > 0x1000;
        }
        if (p->fcb[i] >= 0) {
            add_arg(m->fargs, 0, (uint32_t)i, (uint32_t)p->fcb_size[i] * 16);
            m->fbuf |= 1ull << (i & 63);
            m->big |= p->fcb_size[i] * 16 > 0x1000;
        }
    }
    for (int k = 0; k < p->ntex; k++) {
        uint64_t arr = p->texb[k].stage ? m->fargs : m->vargs;
        add_arg(arr, 2, (uint32_t)p->texb[k].tex, 0);
        if (p->texb[k].stage)
            m->ftex |= 1ull << (p->texb[k].tex & 63);
        else
            m->vtex |= 1ull << (p->texb[k].tex & 63);
        if (p->texb[k].samp >= 0)
            add_arg(arr, 3, (uint32_t)p->texb[k].samp, 0);
    }
    return objc_autorelease_obj(r);
}

/* what the game reads from a reflection: the buffers (type 0) and textures
 * (type 2) each stage uses, and whether a buffer is over 4 KiB */
int md_refl_masks(uint64_t refl, uint64_t *vbuf, uint64_t *vtex, uint64_t *fbuf, uint64_t *ftex)
{
    Obj *o = objc_obj(refl);
    if (!o || o->cls != &cls_Refl)
        return -1;
    const MRefl *m = o->host;
    *vbuf = m->vbuf;
    *vtex = m->vtex;
    *fbuf = m->fbuf;
    *ftex = m->ftex;
    return m->big;
}
uint64_t md_new(const char *cls_name)
{   /* [MTL...Descriptor new] for the descriptor classes */
    Class *k = objc_class_named(cls_name);
    return k ? objc_new_object(k) : 0;
}

uint32_t g_pipelines_made;          /* MINA_FPS */
static void d_newRenderPipelineState(Ctx *c)
{
    g_pipelines_made++;
    uint64_t reflection_out = strstr(gstr(c->x[1]), "reflection:") ? MARG(2) : 0;
    uint64_t d = MARG(0);
    uint64_t o = objc_new_object(&cls_Pipeline);
    MPipeline *p = objc_host(o);
    uint64_t vf = pb_get(d, "vertexFunction", 0), ff = pb_get(d, "fragmentFunction", 0);
    p->vs = vf ? ((MFunc *)objc_host(vf))->shader : -1;
    p->fs = ff ? ((MFunc *)objc_host(ff))->shader : -1;
    if (p->vs < 0) {
        /* Metal fails it (nil, an error): its draws are not drawn */
        static int told;
        if (told++ < 8)
            rt_log("metal: a pipeline without a vertex function (fs %d): nil\n", p->fs);
        objc_release_obj(o);
        if (reflection_out)
            rt_st64(G(reflection_out), 0);
        RET(0);
        return;
    }
    uint64_t vd = pb_existing_child(d, "vertexDescriptor");
    uint64_t attrs = pb_existing_child(vd, "attributes"), layouts = pb_existing_child(vd, "layouts");
    for (int i = 0; i < MAX_ATTRS; i++) {
        uint64_t a = pb_elem(attrs, i);
        if (!a || !pb_get(a, "format", 0))
            continue;
        p->attrs[i].format = (uint32_t)pb_get(a, "format", 0);
        p->attrs[i].offset = (uint32_t)pb_get(a, "offset", 0);
        p->attrs[i].buffer = (uint32_t)pb_get(a, "bufferIndex", 0);
        p->attr_mask |= 1u << i;
    }
    for (int i = 0; i < MAX_VBUF; i++) {
        uint64_t l = pb_elem(layouts, i);
        p->layouts[i].stride = (uint32_t)pb_get(l, "stride", 0);
        p->layouts[i].step_fn = (uint32_t)pb_get(l, "stepFunction", 1);
        p->layouts[i].step_rate = (uint32_t)pb_get(l, "stepRate", 1);
    }
    uint64_t colors = pb_existing_child(d, "colorAttachments");
    for (int i = 0; i < MAX_COLOR; i++) {
        uint64_t a = pb_elem(colors, i);
        MBlend *b = &p->color[i];
        b->format = (uint32_t)pb_get(a, "pixelFormat", 0);
        b->enabled = (uint32_t)pb_get(a, "blendingEnabled", 0) & 1;
        b->write_mask = (uint32_t)pb_get(a, "writeMask", 0xF);
        b->rgb_op = (uint32_t)pb_get(a, "rgbBlendOperation", 0);
        b->alpha_op = (uint32_t)pb_get(a, "alphaBlendOperation", 0);
        b->src_rgb = (uint32_t)pb_get(a, "sourceRGBBlendFactor", 1);
        b->dst_rgb = (uint32_t)pb_get(a, "destinationRGBBlendFactor", 0);
        b->src_a = (uint32_t)pb_get(a, "sourceAlphaBlendFactor", 1);
        b->dst_a = (uint32_t)pb_get(a, "destinationAlphaBlendFactor", 0);
    }
    p->depth_format = (uint32_t)pb_get(d, "depthAttachmentPixelFormat", 0);
    p->stencil_format = (uint32_t)pb_get(d, "stencilAttachmentPixelFormat", 0);
    p->samples = (uint32_t)pb_get(d, "rasterSampleCount", pb_get(d, "sampleCount", 1));
    gpu_lock();
    {   /* A pipeline's GL program depends on its two shaders only (the state is set
         * per draw): one is linked per pair and kept. The game keeps 31 pipelines
         * per shader by hash % 31, and two of its variants on one slot made it
         * make them again every frame: a shader compile each time on the Vita. */
        static struct { int vs, fs; MPipeline t; } progs[1024];
        static int nprogs;
        int i = 0;
        while (i < nprogs && !(progs[i].vs == p->vs && progs[i].fs == p->fs))
            i++;
        if (i < nprogs) {
            const MPipeline *t = &progs[i].t;
            p->prog = t->prog;
            memcpy(p->vcb, t->vcb, sizeof p->vcb);
            memcpy(p->fcb, t->fcb, sizeof p->fcb);
            memcpy(p->vcb_size, t->vcb_size, sizeof p->vcb_size);
            memcpy(p->fcb_size, t->fcb_size, sizeof p->fcb_size);
            p->cb_ok = 0;
            memcpy(p->texb, t->texb, sizeof p->texb);
            p->ntex = t->ntex;
            glGenVertexArrays(1, &p->vao);
            p->yflip_loc = t->yflip_loc;
            p->depth_cmp_loc = t->depth_cmp_loc;
            p->dst_xform_loc = t->dst_xform_loc;
            p->dst_depth_unit = t->dst_depth_unit;
            p->shared_prog = 1;
        } else {
            link_program(p);
            if (nprogs < (int)(sizeof progs / sizeof progs[0])) {
                progs[nprogs].vs = p->vs;
                progs[nprogs].fs = p->fs;
                progs[nprogs].t = *p;
                nprogs++;
                p->shared_prog = 1;
            }
        }
    }
    gpu_unlock();
    if (reflection_out)
        rt_st64(G(reflection_out), make_reflection(p));
    RET(o);
}

/* ---- buffers, textures, others: properties ------------------------------------------------- */

/* Staging memory changes hands under this lock: given back (by the game thread
 * making the next staging buffer, or by the renderer after an upload), made
 * again, read for an upload. The game builds its next frame while the renderer
 * draws (the frame slack): a buffer given back in the middle of its upload sent
 * the GPU zeros or another region's tiles (the console: "the map changed"). */
static pthread_mutex_t give_lock;
static pthread_once_t give_once = PTHREAD_ONCE_INIT;
static void give_init(void)
{
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&give_lock, &a);
}
void metal_staging_lock(void)
{
    pthread_once(&give_once, give_init);
    pthread_mutex_lock(&give_lock);
}
void metal_staging_unlock(void) { pthread_mutex_unlock(&give_lock); }

/* a staging buffer's memory, made again with the bytes it had when given back */
uint32_t metal_buf_mem_(MBuffer *b);
uint32_t metal_buf_mem(MBuffer *b)
{
    if (b->contents || b->gpu_only)
        return b->contents;
    metal_staging_lock();
    const uint32_t r = metal_buf_mem_(b);
    metal_staging_unlock();
    return r;
}
uint32_t metal_buf_mem_(MBuffer *b)
{
    if (!b->contents && !b->gpu_only) {
        b->contents = stage_alloc(b->length);
        if (!b->contents)
            rt_fatal("metal: no guest memory for a %u-byte buffer", b->length);
        if (b->saved)
            memcpy(G(b->contents), b->saved, b->saved_len);
        free(b->saved);
        b->saved = NULL;
        b->saved_len = 0;
        b->given_back = 0;
    }
    return b->contents;
}

/* A staging buffer's memory goes back, its bytes up to the last nonzero one kept (for
 * another upload). The copy (up to 1.25 MiB) and the clearing are done outside the
 * staging lock: held through them, they kept the game thread waiting in contents and
 * newBufferWithLength 10-17 ms on the console. The buffer is marked read meanwhile (not
 * given back twice); if its memory is asked for again meanwhile, it stays. Called without
 * the staging lock held. */
uint64_t g_gb_us[5];     /* the last give-back: lock wait, scan, copy, lock again, clear */
int metal_buf_give_back(MBuffer *b)
{
    uint64_t a_now(void);
    uint64_t gt = a_now();
    metal_staging_lock();
    { const uint64_t t = a_now(); g_gb_us[0] = t - gt; gt = t; }
    if (!b->contents || b->gpu_only || b->fresh || b->keep_contents || b->reading) {
        metal_staging_unlock();
        return 0;
    }
    const uint32_t mem = b->contents, asked = b->contents_asked;
    b->reading++;
    metal_staging_unlock();
    const uint8_t *m = G(mem);
    const uint32_t len = used_len(mem, b->length);
    { const uint64_t t = a_now(); g_gb_us[1] = t - gt; gt = t; }
    if (getenv("MINA_STAGINGLOG")) {
        uint32_t first = 0;
        while (first < len && m[first] == 0)
            first++;
        rt_log("[staging] %u bytes: data %u..%u\n", b->length, first, len);
    }
    uint8_t *keepb = len ? malloc(len) : NULL;
    if (len && keepb)
        memcpy(keepb, m, len);
    { const uint64_t t = a_now(); g_gb_us[2] = t - gt; gt = t; }
    metal_staging_lock();
    { const uint64_t t = a_now(); g_gb_us[3] = t - gt; gt = t; }
    b->reading--;
    const int ok = (!len || keepb) && b->contents == mem && b->contents_asked == asked && !b->keep_contents &&
                   !b->reading;
    if (ok) {
        free(b->saved);
        b->saved = keepb;
        b->saved_len = len;
        b->given_back = 1;
        b->contents = 0;
    }
    metal_staging_unlock();
    if (ok)
        stage_free(mem, b->length, len);
    else
        free(keepb);
    g_gb_us[4] = a_now() - gt;
    return ok;
}

static void b_contents(Ctx *c)
{
    MBuffer *b = objc_host(SELF);
    uint64_t a_now(void);
    const uint64_t t0 = a_now();
    metal_staging_lock();
    const uint64_t t1 = a_now();
    b->contents_asked++;
    if (!b->contents && !b->gpu_only) {
        /* the game writes through this pointer whenever: never given back again */
        static int told;
        if (told++ < 8) {
            char bt[512];
            guest_backtrace(bt, sizeof bt, 6);
            rt_log("metal: a %u-byte buffer's memory is asked for after its upload (%u bytes kept): it stays: %s\n",
                   b->length, b->saved_len, bt);
        }
        b->keep_contents = 1;
    }
    const uint32_t r = metal_buf_mem(b);
    metal_staging_unlock();
    const uint64_t t2 = a_now();
    if (t2 - t0 > 8000) {
        static int told;
        if (told++ < 40)
            rt_log("[buf] contents of a %u-byte buffer: %.1f ms (waiting for the staging lock %.1f)\n", b->length,
                   (t2 - t0) / 1000.0, (t1 - t0) / 1000.0);
    }
    RET(r);
}
static void b_length(Ctx *c) { RET(((MBuffer *)objc_host(SELF))->length); }
static void b_didModifyRange(Ctx *c) { (void)c; }

static void t_width(Ctx *c) { RET(((MTexture *)objc_host(SELF))->width); }
static void t_height(Ctx *c) { RET(((MTexture *)objc_host(SELF))->height); }
static void t_depth(Ctx *c) { RET(1); }
static void t_pixelFormat(Ctx *c) { RET(((MTexture *)objc_host(SELF))->format); }
static void t_textureType(Ctx *c) { RET(((MTexture *)objc_host(SELF))->type); }
static void t_mipmapLevelCount(Ctx *c) { RET(((MTexture *)objc_host(SELF))->mips); }
static void t_sampleCount(Ctx *c) { RET(((MTexture *)objc_host(SELF))->samples); }
static void t_usage(Ctx *c) { RET(((MTexture *)objc_host(SELF))->usage); }

static GLuint tex_fbo(MTexture *t, int level);

/* replaceRegion:mipmapLevel:withBytes:bytesPerRow: (region passed by pointer) */
static void tex_upload(MTexture *t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t level,
                       uint32_t slice, const uint8_t *src, uint32_t bpr)
{
    GL_DIRTY();
    metal_fold_write(t);
    t->clear_valid = 0;
    GLFmt f;
    gl_format(t->format, &f);
    GLenum target = tex_target(t);
    GLenum tt = target == GL_TEXTURE_CUBE_MAP ? (GLenum)(GL_TEXTURE_CUBE_MAP_POSITIVE_X + slice) : target;
    t->chash_ok = 0;
    if (!f.block_bytes && f.bpp && level == 0 && !x && !y && w == t->width && h == t->height && t->depth <= 1 &&
        (uint64_t)w * h <= 4096) {
        uint64_t hsh = 1469598103934665603ull ^ t->format ^ (uint64_t)w << 20 ^ (uint64_t)h << 40;
        for (uint32_t row = 0; row < h; row++)
            for (uint32_t k = 0; k < w * (uint32_t)f.bpp; k++)
                hsh = (hsh ^ src[(size_t)row * bpr + k]) * 1099511628211ull;
        t->chash = hsh;
        t->chash_ok = 1;
    }
    glBindTexture(target, t->gl);
    if (f.block_bytes) {
        GLsizei size = (GLsizei)(((w + 3) / 4) * ((h + 3) / 4) * (uint32_t)f.block_bytes);
        glCompressedTexSubImage2D(tt, (GLint)level, (GLint)x, (GLint)y, (GLsizei)w, (GLsizei)h, f.internal, size, src);
        return;
    }
#if defined(__vita__)
    uint8_t *packed = NULL;
    if (t->shift && f.bpp) {
        /* a box filter down to the GL texture (regions are taken whole cells);
         * one-channel textures hold palette indices: those are sampled, never mixed */
        uint32_t s = t->shift, n = 1u << s, bpp = (uint32_t)f.bpp;
        uint32_t dx = x >> s, dy = y >> s, dw = (w + n - 1) >> s, dh = (h + n - 1) >> s;
        packed = malloc((size_t)dw * dh * bpp);
        for (uint32_t r = 0; r < dh; r++)
            for (uint32_t col = 0; col < dw; col++)
                for (uint32_t ch = 0; ch < bpp; ch++) {
                    if (bpp == 1) {
                        packed[(size_t)r * dw + col] = src[(size_t)(r * n) * bpr + (size_t)(col * n)];
                        continue;
                    }
                    uint32_t sum = 0, cnt = 0;
                    for (uint32_t yy = r * n; yy < r * n + n && yy < h; yy++)
                        for (uint32_t xx = col * n; xx < col * n + n && xx < w; xx++, cnt++)
                            sum += src[(size_t)yy * bpr + (size_t)xx * bpp + ch];
                    packed[((size_t)r * dw + col) * bpp + ch] = (uint8_t)(cnt ? sum / cnt : 0);
                }
        glTexSubImage2D(tt, (GLint)level, (GLint)dx, (GLint)dy, (GLsizei)dw, (GLsizei)dh, f.format, f.type, packed);
        free(packed);
        return;
    }
    /* no GL_UNPACK_ROW_LENGTH: rows with padding are packed first */
    if (f.bpp && bpr != w * (uint32_t)f.bpp) {
        packed = malloc((size_t)w * h * (uint32_t)f.bpp);
        for (uint32_t row = 0; row < h; row++)
            memcpy(packed + (size_t)row * w * (uint32_t)f.bpp, src + (size_t)row * bpr, (size_t)w * (uint32_t)f.bpp);
        src = packed;
    }
    glTexSubImage2D(tt, (GLint)level, (GLint)x, (GLint)y, (GLsizei)w, (GLsizei)h, f.format, f.type, src);
    {
        GLenum err = glGetError();
        static int told;
        if (err && told++ < 16)
            rt_log("metal: upload to a %ux%u texture (format %u, %u mips, gl %u) at %u,%u %ux%u level %u: GL error 0x%x\n",
                   t->width, t->height, t->format, t->mips, t->gl, x, y, w, h, level, err);
    }
    free(packed);
#else
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, f.bpp ? (GLint)(bpr / (uint32_t)f.bpp) : 0);
    glTexSubImage2D(tt, (GLint)level, (GLint)x, (GLint)y, (GLsizei)w, (GLsizei)h, f.format, f.type, src);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
#endif
}
static void t_replaceRegion(Ctx *c)
{
    MTexture *t = objc_host(SELF);
    uint64_t r = MARG(0);   /* MTLRegion: origin{x,y,z}, size{w,h,d} */
    gpu_lock();
    const uint64_t t0 = spk_now();
    tex_upload(t, (uint32_t)rt_ld64(G(r)), (uint32_t)rt_ld64(G(r + 8)), (uint32_t)rt_ld64(G(r + 24)),
               (uint32_t)rt_ld64(G(r + 32)), (uint32_t)MARG(1), 0, G(MARG(2)), (uint32_t)MARG(3));
    g_spk_tex_us[spk_tid()] += spk_now() - t0;
    gpu_unlock();
}
/* getBytes:bytesPerRow:fromRegion:mipmapLevel: */
static void t_getBytes(Ctx *c)
{
    MTexture *t = objc_host(SELF);
    uint64_t r = MARG(2);
    uint32_t x = (uint32_t)rt_ld64(G(r)), y = (uint32_t)rt_ld64(G(r + 8));
    uint32_t w = (uint32_t)rt_ld64(G(r + 24)), h = (uint32_t)rt_ld64(G(r + 32));
    GLFmt f;
    gl_format(t->format, &f);
    gpu_lock();
    metal_fold_read(t);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, tex_fbo(t, (int)MARG(3)));
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ROW_LENGTH, f.bpp ? (GLint)(MARG(1) / (uint64_t)f.bpp) : 0);
    glReadPixels((GLint)x, (GLint)y, (GLsizei)w, (GLsizei)h, f.format, f.type, G(MARG(0)));
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    gpu_unlock();
}

static void obj_label(Ctx *c) { RET(0); }
static void obj_nop(Ctx *c) { (void)c; }
static void obj_device(Ctx *c) { RET(device); }

/* ---- render targets ----------------------------------------------------------------------- */

static GLuint tex_fbo(MTexture *t, int level)
{
    if (t->fbo_cache && level == 0)
        return t->fbo_cache;
    GLuint fbo;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    GLFmt f;
    gl_format(t->format, &f);
    GLenum att = f.depth ? (f.stencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT) : GL_COLOR_ATTACHMENT0;
    glFramebufferTexture2D(GL_FRAMEBUFFER, att, tex_target(t), t->gl, level);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (level == 0)
        t->fbo_cache = fbo;
    return fbo;
}

/* FBO cache keyed by attachments */
typedef struct FboEnt {
    GLuint tex[MAX_COLOR + 1];
    int level[MAX_COLOR + 1];
    GLuint fbo;
} FboEnt;
static FboEnt fbos[256];
static int nfbos;

/* A texture goes: the passes' framebuffers with it go too (GL gives a new
 * texture its name again, and a framebuffer kept for that name would draw
 * into the deleted one: black after the game's pixel scale option made its
 * targets again). gpu_lock held. */
static void fbo_forget(GLuint gl)
{
    if (!gl)
        return;
    for (int i = 0; i < nfbos;) {
        int uses = 0;
        for (int k = 0; k <= MAX_COLOR && !uses; k++)
            uses = fbos[i].tex[k] == gl;
        if (uses) {
            glDeleteFramebuffers(1, &fbos[i].fbo);
            fbos[i] = fbos[--nfbos];
        } else {
            i++;
        }
    }
}

static GLuint pass_fbo(MTexture **color, const int *levels, MTexture *depth, MTexture *stencil)
{
    FboEnt key;
    memset(&key, 0, sizeof key);
    for (int i = 0; i < MAX_COLOR; i++) {
        key.tex[i] = color[i] ? color[i]->gl : 0;
        key.level[i] = color[i] ? levels[i] : 0;
    }
    key.tex[MAX_COLOR] = depth ? depth->gl : (stencil ? stencil->gl : 0);
    for (int i = 0; i < nfbos; i++)
        if (memcmp(fbos[i].tex, key.tex, sizeof key.tex) == 0 && memcmp(fbos[i].level, key.level, sizeof key.level) == 0)
            return fbos[i].fbo;
    GLuint fbo;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    GLenum bufs[MAX_COLOR];
    int nb = 0;
    for (int i = 0; i < MAX_COLOR; i++) {
        if (color[i]) {
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + (GLenum)i, tex_target(color[i]),
                                   color[i]->gl, levels[i]);
            bufs[i] = GL_COLOR_ATTACHMENT0 + (GLenum)i;
            nb = i + 1;
        } else {
            bufs[i] = GL_NONE;
        }
    }
    glDrawBuffers(nb ? nb : 1, nb ? bufs : (GLenum[]){ GL_NONE });
    MTexture *ds = depth ? depth : stencil;
    if (ds) {
        GLFmt f;
        gl_format(ds->format, &f);
        if (ds->is_rb)
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, ds->gl);
        else
            glFramebufferTexture2D(GL_FRAMEBUFFER, f.stencil ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT,
                                   tex_target(ds), ds->gl, 0);
    }
    GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (st != GL_FRAMEBUFFER_COMPLETE)
        rt_log("metal: incomplete framebuffer (%#x)\n", st);
    if (nfbos < (int)(sizeof fbos / sizeof fbos[0])) {
        key.fbo = fbo;
        fbos[nfbos++] = key;
    }
    return fbo;
}

/* ---- command queue / buffer ------------------------------------------------------------------ */

typedef struct MCmdBuf {
    uint64_t handlers[8];
    int nhandlers;
    uint64_t present;        /* drawable */
    int committed;
} MCmdBuf;

static void q_commandBuffer(Ctx *c) { RET(objc_autorelease_obj(objc_new_object(&cls_CmdBuf))); }

void block_release(Ctx *c, uint64_t block);

static void cb_addCompletedHandler(Ctx *c)
{
    MCmdBuf *cb = objc_host(SELF);
    if (cb->nhandlers < 8) {
        cb->handlers[cb->nhandlers++] = block_copy(c, MARG(0));
    } else {
        static int told;
        if (told++ < 5)
            rt_log("[metal] a command buffer's completed handler past 8 dropped\n");
    }
}
static void cb_presentDrawable(Ctx *c)
{
    MCmdBuf *cb = objc_host(SELF);
    cb->present = objc_retain_obj(MARG(0));
}

#if !defined(MINA_NULL_GL)
/* MINA_DUMP=path: every 60th presented frame is written there (PPM, a
 * quarter of the size; "%d" in the path numbers the files) */
static void dump_frame(MTexture *t)
{
    static int frame, every = -1, full;
    const char *dump = getenv("MINA_DUMP");
    if (every < 0) {
        const char *v = getenv("MINA_DUMP_EVERY");     /* frames between dumps (60) */
        every = v && atoi(v) > 0 ? atoi(v) : 60;
        full = getenv("MINA_DUMP_FULL") != NULL;       /* the whole frame, not a quarter */
    }
    if (dump && ++frame % every == 0) {
        uint32_t W = t->width, H = t->height;
        uint8_t *px = malloc((size_t)W * H * 4);
#if defined(__vita__)
        /* vitaGL reads the bound GL_FRAMEBUFFER, and the GPU must be done */
        glFinish();
        glBindFramebuffer(GL_FRAMEBUFFER, tex_fbo(t, 0));
        glReadPixels(0, 0, (GLsizei)W, (GLsizei)H, GL_RGBA, GL_UNSIGNED_BYTE, px);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
#else
        glBindFramebuffer(GL_READ_FRAMEBUFFER, tex_fbo(t, 0));
        glReadPixels(0, 0, (GLsizei)W, (GLsizei)H, GL_RGBA, GL_UNSIGNED_BYTE, px);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
#endif
        char path[512];
        snprintf(path, sizeof path, dump, frame / every);
        FILE *f = fopen(path, "wb");
        if (f) {
            uint32_t step = full ? 1 : 4;
            fprintf(f, "P6 %u %u 255\n", W / step, H / step);
            for (uint32_t y = 0; y + step <= H; y += step)
                for (uint32_t x = 0; x + step <= W; x += step)
                    fwrite(px + 4 * (y * W + x), 1, 3, f);
            fclose(f);
        }
        free(px);
    }
}
#endif

void metal_present(uint64_t drawable);

static void cb_commit(Ctx *c)
{
    uint64_t self = SELF;
    MCmdBuf *cb = objc_host(self);
    cb->committed = 1;
    /* The completed handlers release the game thread for its next frame
     * (ycRenderWindow::Present's, the frame semaphore its ThreadMain waits on
     * before each frame). Every draw of this buffer is already issued (vitaGL
     * copies what it needs), so they run before the present: the game builds
     * its next frame while this one is swapped (MINA_LATE_SIGNAL=1: after) */
    static int late = -1;
    if (late < 0)
        late = getenv("MINA_LATE_SIGNAL") != NULL;
    if (!late) {
        for (int i = 0; i < cb->nhandlers; i++) {
            block_call(c, cb->handlers[i], 1, self);
            block_release(c, cb->handlers[i]);
        }
        cb->nhandlers = 0;
    }
    if (cb->present) {
        metal_present(cb->present);
        objc_release_obj(cb->present);
        cb->present = 0;
    }
    for (int i = 0; i < cb->nhandlers; i++) {
        block_call(c, cb->handlers[i], 1, self);
        block_release(c, cb->handlers[i]);
    }
    cb->nhandlers = 0;
}
static void cb_status(Ctx *c) { RET(((MCmdBuf *)objc_host(SELF))->committed ? 4 : 0); }

uint64_t metal_render_encoder(Ctx *c, uint64_t passdesc);
uint64_t metal_blit_encoder(Ctx *c);
/* not new/alloc/copy: the encoders come autoreleased, as in Cocoa */
static void cb_renderEncoder(Ctx *c) { RET(objc_autorelease_obj(metal_render_encoder(c, MARG(0)))); }
static void cb_blitEncoder(Ctx *c) { RET(objc_autorelease_obj(metal_blit_encoder(c))); }

/* ---- CAMetalLayer / drawable ---------------------------------------------------------------------- */

typedef struct MLayer {
    uint32_t format;
    uint64_t textures[3];
    int next;
    uint32_t w, h;
} MLayer;
typedef struct MDrawable {
    uint64_t texture;
} MDrawable;

static uint64_t the_layer;

uint64_t metal_layer_for_window(SDL_Window *w)
{
    (void)w;
    if (!the_layer) {
        the_layer = objc_new_object(&cls_Layer);
        MLayer *l = objc_host(the_layer);
        l->format = 80;
    }
    return the_layer;
}

static void layer_size(uint32_t *w, uint32_t *h)
{
#if defined(__vita__)
    *w = 960;
    *h = 544;
    return;
#endif
    int iw, ih;
    SDL_GL_GetDrawableSize(sdl_main_window(), &iw, &ih);
    *w = (uint32_t)iw;
    *h = (uint32_t)ih;
}

static void l_setPixelFormat(Ctx *c) { ((MLayer *)objc_host(SELF))->format = (uint32_t)MARG(0); }
static void l_pixelFormat(Ctx *c) { RET(((MLayer *)objc_host(SELF))->format); }
static void l_contentsScale(Ctx *c)
{
#if defined(__vita__)
    RETD(1.0);
    return;
#endif
    int lw, lh, pw, ph;
    SDL_GetWindowSize(sdl_main_window(), &lw, &lh);
    SDL_GL_GetDrawableSize(sdl_main_window(), &pw, &ph);
    RETD(lw ? (double)pw / lw : 1.0);
}
static void l_drawableSize(Ctx *c)
{
    uint32_t w, h;
    layer_size(&w, &h);
    c->v[0] = vset_f64(w);
    c->v[1] = vset_f64(h);
}
static void l_nextDrawable(Ctx *c)
{
    MLayer *l = objc_host(SELF);
    uint32_t w, h;
    layer_size(&w, &h);
    if (w != l->w || h != l->h) {
        for (int i = 0; i < 3; i++)
            if (l->textures[i])
                objc_release_obj(l->textures[i]);
        for (int i = 0; i < 3; i++) {
            l->textures[i] = metal_new_texture(2, l->format, w, h, 1, 1, 4, 2);
            ((MTexture *)objc_host(l->textures[i]))->is_drawable = 1;
        }
        l->w = w;
        l->h = h;
    }
    uint64_t d = objc_new_object(&cls_Drawable);
    ((MDrawable *)objc_host(d))->texture = objc_retain_obj(l->textures[l->next]);
    l->next = (l->next + 1) % 3;
    RET(objc_autorelease_obj(d));
}
static void dr_dealloc(void *h) { objc_release_obj(((MDrawable *)h)->texture); }
static void dr_texture(Ctx *c) { RET(((MDrawable *)objc_host(SELF))->texture); }
static void dr_present(Ctx *c) { metal_present(SELF); }

#if defined(__vita__) && !defined(MINA_NULL_GL)
/* A copy of a texture region (GL pixel coordinates of the Metal-sized
 * texture) to a region of a framebuffer (0: the screen), drawn with a quad:
 * vitaGL's glBlitFramebuffer draws only one triangle of its quad. flip_y
 * turns the copy upside down (Metal frames to the screen). */
static void copy_program_make(void *out)
{
    /* vitaGL declares gl_Position (POSITION) and gl_FragColor (COLOR) itself */
    static const char *vs =
        "void main(float2 position, float2 texcoord, out float2 vtex : TEXCOORD0)"
        " { vtex = texcoord; gl_Position = float4(position, 0.0, 1.0); }";
    static const char *fs =
        "uniform sampler2D tex;"
        " void main(float2 vtex : TEXCOORD0) { gl_FragColor = tex2D(tex, vtex); }";
    GLuint v = glCreateShader(GL_VERTEX_SHADER), f = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(v, 1, &vs, NULL);
    glCompileShader(v);
    glShaderSource(f, 1, &fs, NULL);
    glCompileShader(f);
    GLuint prog = glCreateProgram();
    glAttachShader(prog, v);
    glAttachShader(prog, f);
    glBindAttribLocation(prog, 0, "position");
    glBindAttribLocation(prog, 1, "texcoord");
    glLinkProgram(prog);
    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok)
        rt_fatal("metal: the copy shader does not link");
    *(GLuint *)out = prog;
}

int g_copy_rgb;          /* vita_copy_quad leaves the destination's alpha alone */
void vita_copy_quad(MTexture *src, float sx, float sy, float sw, float sh, GLuint dst_fbo, GLint dx, GLint dy,
                    GLsizei dw, GLsizei dh, int flip_y)
{
    GL_DIRTY();
    static GLuint prog;
    static GLint tex_loc;
    if (!prog) {
        run_on_big_stack(copy_program_make, &prog);
        tex_loc = glGetUniformLocation(prog, "tex");
    }
    float u0 = sx / (float)src->width, u1 = (sx + sw) / (float)src->width;
    float v0 = sy / (float)src->height, v1 = (sy + sh) / (float)src->height;
    float vb = flip_y ? v1 : v0, vt = flip_y ? v0 : v1;
    const float pos[12] = { -1, -1, 1, -1, -1, 1, -1, 1, 1, -1, 1, 1 };
    const float uv[12] = { u0, vb, u1, vb, u0, vt, u0, vt, u1, vb, u1, vt };
    glBindFramebuffer(GL_FRAMEBUFFER, dst_fbo);
    glViewport(dx, dy, dw, dh);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, g_copy_rgb ? GL_FALSE : GL_TRUE);
    glUseProgram(prog);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, src->gl);
    glBindSampler(0, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glUniform1i(tex_loc, 0);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, pos);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, uv);
    glDrawArrays(GL_TRIANGLES, 0, 6);
}
volatile RDbg g_rdbg;
#if defined(__vita__)
/* No frame for 15 s (after the first; level loads take a few): where the renderer is and what the game
 * thread does, once per stall - for the rare hangs at level loads */
extern volatile int g_game_stage;
/* each guest thread blocked in a wait (threads.c), a mutex's holder; the GPU lock's holder and
 * waiters; the last draw call */
static void watchdog_threads(void)
{
    extern const char *volatile g_tw_fn[32];
    extern volatile uint32_t g_tw_obj[32];
    extern volatile uint64_t g_tw_t0[32];
    extern volatile int g_par_active;
    uint64_t a_now(void);
    const uint64_t now = a_now();
    rt_log("[watchdog]   last draw call: prim %#x, %u, %u instances; %u render encoders; GPU lock: holder %#x (from %p); "
           "par_run active %d\n", g_rdbg.prim, g_rdbg.count, g_rdbg.instances, g_rdbg.passes, g_gpu_owner, g_gpu_owner_ra,
           g_par_active);
    for (int t = 0; t < 32; t++) {
        const char *fn = g_tw_fn[t];
        const uint32_t obj = g_tw_obj[t];
        if (fn)
            rt_log("[watchdog]   thread %d: in %s on %#x for %.1f s\n", t, fn, obj, (now - g_tw_t0[t]) / 1e6);
        if (fn && strstr(fn, "mutex_lock") && obj)
            rt_log("[watchdog]     mutex %#x held by thread %u\n", obj, rt_ld32(G(obj + 16)));
        if (g_gpu_wait_ra[t])
            rt_log("[watchdog]   thread %d: waits for the GPU lock (from %p)\n", t, g_gpu_wait_ra[t]);
    }
}
static int watchdog_entry(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    uint32_t last = 0;
    int still = 0, told = 0;
    for (;;) {
        sceKernelDelayThread(1000000);
        const uint32_t n = g_rdbg.presents;
        if (n != last) {
            last = n;
            still = 0;
            told = 0;
            continue;
        }
        if (++still >= 15 && !told) {
            told = 1;
            rt_log("[watchdog] no frame for %d s: renderer stage %d, pipeline %p (vs %d fs %d ntex %d, k %d), %u draws, "
                   "%u frames; game thread stage %d\n", still, g_rdbg.stage, g_rdbg.pipe, g_rdbg.vs, g_rdbg.fs,
                   g_rdbg.ntex, g_rdbg.k, g_rdbg.draws, n, g_game_stage);
            {
                extern volatile int vgl_swap_stage;
                extern SceUID gc_mutex[2];
                SceKernelSemaInfo a = { .size = sizeof a }, b = { .size = sizeof b };
                sceKernelGetSemaInfo(gc_mutex[0], &a);
                sceKernelGetSemaInfo(gc_mutex[1], &b);
                rt_log("[watchdog]   vitaGL swap stage %d (1 display queue, 2 GC handshake, 3 out of GPU memory); "
                       "GC push %d (%d waiting), pull %d (%d waiting)\n", vgl_swap_stage, a.currentCount,
                       a.numWaitThreads, b.currentCount, b.numWaitThreads);
            }
            if (g_rdbg.pipe) {
                const MPipeline *p = g_rdbg.pipe;
                rt_log("[watchdog]   pipeline now: vs %d fs %d ntex %d prog %u\n", p->vs, p->fs, p->ntex, p->prog);
            }
            watchdog_threads();
        }
        if (told && (still == 30 || still == 60 || still == 120)) {
            rt_log("[watchdog] still no frame after %d s: renderer stage %d, %u draws (last: prim %#x, %u, %u instances), "
                   "%u render encoders, game thread stage %d\n", still, g_rdbg.stage, g_rdbg.draws, g_rdbg.prim,
                   g_rdbg.count, g_rdbg.instances, g_rdbg.passes, g_game_stage);
            watchdog_threads();
        }
    }
    return 0;
}
static void watchdog_start(void)
{
    static int started;
    if (started)
        return;
    started = 1;
    SceUID t = sceKernelCreateThread("mina_watchdog", watchdog_entry, 191, 0x4000, 0, SCE_KERNEL_CPU_MASK_USER_ALL, NULL);
    if (t >= 0)
        sceKernelStartThread(t, 0, NULL);
}
#else
static void watchdog_start(void) {}
#endif

#endif

int g_present_frames;
void metal_present(uint64_t drawable)
{
    g_rdbg.stage = 19;
    GL_DIRTY();
    objc_frame_end();         /* GPU resources released 3 frames ago are freed */
    {
        void metal_bufage_report(void);
        metal_bufage_report();
    }
    {
        extern int g_framelog;
        static int frames, every = -1;
        if (every < 0) {
            const char *v = getenv("MINA_FRAMELOG");
            every = v ? atoi(v) : 0;
        }
        frames++;
        g_framelog = every > 0 && frames % every == 0 ? frames : 0;
        extern int g_present_frames;
        g_present_frames = frames;
        {
            void lk_ab_frame(int frames);
            lk_ab_frame(frames);
        }
        {   /* MINA_PFLOG=1: a line per presented frame (a profile window's frames, from the log) */
            static int pfl = -1;
            if (pfl < 0)
                pfl = getenv("MINA_PFLOG") != NULL;
            if (pfl)
                rt_log("[pf] %d\n", frames);
        }
        {
            void ains_snapshot(int k);
            ains_snapshot(1);
        }
#if defined(__vita__)
        void scenelog_frame(int frame);
        scenelog_frame(frames);
#endif
        extern int g_pass_index;
        g_pass_index = 0;
    }
    MTexture *t = objc_host(((MDrawable *)objc_host(drawable))->texture);
    gpu_lock();
#if defined(__vita__)
#if !defined(MINA_NULL_GL)
    /* vitaGL's glBlitFramebuffer draws one triangle of its quad here: the
     * frame goes to the screen with a quad of our own (Metal row 0 at the top) */
    {
        extern MTexture *g_show_tex;
        int direct_display(void);
        /* the drawable's content: drawn on the screen already, or a texture
         * a blit only aliased (see be_copyTexture), or the drawable itself */
        MTexture *src = g_show_tex ? g_show_tex : t->alias ? t->alias : t;
        if (g_show_tex || !t->on_display || !direct_display()) {
            void metal_standin_guard(void);
            metal_standin_guard();
            vita_copy_quad(src, 0, 0, (float)src->width, (float)src->height, 0, 0, 0, 960, 544, 1);
        }
        t->on_display = 0;
        t->alias = NULL;
        static int keep_show = -1;
        if (keep_show < 0)
            keep_show = getenv("MINA_SHOW_PASS") != NULL;
        if (!keep_show)
            g_show_tex = NULL;      /* MINA_SHOW_FS: only while that shader runs */
    }
    dump_frame(t);
    {
        /* MINA_FPS: every 2 s, frames per second, the time between frames and
         * how much of it is spent here waiting for the GPU (swap) */
        static int on = -1, frames;
        static uint64_t last, window, swap_us, frame_max;
        if (on < 0)
            on = getenv("MINA_FPS") != NULL;
        uint64_t t0 = sceKernelGetProcessTimeWide();
        {
            extern pthread_t g_present_thread;
            extern int g_present_thread_set;
            g_present_thread = pthread_self();
            g_present_thread_set = 1;
        }
        g_rdbg.stage = 20;
        vglSwapBuffers(GL_FALSE);
        g_rdbg.stage = 21;
        g_rdbg.presents++;
#ifdef MINA_GXD
        {
            extern uint32_t g_gxd_frame;
            g_gxd_frame++;
            void gxd_turn_tag(void);
            gxd_turn_tag();
        }
#endif
        watchdog_start();
        /* MINA_BREAKDOWN: the presenting thread's (the renderer's) frame: its instructions (the
         * icount app), its time blocked in the game's waits and in the GPU lock */
        extern int g_bd;
        static uint64_t r_ic0, r_ic, r_wt0, r_wt, r_lk0, r_lk;
        if (on) {
            uint64_t t1 = sceKernelGetProcessTimeWide();
            swap_us += t1 - t0;
            if (g_bd > 0) {
                extern uint64_t g_spk_wait_us[32];
                const uint64_t ic = v3k_icount(), wt = g_spk_wait_us[spk_tid()], lk = g_spk_lock_us[spk_tid()];
                if (r_ic0) {
                    r_ic += ic - r_ic0;
#ifdef MINA_GXD
                    {
                        /* MINA_GXD_AB: the frame's instructions by its turn (gxd.c) */
                        extern uint32_t g_gxd_frame;
                        extern uint64_t g_gxd_ic[2], g_gxd_frames[2], g_gxd_other_us[2];
                        int gxd_turn_of(uint32_t frame);
                        const int k = gxd_turn_of(g_gxd_frame - 1);
                        g_gxd_ic[k] += ic - r_ic0;
                        g_gxd_frames[k]++;
                        /* the frame's time that is not its instructions, waits, lock or swap */
                        if (last)
                            g_gxd_other_us[k] += (t1 - last) - (wt - r_wt0) - (lk - r_lk0) - (t1 - t0);
                    }
#endif
                    r_wt += wt - r_wt0;
                    r_lk += lk - r_lk0;
                }
                r_ic0 = ic;
                r_wt0 = wt;
                r_lk0 = lk;
            }
            if (last && t1 - last > frame_max)
                frame_max = t1 - last;
            last = t1;
            if (!window)
                window = t1;
            frames++;
            if (t1 - window >= 2000000) {
                /* MINA_TEST_FATAL=n: rt_fatal at the n-th [fps] line (the way out of a fatal
                 * with every other thread running, for tests) */
                static int test_fatal = -1;
                if (test_fatal < 0)
                    test_fatal = getenv("MINA_TEST_FATAL") ? atoi(getenv("MINA_TEST_FATAL")) : 0;
                if (test_fatal > 0 && --test_fatal == 0)
                    rt_fatal("MINA_TEST_FATAL");
                extern uint32_t g_fixed_updates, g_updates;
                extern uint64_t g_fixed_us, g_update_us;
                rt_log("[fps] %.1f fps, %.1f ms/frame (worst %.1f), %.1f ms of it waiting in swap; "
                       "%.2f updates (%.1f ms), %.2f fixed updates (%.1f ms) per frame\n",
                       frames * 1e6 / (double)(t1 - window), (t1 - window) / 1000.0 / frames, frame_max / 1000.0,
                       swap_us / 1000.0 / frames, g_updates / (double)frames, g_update_us / 1000.0 / frames,
                       g_fixed_updates / (double)frames, g_fixed_us / 1000.0 / frames);
                {
                    void bd_report(int frames, uint64_t window_us, uint64_t swap_us);
                    bd_report(frames, t1 - window, swap_us);
                    if (g_bd > 0) {
                        rt_log("[bd] the renderer per presented frame (ms, emulated): %.2f = instructions %.3f M (= %.2f ms at "
                               "240 M/s) + the game's waits %.2f + the GPU lock %.2f + swap %.2f + neither %.2f\n",
                               (t1 - window) / 1000.0 / frames, r_ic / 1e6 / frames, r_ic / 240000.0 / frames,
                               r_wt / 1000.0 / frames, r_lk / 1000.0 / frames, swap_us / 1000.0 / frames,
                               ((double)(t1 - window) - r_ic / 240.0 - (double)r_wt - (double)r_lk - (double)swap_us) / 1000.0 / frames);
                        {
                            void hle_report(int frames);
                            hle_report(frames);
#ifdef MINA_GXD
                            extern uint32_t g_gxd_skipped;
                            static uint32_t gxd_prev;
                            extern uint64_t g_gxd_ic[2], g_gxd_frames[2], g_gxd_other_us[2];
                            const double f0 = g_gxd_frames[0] ? (double)g_gxd_frames[0] : 1, f1 = g_gxd_frames[1] ? (double)g_gxd_frames[1] : 1;
                            rt_log("[gxd] sceGxm calls left out per presented frame: %.1f; the renderer a frame so far by turns of "
                                   "frames (with MINA_GXD_AB: made, left out): %.4f M instructions and %.2f ms besides them, waits "
                                   "and swap (%llu frames); %.4f M and %.2f ms (%llu)\n", (g_gxd_skipped - gxd_prev) / (double)frames,
                                   g_gxd_ic[0] / 1e6 / f0, (g_gxd_other_us[0] - g_gxd_ic[0] / 240.0) / 1000.0 / f0, (unsigned long long)g_gxd_frames[0],
                                   g_gxd_ic[1] / 1e6 / f1, (g_gxd_other_us[1] - g_gxd_ic[1] / 240.0) / 1000.0 / f1, (unsigned long long)g_gxd_frames[1]);
                            gxd_prev = g_gxd_skipped;
#endif
                        }
                        extern uint64_t g_sb_n[6], g_sb_bytes, g_ba_n, g_ba_v, g_ba_i, g_ba_20;
                        rt_log("[bd]   set_bytes per frame: %.0f calls (DrawCall's not copied %.0f, copied: <=128 %.0f, <=256 %.0f, <=512 %.0f, <=1024 %.0f, "
                               "more %.0f), %.1f KiB; batch_append: %.0f calls (%.0f of 20-byte vertices), %.0f vertices, "
                               "%.0f indices\n",
                               (g_sb_n[0] + g_sb_n[1] + g_sb_n[2] + g_sb_n[3] + g_sb_n[4] + g_sb_n[5]) / (double)frames, g_sb_n[5] / (double)frames,
                               g_sb_n[0] / (double)frames, g_sb_n[1] / (double)frames, g_sb_n[2] / (double)frames,
                               g_sb_n[3] / (double)frames, g_sb_n[4] / (double)frames, g_sb_bytes / 1024.0 / frames,
                               g_ba_n / (double)frames, g_ba_20 / (double)frames, g_ba_v / (double)frames,
                               g_ba_i / (double)frames);
                        memset(g_sb_n, 0, sizeof g_sb_n);
                        g_sb_bytes = g_ba_n = g_ba_v = g_ba_i = g_ba_20 = 0;
                        r_ic = r_wt = r_lk = 0;
                    }
                }
                extern uint32_t g_composites, g_bounds, g_depth_fs_draws, g_depth_restarts;
                rt_log("[fps]   per frame: %u Composite, %u UpdateBounds; %.1f depth-testing shader draws, %.1f scene restarts\n",
                       g_composites / frames, g_bounds / frames, g_depth_fs_draws / (double)frames,
                       g_depth_restarts / (double)frames);
                {
                    extern uint64_t g_rpu_slots;
                    rt_log("[fps]   render passes: %llu object slots looked at so far\n", (unsigned long long)g_rpu_slots);
                }
                {
                    extern uint64_t g_zone_us[8];
                    extern const char *const g_zone_name[8];
                    extern int g_zones;
                    if (g_zones > 0) {
                        char zb[512];
                        int zn = 0;
                        for (int k = 0; k < 8 && g_zone_name[k]; k++) {
                            zn += snprintf(zb + zn, sizeof zb - (size_t)zn, " %s %.2f", g_zone_name[k],
                                           g_zone_us[k] / 1000.0 / frames);
                            g_zone_us[k] = 0;
                        }
                        rt_log("[fps]   zones (ms per frame):%s\n", zb);
                    }
                    extern int g_pu_timed;
                    extern uint64_t g_pu_us, g_pu_n;
                    if (g_pu_timed > 0) {
                        rt_log("[fps]   GameAnim::PostUpdate doing something: %.2f ms, %.0f calls per frame (on two cores: the time of the runs)\n",
                               g_pu_us / 1000.0 / frames, (double)g_pu_n / frames);
                        g_pu_us = g_pu_n = 0;
                    }
                }
                {
                    extern uint32_t g_calls[24];
                    extern const char *const g_call_name[24];
                    static int on = -1;
                    if (on < 0)
                        on = getenv("MINA_CALLS") != NULL;
                    if (on && g_fixed_updates) {
                        char cb[512];
                        int cn = 0;
                        for (int k = 0; k < 24 && g_call_name[k]; k++)
                            cn += snprintf(cb + cn, sizeof cb - (size_t)cn, " %s %.1f", g_call_name[k],
                                           g_calls[k] / (double)g_fixed_updates);
                        rt_log("[fps]   calls per fixed update:%s\n", cb);
                    }
                    memset(g_calls, 0, sizeof g_calls);
                }
                g_composites = g_bounds = 0;
                g_depth_fs_draws = g_depth_restarts = 0;
#if defined(__vita__) && defined(MINA_VGL_DBG)
                {
                    extern uint32_t vgl_dbg_copies[4], vgl_dbg_bytes[4];
                    rt_log("[vgl] per frame: vertex copies %u (%u KiB) / %u (%u KiB), uniform copies %u (%u KiB) / %u (%u KiB)\n",
                           vgl_dbg_copies[0] / frames, vgl_dbg_bytes[0] / frames / 1024, vgl_dbg_copies[1] / frames,
                           vgl_dbg_bytes[1] / frames / 1024, vgl_dbg_copies[2] / frames, vgl_dbg_bytes[2] / frames / 1024,
                           vgl_dbg_copies[3] / frames, vgl_dbg_bytes[3] / frames / 1024);
                    memset(vgl_dbg_copies, 0, sizeof vgl_dbg_copies);
                    memset(vgl_dbg_bytes, 0, sizeof vgl_dbg_bytes);
                }
#endif
                {
                    extern uint64_t g_sem_wait_ns[32];
                    char b[256];
                    int n = 0;
                    for (int i = 0; i < 32; i++)
                        if (g_sem_wait_ns[i] / frames > 300000 && n < 200)
                            n += snprintf(b + n, sizeof b - n, " t%d %.1f", i, g_sem_wait_ns[i] / 1e6 / frames);
                    if (n)
                        rt_log("[fps]   semaphore waits per frame (ms):%s\n", b);
                    memset(g_sem_wait_ns, 0, sizeof g_sem_wait_ns);
                    extern uint32_t g_semwho_lr[16], g_semwho_tid[16];
                    extern uint64_t g_semwho_ns[16];
                    n = 0;
                    for (int i = 0; i < 16 && g_semwho_lr[i]; i++) {
                        if (g_semwho_ns[i] / frames > 100000 && n < 200)
                            n += snprintf(b + n, sizeof b - n, " t%u@%x %.1f", g_semwho_tid[i], g_semwho_lr[i],
                                          g_semwho_ns[i] / 1e6 / frames);
                        g_semwho_ns[i] = 0;
                    }
                    if (n)
                        rt_log("[fps]   semaphore waits by thread@semaphore (ms per frame):%s\n", b);
                    {
                        static int once;
                        if (n && !once++)
                            rt_log("[semwho] frame semaphores: 0x6033bf8 -> %#llx, 0x60336b8 -> %#llx\n",
                                   (unsigned long long)rt_ld64(G(0x6033bf8)), (unsigned long long)rt_ld64(G(0x60336b8)));
                    }
                }
                {
                    extern uint32_t g_recalcs, g_recalc_same;
                    if (g_recalcs)
                        rt_log("[fps]   %u world transform recalculations a frame, %u unchanged\n", g_recalcs / frames,
                               g_recalc_same / frames);
                    g_recalcs = g_recalc_same = 0;
                }
                extern uint64_t g_draw_ns, g_endenc_ns, g_present_sem_ns;
                extern uint32_t g_draw_calls;
                rt_log("[fps]   render: %u draws %.1f ms, pass ends %.1f ms; presenting thread blocked %.1f ms; "
                       "%.1f pipelines made\n",
                       g_draw_calls / frames, g_draw_ns / 1e6 / frames, g_endenc_ns / 1e6 / frames,
                       g_present_sem_ns / 1e6 / frames, g_pipelines_made / (double)frames);
                g_pipelines_made = 0;
                {
                    void objc_refsites_report(void);
                    static int every;
                    if (++every % 10 == 0)
                        objc_refsites_report();
                }
#if defined(__vita__)
                {
                    extern uint32_t g_batched_draws, g_batches;
                    extern uint32_t g_batch_why[8];
                    if (g_batches)
                        rt_log("[fps]   batches: %u draws in %u batches; not joined: key %u, constants %u, vertices %u, "
                               "no index data %u, encoder %u, pipeline %u\n", g_batched_draws / frames, g_batches / frames,
                               g_batch_why[0] / frames, g_batch_why[1] / frames, g_batch_why[2] / frames,
                               g_batch_why[3] / frames, g_batch_why[4] / frames, g_batch_why[5] / frames);
                    extern uint32_t g_key_why[8];
                    if (g_batch_why[0])
                        rt_log("[fps]   key breaks: depth/stencil state %u, stencil ref %u, cull %u, viewport/scissor %u, "
                               "depth bias %u, texture %u (%u of them in a binding past the first), sampler %u\n", g_key_why[0] / frames,
                               g_key_why[1] / frames, g_key_why[2] / frames, g_key_why[3] / frames, g_key_why[4] / frames,
                               g_key_why[5] / frames, g_key_why[7] / frames, g_key_why[6] / frames);
                    {
                        extern uint32_t g_key_same[3];
                        if (g_key_why[7])
                            rt_log("[fps]   key breaks past the first binding: %u with the same bytes in every differing one, "
                                   "%u with other bytes, %u not known (not uploaded whole)\n",
                                   g_key_same[0] / frames, g_key_same[1] / frames, g_key_same[2] / frames);
                        memset(g_key_same, 0, sizeof g_key_same);
                    }
                    memset(g_key_why, 0, sizeof g_key_why);
                    extern uint32_t g_empty_passes[2];
                    rt_log("[fps]   empty passes: %u skipped, %u drawn (their clears) per frame\n",
                           g_empty_passes[0] / frames, g_empty_passes[1] / frames);
                    memset(g_empty_passes, 0, sizeof g_empty_passes);
                    memset(g_batch_why, 0, sizeof g_batch_why);
                    g_batched_draws = g_batches = 0;
                }
#endif
                extern uint64_t g_dp_ns[4];
                if (g_dp_ns[0] + g_dp_ns[1] + g_dp_ns[2] + g_dp_ns[3]) {
                    rt_log("[fps]   indexed draws: setup %.1f ms, vertices %.1f ms, indices %.1f ms, GL draw %.1f ms\n",
                           g_dp_ns[0] / 1e6 / frames, g_dp_ns[1] / 1e6 / frames, g_dp_ns[2] / 1e6 / frames,
                           g_dp_ns[3] / 1e6 / frames);
                    memset(g_dp_ns, 0, sizeof g_dp_ns);
                }
                g_draw_ns = g_endenc_ns = g_present_sem_ns = 0;
                for (int k = 0; k < g_timed_count; k++) {
                    if (g_timed_calls[k])
                        rt_log("[fps]   %6.2f ms %6.1f calls  %s\n", g_timed_ns[k] / 1e6 / frames,
                               g_timed_calls[k] / (double)frames, g_timed_names[k]);
                    g_timed_ns[k] = 0;
                    g_timed_calls[k] = 0;
                }
                rt_icall_report(frames);
#if defined(__vita__)
                {   /* every 30 s: the guest heap (newlib's) and the staging pool */
                    static int every;
                    if (++every % 15 == 0) {
                        struct mallinfo mi = mallinfo();
                        char sl[96];
                        void slab_report(char *out, size_t n);
                        slab_report(sl, sizeof sl);
                        void heapstat_report(void);
                        heapstat_report();
                        gpu_locksites_report();
                        void objc_census(void);
                        objc_census();
                        rt_log("[mem] heap %.1f MiB, free %.1f MiB in %d pieces (%s); %d staging blocks pooled, arena %d of %d "
                               "free; video memory %.1f MiB free\n",
                               mi.arena / 1048576.0, mi.fordblks / 1048576.0, mi.ordblks, sl, nstage_pool,
                               nstage_arena_free, nstage_arena, vglMemFree(VGL_MEM_VRAM) / 1048576.0);
                    }
                }
#endif
                void rt_log_flush(void);
                rt_log_flush();
                g_draw_calls = 0;
                g_updates = g_fixed_updates = 0;
                g_fixed_us = g_update_us = 0;
                if (getenv("MINA_OBJSTATS")) {
                    void objc_stats(void);
                    objc_stats();
                }
                frames = 0;
                window = t1;
                swap_us = frame_max = 0;
            }
        }
    }
#endif
    gpu_unlock();
    return;
#endif
    int w, h;
    SDL_GL_GetDrawableSize(sdl_main_window(), &w, &h);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, tex_fbo(t, 0));
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    /* Metal layout (row 0 at the top) to the window (row 0 at the bottom);
     * the same size: GL_LINEAR draws nothing in a large window (3064x1990)
     * on macOS, without an error */
    glBlitFramebuffer(0, 0, (GLint)t->width, (GLint)t->height, 0, h, w, 0, GL_COLOR_BUFFER_BIT,
                      t->width == (uint32_t)w && t->height == (uint32_t)h ? GL_NEAREST : GL_LINEAR);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    dump_frame(t);
    SDL_GL_SwapWindow(sdl_main_window());
    gpu_unlock();
}

/* ---- class tables ---------------------------------------------------------------------------- */

static const Method device_m[] = {
    { "name", d_name }, { "newCommandQueue", d_newCommandQueue },
    { "newCommandQueueWithMaxCommandBufferCount:", d_newCommandQueue },
    { "newBufferWithLength:options:", d_newBufferWithLength },
    { "newBufferWithBytes:length:options:", d_newBufferWithBytes },
    { "newTextureWithDescriptor:", d_newTextureWithDescriptor },
    { "newSamplerStateWithDescriptor:", d_newSamplerState },
    { "newDepthStencilStateWithDescriptor:", d_newDepthStencilState },
    { "newLibraryWithData:error:", d_newLibraryWithData },
    { "newRenderPipelineStateWithDescriptor:error:", d_newRenderPipelineState },
    { "newRenderPipelineStateWithDescriptor:options:reflection:error:", d_newRenderPipelineState },
    { "supportsTextureSampleCount:", d_supportsSampleCount }, { "supportsFamily:", d_true },
    { "maxBufferLength", d_maxBufferLength }, { "hasUnifiedMemory", d_true },
    { NULL, NULL },
};
static const Method queue_m[] = {
    { "commandBuffer", q_commandBuffer }, { "commandBufferWithUnretainedReferences", q_commandBuffer },
    { "setLabel:", obj_nop }, { "label", obj_label }, { "device", obj_device },
    { NULL, NULL },
};
static const Method cmdbuf_m[] = {
    { "addCompletedHandler:", cb_addCompletedHandler }, { "presentDrawable:", cb_presentDrawable },
    { "commit", cb_commit }, { "waitUntilCompleted", obj_nop }, { "waitUntilScheduled", obj_nop },
    { "enqueue", obj_nop }, { "status", cb_status }, { "setLabel:", obj_nop }, { "label", obj_label },
    { "renderCommandEncoderWithDescriptor:", cb_renderEncoder }, { "blitCommandEncoder", cb_blitEncoder },
    { NULL, NULL },
};
static const Method buffer_m[] = {
    { "contents", b_contents }, { "length", b_length }, { "didModifyRange:", b_didModifyRange },
    { "setLabel:", obj_nop }, { "label", obj_label }, { "device", obj_device },
    { NULL, NULL },
};
static const Method texture_m[] = {
    { "width", t_width }, { "height", t_height }, { "depth", t_depth }, { "pixelFormat", t_pixelFormat },
    { "textureType", t_textureType }, { "mipmapLevelCount", t_mipmapLevelCount },
    { "sampleCount", t_sampleCount }, { "usage", t_usage }, { "arrayLength", t_depth },
    { "replaceRegion:mipmapLevel:withBytes:bytesPerRow:", t_replaceRegion },
    { "getBytes:bytesPerRow:fromRegion:mipmapLevel:", t_getBytes },
    { "setLabel:", obj_nop }, { "label", obj_label }, { "device", obj_device },
    { NULL, NULL },
};
static const Method simple_m[] = {
    { "setLabel:", obj_nop }, { "label", obj_label }, { "device", obj_device }, { NULL, NULL },
};
static const Method library_m[] = {
    { "newFunctionWithName:", lib_newFunctionWithName }, { "setLabel:", obj_nop }, { "label", obj_label },
    { NULL, NULL },
};
static const Method layer_m[] = {
    { "setPixelFormat:", l_setPixelFormat }, { "pixelFormat", l_pixelFormat },
    { "contentsScale", l_contentsScale }, { "drawableSize", l_drawableSize }, { "nextDrawable", l_nextDrawable },
    { "setDevice:", obj_nop }, { "setFramebufferOnly:", obj_nop }, { "setMagnificationFilter:", obj_nop },
    { "setDisplaySyncEnabled:", obj_nop }, { "setDrawableSize:", obj_nop }, { "setMaximumDrawableCount:", obj_nop },
    { "setContentsScale:", obj_nop }, { "setOpaque:", obj_nop }, { "device", obj_device },
    { NULL, NULL },
};
static const Method drawable_m[] = { { "texture", dr_texture }, { "present", dr_present }, { NULL, NULL } };

static Class cls_Device = { "MTLDevice_GL", "NSObject", device_m, NULL, 0, NULL };
static Class cls_Queue = { "MTLCommandQueue_GL", "NSObject", queue_m, NULL, 0, NULL };
static Class cls_CmdBuf = { "MTLCommandBuffer_GL", "NSObject", cmdbuf_m, NULL, sizeof(MCmdBuf), NULL, .poolable = 2 };
static Class cls_Buffer = { "MTLBuffer_GL", "NSObject", buffer_m, NULL, sizeof(MBuffer), buf_dealloc, .gpu_lifetime = 1 };
static Class cls_Texture = { "MTLTexture_GL", "NSObject", texture_m, NULL, sizeof(MTexture), tex_dealloc, .gpu_lifetime = 1 };
static Class cls_Sampler = { "MTLSamplerState_GL", "NSObject", simple_m, NULL, sizeof(MSampler), sampler_dealloc };
static Class cls_DepthStencil = { "MTLDepthStencilState_GL", "NSObject", simple_m, NULL, sizeof(MDepthStencil), NULL };
static Class cls_Library = { "MTLLibrary_GL", "NSObject", library_m, NULL, sizeof(MLib), NULL };
static Class cls_Function = { "MTLFunction_GL", "NSObject", simple_m, NULL, sizeof(MFunc), NULL };
static Class cls_Pipeline = { "MTLRenderPipelineState_GL", "NSObject", simple_m, NULL, sizeof(MPipeline), pipe_dealloc };
/* a render pipeline state's host struct, NULL when obj is not a live one (*cls: what it is then) */
MPipeline *metal_pipeline_of(uint64_t obj, const char **cls)
{
    Obj *o = obj ? objc_obj(obj) : NULL;
    if (o && o->cls == &cls_Pipeline)
        return o->host;
    if (cls)
        *cls = o ? o->cls->name : NULL;
    return NULL;
}
static Class cls_Layer = { "CAMetalLayer", "NSObject", layer_m, NULL, sizeof(MLayer), NULL };
static Class cls_Drawable = { "CAMetalDrawable_GL", "NSObject", drawable_m, NULL, sizeof(MDrawable), dr_dealloc };

extern Class cls_RenderEnc, cls_BlitEnc;

Class *metal_class_texture(void) { return &cls_Texture; }
Class *metal_class_buffer(void) { return &cls_Buffer; }

void metal_init_classes(void);
Class *const g_classes_metal[] = {
    &cls_PropBag, &cls_BagArray, &cls_TextureDesc, &cls_SamplerDesc, &cls_DepthStencilDesc, &cls_StencilDesc,
    &cls_PipelineDesc, &cls_PipelineColorDesc, &cls_VertexDesc, &cls_VertexAttrDesc, &cls_VertexLayoutDesc,
    &cls_PipelineBufferDesc, &cls_PassDesc, &cls_PassColorDesc, &cls_PassDepthDesc, &cls_PassStencilDesc,
    &cls_Device, &cls_Queue, &cls_CmdBuf, &cls_Buffer, &cls_Texture, &cls_Sampler, &cls_DepthStencil,
    &cls_Library, &cls_Function, &cls_Pipeline, &cls_Layer, &cls_Drawable, &cls_RenderEnc, &cls_BlitEnc,
    &cls_Arg, &cls_Refl,
    NULL,
};

void metal_init(void)
{
    define_children();
    cls_TextureDesc.cmethods = td_cmethods;
    cls_PassDesc.cmethods = pd_cmethods;
}

/* MTLRenderPassDescriptor helpers for the encoder */
void metal_pass_info(uint64_t pd, uint64_t *color, uint64_t *depth, uint64_t *stencil)
{
    uint64_t colors = pb_existing_child(pd, "colorAttachments");
    for (int i = 0; i < MAX_COLOR; i++)
        color[i] = pb_elem(colors, i);
    *depth = pb_existing_child(pd, "depthAttachment");
    *stencil = pb_existing_child(pd, "stencilAttachment");
}
GLuint metal_pass_fbo(MTexture **color, const int *levels, MTexture *depth, MTexture *stencil)
{
    return pass_fbo(color, levels, depth, stencil);
}
GLuint metal_tex_fbo(MTexture *t, int level) { return tex_fbo(t, level); }
void metal_tex_upload(MTexture *t, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t level, uint32_t slice,
                      const uint8_t *src, uint32_t bpr)
{
    tex_upload(t, x, y, w, h, level, slice, src, bpr);
}
GLenum metal_tex_target(const MTexture *t) { return tex_target(t); }
GLenum metal_gl_compare(uint32_t f) { return gl_compare(f); }

const ImportImpl g_impl_metal[] = {
    { "_MTLCreateSystemDefaultDevice", imp_MTLCreateSystemDefaultDevice, 0, NULL },
    { NULL, NULL, 0, NULL },
};

/* (MINA_BUFAGE) every 30 s: the buffers alive for over 10 s, by maker and length */
void metal_bufage_report(void)
{
    bufage_frame++;
    if (bufage <= 0 || bufage_frame % 1800)
        return;
    struct { const char *fn; uint32_t len; int n; } g[16];
    int ng = 0;
    pthread_mutex_lock(&bufs_lock);
    for (int i = 0; i < nlive_bufs; i++) {
        const MBuffer *b = live_bufs[i];
        if (bufage_frame - b->born < 600)
            continue;
        int k = 0;
        while (k < ng && !(g[k].fn == b->maker_fn && g[k].len == b->length))
            k++;
        if (k == ng && ng < 16)
            g[ng++] = (typeof(g[0])){ b->maker_fn, b->length, 0 };
        if (k < 16)
            g[k].n++;
    }
    const int all = nlive_bufs;
    pthread_mutex_unlock(&bufs_lock);
    rt_log("[bufage] %d buffers alive\n", all);
    for (int k = 0; k < ng; k++)
        if (g[k].n > 4)
            rt_log("[bufage] %d buffers of %u bytes over 10 s old, made by %s\n", g[k].n, g[k].len,
                   g[k].fn ? g[k].fn : "-");
}

void metal_buffer_describe(void *host, uint32_t *len, const char **fn)
{
    const MBuffer *b = host;
    *len = b->length;
    *fn = b->maker_fn;
}

/* MINA_LK_AB=bits (cpu.c's g_lk_old): the turns, and the guest instructions of each presented frame
 * on this thread and of each fixed update on the game thread (v3k_icount, Vita3K-icount.app) */
int g_lk_ab;
static uint64_t lk_ic[2][2], lk_n[2][2];
/* the pieces' own calls and instructions (any thread), and the locks they took, by turn */
#define LK_M 11
static const char *const lk_mname[LK_M] = {"rt_log", "objc_sel", "ycSysAllocator::Free", "gmalloc", "gfree",
                                           "objc_new_object", "dealloc", "host_tls", "__getreent",
                                           "pthread_self", "data_extent"};
static const char *const lk_cname[5] = {"small blocks' size locks", "pool_lock", "objc_sel's objc_lock",
                                        "scratch_lock", "objc_lock for a new object"};
static uint64_t lk_mn[2][LK_M], lk_mi[2][LK_M], lk_c[2][5];
void lk_meas(int m, uint64_t i0)
{
    extern int g_lk_old;
    const uint64_t i = v3k_icount();
    const int t = g_lk_old != 0;
    __atomic_add_fetch(&lk_mn[t][m], 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&lk_mi[t][m], i - i0, __ATOMIC_RELAXED);
}
void lk_cnt(int k)
{
    extern int g_lk_old;
    __atomic_add_fetch(&lk_c[g_lk_old != 0][k], 1, __ATOMIC_RELAXED);
}
void lk_ab_game(uint64_t n)
{
    extern int g_lk_old;
    const int t = g_lk_old != 0;
    lk_ic[1][t] += n;
    lk_n[1][t]++;
}
void lk_ab_frame(int frames)
{
    static int bits = -1;
    static uint64_t i0;
    extern int g_lk_old;
    if (bits < 0) {
        const char *v = getenv("MINA_LK_AB");
        bits = v ? (int)strtol(v, NULL, 0) : 0;
        g_lk_ab = bits && v3k_icount_on();
        if (g_lk_ab)
            rt_log("[lkab] pieces as before by turns: %#x\n", bits);
    }
    if (!g_lk_ab)
        return;
    const uint64_t i = v3k_icount();
    if (i0) {
        lk_ic[0][g_lk_old != 0] += i - i0;
        lk_n[0][g_lk_old != 0]++;
    }
    g_lk_old = ((frames >> 5) & 1) ? bits : 0;
    i0 = v3k_icount();
    if ((frames & 511) == 0 && lk_n[0][0] && lk_n[0][1] && lk_n[1][0] && lk_n[1][1])
        rt_log("[lkab] instructions per presented frame (this thread): new %.0f, as before %.0f; per fixed update "
               "(game thread): new %.0f, as before %.0f\n",
               (double)lk_ic[0][0] / lk_n[0][0], (double)lk_ic[0][1] / lk_n[0][1], (double)lk_ic[1][0] / lk_n[1][0],
               (double)lk_ic[1][1] / lk_n[1][1]);
    if ((frames & 511) == 0 && lk_n[0][0] && lk_n[0][1]) {
        for (int m = 0; m < LK_M; m++)
            if (lk_mn[0][m] && lk_mn[1][m])
                rt_log("[lkab]   %s: new %.1f calls per presented frame, %.1f instructions each; as before %.1f, %.1f\n",
                       lk_mname[m], (double)lk_mn[0][m] / lk_n[0][0], (double)lk_mi[0][m] / lk_mn[0][m],
                       (double)lk_mn[1][m] / lk_n[0][1], (double)lk_mi[1][m] / lk_mn[1][m]);
        for (int k = 0; k < 5; k++)
            rt_log("[lkab]   %s taken per presented frame: new %.1f, as before %.1f\n", lk_cname[k],
                   (double)lk_c[0][k] / lk_n[0][0], (double)lk_c[1][k] / lk_n[0][1]);
    }
}
