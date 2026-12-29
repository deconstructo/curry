/*
 * scope.c — scopes, scope sets, bindings and syntax objects for the new
 * expander. See scope.h and docs/thoughts/expander-design-2026-12-27.md.
 */

#include "scope.h"
#include "../gc.h"
#include "../symbol.h"
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>

/* One binding: sym with exactly the scopes of set means binding. Entries of
 * one bucket are chained; all entries of a symbol sit in the same bucket. */
struct BindEntry {
    val_t      sym;
    ScopeSet  *set;
    val_t      binding;
    BindEntry *next;
};

static _Atomic uint64_t scope_counter = 0;

/* All binding tables. Never held across an allocation or anything that can
 * raise: callers allocate first, then lock. */
static pthread_mutex_t bind_lock = PTHREAD_MUTEX_INITIALIZER;

Scope *scope_new(void) {
    Scope *sc = CURRY_NEW(Scope);
    sc->id = atomic_fetch_add_explicit(&scope_counter, 1, memory_order_relaxed) + 1;
    sc->buckets = NULL;
    sc->cap = sc->n = 0;
    sc->use_of = NULL;
    sc->binder = false;
    sc->env = V_FALSE;
    return sc;
}

uint64_t scope_next_id(void) {
    return atomic_load_explicit(&scope_counter, memory_order_relaxed) + 1;
}

/* ---- Scope sets ----
 *
 * A set is a chain of nodes, newest member first: node = (sc, rest), where
 * sc has a higher id than every member of rest. Adding a scope newer than
 * every member (the common case: a fresh scope for a body or a macro use)
 * is one node that shares rest, so a body nested d deep costs O(1) per
 * level, not O(d) as copying an array would (and O(d^2) memory in all).
 * Adding an older scope or removing one below the head rebuilds the chain.
 * The hash is the XOR of the members' mixed ids, so equal sets hash equal
 * however they were built. */

static inline uint32_t mix_id(uint64_t id) {
    return (uint32_t)((id * 0x9E3779B97F4A7C15ull) >> 32);
}

static ScopeSet *empty_set;   /* gc-ok: uncollectable */
static pthread_once_t empty_once = PTHREAD_ONCE_INIT;

static void empty_init(void) {
    /* Uncollectable so the static stays valid; it is scanned, so its memo
     * (sset_node) stays alive. */
    ScopeSet *e = (ScopeSet *)gc_alloc_uncollectable(sizeof(ScopeSet));
    e->n = 0; e->hash = 0; e->sc = NULL; e->rest = NULL; e->min = NULL;
    e->jump = e; e->memo = NULL; e->env = NULL;
    empty_set = e;
}

ScopeSet *sset_empty(void) {
    pthread_once(&empty_once, empty_init);
    return empty_set;
}

/* rest plus sc, which is newer than every member of rest. The same rest and
 * sc give the same node while rest's memo holds it, so the sets of the
 * syntax objects one binding form makes share their nodes, and
 * sset_subset and sset_equal end at the first shared node. */
typedef struct SetMemo { Scope *sc; ScopeSet *set; } SetMemo;

static ScopeSet *sset_node(Scope *sc, ScopeSet *rest) {
    SetMemo *m = __atomic_load_n(&rest->memo, __ATOMIC_ACQUIRE);
    if (m && m->sc == sc) return m->set;
    ScopeSet *s = (ScopeSet *)gc_alloc(sizeof(ScopeSet));
    s->n = rest->n + 1;
    s->hash = rest->hash ^ mix_id(sc->id);
    s->sc = sc;
    s->rest = rest;
    s->min = rest->n ? rest->min : sc;
    s->env = sc->env != V_FALSE ? sc : rest->env;
    /* Skew-binary jumps (Myers 1983): a tail of any size in O(log n). */
    const ScopeSet *j = rest->jump;
    s->jump = (rest->n - j->n == j->n - j->jump->n) ? j->jump : rest;
    s->memo = NULL;
    SetMemo *nm = (SetMemo *)gc_alloc(sizeof(SetMemo));
    nm->sc = sc;
    nm->set = s;
    /* The memo keeps the last child alive, and that child its own: a set
     * keeps at most one chain of later sets, as deep as the nesting that
     * made them, until a new child replaces it. */
    /* A pointer store into an older object. gc.h's pointer barrier is a
     * plain store; atomic here, as other threads read it without the lock. */
    __atomic_store_n(&rest->memo, nm, __ATOMIC_RELEASE);
    return s;
}

/* set's tail with n members (n <= set->n). */
static const ScopeSet *sset_at(const ScopeSet *set, uint32_t n) {
    while (set->n > n) set = set->jump->n >= n ? set->jump : set->rest;
    return set;
}

bool sset_has(const ScopeSet *set, const Scope *sc) {
    if (set->n == 0 || sc->id < set->min->id) return false;
    if (sc == set->min || sc == set->sc) return true;   /* the oldest or newest: no walk */
    for (const ScopeSet *p = set; p->n; p = p->rest) {
        if (p->sc == sc) return true;
        if (p->sc->id < sc->id) return false;
    }
    return false;
}

/* The set with these members (ascending ids, distinct). */
/* set with sc inserted (add) or left out (!add; sc is a member). Only the
 * members newer than sc are rebuilt: the tail below them is shared, so a
 * scope just under the newest (a macro use's introduction scope, under its
 * use-site scope) costs O(1), not O(n). */
static ScopeSet *sset_rebuild(ScopeSet *set, Scope *sc, bool add) {
    uint32_t k = 0;
    ScopeSet *p = set;
    for (; p->n && p->sc->id > sc->id; p = p->rest) k++;
    Scope **above = (Scope **)gc_alloc((size_t)(k ? k : 1) * sizeof(Scope *));
    p = set;
    for (uint32_t i = 0; i < k; i++, p = p->rest) above[i] = p->sc;
    ScopeSet *base = add ? sset_node(sc, p) : p->rest;   /* !add: p->sc == sc */
    for (uint32_t i = k; i-- > 0; ) base = sset_node(above[i], base);
    return base;
}

ScopeSet *sset_add(ScopeSet *set, Scope *sc) {
    if (set->n == 0 || sc->id > set->sc->id) return sset_node(sc, set);
    if (sset_has(set, sc)) return set;
    return sset_rebuild(set, sc, true);
}

ScopeSet *sset_remove(ScopeSet *set, Scope *sc) {
    if (set->n && set->sc == sc) return set->rest;
    if (!sset_has(set, sc)) return set;
    return sset_rebuild(set, sc, false);
}

ScopeSet *sset_flip(ScopeSet *set, Scope *sc) {
    return sset_has(set, sc) ? sset_remove(set, sc) : sset_add(set, sc);
}

/* Both newest first: one merge pass, which stops at a shared tail. */
bool sset_subset(const ScopeSet *a, const ScopeSet *b) {
    if (a->n > b->n) return false;
    if (sset_at(b, a->n) == a) return true;   /* a shared tail of b */
    if (a->n == 1) return sset_has(b, a->sc);   /* e.g. a binding at the top level */
    while (a->n) {
        if (a == b) return true;
        if (b->n < a->n) return false;
        if (b->sc->id > a->sc->id) { b = b->rest; continue; }
        if (b->sc != a->sc) return false;
        a = a->rest;
        b = b->rest;
    }
    return true;
}

bool sset_equal(const ScopeSet *a, const ScopeSet *b) {
    if (a->n != b->n || a->hash != b->hash) return false;
    for (; a->n; a = a->rest, b = b->rest) {
        if (a == b) return true;
        if (a->sc != b->sc) return false;
    }
    return true;
}

/* ---- Bindings ---- */

static inline uint32_t sym_bucket(val_t sym, uint32_t cap) {
    /* Fibonacci hashing of the symbol's address: the high bits depend on
     * every bit of it. */
    return (uint32_t)(((uint64_t)sym * 0x9E3779B97F4A7C15ull) >> 32) & (cap - 1);
}

/* Rehashes sc's entries into fresh (cap entries, zeroed), under the lock. */
static void scope_rehash(Scope *sc, BindEntry **fresh, uint32_t cap) {
    for (uint32_t i = 0; i < sc->cap; i++) {
        BindEntry *e = sc->buckets[i];
        while (e) {
            BindEntry *next = e->next;
            uint32_t b = sym_bucket(e->sym, cap);
            GC_WB_PTR(e, next, fresh[b]);
            GC_WB_PTR_AT(fresh[b], e);   /* fresh was allocated before the lock: other threads may have collected since */
            e = next;
        }
    }
    GC_WB_PTR(sc, buckets, fresh);
    sc->cap = cap;
}

static Scope *root_scope;   /* gc-ok: also expand.c's g_top, a static */

void scope_set_root(Scope *root) { root_scope = root; }
Scope *scope_root(void) { return root_scope; }

uint32_t scope_entries(Scope *sc, val_t **syms, ScopeSet ***sets, val_t **bindings) {
    for (;;) {
        pthread_mutex_lock(&bind_lock);
        uint32_t n = sc->n;
        pthread_mutex_unlock(&bind_lock);
        size_t k = n ? n : 1;
        /* allocated outside the lock; the table may grow meanwhile: again */
        val_t *sy = (val_t *)gc_alloc(k * sizeof(val_t));
        ScopeSet **se = (ScopeSet **)gc_alloc(k * sizeof(ScopeSet *));
        val_t *bi = (val_t *)gc_alloc(k * sizeof(val_t));
        pthread_mutex_lock(&bind_lock);
        if (sc->n != n) { pthread_mutex_unlock(&bind_lock); continue; }
        uint32_t i = 0;
        for (uint32_t b = 0; b < sc->cap; b++)
            for (BindEntry *e = sc->buckets[b]; e; e = e->next) {
                sy[i] = e->sym; se[i] = e->set; bi[i] = e->binding; i++;
            }
        pthread_mutex_unlock(&bind_lock);
        *syms = sy; *sets = se; *bindings = bi;
        return i;
    }
}

void scope_bind(val_t sym, ScopeSet *set, val_t binding) {
    if (set->n == 0) return;   /* see scope.h: refused */
    /* The binding lives in the set's newest scope; any member would do,
     * since resolution looks in every scope of the identifier's set, which
     * contains this set whenever the binding can apply. */
    Scope *home = set->sc;
    if (home != root_scope && vis_symbol(sym))   /* before the entry can be seen */
        __atomic_fetch_or(&as_sym(sym)->hdr.flags, SYM_SCOPE_BOUND, __ATOMIC_RELEASE);

    /* Allocate outside the lock: a new entry, and a bigger table if one
     * may be needed. */
    BindEntry *fresh_entry = (BindEntry *)gc_alloc(sizeof(BindEntry));
    fresh_entry->sym = sym;
    fresh_entry->set = set;
    fresh_entry->binding = binding;
    fresh_entry->next = NULL;
    for (;;) {
        pthread_mutex_lock(&bind_lock);
        bool grow = home->cap == 0 || (home->n + 1) * 4 > home->cap * 3;
        if (!grow) break;
        uint32_t want = home->cap ? home->cap * 2 : 8;
        pthread_mutex_unlock(&bind_lock);
        BindEntry **arr = (BindEntry **)gc_alloc((size_t)want * sizeof(BindEntry *));
        memset(arr, 0, (size_t)want * sizeof(BindEntry *));
        pthread_mutex_lock(&bind_lock);
        if (home->cap < want) scope_rehash(home, arr, want);   /* another thread may have grown it */
        pthread_mutex_unlock(&bind_lock);
    }
    /* Locked here. */
    uint32_t b = sym_bucket(sym, home->cap);
    for (BindEntry *e = home->buckets[b]; e; e = e->next) {
        if (e->sym == sym && sset_equal(e->set, set)) {
            GC_WB(e, binding, binding);   /* a redefinition */
            pthread_mutex_unlock(&bind_lock);
            return;
        }
    }
    GC_WB_PTR(fresh_entry, next, home->buckets[b]);
    GC_WB_PTR_AT(home->buckets[b], fresh_entry);
    home->n++;
    pthread_mutex_unlock(&bind_lock);
}

/* sym's entries in sc's table that apply to set: the best so far in *best,
 * and whether two of them conflict. */
/* An entry in the table of p->sc has that scope as its set's newest member
 * (scope_bind), so it applies to a set whose tail from p on is p exactly
 * when the rest of its set is a subset of p->rest: every other member is
 * older than p->sc. */
static bool applies_at(const BindEntry *e, const ScopeSet *p) {
    return e->set->sc == p->sc && sset_subset(e->set->rest, p->rest);
}

static void scan_scope(const ScopeSet *p, val_t sym, const BindEntry **best) {
    const Scope *sc = p->sc;
    if (sc->cap == 0) return;
    for (const BindEntry *e = sc->buckets[sym_bucket(sym, sc->cap)]; e; e = e->next) {
        if (e->sym != sym || !applies_at(e, p)) continue;
        if (!*best || e->set->n > (*best)->set->n) *best = e;
    }
}

static bool conflicts_in(const ScopeSet *p, val_t sym, const BindEntry *best) {
    const Scope *sc = p->sc;
    if (sc->cap == 0) return false;
    for (const BindEntry *e = sc->buckets[sym_bucket(sym, sc->cap)]; e; e = e->next) {
        if (e->sym != sym || e == best || !applies_at(e, p)) continue;
        if (!sset_subset(e->set, best->set)) return true;
    }
    return false;
}

ResolveResult scope_resolve(val_t sym, const ScopeSet *set, val_t *out) {
    const BindEntry *best = NULL;
    bool ambiguous = false;
    bool only_root = root_scope && vis_symbol(sym) &&
        !(__atomic_load_n(&as_sym(sym)->hdr.flags, __ATOMIC_ACQUIRE) & SYM_SCOPE_BOUND);
    pthread_mutex_lock(&bind_lock);
    if (only_root) {
        /* Every binding of sym has the set {root}: one candidate at most, and
         * it applies if root is a member (the oldest one, so set->min). */
        bool member = set->n && set->min == root_scope;   /* root is the oldest scope (scope.h) */
        if (member) scan_scope(sset_at(set, 1), sym, &best);   /* the tail {root} */
    } else {
        /* Pass 1: the largest candidate set. A candidate found at p has at
         * most p->n members, so once the best has that many, none further
         * on can beat it. */
        for (const ScopeSet *p = set; p->n; p = p->rest) {
            if (best && best->set->n >= p->n) break;
            scan_scope(p, sym, &best);
        }
        /* Pass 2: it must contain every other candidate. It does when it is
         * the whole set, since every candidate is a subset of that. */
        if (best && best->set->n < set->n)
            for (const ScopeSet *p = set; p->n && !ambiguous; p = p->rest)
                ambiguous = conflicts_in(p, sym, best);
    }
    val_t found = best ? best->binding : V_FALSE;
    pthread_mutex_unlock(&bind_lock);
    if (!best) return RESOLVE_UNBOUND;
    if (ambiguous) return RESOLVE_AMBIGUOUS;
    *out = found;
    return RESOLVE_OK;
}

/* ---- Syntax objects ---- */

val_t stx_make(val_t datum, ScopeSet *scopes, uint32_t src) {
    return stx_make_ops(datum, scopes, src, NULL);
}

val_t stx_make_ops(val_t datum, ScopeSet *scopes, uint32_t src, StxOps *ops) {
    Stx *s = CURRY_NEW(Stx);
    s->ops = ops;
    s->hdr.type = T_STX;
    s->hdr.flags = 0;
    s->datum = datum;
    s->scopes = scopes;
    s->src = src;
    return vptr(s);
}
