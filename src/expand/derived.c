/*
 * derived.c — the derived forms, as the core forms they mean (expander
 * piece 2e-1).
 *
 * expand.c expands a derived form's operands as it always did: it binds
 * the variables (each local becomes an uninterned symbol) and expands the
 * subforms. dv_lower then rewrites the result into core forms: if, lambda,
 * a named let, letrec, begin, set!, quote, and/or, call-with-values, the
 * %guard-... forms, and calls to the core's %-procedures. So the compiler
 * never sees cond, case, let, let*, do, when, unless, receive,
 * let-values, let*-values, delay, delay-force, parameterize or guard from
 * the new expander.
 *
 * Hygiene comes free: every local in the input is uninterned, and so is
 * every temporary made here, so nothing here can capture a user's name or
 * be captured by one. Every pair whose head is a core form or a
 * %-procedure is marked generated (PAIR_GENERATED), so the compiler takes
 * the head as the core's whatever the program defines (#557, #560).
 *
 * What stays a core form (decisions 2e, 2026-12-28): and, or, letrec,
 * letrec*, named let (the compiler's loop code beats a letrec expansion
 * by 10%). A plain let becomes ((lambda (x ...) body ...) e ...), which
 * the compiler lowers as it lowered let (ir_lower, lambda_call_as_let).
 *
 * Malformed operands: dv_lower returns V_FALSE, and expand.c passes the
 * form to the compiler, which raises the error it raises today.
 */

#include "internal.h"
#include "../symbol.h"
#include "../object.h"
#include "../builtins.h"
#include "../set.h"
#include "../sx_algebra.h"
#include "../gc.h"
#include "../eval.h"
#include "../vm.h"
#include <stdio.h>
#include <string.h>

static CURRY_THREAD_LOCAL uint32_t g_src;   /* the form's own source word, for what is built */

static val_t gen(val_t head, val_t rest) {
    return scm_cons_src(head, rest, PAIR_GENERATED | (uint32_t)PAIR_LINE(g_src));
}
static val_t l1(val_t a) { return scm_cons(a, V_NIL); }
static val_t l2(val_t a, val_t b) { return scm_cons(a, l1(b)); }
static val_t l3(val_t a, val_t b, val_t c) { return scm_cons(a, l2(b, c)); }

static val_t temp(const char *name) {
    val_t u = sym_make_uninterned(name, (uint32_t)strlen(name));
    __atomic_fetch_or(&as_sym(u)->hdr.flags, SYM_RENAMED, __ATOMIC_RELAXED);
    return u;
}

static bool proper(val_t l) { return scm_list_length(l) >= 0; }
/* The number of pairs in l; on a cyclic list, some count at which the
 * cycle was seen (callers check proper() for the shape). */
static int len(val_t l) {
    int n = 0;
    val_t slow = l;
    while (vis_pair(l)) {
        l = vcdr(l);
        n++;
        if ((n & 1) == 0) { slow = vcdr(slow); if (slow == l) return n; }
    }
    return n;
}
static val_t rev(val_t l) { val_t r = V_NIL; for (; vis_pair(l); l = vcdr(l)) r = scm_cons(vcar(l), r); return r; }

static val_t quote(val_t x) { return gen(S_QUOTE, l1(x)); }
static val_t lambda(val_t formals, val_t body) { return gen(S_LAMBDA, scm_cons(formals, vis_nil(body) ? l1(V_VOID) : body)); }
static val_t thunk(val_t body) { return lambda(V_NIL, body); }
static val_t iff(val_t t, val_t a, val_t b) { return gen(S_IF, l3(t, a, b)); }

/* A sequence of expressions as one; none is void (curry accepts a form
 * with no body: (when 1), (let ()), as the compiler did). */
static val_t seq(val_t body) {
    if (vis_nil(body)) return V_VOID;
    if (vis_pair(body) && vis_nil(vcdr(body))) return vcar(body);
    return gen(S_BEGIN, body);
}

static val_t body_or_void(val_t body) { return vis_nil(body) ? l1(V_VOID) : body; }

/* (let ((v e) ...) body ...) as the call the compiler lowers as a let. */
static val_t let(val_t vars, val_t inits, val_t body) {
    body = body_or_void(body);
    return scm_cons_src(lambda(vars, body), inits, PAIR_GENERATED | (uint32_t)PAIR_LINE(g_src));
}
static val_t let1(val_t var, val_t init, val_t body) { return let(l1(var), l1(init), body); }

/* ---- cond ------------------------------------------------------------- */

/* The clauses, the first ones first, as nested ifs; V_FALSE if one is
 * malformed. An else clause ends the chain (the clauses after it are
 * never reached, as before). */
static val_t cond_chain(val_t clauses) {
    val_t upto = V_NIL;   /* the clauses up to an else, reversed */
    val_t acc = V_VOID;   /* no clause matched: void */
    for (val_t p = clauses; vis_pair(p); p = vcdr(p)) {
        val_t c = vcar(p);
        if (!vis_pair(c) || !proper(c)) return V_FALSE;
        if (vcar(c) == S_ELSE) {
            acc = seq(vcdr(c));   /* (else): void */
            break;
        }
        upto = scm_cons(c, upto);
    }
    for (val_t p = upto; vis_pair(p); p = vcdr(p)) {
        val_t c = vcar(p), test = vcar(c), body = vcdr(c);
        int n = len(body);
        if (n == 0) {                                   /* (test) */
            acc = gen(S_OR, l2(test, acc));
        } else if (n == 2 && vcar(body) == S_ARROW) {  /* (test => f) */
            val_t t = temp("t");
            acc = let1(t, test, l1(iff(t, l2(vcar(vcdr(body)), t), acc)));
        } else if (n == 3 && vcar(vcdr(body)) == S_ARROW) {   /* SRFI 61: (gen guard => f) */
            val_t vs = temp("vals");
            val_t guard = gen(S_APPLY, l2(vcar(body), vs));
            val_t recv  = gen(S_APPLY, l2(vcar(vcdr(vcdr(body))), vs));
            acc = gen(S_CALL_WITH_VALUES, l2(thunk(l1(test)), lambda(vs, l1(iff(guard, recv, acc)))));
        } else if (vcar(body) == S_ARROW) {
            return V_FALSE;                             /* (test =>), (test => a b) */
        } else {
            acc = iff(test, seq(body), acc);
        }
    }
    return acc;
}

/* ---- case ------------------------------------------------------------- */

static val_t case_form(val_t ops) {
    if (!vis_pair(ops) || !proper(ops)) return V_FALSE;
    val_t key = vcar(ops), k = temp("key");
    val_t clauses = V_NIL;   /* as cond clauses, reversed */
    for (val_t p = vcdr(ops); vis_pair(p); p = vcdr(p)) {
        val_t c = vcar(p);
        if (!vis_pair(c) || !proper(c)) return V_FALSE;
        val_t datums = vcar(c), body = vis_pair(vcdr(c)) ? vcdr(c) : l1(V_VOID);
        val_t test = datums == S_ELSE ? S_ELSE
                   : gen(sym_intern_cstr("%memv"), l2(k, quote(datums)));
        if (vcar(body) == S_ARROW) {                    /* (datums => f) */
            if (len(body) != 2) return V_FALSE;
            body = l1(l2(vcar(vcdr(body)), k));
        }
        clauses = scm_cons(scm_cons(test, body), clauses);
    }
    val_t chain = cond_chain(rev(clauses));
    if (chain == V_FALSE) return V_FALSE;
    return let1(k, key, l1(chain));
}

/* ---- let, let*, let-values, let*-values, receive ------------------------ */

/* The variables and inits of ((v e) ...); false if one has no init. */
static bool split_bindings(val_t bl, val_t *vars, val_t *inits) {
    if (!proper(bl)) return false;
    val_t vs = V_NIL, es = V_NIL;
    for (val_t p = bl; vis_pair(p); p = vcdr(p)) {
        val_t b = vcar(p);
        if (!vis_pair(b) || !vis_pair(vcdr(b)) || !vis_nil(vcdr(vcdr(b)))) return false;
        vs = scm_cons(vcar(b), vs);
        es = scm_cons(vcar(vcdr(b)), es);
    }
    *vars = rev(vs); *inits = rev(es);
    return true;
}

/* A symbol that is in vars twice, or V_FALSE. A list longer than a few
 * uses a hash set, so a let of many bindings stays linear. */
static val_t duplicate_of(val_t vars) {
    if (len(vars) <= 16) {
        for (val_t p = vars; vis_pair(p); p = vcdr(p))
            for (val_t q = vcdr(p); vis_pair(q); q = vcdr(q))
                if (vcar(q) == vcar(p)) return vcar(p);
        return V_FALSE;
    }
    val_t seen = hash_make(SET_CMP_EQ);
    for (val_t p = vars; vis_pair(p); p = vcdr(p)) {
        if (hash_has(seen, vcar(p))) return vcar(p);
        hash_set(seen, vcar(p), V_TRUE);
    }
    return V_FALSE;
}

static bool has_duplicate(val_t vars) { return duplicate_of(vars) != V_FALSE; }

/* (let ((v e) ...) body ...), not a named let. */
static val_t let_form(val_t ops) {
    if (!vis_pair(ops) || !proper(ops)) return V_FALSE;
    val_t vars, inits;
    if (!split_bindings(vcar(ops), &vars, &inits)) return V_FALSE;
    if (has_duplicate(vars)) return V_FALSE;   /* let's error (#995) */
    return let(vars, inits, vcdr(ops));
}

/* let*: one let per binding, each inside the one before. */
static val_t let_star(val_t ops) {
    if (!vis_pair(ops) || !proper(ops)) return V_FALSE;
    val_t vars, inits;
    if (!split_bindings(vcar(ops), &vars, &inits)) return V_FALSE;
    if (vis_nil(vars)) return let(V_NIL, V_NIL, vcdr(ops));
    val_t body = body_or_void(vcdr(ops));
    for (val_t v = rev(vars), e = rev(inits); vis_pair(v); v = vcdr(v), e = vcdr(e))
        body = l1(let1(vcar(v), vcar(e), body));
    return vcar(body);
}

/* (call-with-values (lambda () e) (lambda formals body ...)) */
static val_t cwv(val_t e, val_t formals, val_t body) {
    return gen(S_CALL_WITH_VALUES, l2(thunk(l1(e)), lambda(formals, body_or_void(body))));
}

/* let-values and let*-values alike: the variables are distinct uninterned
 * symbols, so an init cannot see a variable of the same form by name, and
 * nesting the calls gives let-values's scoping too. */
static val_t let_values(val_t ops, bool parallel) {
    if (!vis_pair(ops) || !proper(ops) || !proper(vcar(ops))) return V_FALSE;
    val_t bl = rev(vcar(ops));
    val_t body = body_or_void(vcdr(ops));
    if (vis_nil(bl)) return let(V_NIL, V_NIL, body);
    val_t vars = V_NIL;
    for (val_t p = bl; vis_pair(p); p = vcdr(p)) {
        val_t b = vcar(p);
        if (!vis_pair(b) || !vis_pair(vcdr(b)) || !vis_nil(vcdr(vcdr(b)))) return V_FALSE;
        val_t f = vcar(b);
        for (; vis_pair(f); f = vcdr(f)) vars = scm_cons(vcar(f), vars);
        if (vis_symbol(f)) vars = scm_cons(f, vars);
        body = l1(cwv(vcar(vcdr(b)), vcar(b), body));
    }
    /* let-values: a variable in two bindings' formals is an error, which
     * the compiler raises; nested, the inner would shadow the outer (#1009) */
    if (parallel && has_duplicate(vars)) return V_FALSE;
    return vcar(body);
}

/* (receive formals e body ...) */
static val_t receive(val_t ops) {
    if (len(ops) < 2 || !proper(ops)) return V_FALSE;
    return cwv(vcar(vcdr(ops)), vcar(ops), vcdr(vcdr(ops)));
}

/* ---- do --------------------------------------------------------------- */

/* (do ((v init [step]) ...) (test res ...) cmd ...) as
 *   (let loop ((v init) ...) (if test (begin res ...) (begin cmd ... (loop step ...))))
 * with void for no res. The named let is the compiler's loop, which
 * tier-up counts by its self tail calls (#644). */
static val_t do_form(val_t ops) {
    if (len(ops) < 2 || !proper(ops)) return V_FALSE;
    val_t specs = vcar(ops), term = vcar(vcdr(ops)), cmds = vcdr(vcdr(ops));
    if (!proper(specs) || !vis_pair(term) || !proper(term)) return V_FALSE;
    val_t binds = V_NIL, steps = V_NIL;
    for (val_t p = specs; vis_pair(p); p = vcdr(p)) {
        val_t s = vcar(p);
        int n = vis_pair(s) && proper(s) ? len(s) : 0;
        if (n < 2 || n > 3) return V_FALSE;
        binds = scm_cons(l2(vcar(s), vcar(vcdr(s))), binds);
        steps = scm_cons(n == 3 ? vcar(vcdr(vcdr(s))) : vcar(s), steps);
    }
    val_t vars = V_NIL;
    for (val_t b = binds; vis_pair(b); b = vcdr(b)) vars = scm_cons(vcar(vcar(b)), vars);
    if (has_duplicate(vars)) return V_FALSE;   /* the compiler's do error */
    val_t loop = temp("<do>");   /* the profilers leave a chunk of this name out (vm.c) */
    val_t again = scm_cons(loop, rev(steps));
    val_t res = vis_nil(vcdr(term)) ? V_VOID : seq(vcdr(term));
    val_t more = vis_nil(cmds) ? again : gen(S_BEGIN, rev(scm_cons(again, rev(cmds))));
    return gen(S_LET, l3(loop, rev(binds), iff(vcar(term), res, more)));
}

/* ---- when, unless, delay, delay-force, parameterize --------------------- */

static val_t when_form(val_t ops, bool unless) {
    if (len(ops) < 1 || !proper(ops)) return V_FALSE;
    val_t body = seq(vcdr(ops));
    return unless ? iff(vcar(ops), V_VOID, body) : iff(vcar(ops), body, V_VOID);
}

static val_t delay_form(val_t ops, bool force) {
    if (len(ops) < 1 || !proper(ops)) return V_FALSE;
    val_t mk = sym_intern_cstr(force ? "%delay-force-promise" : "%delay-promise");
    return gen(mk, l1(thunk(ops)));
}

/* (%parameterize (lambda () body ...) p1 v1 p2 v2 ...), see
 * builtins_curry.c */
static val_t parameterize(val_t ops) {
    if (len(ops) < 1 || !proper(ops) || !proper(vcar(ops))) return V_FALSE;
    val_t body = body_or_void(vcdr(ops));
    if (vis_nil(vcar(ops))) return let(V_NIL, V_NIL, body);
    val_t r = V_NIL;
    for (val_t p = vcar(ops); vis_pair(p); p = vcdr(p)) {
        val_t b = vcar(p);
        if (!vis_pair(b) || !vis_pair(vcdr(b)) || !vis_nil(vcdr(vcdr(b)))) return V_FALSE;
        r = scm_cons(vcar(vcdr(b)), scm_cons(vcar(b), r));
    }
    return gen(sym_intern_cstr("%parameterize"), scm_cons(thunk(body), rev(r)));
}

/* ---- guard ------------------------------------------------------------ */

/* (guard (var clause ...) body ...), as the compiler's compile_guard built
 * it (see there for why each part is so):
 *   ((lambda (sel exn tv)
 *      ((lambda (v)
 *         (if (%guard-eq v 'tok)
 *             ((lambda (var) <dispatch on sel>) exn)
 *             v))
 *       (%guard-call/cc
 *         (lambda (k)
 *           (%guard-with-exception-handler
 *             (lambda (var . unwound) <cond picking a clause>)
 *             (lambda () body ...))))))
 *    #f #f #f)
 * A clause is picked with (set! exn var) (set! sel i) (k 'tok); its body
 * runs after the escape (#431). tok is an uninterned symbol, so no value
 * of the program's is eq? to it. The dispatch is a chain of ifs, not a
 * cond: a clause body such as (pred => recv) would read as a cond clause
 * of its own (#994). */
static val_t guard(val_t ops) {
    if (len(ops) < 1 || !proper(ops)) return V_FALSE;
    val_t spec = vcar(ops), body = body_or_void(vcdr(ops));
    if (!vis_pair(spec) || !proper(spec) || !vis_symbol(vcar(spec))) return V_FALSE;
    val_t var = vcar(spec);
    val_t sel = temp("guard-sel"), exn = temp("guard-exn"), tv = temp("guard-tv");
    val_t val = temp("guard-v"), k = temp("guard-k"), unwound = temp("guard-unwound");
    val_t tok = quote(temp("guard-tok"));

    val_t picks = V_NIL;      /* cond clauses, reversed */
    val_t dispatch = V_NIL;   /* (sel-test . body), reversed */
    bool has_else = false;
    int ni = 0;
    for (val_t p = vcdr(spec); vis_pair(p); p = vcdr(p)) {
        val_t c = vcar(p);
        if (!vis_pair(c)) return V_FALSE;
        val_t test = vcar(c), cbody = vcdr(c);
        if (!proper(c)) {   /* (test . x), x not a pair: (test), as the compiler had it */
            if (test == S_ELSE || vis_pair(cbody)) return V_FALSE;
            cbody = V_NIL;
        }
        if (test == S_ELSE) has_else = true;
        val_t pick = l3(gen(S_SET, l2(exn, var)), gen(S_SET, l2(sel, vfix(ni))), l2(k, tok));
        val_t is_ni = gen(S_GUARD_EQ, l2(sel, vfix(ni)));
        val_t rest;
        if (!vis_pair(cbody)) {
            if (test == S_ELSE) {   /* (else): the guard's value is void */
                rest = pick;
                dispatch = scm_cons(l2(is_ni, V_VOID), dispatch);
                ni++;
            } else {
                rest = l2(S_ARROW, k);   /* (test): the test's value is the guard's */
            }
        } else if (vcar(cbody) == S_ARROW) {
            if (len(cbody) != 2 || test == S_ELSE) return V_FALSE;
            val_t a = temp("guard-a");
            rest = l2(S_ARROW, lambda(l1(a), scm_cons(gen(S_SET, l2(tv, a)), pick)));
            dispatch = scm_cons(l2(is_ni, l2(vcar(vcdr(cbody)), tv)), dispatch);
            ni++;
        } else if (len(cbody) == 3 && vcar(vcdr(cbody)) == S_ARROW) {
            /* SRFI 61 (test pred => recv): test's values are kept as a list,
             * and recv is applied to them after the escape (#994) */
            if (test == S_ELSE) return V_FALSE;
            val_t vs = temp("guard-vals");
            rest = l3(vcar(cbody), S_ARROW, lambda(vs, scm_cons(gen(S_SET, l2(tv, vs)), pick)));
            dispatch = scm_cons(l2(is_ni, gen(S_APPLY, l2(vcar(vcdr(vcdr(cbody))), tv))), dispatch);
            ni++;
        } else {
            rest = pick;
            dispatch = scm_cons(scm_cons(is_ni, cbody), dispatch);
            ni++;
        }
        picks = scm_cons(scm_cons(test, rest), picks);
    }
    if (!has_else)
        picks = scm_cons(l2(S_ELSE, gen(S_GUARD_RERAISE, l2(var, unwound))), picks);
    val_t pick_cond = cond_chain(rev(picks));
    if (pick_cond == V_FALSE) return V_FALSE;
    val_t run_cond = V_VOID;
    for (val_t p = dispatch; vis_pair(p); p = vcdr(p))
        run_cond = iff(vcar(vcar(p)), seq(vcdr(vcar(p))), run_cond);

    val_t handler = lambda(scm_cons(var, unwound), l1(pick_cond));
    val_t weh = gen(S_GUARD_WEH, l2(handler, thunk(body)));
    val_t callcc = gen(S_GUARD_CALL_CC, l1(lambda(l1(k), l1(weh))));
    val_t finish = iff(gen(S_GUARD_EQ, l2(val, tok)), let1(var, exn, l1(run_cond)), val);
    val_t inner = let1(val, callcc, l1(finish));
    return let(l3(sel, exn, tv), l3(V_FALSE, V_FALSE, V_FALSE), l1(inner));
}

/* ---- case-lambda ------------------------------------------------------ */

/* (case-lambda (formals body ...) ...):
 *   (lambda args
 *     (let ((i (%case-lambda-pick args '#(arity ...))))
 *       (if (%guard-eq i 0) (apply (lambda formals0 body0 ...) args)
 *           ... (apply (lambda formalsN bodyN ...) args))))
 * An arity is n for exactly n arguments, -(n+1) for n or more. The helper
 * counts the arguments once and raises if no clause takes them, so the
 * last clause needs no test; a call is a tail call (OP_TAIL_APPLY). One
 * clause is just its lambda. The names are the core's, so a program that
 * defines length, = or error does not change what this means. */
static val_t case_lambda(val_t ops) {
    if (!proper(ops)) return V_FALSE;
    int n = len(ops);
    Vector *spec = CURRY_NEW_FLEX(Vector, (uint32_t)n);
    spec->hdr.type = T_VECTOR; spec->hdr.flags = 0; spec->len = (uint32_t)n;
    val_t lams = V_NIL;
    int i = 0;
    for (val_t p = ops; vis_pair(p); p = vcdr(p), i++) {
        val_t cl = vcar(p);
        if (!vis_pair(cl) || !proper(cl) || !vis_pair(vcdr(cl))) return V_FALSE;
        val_t f = vcar(cl);
        intptr_t k = 0;
        for (; vis_pair(f); f = vcdr(f), k++)
            if (!vis_symbol(vcar(f))) return V_FALSE;
        if (!vis_nil(f) && !vis_symbol(f)) return V_FALSE;
        gc_wb_slot(&spec->data[i], vfix(vis_nil(f) ? k : -(k + 1)));
        lams = scm_cons(lambda(vcar(cl), vcdr(cl)), lams);
    }
    if (n == 1) return vcar(lams);
    val_t args = temp("args"), idx = temp("clause");
    val_t pick = gen(sym_intern_cstr("%case-lambda-pick"), l2(args, quote(vptr(spec))));
    if (n == 0) return lambda(args, l1(pick));   /* (case-lambda): no clause takes any call */
    val_t chain = V_VOID;
    i = n - 1;
    for (val_t p = lams; vis_pair(p); p = vcdr(p), i--) {   /* the last clause first */
        val_t arm = gen(S_APPLY, l2(vcar(p), args));
        chain = i == n - 1 ? arm : iff(gen(S_GUARD_EQ, l2(idx, vfix(i))), arm, chain);
    }
    return lambda(args, l1(let1(idx, pick, l1(chain))));
}

/* ---- Entry ------------------------------------------------------------ */

/* ---- The CAS forms (2e-2): the calls the compiler built for them ---------- */

/* (with-assumptions ((v flag ...) ...) body ...):
 * (%with-assumptions (lambda () body ...) v FLAGS ...), FLAGS the clause's
 * flags as one fixnum; with no clause, ((lambda () body ...)). */
static val_t with_assumptions(val_t ops) {
    if (!vis_pair(ops) || !proper(ops) || !proper(vcar(ops))) return V_FALSE;
    val_t body = vcdr(ops);
    if (!vis_pair(body)) body = l1(V_VOID);
    val_t args = V_NIL;
    for (val_t cl = rev(vcar(ops)); vis_pair(cl); cl = vcdr(cl)) {
        val_t c = vcar(cl);
        if (!vis_pair(c)) continue;   /* skipped, as the compiler did */
        if (!proper(c)) return V_FALSE;
        uint32_t flags = 0;
        for (val_t a = vcdr(c); vis_pair(a); a = vcdr(a)) flags |= sx_assumption_flag(vcar(a));
        args = scm_cons(vcar(c), scm_cons(vfix((intptr_t)flags), args));
    }
    if (!vis_pair(args)) return gen(thunk(body), V_NIL);
    return gen(sym_intern_cstr("%with-assumptions"), scm_cons(thunk(body), args));
}

/* ---- Malformed forms --------------------------------------------------- */

/* The errors for a derived form that dv_lower cannot lower, or that
 * expand.c cannot expand: raised here, since the compiler no longer knows
 * these forms (piece 5, PR 4). The messages are the ones the compiler gave;
 * where it failed only by accident ("unbound variable: =>"), or accepted a
 * binder that is not an identifier, there is a message of its own. ops is
 * the form's operands as written (no syntax objects). */

static const char *nm(val_t head) { return sym_cstr(head); }

__attribute__((noreturn)) static void ill(val_t head) {
    scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "%s: ill-formed special form", nm(head));
}
__attribute__((noreturn)) static void one_receiver(val_t head) {
    scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "%s: a => clause takes one receiver", nm(head));
}

/* a list of symbols, or a symbol, or a list of symbols ending in one */
static bool formals_ok(val_t f) {
    for (; vis_pair(f); f = vcdr(f)) if (!vis_symbol(vcar(f))) return false;
    return vis_nil(f) || vis_symbol(f);
}
static void formal_names(val_t f, val_t *acc) {
    for (; vis_pair(f); f = vcdr(f)) *acc = scm_cons(vcar(f), *acc);
    if (vis_symbol(f)) *acc = scm_cons(f, *acc);
}

/* (test => f) and the like: a => clause of cond, case or guard. */
static void check_arrow(val_t head, val_t test, val_t body) {
    if (!vis_pair(body)) return;
    if (vcar(body) == S_ARROW && (len(body) != 2 || (head == S_GUARD && test == S_ELSE)))
        one_receiver(head);
    if (len(body) == 3 && vcar(vcdr(body)) == S_ARROW && test == S_ELSE)
        one_receiver(head);
    if (head != S_GUARD && head != S_CASE && len(body) != 3) {
        for (val_t p = vcdr(body); vis_pair(p); p = vcdr(p))
            if (vcar(p) == S_ARROW) one_receiver(head);
    }
}

static void check_clauses(val_t head, val_t clauses, bool datums) {
    for (val_t p = clauses; vis_pair(p); p = vcdr(p)) {
        val_t c = vcar(p);
        if (head == S_GUARD && vis_pair(c) && !vis_pair(vcdr(c)) && !vis_nil(vcdr(c))) {
            if (vcar(c) == S_ELSE) scm_raise(V_FALSE, "guard: malformed else clause");
            continue;   /* (test . x) is (test) */
        }
        if (head == S_GUARD && vis_pair(c) && !proper(c)) {   /* (test e ... . x) */
            for (val_t q = vcdr(c); vis_pair(q); q = vcdr(q))
                if (vcar(q) == S_ARROW) one_receiver(head);
            scm_raise(V_FALSE, "guard: malformed clause");
        }
        if (!vis_pair(c) || !proper(c)) {
            if (head == S_GUARD) scm_raise(V_FALSE, "guard: malformed clause");
            scm_raise(V_FALSE, "%s: malformed clause (not a proper list)", nm(head));
        }
        (void)datums;
        check_arrow(head, vcar(c), vcdr(c));
    }
}

/* ((v e) ...) of let and let*; a missing init or a list of bindings that
 * is not one is ill-formed, as the compiler had it. */
static void check_let_bindings(val_t head, val_t bl) {
    if (!vis_pair(bl) && !vis_nil(bl)) {
        if (head == S_LET) scm_raise(V_FALSE, "let: the bindings are not a proper list");
        ill(head);
    }
    if (!proper(bl)) {
        if (head == S_LET) scm_raise(V_FALSE, "let: the bindings are not a proper list");
        ill(head);
    }
    val_t vars = V_NIL;
    for (val_t p = bl; vis_pair(p); p = vcdr(p)) {
        val_t b = vcar(p);
        if (!vis_pair(b) || !proper(b) || len(b) < 2) ill(head);
        if (len(b) > 2 || !vis_symbol(vcar(b)))
            scm_raise(V_FALSE, "%s: a binding must be (variable init)", nm(head));
        vars = scm_cons(vcar(b), vars);
    }
    val_t d = head == S_LET ? duplicate_of(vars) : V_FALSE;
    if (d != V_FALSE) scm_raise(V_FALSE, "let: duplicate variable %s", sym_cstr(d));
}

static void check_values_bindings(val_t head, val_t bl) {
    if (!proper(bl)) ill(head);
    val_t vars = V_NIL;
    for (val_t p = bl; vis_pair(p); p = vcdr(p)) {
        val_t b = vcar(p);
        if (!vis_pair(b) || !proper(b) || len(b) != 2) ill(head);
        if (!formals_ok(vcar(b))) scm_raise(V_FALSE, "%s: a formal must be a symbol", nm(head));
        formal_names(vcar(b), &vars);
    }
    val_t d = head == S_LET_VALUES ? duplicate_of(vars) : V_FALSE;
    if (d != V_FALSE) scm_raise(V_FALSE, "let-values: duplicate variable %s", sym_cstr(d));
}

static void check_do(val_t ops) {
    if (len(ops) < 2) ill(S_DO);
    val_t specs = vcar(ops), term = vcar(vcdr(ops));
    if (!vis_pair(specs) && !vis_nil(specs)) scm_raise(V_FALSE, "do: the bindings are not a proper list");
    if (!proper(specs)) scm_raise(V_FALSE, "do: the bindings are not a proper list");
    if (!vis_pair(term)) ill(S_DO);
    val_t vars = V_NIL;
    for (val_t p = specs; vis_pair(p); p = vcdr(p)) {
        val_t s = vcar(p);
        if (!vis_pair(s) || len(s) < 2) ill(S_DO);
        if (!proper(s) || len(s) > 3 || !vis_symbol(vcar(s)))
            scm_raise(V_FALSE, "do: a binding must be (variable init) or (variable init step)");
        vars = scm_cons(vcar(s), vars);
    }
    val_t d = duplicate_of(vars);
    if (d != V_FALSE) scm_raise(V_FALSE, "do: duplicate variable %s", sym_cstr(d));
    if (!proper(term)) scm_raise(V_FALSE, "do: malformed result clause (not a proper list)");
}

void dv_malformed(val_t head, val_t ops) {
    if (!proper(ops))
        scm_raise(V_FALSE, "%s: malformed form (the operands are not a proper list)", nm(head));
    int n = len(ops);
    if (head == S_COND) {
        check_clauses(head, ops, false);
    } else if (head == S_CASE) {
        if (n < 1) ill(head);
        check_clauses(head, vcdr(ops), true);
    } else if (head == S_LET || head == S_LET_STAR) {
        if (n < 1 || (n < 2 && vis_symbol(vcar(ops)))) ill(head);   /* (let x), as the compiler had it */
        check_let_bindings(head, vcar(ops));
    } else if (head == S_LET_VALUES || head == S_LET_STAR_VALUES) {
        if (n < 1) ill(head);
        check_values_bindings(head, vcar(ops));
    } else if (head == S_RECEIVE) {
        if (n < 2) ill(head);
        if (!formals_ok(vcar(ops))) scm_raise(V_FALSE, "receive: a formal must be a symbol");
    } else if (head == S_CASE_LAMBDA) {
        scm_raise(V_FALSE, "case-lambda: each clause must be (formals body ...)");
    } else if (head == S_DO) {
        check_do(ops);
    } else if (head == S_WHEN || head == S_UNLESS || head == S_DELAY || head == S_DELAY_FORCE) {
        if (n < 1) ill(head);
    } else if (head == S_PARAMETERIZE) {
        if (n < 1) ill(head);
        val_t bl = vcar(ops);
        if ((!vis_pair(bl) && !vis_nil(bl)) || !proper(bl))
            scm_raise(V_FALSE, "parameterize: the bindings are not a proper list");
        for (val_t p = bl; vis_pair(p); p = vcdr(p))
            if (!vis_pair(vcar(p)) || !proper(vcar(p)) || len(vcar(p)) != 2) ill(head);
    } else if (head == S_GUARD) {
        if (n < 1 || !vis_pair(vcar(ops))) ill(head);
        val_t spec = vcar(ops);
        if (!vis_symbol(vcar(spec))) scm_raise(V_FALSE, "guard: the variable must be an identifier");
        if (!proper(spec)) scm_raise(V_FALSE, "guard: malformed clause");
        check_clauses(head, vcdr(spec), false);
    } else if (head == S_WITH_ASSUMPTIONS) {
        if (n < 1) scm_raise(V_FALSE, "with-assumptions: missing binding list");
        val_t cl = vcar(ops);
        if ((!vis_pair(cl) && !vis_nil(cl)) || !proper(cl))
            scm_raise(V_FALSE, "with-assumptions: the clauses are not a proper list");
        for (val_t p = cl; vis_pair(p); p = vcdr(p))
            if (vis_pair(vcar(p)) && (!proper(vcar(p)) || !vis_symbol(vcar(vcar(p)))))
                scm_raise(V_FALSE, "with-assumptions: a clause must be (variable flag ...)");
    }
    ill(head);   /* nothing more particular to say */
}

bool dv_is_derived(val_t head) {
    return head == S_COND || head == S_CASE || head == S_LET || head == S_LET_STAR ||
           head == S_LET_VALUES || head == S_LET_STAR_VALUES || head == S_RECEIVE ||
           head == S_CASE_LAMBDA || head == S_DO || head == S_WHEN || head == S_UNLESS ||
           head == S_DELAY || head == S_DELAY_FORCE || head == S_PARAMETERIZE ||
           head == S_GUARD || head == S_WITH_ASSUMPTIONS;
}

val_t dv_lower(val_t head, val_t ops, uint32_t src) {
    g_src = src;
    if (head == S_COND)          return proper(ops) ? cond_chain(ops) : V_FALSE;
    if (head == S_CASE)          return case_form(ops);
    if (head == S_LET)           return vis_pair(ops) && vis_symbol(vcar(ops)) ? V_FALSE : let_form(ops);
    if (head == S_LET_STAR)      return let_star(ops);
    if (head == S_LET_VALUES || head == S_LET_STAR_VALUES) return let_values(ops, head == S_LET_VALUES);
    if (head == S_RECEIVE)       return receive(ops);
    if (head == S_CASE_LAMBDA)   return case_lambda(ops);
    if (head == S_DO)            return do_form(ops);
    if (head == S_WHEN)          return when_form(ops, false);
    if (head == S_UNLESS)        return when_form(ops, true);
    if (head == S_DELAY)         return delay_form(ops, false);
    if (head == S_DELAY_FORCE)   return delay_form(ops, true);
    if (head == S_PARAMETERIZE)  return parameterize(ops);
    if (head == S_GUARD)         return guard(ops);
    if (head == S_WITH_ASSUMPTIONS) return with_assumptions(ops);
    return V_FALSE;
}
