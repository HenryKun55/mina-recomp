/*
 * Runtime internals: guest memory, loader, dispatch, imports, threads.
 */
#ifndef MINA_RUNTIME_H
#define MINA_RUNTIME_H

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>

#include "recomp.h"

/* ---- guest memory ------------------------------------------------------ */

void mem_init(void);
/* Guest heap (thread-safe). Addresses are guest addresses; 0 on failure. */
uint32_t gmalloc(uint64_t size);
uint32_t gcalloc(uint64_t n, uint64_t size);
uint32_t grealloc(uint32_t a, uint64_t size);
uint32_t gmemalign(uint64_t align, uint64_t size);
void gfree(uint32_t a);
uint64_t gmalloc_usable(uint32_t a);
/* Runtime area (never freed): import thunks' data, TLS keys, small tables. */
uint32_t rt_alloc(uint32_t size, uint32_t align);
/* A NUL-terminated copy of a host string in guest memory (gmalloc'ed). */
uint32_t gstrdup(const char *s);

static inline uint32_t guest_addr(const void *p) { return (uint32_t)((uintptr_t)p - (uintptr_t)g_mem); }
/* a guest address in the image or the heap (memory.c sets the ranges): checks of game data that may be stale */
extern uint32_t g_ok_lo[2], g_ok_len[2];
static inline int guest_ptr_ok(uint32_t a)
{
    return a - g_ok_lo[0] < g_ok_len[0] || a - g_ok_lo[1] < g_ok_len[1];
}
static inline const char *gstr(uint64_t a) { return a ? (const char *)G(a) : NULL; }

/* ---- loader ---------------------------------------------------------- */

/* Loads the arm64 slice of the executable at `path`, applies rebases and binds. */
void loader_load(const char *path);

/* ---- dispatch ---------------------------------------------------------- */

void cpu_init(void);
GuestFn cpu_lookup(uint32_t addr);
/* Calls guest function at addr with x0..x3 and returns x0 (a fresh frame on
 * c's stack). */
uint64_t guest_call(Ctx *c, uint64_t addr, int nargs, ...);

/* ---- imports ----------------------------------------------------------- */

typedef struct ImportImpl {
    const char *name;
    GuestFn fn;              /* function import */
    uint32_t data_size;      /* data import: size of the block (0 = function) */
    void (*init)(uint32_t addr);   /* data import: initializer */
} ImportImpl;

void imports_init(void);
/* Guest address the binder gives import i. */
uint32_t import_addr(uint32_t i);
/* Guest address of a data import by name (0 if not imported). */
uint32_t import_data(const char *name);
/* Index of an import by name (-1 if not imported). */
int import_index(const char *name);

/* Registration (each module provides a table, see imports.c). */
extern const ImportImpl g_impl_libc[];
extern const ImportImpl g_impl_pthread[];
extern const ImportImpl g_impl_objc[];
extern const ImportImpl g_impl_cf[];
extern const ImportImpl g_impl_foundation[];
extern const ImportImpl g_impl_metal[];
extern const ImportImpl g_impl_misc[];

/* MINA_VERIFY_CORE: one call's guest heap calls recorded, then replayed (libc.c) */
enum { AREC_MALLOC, AREC_CALLOC, AREC_REALLOC, AREC_FREE };
typedef struct { uint8_t kind, matched; uint32_t a, b; uint64_t n, old; } ArecEnt;
extern ArecEnt g_arec[2][2048];
extern int g_arec_n[2], g_arec_pos, g_arec_bad, g_arec_over;
extern uint32_t g_arec_raw;
void arec_begin(const Ctx *c, int mode);  /* 1 record (list 0), 2 record (list 1), 3 replay list 0 */
void arec_pause(void);
void arec_end(int free0);
void arec_raw_note(void);
extern int g_arec_tid_on;

/* Arguments / results for import implementations. */
#define A0 (c->x[0])
#define A1 (c->x[1])
#define A2 (c->x[2])
#define A3 (c->x[3])
#define A4 (c->x[4])
#define A5 (c->x[5])
#define A6 (c->x[6])
#define A7 (c->x[7])
#define RET(val) (c->x[0] = (uint64_t)(val))
#define RETF(val) (c->v[0] = vset_f32((float)(val)))
#define RETD(val) (c->v[0] = vset_f64((double)(val)))
#define FARG(i) (c->v[i].f[0])
#define DARG(i) (c->v[i].df[0])

/* Variadic arguments: on Apple arm64 every variadic argument is in its own
 * 8-byte stack slot starting at sp. */
typedef struct GVaList {
    uint32_t next;           /* guest address of the next slot */
} GVaList;

/* printf-family on guest format string and guest variadic area. */
int gvformat(char *out, size_t cap, const char *fmt, uint32_t va);

/* ---- threads ----------------------------------------------------------- */

void threads_init_main(Ctx *c);
/* Runs fn(ctx, arg) on a new guest thread; returns its pthread_t. */
uint32_t thread_spawn(void (*fn)(Ctx *, void *), void *arg, uint32_t stack_size);
int thread_is_main(Ctx *c);
Ctx *host_thread_ctx(void);
Ctx *thread_ctx(void);
uint32_t tls_block(Ctx *c);

/* ---- logging ------------------------------------------------------------ */

extern int g_trace_imports;
void rt_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* Guest instructions executed so far by the calling thread, read from our Vita3K fork (speed
 * mode, VITA3K_CPU_MHZ); 0 on the console, on the Mac build and in an emulator without it. A
 * measurement taken as the difference of two reads is exact for a single call, where the game's
 * clock in speed mode shows either the host's speed or a whole limiter sleep. */
uint64_t v3k_icount(void);
int v3k_icount_on(void);
void guest_backtrace(char *out, size_t cap, int max);

#if defined(__vita__)
/* The runtime's per-thread state. On the Vita __thread is one global copy
 * (libgcc's emutls finds no threads), so it lives behind a pthread key. */
typedef struct HostTls {
    struct Ctx *ctx;            /* threads.c */
    int lazy_pending;           /* libc.c, -1 when none */
    uint32_t err;               /* libc.c: the guest errno cell */
    uint32_t scratch;           /* sdl.c: guest copy of an event */
    uint64_t *pool;             /* objc.c: autorelease pool */
    uint32_t pool_n, pool_cap;
} HostTls;
HostTls *host_tls(void);
#endif   /* guest functions on the host stack */
void rt_fatal(const char *fmt, ...) __attribute__((format(printf, 1, 2), noreturn));
void rt_exit_process(int code) __attribute__((noreturn));

#endif
