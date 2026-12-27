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
/* syntax->datum. */
val_t ex_strip(val_t v);
/* What identifier id refers to (see expand.c, resolve). */
val_t ex_resolve(val_t id);

/* ---- Derived forms (derived.c) ---- */

/* The core forms that the derived form (head . ops) means, ops its
 * expanded operands; V_FALSE if head is not a derived form this file
 * rewrites, or ops are malformed. src: the form's source word. */
val_t dv_lower(val_t head, val_t ops, uint32_t src);

/* ---- syntax-rules (rules.c) ---- */

typedef struct SrMacro SrMacro;

/* The macro a (syntax-rules ...) transformer defines, named name (a
 * symbol, for errors); NULL if spec is not a syntax-rules form this
 * expander takes (the old expander then handles the macro). */
SrMacro *sr_parse(val_t spec, val_t name);
/* The expansion of use (a syntax object, the whole form, the macro's
 * introduction scope already added): the template of the first rule that
 * matches, before the introduction scope is flipped. Raises if none does. */
val_t    sr_apply(SrMacro *m, val_t use);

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

/* A (syntax template): pvar gives the pattern variable binding an
 * identifier resolves to, or V_FALSE; depth_of a binding's ellipses. NULL
 * if malformed. */
typedef struct ScTemplate ScTemplate;
ScTemplate *sc_template(val_t tmpl, val_t (*pvar)(val_t id), uint32_t (*depth_of)(val_t binding));
uint32_t    sc_template_nvars(const ScTemplate *t);
val_t       sc_template_bind(const ScTemplate *t, uint32_t i);
/* The template itself if it holds no pattern variable and no ellipsis, else V_VOID. */
val_t       sc_template_const(const ScTemplate *t);
/* The syntax object the template builds from the variables' values. */
val_t       sc_build(const ScTemplate *t, int nvals, const val_t *vals);
val_t       sc_build_stx(const ScTemplate *t, int nvals, const val_t *vals);   /* the same, as syntax */

/* Two bindings are the same (free-identifier=? of the identifiers that
 * resolve to them). */
bool     ex_same_binding(val_t a, val_t b);

#endif /* CURRY_EXPAND_INTERNAL_H */
