/*
 * sx_solve.c — equations as values, variable isolation and elimination (#10)
 *
 * An equation is an ordinary symbolic node with the operator `=` and two
 * operands, as the comparison nodes (<, <=, >, >=) are. Plain `=` on symbolic
 * values stays structural; an equation is made with (equation lhs rhs).
 *
 *   (isolate eq x)     peel operators off the side that holds x, applying the
 *                      inverse to the other side, until x stands alone.
 *                      Returns a list of equations (= x value), one per value.
 *   (eliminate eqs x)  isolate x in the first equation where it appears once,
 *                      and substitute that value into the rest.
 *
 * Design: docs/thoughts/solve-and-variable-isolation-design.md, Tiers 1 and 3.
 *
 * What this does not do: isolate needs x to appear exactly once in the whole
 * equation. An equation where x appears more often, such as a*x + b*x = c, is
 * a job for solve (a polynomial in x) or for the caller to factor first.
 */

#include "eval.h"
#include "symbolic.h"
#include "object.h"
#include "numeric.h"
#include "symbol.h"
#include "gc.h"
#include "builtins.h"
#include <math.h>

extern void scm_raise(val_t kind, const char *fmt, ...) __attribute__((noreturn));

static const char *var_name(val_t var) {
    val_t n = sx_checked_var_name(var);
    return vis_symbol(n) ? sym_cstr(n) : "?";
}

/* ---- Equations ---- */

bool sx_is_equation(val_t e) {
    return vis_symexpr(e) && as_symexpr(e)->op == SX_EQ && as_symexpr(e)->nargs == 2;
}

val_t sx_make_equation(val_t lhs, val_t rhs) {
    val_t *args = (val_t *)gc_alloc_raw_pinned(2 * sizeof(val_t));
    args[0] = lhs;
    args[1] = rhs;
    return sx_simplify(sx_make_expr(SX_EQ, 2, args));
}

/* ---- Occurrences ---- */

/* How many times `var` appears in `e`. */
static long count_occ(val_t e, val_t var) {
    check_c_stack_depth("symbolic");
    if (vis_symvar(e))
        return as_symvar(e)->name == sx_checked_var_name(var) ? 1 : 0;
    if (vis_symexpr(e)) {
        SymExpr *se = as_symexpr(e);
        long n = 0;
        for (uint32_t i = 0; i < se->nargs; i++) n += count_occ(se->args[i], var);
        return n;
    }
    if (vis_tuple(e)) {
        Tuple *t = as_tuple(e);
        long n = 0;
        for (uint32_t i = 0; i < t->len; i++) n += count_occ(t->data[i], var);
        return n;
    }
    return 0;
}

/* ---- Exact roots and logarithms ---- */

/* r^k for a nonnegative m and k >= 1, or false if it does not fit. */
static bool ipow(long long m, long k, long long *out) {
    if (m <= 1) { *out = m; return true; }     /* 0^k, 1^k: do not loop k times */
    long long acc = 1;
    for (long i = 0; i < k; i++)
        if (__builtin_mul_overflow(acc, m, &acc)) return false;
    *out = acc;
    return true;
}

/* The k-th root of the exact integer r when that is itself an exact integer
 * (8, 3 give 2; -8, 3 give -2). An even root of a negative number has none. */
static bool exact_int_root(val_t r, long k, val_t *out) {
    if (!vis_fixnum(r) || k < 1) return false;
    long long v = vunfix(r);
    bool neg = v < 0;
    if (neg && k % 2 == 0) return false;
    long long m = neg ? -v : v;
    /* 0 and 1 are their own roots; looping k times for a huge k would hang. */
    if (m <= 1) { *out = vfix(v); return true; }
    long long guess = (long long)llround(pow((double)m, 1.0 / (double)k));
    for (long long c = guess - 1; c <= guess + 1; c++) {
        long long pw;
        if (c >= 0 && ipow(c, k, &pw) && pw == m) { *out = vfix(neg ? -c : c); return true; }
    }
    return false;
}

/* The integer k with base^k == r, for exact integers base > 1 and r >= 1. */
static bool exact_int_log(val_t base, val_t r, val_t *out) {
    if (!vis_fixnum(base) || !vis_fixnum(r)) return false;
    long long b = vunfix(base), v = vunfix(r), acc = 1;
    if (b < 2 || v < 1) return false;
    for (long k = 0; k < 64; k++) {
        if (acc == v) { *out = vfix(k); return true; }
        if (__builtin_mul_overflow(acc, b, &acc)) return false;
    }
    return false;
}

/* ---- Peeling ---- */

#define MAX_VALUES 1024      /* most values isolate returns */

/* Push onto *out every value v for which `lhs = rhs` gives var = v, where lhs
 * holds the only occurrence of var. Each operator on the path from the root of
 * lhs down to var is undone on the other side. An even integer power gives two
 * values, so one call can add more than one. */
static void peel(val_t lhs, val_t rhs, val_t var, val_t *out, long *budget) {
    check_c_stack_depth("symbolic");
    if (--*budget < 0)
        scm_raise(V_FALSE, "isolate: too many cases for %s (nested even powers)", var_name(var));

    if (vis_symvar(lhs)) {                 /* the only occurrence: lhs is var */
        if (vis_number(rhs) && !num_is_finite(rhs))
            scm_raise(V_FALSE, "isolate: %s has no finite real value here", var_name(var));
        *out = scm_cons(sx_simplify(rhs), *out);
        return;
    }
    if (!vis_symexpr(lhs))
        scm_raise(V_FALSE, "isolate: cannot isolate %s from this expression", var_name(var));

    SymExpr *se = as_symexpr(lhs);
    val_t op = se->op;
    int n = (int)se->nargs;
    val_t *a = se->args;

    /* Which operand holds var. Exactly one does, as var occurs once. */
    int at = -1;
    for (int i = 0; i < n; i++)
        if (count_occ(a[i], var) > 0) { at = i; break; }
    if (at < 0)
        scm_raise(V_FALSE, "isolate: cannot isolate %s from this expression", var_name(var));

    if (op == SX_ADD) {
        val_t others = vfix(0);
        for (int i = 0; i < n; i++) if (i != at) others = sx_add(others, a[i]);
        peel(a[at], sx_sub(rhs, others), var, out, budget);
        return;
    }
    if (op == SX_MUL) {
        val_t others = vfix(1);
        for (int i = 0; i < n; i++) if (i != at) others = sx_mul(others, a[i]);
        if (vis_number(others) && num_is_zero(others))
            scm_raise(V_FALSE, "isolate: the other factors multiply to zero, so %s cannot be recovered",
                      var_name(var));
        /* A symbolic factor is taken to be nonzero, as solve does for a
         * leading coefficient. */
        peel(a[at], sx_div(rhs, others), var, out, budget);
        return;
    }
    if (op == SX_SUB && n == 2) {
        if (at == 0) peel(a[0], sx_add(rhs, a[1]), var, out, budget);
        else         peel(a[1], sx_sub(a[0], rhs), var, out, budget);      /* a - x = r */
        return;
    }
    if (op == SX_NEG && n == 1) {
        peel(a[0], sx_neg(rhs), var, out, budget);
        return;
    }
    if (op == SX_DIV && n == 2) {
        if (at == 0) {
            peel(a[0], sx_mul(rhs, a[1]), var, out, budget);               /* x / b = r */
        } else {
            if (vis_number(rhs) && num_is_zero(rhs))               /* a / x = 0 */
                scm_raise(V_FALSE, "isolate: %s would have to be infinite", var_name(var));
            peel(a[1], sx_div(a[0], rhs), var, out, budget);               /* a / x = r */
        }
        return;
    }
    if (op == SX_EXPT && n == 2) {
        if (at == 0) {                                             /* x ^ e = r */
            val_t e = a[1];
            if (vis_number(e) && num_is_zero(e))
                scm_raise(V_FALSE, "isolate: %s^0 does not depend on %s", var_name(var), var_name(var));
            val_t root;
            if (!(vis_fixnum(e) && vunfix(e) > 0 && exact_int_root(rhs, vunfix(e), &root)))
                root = sx_expt(rhs, sx_div(vfix(1), e));
            /* A negative number to a non-integer power is now complex, not NaN
             * (#679). It used to be refused as "no finite real value"; it still
             * is, unless the right side was complex to start with. */
            if (vis_complex(root) && vis_number(rhs) && !vis_complex(rhs))
                scm_raise(V_FALSE, "isolate: %s has no finite real value here", var_name(var));
            peel(a[0], root, var, out, budget);
            /* An even integer power has the negative root too. Each nested
             * even power doubles the values, so a deep nest is capped. */
            if (vis_fixnum(e) && (vunfix(e) % 2 == 0) && !(vis_number(root) && num_is_zero(root))) {
                peel(a[0], sx_neg(root), var, out, budget);
            }
        } else {                                                   /* b ^ x = r */
            val_t b = a[0];
            if (vis_number(b) && (num_is_zero(b) || num_is_one(b)))
                scm_raise(V_FALSE, "isolate: the base %s does not determine %s",
                          num_is_zero(b) ? "0" : "1", var_name(var));
            val_t k;
            if (exact_int_log(b, rhs, &k)) peel(a[1], k, var, out, budget);
            else peel(a[1], sx_div(sx_log(rhs), sx_log(b)), var, out, budget);   /* principal log */
        }
        return;
    }
    if (op == SX_SQRT && n == 1) {                                 /* can add a root */
        if (vis_number(rhs) && num_is_negative(rhs)) return;       /* sqrt is never negative */
        peel(a[0], sx_expt(rhs, vfix(2)), var, out, budget);
        return;
    }
    if (op == SX_EXP && n == 1) { peel(a[0], sx_log(rhs), var, out, budget); return; }
    if (op == SX_LOG && n == 1) { peel(a[0], sx_exp(rhs), var, out, budget); return; }
    if ((op == SX_ASIN || op == SX_ACOS || op == SX_ATAN) && n == 1 && vis_number(rhs)) {
        /* Outside the range of the function there is no value. */
        double r = num_to_double(rhs), h = M_PI / 2;
        if (op == SX_ASIN && (r < -h || r > h)) return;
        if (op == SX_ACOS && (r < 0 || r > M_PI)) return;
        if (op == SX_ATAN && (r <= -h || r >= h)) return;
    }
    if (op == SX_ASIN && n == 1) { peel(a[0], sx_sin(rhs), var, out, budget); return; }
    if (op == SX_ACOS && n == 1) { peel(a[0], sx_cos(rhs), var, out, budget); return; }
    if (op == SX_ATAN && n == 1) { peel(a[0], sx_tan(rhs), var, out, budget); return; }

    scm_raise(V_FALSE, "isolate: no inverse for %s (it has no single inverse, or is not supported)",
              vis_symbol(op) ? sym_cstr(op) : "this operator");
}

/* Whether every operator between the root of e and var can be undone. */
static bool can_peel(val_t e, val_t var) {
    check_c_stack_depth("symbolic");
    if (vis_symvar(e)) return true;
    if (!vis_symexpr(e)) return false;
    SymExpr *se = as_symexpr(e);
    val_t op = se->op;
    bool ok = op == SX_ADD || op == SX_MUL || op == SX_SUB || op == SX_NEG || op == SX_DIV ||
              op == SX_EXPT || op == SX_SQRT || op == SX_EXP || op == SX_LOG ||
              op == SX_ASIN || op == SX_ACOS || op == SX_ATAN;
    if (!ok) return false;
    for (uint32_t i = 0; i < se->nargs; i++)
        if (count_occ(se->args[i], var) > 0) return can_peel(se->args[i], var);
    return false;
}

/* A value that a sign assumption on var rules out, when it is a number. */
static bool ruled_out(val_t var, val_t v) {
    if (!vis_number(v)) return false;
    if (sym_is_positive(var) && !num_is_positive(v)) return true;
    if (sym_is_negative(var) && !num_is_negative(v)) return true;
    return false;
}

val_t sx_isolate(val_t eq, val_t var) {
    if (!vis_symvar(var))
        scm_raise(V_FALSE, "isolate: the second argument must be a symbolic variable");
    if (!sx_is_equation(eq))
        scm_raise(V_FALSE, "isolate: the first argument must be an equation, made with (equation lhs rhs)");

    val_t lhs = as_symexpr(eq)->args[0];
    val_t rhs = as_symexpr(eq)->args[1];
    long nl = count_occ(lhs, var), nr = count_occ(rhs, var);

    if (nl + nr == 0)
        scm_raise(V_FALSE, "isolate: %s does not appear in the equation", var_name(var));
    if (nl + nr > 1)
        scm_raise(V_FALSE,
                  "isolate: %s appears %ld times. Only an equation where it appears once can be isolated; "
                  "for a polynomial in %s, use solve",
                  var_name(var), nl + nr, var_name(var));

    if (nr == 1) { val_t t = lhs; lhs = rhs; rhs = t; }   /* put var on the left */

    val_t vals = V_NIL;                                   /* built in reverse */
    long budget = 4 * MAX_VALUES;
    peel(lhs, rhs, var, &vals, &budget);

    /* Reverse into the order the values were found, keeping those that a sign
     * assumption on var allows. */
    val_t result = V_NIL;
    for (val_t p = vals; vis_pair(p); p = vcdr(p)) {
        val_t v = vcar(p);
        if (ruled_out(var, v)) continue;
        result = scm_cons(sx_make_equation(var, v), result);
    }
    return result;
}

val_t sx_eliminate(val_t eqs, val_t var) {
    if (!vis_symvar(var))
        scm_raise(V_FALSE, "eliminate: the second argument must be a symbolic variable");
    int n = scm_list_length(eqs);
    if (n < 1)
        scm_raise(V_FALSE, "eliminate: the first argument must be a non-empty list of equations");

    val_t *list = (val_t *)gc_alloc_raw_pinned((size_t)n * sizeof(val_t));
    int k = -1;
    val_t p = eqs;
    for (int i = 0; i < n; i++, p = vcdr(p)) {
        list[i] = list_next_car(p, "eliminate");
        if (!sx_is_equation(list[i]))
            scm_raise(V_FALSE, "eliminate: item %d is not an equation, made with (equation lhs rhs)", i + 1);
        if (k < 0 && count_occ(list[i], var) == 1) {
            SymExpr *q = as_symexpr(list[i]);
            if (can_peel(count_occ(q->args[0], var) ? q->args[0] : q->args[1], var)) k = i;
        }
    }
    if (k < 0)
        scm_raise(V_FALSE,
                  "eliminate: %s does not appear exactly once, under invertible operators, in any equation",
                  var_name(var));

    val_t isolated = sx_isolate(list[k], var);
    int nvals = scm_list_length(isolated);
    if (nvals == 0)
        scm_raise(V_FALSE, "eliminate: no value of %s is allowed by its assumptions", var_name(var));
    if (nvals > 1)
        scm_raise(V_FALSE,
                  "eliminate: isolating %s gives %d values; isolate it yourself and choose one to substitute",
                  var_name(var), nvals);
    if (!sx_is_equation(vcar(isolated)))
        scm_raise(V_FALSE, "eliminate: could not isolate %s", var_name(var));
    val_t value = as_symexpr(vcar(isolated))->args[1];

    val_t result = V_NIL;
    for (int i = n - 1; i >= 0; i--) {
        if (i == k) continue;
        /* Expand each side after substituting, so that like terms collect:
         * 10 - y - y becomes 10 - 2y. */
        val_t sub = sx_substitute(list[i], var, value);
        if (sx_is_equation(sub))
            sub = sx_make_equation(sx_simplify(sx_expand(as_symexpr(sub)->args[0])),
                                   sx_simplify(sx_expand(as_symexpr(sub)->args[1])));
        result = scm_cons(sub, result);
    }
    return result;
}
