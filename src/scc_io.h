#ifndef CURRY_SCC_IO_H
#define CURRY_SCC_IO_H

/*
 * The .scc cache's reader and writer, for the new expander's own data
 * (src/expand/persist.c): syntax objects, scopes with their bindings,
 * compiled patterns, templates and macros. scc.c writes a constant the
 * expander owns as CTAG_EXPAND, then hands it to the expander; the
 * expander writes its parts with these, and any Scheme value inside them
 * with scc_io_const, which comes back to it for a syntax object inside.
 *
 * Reading: every count is checked against the bytes left (#518), and
 * every value is checked as the expander would check source, so that a
 * damaged or forged file is refused, never trusted.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include "value.h"

typedef struct SccIn SccIn;

bool scc_io_u8(FILE *f, uint8_t v);
bool scc_io_u32(FILE *f, uint32_t v);
bool scc_io_const(FILE *f, val_t v);
bool scc_in_u8(SccIn *f, uint8_t *v);
bool scc_in_u32(SccIn *f, uint32_t *v);
bool scc_in_const(SccIn *f, val_t *out);
bool scc_in_fits(SccIn *f, uint64_t n, size_t each);   /* n items of at least each bytes are left */

/* The environments of the library file being written or read (modules.c):
 * an index, or -1 for another; and the environment at an index. */
int      scc_io_env_index(val_t env);
uint32_t scc_io_env_count(void);
val_t    scc_io_env_at(uint32_t i);

/* ---- provided by src/expand/persist.c ---- */

/* v is one of the expander's values: a syntax object, a compiled pattern,
 * template or macro, a procedure its output calls, or a tag it binds
 * names to. */
bool  expand_persist_owns(val_t v);
/* After CTAG_EXPAND: v, or false if it cannot be written (the unit is then
 * kept as source, or the program not cached). */
bool  expand_persist_write(FILE *f, val_t v);
bool  expand_persist_read(SccIn *f, val_t *out);
/* A file's write or read begins: its scopes are numbered afresh. The
 * result must be kept in the caller's frame until expand_persist_end (the
 * collector finds the table through it). */
void *expand_persist_begin(void);
void  expand_persist_end(void);
/* The scopes, sets and objects numbered so far, and taking out those numbered after a mark
 * (a unit that is then kept as source). */
uint64_t expand_persist_mark(void);
void     expand_persist_rollback(uint64_t mark);

#endif
