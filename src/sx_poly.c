/*
 * sx_poly.c — Polynomial machinery for Phase 4c/4d
 *
 * Univariate: GCD, resultant, squarefree, factorisation, partial fractions.
 * Equation solving: linear, polynomial, linear systems.
 * Multivariate: Groebner basis (Buchberger, lex ordering).
 *
 * Internal representation: C arrays val_t c[0..n] where c[i] is the rational
 * coefficient of var^i.  All computation is over ℚ (exact).
 */

#include "eval.h"
#include "sx_poly.h"
#include "symbol.h"   /* sym_intern_cstr */
#include "symbolic.h"
#include "object.h"
#include "numeric.h"
#include "gc.h"
#include "builtins.h"   /* scm_cons */
#include <string.h>
#include <stdlib.h>

extern void scm_raise(val_t kind, const char *fmt, ...) __attribute__((noreturn));

/* ========================================================================== */
/* Internal helpers                                                            */
/* ========================================================================== */

static val_t Q(long n) { return vfix(n); }
static bool  qzero(val_t v) { return num_is_zero(v); }
static bool  qone(val_t v)  { return num_is_one(v); }

/* ========================================================================== */
/* PART 1: Dense coefficient arrays                                            */
/* ========================================================================== */

/* Allocate a zeroed coefficient array of length n+1 (degree n). */
static val_t *poly_alloc(int n) {
    val_t *c = (val_t *)gc_alloc_raw_pinned((size_t)(n + 1) * sizeof(val_t));
    for (int i = 0; i <= n; i++) c[i] = Q(0);
    return c;
}

/* Return degree of coefficient array (highest non-zero index), -1 for zero. */
static int poly_deg(val_t *c, int len) {
    for (int i = len - 1; i >= 0; i--)
        if (!qzero(c[i])) return i;
    return -1;
}

/* Numerator and denominator of an exact rational (an integer has denominator 1). */
static val_t rat_num(val_t v) {
    if (!vis_rational(v)) return v;
    mpz_t z; mpz_init_set(z, mpq_numref(as_rat(v)->q));
    val_t r = make_big_from_mpz(z); mpz_clear(z);
    return r;
}
static val_t rat_den(val_t v) {
    if (!vis_rational(v)) return Q(1);
    mpz_t z; mpz_init_set(z, mpq_denref(as_rat(v)->q));
    val_t r = make_big_from_mpz(z); mpz_clear(z);
    return r;
}

/* content(p) over the rationals: gcd of the numerators over the lcm of the
 * denominators, so that p / content(p) has coprime integer coefficients. For
 * integer coefficients this is their gcd. A rational coefficient used to raise
 * "exact integer required" here (#457). */
static val_t poly_content(val_t *c, int n) {
    val_t g = Q(0), l = Q(1);
    for (int i = 0; i <= n; i++) {
        if (qzero(c[i])) continue;
        g = num_gcd(g, num_abs(rat_num(c[i])));
        l = num_lcm(l, rat_den(c[i]));
    }
    return qzero(g) ? Q(1) : num_div(g, l);
}

/* Make primitive: divide all coefficients by their content */
static void poly_primitive(val_t *c, int n) {
    val_t g = poly_content(c, n);
    if (qone(g)) return;
    for (int i = 0; i <= n; i++) c[i] = num_div(c[i], g);
}

/* Scale c in place to a primitive integer polynomial with a positive leading
 * coefficient; returns s with (old c) = s * (new c). */
static val_t poly_normalize(val_t *c, int n) {
    int d = poly_deg(c, n + 1);
    if (d < 0) return Q(1);
    val_t s = poly_content(c, n);
    if (num_is_negative(c[d])) s = num_neg(s);
    if (qone(s)) return s;
    for (int i = 0; i <= n; i++) c[i] = num_div(c[i], s);
    return s;
}

/* Make monic: divide all coefficients by leading coefficient */
static void poly_monic(val_t *c, int n) {
    int d = poly_deg(c, n + 1);
    if (d < 0) return;
    val_t lc = c[d];
    if (qone(lc)) return;
    for (int i = 0; i <= d; i++) c[i] = num_div(c[i], lc);
}

/* Convert symbolic expression to dense coefficient array in var.
   Returns NULL if expr is not a polynomial in var.
   *out_deg is set to the degree. */
static val_t *expr_to_poly(val_t expr, val_t var, int *out_deg) {
    /* Simplify first to normalise SUB/NEG into ADD form */
    val_t ex = sx_simplify(sx_expand(expr));

    /* Collect additive terms */
    int nterms;
    val_t *terms;
    val_t single[1];
    if (vis_symexpr(ex) && as_symexpr(ex)->op == SX_ADD) {
        nterms = (int)as_symexpr(ex)->nargs;
        terms  = as_symexpr(ex)->args;
    } else {
        single[0] = ex; nterms = 1; terms = single;
    }

    /* First pass: find degree */
    long maxdeg = 0;
    for (int i = 0; i < nterms; i++) {
        val_t t = terms[i];
        /* quick degree estimate */
        if (vis_number(t)) continue;
        if (vis_symvar(t)) {
            if (sx_equal(t, var) && maxdeg < 1) maxdeg = 1;
            continue;
        }
        if (!vis_symexpr(t)) return NULL;
        SymExpr *se = as_symexpr(t);
        if (se->op == SX_EXPT && (int)se->nargs == 2 &&
            sx_equal(se->args[0], var) && vis_fixnum(se->args[1])) {
            long e = vunfix(se->args[1]);
            if (e > maxdeg) maxdeg = e;
        } else if (se->op == SX_MUL || se->op == SX_NEG) {
            long d = sx_degree_long(t, var);
            if (d > maxdeg) maxdeg = d;
        }
        /* If term contains var in a non-polynomial way, fail */
        if (sx_depends_on(t, var) && sx_degree_long(t, var) == 0)
            return NULL; /* e.g. sin(x) */
    }

    val_t *c = poly_alloc((int)maxdeg);

    /* Second pass: fill coefficients */
    for (int i = 0; i < nterms; i++) {
        val_t t = terms[i];
        long deg = 0; val_t coeff = Q(0);

        if (vis_number(t)) { coeff = t; deg = 0; }
        else if (vis_symvar(t)) {
            if (sx_equal(t, var)) { coeff = Q(1); deg = 1; }
            else if (!sx_depends_on(t, var)) { coeff = t; deg = 0; }
            else return NULL;
        } else if (vis_symexpr(t)) {
            SymExpr *se = as_symexpr(t);
            if (se->op == SX_NEG && (int)se->nargs == 1) {
                /* recurse: negate the inner term */
                val_t inner = se->args[0];
                long ideg; val_t ic = Q(0);
                if (vis_number(inner)) { ic = inner; ideg = 0; }
                else if (vis_symvar(inner) && sx_equal(inner, var)) { ic = Q(1); ideg = 1; }
                else if (vis_symexpr(inner)) {
                    SymExpr *ise = as_symexpr(inner);
                    if (ise->op == SX_EXPT && (int)ise->nargs == 2 &&
                        sx_equal(ise->args[0], var) && vis_fixnum(ise->args[1])) {
                        ic = Q(1); ideg = vunfix(ise->args[1]);
                    } else goto mul_path;
                } else goto mul_path;
                coeff = num_neg(ic); deg = ideg;
                goto add_coeff;
            }
            mul_path:
            if (se->op == SX_EXPT && (int)se->nargs == 2 &&
                sx_equal(se->args[0], var) && vis_fixnum(se->args[1])) {
                coeff = Q(1); deg = vunfix(se->args[1]);
            } else if (se->op == SX_MUL) {
                /* split: numeric factors × power-of-var factor */
                val_t num_part = Q(1);
                long pow_deg = 0;
                bool ok = true;
                for (int j = 0; j < (int)se->nargs && ok; j++) {
                    val_t f = se->args[j];
                    if (vis_number(f)) {
                        num_part = num_mul(num_part, f);
                    } else if (vis_symvar(f) && sx_equal(f, var)) {
                        pow_deg += 1;
                    } else if (vis_symexpr(f) &&
                               as_symexpr(f)->op == SX_EXPT &&
                               (int)as_symexpr(f)->nargs == 2 &&
                               sx_equal(as_symexpr(f)->args[0], var) &&
                               vis_fixnum(as_symexpr(f)->args[1])) {
                        pow_deg += vunfix(as_symexpr(f)->args[1]);
                    } else if (!sx_depends_on(f, var)) {
                        /* symbolic coefficient part — treat as non-poly if not pure number */
                        return NULL;
                    } else { ok = false; }
                }
                if (!ok) return NULL;
                coeff = num_part; deg = pow_deg;
            } else if (!sx_depends_on(t, var)) {
                coeff = t; deg = 0;
            } else {
                return NULL; /* non-polynomial term */
            }
        } else return NULL;

        add_coeff:
        if (deg > maxdeg) return NULL;
        c[deg] = num_add(c[deg], coeff);
    }

    *out_deg = poly_deg(c, (int)maxdeg + 1);
    return c;
}

/* Convert coefficient array back to SymExpr */
static val_t poly_to_expr(val_t *c, int n, val_t var) {
    int d = poly_deg(c, n + 1);
    if (d < 0) return Q(0);

    val_t terms[1024]; /* sufficient for reasonable degrees */
    int ri = 0;
    for (int i = d; i >= 0 && ri < 1024; i--) {
        if (qzero(c[i])) continue;
        val_t t;
        if (i == 0)      t = c[i];
        else if (i == 1) t = qone(c[i]) ? var : sx_mul(c[i], var);
        else {
            val_t vp = sx_expt(var, Q(i));
            t = qone(c[i]) ? vp : sx_mul(c[i], vp);
        }
        terms[ri++] = t;
    }
    if (ri == 0) return Q(0);
    if (ri == 1) return sx_simplify(terms[0]);
    return sx_simplify(sx_make_expr(SX_ADD, ri, terms));
}

/* ========================================================================== */
/* PART 2: Polynomial pseudo-division                                          */
/* ========================================================================== */

/*
 * Pseudo-division: compute pseudo-quotient Q and pseudo-remainder R such that
 *   lc(b)^(deg(a)-deg(b)+1) * a = Q*b + R
 * where lc(b) is the leading coefficient of b.
 * Used to avoid rational arithmetic blow-up in GCD computation.
 */
static void poly_pseudo_div(val_t *a, int da, val_t *b, int db,
                            val_t **qout, int *dq_out,
                            val_t **rout, int *dr_out) {
    int dq = da - db;
    val_t *q = poly_alloc(dq < 0 ? 0 : dq);
    val_t *r = poly_alloc(da);
    for (int i = 0; i <= da; i++) r[i] = a[i];

    val_t lcb = b[db];
    int dr = da;

    while (dr >= db) {
        val_t lcr = r[dr];
        int e = dr - db;
        /* q[e] += lcr / lcb  (pseudo: multiply through by lcb) */
        /* Actual pseudo: q[e] = lcr; scale everything by lcb */
        q[e] = lcr;
        for (int i = 0; i <= dr; i++) r[i] = num_mul(r[i], lcb);
        for (int j = 0; j <= db; j++) r[e + j] = num_sub(r[e + j], num_mul(lcr, b[j]));
        /* find new dr */
        int new_dr = dr - 1;
        while (new_dr >= 0 && qzero(r[new_dr])) new_dr--;
        dr = new_dr;
    }
    *qout = q; *dq_out = dq < 0 ? -1 : poly_deg(q, dq + 1);
    *rout = r; *dr_out = dr;
}

/* True polynomial division over the coefficient field: a = q*b + r with
 * deg r < deg b, no scaling. poly_pseudo_div above scales the remainder by the
 * divisor's leading coefficient at every step and leaves the quotient terms it
 * has already produced unscaled, so for a divisor whose leading coefficient is
 * not 1 neither result is a quotient or remainder of a. That is what the
 * subresultant GCD and the resultant want, and nothing else: use this wherever
 * the quotient or remainder itself is needed (#447: the integral of
 * x^2/(2x) came out as x^2/2). */
static void poly_div(val_t *a, int da, val_t *b, int db,
                     val_t **qout, int *dq_out,
                     val_t **rout, int *dr_out) {
    int dq = da - db;
    val_t *q = poly_alloc(dq < 0 ? 0 : dq);
    val_t *r = poly_alloc(da < 0 ? 0 : da);
    for (int i = 0; i <= da; i++) r[i] = a[i];
    val_t lcb = b[db];
    int dr = da;
    while (dr >= db) {
        int e = dr - db;
        val_t c = num_div(r[dr], lcb);
        q[e] = c;
        for (int j = 0; j <= db; j++) r[e + j] = num_sub(r[e + j], num_mul(c, b[j]));
        r[dr] = Q(0);                       /* exact by construction; drop rounding residue */
        int new_dr = dr - 1;
        while (new_dr >= 0 && qzero(r[new_dr])) new_dr--;
        dr = new_dr;
    }
    *qout = q; *dq_out = dq < 0 ? -1 : poly_deg(q, dq + 1);
    *rout = r; *dr_out = dr;
}

/* ========================================================================== */
/* PART 3: Polynomial GCD — subresultant PRS                                  */
/* ========================================================================== */

/* Negate all coefficients */
static void poly_negate(val_t *c, int n) {
    for (int i = 0; i <= n; i++) c[i] = num_neg(c[i]);
}

/* Copy coefficient array */
static val_t *poly_copy(val_t *c, int n) {
    val_t *out = poly_alloc(n);
    for (int i = 0; i <= n; i++) out[i] = c[i];
    return out;
}

val_t sx_poly_gcd(val_t p, val_t q, val_t var) {
    int dp, dq;
    val_t *cp = expr_to_poly(p, var, &dp);
    val_t *cq = expr_to_poly(q, var, &dq);
    if (!cp || !cq) scm_raise(V_FALSE, "poly-gcd: arguments must be polynomials");

    /* Trivial cases */
    if (dp < 0) return q;  /* gcd(0, q) = q */
    if (dq < 0) return p;  /* gcd(p, 0) = p */

    /* Ensure deg(a) >= deg(b) */
    val_t *a = dp >= dq ? poly_copy(cp, dp) : poly_copy(cq, dq);
    int    da = dp >= dq ? dp : dq;
    val_t *b = dp >= dq ? poly_copy(cq, dq) : poly_copy(cp, dp);
    int    db = dp >= dq ? dq : dp;

    /* Subresultant PRS */
    val_t beta = Q(db % 2 == 0 ? 1 : -1);
    val_t psi  = Q(-1);

    while (db >= 0) {
        val_t *rem; int dr;
        val_t *quot; int dqt;
        poly_pseudo_div(a, da, b, db, &quot, &dqt, &rem, &dr);
        (void)quot; (void)dqt;

        if (dr < 0) break; /* b divides a — b is gcd */

        /* Scale rem by beta */
        for (int i = 0; i <= dr; i++) rem[i] = num_div(rem[i], beta);

        int delta = da - db;
        /* Update psi and beta for next iteration */
        val_t lc_a = a[da];
        val_t new_psi;
        if (delta == 1) {
            new_psi = lc_a;
        } else {
            val_t psi_pow = num_expt(num_neg(psi), Q(delta - 1));
            new_psi = num_div(num_expt(lc_a, Q(delta)), psi_pow);
        }
        val_t new_beta = num_neg(num_mul(lc_a, num_expt(new_psi, Q(db))));

        a = b; da = db;
        b = rem; db = dr;
        psi = new_psi;
        beta = qzero(new_beta) ? Q(1) : new_beta;
    }

    /* b is the GCD (up to scalar) */
    if (db < 0) {
        /* GCD is a constant */
        return Q(1);
    }

    /* Make primitive and monic */
    poly_primitive(b, db);
    if (!qzero(b[db]) && vis_fixnum(b[db]) && vunfix(b[db]) < 0)
        poly_negate(b, db);
    poly_monic(b, db);

    return poly_to_expr(b, db, var);
}

/* ========================================================================== */
/* PART 4: Resultant                                                           */
/* ========================================================================== */

val_t sx_poly_resultant(val_t p, val_t q, val_t var) {
    int dp, dq;
    val_t *cp = expr_to_poly(p, var, &dp);
    val_t *cq = expr_to_poly(q, var, &dq);
    if (!cp || !cq) scm_raise(V_FALSE, "poly-resultant: arguments must be polynomials");
    if (dp < 0 || dq < 0) return Q(0);

    /* Euclid's algorithm on the true remainder (division over Q):
     *   res(a, b) = (-1)^(da*db) * lc(b)^(da - dr) * res(b, a mod b)
     * with dr = deg(a mod b), res(a, 0) = 0, and res(a, c) = c^da for a
     * constant c. (An earlier version used the pseudo-remainder, which is
     * scaled by a power of lc(b), without undoing the scale: non-monic
     * inputs gave a wrong value, #461.) */
    val_t *a = poly_copy(cp, dp); int da = dp;
    val_t *b = poly_copy(cq, dq); int db = dq;
    val_t res = Q(1);
    bool neg = false;

    if (da < db) {                       /* res(a, b) = (-1)^(da*db) res(b, a) */
        val_t *t = a; a = b; b = t;
        int td = da; da = db; db = td;
        if ((da % 2 == 1) && (db % 2 == 1)) neg = !neg;
    }
    for (;;) {
        if (db == 0) {                   /* b is a nonzero constant */
            res = num_mul(res, num_expt(b[0], Q(da)));
            break;
        }
        val_t *rem; int dr;
        val_t *quot; int dqt;
        poly_div(a, da, b, db, &quot, &dqt, &rem, &dr);
        (void)quot; (void)dqt;
        if (dr < 0) return Q(0);         /* b divides a: a common factor */
        res = num_mul(res, num_expt(b[db], Q(da - dr)));
        if ((da % 2 == 1) && (db % 2 == 1)) neg = !neg;
        a = b; da = db;
        b = rem; db = dr;
    }
    return neg ? num_neg(res) : res;
}

/* ========================================================================== */
/* PART 5: Squarefree factorisation (Yun's algorithm)                         */
/* ========================================================================== */

/* Exact polynomial quotient p/q (callers guarantee divisibility), made
 * primitive (content 1): the squarefree
 * factors of Yun's algorithm are only defined up to a constant, and this keeps
 * them in the form poly-squarefree has always returned. */
static val_t poly_exact_div_primitive(val_t p, val_t q, val_t var) {
    int dp, dq;
    val_t *cp = expr_to_poly(p, var, &dp);
    val_t *cq = expr_to_poly(q, var, &dq);
    if (!cp || !cq || dq < 0) return sx_div(p, q);
    if (dp < dq) return Q(0);
    val_t *rem; int dr;
    val_t *quot; int dqt;
    poly_div(cp, dp, cq, dq, &quot, &dqt, &rem, &dr);
    int d = dqt < 0 ? 0 : dqt;
    val_t content = poly_content(quot, d);
    if (!qone(content))
        for (int i = 0; i <= d; i++) quot[i] = num_div(quot[i], content);
    return poly_to_expr(quot, d, var);
}

/*
 * Yun's algorithm: given p(x), compute squarefree decomposition
 *   p = a_1 * a_2^2 * a_3^3 * ...
 * where each a_i is squarefree.
 * Returns Scheme list of (factor . multiplicity) pairs.
 */
val_t sx_poly_squarefree(val_t p, val_t var) {
    /* Expand to ensure we have a clean polynomial */
    val_t p_ex = sx_simplify(sx_expand(p));
    val_t dp   = sx_simplify(sx_expand(sx_diff(p_ex, var)));

    val_t result = V_NIL;

    /* g = gcd(p, p'),  a = p/g = squarefree radical */
    val_t g = sx_poly_gcd(p_ex, dp, var);
    val_t a = poly_exact_div_primitive(p_ex, g, var);

    int k = 1;
    while (k < 64) {
        /* Check if a is trivial */
        val_t a_s = sx_simplify(a);
        if (num_is_one(a_s) || (vis_fixnum(a_s) && (vunfix(a_s) == 1 || vunfix(a_s) == -1)))
            break;

        val_t b = sx_poly_gcd(g, a, var);           /* b = gcd(g, a) */
        val_t f = poly_exact_div_primitive(a, b, var);         /* f = factors at multiplicity k */
        val_t f_s = sx_simplify(f);
        if (!num_is_one(f_s) && !(vis_fixnum(f_s) && (vunfix(f_s) == 1 || vunfix(f_s) == -1)))
            result = scm_cons(scm_cons(f_s, Q(k)), result);

        a = b;
        g = poly_exact_div_primitive(g, b, var);
        k++;
    }

    /* Reverse to get ascending multiplicity order */
    val_t rev = V_NIL;
    while (vis_pair(result)) { rev = scm_cons(vcar(result), rev); result = vcdr(result); }
    return rev;
}

/* ========================================================================== */
/* PART 6: Factorisation over ℚ (Kronecker's algorithm)                       */
/* ========================================================================== */

/*
 * Kronecker's algorithm for univariate factorisation over ℚ.
 * Given primitive polynomial p(x) of degree n, tries all possible factors
 * of degree 1..floor(n/2) by interpolation at n/2+1 evaluation points.
 *
 * This is correct but O(exp) in worst case; sufficient for small degrees.
 */

/* Evaluate p(x) at x = v */
static val_t poly_eval_at(val_t *c, int n, val_t v) {
    /* Horner's method */
    val_t acc = Q(0);
    for (int i = n; i >= 0; i--)
        acc = num_add(num_mul(acc, v), c[i]);
    return acc;
}

/* Given a list of (x_i, y_i) pairs, find a polynomial of degree d passing
   through all of them using Lagrange interpolation.
   Returns coefficient array (pinned) or NULL if denominators are zero. */
static val_t *lagrange_interp(val_t *xs, val_t *ys, int npts, int *out_deg) {
    /* result as rational coefficients */
    val_t *coeff = poly_alloc(npts - 1);

    for (int i = 0; i < npts; i++) {
        /* L_i(x) = product_{j!=i} (x - x_j) / (x_i - x_j) */
        /* Compute L_i as array of coefficients */
        val_t *li = poly_alloc(npts - 1);
        li[0] = Q(1);
        int li_deg = 0;
        val_t denom = Q(1);
        for (int j = 0; j < npts; j++) {
            if (j == i) continue;
            /* li *= (x - x_j); descending, so li[k-1] is still the old one */
            for (int k = li_deg + 1; k >= 0; k--)
                li[k] = num_sub(k > 0 ? li[k - 1] : Q(0), num_mul(xs[j], li[k]));
            li_deg++;
            denom = num_mul(denom, num_sub(xs[i], xs[j]));
        }
        if (qzero(denom)) { return NULL; }
        val_t yi_over_denom = num_div(ys[i], denom);
        for (int k = 0; k <= li_deg; k++)
            coeff[k] = num_add(coeff[k], num_mul(li[k], yi_over_denom));
    }
    *out_deg = poly_deg(coeff, npts);
    return coeff;
}

/* Integer divisors of n (positive) as a val_t array */
static val_t *int_divisors(long n, int *count) {
    n = n < 0 ? -n : n;
    if (n == 0) { *count = 0; return NULL; }
    /* Count first */
    int cnt = 0;
    for (long i = 1; i * i <= n; i++)
        if (n % i == 0) cnt += (i * i == n) ? 1 : 2;
    val_t *divs = (val_t *)gc_alloc_raw_pinned((size_t)(2 * cnt) * sizeof(val_t));
    int k = 0;
    for (long i = 1; i * i <= n; i++) {
        if (n % i == 0) {
            divs[k++] = Q(i); divs[k++] = Q(-i);
            if (i * i != n) { divs[k++] = Q(n/i); divs[k++] = Q(-(n/i)); }
        }
    }
    *count = k;
    return divs;
}

/*
 * Try to find a factor of p (coefficient array, degree dp) of degree fd
 * by Kronecker interpolation.  Returns factor expr or Q(1) if not found.
 */
static val_t kronecker_find_factor(val_t *p, int dp, val_t var, int fd) {
    int npts = fd + 1;
    val_t *xs = (val_t *)gc_alloc_raw_pinned((size_t)npts * sizeof(val_t));
    val_t *ys = (val_t *)gc_alloc_raw_pinned((size_t)npts * sizeof(val_t));

    /* Choose evaluation points 0, 1, -1, 2, -2, ... */
    for (int i = 0; i < npts; i++) {
        xs[i] = (i == 0) ? Q(0) : (i % 2 == 1) ? Q((i+1)/2) : Q(-(i/2));
        ys[i] = poly_eval_at(p, dp, xs[i]);
    }

    /* Build sets of candidate y-values: divisors of each y_i */
    /* For each combination of divisors (one per point), try Lagrange interpolation */
    int *div_counts = (int *)gc_alloc_raw_pinned_atomic((size_t)npts * sizeof(int));
    val_t **divisors = (val_t **)gc_alloc_raw_pinned((size_t)npts * sizeof(val_t *));
    for (int i = 0; i < npts; i++) {
        if (!vis_fixnum(ys[i]))
            return Q(1); /* not a machine integer — can't do Kronecker */
        long yv = vunfix(ys[i]);
        if (yv == 0) {
            /* xs[i] is a root of p — (x - xs[i]) is a factor */
            /* Check if it divides p */
            val_t linear[2]; linear[0] = num_neg(xs[i]); linear[1] = Q(1);
            val_t *rem; int dr;
            val_t *quot; int dqt;
            val_t *p2 = poly_copy(p, dp);
            poly_pseudo_div(p2, dp, linear, 1, &quot, &dqt, &rem, &dr);
            if (dr < 0 || qzero(rem[0])) {
                /* (x - xs[i]) is a factor */
                val_t factor_expr = sx_sub(var, xs[i]);
                return sx_simplify(factor_expr);
            }
        }
        divisors[i] = int_divisors(yv == 0 ? 1 : yv, &div_counts[i]);
        if (div_counts[i] == 0) return Q(1);
    }

    /* Try all combinations (limited to avoid combinatorial explosion) */
    int *idx = (int *)gc_alloc_raw_pinned_atomic((size_t)npts * sizeof(int));
    memset(idx, 0, (size_t)npts * sizeof(int));

    int max_tries = 1;
    for (int i = 0; i < npts; i++) max_tries *= div_counts[i];
    if (max_tries > 4096) max_tries = 4096; /* safety limit */

    for (int attempt = 0; attempt < max_tries; attempt++) {
        val_t *cand_ys = (val_t *)gc_alloc_raw_pinned((size_t)npts * sizeof(val_t));
        for (int i = 0; i < npts; i++) cand_ys[i] = divisors[i][idx[i]];

        int cd;
        val_t *cand = lagrange_interp(xs, cand_ys, npts, &cd);
        if (cand && cd == fd) {
            /* Check if coefficients are integers and cand divides p */
            bool integer_coeffs = true;
            for (int i = 0; i <= cd; i++) {
                if (!vis_fixnum(cand[i])) { integer_coeffs = false; break; }
            }
            if (integer_coeffs && !qzero(cand[cd])) {
                /* Trial division. A factor and its negative are the same
                 * factor: keep the one with a positive leading coefficient. */
                if (num_is_negative(cand[cd])) poly_negate(cand, cd);
                /* Interpolation can give 20160*(x+2): a multiple of a factor
                 * divides p over the rationals too. Only the primitive one is
                 * a factor of a primitive p (Gauss). */
                poly_primitive(cand, cd);
                val_t *rem; int dr;
                val_t *quot; int dqt;
                val_t *p2 = poly_copy(p, dp);
                poly_pseudo_div(p2, dp, cand, cd, &quot, &dqt, &rem, &dr);
                if (dr < 0) {
                    return poly_to_expr(cand, cd, var);
                }
            }
        }

        /* Increment multi-index */
        for (int i = npts - 1; i >= 0; i--) {
            idx[i]++;
            if (idx[i] < div_counts[i]) break;
            idx[i] = 0;
        }
    }
    return Q(1); /* no factor found */
}

val_t sx_poly_factor(val_t p, val_t var) {
    int dp;
    val_t *cp = expr_to_poly(p, var, &dp);
    if (!cp) scm_raise(V_FALSE, "poly-factor: argument must be a polynomial");
    if (dp < 0) return scm_cons(scm_cons(Q(0), Q(1)), V_NIL);

    /* Extract the content and the sign of the leading coefficient, leaving a
     * primitive integer polynomial with a positive leading coefficient: the
     * factors are then too, and their product is exactly what remains. */
    val_t cont = poly_normalize(cp, dp);

    val_t result = V_NIL;
    if (!qone(cont)) result = scm_cons(scm_cons(cont, Q(1)), result);

    /* Squarefree decomposition first */
    val_t sqfree = sx_poly_squarefree(poly_to_expr(cp, dp, var), var);

    while (vis_pair(sqfree)) {
        val_t kv   = vcar(sqfree); sqfree = vcdr(sqfree);
        val_t factor = vcar(kv);
        val_t mult   = vcdr(kv);

        /* Factor the squarefree component */
        int dfi; val_t *cf = expr_to_poly(factor, var, &dfi);
        if (!cf || dfi <= 1) {
            /* Irreducible (degree 0 or 1) */
            result = scm_cons(scm_cons(factor, mult), result);
            continue;
        }

        /* Try Kronecker for degrees 1 .. floor(dfi/2) */
        int drem = dfi;
        val_t *crem = cf;
        bool found_any = false;

        for (int trial_deg = 1; trial_deg <= drem / 2; trial_deg++) {
            val_t f = kronecker_find_factor(crem, drem, var, trial_deg);
            if (!vis_fixnum(f) || vunfix(f) != 1) {
                /* Found a factor */
                int df; val_t *cf2 = expr_to_poly(f, var, &df);
                (void)df;
                /* Divide out completely */
                while (true) {
                    val_t *rem; int dr; val_t *quot; int dqt;
                    val_t *crem2 = poly_copy(crem, drem);
                    if (!cf2) break;
                    poly_div(crem2, drem, cf2, df, &quot, &dqt, &rem, &dr);
                    if (dr >= 0) break;
                    result = scm_cons(scm_cons(sx_simplify(f), mult), result);
                    /* quot is new remainder */
                    crem = quot; drem = dqt;
                    poly_normalize(crem, drem);
                    found_any = true;
                    trial_deg = 0; /* restart search with reduced polynomial */
                    break;
                }
            }
        }

        /* Whatever remains is irreducible */
        val_t rem_expr = poly_to_expr(crem, drem, var);
        val_t rs = sx_simplify(rem_expr);
        if (!num_is_one(rs))
            result = scm_cons(scm_cons(rs, mult), result);
        (void)found_any;
    }

    /* Reverse */
    val_t rev = V_NIL;
    while (vis_pair(result)) { rev = scm_cons(vcar(result), rev); result = vcdr(result); }
    return rev;
}

/* ========================================================================== */
/* PART 7: Partial fractions                                                   */
/* ========================================================================== */

static val_t *poly_mul(val_t *a, int da, val_t *b, int db, int *dout) {
    if (da < 0 || db < 0) { *dout = -1; return poly_alloc(0); }
    val_t *r = poly_alloc(da + db);
    for (int i = 0; i <= da; i++)
        for (int j = 0; j <= db; j++)
            r[i + j] = num_add(r[i + j], num_mul(a[i], b[j]));
    *dout = poly_deg(r, da + db + 1);
    return r;
}

static val_t *poly_sub(val_t *a, int da, val_t *b, int db, int *dout) {
    int n = da > db ? da : db;
    if (n < 0) n = 0;
    val_t *r = poly_alloc(n);
    for (int i = 0; i <= da; i++) r[i] = a[i];
    for (int i = 0; i <= db; i++) r[i] = num_sub(r[i], b[i]);
    *dout = poly_deg(r, n + 1);
    return r;
}

/*
 * Extended Euclidean algorithm: returns g = gcd(a, b) (up to a constant) and
 * sets *s_out so that s*a + t*b = g for some t. Exact division over the
 * rationals throughout.
 */
static val_t *poly_bezout(val_t *a, int da, val_t *b, int db,
                          val_t **s_out, int *ds_out, int *dg_out) {
    val_t *r0 = poly_copy(a, da < 0 ? 0 : da); int d0 = da;
    val_t *r1 = poly_copy(b, db < 0 ? 0 : db); int d1 = db;
    val_t *s0 = poly_alloc(0); s0[0] = Q(1); int ds0 = 0;
    val_t *s1 = poly_alloc(0); int ds1 = -1;
    while (d1 >= 0) {
        val_t *q, *r2; int dq, d2;
        poly_div(r0, d0, r1, d1, &q, &dq, &r2, &d2);
        int dqs, ds2;
        val_t *qs = poly_mul(q, dq, s1, ds1, &dqs);
        val_t *s2 = poly_sub(s0, ds0, qs, dqs, &ds2);
        r0 = r1; d0 = d1; r1 = r2; d1 = d2;
        s0 = s1; ds0 = ds1; s1 = s2; ds1 = ds2;
    }
    *s_out = s0; *ds_out = ds0; *dg_out = d0;
    return r0;
}

/* One term A / f^k of a partial-fraction decomposition. */
typedef struct { val_t A; val_t f; long k; } PfTerm;

/* Coefficients must be exact numbers; a flonum is converted to the exact
 * rational it stands for, so that every step below is exact. */
static bool poly_make_exact(val_t *c, int n) {
    for (int i = 0; i <= n; i++) {
        if (vis_flonum(c[i])) {
            double d = num_to_double(c[i]);
            if (d != d || d - d != 0) return false;     /* NaN or infinity */
            c[i] = num_exact(c[i]);
        } else if (!(vis_fixnum(c[i]) || vis_bignum(c[i]) || vis_rational(c[i]))) {
            return false;
        }
    }
    return true;
}

/*
 * Decompose N/D into a polynomial part plus terms A/f^k, with f irreducible
 * over the rationals, deg A < deg f. Works over the rationals:
 *   1. D = c * P with P = prod f_i^m_i from the factoriser (a mismatch means
 *      the factoriser missed something: refuse),
 *   2. N/P = sum N_i / f_i^m_i by the Chinese remainder theorem:
 *      N_i = N * (P/f_i^m_i)^-1 mod f_i^m_i, from the extended Euclid,
 *   3. each N_i / f^m is split by writing N_i in powers of f.
 * Returns false when the input is not such a quotient or cannot be factored.
 */
static bool pf_decompose(val_t num_expr, val_t den_expr, val_t var,
                         val_t *poly_part, PfTerm **terms_out, int *nterms_out) {
    int dn, dd;
    val_t *cn = expr_to_poly(num_expr, var, &dn);
    val_t *cd = expr_to_poly(den_expr, var, &dd);
    if (!cn || !cd || dd < 0) return false;
    if (dn >= 0 && !poly_make_exact(cn, dn)) return false;
    if (!poly_make_exact(cd, dd)) return false;

    *poly_part = Q(0); *terms_out = NULL; *nterms_out = 0;

    /* D = scale * Dn, Dn primitive with integer coefficients */
    val_t scale = poly_normalize(cd, dd);
    for (int i = 0; i <= dn; i++) cn[i] = num_div(cn[i], scale);

    val_t *rn = cn; int drn = dn;
    if (dn >= dd) {
        val_t *quot, *rem; int dq, dr;
        poly_div(cn, dn, cd, dd, &quot, &dq, &rem, &dr);
        *poly_part = poly_to_expr(quot, dq < 0 ? 0 : dq, var);
        rn = rem; drn = dr;
    }
    if (drn < 0 || dd == 0) return true;

    /* Factors, each primitive with a positive leading coefficient */
    val_t flist = sx_poly_factor(poly_to_expr(cd, dd, var), var);
    int nf = 0;
    for (val_t l = flist; vis_pair(l); l = vcdr(l)) nf++;
    val_t **F = (val_t **)gc_alloc_raw_pinned((size_t)(nf + 1) * sizeof(val_t *));
    val_t **G = (val_t **)gc_alloc_raw_pinned((size_t)(nf + 1) * sizeof(val_t *));
    int *dF = (int *)gc_alloc_raw_pinned_atomic((size_t)(nf + 1) * sizeof(int));
    int *dG = (int *)gc_alloc_raw_pinned_atomic((size_t)(nf + 1) * sizeof(int));
    long *M = (long *)gc_alloc_raw_pinned_atomic((size_t)(nf + 1) * sizeof(long));
    int n = 0;
    val_t *P = poly_alloc(0); P[0] = Q(1); int dP = 0;
    for (val_t l = flist; vis_pair(l); l = vcdr(l)) {
        val_t kv = vcar(l);
        if (!vis_fixnum(vcdr(kv)) || vunfix(vcdr(kv)) < 1) return false;
        int df; val_t *cf = expr_to_poly(vcar(kv), var, &df);
        if (!cf || df < 0) return false;
        if (df == 0) continue;                  /* a constant: absorbed below */
        if (!poly_make_exact(cf, df)) return false;
        poly_normalize(cf, df);
        F[n] = cf; dF[n] = df; M[n] = vunfix(vcdr(kv));
        G[n] = poly_alloc(0); G[n][0] = Q(1); dG[n] = 0;
        for (long j = 0; j < M[n]; j++) G[n] = poly_mul(G[n], dG[n], cf, df, &dG[n]);
        P = poly_mul(P, dP, G[n], dG[n], &dP);
        n++;
    }
    if (n == 0 || dP != dd) return false;       /* factoriser lost or gained a factor */

    /* Dn = k * P for a constant k, or the factorisation is wrong */
    val_t *kq, *kr; int dkq, dkr;
    poly_div(cd, dd, P, dP, &kq, &dkq, &kr, &dkr);
    if (dkr >= 0 || dkq != 0) return false;
    val_t k = kq[0];
    for (int i = 0; i <= drn; i++) rn[i] = num_div(rn[i], k);

    PfTerm *terms = (PfTerm *)gc_alloc_raw_pinned((size_t)(dd + 1) * sizeof(PfTerm));
    int nt = 0;
    for (int i = 0; i < n; i++) {
        val_t *E, *er; int dE, der;
        poly_div(P, dP, G[i], dG[i], &E, &dE, &er, &der);
        val_t *s; int ds, dg;
        val_t *g = poly_bezout(E, dE, G[i], dG[i], &s, &ds, &dg);
        if (dg != 0) return false;              /* not coprime: cannot happen */
        int dt, dm;
        val_t *t = poly_mul(rn, drn, s, ds, &dt);
        val_t *m, *q0; int dq0;
        poly_div(t, dt, G[i], dG[i], &q0, &dq0, &m, &dm);
        for (int j = 0; j <= dm; j++) m[j] = num_div(m[j], g[0]);

        /* N_i = r_0 + f (r_1 + f (r_2 + ...)),  N_i / f^m = sum r_j / f^(m-j) */
        val_t fe = poly_to_expr(F[i], dF[i], var);
        val_t *cur = m; int dc = dm;
        for (long j = 0; j < M[i] && dc >= 0; j++) {
            val_t *q, *r; int dq, dr;
            poly_div(cur, dc, F[i], dF[i], &q, &dq, &r, &dr);
            if (dr >= 0) {
                terms[nt].A = poly_to_expr(r, dr, var);
                terms[nt].f = fe;
                terms[nt].k = M[i] - j;
                nt++;
            }
            cur = q; dc = dq;
        }
        if (nt > dd) return false;              /* cannot happen: at most deg D terms */
    }
    *terms_out = terms; *nterms_out = nt;
    return true;
}

val_t sx_partial_fractions(val_t num_expr, val_t den_expr, val_t var) {
    val_t poly_part; PfTerm *terms; int nt;
    if (!pf_decompose(num_expr, den_expr, var, &poly_part, &terms, &nt))
        return sx_div(num_expr, den_expr);
    val_t result = poly_part;
    for (int i = 0; i < nt; i++) {
        val_t fk = terms[i].k == 1 ? terms[i].f : sx_expt(terms[i].f, Q(terms[i].k));
        result = sx_add(result, sx_div(terms[i].A, fk));
    }
    return sx_simplify(result);
}

/* ========================================================================== */
/* PART 8: Equation solving                                                    */
/* ========================================================================== */

val_t sx_solve(val_t expr, val_t var) {
    check_c_stack_depth("symbolic");
    /* Normalise: expand and collect */
    val_t p = sx_simplify(sx_expand(expr));
    /* x does not occur: a nonzero number has no roots, but 0 has every x and
     * a symbolic constant (a - 1, or exp(2x) - 1 solved for (exp x), whose
     * exp(2x) is independent of the unknown) has none or every x depending
     * on its value. Not solved: #f, as for (sin x). Both gave () (#795). */
    if (!sx_depends_on(p, var))
        return vis_number(p) && !num_is_zero(p) ? V_NIL : V_FALSE;
    int dp;
    val_t *cp = expr_to_poly(p, var, &dp);

    if (!cp) {
        /* Not a polynomial with numeric coefficients. Linear and quadratic
         * with symbolic coefficients (a*x^2 + b*x - c) still have a formula.
         * The leading coefficient is taken to be nonzero, as for any generic
         * solution in the symbols; that is what solving for x means here. */
        val_t cs[3];
        if (sx_poly_coeffs(p, var, 2, cs)) {
            int deg = 2;
            while (deg > 0 && vis_number(cs[deg]) && num_is_zero(cs[deg])) deg--;
            if (deg == 1) {
                val_t sol = sx_simplify(sx_div(sx_neg(cs[0]), cs[1]));
                return scm_cons(sol, V_NIL);
            }
            if (deg == 2) {
                val_t disc = sx_simplify(sx_sub(sx_mul(cs[1], cs[1]),
                                                sx_mul(Q(4), sx_mul(cs[2], cs[0]))));
                val_t sqrt_disc = sx_sqrt(disc);
                val_t denom = sx_mul(Q(2), cs[2]);
                val_t s1 = sx_simplify(sx_div(sx_add(sx_neg(cs[1]), sqrt_disc), denom));
                val_t s2 = sx_simplify(sx_div(sx_sub(sx_neg(cs[1]), sqrt_disc), denom));
                return scm_cons(s1, scm_cons(s2, V_NIL));
            }
        }
        /* Not a polynomial — return unevaluated (future: trig/exp solvers) */
        return V_FALSE;
    }

    /* Degree 0 or the zero polynomial cannot depend on var, which the check
     * above has handled; as it does, a number other than 0 has no roots and
     * anything else is not solved. */
    if (dp <= 0) return dp == 0 && vis_number(cp[0]) && !num_is_zero(cp[0]) ? V_NIL : V_FALSE;

    if (dp == 1) {
        /* Linear: c[1]*x + c[0] = 0 → x = -c[0]/c[1] */
        val_t sol = sx_simplify(num_neg(num_div(cp[0], cp[1])));
        return scm_cons(sol, V_NIL);
    }

    if (dp == 2) {
        /* Quadratic: c[2]*x² + c[1]*x + c[0] = 0 */
        val_t a2 = cp[2], b2 = cp[1], c2 = cp[0];
        val_t disc = sx_simplify(sx_sub(sx_mul(b2, b2),
                                        sx_mul(Q(4), sx_mul(a2, c2))));
        if (vis_number(disc)) {
            /* Exact discriminant */
            if (num_is_zero(disc)) {
                val_t sol = sx_simplify(num_neg(num_div(b2, num_mul(Q(2), a2))));
                return scm_cons(sol, V_NIL);
            }
            val_t sqrt_disc = sx_simplify(sx_sqrt(disc));
            val_t denom = num_mul(Q(2), a2);
            val_t s1 = sx_simplify(num_div(sx_add(num_neg(b2), sqrt_disc), denom));
            val_t s2 = sx_simplify(num_div(sx_sub(num_neg(b2), sqrt_disc), denom));
            return scm_cons(s1, scm_cons(s2, V_NIL));
        }
        /* Symbolic discriminant */
        val_t sqrt_disc = sx_sqrt(disc);
        val_t denom = sx_mul(Q(2), a2);
        val_t s1 = sx_simplify(sx_div(sx_add(sx_neg(b2), sqrt_disc), denom));
        val_t s2 = sx_simplify(sx_div(sx_sub(sx_neg(b2), sqrt_disc), denom));
        return scm_cons(s1, scm_cons(s2, V_NIL));
    }

    /* Degree >= 3: factorise and solve each factor */
    val_t factors = sx_poly_factor(p, var);
    val_t solutions = V_NIL;

    while (vis_pair(factors)) {
        val_t kv = vcar(factors); factors = vcdr(factors);
        val_t f  = vcar(kv);
        /* A factor as large as the polynomial itself is irreducible over the
         * rationals. Solving it again would recurse on the same polynomial
         * forever (#615), and there is no closed form to fall back on. */
        if (sx_degree_long(f, var) >= dp)
            scm_raise(V_FALSE, "solve: no closed form for an irreducible polynomial of degree %d", dp);
        /* Recursively solve f = 0 */
        val_t fsols = sx_solve(f, var);
        if (vis_pair(fsols) || vis_nil(fsols)) {
            val_t scan = fsols;
            while (vis_pair(scan)) {
                solutions = scm_cons(vcar(scan), solutions);
                scan = vcdr(scan);
            }
        }
    }

    return solutions;
}

/* ========================================================================== */
/* PART 9: Linear system solver (Gaussian elimination)                         */
/* ========================================================================== */

/* Zero for sure: a number equal to zero. A symbolic entry is not provably zero. */
static bool sys_zero(val_t v) { return vis_number(v) && num_is_zero(v); }

/* Entries are numbers or expressions in the other symbols (a, b, ...). Each is
 * expanded and simplified so that a*b - b*a becomes the exact zero. */
static val_t sys_norm(val_t v) { return sx_simplify(sx_expand(v)); }

/* Arithmetic that stays on the numeric tower when both operands are numbers,
 * so a system of numbers pays nothing for the symbolic path. */
static val_t sys_div(val_t a, val_t b) {
    return (vis_number(a) && vis_number(b)) ? num_div(a, b) : sx_div(a, b);
}
static val_t sys_sub_mul(val_t x, val_t f, val_t y) {          /* x - f*y */
    if (vis_number(x) && vis_number(f) && vis_number(y))
        return num_sub(x, num_mul(f, y));
    return sys_norm(sx_sub(x, sx_mul(f, y)));
}

/* Determinant of the n x n matrix a, by cofactor expansion along its first
 * unused row over the columns not yet in `used`. The cost grows as n!, so only
 * a small symbolic system comes here. */
static val_t sys_det(val_t **a, int n, int row, unsigned used) {
    check_c_stack_depth("symbolic");
    if (row == n) return Q(1);
    val_t sum = Q(0);
    int sign = 1;
    for (int col = 0; col < n; col++) {
        if (used & (1u << col)) continue;
        if (!sys_zero(a[row][col])) {
            val_t t = sx_mul(a[row][col], sys_det(a, n, row + 1, used | (1u << col)));
            sum = sign > 0 ? sx_add(sum, t) : sx_sub(sum, t);
        }
        sign = -sign;
    }
    return sys_norm(sum);
}

#define SYS_SYMBOLIC_MAX 6   /* most unknowns in a system with symbolic coefficients */

val_t sx_solve_system(val_t eqs, val_t vars) {
    int m = scm_list_length(eqs), n = scm_list_length(vars);
    if (m < 1 || n < 1 || n > 64) return V_FALSE;

    val_t var_arr[64];
    val_t tmp = vars;
    for (int i = 0; i < n; i++) {
        var_arr[i] = vcar(tmp); tmp = vcdr(tmp);
        if (!vis_symvar(var_arr[i])) return V_FALSE;
    }

    /* Build augmented matrix [A | b]. Each item is an equation (= lhs rhs) or
     * an expression meaning expr = 0. */
    val_t **mat = (val_t **)gc_alloc_raw_pinned((size_t)m * sizeof(val_t *));
    for (int i = 0; i < m; i++) {
        mat[i] = (val_t *)gc_alloc_raw_pinned((size_t)(n + 1) * sizeof(val_t));
        for (int j = 0; j <= n; j++) mat[i][j] = Q(0);
    }

    tmp = eqs;
    for (int i = 0; i < m; i++) {
        val_t eq = vcar(tmp); tmp = vcdr(tmp);
        if (sx_is_equation(eq))
            eq = sx_sub(as_symexpr(eq)->args[0], as_symexpr(eq)->args[1]);
        val_t ex = sys_norm(eq);
        /* Coefficients by partial differentiation (exact for linear). A
         * coefficient may be symbolic, but it must not contain a variable
         * being solved for, or the system is not linear in them. */
        for (int j = 0; j < n; j++) {
            val_t c_expr = sys_norm(sx_diff(ex, var_arr[j]));
            for (int k = 0; k < n; k++)
                if (sx_depends_on(c_expr, var_arr[k])) return V_FALSE;   /* non-linear */
            mat[i][j] = c_expr;
        }
        /* RHS = -(constant term): the expression with every variable at 0. */
        val_t zero_sub = ex;
        for (int j = 0; j < n; j++)
            zero_sub = sx_substitute(zero_sub, var_arr[j], Q(0));
        zero_sub = sys_norm(zero_sub);
        for (int k = 0; k < n; k++)
            if (sx_depends_on(zero_sub, var_arr[k])) return V_FALSE;
        mat[i][n] = sys_norm(sx_neg(zero_sub));
    }

    /* Coefficients that are not all numbers: solve a square system by
     * Cramer's rule, which gives one fraction of expanded polynomials. Row
     * reduction with symbolic pivots would nest fractions that do not cancel.
     * The determinant is taken to be nonzero unless it is exactly zero. */
    bool all_numeric = true;       /* the coefficients; a right side may be symbolic */
    for (int i = 0; i < m && all_numeric; i++)
        for (int j = 0; j < n; j++)
            if (!vis_number(mat[i][j])) { all_numeric = false; break; }
    if (!all_numeric) {
        if (m != n || n > SYS_SYMBOLIC_MAX) return V_FALSE;
        val_t det = sys_det(mat, n, 0, 0);
        if (sys_zero(det)) return V_FALSE;
        val_t **t = (val_t **)gc_alloc_raw_pinned((size_t)n * sizeof(val_t *));
        for (int i = 0; i < n; i++) {
            t[i] = (val_t *)gc_alloc_raw_pinned((size_t)n * sizeof(val_t));
            for (int j = 0; j < n; j++) t[i][j] = mat[i][j];
        }
        val_t out = V_NIL;
        for (int col = n - 1; col >= 0; col--) {
            for (int i = 0; i < n; i++) t[i][col] = mat[i][n];   /* b replaces column col */
            val_t num = sys_det(t, n, 0, 0);
            for (int i = 0; i < n; i++) t[i][col] = mat[i][col];
            val_t v = vis_number(det) ? sys_norm(sx_mul(num, num_div(Q(1), det)))
                                      : sx_simplify(sx_div(num, det));
            out = scm_cons(scm_cons(var_arr[col], v), out);
        }
        return out;
    }

    /* Gaussian elimination over numbers. A pivot that is a nonzero number is
     * preferred. */
    int pivot_row = 0;
    int pivcol[64];                /* the column each pivot row solves for */
    for (int col = 0; col < n && pivot_row < m; col++) {
        int best = -1;
        for (int row = pivot_row; row < m; row++)
            if (!sys_zero(mat[row][col])) { best = row; break; }
        if (best < 0) continue; /* free variable */
        pivcol[pivot_row] = col;

        if (best != pivot_row) {
            val_t *rtmp = mat[pivot_row]; mat[pivot_row] = mat[best]; mat[best] = rtmp;
        }

        val_t piv = mat[pivot_row][col];
        for (int row = 0; row < m; row++) {
            if (row == pivot_row) continue;
            if (sys_zero(mat[row][col])) continue;
            val_t factor = sys_div(mat[row][col], piv);
            for (int k = col; k <= n; k++)
                mat[row][k] = sys_sub_mul(mat[row][k], factor, mat[pivot_row][k]);
            mat[row][col] = Q(0);
        }
        pivot_row++;
    }

    /* A row with no coefficients and a right side that is not zero cannot hold.
     * A symbolic right side is not known to be zero, so it counts too. */
    for (int i = pivot_row; i < m; i++)
        if (!sys_zero(mat[i][n])) return V_FALSE;

    /* Every unknown must have a pivot, or the solution is not unique. */
    if (pivot_row != n) return V_FALSE;

    val_t result = V_NIL;
    for (int r = n - 1; r >= 0; r--) {
        val_t sol = sx_simplify(sys_div(mat[r][n], mat[r][pivcol[r]]));
        result = scm_cons(scm_cons(var_arr[pivcol[r]], sol), result);
    }
    /* Back into the order of vars. */
    val_t ordered = V_NIL;
    for (int c = n - 1; c >= 0; c--)
        for (val_t q = result; vis_pair(q); q = vcdr(q))
            if (vcar(vcar(q)) == var_arr[c]) { ordered = scm_cons(vcar(q), ordered); break; }
    return ordered;
}

/* ========================================================================== */
/* PART 10: Groebner basis (Buchberger's algorithm, lex ordering)             */
/* ========================================================================== */

/* A polynomial is an array of terms, highest first in lex order (the first
 * variable heaviest), with exact non-zero coefficients. The general simplifier
 * is not used until the result is turned back into expressions: relying on it
 * for zero tests and coefficients gave wrong bases (#785). */

#define GB_VARS   16
#define GB_DEGREE 100000    /* largest exponent */
#define GB_TERMS  100000    /* largest polynomial, or product before collecting */
#define GB_BASIS  256
#define GB_WORK   100000000 /* terms handled in one call, long coefficients counting for more */

typedef struct { val_t c; int32_t d[GB_VARS]; } GbTerm;
typedef struct { GbTerm *t; int n; } GbPoly;
typedef struct { val_t *vars; int nvars; bool inexact; int64_t work; } Gb;

static void gb_too_large(void) {
    scm_raise(V_FALSE, "groebner: the computation is too large");
}

static void gb_spend(Gb *gb, int64_t n) {
    if ((gb->work += n) > GB_WORK) gb_too_large();
}

/* Arithmetic on long coefficients is what takes the time, so charge for it. */
static void gb_spend_on(Gb *gb, val_t c) {
    int64_t w = 0;
    if (vis_bignum(c))
        w = (int64_t)mpz_size(as_big(c)->z);
    else if (vis_rational(c))
        w = (int64_t)(mpz_size(mpq_numref(as_rat(c)->q)) + mpz_size(mpq_denref(as_rat(c)->q)));
    gb_spend(gb, w > GB_WORK ? GB_WORK + 1 : w * (1 + w / 16));
}

static GbPoly gb_alloc(int n) {
    if (n > GB_TERMS) gb_too_large();
    GbPoly p = { (GbTerm *)gc_alloc_raw_pinned((size_t)(n ? n : 1) * sizeof(GbTerm)), n };
    memset(p.t, 0, (size_t)(n ? n : 1) * sizeof(GbTerm));
    return p;
}

static int gb_cmp(const int32_t *a, const int32_t *b) {
    for (int i = 0; i < GB_VARS; i++)
        if (a[i] != b[i]) return a[i] > b[i] ? 1 : -1;
    return 0;
}

static int gb_descending(const void *a, const void *b) {
    return gb_cmp(((const GbTerm *)b)->d, ((const GbTerm *)a)->d);
}

static GbPoly gb_constant(val_t c) {
    if (num_is_zero(c)) return gb_alloc(0);
    GbPoly p = gb_alloc(1);
    p.t[0].c = c;
    return p;
}

/* a + k * x^shift * b */
static GbPoly gb_add_scaled(Gb *gb, GbPoly a, val_t k, const int32_t *shift, GbPoly b) {
    gb_spend(gb, a.n + b.n);
    GbPoly r = gb_alloc(a.n + b.n);
    int i = 0, j = 0, n = 0;
    while (i < a.n || j < b.n) {
        GbTerm s = { V_VOID, {0} };
        if (j < b.n)
            for (int v = 0; v < GB_VARS; v++) {
                s.d[v] = b.t[j].d[v] + (shift ? shift[v] : 0);
                if (s.d[v] > GB_DEGREE) gb_too_large();
            }
        int c = i >= a.n ? -1 : j >= b.n ? 1 : gb_cmp(a.t[i].d, s.d);
        if (c > 0) { r.t[n++] = a.t[i++]; continue; }
        s.c = num_mul(k, b.t[j++].c);
        if (c == 0) s.c = num_add(a.t[i++].c, s.c);
        gb_spend_on(gb, s.c);
        if (!num_is_zero(s.c)) r.t[n++] = s;
    }
    r.n = n;
    return r;
}

static GbPoly gb_mul(Gb *gb, GbPoly a, GbPoly b) {
    if ((long)a.n * b.n > GB_TERMS) gb_too_large();
    gb_spend(gb, (long)a.n * b.n);
    GbPoly r = gb_alloc(a.n * b.n);
    int n = 0;
    for (int i = 0; i < a.n; i++)
        for (int j = 0; j < b.n; j++, n++) {
            r.t[n].c = num_mul(a.t[i].c, b.t[j].c);
            gb_spend_on(gb, r.t[n].c);
            for (int v = 0; v < GB_VARS; v++) {
                r.t[n].d[v] = a.t[i].d[v] + b.t[j].d[v];
                if (r.t[n].d[v] > GB_DEGREE) gb_too_large();
            }
        }
    qsort(r.t, (size_t)n, sizeof(GbTerm), gb_descending);
    int out = 0;
    for (int i = 0; i < n; ) {
        GbTerm s = r.t[i++];
        while (i < n && !gb_cmp(r.t[i].d, s.d)) s.c = num_add(s.c, r.t[i++].c);
        if (!num_is_zero(s.c)) r.t[out++] = s;
    }
    r.n = out;
    return r;
}

static void gb_not_polynomial(void) {
    scm_raise(V_FALSE, "groebner: each polynomial must have numbers for coefficients; "
                       "list every other symbol and function application as a variable");
}

static GbPoly gb_from_expr(Gb *gb, val_t e) {
    check_c_stack_depth("symbolic");
    if (vis_number(e)) {
        if (!(vis_fixnum(e) || vis_bignum(e) || vis_rational(e) || vis_flonum(e))) gb_not_polynomial();
        if (vis_flonum(e)) { gb->inexact = true; e = num_exact(e); }
        return gb_constant(e);
    }
    for (int i = 0; i < gb->nvars; i++)
        if (sx_equal(e, gb->vars[i])) {
            GbPoly p = gb_constant(Q(1));
            p.t[0].d[i] = 1;
            return p;
        }
    if (!vis_symexpr(e)) gb_not_polynomial();
    SymExpr *se = as_symexpr(e);
    val_t op = se->op;
    int n = (int)se->nargs;
    if (op == SX_ADD || op == SX_SUB || op == SX_EQ) {
        GbPoly r = n ? gb_from_expr(gb, se->args[0]) : gb_alloc(0);
        val_t sign = op == SX_ADD ? Q(1) : Q(-1);
        for (int i = 1; i < n; i++)
            r = gb_add_scaled(gb, r, sign, NULL, gb_from_expr(gb, se->args[i]));
        return r;
    }
    if (op == SX_NEG && n == 1)
        return gb_add_scaled(gb, gb_alloc(0), Q(-1), NULL, gb_from_expr(gb, se->args[0]));
    if (op == SX_MUL || op == SX_NCMUL) {
        GbPoly r = gb_constant(Q(1));
        for (int i = 0; i < n; i++) r = gb_mul(gb, r, gb_from_expr(gb, se->args[i]));
        return r;
    }
    if (op == SX_DIV && n == 2) {
        GbPoly den = gb_from_expr(gb, se->args[1]);
        static const int32_t none[GB_VARS];
        if (den.n != 1 || gb_cmp(den.t[0].d, none)) gb_not_polynomial();
        return gb_add_scaled(gb, gb_alloc(0), num_div(Q(1), den.t[0].c), NULL,
                             gb_from_expr(gb, se->args[0]));
    }
    if (op == SX_EXPT && n == 2 && vis_fixnum(se->args[1]) && vunfix(se->args[1]) >= 0) {
        intptr_t k = vunfix(se->args[1]);
        if (k > GB_DEGREE) gb_too_large();
        GbPoly base = gb_from_expr(gb, se->args[0]), r = gb_constant(Q(1));
        for (intptr_t i = 0; i < k; i++) r = gb_mul(gb, r, base);
        return r;
    }
    gb_not_polynomial();
    return gb_alloc(0);
}

static GbPoly gb_monic(Gb *gb, GbPoly p) {
    if (!p.n) return p;
    return gb_add_scaled(gb, gb_alloc(0), num_div(Q(1), p.t[0].c), NULL, p);
}

/* Does the leading monomial of g divide the monomial d? */
static bool gb_divides(GbPoly g, const int32_t *d) {
    for (int v = 0; v < GB_VARS; v++)
        if (g.t[0].d[v] > d[v]) return false;
    return true;
}

/* The remainder of f on division by the live members of G: no term of it is
 * divisible by any of their leading monomials. */
static GbPoly gb_reduce(Gb *gb, GbPoly f, const GbPoly *G, const bool *live, int ng, int skip) {
    GbPoly rest = gb_alloc(64);
    int cap = 64;
    rest.n = 0;
    while (f.n) {
        int i = 0;
        while (i < ng && (i == skip || (live && !live[i]) || !gb_divides(G[i], f.t[0].d))) i++;
        if (i < ng) {
            int32_t shift[GB_VARS];
            for (int v = 0; v < GB_VARS; v++) shift[v] = f.t[0].d[v] - G[i].t[0].d[v];
            f = gb_add_scaled(gb, f, num_neg(num_div(f.t[0].c, G[i].t[0].c)), shift, G[i]);
        } else {
            /* lower than every term already in rest */
            if (rest.n == cap) {
                if (cap >= GB_TERMS) gb_too_large();
                cap = cap * 2 > GB_TERMS ? GB_TERMS : cap * 2;
                GbPoly bigger = gb_alloc(cap);
                memcpy(bigger.t, rest.t, (size_t)rest.n * sizeof(GbTerm));
                bigger.n = rest.n;
                rest = bigger;
            }
            gb_spend(gb, 1);
            rest.t[rest.n++] = f.t[0];
            f.t++; f.n--;
        }
    }
    return rest;
}

static val_t gb_to_expr(const Gb *gb, GbPoly p) {
    val_t *terms = (val_t *)gc_alloc_raw_pinned((size_t)p.n * sizeof(val_t));
    for (int i = 0; i < p.n; i++) {
        val_t c = gb->inexact ? num_make_float(num_to_double(p.t[i].c)) : p.t[i].c;
        val_t m = V_VOID;
        for (int v = 0; v < gb->nvars; v++) {
            if (!p.t[i].d[v]) continue;
            val_t f = p.t[i].d[v] == 1 ? gb->vars[v] : sx_expt(gb->vars[v], Q(p.t[i].d[v]));
            m = vis_void(m) ? f : sx_mul(m, f);
        }
        terms[i] = vis_void(m) ? c : num_is_one(c) ? m : sx_mul(c, m);
    }
    if (p.n == 1) return sx_simplify(terms[0]);
    return sx_simplify(sx_make_expr(SX_ADD, p.n, terms));
}

val_t sx_groebner(val_t polys, val_t vars_list) {
    Gb gb = { (val_t *)gc_alloc_raw_pinned(GB_VARS * sizeof(val_t)), 0, false, 0 };
    for (val_t v = vars_list; vis_pair(v); v = vcdr(v)) {
        if (gb.nvars == GB_VARS) scm_raise(V_FALSE, "groebner: at most %d variables", GB_VARS);
        if (!vis_symvar(vcar(v))) scm_raise(V_FALSE, "groebner: not a symbolic variable");
        gb.vars[gb.nvars++] = vcar(v);
    }
    if (!gb.nvars) scm_raise(V_FALSE, "groebner: the variables must be a non-empty list");

    if (scm_list_length(polys) < 0) scm_raise(V_FALSE, "groebner: the polynomials must be a list");

    GbPoly *G = (GbPoly *)gc_alloc_raw_pinned(GB_BASIS * sizeof(GbPoly));
    int ng = 0;
    for (val_t p = polys; vis_pair(p); p = vcdr(p)) {
        GbPoly f = gb_from_expr(&gb, vcar(p));
        if (!f.n) continue;
        if (ng == GB_BASIS) gb_too_large();
        G[ng++] = gb_monic(&gb, f);
    }

    /* Buchberger: every pair's S-polynomial must reduce to zero. */
    for (int j = 1; j < ng; j++)
        for (int i = 0; i < j; i++) {
            int32_t si[GB_VARS], sj[GB_VARS];
            bool coprime = true;
            for (int v = 0; v < GB_VARS; v++) {
                int32_t a = G[i].t[0].d[v], b = G[j].t[0].d[v], lcm = a > b ? a : b;
                si[v] = lcm - a;
                sj[v] = lcm - b;
                if (a && b) coprime = false;
            }
            if (coprime) continue;
            gb_spend(&gb, ng);
            GbPoly s = gb_add_scaled(&gb, gb_alloc(0), Q(1), si, G[i]);
            s = gb_add_scaled(&gb, s, Q(-1), sj, G[j]);
            GbPoly r = gb_reduce(&gb, s, G, NULL, ng, -1);
            if (!r.n) continue;
            if (ng == GB_BASIS) gb_too_large();
            G[ng++] = gb_monic(&gb, r);
        }

    /* Minimal: drop, one at a time, an element whose leading monomial another
     * remaining one divides. Then reduced: no term divisible by another's. */
    bool live[GB_BASIS];
    for (int i = 0; i < ng; i++) live[i] = true;
    for (int i = 0; i < ng; i++)
        for (int j = 0; j < ng; j++)
            if (i != j && live[j] && gb_divides(G[j], G[i].t[0].d)) { live[i] = false; break; }

    GbTerm *order = (GbTerm *)gc_alloc_raw_pinned(GB_BASIS * sizeof(GbTerm));
    int n = 0;
    for (int i = 0; i < ng; i++) {
        if (!live[i]) continue;
        order[n] = G[i].t[0];
        order[n++].c = vfix(i);
    }
    qsort(order, (size_t)n, sizeof(GbTerm), gb_descending);
    val_t result = V_NIL;
    while (n--) {
        int i = (int)vunfix(order[n].c);
        result = scm_cons(gb_to_expr(&gb, gb_reduce(&gb, G[i], G, live, ng, i)), result);
    }
    return result;
}

void sx_poly_init(void) { /* no-op for now */ }

/* ========================================================================== */
/* Function applications as unknowns (#764)                                    */
/* ========================================================================== */

/* The algorithms above work on symbolic variables. An unknown such as (sin x)
 * was compared with variables, matched nothing, and was taken for a constant.
 * So each one is replaced by a temporary variable, and put back in the result.
 *
 * Only an application will do: (sin x) or (f x) is indivisible to the algebra,
 * whereas (+ x 1) or (expt x 2) is dissolved by expanding, so there would be
 * nothing left to find. */

static bool unknown_is_arithmetic(val_t v) {
    val_t op = as_symexpr(v)->op;
    return op == SX_ADD || op == SX_SUB || op == SX_MUL || op == SX_DIV ||
           op == SX_NEG || op == SX_EXPT || op == SX_NCMUL || op == SX_EQ;
}

static val_t replace_in(val_t e, val_t *from, val_t *to, int n) {
    check_c_stack_depth("symbolic");
    for (int i = 0; i < n; i++)
        if (sx_equal(e, from[i])) return to[i];
    if (vis_pair(e)) {
        val_t a = replace_in(vcar(e), from, to, n), d = replace_in(vcdr(e), from, to, n);
        return a == vcar(e) && d == vcdr(e) ? e : scm_cons(a, d);
    }
    if (!vis_symexpr(e)) return e;
    SymExpr *se = as_symexpr(e);
    val_t *args = (val_t *)gc_alloc_raw_pinned((size_t)se->nargs * sizeof(val_t));
    bool changed = false;
    for (uint32_t i = 0; i < se->nargs; i++) {
        args[i] = replace_in(se->args[i], from, to, n);
        changed |= args[i] != se->args[i];
    }
    return changed ? sx_simplify(sx_make_expr(se->op, (int)se->nargs, args)) : e;
}

#define UNKNOWNS_MAX 64

/* Prepares exprs (expressions, or lists of them) and unknowns (one, or a list)
 * for an algorithm over variables; u records how to get back. */
void sx_unknowns_hide(SxUnknowns *u, val_t *exprs, int nexprs, val_t *unknowns) {
    u->n = 0;
    val_t list = vis_pair(*unknowns) ? *unknowns : scm_cons(*unknowns, V_NIL);
    if (scm_list_length(list) < 0) return;   /* for the algorithm to refuse */
    for (val_t l = list; vis_pair(l); l = vcdr(l)) {
        val_t v = vcar(l);
        if (!vis_symexpr(v)) continue;   /* a variable, or for the algorithm to refuse */
        /* as the expressions will be matched against it: (sin (* 2 (+ x 1))) expands */
        val_t x = unknown_is_arithmetic(v) ? v : sx_simplify(sx_expand(v));
        if (!vis_symexpr(x) || unknown_is_arithmetic(x))
            scm_raise(V_FALSE, "the unknown must be a variable or a function application such as (sin x), "
                               "not a sum, product or power");
        if (u->n == UNKNOWNS_MAX) scm_raise(V_FALSE, "too many unknowns");
        if (!u->from) {
            u->from = (val_t *)gc_alloc_raw_pinned(UNKNOWNS_MAX * sizeof(val_t));
            u->to   = (val_t *)gc_alloc_raw_pinned(UNKNOWNS_MAX * sizeof(val_t));
            u->orig = (val_t *)gc_alloc_raw_pinned(UNKNOWNS_MAX * sizeof(val_t));
        }
        char name[32];
        snprintf(name, sizeof name, " unknown%d", u->n);   /* no source symbol begins with a space unbarred */
        u->from[u->n] = x;
        u->orig[u->n] = v;
        u->to[u->n]   = sx_make_var(sym_intern_cstr(name));
        u->n++;
    }
    if (!u->n) return;
    for (int i = 0; i < nexprs; i++) {
        val_t e = exprs[i];
        if (vis_pair(e)) {
            if (scm_list_length(e) < 0) scm_raise(V_FALSE, "not a proper list of expressions");
            val_t head = V_NIL;
            for (; vis_pair(e); e = vcdr(e))
                head = scm_cons(replace_in(sx_simplify(sx_expand(vcar(e))), u->from, u->to, u->n), head);
            val_t out = V_NIL;
            for (; vis_pair(head); head = vcdr(head)) out = scm_cons(vcar(head), out);
            exprs[i] = out;
        } else {
            exprs[i] = replace_in(sx_simplify(sx_expand(e)), u->from, u->to, u->n);
        }
    }
    /* by position, not by matching, so that no unknown can be missed */
    if (!vis_pair(*unknowns)) {
        *unknowns = u->to[0];
        return;
    }
    val_t rev = V_NIL, out = V_NIL;
    int k = 0;
    for (val_t l = list; vis_pair(l); l = vcdr(l))
        rev = scm_cons(vis_symexpr(vcar(l)) ? u->to[k++] : vcar(l), rev);
    for (; vis_pair(rev); rev = vcdr(rev)) out = scm_cons(vcar(rev), out);
    *unknowns = out;
}

val_t sx_unknowns_restore(const SxUnknowns *u, val_t result) {
    return u->n ? replace_in(result, u->to, u->orig, u->n) : result;
}

/* ========================================================================== */
/* PART 11: Risch integration — rational functions (Phase 4e)                 */
/* ========================================================================== */

/*
 * Integrate a single partial-fraction term of the form A / f^k, where f is a
 * polynomial (linear or quadratic) and A is a constant or linear numerator.
 *
 * Linear factor  f = ax + b,  k ≥ 1:
 *   k = 1:  A/(ax+b)      → (A/a) * log|ax+b|
 *   k > 1:  A/(ax+b)^k    → A / (a*(1-k)*(ax+b)^(k-1))
 *
 * Quadratic factor  f = ax² + bx + c  (irreducible, k = 1):
 *   Numerator A (constant):
 *     → 2A/√disc * atan((2ax+b)/√disc)   (disc = 4ac-b²)
 *   Numerator Mx + N (linear):
 *     Split into (M/2a)*f'/f + (N - Mb/2a)/f
 *     → (M/2a)*log|f| + ∫(N - Mb/2a)/f dx   (atan case)
 *
 * Returns V_VOID if the term can't be handled here.
 */
static val_t integrate_pf_term(val_t A, val_t f, long k, val_t var) {
    check_c_stack_depth("symbolic");
    int df; val_t *cf = expr_to_poly(f, var, &df);
    if (!cf) return V_VOID;

    if (df == 1) {
        /* Linear factor: f = c[1]*var + c[0] */
        val_t a = cf[1];
        if (qzero(a)) return V_VOID;
        if (k == 1) {
            /* (A/a) * log|f| */
            val_t coeff = num_div(A, a);
            return sx_simplify(sx_mul(coeff, sx_log(sx_abs(f))));
        } else {
            /* A / (a*(1-k)*f^(k-1)) */
            val_t exp_v = Q(k - 1);
            val_t denom = num_mul(a, Q(1 - k));
            return sx_simplify(sx_div(A, sx_mul(denom, sx_expt(f, exp_v))));
        }
    }

    if (df == 2 && k == 1) {
        /* Irreducible quadratic f = c[2]*x² + c[1]*x + c[0] */
        val_t a2 = cf[2], b2 = cf[1], c2 = cf[0];
        val_t disc = num_sub(num_mul(num_mul(Q(4), a2), c2),
                             num_mul(b2, b2));
        if (!vis_number(disc) || num_to_double(disc) <= 0.0) return V_VOID;

        /* Check numerator shape */
        int dA; val_t *cA = expr_to_poly(A, var, &dA);
        if (!cA) return V_VOID;

        if (dA <= 0) {
            /* Constant numerator: 2*A/sqrt(disc) * atan((2a*x+b)/sqrt(disc)) */
            val_t sq   = sx_sqrt(disc);
            val_t inner = sx_div(
                sx_add(sx_mul(num_mul(Q(2), a2), var), b2), sq);
            return sx_simplify(
                sx_mul(num_div(num_mul(Q(2), A), sq), sx_atan(inner)));
        }

        if (dA == 1) {
            /* Linear numerator A = M*x + N */
            val_t M = cA[1], N = cA[0];
            /* Split: (M/2a)*d(f)/dx*1/f  +  (N - M*b/2a)/f */
            val_t M_over_2a   = num_div(M, num_mul(Q(2), a2));
            val_t N_minus     = num_sub(N, num_mul(M, num_div(b2, num_mul(Q(2), a2))));
            /* ∫ (M/2a)*f'/f dx = (M/2a)*log|f| */
            val_t log_part = sx_mul(M_over_2a, sx_log(sx_abs(f)));
            /* ∫ N_minus/f dx — constant/quadratic → atan */
            val_t atan_part = integrate_pf_term(N_minus, f, 1, var);
            if (atan_part == V_VOID) return V_VOID;
            return sx_simplify(sx_add(log_part, atan_part));
        }
    }

    return V_VOID;
}

/*
 * Integrate a polynomial expression (all integer powers of var) term-by-term.
 * Returns V_VOID if expr is not a polynomial in var.
 */
static val_t integrate_poly(val_t expr, val_t var) {
    int dp; val_t *cp = expr_to_poly(expr, var, &dp);
    if (!cp) return V_VOID;
    if (dp < 0) return Q(0);
    /* ∫ Σ c[i]*x^i dx = Σ c[i]*x^(i+1)/(i+1) */
    val_t result = Q(0);
    for (int i = 0; i <= dp; i++) {
        if (qzero(cp[i])) continue;
        if (i == 0) {
            result = sx_add(result, sx_mul(cp[i], var));
        } else {
            val_t ip1 = Q(i + 1);
            result = sx_add(result,
                sx_simplify(sx_div(sx_mul(cp[i], sx_expt(var, ip1)), ip1)));
        }
    }
    return sx_simplify(result);
}

val_t sx_integrate_rational(val_t expr, val_t var) {
    val_t ex = sx_simplify(sx_expand(expr));

    /* Is it a DIV expression? */
    if (!vis_symexpr(ex) || as_symexpr(ex)->op != SX_DIV ||
        (int)as_symexpr(ex)->nargs != 2)
        return V_VOID;

    /* Both must be polynomials in var */
    int dn, dd;
    val_t *cn = expr_to_poly(as_symexpr(ex)->args[0], var, &dn);
    val_t *cd = expr_to_poly(as_symexpr(ex)->args[1], var, &dd);
    if (!cn || !cd || dd <= 0) return V_VOID;

    /* Polynomial part plus terms A/f^k */
    val_t poly_part; PfTerm *terms; int nt;
    if (!pf_decompose(as_symexpr(ex)->args[0], as_symexpr(ex)->args[1], var,
                      &poly_part, &terms, &nt))
        return V_VOID;

    val_t result = Q(0);
    if (!num_is_zero(poly_part)) {
        result = integrate_poly(poly_part, var);
        if (result == V_VOID) return V_VOID;
    }
    for (int i = 0; i < nt; i++) {
        val_t int_t = integrate_pf_term(terms[i].A, terms[i].f, terms[i].k, var);
        if (int_t == V_VOID) return V_VOID;     /* can't integrate this term */
        result = sx_add(result, int_t);
    }
    return sx_simplify(result);
}

val_t sx_integrate_log_poly(val_t f_arg, val_t var) {
    /* ∫ log(f(x)) dx = x*log(f) - ∫ x*f'(x)/f(x) dx
       The tail ∫ x*f'/f dx is a rational function (if f is a polynomial). */
    int df; val_t *cf = expr_to_poly(f_arg, var, &df);
    if (!cf || df <= 0) return V_VOID;

    val_t fp     = sx_simplify(sx_expand(sx_diff(f_arg, var)));
    val_t log_f  = sx_log(f_arg);
    val_t head   = sx_mul(var, log_f);       /* x * log(f) */
    val_t tail_integrand = sx_simplify(      /* x * f'/f */
        sx_div(sx_mul(var, fp), f_arg));

    /* tail_integrand is rational — try rational integration */
    val_t tail = sx_integrate_rational(tail_integrand, var);
    if (tail == V_VOID) return V_VOID;

    return sx_simplify(sx_sub(head, tail));
}
