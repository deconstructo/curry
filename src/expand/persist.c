/*
 * The new expander's data in the .scc cache (expander piece 4, second PR;
 * docs/thoughts/expander-design-2026-12-27.md, "Piece 4"): what
 * syntax-case output quotes into the code, so that a program or library
 * that uses syntax-case runs from its cache.
 *
 * - A syntax object: its datum, source position, scope set and pending
 *   scope changes.
 * - A scope: the root scope and an environment's scope (one of the
 *   library file's environments, or the global one) by tag, since loading
 *   has them already; any other by a number local to the file. The first
 *   use of a number carries the scope's definition: whether it is a
 *   binder, the scope it is a use-site scope of, and its whole binding
 *   table. Loading makes one fresh scope per number.
 * - A compiled pattern, template or syntax-rules macro: the syntax it was
 *   compiled from, compiled again on load. The compiler checks it as it
 *   checks source, so a damaged or forged file cannot hand the matcher or
 *   the builder an index out of range.
 * - A direct macro's record (prim_build_direct only compares it with the
 *   macro running): a fresh one, which matches no running macro; the
 *   template is then built and unwrapped, as for a macro defined by an
 *   earlier unit.
 * - The procedures the output calls, by number; the tags bindings use.
 *
 * Not written (the unit is kept as source, or the program not cached): a
 * scope of another library's environment, and a macro whose transformer
 * is a procedure (a local procedural macro in a scope's table).
 */

#include "internal.h"
#include "scope.h"
#include "../scc_io.h"
#include "../symbol.h"
#include "../env.h"
#include "../gc.h"
#include "../eval.h"
#include "../builtins.h"
#include <string.h>

#define X_STX      1
#define X_PRIM     2
#define X_PATTERN  3
#define X_TEMPLATE 4
#define X_MACRO    5
#define X_DIRECT   6
#define X_PVTAG    7
#define X_ENVTAG   8
#define X_REF      9   /* a syntax object, pattern, template or macro written before, by number */

#define SREF_ROOT  0
#define SREF_ENV   1
#define SREF_LOCAL 2
#define ENV_GLOBAL UINT32_MAX

#define PS_MAX_SCOPES  (1u << 20)
#define PS_MAX_SET     (1u << 16)   /* members of one set, pending changes of one object */
#define PS_STX_BUDGET  (1u << 22)   /* syntax objects in one file: shared data is written per path */
#define PS_MAX_DEPTH   2000

/* Things numbered in the order the file first uses them: its scopes; its
 * scope sets (shared by most syntax objects of one template); and its
 * syntax objects, patterns, templates and macros, numbered once written
 * whole (a chunk's source form quotes what its constants hold, and each
 * enclosing chunk keeps its own source form, so without numbers a
 * template nested d lambdas deep is written d times, and compiled again
 * d times on load). Writing: an open-addressed table from thing to number
 * besides. GC memory, reached from the frame of the write or read
 * (expand_persist_begin). */
typedef struct {
    void    **a;
    uint32_t  n, cap;
    void    **hkey;
    uint32_t *hval;
    uint32_t  hcap;
} PTab;

typedef struct {
    PTab      sc, set, obj;
    bool      envs_made;   /* reading: the environments' scopes made, before any local one */
    uint32_t  budget;
    uint32_t  budget_at_mark;   /* given back with the numbers by a rollback */
} PState;

static CURRY_THREAD_LOCAL PState *ps;   /* gc-ok: also in the frame of expand_persist_begin's caller */
static CURRY_THREAD_LOCAL int ps_depth;

void *expand_persist_begin(void) {
    PState *s = (PState *)gc_alloc(sizeof(PState));
    memset(s, 0, sizeof *s);
    s->budget = PS_STX_BUDGET;
    ps = s;
    ps_depth = 0;
    return s;
}

/* One read or write at a time per thread: no load or write of a .scc file
 * runs inside another (a library's load reads all its steps before running
 * any). A read that raises leaves ps set; the next begin replaces it, and
 * nothing uses ps outside a begin..end. */
void expand_persist_end(void) { ps = NULL; }

/* the three counts, 21 bits each (PS_MAX_SCOPES is 1 << 20) */
uint64_t expand_persist_mark(void) {
    if (!ps) return 0;
    ps->budget_at_mark = ps->budget;   /* one unit is written at a time */
    return (uint64_t)ps->sc.n << 42 | (uint64_t)ps->set.n << 21 | ps->obj.n;
}

static uint32_t hslot(const void *k, uint32_t cap) {
    uint64_t h = (uint64_t)(uintptr_t)k * 0x9E3779B97F4A7C15ull;
    return (uint32_t)(h >> 32) & (cap - 1);
}

static void h_put(PTab *t, void *k, uint32_t idx) {
    uint32_t i = hslot(k, t->hcap);
    while (t->hkey[i]) i = (i + 1) & (t->hcap - 1);
    t->hkey[i] = k;
    t->hval[i] = idx;
}

static void h_rebuild(PTab *t, uint32_t cap) {
    t->hkey = (void **)gc_alloc((size_t)cap * sizeof(void *));
    t->hval = (uint32_t *)gc_alloc_atomic((size_t)cap * sizeof(uint32_t));
    memset(t->hkey, 0, (size_t)cap * sizeof(void *));
    t->hcap = cap;
    for (uint32_t i = 0; i < t->n; i++) h_put(t, t->a[i], i);
}

static void tab_cut(PTab *t, uint32_t n) {
    if (n >= t->n) return;
    for (uint32_t i = n; i < t->n; i++) t->a[i] = NULL;
    t->n = n;
    if (t->hcap) h_rebuild(t, t->hcap);
}

void expand_persist_rollback(uint64_t mark) {
    if (!ps) return;
    const uint64_t m21 = (1u << 21) - 1;
    tab_cut(&ps->sc,  (uint32_t)(mark >> 42 & m21));
    tab_cut(&ps->set, (uint32_t)(mark >> 21 & m21));
    tab_cut(&ps->obj, (uint32_t)(mark & m21));
    ps->budget = ps->budget_at_mark;
}

static bool h_get(const PTab *t, const void *k, uint32_t *idx) {
    if (!t->hcap) return false;
    for (uint32_t i = hslot(k, t->hcap); t->hkey[i]; i = (i + 1) & (t->hcap - 1))
        if (t->hkey[i] == k) { *idx = t->hval[i]; return true; }
    return false;
}

/* k as number t->n */
static bool tab_push(PTab *t, void *k, bool hashed) {
    if (t->n >= PS_MAX_SCOPES) return false;
    if (t->n == t->cap) {
        uint32_t cap = t->cap ? t->cap * 2 : 64;
        void **a = (void **)gc_alloc((size_t)cap * sizeof(void *));
        if (t->n) memcpy(a, t->a, (size_t)t->n * sizeof(void *));
        t->a = a;
        t->cap = cap;
    }
    t->a[t->n++] = k;
    if (hashed) {
        if ((t->n + 1) * 2 > t->hcap) h_rebuild(t, t->hcap ? t->hcap * 2 : 128);
        else h_put(t, k, t->n - 1);
    }
    return true;
}

/* ---- What the expander owns ---- */

static int prim_index(val_t v) {
    for (int i = 0; i < EX_N_PRIMS; i++) if (ex_prim(i) == v) return i;
    return -1;
}

bool expand_persist_owns(val_t v) {
    if (!vis_ptr(v)) return false;
    switch (vtype(v)) {
    case T_STX:       return true;
    case T_CPTR: {
        uint32_t k = as_cptr(v)->hdr.flags;
        return k >= XCPTR_PATTERN && k <= XCPTR_TEMPLATE_LAZY;
    }
    case T_PRIMITIVE: return prim_index(v) >= 0;
    case T_SYMBOL:    return v == ex_pv_tag() || v == ex_env_tag();
    default:          return false;
    }
}

/* ---- Writing ---- */

static bool w_scope(FILE *f, Scope *sc);

/* A set: 0 and its members the first time (the number it then takes is
 * the next), 1 and its number after. The empty set is never numbered. */
static bool w_set(FILE *f, const ScopeSet *set) {
    uint32_t n = set ? set->n : 0, idx;
    if (n && h_get(&ps->set, set, &idx)) return scc_io_u8(f, 1) && scc_io_u32(f, idx);
    if (n > PS_MAX_SET || !scc_io_u8(f, 0) || !scc_io_u32(f, n)) return false;
    for (const ScopeSet *p = set; p && p->n; p = p->rest)
        if (!w_scope(f, p->sc)) return false;
    return n == 0 || tab_push(&ps->set, (void *)set, true);
}

static bool w_scope(FILE *f, Scope *sc) {
    if (sc == scope_root()) return scc_io_u8(f, SREF_ROOT);
    if (sc->env != V_FALSE) {
        uint32_t i;
        if (sc->env == GLOBAL_ENV) i = ENV_GLOBAL;
        else {
            int k = scc_io_env_index(sc->env);
            if (k < 0) return false;   /* another library's: not this file's to make */
            i = (uint32_t)k;
        }
        return scc_io_u8(f, SREF_ENV) && scc_io_u32(f, i);
    }
    uint32_t idx;
    if (h_get(&ps->sc, sc, &idx)) return scc_io_u8(f, SREF_LOCAL) && scc_io_u32(f, idx);
    if (ps_depth >= PS_MAX_DEPTH || c_stack_exhausted()) return false;
    idx = ps->sc.n;
    if (!tab_push(&ps->sc, sc, true)) return false;
    ps_depth++;
    bool ok = scc_io_u8(f, SREF_LOCAL) && scc_io_u32(f, idx) && scc_io_u8(f, sc->binder ? 1 : 0);
    if (ok) ok = sc->use_of ? scc_io_u8(f, 1) && w_scope(f, sc->use_of) : scc_io_u8(f, 0);
    if (ok) {
        val_t *syms, *binds;
        ScopeSet **sets;
        uint32_t n = scope_entries(sc, &syms, &sets, &binds);
        ok = scc_io_u32(f, n);
        for (uint32_t i = 0; ok && i < n; i++)
            ok = scc_io_const(f, syms[i]) && w_set(f, sets[i]) && scc_io_const(f, binds[i]);
    }
    ps_depth--;
    return ok;
}

static bool w_stx(FILE *f, const Stx *s) {
    if (ps->budget == 0) return false;
    ps->budget--;
    uint32_t nops = s->ops ? s->ops->n : 0;
    if (nops > PS_MAX_SET) return false;
    if (!scc_io_u8(f, X_STX) || !scc_io_u8(f, (uint8_t)(s->hdr.flags & STX_MIXED))
        || !scc_io_u32(f, s->src) || !w_set(f, s->scopes) || !scc_io_u32(f, nops))
        return false;
    for (uint32_t i = 0; i < nops; i++)
        if (!w_scope(f, s->ops->op[i].sc) || !scc_io_u8(f, s->ops->op[i].flip ? 1 : 0)) return false;
    return scc_io_const(f, s->datum);
}

static bool write_x(FILE *f, val_t v) {
    switch (vtype(v)) {
    case T_SYMBOL:
        return scc_io_u8(f, v == ex_pv_tag() ? X_PVTAG : X_ENVTAG);
    case T_PRIMITIVE:
        return scc_io_u8(f, X_PRIM) && scc_io_u8(f, (uint8_t)prim_index(v));
    case T_STX:
        return w_stx(f, as_stx(v));
    case T_CPTR: {
        CPtr *c = as_cptr(v);
        switch (c->hdr.flags) {
        case XCPTR_PATTERN: {
            val_t lits, src = sc_pattern_src((const ScPattern *)c->ptr, &lits);
            return scc_io_u8(f, X_PATTERN) && scc_io_const(f, src) && scc_io_const(f, lits);
        }
        case XCPTR_TEMPLATE: {
            const ScTemplate *t = (const ScTemplate *)c->ptr;
            return scc_io_u8(f, X_TEMPLATE) && scc_io_const(f, sc_template_src(t))
                && w_set(f, sc_template_dropped(t));
        }
        case XCPTR_PATTERN_LAZY: {   /* read from a cache and written again: as read */
            const XLazy *z = (const XLazy *)c->ptr;
            return scc_io_u8(f, X_PATTERN) && scc_io_const(f, z->src) && scc_io_const(f, z->lits);
        }
        case XCPTR_TEMPLATE_LAZY: {
            const XLazy *z = (const XLazy *)c->ptr;
            return scc_io_u8(f, X_TEMPLATE) && scc_io_const(f, z->src) && w_set(f, z->drop);
        }
        case XCPTR_MACRO: {
            const MacroB *mb = (const MacroB *)c->ptr;
            if (!mb->m) return false;   /* a procedure: not written */
            val_t name, spec = sr_macro_spec(mb->m, &name);
            return scc_io_u8(f, X_MACRO) && scc_io_u8(f, mb->direct ? 1 : 0)
                && scc_io_const(f, mb->name) && w_set(f, mb->def_set)
                && scc_io_const(f, spec) && scc_io_const(f, name) && scc_io_const(f, mb->outname);
        }
        case XCPTR_DIRECT:
            return scc_io_u8(f, X_DIRECT) && scc_io_const(f, ((const MacroB *)c->ptr)->name);
        default:
            return false;
        }
    }
    default:
        return false;
    }
}

static bool numbered(val_t v) { return vtype(v) == T_STX || vtype(v) == T_CPTR; }

bool expand_persist_write(FILE *f, val_t v) {
    if (!ps || !expand_persist_owns(v)) return false;
    /* the depth checked first, as the reader checks it before any kind */
    if (ps_depth >= PS_MAX_DEPTH || c_stack_exhausted()) return false;
    uint32_t idx;
    if (numbered(v) && h_get(&ps->obj, (void *)v, &idx))
        return scc_io_u8(f, X_REF) && scc_io_u32(f, idx);
    ps_depth++;
    bool ok = write_x(f, v);
    ps_depth--;
    /* numbered once whole, as the reader numbers it once read */
    return ok && (!numbered(v) || tab_push(&ps->obj, (void *)v, true));
}

/* ---- Reading ---- */

static bool r_scope(SccIn *f, Scope **out);

static bool r_set(SccIn *f, ScopeSet **out) {
    uint8_t seen;
    uint32_t n;
    if (!scc_in_u8(f, &seen) || seen > 1 || !scc_in_u32(f, &n)) return false;
    if (seen) {
        if (n >= ps->set.n) return false;
        *out = (ScopeSet *)ps->set.a[n];
        return true;
    }
    if (n > PS_MAX_SET || !scc_in_fits(f, n, 1)) return false;
    ScopeSet *set = sset_empty();
    for (uint32_t i = 0; i < n; i++) {
        Scope *sc;
        if (!r_scope(f, &sc)) return false;
        set = sset_add(set, sc);
    }
    /* numbered as written: a set the writer saw twice in its members is one
     * set, so n members make a set of n */
    if (set->n != n) return false;
    if (n && !tab_push(&ps->set, set, false)) return false;
    *out = set;
    return true;
}

static bool is_renamed(val_t s) {
    return vis_symbol(s) && (as_sym(s)->hdr.flags & SYM_RENAMED);
}

/* A binding as the expander makes them (scope_bind's callers). */
static bool binding_ok(val_t b) {
    if (vis_symbol(b)) return true;   /* a variable, a renamed local, the env tag */
    if (vis_fixnum(b)) return vunfix(b) >= 0 && vunfix(b) < ex_core_count();
    if (!vis_pair(b)) return false;
    val_t h = vcar(b), t = vcdr(b);
    if (h == S_SYNTAX_RULES) return vis_cptr(t) && as_cptr(t)->hdr.flags == XCPTR_MACRO;
    if (h == S_DEFINE_SYNTAX) return vis_symbol(t);
    if (h == ex_pv_tag())
        return vis_pair(t) && is_renamed(vcar(t)) && vis_fixnum(vcdr(t))
            && vunfix(vcdr(t)) >= 0 && vunfix(vcdr(t)) <= 255;
    return false;
}

/* Before the first scope made for the file: the scopes of its environments
 * and the global one, so that they are older than every scope it makes, as
 * they were when it was compiled. */
static void make_env_scopes(void) {
    if (ps->envs_made) return;
    ps->envs_made = true;
    (void)ex_env_scope(GLOBAL_ENV);
    uint32_t n = scc_io_env_count();
    for (uint32_t i = 0; i < n; i++) (void)ex_env_scope(scc_io_env_at(i));
}

static bool r_scope(SccIn *f, Scope **out) {
    uint8_t kind;
    uint32_t idx;
    if (!scc_in_u8(f, &kind)) return false;
    switch (kind) {
    case SREF_ROOT:
        *out = scope_root();
        return *out != NULL;
    case SREF_ENV:
        if (!scc_in_u32(f, &idx)) return false;
        if (idx == ENV_GLOBAL) { *out = ex_env_scope(GLOBAL_ENV); return true; }
        if (idx >= scc_io_env_count()) return false;
        *out = ex_env_scope(scc_io_env_at(idx));
        return true;
    case SREF_LOCAL:
        break;
    default:
        return false;
    }
    if (!scc_in_u32(f, &idx)) return false;
    if (idx < ps->sc.n) { *out = (Scope *)ps->sc.a[idx]; return true; }
    if (idx != ps->sc.n) return false;   /* numbered in order of first use */
    if (ps_depth >= PS_MAX_DEPTH || c_stack_exhausted()) return false;
    make_env_scopes();
    Scope *sc = scope_new();
    if (!tab_push(&ps->sc, sc, false)) return false;
    *out = sc;
    ps_depth++;
    bool ok = false;
    uint8_t binder, has_use;
    uint32_t n;
    if (!scc_in_u8(f, &binder) || binder > 1) goto done;
    sc->binder = binder != 0;
    if (!scc_in_u8(f, &has_use) || has_use > 1) goto done;
    if (has_use) {
        Scope *u;
        if (!r_scope(f, &u)) goto done;
        sc->use_of = u;
    }
    if (!scc_in_u32(f, &n) || !scc_in_fits(f, n, 3)) goto done;
    for (uint32_t i = 0; i < n; i++) {
        val_t sym = V_FALSE, b = V_FALSE;
        ScopeSet *set;
        if (!scc_in_const(f, &sym) || !vis_symbol(sym)) goto done;
        if (!r_set(f, &set)) goto done;
        if (!scc_in_const(f, &b) || !binding_ok(b)) goto done;
        /* the entry is this scope's: so it binds only in scopes this file
         * made, never in the root or an environment's scope */
        if (!sset_has(set, sc)) goto done;
        scope_bind(sym, set, b);
    }
    ok = true;
done:
    ps_depth--;
    return ok;
}

static bool r_stx(SccIn *f, val_t *out) {
    uint8_t flags, flip;
    uint32_t src, nops;
    ScopeSet *set;
    if (!scc_in_u8(f, &flags) || (flags & ~STX_MIXED)) return false;
    if (!scc_in_u32(f, &src) || !r_set(f, &set)) return false;
    if (!scc_in_u32(f, &nops) || nops > PS_MAX_SET || !scc_in_fits(f, nops, 2)) return false;
    StxOps *ops = NULL;
    if (nops) {
        ops = (StxOps *)gc_alloc(sizeof(StxOps) + (size_t)nops * sizeof(StxOp));
        ops->n = nops;
        for (uint32_t i = 0; i < nops; i++) {
            Scope *sc;
            if (!r_scope(f, &sc) || !scc_in_u8(f, &flip) || flip > 1) return false;
            ops->op[i].sc = sc;
            ops->op[i].flip = flip;
        }
    }
    val_t datum = V_FALSE;
    if (!scc_in_const(f, &datum)) return false;
    bool mixed = (flags & STX_MIXED) != 0;
    /* as mk makes them: only a list or vector is mixed, only a mixed
     * object has pending changes */
    if (mixed && !vis_pair(datum) && !vis_vector(datum)) return false;
    if (ops && !mixed) return false;
    val_t v = stx_make_ops(datum, set, src, ops);
    if (mixed) as_stx(v)->hdr.flags |= STX_MIXED;
    gc_wb_slot(out, v);
    return true;
}

static bool sym_list(val_t l) {
    for (int n = 0; vis_pair(l); l = vcdr(l), n++)
        if (!vis_symbol(vcar(l)) || n > 100000) return false;
    return vis_nil(l);
}

static bool read_x(SccIn *f, val_t *out, uint8_t *kind) {
    uint8_t k;
    if (!scc_in_u8(f, &k)) return false;
    *kind = k;
    switch (k) {
    case X_REF: {
        uint32_t i;
        if (!scc_in_u32(f, &i) || i >= ps->obj.n) return false;
        gc_wb_slot(out, (val_t)ps->obj.a[i]);
        return true;
    }
    case X_PVTAG:  gc_wb_slot(out, ex_pv_tag()); return true;
    case X_ENVTAG: gc_wb_slot(out, ex_env_tag()); return true;
    case X_PRIM: {
        uint8_t i;
        if (!scc_in_u8(f, &i)) return false;
        val_t p = ex_prim(i);
        if (p == V_FALSE) return false;
        gc_wb_slot(out, p);
        return true;
    }
    case X_STX:
        return r_stx(f, out);
    case X_PATTERN: {
        val_t src = V_FALSE, lits = V_FALSE;
        if (!scc_in_const(f, &src) || !vis_stx(src)) return false;
        if (!scc_in_const(f, &lits) || !sym_list(lits)) return false;
        XLazy *z = (XLazy *)gc_alloc(sizeof(XLazy));
        z->done = NULL;
        z->src = src;
        z->lits = lits;
        z->drop = NULL;
        gc_wb_slot(out, ex_cptr(z, XCPTR_PATTERN_LAZY));
        return true;
    }
    case X_TEMPLATE: {
        val_t src = V_FALSE;
        ScopeSet *drop;
        if (!scc_in_const(f, &src) || !vis_stx(src) || !r_set(f, &drop)) return false;
        XLazy *z = (XLazy *)gc_alloc(sizeof(XLazy));
        z->done = NULL;
        z->src = src;
        z->lits = V_NIL;
        z->drop = drop;   /* only ever takes scopes off: a forged one cannot add any */
        gc_wb_slot(out, ex_cptr(z, XCPTR_TEMPLATE_LAZY));
        return true;
    }
    case X_MACRO: {
        uint8_t direct;
        val_t name = V_FALSE, spec = V_FALSE, sname = V_FALSE, outname = V_FALSE;
        ScopeSet *def_set;
        if (!scc_in_u8(f, &direct) || direct > 1) return false;
        if (!scc_in_const(f, &name) || !vis_symbol(name) || !r_set(f, &def_set)) return false;
        if (!scc_in_const(f, &spec) || !vis_stx(spec)) return false;
        if (!scc_in_const(f, &sname)) return false;
        if (!scc_in_const(f, &outname) || (outname != V_FALSE && !is_renamed(outname))) return false;
        SrMacro *volatile m = NULL;
        ExnHandler h;
        SCM_PROTECT(h, m = sr_parse(spec, sname), m = NULL);
        if (!m) return false;
        MacroB *mb = ex_new_macro(name, def_set);
        mb->m = m;
        mb->direct = direct != 0;
        mb->outname = outname;
        gc_wb_slot(out, ex_cptr(mb, XCPTR_MACRO));
        return true;
    }
    case X_DIRECT: {
        val_t name = V_FALSE;
        if (!scc_in_const(f, &name) || !vis_symbol(name)) return false;
        MacroB *mb = ex_new_macro(name, ex_top_set());
        mb->direct = true;
        gc_wb_slot(out, ex_cptr(mb, XCPTR_DIRECT));
        return true;
    }
    default:
        return false;
    }
}

bool expand_persist_read(SccIn *f, val_t *out) {
    if (!ps) return false;
    if (ps_depth >= PS_MAX_DEPTH || c_stack_exhausted()) return false;
    ex_init();   /* the root scope, the tags and the procedures */
    ps_depth++;
    uint8_t k = 0;
    bool ok = read_x(f, out, &k);
    ps_depth--;
    /* numbered as the writer numbered it: once read whole */
    bool defines = k == X_STX || k == X_PATTERN || k == X_TEMPLATE || k == X_MACRO || k == X_DIRECT;
    return ok && (!defines || tab_push(&ps->obj, (void *)*out, false));
}
