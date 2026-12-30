#ifndef CURRY_EXPAND_INTERNAL_H
#define CURRY_EXPAND_INTERNAL_H

/*
 * What expand.c shares with the other files of the new expander (rules.c).
 * Not for use outside src/expand/.
 */

#include "scope.h"

/* A syntax object for datum with these scopes; mixed: its datum holds
 * syntax objects (STX_MIXED), with ops pending for them. */
val_t ex_mk(val_t datum, ScopeSet *set, uint32_t src, StxOps *ops, bool mixed);
/* The syntax object for x, a part of p's datum. */
val_t ex_child(val_t x, const Stx *p, uint32_t src);
/* The elements of v (its datum a pair) as a list of syntax objects; *tail
 * gets a dotted tail's syntax, or V_NIL. Raises on a circular list. */
val_t ex_stx_list(val_t v, val_t *tail);
/* v with sc added (flip: added if absent, removed if present). */
val_t ex_scope(val_t v, Scope *sc, bool flip);
/* Syntax as syntax-case code sees it: data with each symbol an identifier. */
val_t ex_unwrap(val_t v);
/* A template constant: ex_unwrap, and without the binding scopes of the
 * transformer's own code. */
val_t ex_prune(val_t v);
/* ex_prune, adding the scopes it drops to *dropped (a template compiled
 * now: the .scc cache keeps what it dropped). */
val_t ex_prune_record(val_t v, ScopeSet **dropped);
/* ex_unwrap, dropping exactly the scopes in drop (a template compiled from
 * a .scc cache: g_prune_lo means nothing for scopes made by a load). */
val_t ex_prune_only(val_t v, ScopeSet *drop);
/* syntax->datum. */
val_t ex_strip(val_t v);
/* What identifier id refers to (see expand.c, resolve). */
val_t ex_resolve(val_t id);

/* ---- Derived forms (derived.c) ---- */

/* The core forms that the derived form (head . ops) means, ops its
 * expanded operands; V_FALSE if head is not a derived form this file
 * rewrites, or ops are malformed. src: the form's source word. */
val_t dv_lower(val_t head, val_t ops, uint32_t src);
/* Raises the error for the derived form (head . ops), ops as written,
 * that dv_lower or the expander could not take. */
__attribute__((noreturn)) void dv_malformed(val_t head, val_t ops);
bool dv_is_derived(val_t head);   /* a form derived.c lowers (named let aside) */

/* ---- syntax-rules (rules.c) ---- */

typedef struct SrMacro SrMacro;

/* The macro a (syntax-rules ...) transformer defines, named name (a
 * symbol, for errors); NULL if spec is not a syntax-rules form (then it
 * is a procedure's expression). */
SrMacro *sr_parse(val_t spec, val_t name);
/* The expansion of use (a syntax object, the whole form, the macro's
 * introduction scope already added): the template of the first rule that
 * matches, before the introduction scope is flipped. Raises if none does. */
val_t    sr_apply(SrMacro *m, val_t use);
val_t    sr_macro_spec(const SrMacro *m, val_t *name);   /* what sr_parse was given */

/* ---- syntax-case (rules.c, piece 2c) ---- */

/* A syntax-case pattern, matched whole (the keyword position too); lits:
 * the literals' symbols. NULL if malformed. */
typedef struct ScPattern ScPattern;
ScPattern *sc_pattern(val_t pat, val_t lits);
uint32_t   sc_pattern_nvars(const ScPattern *p);
val_t      sc_pattern_id(const ScPattern *p, uint32_t i);      /* its identifier, as written */
uint32_t   sc_pattern_depth(const ScPattern *p, uint32_t i);   /* its ellipses */
/* The values of the variables in order, as a list, or V_FALSE. input: a
 * syntax object. */
val_t      sc_match(const ScPattern *p, val_t input);
val_t      sc_pattern_src(const ScPattern *p, val_t *lits);   /* what sc_pattern was given */

/* A (syntax template): pvar gives the pattern variable binding an
 * identifier resolves to, or V_FALSE; depth_of a binding's ellipses. NULL
 * if malformed. */
typedef struct ScTemplate ScTemplate;
ScTemplate *sc_template(val_t tmpl, val_t (*pvar)(val_t id), uint32_t (*depth_of)(val_t binding));
/* The same, from a .scc cache: its constants drop exactly the scopes in
 * drop, what the template dropped when it was first compiled. */
ScTemplate *sc_template_replay(val_t tmpl, val_t (*pvar)(val_t id), uint32_t (*depth_of)(val_t binding),
                               ScopeSet *drop);
/* The scopes the template's constants dropped (an empty set if none). */
ScopeSet   *sc_template_dropped(const ScTemplate *t);
uint32_t    sc_template_nvars(const ScTemplate *t);
val_t       sc_template_bind(const ScTemplate *t, uint32_t i);
/* The template itself if it holds no pattern variable and no ellipsis, else V_VOID. */
val_t       sc_template_const(const ScTemplate *t);
/* The syntax object the template builds from the variables' values. */
val_t       sc_build(const ScTemplate *t, int nvals, const val_t *vals);
val_t       sc_build_stx(const ScTemplate *t, int nvals, const val_t *vals);   /* the same, as syntax */
val_t       sc_template_src(const ScTemplate *t);   /* what sc_template was given */

/* Two bindings are the same (free-identifier=? of the identifiers that
 * resolve to them). */
bool     ex_same_binding(val_t a, val_t b);

/* What a (syntax-rules . #<cptr>) binding points to (expand.c). */
typedef struct {
    SrMacro  *m;         /* a syntax-rules macro, or NULL */
    val_t     proc;      /* else a transformer procedure (2c) */
    ScopeSet *def_set;   /* the scopes of the name where it was defined: plain data in the output gets them */
    bool      direct;    /* proc takes and gives syntax as it is (see direct_spec) */
    val_t     name;
    val_t     out;       /* proc's expression, expanded (for the compiler); V_FALSE if none */
} MacroB;

/* CPtr.hdr.flags of the expander's pointers: what each is, for the .scc
 * cache (persist.c). 0: one the cache does not write. */
#define XCPTR_PATTERN  1u   /* a ScPattern, quoted into syntax-case output */
#define XCPTR_TEMPLATE 2u   /* a ScTemplate, likewise */
#define XCPTR_MACRO    3u   /* a MacroB, in a (syntax-rules . #<cptr>) binding */
#define XCPTR_DIRECT   4u   /* a direct macro's MacroB, quoted only to be compared (prim_build_direct) */
#define XCPTR_PATTERN_LAZY  5u   /* an XLazy: a pattern read from a cache, compiled at first use */
#define XCPTR_TEMPLATE_LAZY 6u   /* an XLazy: a template likewise */

/* A pattern or template read from a .scc cache (expand/persist.c): its
 * source, compiled the first time a match or build needs it. Most
 * macros a cached library defines are never expanded in a run whose
 * program is cached too. */
typedef struct {
    void *done;   /* the ScPattern or ScTemplate once compiled; published by CAS */
    val_t src;
    val_t lits;   /* a pattern's literals */
    ScopeSet *drop;   /* a template's: the scopes its constants drop */
} XLazy;

/* expand.c, for persist.c */
void        ex_init(void);
val_t       ex_pv_tag(void);
val_t       ex_env_tag(void);
int         ex_core_count(void);
Scope      *ex_env_scope(val_t env);
ScopeSet   *ex_top_set(void);
MacroB     *ex_new_macro(val_t name, ScopeSet *def_set);
val_t       ex_cptr(void *p, uint32_t kind);
ScTemplate *ex_template(val_t tmpl);   /* sc_template, pattern variables resolved here */
/* The compiled pattern or template a quoted pointer holds, compiling an
 * XLazy one now (a damaged cache's source raises the compiler's error). */
const ScPattern  *ex_pattern_of(val_t cptr);
const ScTemplate *ex_template_of(val_t cptr);
val_t       ex_prim(int i);            /* V_FALSE past the last */
#define EX_N_PRIMS 6

#endif /* CURRY_EXPAND_INTERNAL_H */
