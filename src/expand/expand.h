#ifndef CURRY_EXPAND_EXPAND_H
#define CURRY_EXPAND_EXPAND_H

/*
 * The expander (docs/thoughts/expander-design-2026-12-27.md), on sets of
 * scopes. It expands every macro use and definition, and renames every
 * local variable to a fresh uninterned symbol that prints as its source
 * name. The forms the compiler still handles itself (cond, case, do, named
 * let, guard, define-record-type, the CAS forms ...) are passed through
 * with their parts expanded, by their shape (decision P1 = A).
 */

#include <stddef.h>
#include "../object.h"
#include <stdbool.h>

/* One top-level form (of a script, the REPL, eval or a library body) as the
 * compiler takes it: core forms with renamed locals. */
val_t expand_toplevel(val_t form);
/* One expansion step of form, a top-level macro use, as plain data: a name
 * the macro introduced and a core form in the output binds is a fresh
 * symbol printing as written (macroexpand, 2f). *expanded: false (form
 * returned as it is) if form is not a use of this expander's macro. */
val_t expand_macroexpand_1(val_t form, bool *expanded);
/* Defines %expander-transformer, which the output of a top-level procedural
 * define-syntax calls (expand.c). */
void  expand_register(val_t env);

/* For the syntax procedures (syntax_case.c), on the new expander's syntax
 * objects (T_STX). The identifiers given are T_STX identifiers. */
val_t expand_syntax_to_datum(val_t v);             /* strips T_STX anywhere in v */
val_t expand_datum_to_syntax(val_t ctx, val_t d);  /* d with ctx's scopes */
bool  expand_bound_identifier_eq(val_t a, val_t b);
bool  expand_free_identifier_eq(val_t a, val_t b);
val_t expand_temporary(void);                      /* a fresh identifier */

/* A transformer expression this expander already evaluated: its procedure,
 * once (the compiler's compile-time evaluation takes it). */
bool   expand_take_transformer(val_t expr, val_t *out);
/* A derived form (head . operands) as the core forms it means (derived.c),
 * or V_FALSE if its operands are malformed. The compiler lowers
 * case-lambda with it, so both expanders give the same code. */
val_t dv_lower(val_t head, val_t ops, uint32_t src);

/* Piece 3 (#1028): the core form names an import can rename, prefix or a
 * library re-export, i from 0 while it gives a symbol (V_FALSE for one
 * that is not for programs, such as %guard-reraise), and the value such a
 * name is bound to: a macro whose binding here is the form (and whose
 * transformer, called as a procedure, puts back the English name). name is an
 * English or Akkadian form name; V_FALSE if it is not one. */
val_t expand_core_form_name(int i);
val_t expand_form_alias(val_t name);
/* Around one compile: the transformers it did not take are dropped, and a
 * macro procedure the expander was running is not taken as run by it. */
typedef struct { size_t n; void *direct, *prev_unit, *unit; int depth, xform; } ExpandMark;
ExpandMark expand_mark(void);
void       expand_done(ExpandMark mark);

#endif /* CURRY_EXPAND_EXPAND_H */
