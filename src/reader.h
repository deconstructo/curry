#ifndef CURRY_READER_H
#define CURRY_READER_H

/*
 * S-expression reader for Curry Scheme (R7RS §7.1).
 *
 * Reads from any port.  Supports:
 *   - Atoms: booleans, numbers, characters, strings, symbols
 *   - Lists and dotted pairs
 *   - Vectors: #(...)
 *   - Bytevectors: #u8(...)
 *   - Quote shorthands: ' ` , ,@
 *   - Block comments: #| ... |#
 *   - Datum comments: #;
 *   - #true / #false
 *   - Exact/inexact prefixes: #e #i #b #o #d #x
 *
 * Returns V_EOF when input is exhausted.
 * Raises a read error (via scm_error) on malformed input.
 */

#include "value.h"
#include <stdbool.h>

/* Parse a number from a string (used by builtins string->number) */
val_t parse_number(const char *s, int radix, bool exact_force, bool inexact_force);
val_t parse_number_prefixed(const char *s, int radix);

/* Read one datum from port.  Returns the value or V_EOF. */
val_t scm_read(val_t port);
/* As scm_read, for source the compiler will see: lists are source pairs
 * that carry their elements' lines (object.h, SrcPair). */
val_t scm_read_source(val_t port);

/* Line the most recent scm_read() call's datum started on (1-based).
   Valid immediately after scm_read() returns; used by the compiler to
   stamp backtrace line numbers on freshly-read top-level forms. */
extern CURRY_THREAD_LOCAL int g_reader_last_line;

/* Read from a C string (convenience) */
val_t scm_read_cstr(const char *src);

/* True if the cuneiform token s is an Akkadian special-form or procedure
 * name (so the reader returns a symbol, not a sexagesimal number): 𒁹 and
 * 𒌋, for instance, are both numerals and the words for define and and. */
bool reader_is_akkadian_cuneiform(const char *s);

/* Read all datums from port into a list (used for file loading) */
val_t scm_read_all(val_t port);

#endif /* CURRY_READER_H */
