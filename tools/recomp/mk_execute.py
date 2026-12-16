#!/usr/bin/env python3
# runtime/src/execute.c from gen.py's output (without --jtab): mk_execute.py GEN/funcs_011.c runtime/src/execute.c
import re, sys
src, dst = sys.argv[1], sys.argv[2]
t = open(src).read()
m = re.search(r"\nvoid f_1de5a4(?:_orig)?\(Ctx \*c\)\n\{\n(.*?)\n\}\n", t, re.S)
body = m.group(1)
head_old = "L_1de634:\n"
assert body.count(head_old) == 1
fast = """L_1de634:
    /* (added) a run of draw calls: the dispatch's case L_1de88c without the dispatch,
     * the stores before the call that change nothing again (v0..v3 as the call left
     * them) not made again, the results reloaded once at the end of the run */
    if (LD32((x19)) == g_exec_draw_type) {
        x8 = g_exec_draw_type;
        c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3;
        do {
            c->x[0] = x19; c->v[4] = v4; c->v[5] = v5; c->v[6] = v6; c->sp = sp;
            f_1e8cd0(c);
            c->x[8] = x8;
            x19 = x19 + 0x228ull;
        } while (LD32((x19)) == g_exec_draw_type);
        x0 = c->x[0]; x1 = c->x[1]; v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    }
"""
body = body.replace(head_old, fast)
hdr = """/* ycRenderCmdList::Execute (the renderer's walk over a command list): tools/recomp/gen.py's
 * output for f_1de5a4 (gen/funcs_011.c, no --jtab) with one addition at the loop's head, a
 * tight loop over a run of draw-call entries (all but a few of a frame's entries): the
 * generated loop head moved its vector registers between stack slots and walked a 64-bit
 * compare chain for every entry. The draw case's own code is the same, call for call, and
 * the context the call finds is the same (x0 the entry, x8 its type, sp, v0..v6 as the
 * generated code stores them: v4..v6 again each call, v0..v3 as the last call left them),
 * so is what the code after the run finds (x0, x1, v0..v3 reloaded from the context).
 * Made by: python3 tools/recomp/mk_execute.py build/gen/funcs_011.c runtime/src/execute.c
 * MINA_NO_NATIVES=ycRenderCmdList7Execute runs the generated one. */
#include "funcs.h"
#include "runtime.h"
#include <stdlib.h>
#include "metal_gl.h"

uint32_t g_exec_draw_type;      /* the entry type the jump table sends to L_1de88c (set below) */
static void exec_init(void)
{
    uint8_t *const gm = g_mem;
    /* the table at 0x1d1fcba: (type - 2) -> halfwords, target 0x11de630 + 4 h */
    for (uint32_t t = 2; t <= 18; t++) {
        const uint32_t h = LD16((0x1d1fcbaull + 2 * (t - 2)));
        if (0x11de630u + 4 * h == 0x11de88cu) {
            if (g_exec_draw_type)
                rt_fatal("ycRenderCmdList::Execute: two entry types draw (%u, %u)", g_exec_draw_type, t);
            g_exec_draw_type = t;
        }
    }
    if (!g_exec_draw_type)
        rt_fatal("ycRenderCmdList::Execute: no entry type draws");
}

static void exec_fast(Ctx *c)
{
"""
tail = """
}

/* MINA_EXEC_AB=1: the generated function and this one by turns of presented frames (even,
 * odd), the instructions of each (theirs and their callees': the draws) logged per frame */
void f_1de5a4_orig(Ctx *c);
void nat__ZN15ycRenderCmdList7ExecuteEv(Ctx *c)
{
    if (__builtin_expect(!g_exec_draw_type, 0))
        exec_init();
    static int ab = -1;
    if (__builtin_expect(ab < 0, 0))
        ab = getenv("MINA_EXEC_AB") != NULL;
    if (!ab) {
        exec_fast(c);
        return;
    }
    static uint64_t ic[2], fr[2];
    static uint32_t last = ~0u, first;
    const uint32_t f = g_rdbg.presents;
    const int m = f & 1;
    if (f != last) {
        last = f;
        fr[m]++;
        if (!first)
            first = f;
        if (f - first >= 600 && fr[0] && fr[1]) {
            rt_log("[exec] instructions a frame in Execute (with the draws): this one %.0f, the generated one %.0f (%llu, %llu frames)\\n",
                   (double)ic[0] / fr[0], (double)ic[1] / fr[1], (unsigned long long)fr[0], (unsigned long long)fr[1]);
            ic[0] = ic[1] = fr[0] = fr[1] = 0;
            first = f;
            fr[m] = 1;
        }
    }
    const uint64_t a = v3k_icount();
    if (m)
        f_1de5a4_orig(c);
    else
        exec_fast(c);
    ic[m] += v3k_icount() - a;
}
"""
open(dst, "w").write(hdr + body + tail)
