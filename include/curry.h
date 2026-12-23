#ifndef CURRY_H
#define CURRY_H

/*
 * Curry Scheme — public embedding API.
 *
 * Include this header to embed Curry in a C/C++ application or to write
 * a loadable module (shared library).
 *
 * Module entry point convention:
 *
 *   #include <curry.h>
 *
 *   void curry_module_init(CurryVM *vm) {
 *       curry_define_fn(vm, "my-proc", my_proc_impl, 1, 1, NULL);
 *       curry_define_val(vm, "my-const", curry_make_fixnum(42));
 *   }
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Value type ---- */
typedef uintptr_t curry_val;

/* ---- VM handle (opaque) ---- */
typedef struct CurryVM CurryVM;

/* ---- Module init function (exported by each .so module) ---- */
typedef void (*CurryModuleInitFn)(CurryVM *vm);

/* ---- Registering bindings ---- */
typedef curry_val (*CurryFn)(int argc, curry_val *argv, void *ud);

void curry_define_fn(CurryVM *vm, const char *name, CurryFn fn,
                     int min_args, int max_args, void *ud);
void curry_define_val(CurryVM *vm, const char *name, curry_val value);
curry_val curry_vm_env(CurryVM *vm);

/* ---- Value constructors ---- */
/* n must be a fixnum: -2^61 to 2^61-1. A larger one becomes another number, so use the
 * next two for a 64-bit value that comes from outside (#924). */
curry_val curry_make_fixnum(intptr_t n);
curry_val curry_make_int64(int64_t n);
curry_val curry_make_uint64(uint64_t n);
curry_val curry_make_float(double d);
curry_val curry_make_bool(bool b);
curry_val curry_make_char(uint32_t codepoint);
curry_val curry_make_string(const char *s);    /* copies s (NUL-terminated C string) */
/* Copies exactly `len` bytes of s (which need not itself be NUL-terminated,
 * and may contain embedded NUL bytes — Curry strings are length-prefixed,
 * not NUL-terminated at the language level). Use this instead of
 * curry_make_string() whenever the source buffer's length is already
 * known and isn't guaranteed free of embedded NULs — e.g. a length-
 * prefixed wire-protocol read — so a NUL byte partway through doesn't
 * silently truncate the result. */
curry_val curry_make_string_n(const char *s, uint32_t len);
curry_val curry_make_symbol(const char *s);
curry_val curry_make_pair(curry_val car, curry_val cdr);
curry_val curry_nil(void);
curry_val curry_void(void);
curry_val curry_eof(void);

/* ---- Value accessors ---- */
bool       curry_is_fixnum(curry_val v);
/* The value of an exact integer of any size in *out; false if v is not one, or does not
 * fit 64 bits. */
bool       curry_get_int64(curry_val v, int64_t *out);
bool       curry_get_uint64(curry_val v, uint64_t *out);
bool       curry_is_float(curry_val v);
bool       curry_is_bool(curry_val v);
bool       curry_is_char(curry_val v);
bool       curry_is_string(curry_val v);
bool       curry_is_symbol(curry_val v);
bool       curry_is_pair(curry_val v);
bool       curry_is_nil(curry_val v);
bool       curry_is_void(curry_val v);
bool       curry_is_eof(curry_val v);
bool       curry_is_procedure(curry_val v);
bool       curry_is_vector(curry_val v);
bool       curry_is_bytevector(curry_val v);
bool       curry_is_true(curry_val v);
bool       curry_is_error(curry_val v);
const char *curry_error_message(curry_val v); /* NULL if message is not a string */
/* True for any numeric-tower value (fixnum/flonum/bignum/rational/
 * complex/etc), not just the fixnum/float cases curry_is_fixnum/
 * curry_is_float cover. */
bool       curry_is_number(curry_val v);
/* Convert any numeric-tower value to its closest double — for bignums/
 * rationals/etc a module has no other way to introspect through this
 * API. Lossy where the exact value doesn't fit a double exactly (same
 * tradeoff as Scheme's own exact->inexact). Returns NAN (not a raised
 * error) if v isn't a number. Check curry_is_number(v) first if you need
 * to distinguish "wasn't a number" from a legitimate NaN input. */
double     curry_number_to_double(curry_val v);

/* ---- Accessors ----
 *
 * Each accessor below checks the value's type (and an index, where it takes
 * one) and raises a Scheme error that names it when the value is wrong
 * (#762): a wrong argument that a module did not check is an error, not a
 * crash. curry_float accepts a fixnum or a flonum; use curry_number_to_double
 * for other numbers. curry_bool accepts any value.
 *
 * The error is raised like curry_error: fine inside a CurryFn or a
 * curry_apply, but in an embedding program with no Scheme handler around
 * the call it ends the process with the message.
 *
 * The _unchecked forms do no checking, as these accessors did before: use
 * them only where the type (and index) is already known, in a loop that has
 * checked, for example. A wrong value there is undefined behaviour. */
intptr_t   curry_fixnum(curry_val v);
double     curry_float(curry_val v);
bool       curry_bool(curry_val v);
uint32_t   curry_char(curry_val v);
const char *curry_string(curry_val v);    /* pointer into GC heap */
/* True byte length of a string, INCLUDING any embedded NUL bytes (Curry
 * strings are length-prefixed, not NUL-terminated at the language level —
 * `(string-length (string #\a (integer->char 0) #\b))` is 3). Modules
 * that pass a curry_string() pointer to a strlen()-based C API silently
 * truncate any string containing an embedded NUL at the first one; use
 * this length explicitly with a length-aware API instead wherever a
 * module can't rule that out. */
uint32_t   curry_string_length(curry_val v);
/* A string's bytes and their length, read together (#754). Use it wherever
 * both are needed: another thread's string-set! can give a string a new
 * buffer, and separate curry_string and curry_string_length calls may then
 * return the old pointer with the new, longer length. The bytes are
 * followed by a NUL. */
const char *curry_string_view(curry_val v, uint32_t *len_out);
const char *curry_symbol(curry_val v);
curry_val  curry_car(curry_val v);
curry_val  curry_cdr(curry_val v);

intptr_t    curry_fixnum_unchecked(curry_val v);
double      curry_float_unchecked(curry_val v);
uint32_t    curry_char_unchecked(curry_val v);
const char *curry_string_unchecked(curry_val v);
uint32_t    curry_string_length_unchecked(curry_val v);
const char *curry_symbol_unchecked(curry_val v);
curry_val   curry_car_unchecked(curry_val v);
curry_val   curry_cdr_unchecked(curry_val v);

/* ---- Calling Scheme from C ---- */
curry_val  curry_apply(curry_val proc, int argc, curry_val *argv);

/* ---- VM state save/restore (for C++ event boundaries) ----
 *
 * When curry_apply is wrapped in a setjmp exception handler (e.g. SCM_PROTECT),
 * a Scheme exception longjmps past the vm->sp restoration inside apply().
 * Save the VM state before the call and restore it in the exception handler to
 * prevent stack-pointer corruption from cascading into heap corruption.
 *
 *   CurryVMState s;
 *   curry_vm_state_save(&s);
 *   SCM_PROTECT(h, curry_apply(...), curry_vm_state_restore(&s));
 */
typedef struct {
    void *sp;
    int   frame_count;
} CurryVMState;

void curry_vm_state_save(CurryVMState *s);
void curry_vm_state_restore(const CurryVMState *s);
void *curry_vm_sp(void);  /* diagnostic: current vm->sp value */

/* ---- Error handling ---- */
/* Call from within a CurryFn to raise an error */
void curry_error(const char *fmt, ...) __attribute__((noreturn));

/* ---- Vector / bytevector ---- */
curry_val  curry_make_vector(uint32_t len, curry_val fill);
uint32_t   curry_vector_length(curry_val v);
curry_val  curry_vector_ref(curry_val v, uint32_t i);
void       curry_vector_set(curry_val v, uint32_t i, curry_val val);
uint32_t   curry_vector_length_unchecked(curry_val v);
curry_val  curry_vector_ref_unchecked(curry_val v, uint32_t i);
void       curry_vector_set_unchecked(curry_val v, uint32_t i, curry_val val);

curry_val  curry_make_bytevector(uint32_t len, uint8_t fill);
uint32_t   curry_bytevector_length(curry_val v);
uint8_t    curry_bytevector_ref(curry_val v, uint32_t i);
void       curry_bytevector_set(curry_val v, uint32_t i, uint8_t b);
/* Direct pointer into the GC heap, curry_bytevector_length(v) bytes —
 * same "pointer into GC heap" contract as curry_string(). Lets a module
 * bulk-copy (memcpy) a bytevector's contents instead of looping over
 * curry_bytevector_ref one byte at a time, which is prohibitively slow
 * for anything megabyte-sized (e.g. an HTTP request body). Read-only:
 * mutate through curry_bytevector_set, not this pointer, so GC write
 * barriers (if any are ever added) aren't bypassed. */
const uint8_t *curry_bytevector_data(curry_val v);
uint32_t   curry_bytevector_length_unchecked(curry_val v);
uint8_t    curry_bytevector_ref_unchecked(curry_val v, uint32_t i);
void       curry_bytevector_set_unchecked(curry_val v, uint32_t i, uint8_t b);
const uint8_t *curry_bytevector_data_unchecked(curry_val v);

/* ---- Handles to C objects ----
 *
 * A module that hands a C object (a connection, a statement, an open
 * directory, a file descriptor) to Scheme builds a handle with
 * curry_handle_make and gets it back with curry_handle_get. A handle is the
 * pair (tag . 8 bytes holding the pointer), which Scheme code can build too,
 * so the bytes cannot be trusted: the core keeps a table of every pointer made
 * into a handle, with its tag, and curry_handle_get accepts only a pointer in
 * it under the tag the handle names. A forged handle, one of another kind, and
 * one whose object was released all raise.
 *
 *   make:    curry_handle_make("redis-conn", conn)
 *   use:     RedisConn *c = curry_handle_get(v, "redis-conn", "redis-get")
 *   close:   RedisConn *c = curry_handle_release(v, "redis-conn", "redis-close!");
 *            ... free it. A second close, or a use after it, raises.
 *            If the close cannot go on (the object is busy) call
 *            curry_handle_restore(c, "redis-conn") before raising.
 *
 * A small integer such as a file descriptor is stored as the pointer
 * (void *)(intptr_t)fd; it is only ever compared, never dereferenced.
 * The pointers are the module's own (malloc, a C library): the table does not
 * keep anything alive. Using an object on one thread while another releases it
 * is still a race, as with the C library itself. */
curry_val curry_handle_make(const char *tag, void *p);
void     *curry_handle_get(curry_val v, const char *tag, const char *ctx);
bool      curry_handle_is(curry_val v, const char *tag);       /* a live handle of this tag */
void     *curry_handle_release(curry_val v, const char *tag, const char *ctx);
void      curry_handle_restore(void *p, const char *tag);
void      curry_handle_forget(void *p, const char *tag);   /* the object is gone and no handle of it is held */
/* A second kind of handle for an object that has a live handle of another tag (a
 * transaction on a connection): the pair is made without recording it, and
 * curry_handle_get_via accepts it only while the pointer is live under live_tag. */
curry_val curry_handle_alias(const char *alias_tag, void *p);
void     *curry_handle_get_via(curry_val v, const char *alias_tag, const char *live_tag, const char *ctx);

/* ---- Numeric tower ---- */
curry_val  curry_make_complex(curry_val real, curry_val imag);
curry_val  curry_make_quaternion(double a, double b, double c, double d);
curry_val  curry_make_octonion(const double e[8]);

/* ---- List building helpers ---- */
curry_val  curry_list(int n, ...);  /* curry_list(3, a, b, c) -> (a b c) */
/* The number of elements of a proper list; -1 for an improper or circular
 * list or any other value (#892). Count with this, not a loop over
 * curry_cdr, which never ends on a circular list; and when walking the list
 * again afterwards, stop after that many elements: another thread may have
 * lengthened it meanwhile. */
int        curry_list_length(curry_val v);

/* Package argc values as an R7RS multiple-values object, the same
 * representation (values a b c) produces -- a caller using
 * call-with-values or a define-values/let-values binding form sees
 * exactly argc separate values. argc==1 returns argv[0] itself, unwrapped
 * (a single value is never boxed), matching (values x). */
curry_val  curry_make_values(int argc, curry_val *argv);

/* ---- Ports ----
 * Wrap an existing file descriptor (e.g. a socket) as a Curry port, usable
 * directly with read-line/write-string/read-char/etc. Takes ownership of
 * fd (closes it via GC finalizer, or when the returned port is explicitly
 * closed) — do not close fd yourself after this call. Returns a false-y
 * value (curry_is_true false) if fdopen() fails. */
curry_val  curry_make_port_from_fd(int fd, bool output, bool binary);

/* Wrap an already-open FILE* (e.g. a funopen/fopencookie custom stream
 * backed by something other than a plain fd, such as a TLS session) as a
 * port, taking ownership — the port's GC finalizer (or an explicit
 * close-port) will fclose(fp), which for a custom stream invokes
 * whatever close callback it was created with. */
curry_val  curry_make_port_from_file(FILE *fp, bool output, bool binary);

/* Extract the underlying OS file descriptor from a file-backed port, for
 * callers that want to poll/select on its readiness. Returns -1 for a
 * string port or a closed port. */
int        curry_port_fd(curry_val port);
/* True if the input port already holds unread data that polling its file
 * descriptor would not show (a peeked character, bytes in the stream buffer).
 * Readiness checks (socket-ready?) must count it. */
bool       curry_port_buffered_input(curry_val port);

/* Generic byte-level port I/O for module authors whose C code already
 * works on raw bytes/C strings (e.g. a parser like curry_json's, which
 * needs its whole input as one contiguous buffer before it can even
 * start, and produces its output the same way) and just needs to read
 * from or write to whatever port a caller passes — a string port, a
 * bytevector port, or a file port — without needing separate code paths
 * for each. curry_port_read_byte/curry_port_write_byte/
 * curry_port_write_string are safe to call on any curry_val; they check
 * curry_is_port themselves rather than assuming the caller already did. */

/* True iff v is a port (string-, bytevector-, or file-backed; input or
 * output). */
bool curry_is_port(curry_val v);

/* Reads one raw byte from an input port. Returns 0-255, or -1 at
 * end-of-file, on a closed port, or if port isn't actually a port. */
int  curry_port_read_byte(curry_val port);

/* Writes one raw byte to an output port. No-op on a closed port or a
 * non-port value. */
void curry_port_write_byte(curry_val port, uint8_t byte);

/* Writes a NUL-terminated C string's bytes verbatim (no re-encoding) to
 * an output port. No-op on a closed port or a non-port value. */
void curry_port_write_string(curry_val port, const char *s);

/* Bracket a C module primitive's own genuinely long or unbounded blocking
 * OS call (a blocking accept()/recv()/connect() with no timeout, or
 * anything else that can block for an unpredictable duration) with
 * curry_gc_thread_park() immediately before the call and
 * curry_gc_thread_unpark() immediately after it returns. Both are no-ops
 * with the current collector. A collector that pauses threads at safe
 * points would otherwise wait for this thread to return from the blocking
 * call, which may be never (e.g. no connection ever arrives). Safe to park across any call that
 * doesn't touch Curry heap values while blocked, which every plain OS
 * networking/IO syscall qualifies as. Calls must be paired 1:1, with no
 * Curry API calls in between (the whole point is that nothing Curry-
 * visible happens while parked). */
void curry_gc_thread_park(void);
void curry_gc_thread_unpark(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* CURRY_H */
