#ifndef CURRY_EXPAND_EXPAND_H
#define CURRY_EXPAND_EXPAND_H

/*
 * The new expander (docs/thoughts/expander-design-2026-12-27.md), behind
 * CURRY_EXPANDER=new until piece 5 makes it the only one.
 *
 * Piece 2a: core forms, bodies with internal definitions, and the renaming
 * of every local variable to a fresh uninterned symbol that prints as its
 * source name. The forms the compiler still handles itself (cond, case, do,
 * named let, guard, define-record-type, the CAS forms ...) are passed
 * through with their parts expanded, by their shape (decision P1 = A).
 * Macro definitions and macro uses still go to the old expander, which the
 * compiler runs on this output; 2b moves them here.
 */

#include "../object.h"
#include <stdbool.h>

/* True when CURRY_EXPANDER=new (read once). */
bool  expand_enabled(void);

/* One top-level form (of a script, the REPL, eval or a library body) as the
 * compiler takes it: core forms with renamed locals. */
val_t expand_toplevel(val_t form);

#endif /* CURRY_EXPAND_EXPAND_H */
