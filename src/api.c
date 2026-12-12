/*
 * api.c — public C embedding API (curry_* functions declared in include/curry.h)
 *
 * These are thin wrappers around internal Curry types and functions.
 * They live in curry_core so that dynamically-loaded modules resolve them
 * from the main binary (via --export-dynamic), sharing one symbol table.
 */

#include "curry.h"
#include "value.h"
#include "object.h"
#include "symbol.h"
#include "numeric.h"
#include "eval.h"
#include "vm.h"
#include "builtins.h"
#include "gc.h"
#include "port.h"
#include <string.h>
#include <stdarg.h>
#include <stddef.h>
#include <alloca.h>
#include <math.h>

/* ---- Value constructors ---- */

curry_val curry_make_fixnum(intptr_t n)  { return vfix(n); }
curry_val curry_make_float(double d)     { return num_make_float(d); }
curry_val curry_make_bool(bool b)        { return b ? V_TRUE : V_FALSE; }
curry_val curry_make_char(uint32_t cp)   { return vchr(cp); }
curry_val curry_nil(void)               { return V_NIL; }
curry_val curry_void(void)              { return V_VOID; }
curry_val curry_eof(void)               { return V_EOF; }

curry_val curry_make_string_n(const char *s, uint32_t len) {
    String *str = (String *)gc_alloc_atomic(sizeof(String) + len + 1);
    str->hdr.type = T_STRING; str->hdr.flags = 0;
    str->ilen = len; str->hash = 0; str->orig_cap = len; str->ext = NULL;
    memcpy(str->data, s, len);
    str->data[len] = '\0';
    return vptr(str);
}

curry_val curry_make_string(const char *s) {
    return curry_make_string_n(s, (uint32_t)strlen(s));
}

curry_val curry_make_symbol(const char *s) {
    return sym_intern_cstr(s);
}

curry_val curry_make_pair(curry_val car, curry_val cdr) {
    return scm_cons(car, cdr);
}

/* Mirrors src/builtins.c's prim_values: argc==1 returns the value itself
 * (a single value isn't wrapped), so callers into e.g. call-with-values
 * see the plain value, matching R7RS's own `values` semantics. */
curry_val curry_make_values(int argc, curry_val *argv) {
    if (argc == 1) return argv[0];
    Values *mv = (Values *)gc_alloc_obj(sizeof(Values) + (size_t)argc * sizeof(val_t));
    mv->hdr.type = T_VALUES;
    mv->hdr.flags = 0;
    mv->count = (uint32_t)argc;
    for (int i = 0; i < argc; i++) mv->vals[i] = argv[i];
    return vptr(mv);
}

/* ---- Value predicates ---- */

bool curry_is_fixnum(curry_val v)    { return vis_fixnum(v); }
bool curry_is_float(curry_val v)     { return vis_flonum(v); }
bool curry_is_bool(curry_val v)      { return vis_bool(v); }
bool curry_is_char(curry_val v)      { return vis_char(v); }
bool curry_is_string(curry_val v)    { return vis_string(v); }
bool curry_is_symbol(curry_val v)    { return vis_symbol(v); }
bool curry_is_pair(curry_val v)      { return vis_pair(v); }
bool curry_is_nil(curry_val v)       { return vis_nil(v); }
bool curry_is_void(curry_val v)      { return vis_void(v); }
bool curry_is_eof(curry_val v)       { return vis_eof(v); }
bool curry_is_procedure(curry_val v)  { return vis_proc(v); }
bool curry_is_vector(curry_val v)     { return vis_vector(v); }
bool curry_is_bytevector(curry_val v) { return vis_bytes(v); }
bool curry_is_true(curry_val v)      { return vis_true(v); }
bool curry_is_error(curry_val v)     { return vis_error(v); }
/* True for any numeric-tower value — fixnum/flonum/bignum/rational/
 * complex/etc, not just the fixnum/flonum cases curry_is_fixnum/
 * curry_is_float already cover — so a module can detect "this is some
 * kind of number I should convert with curry_number_to_double" without
 * needing its own type predicates for every numeric-tower type. */
bool curry_is_number(curry_val v)    { return vis_number(v); }
/* Convert any numeric-tower value to its closest double, e.g. a bignum
 * or exact rational a module has no way to introspect through the rest
 * of this API. Lossy where the exact value doesn't fit a double exactly
 * (same tradeoff as Scheme's own exact->inexact). Returns NAN if v isn't
 * a number, rather than raising: every other accessor in this header
 * (curry_fixnum, curry_float, curry_car/curry_cdr, etc.) assumes the
 * caller already checked the type and is unsafe on a mismatch, except
 * curry_error itself, which is self-documenting (its name says so, and
 * it's declared noreturn). A second raising function that looks like an
 * ordinary accessor would be a surprise here — worse, raising means a
 * longjmp through Curry's exception machinery, which is fine from
 * Scheme-evaluation context but takes down the whole process if called
 * from embedder C with no handler installed (scm_raise_val falls through
 * to abort()). Check curry_is_number(v) first if you need to distinguish
 * "wasn't a number" from a legitimate NaN input. */
double curry_number_to_double(curry_val v) {
    if (!vis_number(v)) return NAN;
    return num_to_double(v);
}
const char *curry_error_message(curry_val v) {
    if (!vis_error(v)) return NULL;
    val_t msg = as_err(v)->message;
    return vis_string(msg) ? str_data(as_str(msg)) : NULL;
}

/* ---- Value accessors ---- */

intptr_t    curry_fixnum(curry_val v)  { return vunfix(v); }
double      curry_float(curry_val v)   { return vis_fixnum(v) ? (double)vunfix(v) : vfloat(v); }
bool        curry_bool(curry_val v)    { return v != V_FALSE; }
uint32_t    curry_char(curry_val v)    { return vunchr(v); }
const char *curry_string(curry_val v)  { return str_data(as_str(v)); }
uint32_t    curry_string_length(curry_val v) { return str_len(as_str(v)); }
const char *curry_symbol(curry_val v)  { return sym_cstr(v); }
curry_val   curry_car(curry_val v)     { return vcar(v); }
curry_val   curry_cdr(curry_val v)     { return vcdr(v); }

/* ---- Calling Scheme from C ---- */

curry_val curry_apply(curry_val proc, int argc, curry_val *argv) {
    val_t args = V_NIL;
    for (int i = argc - 1; i >= 0; i--)
        args = scm_cons(argv[i], args);
    return apply(proc, args);
}

/* ---- VM state save/restore ---- */

void curry_vm_state_save(CurryVMState *s) {
    s->sp             = (void *)vm->sp;
    s->frame_count    = vm->frame_count;
    s->open_upvalues  = (void *)vm->open_upvalues;
}

void curry_vm_state_restore(const CurryVMState *s) {
    vm_close_upvalues((val_t *)s->sp);   /* see vm_close_upvalues in vm.c */
    vm->sp            = (val_t *)s->sp;
    vm->frame_count   = s->frame_count;
    vm_relax_landing();
}

void *curry_vm_sp(void) { return (void *)vm->sp; }

/* ---- Error handling ---- */

void curry_error(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    scm_raise(V_FALSE, "%s", buf);
}

/* ---- Vector ---- */

curry_val curry_make_vector(uint32_t len, curry_val fill) {
    Vector *v = CURRY_NEW_FLEX(Vector, len);
    v->hdr.type = T_VECTOR; v->hdr.flags = 0; v->len = len;
    for (uint32_t i = 0; i < len; i++) v->data[i] = fill;
    return vptr(v);
}

uint32_t  curry_vector_length(curry_val v)              { return as_vec(v)->len; }
curry_val curry_vector_ref(curry_val v, uint32_t i)     { return as_vec(v)->data[i]; }
void      curry_vector_set(curry_val v, uint32_t i, curry_val val) {
    as_vec(v)->data[i] = val;
}

/* ---- Bytevector ---- */

curry_val curry_make_bytevector(uint32_t len, uint8_t fill) {
    Bytevector *b = CURRY_NEW_FLEX_ATOM(Bytevector, len);
    b->hdr.type = T_BYTEVECTOR; b->hdr.flags = 0; b->len = len;
    memset(b->data, fill, len);
    return vptr(b);
}

uint32_t curry_bytevector_length(curry_val v)                  { return as_bytes(v)->len; }
uint8_t  curry_bytevector_ref(curry_val v, uint32_t i)         { return as_bytes(v)->data[i]; }
void     curry_bytevector_set(curry_val v, uint32_t i, uint8_t b) {
    as_bytes(v)->data[i] = b;
}
const uint8_t *curry_bytevector_data(curry_val v)              { return as_bytes(v)->data; }

/* ---- Numeric tower ---- */

curry_val curry_make_complex(curry_val real, curry_val imag) {
    if (!num_is_complex_part(real) || !num_is_complex_part(imag))   /* #513 */
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "curry_make_complex: the parts must be real numbers");
    return num_make_complex(real, imag);
}

curry_val curry_make_quaternion(double a, double b, double c, double d) {
    return num_make_quat(a, b, c, d);
}

curry_val curry_make_octonion(const double e[8]) {
    return num_make_oct(e);
}

/* ---- Ports ---- */

curry_val curry_make_port_from_fd(int fd, bool output, bool binary) {
    int flags = (output ? PORT_OUTPUT : PORT_INPUT) | (binary ? PORT_BINARY : 0);
    return port_wrap_fd(fd, flags);
}

/* Extract the underlying OS file descriptor from a file-backed port (not
 * a string port). Needed by callers that want to poll/select on a port's
 * readiness (e.g. socket-ready? in (curry network)) without curry itself
 * needing to know about select()/poll() at the port layer. Returns -1 for
 * a string port or a closed port. */
int curry_port_fd(curry_val port) {
    if (!vis_port(port)) return -1;
    Port *p = as_port(port);
    if ((p->flags & PORT_STRING) || (p->flags & PORT_CLOSED) || !p->u.fp) return -1;
    return fileno(p->u.fp);
}

bool curry_port_buffered_input(curry_val port) {
    return port_buffered_input((val_t)port);
}

curry_val curry_make_port_from_file(FILE *fp, bool output, bool binary) {
    int flags = (output ? PORT_OUTPUT : PORT_INPUT) | (binary ? PORT_BINARY : 0);
    return port_wrap_file_owned(fp, flags);
}

bool curry_is_port(curry_val v) { return vis_port(v); }

int curry_port_read_byte(curry_val port) {
    if (!vis_port(port)) return -1;
    return port_read_byte((val_t)port);
}

void curry_port_write_byte(curry_val port, uint8_t b) {
    if (!vis_port(port)) return;
    port_write_byte((val_t)port, b);
}

void curry_port_write_string(curry_val port, const char *s) {
    if (!vis_port(port)) return;
    port_write_string((val_t)port, s, (uint32_t)strlen(s));
}

void curry_gc_thread_park(void)   { gc_thread_park(); }
void curry_gc_thread_unpark(void) { gc_thread_unpark(); }

/* ---- List helpers ---- */

curry_val curry_list(int n, ...) {
    va_list ap;
    va_start(ap, n);
    curry_val *tmp = (curry_val *)alloca((size_t)n * sizeof(curry_val));
    for (int i = 0; i < n; i++) tmp[i] = va_arg(ap, curry_val);
    va_end(ap);
    curry_val r = V_NIL;
    for (int i = n - 1; i >= 0; i--) r = scm_cons(tmp[i], r);
    return r;
}
