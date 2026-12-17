/* Minimal Objective-C runtime: classes, messaging, reference counting. */
#include "objc_rt.h"
#include "tslot.h"
extern int g_lk_ab;
void lk_meas(int m, uint64_t i0);
void lk_cnt(int k);
#define LK_CNT(k) do { if (g_lk_ab) lk_cnt(k); } while (0)

#include <pthread.h>
#include <string.h>
#include <time.h>

extern int g_ref_slow;   /* (the reference count's debug and a/b parts: retain_body) */

/* ---- small hash map: uint32 key -> pointer -------------------------------- */

typedef struct Map {
    uint32_t *keys;
    void **vals;
    uint32_t cap, count;
} Map;

static void map_put(Map *m, uint32_t k, void *v);
static uint64_t stat_gets, stat_probes;

/* the high bits of the product, folded down: addresses are 16-byte aligned, so the
 * low bits of a plain multiply would leave most slots unused */
static uint32_t mhash(uint32_t k)
{
    k *= 0x9E3779B1u;
    return k ^ (k >> 16);
}

static void *map_get(const Map *m, uint32_t k)
{
    if (!m->cap)
        return NULL;
    uint32_t h = mhash(k) & (m->cap - 1);
    stat_gets++;
    while (m->keys[h]) {
        stat_probes++;
        if (m->keys[h] == k)
            return m->vals[h];
        h = (h + 1) & (m->cap - 1);
    }
    return NULL;
}

static void map_grow(Map *m)
{
    Map n = { 0 };
    n.cap = m->cap ? m->cap * 2 : 1024;
    n.keys = calloc(n.cap, sizeof *n.keys);
    n.vals = calloc(n.cap, sizeof *n.vals);
    for (uint32_t i = 0; i < m->cap; i++)
        if (m->keys[i] && m->vals[i])
            map_put(&n, m->keys[i], m->vals[i]);
    free(m->keys);
    free(m->vals);
    *m = n;
}

static void map_put(Map *m, uint32_t k, void *v)
{
    if ((m->count + 1) * 2 > m->cap)
        map_grow(m);
    uint32_t h = mhash(k) & (m->cap - 1);
    while (m->keys[h] && m->keys[h] != k)
        h = (h + 1) & (m->cap - 1);
    if (!m->keys[h])
        m->count++;
    m->keys[h] = k;
    m->vals[h] = v;
}

/* Deleting shifts the rest of the probe chain back (no tombstones: tables of
 * objects made and freed every frame would fill with them). */
static void map_del(Map *m, uint32_t k)
{
    if (!m->cap)
        return;
    uint32_t mask = m->cap - 1, h = mhash(k) & mask;
    while (m->keys[h] && m->keys[h] != k)
        h = (h + 1) & mask;
    if (!m->keys[h])
        return;
    uint32_t hole = h;
    for (uint32_t j = (h + 1) & mask; m->keys[j]; j = (j + 1) & mask) {
        uint32_t home = mhash(m->keys[j]) & mask;
        /* the entry at j may move to the hole if its home is not in (hole, j] */
        if (((j - home) & mask) >= ((j - hole) & mask)) {
            m->keys[hole] = m->keys[j];
            m->vals[hole] = m->vals[j];
            hole = j;
        }
    }
    m->keys[hole] = 0;
    m->vals[hole] = NULL;
    m->count--;
}

static pthread_mutex_t objc_lock = PTHREAD_MUTEX_INITIALIZER;
static Map class_by_obj, meta_addrs, objects;

/* MINA_OBJSTATS: the object tables (size, lookups, probes per lookup) */
static void map_stats(const char *name, const Map *m)
{
    uint64_t probes = 0;
    for (uint32_t i = 0; i < m->cap; i++)
        if (m->keys[i])
            probes += ((i - (mhash(m->keys[i]) & (m->cap - 1))) & (m->cap - 1)) + 1;
    rt_log("[objstats] %s: %u of %u, %.2f probes per hit\n", name, m->count, m->cap,
           m->count ? (double)probes / m->count : 0.0);
}
void objc_stats(void)
{
    map_stats("objects", &objects);
    map_stats("classes", &class_by_obj);
    map_stats("metaclasses", &meta_addrs);
    rt_log("[objstats] %llu lookups, %.2f probes each\n", (unsigned long long)stat_gets,
           stat_gets ? (double)stat_probes / stat_gets : 0.0);
    stat_gets = stat_probes = 0;
}
/* class_by_obj: class object / metaclass -> Class; meta_addrs: metaclass address ->
 * Class (class-method lookups); objects: object address -> Obj */
static Class *classes[512];
static int nclasses;

/* ---- selectors ----------------------------------------------------------------- */

typedef struct SelEntry {
    const char *name;
    uint32_t addr;
    struct SelEntry *next;
} SelEntry;

static SelEntry *sel_table[4096];

static uint32_t strhash(const char *s)
{
    uint32_t h = 2166136261u;
    while (*s)
        h = (h ^ (uint8_t)*s++) * 16777619u;
    return h;
}

static void sel_add(const char *name, uint32_t addr)
{
    uint32_t h = strhash(name) & 4095;
    for (SelEntry *e = sel_table[h]; e; e = e->next)
        if (strcmp(e->name, name) == 0)
            return;
    SelEntry *e = malloc(sizeof *e);
    e->name = name;
    e->addr = addr;
    e->next = sel_table[h];
    __atomic_store_n(&sel_table[h], e, __ATOMIC_RELEASE);     /* (published whole: objc_sel reads unlocked) */
}

/* A selector's address. The table only grows (an entry is never changed or taken out once its
 * list's head points to it, published with a release store): a lookup that finds the name
 * needs no lock (an acquire load of the head, then entries as written); one that does not
 * takes objc_lock, looks again and adds it. (MINA_LK_AB bit 2: the lock every time, as before) */
static uint32_t objc_sel_(const char *name);
uint32_t objc_sel(const char *name)
{
    if (g_lk_ab) {                          /* (MINA_LK_AB: its instructions) */
        const uint64_t i0 = v3k_icount();
        const uint32_t a = objc_sel_(name);
        lk_meas(1, i0);
        return a;
    }
    return objc_sel_(name);
}
static uint32_t objc_sel_(const char *name)
{
    uint32_t h = strhash(name) & 4095;
    extern int g_lk_old;
    if (!(g_lk_old & 2))
        for (SelEntry *e = __atomic_load_n(&sel_table[h], __ATOMIC_ACQUIRE); e; e = e->next)
            if (strcmp(e->name, name) == 0)
                return e->addr;
    LK_CNT(2);
    pthread_mutex_lock(&objc_lock);
    for (SelEntry *e = sel_table[h]; e; e = e->next)
        if (strcmp(e->name, name) == 0) {
            pthread_mutex_unlock(&objc_lock);
            return e->addr;
        }
    size_t n = strlen(name) + 1;
    uint32_t a = rt_alloc((uint32_t)n, 1);
    memcpy(G(a), name, n);
    sel_add((const char *)G(a), a);
    pthread_mutex_unlock(&objc_lock);
    return a;
}

/* ---- classes ------------------------------------------------------------------ */

extern Class *const g_classes_foundation[];
extern Class *const g_classes_metal[];

Class *objc_class_named(const char *name)
{
    for (int i = 0; i < nclasses; i++)
        if (strcmp(classes[i]->name, name) == 0)
            return classes[i];
    return NULL;
}

static Class *placeholder_class(const char *name, uint32_t obj)
{
    Class *k = calloc(1, sizeof *k);
    k->name = strdup(name);
    k->super_name = strcmp(name, "NSObject") ? "NSObject" : NULL;
    k->obj = obj;
    k->instance_size = 16;
    classes[nclasses++] = k;
    map_put(&class_by_obj, obj, k);
    return k;
}

void objc_register(Class *k)
{
    if (nclasses >= (int)(sizeof classes / sizeof classes[0]))
        rt_fatal("too many classes");
    char imp[256];
    snprintf(imp, sizeof imp, "_OBJC_CLASS_$_%s", k->name);
    uint32_t a = import_data(imp);
    if (!a) {
        a = rt_alloc(64, 16);
    }
    k->obj = a;
    if (!k->instance_size)
        k->instance_size = 16;
    classes[nclasses++] = k;
    map_put(&class_by_obj, a, k);
}

static void link_supers(void)
{
    for (int i = 0; i < nclasses; i++) {
        Class *k = classes[i];
        if (!k->guest && k->super_name && !k->super)
            k->super = objc_class_named(k->super_name);
    }
}

/* class_ro_t of a guest class_t */
static uint32_t class_ro(uint32_t cls) { return (uint32_t)(rt_ld64(G(cls + 32)) & ~7ull); }

static void parse_guest_classes(void)
{
    for (uint32_t s = 0; s < g_objc_classlist_count; s++) {
        uint32_t cls = (uint32_t)rt_ld64(G(g_objc_classlist + 8 * s));
        uint32_t ro = class_ro(cls);
        uint32_t meta = (uint32_t)rt_ld64(G(cls));
        Class *k = calloc(1, sizeof *k);
        k->name = gstr(rt_ld64(G(ro + 24)));
        k->guest = 1;
        k->obj = cls;
        k->meta = meta;
        k->instance_size = rt_ld32(G(ro + 8));
        k->guest_imethods = (uint32_t)rt_ld64(G(ro + 32));
        k->guest_cmethods = (uint32_t)rt_ld64(G(class_ro(meta) + 32));
        classes[nclasses++] = k;
        map_put(&class_by_obj, cls, k);
        map_put(&meta_addrs, meta, k);
    }
    /* superclasses: a guest class_t or an imported class */
    for (int i = 0; i < nclasses; i++) {
        Class *k = classes[i];
        if (!k->guest)
            continue;
        uint32_t sup = (uint32_t)rt_ld64(G(k->obj + 8));
        Class *s = sup ? map_get(&class_by_obj, sup) : NULL;
        if (!s && sup) {
            /* imported class we do not implement: name it from the import table */
            const char *nm = "?";
            for (uint32_t j = 0; j < g_import_count; j++)
                if (import_addr(j) == sup && strncmp(g_import_names[j], "_OBJC_CLASS_$_", 14) == 0)
                    nm = g_import_names[j] + 14;
            s = placeholder_class(nm, sup);
            s->super = objc_class_named("NSObject");
        }
        k->super = s;
    }
}

static void collect_selectors(void)
{
    const char *p = (const char *)G(g_objc_methname);
    const char *end = p + g_objc_methname_size;
    while (p < end) {
        size_t n = strlen(p);
        sel_add(p, guest_addr(p));
        p += n + 1;
    }
}

void objc_init(void)
{
    extern int g_verify_pool;
    g_verify_pool = getenv("MINA_VERIFY_POOL") != NULL;
    g_ref_slow = (getenv("MINA_REFHIST") ? 1 : 0) | (getenv("MINA_REF_AB") ? 4 : 0);
    for (Class *const *p = g_classes_foundation; *p; p++)
        objc_register(*p);
    for (Class *const *p = g_classes_metal; *p; p++)
        objc_register(*p);
    /* imported classes nobody implements: placeholders (messages to them are logged) */
    for (uint32_t j = 0; j < g_import_count; j++) {
        const char *n = g_import_names[j];
        if (strncmp(n, "_OBJC_CLASS_$_", 14) == 0 && !objc_class_named(n + 14))
            placeholder_class(n + 14, import_addr(j));
    }
    link_supers();
    parse_guest_classes();
    link_supers();
    collect_selectors();
    /* constant strings (__cfstring) have ___CFConstantStringClassReference as isa */
    uint32_t cs = import_data("___CFConstantStringClassReference");
    if (cs)
        map_put(&class_by_obj, cs, objc_class_named("__NSCFConstantString"));
}

Class *objc_class_of(uint64_t a)
{
    if (!a)
        return NULL;
    Class *k = map_get(&class_by_obj, (uint32_t)rt_ld64(G(a)));
    return k;
}

int objc_is_class_object(uint64_t a)
{
    return map_get(&class_by_obj, (uint32_t)a) != NULL || map_get(&meta_addrs, (uint32_t)a) != NULL;
}

/* ---- method lookup ---------------------------------------------------------------- */

typedef struct Imp {
    GuestFn host;
    uint32_t guest;
} Imp;

static int guest_list_find(uint32_t list, uint32_t sel, uint32_t *imp)
{
    if (!list)
        return 0;
    uint32_t ef = rt_ld32(G(list)), count = rt_ld32(G(list + 4));
    uint32_t entsize = ef & 0xFFFC;
    int relative = (ef & 0x80000000u) != 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t e = list + 8 + i * entsize;
        uint32_t name, impa;
        if (relative) {
            int32_t no = (int32_t)rt_ld32(G(e)), io = (int32_t)rt_ld32(G(e + 8));
            name = (uint32_t)rt_ld64(G(e + no));       /* offset to a selector reference */
            impa = e + 8 + io;
        } else {
            name = (uint32_t)rt_ld64(G(e));
            impa = (uint32_t)rt_ld64(G(e + 16));
        }
        if (name == sel || strcmp(gstr(name), gstr(sel)) == 0) {
            *imp = impa;
            return 1;
        }
    }
    return 0;
}

static int host_list_find(const Method *m, const char *sel, GuestFn *fn)
{
    for (; m && m->sel; m++)
        if (strcmp(m->sel, sel) == 0) {
            *fn = m->fn;
            return 1;
        }
    return 0;
}

static int lookup(Class *k, int meta, uint32_t sel, Imp *out)
{
    const char *name = gstr(sel);
    for (Class *c = k; c; c = c->super) {
        if (c->guest) {
            if (guest_list_find(meta ? c->guest_cmethods : c->guest_imethods, sel, &out->guest)) {
                out->host = NULL;
                return 1;
            }
        } else if (host_list_find(meta ? c->cmethods : c->imethods, name, &out->host)) {
            out->guest = 0;
            return 1;
        }
    }
    if (!meta) {
        for (Class *c = k; c; c = c->super)
            if (!c->guest && c->fallback) {
                out->host = c->fallback;
                out->guest = 0;
                return 1;
            }
    }
    if (meta) {
        /* class objects also answer the root class's instance methods */
        Class *root = objc_class_named("NSObject");
        if (root && host_list_find(root->imethods, name, &out->host)) {
            out->guest = 0;
            return 1;
        }
    }
    return 0;
}

/* (class, meta, selector) -> Imp cache */
typedef struct CacheEnt {
    Class *cls;
    uint32_t sel;
    int meta;
    Imp imp;
    struct CacheEnt *next;
} CacheEnt;
static CacheEnt *cache[8192];

static int cached_lookup_ent(Class *k, int meta, uint32_t sel, Imp *out, const CacheEnt **ent)
{
    uint32_t h = (uint32_t)(((uintptr_t)k >> 4) * 31u + sel * 2654435761u + (uint32_t)meta) & 8191;
    /* lock-free readers: entries are published with release, read with acquire */
    for (CacheEnt *e = __atomic_load_n(&cache[h], __ATOMIC_ACQUIRE); e; e = e->next)
        if (e->cls == k && e->sel == sel && e->meta == meta) {
            *out = e->imp;
            if (ent)
                *ent = e;
            return out->host || out->guest;
        }
    Imp imp = { 0, 0 };
    int found = lookup(k, meta, sel, &imp);
    pthread_mutex_lock(&objc_lock);
    CacheEnt *e = malloc(sizeof *e);
    e->cls = k;
    e->sel = sel;
    e->meta = meta;
    e->imp = imp;
    e->next = cache[h];
    __atomic_store_n(&cache[h], e, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&objc_lock);
    *out = imp;
    if (ent)
        *ent = e;
    return found;
}
static int cached_lookup(Class *k, int meta, uint32_t sel, Imp *out) { return cached_lookup_ent(k, meta, sel, out, NULL); }

static void nil_result(Ctx *c)
{
    c->x[0] = c->x[1] = 0;
    for (int i = 0; i < 4; i++)
        c->v[i] = vzero();
}

static void dispatch(Ctx *c, Class *k, int meta, uint32_t sel)
{
    Imp imp;
    if (!k) {
        rt_log("objc: message %s to an object of unknown class (%#llx)\n", gstr(sel),
               (unsigned long long)c->x[0]);
        nil_result(c);
        return;
    }
    if (!cached_lookup(k, meta, sel, &imp)) {
        rt_log("objc: unrecognized selector %c[%s %s] (sel %#x, receiver %#llx)\n", meta ? '+' : '-', k->name,
               gstr(sel), sel, (unsigned long long)c->x[0]);
        nil_result(c);
        return;
    }
    if (g_trace_imports)
        rt_log("objc: %c[%s %s]\n", meta ? '+' : '-', k->name, gstr(sel));
    if (imp.host)
        imp.host(c);
    else
        rt_call(c, imp.guest);
}

/* tagged host objects: see objc_rt.h (objc_obj_tagged) */
uint32_t g_obj_lo = 0xFFFFFFFFu, g_obj_hi;
#define obj_tagged objc_obj_tagged
#define obj_tag objc_obj_tag

static void resolve_receiver(uint64_t recv, Class **k, int *meta)
{
    Obj *o = obj_tagged(recv);       /* a host object (no class object is tagged) */
    if (o) {
        *k = o->cls;
        *meta = 0;
        return;
    }
    Class *cl = map_get(&class_by_obj, (uint32_t)recv);
    if (cl) {
        *k = cl;
        *meta = 1;
        return;
    }
    cl = map_get(&meta_addrs, (uint32_t)recv);
    if (cl) {
        *k = cl;
        *meta = 1;
        return;
    }
    *k = map_get(&class_by_obj, (uint32_t)rt_ld64(G(recv)));
    *meta = 0;
}

static void resolve_receiver(uint64_t recv, Class **k, int *meta);

/* A selector stub of the game (_objc_msgSend$sel): the method cache entry of
 * its last receiver class stays with the stub (entries never change), so a
 * repeat send is the class check and the call. */
void objc_msgSend_site(Ctx *c, uint32_t sel, const void **site)
{
    uint64_t recv = c->x[0];
    if (!recv) {
        nil_result(c);
        return;
    }
    Class *k;
    int meta;
    {   /* (a host object, the commonest receiver: resolve_receiver's first test, here) */
        Obj *o = obj_tagged(recv);
        if (o) {
            k = o->cls;
            meta = 0;
        } else
            resolve_receiver(recv, &k, &meta);
    }
    const CacheEnt *e = __atomic_load_n((const CacheEnt **)site, __ATOMIC_RELAXED);
    if (!e || e->cls != k || e->meta != meta || e->sel != sel || g_trace_imports) {
        Imp imp;
        if (!k || !cached_lookup_ent(k, meta, sel, &imp, &e)) {
            dispatch(c, k, meta, sel);           /* reports it */
            return;
        }
        __atomic_store_n((const CacheEnt **)site, e, __ATOMIC_RELAXED);
        if (g_trace_imports) {
            dispatch(c, k, meta, sel);
            return;
        }
    }
    if (e->imp.host)
        e->imp.host(c);
    else
        rt_call(c, e->imp.guest);
}

static void imp_objc_msgSend(Ctx *c)
{
    uint64_t recv = c->x[0];
    if (!recv) {
        nil_result(c);
        return;
    }
    Class *k;
    int meta;
    resolve_receiver(recv, &k, &meta);
    dispatch(c, k, meta, (uint32_t)c->x[1]);
}

/* objc_msgSendSuper2(struct objc_super *{receiver, current class}, sel, ...) */
static void imp_objc_msgSendSuper2(Ctx *c)
{
    uint32_t sup = (uint32_t)c->x[0];
    uint64_t recv = rt_ld64(G(sup));
    uint32_t cur = (uint32_t)rt_ld64(G(sup + 8));
    Class *k = map_get(&class_by_obj, cur);
    int meta = 0;
    if (!k) {
        k = map_get(&meta_addrs, cur);
        meta = 1;
    }
    c->x[0] = recv;
    if (!k || !k->super) {
        nil_result(c);
        return;
    }
    dispatch(c, k->super, meta, (uint32_t)c->x[1]);
}

uint64_t objc_send(Ctx *c, uint64_t recv, const char *sel, int nargs, ...)
{
    if (!recv)
        return 0;
    va_list ap;
    va_start(ap, nargs);
    for (int k = 0; k < nargs && k < 6; k++)
        c->x[2 + k] = va_arg(ap, uint64_t);
    va_end(ap);
    c->x[0] = recv;
    c->x[1] = objc_sel(sel);
    uint64_t sp = c->sp;
    c->sp = (sp - 256) & ~15ull;
    imp_objc_msgSend(c);
    c->sp = sp;
    return c->x[0];
}

uint64_t block_call(Ctx *c, uint64_t block, int nargs, ...)
{
    va_list ap;
    va_start(ap, nargs);
    c->x[0] = block;
    for (int k = 0; k < nargs && k < 6; k++)
        c->x[1 + k] = va_arg(ap, uint64_t);
    va_end(ap);
    uint64_t sp = c->sp;
    c->sp = (sp - 256) & ~15ull;
    rt_call(c, rt_ld64(G(block + 16)));
    c->sp = sp;
    return c->x[0];
}

/* Block_copy: blocks built on the stack are copied to the heap before they
 * outlive their frame. Layout: isa, flags (i32), reserved, invoke, descriptor
 * {reserved, size, copy helper, dispose helper}. */
#define BLOCK_REFCOUNT_MASK 0xfffeu
#define BLOCK_NEEDS_FREE (1u << 24)
#define BLOCK_HAS_COPY_DISPOSE (1u << 25)
#define BLOCK_IS_GLOBAL (1u << 28)

/* Heap copies are reference counted in their flags (2 per reference, as in
 * libclosure): copying one again only counts it, releasing the last reference
 * runs the dispose helper (which releases what the block captured). */
uint64_t block_copy(Ctx *c, uint64_t block)
{
    if (!block)
        return 0;
    uint32_t *fl = G(block + 8);
    uint32_t flags = __atomic_load_n(fl, __ATOMIC_ACQUIRE);
    if (flags & BLOCK_IS_GLOBAL)
        return block;
    if (flags & BLOCK_NEEDS_FREE) {
        __atomic_add_fetch(fl, 2, __ATOMIC_SEQ_CST);
        return block;
    }
    uint64_t desc = rt_ld64(G(block + 24));
    uint64_t size = rt_ld64(G(desc + 8));
    if (size < 32 || size > 4096)
        rt_fatal("block_copy: odd block size %llu", (unsigned long long)size);
    uint32_t heap = gmalloc(size);
    memcpy(G(heap), G(block), size);
    rt_st32(G(heap + 8), (flags & ~BLOCK_REFCOUNT_MASK) | BLOCK_NEEDS_FREE | 2);
    if (flags & BLOCK_HAS_COPY_DISPOSE) {
        uint64_t copy = rt_ld64(G(desc + 16));
        guest_call(c, copy, 2, (uint64_t)heap, block);
    }
    return heap;
}

void block_release(Ctx *c, uint64_t block)
{
    if (!block)
        return;
    uint32_t *fl = G(block + 8);
    uint32_t flags = __atomic_load_n(fl, __ATOMIC_ACQUIRE);
    if (!(flags & BLOCK_NEEDS_FREE))
        return;                               /* global or stack block */
    if ((__atomic_sub_fetch(fl, 2, __ATOMIC_SEQ_CST) & BLOCK_REFCOUNT_MASK) != 0)
        return;
    if (flags & BLOCK_HAS_COPY_DISPOSE) {
        uint64_t desc = rt_ld64(G(block + 24));
        uint64_t dispose = rt_ld64(G(desc + 24));
        if (dispose)
            guest_call(c, dispose, 1, block);
    }
    gfree((uint32_t)block);
}

/* ---- objects ---------------------------------------------------------------------- */

static Class *host_ancestor(Class *k)
{
    while (k && k->guest)
        k = k->super;
    return k;
}

/* MINA_NEWSTATS: objects made per second, by class, and those alive */
static Class *ns_ks[128];
static uint32_t ns_n[128], ns_nk;
static int32_t ns_live[128];
/* and, in Vita3K-icount.app, the guest instructions of objc_new_object and of a dealloc (all of
 * it: the guest's -dealloc too), by class */
static int ns_on = -1, ns_ic;
static uint64_t ns_newi[128], ns_deli[128], ns_hosti[128];
static uint32_t ns_newn[128], ns_deln[128];
static void ns_cost(Class *k, int dealloc, uint64_t i)
{
    for (uint32_t j = 0; j < ns_nk; j++)
        if (ns_ks[j] == k) {
            if (dealloc == 2)
                __atomic_add_fetch(&ns_hosti[j], i, __ATOMIC_RELAXED);
            else if (dealloc) {
                __atomic_add_fetch(&ns_deli[j], i, __ATOMIC_RELAXED);
                __atomic_add_fetch(&ns_deln[j], 1, __ATOMIC_RELAXED);
            } else {
                __atomic_add_fetch(&ns_newi[j], i, __ATOMIC_RELAXED);
                __atomic_add_fetch(&ns_newn[j], 1, __ATOMIC_RELAXED);
            }
            return;
        }
}
static void live_stats(Class *k, int d)
{
    for (uint32_t i = 0; i < ns_nk; i++)
        if (ns_ks[i] == k) {
            __atomic_add_fetch(&ns_live[i], d, __ATOMIC_RELAXED);
            return;
        }
}
static void new_stats(Class *k)
{
    Class **ks = ns_ks;
    uint32_t *n = ns_n;
    static time_t t0;
    if (ns_on < 0) {
        ns_on = getenv("MINA_NEWSTATS") != NULL;
        ns_ic = ns_on && v3k_icount_on();
    }
    if (!ns_on)
        return;
    uint32_t i = 0;
    while (i < ns_nk && ks[i] != k)
        i++;
    if (i == ns_nk && ns_nk < 128)
        ks[ns_nk++] = k;
    if (i < 128) {
        n[i]++;
        __atomic_add_fetch(&ns_live[i], 1, __ATOMIC_RELAXED);
    }
    const uint32_t nk = ns_nk;
    time_t t = time(NULL);
    if (!t0)
        t0 = t;
    if (t - t0 >= 4) {
        for (uint32_t j = 0; j < nk; j++)
            if (n[j])
                rt_log("[new] %s: %u per s (host %u bytes), %d alive; instructions: new %.0f, dealloc %.0f (its host "
                       "state's %.0f) (%u)\n",
                       ks[j]->name, n[j] / (uint32_t)(t - t0), ks[j]->host_size, ns_live[j],
                       ns_newn[j] ? (double)ns_newi[j] / ns_newn[j] : 0.0, ns_deln[j] ? (double)ns_deli[j] / ns_deln[j] : 0.0,
                       ns_deln[j] ? (double)ns_hosti[j] / ns_deln[j] : 0.0, ns_deln[j]);
        memset(ns_n, 0, sizeof ns_n);
        memset(ns_newi, 0, sizeof ns_newi);
        memset(ns_newn, 0, sizeof ns_newn);
        memset(ns_deli, 0, sizeof ns_deli);
        memset(ns_hosti, 0, sizeof ns_hosti);
        memset(ns_deln, 0, sizeof ns_deln);
        t0 = t;
    }
}

/* Objects of host classes are made again from their class's pool: the game
 * makes and frees descriptors by the hundred per frame (a depth-stencil
 * descriptor per draw). A pooled object keeps its guest block, its Obj, its
 * host state and its entry in the object table; it is untagged and its count
 * is far below zero (a stray release of a stale pointer never frees it). */
#define POOL_MAX 256
#define POOL_DEAD (-0x40000000)
/* The renderer and the game thread keep up to TPOOL_MAX freed objects of a class in a pool of
 * their own (Class.tpool[rt_tslot()], only that thread touches it: no lock), taken first when
 * they make one; past it, or for any other thread, the class's pool under pool_lock as before.
 * MINA_LK_AB bit 16 (cpu.c's g_lk_old): the shared pool only */
#define TPOOL_MAX 64
extern int g_lk_old;
static pthread_mutex_t pool_lock = PTHREAD_MUTEX_INITIALIZER;

/* MINA_VERIFY_POOL=1: an object made again from a pool compared, at each, with one made new: its
 * Obj's fields, its guest bytes (isa, Obj pointer, tag), its entry in the object table, its host
 * state (zero, all of it a new one's memset zeroes), byte by byte */
int g_verify_pool;
static void pool_verify(Class *k, Obj *o, uint32_t a)
{
    static uint32_t n, bad;
    int ok = o->cls == k && o->addr == a && o->refs == 1 && !o->traced && !o->weak && !o->held && !o->nrel &&
             !o->next && rt_ld64(G(a)) == k->obj && rt_ld32(G(a + 16)) == obj_tag(a, o);
    uint64_t p;
    memcpy(&p, G(a + 8), 8);
    ok &= p == (uint64_t)(uintptr_t)o;
    for (int i = 0; i < 12; i++)
        ok &= o->rel[i] == 0;
    uint32_t hs = 0, hz = 0;
    for (Class *c = k; c; c = c->super)
        if (!c->guest && c->host_size > hs) {
            hs = c->host_size;
            hz = c->host_zero;
        }
    const uint32_t z = hz && hz < hs ? hz : hs;
    for (uint32_t i = 0; i < z; i++)
        ok &= ((const uint8_t *)o->host)[i] == 0;
    pthread_mutex_lock(&objc_lock);
    ok &= map_get(&objects, a) == o;
    pthread_mutex_unlock(&objc_lock);
    if (!ok && bad++ < 10)
        rt_log("[verify] pool: a %s made again at %#x differs from a new one\n", k->name, a);
    if ((++n & 0xfff) == 0)
        rt_log("[verify] pool: %u objects made again checked, %u differ\n", n, bad);
}
static uint32_t objc_new_object_(Class *k);
uint32_t objc_new_object(Class *k)
{
    if (__builtin_expect(ns_ic, 0)) {
        const uint64_t i0 = v3k_icount();
        const uint32_t a = objc_new_object_(k);
        ns_cost(k, 0, v3k_icount() - i0);
        return a;
    }
    if (g_lk_ab) {                          /* (MINA_LK_AB: its instructions) */
        const uint64_t i0 = v3k_icount();
        const uint32_t a = objc_new_object_(k);
        lk_meas(5, i0);
        return a;
    }
    return objc_new_object_(k);
}
static uint32_t objc_new_object_(Class *k)
{
    new_stats(k);
    uint32_t size = k->instance_size < 16 ? 16 : k->instance_size;
    int tagged = !k->guest && size <= 16;
    if (tagged)
        size = 24;
    Obj *o = NULL;
    const int ts = tagged && !(g_lk_old & 16) ? rt_tslot() : -1;
    if (ts >= 0 && k->tpool[ts]) {          /* this thread's own: no lock */
        o = k->tpool[ts];
        k->tpool[ts] = o->next;
        k->tpooled[ts]--;
    } else if (tagged && k->pool) {
        LK_CNT(1);
        pthread_mutex_lock(&pool_lock);
        o = k->pool;
        if (o) {
            k->pool = o->next;
            k->pooled--;
        }
        pthread_mutex_unlock(&pool_lock);
    }
    if (o) {
        uint32_t a = o->addr;
        rt_st64(G(a), k->obj);
        o->refs = 1;
        o->traced = 0;
        o->weak = 0;
        o->held = 0;
        o->nrel = 0;
        memset(o->rel, 0, sizeof o->rel);
        o->next = NULL;
        if (o->host) {
            uint32_t hs = 0, hz = 0;
            for (Class *c = k; c; c = c->super)
                if (!c->guest && c->host_size > hs) {
                    hs = c->host_size;
                    hz = c->host_zero;
                }
            memset(o->host, 0, hz && hz < hs ? hz : hs);
        }
        uint64_t p = (uint64_t)(uintptr_t)o;
        memcpy(G(a + 8), &p, 8);
        rt_st32(G(a + 16), obj_tag(a, o));
        if (__builtin_expect(g_verify_pool, 0))
            pool_verify(k, o, a);
        return a;
    }
    uint32_t a = gcalloc(1, size);
    rt_st64(G(a), k->obj);
    o = calloc(1, sizeof *o);
    o->addr = a;
    o->cls = k;
    o->refs = 1;
    {   /* MINA_TRACE_CLASS=name[,name...]: retains, releases and deallocs of that class's objects */
        static const char *tc = (const char *)1;
        if (tc == (const char *)1)
            tc = getenv("MINA_TRACE_CLASS");
        if (tc && strstr(tc, k->name)) {     /* a list: names separated by commas */
            o->traced = 1;
            objc_trace_ref(o, "new");
        }
    }
    /* host state: the biggest host_size along the chain (subclasses extend it) */
    uint32_t hs = 0, hz = 0;
    for (Class *c = k; c; c = c->super)
        if (!c->guest && c->host_size > hs) {
            hs = c->host_size;
            hz = c->host_zero;
        }
    if (hs) {
        o->host = malloc(hs);
        memset(o->host, 0, hz && hz < hs ? hz : hs);
    }
    /* the table's entry and a tagged object's range in one hold of objc_lock (two before: both
     * are only written under it, back to back; objc_obj_tagged reads the range without it, as
     * before). MINA_LK_AB bit 64: two holds */
    LK_CNT(4);
    pthread_mutex_lock(&objc_lock);
    map_put(&objects, a, o);
    if (tagged && (g_lk_old & 64)) {
        pthread_mutex_unlock(&objc_lock);
        LK_CNT(4);
        pthread_mutex_lock(&objc_lock);
    }
    if (tagged) {
        if (a < g_obj_lo)
            g_obj_lo = a;
        if (a > g_obj_hi)
            g_obj_hi = a;
    }
    pthread_mutex_unlock(&objc_lock);
    if (tagged) {
        uint64_t p = (uint64_t)(uintptr_t)o;
        memcpy(G(a + 8), &p, 8);
        rt_st32(G(a + 16), obj_tag(a, o));
    }
    return a;
}

Obj *objc_obj(uint64_t a)
{
    if (!a)
        return NULL;
    Obj *t = obj_tagged(a);
    if (t)
        return t;
    pthread_mutex_lock(&objc_lock);
    Obj *o = map_get(&objects, (uint32_t)a);
    pthread_mutex_unlock(&objc_lock);
    {   /* MINA_OBJSTATS: untagged lookups, by class */
        static int on = -1;
        if (on < 0)
            on = getenv("MINA_OBJSTATS") != NULL;
        if (on) {
            /* and by caller: the 8 commonest */
            static uintptr_t ra[8];
            static uint32_t ran[8];
            const uintptr_t r = (uintptr_t)__builtin_return_address(0);
            int j = 0;
            while (j < 8 && ra[j] && ra[j] != r)
                j++;
            if (j < 8) {
                ra[j] = r;
                ran[j]++;
            }
            static const char *names[64];
            static uint32_t n[64], nn, total;
            const char *nm = o ? o->cls->name : "(none)";
            uint32_t i = 0;
            while (i < nn && names[i] != nm)
                i++;
            if (i == nn && nn < 64)
                names[nn++] = nm;
            if (i < 64)
                n[i]++;
            if ((++total & 0xffff) == 0)
                for (uint32_t j = 0; j < nn; j++)
                    rt_log("[untagged] %s: %u\n", names[j], n[j]);
            if ((total & 0xffff) == 0)
                for (int k = 0; k < 8 && ra[k]; k++)
                    rt_log("[untagged] from %p: %u\n", (void *)ra[k], ran[k]);
        }
    }
    return o;
}

void *objc_host_slow(uint64_t a)
{
    Obj *o = objc_obj(a);
    return o ? o->host : NULL;
}

static uint32_t frame_no;
void objc_trace_ref(Obj *o, const char *op)
{
    char bt[512];
    guest_backtrace(bt, sizeof bt, 4);
    const char *in = "";
#if defined(MINA_PROFILE)
    Ctx *tc = thread_ctx();                  /* the guest function asking (profile builds know it) */
    if (tc && tc->cur_fn < g_guest_func_count)
        in = g_guest_func_names[tc->cur_fn];
#endif
    rt_log("[ref] %s %#x %s -> %d (frame %u, held %d) in %s: %s\n", op, o->addr, o->cls->name, o->refs, frame_no,
           o->held, in, bt);
}

/* MINA_REFSITES=<class>: retains and releases of that class's objects by the
 * host code doing them (a site releasing more than it retains stands out).
 * MINA_REFSITES=*: of every class, on the render thread (the one DrawCall runs on:
 * objc_refsites_thread), with the presented frames so far (a per-frame figure) */
static const char *refsites_cls = (const char *)1;
#define REFSITES 256
static struct { uintptr_t ra; int plus, minus; } refsites[REFSITES];
static Class *refsites_k;
static int refsites_all;
static pthread_t refsites_thread;
static int refsites_have_thread;
void objc_refsites_thread(void)
{
    refsites_thread = pthread_self();
    __atomic_store_n(&refsites_have_thread, 1, __ATOMIC_RELEASE);
}
static void refsite(Obj *o, uintptr_t ra, int plus)
{
    if (refsites_all) {
        if (!__atomic_load_n(&refsites_have_thread, __ATOMIC_ACQUIRE) || !pthread_equal(pthread_self(), refsites_thread))
            return;
    } else if (o->cls != refsites_k)
        return;
    for (int i = 0; i < REFSITES; i++)
        if (refsites[i].ra == ra || !refsites[i].ra) {
            refsites[i].ra = ra;
            if (plus)
                refsites[i].plus++;
            else
                refsites[i].minus++;
            return;
        }
}
void objc_refsites_report(void)
{
    if (refsites_cls == (const char *)1) {    /* (looked up here: once a second, on the presenting thread) */
        refsites_cls = getenv("MINA_REFSITES");
        if (refsites_cls && !strcmp(refsites_cls, "*")) {
            refsites_all = 1;
            refsites_k = (Class *)1;         /* (refsite is called while refsites_k is set) */
        } else if (refsites_cls)
            refsites_k = objc_class_named(refsites_cls);
        if (refsites_k)
            __atomic_or_fetch(&g_ref_slow, 2, __ATOMIC_RELAXED);
    }
    if (!refsites_k)
        return;
    extern int g_present_frames;
    for (int i = 0; i < REFSITES && refsites[i].ra; i++)
        rt_log("[refsites] %s at %p: +%d -%d (frame %d)\n", refsites_cls, (void *)refsites[i].ra, refsites[i].plus,
               refsites[i].minus, g_present_frames);
}
/* ---- the reference count's own cost (retain and release, ~1500 a frame) ----
 * The count's atomics: as the Objective-C runtime the game was written for keeps it (objc4's
 * rootRetain: a plain exclusive add; rootRelease: a release store, an acquire fence before
 * dealloc), the usual pattern: a retain is a relaxed add (whoever retains holds a reference
 * already: nothing to order), a release a release subtract, and the one that reaches 0 takes an
 * acquire fence before freeing (every write made to the object by any thread before its release
 * is seen by the dealloc). Nothing else orders other data by the count: the decisions made on its
 * value (frame_end's hold, the weak table's refs > 0 under weak_lock) read one location, whose
 * order of changes is the same for every memory order; the hold flag frame_end writes before its
 * release reaches whoever frees after it through that release.
 * The rel[] ring (each object's last 12 retains and releases by host code, for the report of an
 * object used after it was freed, objc_freed_releases) only with MINA_REFHIST=1.
 * MINA_REF_AB=1: by turns of 32 presented frames, odd turns as before (seq_cst both ways, the
 * ring always); g_ref_slow: bit 1 the ring, 2 refsites, 4 the a/b */
int g_ref_slow;
static int ref_old_turn(void)
{
    extern int g_present_frames;
    return (g_ref_slow & 4) && ((g_present_frames >> 5) & 1);
}
/* the debug parts of a retain (plus 1) or release (0); 1: this one runs as before (MINA_REF_AB) */
static __attribute__((noinline)) int ref_slow(Obj *o, uintptr_t ra, int plus)
{
    const int old = ref_old_turn();
    if ((g_ref_slow & 1) || old)
        o->rel[o->nrel++ % 12] = plus ? ra | 1 : ra & ~(uintptr_t)1;
    if (refsites_k)
        refsite(o, ra, plus);
    return old;
}
static inline __attribute__((always_inline)) uint64_t retain_body(uint64_t a)
{
    Obj *o = obj_tagged(a);              /* (a host object: the common case, inline) */
    if (!o)
        o = objc_obj(a);
    if (o) {
        if (__builtin_expect(g_ref_slow != 0, 0) && ref_slow(o, (uintptr_t)__builtin_return_address(0), 1))
            __atomic_add_fetch(&o->refs, 1, __ATOMIC_SEQ_CST);
        else
            __atomic_add_fetch(&o->refs, 1, __ATOMIC_RELAXED);
        if (o->traced)
            objc_trace_ref(o, "retain");
    }
    return a;
}
uint64_t objc_retain_obj(uint64_t a) { return retain_body(a); }
/* the same, a symbol of its own: what an a/b's turn retains, told apart in the profile */
uint64_t objc_retain_obj_ab(uint64_t a)
{
    const uint64_t r = retain_body(a);
    __asm__ volatile("" ::: "memory");
    return r;
}

/* ---- weak references -------------------------------------------------------------
 * As the Objective-C runtime keeps them: a weak variable reads nil once its
 * object's last reference is gone (the game keeps some textures that way).
 * The variables (guest addresses) are kept with their objects; only objects
 * with any are looked up when they die. */
static pthread_mutex_t weak_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { uint32_t obj, loc; } *weak_refs;
static uint32_t nweak, weak_cap;

static void weak_forget_loc(uint32_t loc)            /* weak_lock held */
{
    for (uint32_t i = 0; i < nweak; i++)
        if (weak_refs[i].loc == loc) {
            Obj *o = objc_obj(weak_refs[i].obj);
            if (o)
                o->weak--;
            weak_refs[i] = weak_refs[--nweak];
            return;
        }
}
static void weak_clear(Obj *o)                        /* its last reference is gone */
{
    pthread_mutex_lock(&weak_lock);
    for (uint32_t i = 0; i < nweak;) {
        if (weak_refs[i].obj == o->addr) {
            if ((uint32_t)rt_ld64(G(weak_refs[i].loc)) == o->addr)
                rt_st64(G(weak_refs[i].loc), 0);
            weak_refs[i] = weak_refs[--nweak];
        } else {
            i++;
        }
    }
    o->weak = 0;
    pthread_mutex_unlock(&weak_lock);
}

/* ---- GPU lifetimes ------------------------------------------------------------------
 * Metal's command buffers keep what their commands use until the GPU is done
 * with them, after the game has let go: the game's renderer relies on that
 * (its GC thread frees textures when a command buffer completes, which here
 * is at once, while draws queued for the render thread can still use them).
 * A GPU resource's last release keeps it a few more frames instead. */
#define GPU_FRAMES 3
static pthread_mutex_t held_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { Obj *o; uint32_t frame; } *held;
static uint32_t nheld, held_cap;

static int gpu_hold(Obj *o)                           /* refs is 0: held, or freed now */
{
    if (o->held == 2) {                               /* objc_frame_end lets go of it */
        o->held = 0;
        return 0;
    }
    pthread_mutex_lock(&held_lock);
    if (nheld == held_cap) {
        held_cap = held_cap ? held_cap * 2 : 256;
        held = realloc(held, held_cap * sizeof *held);
    }
    held[nheld].o = o;
    held[nheld++].frame = frame_no;
    o->held = 1;
    __atomic_add_fetch(&o->refs, 1, __ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&held_lock);
    return 1;
}
void objc_frame_end(void)
{
    static Obj **go;
    static uint32_t go_cap;
    uint32_t n = 0;
    pthread_mutex_lock(&held_lock);
    const uint32_t now = ++frame_no;
    if (go_cap < nheld) {
        go_cap = nheld;
        go = realloc(go, go_cap * sizeof *go);
    }
    uint32_t keep = 0;
    for (uint32_t i = 0; i < nheld; i++) {
        if (now - held[i].frame >= GPU_FRAMES)
            go[n++] = held[i].o;
        else
            held[keep++] = held[i];
    }
    nheld = keep;
    pthread_mutex_unlock(&held_lock);
    for (uint32_t i = 0; i < n; i++) {
        /* retained again meanwhile: only this reference goes; else it is freed */
        go[i]->held = __atomic_load_n(&go[i]->refs, __ATOMIC_SEQ_CST) > 1 ? 0 : 2;
        objc_release_obj(go[i]->addr);
    }
}

/* MINA_NO_DEALLOC_GUARD=1: the registers as -dealloc leaves them (the bug's own test) */
int g_no_dealloc_guard = -1;
/* objc_send(c, a, "dealloc", 0) with the selector looked up once (the table only grows: a
 * selector's address never changes). MINA_LK_AB bit 0x1000: objc_send, as before */
static void send_dealloc(Ctx *c, uint64_t a)
{
    if (__builtin_expect((g_lk_old & 0x1000) != 0, 0)) {
        objc_send(c, a, "dealloc", 0);
        return;
    }
    static uint32_t sel;
    if (!sel)
        sel = objc_sel("dealloc");
    c->x[0] = a;
    c->x[1] = sel;
    const uint64_t sp = c->sp;
    c->sp = (sp - 256) & ~15ull;
    imp_objc_msgSend(c);
    c->sp = sp;
}
static void destroy(Ctx *c, uint64_t a)
{
    /* -dealloc may be a guest method (which ends in [super dealloc]); it runs on this thread's
     * context, so a native that lets go of an object's last reference (a flush in a draw, a
     * binding replaced) would find its own receiver and arguments (SELF, MARG) overwritten: the
     * registers kept around it (a guest caller of release takes x0-x18 and x30 as clobbered, and
     * the rest the dealloc keeps) */
    if (__builtin_expect(g_no_dealloc_guard != 0, 0)) {
        if (g_no_dealloc_guard < 0)
            g_no_dealloc_guard = getenv("MINA_NO_DEALLOC_GUARD") != NULL;
        if (g_no_dealloc_guard) {
            send_dealloc(c, a);
            return;
        }
    }
    if (__builtin_expect(ns_ic, 0)) {
        Obj *o = objc_obj(a);
        Class *k = o ? o->cls : NULL;
        const uint64_t i0 = v3k_icount();
        uint64_t x[31];
        memcpy(x, c->x, sizeof x);
        send_dealloc(c, a);
        memcpy(c->x, x, sizeof x);
        if (k)
            ns_cost(k, 1, v3k_icount() - i0);
        return;
    }
    uint64_t x[31];
    memcpy(x, c->x, sizeof x);
    send_dealloc(c, a);
    memcpy(c->x, x, sizeof x);
}

/* debug: called with an object whose references reached 0 (MINA_VERIFY_BORROW) */
void (*g_objc_zero_hook)(uint64_t);
static inline __attribute__((always_inline)) void release_body(uint64_t a)
{
    Obj *o = a ? obj_tagged(a) : NULL;
    if (!o)
        o = objc_obj(a);
    if (!o)
        return;
    int zero;
    if (o->traced)
        objc_trace_ref(o, "release");
    if (__builtin_expect(g_ref_slow != 0, 0) && ref_slow(o, (uintptr_t)__builtin_return_address(0), 0))
        zero = __atomic_sub_fetch(&o->refs, 1, __ATOMIC_SEQ_CST) == 0;
    else if ((zero = __atomic_sub_fetch(&o->refs, 1, __ATOMIC_RELEASE) == 0))
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (zero) {
        if (__builtin_expect(g_objc_zero_hook != NULL, 0))
            g_objc_zero_hook(a);
        if (o->cls->gpu_lifetime && gpu_hold(o))
            return;
        if (o->weak)
            weak_clear(o);
        destroy(thread_ctx(), a);
    }
}
void objc_release_obj(uint64_t a) { release_body(a); }
void objc_release_obj_ab(uint64_t a)
{
    release_body(a);
    __asm__ volatile("" ::: "memory");
}

/* NSObject -dealloc: host destructors along the chain, then the memory. */
/* the last objects freed, for a report of one used after (objc_freed_info) */
#define FREED_LOG 4096
static struct { uint32_t addr, frame; const char *cls; uintptr_t rel[12]; } freed_log[FREED_LOG];
static uint32_t freed_n;
/* the host code of a freed object's last releases (newest first), 0 when unknown */
void objc_freed_releases(uint64_t a, uintptr_t out[12])
{
    memset(out, 0, 12 * sizeof out[0]);
    for (uint32_t k = 0; k < FREED_LOG && k < freed_n; k++) {
        const uint32_t i = (freed_n - 1 - k) % FREED_LOG;
        if (freed_log[i].addr == (uint32_t)a) {
            memcpy(out, freed_log[i].rel, 12 * sizeof out[0]);
            return;
        }
    }
}
const char *objc_freed_info(uint64_t a, uint32_t *frames_ago)
{
    for (uint32_t k = 0; k < FREED_LOG && k < freed_n; k++) {
        const uint32_t i = (freed_n - 1 - k) % FREED_LOG;
        if (freed_log[i].addr == (uint32_t)a) {
            *frames_ago = frame_no - freed_log[i].frame;
            return freed_log[i].cls;
        }
    }
    return NULL;
}
static void m_dealloc_(Ctx *c);
static void m_dealloc(Ctx *c)
{
    if (g_lk_ab) {                          /* (MINA_LK_AB: its instructions) */
        const uint64_t i0 = v3k_icount();
        m_dealloc_(c);
        lk_meas(6, i0);
        return;
    }
    m_dealloc_(c);
}
static void m_dealloc_(Ctx *c)
{
    uint64_t a = SELF;
    Obj *o = objc_obj(a);
    if (!o)
        return;
    {
        const uint32_t i = __atomic_fetch_add(&freed_n, 1, __ATOMIC_RELAXED) % FREED_LOG;
        freed_log[i].addr = (uint32_t)a;
        freed_log[i].frame = frame_no;
        freed_log[i].cls = o->cls->name;
        if (o->nrel || (g_lk_old & 0x1000))      /* (none kept, without MINA_REFHIST: all zero) */
            for (uint32_t k = 0; k < 12; k++)       /* the newest first */
                freed_log[i].rel[k] = k < o->nrel ? o->rel[(o->nrel - 1 - k) % 12] : 0;
        else
            memset(freed_log[i].rel, 0, sizeof freed_log[i].rel);
    }
    if (o->traced)
        objc_trace_ref(o, "dealloc");
    live_stats(o->cls, -1);
    const uint64_t hi0 = ns_ic ? v3k_icount() : 0;
    for (Class *k = o->cls; k; k = k->super)
        if (!k->guest && k->dealloc && o->host)
            k->dealloc(o->host);
    if (__builtin_expect(ns_ic, 0))
        ns_cost(o->cls, 2, v3k_icount() - hi0);
    const int tagged = rt_ld32(G(a + 16)) == obj_tag((uint32_t)a, o);
    if (tagged)
        rt_st32(G(a + 16), 0);                  /* untagged before the memory is reused */
    static int no_pool = -1;                   /* MINA_NO_POOL: freed objects are never reused */
    if (no_pool < 0)
        no_pool = getenv("MINA_NO_POOL") != NULL;
    int poolable = 0;
    for (Class *k = o->cls; k && !poolable && !no_pool; k = k->super)
        poolable = k->poolable;
    if (poolable == 2 && (g_lk_old & 0x2000))      /* (MINA_LK_AB bit 0x2000: these freed, as before) */
        poolable = 0;
    const int ts = tagged && poolable && !o->cls->guest && !(g_lk_old & 16) ? rt_tslot() : -1;
    if (ts >= 0 && o->cls->tpooled[ts] < TPOOL_MAX) {
        o->refs = POOL_DEAD;
        o->next = o->cls->tpool[ts];
        o->cls->tpool[ts] = o;
        o->cls->tpooled[ts]++;
        return;
    }
    if (tagged && poolable && o->cls->pooled < POOL_MAX && !o->cls->guest) {
        o->refs = POOL_DEAD;
        LK_CNT(1);
        pthread_mutex_lock(&pool_lock);
        o->next = o->cls->pool;
        o->cls->pool = o;
        o->cls->pooled++;
        pthread_mutex_unlock(&pool_lock);
        return;
    }
    pthread_mutex_lock(&objc_lock);
    map_del(&objects, (uint32_t)a);
    pthread_mutex_unlock(&objc_lock);
    free(o->host);
    free(o);
    gfree((uint32_t)a);
}

/* ---- autorelease pools (per thread) --------------------------------------------- */

#if defined(__vita__)
#define pool (host_tls()->pool)
#define pool_n (host_tls()->pool_n)
#define pool_cap (host_tls()->pool_cap)
#else
static __thread uint64_t *pool;
static __thread uint32_t pool_n, pool_cap;
#endif

uint64_t objc_autorelease_obj(uint64_t a)
{
    if (!a)
        return 0;
    Obj *to = objc_obj(a);
    if (to && to->traced)
        objc_trace_ref(to, "autorelease");
    if (pool_n == pool_cap) {
        pool_cap = pool_cap ? pool_cap * 2 : 256;
        pool = realloc(pool, pool_cap * sizeof *pool);
        if (pool_cap >= 4096) {
            Ctx *thread_ctx(void);
            Ctx *tc = thread_ctx();
            rt_log("[objc] guest thread %u: %u objects waiting in its autorelease pool (last %s)\n",
                   tc ? tc->thread_id : 0, pool_n, to && to->cls ? to->cls->name : "?");
        }
    }
    pool[pool_n++] = a;
    return a;
}

static void imp_pool_push(Ctx *c) { RET((uint64_t)pool_n + 1); }
static void imp_pool_pop(Ctx *c)
{
    uint32_t mark = (uint32_t)A0 - 1;
    while (pool_n > mark) {
        uint64_t a = pool[--pool_n];
        objc_release_obj(a);
    }
}

/* ---- objc_* imports ------------------------------------------------------------------ */

static uint64_t alloc_for(uint64_t clsobj)
{
    Class *k = map_get(&class_by_obj, (uint32_t)clsobj);
    if (!k)
        rt_fatal("objc_alloc: unknown class object %#llx", (unsigned long long)clsobj);
    return objc_new_object(k);
}

static void imp_objc_alloc(Ctx *c) { RET(alloc_for(A0)); }
static void imp_objc_alloc_init(Ctx *c)
{
    uint64_t o = alloc_for(A0);
    RET(objc_send(c, o, "init", 0));
}
static void imp_objc_retain(Ctx *c) { RET(objc_retain_obj(A0)); }
static void imp_objc_release(Ctx *c) { objc_release_obj(A0); }
static void imp_objc_autorelease(Ctx *c) { RET(objc_autorelease_obj(A0)); }
static void imp_objc_retainAutorelease(Ctx *c) { RET(objc_autorelease_obj(objc_retain_obj(A0))); }
static void imp_objc_retainAutoreleasedReturnValue(Ctx *c) { RET(objc_retain_obj(A0)); }
static void imp_objc_unsafeClaim(Ctx *c) { (void)c; }
static void imp_objc_storeStrong(Ctx *c)
{
    uint64_t loc = A0, obj = A1;
    objc_retain_obj(obj);
    uint64_t old = rt_ld64(G(loc));
    rt_st64(G(loc), obj);
    objc_release_obj(old);
}
static void imp_objc_storeWeak(Ctx *c)
{
    const uint32_t loc = (uint32_t)A0;
    uint64_t obj = A1;
    pthread_mutex_lock(&weak_lock);
    weak_forget_loc(loc);
    Obj *o = obj ? objc_obj(obj) : NULL;
    if (o && o->refs > 0) {
        if (nweak == weak_cap) {
            weak_cap = weak_cap ? weak_cap * 2 : 64;
            weak_refs = realloc(weak_refs, weak_cap * sizeof *weak_refs);
        }
        weak_refs[nweak].obj = o->addr;
        weak_refs[nweak++].loc = loc;
        o->weak++;
    } else if (obj && !objc_class_of(obj)) {
        obj = 0;                                      /* a dead object: nil */
    }
    rt_st64(G(loc), obj);
    pthread_mutex_unlock(&weak_lock);
    RET(obj);
}
static void imp_objc_loadWeakRetained(Ctx *c)
{
    pthread_mutex_lock(&weak_lock);
    uint64_t obj = rt_ld64(G(A0));
    Obj *o = obj ? objc_obj(obj) : NULL;
    if (o && o->refs > 0)
        objc_retain_obj(obj);
    else if (obj && o)
        obj = 0;                                      /* deallocating */
    else if (obj && !objc_class_of(obj))
        obj = 0;
    pthread_mutex_unlock(&weak_lock);
    RET(obj);
}
static void imp_objc_destroyWeak(Ctx *c)
{
    pthread_mutex_lock(&weak_lock);
    weak_forget_loc((uint32_t)A0);
    rt_st64(G(A0), 0);
    pthread_mutex_unlock(&weak_lock);
}
static void imp_objc_opt_class(Ctx *c)
{
    if (!A0) { RET(0); return; }
    if (objc_is_class_object(A0)) return;
    RET(rt_ld64(G(A0)));
}
static int is_kind(uint64_t obj, uint64_t clsobj)
{
    Class *want = map_get(&class_by_obj, (uint32_t)clsobj);
    for (Class *k = objc_class_of(obj); k; k = k->super)
        if (k == want)
            return 1;
    return 0;
}
static void imp_objc_opt_isKindOfClass(Ctx *c) { RET(A0 ? is_kind(A0, A1) : 0); }
static void imp_objc_opt_respondsToSelector(Ctx *c)
{
    if (!A0) { RET(0); return; }
    Class *k;
    int meta;
    resolve_receiver(A0, &k, &meta);
    Imp imp;
    RET(k && cached_lookup(k, meta, (uint32_t)A1, &imp));
}
static pthread_mutex_t sync_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static void imp_objc_sync_enter(Ctx *c) { pthread_mutex_lock(&sync_lock); RET(0); }
static void imp_objc_sync_exit(Ctx *c) { pthread_mutex_unlock(&sync_lock); RET(0); }
static void imp_objc_fatal(Ctx *c)
{
    rt_fatal("objc runtime function %s is not supported", g_import_names[c->cur_import]);
}

/* ---- NSObject ------------------------------------------------------------------------ */

static void m_alloc(Ctx *c) { RET(alloc_for(SELF)); }
static void m_new(Ctx *c)
{
    uint64_t o = alloc_for(SELF);
    RET(objc_send(c, o, "init", 0));
}
static void m_self(Ctx *c) { (void)c; }
static void m_retain(Ctx *c) { RET(objc_retain_obj(SELF)); }
static void m_release(Ctx *c) { objc_release_obj(SELF); }
static void m_autorelease(Ctx *c) { RET(objc_autorelease_obj(SELF)); }
static void m_class(Ctx *c)
{
    if (!objc_is_class_object(SELF))
        RET(rt_ld64(G(SELF)));
}
static void m_isKindOfClass(Ctx *c) { RET(is_kind(SELF, MARG(0))); }
static void m_respondsToSelector(Ctx *c)
{
    Class *k;
    int meta;
    resolve_receiver(SELF, &k, &meta);
    Imp imp;
    RET(k && cached_lookup(k, meta, (uint32_t)MARG(0), &imp));
}
static void m_hash(Ctx *c) { (void)c; }
static void m_isEqual(Ctx *c) { RET(SELF == MARG(0)); }
static void m_performSelector(Ctx *c)
{
    uint64_t self = SELF, sel = MARG(0);
    c->x[0] = self;
    c->x[1] = sel;
    imp_objc_msgSend(c);
}
static void m_zero(Ctx *c) { RET(0); }

static const Method nsobject_i[] = {
    { "init", m_self }, { "self", m_self }, { "retain", m_retain }, { "release", m_release },
    { "autorelease", m_autorelease }, { "dealloc", m_dealloc }, { "class", m_class },
    { "isKindOfClass:", m_isKindOfClass }, { "respondsToSelector:", m_respondsToSelector },
    { "hash", m_hash }, { "isEqual:", m_isEqual }, { "performSelector:", m_performSelector },
    { "copy", m_retain }, { "conformsToProtocol:", m_zero },
    { NULL, NULL },
};
static const Method nsobject_c[] = {
    { "alloc", m_alloc }, { "allocWithZone:", m_alloc }, { "new", m_new },
    { NULL, NULL },
};
Class cls_NSObject = { "NSObject", NULL, nsobject_i, nsobject_c, 0, NULL };

const ImportImpl g_impl_objc[] = {
    { "_objc_msgSend", imp_objc_msgSend, 0, NULL },
    { "_objc_msgSendSuper2", imp_objc_msgSendSuper2, 0, NULL },
    { "_objc_alloc", imp_objc_alloc, 0, NULL },
    { "_objc_alloc_init", imp_objc_alloc_init, 0, NULL },
    { "_objc_retain", imp_objc_retain, 0, NULL },
    { "_objc_release", imp_objc_release, 0, NULL },
    { "_objc_autorelease", imp_objc_autorelease, 0, NULL },
    { "_objc_autoreleaseReturnValue", imp_objc_autorelease, 0, NULL },
    { "_objc_retainAutorelease", imp_objc_retainAutorelease, 0, NULL },
    { "_objc_retainAutoreleaseReturnValue", imp_objc_retainAutorelease, 0, NULL },
    { "_objc_retainAutoreleasedReturnValue", imp_objc_retainAutoreleasedReturnValue, 0, NULL },
    { "_objc_unsafeClaimAutoreleasedReturnValue", imp_objc_unsafeClaim, 0, NULL },
    { "_objc_autoreleasePoolPush", imp_pool_push, 0, NULL },
    { "_objc_autoreleasePoolPop", imp_pool_pop, 0, NULL },
    { "_objc_storeStrong", imp_objc_storeStrong, 0, NULL },
    { "_objc_storeWeak", imp_objc_storeWeak, 0, NULL },
    { "_objc_loadWeakRetained", imp_objc_loadWeakRetained, 0, NULL },
    { "_objc_destroyWeak", imp_objc_destroyWeak, 0, NULL },
    { "_objc_opt_class", imp_objc_opt_class, 0, NULL },
    { "_objc_opt_isKindOfClass", imp_objc_opt_isKindOfClass, 0, NULL },
    { "_objc_opt_respondsToSelector", imp_objc_opt_respondsToSelector, 0, NULL },
    { "_objc_sync_enter", imp_objc_sync_enter, 0, NULL },
    { "_objc_sync_exit", imp_objc_sync_exit, 0, NULL },
    { "_objc_enumerationMutation", imp_objc_fatal, 0, NULL },
    { "_objc_begin_catch", imp_objc_fatal, 0, NULL },
    { "_objc_end_catch", imp_objc_fatal, 0, NULL },
    { NULL, NULL, 0, NULL },
};

/* (MINA_NEWSTATS) the objects alive by class, counted in the object map, and the held ones */
void objc_census(void)
{
    static int on = -1;
    if (on < 0)
        on = getenv("MINA_NEWSTATS") != NULL;
    if (!on)
        return;
    struct { Class *k; uint32_t n, refs1, held; } t[32];
    int nt = 0;
    pthread_mutex_lock(&objc_lock);
    for (uint32_t i = 0; i < objects.cap; i++) {
        Obj *o = objects.keys[i] ? objects.vals[i] : NULL;
        if (!o)
            continue;
        int j = 0;
        while (j < nt && t[j].k != o->cls)
            j++;
        if (j == nt && nt < 32)
            t[nt++] = (typeof(t[0])){ o->cls, 0, 0, 0 };
        if (j < 32) {
            t[j].n++;
            t[j].refs1 += o->refs == 1;
            t[j].held += o->held != 0;
        }
    }
    /* the buffers by length and maker */
    struct { uint32_t len; const char *fn; uint32_t n; } g[24];
    int ng = 0;
    void metal_buffer_describe(void *host, uint32_t *len, const char **fn);
    for (uint32_t i = 0; i < objects.cap; i++) {
        Obj *o = objects.keys[i] ? objects.vals[i] : NULL;
        if (!o || strcmp(o->cls->name, "MTLBuffer_GL") || !o->host)
            continue;
        uint32_t len;
        const char *fn;
        metal_buffer_describe(o->host, &len, &fn);
        int j = 0;
        fn = NULL;
        while (j < ng && !(g[j].len == len && g[j].fn == fn))
            j++;
        if (j == ng && ng < 24)
            g[ng++] = (typeof(g[0])){ len, fn, 0 };
        if (j < 24)
            g[j].n++;
    }
    pthread_mutex_unlock(&objc_lock);
    for (int j = 0; j < ng; j++)
        if (g[j].n > 30)
            rt_log("[census]   %u buffers of %u bytes made by %s\n", g[j].n, g[j].len, g[j].fn ? g[j].fn : "-");
    for (int j = 0; j < nt; j++)
        if (t[j].n > 50)
            rt_log("[census] %s: %u objects (%u with one reference, %u held for the GPU), %u pooled\n", t[j].k->name,
                   t[j].n, t[j].refs1, t[j].held, t[j].k->pooled + t[j].k->tpooled[0] + t[j].k->tpooled[1]);
}
