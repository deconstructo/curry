/*
 * builtins_r6rs.c: builtins from R6RS that are not in R7RS (small or large).
 *
 * Each procedure names its R6RS library. See the list of files in builtins.h.
 */
#include "builtins_internal.h"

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

static val_t prim_fold(int ac, val_t *av, void *ud) {
    /* fold-left: (proc acc element) — R6RS / standard left-fold convention */
    (void)ac;(void)ud; val_t proc=av[0], init=av[1], lst=av[2];
    scm_check_list_arg("fold-left", lst);
    while(vis_pair(lst)) { init=apply(proc,scm_cons(init,scm_cons(vcar(lst),V_NIL))); lst=vcdr(lst); }
    return init;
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

static val_t prim_record_type_field_names(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!vis_rtd(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "record-type-field-names: not a record type");
    RecordType *rtd = vunptr(RecordType, av[0]);
    val_t list = V_NIL;
    for (uint32_t i = rtd->nfields; i > 0; i--)
        list = scm_cons(rtd->field_names[i - 1], list);
    return list;
}

void builtins_r6rs_register(val_t env) {
    /* (rnrs io ports) */
    DEF("port-position",prim_port_position,1,1);

    /* (rnrs lists). One list only; R6RS allows several. */
    DEF("fold-left",prim_fold,3,3);

    /* (rnrs records inspection). record-type-field-names returns a list;
     * R6RS says a vector (#846). */
    DEF("record?",              prim_record_p,               1,1);
    DEF("record-rtd",           prim_record_rtd,             1,1);
    DEF("record-type-name",     prim_record_type_name,       1,1);
    DEF("record-type-field-names", prim_record_type_field_names, 1,1);
}
