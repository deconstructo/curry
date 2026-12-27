/*
 * scope.c — scopes, scope sets, bindings and syntax objects for the new
 * expander. See scope.h and docs/thoughts/expander-design-2026-12-27.md.
 */

#include "scope.h"
#include "../gc.h"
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
    return sc;
}

/* ---- Scope sets ---- */

static uint32_t sset_hash_of(const ScopeSet *set) {
    uint64_t h = 1469598103934665603ull;
    for (uint32_t i = 0; i < set->n; i++) {
        h ^= set->s[i]->id;
        h *= 1099511628211ull;
    }
    return (uint32_t)(h ^ (h >> 32));
}

static ScopeSet *sset_alloc(uint32_t n) {
    ScopeSet *set = (ScopeSet *)gc_alloc(sizeof(ScopeSet) + (size_t)n * sizeof(Scope *));
    set->n = n;
    set->hash = 0;
    return set;
}

static ScopeSet *empty_set;   /* gc-ok: uncollectable */
static pthread_once_t empty_once = PTHREAD_ONCE_INIT;

static void empty_init(void) {
    /* No members, so no pointers; uncollectable so the static stays valid. */
    ScopeSet *e = (ScopeSet *)gc_alloc_uncollectable(sizeof(ScopeSet));
    e->n = 0;
    e->hash = sset_hash_of(e);
    empty_set = e;
}

ScopeSet *sset_empty(void) {
    pthread_once(&empty_once, empty_init);
    return empty_set;
}

/* Index of sc in set, or where it would go (as a negative: -(pos+1)). */
static long sset_find(const ScopeSet *set, const Scope *sc) {
    uint32_t lo = 0, hi = set->n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        uint64_t id = set->s[mid]->id;
        if (id == sc->id) return (long)mid;
        if (id < sc->id) lo = mid + 1; else hi = mid;
    }
    return -(long)lo - 1;
}

bool sset_has(const ScopeSet *set, const Scope *sc) { return sset_find(set, sc) >= 0; }

ScopeSet *sset_add(ScopeSet *set, Scope *sc) {
    long at = sset_find(set, sc);
    if (at >= 0) return set;
    uint32_t pos = (uint32_t)(-at - 1);
    ScopeSet *r = sset_alloc(set->n + 1);
    memcpy(r->s, set->s, pos * sizeof(Scope *));
    r->s[pos] = sc;
    memcpy(r->s + pos + 1, set->s + pos, (set->n - pos) * sizeof(Scope *));
    r->hash = sset_hash_of(r);
    return r;
}

ScopeSet *sset_remove(ScopeSet *set, Scope *sc) {
    long at = sset_find(set, sc);
    if (at < 0) return set;
    uint32_t pos = (uint32_t)at;
    if (set->n == 1) return sset_empty();
    ScopeSet *r = sset_alloc(set->n - 1);
    memcpy(r->s, set->s, pos * sizeof(Scope *));
    memcpy(r->s + pos, set->s + pos + 1, (set->n - pos - 1) * sizeof(Scope *));
    r->hash = sset_hash_of(r);
    return r;
}

ScopeSet *sset_flip(ScopeSet *set, Scope *sc) {
    return sset_has(set, sc) ? sset_remove(set, sc) : sset_add(set, sc);
}

/* Both sorted by id: one merge pass. */
bool sset_subset(const ScopeSet *a, const ScopeSet *b) {
    if (a == b) return true;
    if (a->n > b->n) return false;
    uint32_t j = 0;
    for (uint32_t i = 0; i < a->n; i++) {
        uint64_t id = a->s[i]->id;
        while (j < b->n && b->s[j]->id < id) j++;
        if (j == b->n || b->s[j] != a->s[i]) return false;
        j++;
    }
    return true;
}

bool sset_equal(const ScopeSet *a, const ScopeSet *b) {
    if (a == b) return true;
    if (a->n != b->n || a->hash != b->hash) return false;
    for (uint32_t i = 0; i < a->n; i++)
        if (a->s[i] != b->s[i]) return false;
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

void scope_bind(val_t sym, ScopeSet *set, val_t binding) {
    if (set->n == 0) return;   /* see scope.h: refused */
    /* The binding lives in the set's newest scope; any member would do,
     * since resolution looks in every scope of the identifier's set, which
     * contains this set whenever the binding can apply. */
    Scope *home = set->s[set->n - 1];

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

ResolveResult scope_resolve(val_t sym, const ScopeSet *set, val_t *out) {
    const BindEntry *best = NULL;
    bool ambiguous = false;
    pthread_mutex_lock(&bind_lock);
    /* Pass 1: the largest candidate set. */
    for (uint32_t i = 0; i < set->n; i++) {
        const Scope *sc = set->s[i];
        if (sc->cap == 0) continue;
        for (const BindEntry *e = sc->buckets[sym_bucket(sym, sc->cap)]; e; e = e->next) {
            if (e->sym != sym || !sset_subset(e->set, set)) continue;
            if (!best || e->set->n > best->set->n) best = e;
        }
    }
    /* Pass 2: it must contain every other candidate. */
    if (best) {
        for (uint32_t i = 0; i < set->n && !ambiguous; i++) {
            const Scope *sc = set->s[i];
            if (sc->cap == 0) continue;
            for (const BindEntry *e = sc->buckets[sym_bucket(sym, sc->cap)]; e; e = e->next) {
                if (e->sym != sym || e == best || !sset_subset(e->set, set)) continue;
                if (!sset_subset(e->set, best->set)) { ambiguous = true; break; }
            }
        }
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
