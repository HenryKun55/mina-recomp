/* Indirect calls, host->guest calls and fatal guest errors. */
#include "runtime.h"

#include <pthread.h>
#include <string.h>
#if !defined(__vita__)
#include <execinfo.h>
#endif

/* address -> function: open addressing over entries that never change once
 * made (call sites keep pointers to them, see RT_CALL_IC) */
static GuestFunc *hash_ent;
static uint32_t hash_mask;

#define HASH(a) (((a) >> 2) * 0x9E3779B1u)

static void hash_put(uint32_t a, GuestFn fn)
{
    uint32_t h = HASH(a) & hash_mask;
    while (hash_ent[h].addr)
        h = (h + 1) & hash_mask;
    hash_ent[h].addr = a;
    hash_ent[h].fn = fn;
}

void cpu_init(void)
{
    uint32_t size = 1;
    while (size < g_guest_func_count * 2 + g_stub_count * 2)
        size <<= 1;
    hash_mask = size - 1;
    hash_ent = calloc(size, sizeof *hash_ent);
    for (uint32_t k = 0; k < g_guest_func_count; k++)
        hash_put(g_guest_funcs[k].addr, g_guest_funcs[k].fn);
    /* stubs: code that takes the address of a stub calls the import */
    for (uint32_t k = 0; k < g_stub_count; k++)
        hash_put(g_stubs[k].addr, g_import_fns[g_stubs[k].import]);
}

static const GuestFunc *cpu_entry(uint32_t a)
{
    uint32_t h = HASH(a) & hash_mask;
    while (hash_ent[h].addr) {
        if (hash_ent[h].addr == a)
            return &hash_ent[h];
        h = (h + 1) & hash_mask;
    }
    return NULL;
}

GuestFn cpu_lookup(uint32_t a)
{
    if (a >= GUEST_THUNK_BASE && a < GUEST_THUNK_END) {
        uint32_t i = (a - GUEST_THUNK_BASE) / 4;
        return i < g_import_count ? g_import_fns[i] : NULL;
    }
    const GuestFunc *e = cpu_entry(a);
    return e ? e->fn : NULL;
}

/* the guest function whose recompiled code contains host address pc (for
 * reports: which function made a bad call) */
const char *guest_func_at_host(const void *pc)
{
    uintptr_t best = 0;
    uint32_t bi = UINT32_MAX;
    for (uint32_t k = 0; k < g_guest_func_count; k++) {
        uintptr_t f = (uintptr_t)g_guest_funcs[k].fn;
        if (f <= (uintptr_t)pc && f > best) {
            best = f;
            bi = k;
        }
    }
    return bi == UINT32_MAX ? "?" : g_guest_func_names[bi];
}

void rt_call_ic(Ctx *c, uint64_t addr, const GuestFunc **ic)
{
    if (addr >> 32) {
        const void *ra = __builtin_return_address(0);
        rt_log("bad call from the recompiled %s (host %p)\n", guest_func_at_host(ra), ra);
        rt_bad_jump(c, 0, addr);
    }
    uint32_t a = (uint32_t)addr;
    if (!(addr >> 32) && !(a >= GUEST_THUNK_BASE && a < GUEST_THUNK_END)) {
        const GuestFunc *e = cpu_entry(a);
        if (e) {
            __atomic_store_n(ic, e, __ATOMIC_RELAXED);
            e->fn(c);
            return;
        }
    }
    rt_call(c, addr);
}

void rt_call(Ctx *c, uint64_t addr)
{
    if (addr >> 32)
        rt_bad_jump(c, 0, addr);
    uint32_t a = (uint32_t)addr;
    if (a >= GUEST_THUNK_BASE && a < GUEST_THUNK_END) {
        uint32_t i = (a - GUEST_THUNK_BASE) / 4;
        c->cur_import = i;
        g_import_fns[i](c);
        return;
    }
    GuestFn fn = cpu_lookup(a);
    if (!fn) {
        /* the host code that asked for the jump (addr2line on the ELF) */
        rt_log("rt_call from host %p\n", __builtin_return_address(0));
        rt_bad_jump(c, 0, addr);
    }
    fn(c);
}

uint64_t guest_call(Ctx *c, uint64_t addr, int nargs, ...)
{
    va_list ap;
    va_start(ap, nargs);
    for (int k = 0; k < nargs && k < 8; k++)
        c->x[k] = va_arg(ap, uint64_t);
    va_end(ap);
    uint64_t sp = c->sp;
    c->sp = (sp - 256) & ~15ull;   /* stay clear of the caller's red zone */
    rt_call(c, addr);
    c->sp = sp;
    return c->x[0];
}

const char *func_name_at(uint32_t pc, uint32_t *start)
{
    /* g_guest_funcs is sorted by address */
    uint32_t lo = 0, hi = g_guest_func_count;
    while (hi - lo > 1) {
        uint32_t mid = (lo + hi) / 2;
        if (g_guest_funcs[mid].addr <= pc)
            lo = mid;
        else
            hi = mid;
    }
    *start = g_guest_funcs[lo].addr;
    return g_guest_func_names[lo];
}

static void report(Ctx *c, uint32_t pc)
{
    uint32_t start = 0;
    const char *name = func_name_at(pc, &start);
    rt_log("  at guest pc %#x in %s (function %#x, original %#llx)\n", pc, name, start,
            (unsigned long long)(start - GUEST_IMAGE_BASE + GUEST_ORIG_BASE));
    for (int i = 0; i < 31; i += 4) {
        rt_log("  ");
        for (int k = i; k < i + 4 && k < 31; k++)
            rt_log("x%-2d=%016llx ", k, (unsigned long long)c->x[k]);
        rt_log("\n");
    }
    rt_log("  sp=%016llx\n", (unsigned long long)c->sp);
#if !defined(__vita__)
    /* host frames of generated functions (f_<offset>) name the guest call chain */
    void *frames[64];
    int n = backtrace(frames, 64);
    char **syms = backtrace_symbols(frames, n);
    rt_log("  guest call chain:\n");
    for (int i = 0; i < n; i++) {
        const char *f = strstr(syms[i], " f_");
        if (getenv("MINA_BT")) rt_log("    [%s]\n", syms[i]);
        if (!f)
            continue;
        uint32_t off = (uint32_t)strtoul(f + 3, NULL, 16), st;
        const char *nm = func_name_at(off + GUEST_IMAGE_BASE, &st);
        rt_log("    %#x %s\n", off + GUEST_IMAGE_BASE, nm);
    }
    free(syms);
#endif
}

/* The process ended on a guest error. On the Vita through sceKernelExitProcess, never newlib's
 * abort() or exit(): their _exit frees the heap's block (_free_vita_newlib) while the other
 * threads still run, and the first to touch it dies on the unmapped memory: in Vita3K the main
 * thread's sceKernelLockLwMutex on a mutex in the heap, or the audio thread's buffer, a second
 * crash whose report (Vita3K-*.ips, EXC_BAD_ACCESS in call_import) hid the first. abort() itself
 * is wrapped (-Wl,--wrap=abort) for the libraries' own. */
#if defined(__vita__)
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#endif
__attribute__((noreturn)) void rt_exit_process(int code)
{
#if defined(__vita__)
    sceKernelExitProcess(code);
    for (;;)   /* (Vita3K returns from it and ends the process from its own thread) */
        sceKernelDelayThread(1000000);
#else
    (void)code;
    abort();
#endif
}
#if defined(__vita__)
__attribute__((noreturn)) void __wrap_abort(void)
{
    rt_log("abort()\n");
    rt_exit_process(134);
}
#endif

void rt_unimpl(Ctx *c, uint32_t pc, const char *what)
{
    rt_log("unimplemented: %s\n", what);
    report(c, pc);
    rt_exit_process(1);
}

void rt_trap(Ctx *c, uint32_t pc, uint32_t imm)
{
    rt_log("guest trap (brk #%u)\n", imm);
    report(c, pc);
    rt_exit_process(1);
}

void rt_promo_bad(Ctx *c, uint32_t pc, int slot)
{
    /* the first ones, each pc once */
    static uint32_t seen[64];
    static int n;
    (void)c;
    for (int i = 0; i < n; i++)
        if (seen[i] == pc)
            return;
    if (n < 64) {
        seen[n++] = pc;
        rt_log("[promo] slot %d differs from the stack at %#x\n", slot, pc);
    }
}

void rt_bad_jump(Ctx *c, uint32_t pc, uint64_t target)
{
    rt_log("bad jump to %#llx\n", (unsigned long long)target);
    report(c, pc);
    rt_exit_process(1);
}

#if defined(__vita__)
/* No terminal on the Vita: the log goes to ux0:data/mina/mina.log (sceIo
 * directly, so it survives an abort). */
#include <psp2/io/fcntl.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>
#include <stdlib.h>
/* Writes to the memory card take tens of ms (each opens the file: what is
 * written survives a crash). Lines starting with '[' (the periodic reports and
 * diagnostics) wait in a buffer that a thread of the lowest priority writes
 * every 100 ms: in the presenting thread (the [fps] report, every 2 s) they
 * were a 70-120 ms hitch on the console. Any other line (errors, crash
 * reports) is written at once, after what waits. */
static SceUID log_fd = -1;
static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;   /* the buffer */
static pthread_mutex_t io_lock = PTHREAD_MUTEX_INITIALIZER;    /* the file (taken after log_lock) */
static char log_hold[65536], log_out[65536];
static int log_held, log_writer;
static void log_put(const char *p, int n)
{
    if (n <= 0)
        return;
    if (log_fd < 0) {                          /* the last run's log kept (a crash's, the game opened again) */
        sceIoRemove("ux0:data/mina/mina-prev.log");
        sceIoRename("ux0:data/mina/mina.log", "ux0:data/mina/mina-prev.log");
    }
    int flags = SCE_O_WRONLY | SCE_O_CREAT | (log_fd < 0 ? SCE_O_TRUNC : SCE_O_APPEND);
    SceUID fd = sceIoOpen("ux0:data/mina/mina.log", flags, 0666);
    if (fd >= 0) {
        sceIoWrite(fd, p, (SceSize)n);
        sceIoClose(fd);
        log_fd = 1;
    }
}
/* with log_lock held: the buffer out to the file (io_lock taken, log_lock
 * released, so new lines can wait meanwhile) */
static void log_drain_locked(void)
{
    const int n = log_held;
    memcpy(log_out, log_hold, (size_t)n);
    log_held = 0;
    pthread_mutex_lock(&io_lock);
    pthread_mutex_unlock(&log_lock);
    log_put(log_out, n);
    pthread_mutex_unlock(&io_lock);
}
static int log_writer_entry(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    for (;;) {
        sceKernelDelayThread(100000);
        pthread_mutex_lock(&log_lock);
        if (log_held)
            log_drain_locked();
        else
            pthread_mutex_unlock(&log_lock);
    }
    return 0;
}
/* v3k_icount: our Vita3K fork answers sceKernelGetThreadCpuAffinityMask for the UID 0x56334B21
 * ('V3K!', no thread has it) with the calling thread's executed guest instructions in r0:r1, or
 * with 0x56334B21 when asked with r1 = 0x50524F42 ('PROB'). The console answers the UID with an
 * error (and never sees the count call: v3k_icount_on asks first, once). An HLE call, so a read
 * costs a JIT exit on the host but adds no guest instructions beyond the call's own. */
#if defined(__vita__)
extern uint64_t v3k_affinity_call(SceUID uid, uint32_t arg) __asm__("sceKernelGetThreadCpuAffinityMask");
int v3k_icount_on(void)
{
    static int on = -1;
    if (on < 0)
        on = (uint32_t)v3k_affinity_call(0x56334B21, 0x50524F42) == 0x56334B21u;
    return on;
}
uint64_t v3k_icount(void)
{
    return v3k_icount_on() ? v3k_affinity_call(0x56334B21, 0) : 0;
}
#else
int v3k_icount_on(void) { return 0; }
uint64_t v3k_icount(void) { return 0; }
#endif
/* The Vita's fourth core is the system's; the kernel plugin CapUnlocker lets games use it
 * too. The mask for background threads (music decoders, vitaGL's garbage collector, the log's
 * writer): that core and the sound one, where the plugin is installed, else 0 (the caller's
 * usual cores). Asked of the kernel once, with this thread's own mask, put back after.
 * MINA_NO_CORE3: never. (No rt_log here: the log's own thread starts with it.) */
int rt_background_cores(void)
{
    static int mask = -1;
    if (mask < 0) {
        int m = 0;
        if (!getenv("MINA_NO_CORE3")) {
            const SceUID me = sceKernelGetThreadId();
            const int want = SCE_KERNEL_CPU_MASK_USER_2 | SCE_KERNEL_CPU_MASK_SYSTEM;
            const int old = sceKernelGetThreadCpuAffinityMask(me);
            if (old >= 0 && sceKernelChangeThreadCpuAffinityMask(me, want) >= 0) {
                if (sceKernelGetThreadCpuAffinityMask(me) == want)
                    m = want;
                sceKernelChangeThreadCpuAffinityMask(me, old);
            }
        }
        mask = m;
    }
    return mask;
}
static void log_write(const char *fmt, va_list ap)
{
    char buf[2048];
    /* MINA_LOG_TIME=1: each line starts with the seconds since the process started (the boot's
     * parts: the eboot's load is before the first line) */
    static int timed = -1;
    if (timed < 0)
        timed = getenv("MINA_LOG_TIME") != NULL;
    /* MINA_LOG_ICOUNT=1 (with MINA_LOG_TIME, in Vita3K-icount.app): then the writing thread's id and
     * its guest instructions so far, in millions (the boot's phases in instructions, not host time) */
    static int icn = -1;
    if (icn < 0)
        icn = timed && getenv("MINA_LOG_ICOUNT") != NULL && v3k_icount_on();
    int at = 0;
    if (timed)
        at = snprintf(buf, sizeof buf, "%8.3f ", (double)sceKernelGetProcessTimeWide() / 1e6);
    if (icn)
        at += snprintf(buf + at, sizeof buf - at, "t%x %8.1fM ", (unsigned)sceKernelGetThreadId() & 0xfff,
                       (double)v3k_icount() / 1e6);
    int n = vsnprintf(buf + at, sizeof buf - at, fmt, ap);
    if (n < 0)
        return;
    n += at;
    if (n > (int)sizeof buf - 1)
        n = (int)sizeof buf - 1;
    pthread_mutex_lock(&log_lock);
    if (!log_writer) {
        log_writer = 1;
        SceUID t = sceKernelCreateThread("mina_log", log_writer_entry, 191, 0x4000, 0,
                                         rt_background_cores() ? rt_background_cores() : SCE_KERNEL_CPU_MASK_USER_2, NULL);   /* the audio core: never the game's or the renderer's */
        if (t >= 0)
            sceKernelStartThread(t, 0, NULL);
        else
            log_writer = -1;
    }
    const int later = buf[at] == '[' && log_writer > 0;
    if (later && log_held + n <= (int)sizeof log_hold) {
        memcpy(log_hold + log_held, buf, (size_t)n);
        log_held += n;
        pthread_mutex_unlock(&log_lock);
        return;
    }
    /* now: what waits first, then this line */
    pthread_mutex_lock(&io_lock);
    log_put(log_hold, log_held);
    log_held = 0;
    pthread_mutex_unlock(&log_lock);
    log_put(buf, n);
    pthread_mutex_unlock(&io_lock);
}
/* the reports are done: the writer takes them (no write here) */
void rt_log_flush(void) {}
#else
void rt_log_flush(void) {}
#endif

/* ---- locks and system calls the renderer and the game thread make each frame (MINA_LK_AB=bits:
 * by turns of 32 presented frames, the odd ones with those pieces as before; set per presented
 * frame by metal_present; both ways are right at any moment, so a turn's edge mixing them is
 * harmless). Bits: 1 rt_log's copy to stderr, 2 objc_sel's lock, 4 ycSysAllocator::Free's lock,
 * 8 small blocks' thread caches (memory.c), 16 objects' thread pools (objc.c), 32 host_tls's
 * cache (threads.c), 64 a new object's two holds of objc_lock (objc.c), 128 __getreent's and
 * pthread_self's caches (threads.c) */
int g_lk_old;

/* (on the Vita stderr is newlib's: every line a write through its fd table, two lightweight
 * mutex pairs and an IoWrite system call, to a descriptor nobody reads (not in Vita3K's log
 * either); mina.log has the line. MINA_STDERR=1: the copy as before) */
void rt_log(const char *fmt, ...)
{
    va_list ap;
#if defined(__vita__)
    extern int g_lk_ab;
    void lk_meas(int m, uint64_t i0);
    const uint64_t lk_i0 = g_lk_ab ? v3k_icount() : 0;
    static int err = -1;
    if (err < 0)
        err = getenv("MINA_STDERR") != NULL;
    if (err || (g_lk_old & 1))
#endif
    {
        va_start(ap, fmt);
        vfprintf(stderr, fmt, ap);
        va_end(ap);
    }
#if defined(__vita__)
    va_start(ap, fmt);
    log_write(fmt, ap);
    va_end(ap);
    if (g_lk_ab)
        lk_meas(0, lk_i0);
#endif
}

void rt_fatal(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "fatal: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
#if defined(__vita__)
    va_start(ap, fmt);
    char msg[1024];
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    rt_log("fatal: %s\n", msg);
    /* The process ends here, the other threads with it (rt_exit_process) */
    rt_exit_process(1);
#endif
    abort();
}

/* Names of the guest functions on the host stack (for diagnostics). */
void guest_backtrace(char *out, size_t cap, int max)
{
    out[0] = 0;
#if !defined(__vita__)
    void *frames[64];
    int n = backtrace(frames, 64), k = 0;
    char **syms = backtrace_symbols(frames, n);
    size_t len = 0;
    for (int i = 0; i < n && k < max; i++) {
        const char *f = strstr(syms[i], " f_");
        if (!f)
            continue;
        uint32_t off = (uint32_t)strtoul(f + 3, NULL, 16), st;
        len += (size_t)snprintf(out + len, len < cap ? cap - len : 0, "%s%s", k ? " < " : "",
                                func_name_at(off + GUEST_IMAGE_BASE, &st));
        k++;
    }
    free(syms);
#else
    (void)cap; (void)max;
#endif
}

/* ---- indirect calls timed by target (runtime/timed.txt "*name") ------------------------------- */
#define ICALL_SLOTS 512
static struct { uint32_t target, calls; uint64_t ns; } icalls[ICALL_SLOTS];
void rt_icall_add(uint64_t target, uint64_t t0)
{
    const uint64_t dt = rt_now_ns() - t0;
    uint32_t h = ((uint32_t)target * 2654435761u) >> 23;     /* 9 bits */
    for (int i = 0; i < ICALL_SLOTS; i++, h = (h + 1) & (ICALL_SLOTS - 1)) {
        if (icalls[h].target == (uint32_t)target || !icalls[h].target) {
            icalls[h].target = (uint32_t)target;
            icalls[h].calls++;
            icalls[h].ns += dt;
            return;
        }
    }
}
static const char *guest_name_at(uint32_t a)
{
    uint32_t lo = 0, hi = g_guest_func_count;
    while (hi - lo > 1) {
        uint32_t m = (lo + hi) / 2;
        if (g_guest_funcs[m].addr <= a)
            lo = m;
        else
            hi = m;
    }
    return g_guest_func_names[lo];
}
/* the 20 biggest, then all reset */
void rt_icall_report(uint32_t frames)
{
    for (int k = 0; k < 20; k++) {
        int best = -1;
        for (int i = 0; i < ICALL_SLOTS; i++)
            if (icalls[i].target && (best < 0 || icalls[i].ns > icalls[best].ns))
                best = i;
        if (best < 0 || !icalls[best].ns)
            break;
        rt_log("[fps]   %6.2f ms %7.1f calls  -> %s\n", icalls[best].ns / 1e6 / frames,
               icalls[best].calls / (double)frames, guest_name_at(icalls[best].target));
        icalls[best].ns = 0;
    }
    memset(icalls, 0, sizeof icalls);
}
