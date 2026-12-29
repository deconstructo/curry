#include "builtins_internal.h"
#include "runtime_init.h"
#include "object.h"
#include "eval.h"
#include "vm.h"
#include "debug.h"
#include "syntax_rules.h"
#include "syntax_case.h"
#include "expand/expand.h"
#include "env.h"
#include "modules.h"
#include "symbol.h"
#include "numeric.h"
#include "symbolic.h"
#include "port.h"
#include "reader.h"
#include "set.h"
#include "actors.h"
#include "gc.h"
#include "profiling.h"
#include "numtheory.h"
#include "unicode.h"
#include "unicode_tables.h"
#include "lang_registry.h"
#include "curry_features.h"
#include "mpfr_num.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <unistd.h>
#include <errno.h>
#include <sys/wait.h>
#include <time.h>
#include <math.h>
#include <gmp.h>
#include <assert.h>
#include <math.h>
#include <ctype.h>
#include <limits.h>

/* ---- Registration helper ---- */

void defprim(val_t env, const char *name, PrimFn fn, int min, int max) {
    Primitive *p = CURRY_NEW(Primitive);
    p->hdr.type  = T_PRIMITIVE; p->hdr.flags = 0;
    p->name      = name;
    p->min_args  = min; p->max_args = max;
    p->fn        = fn;  p->ud = NULL;
    env_define(env, sym_intern_cstr(name), vptr(p));
}

/* ---- List helpers ---- */

#ifndef NDEBUG
/* Debug checks of the value layout (object.h): a pointer to a pair or
 * flonum made into a value without its tag, or a bytecode closure seen
 * through an untagged value. Either is a bug in the C code that made the
 * value, so stop at once rather than read a header that is not there. */
void curry_bad_vptr(const void *p) {
    fprintf(stderr, "curry: internal error: vptr of %p, a pair or flonum, as an object with a header\n", p);
    abort();
}
void curry_bad_header_value(val_t v, uint32_t type) {
    fprintf(stderr, "curry: internal error: value %#lx is untagged but its object has type %u\n",
            (unsigned long)v, (unsigned)type);
    abort();
}
#endif

val_t scm_cons(val_t car, val_t cdr) {
    Pair *p = CURRY_NEW_PAIR();
    p->car=car; p->cdr=cdr;
    return vptr(p);
}

val_t scm_cons_src(val_t car, val_t cdr, uint32_t src) {
    if (!src) return scm_cons(car, cdr);
    SrcPair *s = (SrcPair *)gc_alloc_srcpair(sizeof(SrcPair));
    s->pair.car = car; s->pair.cdr = cdr;
    s->src = src;
    return vptr(&s->pair);
}

uint32_t pair_src(val_t p) {
    if (!vis_pair(p)) return 0;
    Pair *a = as_pair(p);
    return gc_is_srcpair(a) ? ((SrcPair *)a)->src : 0;
}

val_t list_next_car(val_t p, const char *who) {
    if (!vis_pair(p)) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: the list changed while it was read", who);
    return vcar(p);
}

int scm_list_length(val_t lst) {
    /* -1 for anything that is not a proper list: an improper list, a non-list
     * value, or a circular list (found by advancing a second pointer at half
     * the speed; the plain loop never ended on a cycle). */
    int n = 0;
    val_t slow = lst;
    while (vis_pair(lst)) {
        n++; lst = vcdr(lst);
        if (!(n & 1)) {
            /* The cells slow walks were pairs when lst passed them, but another
             * thread may have changed a cdr since (#892). */
            if (!vis_pair(slow)) return -1;
            slow = vcdr(slow);
            if (slow == lst && vis_pair(lst)) return -1;
        }
    }
    return vis_nil(lst) ? n : -1;
}

/* The list arguments of map, for-each and their relatives (#408). They stop
 * when the shortest list runs out (R7RS 6.10), and a circular list is allowed
 * next to a finite one, so the lists cannot all be required to be proper up
 * front. Checked before the first call instead: every argument is a pair or
 * the empty list, and at least one is a proper list (if none is, they are all
 * circular or improper: an endless loop or an error either way).
 * (map car 5) used to be (). */
void scm_check_list_args(const char *who, int nlists, val_t *lists) {
    bool any_proper = false;
    for (int i = 0; i < nlists; i++) {
        if (!vis_pair(lists[i]) && !vis_nil(lists[i]))
            scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: not a list", who);
        if (!any_proper && scm_list_length(lists[i]) >= 0) any_proper = true;
    }
    if (!any_proper)
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: not a proper list", who);
}

/* True when one of the lists has run out. A list that ends in something other
 * than the empty list is an error at the point it ends: (map f '(1 2 . 3))
 * used to be (f 1) (f 2) and no complaint. */
bool scm_list_args_done(const char *who, int nlists, val_t *lists) {
    bool done = false;
    for (int i = 0; i < nlists; i++) {
        if (vis_pair(lists[i])) continue;
        if (!vis_nil(lists[i]))
            scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: not a proper list", who);
        done = true;
    }
    return done;
}

/* One list argument that is walked to its end (filter, fold-left, ...). */
void scm_check_list_arg(const char *who, val_t lst) {
    if (scm_list_length(lst) < 0)
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: not a proper list", who);
}

/* list-ref and list-tail read the car and cdr of whatever they reach, so an
 * index past the end of the list, a negative index, or a first argument that
 * is not a list read from a non-pair: a segmentation fault (found by calling
 * every library procedure with a NaN argument, issue #383). */
val_t scm_list_ref(val_t lst, intptr_t n) {
    if (n < 0) scm_raise_code(EC_INDEX_OUT_OF_RANGE, "list-ref: negative index");
    for (intptr_t i = 0; i < n; i++) {
        if (!vis_pair(lst)) scm_raise_code(EC_INDEX_OUT_OF_RANGE, "list-ref: index out of range");
        lst = vcdr(lst);
    }
    if (!vis_pair(lst)) scm_raise_code(EC_INDEX_OUT_OF_RANGE, "list-ref: index out of range");
    return vcar(lst);
}

val_t scm_list_tail(val_t lst, intptr_t n) {
    if (n < 0) scm_raise_code(EC_INDEX_OUT_OF_RANGE, "list-tail: negative index");
    for (intptr_t i = 0; i < n; i++) {
        if (!vis_pair(lst)) scm_raise_code(EC_INDEX_OUT_OF_RANGE, "list-tail: index out of range");
        lst = vcdr(lst);
    }
    return lst;
}

static val_t scm_append_inner(val_t a, val_t b) {
    if (vis_nil(a)) return b;
    /* A non-pair, non-nil `a` (e.g. a caller mistakenly passing a thunk
     * where a list was expected) must not fall through to vcar/vcdr --
     * those read through it as a raw Pair* regardless of actual type,
     * which for most heap objects walks off into unrelated struct fields
     * and can segfault the whole process rather than raise a catchable
     * Scheme error. See GH issue #84. */
    if (!vis_pair(a) || scm_list_length(a) < 0)   /* improper or circular */
        scm_raise(V_FALSE, "append: not a list");
    /* A loop, not recursion: a long first list used to take one C frame
     * per element and overflow the stack. */
    val_t head = scm_cons(vcar(a), V_NIL), tail = head;
    for (a = vcdr(a); !vis_nil(a); a = vcdr(a)) {
        if (!vis_pair(a)) scm_raise(V_FALSE, "append: not a list");
        val_t cell = scm_cons(vcar(a), V_NIL);
        GC_WB(as_pair(tail), cdr, cell);
        tail = cell;
    }
    GC_WB(as_pair(tail), cdr, b);
    return head;
}
val_t scm_append(val_t a, val_t b) {
    val_t r = scm_append_inner(a, b);
    return r;
}

val_t scm_reverse(val_t lst) {
    val_t r = V_NIL;
    while (vis_pair(lst)) { r = scm_cons(vcar(lst), r); lst = vcdr(lst); }
    return r;
}

/* ---- String helpers ---- */

val_t scm_make_string(uint32_t len, int fill) {
    int bytes_per = fill < 0x80 ? 1 : fill < 0x800 ? 2 : fill < 0x10000 ? 3 : 4;
    if (len > (UINT32_MAX - 1) / (uint32_t)bytes_per)
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "make-string: invalid size");
    uint32_t total = len * (uint32_t)bytes_per;
    String *s = (String *)gc_alloc_atomic(sizeof(String) + total + 1);
    s->hdr.type=T_STRING; s->hdr.flags=0; s->ilen=total; s->hash=0;
    s->orig_cap=total; s->ext=NULL;
    /* Fill with UTF-8 encoded fill_char */
    char enc[5]; int elen;
    uint32_t u = (uint32_t)fill;
    if      (u < 0x80)    { enc[0]=(char)u; elen=1; }
    else if (u < 0x800)   { enc[0]=(char)(0xC0|(u>>6)); enc[1]=(char)(0x80|(u&0x3F)); elen=2; }
    else if (u < 0x10000) { enc[0]=(char)(0xE0|(u>>12)); enc[1]=(char)(0x80|((u>>6)&0x3F)); enc[2]=(char)(0x80|(u&0x3F)); elen=3; }
    else { enc[0]=(char)(0xF0|(u>>18)); enc[1]=(char)(0x80|((u>>12)&0x3F)); enc[2]=(char)(0x80|((u>>6)&0x3F)); enc[3]=(char)(0x80|(u&0x3F)); elen=4; }
    for (uint32_t i = 0; i < len; i++) memcpy(s->data + i*(uint32_t)elen, enc, (size_t)elen);
    s->data[total] = '\0';
    return vptr(s);
}

val_t scm_string_copy(val_t sv) {
    String *s = as_str(sv);
    uint32_t slen;
    const char *sdata = str_view(s, &slen);
    String *c = (String *)gc_alloc_atomic(sizeof(String) + slen + 1);
    c->hdr.type = T_STRING; c->hdr.flags = 0; c->ilen = slen; c->hash = s->hash;
    c->orig_cap = slen; c->ext = NULL;
    memcpy(c->data, sdata, slen);
    c->data[slen] = '\0';
    return vptr(c);
}

val_t scm_string_append(val_t a, val_t b) {
    if (!vis_string(a) || !vis_string(b)) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "string-append: not a string");
    uint32_t na, nb;
    const char *pa = str_view(as_str(a), &na), *pb = str_view(as_str(b), &nb);
    if ((uint64_t)na + nb > UINT32_MAX - 1) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "string-append: result too long");
    uint32_t len = na + nb;
    String *r = (String *)gc_alloc_atomic(sizeof(String) + len + 1);
    r->hdr.type=T_STRING; r->hdr.flags=0; r->ilen=len; r->hash=0; r->orig_cap=len; r->ext=NULL;
    memcpy(r->data, pa, na);
    memcpy(r->data + na, pb, nb);
    r->data[len] = '\0';
    return vptr(r);
}

val_t scm_string_to_symbol(val_t sv) {
    if (!vis_string(sv)) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "string->symbol: not a string");
    String *s = as_str(sv);
    uint32_t n; const char *d = str_view(s, &n);
    return sym_intern(d, n);
}

val_t scm_symbol_to_string(val_t sym) {
    if (!vis_symbol(sym)) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "symbol->string: not a symbol");
    const char *name = sym_cstr(sym);
    uint32_t len = sym_len(sym);
    String *s = (String *)gc_alloc_atomic(sizeof(String) + len + 1);
    s->hdr.type=T_STRING; s->hdr.flags=0; s->ilen=len; s->hash=0; s->orig_cap=len; s->ext=NULL;
    memcpy(s->data, name, len + 1);
    return vptr(s);
}

/* ---- Type predicates ---- */

/* Not static (unlike every other PRED1 use) -- see builtins.h's own
 * comment on why the compiler/VM need this exact function pointer for
 * Tier 2.5 open-coding. Hand-written instead of via PRED1 since that
 * macro always emits `static`. */
val_t prim_pair_p(int ac, val_t *av, void *ud) { (void)ac;(void)ud; return vbool(vis_pair(av[0])); }
val_t prim_null_p(int ac, val_t *av, void *ud) { (void)ac;(void)ud; return vbool(vis_nil(av[0])); }
static val_t prim_list_p(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    /* Floyd tortoise-and-hare: circular lists must yield #f, not hang */
    val_t slow = av[0], fast = av[0];
    while (vis_pair(fast)) {
        fast = vcdr(fast);
        if (!vis_pair(fast)) break;
        fast = vcdr(fast);
        slow = vcdr(slow);
        if (fast == slow) return V_FALSE;
    }
    return vis_nil(fast) ? V_TRUE : V_FALSE;
}
PRED1(boolean_p,  vis_bool)
PRED1(symbol_p,   vis_symbol)
PRED1(string_p,   vis_string)
PRED1(char_p,     vis_char)
PRED1(vector_p,   vis_vector)
/* A symbolic value is a number (#437); it is real, rational or an integer only
 * where an assumption on the variable says so. */
static bool sx_number_p(val_t v)   { return vis_number(v) || vis_symbolic(v); }
static bool sx_real_p(val_t v)     { return num_is_real(v) || sym_is_real(v); }
static bool sx_integer_p(val_t v)  {
    return num_is_integer(v) || (vis_symvar(v) && (sym_var_flags(v) & SYM_ASSUME_INTEGER));
}
static bool sx_rational_p(val_t v) { return num_is_rational(v) || sx_integer_p(v); }
PRED1(number_p,   sx_number_p)
PRED1(integer_p,  sx_integer_p)
PRED1(rational_p, sx_rational_p)
PRED1(real_p,     sx_real_p)
PRED1(complex_p,  sx_number_p)
/* A complex number is exact when both parts are, inexact when either is not;
 * a quaternion or octonion holds doubles, so it is inexact. The surreal,
 * symbolic and multivector types are neither (as before). */
static bool num_exact_p(val_t v) {
    if (vis_complex(v)) {
        check_c_stack_depth("number"); return num_exact_p(as_cpx(v)->real) && num_exact_p(as_cpx(v)->imag); }
    return vis_exact(v);
}
static bool num_inexact_p(val_t v) {
    if (vis_complex(v)) {
        check_c_stack_depth("number"); return num_inexact_p(as_cpx(v)->real) || num_inexact_p(as_cpx(v)->imag); }
    return vis_inexact(v) || vis_quat(v) || vis_oct(v);
}
PRED1(exact_p,    num_exact_p)
PRED1(inexact_p,  num_inexact_p)
static val_t prim_procedure_p(int ac, val_t *av, void *ud) {
    (void)ud; (void)ac;
    return vbool(vis_proc(av[0]) || vis_bcclosure(av[0]) || vis_param(av[0]));   /* R7RS 6.13: a parameter object is a procedure */
}
PRED1(port_p,     vis_port)
PRED1(eof_object_p,vis_eof)
PRED1(bytevector_p,vis_bytes)
PRED1(promise_p,  vis_promise)

/* zero?, positive? and negative? of a value that is no number raise, as + does;
 * they answered #f (#1032). A symbolic value asks about its assumption. */
static void num_pred_check(val_t v, const char *who) {
    if (!(vis_number(v) || vis_symbolic(v)))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: not a number: a value of type %s", who,
                       vis_symbol(type_of_val(v)) ? as_sym(type_of_val(v))->data : "unknown");
}
static val_t prim_zero_p(int ac, val_t *av, void *ud) { (void)ac;(void)ud; num_pred_check(av[0], "zero?"); return vbool(num_is_zero(av[0])); }
/* positive? / negative? of a symbolic value ask about its assumption: #t when the
 * variable is declared so, #f otherwise (rewrite-rule guards such as
 * #:when (positive? ?v) depend on #f for an unassumed variable). */
static val_t prim_positive_p(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (vis_symbolic(av[0])) return vbool(sym_is_positive(av[0]));
    num_pred_check(av[0], "positive?");
    return vbool(num_is_positive(av[0]));
}
static val_t prim_negative_p(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (vis_symbolic(av[0])) return vbool(sym_is_negative(av[0]));
    num_pred_check(av[0], "negative?");
    return vbool(num_is_negative(av[0]));
}
static val_t prim_nan_p(int ac, val_t *av, void *ud) { (void)ac;(void)ud; return vbool(num_is_nan(av[0])); }
static val_t prim_infinite_p(int ac, val_t *av, void *ud) { (void)ac;(void)ud; return vbool(num_is_infinite(av[0])); }

/* SRFI-208 support: raw IEEE-754 bit-pattern access for a flonum. Scheme-
 * level numeric operations on a NaN never expose its sign/quiet/payload
 * bits (arithmetic is free to canonicalize/collapse them) -- a union-
 * style bit-pun through a C double is the only way to actually construct
 * or inspect a specific NaN encoding, which is exactly the technique the
 * SRFI's own reference implementation uses. These two primitives are
 * deliberately the ONLY new surface this adds: everything else (field
 * extraction/construction, validation) is ordinary bitwise-integer
 * arithmetic, implemented in Scheme against the raw uint64 pattern --
 * see lib/curry/modules/srfi/s208/nan-procedures.scm. Only ever a full
 * 64-bit unsigned pattern: curry's numeric tower has no native single-
 * precision float type, so SRFI-208's own optional single-precision path
 * is out of scope (see that file's own header comment). */
static val_t prim_flonum_raw_bits(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!vis_flonum(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%%flonum-raw-bits: not a flonum");
    double d = vfloat(av[0]);
    uint64_t bits; memcpy(&bits, &d, sizeof(bits));
    return num_make_u64(bits);
}
static val_t prim_raw_bits_flonum(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    uint64_t bits;
    if (vis_fixnum(av[0])) {
        intptr_t x = vunfix(av[0]);
        if (x < 0) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%%raw-bits->flonum: expected a non-negative exact integer");
        bits = (uint64_t)x;
    } else if (vis_bignum(av[0])) {
        Bignum *b = as_big(av[0]);
        if (mpz_sgn(b->z) < 0) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%%raw-bits->flonum: expected a non-negative exact integer");
        if (mpz_sizeinbase(b->z, 2) > 64) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%%raw-bits->flonum: value exceeds 64 bits");
        unsigned long lo, hi;
        mpz_t tmp; mpz_init(tmp);
        mpz_tdiv_r_2exp(tmp, b->z, 32); lo = mpz_get_ui(tmp);
        mpz_tdiv_q_2exp(tmp, b->z, 32); hi = mpz_get_ui(tmp);
        mpz_clear(tmp);
        bits = ((uint64_t)hi << 32) | (uint64_t)lo;
    } else {
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%%raw-bits->flonum: expected an exact integer");
        return V_VOID; /* unreachable */
    }
    double d; memcpy(&d, &bits, sizeof(d));
    return num_make_float(d);
}
static val_t prim_finite_p(int ac, val_t *av, void *ud) { (void)ac;(void)ud; return vbool(num_is_finite(av[0])); }
/* The parity of an MPFR value holding an integer (#687): 1 odd, 0 even, -1 not an
 * integer. An integer whose exponent is above its precision is a multiple of 2^k
 * with k >= 1, so it is even without converting it. */
static int mpfr_parity(val_t v) {
    mpfr_srcptr x = as_mpfr(v)->x;
    if (!mpfr_number_p(x) || !mpfr_integer_p(x)) return -1;
    if (mpfr_zero_p(x)) return 0;
    if (mpfr_get_exp(x) > (mpfr_exp_t)mpfr_get_prec(x)) return 0;
    mpz_t z; mpz_init(z);
    mpfr_get_z(z, x, MPFR_RNDZ);
    int odd = mpz_odd_p(z) ? 1 : 0;
    mpz_clear(z);
    return odd;
}
/* An integer flonum such as 4.0 is even or odd too (R7RS 6.2.6, #680). */
static val_t prim_odd_p(int ac, val_t *av, void *ud) { (void)ac;(void)ud;
    if (vis_fixnum(av[0])) return vbool(vunfix(av[0]) & 1);
    if (vis_bignum(av[0])) return vbool(mpz_odd_p(as_big(av[0])->z));
    if (vis_flonum(av[0]) && isfinite(vfloat(av[0])) && vfloat(av[0]) == floor(vfloat(av[0])))
        return vbool(fmod(vfloat(av[0]), 2.0) != 0.0);
    if (vis_mpfr(av[0])) { int r = mpfr_parity(av[0]); if (r >= 0) return vbool(r == 1); }
    scm_raise(V_FALSE, "odd?: not an integer"); }
static val_t prim_even_p(int ac, val_t *av, void *ud) { (void)ac;(void)ud;
    if (vis_fixnum(av[0])) return vbool(!(vunfix(av[0]) & 1));
    if (vis_bignum(av[0])) return vbool(mpz_even_p(as_big(av[0])->z));
    if (vis_flonum(av[0]) && isfinite(vfloat(av[0])) && vfloat(av[0]) == floor(vfloat(av[0])))
        return vbool(fmod(vfloat(av[0]), 2.0) == 0.0);
    if (vis_mpfr(av[0])) { int r = mpfr_parity(av[0]); if (r >= 0) return vbool(r == 0); }
    scm_raise(V_FALSE, "even?: not an integer"); }

/* ---- Equivalence ---- */
val_t prim_eq(int ac, val_t *av, void *ud) {
    (void)ud;
    for (int i = 1; i < ac; i++) if (!scm_eq(av[0], av[i])) return V_FALSE;
    return V_TRUE;
}
val_t prim_eqv(int ac, val_t *av, void *ud) {
    (void)ud;
    for (int i = 1; i < ac; i++) if (!scm_eqv(av[0], av[i])) return V_FALSE;
    return V_TRUE;
}
val_t prim_equal(int ac, val_t *av, void *ud) {
    (void)ud;
    for (int i = 1; i < ac; i++) if (!scm_equal(av[0], av[i])) return V_FALSE;
    return V_TRUE;
}

/* ---- Pairs and lists ---- */
/* Not static -- see builtins.h's own comment on why the compiler/VM need
 * this exact function pointer for Tier 2.5 open-coding. */
val_t prim_cons(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    Pair *p = CURRY_NEW_PAIR();
    p->car = av[0]; p->cdr = av[1];
    return vptr(p);
}
/* Not static -- see builtins.h's own comment on why the compiler/VM need
 * this exact function pointer for Tier 2.5 open-coding. */
val_t prim_car(int ac, val_t *av, void *ud) { (void)ac;(void)ud; if(!vis_pair(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT,"car: not a pair"); return vcar(av[0]); }
val_t prim_cdr(int ac, val_t *av, void *ud) { (void)ac;(void)ud; if(!vis_pair(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT,"cdr: not a pair"); return vcdr(av[0]); }
static val_t prim_set_car(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_pair(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "set-car!: not a pair");
    Pair *p = as_pair(av[0]);
    gc_wb_slot(&p->car, av[1]);
    return V_VOID;
}
static val_t prim_set_cdr(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_pair(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "set-cdr!: not a pair");
    Pair *p = as_pair(av[0]);
    gc_wb_slot(&p->cdr, av[1]);
    return V_VOID;
}
/* Issue: the CXR2/CXR3-generated composed accessors (cadr, cddr, caddr,
 * etc.) used to call the raw, unchecked vcar/vcdr macros directly at each
 * step -- fine for internal C code that has already validated its types,
 * but these are also registered as the Scheme-visible `cadr`/`cddr`/...
 * primitives, where a too-short list (e.g. (cddr '(1))) reaches an
 * intermediate '() or non-pair value, and vcar/vcdr's `as_pair(v)->car`
 * reinterprets that immediate/non-heap value as a Pair pointer and
 * dereferences it -- undefined behavior, observed as a segfault crashing
 * the whole process instead of raising the catchable wrong-type-argument
 * error every other accessor (car, cdr, list-ref, ...) raises. Fixed by
 * routing every step through ccar_chk/ccdr_chk, which validate pair-ness
 * first, exactly like prim_car/prim_cdr above already do for the
 * single-level case. */
static val_t ccar_chk(val_t v, const char *who) { if (!vis_pair(v)) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s", who); return vcar(v); }
static val_t ccdr_chk(val_t v, const char *who) { if (!vis_pair(v)) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s", who); return vcdr(v); }
#define CXR1(n,a)     static val_t prim_c##n##r(int ac,val_t*av,void*ud){(void)ac;(void)ud;return a(av[0], "c" #n "r: not a pair");}
#define CXR2(n,a,b)   static val_t prim_c##n##r(int ac,val_t*av,void*ud){(void)ac;(void)ud;return a(b(av[0], "c" #n "r: not a pair"), "c" #n "r: not a pair");}
#define CXR3(n,a,b,c) static val_t prim_c##n##r(int ac,val_t*av,void*ud){(void)ac;(void)ud;return a(b(c(av[0], "c" #n "r: not a pair"), "c" #n "r: not a pair"), "c" #n "r: not a pair");}
CXR2(aa, ccar_chk, ccar_chk) CXR2(ad, ccar_chk, ccdr_chk) CXR2(da, ccdr_chk, ccar_chk) CXR2(dd, ccdr_chk, ccdr_chk)
CXR3(aaa, ccar_chk, ccar_chk, ccar_chk) CXR3(aad, ccar_chk, ccar_chk, ccdr_chk)
CXR3(ada, ccar_chk, ccdr_chk, ccar_chk) CXR3(add, ccar_chk, ccdr_chk, ccdr_chk)
CXR3(daa, ccdr_chk, ccar_chk, ccar_chk) CXR3(dad, ccdr_chk, ccar_chk, ccdr_chk)
CXR3(dda, ccdr_chk, ccdr_chk, ccar_chk) CXR3(ddd, ccdr_chk, ccdr_chk, ccdr_chk)
/* Four-level accessors (R7RS (scheme cxr)), issue #345: they were missing
 * entirely, so (import (scheme cxr)) succeeded but (cadddr x) was unbound. */
#define CXR4(n,a,b,c,d) static val_t prim_c##n##r(int ac,val_t*av,void*ud){(void)ac;(void)ud;return a(b(c(d(av[0], "c" #n "r: not a pair"), "c" #n "r: not a pair"), "c" #n "r: not a pair"), "c" #n "r: not a pair");}
CXR4(aaaa, ccar_chk, ccar_chk, ccar_chk, ccar_chk) CXR4(aaad, ccar_chk, ccar_chk, ccar_chk, ccdr_chk)
CXR4(aada, ccar_chk, ccar_chk, ccdr_chk, ccar_chk) CXR4(aadd, ccar_chk, ccar_chk, ccdr_chk, ccdr_chk)
CXR4(adaa, ccar_chk, ccdr_chk, ccar_chk, ccar_chk) CXR4(adad, ccar_chk, ccdr_chk, ccar_chk, ccdr_chk)
CXR4(adda, ccar_chk, ccdr_chk, ccdr_chk, ccar_chk) CXR4(addd, ccar_chk, ccdr_chk, ccdr_chk, ccdr_chk)
CXR4(daaa, ccdr_chk, ccar_chk, ccar_chk, ccar_chk) CXR4(daad, ccdr_chk, ccar_chk, ccar_chk, ccdr_chk)
CXR4(dada, ccdr_chk, ccar_chk, ccdr_chk, ccar_chk) CXR4(dadd, ccdr_chk, ccar_chk, ccdr_chk, ccdr_chk)
CXR4(ddaa, ccdr_chk, ccdr_chk, ccar_chk, ccar_chk) CXR4(ddad, ccdr_chk, ccdr_chk, ccar_chk, ccdr_chk)
CXR4(ddda, ccdr_chk, ccdr_chk, ccdr_chk, ccar_chk) CXR4(dddd, ccdr_chk, ccdr_chk, ccdr_chk, ccdr_chk)
#undef CXR1
#undef CXR2
#undef CXR3
#undef CXR4

static val_t prim_list(int ac, val_t *av, void *ud) {
    (void)ud; val_t r = V_NIL;
    for (int i = ac-1; i >= 0; i--) r = scm_cons(av[i], r);
    return r;
}
static val_t prim_length(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    /* Floyd tortoise-and-hare: raise on circular lists instead of hanging */
    long n = 0; val_t slow = av[0], fast = av[0];
    while (vis_pair(fast)) {
        fast = vcdr(fast); n++;
        if (!vis_pair(fast)) break;
        fast = vcdr(fast); n++;
        slow = vcdr(slow);
        if (fast == slow) scm_raise(V_FALSE, "length: circular list");
    }
    if (!vis_nil(fast)) scm_raise(V_FALSE, "length: not a proper list");
    return vfix(n);
}
static val_t prim_append(int ac, val_t *av, void *ud) {
    (void)ud; if (ac == 0) return V_NIL;
    val_t r = av[ac-1];
    for (int i = ac-2; i >= 0; i--) r = scm_append(av[i], r);
    return r;
}
static val_t prim_reverse(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    /* (reverse 5) was () and (reverse '(1 2 . 3)) dropped the tail; a
     * circular list never returned (#389). */
    if (scm_list_length(av[0]) < 0) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "reverse: not a proper list");
    return scm_reverse(av[0]);
}
static val_t prim_list_tail(int ac, val_t *av, void *ud) { (void)ac;(void)ud; if (!vis_fixnum(av[1])) scm_raise(V_FALSE, "not a number: index must be exact integer"); return scm_list_tail(av[0], vunfix(av[1])); }
static val_t prim_list_ref(int ac, val_t *av, void *ud) { (void)ac;(void)ud; if (!vis_fixnum(av[1])) scm_raise(V_FALSE, "not a number: index must be exact integer"); return scm_list_ref(av[0], vunfix(av[1])); }
static val_t prim_list_set(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (vis_bignum(av[1])) scm_raise_code(EC_INDEX_OUT_OF_RANGE, "list-set!: index out of range");
    if (!vis_fixnum(av[1])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "list-set!: index must be an exact integer");
    intptr_t k = vunfix(av[1]);
    val_t lst = av[0];
    /* k steps at most, as in list-ref: on a circular list a huge k takes as
     * long as it says */
    for (intptr_t i = 0; i < k && vis_pair(lst); i++) lst = vcdr(lst);
    if (k < 0 || !vis_pair(lst)) scm_raise_code(EC_INDEX_OUT_OF_RANGE, "list-set!: index out of range");
    GC_WB(as_pair(lst), car, av[2]);
    return V_VOID;
}
static val_t prim_list_copy(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    val_t lst = av[0], r = V_NIL, *tail = &r;
    while (vis_pair(lst)) {
        Pair *p = CURRY_NEW_PAIR(); p->car=vcar(lst); p->cdr=V_NIL;
        gc_wb_slot(tail, vptr(p)); tail = &p->cdr; lst = vcdr(lst);
    }
    gc_wb_slot(tail, lst); return r;
}

/* R7RS 6.4: the optional third argument is the comparison, called as
 * (compare obj element). */
static bool compare_with(val_t compare, val_t a, val_t b) {
    return apply(compare, scm_cons(a, scm_cons(b, V_NIL))) != V_FALSE;
}
static void check_compare(int ac, val_t *av, const char *who) {
    if (ac >= 3 && !vis_proc(av[2]))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: the comparison is not a procedure", who);
}
static val_t prim_member(int ac, val_t *av, void *ud) {
    (void)ud;
    check_compare(ac, av, "member");
    val_t obj=av[0], lst=av[1];
    if (ac >= 3) {
        val_t compare = av[2];
        while (vis_pair(lst)) { if (compare_with(compare, obj, vcar(lst))) return lst; lst=vcdr(lst); }
        return V_FALSE;
    }
    while (vis_pair(lst)) { if (scm_equal(vcar(lst),obj)) return lst; lst=vcdr(lst); }
    return V_FALSE;
}
static val_t prim_memq(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    val_t obj=av[0], lst=av[1];
    while (vis_pair(lst)) { if (scm_eq(vcar(lst),obj)) return lst; lst=vcdr(lst); }
    return V_FALSE;
}
static val_t prim_memv(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    val_t obj=av[0], lst=av[1];
    while (vis_pair(lst)) { if (scm_eqv(vcar(lst),obj)) return lst; lst=vcdr(lst); }
    return V_FALSE;
}
/* The entry at the head of an association list. It must be a pair: reading the car of
 * anything else treats an unrelated object, or a non-pointer, as a pair (#745). */
static val_t alist_entry(val_t alist, const char *who) {
    val_t entry = vcar(alist);
    if (!vis_pair(entry))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: the list has an element that is not a pair", who);
    return entry;
}
static val_t prim_assoc(int ac, val_t *av, void *ud) {
    (void)ud;
    check_compare(ac, av, "assoc");
    val_t key=av[0], alist=av[1];
    if (ac >= 3) {
        val_t compare = av[2];
        while (vis_pair(alist)) {
            val_t entry = alist_entry(alist, "assoc");
            if (compare_with(compare, key, vcar(entry))) return entry;
            alist = vcdr(alist);
        }
        return V_FALSE;
    }
    while (vis_pair(alist)) { val_t entry = alist_entry(alist, "assoc"); if (scm_equal(vcar(entry),key)) return entry; alist=vcdr(alist); }
    return V_FALSE;
}
static val_t prim_assq(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    val_t key=av[0], alist=av[1];
    while (vis_pair(alist)) { val_t entry = alist_entry(alist, "assq"); if (scm_eq(vcar(entry),key)) return entry; alist=vcdr(alist); }
    return V_FALSE;
}
static val_t prim_assv(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    val_t key=av[0], alist=av[1];
    while (vis_pair(alist)) { val_t entry = alist_entry(alist, "assv"); if (scm_eqv(vcar(entry),key)) return entry; alist=vcdr(alist); }
    return V_FALSE;
}

/* ---- Arithmetic ---- */
/* Not static (prim_add/prim_mul here, prim_sub just below) -- see
 * builtins.h's own comment on why the compiler/VM need these exact
 * function pointers for Tier 2.5 open-coding. */
/* With two or more arguments the sum starts from the first one, not from the
 * identity: `0 + a` is real work for every type but a fixnum (a flonum is
 * boxed again, a bignum or rational is copied through mpz with a new
 * finalizer, an MPFR value is re-rounded, a complex goes through the whole
 * dispatch), and every open-coded (+ a b) reaches here (#643). One argument
 * still goes through num_add with an exact 0, so that (+ x) checks that x is a
 * number; num_add keeps the sign of a zero there (#650). */
val_t prim_add(int ac, val_t *av, void *ud) {
    (void)ud;
    if (ac >= 2) {
        val_t r = num_add(av[0], av[1]);
        for (int i=2; i<ac; i++) r = num_add(r, av[i]);
        return r;
    }
    val_t r = vfix(0);
    for (int i=0; i<ac; i++) r = num_add(r, av[i]);
    return r;
}
val_t prim_mul(int ac, val_t *av, void *ud) {
    (void)ud;
    if (ac >= 2) {
        val_t r = num_mul(av[0], av[1]);
        for (int i=2; i<ac; i++) r = num_mul(r, av[i]);
        return r;
    }
    val_t r = vfix(1);
    for (int i=0; i<ac; i++) r = num_mul(r, av[i]);
    return r;
}
val_t prim_sub(int ac, val_t *av, void *ud) {
    (void)ud;
    if (ac == 1) return num_neg(av[0]);
    val_t r = av[0];
    for (int i=1; i<ac; i++) r = num_sub(r, av[i]);
    return r;
}
static val_t prim_div(int ac, val_t *av, void *ud) {
    (void)ud;
    if (ac == 1) return num_div(vfix(1), av[0]);
    val_t r = av[0];
    for (int i=1; i<ac; i++) r = num_div(r, av[i]);
    return r;
}

/* Comparison: (= a b c...) etc. Not static (unlike every other use of
 * these two macros would normally be) -- see builtins.h's own comment on
 * why the compiler/VM need these exact function pointers for Tier 2.5
 * open-coding. Only NUM_CMP(eq,eq) and the four NUM_CMP_ORD invocations
 * just below are affected; nothing else uses either macro. */
#define NUM_CMP(fn, op) \
val_t prim_num_##fn(int ac, val_t *av, void *ud) { \
    (void)ud; for (int i=1;i<ac;i++) if (!num_##op(av[i-1],av[i])) return V_FALSE; return V_TRUE; }
NUM_CMP(eq,eq)

/* Ordering comparisons (<, <=, >, >=) additionally lift over symbolic
 * values -- the exact 2-argument case dispatches to sx_lt/sx_le/sx_gt/
 * sx_ge, which decide it (both numeric, structurally identical, or a
 * sign-flagged sym-var against a plain number) or return a genuine
 * symbolic comparison node like (< x 5). A 3+-argument chain with any
 * symbolic operand isn't supported (deliberately -- see "Symbolic
 * inequalities" in docs/reference/symbolic.md) and raises a clear error
 * instead of num_##op's confusing "exact integer required". */
/* `name` is the Scheme-visible operator spelling (e.g. "<"), not the C
 * macro token `op` (e.g. lt) -- the error message must name what the
 * user actually typed, not builtins.c's own internal identifier. */
#define NUM_CMP_ORD(fn, op, name) \
val_t prim_num_##fn(int ac, val_t *av, void *ud) { \
    (void)ud; \
    /* ac==2 is the hot path (every plain numeric (< a b) call goes
     * through here) -- handled standalone so it costs exactly the two
     * vis_symbolic checks below and nothing more, rather than also
     * paying for the 3+-arg scan on every call. */ \
    if (ac == 2) { \
        if (vis_symbolic(av[0]) || vis_symbolic(av[1])) { \
            val_t r = sx_##op(av[0], av[1]); \
            if (r == V_TRUE || r == V_FALSE) return r; \
            scm_raise(V_FALSE, name ": cannot decide a comparison with a symbolic value; " \
                      "use sym" name " to build the relation"); \
        } \
        if (!(vis_fixnum(av[0]) && vis_fixnum(av[1]))) num_check_ordered(av[0], av[1], name); \
        return vbool(num_##op(av[0], av[1])); \
    } \
    /* 3+ args: scan for a symbolic operand across the WHOLE call up
     * front, not interleaved with the comparison loop below. Checking
     * only the pair currently being examined let an earlier numeric
     * pair's #f short-circuit the loop before it ever reached the
     * symbolic pair, so e.g. (< 5 1 x) silently returned #f instead of
     * raising. */ \
    for (int i=0;i<ac;i++) \
        if (vis_symbolic(av[i])) \
            scm_raise(V_FALSE, name ": symbolic comparison only supports exactly 2 arguments"); \
    /* Every pair is checked, as the symbolic scan above checks every operand,
     * so that (< 5 1 1+2i) raises instead of stopping at the first #f. */ \
    for (int i=1;i<ac;i++) num_check_ordered(av[i-1], av[i], name); \
    for (int i=1;i<ac;i++) if (!num_##op(av[i-1],av[i])) return V_FALSE; \
    return V_TRUE; }
NUM_CMP_ORD(lt,lt,"<") NUM_CMP_ORD(le,le,"<=") NUM_CMP_ORD(gt,gt,">") NUM_CMP_ORD(ge,ge,">=")

static val_t prim_max(int ac, val_t *av, void *ud) {(void)ud; val_t r=av[0];
    if (ac == 1 && !vis_symbolic(r)) num_check_ordered(r, r, "max");   /* (max 'a) was a (#1032) */ for(int i=1;i<ac;i++) r=num_max(r,av[i]); return r;}
static val_t prim_min(int ac, val_t *av, void *ud) {(void)ud; val_t r=av[0];
    if (ac == 1 && !vis_symbolic(r)) num_check_ordered(r, r, "min"); for(int i=1;i<ac;i++) r=num_min(r,av[i]); return r;}
static val_t prim_abs(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return num_abs(av[0]);}
/* gcd and lcm take integers, and an inexact integer is an integer (R7RS
 * 6.2.6): (gcd 4.0 6) is 2.0 and (lcm 32.0 -36) is 288.0, inexact when any
 * argument is (#661). Two exact arguments keep the plain paths below. With a
 * flonum among the arguments, each flonum must hold an integer (4.5, NaN and
 * infinity raise); the sum is then folded over the exact values, from the
 * identity of the operation, and the result made inexact. The fold from the
 * identity also makes one argument |n| and checks its type, as num_gcd and
 * num_lcm do for every other argument (#655). */
static val_t gcd_lcm_inexact(int ac, val_t *av, bool lcm) {
    val_t r = vfix(lcm ? 1 : 0);
    for (int i = 0; i < ac; i++) {
        val_t a = av[i];
        if (vis_flonum(a)) {
            double d = vfloat(a);
            if (!isfinite(d) || d != floor(d))
                scm_raise(V_FALSE, "integer required, got non-integer real");
            a = num_exact(a);
        }
        r = lcm ? num_lcm(r, a) : num_gcd(r, a);
    }
    return num_inexact(r);
}
static bool any_flonum(int ac, val_t *av) {
    for (int i = 0; i < ac; i++) if (vis_flonum(av[i])) return true;
    return false;
}
/* One exact argument: |n| for an integer, an error for anything else (#655). */
static val_t gcd_lcm_one(val_t a, bool lcm) {
    return lcm ? num_lcm(a, vfix(1)) : num_gcd(a, vfix(0));
}
static val_t prim_gcd(int ac, val_t *av, void *ud) {
    (void)ud; if(ac==0) return vfix(0);
    if (any_flonum(ac, av)) return gcd_lcm_inexact(ac, av, false);
    if(ac==1) return gcd_lcm_one(av[0], false);
    /* |n| through gcd_lcm_one, not abs: abs takes a complex number to its
     * magnitude and raises in its own name (#1031) */
    val_t r=gcd_lcm_one(av[0], false);
    for(int i=1;i<ac;i++) r=num_gcd(r,av[i]);
    return r;
}
static val_t prim_lcm(int ac, val_t *av, void *ud) {
    (void)ud; if(ac==0) return vfix(1);
    if (any_flonum(ac, av)) return gcd_lcm_inexact(ac, av, true);
    if(ac==1) return gcd_lcm_one(av[0], true);
    /* |n| through gcd_lcm_one, not abs: abs takes a complex number to its
     * magnitude and raises in its own name (#1031) */
    val_t r=gcd_lcm_one(av[0], true);
    for(int i=1;i<ac;i++) r=num_lcm(r,av[i]);
    return r;
}
static val_t prim_quotient(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return num_quotient(av[0],av[1]);}
static val_t prim_remainder(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return num_remainder(av[0],av[1]);}
static val_t prim_modulo(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return num_modulo(av[0],av[1]);}
static val_t prim_floor(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return num_floor(av[0]);}
static val_t prim_ceiling(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return num_ceiling(av[0]);}
static val_t prim_truncate(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return num_truncate(av[0]);}
static val_t prim_round(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return num_round(av[0]);}
static val_t prim_exact(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return num_exact(av[0]);}
static val_t prim_inexact(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return num_inexact(av[0]);}
static val_t prim_expt(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return num_expt(av[0],av[1]);}
static val_t prim_sqrt(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return num_sqrt(av[0]);}
static val_t prim_exp(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return num_exp(av[0]);}
static val_t prim_log(int ac, val_t *av, void *ud) {(void)ud; if(ac==2) return num_div(num_log(av[0]),num_log(av[1])); return num_log(av[0]);}
static val_t prim_sin(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return num_sin(av[0]);}
static val_t prim_cos(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return num_cos(av[0]);}
static val_t prim_tan(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return num_tan(av[0]);}
static val_t prim_asin(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return num_asin(av[0]);}
static val_t prim_acos(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return num_acos(av[0]);}
static val_t prim_atan(int ac, val_t *av, void *ud) {(void)ac;(void)ud; if(ac==2) return num_atan2(av[0],av[1]); return num_atan(av[0]);}
/* floor-quotient, floor-remainder and floor/ take exact integers and integer
 * flonums (R7RS 6.2.6, #680); numeric.c checks the operands and does the
 * division, so a rational, a non-integer flonum or a non-number raises there
 * (GH #88: they used to go through num_floor(num_div(...)), which accepted
 * a rational). */
static val_t prim_floor_quotient(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    return num_floor_quotient(av[0], av[1]);
}
static val_t prim_floor_remainder(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    return num_floor_remainder(av[0], av[1]);
}
/* numerator and denominator of a flonum are flonums: (numerator 0.5) is 1.0,
 * (denominator 0.5) is 2.0 (R7RS 6.2.6, #681). Every finite double is an
 * exact rational, so take it apart exactly and convert the part back. The
 * numerator is below 2^53 and always fits; the denominator is a power of two
 * and does not fit a double for a value below about 2^-1022 (5e-324 has
 * denominator 2^1074), which gives +inf.0 as an overflowing result does.
 * NaN and the infinities have no numerator and raise. */
static val_t flonum_ratio_part(double d, bool want_den, const char *who) {
    if (!isfinite(d))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: not a finite number", who);
    mpq_t q; mpq_init(q);
    mpq_set_d(q, d);
    double r;
    if (want_den) {
        mpz_srcptr z = mpq_denref(q);
        r = mpz_sizeinbase(z, 2) > 1024 ? INFINITY : mpz_get_d(z);
    } else {
        r = copysign(mpz_get_d(mpq_numref(q)), d);   /* keeps -0.0 */
    }
    mpq_clear(q);
    return num_make_float(r);
}
/* numerator and denominator of an MPFR value, which is m * 2^e exactly: both parts
 * are exact in MPFR at its precision (the numerator has at most that many bits and
 * the denominator is a power of 2), so they are MPFR values too (#687). */
static val_t mpfr_ratio_part(val_t v, bool want_den, const char *who) {
    mpfr_srcptr x = as_mpfr(v)->x;
    if (!mpfr_number_p(x))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: not a finite number", who);
    mpfr_prec_t p = mpfr_get_prec(x);
    mpz_t z; mpz_init(z);
    if (mpfr_zero_p(x)) {
        mpz_set_ui(z, want_den ? 1 : 0);
        val_t r = mpfr_make_from_z(z, p);
        mpz_clear(z);
        if (!want_den) mpfr_setsign(as_mpfr(r)->x, as_mpfr(r)->x, mpfr_signbit(x), MPFR_RNDN);   /* keeps -0 */
        return r;
    }
    /* x = z * 2^e with z odd, after the trailing zero bits of the mantissa move into e
     * (the mantissa has `prec` bits, so e alone says nothing about the size of x). */
    mpfr_exp_t e = mpfr_get_z_2exp(z, x);
    mp_bitcnt_t tz = mpz_scan1(z, 0);
    mpz_tdiv_q_2exp(z, z, tz);
    e += (mpfr_exp_t)tz;
    val_t r;
    if (e >= 0) {
        /* an integer: the numerator is x and the denominator is 1 */
        mpz_set_ui(z, 1);
        r = want_den ? mpfr_make_from_z(z, p) : mpfr_make_copy(v, p);
    } else if (!want_den) {
        r = mpfr_make_from_z(z, p);                       /* the odd mantissa: at most prec bits, exact */
    } else {
        r = mpfr_make(p);
        mpfr_set_ui_2exp(as_mpfr(r)->x, 1, -e, MPFR_RNDN);   /* the denominator 2^-e, a power of 2: exact */
        if (mpfr_inf_p(as_mpfr(r)->x)) {
            mpz_clear(z);
            scm_raise(V_FALSE, "%s: the denominator is beyond the exponent range of MPFR", who);
        }
    }
    mpz_clear(z);
    return r;
}
static val_t prim_numerator(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (vis_mpfr(av[0])) return mpfr_ratio_part(av[0], false, "numerator");
    if (vis_flonum(av[0])) return flonum_ratio_part(vfloat(av[0]), false, "numerator");
    if (vis_rational(av[0])) { mpz_t z; mpz_init_set(z, mpq_numref(as_rat(av[0])->q)); val_t r=make_big_from_mpz(z); mpz_clear(z); return r; }
    return av[0];
}
static val_t prim_denominator(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (vis_mpfr(av[0])) return mpfr_ratio_part(av[0], true, "denominator");
    if (vis_flonum(av[0])) return flonum_ratio_part(vfloat(av[0]), true, "denominator");
    if (vis_rational(av[0])) { mpz_t z; mpz_init_set(z, mpq_denref(as_rat(av[0])->q)); val_t r=make_big_from_mpz(z); mpz_clear(z); return r; }
    return vfix(1);
}
/* R7RS: the parts of make-rectangular are real numbers (#513). A complex
 * part used to be accepted and nested without limit, which made arithmetic
 * recurse once per level; a non-number made a "complex" holding a string. */
static val_t prim_make_rectangular(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    for (int i = 0; i < 2; i++)
        if (!num_is_complex_part(av[i]))
            scm_raise_code(EC_WRONG_TYPE_ARGUMENT,
                           "make-rectangular: the parts must be real numbers");
    return num_make_complex(av[0],av[1]);
}
/* make-polar computes in doubles, so it takes the plain real numbers; it
 * used to drop the imaginary part of a complex argument silently (#513). */
static val_t prim_make_polar(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    for (int i = 0; i < 2; i++)
        if (!(vis_fixnum(av[i]) || vis_bignum(av[i]) || vis_rational(av[i]) ||
              vis_flonum(av[i]) || vis_mpfr(av[i])))
            scm_raise_code(EC_WRONG_TYPE_ARGUMENT,
                           "make-polar: the magnitude and angle must be real numbers");
    double r=num_to_double(av[0]), theta=num_to_double(av[1]);
    return num_make_complex(num_make_float(r*cos(theta)), num_make_float(r*sin(theta)));
}
static val_t prim_real_part(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return num_real_part(av[0]);}
static val_t prim_imag_part(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return num_imag_part(av[0]);}
static val_t prim_magnitude(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return num_magnitude(av[0]);}
static val_t prim_angle(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return num_angle(av[0]);}

/* number<->string */
/* The radix argument of number->string and string->number: an exact integer
 * from 2 to 36. It went to GMP and strtol unchecked: (number->string 10 100)
 * was a segmentation fault (mpz_get_str returns NULL for a base it does not
 * support), and radix 0 made strtol guess the base from a C prefix (#410, #412). */
static int checked_radix(val_t r, const char *who) {
    if (!vis_fixnum(r) || vunfix(r) < 2 || vunfix(r) > 36)
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: radix must be an exact integer from 2 to 36", who);
    return (int)vunfix(r);
}
static val_t prim_num_str(int ac, val_t *av, void *ud) {
    (void)ud;
    /* Check for symbol second arg (notation name) */
    if (ac > 1 && vis_symbol(av[1])) {
        const char *note = as_sym(av[1])->data;
        int places = -1; /* auto */
        /* Check for #:places keyword: (number->string n 'neugebauer #:places k) */
        if (ac >= 4 && vis_symbol(av[2]) && strcmp(as_sym(av[2])->data, "#:places") == 0
                && vis_fixnum(av[3]))
            places = (int)vunfix(av[3]);
        if (strcmp(note, "neugebauer") == 0 || strcmp(note, "Neugebauer") == 0)
            return sex_to_neugebauer(av[0], places);
        if (strcmp(note, "cuneiform") == 0)
            return sex_to_cuneiform(av[0]);
        scm_raise(V_FALSE, "number->string: unknown notation '%s'", note);
    }
    return num_to_string(av[0], ac > 1 ? checked_radix(av[1], "number->string") : 10);
}
static val_t prim_str_num(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_string(av[0])) scm_raise(V_FALSE, "string->number: not a string");
    uint32_t slen_;
    const char *s = str_view(as_str(av[0]), &slen_);
    /* A character after an embedded NUL would be ignored: "12\0x" is not 12. */
    if (strlen(s) != slen_) return V_FALSE;
    if (ac > 1 && vis_symbol(av[1])) {
        const char *note = as_sym(av[1])->data;
        if (strcmp(note, "neugebauer") == 0 || strcmp(note, "Neugebauer") == 0)
            return sex_parse_neugebauer(s);
        if (strcmp(note, "cuneiform") == 0)
            return sex_parse_cuneiform(s);
        scm_raise(V_FALSE, "string->number: unknown notation '%s'", note);
    }
    int radix = ac > 1 ? checked_radix(av[1], "string->number") : 10;
    return parse_number_prefixed(s, radix);
}

/* ---- Characters ---- */
/* A character argument, checked: vunchr on anything else reads the bits of
 * some other value as a code point (#752). */
static inline uint32_t char_arg(val_t v, const char *who) {
    if (!vis_char(v)) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: not a character", who);
    return vunchr(v);
}
/* Every argument of a comparison is checked, not only those reached before
 * the answer is known: (char<? #\b #\a 5) is an error too. */
static void chars_check(int ac, val_t *av, const char *who) {
    for (int i = 0; i < ac; i++) char_arg(av[i], who);
}
/* Compiled code calls this where it reads a letrec or internal-define variable
 * before its init has run (see emit_load in compiler.c). */
static val_t prim_unassigned_variable(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    scm_raise(V_FALSE, "variable used before its definition: %s",
              vis_symbol(av[0]) ? sym_cstr(av[0]) : "?");
    return V_VOID;
}
static val_t prim_char_to_int(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return vfix((intptr_t)char_arg(av[0], "char->integer"));}
static val_t prim_int_to_char(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_fixnum(av[0])) scm_raise(V_FALSE, "integer->char: not an exact integer");
    intptr_t cp = vunfix(av[0]);
    /* Rejected outright rather than cast straight to uint32_t: a negative
     * or too-large value would otherwise silently become a bogus (but not
     * memory-unsafe on its own) codepoint outside valid Unicode, which
     * could then produce garbage UTF-8 output wherever the character is
     * later encoded. */
    if (cp < 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "integer->char: not a valid Unicode code point");
    return vchr((uint32_t)cp);
}
static val_t prim_char_upcase(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return vchr(unicode_to_upper(char_arg(av[0], "char-upcase")));}
static val_t prim_char_downcase(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return vchr(unicode_to_lower(char_arg(av[0], "char-downcase")));}
static val_t prim_char_foldcase(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return vchr(unicode_fold_case(char_arg(av[0], "char-foldcase")));}
#define CHAR_PRED(nm,test,who) static val_t prim_char_##nm(int ac, val_t *av, void *ud){(void)ac;(void)ud; return vbool(test(char_arg(av[0], who)));}
CHAR_PRED(alpha_p, unicode_is_alphabetic, "char-alphabetic?") CHAR_PRED(numeric_p, unicode_is_numeric, "char-numeric?") CHAR_PRED(whitespace_p, unicode_is_whitespace, "char-whitespace?")
CHAR_PRED(upper_p, unicode_is_upper, "char-upper-case?") CHAR_PRED(lower_p, unicode_is_lower, "char-lower-case?")
static val_t prim_char_eq(int ac, val_t *av, void *ud) {(void)ud; chars_check(ac, av, "char=?"); for(int i=1;i<ac;i++) if(vunchr(av[i-1])!=vunchr(av[i])) return V_FALSE; return V_TRUE;}
static val_t prim_char_lt(int ac, val_t *av, void *ud) {(void)ud; chars_check(ac, av, "char<?"); for(int i=1;i<ac;i++) if(vunchr(av[i-1])>=vunchr(av[i])) return V_FALSE; return V_TRUE;}

/* ---- Strings ---- */
static val_t prim_make_string(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_fixnum(av[0])) scm_raise(V_FALSE, "make-string: not an exact integer");
    intptr_t k = vunfix(av[0]);
    /* Negative rejected outright (would otherwise wrap to a huge size on
     * the (uint32_t) cast below and attempt a multi-GB allocation); a size
     * beyond UINT32_MAX rejected too, since it would silently wrap down
     * to a small in-range value on that same cast instead of erroring. */
    if (k < 0 || k > (intptr_t)UINT32_MAX)
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "make-string: invalid size");
    int fill = ac>1 ? (int)char_arg(av[1], "make-string") : ' ';
    return scm_make_string((uint32_t)k, fill);
}
static val_t prim_string(int ac, val_t *av, void *ud) {
    (void)ud;
    val_t port = port_open_output_string();
    for(int i=0;i<ac;i++) port_write_char(port,(int)char_arg(av[i], "string"));
    return port_get_output_string(port);
}
/* Forward-declared: defined below, alongside the substring/string-copy
 * range-validation code that already relies on them. prim_string_ref used
 * to maintain its own separate byte-counting loop that was missing the
 * "skip any trailing continuation bytes" step str_char_offset already has
 * (see its body), so it could land mid-sequence on a multi-byte character
 * immediately before the target index and then decode garbage from that
 * misaligned position. Reusing this one implementation removes the
 * divergence instead of patching the copy.
 *
 * str_nchars/str_char_offset cache their result on the String itself (see
 * STR_META_VALID and friends in object.h) rather than rescanning the whole
 * byte buffer from scratch on every call — a loop of increasing
 * string-ref/string-length calls over the same string (exactly what a
 * cursor-based parser like (curry csv)/(curry toml)/(curry yaml) does) is
 * amortized O(1) per call instead of O(n), which used to make a full scan
 * O(n²) overall. str_invalidate_cache MUST be called after any mutation of
 * a string's bytes (string-set!, string-fill!, string-copy!) so a stale
 * cache is never read as if it were still current. */
/* A fresh external buffer for a string whose byte length changes. Its length
 * lives in the buffer, and str_publish swaps the pointer in with one release
 * store, so a reader on another thread sees the old string or the new one,
 * never a mix of the two (#633). */
static StrExt *strext_new(uint32_t len) {
    StrExt *e = (StrExt *)gc_alloc_atomic(sizeof(StrExt) + (size_t)len + 1);
    e->len = len;
    e->data[len] = '\0';
    return e;
}
/* Strings are allocated pointer-free (gc_alloc_atomic), so the collector does
 * not see s->ext, and a buffer reachable only from there would be freed while
 * the string still uses it (shown by a CURRY_GC_STRESS build). A registered
 * finalizer's client data stays alive as long as its object does, so the
 * buffer is registered as the client data of a no-op finalizer on s. Each
 * width change replaces the previous registration. The registration comes
 * first, so the buffer is already protected when it becomes visible. */
static void str_ext_noop(void *obj, void *client) { (void)obj; (void)client; }
static void str_publish(String *s, StrExt *e) {
    gc_finalizer_unordered(s, str_ext_noop, e);
    __atomic_store_n(&s->ext, e, __ATOMIC_RELEASE);
}

static uint32_t str_nchars(String *s);
static uint32_t str_char_offset(String *s, const char *data, uint32_t byte_len, uint32_t n);
static void str_invalidate_cache(String *s);
static void str_note_replaced(String *s, const char *data, uint32_t len, uint32_t k, uint32_t b);

static val_t prim_string_length(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_string(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "string-length: not a string");
    /* UTF-8 character count (not byte length) — cached, see str_nchars. */
    String *s = as_str(av[0]);
    return vfix(str_nchars(s));
}

static val_t prim_string_ref(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_string(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "string-ref: not a string");
    if (!vis_fixnum(av[1])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "string-ref: not an exact integer");
    String *s = as_str(av[0]); intptr_t idx = vunfix(av[1]);
    /* idx checked against 0 explicitly (not cast to unsigned) so a negative
     * index raises cleanly instead of wrapping to a huge offset. */
    if (idx < 0 || (uintptr_t)idx > UINT32_MAX)
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "string-ref: index out of range");
    uint32_t slen;
    const char *sd = str_view(s, &slen);
    const char *end = sd + slen;
    const char *p = sd + str_char_offset(s, sd, slen, (uint32_t)idx);
    /* idx >= character count: str_char_offset clamps to byte_len (the
     * buffer end) rather than raising itself, so that's checked here,
     * before any decode read past the buffer. */
    if (p >= end) scm_raise_code(EC_INDEX_OUT_OF_RANGE, "string-ref: index out of range");
    unsigned char c = (unsigned char)*p;
    uint32_t cp;
    int seqlen;
    if      (c < 0x80)           { cp = c;        seqlen = 1; }
    else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; seqlen = 2; }
    else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; seqlen = 3; }
    else                         { cp = c & 0x07; seqlen = 4; }
    /* A lead byte's own presence within [sd,end) doesn't guarantee its
     * continuation bytes are too — a String can still end up holding
     * malformed/truncated UTF-8 (utf8->string validates now, but other
     * routes to a String's raw bytes may not), and a multi-byte lead byte
     * could be the buffer's very last byte. Reading
     * p[1..seqlen-1] unconditionally in that case would run past the
     * string's allocation; raise instead of decoding out of bounds,
     * mirroring how (curry ports)' read_utf8_codepoint (src/port.c)
     * already stops rather than reading past its own input on a
     * truncated sequence. */
    if (p + seqlen > end) scm_raise_code(EC_INDEX_OUT_OF_RANGE, "string-ref: truncated UTF-8 sequence");
    for (int i = 1; i < seqlen; i++) cp = (cp << 6) | ((unsigned char)p[i] & 0x3F);
    return vchr(cp);
}
/* Scans a String's byte content exactly once (until the next mutation
 * invalidates the cache) to determine its character count and whether
 * every byte is plain ASCII. Populates s->nchars and the STR_IS_ASCII /
 * STR_META_VALID flags; a no-op if the cache is already valid. Every
 * String constructor already explicitly zeroes hdr.flags, so a freshly
 * allocated string always starts with STR_META_VALID unset — no separate
 * initialization of this cache is needed at any allocation site. */
static void str_ensure_meta(String *s) {
    /* acquire: pairs with the release below, so that whoever sees the bit sees nchars */
    if (__atomic_load_n(&s->hdr.flags, __ATOMIC_ACQUIRE) & STR_META_VALID) return;
    uint32_t byte_len;
    const unsigned char *p = (const unsigned char *)str_view(s, &byte_len);
    uint32_t n = 0;
    bool ascii = true;
    for (uint32_t b = 0; b < byte_len; b++) {
        if (p[b] >= 0x80) ascii = false;
        if ((p[b] & 0xC0) != 0x80) n++;
    }
    s->nchars = n;
    /* Flag updates are atomic read-modify-writes so that two threads setting
     * or clearing different bits cannot undo each other. A cache computed from
     * a view that another thread has since replaced can still be stale until
     * the next mutation; sharing a mutable string is unsupported
     * (docs/reference/concurrency.md), this only keeps accesses in bounds. */
    __atomic_fetch_and(&s->hdr.flags, (uint32_t)~(STR_IS_ASCII | STR_CURSOR_VALID), __ATOMIC_RELAXED);
    __atomic_fetch_or(&s->hdr.flags, (uint32_t)(STR_META_VALID | (ascii ? STR_IS_ASCII : 0)), __ATOMIC_RELEASE);
}

/* Character count, cached (see str_ensure_meta). Replaces what used to be
 * an independent "count non-continuation bytes" loop duplicated across
 * string-length, string-ref, string-set!, string_range_to_bytes, and
 * string-copy!. */
static uint32_t str_nchars(String *s) { str_ensure_meta(s); return s->nchars; }

/* Must be called after any in-place mutation of a string's bytes
 * (string-set!, string-fill!, string-copy!) — the mutation may have
 * changed the character count, ASCII-ness, or made the cursor cache's
 * remembered byte offset point at the wrong place, so the cache has to be
 * recomputed from scratch (lazily, on next use) rather than trusted. */
static void str_invalidate_cache(String *s) {
    __atomic_fetch_and(&s->hdr.flags, (uint32_t)~(STR_META_VALID | STR_IS_ASCII | STR_CURSOR_VALID), __ATOMIC_RELEASE);
}

static inline void str_cursor_store(String *s, uint32_t idx, uint32_t off) {
    __atomic_store_n(&s->cursor, (uint64_t)off << 32 | idx, __ATOMIC_RELAXED);
}

/* After characters were replaced one for one, starting at character k and byte
 * offset b of the len bytes at data: rescanning the string here made a loop of
 * string-set! quadratic (#748). The character count is unchanged, so is every
 * offset up to b, and every character is one byte exactly when there are as
 * many bytes as characters. */
static void str_note_replaced(String *s, const char *data, uint32_t len, uint32_t k, uint32_t b) {
    /* b is the start of a character; if another thread has changed the string
     * so that it is not, rescan instead. */
    if (!(s->hdr.flags & STR_META_VALID) || (b < len && ((unsigned char)data[b] & 0xC0) == 0x80)) {
        str_invalidate_cache(s);
        return;
    }
    bool ascii = len == s->nchars;
    str_cursor_store(s, k, b);
    if (ascii) __atomic_fetch_or(&s->hdr.flags, (uint32_t)STR_IS_ASCII, __ATOMIC_RELEASE);
    else       __atomic_fetch_and(&s->hdr.flags, (uint32_t)~STR_IS_ASCII, __ATOMIC_RELEASE);
    __atomic_fetch_or(&s->hdr.flags, (uint32_t)STR_CURSOR_VALID, __ATOMIC_RELEASE);
}

/* Byte offset of character index n, clamped to s->len if n is at or past
 * the string's own character count (the same "clamp rather than raise"
 * contract the original single free-function version of this had —
 * callers are responsible for checking the returned offset against the
 * buffer end themselves, same as before).
 *
 * O(1) for an ASCII string (byte offset == char index, always). For a
 * non-ASCII string the scan runs forwards or backwards from the cached
 * cursor, or from byte 0 if that is nearer, so
 * stepping through a string in either direction is O(1) amortized and a
 * random access is O(n). */
static uint32_t str_char_offset(String *s, const char *data, uint32_t byte_len, uint32_t n) {
    /* data/byte_len are the caller's own view of the string. The cache fields
     * can belong to another thread's view of a string being resized, so every
     * offset taken from them is clamped to byte_len (#633). */
    str_ensure_meta(s);
    /* The flags first, with acquire, then the cursor: read the other way round, a
     * thread could load a cursor never written and then see another thread's
     * STR_CURSOR_VALID (#773). */
    uint32_t flags = __atomic_load_n(&s->hdr.flags, __ATOMIC_ACQUIRE);
    if (flags & STR_IS_ASCII) { uint32_t r = n < s->nchars ? n : byte_len; return r < byte_len ? r : byte_len; }
    uint32_t i, b;
    /* Read once into a local, then validated: another thread may rewrite the
     * cursor between a check and a use. */
    uint64_t cur = (flags & STR_CURSOR_VALID) ? __atomic_load_n(&s->cursor, __ATOMIC_RELAXED) : 0;
    uint32_t ci = (uint32_t)cur, co = (uint32_t)(cur >> 32);
    if ((flags & STR_CURSOR_VALID) && co <= byte_len && (n >= ci || ci - n < n)) {
        i = ci; b = co;
        while (i > n && b > 0) {
            b--;
            if (((unsigned char)data[b] & 0xC0) != 0x80) i--;
        }
    } else {
        i = 0; b = 0;
    }
    while (b < byte_len && i < n) {
        if (((unsigned char)data[b] & 0xC0) != 0x80) i++;
        b++;
    }
    /* Advance past continuation bytes when i==n was hit mid-sequence */
    while (b < byte_len && ((unsigned char)data[b] & 0xC0) == 0x80) b++;
    str_cursor_store(s, i, b);
    __atomic_fetch_or(&s->hdr.flags, (uint32_t)STR_CURSOR_VALID, __ATOMIC_RELEASE);
    return b < byte_len ? b : byte_len;
}

/* Validate a [start,end) *character* range against a UTF-8 buffer's real
 * character count and convert it to byte offsets — used by every
 * string primitive that takes an optional start/end pair. Unlike calling
 * str_char_offset() directly on an unchecked index, this raises on a
 * negative, inverted, or out-of-range index instead of silently clamping
 * to the buffer end (which corrupts rather than errors, since callers
 * then compute lengths as a difference of two independently-clamped
 * offsets that can end up in the wrong order). */
static void string_range_to_bytes(String *s, const char *sd, uint32_t slen,
                                   int ac, val_t *av, int start_idx,
                                   const char *who,
                                   uint32_t *sb_out, uint32_t *eb_out) {
    uint32_t nchars = str_nchars(s);
    if (ac > start_idx && !vis_fixnum(av[start_idx]))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: start must be exact integer", who);
    if (ac > start_idx + 1 && !vis_fixnum(av[start_idx + 1]))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: end must be exact integer", who);
    intptr_t istart = ac > start_idx     ? vunfix(av[start_idx])     : 0;
    intptr_t iend   = ac > start_idx + 1 ? vunfix(av[start_idx + 1]) : (intptr_t)nchars;
    /* Compared against nchars widened to intptr_t, not iend narrowed to
     * uint32_t: nchars always fits in intptr_t (pointer-width here), but
     * a fixnum index larger than UINT32_MAX would wrap to something
     * small on a plain (uint32_t) cast and could slip past the check. */
    if (istart < 0 || iend < istart || iend > (intptr_t)nchars)
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "%s: index out of range", who);
    *sb_out = str_char_offset(s, sd, slen, (uint32_t)istart);
    *eb_out = str_char_offset(s, sd, slen, (uint32_t)iend);
    if (*eb_out < *sb_out) *eb_out = *sb_out;
}
static val_t prim_string_copy(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_string(av[0])) scm_raise(V_FALSE, "string-copy: not a string");
    String *s = as_str(av[0]);
    uint32_t s_n;
    const char *sd = str_view(s, &s_n);
    uint32_t sb, eb;
    string_range_to_bytes(s, sd, s_n, ac, av, 1, "string-copy", &sb, &eb);
    uint32_t len = eb - sb;
    String *r = (String *)gc_alloc_atomic(sizeof(String) + len + 1);
    r->hdr.type=T_STRING; r->hdr.flags=0; r->ilen=len; r->hash=0; r->orig_cap=len; r->ext=NULL;
    memcpy(r->data, sd + sb, len); r->data[len] = '\0';
    return vptr(r);
}
static val_t prim_string_append(int ac, val_t *av, void *ud) {
    (void)ud; if(ac==0) { String *e=CURRY_NEW_FLEX_ATOM(String, 1);   /* data[0] is the NUL */ e->hdr.type=T_STRING; e->hdr.flags=0; e->ilen=0; e->hash=0; e->orig_cap=0; e->ext=NULL; e->data[0]=0; return vptr(e); }
    /* Measure first, allocate once, copy each part in. Folding through
     * scm_string_append copied the growing result once per argument, which
     * is quadratic in the argument count (#629). */
    uint64_t total = 0;
    for (int i = 0; i < ac; i++) {
        if (!vis_string(av[i])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "string-append: not a string");
        total += str_len(as_str(av[i]));
    }
    if (total > UINT32_MAX - 1) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "string-append: result too long");
    uint32_t len = (uint32_t)total;
    String *r = (String *)gc_alloc_atomic(sizeof(String) + len + 1);
    r->hdr.type=T_STRING; r->hdr.flags=0; r->hash=0; r->orig_cap=len; r->ext=NULL;
    uint32_t off = 0;
    for (int i = 0; i < ac; i++) {
        /* A part resized by another thread between the passes: take its
         * pointer and length from one view, and never write past the
         * allocation (#633). */
        uint32_t n;
        const char *d = str_view(as_str(av[i]), &n);
        if (n > len - off) n = len - off;
        memcpy(r->data + off, d, n);
        off += n;
    }
    /* If a part shrank meanwhile, off < len: the tail is unwritten, so the
     * result must not claim it. */
    r->ilen = off;
    r->data[off] = '\0';
    return vptr(r);
}
static val_t prim_string_to_list(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_string(av[0])) scm_raise(V_FALSE, "string->list: not a string");
    String *s = as_str(av[0]);
    uint32_t s_n;
    const char *sd = str_view(s, &s_n);
    uint32_t sb, eb;
    string_range_to_bytes(s, sd, s_n, ac, av, 1, "string->list", &sb, &eb);
    val_t port = port_open_input_string(sd + sb, eb - sb);
    val_t chars = V_NIL; int cp;
    while((cp=port_read_char(port))!=-1) chars=scm_cons(vchr((uint32_t)cp),chars);
    return scm_reverse(chars);
}
/* string->vector (R7RS 6.7): same single decode pass as string->list
 * above (byte range -> variable-width UTF-8 codepoints, so the final
 * element count isn't known upfront), but built straight into a Vector
 * instead of going through a list at all -- string->list followed by
 * list->vector would work too, but walks the codepoints twice for no
 * reason. Collected in reverse via cons (cheap, no realloc), then
 * filled into the Vector from the end backward once the final count is
 * known, same shape as %indexed-pairs' own backward-build in this file. */
static val_t prim_string_to_vector(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_string(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "string->vector: not a string");
    String *s = as_str(av[0]);
    uint32_t s_n;
    const char *sd = str_view(s, &s_n);
    uint32_t sb, eb;
    string_range_to_bytes(s, sd, s_n, ac, av, 1, "string->vector", &sb, &eb);
    val_t port = port_open_input_string(sd + sb, eb - sb);
    val_t chars = V_NIL; int cp; uint32_t n = 0;
    while ((cp = port_read_char(port)) != -1) { chars = scm_cons(vchr((uint32_t)cp), chars); n++; }
    Vector *v = CURRY_NEW_FLEX(Vector, n);
    v->hdr.type = T_VECTOR; v->hdr.flags = 0; v->len = n;
    for (uint32_t i = n; i > 0; i--) { v->data[i-1] = vcar(chars); chars = vcdr(chars); }
    return vptr(v);
}
/* (string-map proc string1 string2 ...): the string of the characters proc
 * returns, stopping at the end of the shortest string (R7RS 6.7). It was not
 * defined at all (#419). */
static val_t prim_string_map(int ac, val_t *av, void *ud) {
    (void)ud;
    val_t proc = av[0];
    int nstrs = ac - 1;
    for (int i = 0; i < nstrs; i++)
        if (!vis_string(av[i+1])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "string-map: not a string");
    val_t *ports = (val_t *)alloca((size_t)nstrs * sizeof(val_t));
    for (int i = 0; i < nstrs; i++) {
        String *s = as_str(av[i+1]);
        { uint32_t n; const char *d = str_view(s, &n); ports[i] = port_open_input_string(d, n); }
    }
    val_t out = port_open_output_string();
    for (;;) {
        /* one character from every string, so that none is left half-read
         * when a shorter one ends */
        val_t args = V_NIL; bool any_eof = false;
        for (int i = nstrs - 1; i >= 0; i--) {
            int cp = port_read_char(ports[i]);
            if (cp == -1) any_eof = true;
            else args = scm_cons(vchr((uint32_t)cp), args);
        }
        if (any_eof) break;
        val_t c = apply(proc, args);
        if (!vis_char(c)) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "string-map: the procedure did not return a character");
        port_write_char(out, (int)vunchr(c));
    }
    return port_get_output_string(out);
}
static val_t prim_string_for_each(int ac, val_t *av, void *ud) {
    (void)ud;
    val_t proc = av[0];
    int nstrs = ac - 1;
    for (int i = 0; i < nstrs; i++)
        if (!vis_string(av[i+1])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "string-for-each: not a string");
    /* Collect ports for each string */
    val_t *ports = (val_t *)alloca((size_t)nstrs * sizeof(val_t));
    for (int i = 0; i < nstrs; i++) {
        String *s = as_str(av[i+1]);
        { uint32_t n; const char *d = str_view(s, &n); ports[i] = port_open_input_string(d, n); }
    }
    for (;;) {
        val_t args = V_NIL; bool any_eof = false;
        for (int i = nstrs - 1; i >= 0; i--) {
            int cp = port_read_char(ports[i]);
            if (cp == -1) { any_eof = true; break; }
            args = scm_cons(vchr((uint32_t)cp), args);
        }
        if (any_eof) break;
        apply(proc, args);
    }
    return V_VOID;
}
static val_t prim_string_fill_bang(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_string(av[0])) scm_raise(V_FALSE, "string-fill!: not a string");
    if (!vis_char(av[1]))   scm_raise(V_FALSE, "string-fill!: not a character");
    String *s = as_str(av[0]);
    uint32_t s_n;
    char *sd = str_view(s, &s_n);
    uint32_t sb, eb;
    string_range_to_bytes(s, sd, s_n, ac, av, 2, "string-fill!", &sb, &eb);
    uint32_t k = ac > 2 ? (uint32_t)vunfix(av[2]) : 0;   /* the character at sb */
    /* Encode fill char */
    uint32_t u = char_arg(av[1], "string-fill!"); char enc[4]; int elen;
    if      (u < 0x80)    { enc[0]=(char)u; elen=1; }
    else if (u < 0x800)   { enc[0]=(char)(0xC0|(u>>6)); enc[1]=(char)(0x80|(u&0x3F)); elen=2; }
    else if (u < 0x10000) { enc[0]=(char)(0xE0|(u>>12)); enc[1]=(char)(0x80|((u>>6)&0x3F)); enc[2]=(char)(0x80|(u&0x3F)); elen=3; }
    else { enc[0]=(char)(0xF0|(u>>18)); enc[1]=(char)(0x80|((u>>12)&0x3F)); enc[2]=(char)(0x80|((u>>6)&0x3F)); enc[3]=(char)(0x80|(u&0x3F)); elen=4; }
    /* The range holds `count` characters of mixed widths, and each becomes
     * elen bytes. When that is the same number of bytes, fill in place;
     * otherwise the string's byte length changes and it moves to a new
     * buffer, as string-set! does (#635). */
    uint32_t count = 0;
    for (uint32_t b = sb; b < eb; b++)
        if (((unsigned char)sd[b] & 0xC0) != 0x80) count++;
    uint64_t filled = (uint64_t)count * (uint64_t)elen;
    if (filled == (uint64_t)(eb - sb)) {
        for (uint32_t b = sb; b < eb; b += (uint32_t)elen)
            memcpy(sd + b, enc, (size_t)elen);
        str_note_replaced(s, sd, s_n, k, sb);
    } else {
        uint64_t new_len64 = (uint64_t)s_n - (eb - sb) + filled;
        if (new_len64 > UINT32_MAX - 1)
            scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "string-fill!: result too long");
        uint32_t new_len = (uint32_t)new_len64;
        StrExt *ne = strext_new(new_len);
        memcpy(ne->data, sd, sb);
        for (uint32_t i = 0; i < count; i++)
            memcpy(ne->data + sb + (size_t)i * (size_t)elen, enc, (size_t)elen);
        memcpy(ne->data + sb + filled, sd + eb, s_n - eb);
        str_publish(s, ne);
        str_note_replaced(s, ne->data, new_len, k, sb);
    }
    s->hash = 0;
    return V_VOID;
}
/* Full Unicode case conversion of a string (R7RS 6.7). mode: 0 upcase,
 * 1 downcase (with the final-sigma rule), 2 foldcase. */
static val_t string_case_map_bytes(const char *data, size_t len, int mode) {
    val_t in = port_open_input_string(data, len);
    size_t cap = len + 1, n = 0;
    uint32_t *cps = gc_alloc_atomic(cap * sizeof(uint32_t));
    int cp;
    while ((cp = port_read_char(in)) != -1) cps[n++] = (uint32_t)cp;
    val_t out = port_open_output_string();
    for (size_t i = 0; i < n; i++) {
        uint32_t m[3];
        int k;
        if (mode == 0) k = unicode_full_upper(cps[i], m);
        else if (mode == 2) k = unicode_full_fold(cps[i], m);
        else if (cps[i] == 0x3A3) {
            /* capital sigma at the end of a word is final sigma */
            /* Final_Sigma: a cased letter before (skipping case-ignorable
             * characters), no cased letter after (likewise) */
            size_t b = i, a = i + 1;
            while (b > 0 && unicode_is_case_ignorable(cps[b - 1])) b--;
            bool after = b > 0 && unicode_is_cased(cps[b - 1]);
            while (a < n && unicode_is_case_ignorable(cps[a])) a++;
            bool before = a < n && unicode_is_cased(cps[a]);
            m[0] = (after && !before) ? 0x3C2 : 0x3C3;
            k = 1;
        } else k = unicode_full_lower(cps[i], m);
        for (int j = 0; j < k; j++) port_write_char(out, (int)m[j]);
    }
    return port_get_output_string(out);
}
/* Full Unicode case folding of len bytes of UTF-8, as a string (the reader's
 * #!fold-case, #550). */
val_t scm_string_foldcase_bytes(const char *data, size_t len) {
    return string_case_map_bytes(data, len, 2);
}
static val_t string_case_map(val_t str, int mode) {
    String *s = as_str(str);
    uint32_t n; const char *d = str_view(s, &n);
    return string_case_map_bytes(d, (size_t)n, mode);
}
static val_t prim_string_foldcase(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_string(av[0])) scm_raise(V_FALSE, "string-foldcase: not a string");
    return string_case_map(av[0], 2);
}
static val_t prim_list_to_string(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    val_t port = port_open_output_string();
    val_t lst = av[0];
    /* (list->string 5) was "" and a non-character element was written as a
     * garbage code point (#389). */
    if (scm_list_length(lst) < 0) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "list->string: not a proper list");
    while(vis_pair(lst)) {
        if (!vis_char(vcar(lst))) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "list->string: element is not a character");
        port_write_char(port,(int)vunchr(vcar(lst))); lst=vcdr(lst);
    }
    return port_get_output_string(port);
}
static val_t prim_string_to_symbol(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return scm_string_to_symbol(av[0]);}
static val_t prim_symbol_to_string(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return scm_symbol_to_string(av[0]);}
/* Comparison primitives (string=?/<?/etc, string-ci=?/<?/etc) take a
 * variable-length chain of arguments and all compare adjacent pairs; check
 * every argument up front rather than relying on the pairwise loop to touch
 * each one, since that loop never re-validates an element already consumed
 * as the *left* side of a prior pair. */
static void check_all_strings(int ac, val_t *av, const char *who) {
    for (int i = 0; i < ac; i++)
        if (!vis_string(av[i])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: not a string", who);
}
val_t prim_string_eq(int ac, val_t *av, void *ud) {
    (void)ud; check_all_strings(ac, av, "string=?");
    for(int i=1;i<ac;i++) { String *a=as_str(av[i-1]),*b=as_str(av[i]); if(!str_equal(a,b)) return V_FALSE; } return V_TRUE;
}
static val_t prim_string_lt(int ac, val_t *av, void *ud) {
    (void)ud; check_all_strings(ac, av, "string<?");
    for(int i=1;i<ac;i++) { if(strcmp(str_data(as_str(av[i-1])),str_data(as_str(av[i])))>=0) return V_FALSE; } return V_TRUE;
}
static val_t prim_substring(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_string(av[0])) scm_raise(V_FALSE, "substring: not a string");
    String *s = as_str(av[0]);
    uint32_t s_n;
    const char *sd = str_view(s, &s_n);
    uint32_t sb, eb;
    string_range_to_bytes(s, sd, s_n, ac, av, 1, "substring", &sb, &eb);
    uint32_t len = eb - sb;
    String *r = (String *)gc_alloc_atomic(sizeof(String) + len + 1);
    r->hdr.type=T_STRING; r->hdr.flags=0; r->ilen=len; r->hash=0; r->orig_cap=len; r->ext=NULL;
    memcpy(r->data, sd + sb, len); r->data[len] = '\0';
    return vptr(r);
}
static val_t prim_write_string(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_string(av[0])) scm_raise(V_FALSE, "write-string: not a string");
    String *s = as_str(av[0]);
    uint32_t s_n;
    const char *sd = str_view(s, &s_n);
    val_t port = ac > 1 ? av[1] : port_current_out();
    uint32_t sb, eb;
    string_range_to_bytes(s, sd, s_n, ac, av, 2, "write-string", &sb, &eb);
    port_write_string(port, sd + sb, eb - sb);
    return V_VOID;
}
static val_t prim_string_to_utf8(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_string(av[0])) scm_raise(V_FALSE, "string->utf8: not a string");
    String *s = as_str(av[0]);
    uint32_t s_n;
    const char *sd = str_view(s, &s_n);
    uint32_t sb, eb;
    string_range_to_bytes(s, sd, s_n, ac, av, 1, "string->utf8", &sb, &eb);
    uint32_t len = eb - sb;
    Bytevector *b = CURRY_NEW_FLEX_ATOM(Bytevector, len);
    b->hdr.type=T_BYTEVECTOR; b->hdr.flags=0; b->len=len;
    memcpy(b->data, sd + sb, len);
    return vptr(b);
}
/* Rejects anything strtod/raw-copy would silently accept as bytes but
 * isn't actually well-formed UTF-8: truncated multi-byte sequences,
 * continuation bytes not preceded by a lead byte, overlong encodings
 * (e.g. a 2-byte sequence for a codepoint that fits in 1 byte), lead
 * bytes above the 4-byte range (0xF5-0xFF, would need a 5th/6th byte or
 * exceed U+10FFFF), and encoded UTF-16 surrogate halves (U+D800-U+DFFF,
 * never valid as a scalar value in UTF-8). Mirrors the lead/continuation
 * decode shape prim_string_ref already uses, but validating rather than
 * decoding to a char, and over a whole byte range instead of one char. */
static bool utf8_is_well_formed(const unsigned char *p, uint32_t len) {
    uint32_t i = 0;
    while (i < len) {
        unsigned char c = p[i];
        uint32_t cp; int seqlen; uint32_t min_cp;
        if (c < 0x80) { i++; continue; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; seqlen = 2; min_cp = 0x80; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; seqlen = 3; min_cp = 0x800; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; seqlen = 4; min_cp = 0x10000; }
        else return false; /* stray continuation byte, or 0xF5-0xFF */
        /* len - i, not i + seqlen > len: bytevectors are permitted up to
         * UINT32_MAX bytes (see make-bytevector), and i + seqlen can wrap
         * uint32_t back down to a small value near the buffer's end,
         * silently passing the truncation check and reading up to 3 bytes
         * past the allocation. i < len is the loop invariant here, so
         * len - i can never underflow. */
        if ((uint32_t)seqlen > len - i) return false; /* truncated */
        for (int k = 1; k < seqlen; k++) {
            unsigned char cc = p[i + (uint32_t)k];
            if ((cc & 0xC0) != 0x80) return false; /* not a continuation byte */
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (cp < min_cp) return false;              /* overlong encoding */
        if (cp > 0x10FFFF) return false;             /* beyond Unicode range */
        if (cp >= 0xD800 && cp <= 0xDFFF) return false; /* surrogate half */
        i += (uint32_t)seqlen;
    }
    return true;
}
static val_t prim_utf8_to_string(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_bytes(av[0])) scm_raise(V_FALSE, "utf8->string: not a bytevector");
    Bytevector *bv = as_bytes(av[0]);
    if (ac > 1 && !vis_fixnum(av[1])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "utf8->string: start must be exact integer");
    if (ac > 2 && !vis_fixnum(av[2])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "utf8->string: end must be exact integer");
    intptr_t istart = ac > 1 ? vunfix(av[1]) : 0;
    intptr_t iend   = ac > 2 ? vunfix(av[2]) : (intptr_t)bv->len;
    if (istart < 0 || iend < istart || iend > (intptr_t)bv->len)
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "utf8->string: index out of range");
    uint32_t sb = (uint32_t)istart, eb = (uint32_t)iend;
    uint32_t len = eb - sb;
    if (!utf8_is_well_formed(bv->data + sb, len))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "utf8->string: invalid UTF-8 sequence");
    String *r = (String *)gc_alloc_atomic(sizeof(String) + len + 1);
    r->hdr.type=T_STRING; r->hdr.flags=0; r->ilen=len; r->hash=0; r->orig_cap=len; r->ext=NULL;
    memcpy(r->data, bv->data + sb, len); r->data[len] = '\0';
    return vptr(r);
}

/* ---- Vectors ---- */
static val_t prim_make_vector(int ac, val_t *av, void *ud) {
    (void)ud;
    intptr_t k;
    if (vis_fixnum(av[0])) {
        k = vunfix(av[0]);
    } else if (vis_flonum(av[0])) {
        double d = vfloat(av[0]);
        if (!(d >= 0 && d <= (double)UINT32_MAX && d == (double)(uint32_t)d))
            scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "make-vector: not an exact non-negative integer");
        k = (intptr_t)d;
    } else {
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "make-vector: not an exact non-negative integer");
    }
    if (k < 0) scm_raise_code(EC_INDEX_OUT_OF_RANGE, "make-vector: negative size");
    if (k > (intptr_t)UINT32_MAX)
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "make-vector: invalid size");
    uint32_t n = (uint32_t)k; val_t fill=ac>1?av[1]:V_VOID;
    Vector *v = CURRY_NEW_FLEX(Vector, n);
    v->hdr.type=T_VECTOR; v->hdr.flags=0; v->len=n;
    for(uint32_t i=0;i<n;i++) v->data[i]=fill;
    return vptr(v);
}
static val_t prim_vector(int ac, val_t *av, void *ud) {
    (void)ud; Vector *v=CURRY_NEW_FLEX(Vector,(uint32_t)ac);
    v->hdr.type=T_VECTOR; v->hdr.flags=0; v->len=(uint32_t)ac;
    for(int i=0;i<ac;i++) v->data[i]=av[i];
    return vptr(v);
}
static val_t prim_vector_length(int ac, val_t *av, void *ud) {(void)ac;(void)ud; if (!vis_vector(av[0])) scm_raise(V_FALSE, "vector-length: not a vector"); return vfix(as_vec(av[0])->len);}
static val_t prim_vector_ref(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_vector(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "vector-ref: not a vector");
    if (!vis_fixnum(av[1])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "vector-ref: not an exact integer");
    Vector *v = as_vec(av[0]);
    intptr_t i = vunfix(av[1]);
    if (i < 0 || (uintptr_t)i >= v->len)
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "vector-ref: index %ld out of bounds (length %u)", (long)i, v->len);
    return v->data[i];
}
static val_t prim_vector_set(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_vector(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "vector-set!: not a vector");
    if (!vis_fixnum(av[1])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "vector-set!: not an exact integer");
    Vector *v = as_vec(av[0]);
    intptr_t i = vunfix(av[1]);
    if (i < 0 || (uintptr_t)i >= v->len)
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "vector-set!: index %ld out of bounds (length %u)", (long)i, v->len);
    gc_wb_slot(&v->data[i], av[2]);
    return V_VOID;
}
/* Validate a [start,end) index range against len (a vector's/bytevector's
 * real element/byte count) and reject anything out of range instead of
 * silently proceeding with a garbage-clamped or wrapped range — the same
 * bug class fixed for the UTF-8 string primitives' string_range_to_bytes
 * (this is the non-UTF-8 sibling: a plain index range, no multi-byte
 * char-to-byte conversion needed). Compares s/e as intptr_t widened
 * against len rather than len narrowed to match a cast index, so a
 * fixnum index larger than UINT32_MAX can't wrap to something small and
 * slip past the check; a negative index is rejected outright rather than
 * silently becoming a huge uint32_t offset. */
static void validate_index_range(int ac, val_t *av, int start_idx, uint32_t len,
                                  const char *who, uint32_t *s_out, uint32_t *e_out) {
    if (ac > start_idx && !vis_fixnum(av[start_idx]))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: start must be exact integer", who);
    if (ac > start_idx + 1 && !vis_fixnum(av[start_idx + 1]))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: end must be exact integer", who);
    intptr_t s = ac > start_idx     ? vunfix(av[start_idx])     : 0;
    intptr_t e = ac > start_idx + 1 ? vunfix(av[start_idx + 1]) : (intptr_t)len;
    if (s < 0 || e < s || e > (intptr_t)len)
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "%s: index out of range", who);
    *s_out = (uint32_t)s; *e_out = (uint32_t)e;
}
static val_t prim_vector_to_list(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_vector(av[0])) scm_raise(V_FALSE, "vector->list: not a vector");
    Vector *v = as_vec(av[0]);
    uint32_t s, e;
    validate_index_range(ac, av, 1, v->len, "vector->list", &s, &e);
    val_t r = V_NIL;
    for (uint32_t i = e; i > s; i--) r = scm_cons(v->data[i - 1], r);
    return r;
}
/* vector->string (R7RS 6.7): every element in [start,end) must be a
 * character -- checked explicitly and raised on, rather than the lax
 * "just call vunchr on whatever's there" pattern list->string (above)
 * uses, since this is new code with no existing lax behavior to stay
 * compatible with. */
static val_t prim_vector_to_string(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_vector(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "vector->string: not a vector");
    Vector *v = as_vec(av[0]);
    uint32_t s, e;
    validate_index_range(ac, av, 1, v->len, "vector->string", &s, &e);
    val_t port = port_open_output_string();
    for (uint32_t i = s; i < e; i++) {
        if (!vis_char(v->data[i]))
            scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "vector->string: element is not a character");
        port_write_char(port, (int)vunchr(v->data[i]));
    }
    return port_get_output_string(port);
}
static val_t prim_list_to_vector(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    int n=scm_list_length(av[0]);
    /* -1 (not a proper list) used to become a vector of length 2^32-1: an
     * allocation of tens of gigabytes that the call then appeared to hang on. */
    if (n < 0) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "list->vector: not a proper list");
    Vector *v=CURRY_NEW_FLEX(Vector,(uint32_t)n);
    v->hdr.type=T_VECTOR; v->hdr.flags=0; v->len=(uint32_t)n;
    val_t lst=av[0]; for(int i=0;i<n;i++){gc_wb_slot(&v->data[i], list_next_car(lst, "list->vector"));lst=vcdr(lst);}
    return vptr(v);
}
static val_t prim_vector_fill(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_vector(av[0])) scm_raise(V_FALSE, "vector-fill!: not a vector");
    Vector *v=as_vec(av[0]); val_t fill=av[1];
    uint32_t s, e;
    validate_index_range(ac, av, 2, v->len, "vector-fill!", &s, &e);
    for(uint32_t i=s;i<e;i++) gc_wb_slot(&v->data[i], fill);
    return V_VOID;
}
static val_t prim_vector_copy(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_vector(av[0])) scm_raise(V_FALSE, "vector-copy: not a vector");
    Vector *v=as_vec(av[0]);
    uint32_t s, e;
    validate_index_range(ac, av, 1, v->len, "vector-copy", &s, &e);
    uint32_t n=e-s; Vector *r=CURRY_NEW_FLEX(Vector,n);
    r->hdr.type=T_VECTOR; r->hdr.flags=0; r->len=n;
    memcpy(r->data, v->data+s, n*sizeof(val_t));
    return vptr(r);
}
static val_t prim_vector_copy_bang(int ac, val_t *av, void *ud) {
    /* (vector-copy! to at from [start [end]]) */
    (void)ud;
    if (!vis_vector(av[0])) scm_raise(V_FALSE, "vector-copy!: to must be a vector");
    if (!vis_fixnum(av[1])) scm_raise(V_FALSE, "vector-copy!: at must be exact integer");
    if (!vis_vector(av[2])) scm_raise(V_FALSE, "vector-copy!: from must be a vector");
    Vector *to   = as_vec(av[0]);
    Vector *from = as_vec(av[2]);
    uint32_t s, e;
    validate_index_range(ac, av, 3, from->len, "vector-copy!", &s, &e);
    uint32_t n = e - s;
    /* `at` compared as intptr_t against to->len/n (both widened, no
     * uint32_t narrowing beforehand) so an oversized fixnum can't wrap
     * past the check the way a plain (uint32_t) cast would. */
    intptr_t iat = vunfix(av[1]);
    if (iat < 0 || iat > (intptr_t)to->len || iat + (intptr_t)n > (intptr_t)to->len)
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "vector-copy!: at/length out of range");
    uint32_t at = (uint32_t)iat;
    gc_wb_memmove(to->data + at, from->data + s, n * sizeof(val_t));
    return V_VOID;
}
static val_t prim_vector_map(int ac, val_t *av, void *ud) {
    (void)ud;
    val_t proc = av[0];
    int nvecs = ac - 1;
    Vector **vecs = (Vector **)alloca((size_t)nvecs * sizeof(Vector *));
    for (int i = 0; i < nvecs; i++) {
        if (!vis_vector(av[i+1])) scm_raise(V_FALSE, "vector-map: not a vector");
        vecs[i] = as_vec(av[i+1]);
    }
    /* the shortest vector: the first one's length read past the end of a
     * shorter one */
    uint32_t len = vecs[0]->len;
    for (int i = 1; i < nvecs; i++) if (vecs[i]->len < len) len = vecs[i]->len;
    Vector *r = CURRY_NEW_FLEX(Vector, len);
    r->hdr.type=T_VECTOR; r->hdr.flags=0; r->len=len;
    for (uint32_t i = 0; i < len; i++) {
        val_t args = V_NIL;
        for (int j = nvecs - 1; j >= 0; j--)
            args = scm_cons(vecs[j]->data[i], args);
        gc_wb_slot(&r->data[i], apply(proc, args));
    }
    return vptr(r);
}
static val_t prim_vector_for_each(int ac, val_t *av, void *ud) {
    (void)ud;
    val_t proc = av[0];
    int nvecs = ac - 1;
    Vector **vecs = (Vector **)alloca((size_t)nvecs * sizeof(Vector *));
    for (int i = 0; i < nvecs; i++) {
        if (!vis_vector(av[i+1])) scm_raise(V_FALSE, "vector-for-each: not a vector");
        vecs[i] = as_vec(av[i+1]);
    }
    /* the shortest vector: the first one's length read past the end of a
     * shorter one */
    uint32_t len = vecs[0]->len;
    for (int i = 1; i < nvecs; i++) if (vecs[i]->len < len) len = vecs[i]->len;
    for (uint32_t i = 0; i < len; i++) {
        val_t args = V_NIL;
        for (int j = nvecs - 1; j >= 0; j--)
            args = scm_cons(vecs[j]->data[i], args);
        apply(proc, args);
    }
    return V_VOID;
}

/* ---- Bytevectors ---- */
/* A byte argument: an exact integer in 0..255. Anything else used to be cut
 * to its low 8 bits, so (bytevector 300) held 44 and -1 held 255 (#752). */
static uint8_t byte_arg(val_t v, const char *who) {
    if (!vis_fixnum(v)) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: not an exact integer", who);
    intptr_t b = vunfix(v);
    if (b < 0 || b > 255) scm_raise_code(EC_INDEX_OUT_OF_RANGE, "%s: %ld is not a byte (0-255)", who, (long)b);
    return (uint8_t)b;
}
static val_t prim_make_bytes(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_fixnum(av[0])) scm_raise(V_FALSE, "make-bytevector: not an exact integer");
    intptr_t k = vunfix(av[0]);
    /* Same guard as make-string: negative wraps to a huge (uint32_t) size
     * (multi-GB allocation attempt) and beyond UINT32_MAX wraps down to a
     * small in-range value, both silently, without this check. */
    if (k < 0 || k > (intptr_t)UINT32_MAX)
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "make-bytevector: invalid size");
    uint32_t n=(uint32_t)k; uint8_t fill=ac>1?byte_arg(av[1], "make-bytevector"):0;
    Bytevector *b=CURRY_NEW_FLEX_ATOM(Bytevector,n);
    b->hdr.type=T_BYTEVECTOR; b->hdr.flags=0; b->len=n;
    memset(b->data,fill,n);
    return vptr(b);
}
static val_t prim_bytes_length(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_bytes(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "bytevector-length: not a bytevector");
    return vfix(as_bytes(av[0])->len);
}
static val_t prim_bytes_u8_ref(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_bytes(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "bytevector-u8-ref: not a bytevector");
    if (!vis_fixnum(av[1])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "bytevector-u8-ref: not an exact integer");
    Bytevector *b = as_bytes(av[0]);
    intptr_t i = vunfix(av[1]);
    if (i < 0 || (uintptr_t)i >= b->len)
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "bytevector-u8-ref: index %ld out of bounds (length %u)", (long)i, b->len);
    return vfix(b->data[i]);
}
static val_t prim_bytes_u8_set(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_bytes(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "bytevector-u8-set!: not a bytevector");
    if (!vis_fixnum(av[1])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "bytevector-u8-set!: not an exact integer");
    if (!vis_fixnum(av[2])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "bytevector-u8-set!: value must be exact integer");
    Bytevector *b = as_bytes(av[0]);
    intptr_t i = vunfix(av[1]);
    if (i < 0 || (uintptr_t)i >= b->len)
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "bytevector-u8-set!: index %ld out of bounds (length %u)", (long)i, b->len);
    b->data[i] = byte_arg(av[2], "bytevector-u8-set!");
    return V_VOID;
}

/* ---- I/O ---- */
/* write/display must not loop forever on circular structure (R7RS 6.13.3);
 * write-simple may. Route through the cycle-safe write-shared machinery,
 * which curry already implements correctly. */
static val_t prim_display(int ac, val_t *av, void *ud) {(void)ud; scm_display_shared(av[0],ac>1?av[1]:port_current_out()); return V_VOID;}
static val_t prim_write(int ac, val_t *av, void *ud) {(void)ud; scm_write_shared(av[0],ac>1?av[1]:port_current_out()); return V_VOID;}
static val_t prim_newline(int ac, val_t *av, void *ud) {(void)ud; scm_newline(ac>0?av[0]:port_current_out()); return V_VOID;}
static val_t prim_write_char(int ac, val_t *av, void *ud) {(void)ud; port_write_char(ac>1?av[1]:port_current_out(),(int)char_arg(av[0], "write-char")); return V_VOID;}
static val_t prim_read(int ac, val_t *av, void *ud) {(void)ud; return scm_read(ac>0?av[0]:port_current_in());}
static val_t prim_read_char(int ac, val_t *av, void *ud) {(void)ud; int c=port_read_char(ac>0?av[0]:port_current_in()); return c<0?V_EOF:vchr((uint32_t)c);}
static val_t prim_peek_char(int ac, val_t *av, void *ud) {(void)ud; int c=port_peek_char(ac>0?av[0]:port_current_in()); return c<0?V_EOF:vchr((uint32_t)c);}
static val_t prim_read_line(int ac, val_t *av, void *ud) {(void)ud; return port_read_line(ac>0?av[0]:port_current_in());}
static val_t prim_open_input_string(int ac, val_t *av, void *ud) {(void)ac;(void)ud; if (!vis_string(av[0])) scm_raise(V_FALSE, "open-input-string: not a string"); { uint32_t n; const char *d = str_view(as_str(av[0]), &n); return port_open_input_string(d, n); } }
static val_t prim_open_output_string(int ac, val_t *av, void *ud) {(void)ac;(void)av;(void)ud; return port_open_output_string();}
static val_t prim_get_output_string(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return port_get_output_string(av[0]);}
static val_t prim_open_input_bytevector(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_bytes(av[0])) scm_raise(V_FALSE, "open-input-bytevector: not a bytevector");
    Bytevector *bv = as_bytes(av[0]);
    return port_open_input_bytevector(bv->data, bv->len);
}
static val_t prim_open_output_bytevector(int ac, val_t *av, void *ud) {(void)ac;(void)av;(void)ud; return port_open_output_bytevector();}
static val_t prim_get_output_bytevector(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return port_get_output_bytevector(av[0]);}
static val_t prim_write_shared(int ac, val_t *av, void *ud) {(void)ud; scm_write_shared(av[0], ac>1?av[1]:port_current_out()); return V_VOID;}
static val_t prim_open_input_file(int ac, val_t *av, void *ud) {(void)ac;(void)ud;
    if (!vis_string(av[0])) scm_raise(V_FALSE, "open-input-file: not a string");
    val_t p = port_open_file(str_data(as_str(av[0])), PORT_INPUT);
    if (p == V_FALSE) scm_raise(S_FILE_ERROR, "open-input-file: cannot open '%s'", str_data(as_str(av[0])));
    return p;
}
static val_t prim_open_output_file(int ac, val_t *av, void *ud) {(void)ac;(void)ud;
    if (!vis_string(av[0])) scm_raise(V_FALSE, "open-output-file: not a string");
    val_t p = port_open_file(str_data(as_str(av[0])), PORT_OUTPUT);
    if (p == V_FALSE) scm_raise(S_FILE_ERROR, "open-output-file: cannot create '%s'", str_data(as_str(av[0])));
    return p;
}
/* #573: R7RS (scheme file). Same as the textual openers, with PORT_BINARY
 * set, so binary-port? answers #t and the file is opened in binary mode. */
static val_t prim_open_binary_input_file(int ac, val_t *av, void *ud) {(void)ac;(void)ud;
    if (!vis_string(av[0])) scm_raise(V_FALSE, "open-binary-input-file: not a string");
    val_t p = port_open_file(str_data(as_str(av[0])), PORT_INPUT | PORT_BINARY);
    if (p == V_FALSE) scm_raise(S_FILE_ERROR, "open-binary-input-file: cannot open '%s'", str_data(as_str(av[0])));
    return p;
}
static val_t prim_open_binary_output_file(int ac, val_t *av, void *ud) {(void)ac;(void)ud;
    if (!vis_string(av[0])) scm_raise(V_FALSE, "open-binary-output-file: not a string");
    val_t p = port_open_file(str_data(as_str(av[0])), PORT_OUTPUT | PORT_BINARY);
    if (p == V_FALSE) scm_raise(S_FILE_ERROR, "open-binary-output-file: cannot create '%s'", str_data(as_str(av[0])));
    return p;
}
/* ---- R7RS gap-fill ---- */

/* Arithmetic */
static val_t prim_square(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return num_mul(av[0], av[0]);}
static val_t prim_exact_integer_p(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return vbool(vis_fixnum(av[0]) || vis_bignum(av[0]));}

static val_t prim_truncate_div(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    val_t q = num_quotient(av[0], av[1]);
    val_t r = num_remainder(av[0], av[1]);
    Values *mv = (Values *)gc_alloc(sizeof(Values) + 2*sizeof(val_t));
    mv->hdr.type = T_VALUES; mv->hdr.flags = 0; mv->count = 2;
    mv->vals[0] = q; mv->vals[1] = r;
    return vptr(mv);
}

/* R7RS 6.2.6 (rationalize x y): the simplest rational number within y of x.
 * "Simplest" is the one with the smallest denominator, and among those the
 * smallest absolute numerator. Works on exact values with the continued
 * fraction expansion; the expansion is collected in an array and folded back
 * afterwards, so the recursion depth does not grow with the size of the
 * numbers. An inexact argument makes the result inexact. */
static bool is_real_number(val_t v) {
    return vis_fixnum(v) || vis_bignum(v) || vis_rational(v) ||
           vis_flonum(v) || vis_mpfr(v);
}

/* Simplest rational in [lo, hi]; 0 < lo <= hi, both exact. */
static val_t simplest_rational_positive(val_t lo, val_t hi) {
    size_t cap = 16, n = 0;
    val_t *terms = (val_t *)gc_alloc_scratch(cap * sizeof(val_t));
    for (;;) {
        val_t fl = num_floor(lo);
        val_t term;
        bool done = true;
        if (num_eq(fl, lo)) {
            term = fl;                                  /* lo is an integer */
        } else if (num_lt(fl, num_floor(hi))) {
            term = num_add(fl, vfix(1));                /* an integer lies in (lo, hi] */
        } else {
            term = fl;                                  /* both in (fl, fl+1): recurse on reciprocals */
            done = false;
        }
        if (n == cap) {
            val_t *bigger = (val_t *)gc_alloc_scratch(cap * 2 * sizeof(val_t));
            memcpy(bigger, terms, n * sizeof(val_t));
            terms = bigger; cap *= 2;
        }
        terms[n++] = term;
        if (done) break;
        val_t new_lo = num_div(vfix(1), num_sub(hi, fl));
        val_t new_hi = num_div(vfix(1), num_sub(lo, fl));
        lo = new_lo; hi = new_hi;
    }
    val_t r = terms[n - 1];
    for (size_t i = n - 1; i-- > 0; )
        r = num_add(terms[i], num_div(vfix(1), r));
    return r;
}

static val_t prim_rationalize(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    val_t x = av[0], y = av[1];
    if (!is_real_number(x)) scm_raise(V_FALSE, "rationalize: first argument is not a real number");
    if (!is_real_number(y)) scm_raise(V_FALSE, "rationalize: second argument is not a real number");
    bool inexact = vis_inexact(x) || vis_inexact(y);

    /* Non-finite arguments (R7RS examples): (rationalize +inf.0 3) is +inf.0,
     * (rationalize 3 +inf.0) is 0.0, (rationalize +inf.0 +inf.0) is +nan.0. */
    if (num_is_nan(x) || num_is_nan(y)) return num_make_float(NAN);
    if (num_is_infinite(y)) {
        if (num_is_infinite(x)) return num_make_float(NAN);
        return num_make_float(0.0);
    }
    if (num_is_infinite(x)) return x;

    val_t ex = num_exact(x);
    val_t ey = num_abs(num_exact(y));
    /* Zero tolerance: the answer is x. Returning early also avoids running
     * the full continued-fraction expansion of a very large x. */
    if (num_is_zero(ey)) return inexact ? num_inexact(ex) : ex;
    val_t lo = num_sub(ex, ey);
    val_t hi = num_add(ex, ey);
    val_t r;
    if (!num_is_positive(lo) && !num_is_negative(hi))
        r = vfix(0);                                    /* the interval contains 0 */
    else if (num_is_positive(lo))
        r = simplest_rational_positive(lo, hi);
    else
        r = num_neg(simplest_rational_positive(num_neg(hi), num_neg(lo)));
    return inexact ? num_inexact(r) : r;
}

static val_t prim_exact_integer_sqrt(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    val_t n = av[0];
    if (vis_fixnum(n)) {
        intptr_t k = vunfix(n);
        if (k < 0) scm_raise(V_FALSE, "exact-integer-sqrt: negative argument");
        intptr_t s = (intptr_t)sqrt((double)k);
        while (s > 0 && s * s > k) s--;
        while ((s+1)*(s+1) <= k) s++;
        intptr_t r = k - s * s;
        Values *mv = (Values *)gc_alloc(sizeof(Values) + 2*sizeof(val_t));
        mv->hdr.type = T_VALUES; mv->hdr.flags = 0; mv->count = 2;
        mv->vals[0] = vfix(s); mv->vals[1] = vfix(r);
        return vptr(mv);
    }
    if (vis_bignum(n)) {
        if (mpz_sgn(as_big(n)->z) < 0)
            scm_raise(V_FALSE, "exact-integer-sqrt: negative argument");
        mpz_t s, r;
        mpz_init(s); mpz_init(r);
        mpz_sqrtrem(s, r, as_big(n)->z);
        val_t vs = make_big_from_mpz(s);
        val_t vr = make_big_from_mpz(r);
        mpz_clear(s); mpz_clear(r);
        Values *mv = (Values *)gc_alloc(sizeof(Values) + 2*sizeof(val_t));
        mv->hdr.type = T_VALUES; mv->hdr.flags = 0; mv->count = 2;
        mv->vals[0] = vs; mv->vals[1] = vr;
        return vptr(mv);
    }
    scm_raise(V_FALSE, "exact-integer-sqrt: requires non-negative exact integer");
}

/* Characters — missing comparators */
static val_t prim_char_le(int ac, val_t *av, void *ud) {(void)ud; chars_check(ac, av, "char<=?"); for(int i=1;i<ac;i++) if(vunchr(av[i-1])>vunchr(av[i])) return V_FALSE; return V_TRUE;}
static val_t prim_char_gt(int ac, val_t *av, void *ud) {(void)ud; chars_check(ac, av, "char>?"); for(int i=1;i<ac;i++) if(vunchr(av[i-1])<=vunchr(av[i])) return V_FALSE; return V_TRUE;}
static val_t prim_char_ge(int ac, val_t *av, void *ud) {(void)ud; chars_check(ac, av, "char>=?"); for(int i=1;i<ac;i++) if(vunchr(av[i-1])<vunchr(av[i])) return V_FALSE; return V_TRUE;}

/* Case-insensitive char comparisons (scheme char library) */
static val_t prim_char_ci_eq(int ac, val_t *av, void *ud) {(void)ud; chars_check(ac, av, "char-ci=?"); for(int i=1;i<ac;i++) if(unicode_fold_case((uint32_t)vunchr(av[i-1]))!=unicode_fold_case((uint32_t)vunchr(av[i]))) return V_FALSE; return V_TRUE;}
static val_t prim_char_ci_lt(int ac, val_t *av, void *ud) {(void)ud; chars_check(ac, av, "char-ci<?"); for(int i=1;i<ac;i++) if(unicode_fold_case((uint32_t)vunchr(av[i-1]))>=unicode_fold_case((uint32_t)vunchr(av[i]))) return V_FALSE; return V_TRUE;}
static val_t prim_char_ci_le(int ac, val_t *av, void *ud) {(void)ud; chars_check(ac, av, "char-ci<=?"); for(int i=1;i<ac;i++) if(unicode_fold_case((uint32_t)vunchr(av[i-1]))>unicode_fold_case((uint32_t)vunchr(av[i]))) return V_FALSE; return V_TRUE;}
static val_t prim_char_ci_gt(int ac, val_t *av, void *ud) {(void)ud; chars_check(ac, av, "char-ci>?"); for(int i=1;i<ac;i++) if(unicode_fold_case((uint32_t)vunchr(av[i-1]))<=unicode_fold_case((uint32_t)vunchr(av[i]))) return V_FALSE; return V_TRUE;}
static val_t prim_char_ci_ge(int ac, val_t *av, void *ud) {(void)ud; chars_check(ac, av, "char-ci>=?"); for(int i=1;i<ac;i++) if(unicode_fold_case((uint32_t)vunchr(av[i-1]))<unicode_fold_case((uint32_t)vunchr(av[i]))) return V_FALSE; return V_TRUE;}

static val_t prim_digit_value(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    uint32_t c = char_arg(av[0], "digit-value");
    return (c >= '0' && c <= '9') ? vfix((intptr_t)(c - '0')) : V_FALSE;
}

/* Strings — missing comparators */
static val_t prim_string_le(int ac, val_t *av, void *ud) {(void)ud; check_all_strings(ac, av, "string<=?"); for(int i=1;i<ac;i++) if(strcmp(str_data(as_str(av[i-1])),str_data(as_str(av[i])))>0) return V_FALSE; return V_TRUE;}
static val_t prim_string_gt(int ac, val_t *av, void *ud) {(void)ud; check_all_strings(ac, av, "string>?"); for(int i=1;i<ac;i++) if(strcmp(str_data(as_str(av[i-1])),str_data(as_str(av[i])))<=0) return V_FALSE; return V_TRUE;}
static val_t prim_string_ge(int ac, val_t *av, void *ud) {(void)ud; check_all_strings(ac, av, "string>=?"); for(int i=1;i<ac;i++) if(strcmp(str_data(as_str(av[i-1])),str_data(as_str(av[i])))<0) return V_FALSE; return V_TRUE;}

/* Case-insensitive string comparisons (scheme char library) */
static int str_ci_cmp(val_t x, val_t y) {
    /* compare the full foldcase of each, as R7RS 6.7 defines string-ci=? */
    val_t fa = string_case_map(x, 2), fb = string_case_map(y, 2);
    String *sa = as_str(fa), *sb = as_str(fb);
    uint32_t ua, ub; const char *pa = str_view(sa, &ua), *pb = str_view(sb, &ub);
    size_t la = ua, lb = ub;
    int c = memcmp(pa, pb, la < lb ? la : lb);
    return c ? c : (la > lb) - (la < lb);
}
static val_t prim_string_ci_eq(int ac, val_t *av, void *ud) {(void)ud; check_all_strings(ac, av, "string-ci=?"); for(int i=1;i<ac;i++) if(str_ci_cmp(av[i-1],av[i])!=0) return V_FALSE; return V_TRUE;}
static val_t prim_string_ci_lt(int ac, val_t *av, void *ud) {(void)ud; check_all_strings(ac, av, "string-ci<?"); for(int i=1;i<ac;i++) if(str_ci_cmp(av[i-1],av[i])>=0) return V_FALSE; return V_TRUE;}
static val_t prim_string_ci_le(int ac, val_t *av, void *ud) {(void)ud; check_all_strings(ac, av, "string-ci<=?"); for(int i=1;i<ac;i++) if(str_ci_cmp(av[i-1],av[i])>0) return V_FALSE; return V_TRUE;}
static val_t prim_string_ci_gt(int ac, val_t *av, void *ud) {(void)ud; check_all_strings(ac, av, "string-ci>?"); for(int i=1;i<ac;i++) if(str_ci_cmp(av[i-1],av[i])<=0) return V_FALSE; return V_TRUE;}
static val_t prim_string_ci_ge(int ac, val_t *av, void *ud) {(void)ud; check_all_strings(ac, av, "string-ci>=?"); for(int i=1;i<ac;i++) if(str_ci_cmp(av[i-1],av[i])<0) return V_FALSE; return V_TRUE;}

static val_t prim_string_upcase(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_string(av[0])) scm_raise(V_FALSE, "string-upcase: not a string");
    return string_case_map(av[0], 0);
}
static val_t prim_string_downcase(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_string(av[0])) scm_raise(V_FALSE, "string-downcase: not a string");
    return string_case_map(av[0], 1);
}

/* (string-set! str k char) — in-place when same UTF-8 byte width; reallocates ext otherwise */
static val_t prim_string_set_bang(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_string(av[0])) scm_raise(V_FALSE, "string-set!: not a string");
    if (!vis_fixnum(av[1])) scm_raise(V_FALSE, "string-set!: index must be exact integer");
    if (!vis_char(av[2]))   scm_raise(V_FALSE, "string-set!: not a character");
    String *s = as_str(av[0]);
    uint32_t slen;
    char *sd = str_view(s, &slen);
    intptr_t idx = vunfix(av[1]);
    /* Checked against 0 and the real character count explicitly, not just
     * cast to unsigned and handed to str_char_offset: a negative index
     * cast to uint32_t wraps to a huge offset, and an out-of-range index
     * (negative-wrapped or simply too large) both clamp through
     * str_char_offset to the end of the buffer instead of raising,
     * silently corrupting the string (splicing the new character in at
     * the wrong place) rather than erroring. */
    uint32_t nchars = str_nchars(s);
    if (idx < 0 || (uintptr_t)idx >= nchars)
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "string-set!: index out of range");
    uint32_t k = (uint32_t)idx;
    uint32_t bstart = str_char_offset(s, sd, slen, k);
    uint32_t bend   = str_char_offset(s, sd, slen, k + 1);
    if (bend < bstart) bend = bstart;
    uint32_t old_blen = bend - bstart;
    uint32_t u = char_arg(av[2], "string-set!"); char enc[4]; int elen;
    if      (u < 0x80)    { enc[0]=(char)u; elen=1; }
    else if (u < 0x800)   { enc[0]=(char)(0xC0|(u>>6)); enc[1]=(char)(0x80|(u&0x3F)); elen=2; }
    else if (u < 0x10000) { enc[0]=(char)(0xE0|(u>>12)); enc[1]=(char)(0x80|((u>>6)&0x3F)); enc[2]=(char)(0x80|(u&0x3F)); elen=3; }
    else                  { enc[0]=(char)(0xF0|(u>>18)); enc[1]=(char)(0x80|((u>>12)&0x3F)); enc[2]=(char)(0x80|((u>>6)&0x3F)); enc[3]=(char)(0x80|(u&0x3F)); elen=4; }
    if ((uint32_t)elen == old_blen) {
        /* Same width: mutate in-place (works on both inline data[] and ext buffer). */
        memcpy(sd + bstart, enc, (size_t)elen);
        str_note_replaced(s, sd, slen, k, bstart);
    } else {
        /* Different width: allocate a new buffer, copy surrounding bytes, redirect. */
        if ((uint64_t)slen - old_blen + (uint32_t)elen > UINT32_MAX - 1)
            scm_raise_code(EC_INDEX_OUT_OF_RANGE, "string-set!: result too long");
        uint32_t new_len = slen - old_blen + (uint32_t)elen;
        StrExt *ne = strext_new(new_len);
        memcpy(ne->data, sd, bstart);
        memcpy(ne->data + bstart, enc, (size_t)elen);
        memcpy(ne->data + bstart + elen, sd + bend, slen - bend);
        str_publish(s, ne);
        str_note_replaced(s, ne->data, new_len, k, bstart);
    }
    s->hash = 0;
    return V_VOID;
}

/* (string-copy! to at from [start [end]]) */
static val_t prim_string_copy_bang(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_string(av[0])) scm_raise(V_FALSE, "string-copy!: to not a string");
    if (!vis_fixnum(av[1])) scm_raise(V_FALSE, "string-copy!: at not exact integer");
    if (!vis_string(av[2])) scm_raise(V_FALSE, "string-copy!: from not a string");
    String *to    = as_str(av[0]);
    String *from  = as_str(av[2]);
    uint32_t tolen, from_n;
    char       *tod   = str_view(to, &tolen);
    const char *fromd = str_view(from, &from_n);
    uint32_t sb, eb;
    string_range_to_bytes(from, fromd, from_n, ac, av, 3, "string-copy!", &sb, &eb);

    /* Count characters in the source slice to find the matching dest range. */
    uint32_t char_count = 0;
    for (uint32_t b = sb; b < eb; b++)
        if (((unsigned char)fromd[b] & 0xC0) != 0x80) char_count++;

    /* `at` (av[1]) validated as an intptr_t directly against to_chars,
     * never cast to uint32_t before that check: a negative index cast
     * straight to uint32_t used to wrap to a huge value that could slip
     * past an at_char+char_count>to_chars guard computed entirely in
     * uint32_t (e.g. wrapping back around to something small on overflow),
     * corrupting the destination instead of raising — and a huge but
     * positive fixnum index could similarly truncate to something small
     * on a plain (uint32_t) cast. Comparing the signed, uncast intptr_t
     * against to_chars (an actual character count, always small) avoids
     * both. */
    uint32_t to_chars = str_nchars(to);
    intptr_t iat = vunfix(av[1]);
    /* Compared as intptr_t throughout, never narrowed to uint32_t before
     * the check: to_chars/char_count are uint32_t and always fit in
     * intptr_t (pointer-width, at least 64-bit here), but an oversized
     * fixnum index cast to uint32_t first could itself wrap to a small,
     * seemingly-valid value before ever reaching this comparison. */
    if (iat < 0 || iat > (intptr_t)to_chars || iat + (intptr_t)char_count > (intptr_t)to_chars)
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "string-copy!: at/length out of range");
    uint32_t at_char = (uint32_t)iat;

    uint32_t at_b     = str_char_offset(to, tod, tolen, at_char);
    uint32_t at_end_b = str_char_offset(to, tod, tolen, at_char + char_count);
    if (at_end_b < at_b) at_end_b = at_b;

    uint32_t src_bytes = eb - sb;
    uint32_t dst_bytes = at_end_b - at_b;
    if (src_bytes == dst_bytes) {
        memmove(tod + at_b, fromd + sb, src_bytes);
        str_note_replaced(to, tod, tolen, at_char, at_b);
    } else {
        if ((uint64_t)tolen - dst_bytes + src_bytes > UINT32_MAX - 1)
            scm_raise_code(EC_INDEX_OUT_OF_RANGE, "string-copy!: result too long");
        uint32_t new_len = tolen - dst_bytes + src_bytes;
        StrExt *ne = strext_new(new_len);
        memcpy(ne->data, tod, at_b);
        memcpy(ne->data + at_b, fromd + sb, src_bytes);
        memcpy(ne->data + at_b + src_bytes, tod + at_end_b, tolen - at_end_b);
        str_publish(to, ne);
        str_note_replaced(to, ne->data, new_len, at_char, at_b);
    }
    to->hash = 0;
    return V_VOID;
}

/* Bytevectors — missing constructors/operations */
static val_t prim_bytevector(int ac, val_t *av, void *ud) {
    (void)ud;
    Bytevector *b = CURRY_NEW_FLEX_ATOM(Bytevector, (uint32_t)ac);
    b->hdr.type = T_BYTEVECTOR; b->hdr.flags = 0; b->len = (uint32_t)ac;
    for (int i = 0; i < ac; i++) {
        b->data[i] = byte_arg(av[i], "bytevector");
    }
    return vptr(b);
}
static val_t prim_bytes_copy(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_bytes(av[0])) scm_raise(V_FALSE, "bytevector-copy: not a bytevector");
    Bytevector *b = as_bytes(av[0]);
    uint32_t s, e;
    validate_index_range(ac, av, 1, b->len, "bytevector-copy", &s, &e);
    uint32_t n = e - s;
    Bytevector *r = CURRY_NEW_FLEX_ATOM(Bytevector, n);
    r->hdr.type = T_BYTEVECTOR; r->hdr.flags = 0; r->len = n;
    memcpy(r->data, b->data + s, n);
    return vptr(r);
}
static val_t prim_bytes_copy_bang(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_bytes(av[0])) scm_raise(V_FALSE, "bytevector-copy!: to not a bytevector");
    if (!vis_fixnum(av[1])) scm_raise(V_FALSE, "bytevector-copy!: at not exact integer");
    if (!vis_bytes(av[2])) scm_raise(V_FALSE, "bytevector-copy!: from not a bytevector");
    Bytevector *to   = as_bytes(av[0]);
    Bytevector *from = as_bytes(av[2]);
    uint32_t    s, e;
    validate_index_range(ac, av, 3, from->len, "bytevector-copy!", &s, &e);
    uint32_t n = e - s;
    intptr_t iat = vunfix(av[1]);
    if (iat < 0 || iat > (intptr_t)to->len || iat + (intptr_t)n > (intptr_t)to->len)
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "bytevector-copy!: at/length out of range");
    uint32_t at = (uint32_t)iat;
    memmove(to->data + at, from->data + s, n);
    return V_VOID;
}
static val_t prim_bytes_append(int ac, val_t *av, void *ud) {
    (void)ud;
    uint64_t total = 0;   /* 64 bits: the sum of the lengths can pass 2^32 (#744) */
    for (int i = 0; i < ac; i++) {
        if (!vis_bytes(av[i])) scm_raise(V_FALSE, "bytevector-append: not a bytevector");
        total += as_bytes(av[i])->len;
    }
    if (total > UINT32_MAX)
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "bytevector-append: result too long");
    Bytevector *r = CURRY_NEW_FLEX_ATOM(Bytevector, (uint32_t)total);
    r->hdr.type = T_BYTEVECTOR; r->hdr.flags = 0; r->len = (uint32_t)total;
    uint32_t pos = 0;
    for (int i = 0; i < ac; i++) {
        Bytevector *b = as_bytes(av[i]);
        memcpy(r->data + pos, b->data, b->len);
        pos += b->len;
    }
    return vptr(r);
}

/* Vectors */
static val_t prim_vector_append(int ac, val_t *av, void *ud) {
    (void)ud;
    uint64_t total = 0;   /* 64 bits: the sum of the lengths can pass 2^32 (#744) */
    for (int i = 0; i < ac; i++) {
        if (!vis_vector(av[i])) scm_raise(V_FALSE, "vector-append: not a vector");
        total += as_vec(av[i])->len;
    }
    if (total > UINT32_MAX)
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "vector-append: result too long");
    Vector *r = CURRY_NEW_FLEX(Vector, (uint32_t)total);
    r->hdr.type = T_VECTOR; r->hdr.flags = 0; r->len = (uint32_t)total;
    uint32_t pos = 0;
    for (int i = 0; i < ac; i++) {
        Vector *v = as_vec(av[i]);
        memcpy(r->data + pos, v->data, v->len * sizeof(val_t));
        pos += v->len;
    }
    return vptr(r);
}

/* Error predicates */
static val_t prim_read_error_p(int ac, val_t *av, void *ud)  {(void)ac;(void)ud; return vbool(vis_error(av[0]) && as_err(av[0])->kind == S_READ_ERROR);}
static val_t prim_file_error_p(int ac, val_t *av, void *ud)  {(void)ac;(void)ud; return vbool(vis_error(av[0]) && as_err(av[0])->kind == S_FILE_ERROR);}

/* I/O — binary byte operations */
static val_t prim_flush_output_port(int ac, val_t *av, void *ud) {
    (void)ud;
    val_t port = ac > 0 ? av[0] : port_current_out();
    if (!vis_port(port)) scm_raise(V_FALSE, "flush-output-port: not a port");
    Port *p = as_port(port);
    /* A string port has nothing to flush, and its union holds a buffer, not a FILE* (#745). */
    if (!(p->flags & (PORT_STRING | PORT_CLOSED)) && p->u.fp) fflush(p->u.fp);
    return V_VOID;
}
static val_t prim_char_ready_p(int ac, val_t *av, void *ud) {(void)ud; return vbool(port_char_ready(ac>0?av[0]:port_current_in()));}
static val_t prim_u8_ready_p(int ac, val_t *av, void *ud)   {(void)ud; return vbool(port_char_ready(ac>0?av[0]:port_current_in()));}
static val_t prim_read_u8(int ac, val_t *av, void *ud)  {(void)ud; int b=port_read_byte(ac>0?av[0]:port_current_in()); return b<0?V_EOF:vfix((intptr_t)b);}
static val_t prim_peek_u8(int ac, val_t *av, void *ud)  {(void)ud; int b=port_peek_byte(ac>0?av[0]:port_current_in()); return b<0?V_EOF:vfix((intptr_t)b);}
static val_t prim_write_u8(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_fixnum(av[0])) scm_raise(V_FALSE, "write-u8: not an exact integer");
    port_write_byte(ac>1?av[1]:port_current_out(), byte_arg(av[0], "write-u8"));
    return V_VOID;
}
static val_t prim_read_string(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_fixnum(av[0])) scm_raise(V_FALSE, "read-string: k must be exact integer");
    intptr_t k = vunfix(av[0]);
    val_t port = ac > 1 ? av[1] : port_current_in();
    val_t out = port_open_output_string();
    intptr_t count = 0; int cp;
    while (count < k && (cp = port_read_char(port)) >= 0) { port_write_char(out, cp); count++; }
    return count == 0 ? V_EOF : port_get_output_string(out);
}
static val_t prim_read_bytevector(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_fixnum(av[0])) scm_raise(V_FALSE, "read-bytevector: k must be exact integer");
    intptr_t ik = vunfix(av[0]);
    /* Same guard as make-bytevector: a negative or oversized k cast
     * straight to (uint32_t) would otherwise attempt a multi-GB
     * allocation or wrap to a small in-range size, both silently. Capped
     * at INT_MAX (not UINT32_MAX) since k is used as a plain `int` below. */
    if (ik < 0 || ik > (intptr_t)INT_MAX)
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "read-bytevector: invalid size");
    int k = (int)ik;
    val_t port = ac > 1 ? av[1] : port_current_in();
    Bytevector *bv = CURRY_NEW_FLEX_ATOM(Bytevector, (uint32_t)k);
    bv->hdr.type = T_BYTEVECTOR; bv->hdr.flags = 0; bv->len = 0;
    int b;
    while (bv->len < (uint32_t)k && (b = port_read_byte(port)) >= 0) bv->data[bv->len++] = (uint8_t)b;
    return bv->len == 0 ? V_EOF : vptr(bv);
}
static val_t prim_read_bytevector_bang(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_bytes(av[0])) scm_raise(V_FALSE, "read-bytevector!: not a bytevector");
    Bytevector *bv = as_bytes(av[0]);
    val_t port = ac > 1 ? av[1] : port_current_in();
    uint32_t s, e;
    validate_index_range(ac, av, 2, bv->len, "read-bytevector!", &s, &e);
    int count = 0, b;
    for (uint32_t i = s; i < e && (b = port_read_byte(port)) >= 0; i++) { bv->data[i] = (uint8_t)b; count++; }
    return count == 0 ? V_EOF : vfix((intptr_t)count);
}
static val_t prim_write_bytevector(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_bytes(av[0])) scm_raise(V_FALSE, "write-bytevector: not a bytevector");
    Bytevector *bv = as_bytes(av[0]);
    val_t port = ac > 1 ? av[1] : port_current_out();
    uint32_t s, e;
    validate_index_range(ac, av, 2, bv->len, "write-bytevector", &s, &e);
    for (uint32_t i = s; i < e; i++) port_write_byte(port, bv->data[i]);
    return V_VOID;
}
static val_t prim_write_simple(int ac, val_t *av, void *ud) {(void)ud; scm_write(av[0], ac>1?av[1]:port_current_out()); return V_VOID;}

/* File operations */
static val_t prim_delete_file(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_string(av[0])) scm_raise(V_FALSE, "delete-file: not a string");
    if (unlink(str_data(as_str(av[0]))) != 0)
        scm_raise(S_FILE_ERROR, "delete-file: %s: %s", str_data(as_str(av[0])), strerror(errno));
    return V_VOID;
}
static void close_port_cleanup(void *a) { port_close(*(val_t *)a); }

static val_t prim_call_with_input_file(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_string(av[0])) scm_raise(V_FALSE, "call-with-input-file: not a string");
    val_t port = port_open_file(str_data(as_str(av[0])), PORT_INPUT);
    if (port == V_FALSE) scm_raise(S_FILE_ERROR, "call-with-input-file: cannot open '%s'", str_data(as_str(av[0])));
    /* Close the port on every exit: normal, an exception, or a continuation
     * escape (#428). */
    WindFrame *wf = wind_push_cleanup(close_port_cleanup, &port);
    val_t result = apply(av[1], scm_cons(port, V_NIL));
    wind_pop_cleanup(wf);
    return result;
}
static val_t prim_call_with_output_file(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_string(av[0])) scm_raise(V_FALSE, "call-with-output-file: not a string");
    val_t port = port_open_file(str_data(as_str(av[0])), PORT_OUTPUT);
    if (port == V_FALSE) scm_raise(S_FILE_ERROR, "call-with-output-file: cannot open '%s'", str_data(as_str(av[0])));
    /* Close the port on every exit: normal, an exception, or a continuation
     * escape (#428). */
    WindFrame *wf = wind_push_cleanup(close_port_cleanup, &port);
    val_t result = apply(av[1], scm_cons(port, V_NIL));
    wind_pop_cleanup(wf);
    return result;
}
/* with-input-from-file, with-output-to-file and with-output-to-string bind the
 * standard-port parameter for the extent of the call, as parameterize does
 * (R7RS 6.13.1; #797). The binding is this thread's, and leaving puts the
 * binding list back as it was, whether the form returns, raises or a
 * continuation escapes through it (#428). Before, they assigned the PORT_STD*
 * global, which every thread saw. */
static void restore_port_binding(void *a) {
    PortBinding *r = a;
    if (vm) vm->param_bindings = r->bindings;
    if (r->close) port_close(r->port);
}
WindFrame *bind_port(PortBinding *r, val_t param, val_t port, bool close) {
    r->bindings = vm ? vm->param_bindings : V_NIL;
    r->port = port; r->close = close;
    WindFrame *wf = wind_push_cleanup(restore_port_binding, r);
    if (vm) vm->param_bindings = scm_cons(scm_cons(param, port), vm->param_bindings);
    return wf;
}

static val_t prim_with_input_from_file(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_string(av[0])) scm_raise(V_FALSE, "with-input-from-file: not a string");
    val_t port = port_open_file(str_data(as_str(av[0])), PORT_INPUT);
    if (port == V_FALSE) scm_raise(S_FILE_ERROR, "with-input-from-file: cannot open '%s'", str_data(as_str(av[0])));
    PortBinding r;
    WindFrame *wf = bind_port(&r, PORT_PARAM_IN, port, true);
    val_t result = apply(av[1], V_NIL);
    wind_pop_cleanup(wf);
    return result;
}
static val_t prim_with_output_to_file(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_string(av[0])) scm_raise(V_FALSE, "with-output-to-file: not a string");
    val_t port = port_open_file(str_data(as_str(av[0])), PORT_OUTPUT);
    if (port == V_FALSE) scm_raise(S_FILE_ERROR, "with-output-to-file: cannot open '%s'", str_data(as_str(av[0])));
    PortBinding r;
    WindFrame *wf = bind_port(&r, PORT_PARAM_OUT, port, true);
    val_t result = apply(av[1], V_NIL);
    wind_pop_cleanup(wf);
    return result;
}

/* Process context */
static val_t prim_get_env_var(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_string(av[0])) scm_raise(V_FALSE, "get-environment-variable: not a string");
    const char *val = getenv(str_data(as_str(av[0])));
    if (!val) return V_FALSE;
    uint32_t len = (uint32_t)strlen(val);
    String *s = (String *)gc_alloc_atomic(sizeof(String) + len + 1);
    s->hdr.type = T_STRING; s->hdr.flags = 0; s->ilen = len; s->hash = 0; s->orig_cap = len; s->ext = NULL;
    memcpy(s->data, val, len + 1);
    return vptr(s);
}
static val_t prim_get_env_vars(int ac, val_t *av, void *ud) {
    (void)ac;(void)av;(void)ud;
    extern char **environ;
    val_t result = V_NIL;
    for (char **e = environ; *e; e++) {
        char *eq = strchr(*e, '=');
        if (!eq) continue;
        uint32_t nlen = (uint32_t)(eq - *e);
        uint32_t vlen = (uint32_t)strlen(eq + 1);
        String *name  = (String *)gc_alloc_atomic(sizeof(String) + nlen + 1);
        name->hdr.type=T_STRING; name->hdr.flags=0; name->ilen=nlen; name->hash=0; name->orig_cap=nlen; name->ext=NULL;
        memcpy(name->data, *e, nlen); name->data[nlen] = '\0';
        String *value = (String *)gc_alloc_atomic(sizeof(String) + vlen + 1);
        value->hdr.type=T_STRING; value->hdr.flags=0; value->ilen=vlen; value->hash=0; value->orig_cap=vlen; value->ext=NULL;
        memcpy(value->data, eq + 1, vlen + 1);
        result = scm_cons(scm_cons(vptr(name), vptr(value)), result);
    }
    return scm_reverse(result);
}
static val_t prim_emergency_exit(int ac, val_t *av, void *ud) {
    (void)ud;
    int code = (ac > 0 && vis_fixnum(av[0])) ? (int)vunfix(av[0]) : (ac > 0 && av[0] == V_FALSE) ? 1 : 0;
    _Exit(code);
}

/* Time */
static val_t prim_current_second(int ac, val_t *av, void *ud) {
    (void)ac;(void)av;(void)ud;
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
    return num_make_float((double)ts.tv_sec + (double)ts.tv_nsec * 1e-9);
}
static val_t prim_current_jiffy(int ac, val_t *av, void *ud) {
    (void)ac;(void)av;(void)ud;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return vfix((intptr_t)ts.tv_sec * 1000000000LL + (intptr_t)ts.tv_nsec);
}
static val_t prim_jiffies_per_second(int ac, val_t *av, void *ud) {
    (void)ac;(void)av;(void)ud; return vfix(1000000000LL);
}
static val_t prim_file_exists_p(int ac, val_t *av, void *ud) {(void)ac;(void)ud;
    if (!vis_string(av[0])) scm_raise(V_FALSE, "file-exists?: not a string");
    return vbool(access(str_data(as_str(av[0])), F_OK) == 0);
}

static val_t prim_close_port(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_port(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "close-port: not a port");
    port_close(av[0]);
    return V_VOID;
}
static val_t prim_input_port_p(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return vbool(vis_port(av[0])&&port_is_input(av[0]));}
static val_t prim_input_port_open_p(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return vbool(vis_port(av[0])&&port_is_input(av[0])&&!(as_port(av[0])->flags&PORT_CLOSED));}
static val_t prim_output_port_open_p(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return vbool(vis_port(av[0])&&port_is_output(av[0])&&!(as_port(av[0])->flags&PORT_CLOSED));}
static val_t prim_output_port_p(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return vbool(vis_port(av[0])&&port_is_output(av[0]));}

/* textual-port?/binary-port? -- real R7RS §6.13.1 procedures curry
 * previously had no way to ask at all (port_is_binary already existed
 * as a C-only helper; these are the first Scheme-visible wrappers).
 * Backs (srfi 279)'s port-type property, but genuinely useful on their
 * own regardless of that SRFI. */
static val_t prim_textual_port_p(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud; return vbool(vis_port(av[0]) && !port_is_binary(av[0]));
}
static val_t prim_binary_port_p(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud; return vbool(vis_port(av[0]) && port_is_binary(av[0]));
}

/* The three standard-port parameters (#797): parameter objects, so parameterize
 * can rebind them. Their converters refuse a value of the wrong kind, as R7RS
 * asks of a port parameter. */
static val_t prim_check_input_port(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_port(av[0]) || !port_is_input(av[0]))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "current-input-port: not an input port");
    return av[0];
}
static val_t prim_check_output_port(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_port(av[0]) || !port_is_output(av[0]))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "current-output-port: not an output port");
    return av[0];
}
static val_t make_port_parameter(val_t env, const char *name, uint32_t kind, val_t initial, val_t converter) {
    Parameter *p = CURRY_NEW(Parameter);
    p->hdr.type = T_PARAMETER; p->hdr.flags = kind;
    p->init = initial; p->converter = converter;
    env_define(env, sym_intern_cstr(name), vptr(p));
    return vptr(p);
}

/* ---- Control ---- */
static val_t prim_apply(int ac, val_t *av, void *ud) {
    (void)ud;
    val_t proc = av[0];
    val_t args = V_NIL;
    /* Last arg is a list; prepend previous args */
    val_t last = av[ac-1];
    if (scm_list_length(last) < 0)
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "apply: the last argument must be a proper list");
    for (int i = ac-2; i >= 1; i--) last = scm_cons(av[i], last);
    (void)args;
    return apply(proc, last);
}
static val_t prim_make_list(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_fixnum(av[0])) scm_raise(V_FALSE, "make-list: not an exact integer");
    intptr_t k = vunfix(av[0]);
    if (k < 0) scm_raise(V_FALSE, "make-list: negative length");
    /* The same limit as make-vector (#767): (make-list 100000000000) used to start
     * consing and was still running after 45 s. */
    if (k > (intptr_t)UINT32_MAX)
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "make-list: invalid size");
    val_t fill = ac > 1 ? av[1] : V_FALSE;
    val_t r = V_NIL;
    while (k-- > 0) r = scm_cons(fill, r);
    return r;
}
static val_t prim_not(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return vbool(vis_false(av[0]));}
/* Iterative (not recursive) delay-force trampoline -- R7RS 4.2.5 requires
 * `force` to fully flatten a delay-force chain of ANY depth, not just one
 * level. The previous version unwrapped exactly one indirection (apply
 * p's thunk, and if THAT returned a still-lazy delay-force promise q,
 * collapse p onto q's own thunk and apply ONCE more, returning whatever
 * that produced -- without checking whether THAT result was itself
 * another still-lazy delay-force promise). For a chain 3+ levels deep
 * (p1 -> p2 -> p3 -> value) this returned p3 itself (an unforced
 * promise) instead of p3's eventual value (confirmed via repro; GitHub
 * issue #51). Fixed by looping instead of returning after one collapse:
 * each iteration re-applies p's (possibly just-collapsed) thunk and
 * re-checks the result, continuing for as many delay-force indirections
 * as the chain actually has.
 *
 * `p->hdr.flags` is copied from `q` on each collapse (not just `p->val`):
 * once p is standing in for q, whether the NEXT apply's result should
 * itself be chased as a delay-force indirection depends on whether q was
 * a delay-force promise, not on p's original flags -- a chain that mixes
 * delay-force with plain delay would otherwise wrongly keep chasing (or
 * wrongly stop chasing) past a plain-delay link.
 *
 * Checks `p->state == PROMISE_FORCED` after every apply, not just once
 * up front: a self-referential promise's own thunk can force `p` itself
 * during evaluation (the classic memoized-lazy-stream pattern) -- if
 * that happened, respect the memoized value instead of overwriting it
 * with whatever this call's own apply produced. */
static val_t prim_force(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_promise(av[0])) return av[0];
    Promise *p = as_promise(av[0]);
    while (p->state != PROMISE_FORCED) {
        val_t r = apply(p->val, V_NIL);
        if (p->state == PROMISE_FORCED) break;  /* forced during apply */
        if ((p->hdr.flags & 1) && vis_promise(r)) {
            Promise *q = as_promise(r);
            if (q->state == PROMISE_FORCED) {
                gc_wb_slot(&p->val, q->val);
                p->state = PROMISE_FORCED;
                break;
            }
            /* q is itself a lazy promise -- collapse p onto q's own
             * thunk/flags and loop again instead of returning early. */
            gc_wb_slot(&p->val, q->val);
            p->hdr.flags = q->hdr.flags;
            continue;
        }
        /* r is a final, non-promise (or non-delay-force) value. */
        gc_wb_slot(&p->val, r);
        p->state = PROMISE_FORCED;
    }
    return p->val;
}
static val_t prim_make_promise(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (vis_promise(av[0])) return av[0];
    Promise *p = CURRY_NEW(Promise); p->hdr.type=T_PROMISE; p->hdr.flags=0;
    p->state=PROMISE_FORCED; p->val=av[0]; return vptr(p);
}
/* %delay-promise/%delay-force-promise: what compile_delay (compiler.c)
 * calls to build a lazy promise around an already-compiled zero-arg
 * thunk, mirroring eval.c's S_DELAY/S_DELAY_FORCE tree-walker special
 * forms exactly (same Promise fields, same lazy-force flag convention)
 * but taking the thunk as an ordinary already-evaluated argument
 * instead of building a tree-walker Closure by hand -- av[0] can be
 * any callable (bytecode closure, tree-walker closure, or C
 * primitive), since prim_force's own apply(p->val, V_NIL) is already
 * agnostic to which. This is what makes delay/delay-force work in
 * compiled code (previously: unbound-variable, since only eval.c knew
 * about them -- found while checking compiler/tree-walker parity
 * before switching define-library bodies to compiled execution). */
static val_t prim_delay_promise(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    Promise *p = CURRY_NEW(Promise);
    p->hdr.type = T_PROMISE; p->hdr.flags = 0;
    p->state = PROMISE_LAZY;
    p->val = av[0];
    return vptr(p);
}
static val_t prim_delay_force_promise(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    Promise *p = CURRY_NEW(Promise);
    p->hdr.type = T_PROMISE; p->hdr.flags = 1; /* lazy-force flag, matches eval.c's S_DELAY_FORCE */
    p->state = PROMISE_LAZY;
    p->val = av[0];
    return vptr(p);
}
static val_t prim_error(int ac, val_t *av, void *ud) {
    (void)ud;
    /* av[0] is the message string; remaining args are irritants */
    val_t msg = av[0];
    if (!vis_string(msg)) {
        val_t out = port_open_output_string();
        scm_write_shared(av[0], out);
        msg = port_get_output_string(out);
    }
    val_t irritants = V_NIL;
    for (int i = ac - 1; i >= 1; i--)
        irritants = scm_cons(av[i], irritants);
    ErrorObj *e = CURRY_NEW(ErrorObj);
    e->hdr.type=T_ERROR; e->hdr.flags=0;
    e->message=msg; e->irritants=irritants; e->kind=S_ERROR;
    GC_WB(e, backtrace, vm_capture_backtrace());
    GC_WB(e, code, V_FALSE); /* (error ...) is user-authored text, not a stable code site */
    scm_raise_val(vptr(e));
}
/* (%raise-deferred-error '(message irritants kind code)): raise the error a
 * macro expansion failed with at compile time, rebuilt from plain data.
 * The compiler (compiler_classic.c, SF_MACRO) used to embed the error
 * object itself as a quoted constant, which the .scc cache cannot store;
 * the data here can. The message already carries its preamble, so it is
 * used as it is. The backtrace is the one at the place the code runs. */
static val_t prim_raise_deferred_error(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    val_t d = av[0];
    ErrorObj *e = CURRY_NEW(ErrorObj);
    e->hdr.type = T_ERROR; e->hdr.flags = 0;
    e->message = V_FALSE; e->irritants = V_NIL; e->kind = S_ERROR; e->code = V_FALSE;
    if (vis_pair(d) && vis_string(vcar(d))) {
        e->message = vcar(d);
        d = vcdr(d);
        if (vis_pair(d)) {
            e->irritants = vcar(d); d = vcdr(d);
            if (vis_pair(d)) {
                if (vis_symbol(vcar(d))) e->kind = vcar(d);
                d = vcdr(d);
                if (vis_pair(d) && vis_symbol(vcar(d))) e->code = vcar(d);
            }
        }
    } else {
        static const char fallback[] = "macro expansion failed";
        uint32_t len = (uint32_t)(sizeof fallback - 1);
        String *m = (String *)gc_alloc_atomic(sizeof(String) + len + 1);
        m->hdr.type = T_STRING; m->hdr.flags = 0;
        m->ilen = len; m->hash = 0; m->orig_cap = len; m->ext = NULL;
        memcpy(m->data, fallback, len + 1);
        GC_WB(e, message, vptr(m));
    }
    GC_WB(e, backtrace, vm_capture_backtrace());
    scm_raise_val(vptr(e));
}
/* (%control-depth): how many control records (handlers, wind frames, live
 * call/cc) this thread has. For tests: a count that grows across repeated
 * catches or escapes means a frame was left behind. */
static val_t prim_control_depth(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    return vfix(ctl_depth());
}

static val_t prim_eval(int ac, val_t *av, void *ud) {
    (void)ud;
    /* Never fall back to the global environment for a wrong argument: the
     * caller may be trying to restrict what the expression can see (#780). */
    if (ac >= 2 && !vis_env(av[1]))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "eval: not an environment");
    return vm_eval(av[0], ac >= 2 ? av[1] : GLOBAL_ENV);
}
static val_t prim_interaction_env(int ac, val_t *av, void *ud) { (void)ac;(void)av;(void)ud; return GLOBAL_ENV; }
/* R5RS 6.5, for (scheme r5rs); 5 is the only report we have. */
static void check_report_version(val_t v, const char *who) {
    if (v != vfix(5)) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: the version must be 5", who);
}
/* Special forms are built into the compiler, so syntax alone is an empty
 * environment. */
static val_t prim_null_environment(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    check_report_version(av[0], "null-environment");
    val_t env = env_new_root();
    as_env(env)->hdr.flags |= ENV_SEALED;
    return env;
}
static val_t prim_report_environment(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    check_report_version(av[0], "scheme-report-environment");
    val_t env = env_new_root();
    val_t lib = scm_cons(sym_intern_cstr("scheme"), scm_cons(sym_intern_cstr("r5rs"), V_NIL));
    modules_eval_form(scm_cons(S_IMPORT, scm_cons(lib, V_NIL)), env);
    as_env(env)->hdr.flags |= ENV_SEALED;
    return env;
}
/* R7RS 6.12 (environment import-set ...): a new environment holding exactly
 * what those import sets provide. Each set is imported as (import set), so
 * only/except/rename/prefix and the module path work as for a real import. */
static val_t prim_environment(int ac, val_t *av, void *ud) {
    (void)ud;
    val_t env = env_new_root();
    for (int i = 0; i < ac; i++) {
        if (!vis_pair(av[i]))
            scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "environment: an import set must be a list");
        modules_eval_form(scm_cons(S_IMPORT, scm_cons(av[i], V_NIL)), env);
    }
    as_env(env)->hdr.flags |= ENV_SEALED;
    return env;
}
static val_t prim_error_message(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_error(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "error-object-message: not an error object");
    return as_err(av[0])->message;
}
static val_t prim_error_object_p(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return vbool(vis_error(av[0]));}
static val_t prim_error_irritants(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_error(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "error-object-irritants: not an error object");
    return as_err(av[0])->irritants;
}
static val_t prim_raise(int ac, val_t *av, void *ud) {(void)ac;(void)ud; scm_raise_val(av[0]);}
static val_t prim_raise_continuable(int ac, val_t *av, void *ud) {(void)ac;(void)ud; return scm_raise_continuable(av[0]);}
/* noinline: the setjmp jmp_buf must stay on this function's stack frame.
 * Avoid a volatile-ret pattern: clang (ARM64 -O2) replaces `ret = cont->result`
 * with V_VOID after longjmp even with volatile, because cont->result was
 * V_VOID at setjmp time and the optimizer caches it.  Instead use an early-
 * return structure: if setjmp returns non-zero the function returns cont->result
 * directly; otherwise falls through to apply_arr and returns its result.
 * All variables read in the longjmp path (cont, saved_*) are in callee-saved
 * registers and are therefore valid after longjmp restores the register file. */
__attribute__((noinline))
val_t prim_call_cc(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    val_t proc = av[0];
    Continuation *cont = NULL;
    /* The interpreter or native code may have copied the VM for this very call
     * (vm_special_call, bcjit_call), or found that it could not and said why.
     * Take either only if the stack is still as it was then; anything else that
     * got here (an error before the call, a call through apply) must not pick
     * up a stale one. */
    const char *why = NULL; bool why_prim = false;
    if (vm->pend_cc_sp) {
        if (vm->pend_cc_sp == vm->sp && vm->pend_cc_frames == vm->frame_count) {
            if (vis_cont(vm->pend_cc)) cont = as_cont(vm->pend_cc);
            else { why = vm->pend_cc_why; why_prim = vm->pend_cc_why_prim; }
        }
        vm->pend_cc_sp = NULL; vm->pend_cc = V_FALSE; vm->pend_cc_why = NULL;
    }
    if (!cont) {
        cont = CURRY_NEW(Continuation);
        cont->hdr.type = T_CONTINUATION; cont->hdr.flags = why_prim ? CONT_NOCOPY_PRIM : 0;
        cont->result   = V_VOID;
        cont->nocopy_why = why;
    }
    GC_WB_PTR(cont, jmpbuf, gc_alloc(sizeof(jmp_buf)));
    int saved_fc   = vm->frame_count;
    val_t *saved_sp = vm->sp;
    /* Mirrors SCM_PROTECT's own save/restore (eval.h) and eval_call_cc's
     * identical code (eval.c) -- see that comment. */
    int   saved_jit_depth = jit_depth_save();
    int   saved_hcount = vm->handler_count;
    cc_push(cont);
    if (setjmp(*(jmp_buf *)cont->jmpbuf) != 0) {
        cc_pop(cont);
        vm->handler_count = saved_hcount;
        /* Continuation was invoked — restore VM state and return captured value.
         * Volatile cast: clang (ARM64 -O2) folds cont->result to V_VOID without
         * it, because cont->result was V_VOID at setjmp time.  See eval_call_cc
         * comment for the full explanation. */
        jit_depth_restore(saved_jit_depth);
        vm_frames_set_note(saved_fc);
        vm->frame_count   = saved_fc;
        vm->sp            = saved_sp;
        vm_relax_landing();
        return *(volatile val_t *)&cont->result;
    }
    val_t cont_val = vptr(cont);
    val_t r = apply_arr(proc, 1, &cont_val);
    cc_pop(cont);
    return r;
}

/* (call/cc proc) for the VM's OP_CALL_CC. */
val_t scm_call_cc(val_t proc) { return prim_call_cc(1, &proc, NULL); }

static val_t prim_with_exception_handler(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud; val_t handler=av[0], thunk=av[1];
    val_t result = V_VOID;
    /* Save VM state — a longjmp from inside the thunk may skip vm_run cleanup */
    int saved_frame_count = vm->frame_count;
    val_t *saved_sp       = vm->sp;
    ExnHandler h;
    h.saved_jit_depth = jit_depth_save();
    h.handler_proc = (handler == V_TRUE || handler == V_FALSE) ? V_VOID : handler;   /* #t/#f are the frame markers */
    h.saved_vm_handler_count = vm_handler_count_get();
    CTL_LINK_HANDLER(h);
    if (setjmp(h.jmp) == 0) {
        result = apply(thunk, V_NIL);
        CTL_UNLINK_HANDLER(h);
    } else {
        CTL_UNLINK_HANDLER(h);
        jit_depth_restore(h.saved_jit_depth);
        vm_handler_count_set(h.saved_vm_handler_count);
        vm->frame_count   = saved_frame_count;
        vm->cap_low       = 0;
        vm->sp            = saved_sp;
        vm_relax_landing();
        apply(handler, scm_cons(h.exn, V_NIL));
        /* The raise was not continuable: a handler that returns is an error,
         * raised here with the handlers outside this frame installed (#407). */
        scm_handler_returned();
    }
    return result;
}

/* dynamic-wind is Scheme (src/core.scm) over these two. The wind frame is
 * returned as a c-pointer token that the dynamic-wind closure keeps in a stack
 * slot: nothing else owns it (see wind_scheme_push in eval.h). */
static val_t prim_wind_push(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    CPtr *c = CURRY_NEW(CPtr);   /* scanned, so the pointer keeps the frame alive */
    c->hdr.type = T_CPTR; c->hdr.flags = 0;
    GC_WB_PTR(c, ptr, wind_scheme_push(av[0], av[1]));
    return vptr(c);
}

static val_t prim_wind_pop(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!vis_cptr(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%%wind-pop: not a wind frame");
    wind_scheme_pop((WindFrame *)as_cptr(av[0])->ptr);
    return V_VOID;
}

static val_t prim_call_with_port(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!vis_port(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "call-with-port: not a port");
    val_t port = av[0], proc = av[1];
    WindFrame *wf = wind_push_cleanup(close_port_cleanup, &port);
    val_t result = apply(proc, scm_cons(port, V_NIL));
    wind_pop_cleanup(wf);
    return result;
}

/* ---- Dynamic parameters ---- */
static val_t prim_make_parameter(int ac, val_t *av, void *ud) {
    (void)ud;
    Parameter *p = CURRY_NEW(Parameter);
    p->hdr.type=T_PARAMETER; p->hdr.flags=0;
    p->converter = ac>1 ? av[1] : V_FALSE;
    /* R7RS 4.2.6: the initial value is (converter value) (#525). */
    GC_WB(p, init, vis_false(p->converter) ? av[0] : apply(p->converter, scm_cons(av[0], V_NIL)));
    /* A parameter is a procedure: called with no args returns value, with 1 arg sets it */
    /* We return the Parameter object; the evaluator handles parameterize */
    return vptr(p);
}
/* ---- Record types (internal primitives) ----
 * These are ordinary discoverable globals — nothing stops user code from
 * calling them directly, bypassing the generated constructor/predicate/
 * accessor/mutator closures define-record-type normally hands out (same
 * class of hazard already found and fixed for %make-record-type and
 * %rebuild-syntax-rules). Validate types and field-index bounds so direct
 * misuse raises an ordinary Scheme error instead of type-confusing a
 * non-RTD/non-Record value or indexing past the field array.
 *
 * Field mutability (immutable vs. mutable, per R7RS record-type syntax) is
 * NOT tracked here: RecordType (object.h) has no per-field mutability
 * bitmask, only the field count/names, so %record-set! cannot itself tell
 * an immutable field from a mutable one — that contract is enforced one
 * layer up, by define-record-type simply never generating/exposing a
 * mutator closure for an immutable field (record_type.c). Calling
 * %record-set! directly on such a field bypasses that (a real gap, not
 * addressed by this fix, since encoding mutability into RecordType would
 * touch its .scc serialization format — out of scope for a bounds/type
 * safety fix). */
static val_t prim_record_ctor(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_rtd(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%%record-ctor: not a record type");
    RecordType *rtd = vunptr(RecordType, av[0]);
    uint32_t n = rtd->nfields;
    Record *r = (Record *)gc_alloc(sizeof(Record) + n * sizeof(val_t));
    r->hdr.type=T_RECORD; r->hdr.flags=0;
    r->rtd = rtd;
    for (uint32_t i=0; i<n && (int)(i+1)<ac; i++) r->fields[i] = av[i+1];
    return vptr(r);
}
/* #542: a record of a child type is also a record of each ancestor type. */
static bool rtd_isa(RecordType *t, RecordType *ancestor) {
    for (int depth = 0; t && depth < 4096; depth++) {
        if (t == ancestor) return true;
        t = vis_rtd(t->parent) ? vunptr(RecordType, t->parent) : NULL;
    }
    return false;
}
/* (%record-ctor-apply rtd args): %record-ctor for a type with a parent. */
static val_t prim_record_ctor_apply(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!vis_rtd(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%%record-ctor-apply: not a record type");
    RecordType *rtd = vunptr(RecordType, av[0]);
    int given = scm_list_length(av[1]);
    if (given < 0)   /* the message below would say "got -1" */
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%%record-ctor-apply: the arguments are not a proper list");
    if (given != (int)rtd->nfields)
        scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS,
                       "make-%s: expected %u arguments (the parent's fields, then its own), got %d",
                       vis_symbol(rtd->name) ? sym_cstr(rtd->name) : "?", rtd->nfields, given);
    Record *r = (Record *)gc_alloc(sizeof(Record) + rtd->nfields * sizeof(val_t));
    r->hdr.type = T_RECORD; r->hdr.flags = 0;
    r->rtd = rtd;
    val_t l = av[1];
    for (uint32_t i = 0; i < rtd->nfields; i++) { gc_wb_slot(&r->fields[i], list_next_car(l, "%record-ctor-apply")); l = vcdr(l); }
    return vptr(r);
}
static val_t prim_record_pred(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_rtd(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%%record-pred?: not a record type");
    RecordType *rtd=vunptr(RecordType,av[0]);
    return vbool(vis_record(av[1]) && rtd_isa(as_rec(av[1])->rtd, rtd));
}
static val_t prim_record_ref(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_record(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%%record-ref: not a record");
    if (!vis_fixnum(av[1])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%%record-ref: not an exact integer");
    Record *r = as_rec(av[0]);
    /* #544: an accessor passes its record type; the record must be of it. */
    if (ac >= 3 && (!vis_rtd(av[2]) || !rtd_isa(r->rtd, vunptr(RecordType, av[2]))))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "record accessor: not a record of type %s",
                       (vis_rtd(av[2]) && vis_symbol(vunptr(RecordType, av[2])->name)) ? sym_cstr(vunptr(RecordType, av[2])->name) : "?");
    intptr_t i = vunfix(av[1]);
    /* #542: with a record type given, the index counts that type's own
     * fields; the parent's come first in the record. */
    if (i >= 0 && ac >= 3) i += vunptr(RecordType, av[2])->nparent;
    if (i < 0 || (uintptr_t)i >= r->rtd->nfields)
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "%%record-ref: field index %ld out of bounds (nfields %u)", (long)i, r->rtd->nfields);
    return r->fields[i];
}
static val_t prim_record_set(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_record(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%%record-set!: not a record");
    if (!vis_fixnum(av[1])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%%record-set!: not an exact integer");
    Record *r = as_rec(av[0]);
    /* #544: a mutator passes its record type; the record must be of it. */
    if (ac >= 4 && (!vis_rtd(av[3]) || !rtd_isa(r->rtd, vunptr(RecordType, av[3]))))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "record mutator: not a record of type %s",
                       (vis_rtd(av[3]) && vis_symbol(vunptr(RecordType, av[3])->name)) ? sym_cstr(vunptr(RecordType, av[3])->name) : "?");
    intptr_t i = vunfix(av[1]);
    if (i >= 0 && ac >= 4) i += vunptr(RecordType, av[3])->nparent;   /* #542, as in %record-ref */
    if (i < 0 || (uintptr_t)i >= r->rtd->nfields)
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "%%record-set!: field index %ld out of bounds (nfields %u)", (long)i, r->rtd->nfields);
    gc_wb_slot(&r->fields[i], av[2]);
    return V_VOID;
}

/* %rtd-set-constructor!/-predicate!/-accessor!/-mutator!: intended for
 * internal use only, by compiler.c's/eval.c's define-record-type
 * codegen, to stash each binding's freshly-created closure back onto
 * the RTD right after it's defined (the RTD itself is built before any
 * of the bindings' closures exist -- record_type_build_spec only
 * describes what needs creating, see its own header comment). "Not
 * exported to user code" is documentation, not enforcement, though --
 * these are ordinary DEF'd globals like every other primitive in this
 * file, directly callable by any Scheme script (found by independent
 * code review: (%rtd-set-accessor! 5 0 some-closure) reinterpreted the
 * fixnum 5's raw bits as a RecordType* and wrote through it,
 * segfaulting the process). Type-checked here the same way
 * %record-ref/%record-set!/%record-pred? already are, for the same
 * reason: a %-prefixed name signals "internal convention," not an
 * actual access restriction curry's flat global namespace can enforce. */
static val_t prim_rtd_set_constructor(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!vis_rtd(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%%rtd-set-constructor!: not a record type");
    GC_WB(vunptr(RecordType, av[0]), constructor, av[1]);
    return V_VOID;
}
static val_t prim_rtd_set_predicate(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!vis_rtd(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%%rtd-set-predicate!: not a record type");
    GC_WB(vunptr(RecordType, av[0]), predicate, av[1]);
    return V_VOID;
}
static val_t prim_rtd_set_accessor(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!vis_rtd(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%%rtd-set-accessor!: not a record type");
    if (!vis_fixnum(av[1])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%%rtd-set-accessor!: field index must be a fixnum");
    RecordType *rtd = vunptr(RecordType, av[0]);
    intptr_t idx = vunfix(av[1]);
    if (idx >= 0) idx += rtd->nparent;   /* #542: counts the type's own fields */
    if (idx >= 0 && (uintptr_t)idx < rtd->nfields) gc_wb_slot(&rtd->accessors[idx], av[2]);
    return V_VOID;
}
static val_t prim_rtd_set_mutator(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!vis_rtd(av[0])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%%rtd-set-mutator!: not a record type");
    if (!vis_fixnum(av[1])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%%rtd-set-mutator!: field index must be a fixnum");
    RecordType *rtd = vunptr(RecordType, av[0]);
    intptr_t idx = vunfix(av[1]);
    if (idx >= 0) idx += rtd->nparent;   /* #542 */
    if (idx >= 0 && (uintptr_t)idx < rtd->nfields) gc_wb_slot(&rtd->mutators[idx], av[2]);
    return V_VOID;
}

/* %indexed-pairs: given a proper list (e0 e1 ... en-1), returns
 * ((0 e0) (1 e1) ... (n-1 en-1)). Backs (srfi 279)'s %indexed-properties
 * helper (inspect.scm), which builds this same shape for every pair/
 * string/vector/bytevector/typedvec inspect-properties call -- on large
 * sequences this loop, run as ordinary interpreted Scheme inside a
 * define-library body, was measured as the dominant cost of
 * inspect-properties (over 90% of a 2M-element vector's ~4.8s total,
 * against ~0.06s for vector->list alone), consistent with this
 * codebase's own documented define-library-body hot-loop slowdown
 * (project history: "define-library hot loops ~3x slower than
 * top-level"). Doing the same O(n) walk in C sidesteps that entirely.
 *
 * Two passes: count the list's length first (Floyd tortoise-and-hare,
 * same pattern as prim_length above -- a plain vis_pair walk here would
 * hang forever on a circular list, and this primitive is an ordinary
 * globally-registered global like everything else in curry's flat
 * GLOBAL_ENV, directly callable on arbitrary input regardless of
 * inspect.scm's own callers always passing an already-list?-validated
 * list; found by independent security review, reproduced via
 * (%indexed-pairs (let ((x (list 1 2))) (set-cdr! (cdr x) x) x))
 * hanging uninterruptibly), then fill a scratch array of the (i car)
 * sub-pairs and build the outer list from the end backward -- avoids
 * both an O(n) Scheme-style reverse pass and any C recursion whose
 * depth would track list length (unbounded recursion here risks a real
 * C stack overflow for a large enough list, unlike the bounded loops
 * below). The scratch array holds heap references (val_t sub-pair
 * pointers), so it's gc_alloc'd (GC-scanned), not gc_alloc_atomic'd. */
static val_t prim_indexed_pairs(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    val_t lst = av[0];
    if (!vis_pair(lst) && !vis_nil(lst))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%%indexed-pairs: not a list");
    uint32_t n = 0;
    val_t slow = lst, fast = lst;
    while (vis_pair(fast)) {
        fast = vcdr(fast); n++;
        if (!vis_pair(fast)) break;
        fast = vcdr(fast); n++;
        slow = vcdr(slow);
        if (fast == slow) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%%indexed-pairs: circular list");
    }
    if (!vis_nil(fast)) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%%indexed-pairs: not a proper list");
    if (n == 0) return V_NIL;
    val_t *entries = (val_t *)gc_alloc_scratch((size_t)n * sizeof(val_t));
    uint32_t i = 0;
    /* i < n as well as vis_pair(p): pass 1 fixes the trip count at n, but
     * nothing prevents lst from being a still-mutable, shared pair chain
     * -- if another thread extended it via set-cdr! between the two
     * passes, an unbounded fill loop could walk past n and write outside
     * entries[]. No call site actually shares a mutable list across
     * threads today, but this primitive is an ordinary global like any
     * other, reachable directly with no such guarantee enforced upstream
     * (independent code review). */
    for (val_t p = lst; vis_pair(p) && i < n; p = vcdr(p), i++)
        entries[i] = scm_cons(vfix((intptr_t)i), scm_cons(vcar(p), V_NIL));
    val_t result = V_NIL;
    for (uint32_t k = n; k > 0; k--) result = scm_cons(entries[k-1], result);
    return result;
}

/* Build a fresh RecordType (RTD) from a name and a list of field-name
 * symbols. Used by the compiler's define-record-type codegen to
 * reconstruct the RTD at runtime — see compile_define_record_type in
 * compiler.c — rather than ever embedding a RecordType* as a bytecode
 * constant, which cannot survive .scc serialization with identity
 * preserved across the constructor/predicate/accessor/mutator closures
 * that all need to agree it's the same type. */
static val_t prim_make_record_type(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    val_t name = av[0];
    if (!vis_symbol(name)) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%%make-record-type: name must be a symbol");
    int len = scm_list_length(av[1]);
    /* An ordinary, addressable global primitive — nothing stops user code
     * from calling it directly (matching a real bug already found and
     * fixed for %rebuild-syntax-rules): scm_list_length returns -1 for a
     * non-list/improper-list argument, and casting that to uint32_t before
     * using it as an allocation size and a vcar/vcdr loop bound would walk
     * off the end of an arbitrary value (or attempt a ~4-billion-entry
     * allocation) instead of raising a normal Scheme error. */
    if (len < 0)
        scm_raise(V_FALSE, "%%make-record-type: field names must be a proper list");
    /* #542: an optional parent type. Its fields come first in this one. */
    RecordType *parent = NULL;
    if (ac >= 3) {
        if (!vis_rtd(av[2]))
            scm_raise_code(EC_WRONG_TYPE_ARGUMENT,
                           "define-record-type: the parent is not a record type");
        parent = vunptr(RecordType, av[2]);
    }
    uint32_t nparent = parent ? parent->nfields : 0;
    if ((uint64_t)len + nparent > UINT32_MAX)
        scm_raise(V_FALSE, "%%make-record-type: too many fields");
    uint32_t nfields = (uint32_t)len + nparent;
    RecordType *rtd = (RecordType *)gc_alloc(
        sizeof(RecordType) + nfields * sizeof(val_t));
    rtd->hdr.type = T_RECORD_TYPE; rtd->hdr.flags = 0;
    rtd->name = name; rtd->nfields = nfields;
    rtd->parent = parent ? av[2] : V_FALSE; rtd->nparent = nparent;
    rtd->constructor = V_FALSE; rtd->predicate = V_FALSE;
    GC_WB_PTR(rtd, accessors, (val_t *)gc_alloc(nfields * sizeof(val_t)));
    GC_WB_PTR(rtd, mutators, (val_t *)gc_alloc(nfields * sizeof(val_t)));
    for (uint32_t i = 0; i < nfields; i++) { gc_wb_slot(&rtd->accessors[i], V_FALSE); gc_wb_slot(&rtd->mutators[i], V_FALSE); }
    for (uint32_t i = 0; i < nparent; i++) gc_wb_slot(&rtd->field_names[i], parent->field_names[i]);
    val_t f = av[1];
    for (uint32_t i = nparent; i < nfields; i++) { gc_wb_slot(&rtd->field_names[i], list_next_car(f, "%make-record-type")); f = vcdr(f); }
    return vptr(rtd);
}

/* ---- Universal object introspection ----
 * Backs (srfi 279) inspect-properties' 'id and 'size universal
 * properties (see lib/curry/modules/srfi/s279/inspect.scm's
 * %object-properties). 'type and 'location are handled entirely in
 * Scheme -- 'type from the same predicates inspect-properties'
 * dispatch already uses, and 'location deliberately omitted (curry has
 * no separate notion of "location" beyond identity, and exposing a raw
 * heap address here -- rather than a hash of it, as below -- would leak
 * real memory layout for no compensating value). */

/* %object-id: a per-object integer identity, NOT the raw pointer --
 * SRFI-279 explicitly allows "memory location... or hash, whenever
 * suitable" for 'id, and val_hash's SET_CMP_EQ mode already exists
 * exactly for identity-hashing a val_t (immediates hash their own bits
 * directly; heap pointers get mixed through hash_u64, never exposed
 * raw) -- reused as-is rather than duplicating pointer-hashing logic.
 * hash_u64's mixing is a real avalanche (splitmix64-style finalizer);
 * the actual barrier against recovering the source pointer is the
 * 32-bit output truncation, not the mix's own one-wayness -- a
 * probabilistic speed bump against a determined offline search, not a
 * hard guarantee, though adequate for curry's own scripting-language
 * threat model (independent security review, confirmed by inspecting
 * hash_u64 directly).
 *
 * Stable for the life of the object because objects never move. A moving
 * collector would need a separate identity field for this. */
static val_t prim_object_id(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    return vfix((intptr_t)val_hash(av[0], SET_CMP_EQ));
}

/* %object-size: "amount of memory occupied, in bytes" -- implemented
 * for the handful of heap types where that's a cheap, well-defined
 * struct-plus-payload computation (String/Vector/Bytevector/Pair);
 * #f (omit, not a dummy 0) for everything else, matching the SRFI's
 * own "whenever inferrable" allowance rather than guessing at sizes
 * for numeric-tower/record/closure internals this isn't worth
 * chasing precisely.
 *
 * Strings specifically: `len` is live *content* length, not allocated
 * size -- using it alone (found by independent code review) silently
 * under-reports two real cases. `orig_cap` (fixed at construction,
 * "never shrinks" per its own comment on the String struct) is the
 * true size of the inline data[] block, which is what must be used for
 * the inline case instead of len. And once a width-changing edit
 * (string-set!/string-copy! swapping to a wider/narrower UTF-8
 * encoding) sets `ext`, the ORIGINAL inline block is still allocated
 * and simply dead weight -- not reused, not freed (Boehm GC, no
 * realloc-in-place) -- while content actually lives in a separate
 * ext buffer. That ext buffer's own malloc'd size isn't tracked in the
 * struct anywhere, but every call site that sets `ext` (both in this
 * file) allocates it as exactly `len + 1` bytes, matching the `len`
 * already assigned alongside it -- confirmed by reading both sites,
 * not assumed. */
static val_t prim_object_size(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    val_t v = av[0];
    if (vis_string(v)) {
        String *s = as_str(v);
        size_t sz = sizeof(String) + (size_t)s->orig_cap + 1; /* inline block: always allocated */
        StrExt *xe = s->ext; if (xe) sz += (size_t)xe->len + 1;                 /* ext buffer, if content moved out */
        return vfix((intptr_t)sz);
    }
    if (vis_vector(v))     return vfix((intptr_t)(sizeof(Vector) + (size_t)as_vec(v)->len * sizeof(val_t)));
    if (vis_bytes(v))      return vfix((intptr_t)(sizeof(Bytevector) + as_bytes(v)->len));
    if (vis_pair(v))       return vfix((intptr_t)(gc_is_srcpair(as_pair(v)) ? sizeof(SrcPair) : sizeof(Pair)));
    return V_FALSE;
}

static val_t prim_values(int ac, val_t *av, void *ud) {
    (void)ud; if(ac==1) return av[0];
    Values *mv=(Values *)gc_alloc(sizeof(Values)+(size_t)ac*sizeof(val_t));
    mv->hdr.type=T_VALUES; mv->hdr.flags=0; mv->count=(uint32_t)ac;
    for(int i=0;i<ac;i++) mv->vals[i]=av[i];
    return vptr(mv);
}
static val_t prim_call_with_values(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    val_t produced = apply_arr(av[0], 0, NULL);
    if (vis_values(produced)) {
        Values *mv = as_vals(produced);
        return apply_arr(av[1], (int)mv->count, mv->vals);
    }
    return apply_arr(av[1], 1, &produced);
}
static val_t prim_eof_object(int ac, val_t *av, void *ud) {(void)ac;(void)av;(void)ud; return V_EOF;}
static val_t prim_symbol_eq(int ac, val_t *av, void *ud) {
    (void)ud;
    for (int i = 0; i < ac; i++)
        if (!vis_symbol(av[i])) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "symbol=?: not a symbol");
    for (int i = 1; i < ac; i++) if (av[i-1] != av[i]) return V_FALSE;
    return V_TRUE;
}
static val_t prim_boolean_eq(int ac, val_t *av, void *ud) {(void)ud; for(int i=1;i<ac;i++) if(av[i-1]!=av[i]) return V_FALSE; return V_TRUE;}
static val_t prim_load(int ac, val_t *av, void *ud) {(void)ac;(void)ud; if (!vis_string(av[0])) scm_raise(V_FALSE, "load: not a string"); return scm_load(str_data(as_str(av[0])), GLOBAL_ENV);}
/* (exit [obj]): R7RS -- #t or no argument is success, #f failure, an exact
 * integer the status itself; anything else is taken as failure. vunfix of
 * any object made (exit #t) 1, (exit #f) 0 and (exit 'x) 88. */
static val_t prim_exit(int ac, val_t *av, void *ud) {
    (void)ud;
    int status = 0;
    if (ac > 0) {
        if (vis_fixnum(av[0]))      /* a status is 0-255; (exit 256) was 0, success */
            status = (vunfix(av[0]) >= 0 && vunfix(av[0]) <= 255) ? (int)vunfix(av[0]) : 1;
        else if (av[0] == V_TRUE)   status = 0;
        else                        status = 1;
    }
    curry_prepare_exit();   /* #547 */
    exit(status);
}

/* (features) — R7RS 6.13.3: list of feature identifiers this build
 * supports, the same list cond-expand (features.c) tests requirements
 * against. */
static val_t prim_features(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    return features_list();
}

static val_t prim_floor_div(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    val_t q=num_floor_quotient(av[0],av[1]), r2=num_floor_remainder(av[0],av[1]);
    Values *mv=(Values *)gc_alloc(sizeof(Values)+2*sizeof(val_t));
    mv->hdr.type=T_VALUES; mv->hdr.flags=0; mv->count=2; mv->vals[0]=q; mv->vals[1]=r2;
    return vptr(mv);
}

/* ---- Registration ---- */


#ifndef BUILD_FFI
/* Every %ffi- primitive in a build without the FFI (#786). */
static val_t prim_no_ffi(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    scm_raise(V_FALSE, "(curry ffi): this curry was built without the FFI; "
                       "build it with -DBUILD_FFI=ON");
}
static val_t prim_no_ffi_pred(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    return V_FALSE;
}
#endif

void builtins_register(val_t env) {
    /* Type predicates */
    DEF("pair?",        prim_pair_p,      1,1); DEF("null?",       prim_null_p,      1,1); DEF("list?", prim_list_p, 1,1);
    DEF("boolean?",     prim_boolean_p,   1,1); DEF("symbol?",     prim_symbol_p,    1,1);
    DEF("string?",      prim_string_p,    1,1); DEF("char?",       prim_char_p,      1,1);
    DEF("vector?",      prim_vector_p,    1,1); DEF("number?",     prim_number_p,    1,1);
    DEF("integer?",     prim_integer_p,   1,1); DEF("rational?",   prim_rational_p,  1,1);
    DEF("real?",        prim_real_p,      1,1); DEF("complex?",    prim_complex_p,   1,1);
    DEF("exact?",       prim_exact_p,     1,1); DEF("inexact?",    prim_inexact_p,   1,1);
    DEF("procedure?",   prim_procedure_p, 1,1); DEF("port?",       prim_port_p,      1,1);
    DEF("eof-object?",  prim_eof_object_p,1,1); DEF("bytevector?", prim_bytevector_p,1,1);
    DEF("promise?",    prim_promise_p,   1,1);
    DEF("zero?",        prim_zero_p,      1,1); DEF("positive?",   prim_positive_p,  1,1);
    DEF("negative?",    prim_negative_p,  1,1); DEF("nan?",        prim_nan_p,       1,1);
    DEF("infinite?",    prim_infinite_p,  1,1); DEF("finite?",     prim_finite_p,    1,1);
    DEF("%flonum-raw-bits", prim_flonum_raw_bits, 1,1);
    DEF("%raw-bits->flonum", prim_raw_bits_flonum, 1,1);
    DEF("odd?",         prim_odd_p,       1,1); DEF("even?",       prim_even_p,      1,1);

    /* Equivalence */
    DEF("eq?",    prim_eq,    2,-1); DEF("eqv?",   prim_eqv,   2,-1); DEF("equal?", prim_equal, 2,-1);

    /* Pairs */
    DEF("cons",       prim_cons,      2,2); DEF("car",        prim_car,       1,1);
    DEF("cdr",        prim_cdr,       1,1); DEF("set-car!",   prim_set_car,   2,2);
    DEF("caar",prim_caar,1,1); DEF("cadr",prim_cadr,1,1); DEF("cdar",prim_cdar,1,1); DEF("cddr",prim_cddr,1,1);
    DEF("caaar",prim_caaar,1,1); DEF("caadr",prim_caadr,1,1); DEF("cadar",prim_cadar,1,1); DEF("caddr",prim_caddr,1,1);
    DEF("cdaar",prim_cdaar,1,1); DEF("cdadr",prim_cdadr,1,1); DEF("cddar",prim_cddar,1,1); DEF("cdddr",prim_cdddr,1,1);
    DEF("caaaar",prim_caaaar,1,1); DEF("caaadr",prim_caaadr,1,1); DEF("caadar",prim_caadar,1,1); DEF("caaddr",prim_caaddr,1,1);
    DEF("cadaar",prim_cadaar,1,1); DEF("cadadr",prim_cadadr,1,1); DEF("caddar",prim_caddar,1,1); DEF("cadddr",prim_cadddr,1,1);
    DEF("cdaaar",prim_cdaaar,1,1); DEF("cdaadr",prim_cdaadr,1,1); DEF("cdadar",prim_cdadar,1,1); DEF("cdaddr",prim_cdaddr,1,1);
    DEF("cddaar",prim_cddaar,1,1); DEF("cddadr",prim_cddadr,1,1); DEF("cdddar",prim_cdddar,1,1); DEF("cddddr",prim_cddddr,1,1);
    DEF("set-cdr!",   prim_set_cdr,   2,2); DEF("list",       prim_list,      0,-1);
    DEF("length",    prim_length,    1,1);
    DEF("append",     prim_append,    0,-1); DEF("reverse",   prim_reverse,   1,1);
    DEF("make-list",  prim_make_list, 1,2);
    DEF("list-tail",  prim_list_tail, 2,2); DEF("list-ref",   prim_list_ref,  2,2);
    DEF("list-copy",  prim_list_copy, 1,1); DEF("list-set!",  prim_list_set,  3,3);
    DEF("member",  prim_member,  2,3); DEF("memq",   prim_memq,   2,2); DEF("memv", prim_memv, 2,2);
    DEF("assoc",   prim_assoc,   2,3); DEF("assq",   prim_assq,   2,2); DEF("assv", prim_assv, 2,2);

    /* Arithmetic */
    DEF("+",  prim_add, 0,-1); DEF("-",  prim_sub, 1,-1);
    DEF("*",  prim_mul, 0,-1); DEF("/",  prim_div, 1,-1);
    DEF("=",  prim_num_eq,  2,-1); DEF("<",  prim_num_lt,  2,-1);
    DEF("<=", prim_num_le,  2,-1); DEF(">",  prim_num_gt,  2,-1);
    DEF(">=", prim_num_ge,  2,-1);
    DEF("max",prim_max,1,-1); DEF("min",prim_min,1,-1); DEF("abs",prim_abs,1,1);
    DEF("gcd",prim_gcd,0,-1); DEF("lcm",prim_lcm,0,-1);
    DEF("quotient",prim_quotient,2,2); DEF("remainder",prim_remainder,2,2);
    DEF("truncate-quotient",prim_quotient,2,2); DEF("truncate-remainder",prim_remainder,2,2);
    DEF("truncate/",prim_truncate_div,2,2);
    DEF("square",prim_square,1,1); DEF("exact-integer?",prim_exact_integer_p,1,1);
    DEF("exact-integer-sqrt",prim_exact_integer_sqrt,1,1);
    DEF("rationalize",prim_rationalize,2,2);
    DEF("modulo",prim_modulo,2,2);
    DEF("floor",prim_floor,1,1); DEF("ceiling",prim_ceiling,1,1);
    DEF("truncate",prim_truncate,1,1); DEF("round",prim_round,1,1);
    DEF("exact",prim_exact,1,1); DEF("inexact",prim_inexact,1,1);
    DEF("exact->inexact",prim_inexact,1,1); DEF("inexact->exact",prim_exact,1,1);
    DEF("expt",prim_expt,2,2); DEF("sqrt",prim_sqrt,1,1);
    DEF("exp",prim_exp,1,1); DEF("log",prim_log,1,2);
    DEF("sin",prim_sin,1,1); DEF("cos",prim_cos,1,1); DEF("tan",prim_tan,1,1);
    DEF("asin",prim_asin,1,1); DEF("acos",prim_acos,1,1); DEF("atan",prim_atan,1,2);
    DEF("floor-quotient",prim_floor_quotient,2,2);
    DEF("floor-remainder",prim_floor_remainder,2,2);
    DEF("floor/",prim_floor_div,2,2);
    DEF("numerator",prim_numerator,1,1); DEF("denominator",prim_denominator,1,1);
    DEF("make-rectangular",prim_make_rectangular,2,2);
    DEF("make-polar",prim_make_polar,2,2);
    DEF("real-part",prim_real_part,1,1); DEF("imag-part",prim_imag_part,1,1);
    DEF("magnitude",prim_magnitude,1,1); DEF("angle",prim_angle,1,1);
    DEF("number->string",prim_num_str,1,4); DEF("string->number",prim_str_num,1,2);

    /* Characters */
    DEF("%unassigned-variable",prim_unassigned_variable,1,1);
    DEF("char->integer",prim_char_to_int,1,1); DEF("integer->char",prim_int_to_char,1,1);
    DEF("char-upcase",prim_char_upcase,1,1); DEF("char-downcase",prim_char_downcase,1,1);
    DEF("char-foldcase",prim_char_foldcase,1,1);
    DEF("char-alphabetic?",prim_char_alpha_p,1,1); DEF("char-numeric?",prim_char_numeric_p,1,1);
    DEF("char-whitespace?",prim_char_whitespace_p,1,1);
    DEF("char-upper-case?",prim_char_upper_p,1,1); DEF("char-lower-case?",prim_char_lower_p,1,1);
    DEF("char=?",prim_char_eq,2,-1); DEF("char<?",prim_char_lt,2,-1);
    DEF("char<=?",prim_char_le,2,-1); DEF("char>?",prim_char_gt,2,-1); DEF("char>=?",prim_char_ge,2,-1);
    DEF("char-ci=?",prim_char_ci_eq,2,-1); DEF("char-ci<?",prim_char_ci_lt,2,-1);
    DEF("char-ci<=?",prim_char_ci_le,2,-1); DEF("char-ci>?",prim_char_ci_gt,2,-1); DEF("char-ci>=?",prim_char_ci_ge,2,-1);
    DEF("digit-value",prim_digit_value,1,1);

    /* Strings */
    DEF("make-string",prim_make_string,1,2); DEF("string",prim_string,0,-1);
    DEF("string-length",prim_string_length,1,1); DEF("string-ref",prim_string_ref,2,2);
    DEF("string-copy",prim_string_copy,1,3); DEF("string-append",prim_string_append,0,-1);
    DEF("string->list",prim_string_to_list,1,3); DEF("list->string",prim_list_to_string,1,1);
    DEF("string->vector",prim_string_to_vector,1,3); DEF("vector->string",prim_vector_to_string,1,3);
    DEF("string->symbol",prim_string_to_symbol,1,1); DEF("symbol->string",prim_symbol_to_string,1,1);
    DEF("string=?",prim_string_eq,2,-1); DEF("string<?",prim_string_lt,2,-1);
    DEF("string<=?",prim_string_le,2,-1); DEF("string>?",prim_string_gt,2,-1); DEF("string>=?",prim_string_ge,2,-1);
    DEF("string-ci=?",prim_string_ci_eq,2,-1); DEF("string-ci<?",prim_string_ci_lt,2,-1);
    DEF("string-ci<=?",prim_string_ci_le,2,-1); DEF("string-ci>?",prim_string_ci_gt,2,-1); DEF("string-ci>=?",prim_string_ci_ge,2,-1);
    DEF("string-upcase",prim_string_upcase,1,1); DEF("string-downcase",prim_string_downcase,1,1);
    DEF("string-set!",prim_string_set_bang,3,3); DEF("string-copy!",prim_string_copy_bang,3,5);
    DEF("substring",prim_substring,2,3);
    DEF("string-for-each",prim_string_for_each,2,-1);
    DEF("string-map",prim_string_map,2,-1);
    DEF("string-fill!",prim_string_fill_bang,2,4);
    DEF("string-foldcase",prim_string_foldcase,1,1);
    DEF("write-string",prim_write_string,1,4);
    DEF("string->utf8",prim_string_to_utf8,1,3);
    DEF("utf8->string",prim_utf8_to_string,1,3);

    /* Vectors */
    DEF("vector-append",prim_vector_append,0,-1);
    DEF("make-vector",prim_make_vector,1,2); DEF("vector",prim_vector,0,-1);
    DEF("vector-length",prim_vector_length,1,1); DEF("vector-ref",prim_vector_ref,2,2);
    DEF("vector-set!",prim_vector_set,3,3); DEF("vector->list",prim_vector_to_list,1,3);
    DEF("list->vector",prim_list_to_vector,1,1); DEF("vector-fill!",prim_vector_fill,2,4);
    DEF("vector-copy",prim_vector_copy,1,3);
    DEF("vector-copy!",prim_vector_copy_bang,3,5);
    DEF("%vector-map-c",prim_vector_map,2,-1);   /* vector-map is Scheme (src/core.scm) */
    DEF("vector-for-each",prim_vector_for_each,2,-1);

    /* Bytevectors */
    DEF("make-bytevector",prim_make_bytes,1,2); DEF("bytevector-length",prim_bytes_length,1,1);
    DEF("bytevector-u8-ref",prim_bytes_u8_ref,2,2); DEF("bytevector-u8-set!",prim_bytes_u8_set,3,3);
    DEF("bytevector",prim_bytevector,0,-1);
    DEF("bytevector-copy",prim_bytes_copy,1,3); DEF("bytevector-copy!",prim_bytes_copy_bang,3,5);
    DEF("bytevector-append",prim_bytes_append,0,-1);

    /* I/O */
    DEF("display",prim_display,1,2); DEF("write",prim_write,1,2);
    DEF("newline",prim_newline,0,1); DEF("write-char",prim_write_char,1,2);
    DEF("read",prim_read,0,1); DEF("read-char",prim_read_char,0,1);
    DEF("peek-char",prim_peek_char,0,1); DEF("read-line",prim_read_line,0,1);
    DEF("read-string",prim_read_string,1,2);
    DEF("read-u8",prim_read_u8,0,1); DEF("peek-u8",prim_peek_u8,0,1);
    DEF("read-bytevector",prim_read_bytevector,1,2); DEF("read-bytevector!",prim_read_bytevector_bang,1,4);
    DEF("write-u8",prim_write_u8,1,2); DEF("write-bytevector",prim_write_bytevector,1,4);
    DEF("write-simple",prim_write_simple,1,2);
    DEF("char-ready?",prim_char_ready_p,0,1); DEF("u8-ready?",prim_u8_ready_p,0,1);
    DEF("flush-output-port",prim_flush_output_port,0,1);
    DEF("open-input-string",prim_open_input_string,1,1);
    DEF("open-output-string",prim_open_output_string,0,0);
    DEF("get-output-string",prim_get_output_string,1,1);
    DEF("open-input-bytevector",prim_open_input_bytevector,1,1);
    DEF("open-output-bytevector",prim_open_output_bytevector,0,0);
    DEF("get-output-bytevector",prim_get_output_bytevector,1,1);
    DEF("write-shared",prim_write_shared,1,2);
    DEF("open-input-file",prim_open_input_file,1,1);
    DEF("open-output-file",prim_open_output_file,1,1);
    DEF("open-binary-input-file",prim_open_binary_input_file,1,1);
    DEF("open-binary-output-file",prim_open_binary_output_file,1,1);
    DEF("file-exists?",prim_file_exists_p,1,1);
    DEF("delete-file",prim_delete_file,1,1);
    DEF("call-with-input-file",prim_call_with_input_file,2,2);
    DEF("call-with-output-file",prim_call_with_output_file,2,2);
    DEF("with-input-from-file",prim_with_input_from_file,2,2);
    DEF("with-output-to-file",prim_with_output_to_file,2,2);
    DEF("close-port",prim_close_port,1,1); DEF("close-input-port",prim_close_port,1,1);
    DEF("close-output-port",prim_close_port,1,1);
    DEF("input-port?",prim_input_port_p,1,1); DEF("output-port?",prim_output_port_p,1,1);
    DEF("input-port-open?",prim_input_port_open_p,1,1); DEF("output-port-open?",prim_output_port_open_p,1,1);
    DEF("textual-port?",prim_textual_port_p,1,1); DEF("binary-port?",prim_binary_port_p,1,1);
    DEF("%check-input-port",prim_check_input_port,1,1);
    DEF("%check-output-port",prim_check_output_port,1,1);
    {
        val_t in_check  = env_lookup(env, sym_intern_cstr("%check-input-port"));
        val_t out_check = env_lookup(env, sym_intern_cstr("%check-output-port"));
        PORT_PARAM_IN  = make_port_parameter(env, "current-input-port",  PARAM_PORT_IN,  PORT_STDIN,  in_check);
        PORT_PARAM_OUT = make_port_parameter(env, "current-output-port", PARAM_PORT_OUT, PORT_STDOUT, out_check);
        PORT_PARAM_ERR = make_port_parameter(env, "current-error-port",  PARAM_PORT_ERR, PORT_STDERR, out_check);
    }

    /* Control */
    DEF("%control-depth", prim_control_depth, 0, 0);
    DEF("eval",prim_eval,1,2); DEF("interaction-environment",prim_interaction_env,0,0);
    DEF("environment",prim_environment,0,-1);
    DEF("null-environment",prim_null_environment,1,1);
    DEF("scheme-report-environment",prim_report_environment,1,1);
    DEF("apply",prim_apply,2,-1);
    /* for-each, map and vector-map are Scheme (src/core.scm) */
    DEF("not",prim_not,1,1);
    DEF("force",prim_force,1,1); DEF("make-promise",prim_make_promise,1,1);
    DEF("%delay-promise",prim_delay_promise,1,1); DEF("%delay-force-promise",prim_delay_force_promise,1,1);
    DEF("error",prim_error,1,-1); DEF("raise",prim_raise,1,1); DEF("%raise-deferred-error",prim_raise_deferred_error,1,1);
    DEF("raise-continuable",prim_raise_continuable,1,1);
    DEF("error-message",prim_error_message,1,1);   /* curry's older name */
    DEF("error-object-message",prim_error_message,1,1);
    DEF("error-object?",prim_error_object_p,1,1);
    DEF("error-object-irritants",prim_error_irritants,1,1);
    DEF("read-error?",prim_read_error_p,1,1); DEF("file-error?",prim_file_error_p,1,1);
    DEF("with-exception-handler",prim_with_exception_handler,2,2);
    DEF("%wind-push",             prim_wind_push,              2,2);
    DEF("%wind-pop",              prim_wind_pop,               1,1);
    /* dynamic-wind is Scheme (src/core.scm) */
    DEF("call-with-port",         prim_call_with_port,         2,2);
    DEF("values",prim_values,0,-1);
    DEF("call-with-values",prim_call_with_values,2,2);
    DEF("call-with-current-continuation",prim_call_cc,1,1);
    DEF("call/cc",prim_call_cc,1,1);
    DEF("boolean=?",prim_boolean_eq,2,-1); DEF("symbol=?",prim_symbol_eq,2,-1);

    /* Parameters */
    DEF("make-parameter", prim_make_parameter, 1,2);

    /* Internal record helpers */
    DEF("%record-ctor",   prim_record_ctor, 1,-1);
    DEF("%record-ctor-apply", prim_record_ctor_apply, 2,2);
    DEF("%record-pred?",  prim_record_pred, 2,2);
    DEF("%record-ref",    prim_record_ref,  2,3);
    DEF("%record-set!",   prim_record_set,  3,4);
    DEF("%make-record-type", prim_make_record_type, 2,3);
    DEF("%rtd-set-constructor!",   prim_rtd_set_constructor,     2,2);
    DEF("%rtd-set-predicate!",     prim_rtd_set_predicate,       2,2);
    DEF("%rtd-set-accessor!",      prim_rtd_set_accessor,        3,3);
    DEF("%rtd-set-mutator!",       prim_rtd_set_mutator,         3,3);
    DEF("%indexed-pairs",          prim_indexed_pairs,           1,1);

    /* Universal object introspection (backs (srfi 279)) */
    DEF("%object-id",         prim_object_id,          1,1);
    DEF("%object-size",       prim_object_size,        1,1);

    /* Misc */
    DEF("load",       prim_load,    1,1);
    DEF("exit",       prim_exit,    0,1);
    DEF("quit",       prim_exit,    0,1);   /* curry's name */
    DEF("emergency-exit",prim_emergency_exit,0,1);
    DEF("get-environment-variable", prim_get_env_var,  1,1);
    DEF("get-environment-variables",prim_get_env_vars, 0,0);
    DEF("current-second",      prim_current_second,      0,0);
    DEF("current-jiffy",       prim_current_jiffy,       0,0);
    DEF("jiffies-per-second",  prim_jiffies_per_second,  0,0);
    DEF("features",                    prim_features,               0,0);
    DEF("eof-object", prim_eof_object, 0,0);

    /* Constants */
    env_define(env, sym_intern_cstr("#t"),    V_TRUE);
    env_define(env, sym_intern_cstr("#f"),    V_FALSE);
    env_define(env, sym_intern_cstr("else"),  V_TRUE);   /* for cond/case */

    env_define(env, sym_intern_cstr("+inf.0"),num_make_float(1.0/0.0));
    env_define(env, sym_intern_cstr("-inf.0"),num_make_float(-1.0/0.0));
    env_define(env, sym_intern_cstr("+nan.0"),num_make_float(0.0/0.0));

    /* Multivectors — Clifford algebra Cl(p,q,r) */
    extern void mv_register_builtins(val_t env);
    mv_register_builtins(env);

    /* Condition system */
    extern void condition_register_builtins(val_t env);
    condition_register_builtins(env);

#ifdef BUILD_FFI
    /* FFI */
    extern void ffi_register_builtins(val_t env);
    ffi_register_builtins(env);
#else
    /* Without the FFI, (curry ffi) and the libraries built on it still import,
     * so their parts that need no C library work ((curry graphviz) writes DOT
     * text). Their first foreign call reached an unbound %ffi- name, and the
     * error named it with the macro's renaming suffix ("%ffi-tensor-ptr3",
     * #786). Each name is defined to say what is missing instead. */
    static const char *const no_ffi_names[] = {
        "%ffi-load", "%ffi-make-fn", "%ffi-call", "%ffi-make-fn-variadic",
        "%ffi-call-variadic", "%ffi-make-callback", "%ffi-callback-ptr",
        "%ffi-callback-free!", "%ffi-make-struct-type", "%ffi-struct-size",
        "%ffi-struct-make", "%ffi-struct-ref", "%ffi-struct-set!",
        "%ffi-make-cptr", "%ffi-cptr-address", "%ffi-matrix-ptr",
        "%ffi-matrix-unpin", "%ffi-tensor-ptr", "%ffi-tensor-unpin",
        "%ffi-bytevector-ptr", "%ffi-bytevector-unpin", "%ffi-peek-bytes",
    };
    for (size_t i = 0; i < sizeof no_ffi_names / sizeof no_ffi_names[0]; i++)
        DEF(no_ffi_names[i], prim_no_ffi, 0, -1);
    /* The predicates are core names that libraries call on any value
     * ((curry zeromq)'s zmq-context? calls c-ptr?): no value is a C pointer,
     * library or the like here, so #f. */
    static const char *const no_ffi_preds[] = {
        "c-ptr?", "foreign-lib?", "foreign-fn?", "foreign-callback?", "ffi-struct-type?",
    };
    for (size_t i = 0; i < sizeof no_ffi_preds / sizeof no_ffi_preds[0]; i++)
        DEF(no_ffi_preds[i], prim_no_ffi_pred, 1, 1);
    DEF("foreign-lib-path", prim_no_ffi, 1, 1);
#endif

    /* Matrices, tensors, and spinors */
    extern void mat_register_builtins(val_t env);
    mat_register_builtins(env);
    extern void spinor_register_builtins(val_t env);
    spinor_register_builtins(env);

    /* syntax-rules keyword */
    syntax_rules_register(env);
    syntax_case_register(env);
    expand_register(env);

    builtins_curry_register(env);
    builtins_r7rs_register(env);
    builtins_r6rs_register(env);
    builtins_srfi_register(env);

    /* Number theory (GMP-only; always built) */
    builtins_numtheory_register(env);

    mpfr_num_init();

    /* ---- Foreign-language procedure aliases (Akkadian and any other
     * registered language pack — see lang_registry.h) ---- */
    /* For each registered procedure entry, look up the English binding
     * and register every foreign written form pointing to the same
     * value. This must run LAST in builtins_register() — every other
     * registration call above (condition_register_builtins,
     * builtins_numtheory_register, mv/ffi/mat/spinor_register_builtins,
     * syntax_rules_register, builtins_curry_register, the MPFR block)
     * defines names this loop looks up; running the loop any earlier
     * silently drops aliases for whatever hasn't been registered yet
     * (env_lookup_or_false just returns false and the alias is skipped,
     * no error). This bit us once already for a stray syntax-rules entry
     * (commit 31c71a9) and would otherwise silently drop every
     * numtheory/condition alias too. */
    {
        int n = lang_pr_count();
        for (int idx = 0; idx < n; idx++) {
            val_t eng;
            val_t forms[LANG_PR_MAX_FORMS];
            int nforms;
            if (!lang_pr_at(idx, &eng, forms, &nforms)) continue;
            val_t v = env_lookup_or_false(env, eng);
            if (vis_false(v)) continue;
            for (int f = 0; f < nforms; f++) env_define(env, forms[f], v);
        }
    }

    /* Snapshot the arithmetic operator names the LLVM JIT open-codes
     * (issue #118) -- must run LAST, after every one of them is
     * guaranteed bound to its real builtin value by everything above. */
    jit_arith_snapshot_init();
}
