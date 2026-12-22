/* MINA_THREAD_AUDIT=1: each native says, once per thread, when a second thread (another guest
 * thread or par_run's worker: another Ctx) calls it, with both threads' ids - the natives whose
 * host state (memos, caches, scratch) more than one thread reaches (thraudit in game.c) */
#ifndef MINA_THRAUDIT_H
#define MINA_THRAUDIT_H
struct Ctx;
extern int g_thr_audit;
void thr_audit(const char *fn, const void *c);
/* a small index per guest thread (its Ctx) for per-thread host buffers (game.c) */
#define THR_SLOTS 64
int thr_slot(const struct Ctx *c);
#define THR_AUDIT(c)                                    \
    do {                                                \
        if (__builtin_expect(g_thr_audit != 0, 0))      \
            thr_audit(__func__, (c));                   \
    } while (0)
#endif
