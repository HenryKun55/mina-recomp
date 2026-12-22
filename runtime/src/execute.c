/* ycRenderCmdList::Execute (the renderer's walk over a command list): tools/recomp/gen.py's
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
#include "thraudit.h"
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
    uint8_t *const gm = g_mem; (void)gm;
    uint64_t x0 = c->x[0], x1 = c->x[1], x2 = 0, x8 = 0, x9 = 0, x10 = 0, x11 = 0, x12 = 0, x19 = 0, x20 = 0, x21 = 0, x22 = 0, x23 = 0, x24 = 0, x25 = 0, x26 = 0, x27 = 0, x28 = 0, x29 = c->x[29], x30 = c->x[30];
    uint64_t sp = c->sp;
    V128 v0 = vzero(), v1 = c->v[1], v2 = c->v[2], v3 = c->v[3], v4 = c->v[4], v5 = c->v[5], v6 = c->v[6], v8 = vzero(), v9 = vzero(), v10 = vzero(), v11 = vzero(), v12 = vzero(), v13 = vzero();
    uint64_t fa = 0, fb = 0; double fda = 0, fdb = 0; float ffa = 0, ffb = 0; uint32_t nzcv = 0;
    (void)fa; (void)fb; (void)fda; (void)fdb; (void)ffa; (void)ffb; (void)nzcv;
    sp = sp - 0x120ull;
    { uint64_t ea_ = (sp + 272);
    ST64(ea_, x29);
    ST64((ea_ + 8), x30);
    }
    x29 = sp + 0x110ull;
    x27 = 0x1d1f000ull;
    x27 = x27 + 0xcbaull;
    x19 = LD64((x0 + 16));
    x20 = 0x603a000ull;
    x21 = 0x603a000ull;
    x28 = 0x603a000ull;
    x28 = x28 + 0xbe0ull;
    x23 = (uint32_t)(0x1u);
    v8 = vop_movi(0x3f0000003f000000ull, 0);
    x8 = 0x1d1e000ull;
    v0 = LD128((x8 + 3312));
    ST128((sp + 16), v0);
    x8 = 0x1d49000ull;
    v0 = LD128((x8 + 928));
    ST128((sp), v0);
    x8 = 0x1d1e000ull;
    v9 = vset_u64(LD64((x8 + 3264)));
    goto L_1de634;
L_1de618:
    ST64((x20 + 1408), 0);
    x30 = 0x11de620ull;
    c->x[0] = x0; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->v[5] = v5; c->v[6] = v6; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = c->x[0]; x1 = c->x[1]; v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    x8 = 0x603a000ull;
    ST32((x8 + 2928), 0u);
    x8 = 0x603a000ull;
    ST64((x8 + 2952), 0);
L_1de630:
    x19 = x19 + 0x8ull;
L_1de634:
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
    x8 = (uint32_t)(LD32((x19)));
    x9 = (uint32_t)((uint32_t)x8 - 0x2u);
    fa = (uint32_t)x9; fb = 0x10u;
    if ((uint32_t)fa > (uint32_t)fb) goto L_1de87c;
    x10 = 0x11de630ull;
    x11 = (uint32_t)(LD16((x27 + (x9 << 1))));
    x10 = x10 + ((uint64_t)(x11 << 2));
    switch (x10) {
    case 0x11de630ull: goto L_1de630;
    case 0x11de654ull: goto L_1de654;
    case 0x11de87cull: goto L_1de87c;
    case 0x11de88cull: goto L_1de88c;
    case 0x11de89cull: goto L_1de89c;
    case 0x11de8e4ull: goto L_1de8e4;
    case 0x11de928ull: goto L_1de928;
    case 0x11de97cull: goto L_1de97c;
    case 0x11de9f8ull: goto L_1de9f8;
    case 0x11deab0ull: goto L_1deab0;
    case 0x11deac4ull: goto L_1deac4;
    case 0x11deaf8ull: goto L_1deaf8;
    case 0x11deb4cull: goto L_1deb4c;
    case 0x11deb88ull: goto L_1deb88;
    case 0x11deba0ull: goto L_1deba0;
    default: rt_bad_jump(c, 0x11de650u, x10);
    }
L_1de654:
    x8 = LD64((x20 + 1408));
    x0 = LD64((x21 + 1416));
    fa = x8; fb = 0x0ull;
    nzcv = (fa != fb) ? flags_sub64(x0, 0x0ull) : 4u;
    if (cond_holds(nzcv, 0)) goto L_1de874;
    x8 = 0x603a000ull;
    x8 = (uint32_t)(LD32((x8 + 2928)));
    if ((uint32_t)x8 == 0) goto L_1de728;
    x22 = 0x0ull;
L_1de678:
    { uint64_t ea_ = (x19 + 8);
    v10 = vset_u32(LD32(ea_));
    v11 = vset_u32(LD32((ea_ + 4)));
    }
    { uint64_t ea_ = (x19 + 16);
    v12 = vset_u32(LD32(ea_));
    v13 = vset_u32(LD32((ea_ + 4)));
    }
    x0 = LD64((x21 + 1416));
    x30 = 0x11de688ull;
    c->x[0] = x0; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->v[5] = v5; c->v[6] = v6; c->sp = sp;
    f_ca4780(c);
    x29 = x29;
    x30 = 0x11de690ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x23 = x0;
    x2 = x22;
    x30 = 0x11de69cull;
    c->x[2] = x2; c->sp = sp;
    f_ca5ea0(c);
    x29 = x29;
    x30 = 0x11de6a4ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x24 = x0;
    v3 = vset_f64((double)v13.f[0]);
    v2 = vset_f64((double)v12.f[0]);
    v1 = vset_f64((double)v11.f[0]);
    v0 = vset_f64((double)v10.f[0]);
    x30 = 0x11de6bcull;
    c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->sp = sp;
    f_ca6780(c);
    x0 = x24;
    x30 = 0x11de6c4ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x23;
    x30 = 0x11de6ccull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = LD64((x21 + 1416));
    x30 = 0x11de6d4ull;
    c->x[0] = x0; c->sp = sp;
    f_ca4780(c);
    x29 = x29;
    x30 = 0x11de6dcull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x23 = x0;
    x2 = x22;
    x30 = 0x11de6e8ull;
    c->x[2] = x2; c->sp = sp;
    f_ca5ea0(c);
    x29 = x29;
    x30 = 0x11de6f0ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x24 = x0;
    x2 = (uint32_t)(0x2u);
    x30 = 0x11de6fcull;
    c->x[2] = x2; c->sp = sp;
    f_ca6f00(c);
    x0 = x24;
    x30 = 0x11de704ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x23;
    x30 = 0x11de70cull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    x22 = x22 + 0x1ull;
    x8 = 0x603a000ull;
    x8 = (uint32_t)(LD32((x8 + 2928)));
    fa = x22; fb = x8;
    if (fa < fb) goto L_1de678;
    x0 = LD64((x21 + 1416));
    x23 = (uint32_t)(0x1u);
L_1de728:
    x30 = 0x11de72cull;
    c->x[0] = x0; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->v[5] = v5; c->v[6] = v6; c->sp = sp;
    f_ca4c40(c);
    x29 = x29;
    x30 = 0x11de734ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x22 = x0;
    x30 = 0x11de73cull;
    c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    if (x22 == 0) goto L_1de764;
    x0 = LD64((x21 + 1416));
    x30 = 0x11de748ull;
    c->x[0] = x0; c->sp = sp;
    f_ca4c40(c);
    x29 = x29;
    x30 = 0x11de750ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x22 = x0;
    x2 = (uint32_t)(0x1u);
    x30 = 0x11de75cull;
    c->x[2] = x2; c->sp = sp;
    f_ca6f00(c);
    x0 = x22;
    x30 = 0x11de764ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
L_1de764:
    x0 = LD64((x21 + 1416));
    x30 = 0x11de76cull;
    c->x[0] = x0; c->sp = sp;
    f_ca7ac0(c);
    x29 = x29;
    x30 = 0x11de774ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x22 = x0;
    x30 = 0x11de77cull;
    c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    if (x22 == 0) goto L_1de7a4;
    x0 = LD64((x21 + 1416));
    x30 = 0x11de788ull;
    c->x[0] = x0; c->sp = sp;
    f_ca7ac0(c);
    x29 = x29;
    x30 = 0x11de790ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x22 = x0;
    x2 = (uint32_t)(0x1u);
    x30 = 0x11de79cull;
    c->x[2] = x2; c->sp = sp;
    f_ca6f00(c);
    x0 = x22;
    x30 = 0x11de7a4ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
L_1de7a4:
    x20 = 0x603a000ull;
    x0 = LD64((x20 + 1408));
    x30 = 0x11de7b0ull;
    c->x[0] = x0; c->sp = sp;
    f_ca5920(c);
    x29 = x29;
    x30 = 0x11de7b8ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x22 = x0;
    x0 = LD64((x20 + 1408));
    x2 = 0x1e0b000ull;
    x2 = x2 + 0xcc0ull;
    x30 = 0x11de7ccull;
    c->x[0] = x0; c->x[2] = x2; c->sp = sp;
    f_ca6ea0(c);
    x0 = LD64((x20 + 1408));
    x30 = 0x11de7d4ull;
    c->x[0] = x0; c->sp = sp;
    f_ca4ec0(c);
    x8 = 0x603a000ull;
    x0 = LD64((x8 + 1392));
    x2 = LD64((x21 + 1416));
    x30 = 0x11de7e4ull;
    c->x[0] = x0; c->x[2] = x2; c->x[8] = x8; c->sp = sp;
    f_ca6320(c);
    x29 = x29;
    x30 = 0x11de7ecull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x8 = LD64((x20 + 1408));
    ST64((x20 + 1408), x0);
    x0 = x8;
    x30 = 0x11de7fcull;
    c->x[0] = x0; c->x[8] = x8; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = LD64((x20 + 1408));
    x2 = x22;
    x30 = 0x11de808ull;
    c->x[0] = x0; c->x[2] = x2; c->sp = sp;
    f_ca6ea0(c);
    x0 = LD64((x20 + 1408));
    x8 = 0x603a000ull;
    x8 = x8 + 0xba0ull;
    { uint64_t ea_ = (x8);
    v0 = LD128(ea_);
    v1 = LD128((ea_ + 16));
    }
    { uint64_t ea_ = (sp + 80);
    ST128(ea_, v0);
    ST128((ea_ + 16), v1);
    }
    v0 = LD128((x8 + 32));
    ST128((sp + 112), v0);
    x2 = sp + 0x50ull;
    x30 = 0x11de82cull;
    c->x[0] = x0; c->x[2] = x2; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->sp = sp;
    f_ca7860(c);
    x0 = LD64((x20 + 1408));
    { uint64_t ea_ = (x28);
    v0 = LD128(ea_);
    v1 = LD128((ea_ + 16));
    }
    { uint64_t ea_ = (sp + 48);
    ST128(ea_, v0);
    ST128((ea_ + 16), v1);
    }
    x2 = sp + 0x30ull;
    x30 = 0x11de840ull;
    c->x[0] = x0; c->x[2] = x2; c->v[0] = v0; c->v[1] = v1; c->sp = sp;
    f_ca7380(c);
    x8 = 0x603a000ull;
    x8 = x8 + 0xb08ull;
    v0 = vop_movi(0x0ull, 1);
    { uint64_t ea_ = (x8 + 16);
    ST128(ea_, v0);
    ST128((ea_ + 16), v0);
    }
    ST128((x8), v0);
    x8 = 0x603a000ull;
    x8 = x8 + 0xb38ull;
    { uint64_t ea_ = (x8);
    ST128(ea_, v0);
    ST128((ea_ + 16), v0);
    }
    ST128((x8 + 32), v0);
    x8 = 0x603a000ull;
    ST64((x8 + 2920), 0);
    x0 = x22;
    x30 = 0x11de874ull;
    c->x[0] = x0; c->x[8] = x8; c->v[0] = v0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = c->x[0]; x1 = c->x[1]; v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
L_1de874:
    x19 = x19 + 0x18ull;
    goto L_1de634;
L_1de87c:
    if ((uint32_t)x8 != 0) goto L_1df458;
    x19 = LD64((x19 + 8));
    if (x19 != 0) goto L_1de634;
    goto L_1df458;
L_1de88c:
    x0 = x19;
    x30 = 0x11de894ull;
    c->x[0] = x0; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->v[5] = v5; c->v[6] = v6; c->sp = sp;
    f_1e8cd0(c);
    x0 = c->x[0]; x1 = c->x[1]; v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    x19 = x19 + 0x228ull;
    goto L_1de634;
L_1de89c:
    { uint64_t ea_ = (x19 + 8);
    uint64_t l1_ = LD32(ea_), l2_ = LD32((ea_ + 4));
    x8 = (uint32_t)(l1_);
    x10 = (uint32_t)(l2_);
    }
    x8 = (uint64_t)((uint64_t)((int64_t)(x8 << 32) >> 32));
    x9 = (uint32_t)(LD32((x19 + 16)));
    x11 = (uint32_t)(((uint32_t)x8 | (uint32_t)x10));
    if ((uint32_t)x11 != 0) goto L_1de8c4;
    if (x9 != 0) goto L_1de8c0;
    x9 = (uint32_t)(LD32((x19 + 20)));
    if ((uint32_t)x9 == 0) goto L_1df43c;
    x9 = 0x0ull;
L_1de8c0:
    x10 = (uint32_t)(0x0u);
L_1de8c4:
    x10 = (uint64_t)((uint64_t)((int64_t)(x10 << 32) >> 32));
    { uint64_t ea_ = (x28);
    ST64(ea_, x8);
    ST64((ea_ + 8), x10);
    }
    ST64((x28 + 16), x9);
    x8 = x19 + 0x14ull;
L_1de8d4:
    x8 = (uint32_t)(LD32((x8)));
    x9 = 0x603a000ull;
    ST64((x9 + 3064), x8);
    goto L_1dec3c;
L_1de8e4:
    x8 = 0x603a000ull;
    v0 = vset_u32(LD32((x8 + 2932)));
    x8 = 0x603a000ull;
    x8 = x8 + 0xb78ull;
    { uint64_t ea_ = x8;
    v0 = vop_ins_gen(v0, LD32(ea_ + 0), 1, 32);
    }
    v0 = vop_ucvtf(v0, 32, 2);
    { uint64_t ea_ = (x19 + 8);
    v1 = vset_u64(LD64(ea_));
    v2 = vset_u64(LD64((ea_ + 8)));
    }
    v1 = vop_fmul(v1, v0, 32, 2);
    v0 = vop_fmul(v2, v0, 32, 2);
    v1 = vop_fadd(v1, v8, 32, 2);
    v1 = vop_fcvtzs(v1, 32, 2);
    v1 = vop_sshll(v1, 0, 32, 0);
    v0 = vop_fadd(v0, v8, 32, 2);
    v0 = vop_fcvtzu(v0, 32, 2);
    v0 = vop_ushll(v0, 0, 32, 0);
    { uint64_t ea_ = (x28);
    ST128(ea_, v1);
    ST128((ea_ + 16), v0);
    }
    goto L_1dec3c;
L_1de928:
    x8 = 0x603a000ull;
    x10 = (uint32_t)(LD32((x8 + 2932)));
    v0 = vset_u64(LD64((x19 + 8)));
    x11 = (uint32_t)(v0.s[0]);
    { uint64_t ea_ = (x19 + 16);
    uint64_t l1_ = LD32(ea_), l2_ = LD32((ea_ + 4));
    x8 = (uint32_t)(l1_);
    x9 = (uint32_t)(l2_);
    }
    x11 = (uint32_t)((uint32_t)x8 + (uint32_t)x11);
    fa = (uint32_t)x11; fb = (uint32_t)x10;
    if ((uint32_t)fa > (uint32_t)fb) goto L_1de960;
    x10 = (uint32_t)(vget(v0, 32, 1));
    x11 = 0x603a000ull;
    x11 = (uint32_t)(LD32((x11 + 2936)));
    x10 = (uint32_t)((uint32_t)x9 + (uint32_t)x10);
    fa = (uint32_t)x10; fb = (uint32_t)x11;
    if ((uint32_t)fa <= (uint32_t)fb) goto L_1deee4;
L_1de960:
    x10 = 0x603a000ull;
    x10 = x10 + 0xba0ull;
    { uint64_t ea_ = (x10);
    ST64(ea_, 0);
    ST64((ea_ + 8), 0);
    }
    v1 = vset_u64(0x3ff0000000000000ull) /* 1.0 */;
    x11 = 0x3ff0000000000000ull;
    ST64((x10 + 16), x11);
    goto L_1def0c;
L_1de97c:
    { uint64_t ea_ = (x19 + 8);
    v1 = vset_u64(LD64(ea_));
    v0 = vset_u64(LD64((ea_ + 8)));
    }
    v2 = vop_fadd(v1, v0, 32, 2);
    v2 = vop_ins_elem(v2, v2, 1, 0, 64);
    v4 = LD128((sp));
    v3 = vop_fcmge(v4, v2, 32, 4);
    v3 = vop_shrn(v3, v3, 0, 16, 0);
    v2 = vop_fcmgt(v2, v4, 32, 4);
    v2 = vop_shrn(v2, v2, 0, 16, 0);
    v3 = vop_ins_elem(v3, v2, 1, 1, 32);
    x8 = (uint32_t)(vget(v3, 16, 0));
    x9 = (uint32_t)(vget(v3, 16, 1));
    x9 = (uint32_t)(((uint32_t)x9 & 0x1u));
    x8 = (uint32_t)((uint32_t)(((uint32_t)x8 & 0xfffffffdu) | (((uint32_t)x9 & 0x1u) << 1)));
    x9 = (uint32_t)(vget(v3, 16, 2));
    x9 = (uint32_t)(((uint32_t)x9 & 0x1u));
    x8 = (uint32_t)((uint32_t)(((uint32_t)x8 & 0xfffffffbu) | (((uint32_t)x9 & 0x1u) << 2)));
    x9 = (uint32_t)(vget(v3, 16, 3));
    x8 = (uint32_t)((uint32_t)(((uint32_t)x8 & 0x7u) | (((uint32_t)x9 & 0x1fffffffu) << 3)));
    x9 = (uint32_t)(0xfu);
    fa = ((uint32_t)x9 & (uint32_t)~(uint32_t)x8);
    if ((uint32_t)fa == 0) goto L_1debb8;
    x9 = 0x0ull;
    x8 = 0x0ull;
    x11 = 0x603a000ull;
    x11 = x11 + 0xba0ull;
    { uint64_t ea_ = (x11);
    ST64(ea_, 0);
    ST64((ea_ + 8), 0);
    }
    v0 = vset_u64(0x3ff0000000000000ull) /* 1.0 */;
    x10 = (uint32_t)(0x1u);
    x12 = 0x3ff0000000000000ull;
    ST64((x11 + 16), x12);
    goto L_1dec14;
L_1de9f8:
    x8 = (uint32_t)(LD8((x19 + 59)));
    x9 = 0x603a000ull;
    ST32((x9 + 2928), (uint32_t)x8);
    x8 = 0x1e10000ull;
    x0 = LD64((x8 + 4032));
    x30 = 0x11dea10ull;
    c->x[0] = x0; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->v[5] = v5; c->v[6] = v6; c->sp = sp;
    f_ca5c60(c);
    x0 = c->x[0]; v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2];
    x22 = x0;
    x8 = (uint32_t)(LD8((x19 + 59)));
    if ((uint32_t)x8 == 0) goto L_1dec4c;
    fa = (uint32_t)x8; fb = 0xffu;
    if ((uint32_t)fa != (uint32_t)fb) goto L_1dec9c;
    x8 = 0x603a000ull;
    ST32((x8 + 2928), (uint32_t)x23);
    x8 = LD64((x19 + 8));
    x9 = 0x6045000ull;
    x9 = LD64((x9 + 4040));
    fa = x8; fb = 0x0ull;
    x23 = (fa == fb) ? x9 : x8;
    x8 = 0x603a000ull;
    ST64((x8 + 2952), x23);
    x8 = x23 + 0x28ull;
    x8 = AT_LOAD(uint64_t, GA(x8));
    fa = x8; fb = 0x3ull;
    if (fa == fb) goto L_1defd4;
    v0 = vset_u32(LD32((x23 + 24)));
    v1 = vop_ucvtf(v0, 32, 1);
    v0 = vset_u32(LD32((x23 + 16)));
    v2 = vop_ucvtf(v0, 32, 1);
    v0 = vset_u32(LD32((x23 + 208)));
    v2 = vset_f32(v0.f[0] * v2.f[0]);
    ffa = v2.f[0]; ffb = v1.f[0];
    if (!(ffa == ffb)) goto L_1dea94;
    v1 = vset_u32(LD32((x23 + 28)));
    v1 = vop_ucvtf(v1, 32, 1);
    v2 = vset_u32(LD32((x23 + 20)));
    v2 = vop_ucvtf(v2, 32, 1);
    v0 = vset_f32(v0.f[0] * v2.f[0]);
    ffa = v0.f[0]; ffb = v1.f[0];
    if (ffa == ffb) goto L_1def7c;
L_1dea94:
    x8 = 0x1e10000ull;
    x0 = LD64((x8 + 3800));
    x30 = 0x11deaa0ull;
    c->x[0] = x0; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->sp = sp;
    f_ca57a0(c);
    x0 = c->x[0];
    if ((uint32_t)x0 == 0) goto L_1def44;
    x0 = x23;
    x30 = 0x11deaacull;
    c->x[0] = x0; c->sp = sp;
    f_1ec0fc(c);
    v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2];
    goto L_1def7c;
L_1deab0:
    x0 = LD64((x20 + 1408));
    if (x0 == 0) goto L_1de618;
    x30 = 0x11deabcull;
    c->x[0] = x0; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->v[5] = v5; c->v[6] = v6; c->sp = sp;
    f_ca4ec0(c);
    v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    x0 = LD64((x20 + 1408));
    goto L_1de618;
L_1deac4:
    x8 = LD64((x19 + 8));
    x9 = 0x603a000ull;
    ST64((x9 + 3080), x8);
    { uint64_t ea_ = (x19 + 24);
    uint64_t l1_ = LD64(ea_), l2_ = LD64((ea_ + 8));
    x8 = l1_;
    x9 = l2_;
    }
    x10 = 0x603a000ull;
    ST64((x10 + 3088), x8);
    x8 = 0x603a000ull;
    ST64((x8 + 3096), x9);
    x8 = (uint32_t)(LD8((x19 + 40)));
    x9 = 0x603a000ull;
    ST8((x9 + 3104), (uint32_t)x8);
    x19 = x19 + 0x30ull;
    goto L_1de634;
L_1deaf8:
    x0 = LD64((x19 + 8));
    x8 = LD64((x0));
    x8 = LD64((x8));
    { uint64_t t_ = x8;
    x30 = 0x11deb08ull;
    c->x[0] = x0; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->v[5] = v5; c->v[6] = v6; c->sp = sp;
    static const GuestFunc *ic_; RT_CALL_IC(c, t_, ic_); }
    x0 = c->x[0]; x1 = c->x[1]; v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    x8 = (uint32_t)(LD8((x19 + 16)));
    if ((uint32_t)x8 == 0) goto L_1deb44;
    x22 = LD64((x19 + 8));
    x8 = LD64((x22));
    x8 = LD64((x8 + 8));
    x0 = x22;
    { uint64_t t_ = x8;
    x30 = 0x11deb24ull;
    c->x[0] = x0; c->x[8] = x8; c->sp = sp;
    static const GuestFunc *ic_; RT_CALL_IC(c, t_, ic_); }
    x8 = 0x6039000ull;
    x0 = LD64((x8 + 3936));
    x8 = LD64((x0));
    x8 = LD64((x8 + 8));
    x1 = x22;
    x20 = 0x603a000ull;
    x2 = 0x0ull;
    { uint64_t t_ = x8;
    x30 = 0x11deb44ull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[8] = x8; c->sp = sp;
    static const GuestFunc *ic_; RT_CALL_IC(c, t_, ic_); }
    x0 = c->x[0]; x1 = c->x[1]; v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
L_1deb44:
    x19 = x19 + 0x18ull;
    goto L_1de634;
L_1deb4c:
    x22 = LD64((x19 + 8));
    x8 = LD64((x22));
    x8 = LD64((x8 + 8));
    x0 = x22;
    { uint64_t t_ = x8;
    x30 = 0x11deb60ull;
    c->x[0] = x0; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->v[5] = v5; c->v[6] = v6; c->sp = sp;
    static const GuestFunc *ic_; RT_CALL_IC(c, t_, ic_); }
    x8 = 0x6039000ull;
    x0 = LD64((x8 + 3936));
    x8 = LD64((x0));
    x8 = LD64((x8 + 8));
    x1 = x22;
    x20 = 0x603a000ull;
    x2 = 0x0ull;
    { uint64_t t_ = x8;
    x30 = 0x11deb80ull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[8] = x8; c->sp = sp;
    static const GuestFunc *ic_; RT_CALL_IC(c, t_, ic_); }
    x0 = c->x[0]; x1 = c->x[1]; v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    x19 = x19 + 0x10ull;
    goto L_1de634;
L_1deb88:
    { uint64_t ea_ = (x19 + 8);
    uint64_t l1_ = LD64(ea_), l2_ = LD64((ea_ + 8));
    x0 = l1_;
    x1 = l2_;
    }
    x8 = LD64((x0));
    x8 = LD64((x8 + 16));
    { uint64_t t_ = x8;
    x30 = 0x11deb98ull;
    c->x[0] = x0; c->x[1] = x1; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->v[5] = v5; c->v[6] = v6; c->sp = sp;
    static const GuestFunc *ic_; RT_CALL_IC(c, t_, ic_); }
    x0 = c->x[0]; x1 = c->x[1]; v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    x19 = x19 + 0x18ull;
    goto L_1de634;
L_1deba0:
    x0 = LD64((x19 + 8));
    x8 = LD64((x0));
    x8 = LD64((x8 + 24));
    { uint64_t t_ = x8;
    x30 = 0x11debb0ull;
    c->x[0] = x0; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->v[4] = v4; c->v[5] = v5; c->v[6] = v6; c->sp = sp;
    static const GuestFunc *ic_; RT_CALL_IC(c, t_, ic_); }
    x0 = c->x[0]; x1 = c->x[1]; v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    x19 = x19 + 0x10ull;
    goto L_1de634;
L_1debb8:
    x8 = 0x603a000ull;
    v2 = vset_u32(LD32((x8 + 2936)));
    v2 = vop_ucvtf(v2, 32, 1);
    x8 = 0x603a000ull;
    v3 = vset_u32(LD32((x8 + 2932)));
    v3 = vop_ucvtf(v3, 32, 1);
    v4 = vop_fmul_elem(v3, v1, 0, 32, 1);
    v5 = vset_f64((double)v4.f[0]);
    v1 = vop_fmul_elem(v2, v1, 1, 32, 1);
    v6 = vset_f64((double)v1.f[0]);
    x8 = 0x603a000ull;
    x8 = x8 + 0xba0ull;
    { uint64_t ea_ = (x8);
    ST64(ea_, v5.d[0]);
    ST64((ea_ + 8), v6.d[0]);
    }
    v3 = vop_fmul_elem(v3, v0, 0, 32, 1);
    v5 = vset_f64((double)v3.f[0]);
    ST64((x8 + 16), v5.d[0]);
    v0 = vop_fmul_elem(v2, v0, 1, 32, 1);
    v0 = vset_f64((double)v0.f[0]);
    x8 = (uint32_t)((uint32_t)cvt_s32((double)v4.f[0], 'z'));
    x8 = (uint64_t)((uint64_t)((int64_t)(x8 << 32) >> 32));
    x9 = (uint32_t)((uint32_t)cvt_s32((double)v1.f[0], 'z'));
    x9 = (uint64_t)((uint64_t)((int64_t)(x9 << 32) >> 32));
    x10 = (uint32_t)((uint32_t)cvt_u32((double)v3.f[0], 'z'));
L_1dec14:
    x11 = 0x603a000ull;
    x11 = x11 + 0xbb8ull;
    ST64((x11), v0.d[0]);
    v1 = LD128((sp + 16));
    ST128((x11 + 8), v1);
    x11 = 0x603a000ull;
    ST8((x11 + 3024), (uint32_t)x23);
    { uint64_t ea_ = (x28);
    ST64(ea_, x8);
    ST64((ea_ + 8), x9);
    }
    x8 = (uint32_t)((uint32_t)cvt_u32((double)v0.df[0], 'z'));
    { uint64_t ea_ = (x28 + 16);
    ST64(ea_, x10);
    ST64((ea_ + 8), x8);
    }
L_1dec3c:
    x8 = 0x603a000ull;
    ST8((x8 + 3072), (uint32_t)x23);
    x19 = x19 + 0x18ull;
    goto L_1de634;
L_1dec4c:
    x8 = LD64((x19 + 40));
    { uint64_t ea_ = (x8 + 8);
    uint64_t l1_ = LD32(ea_), l2_ = LD32((ea_ + 4));
    x9 = (uint32_t)(l1_);
    x8 = (uint32_t)(l2_);
    }
    x10 = 0x603a000ull;
    ST32((x10 + 2932), (uint32_t)x9);
    x9 = 0x603a000ull;
    ST32((x9 + 2936), (uint32_t)x8);
    x8 = 0x603a000ull;
    ST64((x8 + 2952), 0);
    x20 = (uint32_t)(0x1u);
    x8 = LD64((x19 + 40));
    if (x8 != 0) goto L_1df1a4;
L_1dec78:
    x8 = 0x603a000ull;
    ST8((x8 + 2960), 0u);
    if ((uint32_t)x20 != 0) goto L_1df334;
L_1dec84:
    x8 = 0x603a000ull;
    x0 = LD64((x8 + 1408));
    ST64((x8 + 1408), 0);
    x30 = 0x11dec94ull;
    c->x[0] = x0; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = 0x0ull;
    goto L_1df368;
L_1dec9c:
    x23 = 0x0ull;
    x20 = x19 + 0x8ull;
    goto L_1decb8;
L_1deca8:
    x23 = x23 + 0x1ull;
    x8 = (uint32_t)(LD8((x19 + 59)));
    fa = x23; fb = x8;
    if (fa >= fb) goto L_1deeb8;
L_1decb8:
    x8 = LD64((x20 + (x23 << 3)));
    x25 = LD64((x8 + 8));
    x0 = x22;
    x30 = 0x11decc8ull;
    c->x[0] = x0; c->x[8] = x8; c->sp = sp;
    f_ca4780(c);
    x29 = x29;
    x30 = 0x11decd0ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x24 = x0;
    x2 = x23;
    x30 = 0x11decdcull;
    c->x[2] = x2; c->sp = sp;
    f_ca5ea0(c);
    x29 = x29;
    x30 = 0x11dece4ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x26 = x0;
    x2 = x25;
    x30 = 0x11decf0ull;
    c->x[2] = x2; c->sp = sp;
    f_ca76c0(c);
    x0 = x26;
    x30 = 0x11decf8ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x24;
    x30 = 0x11ded00ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x22;
    x30 = 0x11ded08ull;
    c->x[0] = x0; c->sp = sp;
    f_ca4780(c);
    x29 = x29;
    x30 = 0x11ded10ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x24 = x0;
    x2 = x23;
    x30 = 0x11ded1cull;
    c->x[2] = x2; c->sp = sp;
    f_ca5ea0(c);
    x29 = x29;
    x30 = 0x11ded24ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x25 = x0;
    x2 = (uint32_t)(0x1u);
    x30 = 0x11ded30ull;
    c->x[2] = x2; c->sp = sp;
    f_ca6f00(c);
    x0 = x25;
    x30 = 0x11ded38ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x24;
    x30 = 0x11ded40ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x22;
    x30 = 0x11ded48ull;
    c->x[0] = x0; c->sp = sp;
    f_ca4780(c);
    x29 = x29;
    x30 = 0x11ded50ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x24 = x0;
    x2 = x23;
    x30 = 0x11ded5cull;
    c->x[2] = x2; c->sp = sp;
    f_ca5ea0(c);
    x29 = x29;
    x30 = 0x11ded64ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x25 = x0;
    x2 = (uint32_t)(0x1u);
    x30 = 0x11ded70ull;
    c->x[2] = x2; c->sp = sp;
    f_ca75a0(c);
    x0 = x25;
    x30 = 0x11ded78ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x24;
    x30 = 0x11ded80ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2];
    x8 = (uint32_t)(LD8((x19 + 56)));
    if ((uint32_t)x8 == 0) goto L_1dee1c;
    { uint64_t ea_ = (x19 + 60);
    v10 = vset_u32(LD32(ea_));
    v11 = vset_u32(LD32((ea_ + 4)));
    }
    { uint64_t ea_ = (x19 + 68);
    v12 = vset_u32(LD32(ea_));
    v13 = vset_u32(LD32((ea_ + 4)));
    }
    x0 = x22;
    x30 = 0x11ded98ull;
    c->x[0] = x0; c->x[8] = x8; c->sp = sp;
    f_ca4780(c);
    x29 = x29;
    x30 = 0x11deda0ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x24 = x0;
    x2 = x23;
    x30 = 0x11dedacull;
    c->x[2] = x2; c->sp = sp;
    f_ca5ea0(c);
    x29 = x29;
    x30 = 0x11dedb4ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x25 = x0;
    v0 = vset_f64((double)v10.f[0]);
    v1 = vset_f64((double)v11.f[0]);
    v2 = vset_f64((double)v12.f[0]);
    v3 = vset_f64((double)v13.f[0]);
    x30 = 0x11dedccull;
    c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->sp = sp;
    f_ca6780(c);
    x0 = x25;
    x30 = 0x11dedd4ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x24;
    x30 = 0x11deddcull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x22;
    x30 = 0x11dede4ull;
    c->x[0] = x0; c->sp = sp;
    f_ca4780(c);
    x29 = x29;
    x30 = 0x11dedecull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x24 = x0;
    x2 = x23;
    x30 = 0x11dedf8ull;
    c->x[2] = x2; c->sp = sp;
    f_ca5ea0(c);
    x29 = x29;
    x30 = 0x11dee00ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x25 = x0;
    x2 = (uint32_t)(0x2u);
    x30 = 0x11dee0cull;
    c->x[2] = x2; c->sp = sp;
    f_ca6f00(c);
    x0 = x25;
    x30 = 0x11dee14ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x24;
    x30 = 0x11dee1cull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2];
L_1dee1c:
    x8 = LD64((x20 + (x23 << 3)));
    x8 = (uint32_t)(LD32((x8 + 32)));
    fa = (uint32_t)x8; fb = 0x2u;
    if ((uint32_t)fa < (uint32_t)fb) goto L_1deca8;
    x0 = x22;
    x30 = 0x11dee34ull;
    c->x[0] = x0; c->x[8] = x8; c->sp = sp;
    f_ca4780(c);
    x29 = x29;
    x30 = 0x11dee3cull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x24 = x0;
    x2 = x23;
    x30 = 0x11dee48ull;
    c->x[2] = x2; c->sp = sp;
    f_ca5ea0(c);
    x29 = x29;
    x30 = 0x11dee50ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x25 = x0;
    x2 = (uint32_t)(0x3u);
    x30 = 0x11dee5cull;
    c->x[2] = x2; c->sp = sp;
    f_ca75a0(c);
    x0 = x25;
    x30 = 0x11dee64ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x24;
    x30 = 0x11dee6cull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x8 = LD64((x20 + (x23 << 3)));
    x25 = LD64((x8 + 16));
    x0 = x22;
    x30 = 0x11dee7cull;
    c->x[0] = x0; c->x[8] = x8; c->sp = sp;
    f_ca4780(c);
    x29 = x29;
    x30 = 0x11dee84ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x24 = x0;
    x2 = x23;
    x30 = 0x11dee90ull;
    c->x[2] = x2; c->sp = sp;
    f_ca5ea0(c);
    x29 = x29;
    x30 = 0x11dee98ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x26 = x0;
    x2 = x25;
    x30 = 0x11deea4ull;
    c->x[2] = x2; c->sp = sp;
    f_ca72e0(c);
    x0 = x26;
    x30 = 0x11deeacull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x24;
    x30 = 0x11deeb4ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2];
    goto L_1deca8;
L_1deeb8:
    x8 = 0x603a000ull;
    ST64((x8 + 2952), 0);
    x8 = LD64((x20));
    x9 = 0x603a000ull;
    ST64((x9 + 2944), x8);
    { uint64_t ea_ = (x8 + 24);
    uint64_t l1_ = LD32(ea_), l2_ = LD32((ea_ + 4));
    x9 = (uint32_t)(l1_);
    x8 = (uint32_t)(l2_);
    }
    x10 = 0x603a000ull;
    ST32((x10 + 2932), (uint32_t)x9);
    x9 = 0x603a000ull;
    ST32((x9 + 2936), (uint32_t)x8);
    goto L_1df194;
L_1deee4:
    v1 = vop_ucvtf(v0, 32, 2);
    v1 = vop_fcvtl(v1, 32, 0);
    v2 = vset_f32((float)(uint32_t)x8);
    x10 = 0x603a000ull;
    x10 = x10 + 0xba0ull;
    ST128((x10), v1);
    v1 = vset_f64((double)v2.f[0]);
    ST64((x10 + 16), v1.d[0]);
    v1 = vset_f32((float)(uint32_t)x9);
    v1 = vset_f64((double)v1.f[0]);
L_1def0c:
    x10 = 0x603a000ull;
    x10 = x10 + 0xbb8ull;
    ST64((x10), v1.d[0]);
    v1 = LD128((sp + 16));
    ST128((x10 + 8), v1);
    x10 = 0x603a000ull;
    ST8((x10 + 3024), (uint32_t)x23);
    v0 = vop_sshll(v0, 0, 32, 0);
    ST128((x28), v0);
    { uint64_t ea_ = (x28 + 16);
    ST64(ea_, x8);
    ST64((ea_ + 8), x9);
    }
    x19 = x19 + 0x18ull;
    x8 = 0x603a000ull;
    ST8((x8 + 3072), (uint32_t)x23);
    goto L_1de634;
L_1def44:
    x8 = 0x1d98000ull;
    x8 = LD64((x8 + 248));
    ST64((sp + 80), x8);
    ST64((sp + 88), v9.d[0]);
    x8 = 0x11ec000ull;
    x9 = x8 + 0x3acull;
    x8 = 0x1d9b000ull;
    x8 = x8 + 0x9d0ull;
    { uint64_t ea_ = (sp + 96);
    ST64(ea_, x9);
    ST64((ea_ + 8), x8);
    }
    ST64((sp + 112), x23);
    x1 = sp + 0x50ull;
    x0 = 0x1d98000ull;
    x0 = LD64((x0 + 336));
    x30 = 0x11def7cull;
    c->x[0] = x0; c->x[1] = x1; c->x[8] = x8; c->sp = sp;
    IMPORT_CALL(c, 328); /* _dispatch_sync */
    v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2];
L_1def7c:
    x8 = (uint32_t)(LD32((x23 + 24)));
    fa = (uint32_t)x8; fb = 0x1u;
    if (cond_holds(flags_add32((uint32_t)fa, (uint32_t)fb), 0)) goto L_1defd4;
    x8 = x23 + 0x28ull;
    x8 = AT_LOAD(uint64_t, GA(x8));
    fa = x8; fb = 0x3ull;
    if (fa == fb) goto L_1defd4;
    x8 = (uint32_t)(LD32((x23 + 212)));
    x8 = (uint32_t)((uint32_t)x8 + 0x1u);
    x9 = (uint32_t)(0x5556u);
    x9 = (uint32_t)(((uint32_t)x9 & 0xffffu) | 0x55550000u);
    x9 = 0 + (uint64_t)(int64_t)(int32_t)(uint32_t)x8 * (uint64_t)(int64_t)(int32_t)(uint32_t)x9;
    x10 = (uint64_t)((x9 >> 63) & 0x1ull);
    x9 = (uint64_t)((x9 >> 32) & 0xffffffffull);
    x9 = (uint32_t)((uint32_t)x9 + (uint32_t)x10);
    x9 = (uint32_t)((uint32_t)x9 + ((uint32_t)((uint32_t)x9 << 1)));
    x8 = (uint32_t)((uint32_t)x8 - (uint32_t)x9);
    ST32((x23 + 212), (uint32_t)x8);
    x8 = x23 + ((uint64_t)(int64_t)(int32_t)x8 << 3);
    x1 = LD64((x8 + 184));
    x0 = x23 + 0xb0ull;
    x30 = 0x11defd4ull;
    c->x[0] = x0; c->x[1] = x1; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->sp = sp;
    IMPORT_CALL(c, 395); /* _objc_storeStrong */
    v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2];
L_1defd4:
    x8 = 0x603a000ull;
    x8 = LD64((x8 + 2952));
    x11 = 0x603a000ull;
    x11 = x11 + 0xa60ull;
    { uint64_t ea_ = (x11);
    uint64_t l1_ = LD64(ea_), l2_ = LD64((ea_ + 8));
    x10 = l1_;
    x9 = l2_;
    }
    if (x9 == 0) goto L_1df004;
    x10 = (uint32_t)((uint32_t)x10 + (uint32_t)x9);
    x10 = (x10 & 0xfull);
    x10 = x11 + ((uint64_t)(x10 << 3));
    ST64((x10 + 16), x8);
    x9 = x9 + 0x1ull;
    goto L_1df010;
L_1df004:
    x9 = x11 + ((uint64_t)(x10 << 3));
    ST64((x9 + 16), x8);
    x9 = (uint32_t)(0x1u);
L_1df010:
    x23 = (uint32_t)(0x1u);
    x10 = 0x603a000ull;
    ST64((x10 + 2664), x9);
    x9 = (uint32_t)(LD32((x8 + 24)));
    fa = (uint32_t)x9; fb = 0x1u;
    if (cond_holds(flags_add32((uint32_t)fa, (uint32_t)fb), 0)) goto L_1df410;
    x8 = x8 + 0x28ull;
    x8 = AT_LOAD(uint64_t, GA(x8));
    fa = x8; fb = 0x3ull;
    if (fa == fb) goto L_1df410;
    x20 = (uint32_t)(0x1u);
    x8 = 0x603a000ull;
    x8 = LD64((x8 + 2952));
    { uint64_t ea_ = (x8 + 24);
    uint64_t l1_ = LD32(ea_), l2_ = LD32((ea_ + 4));
    x9 = (uint32_t)(l1_);
    x10 = (uint32_t)(l2_);
    }
    x11 = 0x603a000ull;
    ST32((x11 + 2932), (uint32_t)x9);
    x9 = 0x603a000ull;
    ST32((x9 + 2936), (uint32_t)x10);
    x0 = LD64((x8 + 176));
    x30 = 0x11df060ull;
    c->x[0] = x0; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->sp = sp;
    IMPORT_CALL(c, 391); /* _objc_retain */
    x0 = c->x[0];
    x23 = x0;
    x0 = x22;
    x30 = 0x11df06cull;
    c->x[0] = x0; c->sp = sp;
    f_ca4780(c);
    x29 = x29;
    x30 = 0x11df074ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x24 = x0;
    x2 = 0x0ull;
    x30 = 0x11df080ull;
    c->x[2] = x2; c->sp = sp;
    f_ca5ea0(c);
    x29 = x29;
    x30 = 0x11df088ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x25 = x0;
    x2 = x23;
    x30 = 0x11df094ull;
    c->x[2] = x2; c->sp = sp;
    f_ca76c0(c);
    x0 = x25;
    x30 = 0x11df09cull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x24;
    x30 = 0x11df0a4ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x8 = (uint32_t)(LD8((x19 + 56)));
    fa = (uint32_t)x8; fb = 0x0u;
    x25 = ((uint32_t)fa == (uint32_t)fb) ? x20 : (uint64_t)(x20 + 1);
    x0 = x22;
    x30 = 0x11df0b8ull;
    c->x[0] = x0; c->x[8] = x8; c->sp = sp;
    f_ca4780(c);
    x29 = x29;
    x30 = 0x11df0c0ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x24 = x0;
    x2 = 0x0ull;
    x30 = 0x11df0ccull;
    c->x[2] = x2; c->sp = sp;
    f_ca5ea0(c);
    x29 = x29;
    x30 = 0x11df0d4ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x26 = x0;
    x2 = x25;
    x30 = 0x11df0e0ull;
    c->x[2] = x2; c->sp = sp;
    f_ca6f00(c);
    x0 = x26;
    x30 = 0x11df0e8ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x24;
    x30 = 0x11df0f0ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x22;
    x30 = 0x11df0f8ull;
    c->x[0] = x0; c->sp = sp;
    f_ca4780(c);
    x29 = x29;
    x30 = 0x11df100ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x24 = x0;
    x2 = 0x0ull;
    x30 = 0x11df10cull;
    c->x[2] = x2; c->sp = sp;
    f_ca5ea0(c);
    x29 = x29;
    x30 = 0x11df114ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x25 = x0;
    x2 = (uint32_t)(0x1u);
    x30 = 0x11df120ull;
    c->x[2] = x2; c->sp = sp;
    f_ca75a0(c);
    x0 = x25;
    x30 = 0x11df128ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x24;
    x30 = 0x11df130ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x8 = (uint32_t)(LD8((x19 + 56)));
    if ((uint32_t)x8 == 0) goto L_1df18c;
    { uint64_t ea_ = (x19 + 60);
    v10 = vset_u32(LD32(ea_));
    v11 = vset_u32(LD32((ea_ + 4)));
    }
    { uint64_t ea_ = (x19 + 68);
    v12 = vset_u32(LD32(ea_));
    v13 = vset_u32(LD32((ea_ + 4)));
    }
    x0 = x22;
    x30 = 0x11df148ull;
    c->x[0] = x0; c->x[8] = x8; c->sp = sp;
    f_ca4780(c);
    x29 = x29;
    x30 = 0x11df150ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x24 = x0;
    x2 = 0x0ull;
    x30 = 0x11df15cull;
    c->x[2] = x2; c->sp = sp;
    f_ca5ea0(c);
    x29 = x29;
    x30 = 0x11df164ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x25 = x0;
    v0 = vset_f64((double)v10.f[0]);
    v1 = vset_f64((double)v11.f[0]);
    v2 = vset_f64((double)v12.f[0]);
    v3 = vset_f64((double)v13.f[0]);
    x30 = 0x11df17cull;
    c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3; c->sp = sp;
    f_ca6780(c);
    x0 = x25;
    x30 = 0x11df184ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x24;
    x30 = 0x11df18cull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
L_1df18c:
    x0 = x23;
    x30 = 0x11df194ull;
    c->x[0] = x0; c->x[8] = x8; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2];
L_1df194:
    x20 = (uint32_t)(0x1u);
    x23 = (uint32_t)(0x1u);
    x8 = LD64((x19 + 40));
    if (x8 == 0) goto L_1dec78;
L_1df1a4:
    x9 = 0x603a000ull;
    ST8((x9 + 2960), (uint32_t)x23);
    x24 = LD64((x8 + 24));
    x0 = x22;
    x30 = 0x11df1b8ull;
    c->x[0] = x0; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->sp = sp;
    f_ca4c40(c);
    x29 = x29;
    x30 = 0x11df1c0ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x23 = x0;
    x2 = x24;
    x30 = 0x11df1ccull;
    c->x[2] = x2; c->sp = sp;
    f_ca76c0(c);
    x0 = x23;
    x30 = 0x11df1d4ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x22;
    x30 = 0x11df1dcull;
    c->x[0] = x0; c->sp = sp;
    f_ca4c40(c);
    x29 = x29;
    x30 = 0x11df1e4ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x23 = x0;
    x2 = (uint32_t)(0x1u);
    x30 = 0x11df1f0ull;
    c->x[2] = x2; c->sp = sp;
    f_ca6f00(c);
    x0 = x23;
    x30 = 0x11df1f8ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x22;
    x30 = 0x11df200ull;
    c->x[0] = x0; c->sp = sp;
    f_ca4c40(c);
    x29 = x29;
    x30 = 0x11df208ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x23 = x0;
    x2 = (uint32_t)(0x1u);
    x30 = 0x11df214ull;
    c->x[2] = x2; c->sp = sp;
    f_ca75a0(c);
    x0 = x23;
    x30 = 0x11df21cull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x8 = LD64((x19 + 40));
    x24 = LD64((x8 + 24));
    x0 = x22;
    x30 = 0x11df22cull;
    c->x[0] = x0; c->x[8] = x8; c->sp = sp;
    f_ca7ac0(c);
    x29 = x29;
    x30 = 0x11df234ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x23 = x0;
    x2 = x24;
    x30 = 0x11df240ull;
    c->x[2] = x2; c->sp = sp;
    f_ca76c0(c);
    x0 = x23;
    x30 = 0x11df248ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x22;
    x30 = 0x11df250ull;
    c->x[0] = x0; c->sp = sp;
    f_ca7ac0(c);
    x29 = x29;
    x30 = 0x11df258ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x23 = x0;
    x2 = (uint32_t)(0x1u);
    x30 = 0x11df264ull;
    c->x[2] = x2; c->sp = sp;
    f_ca6f00(c);
    x0 = x23;
    x30 = 0x11df26cull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x22;
    x30 = 0x11df274ull;
    c->x[0] = x0; c->sp = sp;
    f_ca7ac0(c);
    x29 = x29;
    x30 = 0x11df27cull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x23 = x0;
    x2 = (uint32_t)(0x1u);
    x30 = 0x11df288ull;
    c->x[2] = x2; c->sp = sp;
    f_ca75a0(c);
    x0 = x23;
    x30 = 0x11df290ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2];
    x8 = (uint32_t)(LD8((x19 + 57)));
    if ((uint32_t)x8 == 0) goto L_1df330;
    v10 = vset_u32(LD32((x19 + 76)));
    x0 = x22;
    x30 = 0x11df2a4ull;
    c->x[0] = x0; c->x[8] = x8; c->sp = sp;
    f_ca4c40(c);
    x29 = x29;
    x30 = 0x11df2acull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x23 = x0;
    v0 = vset_f64((double)v10.f[0]);
    x30 = 0x11df2b8ull;
    c->v[0] = v0; c->sp = sp;
    f_ca67a0(c);
    x0 = x23;
    x30 = 0x11df2c0ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x22;
    x30 = 0x11df2c8ull;
    c->x[0] = x0; c->sp = sp;
    f_ca4c40(c);
    x29 = x29;
    x30 = 0x11df2d0ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x23 = x0;
    x2 = (uint32_t)(0x2u);
    x30 = 0x11df2dcull;
    c->x[2] = x2; c->sp = sp;
    f_ca6f00(c);
    x0 = x23;
    x30 = 0x11df2e4ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x24 = (uint32_t)(LD8((x19 + 58)));
    x0 = x22;
    x30 = 0x11df2f0ull;
    c->x[0] = x0; c->sp = sp;
    f_ca7ac0(c);
    x29 = x29;
    x30 = 0x11df2f8ull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x23 = x0;
    x2 = x24;
    x30 = 0x11df304ull;
    c->x[2] = x2; c->sp = sp;
    f_ca67c0(c);
    x0 = x23;
    x30 = 0x11df30cull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x22;
    x30 = 0x11df314ull;
    c->x[0] = x0; c->sp = sp;
    f_ca7ac0(c);
    x29 = x29;
    x30 = 0x11df31cull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x23 = x0;
    x2 = (uint32_t)(0x2u);
    x30 = 0x11df328ull;
    c->x[2] = x2; c->sp = sp;
    f_ca6f00(c);
    x0 = x23;
    x30 = 0x11df330ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2];
L_1df330:
    if ((uint32_t)x20 == 0) goto L_1dec84;
L_1df334:
    x8 = 0x603a000ull;
    x0 = LD64((x8 + 1392));
    x2 = x22;
    x30 = 0x11df344ull;
    c->x[0] = x0; c->x[2] = x2; c->x[8] = x8; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->sp = sp;
    f_ca6320(c);
    x29 = x29;
    x30 = 0x11df34cull;
    c->sp = sp;
    IMPORT_CALL(c, 394); /* _objc_retainAutoreleasedReturnValue */
    x0 = c->x[0];
    x9 = 0x603a000ull;
    x8 = LD64((x9 + 1408));
    ST64((x9 + 1408), x0);
    x0 = x8;
    x30 = 0x11df360ull;
    c->x[0] = x0; c->x[8] = x8; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x22;
    x30 = 0x11df368ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 391); /* _objc_retain */
    x0 = c->x[0];
L_1df368:
    x8 = LD64((x21 + 1416));
    ST64((x21 + 1416), x0);
    x0 = x8;
    x30 = 0x11df378ull;
    c->x[0] = x0; c->x[8] = x8; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x10 = 0x603a000ull;
    x10 = x10 + 0xba0ull;
    { uint64_t ea_ = (x10);
    ST64(ea_, 0);
    ST64((ea_ + 8), 0);
    }
    x8 = 0x603a000ull;
    x8 = (uint32_t)(LD32((x8 + 2932)));
    v0 = vset_f32((float)(uint32_t)x8);
    v0 = vset_f64((double)v0.f[0]);
    ST64((x10 + 16), v0.d[0]);
    x9 = 0x603a000ull;
    x9 = (uint32_t)(LD32((x9 + 2936)));
    v0 = vset_f32((float)(uint32_t)x9);
    v0 = vset_f64((double)v0.f[0]);
    ST64((x10 + 24), v0.d[0]);
    v0 = LD128((sp + 16));
    ST128((x10 + 32), v0);
    x23 = (uint32_t)(0x1u);
    x10 = 0x603a000ull;
    ST8((x10 + 3024), (uint32_t)x23);
    { uint64_t ea_ = (x28 + 16);
    ST64(ea_, x8);
    ST64((ea_ + 8), x9);
    }
    { uint64_t ea_ = (x28);
    ST64(ea_, 0);
    ST64((ea_ + 8), 0);
    }
    x8 = 0x603a000ull;
    ST8((x8 + 3072), (uint32_t)x23);
    x8 = 0x603a000ull;
    x8 = x8 + 0xb08ull;
    v0 = vop_movi(0x0ull, 1);
    { uint64_t ea_ = (x8);
    ST128(ea_, v0);
    ST128((ea_ + 16), v0);
    }
    ST128((x8 + 32), v0);
    x8 = 0x603a000ull;
    x8 = x8 + 0xb38ull;
    { uint64_t ea_ = (x8);
    ST128(ea_, v0);
    ST128((ea_ + 16), v0);
    }
    ST128((x8 + 32), v0);
    x8 = 0x603a000ull;
    ST64((x8 + 2920), 0);
    x0 = x22;
    x30 = 0x11df404ull;
    c->x[0] = x0; c->x[8] = x8; c->v[0] = v0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = c->x[0]; x1 = c->x[1]; v0 = c->v[0]; v1 = c->v[1]; v2 = c->v[2]; v3 = c->v[3];
    x19 = x19 + 0x50ull;
    x20 = 0x603a000ull;
    goto L_1de634;
L_1df410:
    x20 = (uint32_t)(0x0u);
    x8 = 0x603a000ull;
    ST32((x8 + 2928), 0u);
    x8 = 0x603a000ull;
    x9 = (uint32_t)(0xffffffffu);
    ST32((x8 + 2932), (uint32_t)x9);
    x8 = 0x603a000ull;
    ST32((x8 + 2936), (uint32_t)x9);
    x8 = LD64((x19 + 40));
    if (x8 != 0) goto L_1df1a4;
    goto L_1dec78;
L_1df43c:
    { uint64_t ea_ = (x28);
    ST64(ea_, 0);
    ST64((ea_ + 8), 0);
    }
    x8 = 0x603a000ull;
    x8 = (uint32_t)(LD32((x8 + 2932)));
    ST64((x28 + 16), x8);
    x8 = 0x603a000ull;
    x8 = x8 + 0xb78ull;
    goto L_1de8d4;
L_1df458:
    { uint64_t ea_ = (sp + 272);
    uint64_t l1_ = LD64(ea_), l2_ = LD64((ea_ + 8));
    x29 = l1_;
    x30 = l2_;
    }
    sp = sp + 0x120ull;
    c->x[0] = x0; c->x[1] = x1; c->v[0] = v0; c->v[1] = v1; c->v[2] = v2; c->v[3] = v3;
    return;
    goto L_1df4a8;
    goto L_1df4b8;
    goto L_1df4f8;
    goto L_1df4a8;
    goto L_1df4b8;
    x19 = x0;
    x0 = x26;
    goto L_1df4b0;
    goto L_1df4b8;
L_1df4a8:
    x19 = x0;
    x0 = x25;
L_1df4b0:
    x30 = 0x11df4b4ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    goto L_1df4bc;
L_1df4b8:
    x19 = x0;
L_1df4bc:
    x0 = x24;
    x30 = 0x11df4c4ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    goto L_1df4fc;
    goto L_1df5a8;
    goto L_1df5a8;
    goto L_1df4f8;
    goto L_1df4f8;
    goto L_1df4f8;
    goto L_1df4f8;
    goto L_1df4f8;
    goto L_1df4f8;
    goto L_1df4f8;
    goto L_1df4f8;
    goto L_1df4f8;
    goto L_1df4f8;
L_1df4f8:
    x19 = x0;
L_1df4fc:
    x0 = x23;
    x30 = 0x11df504ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    goto L_1df5ac;
    goto L_1df5a8;
    goto L_1df588;
    x19 = x0;
    goto L_1df594;
    goto L_1df574;
    x19 = x0;
    goto L_1df594;
    goto L_1df5a8;
    goto L_1df574;
    x19 = x0;
    goto L_1df594;
    goto L_1df574;
    x19 = x0;
    goto L_1df594;
    goto L_1df548;
    goto L_1df55c;
L_1df548:
    x19 = x0;
    x0 = x24;
    x30 = 0x11df554ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x23;
    goto L_1df5b0;
L_1df55c:
    x19 = x0;
    x0 = x23;
    goto L_1df5b0;
    goto L_1df574;
    x19 = x0;
    goto L_1df594;
L_1df574:
    x19 = x0;
    x0 = x25;
    goto L_1df590;
    x19 = x0;
    goto L_1df594;
L_1df588:
    x19 = x0;
    x0 = x26;
L_1df590:
    x30 = 0x11df594ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
L_1df594:
    x0 = x24;
    x30 = 0x11df59cull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    goto L_1df5ac;
    x19 = x0;
    goto L_1df594;
L_1df5a8:
    x19 = x0;
L_1df5ac:
    x0 = x22;
L_1df5b0:
    x30 = 0x11df5b4ull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 390); /* _objc_release */
    x0 = x19;
    x30 = 0x11df5bcull;
    c->x[0] = x0; c->sp = sp;
    IMPORT_CALL(c, 289); /* __Unwind_Resume */
    /* falls into the next function */
    c->sp = sp;
    f_1df5bc(c);
    return;
}

/* MINA_EXEC_AB=1: the generated function and this one by turns of presented frames (even,
 * odd), the instructions of each (theirs and their callees': the draws) logged per frame */
void f_1de5a4_orig(Ctx *c);
void nat__ZN15ycRenderCmdList7ExecuteEv(Ctx *c)
{
    THR_AUDIT(c);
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
            rt_log("[exec] instructions a frame in Execute (with the draws): this one %.0f, the generated one %.0f (%llu, %llu frames)\n",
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
