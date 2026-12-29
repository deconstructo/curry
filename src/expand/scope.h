#ifndef CURRY_EXPAND_SCOPE_H
#define CURRY_EXPAND_SCOPE_H

/*
 * Scopes, scope sets and syntax objects: the data of the new expander
 * (docs/thoughts/expander-design-2026-12-27.md, section 3.1; Flatt, "Binding
 * as Sets of Scopes", POPL 2016).
 *
 * An identifier is a symbol with a set of scopes. A binding is recorded as
 * (symbol, scope set) -> binding. An identifier refers to the binding of its
 * symbol whose scope set is the largest subset of the identifier's own set;
 * that candidate must contain every other candidate, or the reference is
 * ambiguous.
 *
 * Scopes and scope sets are internal to the expander, never Scheme values,
 * so they have no object header. A syntax object is a Scheme value
 * (T_STX): syntax-case hands them to Scheme code.
 *
 * Scope sets are immutable. Equal sets are not shared (there is no global
 * table of sets, which would keep every set made in a long REPL session
 * alive); two sets are compared by their hash, then their members.
 *
 * Threads: a scope's bindings can be read and added from any thread (the
 * top-level scope is shared by every actor). One lock covers all binding
 * tables; resolution takes it once per identifier.
 */

#include "../object.h"
#include <stdint.h>
#include <stdbool.h>

typedef struct BindEntry BindEntry;

typedef struct Scope {
    uint64_t      id;        /* unique, in creation order: sets are sorted by it */
    BindEntry   **buckets;   /* symbol -> entries; NULL until the first binding */
    uint32_t      cap, n;
    struct Scope *use_of;    /* a use-site scope: the body whose definitions drop it (expand.c); else NULL */
    bool          binder;    /* made by a local binding form (expand.c): a syntax template drops it */
    val_t         env;       /* a top-level environment's scope (expand.c): that environment, set
                                before any set holds the scope; else V_FALSE */
} Scope;

typedef struct ScopeSet {
    uint32_t         n;      /* members */
    uint32_t         hash;   /* the same for equal sets, however built */
    Scope           *sc;     /* the newest member (highest id); NULL if empty */
    struct ScopeSet *rest;   /* the other members, shared; NULL if empty */
    Scope           *min;    /* the oldest member; NULL if empty */
    struct ScopeSet *jump;   /* an older tail, for O(log n) access by size; the empty set's is itself */
    struct SetMemo  *memo;   /* atomic: the last set made from this one by adding a newer scope */
    Scope           *env;    /* the newest member that is an environment's (Scope.env); NULL if none */
} ScopeSet;

/* A fresh scope, distinct from every other. */
Scope    *scope_new(void);
/* The id the next scope_new will give (ids only grow). */
uint64_t  scope_next_id(void);

/* The top-level scope (expand.c). A symbol never bound in any other scope
 * (SYM_SCOPE_BOUND clear) resolves with one lookup in this scope's table,
 * at any depth of nesting. Must be older than every other scope in use. */
void      scope_set_root(Scope *root);
Scope    *scope_root(void);
/* A copy of sc's binding table, taken under the lock: n entries of symbol,
 * scope set and binding (the .scc cache writes it). */
uint32_t  scope_entries(Scope *sc, val_t **syms, ScopeSet ***sets, val_t **bindings);

/* The empty set (shared; it is immutable). */
ScopeSet *sset_empty(void);
/* New sets; the argument is not changed. Adding a member or removing a
 * non-member gives back the argument itself. */
ScopeSet *sset_add(ScopeSet *set, Scope *sc);
ScopeSet *sset_remove(ScopeSet *set, Scope *sc);
ScopeSet *sset_flip(ScopeSet *set, Scope *sc);   /* add if absent, else remove */
bool      sset_has(const ScopeSet *set, const Scope *sc);
bool      sset_subset(const ScopeSet *a, const ScopeSet *b);   /* a is a subset of b */
bool      sset_equal(const ScopeSet *a, const ScopeSet *b);

/* Records that sym with exactly these scopes means binding. A second
 * binding of the same (sym, set) replaces the first (a redefinition at the
 * top level). The set must not be empty: a binding with no scope would be
 * visible from everywhere. */
void      scope_bind(val_t sym, ScopeSet *set, val_t binding);

typedef enum { RESOLVE_OK, RESOLVE_UNBOUND, RESOLVE_AMBIGUOUS } ResolveResult;

/* The binding sym with scopes set refers to. *out is set only on RESOLVE_OK. */
ResolveResult scope_resolve(val_t sym, const ScopeSet *set, val_t *out);

/* ---- Syntax objects ---- */

/* Scope changes made to a syntax object after its children were made, not
 * yet applied to them (Racket's lazy propagation): taking a child applies
 * them (expand.c, stx_list). In order, oldest first. */
typedef struct { struct Scope *sc; uint32_t flip; } StxOp;
typedef struct StxOps { uint32_t n; StxOp op[]; } StxOps;

/* hdr.flags of a syntax object: its datum holds syntax objects the expander
 * put there (expand.c, mk). */
#define STX_MIXED 0x1u

typedef struct {
    Hdr       hdr;          /* T_STX */
    val_t     datum;        /* a symbol, a pair or vector (of syntax objects or
                               plain data), or any other datum */
    ScopeSet *scopes;
    uint32_t  src;          /* source position, as pair_src (0: none) */
    StxOps   *ops;          /* pending for the children; NULL for none */
} Stx;

val_t stx_make(val_t datum, ScopeSet *scopes, uint32_t src);
val_t stx_make_ops(val_t datum, ScopeSet *scopes, uint32_t src, StxOps *ops);
#define vis_stx(v)  vis_type(v, T_STX)
#define as_stx(v)   vunptr(Stx, v)

static inline bool stx_is_identifier(val_t v) {
    return vis_stx(v) && vis_type(as_stx(v)->datum, T_SYMBOL);
}

#endif /* CURRY_EXPAND_SCOPE_H */
