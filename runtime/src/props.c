/* ---- Property lookups by name: ycCutterAnimComponent::GetProperty and SpawnBase::GetProperty ----
 * Both are reads only: a hash compared along lists, the first match returned. CombatShape::UpdateShapes
 * asks the anim for a shape's property (the name, then "_floor", "Add", "_ground") on every call
 * for a shape not kept yet; CombatTargetTracker::SetupAggroBoxes asks the spawn point for
 * "%s%i" names. Natively: the same lists in the same order, the same result (pointer or 0) and
 * the same registers the callers read (x0). Nothing kept between calls, so nothing to invalidate.
 * MINA_VERIFY_PROPS=1: each call's result checked against the game's code.
 * MINA_PROPS_AB=1: the game's code and the native by turns, call by call, in guest instructions
 * (v3k_icount, the Vita3K-icount fork) and on the game's clock. MINA_NO_NATIVES=<name>: the game's. */
#include "runtime.h"
#include "thraudit.h"

#include <stdlib.h>
#include <string.h>
#if defined(__vita__)
#include <psp2/kernel/processmgr.h>
static uint64_t pr_now_us(void) { return sceKernelGetProcessTimeWide(); }
#else
#include <time.h>
static uint64_t pr_now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}
#endif

#define GM_BEGIN uint8_t *const gm_ = g_mem
#define GP(a) ((void *)(gm_ + (uint32_t)(a)))
#define L64(a) rt_ld64(GP(a))
#define L32(a) rt_ld32(GP(a))

void f_d5458_orig(Ctx *c);      /* ycCutterAnimComponent::GetProperty(unsigned, int, int) const */
void f_ac1f10_orig(Ctx *c);     /* SpawnBase::GetProperty(char const*, ycStringRef) const */
void nat__Z10hashlittlePKvmj(Ctx *c);
int rt_native_off(const char *name);

static int verify_on = -1, ab_on;
static void props_init(void)
{
    verify_on = getenv("MINA_VERIFY_PROPS") != NULL;
    ab_on = getenv("MINA_PROPS_AB") != NULL;
}

/* list: 64-bit count word (count in bits 34..), then the array of 64-bit pointers; the
 * property's hash at +0xc. Returns the pointer, or 0 (and *found = 0). */
static inline uint64_t find_ptr(uint8_t *gm_, uint64_t cnt_word, uint64_t arr, uint32_t h, int *found)
{
    const uint64_t n = cnt_word >> 34;
    for (uint64_t i = 0; i < n; i++) {
        const uint64_t p = L64(arr + 8 * i);
        if (L32(p + 0xc) == h) {
            *found = 1;
            return p;
        }
    }
    *found = 0;
    return 0;
}

/* 1: done (x0 set); 0: the game's code must run (the look-ahead frame, -2) */
static int anim_getprop(Ctx *c)
{
    GM_BEGIN;
    const uint64_t O = c->x[0];
    const uint32_t h = (uint32_t)c->x[1];
    int32_t anim = (int32_t)c->x[2], fr = (int32_t)c->x[3];
    const uint64_t R = L64(O + 0x40);
    if (!R) {
        c->x[0] = 0;
        return 1;
    }
    int found;
    uint64_t p;
    if (anim == -1)
        anim = (int32_t)L32(O + 0x17c);
    if (anim >= 0) {
        if (fr == -1)
            fr = (int32_t)L32(O + 0x158);
        if (fr == -2)
            return 0;
        const uint64_t D = L64(R + 0x10), As = L64(D + 0x30);
        const uint64_t fa = As + (uint64_t)(uint32_t)anim * 0x38;
        const uint64_t F = L64(fa + 0x20) + (uint64_t)((int64_t)fr * 0x18);
        p = find_ptr(gm_, L64(F + 8), L64(F + 0x10), h, &found);
        if (found)
            goto done;
        p = find_ptr(gm_, L64(fa + 0x28), L64(fa + 0x30), h, &found);
        if (found)
            goto done;
        const int64_t gi = (int32_t)L32(F);
        const uint64_t ga = L64(D + 0x40) + (uint64_t)(gi * 0x38);
        p = find_ptr(gm_, L64(ga + 0x28), L64(ga + 0x30), h, &found);
        if (found)
            goto done;
    }
    {
        const uint64_t D = L64(R + 0x10);
        p = find_ptr(gm_, L64(D + 0x18), L64(D + 0x20), h, &found);
    }
done:
    c->x[0] = p;
    return 1;
}

static int spawn_getprop(Ctx *c)
{
    GM_BEGIN;
    const uint64_t out = c->x[0], T = c->x[1], name = c->x[2], d0 = c->x[3], d1 = c->x[4];
    if (!T) {
        rt_st64(GP(out), 0);
        rt_st64(GP(out + 8), 0);
        return 1;           /* x0 stays the output's address, as the game's */
    }
    c->x[0] = name;
    c->x[1] = name ? strlen((const char *)GP(name)) : 0;
    nat__Z10hashlittlePKvmj(c);
    const uint32_t h = (uint32_t)c->x[0];
    const uint64_t n = L64(T) >> 34, arr = L64(T + 8);
    for (uint64_t i = 0; i < n; i++) {
        const uint64_t e = arr + 0x18 * i;
        if (L32(e) != h)
            continue;
        const uint64_t v = L64(e + 0x10);
        if (!v) {
            rt_st64(GP(out), 0);
            rt_st64(GP(out + 8), 0);
            return 1;       /* x0: the hash */
        }
        rt_st64(GP(out), v);
        rt_st64(GP(out + 8), (uint64_t)L32(e + 0xc));
        return 1;           /* x0: the hash, as the game's */
    }
    rt_st64(GP(out), d0);
    rt_st64(GP(out + 8), d1);
    return 1;
}

static void ab_log(const char *what, uint64_t *ic, uint64_t *us, uint32_t *n)
{
    rt_log("[props] %s, %u / %u calls: the game's code %llu instructions (%.3f ms), the native %llu (%.3f ms)\n", what,
           n[1], n[0], (unsigned long long)ic[1], us[1] / 1000.0, (unsigned long long)ic[0], us[0] / 1000.0);
    ic[0] = ic[1] = us[0] = us[1] = 0;
    n[0] = n[1] = 0;
}

void nat__ZNK21ycCutterAnimComponent11GetPropertyEjii(Ctx *c)
{
    THR_AUDIT(c);
    static int off = -1;
    if (off < 0) {
        off = rt_native_off("__ZNK21ycCutterAnimComponent11GetPropertyEjii");
        props_init();
    }
    if (off) {
        f_d5458_orig(c);
        return;
    }
    if (ab_on) {
        static uint32_t k, n[2];
        static uint64_t ic[2], us[2];
        const int orig = k & 1;
        if ((++k & 65535) == 0)
            ab_log("ycCutterAnimComponent::GetProperty", ic, us, n);
        const uint64_t i0 = v3k_icount(), t0 = pr_now_us();
        if (orig || !anim_getprop(c))
            f_d5458_orig(c);
        ic[orig] += v3k_icount() - i0;
        us[orig] += pr_now_us() - t0;
        n[orig]++;
        return;
    }
    if (!verify_on) {
        if (!anim_getprop(c))
            f_d5458_orig(c);
        return;
    }
    static uint32_t checked, bad;
    const Ctx save = *c;
    if (!anim_getprop(c)) {
        f_d5458_orig(c);
        return;
    }
    const uint64_t mine = c->x[0];
    *c = save;
    f_d5458_orig(c);
    checked++;
    if (mine != c->x[0] && bad++ < 10)
        rt_log("[verify] GetProperty(%#llx, %#x, %d, %d): mine %#llx, game %#llx\n", (unsigned long long)save.x[0],
               (uint32_t)save.x[1], (int)save.x[2], (int)save.x[3], (unsigned long long)mine, (unsigned long long)c->x[0]);
    if ((checked & 0xffff) == 0)
        rt_log("[verify] ycCutterAnimComponent::GetProperty: %u checked, %u differ\n", checked, bad);
}

void nat__ZNK9SpawnBase11GetPropertyEPKc11ycStringRef(Ctx *c)
{
    THR_AUDIT(c);
    static int off = -1;
    if (off < 0) {
        off = rt_native_off("__ZNK9SpawnBase11GetPropertyEPKc11ycStringRef");
        if (verify_on < 0)
            props_init();
    }
    if (off) {
        f_ac1f10_orig(c);
        return;
    }
    if (ab_on) {
        static uint32_t k, n[2];
        static uint64_t ic[2], us[2];
        const int orig = k & 1;
        if ((++k & 4095) == 0)
            ab_log("SpawnBase::GetProperty", ic, us, n);
        const uint64_t i0 = v3k_icount(), t0 = pr_now_us();
        if (orig)
            f_ac1f10_orig(c);
        else
            spawn_getprop(c);
        ic[orig] += v3k_icount() - i0;
        us[orig] += pr_now_us() - t0;
        n[orig]++;
        return;
    }
    if (!verify_on) {
        spawn_getprop(c);
        return;
    }
    GM_BEGIN;
    static uint32_t checked, bad;
    const Ctx save = *c;
    const uint64_t out = c->x[0];
    uint8_t before[16], mine[16];
    memcpy(before, GP(out), 16);
    spawn_getprop(c);
    const uint64_t x0 = c->x[0];
    memcpy(mine, GP(out), 16);
    memcpy(GP(out), before, 16);
    *c = save;
    f_ac1f10_orig(c);
    checked++;
    if ((memcmp(mine, GP(out), 16) || x0 != c->x[0]) && bad++ < 10)
        rt_log("[verify] SpawnBase::GetProperty(%s): mine %#llx %#llx x0 %#llx, game %#llx %#llx x0 %#llx\n",
               save.x[2] ? (const char *)GP(save.x[2]) : "(null)", (unsigned long long)rt_ld64(mine),
               (unsigned long long)rt_ld64(mine + 8), (unsigned long long)x0, (unsigned long long)rt_ld64(GP(out)),
               (unsigned long long)rt_ld64(GP(out + 8)), (unsigned long long)c->x[0]);
    if ((checked & 0xfff) == 0)
        rt_log("[verify] SpawnBase::GetProperty: %u checked, %u differ\n", checked, bad);
}
