#ifndef CURRY_SYNTAX_CASE_H
#define CURRY_SYNTAX_CASE_H

/*
 * syntax_case.h -- the procedures a syntax-case transformer calls on syntax
 * objects: syntax->datum, datum->syntax, identifier?, bound-identifier=?,
 * free-identifier=?, generate-temporaries and syntax-violation.
 *
 * The forms themselves (syntax-case, syntax, quasisyntax, with-syntax) and
 * the syntax objects (T_STX, sets of scopes) are the expander's
 * (src/expand/, docs/thoughts/expander-design-2026-12-27.md). A plain
 * symbol is an identifier too, with no scopes, as data a transformer
 * builds by hand.
 */

#include "value.h"

void syntax_case_register(val_t env);

#endif /* CURRY_SYNTAX_CASE_H */
