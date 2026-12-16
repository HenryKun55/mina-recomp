/* tslot.h: the renderer's and the game thread's slots */
#pragma once
#include <stdint.h>
/* The renderer's (slot 0) and the game thread's (slot 1) own caches (memory.c's small blocks,
 * objc.c's object pools): rt_tslot() is the calling thread's slot, -1 for any other thread. A
 * thread is told apart by TPIDRURO (its TLS block's address: one per live thread); a slot holds
 * the value its thread wrote itself (rt_tslot_set, cleared by it before it ends), so no other
 * thread ever matches it, and a slot's caches are only touched by the one thread. */
#if defined(__vita__)
extern uint32_t g_tslot_tp[2];
static inline int rt_tslot(void)
{
    uint32_t tp;
    __asm__("mrc p15, 0, %0, c13, c0, 3" : "=r"(tp));
    return tp == __atomic_load_n(&g_tslot_tp[0], __ATOMIC_RELAXED) ? 0
         : tp == __atomic_load_n(&g_tslot_tp[1], __ATOMIC_RELAXED) ? 1 : -1;
}
#else
static inline int rt_tslot(void) { return -1; }
#endif
void rt_tslot_set(int k, int on);

