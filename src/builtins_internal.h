#ifndef CURRY_BUILTINS_INTERNAL_H
#define CURRY_BUILTINS_INTERNAL_H

/*
 * Shared by the builtins_*.c files only; nothing else includes it.
 * builtins.h lists which file holds which builtins.
 */

#include "builtins.h"
#include "eval.h"
#include "env.h"
#include "symbol.h"
#include "numeric.h"
#include "port.h"
#include <limits.h>
#include <stdbool.h>

#define DEF(name, fn, min, max) defprim(env, name, fn, min, max)

/* A one-argument type predicate named prim_<name>. */
#define PRED1(name, test) static val_t prim_##name(int ac, val_t *av, void *ud) { (void)ac;(void)ud; return vbool(test(av[0])); }

/* Equality primitives, compared by function pointer where a procedure
 * argument selects a comparison (make-hash-table, list->set). */
val_t prim_eq(int ac, val_t *av, void *ud);
val_t prim_eqv(int ac, val_t *av, void *ud);
val_t prim_equal(int ac, val_t *av, void *ud);
val_t prim_string_eq(int ac, val_t *av, void *ud);

/* Bind a standard-port parameter for the extent of a call (builtins.c). */
typedef struct { val_t bindings; val_t port; bool close; } PortBinding;
WindFrame *bind_port(PortBinding *r, val_t param, val_t port, bool close);

/* Raise wrong-type-argument naming who unless v is an exact integer (builtins_r7rs.c). */
void bits_need_int(val_t v, const char *who);
/* arithmetic-shift: x shifted left by n, right if n < 0 (builtins_r7rs.c). */
val_t bits_arith_shift(val_t x, val_t n, const char *who);

#endif
