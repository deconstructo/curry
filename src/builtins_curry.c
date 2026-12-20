#include "builtins.h"
#include "compiler.h"
#include "modules.h"
#include "sx_rules.h"
#include "sx_algebra.h"
#include "sx_poly.h"
#include "sx_special.h"
#include "object.h"
#include "stm.h"
#include "channel.h"
#ifdef BUILD_LLVM
#  include "llvm/curry_llvm.h"
#endif
#include "symbolic.h"
#include "quantum.h"
#include "surreal.h"
#include "env.h"
#include "symbol.h"
#include "numeric.h"
#include "port.h"
#include <limits.h>
#include "eval.h"
#include "vm.h"
#include "gc.h"
#include "workpool.h"
#include "version.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>
#include "version_info.h"
#include <pthread.h>
#include <stdatomic.h>

#define DEF(name, fn, min, max) defprim(env, name, fn, min, max)

/* ---- Symbolic / CAS primitives ---- */

static val_t prim_sx_diff(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_diff(av[0], av[1]); }
static val_t prim_sx_simplify(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_simplify(av[0]); }
static val_t prim_list_rules(int ac, val_t *av, void *ud)
    { (void)ud; return sx_rules_list(ac > 0 ? av[0] : V_FALSE); }
static val_t prim_clear_rules(int ac, val_t *av, void *ud)
    { (void)ud; sx_rules_clear(ac > 0 ? av[0] : V_FALSE); return V_VOID; }

/* ---- Phase 4f: special functions ---- */
static val_t prim_legendre(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_legendre(av[0], av[1]); }
static val_t prim_assoc_legendre(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_assoc_legendre(av[0], av[1], av[2]); }
static val_t prim_hermite(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_hermite(av[0], av[1]); }
static val_t prim_hermite_prob(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_hermite_prob(av[0], av[1]); }
static val_t prim_chebyshev_t(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_chebyshev_t(av[0], av[1]); }
static val_t prim_chebyshev_u(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_chebyshev_u(av[0], av[1]); }
static val_t prim_laguerre(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_laguerre(av[0], av[1]); }
static val_t prim_assoc_laguerre(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_assoc_laguerre(av[0], av[1], av[2]); }
static val_t prim_spherical_harmonic(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_spherical_harmonic(av[0], av[1], av[2], av[3]); }
static val_t prim_gamma(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_gamma(av[0]); }
static val_t prim_log_gamma(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_log_gamma(av[0]); }
static val_t prim_digamma(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_digamma(av[0]); }
static val_t prim_beta_fn(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_beta(av[0], av[1]); }
static val_t prim_erf(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_erf(av[0]); }
static val_t prim_erfc(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_erfc(av[0]); }
static val_t prim_bessel_j(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_bessel_j(av[0], av[1]); }
static val_t prim_bessel_y(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_bessel_y(av[0], av[1]); }
static val_t prim_bessel_i(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_bessel_i(av[0], av[1]); }
static val_t prim_bessel_k(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_bessel_k(av[0], av[1]); }
static val_t prim_elliptic_k(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_elliptic_k(av[0]); }
static val_t prim_elliptic_e(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_elliptic_e(av[0]); }
static val_t prim_elliptic_f(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_elliptic_f(av[0], av[1]); }
static val_t prim_elliptic_pi(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_elliptic_pi(av[0], av[1]); }
static val_t prim_laurent(int ac, val_t *av, void *ud) {
    (void)ud;
    int n = (ac >= 4 && vis_fixnum(av[3])) ? (int)vunfix(av[3]) : 6;
    return sx_laurent(av[0], av[1], av[2], n);
}
static val_t prim_puiseux(int ac, val_t *av, void *ud) {
    (void)ud;
    int n     = (ac >= 4 && vis_fixnum(av[3])) ? (int)vunfix(av[3]) : 6;
    int denom = (ac >= 5 && vis_fixnum(av[4])) ? (int)vunfix(av[4]) : 2;
    return sx_puiseux(av[0], av[1], av[2], n, denom);
}

/* ---- Phase 4c/4d: polynomial machinery and equation solving ---- */
/* Each of these takes the unknown last, and a (f x) there is hidden behind a
 * variable while it runs (#764). */
#define WITH_UNKNOWN(n_exprs, call) \
    (void)ac; (void)ud; \
    val_t e[2] = { av[0], (n_exprs) > 1 ? av[1] : V_VOID }, var = av[n_exprs]; \
    SxUnknowns u = { NULL, NULL, NULL, 0 }; \
    sx_unknowns_hide(&u, e, (n_exprs), &var); \
    return sx_unknowns_restore(&u, call)
static val_t prim_poly_gcd(int ac, val_t *av, void *ud)
    { WITH_UNKNOWN(2, sx_poly_gcd(e[0], e[1], var)); }
static val_t prim_poly_resultant(int ac, val_t *av, void *ud)
    { WITH_UNKNOWN(2, sx_poly_resultant(e[0], e[1], var)); }
static val_t prim_poly_squarefree(int ac, val_t *av, void *ud)
    { WITH_UNKNOWN(1, sx_poly_squarefree(e[0], var)); }
static val_t prim_poly_factor(int ac, val_t *av, void *ud)
    { WITH_UNKNOWN(1, sx_poly_factor(e[0], var)); }
static val_t prim_partial_fractions(int ac, val_t *av, void *ud)
    { WITH_UNKNOWN(2, sx_partial_fractions(e[0], e[1], var)); }
static val_t prim_solve(int ac, val_t *av, void *ud)
    { WITH_UNKNOWN(1, sx_solve(e[0], var)); }
static val_t prim_solve_system(int ac, val_t *av, void *ud)
    { WITH_UNKNOWN(1, sx_solve_system(e[0], var)); }
static val_t prim_equation(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_make_equation(av[0], av[1]); }
static val_t prim_equation_p(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return vbool(sx_is_equation(av[0])); }
static val_t prim_equation_lhs(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!sx_is_equation(av[0])) scm_raise(V_FALSE, "equation-lhs: not an equation");
    return as_symexpr(av[0])->args[0];
}
static val_t prim_equation_rhs(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!sx_is_equation(av[0])) scm_raise(V_FALSE, "equation-rhs: not an equation");
    return as_symexpr(av[0])->args[1];
}
static val_t prim_isolate(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_isolate(av[0], av[1]); }
static val_t prim_eliminate(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_eliminate(av[0], av[1]); }
static val_t prim_groebner(int ac, val_t *av, void *ud)
    { WITH_UNKNOWN(1, sx_groebner(e[0], var)); }

static val_t prim_sym_expr(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_symbol(av[0]))
        scm_raise(V_FALSE, "sym-expr: first argument must be an operator symbol");
    return sx_simplify(sx_make_expr(av[0], ac - 1, av + 1));
}
/* (%sym-expr-list op args): sym-expr with the operands as a list, for
 * define-algebra's operator procedure, so that it passes no internal name
 * as a value a local could take over (#560). */
static val_t prim_sym_expr_list(int ac, val_t *av, void *ud) {
    (void)ac;
    int n = scm_list_length(av[1]);
    if (n < 0) scm_raise(V_FALSE, "sym-expr: the operands are not a list");
    val_t *items = (val_t *)gc_alloc_obj(sizeof(val_t) * (size_t)(n + 1));
    items[0] = av[0];
    val_t p = av[1];
    for (int i = 1; i <= n; i++, p = vcdr(p)) items[i] = vcar(p);
    return prim_sym_expr(n + 1, items, ud);
}
static val_t prim_sym_expr_nargs(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!vis_symexpr(av[0])) scm_raise(V_FALSE, "sym-expr-nargs: not a sym-expr");
    return vfix((intptr_t)as_symexpr(av[0])->nargs);
}
static val_t prim_sym_expr_arg(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!vis_symexpr(av[0])) scm_raise(V_FALSE, "sym-expr-arg: not a sym-expr");
    SymExpr *se = as_symexpr(av[0]);
    intptr_t i = vunfix(av[1]);
    if (i < 0 || i >= (intptr_t)se->nargs)
        scm_raise(V_FALSE, "sym-expr-arg: index out of range");
    return se->args[i];
}
static val_t prim_sym_expr_op(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!vis_symexpr(av[0])) scm_raise(V_FALSE, "sym-expr-op: not a sym-expr");
    return as_symexpr(av[0])->op;
}
static val_t prim_assume(int ac, val_t *av, void *ud) {
    (void)ud; (void)ac;
    if (!vis_symvar(av[0])) return V_VOID;
    uint32_t flag = sx_assumption_flag(av[1]);
    if (flag) {
        as_symvar(av[0])->hdr.flags |= flag;
        /* Issue #137/#195 follow-up: sx_simplify's memoization cache
         * tracks per-variable dependencies now (not a single global
         * generation); simplification results also depend on SymVar
         * assumption flags (sqrt(x^2) -> |x| vs. x), so a change here
         * must invalidate this specific variable's slot -- see eval.c's
         * S_WITH_ASSUMPTIONS's identical fix for the same class of
         * mutation via a different entry point. */
        sx_invalidate_simplify_cache_var(as_symvar(av[0])->name);
    }
    return V_VOID;
}
static val_t prim_can_assume(int ac, val_t *av, void *ud) {
    (void)ud; (void)ac;
    if (!vis_symvar(av[0])) return V_FALSE;
    uint32_t flag = sx_assumption_flag(av[1]);
    return (flag && (as_symvar(av[0])->hdr.flags & flag)) ? V_TRUE : V_FALSE;
}
static val_t prim_drop_assumption(int ac, val_t *av, void *ud) {
    (void)ud; (void)ac;
    if (!vis_symvar(av[0])) return V_VOID;
    uint32_t flag = sx_assumption_flag(av[1]);
    if (flag) {
        as_symvar(av[0])->hdr.flags &= ~flag;
        sx_invalidate_simplify_cache_var(as_symvar(av[0])->name); /* see prim_assume's identical comment */
    }
    return V_VOID;
}
/* ---- with-assumptions support (native compiler codegen, compiler.c) ----
 * The three primitives below back compile_with_assumptions's dynamic-wind
 * desugaring: capture current flags, OR in the new ones, overwrite back to
 * the captured value on the way out. All three silently no-op on a
 * non-SymVar argument, matching the tree-walker's S_WITH_ASSUMPTIONS case
 * (eval.c) which skips non-SymVar clause targets rather than erroring. */
static val_t prim_assumption_flags(int ac, val_t *av, void *ud) {
    (void)ud; (void)ac;
    if (!vis_symvar(av[0])) return vfix(0);
    return vfix((intptr_t)as_symvar(av[0])->hdr.flags);
}
static val_t prim_assumption_set(int ac, val_t *av, void *ud) {
    (void)ud; (void)ac;
    if (!vis_symvar(av[0])) return V_VOID;
    as_symvar(av[0])->hdr.flags |= (uint32_t)vunfix(av[1]);
    sx_invalidate_simplify_cache_var(as_symvar(av[0])->name); /* see prim_assume's identical comment */
    return V_VOID;
}
static val_t prim_assumption_restore(int ac, val_t *av, void *ud) {
    (void)ud; (void)ac;
    if (!vis_symvar(av[0])) return V_VOID;
    as_symvar(av[0])->hdr.flags = (uint32_t)vunfix(av[1]);
    sx_invalidate_simplify_cache_var(as_symvar(av[0])->name); /* see prim_assume's identical comment */
    return V_VOID;
}

/* ---- parameterize and with-assumptions (#517) ----
 * Both used to compile to a dynamic-wind whose after thunk restored the old
 * values in Scheme. An after thunk is skipped when the C stack is used up
 * (ctl_pop_to, #517), and a skipped restore left a parameter or an
 * assumption set for good. The restore is a C cleanup now, which always
 * runs. Escape-only continuations mean the body is never re-entered, so
 * there is no before step to redo. */

typedef struct { int n; val_t *obj; val_t *old; val_t params; } SavedBindings;

/* A parameter object is bound for this thread only (#504): the binding goes
 * on the front of vm->param_bindings, and leaving restores that list as it
 * was, with no Scheme code and no converter call (R7RS). A procedure that is
 * not a parameter object is called with the old value, as before. */
static void restore_parameters(void *arg) {
    SavedBindings *sb = arg;
    if (vm) vm->param_bindings = sb->params;
    /* Source order, as the old after thunk did. sb->n counts the bindings
     * set so far, so a setter that raised part way restores just those. */
    for (int i = 0; i < sb->n; i++)
        if (!vis_param(sb->obj[i])) apply(sb->obj[i], scm_cons(sb->old[i], V_NIL));
}

/* (%parameterize thunk p1 v1 p2 v2 ...): the compiled form of parameterize. */
static val_t prim_parameterize(int ac, val_t *av, void *ud) {
    (void)ud;
    if (ac % 2 == 0) scm_raise(V_FALSE, "parameterize: a parameter without a value");
    int n = (ac - 1) / 2;
    SavedBindings *sb = gc_alloc(sizeof(SavedBindings));
    sb->n   = n;
    sb->obj = gc_alloc((size_t)(n ? n : 1) * sizeof(val_t));
    sb->old = gc_alloc((size_t)(n ? n : 1) * sizeof(val_t));
    val_t *newv = gc_alloc((size_t)(n ? n : 1) * sizeof(val_t));
    /* Old values and converted new values first, then set them all: a
     * converter that raises leaves nothing changed. */
    for (int i = 0; i < n; i++) {
        val_t p = av[1 + 2*i], v = av[2 + 2*i];
        sb->obj[i] = p;
        if (vis_param(p)) {
            Parameter *pp = as_param(p);
            sb->old[i] = V_FALSE;   /* restored by putting the binding list back */
            newv[i] = vis_false(pp->converter) ? v : apply(pp->converter, scm_cons(v, V_NIL));
        } else {
            sb->old[i] = apply(p, V_NIL);
            newv[i] = v;
        }
    }
    /* The cleanup goes on before anything is set: a procedure that is not a
     * parameter object may raise as it is set, and the ones set before it
     * must still be restored. */
    sb->n = 0;
    sb->params = vm ? vm->param_bindings : V_NIL;
    WindFrame *wf = wind_push_cleanup(restore_parameters, sb);
    for (int i = 0; i < n; i++) {
        if (vis_param(sb->obj[i])) {
            if (vm) vm->param_bindings =
                scm_cons(scm_cons(sb->obj[i], newv[i]), vm->param_bindings);
        } else apply(sb->obj[i], scm_cons(newv[i], V_NIL));
        sb->n = i + 1;
    }
    val_t result = apply(av[0], V_NIL);
    wind_pop_cleanup(wf);
    return result;
}

static void restore_assumptions(void *arg) {
    SavedBindings *sb = arg;
    for (int i = 0; i < sb->n; i++) {
        if (!vis_symvar(sb->obj[i])) continue;
        as_symvar(sb->obj[i])->hdr.flags = (uint32_t)vunfix(sb->old[i]);
        sx_invalidate_simplify_cache_var(as_symvar(sb->obj[i])->name);
    }
}

/* (%with-assumptions thunk var1 flags1 var2 flags2 ...): the compiled form
 * of with-assumptions. Every variable's flags are taken before any is set,
 * so a variable named twice is restored to its true original state. A
 * target that is not a SymVar is skipped, as before. */
static val_t prim_with_assumptions(int ac, val_t *av, void *ud) {
    (void)ud;
    if (ac % 2 == 0) scm_raise(V_FALSE, "with-assumptions: a variable without flags");
    int n = (ac - 1) / 2;
    /* Checked before anything changes: the flags are compiler-made fixnums,
     * but %with-assumptions is callable directly (#526 review). */
    const intptr_t all_flags = SYM_ASSUME_REAL | SYM_ASSUME_POSITIVE | SYM_ASSUME_NEGATIVE |
                               SYM_ASSUME_INTEGER | SYM_ASSUME_NONZERO | SYM_ASSUME_QUATERNION;
    for (int i = 0; i < n; i++) {
        val_t f = av[2 + 2*i];
        if (!vis_fixnum(f) || (vunfix(f) & ~all_flags) != 0)
            scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "with-assumptions: invalid assumption flags");
    }
    SavedBindings *sb = gc_alloc(sizeof(SavedBindings));
    sb->n   = n;
    sb->obj = gc_alloc((size_t)(n ? n : 1) * sizeof(val_t));
    sb->old = gc_alloc((size_t)(n ? n : 1) * sizeof(val_t));
    for (int i = 0; i < n; i++) {
        val_t v = av[1 + 2*i];
        sb->obj[i] = v;
        sb->old[i] = vis_symvar(v) ? vfix((intptr_t)as_symvar(v)->hdr.flags) : vfix(0);
    }
    for (int i = 0; i < n; i++) {
        val_t v = av[1 + 2*i];
        if (!vis_symvar(v)) continue;
        as_symvar(v)->hdr.flags |= (uint32_t)vunfix(av[2 + 2*i]);
        sx_invalidate_simplify_cache_var(as_symvar(v)->name);
    }
    WindFrame *wf = wind_push_cleanup(restore_assumptions, sb);
    val_t result = apply(av[0], V_NIL);
    wind_pop_cleanup(wf);
    return result;
}

/* ---- define-rule / define-ruleset support (native compiler codegen,
 * compiler.c: build_define_rule_call) ----
 * (pattern pvars guard-fn action-fn ruleset) — argument order matches
 * sx_rule_add's parameter order exactly. pattern/pvars are quoted source
 * data (never evaluated, matching the tree-walker's S_DEFINE_RULE /
 * S_DEFINE_RULESET); guard-fn/action-fn are real closures compiled and
 * evaluated the ordinary way, so — unlike the tree-eval path this
 * replaces — they correctly close over the enclosing lexical scope
 * instead of always GLOBAL_ENV. */
static val_t prim_define_rule_bang(int ac, val_t *av, void *ud) {
    (void)ud; (void)ac;
    sx_rule_add(av[0], av[1], av[2], av[3], av[4]);
    return V_VOID;
}

/* ---- define-algebra support (native compiler codegen, compiler.c:
 * compile_define_algebra) ----
 * (op kw1 val1 kw2 val2 ...) — op is the already-evaluated operator
 * symbol; keyword tokens are self-evaluating (#:foo), values are ordinary
 * evaluated expressions, matching eval.c's S_DEFINE_ALGEBRA parsing
 * exactly (a keyword with no trailing value is silently ignored, same as
 * the tree-walker's `while (... && vis_pair(vcdr(kws)))` loop). Only
 * registers the algebra info — the auto-bound operator procedure is built
 * and bound by the caller's generated (define ...) so it gets a real
 * lexical binding when possible; see compile_define_algebra. */
static val_t prim_define_algebra_bang(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_symbol(av[0]))
        scm_raise(V_FALSE, "%%define-algebra!: operator must be a symbol");
    bool commutative = false, associative = false;
    val_t identity = V_VOID, absorbing = V_VOID, relations_fn = V_FALSE;
    for (int i = 1; i + 1 < ac; i += 2) {
        val_t kw = av[i], val = av[i + 1];
        if (kw == S_KW_COMMUTATIVE)      commutative  = !vis_false(val);
        else if (kw == S_KW_ASSOCIATIVE) associative  = !vis_false(val);
        else if (kw == S_KW_IDENTITY)    identity     = val;
        else if (kw == S_KW_ABSORBING)   absorbing    = val;
        else if (kw == S_KW_RELATIONS)   relations_fn = val;
    }
    sx_algebra_define(av[0], commutative, associative, identity, absorbing, relations_fn);
    return V_VOID;
}
static val_t prim_sx_trigsimp(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_trigsimp(av[0]); }
static val_t prim_sx_substitute(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_substitute(av[0], av[1], av[2]); }
static val_t prim_sx_integrate(int ac, val_t *av, void *ud) {
    (void)ud;
    if (ac == 4) return sx_definite_integral(av[0], av[1], av[2], av[3]);
    return sx_integrate(av[0], av[1]);
}
static val_t prim_frac_diff(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    return sx_fracdiff(av[0], av[1], av[2]);
}
static val_t prim_frac_int(int ac, val_t *av, void *ud) {
    (void)ud;
    val_t result = sx_fracint(av[0], av[1], av[2]);
    if (ac == 5) {
        val_t Fa = sx_substitute(result, av[2], av[3]);
        val_t Fb = sx_substitute(result, av[2], av[4]);
        return sx_sub(Fb, Fa);
    }
    return result;
}
static val_t prim_conjugate(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return num_conjugate(av[0]); }
static val_t prim_wirtinger_d(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_wirtinger(av[0], av[1], false); }
static val_t prim_wirtinger_dbar(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_wirtinger(av[0], av[1], true); }
static val_t prim_sym_to_string(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    val_t p = port_open_output_string();
    sx_write_infix(av[0], p);
    return port_get_output_string(p);
}
static val_t prim_sym_to_latex(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    val_t p = port_open_output_string();
    sx_write_latex(av[0], p);
    return port_get_output_string(p);
}
/* Wraps sym->latex's output in the $...$ / $$...$$ math-delimiter
 * convention nearly every Markdown renderer that supports math at all
 * agrees on (GitHub-flavored Markdown, Jupyter, Pandoc, Obsidian) --
 * an inline expression by default, or a display/block equation with
 * an optional second argument 'display. Motivated by
 * https://fredrikj.net/blog/2022/04/things-i-would-like-to-see-in-a-computer-algebra-system/
 * point #17: "A CAS should be able to produce publication-quality
 * formulas ... without special effort by the user." */
static val_t prim_sym_to_markdown(int ac, val_t *av, void *ud) {
    (void)ud;
    bool display = false;
    if (ac == 2) {
        if (!vis_symbol(av[1]) || av[1] != sym_intern_cstr("display"))
            scm_raise(V_FALSE, "sym->markdown: second argument must be the symbol 'display");
        display = true;
    }
    val_t p = port_open_output_string();
    port_write_string(p, display ? "$$" : "$", display ? 2 : 1);
    sx_write_latex(av[0], p);
    port_write_string(p, display ? "$$" : "$", display ? 2 : 1);
    return port_get_output_string(p);
}
/* sym-var's optional assumption argument and sym-assumption?'s query
 * argument both name the same six assumptions (English + Akkadian
 * spelling each) -- one sets a flag, the other tests it. `test_mask` is
 * usually just `flag` on its own, except "real" and "nonzero" are also
 * implied by any of the more specific flags that entail them (e.g. a
 * var already assumed 'positive is also 'real), matching the original
 * hand-written OR'd test masks exactly. */
typedef struct { const char *en, *akk; uint32_t flag, test_mask; } SymAssumption;
static const SymAssumption SYM_ASSUMPTIONS[] = {
    { "real",       "ṣīrum",     SYM_ASSUME_REAL,
      SYM_ASSUME_REAL | SYM_ASSUME_POSITIVE | SYM_ASSUME_NEGATIVE | SYM_ASSUME_INTEGER },
    { "positive",   "damqum",    SYM_ASSUME_POSITIVE,   SYM_ASSUME_POSITIVE },
    { "negative",   "lemnûm",    SYM_ASSUME_NEGATIVE,   SYM_ASSUME_NEGATIVE },
    { "integer",    "nikkassum", SYM_ASSUME_INTEGER,    SYM_ASSUME_INTEGER },
    { "nonzero",    "la-ṣifrum", SYM_ASSUME_NONZERO,
      SYM_ASSUME_NONZERO | SYM_ASSUME_POSITIVE | SYM_ASSUME_NEGATIVE },
    { "quaternion", "rebûm",     SYM_ASSUME_QUATERNION, SYM_ASSUME_QUATERNION },
};
static const size_t SYM_ASSUMPTIONS_N = sizeof(SYM_ASSUMPTIONS) / sizeof(SYM_ASSUMPTIONS[0]);

static const SymAssumption *lookup_sym_assumption(const char *s) {
    for (size_t i = 0; i < SYM_ASSUMPTIONS_N; i++)
        if (strcmp(s, SYM_ASSUMPTIONS[i].en) == 0 || strcmp(s, SYM_ASSUMPTIONS[i].akk) == 0)
            return &SYM_ASSUMPTIONS[i];
    return NULL;
}

static val_t prim_sym_var(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_symbol(av[0])) scm_raise(V_FALSE, "sym-var: first argument must be a symbol");
    if (ac == 1) return sx_make_var(av[0]);
    /* Optional second arg: assumption symbol */
    if (!vis_symbol(av[1])) scm_raise(V_FALSE, "sym-var: second argument must be an assumption symbol");
    const SymAssumption *a = lookup_sym_assumption(sym_cstr(av[1]));
    if (!a) scm_raise(V_FALSE, "sym-var: unknown assumption (expected real/ṣīrum, positive/damqum, negative/lemnûm, integer/nikkassum, nonzero/la-ṣifrum, quaternion/rebûm)");
    return sx_make_var_flags(av[0], a->flag);
}
static val_t prim_sym_assumption_p(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!vis_symvar(av[0])) return V_FALSE;
    if (!vis_symbol(av[1])) scm_raise(V_FALSE, "sym-assumption?: second argument must be a symbol");
    const SymAssumption *a = lookup_sym_assumption(sym_cstr(av[1]));
    if (!a) return V_FALSE; /* unrecognized name -> #f, same as the original's fallthrough */
    return vbool((sym_var_flags(av[0]) & a->test_mask) != 0);
}
static val_t prim_sx_sign(int ac, val_t *av, void *ud)
    { (void)ac; (void)ud; return sx_sign(av[0]); }
static val_t prim_unspecified_p(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return vbool(vis_void(av[0])); }
static val_t prim_sym_var_p(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return vbool(vis_symvar(av[0])); }
static val_t prim_sym_expr_p(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return vbool(vis_symexpr(av[0])); }
static val_t prim_symbolic_p(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return vbool(vis_symbolic(av[0])); }
static val_t prim_sym_var_name(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_symvar(av[0])) scm_raise(V_FALSE, "sym-var-name: not a symbolic variable");
    return sx_var_name(av[0]);
}
static val_t prim_expand(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_expand(av[0]); }
static val_t prim_sx_limit(int ac, val_t *av, void *ud) {
    (void)ud;
    int dir = 0;
    if (ac == 4) {
        /* 4th arg: 'left → -1, 'right → +1, else 0 */
        val_t d = av[3];
        if (vis_symbol(d)) {
            const char *s = sym_cstr(d);
            if (strcmp(s, "left")  == 0) dir = -1;
            else if (strcmp(s, "right") == 0) dir =  1;
        }
    }
    return sx_limit(av[0], av[1], av[2], dir);
}
static val_t prim_sx_series(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!vis_fixnum(av[3]) || vunfix(av[3]) < 0)
        scm_raise(V_FALSE, "series: fourth argument must be a non-negative integer");
    return sx_series(av[0], av[1], av[2], (int)vunfix(av[3]));
}

/* ---- Vector calculus (symbolic, Cartesian) ---- */

/* grad(f, vars) — gradient of scalar f; vars is a list of sym-vars.
 * Returns a list (∂f/∂x₁  ∂f/∂x₂  ...) in the same order as vars. */
static val_t prim_grad(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    val_t f = av[0], vars = av[1];
    val_t result = V_NIL, *tail_ptr = &result;
    while (vis_pair(vars)) {
        val_t v = vcar(vars);
        if (!vis_symvar(v)) scm_raise(V_FALSE, "grad: vars must be a list of symbolic variables");
        Pair *cell = CURRY_NEW(Pair);
        cell->hdr.type = T_PAIR; cell->hdr.flags = 0;
        cell->car = sx_simplify(sx_diff(f, v));
        cell->cdr = V_NIL;
        *tail_ptr = vptr(cell); tail_ptr = &cell->cdr;
        vars = vcdr(vars);
    }
    return result;
}

/* divergence(F, vars) — ∑ ∂Fᵢ/∂xᵢ; F and vars are same-length lists. */
static val_t prim_divergence(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    val_t F = av[0], vars = av[1];
    val_t acc = vfix(0);
    while (vis_pair(F) && vis_pair(vars)) {
        val_t fi = vcar(F), vi = vcar(vars);
        if (!vis_symvar(vi)) scm_raise(V_FALSE, "divergence: vars must be a list of symbolic variables");
        acc = sx_add(acc, sx_diff(fi, vi));
        F = vcdr(F); vars = vcdr(vars);
    }
    return sx_simplify(acc);
}

/* curl(F, vars) — curl of a 3-D vector field; both lists must have exactly 3 elements.
 * Returns (∂Fz/∂y − ∂Fy/∂z,  ∂Fx/∂z − ∂Fz/∂x,  ∂Fy/∂x − ∂Fx/∂y). */
static val_t prim_curl(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    val_t F = av[0], vars = av[1];
    if (!vis_pair(F) || !vis_pair(vcdr(F)) || !vis_pair(vcddr(F)))
        scm_raise(V_FALSE, "curl: vector field must have exactly 3 components");
    if (!vis_pair(vars) || !vis_pair(vcdr(vars)) || !vis_pair(vcddr(vars)))
        scm_raise(V_FALSE, "curl: vars must be a list of exactly 3 variables");
    val_t Fx = vcar(F),       Fy = vcadr(F),       Fz = vcaddr(F);
    val_t x  = vcar(vars),    y  = vcadr(vars),     z  = vcaddr(vars);
    if (!vis_symvar(x) || !vis_symvar(y) || !vis_symvar(z))
        scm_raise(V_FALSE, "curl: vars must be symbolic variables");
    val_t cx = sx_simplify(sx_sub(sx_diff(Fz, y), sx_diff(Fy, z)));
    val_t cy = sx_simplify(sx_sub(sx_diff(Fx, z), sx_diff(Fz, x)));
    val_t cz = sx_simplify(sx_sub(sx_diff(Fy, x), sx_diff(Fx, y)));
    return scm_cons(cx, scm_cons(cy, scm_cons(cz, V_NIL)));
}

/* laplacian(f, vars) — ∑ ∂²f/∂xᵢ² (scalar). */
static val_t prim_laplacian(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    val_t f = av[0], vars = av[1];
    val_t acc = vfix(0);
    while (vis_pair(vars)) {
        val_t v = vcar(vars);
        if (!vis_symvar(v)) scm_raise(V_FALSE, "laplacian: vars must be a list of symbolic variables");
        acc = sx_add(acc, sx_diff(sx_diff(f, v), v));
        vars = vcdr(vars);
    }
    return sx_simplify(acc);
}

/* vec-laplacian(F, vars) — component-wise Laplacian of a vector field. */
static val_t prim_vec_laplacian(int ac, val_t *av, void *ud) {
    (void)ud;
    val_t F = av[0], vars = av[1];
    val_t result = V_NIL, *tail_ptr = &result;
    while (vis_pair(F)) {
        val_t fi = vcar(F);
        val_t fivars[2] = {fi, vars};
        val_t lfi = prim_laplacian(2, fivars, NULL);
        Pair *cell = CURRY_NEW(Pair);
        cell->hdr.type = T_PAIR; cell->hdr.flags = 0;
        cell->car = lfi; cell->cdr = V_NIL;
        *tail_ptr = vptr(cell); tail_ptr = &cell->cdr;
        F = vcdr(F);
    }
    (void)ac;
    return result;
}

/* dot-product(A, B) — symbolic dot product of two same-length tuples or lists. */
static val_t prim_dot_product(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    val_t A = av[0], B = av[1];
    val_t acc = vfix(0);
    if (vis_tuple(A) && vis_tuple(B)) {
        Tuple *ta = as_tuple(A), *tb = as_tuple(B);
        if (ta->len != tb->len)
            scm_raise(V_FALSE, "dot-product: tuple length mismatch (%u vs %u)", ta->len, tb->len);
        for (uint32_t i = 0; i < ta->len; i++)
            acc = sx_add(acc, sx_mul(ta->data[i], tb->data[i]));
    } else {
        while (vis_pair(A) && vis_pair(B)) {
            acc = sx_add(acc, sx_mul(vcar(A), vcar(B)));
            A = vcdr(A); B = vcdr(B);
        }
    }
    return sx_simplify(acc);
}

/* cross-product(A, B) — 3-D symbolic cross product. */
static val_t prim_cross_product(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    val_t A = av[0], B = av[1];
    if (!vis_pair(A) || !vis_pair(vcdr(A)) || !vis_pair(vcddr(A)) ||
        !vis_pair(B) || !vis_pair(vcdr(B)) || !vis_pair(vcddr(B)))
        scm_raise(V_FALSE, "cross-product: both arguments must be lists of exactly 3 elements");
    val_t ax = vcar(A),  ay = vcadr(A),  az = vcaddr(A);
    val_t bx = vcar(B),  by = vcadr(B),  bz = vcaddr(B);
    val_t cx = sx_simplify(sx_sub(sx_mul(ay, bz), sx_mul(az, by)));
    val_t cy = sx_simplify(sx_sub(sx_mul(az, bx), sx_mul(ax, bz)));
    val_t cz = sx_simplify(sx_sub(sx_mul(ax, by), sx_mul(ay, bx)));
    return scm_cons(cx, scm_cons(cy, scm_cons(cz, V_NIL)));
}

static val_t prim_degree(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_degree(av[0], av[1]); }
static val_t prim_collect(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_collect(av[0], av[1]); }
static val_t prim_leading_coeff(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return sx_leading_coeff(av[0], av[1]); }

/* ---- Quantum primitives ---- */
static val_t prim_superpose(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return quantum_from_pairs(av[0]); }
static val_t prim_quantum_uniform(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return quantum_uniform(av[0]); }
static val_t prim_observe(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_quantum(av[0])) scm_raise(V_FALSE, "observe: not a quantum value");
    return quantum_observe(av[0]);
}
static val_t prim_quantum_p(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return vbool(vis_quantum(av[0])); }
static val_t prim_quantum_states(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_quantum(av[0])) scm_raise(V_FALSE, "quantum-states: not a quantum value");
    return quantum_to_list(av[0]);
}
static val_t prim_quantum_n(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_quantum(av[0])) scm_raise(V_FALSE, "quantum-n: not a quantum value");
    return vfix(quantum_n(av[0]));
}

/* ---- Surreal primitives ---- */

static val_t prim_surreal_p(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud; return vis_surreal(av[0]) ? V_TRUE : V_FALSE; }

static val_t prim_surreal_infinite_p(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud;
      if (!vis_surreal(av[0])) return V_FALSE;
      return sur_infinite_p(av[0]) ? V_TRUE : V_FALSE; }

static val_t prim_surreal_finite_p(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud;
      if (!vis_surreal(av[0])) return V_TRUE; /* all normal numbers are finite */
      return sur_finite_p(av[0]) ? V_TRUE : V_FALSE; }

static val_t prim_surreal_infinitesimal_p(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud;
      if (!vis_surreal(av[0])) return V_FALSE;
      return sur_infinitesimal_p(av[0]) ? V_TRUE : V_FALSE; }

static val_t prim_surreal_real_part(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud;
      if (!vis_surreal(av[0])) return av[0];
      return sur_real_part(av[0]); }

static val_t prim_surreal_omega_part(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud;
      if (!vis_surreal(av[0])) return vfix(0);
      return sur_omega_part(av[0]); }

static val_t prim_surreal_epsilon_part(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud;
      if (!vis_surreal(av[0])) return vfix(0);
      return sur_epsilon_part(av[0]); }

static val_t prim_surreal_birthday(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud;
      if (!vis_surreal(av[0])) return num_abs(av[0]);
      return sur_birthday(av[0]); }

static val_t prim_surreal_to_val(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud;
      if (!vis_surreal(av[0])) return av[0];
      return sur_to_val(av[0]); }

static val_t prim_surreal_nterms(int ac, val_t *av, void *ud)
    { (void)ac;(void)ud;
      if (!vis_surreal(av[0])) return vfix(1);
      return vfix(sur_nterms(av[0])); }

/* Build a surreal from a list of (exponent . coefficient) pairs */
static val_t prim_make_surreal(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    val_t lst = av[0];
    int n = 0;
    val_t p = lst;
    while (vis_pair(p)) { n++; p = vcdr(p); }
    if (n == 0) return SUR_ZERO;

    val_t *exps   = (val_t *)gc_alloc_raw_pinned((size_t)n * sizeof(val_t));
    val_t *coeffs = (val_t *)gc_alloc_raw_pinned((size_t)n * sizeof(val_t));
    p = lst;
    for (int i = 0; i < n; i++) {
        val_t pair = vcar(p);
        if (!vis_pair(pair))
            scm_raise(V_FALSE, "make-surreal: each element must be (exponent . coefficient)");
        exps[i]   = vcar(pair);
        coeffs[i] = vcdr(pair);
        if (!vis_number(exps[i]) || !vis_number(coeffs[i]))
            scm_raise(V_FALSE, "make-surreal: exponents and coefficients must be numbers");
        p = vcdr(p);
    }
    return sur_make(n, exps, coeffs);
}

/* Return list of (exponent . coefficient) pairs */
static val_t prim_surreal_terms(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    if (!vis_surreal(av[0])) {
        /* wrap a plain number as a single-term list */
        val_t pair = scm_cons(vfix(0), av[0]);
        return scm_cons(pair, V_NIL);
    }
    Surreal *s = as_surreal(av[0]);
    val_t result = V_NIL;
    for (int i = s->nterms - 1; i >= 0; i--) {
        val_t pair = scm_cons(s->data[2*i], s->data[2*i+1]);
        result = scm_cons(pair, result);
    }
    return result;
}

/* ---- Numerical quadrature (adaptive Gauss-Kronrod G7K15) ---- */

/*
 * G7K15: 15-point Gauss-Kronrod rule on [-1,1].
 * The 7 Gauss-Legendre nodes are a subset (even indices 0,2,4,6,8,10,12).
 * Error estimate = |K15 - G7|.
 */
static const double GK_NODES[15] = {
    -0.9914553711208126, -0.9491079123427585, -0.8648644233597691,
    -0.7415311855993945, -0.5860872354676911, -0.4058451513773972,
    -0.2077849550078985,  0.0000000000000000,  0.2077849550078985,
     0.4058451513773972,  0.5860872354676911,  0.7415311855993945,
     0.8648644233597691,  0.9491079123427585,  0.9914553711208126
};
static const double GK_WK[15] = {   /* Kronrod weights */
    0.02293532201052922, 0.06309209262997856, 0.10479001032225018,
    0.14065325971552592, 0.16900472663926790, 0.19035057806478541,
    0.20443294007529889, 0.20948214108472783, 0.20443294007529889,
    0.19035057806478541, 0.16900472663926790, 0.14065325971552592,
    0.10479001032225018, 0.06309209262997856, 0.02293532201052922
};
static const double GK_WG[7] = {    /* Gauss weights (nodes 1,3,5,7,9,11,13) */
    0.12948496616886423, 0.27970539148927664, 0.38183005050511894,
    0.41795918367346939, 0.38183005050511894, 0.27970539148927664,
    0.12948496616886423
};

/* Call a Scheme unary function with a C double; return double (NaN on error). */
static double quad_call(val_t f, double x) {
    val_t xv  = num_make_float(x);
    val_t res = apply(f, scm_cons(xv, V_NIL));
    return vis_number(res) ? num_to_double(res) : NAN;
}

/* How an infinite bound is mapped to a finite interval (#691). The integrand is integrated
 * over t in [lo, hi] as g(t) = f(x(t)) |dx/dt|:
 *   QUAD_FINITE   x = t
 *   QUAD_UP       x = c + t/(1-t),    t in [0, 1)    [c, +inf)
 *   QUAD_DOWN     x = c - t/(1-t),    t in [0, 1)    (-inf, c]
 *   QUAD_LINE     x = t/(1-t^2),      t in (-1, 1)   (-inf, +inf)
 * The nodes of the rule never reach an end of the interval, but t can round to 1 for a
 * tiny subinterval; there x is not finite and the integrand counts as 0. */
enum { QUAD_FINITE, QUAD_UP, QUAD_DOWN, QUAD_LINE };
typedef struct { val_t f; int mode; double c; } QuadCtx;

static double quad_eval(const QuadCtx *q, double t) {
    double x, w;
    switch (q->mode) {
    case QUAD_UP:   { double u = 1.0 - t; if (!(u > 0.0)) return 0.0; x = q->c + t / u; w = 1.0 / (u * u); break; }
    case QUAD_DOWN: { double u = 1.0 - t; if (!(u > 0.0)) return 0.0; x = q->c - t / u; w = 1.0 / (u * u); break; }
    case QUAD_LINE: { double d = 1.0 - t * t; if (!(d > 0.0)) return 0.0; x = t / d; w = (1.0 + t * t) / (d * d); break; }
    default:        return quad_call(q->f, t);
    }
    if (!isfinite(x)) return 0.0;
    double v = quad_call(q->f, x);
    return v == 0.0 ? 0.0 : v * w;   /* a vanishing integrand times a huge weight is 0, not NaN */
}

/* Apply G7K15 on [a,b]; store K15 result and error estimate. */
static double gk15(const QuadCtx *q, double a, double b, double *err_out) {
    double mid = (a + b) / 2.0, hw = (b - a) / 2.0;
    double fv[15];
    for (int i = 0; i < 15; i++) fv[i] = quad_eval(q, mid + hw * GK_NODES[i]);
    double K = 0.0, G = 0.0;
    for (int i = 0; i < 15; i++) K += GK_WK[i] * fv[i];
    for (int i = 0; i < 7;  i++) G += GK_WG[i] * fv[1 + 2*i];
    K *= hw; G *= hw;
    *err_out = fabs(K - G);
    return K;
}

/* Stack entry for adaptive subdivision */
typedef struct { double a, b, val, err; } QInterval;

#define QUAD_STACK_MAX 2048

/* Adaptive G7K15 on [a, b] (in the mapped coordinate) with at most `budget` evaluations.
 * The error estimate of the pieces that were given up on is added to *unconverged. */
static double quad_run(const QuadCtx *q, double a, double b, double tol, int budget,
                       double *unconverged, int *evals_out) {
    QInterval *stk = (QInterval *)gc_alloc_raw_pinned(QUAD_STACK_MAX * sizeof(QInterval));
    int top = 0;
    double err0;
    double v0 = gk15(q, a, b, &err0);
    stk[top++] = (QInterval){a, b, v0, err0};

    double total = 0.0;
    *unconverged = 0.0;
    int evals = 15;

    while (top > 0) {
        QInterval cur = stk[--top];
        if (cur.err <= tol * fabs(cur.b - cur.a) / fabs(b - a)) { total += cur.val; continue; }
        if (top >= QUAD_STACK_MAX - 2 || evals >= budget) {
            total += cur.val;
            *unconverged += cur.err;
            continue;
        }
        double m = (cur.a + cur.b) / 2.0;
        double e1, e2;
        double v1 = gk15(q, cur.a, m, &e1);
        double v2 = gk15(q, m, cur.b, &e2);
        evals += 30;
        stk[top++] = (QInterval){cur.a, m, v1, e1};
        stk[top++] = (QInterval){m, cur.b, v2, e2};
    }
    *evals_out = evals;
    return total;
}

static val_t prim_quad(int ac, val_t *av, void *ud) {
    (void)ud;
    QuadCtx q = { av[0], QUAD_FINITE, 0.0 };
    double a  = num_to_double(av[1]);
    double b  = num_to_double(av[2]);
    double tol = (ac > 3) ? num_to_double(av[3]) : 1e-8;
    double sign = 1.0;

    if (!(tol > 0.0) || !isfinite(tol))
        scm_raise(V_FALSE, "quad: the tolerance must be a positive finite number");
    if (isnan(a) || isnan(b)) return num_make_float(NAN);
    if (a == b) return num_make_float(0.0);
    if (a > b) { double t = a; a = b; b = t; sign = -1.0; }   /* reversed limits */

    if (isinf(a) && isinf(b)) { q.mode = QUAD_LINE; a = -1.0; b = 1.0; }
    else if (isinf(b))        { q.mode = QUAD_UP;   q.c = a; a = 0.0; b = 1.0; }
    else if (isinf(a))        { q.mode = QUAD_DOWN; q.c = b; a = 0.0; b = 1.0; }

    double unconverged;
    int evals;
    double total = quad_run(&q, a, b, tol, 150000, &unconverged, &evals);

    /* Pieces given up on with an error estimate far above the tolerance: the integral does not
     * exist (1/t to infinity, 1/t across 0), or the rule cannot reach the tolerance in the
     * evaluation budget (sin(t)/t to infinity, a very rough integrand). Either way the number
     * would be wrong by more than the tolerance and look like an answer (#691); a looser
     * tolerance argument accepts it. A NaN integrand stays a NaN. */
    double floor_tol = fmax(tol, 1e-12);
    if (!isnan(total) && !isnan(unconverged) && unconverged > 1000.0 * floor_tol * fmax(1.0, fabs(total)))
        scm_raise(V_FALSE, "quad: no convergence to the tolerance in %d evaluations (error estimate %g, value so far %g); "
                  "the integral may diverge, or a larger tolerance argument is needed", evals, unconverged, sign * total);
    return num_make_float(sign * total);
}

/*
 * quad-frac-diff: Grünwald-Letnikov numerical D^α f(x).
 * D^α f(x) ≈ h^{-α} Σ_{k=0}^{N} w_k · f(x - k·h)
 * where h = x/N and w_k = w_{k-1}·(1 - (α+1)/k), w_0 = 1.
 * Accurate for smooth f on [0,x]; N defaults to 200.
 */
static val_t prim_quad_frac_diff(int ac, val_t *av, void *ud) {
    (void)ud;
    val_t f      = av[0];
    double alpha = num_to_double(av[1]);
    double x     = num_to_double(av[2]);
    int    N     = (ac > 3) ? (int)num_to_long(av[3]) : 500;
    if (N < 2) N = 2;
    if (N > 10000) N = 10000;

    double h   = x / N;
    double sum = 0.0;
    double w   = 1.0;
    for (int k = 0; k <= N; k++) {
        sum += w * quad_call(f, x - k * h);
        w *= (1.0 - (alpha + 1.0) / (k + 1));
    }
    return num_make_float(pow(h, -alpha) * sum);
}

/*
 * quad-frac-int: Riemann-Liouville fractional integral I^α f(x).
 * I^α f(x) = (1/Γ(α)) ∫₀ˣ (x-t)^{α-1} f(t) dt
 *
 * Substitution to remove the endpoint singularity: let t = x·(1 - u^{1/α}),
 * which transforms the integral to a smooth form:
 *   I^α f(x) = x^α/Γ(α+1) · ∫₀¹ f(x·(1 - u^{1/α})) du
 * The integrand is smooth for any α > 0 and smooth f, allowing standard G7K15.
 * (Derivation: kernel (x-t)^{α-1} = x^{α-1}·u^{(α-1)/α}, Jacobian x/α·u^{1/α-1},
 *  product = x^α/α · u⁰ = x^α/α; then x^α/(α·Γ(α)) = x^α/Γ(α+1).)
 */
static val_t prim_quad_frac_int(int ac, val_t *av, void *ud) {
    (void)ud;
    val_t f      = av[0];
    double alpha = num_to_double(av[1]);
    double x     = num_to_double(av[2]);
    int    nsub  = (ac > 3) ? (int)num_to_long(av[3]) : 32;

    if (x <= 0.0)  return num_make_float(0.0);
    if (alpha <= 0.0)
        scm_raise(V_FALSE, "quad-frac-int: alpha must be positive");

    double inv_alpha = 1.0 / alpha;
    double result = 0.0;
    for (int i = 0; i < nsub; i++) {
        double u0 = (double)i / nsub, u1 = (double)(i+1) / nsub;
        double hw = (u1 - u0) / 2.0, mid = (u0 + u1) / 2.0;
        double sub = 0.0;
        for (int j = 0; j < 15; j++) {
            double u  = mid + hw * GK_NODES[j];
            double t  = x * (1.0 - pow(u, inv_alpha));
            sub += GK_WK[j] * quad_call(f, t);
        }
        result += hw * sub;
    }
    return num_make_float(pow(x, alpha) * result / tgamma(alpha + 1.0));
}

/* Auto-differentiation: f'(x) via f(x + ε) */
/* Each nested (auto-diff ...) has its own infinitesimal, so the derivatives do not mix: ω^-1 at
 * the outer level, ω^-1000 inside one call, ω^-1000000 inside two (#728). The level is the number
 * of calls running on this thread (sur_ad_depth); a cleanup on the wind stack gives it back on a
 * normal return, an error and a continuation escape alike, and is transparent to raise-continuable. */
static void ad_depth_restore(void *arg) { sur_ad_depth = (int)(intptr_t)arg; }

/* The derivative carried by a value f(x + e) at the level of `scale`, see prim_auto_diff. */
static val_t ad_derivative(val_t fval, long scale, val_t x, val_t f) {
    if (vis_complex(fval)) {       /* make-rectangular drops nothing: each part has its own derivative */
        val_t r = ad_derivative(as_cpx(fval)->real, scale, x, f);
        val_t i = ad_derivative(as_cpx(fval)->imag, scale, x, f);
        return num_make_complex(r, i);
    }
    if (vis_symbolic(fval)) {
        /* the function met a symbolic value (a constant like y): differentiate it as an expression
         * of a fresh variable, then put x back */
        if (scale > 1)
            scm_raise(V_FALSE, "auto-diff: a symbolic value inside another auto-diff is not supported");
        val_t v = sx_make_var(sym_intern_cstr("%auto-diff-var"));
        val_t expr = apply(f, scm_cons(v, V_NIL));
        if (!vis_symbolic(expr)) return vfix(0);
        return sx_substitute(sx_diff(expr, v), v, x);
    }
    if (!vis_surreal(fval)) return vfix(0);
    /* f(x + e) = f(x) + f'(x) e + ... as a Hahn series in w = 1/e. A term of exponent above 0
     * is an infinite value (1/t at 0: 1/e = w), so there is no derivative. A term between
     * -1 and 0 is an infinitesimal larger than e (sqrt(t) at 0: e^(1/2)): the slope is infinite,
     * with the sign of its coefficient (#692). */
    Surreal *sv = as_surreal(fval);
    for (int i = 0; i < sv->nterms; i++) {
        val_t e = sv->data[2*i], c = sv->data[2*i+1];
        if (num_is_zero(c)) continue;
        if (num_cmp(e, vfix(0)) > 0)
            scm_raise(V_FALSE, "auto-diff: the function is not finite at this point");
        if (num_cmp(e, vfix(-1)) > 0 && num_cmp(e, vfix(0)) < 0) {
            if (vis_complex(c)) scm_raise(V_FALSE, "auto-diff: the slope is infinite and not real at this point");
            if (num_is_nan(c)) return num_make_float(NAN);
            return num_make_float(num_cmp(c, vfix(0)) < 0 ? -INFINITY : INFINITY);
        }
    }
    /* The terms with exactly one factor of this level's infinitesimal: exponent -scale - k for an
     * integer k >= 0 (the factors of the outer levels), shifted up by scale. At the outer level
     * (scale 1) that is the coefficient of w^-1. Terms with fractional or smaller exponents are
     * higher order in e. */
    val_t *exps = (val_t *)gc_alloc_raw_pinned((size_t)(sv->nterms ? sv->nterms : 1) * sizeof(val_t));
    val_t *cs   = (val_t *)gc_alloc_raw_pinned((size_t)(sv->nterms ? sv->nterms : 1) * sizeof(val_t));
    int n = 0;
    for (int i = 0; i < sv->nterms; i++) {
        val_t e = sv->data[2*i], c = sv->data[2*i+1];
        val_t shifted = num_add(e, vfix((intptr_t)scale));
        if (!vis_fixnum(shifted) || vunfix(shifted) > 0) continue;
        if (scale == 1 ? vunfix(shifted) != 0 : vunfix(shifted) <= -scale) continue;   /* e^2 and higher of this level */
        exps[n] = shifted; cs[n] = c; n++;
    }
    if (n == 0) return vfix(0);
    if (n == 1 && num_is_zero(exps[0])) return cs[0];
    return sur_make(n, exps, cs);
}

static val_t prim_auto_diff(int ac, val_t *av, void *ud) {
    (void)ac;(void)ud;
    val_t f = av[0];
    val_t x = av[1];
    if (sur_ad_depth >= 4)
        scm_raise(V_FALSE, "auto-diff: more than four calls inside one another are not supported");
    int level = sur_ad_depth;
    long scale = 1;
    for (int i = 0; i < level; i++) scale *= SUR_NESTED_BASE;
    val_t eps = scale == 1 ? SUR_EPSILON : sur_make_term(vfix((intptr_t)-scale), vfix(1));
    val_t x_eps = sur_add(sur_from_val(x), eps);
    sur_ad_depth = level + 1;
    WindFrame *wf = wind_push_cleanup(ad_depth_restore, (void *)(intptr_t)level);
    val_t fval = apply(f, scm_cons(x_eps, V_NIL));
    ad_depth_restore((void *)(intptr_t)level);   /* the derivative below runs at this level, not inside f */
    wind_pop_cleanup(wf);
    return ad_derivative(fval, scale, x, f);
}

/* ---- Symbolic function objects ---- */

/* (sym-fn 'name) or (sym-fn 'name x y t ...) */
static val_t prim_sym_fn(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_symbol(av[0]))
        scm_raise(V_FALSE, "sym-fn: first argument must be a symbol");
    val_t name = av[0];
    /* Remaining args are sym-vars forming the params list */
    for (int i = 1; i < ac; i++) {
        if (!vis_symvar(av[i]))
            scm_raise(V_FALSE, "sym-fn: parameters must be symbolic variables");
    }
    /* Build params list in order */
    val_t params = V_NIL;
    val_t *tail  = &params;
    for (int i = 1; i < ac; i++) {
        Pair *cell = CURRY_NEW(Pair);
        cell->hdr.type = T_PAIR; cell->hdr.flags = 0;
        cell->car = av[i]; cell->cdr = V_NIL;
        *tail = vptr(cell); tail = &cell->cdr;
    }
    return sx_make_fn(name, params);
}

static val_t prim_sym_fn_p(int ac, val_t *av, void *ud)
    { (void)ac; (void)ud; return vbool(vis_symfn(av[0])); }

static val_t prim_sym_fn_name(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!vis_symfn(av[0])) scm_raise(V_FALSE, "sym-fn-name: not a symbolic function");
    return sx_fn_name(av[0]);
}

/* (fn-apply f arg0 arg1 ...) — explicit application */
static val_t prim_fn_apply(int ac, val_t *av, void *ud) {
    (void)ud;
    if (!vis_symfn(av[0])) scm_raise(V_FALSE, "fn-apply: first argument must be a sym-fn");
    return sx_make_apply(av[0], ac - 1, av + 1);
}

/* ---- Up / Down tuples (contravariant / covariant) ---- */

static val_t prim_up(int argc, val_t *argv, void *ud) {
    (void)ud;
    return num_make_tuple(T_UP, (uint32_t)argc, argv);
}
static val_t prim_down(int argc, val_t *argv, void *ud) {
    (void)ud;
    return num_make_tuple(T_DOWN, (uint32_t)argc, argv);
}
static val_t prim_up_p(int argc, val_t *argv, void *ud)
    { (void)argc; (void)ud; return vis_up(argv[0]) ? V_TRUE : V_FALSE; }
static val_t prim_down_p(int argc, val_t *argv, void *ud)
    { (void)argc; (void)ud; return vis_down(argv[0]) ? V_TRUE : V_FALSE; }
static val_t prim_tuple_p(int argc, val_t *argv, void *ud)
    { (void)argc; (void)ud; return vis_tuple(argv[0]) ? V_TRUE : V_FALSE; }

static val_t prim_ref(int argc, val_t *argv, void *ud) {
    (void)argc; (void)ud;
    if (!vis_tuple(argv[0])) scm_raise(V_FALSE, "ref: not a tuple");
    if (!vis_fixnum(argv[1])) scm_raise(V_FALSE, "ref: index must be an exact integer");
    Tuple *t = as_tuple(argv[0]);
    intptr_t i = vunfix(argv[1]);
    if (i < 0 || (uintptr_t)i >= t->len)
        scm_raise(V_FALSE, "ref: index %ld out of range (tuple length %u)", (long)i, t->len);
    return t->data[(uint32_t)i];
}
static val_t prim_dimension(int argc, val_t *argv, void *ud) {
    (void)argc; (void)ud;
    if (!vis_tuple(argv[0])) scm_raise(V_FALSE, "dimension: not a tuple");
    return vfix((intptr_t)as_tuple(argv[0])->len);
}
static val_t prim_tuple_to_list(int argc, val_t *argv, void *ud) {
    (void)argc; (void)ud;
    if (!vis_tuple(argv[0])) scm_raise(V_FALSE, "tuple->list: not a tuple");
    Tuple *t = as_tuple(argv[0]);
    val_t lst = V_NIL;
    for (uint32_t i = t->len; i-- > 0;)
        lst = scm_cons(t->data[i], lst);
    return lst;
}
static val_t prim_list_to_up(int argc, val_t *argv, void *ud) {
    (void)argc; (void)ud;
    val_t lst = argv[0]; uint32_t n = 0;
    for (val_t p = lst; vis_pair(p); p = vcdr(p)) n++;
    val_t buf[256]; if (n > 256) n = 256;
    uint32_t k = 0;
    for (val_t p = lst; vis_pair(p) && k < n; p = vcdr(p)) buf[k++] = vcar(p);
    return num_make_tuple(T_UP, k, buf);
}
static val_t prim_list_to_down(int argc, val_t *argv, void *ud) {
    (void)argc; (void)ud;
    val_t lst = argv[0]; uint32_t n = 0;
    for (val_t p = lst; vis_pair(p); p = vcdr(p)) n++;
    val_t buf[256]; if (n > 256) n = 256;
    uint32_t k = 0;
    for (val_t p = lst; vis_pair(p) && k < n; p = vcdr(p)) buf[k++] = vcar(p);
    return num_make_tuple(T_DOWN, k, buf);
}

/* ---- partial operator (partial derivative by argument index) ----
 *
 * (partial i) → an operator P such that (P f) is a function g where
 * (g a0 a1 ... an-1) = ∂f/∂aᵢ evaluated at (a0, ..., an-1).
 *
 * Works by minting a fresh sym-var for argument i, applying f with that
 * substituted, differentiating symbolically, then substituting the actual
 * argument back.  Concrete numeric results are returned for concrete args.
 *
 * Typical SICM usage:  ((partial 2) L) — returns ∂L/∂qdot as a function.
 */

typedef struct { val_t f; intptr_t idx; } PartialFn;

static val_t partial_fn_call(int argc, val_t *argv, void *ud) {
    PartialFn *cap = (PartialFn *)ud;
    intptr_t i = cap->idx;

    /* SICM-style: single tuple argument — differentiate w.r.t. component i.
     *
     * Each slot may itself be a tuple (multi-DOF case).  For tuple-valued
     * slots we create a nested tuple of fresh sym-vars so the Lagrangian can
     * call dot-product / ref on them normally.  For slot i we differentiate
     * w.r.t. every inner sym-var and return a tuple of those partials;
     * for scalar slot i we differentiate w.r.t. the single sym-var.
     */
    if (argc == 1 && vis_tuple(argv[0])) {
        Tuple *tup = as_tuple(argv[0]);
        uint32_t n = tup->len;
        if (i < 0 || (uintptr_t)i >= n)
            scm_raise(V_FALSE,
                "partial: index %ld out of range for tuple of dimension %u", (long)i, n);
        static int partial_tup_ctr = 0;
        int ctr = partial_tup_ctr++;

        /* Build a replacement tuple where each slot becomes sym-vars.
         * slot_syms[k] is either a single sym-var or a sym-tuple. */
        val_t *slot_syms = (val_t *)gc_alloc_raw_pinned(n * sizeof(val_t));
        /* diff_vars[j] are the sym-vars we differentiate w.r.t. (slot i's vars) */
        uint32_t m_i = vis_tuple(tup->data[(uint32_t)i])
                       ? as_tuple(tup->data[(uint32_t)i])->len : 1;
        val_t *diff_vars = (val_t *)gc_alloc_raw_pinned(m_i * sizeof(val_t));

        for (uint32_t k = 0; k < n; k++) {
            if (vis_tuple(tup->data[k])) {
                Tuple *inner = as_tuple(tup->data[k]);
                val_t *isyms = (val_t *)gc_alloc_raw_pinned(inner->len * sizeof(val_t));
                for (uint32_t j = 0; j < inner->len; j++) {
                    char buf[64];
                    snprintf(buf, sizeof(buf), "_∂p%u_%u_%d", k, j, ctr);
                    isyms[j] = sx_make_var(sym_intern_cstr(buf));
                }
                slot_syms[k] = num_make_tuple((int)inner->hdr.type, inner->len, isyms);
                if ((intptr_t)k == i)
                    for (uint32_t j = 0; j < inner->len; j++) diff_vars[j] = isyms[j];
            } else {
                char buf[32];
                snprintf(buf, sizeof(buf), "_∂p%u_%d", k, ctr);
                val_t sv = sx_make_var(sym_intern_cstr(buf));
                slot_syms[k] = sv;
                if ((intptr_t)k == i) diff_vars[0] = sv;
            }
        }

        val_t sym_tup = num_make_tuple((int)tup->hdr.type, n, slot_syms);
        val_t expr    = apply_arr(cap->f, 1, &sym_tup);

        /* Substitute all slot sym-vars back with their actual values */
#define SUBST_ALL_SLOTS(dval) \
    do { \
        for (uint32_t k = 0; k < n; k++) { \
            if (vis_tuple(slot_syms[k])) { \
                Tuple *ss = as_tuple(slot_syms[k]); \
                Tuple *ts = as_tuple(tup->data[k]); \
                for (uint32_t j2 = 0; j2 < ss->len; j2++) \
                    (dval) = sx_substitute((dval), ss->data[j2], ts->data[j2]); \
            } else { \
                (dval) = sx_substitute((dval), slot_syms[k], tup->data[k]); \
            } \
        } \
    } while (0)

        if (vis_tuple(tup->data[(uint32_t)i])) {
            /* Multi-DOF: return a tuple of partial derivatives */
            val_t *diffs = (val_t *)gc_alloc_raw_pinned(m_i * sizeof(val_t));
            for (uint32_t j = 0; j < m_i; j++) {
                val_t dj = sx_diff(expr, diff_vars[j]);
                SUBST_ALL_SLOTS(dj);
                diffs[j] = sx_simplify(dj);
            }
            /* Gradient of scalar w.r.t. up-tuple is a down-tuple */
            int ret_type = vis_up(tup->data[(uint32_t)i]) ? T_DOWN : T_UP;
            return num_make_tuple(ret_type, m_i, diffs);
        } else {
            /* Scalar slot: original behaviour */
            val_t deriv = sx_diff(expr, diff_vars[0]);
            SUBST_ALL_SLOTS(deriv);
            return sx_simplify(deriv);
        }
#undef SUBST_ALL_SLOTS
    }

    if (i < 0 || (intptr_t)argc <= i)
        scm_raise(V_FALSE,
            "partial: index %ld out of range for %d-argument call", (long)i, argc);

    static int partial_counter = 0;
    char buf[32];
    snprintf(buf, sizeof(buf), "_∂%d", partial_counter++);
    val_t var = sx_make_var(sym_intern_cstr(buf));

    /* Build arg list with argv[i] replaced by fresh sym-var */
    val_t *args2 = (val_t *)gc_alloc_raw_pinned((size_t)argc * sizeof(val_t));
    for (int j = 0; j < argc; j++) args2[j] = argv[j];
    val_t orig  = args2[(uint32_t)i];
    args2[(uint32_t)i] = var;

    /* Apply f, differentiate, substitute original back */
    val_t expr   = apply_arr(cap->f, argc, args2);
    val_t dexpr  = sx_diff(expr, var);
    return sx_substitute(dexpr, var, orig);
}

static val_t make_partial_fn(val_t f, intptr_t idx) {
    PartialFn *cap   = (PartialFn *)gc_alloc_raw_pinned(sizeof(PartialFn));
    cap->f           = f;
    cap->idx         = idx;
    Primitive *p     = CURRY_NEW_PINNED(Primitive);
    p->hdr.type      = T_PRIMITIVE; p->hdr.flags = 0;
    p->name          = "partial-derivative";
    p->min_args      = 0; p->max_args = -1;
    p->fn            = partial_fn_call;
    p->ud            = cap;
    return vptr(p);
}

typedef struct { intptr_t idx; } PartialOp;

static val_t partial_op_call(int argc, val_t *argv, void *ud) {
    (void)argc;
    PartialOp *op = (PartialOp *)ud;
    return make_partial_fn(argv[0], op->idx);
}

static val_t prim_partial(int argc, val_t *argv, void *ud) {
    (void)ud;
    if (!vis_fixnum(argv[0]))
        scm_raise(V_FALSE, "partial: argument must be an exact integer index");
    intptr_t i = vunfix(argv[0]);

    /* 1-arg form: (partial i) → operator that takes f */
    if (argc == 1) {
        PartialOp *op    = (PartialOp *)gc_alloc_raw_pinned_atomic(sizeof(PartialOp));
        op->idx          = i;
        Primitive *p     = CURRY_NEW_PINNED(Primitive);
        p->hdr.type      = T_PRIMITIVE; p->hdr.flags = 0;
        p->name          = "partial-op";
        p->min_args      = 1; p->max_args = 1;
        p->fn            = partial_op_call;
        p->ud            = op;
        return vptr(p);
    }

    /* 2-arg form: (partial i f) → the operator applied to f immediately */
    return make_partial_fn(argv[1], i);
}

/* ---- D operator (functional derivative) ----
 *
 * (D f) → a function g such that (g x) = f'(x).
 *
 * Works by applying f to a fresh symbolic variable, differentiating
 * the resulting expression, and returning a closure that substitutes
 * a concrete argument for that variable.  All of Curry's numeric tower
 * participates: (D sin) → cos, (D (lambda (x) (* x x))) → 2x, etc.
 * Higher-order: (D (D f)) differentiates again through the closure.
 */

typedef struct { val_t expr; val_t var; } DCapture;

static val_t d_call(int argc, val_t *argv, void *ud) {
    (void)argc;
    DCapture *cap = (DCapture *)ud;
    return sx_substitute(cap->expr, cap->var, argv[0]);
}

static val_t make_d_closure(val_t expr, val_t var) {
    DCapture *cap = (DCapture *)gc_alloc_raw_pinned(sizeof(DCapture));
    cap->expr = expr;
    cap->var  = var;
    Primitive *p  = CURRY_NEW_PINNED(Primitive);
    p->hdr.type   = T_PRIMITIVE; p->hdr.flags = 0;
    p->name       = "D-result";
    p->min_args   = 1; p->max_args = 1;
    p->fn         = d_call;
    p->ud         = cap;
    return vptr(p);
}

static val_t prim_D(int argc, val_t *argv, void *ud) {
    (void)argc; (void)ud;
    val_t f = argv[0];

    /* Mint a fresh sym-var _D0, _D1, ... as the formal argument */
    static int d_counter = 0;
    char buf[32];
    snprintf(buf, sizeof(buf), "_D%d", d_counter++);
    val_t var = sx_make_var(sym_intern_cstr(buf));

    /* Apply f to the sym-var — the numeric tower lifts to symbolic */
    val_t expr = apply_arr(f, 1, &var);

    /* Differentiate and wrap in a substituting closure */
    return make_d_closure(sx_diff(expr, var), var);
}

/* ---- Integral transforms ---- */
static val_t prim_laplace(int ac, val_t *av, void *ud)
    { (void)ac; (void)ud; return sx_laplace(av[0], av[1], av[2]); }
static val_t prim_ilaplace(int ac, val_t *av, void *ud)
    { (void)ac; (void)ud; return sx_ilaplace(av[0], av[1], av[2]); }
static val_t prim_fourier(int ac, val_t *av, void *ud)
    { (void)ac; (void)ud; return sx_fourier(av[0], av[1], av[2]); }
static val_t prim_ifourier(int ac, val_t *av, void *ud)
    { (void)ac; (void)ud; return sx_ifourier(av[0], av[1], av[2]); }

/* ---- Definitions made by compiled code at run time ---- */

/* (%define-syntax! name transformer env): what a compiled top-level define-syntax
 * runs when its bytecode executes (the compile-time definition came first). */
static val_t prim_define_syntax_bang(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!vis_symbol(av[0])) scm_raise(V_FALSE, "define-syntax: name must be a symbol");
    Syntax *syn = CURRY_NEW(Syntax);
    syn->hdr.type = T_SYNTAX; syn->hdr.flags = 0;
    syn->transformer = av[1];
    /* V_VOID is what the compiler passes for "the global environment" (a chunk
     * with no target environment). Anything else that is not an environment is
     * an error: falling back to GLOBAL_ENV let code that was meant to be
     * restricted define syntax globally (#787). */
    if (av[2] != V_VOID && !vis_env(av[2]))
        scm_raise(V_FALSE, "define-syntax: not an environment");
    env_define(vis_env(av[2]) ? av[2] : GLOBAL_ENV, av[0], vptr(syn));
    return V_VOID;
}

/* (%define-syntax-in! name transformer env): what a compiled define-syntax in a
 * library or another non-global frame runs (#526). Unlike %define-syntax!,
 * which a code that imported nothing cannot reach, it is on the core fallback
 * list, so it trusts nothing about env: it must be an environment, and not
 * GLOBAL_ENV or the core frame. */
static val_t prim_define_syntax_in(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!vis_symbol(av[0])) scm_raise(V_FALSE, "define-syntax: name must be a symbol");
    if (!vis_env(av[2]) || modules_env_is_shared_root(av[2]))
        scm_raise(V_FALSE, "define-syntax: not a library environment");
    Syntax *syn = CURRY_NEW(Syntax);
    syn->hdr.type = T_SYNTAX; syn->hdr.flags = 0;
    syn->transformer = av[1];
    env_define(av[2], av[0], vptr(syn));
    return V_VOID;
}

/* (%define-global! name value): define in the global environment. */
static val_t prim_define_global_bang(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!vis_symbol(av[0])) scm_raise(V_FALSE, "define: name must be a symbol");
    env_define(GLOBAL_ENV, av[0], av[1]);
    return V_VOID;
}

/* ---- Parallel map, reduce, for-each/par — backed by work-stealing pool ---- */

static int map_par_threshold = 8;
/* Whether `map` uses the pool by itself, and from how many elements: 0 is never,
 * which is the default. (set-map-parallel-threshold! n) turns it on at n,
 * (set-map-parallel-threshold! #f) off again. reduce and for-each/par keep using
 * map_par_threshold, and map/par uses the pool whatever this is. */
static int map_auto_threshold = 0;

/* Shared wait pattern: submit, wait, check errors.
 * Issue #200 Phase A: the submitting thread's wait here is unbounded from
 * the GC's perspective (worker completion time isn't known in advance) --
 * park so a future GC safepoint doesn't wait on this thread meanwhile. */
#define POOL_WAIT(n_done_var, nchunks_var, done_mutex_var, done_cond_var) \
    do { \
        pthread_mutex_lock(&(done_mutex_var)); \
        if (atomic_load(&(n_done_var)) < (nchunks_var)) { \
            gc_thread_park(); \
            while (atomic_load(&(n_done_var)) < (nchunks_var)) \
                pthread_cond_wait(&(done_cond_var), &(done_mutex_var)); \
            gc_thread_unpark(); \
        } \
        pthread_mutex_unlock(&(done_mutex_var)); \
        pthread_mutex_destroy(&(done_mutex_var)); \
        pthread_cond_destroy(&(done_cond_var)); \
    } while (0)

/* Sequential map over any number of lists: map/par falls back on it */
static val_t prim_map_seq(int ac, val_t *av, void *ud) {
    (void)ud;
    val_t proc = av[0];
    int nlists = ac - 1;
    val_t *lists = av + 1;
    val_t result = V_NIL;
    scm_check_list_args("map", nlists, lists);
    for (;;) {
        if (scm_list_args_done("map", nlists, lists)) return scm_reverse(result);
        val_t args = V_NIL;
        for (int i = nlists - 1; i >= 0; i--)
            args = scm_cons(vcar(lists[i]), args);
        result = scm_cons(apply(proc, args), result);
        for (int i = 0; i < nlists; i++)
            lists[i] = vcdr(lists[i]);
    }
}

/* True when the calling thread is inside a with-exception-handler. A pool
 * worker cannot see that thread's handlers, so raise-continuable inside the
 * function could not return the handler's value to the raise point; map,
 * reduce and for-each/par run sequentially in that case (#429).
 *
 * A guard also puts a frame with a handler procedure on the chain, but its
 * handler never returns a value to the raise point, so it must not turn the
 * parallel paths off: a guard around a parallel map is common. The compiled
 * guard's handler is (lambda (var . %guard-unwound) ...), a closure with one
 * required argument and a rest list; the tree-walker's is a primitive. A user
 * handler of that same shape is taken for a guard, which only means it is not
 * made sequential. */
static bool under_exception_handler(void) {
    for (ExnHandler *h = ctl_top_handler(); h; h = ctl_handler_below(h)) {
        val_t p = h->handler_proc;
        if (p == V_FALSE) continue;
        if (vis_prim(p)) continue;
        if (vis_type(p, T_BCCLOSURE) && as_bcclosure(p)->chunk->arity == -2) continue;
        return true;
    }
    return false;
}

/* The thread-pool path of map for one proper list of n elements: the function
 * is applied to chunks of the list on the worker threads, the results are put
 * back in order. `who` names the caller in the error message. */
static val_t map_pool(const char *who, val_t proc, val_t lst, int n) {
    val_t *elems   = gc_alloc_raw_pinned(n * sizeof(val_t));
    val_t *results = gc_alloc_raw_pinned(n * sizeof(val_t));
    { val_t p = lst; for (int i = 0; i < n; i++, p = vcdr(p)) elems[i] = vcar(p); }

    atomic_int n_done; atomic_init(&n_done, 0);
    pthread_mutex_t mu; pthread_mutex_init(&mu, NULL);
    pthread_cond_t  cv; pthread_cond_init(&cv,  NULL);
    int nchunks;
    WorkItem **items = pool_submit(WORK_MAP, proc, elems, results, n,
                                   &nchunks, &n_done, &mu, &cv);
    POOL_WAIT(n_done, nchunks, mu, cv);

    for (int c = 0; c < nchunks; c++)
        if (items[c]->error) scm_raise(V_FALSE, "%s: error in parallel worker", who);

    val_t result = V_NIL;
    for (int i = n - 1; i >= 0; i--)
        result = scm_cons(results[i], result);
    return result;
}

/* Names for the helpers below, which Scheme (src/core.scm) calls with a code. */
static const char *const core_who[] = { "map", "for-each", "map/par" };

static const char *core_who_arg(val_t code) {
    if (!vis_fixnum(code) || vunfix(code) < 0 || vunfix(code) >= (intptr_t)(sizeof core_who / sizeof *core_who))
        scm_raise(V_FALSE, "internal: bad procedure code");
    return core_who[vunfix(code)];
}

/* (%map-pool f lst): the part of `map` that is not Scheme. Checks that lst is
 * a proper list (the same errors as before), then maps it on the thread pool
 * if the program asked for that (map_auto_threshold: off by default) and it
 * applies (enough elements, not on a worker, not under a
 * with-exception-handler) and returns the result; otherwise returns #f and
 * the caller maps it in Scheme. A result is a list, so #f is never one. */
static val_t prim_map_pool(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    scm_check_list_args("map", 1, av + 1);
    int n = scm_list_length(av[1]);
    if (map_auto_threshold == 0 || n < map_auto_threshold || pool_is_worker || under_exception_handler()) return V_FALSE;
    return map_pool("map", av[0], av[1], n);
}

/* (map/par f lst): like map on one list, but it is always the pool when the
 * pool can be used (2 elements or more), whatever the threshold is. With
 * several lists, or where the pool cannot be used (on a worker, under a
 * with-exception-handler), it is map/seq. f must not depend on the order of
 * the calls, and must be safe to call from several threads at once. */
static val_t prim_map_par(int ac, val_t *av, void *ud) {
    if (ac != 2) return prim_map_seq(ac, av, ud);
    scm_check_list_args("map/par", 1, av + 1);
    int n = scm_list_length(av[1]);
    if (n < 2 || pool_is_worker || under_exception_handler()) return prim_map_seq(ac, av, ud);
    return map_pool("map/par", av[0], av[1], n);
}

/* (%check-lists code list ...): the checks a map or for-each over several
 * lists makes before it applies anything. */
static val_t prim_check_lists(int ac, val_t *av, void *ud) {
    (void)ud;
    scm_check_list_args(core_who_arg(av[0]), ac - 1, av + 1);
    return V_VOID;
}

/* (%lists-done? code lists): `lists` is a list of the lists a map or for-each
 * over four or more lists is walking. True when one has run out; it is an
 * error if one ended with something other than the empty list (as
 * scm_list_args_done reports it). */
static val_t prim_lists_done(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    const char *who = core_who_arg(av[0]);
    bool done = false;
    for (val_t p = av[1]; vis_pair(p); p = vcdr(p)) {
        val_t l = vcar(p);
        if (vis_pair(l)) continue;
        if (!vis_nil(l)) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: not a proper list", who);
        done = true;
    }
    return done ? V_TRUE : V_FALSE;
}

/* (%cars lists), (%cdrs lists): the cars, or the cdrs, of a list of pairs. Only
 * called after %lists-done? has said every list is a pair. */
static val_t lists_part(val_t lists, bool car) {
    val_t acc = V_NIL;
    for (val_t p = lists; vis_pair(p); p = vcdr(p)) {
        val_t l = vcar(p);
        if (!vis_pair(l)) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "not a proper list");
        acc = scm_cons(car ? vcar(l) : vcdr(l), acc);
    }
    return scm_reverse(acc);
}
static val_t prim_cars(int ac, val_t *av, void *ud) { (void)ac; (void)ud; return lists_part(av[0], true); }
static val_t prim_cdrs(int ac, val_t *av, void *ud) { (void)ac; (void)ud; return lists_part(av[0], false); }

/* (%list-end code list): called when a loop over a list has stopped: the list
 * must have ended with the empty list. (map f '(1 2 . 3)) is an error at the
 * point where the list ends. */
static val_t prim_list_end(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!vis_pair(av[1]) && !vis_nil(av[1]))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "%s: not a proper list", core_who_arg(av[0]));
    return V_VOID;
}

/* (reduce f ridentity lst)
 * f must be associative — the programmer's contract, not enforced.
 * ridentity is returned for the empty list only; not used as a per-chunk
 * seed (that would apply it nchunks times, not once). */

static val_t prim_reduce_seq(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    val_t fn = av[0], ridentity = av[1], lst = av[2];
    scm_check_list_arg("reduce", lst);
    if (!vis_pair(lst)) return ridentity;
    val_t acc = vcar(lst);
    for (lst = vcdr(lst); vis_pair(lst); lst = vcdr(lst))
        acc = apply(fn, scm_cons(acc, scm_cons(vcar(lst), V_NIL)));
    return acc;
}

static val_t prim_reduce(int ac, val_t *av, void *ud) {
    val_t fn = av[0], ridentity = av[1], lst = av[2];
    scm_check_list_arg("reduce", lst);
    if (!vis_pair(lst)) return ridentity;
    int n = scm_list_length(lst);
    if (n < map_par_threshold || pool_is_worker || under_exception_handler()) return prim_reduce_seq(ac, av, ud);

    val_t *elems = gc_alloc_raw_pinned(n * sizeof(val_t));
    { val_t p = lst; for (int i = 0; i < n; i++, p = vcdr(p)) elems[i] = vcar(p); }

    atomic_int n_done; atomic_init(&n_done, 0);
    pthread_mutex_t mu; pthread_mutex_init(&mu, NULL);
    pthread_cond_t  cv; pthread_cond_init(&cv,  NULL);
    int nchunks;
    WorkItem **items = pool_submit(WORK_REDUCE, fn, elems, NULL, n,
                                   &nchunks, &n_done, &mu, &cv);
    POOL_WAIT(n_done, nchunks, mu, cv);

    for (int c = 0; c < nchunks; c++)
        if (items[c]->error) scm_raise(V_FALSE, "reduce: error in parallel worker");

    val_t acc = items[0]->result;
    for (int c = 1; c < nchunks; c++)
        acc = apply(fn, scm_cons(acc, scm_cons(items[c]->result, V_NIL)));
    return acc;
}

static val_t prim_get_map_threshold(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud; return vfix(map_par_threshold);
}

static val_t prim_set_map_threshold(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (vis_false(av[0])) { map_auto_threshold = 0; return V_VOID; }
    if (!vis_fixnum(av[0]) || vunfix(av[0]) < 1 || vunfix(av[0]) > INT_MAX)
        scm_raise(V_FALSE, "set-map-parallel-threshold!: expected positive integer or #f");
    map_par_threshold = (int)vunfix(av[0]);
    map_auto_threshold = map_par_threshold;
    return V_VOID;
}

static val_t prim_for_each_par(int ac, val_t *av, void *ud) {
    (void)ud;
    val_t proc = av[0];
    if (ac != 2) {
        int nlists = ac - 1; val_t *lists = av + 1;
        scm_check_list_args("for-each/par", nlists, lists);
        for (;;) {
            if (scm_list_args_done("for-each/par", nlists, lists)) return V_VOID;
            val_t args = V_NIL;
            for (int i = nlists - 1; i >= 0; i--)
                args = scm_cons(vcar(lists[i]), args);
            apply(proc, args);
            for (int i = 0; i < nlists; i++) lists[i] = vcdr(lists[i]);
        }
    }
    val_t lst = av[1];
    scm_check_list_arg("for-each/par", lst);
    int n = scm_list_length(lst);
    if (n < map_par_threshold || pool_is_worker || under_exception_handler()) {
        for (val_t p = lst; vis_pair(p); p = vcdr(p))
            apply(proc, scm_cons(vcar(p), V_NIL));
        return V_VOID;
    }
    val_t *elems = gc_alloc_raw_pinned(n * sizeof(val_t));
    { val_t p = lst; for (int i = 0; i < n; i++, p = vcdr(p)) elems[i] = vcar(p); }

    atomic_int n_done; atomic_init(&n_done, 0);
    pthread_mutex_t mu; pthread_mutex_init(&mu, NULL);
    pthread_cond_t  cv; pthread_cond_init(&cv,  NULL);
    int nchunks;
    WorkItem **items = pool_submit(WORK_FOREACH, proc, elems, NULL, n,
                                   &nchunks, &n_done, &mu, &cv);
    POOL_WAIT(n_done, nchunks, mu, cv);

    for (int c = 0; c < nchunks; c++)
        if (items[c]->error) scm_raise(V_FALSE, "for-each/par: error in parallel worker");
    return V_VOID;
}

/* ---- SRFI-27 random number primitives ---- */

/* xoshiro256+ PRNG state — global, seeded lazily. Curry has real OS-thread
   actors that can all call random-real/random-integer concurrently, so
   every access to rng_s/rng_seeded below goes through rng_mutex — found
   as a genuine data race (no prior synchronization at all) while adding
   deterministic seeding for (curry gillespie)'s test suite, whose whole
   multi-cell design is "each cell is an actor drawing its own random
   waiting times" -- exactly the scenario that would have hit this hardest. */
static uint64_t rng_s[4] = { 0x123456789abcdef0ULL, 0xdeadbeefcafeULL,
                              0x0123456789ULL,        0xfedcba9876543210ULL };
static bool rng_seeded = false;
static pthread_mutex_t rng_mutex = PTHREAD_MUTEX_INITIALIZER;

static uint64_t rng_rotl(const uint64_t x, int k) {
    return (x << k) | (x >> (64 - k));
}

/* Caller must hold rng_mutex. */
static uint64_t rng_next_locked(void) {
    const uint64_t result = rng_s[0] + rng_s[3];
    const uint64_t t = rng_s[1] << 17;
    rng_s[2] ^= rng_s[0]; rng_s[3] ^= rng_s[1];
    rng_s[1] ^= rng_s[2]; rng_s[0] ^= rng_s[3];
    rng_s[2] ^= t;
    rng_s[3] = rng_rotl(rng_s[3], 45);
    return result;
}

/* Caller must hold rng_mutex. */
static void rng_seed_from_os_locked(void) {
    FILE *f = fopen("/dev/urandom", "rb");
    if (f) {
        (void)fread(rng_s, sizeof(rng_s), 1, f);
        fclose(f);
    } else {
        uint64_t t = (uint64_t)time(NULL);
        rng_s[0] ^= t; rng_s[1] ^= t * 6364136223846793005ULL;
        rng_s[2] ^= ~t; rng_s[3] ^= t ^ (t >> 33);
    }
    rng_seeded = true;
}

/* splitmix64 -- used only to expand a small integer seed into four
   well-mixed 64-bit words for xoshiro256+'s state, same construction
   xoshiro's own reference implementation recommends for seeding from a
   single small value. Caller must hold rng_mutex. */
static uint64_t rng_splitmix64_locked(uint64_t *state) {
    uint64_t z = (*state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

/* Caller must hold rng_mutex. */
static void rng_seed_deterministic_locked(uint64_t i, uint64_t j) {
    uint64_t sm_state = i ^ (j * 0x9E3779B97F4A7C15ULL);
    for (int k = 0; k < 4; k++) rng_s[k] = rng_splitmix64_locked(&sm_state);
    rng_seeded = true;
}

static val_t prim_random_real(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    pthread_mutex_lock(&rng_mutex);
    if (!rng_seeded) rng_seed_from_os_locked();
    uint64_t bits = (rng_next_locked() >> 11) | 0x3FF0000000000000ULL;
    pthread_mutex_unlock(&rng_mutex);
    double d;
    memcpy(&d, &bits, sizeof(d));
    return num_make_float(d - 1.0);
}

/* random-source-randomize! -- reseed unpredictably from the OS. */
static val_t prim_random_seed(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    pthread_mutex_lock(&rng_mutex);
    rng_seed_from_os_locked();
    pthread_mutex_unlock(&rng_mutex);
    return V_VOID;
}

/* random-source-pseudo-randomize! source i j -- SRFI-27's deterministic
   reseed: the same (i, j) always produces the same subsequent sequence.
   Previously bound to the same prim_random_seed as the line above, so it
   silently reseeded from the OS instead -- every value it claimed to make
   reproducible was actually still random. */
static val_t prim_random_pseudo_seed(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    uint64_t i = (uint64_t)(int64_t)vunfix(av[1]);
    uint64_t j = (uint64_t)(int64_t)vunfix(av[2]);
    pthread_mutex_lock(&rng_mutex);
    rng_seed_deterministic_locked(i, j);
    pthread_mutex_unlock(&rng_mutex);
    return V_VOID;
}

static val_t prim_make_random_source(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    return sym_intern_cstr("default-random-source");
}

static val_t prim_random_source_p(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    return vis_symbol(av[0]) ? V_TRUE : V_FALSE;
}

/* random-source-state-ref source -- SRFI 27 leaves the state object's
   representation entirely up to the implementation (it's opaque, only
   meant to round-trip through random-source-state-set!); a 4-element
   list of exact integers, one per xoshiro256+ state word, is as good a
   choice as any. Each word is reinterpreted as a signed int64 for
   num_make_bignum_i (which itself falls back to a plain fixnum when the
   value fits, in_fixnum_range) -- decoding does the reverse
   reinterpretation via num_to_long, so the round-trip preserves the
   exact original bit pattern regardless of whether a given word's top
   bit happens to be set. */
static val_t prim_random_source_state_ref(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    val_t words[4];
    pthread_mutex_lock(&rng_mutex);
    for (int i = 0; i < 4; i++) words[i] = num_make_bignum_i((long)(int64_t)rng_s[i]);
    pthread_mutex_unlock(&rng_mutex);
    val_t lst = V_NIL;
    for (int i = 3; i >= 0; i--) lst = scm_cons(words[i], lst);
    return lst;
}

static val_t prim_random_source_state_set(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    val_t lst = av[1];
    uint64_t words[4];
    for (int i = 0; i < 4; i++) {
        if (!vis_pair(lst)) scm_raise(V_FALSE, "random-source-state-set!: state list too short");
        words[i] = (uint64_t)(int64_t)num_to_long(vcar(lst));
        lst = vcdr(lst);
    }
    pthread_mutex_lock(&rng_mutex);
    for (int i = 0; i < 4; i++) rng_s[i] = words[i];
    rng_seeded = true;
    pthread_mutex_unlock(&rng_mutex);
    return V_VOID;
}

static val_t prim_random_source_to_real(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    return env_lookup(GLOBAL_ENV, sym_intern_cstr("random-real"));
}

/* random-source->random-integer -- SRFI 27 says this returns a procedure
   of one argument n producing an integer in [0, n). Previously bound to
   the same prim_random_source_to_real above, so it returned the
   random-real generator instead -- calling the result with an integer
   bound would have applied random-real (which takes zero arguments) to
   one argument and raised an arity error, rather than ever producing an
   integer. */
static val_t prim_random_source_to_integer(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    return env_lookup(GLOBAL_ENV, sym_intern_cstr("random-integer"));
}

static val_t prim_random_integer(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    intptr_t n = vunfix(av[0]);
    if (n <= 0) return vfix(0);
    pthread_mutex_lock(&rng_mutex);
    if (!rng_seeded) rng_seed_from_os_locked();
    uint64_t r = rng_next_locked();
    pthread_mutex_unlock(&rng_mutex);
    return vfix((intptr_t)(r % (uint64_t)n));
}

/* ---- STM primitives ---- */

static val_t prim_make_tvar(int ac, val_t *av, void *ud)
    { (void)ac; (void)ud; return stm_make_tvar(av[0]); }
static val_t prim_tvar_read(int ac, val_t *av, void *ud)
    { (void)ac; (void)ud; return stm_tvar_read(av[0]); }
static val_t prim_tvar_write(int ac, val_t *av, void *ud)
    { (void)ac; (void)ud; stm_tvar_write(av[0], av[1]); return V_VOID; }
static val_t prim_tvar_p(int ac, val_t *av, void *ud)
    { (void)ac; (void)ud; return vbool(vis_tvar(av[0])); }
static val_t prim_atomically(int ac, val_t *av, void *ud)
    { (void)ac; (void)ud; return stm_atomically(av[0]); }
static val_t prim_stm_retry(int ac, val_t *av, void *ud)
    { (void)ac; (void)av; (void)ud; stm_retry(); }
static val_t prim_or_else(int ac, val_t *av, void *ud)
    { (void)ac; (void)ud; return stm_or_else(av[0], av[1]); }

/* ---- Channel primitives ---- */

static val_t prim_make_channel(int ac, val_t *av, void *ud) {
    (void)ud;
    uint32_t cap = 0;
    if (ac == 1) {
        if (!vis_fixnum(av[0]))
            scm_raise(V_FALSE, "make-channel: capacity must be an exact integer");
        intptr_t n = vunfix(av[0]);
        if (n < 0) scm_raise(V_FALSE, "make-channel: capacity must be >= 0");
        if (n > (intptr_t)UINT32_MAX) scm_raise(V_FALSE, "make-channel: capacity too large");
        cap = (uint32_t)n;
    }
    return channel_make(cap);
}
static val_t prim_channel_send(int ac, val_t *av, void *ud)
    { (void)ac; (void)ud; channel_send(av[0], av[1]); return V_VOID; }
static val_t prim_channel_recv(int ac, val_t *av, void *ud)
    { (void)ac; (void)ud; return channel_recv(av[0]); }
static val_t prim_channel_close(int ac, val_t *av, void *ud)
    { (void)ac; (void)ud; channel_close(av[0]); return V_VOID; }
static val_t prim_channel_closed_p(int ac, val_t *av, void *ud)
    { (void)ac; (void)ud; return vbool(channel_closed(av[0])); }
static val_t prim_channel_p(int ac, val_t *av, void *ud)
    { (void)ac; (void)ud; return vbool(vis_channel(av[0])); }
static val_t prim_channel_try_send(int ac, val_t *av, void *ud)
    { (void)ac; (void)ud; return channel_try_send(av[0], av[1]); }
static val_t prim_channel_try_recv(int ac, val_t *av, void *ud)
    { (void)ac; (void)ud; return channel_try_recv(av[0]); }
static val_t prim_channel_blocked_p(int ac, val_t *av, void *ud)
    { (void)ac; (void)ud; return vbool(av[0] == V_UNDEF); }

/* ---- LLVM JIT builtins (compiled in only when BUILD_LLVM=ON) ---- */

#ifdef BUILD_LLVM
static val_t prim_llvm_available(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    return curry_llvm_available() ? V_TRUE : V_FALSE;
}
static val_t prim_llvm_dump_last(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    curry_llvm_dump_last();
    return V_VOID;
}
static val_t prim_jit_call(int ac, val_t *av, void *ud) {
    /* (curry-jit-call proc) — force-JIT-compile proc then call it. A
     * bytecode closure the JIT refuses (see jit_gate, runtime.c) is just
     * called. */
    (void)ac; (void)ud;
    val_t proc = av[0];
    if (vis_bcclosure(proc)) {
        jit_compile_closure_now(as_bcclosure(proc));
        return apply_arr(proc, 0, NULL);
    }
    return apply_arr(proc, 0, NULL);   /* a primitive or other procedure has nothing to compile */
}
static val_t prim_jit_eval(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    /* The form is compiled to bytecode like any other; the JIT then compiles
     * the closures in it that it accepts, as it does for any code. The
     * source-form code generator this name used to reach is gone. */
    return vm_eval(av[0], GLOBAL_ENV);
}
static val_t prim_jit_call_depth(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    return vfix(g_jit_call_depth);
}
static val_t prim_jit_compile(int ac, val_t *av, void *ud) {
    /* (jit-compile! proc) — compile proc now instead of waiting for it to
     * get hot. Returns proc. Does nothing if the JIT refuses it (see
     * jit_gate, runtime.c); (jit-refusal-reason proc) says why. */
    (void)ac; (void)ud;
    val_t proc = av[0];
    if (vis_bcclosure(proc)) jit_compile_closure_now(as_bcclosure(proc));
    return proc;
}
static val_t prim_jit_backend(int ac, val_t *av, void *ud) {
    /* (jit-backend) — what hot closures are compiled from. Always 'bytecode:
     * the source backend that used to be selectable is gone. */
    (void)ac; (void)av; (void)ud;
    return sym_intern_cstr("bytecode");
}
static val_t prim_jit_compiled_p(int ac, val_t *av, void *ud) {
    /* (jit-compiled? proc) — #t if proc has been compiled to native code. */
    (void)ac; (void)ud;
    val_t proc = av[0];
    if (vis_jitclosure(proc)) return V_TRUE;
    if (!vis_bcclosure(proc)) return V_FALSE;
    return jit_closure_compiled(as_bcclosure(proc)) ? V_TRUE : V_FALSE;
}
static val_t prim_jit_refusal_reason(int ac, val_t *av, void *ud) {
    /* (jit-refusal-reason proc) — a string saying why proc is not and will
     * not be JIT-compiled, or #f if it is compiled, has not been tried yet,
     * or is not a bytecode closure. */
    (void)ac; (void)ud;
    val_t proc = av[0];
    if (!vis_bcclosure(proc)) return V_FALSE;
    const char *why = jit_closure_refusal(as_bcclosure(proc));
    if (!why) return V_FALSE;
    uint32_t len = (uint32_t)strlen(why);
    String *str = (String *)gc_alloc_atomic(sizeof(String) + len + 1);
    str->hdr.type = T_STRING; str->hdr.flags = 0;
    str->ilen = len; str->hash = 0; str->orig_cap = len; str->ext = NULL;
    memcpy(str->data, why, len + 1);
    return vptr(str);
}
#endif /* BUILD_LLVM */

/* ── GC builtins ─────────────────────────────────────────────────────────── */

static val_t prim_gc_collect(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    gc_collect();
    return V_VOID;
}

/* gc-stats is defined in builtins.c with full instrumentation */

static val_t prim_gc_on_coll(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    /* gc-on-collection is a no-op until Phase 5 wires a collection hook. */
    return V_VOID;
}

/* ---- Registration ---- */

static val_t prim_hardware_concurrency(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    return vfix(pool_hw_concurrency());
}

/* SRFI-176 support: a Scheme-visible accessor for CURRY_VERSION
 * (version.h), so (srfi s176 version-flag)'s version-alist reports the
 * SAME single source of truth src/main.c's own -v/-V flags and the
 * release tooling (CLAUDE.md's release process) already use, instead
 * of a second hand-maintained copy of the version string drifting out
 * of sync at the next release. */
static val_t prim_curry_version(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    size_t len = strlen(CURRY_VERSION);
    String *s = (String *)gc_alloc_atomic(sizeof(String) + len + 1);
    s->hdr.type = T_STRING; s->hdr.flags = 0; s->ilen = (uint32_t)len;
    s->hash = 0; s->orig_cap = (uint32_t)len; s->ext = NULL;
    memcpy(s->data, CURRY_VERSION, len);
    s->data[len] = '\0';
    return vptr(s);
}

/* SRFI-176: (curry-version-alist) returns the complete property list;
 * (srfi s176 version-flag)'s version-alist just calls it, and the -V flag
 * prints the same data (src/version_info.c). */
static val_t prim_curry_version_alist(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    return curry_version_alist();
}

void builtins_realias(val_t env);

void builtins_curry_register(val_t env) {
    pool_init();   /* start the work-stealing thread pool */

    /* Surreal Akkadian/cuneiform constants */
    env_define(env, sym_intern_cstr("dāriš"),         SUR_OMEGA);   /* ω: the eternal */
    env_define(env, sym_intern_cstr("𒀭𒀭"),           SUR_OMEGA);   /* AN.AN = sky-sky = the infinite */
    env_define(env, sym_intern_cstr("ṣiḫrum-ṣīrum"),  SUR_EPSILON); /* ε: supremely tiny */
    env_define(env, sym_intern_cstr("𒉡𒉡𒉡"),         SUR_EPSILON); /* NU.NU.NU = triple-not = infinitesimal */

    DEF("sign",          prim_sx_sign,        1, 1);

    /* ---- Symbolic / CAS and Quantum ---- */
    DEF("∂",              prim_sx_diff,         2, 2);
    DEF("sym-diff",       prim_sx_diff,         2, 2);
    DEF("∫",              prim_sx_integrate,    2, 4);
    DEF("integrate",      prim_sx_integrate,    2, 4);
    DEF("frac-diff",      prim_frac_diff,       3, 3);
    DEF("frac-int",       prim_frac_int,        3, 5);
    DEF("wirtinger-d",    prim_wirtinger_d,     2, 2);
    DEF("wirtinger-dbar", prim_wirtinger_dbar,  2, 2);
    DEF("simplify",       prim_sx_simplify,     1, 1);
    DEF("trigsimp",       prim_sx_trigsimp,     1, 1);
    DEF("substitute",     prim_sx_substitute,   3, 3);
    DEF("conjugate",      prim_conjugate,       1, 1);
    DEF("conj",           prim_conjugate,       1, 1);
    DEF("sym->string",    prim_sym_to_string,   1, 1);
    DEF("sym->infix",     prim_sym_to_string,   1, 1);
    DEF("sym->latex",     prim_sym_to_latex,    1, 1);
    DEF("sym->markdown",  prim_sym_to_markdown, 1, 2);
    DEF("sym-var",        prim_sym_var,         1, 2);
    DEF("unspecified?",   prim_unspecified_p,   1, 1);
    DEF("sym-var?",       prim_sym_var_p,       1, 1);
    DEF("sym-assumption?",prim_sym_assumption_p,2, 2);
    DEF("sym-expr?",      prim_sym_expr_p,      1, 1);
    DEF("symbolic?",      prim_symbolic_p,      1, 1);
    DEF("sym-var-name",   prim_sym_var_name,    1, 1);
    DEF("expand",         prim_expand,          1, 1);
    DEF("degree",         prim_degree,          2, 2);
    DEF("collect",        prim_collect,         2, 2);
    DEF("leading-coeff",  prim_leading_coeff,   2, 2);
    DEF("limit",          prim_sx_limit,        3, 4);
    DEF("series",         prim_sx_series,       4, 4);
    DEF("sym-fn",         prim_sym_fn,          1, -1);
    DEF("sym-fn?",        prim_sym_fn_p,        1,  1);
    DEF("sym-fn-name",    prim_sym_fn_name,     1,  1);
    DEF("fn-apply",       prim_fn_apply,        1, -1);
    /* Tuples */
    DEF("up",             prim_up,              0, -1);
    DEF("down",           prim_down,            0, -1);
    DEF("up?",            prim_up_p,            1, 1);
    DEF("down?",          prim_down_p,          1, 1);
    DEF("tuple?",         prim_tuple_p,         1, 1);
    DEF("ref",            prim_ref,             2, 2);
    DEF("dimension",      prim_dimension,       1, 1);
    DEF("tuple->list",    prim_tuple_to_list,   1, 1);
    DEF("list->up",       prim_list_to_up,      1, 1);
    DEF("list->down",     prim_list_to_down,    1, 1);
    DEF("partial",        prim_partial,          1,  2);
    DEF("D",              prim_D,               1,  1);
    DEF("laplace",        prim_laplace,         3,  3);
    DEF("ilaplace",       prim_ilaplace,        3,  3);
    DEF("fourier",        prim_fourier,         3,  3);
    DEF("ifourier",       prim_ifourier,        3,  3);
    DEF("grad",           prim_grad,            2, 2);
    DEF("gradient",       prim_grad,            2, 2);
    DEF("divergence",     prim_divergence,      2, 2);
    DEF("curl",           prim_curl,            2, 2);
    DEF("laplacian",      prim_laplacian,       2, 2);
    DEF("vec-laplacian",  prim_vec_laplacian,   2, 2);
    DEF("dot-product",    prim_dot_product,     2, 2);
    DEF("cross-product",  prim_cross_product,   2, 2);
    DEF("superpose",      prim_superpose,       1, 1);
    DEF("quantum-uniform",prim_quantum_uniform, 1, 1);
    DEF("observe",        prim_observe,         1, 1);
    DEF("quantum?",       prim_quantum_p,       1, 1);
    DEF("quantum-states", prim_quantum_states,  1, 1);
    DEF("quantum-n",      prim_quantum_n,       1, 1);

    /* Surreal numbers */
    env_define(env, sym_intern_cstr("omega"),   SUR_OMEGA);
    env_define(env, sym_intern_cstr("epsilon"),  SUR_EPSILON);
    DEF("surreal?",             prim_surreal_p,             1, 1);
    DEF("surreal-infinite?",    prim_surreal_infinite_p,    1, 1);
    DEF("surreal-finite?",      prim_surreal_finite_p,      1, 1);
    DEF("surreal-infinitesimal?",prim_surreal_infinitesimal_p,1,1);
    DEF("surreal-real-part",    prim_surreal_real_part,     1, 1);
    DEF("surreal-omega-part",   prim_surreal_omega_part,    1, 1);
    DEF("surreal-epsilon-part", prim_surreal_epsilon_part,  1, 1);
    DEF("surreal-birthday",     prim_surreal_birthday,      1, 1);
    DEF("surreal-nterms",       prim_surreal_nterms,        1, 1);
    DEF("surreal->number",      prim_surreal_to_val,        1, 1);
    DEF("make-surreal",         prim_make_surreal,          1, 1);
    DEF("surreal-terms",        prim_surreal_terms,         1, 1);
    DEF("auto-diff",            prim_auto_diff,             2, 2);
    DEF("quad",                 prim_quad,                  3, 4);
    DEF("quad-frac-diff",       prim_quad_frac_diff,        3, 4);
    DEF("quad-frac-int",        prim_quad_frac_int,         3, 4);
    DEF("%define-syntax!",      prim_define_syntax_bang,    3, 3);
    DEF("%define-syntax-in!", prim_define_syntax_in, 3, 3);
    DEF("%define-global!",      prim_define_global_bang,    2, 2);

    /* Parallel map / reduce */
    /* map, map/seq, for-each and vector-map are Scheme (src/core.scm, loaded at
     * start-up) so that a continuation can be captured inside them. These are
     * the C versions that file falls back on, and its helpers. */
    DEF("%lists-done?",               prim_lists_done,        2, 2);
    DEF("%cars",                      prim_cars,              1, 1);
    DEF("%cdrs",                      prim_cdrs,              1, 1);
    DEF("map/par",                    prim_map_par,           2,-1);
    DEF("%map-pool",                  prim_map_pool,          2, 2);
    DEF("%check-lists",               prim_check_lists,       2,-1);
    DEF("%list-end",                  prim_list_end,          2, 2);
    DEF("reduce",                     prim_reduce,            3, 3);
    DEF("reduce/seq",                 prim_reduce_seq,        3, 3);
    DEF("map-parallel-threshold",     prim_get_map_threshold,    0, 0);
    DEF("set-map-parallel-threshold!",prim_set_map_threshold,    1, 1);
    DEF("for-each/par",               prim_for_each_par,          2,-1);
    DEF("hardware-concurrency",       prim_hardware_concurrency,  0, 0);
    DEF("curry-version",              prim_curry_version,         0, 0);
    DEF("curry-version-alist",        prim_curry_version_alist,   0, 0);

    /* SRFI-27 random numbers */
    DEF("random-real",                    prim_random_real,           0,0);
    DEF("random-integer",                 prim_random_integer,        1,1);
    DEF("make-random-source",             prim_make_random_source,    0,0);
    DEF("random-source?",                 prim_random_source_p,       1,1);
    DEF("random-source-state-ref",        prim_random_source_state_ref, 1,1);
    DEF("random-source-state-set!",       prim_random_source_state_set, 2,2);
    DEF("random-source-randomize!",       prim_random_seed,           1,1);
    DEF("random-source-pseudo-randomize!",prim_random_pseudo_seed,    3,3);
    DEF("random-source->random-real",     prim_random_source_to_real, 1,1);
    DEF("random-source->random-integer",  prim_random_source_to_integer, 1,1);

    /* Special functions (Phase 4f) */
    DEF("legendre",           prim_legendre,          2, 2);
    DEF("assoc-legendre",     prim_assoc_legendre,    3, 3);
    DEF("hermite",            prim_hermite,           2, 2);
    DEF("hermite-prob",       prim_hermite_prob,      2, 2);
    DEF("chebyshev-t",        prim_chebyshev_t,       2, 2);
    DEF("chebyshev-u",        prim_chebyshev_u,       2, 2);
    DEF("laguerre",           prim_laguerre,          2, 2);
    DEF("assoc-laguerre",     prim_assoc_laguerre,    3, 3);
    DEF("spherical-harmonic", prim_spherical_harmonic,4, 4);
    DEF("gamma",              prim_gamma,             1, 1);
    DEF("log-gamma",          prim_log_gamma,         1, 1);
    DEF("digamma",            prim_digamma,           1, 1);
    DEF("beta",               prim_beta_fn,           2, 2);
    DEF("erf",                prim_erf,               1, 1);
    DEF("erfc",               prim_erfc,              1, 1);
    DEF("bessel-j",           prim_bessel_j,          2, 2);
    DEF("bessel-y",           prim_bessel_y,          2, 2);
    DEF("bessel-i",           prim_bessel_i,          2, 2);
    DEF("bessel-k",           prim_bessel_k,          2, 2);
    DEF("elliptic-k",         prim_elliptic_k,        1, 1);
    DEF("elliptic-e",         prim_elliptic_e,        1, 1);
    DEF("elliptic-f",         prim_elliptic_f,        2, 2);
    DEF("elliptic-pi",        prim_elliptic_pi,       2, 2);
    /* Series (Phase 4g) */
    DEF("laurent",            prim_laurent,           3, 4);
    DEF("puiseux",            prim_puiseux,           3, 5);

    /* Polynomial machinery (Phase 4c) and equation solving (Phase 4d) */
    DEF("poly-gcd",          prim_poly_gcd,          3, 3);
    DEF("poly-resultant",    prim_poly_resultant,     3, 3);
    DEF("poly-squarefree",   prim_poly_squarefree,    2, 2);
    DEF("poly-factor",       prim_poly_factor,        2, 2);
    DEF("partial-fractions", prim_partial_fractions,  3, 3);
    DEF("solve",             prim_solve,              2, 2);
    DEF("solve-system",      prim_solve_system,       2, 2);
    DEF("groebner",          prim_groebner,           2, 2);
    DEF("equation",          prim_equation,           2, 2);
    DEF("equation?",         prim_equation_p,         1, 1);
    DEF("equation-lhs",      prim_equation_lhs,       1, 1);
    DEF("equation-rhs",      prim_equation_rhs,       1, 1);
    DEF("isolate",           prim_isolate,            2, 2);
    DEF("eliminate",         prim_eliminate,          2, 2);

    /* User-defined rewrite rules */
    DEF("list-rules",   prim_list_rules,  0, 1);
    DEF("clear-rules!", prim_clear_rules, 0, 1);

    /* Assumptions on sym-vars */
    DEF("assume!",          prim_assume,          2, 2);
    DEF("can-assume?",      prim_can_assume,       2, 2);
    DEF("drop-assumption!", prim_drop_assumption,  2, 2);

    /* with-assumptions support — see compile_with_assumptions (compiler.c) */
    DEF("%assumption-flags",   prim_assumption_flags,   1, 1);
    DEF("%assumption-set!",    prim_assumption_set,     2, 2);
    DEF("%assumption-restore!",prim_assumption_restore, 2, 2);
    DEF("%parameterize",       prim_parameterize,       1, -1);
    DEF("%with-assumptions",   prim_with_assumptions,   1, -1);

    /* define-rule / define-ruleset / define-algebra support — see
     * build_define_rule_call / compile_define_algebra (compiler.c) */
    DEF("%define-rule!",      prim_define_rule_bang,     5,  5);
    DEF("%define-algebra!",   prim_define_algebra_bang,  1, -1);

    /* Low-level SymExpr constructor and accessors */
    DEF("sym-expr",       prim_sym_expr,       1, -1);
    DEF("%sym-expr-list", prim_sym_expr_list,  2,  2);
    DEF("sym-expr-nargs", prim_sym_expr_nargs, 1,  1);
    DEF("sym-expr-arg",   prim_sym_expr_arg,   2,  2);
    DEF("sym-expr-op",    prim_sym_expr_op,    1,  1);
    env_define(env, sym_intern_cstr("default-random-source"),
               sym_intern_cstr("default-random-source"));

    /* STM — transactional variables */
    DEF("make-tvar",          prim_make_tvar,          1, 1);
    DEF("tvar-read",          prim_tvar_read,          1, 1);
    DEF("tvar-write!",        prim_tvar_write,         2, 2);
    DEF("tvar?",              prim_tvar_p,             1, 1);
    DEF("atomically",         prim_atomically,         1, 1);
    DEF("retry",              prim_stm_retry,          0, 0);
    DEF("%or-else",           prim_or_else,            2, 2);

    /* Channels — CSP buffered communication */
    DEF("make-channel",       prim_make_channel,       0, 1);
    DEF("channel-send!",      prim_channel_send,       2, 2);
    DEF("channel-recv!",      prim_channel_recv,       1, 1);
    DEF("channel-close!",     prim_channel_close,      1, 1);
    DEF("channel-closed?",    prim_channel_closed_p,   1, 1);
    DEF("channel?",           prim_channel_p,          1, 1);
    DEF("%channel-try-send",  prim_channel_try_send,   2, 2);
    DEF("%channel-try-recv",  prim_channel_try_recv,   1, 1);
    DEF("%channel-blocked?",  prim_channel_blocked_p,  1, 1);

    /* LLVM JIT control procedures */
#ifdef BUILD_LLVM
    DEF("curry-llvm-available?", prim_llvm_available,    0, 0);
    DEF("curry-llvm-dump-last",  prim_llvm_dump_last,    0, 0);
    DEF("curry-jit-call",        prim_jit_call,          1, 1);
    DEF("curry-jit-eval",        prim_jit_eval,          1, 1);
    DEF("jit-call-depth",        prim_jit_call_depth,    0, 0);
    DEF("jit-compile!",          prim_jit_compile,       1, 1);
    DEF("jit-compiled?",         prim_jit_compiled_p,    1, 1);
    DEF("jit-backend",           prim_jit_backend,       0, 0);
    DEF("jit-refusal-reason",    prim_jit_refusal_reason, 1, 1);
#endif

    /* ── GC builtins ───────────────────────────────────────────────────────── */
    DEF("gc-collect!",      prim_gc_collect,    0, 0);
    /* gc-stats registered in builtins.c */
    DEF("gc-on-collection", prim_gc_on_coll,    1, 1);

    /* Second AKK_PR pass — registers Akkadian aliases for CAS, surreal, quantum,
     * multivector, and quaternion procedures that are defined after the first pass. */
    builtins_realias(env);
}

/* Bind every Akkadian name (transliterated and cuneiform) to the current value
 * of its English name. Run once when the builtins are registered, and again
 * after core.scm has replaced some of them (core_library.c). */
void builtins_realias(val_t env) {
#define AKK(e, t, c)
#define AKK_SF(e, t, c)
#define AKK_PR(e, t, c) \
    { \
        val_t _v = env_lookup_or_false(env, sym_intern_cstr(e)); \
        if (!vis_false(_v)) { \
            env_define(env, sym_intern_cstr(t), _v); \
            env_define(env, sym_intern_cstr(c), _v); \
        } \
    }
#include "akkadian_names.h"
}
