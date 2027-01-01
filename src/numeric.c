#include "numeric.h"
#include "object.h"
#include "gc.h"
#include "eval.h"
#include "symbol.h"
#include "symbolic.h"
#include "quantum.h"
#include "surreal.h"
#include "port.h"
#include "multivec.h"
#include "mpfr_num.h"
#include "builtins.h"   /* type_of_val */

/* The type name of a value that is not the number an operation needs, for its
 * error message (#938). */
static const char *num_type_name(val_t v) {
    val_t tn = type_of_val(v);
    return vis_symbol(tn) ? as_sym(tn)->data : "unknown";
}
#include <limits.h>
#include <math.h>
#include <string.h>
#include <stdlib.h>
#include <assert.h>
#include <stdio.h>
#include <ctype.h>
#include <complex.h>
#include <float.h>
#undef I          /* the unit macro would shadow a variable named I */
#undef complex

/* Global: current display notation — 0 = decimal, else a Scheme symbol value */
val_t g_number_notation = 0;

/* ---- Helpers ---- */

/* The digits follow the struct, so it must end on a limb boundary. */
_Static_assert(sizeof(Bignum) % _Alignof(mp_limb_t) == 0, "Bignum limbs misaligned");
_Static_assert(sizeof(Rational) % _Alignof(mp_limb_t) == 0, "Rational limbs misaligned");

/* A bignum with room for n limbs after the struct (object.h). */
static Bignum *bignum_alloc(size_t n) {
    if (n > (SIZE_MAX - sizeof(Bignum)) / sizeof(mp_limb_t))
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "bignum too large");
    Bignum *b = (Bignum *)gc_alloc_atomic(sizeof(Bignum) + n * sizeof(mp_limb_t));
    b->hdr.type  = T_BIGNUM;
    b->hdr.flags = 0;
    return b;
}

/* A read-only mpz over n limbs at d, copied from z (mpz_size(z) == n). */
static void mpz_copy_into(mpz_t dst, mp_limb_t *d, const mpz_t z) {
    size_t n = mpz_size(z);
    if (n) memcpy(d, mpz_limbs_read(z), n * sizeof *d);
    mpz_roinit_n(dst, d, mpz_sgn(z) < 0 ? -(mp_size_t)n : (mp_size_t)n);
}

val_t make_big_from_mpz(mpz_t z) {
    /* If it fits in a fixnum, return that instead */
    if (mpz_fits_slong_p(z)) {
        long n = mpz_get_si(z);
        if (in_fixnum_range(n)) return vfix(n);
    }
    Bignum *b = bignum_alloc(mpz_size(z));
    mpz_copy_into(b->z, (mp_limb_t *)(b + 1), z);
    return vptr(b);
}

static val_t make_rat_from_mpq(mpq_t q) {
    mpq_canonicalize(q);
    /* If denominator is 1, return exact integer */
    if (mpz_cmp_ui(mpq_denref(q), 1) == 0)
        return make_big_from_mpz(mpq_numref(q));
    size_t nn = mpz_size(mpq_numref(q)), nd = mpz_size(mpq_denref(q));
    if (nn > (SIZE_MAX - sizeof(Rational)) / sizeof(mp_limb_t) - nd)
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "rational too large");
    Rational *r = (Rational *)gc_alloc_atomic(sizeof(Rational) + (nn + nd) * sizeof(mp_limb_t));
    r->hdr.type  = T_RATIONAL;
    r->hdr.flags = 0;
    mp_limb_t *d = (mp_limb_t *)(r + 1);
    mpz_copy_into(mpq_numref(r->q), d, mpq_numref(q));
    mpz_copy_into(mpq_denref(r->q), d + nn, mpq_denref(q));
    return vptr(r);
}

/* Coerce any number to mpz (exact integer required) */
void num_check_bits(double bits, const char *who) {
    if (!(bits <= NUM_MAX_BITS))
        scm_raise_code(EC_INDEX_OUT_OF_RANGE, "%s: result too large", who);
}

/* Size in bits of an exact number; for a ratio, of its larger part. */
static double exact_bits(val_t v) {
    if (vis_fixnum(v)) {
        intptr_t n = vunfix(v);
        uint64_t m = n < 0 ? -(uint64_t)n : (uint64_t)n;
        return m ? 64 - __builtin_clzll(m) : 1;
    }
    if (vis_bignum(v)) return (double)mpz_sizeinbase(as_big(v)->z, 2);
    if (vis_rational(v)) {
        size_t a = mpz_sizeinbase(mpq_numref(as_rat(v)->q), 2);
        size_t b = mpz_sizeinbase(mpq_denref(as_rat(v)->q), 2);
        return (double)(a > b ? a : b);
    }
    return 0;
}

/* Before a product, or a sum of ratios, whose parts can be as long as both operands' together.
 * An upper bound: where the result reduces ((* 1/h h), (lcm h h)) it may refuse operands of
 * more than 2^30 bits whose result would have fitted. */
static void check_product(val_t a, val_t b, const char *who) {
    num_check_bits(exact_bits(a) + exact_bits(b) - 1, who);
}

/* log2 |z|, -inf for zero. */
static double mpz_log2_abs(const mpz_t z) {
    long ex;
    double m = mpz_get_d_2exp(&ex, z);
    return log2(fabs(m)) + (double)ex;
}

/* Before (expt base e), e > 0: the result has about e * log2|base| bits. Nothing to
 * refuse for 0, 1 and -1, whose powers stay small however large e is. */
static void check_power(val_t base, long e) {
    double lg;
    if (vis_fixnum(base))      lg = log2(fabs((double)vunfix(base)));
    else if (vis_bignum(base)) lg = mpz_log2_abs(as_big(base)->z);
    else {
        double a = mpz_log2_abs(mpq_numref(as_rat(base)->q));
        double b = mpz_log2_abs(mpq_denref(as_rat(base)->q));
        lg = a > b ? a : b;
    }
    if (lg > 0) num_check_bits(lg * (double)e + 1, "expt");
}

static void to_mpz(mpz_t out, val_t v) {
    if (vis_fixnum(v)) { mpz_set_si(out, vunfix(v)); return; }
    if (vis_bignum(v)) { mpz_set(out, as_big(v)->z); return; }
    if (vis_flonum(v) || vis_complex(v) || vis_rational(v))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "exact integer required, got %s",
                       vis_rational(v) ? "a rational" :
                       vis_flonum(v) ? "an inexact real" : "a complex number");
    scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "exact integer required, got a value of type %s",
                   num_type_name(v));
}

/* ---- Exact integer arithmetic without temporaries ----
 *
 * Bignum +, - and * read their operands in place (a bignum's own read-only
 * mpz, or a fixnum as one limb on the caller's stack) and write the result
 * straight into the new object with GMP's mpn functions, which take their
 * sizes from the caller and never allocate the result. The object is made
 * for the largest result the operation can give; unused high limbs stay in
 * it. Before this, each operation made a malloc'd copy of both operands, a
 * malloc'd result, and a copy of that into the object. */

_Static_assert(sizeof(mp_limb_t) >= sizeof(intptr_t), "a fixnum must fit in one limb");
_Static_assert(GMP_NUMB_BITS == 64 && GMP_NAIL_BITS == 0, "64-bit limbs without nails (mul_fix)");

/* A magnitude and sign to read. Not to be copied: d may point at one. */
typedef struct { const mp_limb_t *d; mp_size_t n; int neg; mp_limb_t one; } ZView;

static void zview(ZView *v, val_t x) {
    if (vis_fixnum(x)) {
        intptr_t i = vunfix(x);
        v->neg = i < 0;
        v->one = i < 0 ? (mp_limb_t)(0 - (uintptr_t)i) : (mp_limb_t)i;
        v->d   = &v->one;
        v->n   = i != 0;
    } else if (vis_bignum(x)) {
        mpz_srcptr z = as_big(x)->z;
        v->d   = mpz_limbs_read(z);
        v->n   = (mp_size_t)mpz_size(z);
        v->neg = mpz_sgn(z) < 0;
    } else {
        mpz_t t; mpz_init(t);
        to_mpz(t, x);                      /* raises: not an exact integer */
        mpz_clear(t);
    }
}

/* The bignum b holds a magnitude of n limbs (high ones may be zero) with
 * sign neg: return a fixnum if it fits, else b set up read-only over its
 * digits. b has room for at least n limbs. */
static val_t finish_big(Bignum *b, mp_size_t n, int neg) {
    mp_limb_t *d = (mp_limb_t *)(b + 1);
    while (n > 0 && d[n - 1] == 0) n--;
    if (n == 0) return vfix(0);
    if (n == 1) {
        mp_limb_t m = d[0];
        if (!neg && m <= (mp_limb_t)FIXNUM_MAX) return vfix((intptr_t)m);
        if (neg && m <= (mp_limb_t)FIXNUM_MAX + 1) return vfix(-(intptr_t)(m - 1) - 1);
    }
    mpz_roinit_n(b->z, d, neg ? -n : n);
    return vptr(b);
}

/* x + y, with y's sign flipped if flip. */
static val_t add_views(const ZView *x, const ZView *y, int flip) {
    const ZView *p = x, *q = y;
    int pneg = x->neg, qneg = y->neg ^ flip;
    if (p->n < q->n) { const ZView *t = p; p = q; q = t; int s = pneg; pneg = qneg; qneg = s; }
    if (pneg == qneg) {                    /* |p| + |q| */
        Bignum *b = bignum_alloc((size_t)p->n + 1);
        mp_limb_t *d = (mp_limb_t *)(b + 1);
        mp_limb_t c = 0;
        if (q->n) c = mpn_add(d, p->d, p->n, q->d, q->n);
        else if (p->n) memcpy(d, p->d, (size_t)p->n * sizeof *d);
        d[p->n] = c;
        return finish_big(b, p->n + 1, pneg);
    }
    /* Different signs: the larger magnitude less the smaller. p->n >= q->n,
     * and a longer operand has the larger magnitude (both are normalised). */
    int cmp = p->n != q->n ? 1 : (p->n ? mpn_cmp(p->d, q->d, p->n) : 0);
    if (cmp == 0) return vfix(0);
    if (cmp < 0) { const ZView *t = p; p = q; q = t; int s = pneg; pneg = qneg; qneg = s; }
    Bignum *b = bignum_alloc((size_t)p->n);
    mp_limb_t *d = (mp_limb_t *)(b + 1);
    if (q->n) mpn_sub(d, p->d, p->n, q->d, q->n);
    else memcpy(d, p->d, (size_t)p->n * sizeof *d);
    return finish_big(b, p->n, pneg);
}

static val_t mul_views(const ZView *x, const ZView *y) {
    if (x->n == 0 || y->n == 0) return vfix(0);
    const ZView *p = x, *q = y;
    if (p->n < q->n) { const ZView *t = p; p = q; q = t; }
    Bignum *b = bignum_alloc((size_t)p->n + (size_t)q->n);
    mp_limb_t *d = (mp_limb_t *)(b + 1);
    if (p->d == q->d && p->n == q->n) mpn_sqr(d, p->d, p->n);
    else mpn_mul(d, p->d, p->n, q->d, q->n);
    return finish_big(b, p->n + q->n, x->neg != y->neg);
}

/* Coerce any (real) number to mpq */
static void to_mpq(mpq_t out, val_t v) {
    if (vis_fixnum(v))   { mpq_set_si(out, vunfix(v), 1); return; }
    if (vis_bignum(v))   { mpq_set_z(out, as_big(v)->z);  return; }
    if (vis_rational(v)) { mpq_set(out, as_rat(v)->q);    return; }
    if (vis_flonum(v) || vis_complex(v))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "exact rational required, got %s",
                       vis_flonum(v) ? "an inexact real" : "a complex number");
    scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "exact rational required, got a value of type %s",
                   num_type_name(v));
}

/* ---- Constructors ---- */

void num_init(void) { /* number objects hold their own digits: nothing to set up */ }

val_t num_make_bignum_i(long n) {
    if (in_fixnum_range(n)) return vfix(n);
    /* Outside the fixnum range but within a long: one limb (limbs are at
     * least as wide as long). */
    Bignum *b = bignum_alloc(1);
    mp_limb_t *d = (mp_limb_t *)(b + 1);
    d[0] = n < 0 ? -(mp_limb_t)(unsigned long)n : (mp_limb_t)n;
    mpz_roinit_n(b->z, d, n < 0 ? -1 : 1);
    return vptr(b);
}

/* The next four do not go through long, which has 32 bits on a 32-bit system. */
static val_t make_u64_signed(uint64_t magnitude, bool negative) {
    mpz_t z;
    mpz_init(z);
    mpz_import(z, 1, -1, sizeof magnitude, 0, 0, &magnitude);
    if (negative) mpz_neg(z, z);
    val_t v = make_big_from_mpz(z);
    mpz_clear(z);
    return v;
}
val_t num_make_u64(uint64_t n) {
    if (n <= (uint64_t)FIXNUM_MAX) return vfix((intptr_t)n);
    return make_u64_signed(n, false);
}
val_t num_make_i64(int64_t n) {
    if (n >= FIXNUM_MIN && n <= FIXNUM_MAX) return vfix((intptr_t)n);
    return n < 0 ? make_u64_signed(-(uint64_t)n, true) : make_u64_signed((uint64_t)n, false);
}

/* The absolute value of a bignum; false if it does not fit. */
static bool big_magnitude(val_t v, uint64_t *out) {
    if (!vis_bignum(v) || mpz_sizeinbase(as_big(v)->z, 2) > 64) return false;
    *out = 0;
    mpz_export(out, NULL, -1, sizeof *out, 0, 0, as_big(v)->z);
    return true;
}
bool num_to_i64(val_t v, int64_t *out) {
    uint64_t m;
    if (vis_fixnum(v)) { *out = vunfix(v); return true; }
    if (!big_magnitude(v, &m)) return false;
    bool negative = mpz_sgn(as_big(v)->z) < 0;
    if (m > (uint64_t)INT64_MAX + negative) return false;
    *out = negative ? -(int64_t)(m - 1) - 1 : (int64_t)m;
    return true;
}
bool num_to_u64(val_t v, uint64_t *out) {
    if (vis_fixnum(v)) { *out = (uint64_t)vunfix(v); return vunfix(v) >= 0; }
    return big_magnitude(v, out) && mpz_sgn(as_big(v)->z) >= 0;
}

/* The integer written in `s` in `base`, or #f if GMP does not accept the text.
 * A leading '+' is dropped first: GMP takes '-' but not '+', and a signed
 * number too big for strtol arrives here. Failure used to leave the value 0,
 * so "+100000000000000000000" was read as 0. */
val_t num_make_bignum_str(const char *s, int base) {
    if (*s == '+') s++;
    mpz_t z;
    if (mpz_init_set_str(z, s, base) != 0) {
        mpz_clear(z);
        return V_FALSE;
    }
    val_t r = make_big_from_mpz(z);
    mpz_clear(z);
    return r;
}

val_t num_make_rational(val_t num, val_t den) {
    mpq_t q;
    mpq_init(q);
    mpz_t n, d;
    mpz_init(n); mpz_init(d);
    to_mpz(n, num);
    to_mpz(d, den);
    /* mpq canonicalization divides by the denominator: SIGFPE for zero. */
    if (mpz_sgn(d) == 0) {
        mpq_clear(q); mpz_clear(n); mpz_clear(d);
        scm_raise_code(EC_DIVISION_BY_ZERO, "ratio with a zero denominator");
    }
    mpq_set_num(q, n);
    mpq_set_den(q, d);
    val_t result = make_rat_from_mpq(q);
    mpq_clear(q); mpz_clear(n); mpz_clear(d);
    return result;
}

val_t num_make_float(double d) {
    Flonum *f = (Flonum *)gc_alloc_flonum(sizeof(Flonum));
    f->value = d;
    return vptr(f);
}

val_t num_make_complex(val_t real, val_t imag) {
    if (vis_false(imag) || (vis_fixnum(imag) && vunfix(imag) == 0))
        return real;
    Complex *c = CURRY_NEW(Complex);
    c->hdr.type  = T_COMPLEX;
    c->hdr.flags = 0;
    c->real = real;
    c->imag = imag;
    return vptr(c);
}

val_t num_make_quat(double a, double b, double c, double d) {
    Quaternion *q = CURRY_NEW_ATOM(Quaternion);
    q->hdr.type  = T_QUATERNION;
    q->hdr.flags = 0;
    q->a = a; q->b = b; q->c = c; q->d = d;
    return vptr(q);
}

val_t num_make_oct(const double e[8]) {
    Octonion *o = CURRY_NEW_ATOM(Octonion);
    o->hdr.type  = T_OCTONION;
    o->hdr.flags = 0;
    memcpy(o->e, e, 8 * sizeof(double));
    return vptr(o);
}

val_t num_make_tuple(int type, uint32_t n, val_t *data) {
    Tuple *t = CURRY_NEW_FLEX(Tuple, n);
    t->hdr.type  = (uint32_t)type;
    t->hdr.flags = 0;
    t->len       = n;
    for (uint32_t i = 0; i < n; i++) t->data[i] = data[i];
    return vptr(t);
}

/* ---- Coercions ---- */

/* GMP's mpz_get_d and mpq_get_d truncate toward zero; R7RS wants the
 * closest double (#310), ties to even.
 *
 * Returns a * 2^exp2 correctly rounded, for a > 0. `sticky` says the true
 * value has further nonzero bits below a's lowest bit (a rational's
 * division remainder). Rounds to 53 significant bits, fewer when the
 * result lands in the subnormal range, so the final ldexp is exact and
 * never rounds a second time. */
static double mpz_round_ldexp(const mpz_t a, bool sticky, long exp2) {
    long bits = (long)mpz_sizeinbase(a, 2);
    long lead = bits - 1 + exp2;                 /* exponent of the top bit */
    long keep = (lead >= -1022) ? 53 : 53 - (-1022 - lead);
    if (keep < 0) return 0.0;                    /* below half the smallest subnormal */
    long shift = bits - keep;
    if (shift <= 0) return ldexp(mpz_get_d(a), (int)exp2);   /* already exact */
    mpz_t m;
    mpz_init(m);
    mpz_tdiv_q_2exp(m, a, (unsigned long)shift);
    bool half = mpz_tstbit(a, (unsigned long)(shift - 1)) != 0;
    if (!sticky && shift > 1) sticky = mpz_scan1(a, 0) < (unsigned long)(shift - 1);
    if (half && (sticky || mpz_odd_p(m))) mpz_add_ui(m, m, 1);
    double r = mpz_get_d(m);                     /* at most 2^53: exact */
    mpz_clear(m);
    long e = shift + exp2;
    if (e > 4000) e = 4000;                      /* ldexp overflows to inf either way */
    if (e < -4000) e = -4000;
    return ldexp(r, (int)e);
}

static double mpz_to_double_nearest(const mpz_t z) {
    int sign = mpz_sgn(z);
    if (sign == 0) return 0.0;
    mpz_t a;
    mpz_init(a);
    mpz_abs(a, z);
    double r = mpz_round_ldexp(a, false, 0);
    mpz_clear(a);
    return sign < 0 ? -r : r;
}

static double mpq_to_double_nearest(const mpq_t q) {
    int sign = mpq_sgn(q);
    if (sign == 0) return 0.0;
    mpz_t n, d, quo, rem;
    mpz_inits(n, d, quo, rem, NULL);
    mpz_abs(n, mpq_numref(q));
    mpz_set(d, mpq_denref(q));
    /* Scale so the integer quotient has 63-65 bits: enough to round to 53
     * (or fewer, for a subnormal) with the remainder as the sticky bit. */
    long k = 64 - ((long)mpz_sizeinbase(n, 2) - (long)mpz_sizeinbase(d, 2));
    if (k >= 0) mpz_mul_2exp(n, n, (unsigned long)k);
    else        mpz_mul_2exp(d, d, (unsigned long)(-k));
    mpz_tdiv_qr(quo, rem, n, d);
    double r = mpz_round_ldexp(quo, mpz_sgn(rem) != 0, -k);
    mpz_clears(n, d, quo, rem, NULL);
    return sign < 0 ? -r : r;
}


double num_to_double(val_t v) {
    if (vis_fixnum(v))   return (double)vunfix(v);
    if (vis_flonum(v))   return vfloat(v);
    if (vis_bignum(v))   return mpz_to_double_nearest(as_big(v)->z);
    if (vis_rational(v)) return mpq_to_double_nearest(as_rat(v)->q);
    if (vis_complex(v)) {  /* drop imag; the real part may be complex, nested deeply */
        check_c_stack_depth("number");
        return num_to_double(as_cpx(v)->real);
    }
    if (vis_surreal(v))  return sur_to_double(v);
    if (vis_mpfr(v))     return mpfr_to_double(v);
    if (vis_number(v))   /* a quaternion, an octonion: a number, but not a real one */
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT,
                       "a real number is required, got a value of type %s", num_type_name(v));
    scm_raise_code(EC_WRONG_TYPE_ARGUMENT,
                   "not a number: a value of type %s", num_type_name(v));
}

long num_to_long(val_t v) {
    if (vis_fixnum(v)) return vunfix(v);
    if (vis_bignum(v)) return mpz_get_si(as_big(v)->z);
    scm_raise(V_FALSE, "not an exact integer: #<non-numeric>");
}

val_t num_inexact(val_t v) {
    if (vis_flonum(v)) return v;
    /* Quaternions, octonions and multivectors hold doubles: already inexact.
     * They went to num_to_double below, which has no value for them, and
     * (inexact q) and #i1+1k raised "not a number" (#534). */
    if (vis_quat(v) || vis_oct(v) || vis_mv(v)) return v;
    if (vis_symbolic(v)) return sx_inexact(v);
    /* Each part: (inexact 1+2i) is 1.0+2.0i, not the real part alone (#386). */
    if (vis_complex(v)) {
        check_c_stack_depth("numeric");    /* make-rectangular accepts complex parts */
        return num_make_complex(num_inexact(as_cpx(v)->real), num_inexact(as_cpx(v)->imag));
    }
    if (vis_mpfr(v)) return v;
    if (vis_surreal(v)) {            /* each coefficient; the ε part must survive (#438) */
        int n = sur_nterms(v);
        val_t *exps   = (val_t *)gc_alloc_scratch((size_t)(n ? n : 1) * sizeof(val_t));
        val_t *coeffs = (val_t *)gc_alloc_scratch((size_t)(n ? n : 1) * sizeof(val_t));
        for (int i = 0; i < n; i++) { exps[i] = sur_term_exp(v, i); coeffs[i] = num_inexact(sur_term_coeff(v, i)); }
        return sur_make(n, exps, coeffs);
    }
    if (tl_mpfr_prec > 53)
        return mpfr_coerce(v, tl_mpfr_prec);
    return num_make_float(num_to_double(v));
}

val_t num_exact(val_t v) {
    if (vis_symbolic(v)) return sx_exact(v);
    /* Each part: (exact 1.5+2.5i) is 3/2+5/2i, not left as it was (#386). */
    if (vis_complex(v)) {
        check_c_stack_depth("numeric");
        return num_make_complex(num_exact(as_cpx(v)->real), num_exact(as_cpx(v)->imag));
    }
    if (vis_mpfr(v)) return mpfr_to_exact(v);
    if (!vis_flonum(v)) return v;
    double d = vfloat(v);
    /* mpq_set_d raises SIGFPE on NaN and infinity, which kills the process
     * instead of raising a catchable error. */
    if (!isfinite(d))
        scm_raise(V_FALSE, "exact: no exact representation for %s",
                  isnan(d) ? "+nan.0" : d > 0 ? "+inf.0" : "-inf.0");
    /* Convert double to exact rational via GMP */
    mpq_t q;
    mpq_init(q);
    mpq_set_d(q, d);
    val_t r = make_rat_from_mpq(q);
    mpq_clear(q);
    return r;
}

/* ---- Predicates ---- */

bool num_is_zero(val_t v) {
    if (vis_fixnum(v))   return vunfix(v) == 0;
    if (vis_flonum(v))   return vfloat(v) == 0.0;
    if (vis_bignum(v))   return mpz_sgn(as_big(v)->z) == 0;
    if (vis_rational(v)) return mpq_sgn(as_rat(v)->q) == 0;
    if (vis_complex(v)) {  /* parts may be complex (make-rectangular), nested deeply */
        check_c_stack_depth("number"); return num_is_zero(as_cpx(v)->real) && num_is_zero(as_cpx(v)->imag); }
    if (vis_quat(v))    { Quaternion *q = as_quat(v); return q->a==0.0 && q->b==0.0 && q->c==0.0 && q->d==0.0; }
    if (vis_oct(v))     { const double *e = as_oct(v)->e; for (int i = 0; i < 8; i++) if (e[i] != 0.0) return false; return true; }
    if (vis_surreal(v))  return sur_is_zero(v);
    if (vis_mpfr(v))     return mpfr_is_zero(v);
    return false;
}

bool num_is_one(val_t v) {
    if (vis_fixnum(v))   return vunfix(v) == 1;
    if (vis_flonum(v))   return vfloat(v) == 1.0;
    if (vis_bignum(v))   return mpz_cmp_si(as_big(v)->z, 1) == 0;
    if (vis_rational(v)) return mpq_cmp_si(as_rat(v)->q, 1, 1) == 0;
    if (vis_complex(v)) {
        check_c_stack_depth("number"); return num_is_one(as_cpx(v)->real) && num_is_zero(as_cpx(v)->imag); }
    if (vis_quat(v))    { Quaternion *q = as_quat(v); return q->a==1.0 && q->b==0.0 && q->c==0.0 && q->d==0.0; }
    if (vis_oct(v))     { const double *e = as_oct(v)->e; if (e[0] != 1.0) return false; for (int i = 1; i < 8; i++) if (e[i] != 0.0) return false; return true; }
    return false;
}

bool num_is_positive(val_t v) {
    if (vis_fixnum(v))   return vunfix(v) > 0;
    if (vis_flonum(v))   return vfloat(v) > 0.0;
    if (vis_bignum(v))   return mpz_sgn(as_big(v)->z) > 0;
    if (vis_rational(v)) return mpq_sgn(as_rat(v)->q) > 0;
    if (vis_surreal(v))  return sur_is_positive(v);
    if (vis_mpfr(v))     return mpfr_is_positive(v);
    return false;
}

bool num_is_negative(val_t v) {
    if (vis_fixnum(v))   return vunfix(v) < 0;
    if (vis_flonum(v))   return vfloat(v) < 0.0;
    if (vis_bignum(v))   return mpz_sgn(as_big(v)->z) < 0;
    if (vis_rational(v)) return mpq_sgn(as_rat(v)->q) < 0;
    if (vis_surreal(v))  return sur_is_negative(v);
    if (vis_mpfr(v))     return mpfr_is_negative(v);
    return false;
}

/* finite?/infinite?/nan? for the components of a complex, quaternion or
 * octonion: a finite number has every component finite; an infinite or NaN
 * one has at least one such component (R7RS: (infinite? 3.0+inf.0i) is #t). */
static bool num_components_all_finite(val_t v) {
    if (vis_complex(v)) {
        check_c_stack_depth("number"); return num_is_finite(as_cpx(v)->real) && num_is_finite(as_cpx(v)->imag); }
    if (vis_quat(v)) {
        Quaternion *q = as_quat(v);
        return isfinite(q->a) && isfinite(q->b) && isfinite(q->c) && isfinite(q->d);
    }
    Octonion *o = as_oct(v);
    for (int i = 0; i < 8; i++) if (!isfinite(o->e[i])) return false;
    return true;
}
static bool num_components_any(val_t v, int (*test)(double)) {
    if (vis_complex(v)) {
        Complex *c = as_cpx(v);
        return (vis_flonum(c->real) && test(vfloat(c->real))) ||
               (vis_flonum(c->imag) && test(vfloat(c->imag)));
    }
    if (vis_quat(v)) {
        Quaternion *q = as_quat(v);
        return test(q->a) || test(q->b) || test(q->c) || test(q->d);
    }
    Octonion *o = as_oct(v);
    for (int i = 0; i < 8; i++) if (test(o->e[i])) return true;
    return false;
}
static int dbl_isinf(double d) { return isinf(d); }
static int dbl_isnan(double d) { return isnan(d); }
#define NUM_MULTI_COMPONENT(v) (vis_complex(v) || vis_quat(v) || vis_oct(v))

bool num_is_finite(val_t v)   {
    if (NUM_MULTI_COMPONENT(v)) return num_components_all_finite(v);
    if (vis_surreal(v)) return sur_finite_p(v);
    if (vis_mpfr(v))    return !mpfr_is_nan(v) && !mpfr_is_inf(v);
    return !vis_flonum(v) || isfinite(vfloat(v));
}

bool num_is_infinite(val_t v) {
    if (NUM_MULTI_COMPONENT(v)) return num_components_any(v, dbl_isinf);
    if (vis_surreal(v)) return sur_infinite_p(v);
    if (vis_mpfr(v))    return mpfr_is_inf(v);
    return vis_flonum(v) && isinf(vfloat(v));
}

bool num_is_nan(val_t v)      {
    if (NUM_MULTI_COMPONENT(v)) return num_components_any(v, dbl_isnan);
    if (vis_mpfr(v)) return mpfr_is_nan(v);
    return vis_flonum(v) && isnan(vfloat(v));
}

/* R7RS real?: a number with no imaginary part. complex?, quaternion and
 * octonion values are not real (a normalized complex with an exact zero
 * imaginary part is already a plain real). */
/* What a complex number may hold as its real or imaginary part (#513): a
 * plain real, a symbolic value assumed real, or a surreal whose
 * coefficients are plain reals. Not a complex number, and not a surreal
 * with a complex coefficient (a surreal times a complex keeps the complex
 * as a coefficient, and real? accepts any surreal), so a complex number
 * cannot nest. */
static bool plain_real(val_t v) {
    return vis_fixnum(v) || vis_bignum(v) || vis_rational(v) || vis_flonum(v) || vis_mpfr(v);
}
bool num_is_complex_part(val_t v) {
    if (plain_real(v) || sym_is_real(v)) return true;
    if (vis_surreal(v)) {
        Surreal *s = as_surreal(v);
        for (int i = 0; i < s->nterms; i++)
            if (!plain_real(s->data[2*i + 1])) return false;
        return true;
    }
    return false;
}

bool num_is_real(val_t v) {
    return vis_number(v) && !NUM_MULTI_COMPONENT(v);
}

/* R7RS rational?: exact, or a finite flonum. */
bool num_is_rational(val_t v) {
    if (vis_exact(v)) return true;
    if (vis_flonum(v)) return isfinite(vfloat(v));
    if (vis_mpfr(v)) return !mpfr_is_nan(v) && !mpfr_is_inf(v);
    return false;
}

bool num_is_integer(val_t v) {
    if (vis_fixnum(v) || vis_bignum(v)) return true;
    if (vis_flonum(v)) { double d = vfloat(v); return isfinite(d) && d == trunc(d); }
    if (vis_rational(v)) return mpz_cmp_ui(mpq_denref(as_rat(v)->q), 1) == 0;
    if (vis_mpfr(v))     return mpfr_is_integer(v);
    return false;
}

/* ---- Tuple helpers ---- */

/* Unpack a quaternion or scalar-coerced value into four doubles.
 * Scalar → (val, 0, 0, 0); complex x+yi → (x, y, 0, 0), since i is the
 * quaternion's own i (#436).  Used by num_add/sub/mul/div/cmp. */
#define UNPACK_QUAT(v, r0, r1, r2, r3) \
    do { if (vis_quat(v)) { Quaternion *_q = as_quat(v); \
             (r0)=_q->a; (r1)=_q->b; (r2)=_q->c; (r3)=_q->d; } \
         else if (vis_complex(v)) { (r0)=num_to_double(as_cpx(v)->real); \
             (r1)=num_to_double(as_cpx(v)->imag); (r2)=(r3)=0.0; } \
         else { (r0)=num_to_double(v); (r1)=(r2)=(r3)=0.0; } } while (0)

/* The same for an octonion operand: a quaternion fills e0..e3, a complex
 * number e0..e1, a real e0 (#436). */
static void oct_unpack(val_t v, double e[8]) {
    memset(e, 0, 8 * sizeof(double));
    if (vis_oct(v)) memcpy(e, as_oct(v)->e, 8 * sizeof(double));
    else UNPACK_QUAT(v, e[0], e[1], e[2], e[3]);
}

/* Apply a binary numeric op element-wise to two same-type tuples. */
static val_t tuple_binop(val_t a, val_t b, val_t (*op)(val_t, val_t), const char *ctx) {
    /* Issue #134 (found via independent security review of the
     * symbolic-CAS fix): a nested tuple (built in O(1) per level via
     * `up`/`down`, with no simplification pass to cap depth the way
     * sx_simplify does) recurses here once per level of nesting when
     * `op` (num_neg/num_add/etc) dispatches back into a nested tuple
     * element, with no bound. Same guard, same class as symbolic.c's
     * own tree-walkers. */
    check_c_stack_depth("numeric");
    Tuple *ta = as_tuple(a), *tb = as_tuple(b);
    if (ta->hdr.type != tb->hdr.type || ta->len != tb->len)
        scm_raise(V_FALSE, "tuple %s: type/dimension mismatch", ctx);
    val_t buf[256]; uint32_t n = ta->len < 256 ? ta->len : 256;
    for (uint32_t i = 0; i < n; i++) buf[i] = op(ta->data[i], tb->data[i]);
    return num_make_tuple((int)ta->hdr.type, n, buf);
}

/* Apply a unary numeric op element-wise to a tuple. */
static val_t tuple_unop(val_t a, val_t (*op)(val_t)) {
    /* Same unbounded-recursion class as tuple_binop above (issue #134). */
    check_c_stack_depth("numeric");
    Tuple *t = as_tuple(a);
    val_t buf[256]; uint32_t n = t->len < 256 ? t->len : 256;
    for (uint32_t i = 0; i < n; i++) buf[i] = op(t->data[i]);
    return num_make_tuple((int)t->hdr.type, n, buf);
}

/* ---- Arithmetic helpers for exact/inexact promotion ---- */

/* Promote both operands to the same type and apply fn */
/* The last step of +, - and * (and the end of /): every other kind of number
 * has been dealt with by then, so anything that is not a real number here is
 * not a number this operation takes. Say so, naming the procedure and what it
 * got (#938); the integer and rational coercions below assumed a number and
 * said "exact integer required, got non-numeric value". */
static inline bool num_basic_real(val_t v) {
    return vis_fixnum(v) || vis_flonum(v) || vis_bignum(v) || vis_rational(v);
}
__attribute__((noreturn, cold))
static void arith_type_fail(const char *who, val_t a, val_t b) {
    /* the operand that is no number at all, if one is: (+ (mpfr 1) "a") names the string */
    val_t bad = !vis_number(a) ? a : !vis_number(b) ? b : num_basic_real(a) ? b : a;
    const char *hint = vis_mv(bad) ? " (mv+, mv- and mv* work on multivectors)"
                     : vis_ival(bad)    ? " (use interval-lo and interval-hi for the endpoints)"
                     : "";
    scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: not a number: a value of type %s%s",
                   who, num_type_name(bad), hint);
}

static val_t arith2(val_t a, val_t b, const char *who,
                    val_t (*fix_fix)(intptr_t, intptr_t),
                    val_t (*big_big)(val_t, val_t),
                    val_t (*rat_rat)(val_t, val_t),
                    val_t (*flo_flo)(double, double)) {
    if (__builtin_expect(!num_basic_real(a) || !num_basic_real(b), 0))
        arith_type_fail(who, a, b);
    /* If either is inexact, both become inexact */
    if (vis_flonum(a) || vis_flonum(b))
        return flo_flo(num_to_double(a), num_to_double(b));
    /* Both exact */
    if (vis_fixnum(a) && vis_fixnum(b))
        return fix_fix(vunfix(a), vunfix(b));
    /* Promote to rational if needed */
    if (vis_rational(a) || vis_rational(b))
        return rat_rat(a, b);
    /* Both bignum or fixnum/bignum mix */
    return big_big(a, b);
}

/* ---- add ---- */

static val_t add_fix(intptr_t a, intptr_t b) {
    /* Both operands are fixnums (61 bits), so the sum cannot overflow an
     * intptr_t: when it leaves the fixnum range the bignum is built straight
     * from it, with no temporary mpz values (#646). */
    intptr_t r = a + b;
    if (in_fixnum_range(r)) return vfix(r);
    return num_make_bignum_i((long)r);
}
static val_t add_big(val_t a, val_t b) {
    ZView x, y; zview(&x, a); zview(&y, b);
    return add_views(&x, &y, 0);
}
static val_t add_rat(val_t a, val_t b) {
    check_product(a, b, "+");
    mpq_t qa, qb, qr; mpq_init(qa); mpq_init(qb); mpq_init(qr);
    to_mpq(qa, a); to_mpq(qb, b); mpq_add(qr, qa, qb);
    val_t r = make_rat_from_mpq(qr);
    mpq_clear(qa); mpq_clear(qb); mpq_clear(qr);
    return r;
}
static val_t add_flo(double a, double b) { return num_make_float(a + b); }

/* The MPFR routines take two real scalars. A pair that has an MPFR operand and
 * anything else (complex, quaternion, surreal, symbolic, tuple...) used to go
 * there anyway and raise "mpfr-coerce: not a real number" (#440); it now falls
 * through to the branch for the other operand's type, which handles an MPFR
 * value like any other real. */
static inline bool mpfr_real_operand(val_t v) {
    return vis_fixnum(v) || vis_flonum(v) || vis_bignum(v) || vis_rational(v) || vis_mpfr(v);
}
#define MPFR_PAIR(a, b) ((vis_mpfr(a) || vis_mpfr(b)) && mpfr_real_operand(a) && mpfr_real_operand(b))

/* max/min/floor build a node only around a number or a symbolic value. */
static val_t sx_ordered_operand(val_t v, const char *who) {
    if (!(vis_number(v) || vis_symbolic(v))) scm_raise(V_FALSE, "%s: not a number", who);
    return v;
}

/* An operand of arithmetic with a symbolic value must be something arithmetic
 * can be done on: (+ x "a") is an error, not an expression (#437). */
static val_t sx_operand(val_t v, const char *who) {
    if (vis_string(v) || vis_char(v) || vis_symbol(v) || vis_bool(v) ||
        vis_nil(v) || vis_void(v) || vis_pair(v) || vis_vector(v))
        scm_raise(V_FALSE, "%s: not a number", who);
    return v;
}

static inline bool has_signed_zeros(val_t v) {
    return vis_mpfr(v) || vis_complex(v) || vis_quat(v) || vis_oct(v);
}

val_t num_add(val_t a, val_t b) {
    /* Fast paths: fixnum check is a single tag-bit test (no memory dereference);
     * flonum check requires loading the type header — so fixnum always goes first. */
    if (vis_fixnum(a)) {
        if (vis_fixnum(b)) return add_fix(vunfix(a), vunfix(b));
        /* An exact 0 is the additive identity (#650): converting it to 0.0
         * first would turn -0.0 into 0.0. */
        if (vis_flonum(b)) return a == vfix(0) ? b : num_make_float((double)vunfix(a) + vfloat(b));
    } else if (vis_flonum(a)) {
        if (vis_fixnum(b)) return b == vfix(0) ? a : num_make_float(vfloat(a) + (double)vunfix(b));
        if (vis_flonum(b)) return num_make_float(vfloat(a) + vfloat(b));
    }
    /* The same for the other types that have signed zeros inside (#650). */
    if (a == vfix(0) && has_signed_zeros(b)) return b;
    if (b == vfix(0) && has_signed_zeros(a)) return a;
    if (MPFR_PAIR(a, b)) return mpfr_num_add(a, b);
    /* Tuple addition distributes before symbolic so that 0+tuple and tuple+0
       work correctly when the zero is symbolic (e.g. from variadic accumulator). */
    if (vis_tuple(a) || vis_tuple(b)) {
        if (!vis_tuple(a) && num_is_zero(a)) return b;
        if (!vis_tuple(b) && num_is_zero(b)) return a;
        if (!vis_tuple(a) || !vis_tuple(b))
            scm_raise(V_FALSE, "tuple +: cannot add tuple with non-zero scalar");
        return tuple_binop(a, b, num_add, "+");
    }
    if (vis_symbolic(a) || vis_symbolic(b)) return sx_add(sx_operand(a, "+"), sx_operand(b, "+"));
    if (vis_quantum(a) || vis_quantum(b)) {
        if (vis_quantum(a) && vis_quantum(b)) return quantum_superpose(a, b);
        return vis_quantum(a) ? quantum_add_scalar(a, b) : quantum_add_scalar(b, a);
    }
    if (vis_surreal(a) || vis_surreal(b)) return sur_add(a, b);
    if ((vis_complex(a) || vis_complex(b)) &&
        !vis_quat(a) && !vis_quat(b) && !vis_oct(a) && !vis_oct(b)) {
        val_t ar = vis_complex(a) ? as_cpx(a)->real : a;
        val_t ai = vis_complex(a) ? as_cpx(a)->imag : vfix(0);
        val_t br = vis_complex(b) ? as_cpx(b)->real : b;
        val_t bi = vis_complex(b) ? as_cpx(b)->imag : vfix(0);
        check_c_stack_depth("number");   /* parts may be complex, nested deeply */
        /* A real addend has no imaginary part to add: -0.0 + exact 0 is 0.0,
         * so (+ -0.0-0.0i 0.0) lost the sign of its imaginary part (#675). */
        if (!vis_complex(a)) return num_make_complex(num_add(ar, br), bi);
        if (!vis_complex(b)) return num_make_complex(num_add(ar, br), ai);
        return num_make_complex(num_add(ar, br), num_add(ai, bi));
    }
    if (vis_oct(a) || vis_oct(b)) {
        double x[8], y[8], e[8];
        oct_unpack(a, x); oct_unpack(b, y);
        for (int i = 0; i < 8; i++) e[i] = x[i] + y[i];
        return num_make_oct(e);
    }
    if (vis_quat(a) || vis_quat(b)) {
        double a0=0,a1=0,a2=0,a3=0, b0=0,b1=0,b2=0,b3=0;
        UNPACK_QUAT(a, a0,a1,a2,a3);
        UNPACK_QUAT(b, b0,b1,b2,b3);
        return num_make_quat(a0+b0, a1+b1, a2+b2, a3+b3);
    }
    return arith2(a, b, "+", add_fix, add_big, add_rat, add_flo);
}

/* ---- sub ---- */
val_t num_neg(val_t a) {
    if (vis_symbolic(a)) return sx_neg(a);
    if (vis_quantum(a))  return quantum_mul_scalar(a, vfix(-1));
    if (vis_surreal(a))  return sur_neg(a);
    if (vis_tuple(a))    return tuple_unop(a, num_neg);
    if (vis_mpfr(a))     return mpfr_num_neg(a);
    /* Negate an inexact value directly. 0 - x converts the exact 0 to 0.0, and
     * 0.0 - 0.0 is +0.0, so (- 0.0) was 0.0 instead of -0.0, and the same for
     * every zero part of a complex, quaternion or octonion (#672). */
    if (vis_flonum(a))   return num_make_float(-vfloat(a));
    if (vis_oct(a)) {
        double e[8];
        oct_unpack(a, e);
        for (int i = 0; i < 8; i++) e[i] = -e[i];
        return num_make_oct(e);
    }
    if (vis_quat(a)) {
        Quaternion *q = as_quat(a);
        return num_make_quat(-q->a, -q->b, -q->c, -q->d);
    }
    if (vis_complex(a)) {
        check_c_stack_depth("number");   /* parts may be complex, nested deeply */
        return num_make_complex(num_neg(as_cpx(a)->real), num_neg(as_cpx(a)->imag));
    }
    return num_sub(vfix(0), a);
}

static val_t sub_fix(intptr_t a, intptr_t b) {
    /* Fixnums are 61 bits, so the difference fits an intptr_t (as in add_fix). */
    intptr_t r = a - b;
    if (in_fixnum_range(r)) return vfix(r);
    return num_make_bignum_i((long)r);
}
static val_t sub_big(val_t a, val_t b) {
    ZView x, y; zview(&x, a); zview(&y, b);
    return add_views(&x, &y, 1);
}
static val_t sub_rat(val_t a, val_t b) {
    check_product(a, b, "-");
    mpq_t qa,qb,qr; mpq_init(qa); mpq_init(qb); mpq_init(qr);
    to_mpq(qa,a); to_mpq(qb,b); mpq_sub(qr,qa,qb);
    val_t r = make_rat_from_mpq(qr); mpq_clear(qa); mpq_clear(qb); mpq_clear(qr); return r;
}
static val_t sub_flo(double a, double b) { return num_make_float(a - b); }

val_t num_sub(val_t a, val_t b) {
    if (vis_fixnum(a)) {
        if (vis_fixnum(b)) return sub_fix(vunfix(a), vunfix(b));
        if (vis_flonum(b)) return num_make_float((double)vunfix(a) - vfloat(b));
    } else if (vis_flonum(a)) {
        if (vis_fixnum(b)) return num_make_float(vfloat(a) - (double)vunfix(b));
        if (vis_flonum(b)) return num_make_float(vfloat(a) - vfloat(b));
    }
    if (MPFR_PAIR(a, b)) return mpfr_num_sub(a, b);
    /* Tuple subtraction before symbolic for same reason as num_add. */
    if (vis_tuple(a) || vis_tuple(b)) {
        if (!vis_tuple(b) && num_is_zero(b)) return a;
        if (!vis_tuple(a) || !vis_tuple(b))
            scm_raise(V_FALSE, "tuple -: cannot subtract tuple and non-zero scalar");
        return tuple_binop(a, b, num_sub, "-");
    }
    if (vis_symbolic(a) || vis_symbolic(b)) return sx_sub(sx_operand(a, "-"), sx_operand(b, "-"));
    if (vis_quantum(a) || vis_quantum(b)) {
        if (vis_quantum(a) && vis_quantum(b)) return quantum_superpose(a, quantum_mul_scalar(b, vfix(-1)));
        return vis_quantum(a) ? quantum_sub_scalar(a, b) : quantum_sub_scalar(b, num_neg(a));
    }
    if (vis_surreal(a) || vis_surreal(b)) return sur_sub(a, b);
    if ((vis_complex(a) || vis_complex(b)) &&
        !vis_quat(a) && !vis_quat(b) && !vis_oct(a) && !vis_oct(b)) {
        val_t ar = vis_complex(a) ? as_cpx(a)->real : a,  ai = vis_complex(a) ? as_cpx(a)->imag : vfix(0);
        val_t br = vis_complex(b) ? as_cpx(b)->real : b,  bi = vis_complex(b) ? as_cpx(b)->imag : vfix(0);
        check_c_stack_depth("number");   /* parts may be complex, nested deeply */
        return num_make_complex(num_sub(ar, br), num_sub(ai, bi));
    }
    if (vis_oct(a) || vis_oct(b)) {
        double x[8], y[8], e[8];
        oct_unpack(a, x); oct_unpack(b, y);
        for (int i = 0; i < 8; i++) e[i] = x[i] - y[i];
        return num_make_oct(e);
    }
    if (vis_quat(a) || vis_quat(b)) {
        double a0=0,a1=0,a2=0,a3=0, b0=0,b1=0,b2=0,b3=0;
        UNPACK_QUAT(a, a0,a1,a2,a3);
        UNPACK_QUAT(b, b0,b1,b2,b3);
        return num_make_quat(a0-b0, a1-b1, a2-b2, a3-b3);
    }
    return arith2(a, b, "-", sub_fix, sub_big, sub_rat, sub_flo);
}

/* ---- mul ---- */
static val_t mul_fix(intptr_t a, intptr_t b) {
    /* Check overflow with __int128 on GCC/Clang */
    __int128 r = (__int128)a * b;
    if (r >= FIXNUM_MIN && r <= FIXNUM_MAX) return vfix((intptr_t)r);
    /* |r| < 2^122: two limbs, written straight into the object. */
    unsigned __int128 m = r < 0 ? -(unsigned __int128)r : (unsigned __int128)r;
    Bignum *bg = bignum_alloc(2);
    mp_limb_t *d = (mp_limb_t *)(bg + 1);
    d[0] = (mp_limb_t)m;
    d[1] = (mp_limb_t)(m >> 64);
    return finish_big(bg, 2, r < 0);
}
static val_t mul_big(val_t a, val_t b) {
    check_product(a, b, "*");
    ZView x, y; zview(&x, a); zview(&y, b);
    return mul_views(&x, &y);
}
static val_t mul_rat(val_t a, val_t b) {
    check_product(a, b, "*");
    mpq_t qa,qb,qr; mpq_init(qa); mpq_init(qb); mpq_init(qr);
    to_mpq(qa,a); to_mpq(qb,b); mpq_mul(qr,qa,qb);
    val_t r = make_rat_from_mpq(qr); mpq_clear(qa); mpq_clear(qb); mpq_clear(qr); return r;
}
static val_t mul_flo(double a, double b) { return num_make_float(a * b); }

val_t num_mul(val_t a, val_t b) {
    if (vis_fixnum(a)) {
        if (vis_fixnum(b)) return mul_fix(vunfix(a), vunfix(b));
        if (vis_flonum(b)) return num_make_float((double)vunfix(a) * vfloat(b));
    } else if (vis_flonum(a)) {
        if (vis_fixnum(b)) return num_make_float(vfloat(a) * (double)vunfix(b));
        if (vis_flonum(b)) return num_make_float(vfloat(a) * vfloat(b));
    }
    if (MPFR_PAIR(a, b)) return mpfr_num_mul(a, b);
    /* Tuple distribution takes priority over symbolic so that sym-var × up-tuple
       distributes component-wise rather than wrapping in a CAS expression. */
    if (vis_tuple(a) || vis_tuple(b)) {
        /* Issue #134: unlike num_add/num_sub/num_neg (which all route
         * through the already-guarded tuple_binop/tuple_unop), this is
         * num_mul's own separate inline tuple-distribution loop, which
         * recurses into itself (num_mul(scalar, t->data[i])) once per
         * level of a nested (up-wrapped) tuple with no bound. Found via
         * independent security review after tuple_binop/tuple_unop's
         * own guards turned out not to cover this path. */
        check_c_stack_depth("numeric");
        if (vis_tuple(a) && vis_tuple(b)) {
            if (!vis_down(a) || !vis_up(b))
                scm_raise(V_FALSE, "tuple *: only (down)*(up) contraction is defined");
            Tuple *ta = as_tuple(a), *tb = as_tuple(b);
            if (ta->len != tb->len)
                scm_raise(V_FALSE, "tuple *: dimension mismatch in contraction");
            val_t acc = vfix(0);
            for (uint32_t i = 0; i < ta->len; i++)
                acc = num_add(acc, num_mul(ta->data[i], tb->data[i]));
            return acc;
        }
        if (!vis_tuple(a) && num_is_one(a)) return b;
        if (!vis_tuple(b) && num_is_one(b)) return a;
        val_t scalar = vis_tuple(a) ? b : a;
        Tuple *t     = vis_tuple(a) ? as_tuple(a) : as_tuple(b);
        val_t buf[256]; uint32_t n = t->len < 256 ? t->len : 256;
        for (uint32_t i = 0; i < n; i++) buf[i] = num_mul(scalar, t->data[i]);
        return num_make_tuple((int)t->hdr.type, n, buf);
    }
    if (vis_symbolic(a) || vis_symbolic(b)) return sx_mul(sx_operand(a, "*"), sx_operand(b, "*"));
    if (vis_quantum(a) || vis_quantum(b)) {
        if (vis_quantum(a) && vis_quantum(b)) return quantum_superpose(a, b);
        return vis_quantum(a) ? quantum_mul_scalar(a, b) : quantum_mul_scalar(b, a);
    }
    if (vis_surreal(a) || vis_surreal(b)) return sur_mul(a, b);
    /* A real times a quaternion or an octonion scales each part. The full
     * formula treats the real as (r, 0, 0, 0), and the terms with its made-up
     * zeros turn a -0.0 into 0.0 and the reverse: (* -1 (make-quaternion 0.0
     * 0.0 0.0 0.0)) had parts -0.0 0.0 0.0 0.0 (#685, as #675 for a complex). */
    if ((vis_quat(a) || vis_oct(a)) && !vis_quat(b) && !vis_oct(b) && !vis_complex(b) && vis_number(b)) {
        double r = num_to_double(b);
        if (vis_quat(a)) { Quaternion *q = as_quat(a); return num_make_quat(q->a * r, q->b * r, q->c * r, q->d * r); }
        double e[8]; for (int i = 0; i < 8; i++) e[i] = as_oct(a)->e[i] * r;
        return num_make_oct(e);
    }
    if ((vis_quat(b) || vis_oct(b)) && !vis_quat(a) && !vis_oct(a) && !vis_complex(a) && vis_number(a)) {
        double r = num_to_double(a);
        if (vis_quat(b)) { Quaternion *q = as_quat(b); return num_make_quat(r * q->a, r * q->b, r * q->c, r * q->d); }
        double e[8]; for (int i = 0; i < 8; i++) e[i] = r * as_oct(b)->e[i];
        return num_make_oct(e);
    }
    /* Quaternion multiplication (non-commutative: Hamilton product) */
    if ((vis_quat(a) || vis_quat(b)) && !vis_oct(a) && !vis_oct(b)) {
        double a0=0,a1=0,a2=0,a3=0, b0=0,b1=0,b2=0,b3=0;
        UNPACK_QUAT(a, a0,a1,a2,a3);
        UNPACK_QUAT(b, b0,b1,b2,b3);
        return num_make_quat(
            a0*b0 - a1*b1 - a2*b2 - a3*b3,
            a0*b1 + a1*b0 + a2*b3 - a3*b2,
            a0*b2 - a1*b3 + a2*b0 + a3*b1,
            a0*b3 + a1*b2 - a2*b1 + a3*b0
        );
    }
    /* Complex multiplication */
    if ((vis_complex(a) || vis_complex(b)) && !vis_oct(a) && !vis_oct(b)) {
        val_t ar = vis_complex(a) ? as_cpx(a)->real : a, ai = vis_complex(a) ? as_cpx(a)->imag : vfix(0);
        val_t br = vis_complex(b) ? as_cpx(b)->real : b, bi = vis_complex(b) ? as_cpx(b)->imag : vfix(0);
        check_c_stack_depth("number");   /* parts may be complex, nested deeply */
        /* A real times a complex scales each part. The full formula treats the
         * real as r+0i, and the terms with its made-up 0 turn a -0.0 into 0.0:
         * (* -1 0.0+0.0i) had the imaginary part 0.0 (#675). */
        if (!vis_complex(a)) return num_make_complex(num_mul(a, br), num_mul(a, bi));
        if (!vis_complex(b)) return num_make_complex(num_mul(ar, b), num_mul(ai, b));
        return num_make_complex(
            num_sub(num_mul(ar,br), num_mul(ai,bi)),
            num_add(num_mul(ar,bi), num_mul(ai,br))
        );
    }
    /* Octonion: Cayley multiplication table */
    if (vis_oct(a) || vis_oct(b)) {
        /* Full octonion multiplication via Cayley-Dickson construction */
        double x[8]={0}, y[8]={0}, z[8]={0};
        oct_unpack(a, x); oct_unpack(b, y);
        /* Multiplication table for e1..e7 (Graves/Cayley convention) */
        static const int8_t oct_mul[8][8][2] = {
            /* [a][b] = {index, sign} where e_a * e_b = sign * e_index */
            {{0,1},{1,1},{2,1},{3,1},{4,1},{5,1},{6,1},{7,1}},
            {{1,1},{0,-1},{3,1},{2,-1},{5,1},{4,-1},{7,-1},{6,1}},
            {{2,1},{3,-1},{0,-1},{1,1},{6,1},{7,1},{4,-1},{5,-1}},
            {{3,1},{2,1},{1,-1},{0,-1},{7,1},{6,-1},{5,1},{4,-1}},
            {{4,1},{5,-1},{6,-1},{7,-1},{0,-1},{1,1},{2,1},{3,1}},
            {{5,1},{4,1},{7,-1},{6,1},{1,-1},{0,-1},{3,-1},{2,1}},
            {{6,1},{7,1},{4,1},{5,-1},{2,-1},{3,1},{0,-1},{1,-1}},
            {{7,1},{6,-1},{5,1},{4,1},{3,-1},{2,-1},{1,1},{0,-1}},
        };
        for (int i=0;i<8;i++) for (int j=0;j<8;j++) {
            int idx = oct_mul[i][j][0];
            int sgn = oct_mul[i][j][1];
            z[idx] += sgn * x[i] * y[j];
        }
        return num_make_oct(z);
    }
    return arith2(a, b, "*", mul_fix, mul_big, mul_rat, mul_flo);
}

/* ---- div ---- */
val_t num_div(val_t a, val_t b) {
    if (vis_fixnum(a) && vis_flonum(b)) return num_make_float((double)vunfix(a) / vfloat(b));
    if (vis_flonum(a)) {
        if (vis_fixnum(b)) return num_make_float(vfloat(a) / (double)vunfix(b));
        if (vis_flonum(b)) return num_make_float(vfloat(a) / vfloat(b));
    }
    if (MPFR_PAIR(a, b)) return mpfr_num_div(a, b);
    if (vis_symbolic(a) || vis_symbolic(b)) return sx_div(sx_operand(a, "/"), sx_operand(b, "/"));
    if (vis_quantum(a) || vis_quantum(b)) {
        if (vis_quantum(a) && !vis_quantum(b)) return quantum_div_scalar(a, b);
        scm_raise(V_FALSE, "cannot divide by a quantum value");
    }
    if (vis_surreal(a) || vis_surreal(b)) return sur_div(a, b);
    /* An exact 0 divisor raises, as (/ 1 0) does; a quaternion or an octonion
     * holds doubles, so an all-zero one is an inexact zero and gives NaN parts
     * like a complex 0.0+0.0i (#686). */
    if ((vis_quat(a) || vis_oct(a)) && vis_fixnum(b) && vunfix(b) == 0)
        scm_raise_code(EC_DIVISION_BY_ZERO, "/: division by zero");
    /* Octonion division: a/b = a · b⁻¹, with b⁻¹ = conj(b) / ‖b‖². An octonion
     * is alternative, so the inverse on the right is unambiguous. A real
     * divisor divides each part, which keeps the sign of a zero part. */
    if (vis_oct(a) || vis_oct(b)) {
        if (!vis_oct(b) && !vis_quat(b) && !vis_complex(b)) {
            double x[8], e[8], d = num_to_double(b);
            oct_unpack(a, x);
            for (int i = 0; i < 8; i++) e[i] = x[i] / d;
            return num_make_oct(e);
        }
        double y[8]; oct_unpack(b, y);
        return num_mul(a, num_oct_inverse(num_make_oct(y)));
    }
    /* Quaternion division: a/b = a · conj(b) / ‖b‖² */
    if (vis_quat(a) || vis_quat(b)) {
        double a0=0,a1=0,a2=0,a3=0, b0=0,b1=0,b2=0,b3=0;
        UNPACK_QUAT(a, a0,a1,a2,a3);
        UNPACK_QUAT(b, b0,b1,b2,b3);
        double n2 = b0*b0 + b1*b1 + b2*b2 + b3*b3;
        return num_make_quat(
            ( a0*b0 + a1*b1 + a2*b2 + a3*b3) / n2,
            (-a0*b1 + a1*b0 - a2*b3 + a3*b2) / n2,
            (-a0*b2 + a1*b3 + a2*b0 - a3*b1) / n2,
            (-a0*b3 - a1*b2 + a2*b1 + a3*b0) / n2
        );
    }
    /* Complex division: (a+bi)/(c+di) = ((ac+bd)+(bc-ad)i)/(c²+d²) */
    if (vis_complex(a) || vis_complex(b)) {
        val_t ar = vis_complex(a) ? as_cpx(a)->real : a, ai = vis_complex(a) ? as_cpx(a)->imag : vfix(0);
        val_t br = vis_complex(b) ? as_cpx(b)->real : b, bi = vis_complex(b) ? as_cpx(b)->imag : vfix(0);
        check_c_stack_depth("number");   /* parts may be complex, nested deeply */
        /* A complex divided by a real divides each part, as in num_mul (#675). */
        if (!vis_complex(b)) return num_make_complex(num_div(ar, b), num_div(ai, b));
        val_t denom = num_add(num_mul(br, br), num_mul(bi, bi));
        /* A real divided by a complex: the made-up 0 imaginary part of the real
         * must not be added to the products. -1 * x is -x for a flonum zero. */
        if (!vis_complex(a))
            return num_make_complex(
                num_div(num_mul(ar, br), denom),
                num_div(num_mul(vfix(-1), num_mul(ar, bi)), denom)
            );
        return num_make_complex(
            num_div(num_add(num_mul(ar, br), num_mul(ai, bi)), denom),
            num_div(num_sub(num_mul(ai, br), num_mul(ar, bi)), denom)
        );
    }
    if (__builtin_expect(!num_basic_real(a) || !num_basic_real(b), 0))
        arith_type_fail("/", a, b);
    if (vis_flonum(a) || vis_flonum(b))
        return num_make_float(num_to_double(a) / num_to_double(b));
    /* Exact division -> rational. GMP's mpq_div on a zero divisor is
     * undefined behavior (SIGFPE on most platforms) — must check first. */
    if (num_is_zero(b))
        scm_raise_code(EC_DIVISION_BY_ZERO, "/: division by zero");
    if (vis_rational(a) || vis_rational(b)) check_product(a, b, "/");
    mpq_t qa, qb, qr;
    mpq_init(qa); mpq_init(qb); mpq_init(qr);
    to_mpq(qa, a); to_mpq(qb, b);
    mpq_div(qr, qa, qb);
    val_t r = make_rat_from_mpq(qr);
    mpq_clear(qa); mpq_clear(qb); mpq_clear(qr);
    return r;
}

/* ---- abs ---- */
val_t num_abs(val_t a) {
    if (vis_symbolic(a)) return sx_abs(a);
    if (vis_surreal(a))  return sur_abs(a);
    if (vis_mpfr(a))     return mpfr_num_abs(a);
    if (vis_fixnum(a)) {
        intptr_t n = vunfix(a);
        return n < 0 ? (in_fixnum_range(-n) ? vfix(-n) : num_make_bignum_i(-n)) : a;
    }
    if (vis_flonum(a))   return num_make_float(fabs(vfloat(a)));
    if (vis_bignum(a))   { mpz_t z; mpz_init(z); mpz_abs(z, as_big(a)->z); val_t r=make_big_from_mpz(z); mpz_clear(z); return r; }
    if (vis_rational(a)) { mpq_t q; mpq_init(q); mpq_abs(q, as_rat(a)->q); val_t r=make_rat_from_mpq(q); mpq_clear(q); return r; }
    if (vis_quat(a)) {
        Quaternion *q = as_quat(a);
        /* hypot: the squares overflow above 1e154 */
        return num_make_float(hypot(hypot(q->a, q->b), hypot(q->c, q->d)));
    }
    if (vis_oct(a)) return num_oct_norm(a);
    /* R7RS defines abs for real numbers only, and Chez and Racket raise for a
     * complex one; it came back unchanged (#1031). magnitude gives |z|. */
    if (vis_complex(a))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "abs: not a real number: a complex number (magnitude gives |z|)");
    /* anything else came back unchanged: (abs 'a) was a (#1031) */
    arith_type_fail("abs", a, a);
}

/* ---- Comparison ---- */
/* Complex numbers have no order either: num_cmp answers 0 when the two
 * values are equal and 1 when they are not, like the quaternion case below,
 * so num_eq works on them (issue #379). The ordering predicates must not
 * call it for an ordering: num_check_ordered refuses first. */
static int num_cmp_complex(val_t a, val_t b) {
    /* make-rectangular accepts complex parts, so a value can nest to any
     * depth; this recurses once per level. */
    check_c_stack_depth("numeric");
    val_t ar = a, ai = vfix(0), br = b, bi = vfix(0);
    if (vis_complex(a)) { ar = as_cpx(a)->real; ai = as_cpx(a)->imag; }
    if (vis_complex(b)) { br = as_cpx(b)->real; bi = as_cpx(b)->imag; }
    return (num_cmp(ar, br) == 0 && num_cmp(ai, bi) == 0) ? 0 : 1;
}

void num_check_ordered_fail(val_t a, val_t b, const char *who) {
    /* a value that is no number at all: the error + gives it (#1032) */
    if (!(vis_number(a) || vis_symbolic(a)) || !(vis_number(b) || vis_symbolic(b)))
        arith_type_fail(who, a, b);
    scm_raise(V_FALSE, "%s: no ordering on complex, quaternion or octonion numbers", who);
}

/* Compare an exact number (fixnum, bignum or rational) with a flonum by
 * their exact values, not by rounding the exact one to a double (#678).
 * Rounding made = non-transitive: 2^53+1 = 2^53.0 and 2^53 = 2^53.0, but
 * 2^53+1 != 2^53. A NaN answers 0, the "unordered" value the num_unordered
 * check in the predicates expects. */
static int num_cmp_exact_flonum(val_t exact, double d) {
    if (isnan(d)) return 0;
    if (isinf(d)) return d > 0 ? -1 : 1;
    if (vis_fixnum(exact)) {
        intptr_t n = vunfix(exact);
        /* Every integer of magnitude up to 2^53 is a double, so the fast
         * comparison is exact there. */
        const intptr_t lim = (intptr_t)1 << 53;
        if (n >= -lim && n <= lim) {
            double dn = (double)n;
            return dn < d ? -1 : dn > d ? 1 : 0;
        }
    }
    mpq_t qa, qd; mpq_init(qa); mpq_init(qd);
    to_mpq(qa, exact);
    mpq_set_d(qd, d);          /* exact: every finite double is a rational */
    int r = mpq_cmp(qa, qd);
    mpq_clear(qa); mpq_clear(qd);
    return r < 0 ? -1 : r > 0 ? 1 : 0;
}

int num_cmp(val_t a, val_t b) {
    if ((vis_complex(a) || vis_complex(b)) && !vis_quat(a) && !vis_quat(b) &&
        !vis_oct(a) && !vis_oct(b))
        return num_cmp_complex(a, b);
    /* Octonions have no order either: all eight parts equal, or not (#684) */
    if (vis_oct(a) || vis_oct(b)) {
        double x[8], y[8];
        oct_unpack(a, x); oct_unpack(b, y);
        for (int i = 0; i < 8; i++) if (x[i] != y[i]) return 1;   /* a NaN part is never equal */
        return 0;
    }
    /* Quaternions have no total order — only equality is meaningful */
    if (vis_quat(a) || vis_quat(b)) {
        double a0=0,a1=0,a2=0,a3=0, b0=0,b1=0,b2=0,b3=0;
        UNPACK_QUAT(a, a0,a1,a2,a3);
        UNPACK_QUAT(b, b0,b1,b2,b3);
        return (a0==b0 && a1==b1 && a2==b2 && a3==b3) ? 0 : 1;
    }
    /* Fast paths */
    if (vis_flonum(a) && vis_flonum(b)) {
        double da = vfloat(a), db = vfloat(b);
        return da < db ? -1 : da > db ? 1 : 0;
    }
    if (vis_fixnum(a) && vis_fixnum(b)) {
        intptr_t ia = vunfix(a), ib = vunfix(b);
        return ia < ib ? -1 : ia > ib ? 1 : 0;
    }
    if (vis_fixnum(a) && vis_flonum(b)) return num_cmp_exact_flonum(a, vfloat(b));
    if (vis_flonum(a) && vis_fixnum(b)) return -num_cmp_exact_flonum(b, vfloat(a));
    if (vis_surreal(a) || vis_surreal(b)) return sur_compare(a, b);
    if (MPFR_PAIR(a, b)) return mpfr_num_cmp(a, b);
    if (vis_flonum(a) && (vis_bignum(b) || vis_rational(b)))
        return -num_cmp_exact_flonum(b, vfloat(a));
    if (vis_flonum(b) && (vis_bignum(a) || vis_rational(a)))
        return num_cmp_exact_flonum(a, vfloat(b));
    if (vis_flonum(a) || vis_flonum(b)) {
        double da = num_to_double(a), db = num_to_double(b);
        return da < db ? -1 : da > db ? 1 : 0;
    }
    if (vis_fixnum(a) && vis_fixnum(b)) {
        intptr_t ia = vunfix(a), ib = vunfix(b);
        return ia < ib ? -1 : ia > ib ? 1 : 0;
    }
    if (vis_rational(a) || vis_rational(b)) {
        mpq_t qa, qb; mpq_init(qa); mpq_init(qb);
        to_mpq(qa, a); to_mpq(qb, b);
        int r = mpq_cmp(qa, qb);
        mpq_clear(qa); mpq_clear(qb);
        return r < 0 ? -1 : r > 0 ? 1 : 0;
    }
    mpz_t za, zb; mpz_init(za); mpz_init(zb);
    to_mpz(za, a); to_mpz(zb, b);
    int r = mpz_cmp(za, zb);
    mpz_clear(za); mpz_clear(zb);
    return r < 0 ? -1 : r > 0 ? 1 : 0;
}

/* A NaN is unordered: =, <, <=, >, >= are all false when either side is
 * NaN (IEEE 754; R6RS 11.7.4.3).  num_cmp can only answer -1/0/+1 and
 * reports an unordered pair as 0, and its many other callers rely on that
 * three-way contract, so the predicates check for NaN themselves -- after
 * num_cmp, which is what raises when an operand isn't a number. */
static inline bool num_unordered(val_t a, val_t b) {
    if (vis_fixnum(a) && vis_fixnum(b)) return false;
    return num_is_nan(a) || num_is_nan(b);
}
/* A symbolic value is equal to what is structurally identical to it: (= x x) is
 * #t, (= x 1) is #f (#437). Whether x could equal 1 is not what = asks. */
bool num_eq(val_t a, val_t b) {
    if (vis_symbolic(a) || vis_symbolic(b)) return sx_equal(a, b);
    /* every value num_cmp compares is a number: anything else reached the
     * exact-integer coercion's error (#1032) */
    if (__builtin_expect(!vis_number(a) || !vis_number(b), 0)) arith_type_fail("=", a, b);
    return num_cmp(a,b)==0 && !num_unordered(a,b);
}
bool num_lt(val_t a, val_t b) { return num_cmp(a,b)<0  && !num_unordered(a,b); }
bool num_le(val_t a, val_t b) { return num_cmp(a,b)<=0 && !num_unordered(a,b); }
bool num_gt(val_t a, val_t b) { return num_cmp(a,b)>0  && !num_unordered(a,b); }
bool num_ge(val_t a, val_t b) { return num_cmp(a,b)>=0 && !num_unordered(a,b); }
/* R7RS 6.2.6: if any argument is inexact the result is too, so an exact
 * result picked against a flonum or an MPFR value is converted to that kind
 * (#441). `other` is the argument that was not picked. */
static val_t minmax_inexact(val_t result, val_t other) {
    if (!(vis_fixnum(result) || vis_bignum(result) || vis_rational(result))) return result;
    if (vis_mpfr(other))   return mpfr_coerce(result, mpfr_precision(other));
    if (vis_flonum(other)) return num_make_float(num_to_double(result));
    return result;
}
/* min and max return a NaN argument rather than let the comparison pick
 * whichever side it lands on, so the result doesn't depend on order. */
val_t num_min(val_t a, val_t b) {
    if (vis_symbolic(a) || vis_symbolic(b)) return sx_min(sx_ordered_operand(a, "min"), sx_ordered_operand(b, "min"));
    num_check_ordered(a, b, "min");   /* names min and the type (#1032) */
    int c = num_cmp(a,b);
    if (num_is_nan(a)) return a;
    if (num_is_nan(b)) return b;
    return c<=0 ? minmax_inexact(a, b) : minmax_inexact(b, a);
}
val_t num_max(val_t a, val_t b) {
    if (vis_symbolic(a) || vis_symbolic(b)) return sx_max(sx_ordered_operand(a, "max"), sx_ordered_operand(b, "max"));
    num_check_ordered(a, b, "max");   /* names max and the type (#1032) */
    int c = num_cmp(a,b);
    if (num_is_nan(a)) return a;
    if (num_is_nan(b)) return b;
    return c>=0 ? minmax_inexact(a, b) : minmax_inexact(b, a);
}

/* ---- Integer division ---- */
/* R7RS 6.2.6: quotient, remainder, modulo and the floor and truncate families
 * take an inexact integer such as 7.0 and give an inexact result (#680).
 * When an operand is a flonum, both are turned into exact integers (a flonum
 * must be finite and have no fractional part), the exact operation runs, and
 * the result goes back to a flonum, so a large operand loses nothing on the
 * way. Returns false, and leaves the operands alone, when neither is a
 * flonum. */
static bool int_div_flonum_operands(val_t a, val_t b, const char *who,
                                    val_t *ea, val_t *eb, mpfr_prec_t *prec) {
    *prec = 0;
    if (!vis_flonum(a) && !vis_flonum(b) && !vis_mpfr(a) && !vis_mpfr(b)) return false;
    val_t in[2] = { a, b }, out[2];
    for (int i = 0; i < 2; i++) {
        if (vis_flonum(in[i])) {
            double d = vfloat(in[i]);
            if (!isfinite(d) || d != floor(d))
                scm_raise(V_FALSE, "%s: integer required, got %s", who,
                          isfinite(d) ? "non-integer real" : "non-finite real");
            out[i] = num_exact(in[i]);
        } else if (vis_mpfr(in[i])) {
            /* An MPFR value holding an integer is that exact integer (#687). */
            mpfr_srcptr x = as_mpfr(in[i])->x;
            if (!mpfr_number_p(x) || !mpfr_integer_p(x))
                scm_raise(V_FALSE, "%s: integer required, got %s", who,
                          mpfr_number_p(x) ? "non-integer real" : "non-finite real");
            if (mpfr_get_exp(x) > 10000000)
                scm_raise(V_FALSE, "%s: the MPFR integer is too large to divide", who);
            mpz_t z; mpz_init(z);
            mpfr_get_z(z, x, MPFR_RNDZ);
            out[i] = make_big_from_mpz(z);
            mpz_clear(z);
            mpfr_prec_t pi = mpfr_get_prec(x);
            if (pi > *prec) *prec = pi;
        } else {
            out[i] = in[i];
        }
    }
    if (*prec > 0) { mpfr_prec_t pc = tl_mpfr_prec > 0 ? tl_mpfr_prec : MPFR_DEFAULT_PREC; if (pc > *prec) *prec = pc; }
    *ea = out[0]; *eb = out[1];
    return true;
}

/* The exact integer result as a flonum. `sign_of` gives the sign a zero
 * result carries (-0.0 when it is negative), as C's fmod and IEEE division
 * would; a result that is not zero keeps its own sign. */
static val_t int_div_flonum_result(val_t exact, double sign_of, mpfr_prec_t prec) {
    if (prec > 0) {   /* an MPFR operand: the result is MPFR at the working precision */
        val_t r = mpfr_coerce(exact, prec);
        if (mpfr_zero_p(as_mpfr(r)->x)) mpfr_setsign(as_mpfr(r)->x, as_mpfr(r)->x, signbit(sign_of) != 0, MPFR_RNDN);
        return r;
    }
    double d = num_to_double(exact);
    if (d == 0.0) d = copysign(0.0, sign_of);
    return num_make_float(d);
}

val_t num_quotient(val_t a, val_t b) {
    if (vis_fixnum(a) && vis_fixnum(b)) {
        intptr_t ia = vunfix(a), ib = vunfix(b);
        if (ib == 0) scm_raise_code(EC_DIVISION_BY_ZERO, "quotient: division by zero");
        /* FIXNUM_MIN / -1 is one past FIXNUM_MAX: vfix would wrap it to the
         * wrong sign (#697), so that one pair takes the mpz path below. */
        if (!(ib == -1 && ia == FIXNUM_MIN))
            return vfix(ia / ib);  /* C11 truncation towards zero */
    }
    val_t ea, eb; mpfr_prec_t pr;
    if (int_div_flonum_operands(a, b, "quotient", &ea, &eb, &pr)) {
        /* the sign of a quotient that is zero: that of a/b */
        double sa = copysign(1.0, num_to_double(a)), sb = copysign(1.0, num_to_double(b));
        return int_div_flonum_result(num_quotient(ea, eb), sa * sb, pr);
    }
    if (num_is_zero(b)) scm_raise_code(EC_DIVISION_BY_ZERO, "quotient: division by zero");
    mpz_t za,zb,zr; mpz_init(za); mpz_init(zb); mpz_init(zr);
    to_mpz(za,a); to_mpz(zb,b); mpz_tdiv_q(zr,za,zb);
    val_t r=make_big_from_mpz(zr); mpz_clear(za); mpz_clear(zb); mpz_clear(zr); return r;
}

val_t num_remainder(val_t a, val_t b) {
    if (vis_fixnum(a) && vis_fixnum(b)) {
        intptr_t ib = vunfix(b);
        if (ib == 0) scm_raise_code(EC_DIVISION_BY_ZERO, "remainder: division by zero");
        return vfix(vunfix(a) % ib);
    }
    val_t ea, eb; mpfr_prec_t pr;
    if (int_div_flonum_operands(a, b, "remainder", &ea, &eb, &pr))
        return int_div_flonum_result(num_remainder(ea, eb), num_to_double(a), pr);
    if (num_is_zero(b)) scm_raise_code(EC_DIVISION_BY_ZERO, "remainder: division by zero");
    mpz_t za,zb,zr; mpz_init(za); mpz_init(zb); mpz_init(zr);
    to_mpz(za,a); to_mpz(zb,b); mpz_tdiv_r(zr,za,zb);
    val_t r=make_big_from_mpz(zr); mpz_clear(za); mpz_clear(zb); mpz_clear(zr); return r;
}

val_t num_modulo(val_t a, val_t b) {
    /* Two fixnums: the C remainder, moved to the sign of b. |r| < |b|, so the
     * result stays a fixnum (#646). The error is the one num_remainder gives. */
    if (vis_fixnum(a) && vis_fixnum(b)) {
        intptr_t ib = vunfix(b);
        if (ib == 0) scm_raise_code(EC_DIVISION_BY_ZERO, "remainder: division by zero");
        intptr_t r = vunfix(a) % ib;
        if (r != 0 && ((r < 0) != (ib < 0))) r += ib;
        return vfix(r);
    }
    val_t ea, eb; mpfr_prec_t pr;
    if (int_div_flonum_operands(a, b, "modulo", &ea, &eb, &pr))
        return int_div_flonum_result(num_modulo(ea, eb), 1.0, pr);
    /* Modulo has the same sign as b */
    val_t r = num_remainder(a, b);
    if (!num_is_zero(r) && (num_is_negative(r) != num_is_negative(b)))
        r = num_add(r, b);
    return r;
}

/* floor-quotient and floor-remainder: the quotient rounded toward minus
 * infinity, and the remainder that goes with it, which is modulo. Exact
 * integers go through mpz; an integer flonum is handled as above. */
val_t num_floor_quotient(val_t a, val_t b) {
    val_t ea, eb; mpfr_prec_t pr;
    if (int_div_flonum_operands(a, b, "floor-quotient", &ea, &eb, &pr)) {
        double sa = copysign(1.0, num_to_double(a)), sb = copysign(1.0, num_to_double(b));
        return int_div_flonum_result(num_floor_quotient(ea, eb), sa * sb, pr);
    }
    if (vis_fixnum(a) && vis_fixnum(b)) {
        intptr_t ia = vunfix(a), ib = vunfix(b);
        if (ib == 0) scm_raise_code(EC_DIVISION_BY_ZERO, "floor-quotient: division by zero");
        if (ib != -1) {   /* FIXNUM_MIN / -1 is not a fixnum: mpz below */
            intptr_t q = ia / ib;
            if (ia % ib != 0 && ((ia < 0) != (ib < 0))) q--;
            return vfix(q);
        }
    }
    if (num_is_zero(b)) scm_raise_code(EC_DIVISION_BY_ZERO, "floor-quotient: division by zero");
    mpz_t za,zb,zr; mpz_init(za); mpz_init(zb); mpz_init(zr);
    to_mpz(za,a); to_mpz(zb,b); mpz_fdiv_q(zr,za,zb);
    val_t r=make_big_from_mpz(zr); mpz_clear(za); mpz_clear(zb); mpz_clear(zr); return r;
}

val_t num_floor_remainder(val_t a, val_t b) { return num_modulo(a, b); }

/* Euclid on machine words, for gcd and lcm of two fixnums (#646). The
 * magnitude of the smallest fixnum is 2^61, which is not a fixnum: a result
 * above FIXNUM_MAX (and an lcm that overflows) takes the mpz path below. */
static inline uint64_t fix_abs_u64(intptr_t n) {
    return n < 0 ? (uint64_t)0 - (uint64_t)n : (uint64_t)n;
}
static inline uint64_t gcd_u64(uint64_t a, uint64_t b) {
    while (b) { uint64_t t = a % b; a = b; b = t; }
    return a;
}

val_t num_gcd(val_t a, val_t b) {
    if (vis_fixnum(a) && vis_fixnum(b)) {
        uint64_t g = gcd_u64(fix_abs_u64(vunfix(a)), fix_abs_u64(vunfix(b)));
        if (g <= (uint64_t)FIXNUM_MAX) return vfix((intptr_t)g);
    }
    mpz_t za,zb,zr; mpz_init(za); mpz_init(zb); mpz_init(zr);
    to_mpz(za,a); to_mpz(zb,b);
    mpz_abs(za,za); mpz_abs(zb,zb);
    mpz_gcd(zr,za,zb);
    val_t r=make_big_from_mpz(zr); mpz_clear(za); mpz_clear(zb); mpz_clear(zr); return r;
}

val_t num_lcm(val_t a, val_t b) {
    if (vis_fixnum(a) && vis_fixnum(b)) {
        uint64_t ua = fix_abs_u64(vunfix(a)), ub = fix_abs_u64(vunfix(b));
        if (ua == 0 || ub == 0) return vfix(0);
        uint64_t l;
        if (!__builtin_mul_overflow(ua / gcd_u64(ua, ub), ub, &l) && l <= (uint64_t)FIXNUM_MAX)
            return vfix((intptr_t)l);
    }
    check_product(a, b, "lcm");
    mpz_t za,zb,zr; mpz_init(za); mpz_init(zb); mpz_init(zr);
    to_mpz(za,a); to_mpz(zb,b);
    mpz_abs(za,za); mpz_abs(zb,zb);
    mpz_lcm(zr,za,zb);
    val_t r=make_big_from_mpz(zr); mpz_clear(za); mpz_clear(zb); mpz_clear(zr); return r;
}

/* ---- Rounding ---- */
/* Forward-mode differentiation through a transcendental function (#438).
 * A surreal x0 + d, d infinitesimal, maps to f(x0) + f'(x0)·d: the ε part of
 * the result is f'(x0) times the ε part of the argument, which is what
 * (auto-diff f x) reads. Only the first-order term is right: the d² and higher
 * terms of the result are not (f'' is not applied), so the ε² coefficient of
 * a lifted function is not meaningful. An argument with
 * an infinite part, or a point where f or f' is not real, raises: the
 * result used to be the standard part's value, silently without the ε part. */
static void sur_split(val_t v, val_t *x0, val_t *delta) {
    if (!sur_finite_p(v))
        scm_raise(V_FALSE, "a surreal argument with an infinite part has no derivative here");
    *x0    = sur_real_part(v);
    *delta = sur_sub(v, sur_from_val(*x0));
}
static val_t sur_real_or_raise(val_t r, const char *name) {
    if (vis_complex(r) || vis_symbolic(r) || num_is_nan(r))
        scm_raise(V_FALSE, "%s: the value or its derivative is not real at this point", name);
    return r;
}
static val_t sur_lift(val_t v, const char *name, val_t (*f)(val_t), val_t (*df)(val_t)) {
    val_t x0, delta;
    sur_split(v, &x0, &delta);
    if (sur_is_zero(delta)) return f(x0);
    sur_check_not_nested(delta, name);
    val_t fx  = sur_real_or_raise(f(x0), name);
    val_t dfx = sur_real_or_raise(df(x0), name);
    return sur_add(sur_from_val(fx), sur_mul(sur_from_val(dfx), delta));
}
/* floor, ceiling, truncate and round are flat between the jumps: f(x0 + d) is
 * f(x0) for an infinitesimal d, so the result is real and its derivative 0 (#438). */
static val_t sur_step(val_t v, val_t (*f)(val_t)) {
    val_t x0, delta;
    sur_split(v, &x0, &delta);
    return f(x0);
}
#define SUR_DERIV(fname, expr) static val_t fname(val_t x) { return expr; }
#define ONE vfix(1)
SUR_DERIV(d_sin,   num_cos(x))
SUR_DERIV(d_cos,   num_neg(num_sin(x)))
SUR_DERIV(d_tan,   num_div(ONE, num_mul(num_cos(x), num_cos(x))))
SUR_DERIV(d_sqrt,  num_div(ONE, num_mul(vfix(2), num_sqrt(x))))
SUR_DERIV(d_exp,   num_exp(x))
SUR_DERIV(d_log,   num_div(ONE, x))
SUR_DERIV(d_asin,  num_div(ONE, num_sqrt(num_sub(ONE, num_mul(x, x)))))
SUR_DERIV(d_acos,  num_neg(num_div(ONE, num_sqrt(num_sub(ONE, num_mul(x, x))))))
SUR_DERIV(d_atan,  num_div(ONE, num_add(ONE, num_mul(x, x))))
SUR_DERIV(d_sinh,  num_cosh(x))
SUR_DERIV(d_cosh,  num_sinh(x))
SUR_DERIV(d_tanh,  num_div(ONE, num_mul(num_cosh(x), num_cosh(x))))
SUR_DERIV(d_asinh, num_div(ONE, num_sqrt(num_add(num_mul(x, x), ONE))))
SUR_DERIV(d_acosh, num_div(ONE, num_sqrt(num_sub(num_mul(x, x), ONE))))
SUR_DERIV(d_atanh, num_div(ONE, num_sub(ONE, num_mul(x, x))))
#undef ONE

val_t num_floor(val_t v) {
    if (vis_symbolic(v)) return sx_floor(v);
    if (vis_complex(v)) scm_raise(V_FALSE, "no ordering on complex numbers");
    if (vis_surreal(v)) return sur_step(v, num_floor);
    if (vis_mpfr(v))  return mpfr_num_floor(v);
    if (vis_flonum(v)) return num_make_float(floor(vfloat(v)));
    if (vis_rational(v)) {
        mpz_t r; mpz_init(r);
        mpz_fdiv_q(r, mpq_numref(as_rat(v)->q), mpq_denref(as_rat(v)->q));
        val_t res = make_big_from_mpz(r); mpz_clear(r); return res;
    }
    return v; /* fixnum/bignum already exact integer */
}
val_t num_ceiling(val_t v) {
    if (vis_symbolic(v)) return sx_ceiling(v);
    if (vis_complex(v)) scm_raise(V_FALSE, "no ordering on complex numbers");
    if (vis_surreal(v)) return sur_step(v, num_ceiling);
    if (vis_mpfr(v))  return mpfr_num_ceiling(v);
    if (vis_flonum(v)) return num_make_float(ceil(vfloat(v)));
    if (vis_rational(v)) {
        mpz_t r; mpz_init(r);
        mpz_cdiv_q(r, mpq_numref(as_rat(v)->q), mpq_denref(as_rat(v)->q));
        val_t res = make_big_from_mpz(r); mpz_clear(r); return res;
    }
    return v;
}
val_t num_truncate(val_t v) {
    if (vis_symbolic(v)) return sx_truncate(v);
    if (vis_complex(v)) scm_raise(V_FALSE, "no ordering on complex numbers");
    if (vis_surreal(v)) return sur_step(v, num_truncate);
    if (vis_mpfr(v))  return mpfr_num_truncate(v);
    if (vis_flonum(v)) return num_make_float(trunc(vfloat(v)));
    if (vis_rational(v)) {
        mpz_t r; mpz_init(r);
        mpz_tdiv_q(r, mpq_numref(as_rat(v)->q), mpq_denref(as_rat(v)->q));
        val_t res = make_big_from_mpz(r); mpz_clear(r); return res;
    }
    return v;
}
val_t num_round(val_t v) {
    if (vis_symbolic(v)) return sx_round(v);
    if (vis_complex(v)) scm_raise(V_FALSE, "no ordering on complex numbers");
    if (vis_surreal(v)) return sur_step(v, num_round);
    if (vis_mpfr(v))  return mpfr_num_round(v);
    if (vis_flonum(v)) {
        double d = vfloat(v);
        double rounded = round(d);
        /* Break tie: round to even */
        if (fabs(d - rounded) == 0.5 && fmod(rounded, 2.0) != 0.0)
            rounded -= (rounded > d) ? 1.0 : -1.0;
        /* -1.0 - -1.0 is +0.0, so (round -0.5) lost its sign (#682). A
         * result that rounds to zero keeps the sign of the argument. */
        return num_make_float(copysign(rounded, d));
    }
    if (vis_rational(v)) {
        /* Banker's rounding: compute floor(n/d), then check remainder * 2 vs d */
        mpz_t q, r, two_r, d; mpz_init(q); mpz_init(r); mpz_init(two_r); mpz_init(d);
        mpz_fdiv_qr(q, r, mpq_numref(as_rat(v)->q), mpq_denref(as_rat(v)->q));
        mpz_set(d, mpq_denref(as_rat(v)->q));
        mpz_mul_2exp(two_r, r, 1); /* two_r = 2*r */
        int cmp = mpz_cmp(two_r, d);
        if (cmp > 0) mpz_add_ui(q, q, 1);          /* round up */
        else if (cmp == 0 && mpz_odd_p(q)) mpz_add_ui(q, q, 1); /* tie: to even */
        val_t res = make_big_from_mpz(q);
        mpz_clear(q); mpz_clear(r); mpz_clear(two_r); mpz_clear(d);
        return res;
    }
    return v;
}

/* ---- Transcendentals ---- */
/* A real argument outside the real domain of asin, acos, acosh, atanh or
 * expt has a complex value (R7RS 6.2.6); libm answers NaN (#679). These are
 * the principal values of the R7RS formulas written out for a real argument,
 * so the real or imaginary part that is exactly zero is exactly 0.0 and
 * nothing is lost to the log of a complex number. */
static val_t real_domain_complex(double re, double im) {
    return num_make_complex(num_make_float(re), num_make_float(im));
}

/* expt of an MPFR value, or of an exact number to an MPFR exponent, with a
 * non-integer exponent (#687). It used to fall to libm's pow and return a flonum.
 * A negative base to a non-integer power is complex, |b|^e (cos(pi e) + i sin(pi e)),
 * in MPFR at the working precision; a half-integer power has an exactly zero real
 * part, and the power 1/2 is sqrt, as for the flonums (#679). */
static val_t mpfr_expt_general(val_t base, val_t exp) {
    mpfr_prec_t p = tl_mpfr_prec > 0 ? tl_mpfr_prec : MPFR_DEFAULT_PREC;
    if (vis_mpfr(base) && mpfr_val_prec(base) > p) p = mpfr_val_prec(base);
    if (vis_mpfr(exp)  && mpfr_val_prec(exp)  > p) p = mpfr_val_prec(exp);
    val_t bv = vis_mpfr(base) ? base : mpfr_coerce(base, p);
    val_t ev = vis_mpfr(exp)  ? exp  : mpfr_coerce(exp,  p);
    mpfr_srcptr B = as_mpfr(bv)->x, E = as_mpfr(ev)->x;
    if (!(mpfr_sgn(B) < 0 && mpfr_number_p(E) && !mpfr_integer_p(E)))
        return mpfr_num_expt(base, exp);
    if (mpfr_cmp_d(E, 0.5) == 0) return num_sqrt(bv);
    mpfr_rnd_t rnd = tl_mpfr_rnd;
    val_t absb = mpfr_num_abs(bv), mod = mpfr_make(p), two = mpfr_make(p);
    mpfr_set_ui(as_mpfr(two)->x, 2, rnd);
    mpfr_fmod(as_mpfr(mod)->x, E, as_mpfr(two)->x, rnd);       /* exact: e mod 2 */
    val_t m = mpfr_make(p);
    mpfr_pow(as_mpfr(m)->x, as_mpfr(absb)->x, E, rnd);
    mpfr_srcptr K = as_mpfr(mod)->x;
    val_t c = mpfr_make(p), s = mpfr_make(p);
    bool half = false;
    if (mpfr_cmp_d(K, 0.5) == 0 || mpfr_cmp_d(K, -1.5) == 0)       { half = true; mpfr_set_si(as_mpfr(s)->x,  1, rnd); }
    else if (mpfr_cmp_d(K, -0.5) == 0 || mpfr_cmp_d(K, 1.5) == 0)  { half = true; mpfr_set_si(as_mpfr(s)->x, -1, rnd); }
    else {
        val_t pi = mpfr_c_pi(p), t = mpfr_make(p);
        mpfr_mul(as_mpfr(t)->x, K, as_mpfr(pi)->x, rnd);
        mpfr_sin_cos(as_mpfr(s)->x, as_mpfr(c)->x, as_mpfr(t)->x, rnd);
    }
    val_t im = mpfr_make(p), re;
    mpfr_mul(as_mpfr(im)->x, as_mpfr(m)->x, as_mpfr(s)->x, rnd);
    if (half) re = num_make_float(0.0);
    else { re = mpfr_make(p); mpfr_mul(as_mpfr(re)->x, as_mpfr(m)->x, as_mpfr(c)->x, rnd); }
    return num_make_complex(re, im);
}

/* r (cos ph + i sin ph) with r = exp(lr), for a phase ph that is itself rounded (an exponent times
 * an argument), where r may have overflowed to infinity: a part is the exponential of lr plus
 * the log of |cosine| or |sine|, which is finite where r overflowed by less than the cosine
 * shrinks it; otherwise an infinity with the sign of the cosine or sine, or 0 where that is zero
 * to within the phase's own error (|ph| 2^-52); a phase known to less than a hundredth of a
 * radian gives NaN, whatever the sign would be (#721). */
static val_t polar_value(long double lr, long double ph) {
    double r = lr > 709.78L ? INFINITY : (double)expl(lr);
    double c = (double)cosl(ph), sn = (double)sinl(ph);
    if (!isinf(r)) return num_make_complex(num_make_float(r * c), num_make_float(r * sn));
    double err = (double)fabsl(ph) * 2.220446049250313e-16;
    if (err >= 0.01) return num_make_complex(num_make_float(NAN), num_make_float(NAN));
#define POLAR_PART(x) (fabs(x) <= err ? 0.0 \
        : copysign((double)(lr + logl(fabsl((long double)(x))) > 709.78L ? INFINITY : expl(lr + logl(fabsl((long double)(x))))), (x)))
    return num_make_complex(num_make_float(POLAR_PART(c)), num_make_float(POLAR_PART(sn)));
#undef POLAR_PART
}

static double exp_overflow_probe(double x) { return exp(x); }

val_t num_expt(val_t base, val_t exp) {
    if (vis_symbolic(base) || vis_symbolic(exp)) return sx_expt(base, exp);
    if (vis_surreal(exp) && sur_finite_p(exp)) {   /* b^(x0 + d) = exp((x0 + d)·log b) (#438) */
        val_t x0, delta;
        sur_split(exp, &x0, &delta);
        if (sur_is_zero(delta)) return num_expt(base, x0);
        if (num_is_zero(base))
            scm_raise(V_FALSE, "expt: zero to a surreal power has no derivative");
        val_t lb = vis_surreal(base) ? num_log(base) : sur_real_or_raise(num_log(base), "expt");
        return num_exp(num_mul(exp, lb));
    }
    if (vis_surreal(base)) return sur_expt(base, exp);
    /* The most negative fixnum has no negation: -e wraps to itself and the cases below
     * would recurse for ever. b^e = b^(e+1) / b. */
    if (vis_fixnum(exp) && vunfix(exp) == FIXNUM_MIN)
        return num_div(num_expt(base, vfix(FIXNUM_MIN + 1)), base);
    /* Integer/rational base ^ fixnum exponent: use GMP for efficiency */
    if ((vis_fixnum(base) || vis_bignum(base) || vis_rational(base)) && vis_fixnum(exp)) {
        long e = vunfix(exp);
        if (e == 0) return vfix(1);
        if (e == 1) return base;
        if (e > 0) {
            check_power(base, e);
            if (vis_fixnum(base)) {
                mpz_t z; mpz_init(z);
                mpz_set_si(z, vunfix(base));
                mpz_pow_ui(z, z, (unsigned long)e);
                val_t r = make_big_from_mpz(z); mpz_clear(z); return r;
            }
            if (vis_bignum(base)) {
                mpz_t z; mpz_init(z);
                mpz_pow_ui(z, as_big(base)->z, (unsigned long)e);
                val_t r = make_big_from_mpz(z); mpz_clear(z); return r;
            }
            /* vis_rational */
            mpz_t n, d; mpz_init(n); mpz_init(d);
            mpz_pow_ui(n, mpq_numref(as_rat(base)->q), (unsigned long)e);
            mpz_pow_ui(d, mpq_denref(as_rat(base)->q), (unsigned long)e);
            val_t r = num_make_rational(make_big_from_mpz(n), make_big_from_mpz(d));
            mpz_clear(n); mpz_clear(d); return r;
        }
        /* e < 0: b^-n = 1 / b^n */
        return num_div(vfix(1), num_expt(base, vfix(-e)));
    }
    /* Any numeric base ^ fixnum exponent: repeated squaring via num_mul */
    if (vis_fixnum(exp) && !vis_surreal(base) && !vis_symbolic(base)) {
        long e = vunfix(exp);
        if (e == 0) return vfix(1);
        if (e == 1) return base;
        if (e < 0) {
            val_t pw = num_expt(base, vfix(-e));
            /* 1 / z^n where z^n overflowed to an infinity or underflowed to 0: the reciprocal of an
             * infinite number is 0 and of 0 is infinite, by the phase (#721); num_div gives NaN */
            if (vis_complex(base) && vis_complex(pw) && vis_flonum(as_cpx(pw)->real) && vis_flonum(as_cpx(pw)->imag)) {
                double pr = vfloat(as_cpx(pw)->real), pi_ = vfloat(as_cpx(pw)->imag);
                double a = num_to_double(as_cpx(base)->real), bi = num_to_double(as_cpx(base)->imag);
                if (isfinite(a) && isfinite(bi) && (isinf(pr) || isinf(pi_) || (pr == 0.0 && pi_ == 0.0)))
                    return polar_value((long double)e * logl(hypotl(a, bi)), (long double)e * (long double)atan2(bi, a));
            }
            return num_div(vfix(1), pw);
        }
        val_t result = vfix(1), b = base;
        for (long n = e; n > 0; n >>= 1) {
            if (n & 1) result = num_mul(result, b);
            if (n > 1) b = num_mul(b, b);
        }
        /* A complex flonum base whose power overflows: the product of two infinite parts is
         * inf - inf, a NaN, where the magnitude is merely too large. Take the polar form (#721). */
        if (vis_complex(result) && (num_is_nan(as_cpx(result)->real) || num_is_nan(as_cpx(result)->imag)) &&
            vis_complex(base)) {
            double a = num_to_double(as_cpx(base)->real), bi = num_to_double(as_cpx(base)->imag);
            if (isfinite(a) && isfinite(bi))
                return polar_value((long double)e * logl(hypotl(a, bi)), (long double)e * (long double)atan2(bi, a));
        }
        return result;
    }
    if (MPFR_PAIR(base, exp)) return mpfr_expt_general(base, exp);
    /* A quaternion or an octonion to a real power: exp(e log b), in the
     * subalgebra b generates (#684, #686). Each part of log b is scaled, so the
     * zero parts do not meet an infinite one. */
    if ((vis_oct(base) || vis_quat(base)) && !vis_complex(exp) && !vis_oct(exp) && !vis_quat(exp)) {
        double ed = num_to_double(exp), l[8];
        if (ed == 0.0) return num_make_float(1.0);
        if (ed == 0.5) return num_sqrt(base);   /* exact for a negative real, and equal to (sqrt b) */
        oct_unpack(num_log(base), l);
        for (int i = 0; i < 8; i++) l[i] *= ed;   /* each part: 0 * -inf is not formed (log 0 = -inf + 0 e1...) */
        return num_exp(vis_quat(base) ? num_make_quat(l[0], l[1], l[2], l[3]) : num_make_oct(l));
    }
    /* A complex base or exponent: b^e = exp(e log b), the principal value (#706). The real
     * code below would take the real parts and drop the imaginary ones. */
    if ((vis_complex(base) || vis_complex(exp)) && !vis_quat(base) && !vis_quat(exp) &&
        !vis_oct(base) && !vis_oct(exp)) {
        /* an exponent a + 0.0i is the real exponent a */
        if (vis_complex(exp) && num_is_zero(as_cpx(exp)->imag)) return num_expt(base, num_inexact(as_cpx(exp)->real));   /* the part is inexact: 0.0 */
        if (num_is_zero(base)) {
            /* 0^0 is 1; 0^e is 0 when Re e > 0; for another e it has no value (R7RS leaves it open) */
            if (num_is_zero(exp)) return (vis_exact(exp) && !vis_complex(exp)) ? vfix(1) : num_make_float(1.0);
            double re = num_to_double(num_real_part(exp));
            if (re > 0.0) return vis_exact(base) ? vfix(0) : num_make_float(0.0);
            if (vis_exact(base)) scm_raise(V_FALSE, "expt: zero to a power whose real part is not positive");
            return num_make_complex(num_make_float(NAN), num_make_float(NAN));
        }
        if (vis_rational(exp) && mpq_cmp_si(as_rat(exp)->q, 1, 2) == 0 && vis_complex(base))
            return num_sqrt(base);
        /* a real exponent with an integer value: repeated multiplication, which is exact where
         * the parts are (1+i)^2.0 is 2.0i and not 1.2e-16 + 2.0i */
        if (!vis_complex(exp) && !vis_rational(exp)) {
            double ed = num_to_double(exp);
            if (ed == floor(ed) && fabs(ed) <= 1024.0) {
                val_t r = num_expt(base, vfix((long)ed));
                return vis_flonum(exp) ? num_inexact(r) : r;
            }
        }
        val_t w = num_mul(exp, num_log(base));
        /* the magnitude overflows: the phase is e log b, rounded, so the sign rules of polar_value */
        if (vis_complex(w) && isfinite(num_to_double(as_cpx(w)->real)) && isfinite(num_to_double(as_cpx(w)->imag)) &&
            isinf(exp_overflow_probe(num_to_double(as_cpx(w)->real))))
            return polar_value((long double)num_to_double(as_cpx(w)->real), (long double)num_to_double(as_cpx(w)->imag));
        return num_exp(w);
    }
    double b = num_to_double(base), e = num_to_double(exp);
    double r = pow(b, e);
    /* A negative base to a non-integer power: b^e = |b|^e (cos(pi e) + i sin(pi e)),
     * the principal value exp(e log b). The square root keeps its exact form. */
    if (isnan(r) && b < 0 && isfinite(b) && isfinite(e)) {
        if (vis_rational(exp) && mpq_cmp_si(as_rat(exp)->q, 1, 2) == 0)
            return num_sqrt(base);
        /* fmod is exact, so the phase is computed from e mod 2 and not from
         * pi*e, which is off by ~1e-13 for a large e and then multiplied by
         * |b|^e. A half-integer exponent has an exactly zero real part. */
        double m = pow(-b, e), k = fmod(e, 2.0), c, s;
        if (fabs(k) == 0.5)      { c = 0.0; s = k > 0 ? 1.0 : -1.0; }
        else if (fabs(k) == 1.5) { c = 0.0; s = k > 0 ? -1.0 : 1.0; }
        else                     { c = cos(M_PI * k); s = sin(M_PI * k); }
        return real_domain_complex(c == 0.0 ? 0.0 : m * c, m * s);
    }
    return num_make_float(r);
}

/* The even power of two 2^e that brings the largest of n finite parts near 1, or 0
 * when no part is at or above 2^510 or one is not finite. A hypot of up to eight
 * parts of 2^510 or less cannot overflow; parts scaled by 2^-e cannot either. A
 * norm, square root or logarithm is then taken of the scaled parts and corrected:
 * |2^e q| = 2^e |q|, sqrt(2^e q) = 2^(e/2) sqrt(q), log(2^e q) = log q + e ln 2
 * (#755). */
static int big_parts_scale(const double *p, int n) {
    double m = 0.0;
    for (int i = 0; i < n; i++) {
        if (!isfinite(p[i])) return 0;
        m = fmax(m, fabs(p[i]));
    }
    if (m < 0x1p510) return 0;
    int e;
    (void)frexp(m, &e);
    return e & ~1;
}

/* Rebuild a quaternion with the same unit-pure direction as q, but with the given
   scalar part and pure-part magnitude.  When q has no pure part (pure real), the
   pure result lands on the canonical +i axis so the principal root is well-defined. */
static val_t quat_assemble(const Quaternion *q, double scalar, double vscale) {
    double b = q->b, c = q->c, d = q->d;
    double vnorm = hypot(hypot(b, c), d);   /* the squares overflow above 1e154 and underflow below 1e-154 (#702) */
    if (isinf(vnorm) && isfinite(b) && isfinite(c) && isfinite(d)) {
        /* finite parts whose norm is over DBL_MAX: the direction does not change
         * with the scale, and a quarter of each part has a finite norm (#755) */
        b *= 0.25; c *= 0.25; d *= 0.25;
        vnorm = hypot(hypot(b, c), d);
    } else if (isinf(vnorm)) {
        /* infinite parts: the direction is that of the infinite ones (inf / inf is NaN) */
        b = isinf(b) ? copysign(1.0, b) : copysign(0.0, b);
        c = isinf(c) ? copysign(1.0, c) : copysign(0.0, c);
        d = isinf(d) ? copysign(1.0, d) : copysign(0.0, d);
        vnorm = hypot(hypot(b, c), d);
    }
    if (vnorm == 0.0)
        return num_make_quat(scalar, vscale, 0.0, 0.0);
    /* b / vnorm is at most 1: vscale / vnorm first would overflow for a subnormal vnorm */
#define QA_PART(x) ((x) == 0.0 ? (x) : (x) / vnorm * vscale)   /* a zero part stays 0 where vscale is infinite */
    return num_make_quat(scalar, QA_PART(b), QA_PART(c), QA_PART(d));
#undef QA_PART
}

/* #895: atan and asinh of a complex with a double part go through the C
 * library's catan and casinh, which do not overflow for large parts (the
 * formulas through ln did, giving NaN for (atan 0+1e160i)), and which follow
 * the sign of a zero real part on the cuts of the imaginary axis, as R7RS's
 * definition of atan does with signed zeros. An exact zero real part is
 * neither sign: it is given the sign of the imaginary part, which puts it on
 * the side of the cut that R7RS's formula gives it with exact arithmetic, and
 * its result's zero real part is +0. For every complex whose parts are real
 * numbers that fit a double: the result is inexact anyway. */
static bool complex_fits_double(val_t v) {
    val_t re = as_cpx(v)->real, im = as_cpx(v)->imag;
    if (!(vis_fixnum(re) || vis_bignum(re) || vis_rational(re) || vis_flonum(re)) ||
        !(vis_fixnum(im) || vis_bignum(im) || vis_rational(im) || vis_flonum(im)))
        return false;
    /* an inexact part may be infinite; an exact one must fit a double */
    return (vis_flonum(re) || isfinite(num_to_double(re))) &&
           (vis_flonum(im) || isfinite(num_to_double(im)));
}
/* catan z = -i catanh(iz), as C99 G.6 defines it: Annex G gives catanh's
 * special values (the poles at +-i among them), and libm's own catan does
 * not always follow them ((atan 0+1i) was pi/4 + inf i on macOS). */
static _Complex double catan_via_catanh(_Complex double z) {
    /* the poles at +-i: catanh(-+1 +- i0) is -+inf +- i0 (G.6.2.3), which
     * macOS's catanh does not give either */
    if (creal(z) == 0.0 && fabs(cimag(z)) == 1.0)
        return CMPLX(creal(z), copysign(INFINITY, cimag(z)));
    _Complex double w = catanh(CMPLX(-cimag(z), creal(z)));
    return CMPLX(cimag(w), -creal(w));
}
/* Negative, or -0.0: the side a zero takes for the sign of a result's zero part. */
static bool num_negative_or_minus_zero(val_t v) {
    return vis_flonum(v) ? signbit(vfloat(v)) != 0 : num_is_negative(v);
}
/* complex_inverse gives an underflowed or zero part as +0.0: give it the sign
 * of y, the sign C99 gives the imaginary part of atan and asinh. */
static val_t zero_with_sign_of(val_t part, val_t y) {
    if (vis_flonum(part) && vfloat(part) == 0.0)
        return num_make_float(num_negative_or_minus_zero(y) ? -0.0 : 0.0);
    return part;
}
static val_t complex_fn_libm(val_t v, _Complex double (*f)(_Complex double)) {
    val_t re = as_cpx(v)->real;
    double y = num_to_double(as_cpx(v)->imag);
    bool exact_zero = re == vfix(0);
    double x = exact_zero ? copysign(0.0, y) : num_to_double(re);
    _Complex double w = f(CMPLX(x, y));
    double wr = creal(w);
    if (exact_zero && wr == 0.0) wr = 0.0;
    return num_make_complex(num_make_float(wr), num_make_float(cimag(w)));
}

/* A function of a quaternion through its complex function: a + v lies in the
 * plane of a + |v| i, so f(a + v) = Re f(a + |v| i) + (v/|v|) Im f(a + |v| i).
 * The complex functions handle large and infinite parts (#877); the
 * quaternion formulas squared the vector part (overflow above 1e154) and took
 * tan as sin / cos (inf / inf) (#896). */
static val_t quat_apply(val_t v, val_t (*cf)(val_t)) {
    Quaternion *q = as_quat(v);
    val_t z = num_make_complex(num_make_float(q->a), num_make_float(hypot(hypot(q->b, q->c), q->d)));
    val_t w = cf(z);
    return quat_assemble(q, num_to_double(num_real_part(w)), num_to_double(num_imag_part(w)));
}

/* A function of an octonion: a real part a and a vector part of length n
 * generate a copy of the complex numbers, since one octonion lies in an
 * associative subalgebra, so f(a + v) = Re f(a + n i) + (v/n) Im f(a + n i).
 * The same rule as for a quaternion. A real octonion (n = 0) puts the
 * imaginary part on e1, as quat_assemble does (#684). */
static val_t oct_apply(val_t v, val_t (*cf)(val_t)) {
    const double *e = as_oct(v)->e;
    /* Parts at or above 2^510 are scaled first, so that the vector part's length
     * does not overflow when every part is finite: its direction is the same,
     * and sqrt and log are corrected for the scale (#755). The other functions
     * are given the unscaled length, which may be infinite. */
    int k = big_parts_scale(e, 8);
    double es[8];
    for (int i = 0; i < 8; i++) es[i] = ldexp(e[i], -k);
    double ns = 0.0;
    for (int i = 1; i < 8; i++) ns = hypot(ns, es[i]);   /* no underflow of the squares */
    bool scaled = k != 0 && (cf == num_sqrt || cf == num_log);
    double a = scaled ? es[0] : e[0], n = scaled ? ns : ldexp(ns, k);
    val_t w = cf(num_make_complex(num_make_float(a), num_make_float(n)));
    double re = num_to_double(num_real_part(w)), im = num_to_double(num_imag_part(w));
    if (scaled && cf == num_sqrt) { re = ldexp(re, k / 2); im = ldexp(im, k / 2); }
    if (scaled && cf == num_log)  re += k * M_LN2;
    /* The direction of the vector part. With an infinite part ns is infinite
     * and es[i] / ns is inf / inf: the direction is that of the infinite parts,
     * as in quat_assemble (#877). */
    double dir[8], dn = ns;
    for (int i = 1; i < 8; i++) dir[i] = es[i];
    if (isinf(ns)) {
        dn = 0.0;
        for (int i = 1; i < 8; i++) {
            dir[i] = isinf(es[i]) ? copysign(1.0, es[i]) : copysign(0.0, es[i]);
            dn = hypot(dn, dir[i]);
        }
    }
    double r[8] = {0};
    r[0] = re;
    if (ns == 0.0) r[1] = im;
    else for (int i = 1; i < 8; i++) r[i] = dir[i] == 0.0 ? 0.0 : dir[i] / dn * im;   /* a zero part stays +0.0 */
    return num_make_oct(r);
}

/* The principal square root of a + b i. Computed here because libm cannot be relied on: on
 * macOS 26 csqrt(-1 + 3e-200 i) has a real part of 0 instead of 1.5e-200 (#743). The larger part
 * of the root is w = sqrt((|a| + |a + b i|) / 2), found with the parts scaled by an even power
 * of two so nothing overflows or underflows; the smaller part is |b| / 2w, from the unscaled b.
 * Zero imaginary parts, infinities and NaNs keep the C library's special values. */
static double _Complex principal_csqrt(double a, double b) {
    if (b == 0.0 || !isfinite(a) || !isfinite(b)) return csqrt(CMPLX(a, b));
    int e;
    (void)frexp(fmax(fabs(a), fabs(b)), &e);
    e &= ~1;
    double as = ldexp(a, -e), bs = ldexp(b, -e);
    double w = ldexp(sqrt((fabs(as) + hypot(as, bs)) * 0.5), e / 2);
    double other = fabs(b) / w * 0.5;
    return a >= 0.0 ? CMPLX(w, copysign(other, b)) : CMPLX(other, copysign(w, b));
}

/* sqrt of |v| for an exact integer or ratio, when that is exact. *neg says v was
 * negative. False if v is not such a number or |v| has no exact root. */
static bool exact_sqrt_parts(val_t v, val_t *root, bool *neg) {
    mpz_t n, d;
    if (vis_rational(v)) {
        mpz_init_set(n, mpq_numref(as_rat(v)->q));
        mpz_init_set(d, mpq_denref(as_rat(v)->q));
    } else if (vis_fixnum(v) || vis_bignum(v)) {
        mpz_init(n); mpz_init_set_ui(d, 1);
        to_mpz(n, v);
    } else {
        return false;
    }
    *neg = mpz_sgn(n) < 0;
    mpz_abs(n, n);
    bool ok = mpz_perfect_square_p(n) && mpz_perfect_square_p(d);
    if (ok) {
        mpz_sqrt(n, n);
        mpz_sqrt(d, d);
        *root = num_make_rational(make_big_from_mpz(n), make_big_from_mpz(d));
    }
    mpz_clear(n); mpz_clear(d);
    return ok;
}

val_t num_sqrt(val_t v) {
    if (vis_oct(v)) {
        const double *e = as_oct(v)->e;
        bool real_only = true;
        for (int i = 1; i < 8; i++) if (e[i] != 0.0) real_only = false;
        if (real_only && e[0] < 0.0) {   /* the principal root is on the e1 axis, exactly */
            double r[8] = {0}; r[1] = sqrt(-e[0]);
            return num_make_oct(r);
        }
        return oct_apply(v, num_sqrt);
    }
    if (vis_symbolic(v)) return sx_sqrt(v);
    if (vis_surreal(v)) {
        /* x0 + d with a nonzero standard part and nothing infinite: carry d (#438). */
        if (sur_finite_p(v) && !num_is_zero(sur_real_part(v)))
            return sur_lift(v, "sqrt", num_sqrt, d_sqrt);
        return sur_expt(v, num_make_rational(vfix(1), vfix(2)));
    }
    if (vis_mpfr(v)) {
        if (mpfr_sgn(as_mpfr(v)->x) < 0) {
            /* sqrt of negative real → imaginary result */
            val_t neg = mpfr_num_neg(v);
            return num_make_complex(num_make_float(0.0), mpfr_num_sqrt(neg));
        }
        return mpfr_num_sqrt(v);
    }
    if (vis_quat(v)) {
        /* sqrt(q) = sqrt((|q|+a)/2) + v̂·sqrt((|q|−a)/2)  (principal root) */
        /* the complex square root of a + |v| i, with the imaginary part along v / |v|:
         * principal_csqrt has no overflow, underflow or cancellation (#702, #707) */
        Quaternion *q = as_quat(v);
        /* parts near DBL_MAX: the norm of the vector part overflows; sqrt of the
         * scaled quaternion, times 2^(k/2) (#755) */
        double p[4] = { q->a, q->b, q->c, q->d };
        int k = big_parts_scale(p, 4);
        double a = ldexp(q->a, -k);
        double n = hypot(hypot(ldexp(q->b, -k), ldexp(q->c, -k)), ldexp(q->d, -k));
        double _Complex r = principal_csqrt(a, n);
        return quat_assemble(q, ldexp(creal(r), k / 2), ldexp(cimag(r), k / 2));
    }
    if (vis_complex(v)) {
        /* Not sqrt|z| and cos/sin of arg z / 2: the squares of the parts overflow above
         * 1e154 and underflow below 1e-154 (#702, #707), and for an argument near pi the
         * cosine is a rounding error where the real part is tiny, not 0 */
        double a = num_to_double(as_cpx(v)->real), b = num_to_double(as_cpx(v)->imag);
        double _Complex r = principal_csqrt(a, b);
        return num_make_complex(num_make_float(creal(r)), num_make_float(cimag(r)));
    }
    {
        /* An exact integer or ratio whose numerator and denominator are perfect
         * squares has an exact root, and so has its negative (R7RS 6.2.6:
         * (sqrt -1) is +i, not 0.0+1.0i). Anything else goes through doubles. */
        val_t root;
        bool neg;
        if (exact_sqrt_parts(v, &root, &neg))
            return neg ? num_make_complex(vfix(0), root) : root;
    }
    double x = num_to_double(v);
    if (x < 0.0) /* sqrt of negative real → imaginary result */
        return num_make_complex(num_make_float(0.0), num_make_float(sqrt(-x)));
    return num_make_float(sqrt(x));
}

/* ---- Arguments beyond the range of a double (#708) ---- */

/* v = m * 2^e with 0.5 <= |m| < 1 (m = 0 for 0), for a real number of any size. */
static void huge_frexp(val_t v, double *m, long *e) {
    if (vis_fixnum(v) || vis_flonum(v)) {
        int k; *m = frexp(num_to_double(v), &k); *e = k;
    } else if (vis_bignum(v)) {
        long k; *m = mpz_get_d_2exp(&k, as_big(v)->z); *e = k;
    } else if (vis_rational(v)) {
        long kn, kd; int k;
        double mn = mpz_get_d_2exp(&kn, mpq_numref(as_rat(v)->q));
        double md = mpz_get_d_2exp(&kd, mpq_denref(as_rat(v)->q));
        *m = frexp(mn / md, &k); *e = kn - kd + k;
    } else if (vis_mpfr(v)) {
        long k; *m = mpfr_get_d_2exp(&k, as_mpfr(v)->x, MPFR_RNDN); *e = k;   /* finite: see part_nonfinite */
    } else { *m = 0.0; *e = 0; }
}

/* A part that is an infinity or a NaN (a flonum or an MPFR value). */
static bool part_nonfinite(val_t v) {
    return (vis_flonum(v) && !isfinite(vfloat(v))) || (vis_mpfr(v) && !mpfr_number_p(as_mpfr(v)->x));
}

/* A number too large for a double: num_to_double gives an infinity. An exact
 * integer or rational, or an MPFR value (whose exponent range is far larger). */
static bool huge_part(val_t v) {
    return (vis_bignum(v) || vis_rational(v) || vis_mpfr(v)) && !part_nonfinite(v) && !isfinite(num_to_double(v));
}

/* asin, acos, acosh and atanh of re + im i when a part is beyond the range of a
 * double (the libm functions would see an infinity). |z| is above 1e308, so the
 * large-argument forms are exact to double precision (the error is O(1/|z|)):
 *   ln(2|z|) and arg z come from the parts scaled by a common power of 2;
 *   acosh z = ln(2z);  atanh z = +-i pi/2 (the real part x/|z|^2 underflows);
 *   asin z = (pi/2 + theta) - i ln(2|z|) in the lower right quadrant, theta the
 *   (negative) angle, and by asin(conj z) = conj(asin z), asin(-z) = -asin(z)
 *   elsewhere; acos z = pi/2 - asin z. The cuts are those of the real functions:
 *   a zero imaginary part takes the lower side for asin of x > 0 (#700). */
typedef enum { CI_ASIN, CI_ACOS, CI_ACOSH, CI_ATANH } cinv_t;
static val_t real_domain_complex(double re, double im);
/* casin, cacos, cacosh or catanh of x + yi, which may be infinite or NaN. */
static val_t complex_libm(cinv_t which, double x, double y) {
    double _Complex z = CMPLX(x, y), r;
    switch (which) {
        case CI_ASIN:  r = casin(z);  break;
        case CI_ACOS:  r = cacos(z);  break;
        case CI_ACOSH: r = cacosh(z); break;
        default:       r = catanh(z); break;
    }
    return num_make_complex(num_make_float(creal(r)), num_make_float(cimag(r)));
}

static val_t huge_inverse(cinv_t which, val_t re, val_t im) {
    /* An infinite or NaN part with a huge partner: libm defines these, and the
     * huge part is an infinity of its own sign to it (the scaling below would
     * clamp the infinite part away and give a finite answer). */
    if (part_nonfinite(re) || part_nonfinite(im))
        return complex_libm(which, num_to_double(re), num_to_double(im));
    double mx, my; long ex, ey;
    huge_frexp(re, &mx, &ex); huge_frexp(im, &my, &ey);
    long E = mx == 0.0 ? ey : my == 0.0 ? ex : (ex > ey ? ex : ey);
    /* a part more than 2^4000 below the other is 0.0 with its own sign (atan2 reads it) */
    double xs = mx == 0.0 ? 0.0 : ex - E < -4000 ? copysign(0.0, mx) : ldexp(mx, (int)(ex - E));
    double ys = my == 0.0 ? 0.0 : ey - E < -4000 ? copysign(0.0, my) : ldexp(my, (int)(ey - E));
    double L = (double)E * M_LN2 + log(hypot(xs, ys)) + M_LN2;   /* ln(2|z|) */
    switch (which) {
    case CI_ACOSH:
        if (my == 0.0 && xs > 0.0) return num_make_float(L);     /* a real x above 1 */
        return real_domain_complex(L, atan2(ys, xs));            /* ln(2z) */
    case CI_ATANH:
        return real_domain_complex(0.0, my < 0.0 ? -M_PI / 2 : M_PI / 2);
    default: {
        /* The signs come from the parts, not from xs and ys: a part a power of 2
         * smaller than the other underflows to 0.0 when scaled, and keeps its sign. */
        bool neg = mx < 0.0;
        bool y_eff_pos = neg ? my < 0.0 : my > 0.0;              /* the mirrored point z' = x < 0 ? -z : z */
        double re_a = M_PI / 2 - atan2(fabs(ys), fabs(xs)), im_a = -L;
        if (y_eff_pos) im_a = -im_a;                             /* upper half plane: the conjugate */
        if (neg) { re_a = -re_a; im_a = -im_a; }
        if (which == CI_ACOS) { re_a = M_PI / 2 - re_a; im_a = -im_a; }
        return real_domain_complex(re_a, im_a);
    }
    }
}

/* asin, acos, acosh and atanh of an MPFR value outside the real domain (#715). MPFR
 * answers NaN there; R7RS defines a complex value. The principal values, as for the
 * flonums (#679, #701), with MPFR parts at the working precision and an exactly zero
 * real part where there is one:
 *   asin x = sign(x) (pi/2 - i acosh|x|)              for |x| > 1
 *   acos x = 0 + i acosh x (x > 1),  pi - i acosh(-x) (x < -1)
 *   acosh x = acosh(-x) + i pi (x < -1),  0 + i acos x (-1 <= x < 1)
 *   atanh x = (1/2) ln|(1+x)/(1-x)| + i pi/2         for |x| > 1
 * Inside the domain, and for a NaN or an infinity, the MPFR function itself. */
static val_t mpfr_plain(cinv_t which, val_t v) {
    switch (which) {
        case CI_ASIN:  return mpfr_num_asin(v);
        case CI_ACOS:  return mpfr_num_acos(v);
        case CI_ACOSH: return mpfr_num_acosh(v);
        default:       return mpfr_num_atanh(v);
    }
}
static val_t mpfr_inverse(cinv_t which, val_t v) {
    mpfr_srcptr x = as_mpfr(v)->x;
    if (!mpfr_number_p(x)) return mpfr_plain(which, v);
    int sg = mpfr_sgn(x);
    bool outside = which == CI_ACOSH ? mpfr_cmp_si(x, 1) < 0
                                     : (mpfr_cmp_si(x, 1) > 0 || mpfr_cmp_si(x, -1) < 0);
    if (!outside) return mpfr_plain(which, v);
    mpfr_prec_t p = mpfr_val_prec(v);
    if (tl_mpfr_prec > p) p = tl_mpfr_prec;
    mpfr_rnd_t rnd = tl_mpfr_rnd;
    val_t ax = mpfr_num_abs(v);                        /* |x| */
    val_t pi = mpfr_c_pi(p), re, im;
    switch (which) {
    case CI_ASIN: {                                    /* sign(x) (pi/2 - i acosh|x|) */
        val_t a = mpfr_num_acosh(ax), hp = mpfr_make(p);
        mpfr_div_2ui(as_mpfr(hp)->x, as_mpfr(pi)->x, 1, rnd);
        re = mpfr_make(p); im = mpfr_make(p);
        if (sg > 0) { mpfr_set(as_mpfr(re)->x, as_mpfr(hp)->x, rnd); mpfr_neg(as_mpfr(im)->x, as_mpfr(a)->x, rnd); }
        else        { mpfr_neg(as_mpfr(re)->x, as_mpfr(hp)->x, rnd); mpfr_set(as_mpfr(im)->x, as_mpfr(a)->x, rnd); }
        return num_make_complex(re, im);
    }
    case CI_ACOS: {
        val_t a = mpfr_num_acosh(ax);
        if (sg > 0) return num_make_complex(num_make_float(0.0), a);
        im = mpfr_make(p);
        mpfr_neg(as_mpfr(im)->x, as_mpfr(a)->x, rnd);
        return num_make_complex(pi, im);
    }
    case CI_ACOSH:
        if (mpfr_cmp_si(x, -1) < 0) return num_make_complex(mpfr_num_acosh(ax), pi);
        return num_make_complex(num_make_float(0.0), mpfr_num_acos(v));   /* -1 <= x < 1 */
    default: {                                         /* atanh: atanh(1/x) + i pi/2 */
        /* (1/2) ln|(1+x)/(1-x)| = atanh(1/x): the quotient is near -1 for a large |x| and
         * rounding it first leaves nothing of the real part (it was 0 at 1e300) */
        val_t r = mpfr_make(p);
        mpfr_ui_div(as_mpfr(r)->x, 1, x, rnd);
        re = mpfr_num_atanh(r);
        im = mpfr_make(p);
        mpfr_div_2ui(as_mpfr(im)->x, as_mpfr(pi)->x, 1, rnd);
        return num_make_complex(re, im);
    }
    }
}

/* asin, acos, acosh and atanh of x + y i with an MPFR part, at the working precision (#708).
 * y is nonzero and both parts are finite. With A = (|z + 1| + |z - 1|) / 2 (cosh of the
 * imaginary part of asin z) and w = sqrt((A - |x|)(A + |x|)) (A times the cosine of its real
 * part), the principal values are
 *   asin z  = atan2(x, w)  + i sign(y) acosh A
 *   acos z  = atan2(w, x)  - i sign(y) acosh A
 *   acosh z = acosh A      + i sign(y) atan2(w, x)
 *   atanh z = (1/4) log1p(4x / ((1-x)^2 + y^2)) + (i/2) atan2(2y, (1-x)(1+x) - y^2).
 * Subtractions lose bits near the cuts (A - 1 and A - |x| for a small y, x - 1, 1 - x^2 - y^2
 * near the unit circle): each is measured, and the caller repeats at a precision raised by
 * the bits lost. Returns the number of bits lost. */
static long mp_cancel(mpfr_srcptr a, mpfr_srcptr b, mpfr_srcptr d, mpfr_prec_t prec) {
    if (mpfr_zero_p(d)) return (mpfr_zero_p(a) && mpfr_zero_p(b)) ? 0 : (long)prec;   /* all of it */
    long ea = mpfr_zero_p(a) ? -(1L << 40) : mpfr_get_exp(a);
    long eb = mpfr_zero_p(b) ? -(1L << 40) : mpfr_get_exp(b);
    long e = (ea > eb ? ea : eb) - mpfr_get_exp(d);
    return e > 0 ? e : 0;
}

static long mpfr_cinv_compute(cinv_t which, mpfr_srcptr x, mpfr_srcptr y, mpfr_prec_t P,
                              bool x_rounded, mpfr_ptr ore, mpfr_ptr oim) {
    mpfr_t one, xp1, xm1, r, s, A, ax, t, u, w;
    mpfr_inits2(P, one, xp1, xm1, r, s, A, ax, t, u, w, (mpfr_ptr)0);
    mpfr_set_ui(one, 1, MPFR_RNDN);
    long lost = 0;
    /* x + 1 and x - 1 lose nothing where they cancel: for x within a factor 2 of 1 the
     * difference is exact (Sterbenz), and an exact zero (x = 1) is a true zero. */
    mpfr_add(xp1, x, one, MPFR_RNDN);
    mpfr_sub(xm1, x, one, MPFR_RNDN);
    /* ... unless x was rounded to P bits (an exact rational or bignum): then its distance from
     * +-1 carries the rounding error of x, relative to that distance */
    if (x_rounded) { lost += mp_cancel(x, one, xp1, P); lost += mp_cancel(x, one, xm1, P); }
    int sy = mpfr_sgn(y);
    if (which == CI_ATANH) {
        mpfr_sqr(t, xm1, MPFR_RNDN); mpfr_sqr(u, y, MPFR_RNDN); mpfr_add(w, t, u, MPFR_RNDN);   /* D = (1-x)^2 + y^2 */
        mpfr_mul_2ui(t, x, 2, MPFR_RNDN); mpfr_div(t, t, w, MPFR_RNDN);                           /* 4x / D = N/D - 1 */
        if (mpfr_cmpabs(t, one) <= 0 && mpfr_cmp_d(t, 0.5) <= 0 && mpfr_cmp_d(t, -0.5) >= 0) {
            mpfr_log1p(t, t, MPFR_RNDN);              /* N/D near 1: log1p keeps the small result */
        } else {
            mpfr_sqr(t, xp1, MPFR_RNDN); mpfr_add(t, t, u, MPFR_RNDN);                            /* N = (1+x)^2 + y^2 */
            mpfr_div(t, t, w, MPFR_RNDN); mpfr_log(t, t, MPFR_RNDN);
        }
        mpfr_div_2ui(ore, t, 2, MPFR_RNDN);
        mpfr_mul(t, xm1, xp1, MPFR_RNDN); mpfr_neg(t, t, MPFR_RNDN);                              /* 1 - x^2 */
        mpfr_sqr(u, y, MPFR_RNDN); mpfr_sub(w, t, u, MPFR_RNDN);                                  /* 1 - x^2 - y^2 */
        lost += mp_cancel(t, u, w, P);
        mpfr_mul_2ui(t, y, 1, MPFR_RNDN);
        mpfr_atan2(oim, t, w, MPFR_RNDN); mpfr_div_2ui(oim, oim, 1, MPFR_RNDN);
    } else {
        mpfr_hypot(r, xp1, y, MPFR_RNDN); mpfr_hypot(s, xm1, y, MPFR_RNDN);
        mpfr_add(A, r, s, MPFR_RNDN); mpfr_div_2ui(A, A, 1, MPFR_RNDN);
        mpfr_sub(t, A, one, MPFR_RNDN); lost += mp_cancel(A, one, t, P);                          /* A - 1 */
        mpfr_abs(ax, x, MPFR_RNDN);
        mpfr_sub(u, A, ax, MPFR_RNDN); lost += mp_cancel(A, ax, u, P);                            /* A - |x| */
        if (mpfr_cmp(A, one) < 0 || mpfr_sgn(u) <= 0) {   /* rounding put A below 1 or below |x|: more bits */
            lost = (long)P;
            mpfr_set_ui(ore, 0, MPFR_RNDN); mpfr_set_ui(oim, 0, MPFR_RNDN);
        } else {
            mpfr_add(w, A, ax, MPFR_RNDN); mpfr_mul(w, w, u, MPFR_RNDN); mpfr_sqrt(w, w, MPFR_RNDN);
            mpfr_acosh(r, A, MPFR_RNDN);                                                          /* acosh A */
            if (which == CI_ASIN) {
                mpfr_atan2(ore, x, w, MPFR_RNDN);
                mpfr_set(oim, r, MPFR_RNDN); if (sy < 0) mpfr_neg(oim, oim, MPFR_RNDN);
            } else if (which == CI_ACOS) {
                mpfr_atan2(ore, w, x, MPFR_RNDN);
                mpfr_set(oim, r, MPFR_RNDN); if (sy > 0) mpfr_neg(oim, oim, MPFR_RNDN);
            } else {
                mpfr_set(ore, r, MPFR_RNDN);
                mpfr_atan2(oim, w, x, MPFR_RNDN); if (sy < 0) mpfr_neg(oim, oim, MPFR_RNDN);
            }
        }
    }
    /* an overflow or underflow at the end of the exponent range (y^2 = 0, A = inf) leaves a
     * result that is not a number for finite arguments: not an answer */
    if (!mpfr_number_p(ore) || !mpfr_number_p(oim)) lost = (long)P;
    mpfr_clears(one, xp1, xm1, r, s, A, ax, t, u, w, (mpfr_ptr)0);
    return lost;
}

static void mp_load(mpfr_ptr dst, val_t v) {
    val_t m = vis_mpfr(v) ? v : mpfr_coerce(v, mpfr_get_prec(dst));
    mpfr_set(dst, as_mpfr(m)->x, MPFR_RNDN);
}

#define MPFR_CINV_MAX_PREC ((mpfr_prec_t)1 << 22)

/* who names the procedure in the error; NULL for the one of which. */
static val_t mpfr_complex_inverse(cinv_t which, val_t re, val_t im, const char *who) {
    mpfr_prec_t p = tl_mpfr_prec > 0 ? tl_mpfr_prec : 0;
    if (vis_mpfr(re) && mpfr_val_prec(re) > p) p = mpfr_val_prec(re);
    if (vis_mpfr(im) && mpfr_val_prec(im) > p) p = mpfr_val_prec(im);
    mpfr_rnd_t rnd = tl_mpfr_rnd;
    mpfr_prec_t P = p + 64;
    /* atanh on the imaginary axis is i atan y, the real part the zero's own
     * sign (C99 G.6.2.3), exactly: the loop below cannot measure its loss
     * there when 1 - y^2 is 0, so (atanh -0+i) and (atan 1+0i) with MPFR
     * parts ran to the precision limit. */
    if (which == CI_ATANH && num_is_zero(re)) {
        bool neg = vis_flonum(re) ? signbit(vfloat(re)) != 0
                 : vis_mpfr(re) ? mpfr_signbit(as_mpfr(re)->x) != 0 : false;
        mpfr_t y;
        mpfr_init2(y, vis_mpfr(im) && mpfr_val_prec(im) > P ? mpfr_val_prec(im) : P);
        mp_load(y, im);
        val_t rv = mpfr_make(p), iv = mpfr_make(p);
        mpfr_set_zero(as_mpfr(rv)->x, neg ? -1 : 1);
        mpfr_atan(as_mpfr(iv)->x, y, rnd);
        mpfr_clear(y);
        return num_make_complex(rv, iv);
    }
    /* an exact rational or bignum real part is rounded to P bits when loaded */
    bool x_rounded = !(vis_mpfr(re) || vis_flonum(re) || vis_fixnum(re));
    for (int attempt = 0; attempt < 24; attempt++) {
        mpfr_t x, y, ore, oim;
        mpfr_inits2(P, x, y, ore, oim, (mpfr_ptr)0);
        mp_load(x, re); mp_load(y, im);
        long lost = mpfr_cinv_compute(which, x, y, P, x_rounded, ore, oim);
        bool enough = (long)P - lost >= (long)p + 16;
        val_t rv = V_VOID, iv = V_VOID;
        if (enough) {
            rv = mpfr_make(p); iv = mpfr_make(p);
            mpfr_set(as_mpfr(rv)->x, ore, rnd); mpfr_set(as_mpfr(iv)->x, oim, rnd);
        }
        mpfr_clears(x, y, ore, oim, (mpfr_ptr)0);
        if (enough) return num_make_complex(rv, iv);
        /* a measured loss: the bits it needs; a total loss (a difference that rounded to 0, or the
         * wrong sign) says only "more": double */
        mpfr_prec_t tried = P;
        P = lost >= (long)P ? 2 * P : p + (mpfr_prec_t)lost + 64;
        if (P > MPFR_CINV_MAX_PREC) {      /* one last try at the limit itself */
            if (tried >= MPFR_CINV_MAX_PREC) break;
            P = MPFR_CINV_MAX_PREC;
        }
    }
    /* a result at the cap would be 0 or a wrong number: refuse it */
    scm_raise(V_FALSE, "%s: the precision needed (more than %ld bits) is beyond the limit; the "
              "imaginary part is too close to 0, or the parts too large",
              who ? who : which == CI_ASIN ? "asin" : which == CI_ACOS ? "acos" : which == CI_ACOSH ? "acosh" : "atanh",
              (long)MPFR_CINV_MAX_PREC);
}

/* asin, acos, acosh and atanh of a complex argument (#700). The formulas with
 * the log and square root of a complex number lose accuracy near the real axis
 * (a 4e-16 real part where 0.0 is exact) and (acosh z) for a negative real part
 * came out as the other root, with a negative real part. For a nonzero
 * imaginary part libm's casin, cacos, cacosh and catanh give the principal
 * value. A zero imaginary part is on the cut where the function leaves the real
 * axis, and takes the same value as the real argument (asin 2), (atanh 2), so
 * (atanh 2) and (atanh 2+0.i) agree. */
static val_t complex_inverse(val_t v, cinv_t which) {
    val_t re = as_cpx(v)->real, im = as_cpx(v)->imag;
    /* A surreal part would be reduced to its standard part and lose its
     * infinitesimal part without a word (#708). */
    if (vis_surreal(re) || vis_surreal(im))
        scm_raise(V_FALSE, "%s: a complex number with a surreal part is not supported",
                  which == CI_ASIN ? "asin" : which == CI_ACOS ? "acos" : which == CI_ACOSH ? "acosh" : "atanh");
    /* An MPFR part: at its precision, and not through doubles (#708). A part that is not finite,
     * or a zero imaginary part (the cut: the real function's value), keeps the paths below. */
    if ((vis_mpfr(re) || vis_mpfr(im)) && !part_nonfinite(re) && !part_nonfinite(im)) {
        if (!num_is_zero(im)) return mpfr_complex_inverse(which, re, im, NULL);
        if (vis_mpfr(re)) {   /* a zero imaginary part: the MPFR function of the real part, at its precision */
            val_t w = which == CI_ASIN ? num_asin(re) : which == CI_ACOS ? num_acos(re)
                    : which == CI_ACOSH ? num_acosh(re) : num_atanh(re);
            return vis_complex(w) ? w : num_make_complex(w, num_make_float(0.0));
        }
    }
    if (huge_part(re) || huge_part(im)) return huge_inverse(which, re, im);
    double x = num_to_double(re), y = num_to_double(im);
    if (y == 0.0 && isfinite(x)) {
        val_t xr = num_make_float(x);
        val_t w = which == CI_ASIN ? num_asin(xr) : which == CI_ACOS ? num_acos(xr)
                : which == CI_ACOSH ? num_acosh(xr) : num_atanh(xr);
        return vis_complex(w) ? w : num_make_complex(w, num_make_float(0.0));
    }
    return complex_libm(which, x, y);
}

val_t num_asin(val_t v) {
    if (vis_oct(v)) return oct_apply(v, num_asin);
    if (vis_surreal(v)) return sur_lift(v, "asin", num_asin, d_asin);
    if (vis_symbolic(v)) return sx_asin(v);
    if (vis_mpfr(v)) return mpfr_inverse(CI_ASIN, v);
    if (vis_quat(v)) return quat_apply(v, num_asin);
    if (vis_complex(v)) return complex_inverse(v, CI_ASIN);
    double d = num_to_double(v);
    if (!isfinite(d) && (vis_bignum(v) || vis_rational(v))) return huge_inverse(CI_ASIN, v, vfix(0));   /* beyond a double (#708) */
    if (isfinite(d) && fabs(d) > 1.0) {   /* asin x = -i ln(ix + sqrt(1-x^2)) */
        double s = d > 0 ? 1.0 : -1.0, a = acosh(fabs(d));
        return real_domain_complex(s * M_PI / 2, -s * a);
    }
    return num_make_float(asin(d));
}
val_t num_acos(val_t v) {
    if (vis_oct(v)) return oct_apply(v, num_acos);
    if (vis_surreal(v)) return sur_lift(v, "acos", num_acos, d_acos);
    if (vis_symbolic(v)) return sx_acos(v);
    if (vis_mpfr(v)) return mpfr_inverse(CI_ACOS, v);
    if (vis_quat(v)) return quat_apply(v, num_acos);
    if (vis_complex(v)) return complex_inverse(v, CI_ACOS);
    double d = num_to_double(v);
    if (!isfinite(d) && (vis_bignum(v) || vis_rational(v))) return huge_inverse(CI_ACOS, v, vfix(0));   /* beyond a double (#708) */
    if (isfinite(d) && fabs(d) > 1.0) {   /* acos x = pi/2 - asin x */
        double a = acosh(fabs(d));
        return d > 0 ? real_domain_complex(0.0, a) : real_domain_complex(M_PI, -a);
    }
    return num_make_float(acos(d));
}
/* x * y where one factor is a sine or cosine and the other a cosh or sinh,
 * which may be infinite: an exact zero gives a zero with the product's sign, not NaN
 * (sin 0 * cosh inf). The written-out formulas below are kept rather than
 * libm's csin, ccos, ...: those give a zero with another sign on macOS than
 * on glibc ((csin 2+0i) is 0.909-0i on glibc, +0i on macOS) (#877). */
static double trig_mul(double x, double y) {
    /* A NaN y gives x itself: the sign of a NaN differs between platforms
     * (inf - inf is -NaN on x86-64), and C99 gives sin(+-0 + i NaN) = +-0. */
    if (x == 0.0 || y == 0.0) {   /* the zero may be either factor */
        double z = (x == 0.0) ? x : y, o = (x == 0.0) ? y : x;
        return isnan(o) ? z : z * copysign(1.0, o);
    }
    return x * y;
}

/* tanh(a + bi) by Kahan's formula, as FreeBSD's ctanh: no 2a or 2b, which
 * overflow, and no inf / inf. With t = tan b, s = sinh a, rho = sqrt(1+s^2):
 *   tanh(a + bi) = (s rho (1+t^2) + i t) / (1 + s^2 (1+t^2)).
 * For |a| >= 22, tanh a is 1 to double precision and the imaginary part is
 * 4 sin b cos b e^-2|a| (#877). */
static void complex_tanh_parts(double a, double b, double *re, double *im) {
    if (isnan(a)) { *re = a; *im = (b == 0.0) ? b : a; return; }
    if (isinf(a)) {
        *re = copysign(1.0, a);
        *im = isfinite(b) ? copysign(0.0, sin(b) * cos(b)) : isnan(b) ? 0.0 : copysign(0.0, b);
        return;
    }
    if (!isfinite(b)) {   /* tan of an infinity or NaN */
        *re = (a == 0.0) ? a : b - b;
        *im = b - b;
        return;
    }
    if (fabs(a) >= 22.0) {
        double e = exp(-fabs(a));
        *re = copysign(1.0, a);
        *im = 4.0 * sin(b) * cos(b) * e * e;
        return;
    }
    double t = tan(b), beta = 1.0 + t * t, sh = sinh(a), rho = sqrt(1.0 + sh * sh);
    double den = 1.0 + beta * sh * sh;
    *re = beta * rho * sh / den;
    *im = t / den;
}

/* ---- atan and asinh of a complex number with an MPFR part (#1033) ----
 * At the parts' precision, as asin and the others are (complex_inverse):
 * through doubles the sign of a zero real part was lost, the result was a
 * double, and an infinite part gave NaN. */

static bool cpx_has_mpfr_part(val_t v) {
    val_t re = as_cpx(v)->real, im = as_cpx(v)->imag;
    return (vis_mpfr(re) || vis_mpfr(im)) && !vis_surreal(re) && !vis_surreal(im);
}

static mpfr_prec_t cpx_mpfr_prec(val_t re, val_t im) {
    mpfr_prec_t p = tl_mpfr_prec > 0 ? tl_mpfr_prec : 0;
    if (vis_mpfr(re) && mpfr_val_prec(re) > p) p = mpfr_val_prec(re);
    if (vis_mpfr(im) && mpfr_val_prec(im) > p) p = mpfr_val_prec(im);
    return p;
}

/* The rounding mode that gives -f(x) correctly rounded when -f(x) is
 * computed as f(x) and then negated. */
static mpfr_rnd_t rnd_mirror(mpfr_rnd_t r, bool negate) {
    if (!negate) return r;
    return r == MPFR_RNDU ? MPFR_RNDD : r == MPFR_RNDD ? MPFR_RNDU : r;
}

/* Whether a zero part is -0 (an exact 0 is not). */
static bool zero_is_negative(val_t z) {
    if (vis_flonum(z)) return signbit(vfloat(z)) != 0;
    if (vis_mpfr(z)) return mpfr_signbit(as_mpfr(z)->x) != 0;
    return false;
}

static val_t mpfr_signed_zero(mpfr_prec_t p, bool negative) {
    val_t r = mpfr_make(p);
    mpfr_set_zero(as_mpfr(r)->x, negative ? -1 : 1);
    return r;
}

/* A part as a double for libm, when the other part is not finite: what
 * libm looks at then is kept (the sign, and whether it is 0 or finite),
 * though the part is beyond a double's range. */
static double part_for_libm(val_t v) {
    double d = num_to_double(v);
    if (part_nonfinite(v)) return d;
    if (isinf(d)) return copysign(DBL_MAX, d);
    if (d == 0.0 && !num_is_zero(v)) return num_is_negative(v) ? -DBL_TRUE_MIN : DBL_TRUE_MIN;
    return d;
}

/* A part of what catan or casinh gives for an argument that is not finite
 * (0, an infinity, NaN, +-pi/2 or +-pi/4), at precision p. */
static val_t mpfr_lift_part(double d, mpfr_prec_t p) {
    val_t r = mpfr_make(p);
    mpfr_ptr x = as_mpfr(r)->x;
    if (fabs(d) == M_PI / 2 || fabs(d) == M_PI / 4) {
        mpfr_const_pi(x, rnd_mirror(tl_mpfr_rnd, d < 0));
        mpfr_div_2ui(x, x, fabs(d) == M_PI / 2 ? 1 : 2, MPFR_RNDN);   /* exact */
        if (d < 0) mpfr_neg(x, x, MPFR_RNDN);
    } else {
        mpfr_set_d(x, d, MPFR_RNDN);   /* 0, an infinity or NaN: exact */
    }
    return r;
}

/* f of an argument with a part that is not finite (or a pole), through libm,
 * as complex_fn_libm does, the result at the parts' precision. */
static val_t mpfr_cpx_libm(val_t v, _Complex double (*f)(_Complex double)) {
    val_t re = as_cpx(v)->real, im = as_cpx(v)->imag;
    double y = part_for_libm(im);
    bool exact_zero = re == vfix(0);
    double x = exact_zero ? copysign(0.0, y) : part_for_libm(re);
    _Complex double w = f(CMPLX(x, y));
    double wr = creal(w);
    if (exact_zero && wr == 0.0) wr = 0.0;
    mpfr_prec_t p = cpx_mpfr_prec(re, im);
    return num_make_complex(mpfr_lift_part(wr, p), mpfr_lift_part(cimag(w), p));
}

/* atan z = -i atanh(iz), iz = -y + x i (C99 G.6), through the MPFR atanh,
 * whose imaginary part (1/2) atan2(2x, 1 - y^2) puts a zero x on the side
 * of the cut its sign gives. An exact zero x takes the sign of y (R7RS's
 * formula, as complex_fn_libm does), and gives +0 off the cut. */
static val_t mpfr_cpx_atan(val_t v) {
    val_t re = as_cpx(v)->real, im = as_cpx(v)->imag;
    if (part_nonfinite(re) || part_nonfinite(im)) return mpfr_cpx_libm(v, catan_via_catanh);
    /* an inexact pole, +-i: +-inf i, as libm gives (an exact one is an error, in num_atan) */
    if (num_is_zero(re) && num_is_zero(num_sub(num_abs(im), vfix(1))))
        return mpfr_cpx_libm(v, catan_via_catanh);
    bool exact_zero = re == vfix(0);
    val_t x = exact_zero ? num_make_float(num_is_negative(im) ? -0.0 : 0.0) : re;
    val_t w = mpfr_complex_inverse(CI_ATANH, num_neg(im), x, "atan");
    val_t rr = num_imag_part(w), ri = num_neg(num_real_part(w));
    if (exact_zero && num_is_zero(rr)) rr = mpfr_signed_zero(cpx_mpfr_prec(re, im), false);
    return num_make_complex(rr, ri);
}

/* asinh z = i asin(-iz), -iz = y - x i (C99 G.6), through the MPFR asin. On
 * the imaginary axis (x = 0) that formula has nothing to measure its loss
 * against, so: asinh(iy) = i asin y for |y| <= 1, and +-acosh|y| +
 * sign(y) i pi/2 beyond, the real part's sign that of an inexact zero x, or
 * of y for an exact one. */
static val_t mpfr_cpx_asinh(val_t v) {
    val_t re = as_cpx(v)->real, im = as_cpx(v)->imag;
    if (part_nonfinite(re) || part_nonfinite(im)) return mpfr_cpx_libm(v, casinh);
    if (!num_is_zero(re)) {
        val_t w = mpfr_complex_inverse(CI_ASIN, im, num_neg(re), "asinh");
        return num_make_complex(num_neg(num_imag_part(w)), num_real_part(w));
    }
    mpfr_prec_t p = cpx_mpfr_prec(re, im);
    mpfr_rnd_t rnd = tl_mpfr_rnd;
    bool neg_y = num_is_negative(im);
    bool neg_x = re == vfix(0) ? neg_y : zero_is_negative(re);
    /* y exactly, or, for an exact y, at enough bits that |y| - 1 is right
     * (acosh near 1 and asin near 1 depend on it) */
    mpfr_prec_t P = vis_mpfr(im) ? mpfr_val_prec(im) : p + 64;
    mpfr_t y, d;
    for (;;) {
        mpfr_inits2(P, y, d, (mpfr_ptr)0);
        mp_load(y, im);
        mpfr_abs(y, y, MPFR_RNDN);
        if (vis_mpfr(im) || vis_fixnum(im) || vis_flonum(im)) break;   /* y is exact */
        mpfr_sub_ui(d, y, 1, MPFR_RNDN);
        long lost = mpfr_zero_p(d) ? (long)P : (long)mpfr_get_exp(y) - (long)mpfr_get_exp(d);
        if (lost < 0) lost = 0;
        if ((long)P - lost >= (long)p + 16) break;
        mpfr_clears(y, d, (mpfr_ptr)0);
        if (P >= MPFR_CINV_MAX_PREC)
            scm_raise(V_FALSE, "asinh: the precision needed (more than %ld bits) is beyond the limit; "
                      "the imaginary part is too close to 1 or -1", (long)MPFR_CINV_MAX_PREC);
        P = 2 * P > MPFR_CINV_MAX_PREC ? MPFR_CINV_MAX_PREC : 2 * P;
    }
    val_t rr, ri = mpfr_make(p);
    if (mpfr_cmp_ui(y, 1) <= 0) {
        rr = mpfr_signed_zero(p, re == vfix(0) ? false : neg_x);
        mpfr_asin(as_mpfr(ri)->x, y, rnd_mirror(rnd, neg_y));
        if (neg_y) mpfr_neg(as_mpfr(ri)->x, as_mpfr(ri)->x, MPFR_RNDN);
    } else {
        rr = mpfr_make(p);
        mpfr_acosh(as_mpfr(rr)->x, y, rnd_mirror(rnd, neg_x));
        if (neg_x) mpfr_neg(as_mpfr(rr)->x, as_mpfr(rr)->x, MPFR_RNDN);
        mpfr_const_pi(as_mpfr(ri)->x, rnd_mirror(rnd, neg_y));
        mpfr_div_2ui(as_mpfr(ri)->x, as_mpfr(ri)->x, 1, MPFR_RNDN);
        if (neg_y) mpfr_neg(as_mpfr(ri)->x, as_mpfr(ri)->x, MPFR_RNDN);
    }
    mpfr_clears(y, d, (mpfr_ptr)0);
    return num_make_complex(rr, ri);
}

val_t num_atan(val_t v) {
    if (vis_oct(v)) return oct_apply(v, num_atan);
    if (vis_surreal(v)) return sur_lift(v, "atan", num_atan, d_atan);
    if (vis_symbolic(v)) return sx_atan(v);
    if (vis_mpfr(v)) return mpfr_num_atan(v);
    if (vis_quat(v)) return quat_apply(v, num_atan);
    if (vis_complex(v)) {
        /* exact +-i: the poles, an error as before (and in Chez and Racket);
         * an inexact one is +-inf i (C99 G.6) */
        if (as_cpx(v)->real == vfix(0) && (as_cpx(v)->imag == vfix(1) || as_cpx(v)->imag == vfix(-1)))
            scm_raise_code(EC_DIVISION_BY_ZERO, "atan: division by zero: +i and -i are its poles");
        if (cpx_has_mpfr_part(v)) return mpfr_cpx_atan(v);   /* #1033 */
        /* exact parts that round onto a pole, as (0, (10^400 + 1) / 10^400) does:
         * the exact formula below, which the double would turn into an infinity (#1030) */
        bool exact_parts = (vis_fixnum(as_cpx(v)->real) || vis_bignum(as_cpx(v)->real) || vis_rational(as_cpx(v)->real)) &&
                           (vis_fixnum(as_cpx(v)->imag) || vis_bignum(as_cpx(v)->imag) || vis_rational(as_cpx(v)->imag));
        bool near_pole = exact_parts && num_to_double(as_cpx(v)->real) == 0.0 &&
                         fabs(num_to_double(as_cpx(v)->imag)) == 1.0;
        if (complex_fits_double(v) && !near_pole) return complex_fn_libm(v, catan_via_catanh);   /* #895 */
        val_t re = as_cpx(v)->real, im = as_cpx(v)->imag;
        if ((huge_part(re) || huge_part(im)) && !vis_surreal(re) && !vis_surreal(im)) {
            /* A part beyond a double, |z| > 1e308. On the cut (a zero real
             * part, |y| > 1), atan(iy) = +-pi/2 + i/y to double precision: the
             * side is the sign of an inexact zero (C99), and for an exact one
             * the sign of y (R7RS's formula), as complex_fn_libm does; i/y
             * underflows to a zero of the sign of y. complex_inverse would
             * drop the sign of the zero. Elsewhere atan z = -i atanh(iz) (C99
             * G.6), through the large-argument forms of atanh. */
            if (num_is_zero(re) && (re == vfix(0) || vis_flonum(re))) {
                double sy = num_is_negative(im) ? -1.0 : 1.0;
                double x0 = re == vfix(0) ? copysign(0.0, sy) : vfloat(re);
                return num_make_complex(num_make_float(copysign(M_PI / 2, x0)), num_make_float(copysign(0.0, sy)));
            }
            val_t w = complex_inverse(num_make_complex(num_neg(im), re), CI_ATANH);
            /* the imaginary part, about y/|z|^2, underflows: a zero of the sign of y */
            return num_make_complex(num_imag_part(w), zero_with_sign_of(num_neg(num_real_part(w)), im));
        }
        /* Other parts (exact parts that round onto a pole, ...): R7RS's own definition, atan z = (ln(1+iz) - ln(1-iz)) / 2i,
         * which puts an exact zero real part on the side of the cut that the sign
         * of y gives: (atan 0+2i) is pi/2 + 0.549i. (i/2) ln((1-iz)/(1+iz)) gave
         * -pi/2 there (#895). */
        val_t iz = num_mul(num_make_complex(vfix(0), vfix(1)), v);
        val_t d  = num_sub(num_log(num_add(vfix(1), iz)), num_log(num_sub(vfix(1), iz)));
        val_t r  = num_mul(num_make_complex(vfix(0), num_make_float(-0.5)), d);
        /* an exact zero real part off the cut gives a zero real part of no sign: +0.0,
         * as complex_fn_libm gives */
        if (as_cpx(v)->real == vfix(0) && vis_complex(r) && vis_flonum(as_cpx(r)->real) &&
            vfloat(as_cpx(r)->real) == 0.0)
            r = num_make_complex(num_make_float(0.0), as_cpx(r)->imag);
        return r;
    }
    return num_make_float(atan(num_to_double(v)));
}

/* Complex-aware transcendentals */
val_t num_exp(val_t v) {
    if (vis_oct(v)) return oct_apply(v, num_exp);
    if (vis_surreal(v)) return sur_lift(v, "exp", num_exp, d_exp);
    if (vis_symbolic(v)) return sx_exp(v);
    if (vis_mpfr(v)) return mpfr_num_exp(v);
    if (vis_quat(v)) {
        /* exp(q) = e^a · (cos‖v‖ + v̂·sin‖v‖) */
        Quaternion *q = as_quat(v);
        double a = q->a, b = q->b, c = q->c, d = q->d;
        double vnorm = hypot(hypot(b, c), d);
        double ea = exp(a);
        if (vnorm == 0.0) return quat_assemble(q, ea, 0.0);   /* inf * sin(0) is NaN (#707) */
        return quat_assemble(q, ea * cos(vnorm), ea * sin(vnorm));
    }
    if (vis_complex(v)) {
        double a = num_to_double(as_cpx(v)->real), b = num_to_double(as_cpx(v)->imag);
        double ea = exp(a);
        /* a zero imaginary part stays 0 with its sign: inf * sin(0) is NaN (#707) */
        if (b == 0.0) return num_make_complex(num_make_float(ea), num_make_float(b));
        if (isinf(ea) && isfinite(b)) {
            /* The magnitude overflows, and the phase b is an exact double with an exact cosine
             * and sine: an infinity with their sign, or 0 where one is exactly 0 (inf * 0 is
             * NaN) (#721). */
            double c = cos(b), sn = sin(b);
            return num_make_complex(num_make_float(c == 0.0 ? 0.0 : copysign(INFINITY, c)),
                                    num_make_float(sn == 0.0 ? 0.0 : copysign(INFINITY, sn)));
        }
        return num_make_complex(num_make_float(ea * cos(b)), num_make_float(ea * sin(b)));
    }
    return num_make_float(exp(num_to_double(v)));
}
/* An exact integer or rational that a double cannot hold: beyond about 1e308
 * (an infinity) or, nonzero, below about 1e-308 (0.0). An exact zero is a
 * fixnum, so a rational that gives 0.0 is one too small (#1030). */
static bool exact_beyond_double(val_t v) {
    if (!vis_bignum(v) && !vis_rational(v)) return false;
    double d = num_to_double(v);
    return !isfinite(d) || d == 0.0;
}

/* ln|x| of an exact number from its binary mantissa and exponent, x = m 2^e:
 * e ln 2 + ln|m|, finite for any exact x but 0 (#1030). */
static double exact_log_abs(val_t v) {
    double m; long e;
    huge_frexp(v, &m, &e);
    return (double)e * M_LN2 + log(fabs(m));
}

/* The parts of re + im i as doubles scaled by a common power of 2, xs 2^E and
 * ys 2^E, for ln|z| and arg z when an exact part is beyond a double (#1030).
 * A part more than 2^4000 below the other is a zero of its own sign; a zero
 * part keeps its sign. An infinite or NaN part is passed as it is, and the
 * other part then as a finite double of its sign (1.0), which is all arg and
 * ln|z| need beside an infinity; E is 0 then. */
static void complex_scaled_parts(val_t re, val_t im, double *xs, double *ys, long *E) {
    if (part_nonfinite(re) || part_nonfinite(im)) {
        *E = 0;
        *xs = part_nonfinite(re) ? num_to_double(re) : num_is_zero(re) ? num_to_double(re) : (num_is_negative(re) ? -1.0 : 1.0);
        *ys = part_nonfinite(im) ? num_to_double(im) : num_is_zero(im) ? num_to_double(im) : (num_is_negative(im) ? -1.0 : 1.0);
        return;
    }
    double mx, my; long ex, ey;
    huge_frexp(re, &mx, &ex); huge_frexp(im, &my, &ey);
    long e = mx == 0.0 ? ey : my == 0.0 ? ex : (ex > ey ? ex : ey);
    *xs = mx == 0.0 ? mx : ex - e < -4000 ? copysign(0.0, mx) : ldexp(mx, (int)(ex - e));
    *ys = my == 0.0 ? my : ey - e < -4000 ? copysign(0.0, my) : ldexp(my, (int)(ey - e));
    *E = e;
}

val_t num_log(val_t v) {
    if (vis_oct(v)) return oct_apply(v, num_log);
    if (vis_surreal(v)) return sur_lift(v, "log", num_log, d_log);
    if (vis_symbolic(v)) return sx_log(v);
    if (vis_mpfr(v)) {
        if (mpfr_sgn(as_mpfr(v)->x) < 0) {
            val_t neg = mpfr_num_neg(v), lg = mpfr_num_log(neg);
            /* the imaginary part is pi at the precision of the real part, not a double (#687) */
            return num_make_complex(lg, mpfr_c_pi(mpfr_val_prec(lg)));
        }
        return mpfr_num_log(v);
    }
    if (vis_quat(v)) {
        /* log(q) = ln‖q‖ + v̂·arccos(a/‖q‖)  (principal branch) */
        Quaternion *q = as_quat(v);
        /* hypot, not sqrt(a*a + ...): the squares overflow above 1e154 and underflow
         * below 1e-154; parts near DBL_MAX are scaled by 2^-k first (#755) */
        double p[4] = { q->a, q->b, q->c, q->d };
        int k = big_parts_scale(p, 4);
        double a = ldexp(q->a, -k);
        double qnorm = hypot(hypot(a, ldexp(q->b, -k)), hypot(ldexp(q->c, -k), ldexp(q->d, -k)));
        /* log 0 is -inf with a zero vector part, as the complex log 0; acos(0/0) was NaN (#686) */
        if (qnorm == 0.0) return num_make_quat(-INFINITY, 0.0, 0.0, 0.0);
        return quat_assemble(q, log(qnorm) + k * M_LN2, acos(a / qnorm));
    }
    if (vis_complex(v) && (exact_beyond_double(as_cpx(v)->real) || exact_beyond_double(as_cpx(v)->imag))) {
        /* An exact part beyond a double (#1030): ln|z| and arg z from the parts
         * scaled by a common power of 2, as huge_inverse does. A part more than
         * 2^4000 below the other is a zero of its own sign. */
        double xs, ys; long E;
        complex_scaled_parts(as_cpx(v)->real, as_cpx(v)->imag, &xs, &ys, &E);
        double lg = (double)E * M_LN2 + log(hypot(xs, ys));
        return num_make_complex(num_make_float(lg), num_make_float(atan2(ys, xs)));
    }
    if (vis_complex(v)) {
        double a = num_to_double(as_cpx(v)->real), b = num_to_double(as_cpx(v)->imag);
        /* hypot, not sqrt(a*a + b*b), whose square overflows for a part above 1e154 (#706) */
        double m = hypot(a, b);
        double lg = (isinf(m) && isfinite(a) && isfinite(b)) ? log(hypot(a * 0.5, b * 0.5)) + M_LN2 : log(m);
        return num_make_complex(num_make_float(lg), num_make_float(atan2(b, a)));
    }
    if (exact_beyond_double(v)) {   /* #1030: the double would be an infinity or 0 */
        double lg = exact_log_abs(v);
        if (num_is_negative(v)) return num_make_complex(num_make_float(lg), num_make_float(M_PI));
        return num_make_float(lg);
    }
    double x = num_to_double(v);
    if (x < 0) /* log of negative real → complex result */
        return num_make_complex(num_make_float(log(-x)), num_make_float(M_PI));
    return num_make_float(log(x));
}
val_t num_sin(val_t v) {
    if (vis_oct(v)) return oct_apply(v, num_sin);
    if (vis_surreal(v)) return sur_lift(v, "sin", num_sin, d_sin);
    if (vis_symbolic(v)) return sx_sin(v);
    if (vis_mpfr(v)) return mpfr_num_sin(v);
    if (vis_quat(v)) return quat_apply(v, num_sin);   /* #896 */
    if (vis_complex(v)) {
        double a = num_to_double(as_cpx(v)->real), b = num_to_double(as_cpx(v)->imag);
        return num_make_complex(num_make_float(trig_mul(sin(a), cosh(b))), num_make_float(trig_mul(cos(a), sinh(b))));
    }
    return num_make_float(sin(num_to_double(v)));
}
val_t num_cos(val_t v) {
    if (vis_oct(v)) return oct_apply(v, num_cos);
    if (vis_surreal(v)) return sur_lift(v, "cos", num_cos, d_cos);
    if (vis_symbolic(v)) return sx_cos(v);
    if (vis_mpfr(v)) return mpfr_num_cos(v);
    if (vis_quat(v)) return quat_apply(v, num_cos);   /* #896 */
    if (vis_complex(v)) {
        double a = num_to_double(as_cpx(v)->real), b = num_to_double(as_cpx(v)->imag);
        /* A zero imaginary part is +0.0. Written as "x + 0.0" this depended on
         * the compiler: a fused multiply-add keeps -0.0. */
        double im = -trig_mul(sin(a), sinh(b));
        if (im == 0.0) im = 0.0;
        return num_make_complex(num_make_float(trig_mul(cos(a), cosh(b))), num_make_float(im));
    }
    return num_make_float(cos(num_to_double(v)));
}
val_t num_tan(val_t v) {
    if (vis_oct(v)) return oct_apply(v, num_tan);
    if (vis_surreal(v)) return sur_lift(v, "tan", num_tan, d_tan);
    if (vis_symbolic(v)) return sx_tan(v);
    if (vis_mpfr(v)) return mpfr_num_tan(v);
    if (vis_quat(v)) return quat_apply(v, num_tan);   /* not sin / cos (#896) */
    if (vis_complex(v)) {
        /* tan z = -i tanh(iz): sin / cos was inf / inf for a large imaginary
         * part, and lost digits to cancellation (#877) */
        double a = num_to_double(as_cpx(v)->real), b = num_to_double(as_cpx(v)->imag);
        double re, im;
        complex_tanh_parts(-b, a, &re, &im);
        return num_make_complex(num_make_float(im), num_make_float(-re));
    }
    return num_make_float(tan(num_to_double(v)));
}
val_t num_atan2(val_t y, val_t x) {
    if (vis_symbolic(y) || vis_symbolic(x)) return sx_atan2(y, x);
    if (vis_surreal(y) || vis_surreal(x)) {
        /* atan2(y0 + dy, x0 + dx) = atan2(y0, x0) + (x0·dy − y0·dx) / (x0² + y0²) (#438) */
        val_t y0, dy, x0, dx;
        if (vis_surreal(y)) sur_split(y, &y0, &dy); else { y0 = y; dy = SUR_ZERO; }
        if (vis_surreal(x)) sur_split(x, &x0, &dx); else { x0 = x; dx = SUR_ZERO; }
        val_t f = num_atan2(y0, x0);
        if (sur_is_zero(dy) && sur_is_zero(dx)) return f;
        val_t r2 = num_add(num_mul(x0, x0), num_mul(y0, y0));
        val_t num = sur_sub(sur_mul(sur_from_val(x0), dy), sur_mul(sur_from_val(y0), dx));
        return sur_add(sur_from_val(f), sur_div(num, sur_from_val(r2)));
    }
    if (vis_complex(y) || vis_complex(x)) {
        /* A complex argument: atan2(y, x) = -i log((x + i y) / sqrt(x^2 + y^2)), the angle whose
         * tangent is y/x. The parts of a complex argument were dropped to doubles and the
         * imaginary ones ignored (#730). */
        val_t xi = vis_complex(x) ? num_imag_part(x) : vfix(0);
        val_t yi = vis_complex(y) ? num_imag_part(y) : vfix(0);
        /* No imaginary part on either side (0.0i): the real angle, with the signs of zero */
        if (num_is_zero(xi) && num_is_zero(yi))
            return num_atan2(vis_complex(y) ? num_real_part(y) : y, vis_complex(x) ? num_real_part(x) : x);
        if (num_is_zero(x) && num_is_zero(y)) return num_make_float(0.0);   /* (0, 0) as for real arguments */
        /* scale both by a power of two so that the squares neither overflow nor underflow (the
         * angle does not change, and a power of two is exact) */
        double mx = fmax(fmax(fabs(num_to_double(num_real_part(x))), fabs(num_to_double(xi))),
                         fmax(fabs(num_to_double(num_real_part(y))), fabs(num_to_double(yi))));
        if (mx > 0.0 && isfinite(mx)) {
            int e;
            frexp(mx, &e);
            val_t f = num_make_float(ldexp(1.0, -e));
            x = num_mul(x, f);
            y = num_mul(y, f);
        }
        val_t r2 = num_add(num_mul(x, x), num_mul(y, y));
        if (num_is_zero(r2))
            scm_raise(V_FALSE, "atan: undefined for x^2 + y^2 = 0");
        val_t i = num_make_complex(vfix(0), vfix(1));
        val_t z = num_add(x, num_mul(i, y));
        val_t w = num_log(num_div(z, num_sqrt(r2)));
        return num_mul(num_make_complex(vfix(0), vfix(-1)), w);
    }
    if (vis_mpfr(y) || vis_mpfr(x)) return mpfr_num_atan2(y, x);
    return num_make_float(atan2(num_to_double(y), num_to_double(x)));
}

val_t num_sinh(val_t v) {
    if (vis_oct(v)) return oct_apply(v, num_sinh);
    if (vis_surreal(v)) return sur_lift(v, "sinh", num_sinh, d_sinh);
    if (vis_symbolic(v)) return sx_sinh(v);
    if (vis_mpfr(v)) return mpfr_num_sinh(v);
    if (vis_quat(v)) return quat_apply(v, num_sinh);   /* #896 */
    if (vis_complex(v)) {
        double a = num_to_double(as_cpx(v)->real), b = num_to_double(as_cpx(v)->imag);
        return num_make_complex(num_make_float(trig_mul(cos(b), sinh(a))), num_make_float(trig_mul(sin(b), cosh(a))));
    }
    return num_make_float(sinh(num_to_double(v)));
}
val_t num_cosh(val_t v) {
    if (vis_oct(v)) return oct_apply(v, num_cosh);
    if (vis_surreal(v)) return sur_lift(v, "cosh", num_cosh, d_cosh);
    if (vis_symbolic(v)) return sx_cosh(v);
    if (vis_mpfr(v)) return mpfr_num_cosh(v);
    if (vis_quat(v)) return quat_apply(v, num_cosh);   /* #896 */
    if (vis_complex(v)) {
        double a = num_to_double(as_cpx(v)->real), b = num_to_double(as_cpx(v)->imag);
        return num_make_complex(num_make_float(trig_mul(cos(b), cosh(a))), num_make_float(trig_mul(sin(b), sinh(a))));
    }
    return num_make_float(cosh(num_to_double(v)));
}
val_t num_tanh(val_t v) {
    if (vis_oct(v)) return oct_apply(v, num_tanh);
    if (vis_surreal(v)) return sur_lift(v, "tanh", num_tanh, d_tanh);
    if (vis_symbolic(v)) return sx_tanh(v);
    if (vis_mpfr(v)) return mpfr_num_tanh(v);
    if (vis_quat(v)) return quat_apply(v, num_tanh);   /* not sinh / cosh (#896) */
    if (vis_complex(v)) {
        double a = num_to_double(as_cpx(v)->real), b = num_to_double(as_cpx(v)->imag);
        double re, im;
        complex_tanh_parts(a, b, &re, &im);
        return num_make_complex(num_make_float(re), num_make_float(im));
    }
    return num_make_float(tanh(num_to_double(v)));
}
val_t num_asinh(val_t v) {
    if (vis_oct(v)) return oct_apply(v, num_asinh);
    if (vis_surreal(v)) return sur_lift(v, "asinh", num_asinh, d_asinh);
    if (vis_symbolic(v)) return sx_asinh(v);
    if (vis_mpfr(v)) return mpfr_num_asinh(v);
    if (vis_quat(v)) return quat_apply(v, num_asinh);   /* #895 */
    if (vis_complex(v) && cpx_has_mpfr_part(v)) return mpfr_cpx_asinh(v);   /* #1033 */
    if (vis_complex(v) && complex_fits_double(v)) return complex_fn_libm(v, casinh);   /* #895 */
    if (vis_complex(v)) {
        val_t re = as_cpx(v)->real, im = as_cpx(v)->imag;
        if ((huge_part(re) || huge_part(im)) && !vis_surreal(re) && !vis_surreal(im)) {
            /* A part beyond a double, |z| > 1e308 (#895). On the cut (a zero
             * real part), asinh(iy) = +-ln 2|y| + sign(y) i pi/2 to double
             * precision, the real part's sign that of an inexact zero, or of y
             * for an exact one, as in atan above. Elsewhere asinh z =
             * i asin(-iz) (C99 G.6), through the large-argument forms of asin. */
            if (num_is_zero(re) && (re == vfix(0) || vis_flonum(re))) {
                double m; long e;
                huge_frexp(im, &m, &e);
                double sy = m < 0 ? -1.0 : 1.0;
                double x0 = re == vfix(0) ? copysign(0.0, sy) : vfloat(re);
                double L = (double)e * M_LN2 + log(fabs(m)) + M_LN2;
                return num_make_complex(num_make_float(copysign(L, x0)), num_make_float(sy * M_PI / 2));
            }
            val_t w = complex_inverse(num_make_complex(im, num_neg(re)), CI_ASIN);
            return num_make_complex(num_neg(num_imag_part(w)), zero_with_sign_of(num_real_part(w), im));
        }
        /* asinh(z) = ln(z + sqrt(z^2 + 1)) */
        return num_log(num_add(v, num_sqrt(num_add(num_mul(v, v), vfix(1)))));
    }
    return num_make_float(asinh(num_to_double(v)));
}
val_t num_acosh(val_t v) {
    if (vis_oct(v)) return oct_apply(v, num_acosh);
    if (vis_surreal(v)) return sur_lift(v, "acosh", num_acosh, d_acosh);
    if (vis_symbolic(v)) return sx_acosh(v);
    if (vis_mpfr(v)) return mpfr_inverse(CI_ACOSH, v);
    if (vis_complex(v)) return complex_inverse(v, CI_ACOSH);
    if (vis_quat(v)) {
        /* Project to the complex plane of q, apply the complex acosh, rebuild:
         * ln(q + sqrt(q^2 - 1)) is the other root when Re q < 0 (#700). */
        return quat_apply(v, num_acosh);
    }
    double d = num_to_double(v);
    if (!isfinite(d) && (vis_bignum(v) || vis_rational(v))) return huge_inverse(CI_ACOSH, v, vfix(0));   /* beyond a double (#708) */
    if (isfinite(d) && d < 1.0) {   /* below -1: acosh|x| + i pi; from -1 to 1: i acos x */
        if (d < -1.0) return real_domain_complex(acosh(-d), M_PI);
        return real_domain_complex(0.0, acos(d));
    }
    return num_make_float(acosh(d));
}
val_t num_atanh(val_t v) {
    if (vis_oct(v)) return oct_apply(v, num_atanh);
    if (vis_surreal(v)) return sur_lift(v, "atanh", num_atanh, d_atanh);
    if (vis_symbolic(v)) return sx_atanh(v);
    if (vis_mpfr(v)) return mpfr_inverse(CI_ATANH, v);
    if (vis_complex(v)) return complex_inverse(v, CI_ATANH);
    if (vis_quat(v))
        /* atanh(q) = (1/2) · ln((1+q)/(1−q)) */
        return num_mul(num_make_float(0.5),
                       num_log(num_div(num_add(vfix(1), v),
                                      num_sub(vfix(1), v))));
    double d = num_to_double(v);
    if (!isfinite(d) && (vis_bignum(v) || vis_rational(v))) return huge_inverse(CI_ATANH, v, vfix(0));   /* beyond a double (#708) */
    if (isfinite(d) && fabs(d) > 1.0)   /* atanh x = (1/2) ln((1+x)/(1-x)), the log of a negative number */
        return real_domain_complex(atanh(1.0 / d), M_PI / 2);   /* = (1/2) ln|(1+x)/(1-x)| without the cancellation for a large |x| */
    return num_make_float(atanh(d));
}
val_t num_cot(val_t v) {
    if (vis_symbolic(v)) return sx_cot(v);
    return num_div(num_cos(v), num_sin(v));
}
val_t num_sec(val_t v) {
    if (vis_symbolic(v)) return sx_sec(v);
    return num_div(vfix(1), num_cos(v));
}
val_t num_csc(val_t v) {
    if (vis_symbolic(v)) return sx_csc(v);
    return num_div(vfix(1), num_sin(v));
}

/* ---- Bitwise ---- */
val_t num_bitand(val_t a, val_t b) {
    if (vis_fixnum(a) && vis_fixnum(b)) return vfix(vunfix(a) & vunfix(b));
    mpz_t za,zb,zr; mpz_init(za); mpz_init(zb); mpz_init(zr);
    to_mpz(za,a); to_mpz(zb,b); mpz_and(zr,za,zb);
    val_t r=make_big_from_mpz(zr); mpz_clear(za); mpz_clear(zb); mpz_clear(zr); return r;
}
val_t num_bitor(val_t a, val_t b) {
    if (vis_fixnum(a) && vis_fixnum(b)) return vfix(vunfix(a) | vunfix(b));
    mpz_t za,zb,zr; mpz_init(za); mpz_init(zb); mpz_init(zr);
    to_mpz(za,a); to_mpz(zb,b); mpz_ior(zr,za,zb);
    val_t r=make_big_from_mpz(zr); mpz_clear(za); mpz_clear(zb); mpz_clear(zr); return r;
}
val_t num_bitxor(val_t a, val_t b) {
    if (vis_fixnum(a) && vis_fixnum(b)) return vfix(vunfix(a) ^ vunfix(b));
    mpz_t za,zb,zr; mpz_init(za); mpz_init(zb); mpz_init(zr);
    to_mpz(za,a); to_mpz(zb,b); mpz_xor(zr,za,zb);
    val_t r=make_big_from_mpz(zr); mpz_clear(za); mpz_clear(zb); mpz_clear(zr); return r;
}
val_t num_bitnot(val_t a) {
    if (vis_fixnum(a)) return vfix(~vunfix(a));
    mpz_t z; mpz_init(z); to_mpz(z,a); mpz_com(z,z);
    val_t r=make_big_from_mpz(z); mpz_clear(z); return r;
}
val_t num_shl(val_t a, int n) {
    if (n < 0) return num_shr(a, -n);
    if (vis_fixnum(a) && n < 30) {
        intptr_t x = vunfix(a), r = (intptr_t)((uintptr_t)x << n);
        if ((r >> n) == x && in_fixnum_range(r)) return vfix(r);   /* no bits lost */
    }
    if (vis_fixnum(a) && vunfix(a) == 0) return a;
    num_check_bits(exact_bits(a) + n, "arithmetic-shift");
    mpz_t z; mpz_init(z); to_mpz(z,a); mpz_mul_2exp(z,z,(mp_bitcnt_t)n);
    val_t r=make_big_from_mpz(z); mpz_clear(z); return r;
}
val_t num_shr(val_t a, int n) {
    if (n < 0) return num_shl(a, -n);
    /* a shift by the word width or more is undefined in C */
    if (vis_fixnum(a)) return vfix(vunfix(a) >> (n > 63 ? 63 : n));
    mpz_t z; mpz_init(z); to_mpz(z,a); mpz_fdiv_q_2exp(z,z,(mp_bitcnt_t)n);
    val_t r=make_big_from_mpz(z); mpz_clear(z); return r;
}
/* ---- Bits and bit fields: R6RS (rnrs arithmetic bitwise), SRFI 151 ----
 * An exact integer is read as an infinite two's-complement bit string: a
 * negative number has infinitely many 1 bits above its highest 0 bit. GMP's
 * mpz_tstbit, mpz_setbit, mpz_clrbit, mpz_scan1, mpz_fdiv_q_2exp and
 * mpz_fdiv_r_2exp all read a negative mpz that way. Bit 0 is the least
 * significant. The callers (builtins_r6rs.c, builtins_r7rs.c) have checked
 * that each integer argument is an exact integer and that start <= end.
 *
 * A field [start, end) of a negative number has 1 bits up to end, however far
 * above the number's own length that is. Copying, rotating or reversing a
 * field commutes with bitwise-not (op(a) = ~op(~a)), so those work on the
 * non-negative ~a and a result is refused as too large only when it is. A
 * size is checked against NUM_MAX_BITS before GMP is asked to build it. GMP's
 * memory is malloc'd and a raise does not return, so a check made after an
 * mpz_init clears the temporaries first. */

static void bits_check_clear(double bits, const char *who, mpz_ptr a, mpz_ptr b, mpz_ptr c) {
    if (bits <= NUM_MAX_BITS) return;
    if (a) mpz_clear(a);
    if (b) mpz_clear(b);
    if (c) mpz_clear(c);
    num_check_bits(bits, who);
}

static val_t bits_result(mpz_t z) { val_t r = make_big_from_mpz(z); mpz_clear(z); return r; }

/* SRFI 151 bit-count: the 1 bits of a >= 0, the 0 bits of a < 0. */
val_t num_bit_count(val_t a) {
    if (vis_fixnum(a)) {
        intptr_t n = vunfix(a);
        return vfix(__builtin_popcountll((uint64_t)(n < 0 ? ~n : n)));
    }
    mpz_t z; mpz_init(z); to_mpz(z, a);
    if (mpz_sgn(z) < 0) mpz_com(z, z);
    mp_bitcnt_t c = mpz_popcount(z);
    mpz_clear(z);
    return vfix((intptr_t)c);
}

/* integer-length / bitwise-length: bits needed for a >= 0, or for ~a when a < 0. */
val_t num_integer_length(val_t a) {
    if (vis_fixnum(a)) {
        intptr_t n = vunfix(a);
        uint64_t u = (uint64_t)(n < 0 ? ~n : n);
        return vfix(u ? 64 - __builtin_clzll(u) : 0);
    }
    mpz_t z; mpz_init(z); to_mpz(z, a);
    if (mpz_sgn(z) < 0) mpz_com(z, z);
    size_t len = mpz_sgn(z) ? mpz_sizeinbase(z, 2) : 0;
    mpz_clear(z);
    return vfix((intptr_t)len);
}

/* Index of the lowest 1 bit; -1 for 0. */
val_t num_first_bit_set(val_t a) {
    if (vis_fixnum(a)) {
        intptr_t n = vunfix(a);
        return vfix(n ? __builtin_ctzll((uint64_t)n) : -1);
    }
    return vfix((intptr_t)mpz_scan1(as_big(a)->z, 0));   /* a bignum is never 0 */
}

bool num_bit_set_p(val_t a, mp_bitcnt_t i) {
    if (vis_fixnum(a)) {
        intptr_t n = vunfix(a);
        return i >= 63 ? n < 0 : ((n >> i) & 1) != 0;
    }
    return mpz_tstbit(as_big(a)->z, i) != 0;
}

/* a with bit i set to bit. */
val_t num_copy_bit(val_t a, mp_bitcnt_t i, bool bit, const char *who) {
    if (num_bit_set_p(a, i) == bit) return a;
    num_check_bits((double)i + 2, who);
    mpz_t z; mpz_init(z); to_mpz(z, a);
    if (bit) mpz_setbit(z, i); else mpz_clrbit(z, i);
    return bits_result(z);
}

/* out = bits [s, e) of a, shifted down to bit 0. out must be initialised. */
static void bits_field(mpz_t out, val_t a, mp_bitcnt_t s, mp_bitcnt_t e) {
    to_mpz(out, a);
    mpz_fdiv_q_2exp(out, out, s);
    mpz_fdiv_r_2exp(out, out, e - s);
}

val_t num_bit_field(val_t a, mp_bitcnt_t s, mp_bitcnt_t e, const char *who) {
    mp_bitcnt_t w = e - s;
    if (vis_fixnum(a) && w < 62) {
        intptr_t n = vunfix(a) >> (s > 63 ? 63 : s);
        return vfix((intptr_t)((uint64_t)n & (((uint64_t)1 << w) - 1)));
    }
    if (num_is_negative(a)) num_check_bits((double)w, who);
    mpz_t z; mpz_init(z);
    bits_field(z, a, s, e);
    return bits_result(z);
}

/* a with its field at s replaced: oldf is the field as it is, newf as it is to
 * be (both already reduced to the field's width). Clears oldf and newf. */
static val_t bits_replace(val_t a, mpz_t oldf, mpz_t newf, mp_bitcnt_t s, const char *who) {
    mpz_xor(oldf, oldf, newf);                /* the bits that change */
    mpz_clear(newf);
    if (mpz_sgn(oldf) == 0) { mpz_clear(oldf); return a; }
    bits_check_clear((double)s + (double)mpz_sizeinbase(oldf, 2) + 1, who, oldf, NULL, NULL);
    mpz_mul_2exp(oldf, oldf, s);
    mpz_t z; mpz_init(z); to_mpz(z, a);
    mpz_xor(z, z, oldf);
    mpz_clear(oldf);
    return bits_result(z);
}

/* R6RS bitwise-copy-bit-field: to with [s, e) replaced by the low e - s bits of from. */
val_t num_copy_bit_field(val_t to, mp_bitcnt_t s, mp_bitcnt_t e, val_t from, const char *who) {
    if (num_is_negative(to))
        return num_bitnot(num_copy_bit_field(num_bitnot(to), s, e, num_bitnot(from), who));
    mp_bitcnt_t w = e - s;
    /* to >= 0 has only 0 bits above its length. The low w bits of a negative
     * from are 1 above its integer-length, so a field wider than that puts a
     * 1 at bit e - 1 and the result really has e bits. */
    if (num_is_negative(from) && w > (mp_bitcnt_t)vunfix(num_integer_length(from)))
        num_check_bits((double)e + 1, who);
    mpz_t oldf, newf; mpz_init(oldf); mpz_init(newf);
    bits_field(oldf, to, s, e);
    to_mpz(newf, from);
    mpz_fdiv_r_2exp(newf, newf, w);
    return bits_replace(to, oldf, newf, s, who);
}

/* R6RS bitwise-rotate-bit-field: the field [s, e) of a rotated count bits
 * towards the high end. count is a non-negative exact integer. */
val_t num_rotate_bit_field(val_t a, mp_bitcnt_t s, mp_bitcnt_t e, val_t count, const char *who) {
    mp_bitcnt_t w = e - s;
    if (w == 0) return a;
    mp_bitcnt_t c;
    if (vis_fixnum(count)) c = (mp_bitcnt_t)vunfix(count) % w;
    else c = mpz_fdiv_ui(as_big(count)->z, w);
    if (c == 0) return a;
    if (num_is_negative(a))
        return num_bitnot(num_rotate_bit_field(num_bitnot(a), s, e, count, who));
    mpz_t oldf, newf, lo; mpz_init(oldf); mpz_init(newf); mpz_init(lo);
    bits_field(oldf, a, s, e);
    bits_check_clear((double)mpz_sizeinbase(oldf, 2) + (double)c, who, oldf, newf, lo);
    mpz_mul_2exp(newf, oldf, c);              /* the low w - c bits move up */
    mpz_fdiv_q_2exp(lo, oldf, w - c);         /* the high c bits wrap round */
    mpz_ior(newf, newf, lo);
    mpz_fdiv_r_2exp(newf, newf, w);
    mpz_clear(lo);
    return bits_replace(a, oldf, newf, s, who);
}

/* R6RS bitwise-reverse-bit-field: the bits of [s, e) of a in reverse order. */
val_t num_reverse_bit_field(val_t a, mp_bitcnt_t s, mp_bitcnt_t e, const char *who) {
    mp_bitcnt_t w = e - s;
    if (w < 2) return a;
    if (num_is_negative(a))
        return num_bitnot(num_reverse_bit_field(num_bitnot(a), s, e, who));
    mpz_t oldf, newf; mpz_init(oldf); mpz_init(newf);
    bits_field(oldf, a, s, e);
    if (mpz_sgn(oldf) != 0) bits_check_clear((double)w, who, oldf, newf, NULL);
    for (mp_bitcnt_t i = mpz_scan1(oldf, 0); i < w; i = mpz_scan1(oldf, i + 1))
        mpz_setbit(newf, w - 1 - i);          /* scan1 past the last 1 bit gives ~0 */
    return bits_replace(a, oldf, newf, s, who);
}

/* ---- Complex ---- */
val_t num_real_part(val_t v) {
    if (vis_symbolic(v)) return sx_real(v);
    if (vis_quat(v)) return num_make_float(as_quat(v)->a);       /* #436 */
    if (vis_oct(v))  return num_make_float(as_oct(v)->e[0]);
    return vis_complex(v) ? as_cpx(v)->real : v;
}
/* The imaginary part of a quaternion or octonion is its vector part, a value
 * of the same type with a zero real part, so that real + imaginary = the
 * original (#436). */
val_t num_imag_part(val_t v) {
    if (vis_symbolic(v)) return sx_imag(v);
    if (vis_quat(v)) { Quaternion *q = as_quat(v); return num_make_quat(0.0, q->b, q->c, q->d); }
    if (vis_oct(v))  { double e[8]; memcpy(e, as_oct(v)->e, sizeof e); e[0] = 0.0; return num_make_oct(e); }
    return vis_complex(v) ? as_cpx(v)->imag : vfix(0);
}
val_t num_magnitude(val_t v) {
    if (!vis_complex(v)) {
        if (!(vis_number(v) || vis_symbolic(v))) arith_type_fail("magnitude", v, v);   /* not abs's name */
        return num_abs(v);
    }
    val_t re = as_cpx(v)->real, im = as_cpx(v)->imag;
    if (exact_beyond_double(re) || exact_beyond_double(im)) {
        /* beyond a double, its parts scaled first: still +inf.0 when |z| is */
        double xs, ys; long E;
        complex_scaled_parts(re, im, &xs, &ys, &E);
        return num_make_float(ldexp(hypot(xs, ys), (int)(E < INT_MIN ? INT_MIN : E > INT_MAX ? INT_MAX : E)));
    }
    /* hypot: the squares overflow above 1e154 */
    return num_make_float(hypot(num_to_double(re), num_to_double(im)));
}
val_t num_angle(val_t v) {
    if (!vis_complex(v)) return num_make_float(num_is_negative(v) ? M_PI : 0.0);
    val_t re = as_cpx(v)->real, im = as_cpx(v)->imag;
    if (exact_beyond_double(re) || exact_beyond_double(im)) {   /* atan2(inf, inf) is pi/4 */
        double xs, ys; long E;
        complex_scaled_parts(re, im, &xs, &ys, &E);
        return num_make_float(atan2(ys, xs));
    }
    return num_make_float(atan2(num_to_double(im), num_to_double(re)));
}
val_t num_conjugate(val_t v) {
    if (vis_symbolic(v)) return sx_conj(v);
    if (vis_quat(v)) return num_quat_conjugate(v);
    if (vis_oct(v)) return num_oct_conjugate(v);
    if (!vis_complex(v)) return v;
    return num_make_complex(as_cpx(v)->real, num_neg(as_cpx(v)->imag));
}

/* ---- Quaternion ---- */
val_t num_quat_a(val_t v) { return num_make_float(as_quat(v)->a); }
val_t num_quat_b(val_t v) { return num_make_float(as_quat(v)->b); }
val_t num_quat_c(val_t v) { return num_make_float(as_quat(v)->c); }
val_t num_quat_d(val_t v) { return num_make_float(as_quat(v)->d); }

val_t num_quat_norm(val_t v) {
    Quaternion *q = as_quat(v);
    return num_make_float(hypot(hypot(q->a, q->b), hypot(q->c, q->d)));   /* squares overflow above 1e154 */
}
val_t num_quat_normalize(val_t v) {
    Quaternion *q = as_quat(v);
    double n = sqrt(q->a*q->a + q->b*q->b + q->c*q->c + q->d*q->d);
    return num_make_quat(q->a/n, q->b/n, q->c/n, q->d/n);
}
val_t num_quat_conjugate(val_t v) {
    Quaternion *q = as_quat(v);
    return num_make_quat(q->a, -q->b, -q->c, -q->d);
}
val_t num_quat_inverse(val_t v) {
    Quaternion *q = as_quat(v);
    double n2 = q->a*q->a + q->b*q->b + q->c*q->c + q->d*q->d;
    return num_make_quat(q->a/n2, -q->b/n2, -q->c/n2, -q->d/n2);
}

/* Rotate 3-vector v3 (as quaternion 0+xi+yj+zk) by unit quaternion q */
val_t num_quat_rotate(val_t qv, val_t v3) {
    /* p' = q * p * q^-1 */
    val_t p   = v3;
    val_t qinv = num_quat_inverse(qv);
    return num_mul(num_mul(qv, p), qinv);
}

/* ---- Octonion ---- */
val_t num_oct_ref(val_t v, int i) { return num_make_float(as_oct(v)->e[i]); }
val_t num_oct_norm(val_t v) {
    double s = 0; for(int i=0;i<8;i++) s += as_oct(v)->e[i]*as_oct(v)->e[i];
    return num_make_float(sqrt(s));
}
val_t num_oct_conjugate(val_t v) {
    double e[8]; memcpy(e, as_oct(v)->e, 8*sizeof(double));
    for(int i=1;i<8;i++) e[i] = -e[i];
    return num_make_oct(e);
}
val_t num_oct_inverse(val_t v) {
    double e[8]; memcpy(e, as_oct(v)->e, 8*sizeof(double));
    /* conj(v) / |v|^2, with the parts first divided by the largest so that
     * the sum of squares neither underflows nor overflows (#684). */
    double m = 0.0;
    for (int i = 0; i < 8; i++) if (fabs(e[i]) > m) m = fabs(e[i]);
    if (m == 0.0 || !isfinite(m)) {
        double n2 = 0; for (int i = 0; i < 8; i++) n2 += e[i]*e[i];
        e[0] /= n2; for (int i = 1; i < 8; i++) e[i] = -e[i]/n2;
        return num_make_oct(e);
    }
    double n2 = 0;
    for (int i = 0; i < 8; i++) { e[i] /= m; n2 += e[i]*e[i]; }
    e[0] = e[0] / n2 / m;
    for (int i = 1; i < 8; i++) e[i] = -e[i] / n2 / m;
    return num_make_oct(e);
}

/* ---- Number <-> string ---- */

/* True iff every digit character in `s` after the first `keep` significant
 * digits is '0' -- i.e. reformatting at a higher precision than `keep`
 * added nothing but trailing zeros, not genuine extra digits. Skips the
 * sign, decimal point, and anything from an exponent marker onward. */
static bool num_only_trailing_zeros_after(const char *s, int keep) {
    int seen = 0;
    for (const char *p = s; *p; p++) {
        if (*p == 'e' || *p == 'E') break;
        if (*p < '0' || *p > '9') continue;
        if (++seen > keep && *p != '0') return false;
    }
    return true;
}

static int flonum_shortest_body(double d, char *buf, size_t bufsize) {
    /* NaN never round-trips via == (NaN != NaN in IEEE), so the loop below
     * would spin all the way to precision 17 for no benefit -- short-
     * circuit both non-finite cases directly.
     *
     * NaN is spelled as a literal "+nan.0" here (R7RS 6.2.6), NOT delegated to %g: a
     * NaN's sign bit is implementation-defined (IEEE 754 doesn't specify
     * what payload/sign a computation like 0.0/0.0 produces), and glibc's
     * printf faithfully reflects that bit in its output ("-nan" vs
     * "nan"), while other libcs (macOS's, for the exact same computed
     * value) don't set it -- confirmed via CI: this codebase's own
     * NaN round-trip test passed on macOS and failed on Linux for
     * exactly this reason, for a value neither platform's C code
     * chooses the sign of. curry's output (unlike inf, where the sign IS
     * meaningful and well-defined) doesn't distinguish signed NaNs at
     * all, so normalize to the same "+nan.0" spelling everywhere
     * regardless of the underlying bit. +inf/-inf's sign is unambiguous
     * IEEE 754, not implementation-defined. */
    if (d != d) {
        return snprintf(buf, bufsize, "+nan.0");
    }
    if (d == 1.0/0.0) return snprintf(buf, bufsize, "+inf.0");
    if (d == -1.0/0.0) return snprintf(buf, bufsize, "-inf.0");
    int p_min = 17;
    for (int prec = 1; prec <= 17; prec++) {
        snprintf(buf, bufsize, "%.*g", prec, d);
        if (strtod(buf, NULL) == d) { p_min = prec; break; }
    }
    /* %g switches to scientific notation whenever the value's decimal
     * exponent E satisfies E >= precision. For a "round" value that needs
     * few significant digits to round-trip (e.g. 100.0, p_min == 1), that
     * rule triggers scientific notation ("1e+02") purely because the
     * REQUIRED digit count is small -- not because the value's own
     * magnitude warrants it. Try bumping the precision used for the FINAL
     * formatting (not the round-trip search above, which must start low
     * to find the true minimal digit count) to also cover the integer
     * part's own digit count, so %g's notation choice reflects the
     * number's actual magnitude rather than the incidental digit count
     * needed to represent it exactly.
     *
     * This is only safe when the extra digits %g reveals at that higher
     * precision are genuine trailing zeros (true for a value that IS
     * decimal-clean in binary, like 100.0) rather than real bits of the
     * value's binary representation bleeding through (true for most
     * large-magnitude values that aren't exactly representable, e.g.
     * 1e300 -- (%.17g 1e300) is "1.0000000000000001e+300", not clean
     * zeros, because the double closest to 1e300 isn't exactly 10^300).
     * Bumping precision can never break the round-trip already
     * established above (more digits is always at least as accurate),
     * but it CAN accidentally turn a clean "1e+300" into 300 digits of
     * binary-conversion noise if applied blindly -- verify before using
     * it, and fall back to p_min's own natural formatting otherwise. */
    int exponent = (d == 0.0) ? 0 : (int)floor(log10(fabs(d)));
    int fmt_prec = p_min;
    if (exponent + 1 > fmt_prec) fmt_prec = exponent + 1;
    if (fmt_prec > 17) fmt_prec = 17;
    if (fmt_prec > p_min) {
        int n = snprintf(buf, bufsize, "%.*g", fmt_prec, d);
        if (num_only_trailing_zeros_after(buf, p_min)) return n;
    }
    return snprintf(buf, bufsize, "%.*g", p_min, d);
}

/* The same spelling without the ".0" for a whole value (1, not 1.0): for the
 * parts of a quaternion, which hold only doubles and are written like
 * 1+2i+3j+4k (#549: they went through %g, which kept 6 digits and wrote
 * NaN and infinities as nan and inf, so they did not read back). */
int num_double_to_shortest_part(double d, char *buf, size_t bufsize) {
    /* -0.0 keeps its sign through any reader: "-0" is the exact integer 0
     * when an octonion's parts are read as data (#554). */
    if (d == 0.0 && signbit(d)) return snprintf(buf, bufsize, "-0.0");
    return flonum_shortest_body(d, buf, bufsize);
}

/* Shortest round-tripping spelling of `d`, always readable back as an
 * inexact real (R7RS 6.2.6 / 6.13.3): a finite value with no decimal point
 * or exponent gets ".0" appended so 1000.0 does not print as the exact
 * integer 1000; non-finite values are +inf.0, -inf.0 and +nan.0. */
int num_flonum_to_shortest_cstr(double d, char *buf, size_t bufsize) {
    int n = flonum_shortest_body(d, buf, bufsize);
    if (n > 0 && (size_t)n + 3 <= bufsize && d == d && d != 1.0/0.0 && d != -1.0/0.0
        && !strpbrk(buf, ".eE")) {
        buf[n] = '.'; buf[n + 1] = '0'; buf[n + 2] = '\0';
        n += 2;
    }
    return n;
}

/* Copy len+1 bytes (including the NUL) of a C string into a freshly
 * allocated Curry String -- the "alloc a String, fill its fixed header
 * fields, memcpy the bytes in" sequence num_to_string's branches below
 * all repeated verbatim. Does not take ownership of `s`. */
static val_t string_from_cstr_len(const char *s, uint32_t len) {
    String *str = (String *)gc_alloc_atomic(sizeof(String) + len + 1);
    str->hdr.type = T_STRING; str->hdr.flags = 0;
    str->ilen = len; str->orig_cap = len; str->ext = NULL;
    memcpy(str->data, s, len + 1);
    return vptr(str);
}

/* Same, for a malloc'd C string this function takes ownership of and
 * frees -- covers the mpz_get_str/mpq_get_str result in each of
 * num_to_string's GMP-backed branches. */
static val_t string_from_owned_cstr(char *s) {
    val_t result = string_from_cstr_len(s, (uint32_t)strlen(s));
    free(s);
    return result;
}

val_t num_to_string(val_t v, int radix) {
    char buf[128];
    /* A quaternion in another radix (#554: the radix was ignored, and the
     * decimal text read back in that radix as another number): its parts
     * in the radix when they are all whole numbers, which is what the
     * quaternion parser takes in a radix (#531); otherwise the decimal
     * text, as for an inexact real. */
    /* Below radix 19 only: from there on i, j and k are digits and no text
     * is quaternion text (#531), so the decimal text below is as good. */
    if (radix != 10 && radix < 19 && vis_quat(v)) {
        Quaternion *q = as_quat(v);
        double parts[4] = { q->a, q->b, q->c, q->d };
        bool whole = true;
        for (int k = 0; k < 4; k++)
            if (!(isfinite(parts[k]) && parts[k] == floor(parts[k]) && fabs(parts[k]) < 9007199254740992.0))
                whole = false;
        if (whole) {
            static const char unit[4] = { 0, 'i', 'j', 'k' };
            val_t out = port_open_output_string();
            for (int k = 0; k < 4; k++) {
                double d = parts[k];
                bool neg = signbit(d) != 0;   /* -0.0 keeps its sign */
                if (k > 0 || neg) port_write_char(out, neg ? '-' : '+');
                mpz_t z; mpz_init_set_d(z, fabs(d));
                char *t = mpz_get_str(NULL, radix, z);
                port_write_string(out, t, (uint32_t)strlen(t));
                free(t); mpz_clear(z);
                if (unit[k]) port_write_char(out, unit[k]);
            }
            return port_get_output_string(out);
        }
    }
    if (vis_fixnum(v)) {
        /* GMP handles every radix uniformly, including binary.  Earlier code
         * used printf's %ld for radix==2 which silently produced decimal. */
        if (radix == 10) {
            snprintf(buf, sizeof(buf), "%ld", (long)vunfix(v));
        } else {
            mpz_t z; mpz_init_set_si(z, (long)vunfix(v));
            char *s = mpz_get_str(NULL, radix, z);
            val_t result = string_from_owned_cstr(s);
            mpz_clear(z);
            return result;
        }
    } else if (vis_bignum(v)) {
        return string_from_owned_cstr(mpz_get_str(NULL, radix, as_big(v)->z));
    } else if (vis_flonum(v)) {
        num_flonum_to_shortest_cstr(vfloat(v), buf, sizeof(buf));
    } else if (vis_mpfr(v)) {
        return mpfr_to_string(v, 0, radix);
    } else if (vis_rational(v)) {
        /* A dedicated branch, not the scm_write() fallback below: scm_write()
         * routes a rational through write_number_notation() (src/port.c),
         * which -- when current-number-notation is 'cuneiform/'neugebauer --
         * calls back into sex_to_cuneiform()/sex_to_neugebauer(). Either of
         * those falls back to num_to_string(v, 10) for a rational whose
         * integer part overflows the 64-base-60-digit cap
         * (mpz_to_base60_digits() returns -1), which would re-enter this
         * exact function and recurse forever (confirmed: segfault). Formatting
         * directly with GMP here, like the bignum branch above, sidesteps
         * write_number_notation() entirely. */
        return string_from_owned_cstr(mpq_get_str(NULL, radix, as_rat(v)->q));
    } else {
        /* Complex/quaternion/octonion/multivector/surreal/symbolic: radix is
         * meaningless for these, same as the flonum case above which already
         * ignores it. Delegate to the writer scm_write() already uses for
         * `display`/`write` rather than maintaining a second, partial printer
         * here -- safe from the rational's recursion risk above because none
         * of these route through write_number_notation() (see port.c's
         * scm_write: only flonum/bignum/rational do). */
        val_t p = port_open_output_string();
        scm_write(v, p);
        return port_get_output_string(p);
    }
    return string_from_cstr_len(buf, (uint32_t)strlen(buf));
}

val_t num_normalize(val_t v) {
    if (vis_bignum(v) && mpz_fits_slong_p(as_big(v)->z)) {
        long n = mpz_get_si(as_big(v)->z);
        if (in_fixnum_range(n)) return vfix(n);
    }
    return v;
}

/* ===================================================================
 * Sexagesimal (Babylonian/Neugebauer) number support — v1.2.5
 *
 * Two representations:
 *  1. Neugebauer notation: digits,separated,by,commas[;fractional,digits]
 *  2. Cuneiform Unicode:   𒁹 (ASH=1), 𒌋 (U=10), 𒑊 (SHAR2=0)
 *     digit groups separated by spaces; ASH and U additive within group.
 * =================================================================== */

/* Cuneiform Unicode codepoints */
#define CP_ASH   0x12079u   /* 𒁹 U+12079 CUNEIFORM SIGN ASH = 1 */
#define CP_U     0x1230Bu   /* 𒌋 U+1230B CUNEIFORM SIGN U    = 10 */
#define CP_SHAR2 0x1244Au   /* 𒑊 U+1244A CUNEIFORM NUMERIC SIGN TWO ASH TENU = 0
                             * (Seleucid zero placeholder; the glyph commonly
                             * labelled "𒑊" in Assyriology tools maps to U+1244A,
                             * not U+12469 SHAR2 which denotes 3600 in astronomy) */
#define CP_MIDDLE_DOT 0x00B7u /* · U+00B7 — the radix-point separator sex_to_cuneiform()
                               * renders between integer and fractional digit groups */

/* Extended-tower markers, chosen from real cuneiform syllabic/determinative
 * signs, reused here purely for their phonetic/symbolic value -- the same
 * way Babylonian scribes reused a sign's sound rather than its logographic
 * meaning. None collides with CP_ASH/CP_U/CP_SHAR2 (the digit glyphs).
 *
 * CP_SIGN_I and CP_DINGIR, however, are NOT unused elsewhere in Curry: 𒄿 is
 * also the sole cuneiform form of the `do` special form
 * (`AKK_SF("do", "alākum", "𒄿")` in akkadian_names.h) and appears within
 * several multi-glyph Akkadian words besides; 𒀭 (DINGIR) appears even more
 * often, being the divine determinative several coined procedure names are
 * built from (e.g. `surreal-real-part`'s cuneiform form is "𒀭𒄿" --
 * literally DINGIR + this same I sign). This is safe in practice today for
 * two independent reasons, not because the glyphs are reserved-word-free:
 * (1) `sex_parse_cuneiform`/`sex_parse_cuneiform_extended` never consult
 * `_akk_cuneiform_table` at all -- that whole-token reserved-keyword check
 * lives only in reader.c, upstream of `sex_parse_cuneiform` being called;
 * and (2) as of this writing reader.c's own tokenizer doesn't yet assemble
 * this extended notation into one token in the first place (only
 * `string->number` reaches this parser -- see module-sexagesimal.md), so no
 * currently-reachable bare source literal collides with `do` or with any
 * DINGIR-prefixed procedure alias. If reader.c is ever taught to tokenize
 * extended cuneiform literals directly, this reuse would need re-auditing
 * against the full akkadian_names.h table at that point -- it is not
 * checked or enforced anywhere today. Only CP_SIGN_E (𒂊) is actually unused
 * in akkadian_names.h. */
#define CP_SIGN_I 0x1213Fu  /* 𒄿 U+1213F CUNEIFORM SIGN I — marks the complex imaginary unit */
#define CP_SIGN_E 0x1208Au  /* 𒂊 U+1208A CUNEIFORM SIGN E — marks a basis blade e_n, followed
                             * by a cuneiform digit for n (1..8): quaternion/octonion/multivector */
#define CP_DINGIR 0x1202Du  /* 𒀭 U+1202D CUNEIFORM SIGN AN — the divine determinative real
                             * scribes prefixed to god-names, reused here to mark a surreal
                             * Hahn-series term's exponent (an "order of ω", i.e. an
                             * infinite/infinitesimal quantity) */

/* ---- UTF-8 helpers ---- */

/* Decode one codepoint from *s; advance *s past the bytes. Returns -1 at end.
 * Not static: symbolic_print.c's sx_write_cuneiform() reuses this (rather
 * than a second, laxer hand-rolled decoder) to find a symbol's first
 * codepoint when picking out a cuneiform-alias operator glyph. */
int sex_decode_cp(const char **s) {
    const unsigned char *p = (const unsigned char *)*s;
    if (!*p) return -1;
    uint32_t cp; int n;
    if      (*p < 0x80) { cp = *p;        n = 1; }
    else if (*p < 0xE0) { cp = *p & 0x1F; n = 2; }
    else if (*p < 0xF0) { cp = *p & 0x0F; n = 3; }
    else                { cp = *p & 0x07; n = 4; }
    for (int i = 1; i < n; i++) {
        if ((p[i] & 0xC0) != 0x80) return -1;
        cp = (cp << 6) | (p[i] & 0x3F);
    }
    *s += n;
    return (int)cp;
}

/* Encode one codepoint to UTF-8 bytes in buf (must have ≥5 bytes). Returns byte count. */
static int sex_encode_cp(uint32_t cp, char *buf) {
    if (cp < 0x80)    { buf[0]=(char)cp; return 1; }
    if (cp < 0x800)   { buf[0]=(char)(0xC0|(cp>>6));   buf[1]=(char)(0x80|(cp&0x3F)); return 2; }
    if (cp < 0x10000) { buf[0]=(char)(0xE0|(cp>>12));  buf[1]=(char)(0x80|((cp>>6)&0x3F)); buf[2]=(char)(0x80|(cp&0x3F)); return 3; }
    buf[0]=(char)(0xF0|(cp>>18)); buf[1]=(char)(0x80|((cp>>12)&0x3F));
    buf[2]=(char)(0x80|((cp>>6)&0x3F)); buf[3]=(char)(0x80|(cp&0x3F)); return 4;
}

/* ---- Dynamic string builder for sexagesimal output ---- */
typedef struct { char *buf; size_t len; size_t cap; } SexBuf;

static void sexbuf_init(SexBuf *b) {
    b->cap = 256; b->len = 0;
    b->buf = (char *)malloc(b->cap);
    b->buf[0] = '\0';
}
static void sexbuf_ensure(SexBuf *b, size_t extra) {
    while (b->len + extra + 1 >= b->cap) { b->cap *= 2; b->buf = (char *)realloc(b->buf, b->cap); }
}
static void sexbuf_push(SexBuf *b, char c) {
    sexbuf_ensure(b, 1); b->buf[b->len++] = c; b->buf[b->len] = '\0';
}
static void sexbuf_push_str(SexBuf *b, const char *s, size_t n) {
    sexbuf_ensure(b, n); memcpy(b->buf + b->len, s, n); b->len += n; b->buf[b->len] = '\0';
}
static void sexbuf_push_cp(SexBuf *b, uint32_t cp) {
    char tmp[5]; int n = sex_encode_cp(cp, tmp); sexbuf_push_str(b, tmp, (size_t)n);
}
static void sexbuf_push_int(SexBuf *b, int d) {
    char tmp[8]; int n = snprintf(tmp, sizeof(tmp), "%d", d);
    sexbuf_push_str(b, tmp, (size_t)n);
}
static val_t sexbuf_to_val(SexBuf *b) {
    uint32_t len = (uint32_t)b->len;
    String *str = (String *)gc_alloc_atomic(sizeof(String) + len + 1);
    str->hdr.type = T_STRING; str->hdr.flags = 0;
    str->ilen = len; str->hash = 0; str->orig_cap = len; str->ext = NULL;
    memcpy(str->data, b->buf, len + 1);
    free(b->buf); b->buf = NULL;
    return vptr(str);
}

/* ---- Base-60 digit extraction (MSB-first, using GMP) ---- */

/* Fill digits[] with base-60 representation of non-negative mpz n, MSB first.
 * Returns count, or -1 if n requires more than 64 base-60 digits (≥ 60^64).
 * digits[] must have room for at least 64 entries. */
static int mpz_to_base60_digits(mpz_t n, int *digits) {
    assert(mpz_sgn(n) >= 0);          /* caller must negate before calling */
    if (mpz_sgn(n) == 0) { digits[0] = 0; return 1; }
    int buf[64], cnt = 0;
    mpz_t tmp; mpz_init_set(tmp, n);
    while (mpz_sgn(tmp) > 0) {
        if (cnt >= 64) { mpz_clear(tmp); return -1; } /* overflow */
        buf[cnt++] = (int)mpz_tdiv_q_ui(tmp, tmp, 60);
    }
    mpz_clear(tmp);
    /* Reverse to get MSB first */
    for (int i = 0; i < cnt / 2; i++) { int t = buf[i]; buf[i] = buf[cnt-1-i]; buf[cnt-1-i] = t; }
    memcpy(digits, buf, (size_t)cnt * sizeof(int));
    return cnt;
}

/* ---- Rendering helpers ---- */

static void sex_render_neugebauer_digits(SexBuf *b, int *digs, int n) {
    for (int i = 0; i < n; i++) {
        if (i) sexbuf_push(b, ',');
        sexbuf_push_int(b, digs[i]);
    }
}

static void sex_render_cuneiform_digit(SexBuf *b, int digit) {
    if (digit == 0) { sexbuf_push_cp(b, CP_SHAR2); return; }
    for (int i = 0; i < digit / 10; i++) sexbuf_push_cp(b, CP_U);
    for (int i = 0; i < digit % 10; i++) sexbuf_push_cp(b, CP_ASH);
}

static void sex_render_cuneiform_digits(SexBuf *b, int *digs, int n) {
    for (int i = 0; i < n; i++) {
        if (i) sexbuf_push(b, ' ');
        sex_render_cuneiform_digit(b, digs[i]);
    }
}

/* ---- Shared digit-extraction for a Scheme number ---- */

/* digits[] must have room for 64 integer + 64 fractional entries each
 * (matches the buf[64] capacity in mpz_to_base60_digits). */
typedef struct {
    bool     neg;
    int      int_digs[64];
    int      nint;
    int      frac_digs[64];
    int      nfrac;
    bool     valid;
} SexDigs;

static void sex_get_digits(val_t v, int max_frac, SexDigs *out) {
    out->neg = false; out->nint = 0; out->nfrac = 0; out->valid = true;
    if (max_frac < 0) max_frac = 20;   /* auto = up to 20 fractional places */

    if (vis_fixnum(v) || vis_bignum(v)) {
        mpz_t tmp;
        if (vis_fixnum(v)) mpz_init_set_si(tmp, vunfix(v));
        else               mpz_init_set(tmp, as_big(v)->z);
        out->neg = mpz_sgn(tmp) < 0;
        if (out->neg) mpz_neg(tmp, tmp);
        out->nint = mpz_to_base60_digits(tmp, out->int_digs);
        mpz_clear(tmp);
        if (out->nint < 0) { out->valid = false; return; }
    } else if (vis_rational(v)) {
        mpq_t q; mpq_init(q); mpq_set(q, as_rat(v)->q);
        out->neg = mpq_sgn(q) < 0;
        if (out->neg) mpq_neg(q, q);

        mpz_t ip, num, den, rem;
        mpz_init(ip); mpz_init(num); mpz_init(den); mpz_init(rem);
        mpz_set(num, mpq_numref(q)); mpz_set(den, mpq_denref(q));
        mpz_fdiv_q(ip, num, den);
        /* rem = num - ip * den */
        mpz_mul(rem, ip, den); mpz_sub(rem, num, rem);

        out->nint = mpz_to_base60_digits(ip, out->int_digs);
        if (out->nint < 0) {
            mpz_clear(ip); mpz_clear(num); mpz_clear(den); mpz_clear(rem);
            mpq_clear(q); out->valid = false; return;
        }

        for (int i = 0; i < max_frac && i < 32; i++) {
            mpz_mul_ui(rem, rem, 60);
            mpz_t fd; mpz_init(fd);
            mpz_fdiv_q(fd, rem, den);
            out->frac_digs[out->nfrac++] = (int)mpz_get_ui(fd);
            mpz_mul(fd, fd, den); mpz_sub(rem, rem, fd);
            mpz_clear(fd);
            if (mpz_sgn(rem) == 0) break;
        }

        mpz_clear(ip); mpz_clear(num); mpz_clear(den); mpz_clear(rem);
        mpq_clear(q);
    } else if (vis_flonum(v)) {
        double d = vfloat(v);
        if (d != d || d == 1.0/0.0 || d == -1.0/0.0) { out->valid = false; return; }
        out->neg = d < 0; if (out->neg) d = -d;
        double int_d, frac_d = modf(d, &int_d);
        if (max_frac < 0 || max_frac > 4) max_frac = 4;  /* flonum default = 4 places */

        /* mpz_init_set_d, not (long)int_d: int_d can exceed LONG_MAX/LONG_MIN
         * for a large finite flonum (e.g. 1e300), and casting an
         * out-of-range double to long is undefined behavior. mpz_set_d
         * handles any finite double magnitude directly. */
        mpz_t tmp; mpz_init_set_d(tmp, int_d);
        out->nint = mpz_to_base60_digits(tmp, out->int_digs);
        mpz_clear(tmp);
        if (out->nint < 0) { out->valid = false; return; }

        /* frac_d == 0.0 here means d was exactly integral (e.g. 1.0) --
         * skip the loop entirely rather than running one iteration that
         * multiplies 0.0 by 60 and emits a spurious trailing "0" digit
         * (e.g. rendering 1.0 as "1;0" / "𒁹 · 𒑊" instead of plain "1"). */
        while (frac_d != 0.0 && out->nfrac < max_frac && out->nfrac < 32) {
            frac_d *= 60.0;
            double fi; frac_d = modf(frac_d, &fi);
            out->frac_digs[out->nfrac++] = (int)fi;
        }
    } else {
        out->valid = false;
    }
}

/* ---- Public API ---- */

/* Parse Neugebauer string "d0,d1,...[;f0,f1,...]" to a Scheme number.
 * No semicolon → pure base-60 integer.
 * With semicolon → integer.fractional exact rational. */
val_t sex_parse_neugebauer(const char *s) {
    /* Quick validation: only digits, commas, semicolons */
    for (const char *p = s; *p; p++) {
        if (!isdigit((unsigned char)*p) && *p != ',' && *p != ';') return V_FALSE;
    }

    const char *semi = strchr(s, ';');
    mpq_t result; mpq_init(result); mpq_set_ui(result, 0, 1);

    /* Integer digits */
    const char *p = s;
    const char *int_end = semi ? semi : (s + strlen(s));
    while (p < int_end) {
        char *next;
        long digit = strtol(p, &next, 10);
        if (next == p || digit < 0 || digit > 59) { mpq_clear(result); return V_FALSE; }
        mpq_t tmp; mpq_init(tmp);
        mpq_set_ui(tmp, 60, 1); mpq_mul(result, result, tmp);
        mpq_set_si(tmp, digit, 1); mpq_add(result, result, tmp);
        mpq_clear(tmp);
        p = next;
        if (p < int_end) {
            if (*p == ',') p++;
            else { mpq_clear(result); return V_FALSE; }
        }
    }

    /* Fractional digits */
    if (semi) {
        p = semi + 1;
        mpq_t denom; mpq_init(denom); mpq_set_ui(denom, 60, 1);
        bool ok = true;
        while (*p && ok) {
            char *next;
            long digit = strtol(p, &next, 10);
            if (next == p || digit < 0 || digit > 59) { ok = false; break; }
            mpq_t frac; mpq_init(frac);
            mpq_set_si(frac, digit, 1); mpq_div(frac, frac, denom);
            mpq_add(result, result, frac); mpq_clear(frac);
            mpq_t s60; mpq_init(s60); mpq_set_ui(s60, 60, 1);
            mpq_mul(denom, denom, s60); mpq_clear(s60);
            p = next;
            if (*p == ',') p++;
            else if (*p) { ok = false; break; }
        }
        mpq_clear(denom);
        if (!ok) { mpq_clear(result); return V_FALSE; }
    }

    val_t r = make_rat_from_mpq(result);
    mpq_clear(result);
    return r;
}

/* Parse one maximal run of space-separated sexagesimal digit-groups starting
 * at *pp (a group is ASH/U/SHAR2 glyphs, additive within the group). Fills
 * digits[] (MSB-first, up to max entries) and returns the count parsed.
 * Returns -1 on a malformed group (invalid glyph mid-group, digit > 59, or
 * more than max digits). Leaves *pp just past the last consumed group --
 * on a clean stop (end of string, or the next thing isn't a digit-group)
 * it does NOT consume the trailing spaces that led to that discovery, so
 * callers can inspect what follows (e.g. the '·' radix separator). */
static int sex_parse_cuneiform_digit_run(const char **pp, int *digits, int max) {
    const char *p = *pp;
    int n = 0;
    while (*p) {
        const char *before_spaces = p;
        while (*p == ' ') p++;
        if (!*p) { p = before_spaces; break; }

        const char *gstart = p;
        int cp = sex_decode_cp(&p);
        if (cp < 0) { p = before_spaces; break; }
        uint32_t ucp = (uint32_t)cp;
        if (ucp != CP_ASH && ucp != CP_U && ucp != CP_SHAR2) { p = before_spaces; break; }

        /* Re-read the full group (until space or end) */
        int tens = 0, ones = 0;
        bool is_zero_ph = false;
        p = gstart;
        while (*p && *p != ' ') {
            const char *gp = p;
            int gcp = sex_decode_cp(&p);
            if (gcp < 0) { p = gp; break; }
            uint32_t ugcp = (uint32_t)gcp;
            if      (ugcp == CP_U)     tens++;
            else if (ugcp == CP_ASH)   ones++;
            else if (ugcp == CP_SHAR2) is_zero_ph = true;
            else { p = gp; break; }
        }

        int digit = is_zero_ph ? 0 : tens * 10 + ones;
        if (digit > 59 || n >= max) return -1;
        digits[n++] = digit;
    }
    *pp = p;
    return n;
}

/* Parse a cuneiform glyph string to an exact number: a run of sexagesimal
 * digit-groups (space-separated) for the integer part, optionally followed
 * by " · " (the radix separator sex_to_cuneiform() emits) and another digit
 * run for the fractional part, optionally preceded by '-'. Returns V_FALSE
 * for anything that doesn't parse as a WHOLE (no partial-prefix successes --
 * see reader.c's cuneiform token dispatch, which relies on that to fall back
 * to interning an unrecognized token as a symbol, e.g. "𒁹𒈠" must fail
 * entirely rather than silently parsing as 1 and discarding "𒈠"). */
/* Parse one signed sexagesimal number (optional leading '-', an integer
 * digit-group run, optionally followed by " · " and a fractional digit-group
 * run) at *pp. Returns true and sets *out, advancing *pp past the number, on
 * success; false (leaving *pp unspecified) if there's no valid number there
 * at all. This is the core sex_parse_cuneiform() itself uses for a top-level
 * literal, and that the extended (complex/quaternion/octonion/multivector)
 * notation below reuses for the magnitude of each term. */
static bool sex_parse_cuneiform_number(const char **pp, val_t *out) {
    const char *p = *pp;
    bool neg = false;
    if (*p == '-') { neg = true; p++; }

    int int_digs[64];
    int nint = sex_parse_cuneiform_digit_run(&p, int_digs, 64);
    if (nint <= 0) return false;

    int frac_digs[64];
    int nfrac = 0;
    const char *after_int = p;
    while (*after_int == ' ') after_int++;
    const char *dot_end = after_int;
    int dcp = sex_decode_cp(&dot_end);
    if (dcp == (int)CP_MIDDLE_DOT) {
        const char *q = dot_end;
        while (*q == ' ') q++;
        int n = sex_parse_cuneiform_digit_run(&q, frac_digs, 64);
        /* If '·' isn't followed by digits, leave it unconsumed rather than
         * guessing -- the caller's own "whole string consumed" check will
         * reject it. */
        if (n > 0) { nfrac = n; p = q; }
    }

    if (nfrac == 0) {
        mpz_t total; mpz_init_set_ui(total, 0);
        for (int i = 0; i < nint; i++) {
            mpz_mul_ui(total, total, 60);
            mpz_add_ui(total, total, (unsigned long)int_digs[i]);
        }
        if (neg) mpz_neg(total, total);
        *out = make_big_from_mpz(total);
        mpz_clear(total);
    } else {
        mpq_t result; mpq_init(result); mpq_set_ui(result, 0, 1);
        mpq_t sixty; mpq_init(sixty); mpq_set_ui(sixty, 60, 1);
        for (int i = 0; i < nint; i++) {
            mpq_t tmp; mpq_init(tmp);
            mpq_mul(result, result, sixty);
            mpq_set_si(tmp, int_digs[i], 1); mpq_add(result, result, tmp);
            mpq_clear(tmp);
        }
        mpq_t denom; mpq_init(denom); mpq_set(denom, sixty);
        for (int i = 0; i < nfrac; i++) {
            mpq_t frac; mpq_init(frac);
            mpq_set_si(frac, frac_digs[i], 1); mpq_div(frac, frac, denom);
            mpq_add(result, result, frac); mpq_clear(frac);
            mpq_mul(denom, denom, sixty);
        }
        mpq_clear(denom); mpq_clear(sixty);
        if (neg) mpq_neg(result, result);
        *out = make_rat_from_mpq(result);
        mpq_clear(result);
    }
    *pp = p;
    return true;
}

/* Parse exactly one cuneiform digit-group (ASH/U/SHAR2 run, no leading
 * space) at *pp -- the single sexagesimal digit immediately following a
 * CP_SIGN_E basis marker (e.g. the "1" in "E1"). Returns the digit (0-59),
 * or -1 if there's none/it's invalid. Advances *pp past it on success. */
static int sex_parse_one_cuneiform_digit(const char **pp) {
    const char *p = *pp;
    int tens = 0, ones = 0;
    bool is_zero_ph = false, got = false;
    while (*p) {
        const char *gp = p;
        int gcp = sex_decode_cp(&p);
        if (gcp < 0) { p = gp; break; }
        uint32_t ugcp = (uint32_t)gcp;
        if      (ugcp == CP_U)     { tens++; got = true; }
        else if (ugcp == CP_ASH)   { ones++; got = true; }
        else if (ugcp == CP_SHAR2) { is_zero_ph = true; got = true; }
        else { p = gp; break; }
    }
    if (!got) return -1;
    int digit = is_zero_ph ? 0 : tens * 10 + ones;
    if (digit > 59) return -1;
    *pp = p;
    return digit;
}

/* One signed term of extended (complex/quaternion/octonion/multivector)
 * cuneiform notation: a sign, a magnitude, and the basis blade it multiplies
 * (a run of one-or-more CP_SIGN_E + digit units; empty for the scalar term,
 * which is handled separately by the caller). */
typedef struct { bool neg; val_t mag; int idxs[8]; int nidx; } CunTerm;

/* A multivector caps at 8 basis vectors (Cl(p,q,r), n=p+q+r<=8), i.e. up to
 * 2^8=256 blades, 255 of them non-scalar -- the true worst case for how many
 * extended-notation terms a single literal can carry (quaternion/octonion
 * only ever need 3/7, but the general-multivector fallback below needs
 * headroom for all of them or a legitimately-written literal with more than
 * 8 nonzero non-scalar blades would be rejected instead of round-tripping). */
#define CUN_MAX_TERMS 255

/* Parse the "('+'|'-') <magnitude> <marker>..." tail that follows a leading
 * scalar number in extended cuneiform notation. `first` is that already-
 * parsed leading number; `p` points just past it. Returns V_FALSE (fail
 * closed, same contract as sex_parse_cuneiform itself) on any malformed
 * term, a double-signed magnitude (e.g. "1--2i"), an out-of-range or
 * cross-term-repeated basis index (only 1..8 are valid: Multivector caps at
 * 8 basis vectors), or trailing unconsumed input. */
static val_t sex_parse_cuneiform_extended(val_t first, const char *p) {
    CunTerm terms[CUN_MAX_TERMS];   /* ~12KB on the stack -- actors run this
                                     * concurrently, so this must not be static */
    int nterms = 0;

    while (*p == '+' || *p == '-') {
        bool tneg = (*p == '-');
        p++;
        val_t mag;
        if (!sex_parse_cuneiform_number(&p, &mag)) return V_FALSE;
        /* A magnitude following an explicit sign token must not itself carry
         * one -- otherwise "1--2i" would parse as 1+2i instead of being
         * rejected (the two negatives silently cancelling). */
        if (num_is_negative(mag)) return V_FALSE;

        const char *mp = p;
        int mcp = sex_decode_cp(&mp);
        if (mcp == (int)CP_SIGN_I) {
            /* Complex: this must be the one and only term, and the marker
             * must end the string -- "a+bi" has exactly one imaginary part. */
            if (nterms != 0 || *mp != '\0') return V_FALSE;
            return num_make_complex(first, tneg ? num_neg(mag) : mag);
        }
        if (mcp != (int)CP_SIGN_E) return V_FALSE;

        int idxs[8], nidx = 0;
        while (mcp == (int)CP_SIGN_E) {
            p = mp; /* consume the E marker */
            int digit = sex_parse_one_cuneiform_digit(&p);
            if (digit < 1 || digit > 8 || nidx >= 8) return V_FALSE;
            idxs[nidx++] = digit;
            mp = p;
            mcp = sex_decode_cp(&mp);
        }
        if (nidx == 0 || nterms >= CUN_MAX_TERMS) return V_FALSE;
        terms[nterms].neg = tneg; terms[nterms].mag = mag;
        memcpy(terms[nterms].idxs, idxs, sizeof(idxs));
        terms[nterms].nidx = nidx;
        nterms++;
    }

    if (*p != '\0' || nterms == 0) return V_FALSE;

    /* Quaternion: a+b·E1+c·E2+d·E3, in that exact order, one index each --
     * the canonical form sex_to_cuneiform() writes for a T_QUATERNION.
     *
     * Note this treats i,j,k as grade-1 basis vectors e1,e2,e3 directly --
     * a different (and simpler, for notation purposes) convention from
     * `quaternion->mv`/`mv->quaternion` (multivec.c), which embed a
     * quaternion into Cl(3,0,0)'s *even* subalgebra via bivectors
     * (i=e12, j=e23, k=e13). The two conventions are unrelated: a
     * T_QUATERNION parsed here is never converted through a Multivector,
     * so this doesn't need to (and doesn't) agree with that embedding. */
    if (nterms == 3
        && terms[0].nidx == 1 && terms[0].idxs[0] == 1
        && terms[1].nidx == 1 && terms[1].idxs[0] == 2
        && terms[2].nidx == 1 && terms[2].idxs[0] == 3) {
        double a = num_to_double(first);
        double b = num_to_double(terms[0].mag) * (terms[0].neg ? -1.0 : 1.0);
        double c = num_to_double(terms[1].mag) * (terms[1].neg ? -1.0 : 1.0);
        double d = num_to_double(terms[2].mag) * (terms[2].neg ? -1.0 : 1.0);
        return num_make_quat(a, b, c, d);
    }

    /* Octonion: a+b·E1+...+h·E7, in that exact order, one index each. */
    if (nterms == 7) {
        bool ok = true;
        for (int i = 0; i < 7 && ok; i++)
            ok = (terms[i].nidx == 1 && terms[i].idxs[0] == i + 1);
        if (ok) {
            double e[8];
            e[0] = num_to_double(first);
            for (int i = 0; i < 7; i++)
                e[i + 1] = num_to_double(terms[i].mag) * (terms[i].neg ? -1.0 : 1.0);
            return num_make_oct(e);
        }
    }

    /* Otherwise: a general multivector. Cuneiform notation only records
     * coefficients per blade, never the metric signature (p,q,r aren't
     * observable from "E1"/"E2" alone) -- reconstruct as a Euclidean
     * Cl(n,0,0) sized to the highest basis index referenced. This loses
     * signature fidelity for non-Euclidean algebras (Cl(3,1,0), etc.);
     * acceptable for what this notation is for, but not a lossless
     * round-trip in general. */
    int n = 1;
    for (int i = 0; i < nterms; i++)
        for (int k = 0; k < terms[i].nidx; k++)
            if (terms[i].idxs[k] > n) n = terms[i].idxs[k];

    val_t mvv = mv_make(n, 0, 0);
    Multivector *mv = as_mv(mvv);
    mv->c[0] = num_to_double(first);
    bool blade_seen[256] = { false };   /* every blade but scalar starts unset;
                                         * catches a term repeating a blade
                                         * across DIFFERENT terms (not just
                                         * within one), which used to silently
                                         * overwrite instead of failing closed */
    for (int i = 0; i < nterms; i++) {
        uint32_t bitmap = 0;
        for (int k = 0; k < terms[i].nidx; k++) {
            uint32_t bit = 1u << (terms[i].idxs[k] - 1);
            if (bitmap & bit) return V_FALSE; /* repeated index within one blade */
            bitmap |= bit;
        }
        if (blade_seen[bitmap]) return V_FALSE; /* same blade written by an earlier term */
        blade_seen[bitmap] = true;
        double val = num_to_double(terms[i].mag);
        if (terms[i].neg) val = -val;
        mv->c[bitmap] = val;
    }
    return mvv;
}

val_t sex_parse_cuneiform(const char *s) {
    const char *p = s;
    val_t first;
    if (!sex_parse_cuneiform_number(&p, &first)) return V_FALSE;
    if (*p == '\0') return first;
    return sex_parse_cuneiform_extended(first, p);
}

/* Format a number in Neugebauer notation.
 * max_frac: max fractional sexagesimal places; <0 = auto (exact for rationals, 4 for floats).
 * Returns a Scheme string. */
val_t sex_to_neugebauer(val_t v, int max_frac) {
    /* Special flonum checks */
    if (vis_flonum(v)) {
        double d = vfloat(v);
        if (d != d)        return num_to_string(v, 10);  /* NaN */
        if (d == 1.0/0.0)  return num_to_string(v, 10);  /* +inf.0 */
        if (d == -1.0/0.0) return num_to_string(v, 10);  /* -inf.0 */
        if (max_frac < 0) max_frac = 4;
    }

    SexDigs digs;
    sex_get_digits(v, max_frac, &digs);
    if (!digs.valid) return num_to_string(v, 10);

    SexBuf b; sexbuf_init(&b);
    if (digs.neg) sexbuf_push(&b, '-');
    sex_render_neugebauer_digits(&b, digs.int_digs, digs.nint);
    if (digs.nfrac > 0) {
        sexbuf_push(&b, ';');
        sex_render_neugebauer_digits(&b, digs.frac_digs, digs.nfrac);
    }
    return sexbuf_to_val(&b);
}

/* Append one real (fixnum/bignum/rational/flonum) number's cuneiform digits
 * to b (with the "·" radix-point separator for a fractional part). Returns
 * false, leaving b unmodified in effect (caller discards it), if v is a
 * NaN/infinite flonum or otherwise not cuneiform-representable. */
static bool sex_append_cuneiform_number(SexBuf *b, val_t v, int max_frac) {
    if (vis_flonum(v)) {
        double d = vfloat(v);
        if (d != d || d == 1.0/0.0 || d == -1.0/0.0) return false;
    }
    SexDigs digs;
    sex_get_digits(v, max_frac, &digs);
    if (!digs.valid) return false;
    if (digs.neg) sexbuf_push(b, '-');
    sex_render_cuneiform_digits(b, digs.int_digs, digs.nint);
    if (digs.nfrac > 0) {
        sexbuf_push(b, ' ');
        sexbuf_push_cp(b, CP_MIDDLE_DOT);
        sexbuf_push(b, ' ');
        sex_render_cuneiform_digits(b, digs.frac_digs, digs.nfrac);
    }
    return true;
}

/* Append a signed extended-notation term's magnitude: "('+'|'-') <|mag|>". */
static bool sex_append_signed_term(SexBuf *b, double mag, int max_frac) {
    sexbuf_push(b, mag < 0.0 ? '-' : '+');
    return sex_append_cuneiform_number(b, num_make_float(fabs(mag)), max_frac);
}

/* Append the basis-blade suffix for a term: one CP_SIGN_E + digit per index. */
static void sex_append_basis_units(SexBuf *b, const int *idxs, int nidx) {
    for (int i = 0; i < nidx; i++) {
        sexbuf_push_cp(b, CP_SIGN_E);
        sex_render_cuneiform_digit(b, idxs[i]);
    }
}

/* Format a number as cuneiform glyph string.
 *
 * Real (fixnum/bignum/rational/flonum): plain sexagesimal digits, "·" radix
 * point for a fractional part (see sex_append_cuneiform_number).
 *
 * Complex/quaternion/octonion/multivector: "<scalar> ('+'|'-') <mag> <unit>"
 * repeated per component, where <unit> is CP_SIGN_I (the traditional single
 * imaginary axis) for complex, or one-or-more "CP_SIGN_E <digit>" basis-blade
 * units for the others (quaternion e1,e2,e3; octonion e1..e7; multivector
 * whatever blades are nonzero, digit = 1-based basis index, matching the
 * bitmap convention mv_write() already uses for its ASCII "e13" labels).
 * These four all round-trip through sex_parse_cuneiform() (see
 * sex_parse_cuneiform_extended) except that a general multivector's metric
 * signature (p,q,r) isn't recoverable from the notation and is reconstructed
 * as Euclidean on read-back.
 *
 * Anything else (surreal, symbolic, ...) falls back to num_to_string(),
 * same as an unrepresentable real number.
 */
val_t sex_to_cuneiform(val_t v) {
    int max_frac = 6;

    if (vis_surreal(v)) {
        Surreal *s = as_surreal(v);
        SexBuf b; sexbuf_init(&b);
        bool ok = (s->nterms > 0);
        for (int i = 0; i < s->nterms && ok; i++) {
            val_t exp = s->data[2*i], coeff = s->data[2*i + 1];
            if (i == 0) {
                ok = sex_append_cuneiform_number(&b, coeff, max_frac);
            } else {
                bool cneg = num_is_negative(coeff);
                sexbuf_push(&b, cneg ? '-' : '+');
                ok = sex_append_cuneiform_number(&b, cneg ? num_neg(coeff) : coeff, max_frac);
            }
            /* Real (exponent 0) terms are plain numbers; anything else is an
             * "order of ω" quantity, marked with the DINGIR determinative. */
            if (ok && !num_is_zero(exp)) {
                sexbuf_push_cp(&b, CP_DINGIR);
                ok = sex_append_cuneiform_number(&b, exp, max_frac);
            }
        }
        if (ok) return sexbuf_to_val(&b);
        free(b.buf);
        return num_to_string(v, 10);
    }

    if (vis_symbolic(v) || vis_symfn(v)) {
        /* Best-effort: writer only (see sx_write_cuneiform in
         * symbolic_print.c), no cuneiform-symbolic reader. */
        val_t p = port_open_output_string();
        sx_write_cuneiform(v, p);
        return port_get_output_string(p);
    }

    if (vis_complex(v)) {
        val_t re = as_cpx(v)->real, im = as_cpx(v)->imag;
        bool im_neg = num_is_negative(im);
        val_t im_mag = im_neg ? num_neg(im) : im;
        SexBuf b; sexbuf_init(&b);
        bool ok = sex_append_cuneiform_number(&b, re, max_frac);
        if (ok) { sexbuf_push(&b, im_neg ? '-' : '+'); ok = sex_append_cuneiform_number(&b, im_mag, max_frac); }
        if (ok) { sexbuf_push_cp(&b, CP_SIGN_I); return sexbuf_to_val(&b); }
        free(b.buf);
        return num_to_string(v, 10);
    }

    if (vis_quat(v)) {
        Quaternion *q = as_quat(v);
        SexBuf b; sexbuf_init(&b);
        bool ok = sex_append_cuneiform_number(&b, num_make_float(q->a), max_frac);
        if (ok) ok = sex_append_signed_term(&b, q->b, max_frac);
        if (ok) { int idx[] = {1}; sex_append_basis_units(&b, idx, 1); }
        if (ok) ok = sex_append_signed_term(&b, q->c, max_frac);
        if (ok) { int idx[] = {2}; sex_append_basis_units(&b, idx, 1); }
        if (ok) ok = sex_append_signed_term(&b, q->d, max_frac);
        if (ok) { int idx[] = {3}; sex_append_basis_units(&b, idx, 1); }
        if (ok) return sexbuf_to_val(&b);
        free(b.buf);
        return num_to_string(v, 10);
    }

    if (vis_oct(v)) {
        Octonion *o = as_oct(v);
        SexBuf b; sexbuf_init(&b);
        bool ok = sex_append_cuneiform_number(&b, num_make_float(o->e[0]), max_frac);
        for (int i = 1; ok && i <= 7; i++) {
            ok = sex_append_signed_term(&b, o->e[i], max_frac);
            if (ok) { int idx[] = {i}; sex_append_basis_units(&b, idx, 1); }
        }
        if (ok) return sexbuf_to_val(&b);
        free(b.buf);
        return num_to_string(v, 10);
    }

    if (vis_mv(v)) {
        Multivector *mv = as_mv(v);
        SexBuf b; sexbuf_init(&b);
        bool ok = sex_append_cuneiform_number(&b, num_make_float(mv->c[0]), max_frac);
        for (uint32_t i = 1; ok && i < mv->dim; i++) {
            double c = mv->c[i];
            if (c == 0.0) continue;
            ok = sex_append_signed_term(&b, c, max_frac);
            if (ok) {
                int idxs[8], nidx = 0;
                for (int k = 0; k < mv->n; k++) if (i & (1u << k)) idxs[nidx++] = k + 1;
                sex_append_basis_units(&b, idxs, nidx);
            }
        }
        if (ok) return sexbuf_to_val(&b);
        free(b.buf);
        return num_to_string(v, 10);
    }

    SexBuf b; sexbuf_init(&b);
    if (sex_append_cuneiform_number(&b, v, max_frac)) return sexbuf_to_val(&b);
    free(b.buf);
    return num_to_string(v, 10);
}
