/*
 * builtins_r6rs.c: builtins from R6RS that are not in R7RS (small or large).
 *
 * Each procedure names its R6RS library. See the list of files in builtins.h.
 */
#include "builtins_internal.h"
#include "gc.h"

/* port-position: exact byte offset into the port's own backing store.
 * String/bytevector ports (PORT_STRING) track this via TWO different
 * fields depending on direction, not one shared "position" -- u.str.pos
 * is exclusively the input read cursor (port_read_char/-byte advance
 * it; never touched by a write); an output port instead grows
 * u.str.len as content is appended and leaves pos permanently at 0
 * (confirmed by reading port_write_char/port_write_string directly,
 * not assumed -- an earlier version of this function used pos
 * unconditionally and silently reported 0 for every output-port
 * write). File-backed ports use ftell(3) -- #f (not -1, an ordinary
 * Scheme integer that could be silently mistaken for a real position)
 * on any stream ftell can't answer for (pipes, ttys, sockets), rather
 * than raising -- "position isn't meaningful for this port" is a
 * legitimate, expected answer here, not an error.
 *
 * A closed FILE*-backed port must be checked before touching u.fp at
 * all: port_close (src/port.c) fclose()s the stream and sets u.fp to
 * NULL for any non-std-stream port, but leaves PORT_STRING-flagged
 * ports' union member untouched and never changes the object's own
 * type tag -- port? still says true, so nothing upstream filters a
 * closed port out before it reaches here. Calling ftell/fileno on a
 * NULL FILE* segfaults (found by independent code review, confirmed
 * live: closing a file port then calling port-position on it crashed
 * the process -- directly reachable through ordinary
 * (srfi 279) inspect-properties, no unsafe/FFI needed). #f for a
 * closed port is the same "not meaningful here" answer already used
 * for the ftell-fails and no-fd-at-all cases, not a new convention. */
static val_t prim_port_position(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_port(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "port-position: not a port");
    Port *p = as_port(av[0]);
    if (p->flags & PORT_STRING)
        return vfix((intptr_t)(p->flags & PORT_OUTPUT ? p->u.str.len : p->u.str.pos));
    if ((p->flags & PORT_CLOSED) || !p->u.fp) return V_FALSE;
    long pos = ftell(p->u.fp);
    return pos >= 0 ? vfix((intptr_t)pos) : V_FALSE;
}

/* ---- Generic record introspection ((rnrs records inspection) naming) ----
 * define-record-type only ever hands out a type-specific predicate/
 * accessor set (e.g. %record-pred? closed over one particular RTD); there
 * was previously no way for Scheme code to ask "is this any record at
 * all" or "what type/fields does this record have" without already
 * knowing the RTD ahead of time. These four are read-only, type-checked
 * the same way %record-ref/%record-set! are (builtins.c), and back SRFI-279's
 * record-properties/rtd-* inspection. */
static val_t prim_record_p(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    return vbool(vis_record(av[0]));
}

static val_t prim_record_rtd(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!vis_record(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "record-rtd: not a record");
    return vptr(as_rec(av[0])->rtd);
}

static val_t prim_record_type_name(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!vis_rtd(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "record-type-name: not a record type");
    return vunptr(RecordType, av[0])->name;
}

/* As R6RS says: a vector of the type's own field names, without the
 * parent's (#846). field_names holds the parent's fields first. */
static val_t prim_record_type_field_names(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!vis_rtd(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "record-type-field-names: not a record type");
    RecordType *rtd = vunptr(RecordType, av[0]);
    uint32_t n = rtd->nfields - rtd->nparent;
    Vector *v = CURRY_NEW_FLEX(Vector, n);
    v->hdr.type = T_VECTOR; v->hdr.flags = 0; v->len = n;
    for (uint32_t i = 0; i < n; i++) v->data[i] = rtd->field_names[rtd->nparent + i];
    return vptr(v);
}

/* The parent record type, or #f. */
static val_t prim_record_type_parent(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!vis_rtd(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "record-type-parent: not a record type");
    return vunptr(RecordType, av[0])->parent;
}

/* ---- (rnrs arithmetic bitwise) ----
 * The names R7RS-large shares (bitwise-not, -and, -ior, -xor) are in
 * builtins_r7rs.c; the arithmetic is in numeric.c (num_bit_field, ...).
 *
 * An index (a bit number, start, end) is an exact non-negative integer. One
 * beyond the fixnum range (2^61) is refused as index-out-of-range, except by
 * bitwise-bit-set?, which answers from the sign: any result such an index
 * could change would be far over the size limit (NUM_MAX_BITS) anyway. */

static mp_bitcnt_t bit_index(val_t v, const char *who) {
    if (vis_fixnum(v) && vunfix(v) >= 0) return (mp_bitcnt_t)vunfix(v);
    if (vis_bignum(v) && !num_is_negative(v))
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "%s: index too large", who);
    scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: index must be a non-negative exact integer", who);
}

/* The field [start, end) given by av[1] and av[2]. */
static void bit_range(val_t *av, mp_bitcnt_t *s, mp_bitcnt_t *e, const char *who) {
    *s = bit_index(av[1], who);
    *e = bit_index(av[2], who);
    if (*s > *e) scm_raise_code(EC_INDEX_OUT_OF_RANGE, "%s: start is greater than end", who);
}

static val_t prim_bitwise_if(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    for (int i = 0; i < 3; i++) bits_need_int(av[i], "bitwise-if");
    return num_bitor(num_bitand(av[0], av[1]), num_bitand(num_bitnot(av[0]), av[2]));
}

/* For a < 0, the bitwise-not of the number of 0 bits, so the result is negative. */
static val_t prim_bitwise_bit_count(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    bits_need_int(av[0], "bitwise-bit-count");
    val_t c = num_bit_count(av[0]);
    return num_is_negative(av[0]) ? num_bitnot(c) : c;
}

static val_t prim_bitwise_first_bit_set(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    bits_need_int(av[0], "bitwise-first-bit-set");
    return num_first_bit_set(av[0]);
}

static val_t prim_bitwise_bit_set_p(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    const char *who = "bitwise-bit-set?";
    bits_need_int(av[0], who);
    if (vis_bignum(av[1]) && !num_is_negative(av[1])) return vbool(num_is_negative(av[0]));
    return vbool(num_bit_set_p(av[0], bit_index(av[1], who)));
}

/* The third argument is 0 or 1, as the R6RS erratum has it, not a source number. */
static val_t prim_bitwise_copy_bit(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    const char *who = "bitwise-copy-bit";
    bits_need_int(av[0], who);
    mp_bitcnt_t i = bit_index(av[1], who);
    if (av[2] != vfix(0) && av[2] != vfix(1))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: bit must be 0 or 1", who);
    return num_copy_bit(av[0], i, av[2] == vfix(1), who);
}

static val_t prim_bitwise_bit_field(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    const char *who = "bitwise-bit-field";
    mp_bitcnt_t s, e;
    bits_need_int(av[0], who);
    bit_range(av, &s, &e, who);
    return num_bit_field(av[0], s, e, who);
}

static val_t prim_bitwise_copy_bit_field(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    const char *who = "bitwise-copy-bit-field";
    mp_bitcnt_t s, e;
    bits_need_int(av[0], who);
    bit_range(av, &s, &e, who);
    bits_need_int(av[3], who);
    return num_copy_bit_field(av[0], s, e, av[3], who);
}

static val_t prim_bitwise_rotate_bit_field(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    const char *who = "bitwise-rotate-bit-field";
    mp_bitcnt_t s, e;
    bits_need_int(av[0], who);
    bit_range(av, &s, &e, who);
    bits_need_int(av[3], who);
    if (num_is_negative(av[3]))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: count must be non-negative", who);
    return num_rotate_bit_field(av[0], s, e, av[3], who);
}

static val_t prim_bitwise_reverse_bit_field(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    const char *who = "bitwise-reverse-bit-field";
    mp_bitcnt_t s, e;
    bits_need_int(av[0], who);
    bit_range(av, &s, &e, who);
    return num_reverse_bit_field(av[0], s, e, who);
}

static val_t bits_shift_count(val_t n, const char *who) {
    bits_need_int(n, who);
    if (num_is_negative(n)) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: count must be non-negative", who);
    return n;
}

static val_t prim_bitwise_arithmetic_shift_left(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    const char *who = "bitwise-arithmetic-shift-left";
    return bits_arith_shift(av[0], bits_shift_count(av[1], who), who);
}

static val_t prim_bitwise_arithmetic_shift_right(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    const char *who = "bitwise-arithmetic-shift-right";
    return bits_arith_shift(av[0], num_neg(bits_shift_count(av[1], who)), who);
}

void builtins_r6rs_register(val_t env) {
    /* (rnrs io ports) */
    DEF("port-position",prim_port_position,1,1);

    /* (rnrs lists): fold-left is Scheme (src/core.scm). */

    /* (rnrs records inspection) */
    DEF("record?",              prim_record_p,               1,1);
    DEF("record-rtd",           prim_record_rtd,             1,1);
    DEF("record-type-name",     prim_record_type_name,       1,1);
    DEF("record-type-field-names", prim_record_type_field_names, 1,1);
    DEF("record-type-parent",   prim_record_type_parent,     1,1);

    /* (rnrs arithmetic bitwise). bitwise-not, -and, -ior and -xor are R7RS-large
     * too, so they are in builtins_r7rs.c. */
    DEF("bitwise-if",                  prim_bitwise_if,                 3,3);
    DEF("bitwise-bit-count",           prim_bitwise_bit_count,          1,1);
    DEF("bitwise-first-bit-set",       prim_bitwise_first_bit_set,      1,1);
    DEF("bitwise-bit-set?",            prim_bitwise_bit_set_p,          2,2);
    DEF("bitwise-copy-bit",            prim_bitwise_copy_bit,           3,3);
    DEF("bitwise-bit-field",           prim_bitwise_bit_field,          3,3);
    DEF("bitwise-copy-bit-field",      prim_bitwise_copy_bit_field,     4,4);
    DEF("bitwise-rotate-bit-field",    prim_bitwise_rotate_bit_field,   4,4);
    DEF("bitwise-reverse-bit-field",   prim_bitwise_reverse_bit_field,  3,3);
    DEF("bitwise-arithmetic-shift-left",  prim_bitwise_arithmetic_shift_left,  2,2);
    DEF("bitwise-arithmetic-shift-right", prim_bitwise_arithmetic_shift_right, 2,2);
    /* The same procedures as integer-length and arithmetic-shift (builtins_r7rs.c,
     * registered first), so eq? and procedure-name see one, and one Akkadian
     * word names both. */
    env_define(env, sym_intern_cstr("bitwise-length"), env_lookup(env, sym_intern_cstr("integer-length")));
    env_define(env, sym_intern_cstr("bitwise-arithmetic-shift"), env_lookup(env, sym_intern_cstr("arithmetic-shift")));
}
