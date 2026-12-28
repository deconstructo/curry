#ifndef CURRY_SYMBOL_H
#define CURRY_SYMBOL_H

/*
 * Symbol interning table.
 *
 * Every unique symbol name maps to a unique heap address, so symbol
 * equality is O(1) pointer comparison (eq?).  The table is a GC-rooted
 * open-addressing hash map that grows as needed.
 *
 * Pre-interned symbols for all R7RS special forms and the actor primitives
 * are available as global val_t variables after sym_init().
 */

#include "value.h"
#include <stdint.h>
#include <stdbool.h>

void       sym_init(void);
val_t      sym_intern(const char *name, uint32_t len);
val_t      sym_intern_cstr(const char *name);
const char *sym_cstr(val_t sym);   /* NUL-terminated name */
uint32_t   sym_len(val_t sym);

/* An uninterned symbol: a fresh symbol that is eq? to no other, whatever its
 * name. The name is kept for printing (display, write and error messages print
 * it as it is), so two uninterned symbols can print the same and still differ.
 * Unlike an interned symbol it is collected when nothing refers to it. Made by
 * gensym, and by the expander for the variables it renames
 * (docs/thoughts/expander-design-2026-12-27.md, section 3.3). */
/* Bits of a symbol's hdr.flags. 0x1 is SYM_BOUND_LOCAL (compiler_internal.h) and
 * 0x2 is SYM_DEFINED_GLOBAL (compiler.c); both are set on interned symbols as
 * the compiler meets them. */
#define SYM_UNINTERNED 0x4u
/* 0x8: bound by the new expander in a scope other than the top-level one
 * (expand/scope.c); a symbol without it resolves through that scope alone. */
#define SYM_SCOPE_BOUND 0x8u
/* 0x10: made by the new expander for a local it renamed (expand/expand.c).
 * Uninterned, and made only by expanding the code that names it, so a
 * .scc file can keep it (scc.c, CTAG_RENAMED), which it cannot for a
 * gensym. */
#define SYM_RENAMED 0x10u
val_t      sym_make_uninterned(const char *name, uint32_t len);
bool       sym_is_interned(val_t sym);

/* ---- Pre-interned special-form symbols ---- */
extern val_t
    /* core */
    S_QUOTE, S_QUASIQUOTE, S_UNQUOTE, S_UNQUOTE_SPLICING,
    S_SYNTAX, S_QUASISYNTAX, S_UNSYNTAX, S_UNSYNTAX_SPLICING,
    S_DEFINE, S_DEFINE_SYNTAX, S_DEFINE_VALUES, S_DEFINE_RECORD_TYPE,
    S_LAMBDA, S_IF, S_BEGIN, S_SET,
    S_LET, S_LET_STAR, S_LETREC, S_LETREC_STAR,
    S_LET_VALUES, S_LET_STAR_VALUES,
    S_LET_SYNTAX, S_LETREC_SYNTAX, S_SYNTAX_RULES, S_SYNTAX_CASE, S_WITH_SYNTAX,
    S_AND, S_OR, S_NOT, S_COND, S_CASE, S_WHEN, S_UNLESS, S_DO,
    S_DELAY, S_DELAY_FORCE, S_MAKE_PROMISE,
    S_PARAMETERIZE, S_GUARD, S_INCLUDE, S_INCLUDE_CI, S_SYNTAX_ERROR, S_COND_EXPAND,
    S_VALUES, S_CALL_WITH_VALUES, S_CALL_CC, S_CALL_WITH_CC,
    S_WITH_EXCEPTION_HANDLER, S_GUARD_WEH, S_GUARD_RERAISE, S_GUARD_EQ, S_GUARD_CALL_CC,
    /* module system */
    S_DEFINE_LIBRARY, S_LIBRARY, S_IMPORT, S_EXPORT,
    S_ONLY, S_EXCEPT, S_RENAME, S_PREFIX, S_DEFINED_P, S_FOR,
    /* R6RS record syntax */
    S_FIELDS, S_MUTABLE, S_IMMUTABLE,
    /* syntax helpers */
    S_ELSE, S_ARROW, S_DOT, S_REST,
    /* actor primitives */
    S_SPAWN, S_SEND, S_RECEIVE, S_SELF, S_LINK, S_MONITOR,
    S_CASE_LAMBDA,
    /* common identifiers */
    S_ERROR, S_FILE_ERROR, S_READ_ERROR,
    /* stable machine-legible error codes — docs/reference/error-codes.md */
    EC_WRONG_TYPE_ARGUMENT, EC_WRONG_NUMBER_OF_ARGUMENTS, EC_UNBOUND_VARIABLE,
    EC_NOT_A_PROCEDURE, EC_DIVISION_BY_ZERO, EC_INDEX_OUT_OF_RANGE, EC_STACK_OVERFLOW,
    EC_INTERRUPTED, EC_HANDLER_RETURNED, EC_CONTINUATION_EXPIRED, EC_MODULE_NOT_FOUND,
    S_APPLY, S_MAP, S_FOR_EACH,
    /* symbolic / CAS */
    S_SYMBOLIC,
    S_DEFINE_RULE, S_DEFINE_RULESET, S_RULE_ARROW, S_KW_WHEN, S_UNDERSCORE,
    S_DEFINE_ALGEBRA, S_WITH_ASSUMPTIONS,
    S_KW_COMMUTATIVE, S_KW_ASSOCIATIVE, S_KW_IDENTITY, S_KW_ABSORBING, S_KW_RELATIONS,
    /* runtime profiling */
    S_EVAL_PROFILER, S_GC_PROFILER;

#endif /* CURRY_SYMBOL_H */
