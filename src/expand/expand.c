/*
 * The new expander, piece 2a (see expand.h and
 * docs/thoughts/expander-design-2026-12-27.md).
 *
 * Input: a datum as the reader makes it (source pairs carry lines). It is
 * wrapped as a syntax object with the top-level scope.
 *
 * Output: the same forms, with every local variable renamed to a fresh
 * uninterned symbol that prints as its source name, and every form's
 * operands expanded. Core form heads come out as the interned English
 * symbol, so the compiler's classify_head sees them whatever name or alias
 * the source used; a local named like a keyword is uninterned, so the
 * compiler cannot take it for the keyword. A free identifier comes out as
 * its symbol: a global, found by the compiler as now (step 1 turns these
 * into cells).
 *
 * Scopes are added lazily, as in Racket: adding a scope to a syntax object
 * records it in the object's ops, and taking the object apart (stx_list)
 * applies the ops to the children. So adding the body scope of a lambda
 * costs the same however large the body is.
 *
 * Macros (piece 2b): a syntax-rules macro is run here (rules.c). A use gets
 * two fresh scopes: an introduction scope, flipped on the output so that
 * only what the template introduced keeps it, and a use-site scope, kept,
 * which a body drops again from the names its definitions bind (Flatt,
 * section 4). A procedural macro (syntax-case) is run here too: its
 * procedure is evaluated when the macro is defined and called on each use.
 * A library or an (environment ...) has a scope of its own (env_scope).
 * The compiler expands no macro.
 *
 * Errors: where a form is malformed, it is passed through unexpanded (its
 * syntax stripped) and the compiler raises the error it raises today. The
 * expander itself raises only what only it can see (an ambiguous
 * identifier, no matching cond-expand clause).
 */

#include "expand.h"
#include "scope.h"
#include "internal.h"
#include "../symbol.h"
#include "../modules.h"
#include "../env.h"
#include "../gc.h"
#include "../eval.h"
#include "../builtins.h"
#include "../compiler.h"
#include "../compiler_internal.h"
#include "../curry_features.h"
#include "../lang_registry.h"
#include "../set.h"
#include "../record_type.h"
#include "../sx_pattern.h"
#include <stdio.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/* ---- The core forms -------------------------------------------------- */

typedef enum {
    K_QUOTE = 1, K_QUASIQUOTE, K_EXPRS, K_BEGIN, K_COND_EXPAND, K_INCLUDE, K_RAW,
    K_DEFINE, K_DEFINE_VALUES, K_DEFINED_P, K_SET, K_LAMBDA, K_LET, K_LET_STAR,
    K_LETREC, K_LET_VALUES, K_LET_STAR_VALUES, K_COND, K_CASE, K_DO,
    K_PARAMETERIZE, K_GUARD, K_RECEIVE, K_CASE_LAMBDA, K_DEFINE_RECORD_TYPE, K_DEFINE_SYNTAX,
    K_LET_SYNTAX, K_SYMBOLIC, K_WITH_ASSUMPTIONS, K_DEFINE_ALGEBRA,
    K_SYNTAX_CASE, K_SYNTAX, K_QUASISYNTAX, K_WITH_SYNTAX,
} Kind;

/* Every head classify_head (compiler_classic.c) treats as a special form,
 * and the syntax-case forms (2c), which this expander turns into calls and
 * which the compiler never sees. The binding of each name is its index
 * here, as a fixnum. K_EXPRS: every operand is an expression. K_RAW:
 * passed through as written. */
static const struct { val_t *sym; Kind k; } core_forms[] = {
    { &S_QUOTE, K_QUOTE }, { &S_QUASIQUOTE, K_QUASIQUOTE }, { &S_IF, K_EXPRS },
    { &S_BEGIN, K_BEGIN }, { &S_COND_EXPAND, K_COND_EXPAND },
    { &S_INCLUDE, K_INCLUDE }, { &S_INCLUDE_CI, K_INCLUDE },
    { &S_SYNTAX_ERROR, K_RAW }, { &S_DEFINE, K_DEFINE },
    { &S_DEFINE_VALUES, K_DEFINE_VALUES }, { &S_DEFINED_P, K_DEFINED_P },
    { &S_SET, K_SET }, { &S_LAMBDA, K_LAMBDA }, { &S_LET, K_LET },
    { &S_LET_STAR, K_LET_STAR }, { &S_LETREC, K_LETREC }, { &S_LETREC_STAR, K_LETREC },
    { &S_LET_VALUES, K_LET_VALUES }, { &S_LET_STAR_VALUES, K_LET_STAR_VALUES },
    { &S_AND, K_EXPRS }, { &S_OR, K_EXPRS }, { &S_COND, K_COND }, { &S_CASE, K_CASE },
    { &S_WHEN, K_EXPRS }, { &S_UNLESS, K_EXPRS }, { &S_DELAY, K_EXPRS },
    { &S_DELAY_FORCE, K_EXPRS }, { &S_DO, K_DO }, { &S_VALUES, K_EXPRS },
    { &S_APPLY, K_EXPRS }, { &S_CALL_WITH_VALUES, K_EXPRS },
    { &S_PARAMETERIZE, K_PARAMETERIZE }, { &S_GUARD, K_GUARD },
    { &S_WITH_EXCEPTION_HANDLER, K_EXPRS }, { &S_GUARD_WEH, K_EXPRS },
    { &S_GUARD_RERAISE, K_EXPRS }, { &S_GUARD_EQ, K_EXPRS }, { &S_GUARD_CALL_CC, K_EXPRS },
    { &S_RECEIVE, K_RECEIVE }, { &S_CASE_LAMBDA, K_CASE_LAMBDA },
    { &S_DEFINE_RECORD_TYPE, K_DEFINE_RECORD_TYPE },
    { &S_DEFINE_SYNTAX, K_DEFINE_SYNTAX }, { &S_LET_SYNTAX, K_LET_SYNTAX },
    { &S_LETREC_SYNTAX, K_LET_SYNTAX }, { &S_SYMBOLIC, K_SYMBOLIC },
    { &S_WITH_ASSUMPTIONS, K_WITH_ASSUMPTIONS }, { &S_DEFINE_RULE, K_RAW },
    { &S_DEFINE_RULESET, K_RAW }, { &S_DEFINE_ALGEBRA, K_DEFINE_ALGEBRA },
    { &S_IMPORT, K_RAW }, { &S_DEFINE_LIBRARY, K_RAW }, { &S_LIBRARY, K_RAW },
    { &S_SYNTAX_CASE, K_SYNTAX_CASE }, { &S_SYNTAX, K_SYNTAX },
    { &S_QUASISYNTAX, K_QUASISYNTAX }, { &S_WITH_SYNTAX, K_WITH_SYNTAX },
};
#define N_CORE ((int)(sizeof core_forms / sizeof core_forms[0]))

/* The top-level scope: the core forms are bound in it. Each top-level
 * environment (the global one, each library's) has a scope of its own
 * besides, which the forms compiled in it carry. A name no local binding
 * claims is looked up by name in the environment of its scope (2d, L1):
 * a macro there, a syntax-rules or procedural one, is this expander's
 * (env_binding); anything else is a variable, referred to by name. So a
 * library's macros are its environment's, and an import, which copies the
 * values (modules.c), brings macros as it brings procedures. Reached from
 * these statics, which the collector scans (curry's own image). */
static Scope    *g_top;
static ScopeSet *g_top_set;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;


/* syntax-case (2c): a pattern variable is bound as (g_pv_tag local . depth),
 * local holding its value when the clause runs. The procedures the output
 * calls are quoted into it, so they are reached whatever the environment
 * imports. */
static val_t g_pv_tag, g_p_match, g_p_build, g_p_build_direct, g_p_nomatch, g_p_list, g_p_wsfail;
/* 2d: a procedural transformer as an environment holds it (tagged_proc),
 * and "look in the environment" (g_env_tag,
 * a binding in a compile's own scope). */
static val_t g_env_tag;
static void init_syntax_case(void);

static int core_index(val_t sym) {
    for (int i = 0; i < N_CORE; i++) if (*core_forms[i].sym == sym) return i;
    return -1;
}

static void init_core(void) {
    g_top = scope_new();
    g_top_set = sset_add(sset_empty(), g_top);
    scope_set_root(g_top);
    for (int i = 0; i < N_CORE; i++)
        scope_bind(*core_forms[i].sym, g_top_set, vfix(i));
    /* Piece 3: an Akkadian or cuneiform form name is bound to the form, as
     * its English name is. (unquote, syntax-rules, call/cc, ... are not
     * core forms here: their names are still read by spelling.) */
    int n = lang_sf_count();
    for (int j = 0; j < n; j++) {
        val_t foreign, english;
        if (!lang_sf_at(j, &foreign, &english)) continue;
        int i = core_index(english);
        if (i >= 0) scope_bind(foreign, g_top_set, vfix(i));
    }
    init_syntax_case();
}

val_t expand_core_form_name(int i) {
    if (i < 0 || i >= N_CORE) return V_VOID;
    val_t s = *core_forms[i].sym;
    return sym_cstr(s)[0] == '%' ? V_FALSE : s;
}

/* The transformer of a form alias. The expander never calls it: it takes
 * the alias's binding (Syntax.xb), the form. Called as a procedure, it
 * gives (english . rest), a generated pair, so that neither a local
 * variable named english nor a program's definition of it (#557) takes
 * the form over (P1). */
static val_t prim_form_alias(int ac, val_t *av, void *ud) {
    (void)ac;
    val_t english = (val_t)(uintptr_t)ud;
    if (!vis_pair(av[0])) return av[0];
    return scm_cons_src(english, vcdr(av[0]),
                        PAIR_GENERATED | (uint32_t)PAIR_LINE(pair_src(av[0])));
}

/* The transformer of an alias of core form i. */
static val_t form_alias_transformer(int i) {
    val_t english = expand_core_form_name(i);
    Primitive *p = CURRY_NEW(Primitive);
    p->hdr.type = T_PRIMITIVE; p->hdr.flags = 0;
    p->name = sym_cstr(english);
    p->min_args = 1; p->max_args = 1;
    p->fn = prim_form_alias;
    p->ud = (void *)(uintptr_t)english;   /* an S_ symbol: always reached */
    return vptr(p);
}

/* The core form a form alias's transformer names, or -1. */
static int form_alias_index(val_t t) {
    if (!vis_prim(t) || as_prim(t)->fn != prim_form_alias) return -1;
    return core_index((val_t)(uintptr_t)as_prim(t)->ud);
}

/* The core form an identifier names, if it is one a name can stand for
 * (not a %-form), or -1. */
static int core_form_of(val_t b) {
    if (!vis_fixnum(b)) return -1;
    int i = (int)vunfix(b);
    return expand_core_form_name(i) == V_FALSE ? -1 : i;
}

/* (%form-alias 'name): the transformer of an alias of the core form name,
 * what a compiled (define-syntax my-if if) defines my-if with when it runs,
 * so that a run from the .scc cache has the alias too. */
static val_t prim_form_alias_of(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    int i = vis_symbol(av[0]) ? core_index(lang_translate(av[0])) : -1;
    if (i < 0 || expand_core_form_name(i) == V_FALSE)
        scm_raise(V_FALSE, "define-syntax: not the name of a core form");
    return form_alias_transformer(i);
}

val_t expand_form_alias(val_t name) {
    if (!vis_symbol(name)) return V_FALSE;
    val_t english = lang_translate(name);
    int i = core_index(english);
    if (i < 0 || expand_core_form_name(i) == V_FALSE) return V_FALSE;
    Syntax *syn = CURRY_NEW(Syntax);
    syn->hdr.type = T_SYNTAX; syn->hdr.flags = 0;
    syn->transformer = form_alias_transformer(i);
    syn->xb = vfix(i);
    return vptr(syn);
}

/* The scope of the top-level environment env, kept on the environment
 * (EnvFrame.xscope) so that the two are collected together. The first
 * thread to need it makes it; another that loses the race uses the
 * winner's. */
static Scope *env_scope(val_t env) {
    EnvFrame *f = as_env(env);
    Scope *sc = __atomic_load_n((Scope **)&f->xscope, __ATOMIC_ACQUIRE);
    if (sc) return sc;
    Scope *fresh = scope_new();
    fresh->env = env;
    void *expected = NULL;
    if (__atomic_compare_exchange_n(&f->xscope, &expected, (void *)fresh, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        /* The CAS is the store; no barrier after it, which would be a plain
         * store racing the atomic loads. The old value is NULL, so a
         * snapshot barrier has nothing to log. */
        return fresh;
    }
    return (Scope *)expected;
}

static val_t target_env(void) {
    val_t env = compiler_get_target_env();
    return env == V_VOID ? GLOBAL_ENV : env;
}

/* This compile's own scope (see expand_mark): the variables its forms
 * define are bound in it, so that its later forms see them as variables
 * before the definitions run. NULL outside a compile. */
static CURRY_THREAD_LOCAL Scope *g_unit;

/* How many bodies (of a lambda, a let ...) the form being expanded is in:
 * 0 at the top level. A define-syntax a macro wrote has none of a body's
 * scopes, so this, not its scopes, tells that it is in one. A compile
 * starts at 0 (expand_mark) and puts it back when it ends, raise or not
 * (expand_done). */
static CURRY_THREAD_LOCAL int g_body_depth;
/* The body depth of the transformer expression being expanded, or -1: a
 * define-syntax in a begin at that depth is local to the begin, as in a
 * body (#1042). A compile within it (expand_mark) starts afresh. */
static CURRY_THREAD_LOCAL int g_xform_depth = -1;

/* The scopes of a top-level form compiled now. */
static ScopeSet *top_set(void) {
    ScopeSet *set = sset_add(g_top_set, env_scope(target_env()));
    return g_unit ? sset_add(set, g_unit) : set;
}

/* ---- Syntax objects: lazy scopes ------------------------------------- */

static StxOps *ops_append(StxOps *a, StxOps *b) {   /* a, then b */
    uint32_t na = a ? a->n : 0, nb = b ? b->n : 0;
    if (nb == 0) return a;
    if (na == 0) return b;
    StxOps *r = (StxOps *)gc_alloc(sizeof(StxOps) + (size_t)(na + nb) * sizeof(StxOp));
    r->n = na + nb;
    memcpy(r->op, a->op, na * sizeof(StxOp));
    memcpy(r->op + na, b->op, nb * sizeof(StxOp));
    return r;
}

static ScopeSet *ops_apply(ScopeSet *set, const StxOps *o) {
    if (o)
        for (uint32_t i = 0; i < o->n; i++)
            set = o->op[i].flip ? sset_flip(set, o->op[i].sc) : sset_add(set, o->op[i].sc);
    return set;
}

static bool compound(val_t d) { return vis_pair(d) || vis_vector(d); }

/* A scope of a local binding form (lambda, let, a body, a syntax-case
 * clause ...). A syntax template drops those made since g_prune_lo: they
 * are the bindings of the transformer's own code, which its output must
 * not carry (Racket's quote-syntax does the same). Those made before (an
 * enclosing body's, for a macro defined in it) stay, so the output can
 * name the body's variables. */
static Scope *binder_scope(void) {
    Scope *sc = scope_new();
    sc->binder = true;
    return sc;
}
static CURRY_THREAD_LOCAL uint64_t g_prune_lo;

/* Whether set holds a scope of a local binding form: an identifier in a
 * body, not at the top level. */
static bool has_binder_scope(const ScopeSet *set) {
    for (const ScopeSet *p = set; p && p->n; p = p->rest)
        if (p->sc->binder) return true;
    return false;
}


/* A syntax object is "mixed" (STX_MIXED) when its datum holds syntax
 * objects the expander put there; a datum as read holds none. Only a mixed
 * object needs pending scope changes (they are for the syntax objects
 * inside) or a walk to strip it: a pure one strips to its datum at once,
 * which also keeps a circular quoted literal from being walked. */
static bool is_mixed(const Stx *s) { return (s->hdr.flags & STX_MIXED) != 0; }

static val_t mk(val_t datum, ScopeSet *set, uint32_t src, StxOps *ops, bool mixed) {
    mixed = mixed && compound(datum);
    val_t v = stx_make_ops(datum, set, src, mixed ? ops : NULL);
    if (mixed) as_stx(v)->hdr.flags |= STX_MIXED;
    return v;
}

/* v (a syntax object) with sc added, or flipped. */
static val_t stx_scope(val_t v, Scope *sc, bool flip) {
    Stx *s = as_stx(v);
    ScopeSet *set = flip ? sset_flip(s->scopes, sc) : sset_add(s->scopes, sc);
    StxOps *ops = NULL;
    if (is_mixed(s)) {
        StxOps *one = (StxOps *)gc_alloc(sizeof(StxOps) + sizeof(StxOp));
        one->n = 1; one->op[0].sc = sc; one->op[0].flip = flip;
        ops = ops_append(s->ops, one);
    }
    return mk(s->datum, set, s->src, ops, is_mixed(s));
}

static val_t rev(val_t l) {
    val_t r = V_NIL;
    for (; vis_pair(l); l = vcdr(l)) r = scm_cons(vcar(l), r);
    return r;
}

/* A list of syntax objects, each with sc added. */
static val_t list_scope(val_t l, Scope *sc) {
    val_t r = V_NIL;
    for (; vis_pair(l); l = vcdr(l)) r = scm_cons(stx_scope(vcar(l), sc, false), r);
    return rev(r);
}

/* Scopes added in turn to the parts of a sequential binding form (let*,
 * let*-values): part k gets the first k, met as k grows. Adding each new
 * scope to every later part would cost O(n^2) for n bindings. Parts with
 * the same starting set (all of one form's, unless a macro made them) share
 * one running set, so each costs O(1). */
typedef struct {
    Scope   **sc;
    uint32_t  n, cap;
    ScopeSet *base, *set;   /* set = base with sc[0..k) */
    uint32_t  k;
} Adds;

static void adds_push(Adds *a, Scope *sc) {
    if (a->n == a->cap) {
        uint32_t cap = a->cap ? a->cap * 2 : 8;
        Scope **ns = (Scope **)gc_alloc((size_t)cap * sizeof(Scope *));
        if (a->n) memcpy(ns, a->sc, a->n * sizeof(Scope *));
        a->sc = ns;
        a->cap = cap;
    }
    a->sc[a->n++] = sc;
}

static val_t adds_apply(Adds *a, val_t v) {
    if (a->n == 0) return v;
    Stx *s = as_stx(v);
    if (is_mixed(s)) {   /* its parts need the scopes too: one by one */
        for (uint32_t i = 0; i < a->n; i++) v = stx_scope(v, a->sc[i], false);
        return v;
    }
    if (s->scopes != a->base) { a->base = s->scopes; a->set = s->scopes; a->k = 0; }
    while (a->k < a->n) a->set = sset_add(a->set, a->sc[a->k++]);
    return mk(s->datum, a->set, s->src, NULL, false);
}

static val_t adds_list(Adds *a, val_t l) {
    val_t r = V_NIL;
    for (; vis_pair(l); l = vcdr(l)) r = scm_cons(adds_apply(a, vcar(l)), r);
    return rev(r);
}

/* The syntax object for x, a part of p's datum. */
static val_t child(val_t x, const Stx *p, uint32_t src) {
    if (vis_stx(x)) {
        if (!p->ops) return x;
        Stx *c = as_stx(x);
        return mk(c->datum, ops_apply(c->scopes, p->ops), c->src, ops_append(c->ops, p->ops), is_mixed(c));
    }
    uint32_t s = pair_src(x);
    return mk(x, p->scopes, s ? s : src, p->ops, is_mixed(p));
}

/* The elements of v (a syntax object whose datum is a pair), as a fresh
 * list of syntax objects. *tail: the syntax of a dotted tail, or V_NIL. */
static val_t stx_list(val_t v, val_t *tail) {
    const Stx *ctx = as_stx(v);
    val_t d = ctx->datum, r = V_NIL;
    uint32_t src = ctx->src;
    val_t slow = d;   /* a circular list in code is an error, not a hang */
    bool step = false;
    val_t entered = V_FALSE;   /* list datums entered through syntax objects, past a few */
    int nentered = 0;
    for (;;) {
        while (vis_pair(d)) {
            uint32_t s = pair_src(d);
            if (s) src = s;
            r = scm_cons(child(vcar(d), ctx, src), r);
            d = vcdr(d);
            if (step) slow = vcdr(slow);   /* half d's speed: they meet on a cycle */
            step = !step;
            if (d == slow && vis_pair(d)) scm_raise(V_FALSE, "a form is a circular list");
        }
        if (vis_nil(d)) { *tail = V_NIL; break; }
        val_t w = child(d, ctx, src);
        if (vis_pair(as_stx(w)->datum)) {   /* a list continued in a syntax object */
            ctx = as_stx(w);
            d = ctx->datum;
            slow = d; step = false;
            /* the list may come back here through syntax objects; the
             * check above only sees cycles within one datum */
            if (++nentered > 16) {
                if (entered == V_FALSE) entered = hash_make(SET_CMP_EQ);
                if (hash_has(entered, d)) scm_raise(V_FALSE, "a form is a circular list");
                hash_set(entered, d, V_TRUE);
            }
            continue;
        }
        if (vis_nil(as_stx(w)->datum)) { *tail = V_NIL; break; }
        *tail = w;
        break;
    }
    return rev(r);
}

static bool is_list_stx(val_t v) { return vis_stx(v) && vis_pair(as_stx(v)->datum); }
static bool is_id(val_t v) { return stx_is_identifier(v); }
static val_t id_sym(val_t v) { return as_stx(v)->datum; }

val_t ex_mk(val_t datum, ScopeSet *set, uint32_t src, StxOps *ops, bool mixed) {
    return mk(datum, set, src, ops, mixed);
}
val_t ex_child(val_t x, const Stx *p, uint32_t src) { return child(x, p, src); }
val_t ex_stx_list(val_t v, val_t *tail) { return stx_list(v, tail); }
val_t ex_scope(val_t v, Scope *sc, bool flip) { return stx_scope(v, sc, flip); }

/* ---- syntax->datum ---------------------------------------------------- */

/* has_stx for data from anywhere (a transformer's result, a value given to
 * syntax-case at run time), which may share structure or be circular
 * under a quote: each pair and vector is visited once. */
/* With big, the whole of x is walked (each node once), and *big says
 * whether it took more than the budget: only then may it hold a cycle. */
static bool has_stx_any_big(val_t x, bool *big) {
    val_t seen = V_FALSE, todo = scm_cons(x, V_NIL);
    long budget = 4096;   /* small data: no table */
    bool found = false;
    if (big) *big = false;
    while (vis_pair(todo)) {
        val_t n = vcar(todo);
        todo = vcdr(todo);
        for (;;) {
            if (vis_stx(n)) {
                if (!big) return true;
                found = true;
                break;
            }
            if (!vis_pair(n) && !vis_vector(n)) break;
            if (--budget < 0) {
                if (big) *big = true;
                if (seen == V_FALSE) seen = hash_make(SET_CMP_EQ);
                if (hash_has(seen, n)) break;
                hash_set(seen, n, V_TRUE);
            }
            if (vis_vector(n)) {
                Vector *vec = as_vec(n);
                for (uint32_t i = 0; i < vec->len; i++) todo = scm_cons(vec->data[i], todo);
                break;
            }
            todo = scm_cons(vcar(n), todo);
            n = vcdr(n);
        }
    }
    return found;
}

static bool has_stx_any(val_t x) { return has_stx_any_big(x, NULL); }

/* Data with syntax objects in it, which the syntax walks take apart: a
 * cycle there would be walked for ever. Data the whole walk above covered
 * within its budget has none; only large or shared data gets the exact
 * check. */
static bool mixed_checked(val_t x, const char *what) {
    bool big;
    bool mixed = has_stx_any_big(x, &big);
    if (mixed && big) compiler_check_finite_datum(x, what);
    return mixed;
}

/* x without its syntax objects. A part with none is returned as it is, so
 * nothing is copied that need not be. Past a budget of pairs and vectors,
 * each one's result is remembered in *memo, so shared data is walked once
 * and stays shared (#1002); small data needs no table. */
typedef struct { val_t memo; long budget; } StripCtx;

static val_t strip_rec(val_t x, StripCtx *c) {
    check_c_stack_depth("expand");
    while (vis_stx(x)) {
        if (!is_mixed(as_stx(x))) return as_stx(x)->datum;
        x = as_stx(x)->datum;
    }
    if (!vis_pair(x) && !vis_vector(x)) return x;
    if (c->memo != V_FALSE) {
        val_t done = hash_ref(c->memo, x, V_VOID);
        if (done != V_VOID) return done;
    } else if (--c->budget < 0) {
        c->memo = hash_make(SET_CMP_EQ);
    }
    val_t key = x, r = x;
    if (vis_vector(x)) {
        Vector *vec = as_vec(x);
        Vector *nv = NULL;
        for (uint32_t i = 0; i < vec->len; i++) {
            val_t e = strip_rec(vec->data[i], c);
            if (e != vec->data[i] && !nv) {
                nv = CURRY_NEW_FLEX(Vector, vec->len);
                nv->hdr.type = T_VECTOR; nv->hdr.flags = 0; nv->len = vec->len;
                for (uint32_t k = 0; k < vec->len; k++) nv->data[k] = vec->data[k];
            }
            if (nv) gc_wb_slot(&nv->data[i], e);
        }
        if (nv) r = vptr(nv);
    } else {
        /* a pair: the spine in a loop, each pair's source kept */
        val_t cars = V_NIL, cells = V_NIL;
        bool changed = false, first = true;
        while (vis_pair(x)) {
            if ((x != key || !first) && c->memo != V_FALSE && hash_has(c->memo, x)) break;   /* a shared tail */
            if (x == key && !first) scm_raise(V_FALSE, "syntax->datum: a circular list");
            first = false;
            val_t a = strip_rec(vcar(x), c);
            if (a != vcar(x)) changed = true;
            cars = scm_cons(a, cars);
            cells = scm_cons(x, cells);
            x = vcdr(x);
            if (vis_stx(x)) break;   /* the rest is stripped as a whole, below */
        }
        val_t out = strip_rec(x, c);
        if (out != x) changed = true;
        if (changed) {
            for (; vis_pair(cars); cars = vcdr(cars), cells = vcdr(cells)) {
                out = scm_cons_src(vcar(cars), out, pair_src(vcar(cells)));
                if (c->memo != V_FALSE) hash_set(c->memo, vcar(cells), out);
            }
            r = out;
        } else if (c->memo != V_FALSE) {
            for (; vis_pair(cells); cells = vcdr(cells)) hash_set(c->memo, vcar(cells), vcar(cells));
        }
    }
    if (c->memo != V_FALSE) hash_set(c->memo, key, r);
    return r;
}

static val_t strip_raw(val_t x) {
    StripCtx c = { V_FALSE, 4096 };
    return strip_rec(x, &c);
}

static val_t strip(val_t v) { return strip_raw(v); }
val_t ex_strip(val_t v) { return strip_raw(v); }

static val_t resolve(val_t id);

/* What the compiler reads itself: a form passed through raw (define-rule,
 * import ...), or an alias's procedural transformer expression.
 * A local of the context must still be reachable from it (#361), but the
 * local has been renamed. So the locals it names outside quoted data are
 * found first, and every occurrence of those, pattern and template alike
 * (so pattern variables still match), becomes the renamed symbol. A name
 * that appears only quoted stays as written.
 *
 * Read data (a pure syntax object) has one scope set throughout, so it is
 * walked as raw data, each pair once (a shared structure stays linear, a
 * circular one ends), and with no local to rename it is returned as it
 * is, its sharing kept. */
static bool memq_(val_t l, val_t x) {
    for (; vis_pair(l); l = vcdr(l)) if (vcar(l) == x) return true;
    return false;
}

/* The local the symbol names with these scopes (a renamed variable), or
 * V_FALSE. */
static val_t local_of(val_t sym, const ScopeSet *set) {
    val_t b;
    if (scope_resolve(sym, set, &b) != RESOLVE_OK || b == g_env_tag) return V_FALSE;
    return vis_symbol(b) && !sym_is_interned(b) ? b : V_FALSE;
}

static void used_raw(val_t x, const ScopeSet *set, val_t *found, val_t seen) {
    check_c_stack_depth("expand");
    for (;;) {
        if (vis_symbol(x)) {
            val_t b = local_of(x, set);
            if (b != V_FALSE && !memq_(*found, b)) *found = scm_cons(b, *found);
            return;
        }
        if (vis_stx(x)) {   /* only inside a mixed object */
            Stx *s = as_stx(x);
            used_raw(s->datum, s->scopes, found, seen);
            return;
        }
        if (vis_vector(x)) {
            if (hash_has(seen, x)) return;
            hash_set(seen, x, V_TRUE);
            Vector *vec = as_vec(x);
            for (uint32_t i = 0; i < vec->len; i++) used_raw(vec->data[i], set, found, seen);
            return;
        }
        if (!vis_pair(x) || hash_has(seen, x)) return;
        hash_set(seen, x, V_TRUE);
        if (vcar(x) == S_QUOTE) return;
        used_raw(vcar(x), set, found, seen);
        x = vcdr(x);
    }
}

/* quotes: rename inside quoted data too (a transformer, whose pattern
 * variables may be used quoted in a template); not for a macro use's
 * operands, whose quoted data is data. */
static val_t rename_raw(val_t x, const ScopeSet *set, val_t found, val_t memo, bool quotes) {
    check_c_stack_depth("expand");
    if (vis_symbol(x)) {
        val_t b = local_of(x, set);
        return b != V_FALSE && memq_(found, b) ? b : x;
    }
    if (vis_stx(x)) return rename_raw(as_stx(x)->datum, as_stx(x)->scopes, found, memo, quotes);
    if (!vis_pair(x) && !vis_vector(x)) return x;
    val_t done = hash_ref(memo, x, V_FALSE);
    if (done == V_VOID) scm_raise(V_FALSE, "a form is a circular list");
    if (done != V_FALSE) return done;
    hash_set(memo, x, V_VOID);   /* in progress */
    val_t out;
    if (vis_vector(x)) {
        Vector *vec = as_vec(x);
        Vector *nv = CURRY_NEW_FLEX(Vector, vec->len);
        nv->hdr.type = T_VECTOR; nv->hdr.flags = 0; nv->len = vec->len;
        for (uint32_t i = 0; i < vec->len; i++) nv->data[i] = rename_raw(vec->data[i], set, found, memo, quotes);
        out = vptr(nv);
    } else if (!quotes && vcar(x) == S_QUOTE) {
        out = x;
    } else {
        val_t a = rename_raw(vcar(x), set, found, memo, quotes);
        out = scm_cons_src(a, rename_raw(vcdr(x), set, found, memo, quotes), pair_src(x));
    }
    hash_set(memo, x, out);
    return out;
}

static val_t rename_locals(val_t v, bool quotes) {
    Stx *s = as_stx(v);
    val_t found = V_NIL;
    used_raw(s->datum, s->scopes, &found, hash_make(SET_CMP_EQ));
    if (vis_nil(found)) return strip(v);
    return rename_raw(s->datum, s->scopes, found, hash_make(SET_CMP_EQ), quotes);
}

/* A macro use's operands, or a form the compiler reads itself. */
static val_t strip_locals(val_t v) { return rename_locals(v, false); }
/* A macro transformer. */
static val_t strip_transformer(val_t v) { return rename_locals(v, true); }

/* ---- Output lists ------------------------------------------------------ */

typedef struct { val_t rev; } Out;   /* reversed (value . src) */

static void out_add(Out *o, val_t v, uint32_t src) {
    o->rev = scm_cons(scm_cons(v, vfix(src)), o->rev);
}
static uint32_t src_of(val_t stx) { return vis_stx(stx) ? as_stx(stx)->src : 0; }
static void out_stx(Out *o, val_t v, val_t from) { out_add(o, v, src_of(from)); }
static val_t out_done(Out *o, val_t tail) {
    val_t r = tail;
    for (val_t p = o->rev; vis_pair(p); p = vcdr(p))
        r = scm_cons_src(vcar(vcar(p)), r, (uint32_t)vunfix(vcdr(vcar(p))));
    return r;
}

/* ---- Bindings ----------------------------------------------------------- */

/* What id refers to: a fixnum (a core form), an uninterned symbol (a local),
 * an interned symbol (a global, bound or not), or (syntax-rules . macro). */
static val_t env_binding(val_t id);

static val_t resolve(val_t id) {
    Stx *s = as_stx(id);
    val_t b;
    switch (scope_resolve(s->datum, s->scopes, &b)) {
    case RESOLVE_OK:        return b == g_env_tag ? env_binding(id) : b;
    case RESOLVE_AMBIGUOUS: scm_raise(V_FALSE, "%s: the identifier is ambiguous here",
                                      sym_cstr(s->datum));
    default:                return env_binding(id);
    }
}
val_t ex_resolve(val_t id) { return resolve(id); }

/* MacroB, what a (syntax-rules . #<cptr>) binding points to: internal.h. */

static bool is_sr_raw(val_t b) { return vis_pair(b) && vcar(b) == S_SYNTAX_RULES; }
static MacroB *mb_of(val_t b) { return (MacroB *)as_cptr(vcdr(b))->ptr; }

static bool is_sr(val_t b) { return is_sr_raw(b); }

static bool is_pvar(val_t b) { return vis_pair(b) && vcar(b) == g_pv_tag; }
static val_t pvar_local(val_t b) { return vcar(vcdr(b)); }
static uint32_t pvar_depth(val_t b) { return (uint32_t)vunfix(vcdr(vcdr(b))); }

/* As resolve, for the head of a form: a form whose name a definition took
 * over (#557) is that name. Its Akkadian name is still the form (P1). */
static val_t resolve_head(val_t id) {
    val_t b = resolve(id);
    /* #557: what the environment holds under that name, a macro (an import
     * of (scheme case-lambda), say) or a variable. Whether a definition
     * hid the form is asked of the identifier's own environment, as
     * env_binding looks there: a library's template that names its import
     * of case-lambda was read with the program's (#1043). */
    if (vis_fixnum(b)) {
        const Scope *home = as_stx(id)->scopes->env;
        bool hidden = home && home->env != V_FALSE && home != env_scope(target_env())
                    ? compiler_form_hidden_in(home->env, id_sym(id))
                    : compiler_form_hidden(id_sym(id));
        if (hidden) return env_binding(id);
    }
    return b;
}

/* The variable id names in the output: a keyword's own name if it is one. */
static val_t var_of(val_t id) {
    val_t b = resolve(id);
    if (is_pvar(b))
        scm_raise(V_FALSE, "syntax-case: the pattern variable %s is used outside a syntax template",
                  sym_cstr(id_sym(id)));
    if (vis_pair(b) || vis_fixnum(b)) return id_sym(id);
    return b;
}

/* Binds id (already carrying the new scope) to a fresh local; the symbol. */
static val_t bind_local(val_t id) {
    Symbol *sy = as_sym(id_sym(id));
    val_t u = sym_make_uninterned(sy->data, sy->len);
    __atomic_fetch_or(&as_sym(u)->hdr.flags, SYM_RENAMED, __ATOMIC_RELAXED);   /* the .scc can keep it */
    scope_bind(id_sym(id), as_stx(id)->scopes, u);
    return u;
}

/* Binds id to the global or compiler-handled name it is written as. */
static void bind_plain(val_t id) {
    scope_bind(id_sym(id), as_stx(id)->scopes, id_sym(id));
}

/* Binds id to the macro spec (its transformer, as syntax) defines, bound
 * as (syntax-rules . macro), whether the macro is syntax-rules or a
 * procedure. In a body a macro shadows a core form of its name. */
static val_t expand_expr(val_t v);
static val_t quoted(val_t x);

static int core_of(val_t v);
static int list_len(val_t l);
static val_t nth(val_t l, int i);

/* The commonest procedural macro, (lambda (x) (syntax-case x lits clause
 * ...)) where nothing else names x, never sees its input but through
 * syntax-case, and a clause whose body is only #'template returns straight
 * to this expander. Such a transformer is given its input as syntax, and
 * those clauses give theirs as syntax: neither is unwrapped into lists
 * (ex_unwrap) only to be wrapped again. Its procedure is called this way
 * only by expand_use (g_direct). */
/* A quoted constant in the code may be circular, or merely large: past
 * *budget nodes the answer is yes, which only costs the direct path. */
static bool names_sym(val_t x, val_t sym, long *budget) {
    check_c_stack_depth("expand");
    for (;;) {
        if (--*budget < 0) return true;
        if (vis_stx(x)) x = as_stx(x)->datum;   /* only its own symbols count */
        if (vis_symbol(x)) return x == sym;
        if (vis_vector(x)) {
            Vector *vec = as_vec(x);
            for (uint32_t i = 0; i < vec->len; i++) if (names_sym(vec->data[i], sym, budget)) return true;
            return false;
        }
        if (!vis_pair(x)) return false;
        if (names_sym(vcar(x), sym, budget)) return true;
        x = vcdr(x);
    }
}

static Kind kind_of(val_t v) { int c = core_of(v); return c < 0 ? (Kind)-1 : core_forms[c].k; }

static bool direct_spec(val_t spec) {
    if (kind_of(spec) != K_LAMBDA) return false;
    val_t t, items = stx_list(spec, &t);
    if (!vis_nil(t) || list_len(items) != 3) return false;
    val_t fs = nth(items, 1);
    if (!is_list_stx(fs)) return false;
    val_t ft, fl = stx_list(fs, &ft);
    if (!vis_nil(ft) || list_len(fl) != 1 || !is_id(vcar(fl))) return false;
    val_t body = nth(items, 2);
    if (kind_of(body) != K_SYNTAX_CASE) return false;
    val_t bt, bl = stx_list(body, &bt);
    if (!vis_nil(bt) || list_len(bl) < 3) return false;
    val_t subj = nth(bl, 1), x = vcar(fl);
    if (!is_id(subj) || id_sym(subj) != id_sym(x)) return false;
    /* the literals and clauses: x is not named there (by its symbol, so
     * also not by a binder of the same name: kept simple) */
    long budget = 100000;
    return !names_sym(vcdr(vcdr(bl)), id_sym(x), &budget);
}

/* The macro whose spec is being expanded, when its syntax-case is to give
 * syntax from its #' clause bodies; taken by the first syntax-case. */
static CURRY_THREAD_LOCAL MacroB *g_tail_for;
/* The macro whose transformer last returned its input, and how many times
 * in a row (expand_use, #992). */
static CURRY_THREAD_LOCAL const MacroB *g_same_mb;
static CURRY_THREAD_LOCAL unsigned g_same_n;
/* The macro expand_use is running the procedure of, directly. */
static CURRY_THREAD_LOCAL MacroB *g_direct;

/* The macro a (syntax-rules ...) expression's value is (expand_rules_expr), or
 * NULL. */
static MacroB *rules_of(val_t v) {
    return vis_cptr(v) && as_cptr(v)->hdr.flags == XCPTR_MACRO ? (MacroB *)as_cptr(v)->ptr : NULL;
}

/* What spec, a transformer that is not syntax-rules, evaluates to, now
 * (implicit phasing, E3), into mb->proc; an error it raises is raised now,
 * as the compiler does; so is a value that is neither a procedure nor a
 * syntax-rules macro. */
static bool eval_transformer(MacroB *mb, val_t spec) {
    uint64_t lo = g_prune_lo;
    g_prune_lo = scope_next_id();
    val_t out = V_VOID;
    ExnHandler h;
    bool raised = false;
    mb->direct = direct_spec(spec);
    MacroB *tail0 = g_tail_for;
    g_tail_for = mb->direct ? mb : NULL;
    int xform0 = g_xform_depth;
    g_xform_depth = g_body_depth;
    SCM_PROTECT(h, out = expand_expr(spec), raised = true);
    g_xform_depth = xform0;
    g_tail_for = tail0;
    g_prune_lo = lo;
    if (raised) scm_raise_val(h.exn);
    val_t val = compile_time_eval(out);
    MacroB *rules = rules_of(val);
    if (rules) {   /* (begin (side-effect) (syntax-rules ...)), say */
        mb->m = rules->m;
        mb->direct = false;
        mb->out = out;
        return true;
    }
    /* nothing else takes a transformer: an error at the definition, not
     * at the first use, and the expression is not evaluated again */
    if (!(vis_proc(val) || vis_bcclosure(val) || vis_param(val)))
        scm_raise(V_FALSE, "define-syntax: the transformer is not a procedure");
    mb->proc = val;
    mb->out = out;
    return true;
}

/* spec names a macro: the binding it has. */
static val_t macro_alias(val_t spec) {
    if (!is_id(spec)) return V_FALSE;
    val_t b = resolve_head(spec);   /* a form's name a macro took over: that macro */
    return is_sr_raw(b) ? b : V_FALSE;
}


static MacroB *new_macro(val_t name, ScopeSet *def_set) {
    MacroB *mb = CURRY_NEW(MacroB);
    mb->m = NULL;
    mb->proc = V_FALSE;
    mb->direct = false;
    mb->def_set = def_set;
    mb->name = name;
    mb->out = V_FALSE;
    return mb;
}

static val_t cptr_of(void *p, uint32_t kind);

static val_t macro_binding(MacroB *mb) {
    return scm_cons(S_SYNTAX_RULES, cptr_of(mb, XCPTR_MACRO));
}

/* The binding the macro spec defines, for id. */
static val_t macro_of_spec(val_t id, val_t spec) {
    val_t b = macro_alias(spec);
    if (b != V_FALSE) return b;
    /* a core form's name, (define-syntax my-if if): the form itself, as
     * an Akkadian name of it is bound */
    if (is_id(spec) && core_form_of(resolve_head(spec)) >= 0) return resolve_head(spec);
    MacroB *mb = new_macro(id_sym(id), as_stx(id)->scopes);
    mb->m = sr_parse(spec, id_sym(id));
    if (!mb->m) eval_transformer(mb, spec);   /* or it raises */
    return macro_binding(mb);
}

static void bind_macro(val_t id, val_t spec) {
    scope_bind(id_sym(id), as_stx(id)->scopes, macro_of_spec(id, spec));
}

/* The identifier for sym at the top level of the environment compiled in. */
static val_t top_id(val_t sym, uint32_t src) { return mk(sym, top_set(), src, NULL, false); }

/* The transformers this expander evaluated, for the compiler: it gets each
 * as written (a top-level one is evaluated again when the code runs, so
 * that a run from the .scc cache has the macro too), and its compile-time
 * evaluation takes the procedure made here instead of evaluating the
 * expression a second time. Keyed by the output datum, taken once; the
 * keys a compile did not take are dropped when it ends (expand_done). */
static val_t g_pre = V_FALSE;   /* datum -> procedure */
static pthread_mutex_t g_pre_lock = PTHREAD_MUTEX_INITIALIZER;
static CURRY_THREAD_LOCAL val_t *g_pre_keys;   /* this thread's, kept alive by g_pre */
static CURRY_THREAD_LOCAL size_t g_pre_n, g_pre_cap;

static void pre_record(val_t datum, val_t proc) {
    if (g_pre_n == g_pre_cap) {
        size_t cap = g_pre_cap ? g_pre_cap * 2 : 16;
        val_t *nk = (val_t *)realloc(g_pre_keys, cap * sizeof(val_t));
        if (!nk) return;   /* evaluated again: no worse than before */
        g_pre_keys = nk;
        g_pre_cap = cap;
    }
    pthread_mutex_lock(&g_pre_lock);
    if (g_pre == V_FALSE) g_pre = hash_make(SET_CMP_EQ);
    hash_set(g_pre, datum, proc);
    pthread_mutex_unlock(&g_pre_lock);
    g_pre_keys[g_pre_n++] = datum;
}

/* Only this thread's keys: a key another thread recorded stays its own. */
bool expand_take_transformer(val_t expr, val_t *out) {
    if (g_pre == V_FALSE) return false;
    /* its slots are cleared: the buffer is not seen by the collector, so a
     * key no longer in the table must not stay in it */
    bool mine = false;
    for (size_t i = 0; i < g_pre_n; i++)
        if (g_pre_keys[i] == expr) { g_pre_keys[i] = V_FALSE; mine = true; }
    if (!mine) return false;
    pthread_mutex_lock(&g_pre_lock);
    val_t v = hash_ref(g_pre, expr, V_VOID);
    if (v != V_VOID) hash_delete(g_pre, expr);
    pthread_mutex_unlock(&g_pre_lock);
    if (v == V_VOID) return false;
    *out = v;
    return true;
}

ExpandMark expand_mark(void) {
    ExpandMark m = { g_pre_n, g_direct, g_unit, NULL, g_body_depth, g_xform_depth };
    g_direct = NULL;
    g_body_depth = 0;
    g_xform_depth = -1;
    pthread_once(&g_once, init_core);
    g_unit = scope_new();
    m.unit = g_unit;   /* kept alive by the caller's mark, on its stack */
    return m;
}

void expand_done(ExpandMark mark) {
    g_body_depth = mark.depth;
    g_xform_depth = mark.xform;
    g_direct = (MacroB *)mark.direct;
    g_unit = (Scope *)mark.prev_unit;
    if (g_pre_n <= mark.n) return;
    pthread_mutex_lock(&g_pre_lock);
    for (size_t i = mark.n; i < g_pre_n; i++)
        if (g_pre_keys[i] != V_FALSE) hash_delete(g_pre, g_pre_keys[i]);
    pthread_mutex_unlock(&g_pre_lock);
    g_pre_n = mark.n;
}

static val_t list2(val_t a, val_t b);
static val_t list3(val_t a, val_t b, val_t c);

/* A procedural transformer as an environment holds it: a primitive whose
 * data is the procedure, the environment it was defined in, and whether it
 * is direct. The compiler gets (%transformer <proc's expression, expanded>
 * 'env 'direct) for it, so the procedure made again when the code runs (or
 * from the .scc cache) is this expander's. Called as a procedure on a
 * form, the primitive expands the form here. */
typedef struct { val_t proc, env; bool direct; } XProc;

static val_t xt_call(int ac, val_t *av, void *ud);

static val_t tagged_proc(val_t proc, val_t env, bool direct) {
    XProc *x = CURRY_NEW(XProc);
    x->proc = proc; x->env = env; x->direct = direct;
    Primitive *p = CURRY_NEW(Primitive);
    p->hdr.type = T_PRIMITIVE; p->hdr.flags = 0;
    p->name = "macro"; p->min_args = 1; p->max_args = 1;
    p->fn = xt_call; p->ud = x;
    return vptr(p);
}
static XProc *tagged_of(val_t t) {
    return vis_prim(t) && as_prim(t)->fn == xt_call ? (XProc *)as_prim(t)->ud : NULL;
}
/* (%expander-transformer proc direct [env]): env, if not given, the
 * global environment, so that a script's unit has nothing in it the .scc
 * cache cannot hold. (A library's units quote their environment; the
 * library's cache writes it as one of the file's environments, CTAG_ENV in
 * scc.c.) */
static val_t prim_xt(int ac, val_t *av, void *ud) {
    (void)ud;
    if (rules_of(av[0])) return av[0];   /* (syntax-rules ...) */
    if (!(vis_proc(av[0]) || vis_bcclosure(av[0]) || vis_param(av[0])))
        scm_raise(V_FALSE, "define-syntax: the transformer is not a procedure");
    val_t env = ac > 2 ? av[2] : GLOBAL_ENV;
    if (!vis_env(env)) scm_raise(V_FALSE, "%%expander-transformer: not an environment");
    return tagged_proc(av[0], env, av[1] != V_FALSE);
}

/* What the compiler gets for the transformer of the macro id names. */
static val_t fresh_local(const char *name);

/* The value of the transformer this expander evaluated for mb: the macro
 * itself for syntax-rules, else its procedure, tagged. */
static val_t evaluated_transformer(MacroB *mb) {
    return mb->m ? cptr_of(mb, XCPTR_MACRO) : tagged_proc(mb->proc, target_env(), mb->direct);
}

static val_t transformer_out(val_t id, val_t spec) {
    val_t b = is_id(id) ? resolve_head(id) : V_FALSE;   /* a hidden form's name: its macro (#557) */
    /* a keyword that a definition cannot take over (the keyword wins, so
     * nothing bound the macro): the compiler still defines it */
    if (vis_fixnum(b) && !is_id(spec)) b = macro_of_spec(id, spec);
    /* a spec that names a macro is an alias of it (below); one that names
     * anything else, (define-syntax m car), is an expression like any
     * other: it was passed on as a name, and the compiler took m for a
     * variable (#1049) */
    bool alias = is_id(spec) && macro_alias(spec) != V_FALSE;
    if (is_sr_raw(b) && mb_of(b)->out != V_FALSE && !alias) {   /* evaluated here */
        MacroB *mb = mb_of(b);
        val_t d = list3(sym_intern_cstr("%expander-transformer"), mb->out,
                        quoted(mb->direct ? V_TRUE : V_FALSE));
        if (target_env() != GLOBAL_ENV) d = scm_append(d, scm_cons(quoted(target_env()), V_NIL));
        pre_record(d, evaluated_transformer(mb));   /* not evaluated twice */
        return d;
    }
    /* syntax-rules: the macro parsed here, which the compiler stores as it is */
    if (is_sr_raw(b) && mb_of(b)->m && !is_id(spec)) return quoted(cptr_of(mb_of(b), XCPTR_MACRO));
    /* An alias: the parsed macro, or for a procedural one the name as
     * written, which is bound where the alias is defined (#1044). */
    if (is_id(spec)) {
        /* of a core form, (define-syntax my-if if): the form alias, made
         * again when the code runs (the name if is no variable) */
        if (macro_alias(spec) == V_FALSE) {
            int fi = core_form_of(resolve_head(spec));
            if (fi >= 0) return list2(sym_intern_cstr("%form-alias"), quoted(expand_core_form_name(fi)));
        }
        val_t ab = macro_alias(spec);
        if (ab != V_FALSE && mb_of(ab)->m) return quoted(cptr_of(mb_of(ab), XCPTR_MACRO));
        /* a procedural macro of another environment, a library's that its
         * template names: its procedure, tagged with that environment. The
         * name would be looked up here, where it means the program's own
         * macro of that name, or nothing (#1044). A unit that quotes it is
         * not cached (scc.c), and runs from source. */
        const Scope *home = as_stx(spec)->scopes->env;
        if (ab != V_FALSE && mb_of(ab)->proc != V_FALSE && home && home != env_scope(target_env())) {
            MacroB *amb = mb_of(ab);
            const Scope *mh = amb->def_set ? amb->def_set->env : NULL;
            return quoted(tagged_proc(amb->proc, mh ? mh->env : GLOBAL_ENV, amb->direct));
        }
    }
    return strip_transformer(spec);
}

/* The transformer to put in the Syntax this expander defines at the top
 * level, for the compiler should it read it before it defines its own: the
 * parsed syntax-rules macro, or the tagged procedure. */
static val_t top_transformer(val_t b) {
    MacroB *mb = mb_of(b);
    if (mb->out != V_FALSE) return evaluated_transformer(mb);
    return cptr_of(mb, XCPTR_MACRO);
}

/* The binding of a macro an environment holds (syn, under the name sym),
 * made when first needed and kept on it: from a tagged procedure, or from
 * the parsed syntax-rules macro; or else its name. */
static val_t syntax_binding(Syntax *syn, val_t sym) {
    val_t had = __atomic_load_n(&syn->xb, __ATOMIC_ACQUIRE);
    if (had) return had;
    val_t t = syn->transformer, b = V_FALSE;
    XProc *x = tagged_of(t);
    MacroB *rmb = rules_of(t);
    int fi = form_alias_index(t);
    if (fi >= 0) {
        b = vfix(fi);   /* a form alias a compiled define-syntax rebuilt */
    } else if (rmb) {
        b = macro_binding(rmb);
    } else if (x) {
        MacroB *mb = new_macro(sym, sset_add(g_top_set, env_scope(x->env)));
        mb->proc = x->proc;
        mb->direct = x->direct;
        b = macro_binding(mb);
    }
    /* any other transformer (only the expander makes macros now, so none
     * should be met): its name, a variable */
    if (b == V_FALSE) return sym;
    /* Two threads may build it at once: the first one stored is used by
     * both, so that one macro has one binding (free-identifier=? and
     * literals compare bindings). */
    val_t expected = 0;
    if (!__atomic_compare_exchange_n(&syn->xb, &expected, b, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return expected;
    return b;   /* (the CAS is the store: see env_scope) */
}

/* The binding the environment of id's scopes has for its name (see
 * env_scope): a macro there, or else the name itself, a variable. A
 * library or an (environment ...) sees only its own macros, not the
 * program's in the global environment (#782, #1038). */
static val_t env_binding(val_t id) {
    Stx *s = as_stx(id);
    val_t sym = s->datum;
    const Scope *home = s->scopes->env;   /* the newest environment scope */
    if (!home) return sym;
    val_t *slot = env_lookup_slot(home->env, sym);
    val_t found_in = home->env;
    if (!slot) {
        /* Not bound there at all, in another environment than the one
         * compiled in: a library's template, naming a top-level macro it
         * defined in the program, (begin (define-syntax h ...) (define (f)
         * (h)))  (#1050). A variable it names is the program's global of
         * that name when the code runs; a macro is found the same way. A
         * library's own body and an (environment ...) are compiled in
         * their own environment, so they still see none of the program's
         * macros (#1038, #782). */
        val_t te = target_env();
        if (home == env_scope(te)) return sym;
        slot = env_lookup_slot(te, sym);
        if (!slot) return sym;
        found_in = te;
    }
    val_t v = env_slot_load(slot);
    if (!vis_syntax(v)) return sym;
    modules_note_macro_use(sym, slot, found_in == GLOBAL_ENV);   /* a program's macro: see modules.c */
    return syntax_binding(as_syntax(v), sym);
}

/* A top-level define-syntax. A top-level name is one name, whatever scopes
 * it was written with (as the compiler's global definitions are), so the
 * macro is defined in the environment compiled in, now, for the later
 * forms of this compile; the compiler defines it again when it compiles
 * the form, and when the code runs. A core form's name keeps the form, as
 * in the compiler, which reads the form before a global macro of that
 * name. */
static void bind_top_macro(val_t id, val_t spec) {
    val_t t = top_id(id_sym(id), as_stx(id)->src);
    /* A form's name: the form, unless a definition may take the name over
     * (#557: when, receive, case-lambda, ...). Then the name is hidden from
     * here on, and a use finds the macro in the environment, by name. */
    bool hide = false;
    if (vis_fixnum(resolve(t))) {
        if (!compiler_form_overridable(id_sym(id))) return;
        compiler_note_form_defined(id_sym(id));
        hide = true;
    }
    val_t b = macro_of_spec(t, spec);
    Syntax *syn = CURRY_NEW(Syntax);
    syn->hdr.type = T_SYNTAX; syn->hdr.flags = 0;
    /* an alias of a core form: the form alias an import's rename binds */
    syn->transformer = vis_fixnum(b) ? form_alias_transformer((int)vunfix(b)) : top_transformer(b);
    syn->xb = b;
    env_define(target_env(), id_sym(id), vptr(syn));
    if (hide) return;   /* the core form stays bound in the top scope */
    if (g_unit) scope_bind(id_sym(id), top_set(), g_env_tag);   /* over a variable noted before */
}

/* A top-level definition of a variable: in this compile's later forms the
 * name is a variable, though the definition has not run. */
static void unbind_top_macro(val_t id) {
    if (!is_id(id) || !g_unit) return;
    val_t b = resolve(top_id(id_sym(id), 0));
    if (is_sr_raw(b)) scope_bind(id_sym(id), top_set(), id_sym(id));
}

/* id without the use-site scopes of the body owner: the name a definition
 * there binds, seen by the whole body (Flatt, section 4). */
static val_t unuse(val_t id, Scope *owner) {
    if (!owner) return id;
    Stx *s = as_stx(id);
    ScopeSet *set = s->scopes;
    for (const ScopeSet *p = s->scopes; p && p->n; p = p->rest)
        if (p->sc->use_of == owner) set = sset_remove(set, p->sc);
    return set == s->scopes ? id : mk(s->datum, set, s->src, NULL, false);
}

/* What a transformer returned, as syntax: data that is not syntax (a
 * symbol the transformer made with list or cons) gets the scopes of the
 * macro's own name, as if the macro had written it (2c, option A). */
static val_t proc_output(MacroB *mb, val_t out, val_t v) {
    if (vis_stx(out)) return out;
    compiler_check_acyclic(out);   /* #546: a transformer can return any data */
    return mk(out, mb->def_set, src_of(v), NULL, mixed_checked(out, "macro expansion"));
}

/* Syntax as syntax-case code sees it: pairs, vectors and other data as
 * they are, each symbol an identifier (a syntax object with its scopes).
 * R6RS allows a syntax object to be unwrapped this far, so a transformer
 * that takes its input apart with car and cdr, or maps over #'(x ...),
 * works. Only symbols carry
 * scopes, so nothing is lost. */
/* The datum x of a syntax object ctx with no syntax objects in it, each
 * symbol an identifier with ctx's scopes. Every node has the same scopes,
 * so a node met again (shared structure, or a cycle: data at run time can
 * be either) gives the same result: past a small size, *memo keeps them. */
typedef struct { val_t memo; long budget; bool over; } Plain;

/* Past the budget without a memo, the walk stops (pl->over) and is done
 * again from the start with one, so a cycle or shared part comes out with
 * the same shape, not unrolled. */
static val_t plain_seen(Plain *pl, val_t x) {
    if (pl->memo == V_FALSE) {
        if (--pl->budget >= 0) return V_VOID;
        pl->over = true;
        return V_FALSE;   /* any value: the caller stops on pl->over */
    }
    return hash_ref(pl->memo, x, V_VOID);
}
static void plain_note(Plain *pl, val_t x, val_t out) {
    if (pl->memo != V_FALSE) hash_set(pl->memo, x, out);
}

static val_t unwrap_plain(val_t x, const Stx *ctx, uint32_t src, Plain *pl) {
    check_c_stack_depth("syntax");
    if (vis_symbol(x)) return child(x, ctx, src);
    if (vis_vector(x)) {
        val_t had = plain_seen(pl, x);
        if (pl->over) return V_FALSE;
        if (had != V_VOID) return had;
        Vector *vec = as_vec(x);
        Vector *nv = CURRY_NEW_FLEX(Vector, vec->len);
        nv->hdr.type = T_VECTOR; nv->hdr.flags = 0; nv->len = vec->len;
        for (uint32_t i = 0; i < vec->len; i++) nv->data[i] = V_FALSE;
        plain_note(pl, x, vptr(nv));
        for (uint32_t i = 0; i < vec->len && !pl->over; i++)
            gc_wb_slot(&nv->data[i], unwrap_plain(vec->data[i], ctx, src, pl));
        return vptr(nv);
    }
    if (!vis_pair(x)) return x;
    /* a list: the spine in a loop */
    val_t head = V_NIL, last = V_NIL;
    while (vis_pair(x)) {
        val_t had = plain_seen(pl, x);
        if (pl->over) return V_FALSE;
        if (had != V_VOID) { x = had; goto done; }   /* a shared tail, or the cycle closed */
        uint32_t ps = pair_src(x);
        if (ps) src = ps;
        val_t cell = scm_cons_src(V_FALSE, V_NIL, ps);
        plain_note(pl, x, cell);
        gc_wb_slot(&as_pair(cell)->car, unwrap_plain(vcar(x), ctx, src, pl));
        if (pl->over) return V_FALSE;
        if (vis_nil(head)) head = cell; else gc_wb_slot(&as_pair(last)->cdr, cell);
        last = cell;
        x = vcdr(x);
    }
    x = unwrap_plain(x, ctx, src, pl);
done:
    if (vis_nil(head)) return x;
    gc_wb_slot(&as_pair(last)->cdr, x);
    return head;
}

static val_t unwrap_rec(val_t v, val_t *memo);

val_t ex_unwrap(val_t v) {
    /* memo[0]: plain pair or vector -> its result (unwrap_raw);
     * memo[1]: datum of a mixed syntax object -> ((stx . result) ...) */
    val_t memo[2] = { V_FALSE, V_FALSE };
    return unwrap_rec(v, memo);
}

/* Plain pairs and vectors holding syntax objects (a pruned template
 * constant, a macro's output): each pair and vector once, remembered in
 * *memo (made on first need), so shared data is walked once and stays
 * shared; a part with nothing to unwrap is itself (#1002). */
static val_t unwrap_raw(val_t v, val_t *memo) {
    if (*memo == V_FALSE) *memo = hash_make(SET_CMP_EQ);
    val_t done = hash_ref(*memo, v, V_VOID);
    if (done != V_VOID) return done;
    hash_set(*memo, v, v);   /* a cycle back here: as it is */
    val_t r = v;
    if (vis_pair(v)) {
        Out o = { V_NIL };
        bool changed = false;
        val_t p = v, cells = V_NIL;
        bool first = true;
        for (; vis_pair(p); p = vcdr(p)) {
            if (p != v || !first) {
                if (hash_has(*memo, p)) break;   /* shared or circular tail */
                hash_set(*memo, p, p);
            }
            first = false;
            val_t a = unwrap_rec(vcar(p), memo);
            if (a != vcar(p)) changed = true;
            out_add(&o, a, pair_src(p));
            cells = scm_cons(p, cells);   /* reversed */
        }
        val_t tail = vis_pair(p) ? hash_ref(*memo, p, p) : unwrap_rec(p, memo);
        if (tail != p) changed = true;
        if (changed) {
            r = out_done(&o, tail);
            val_t fwd = V_NIL;   /* each cell's own result, for a later path */
            for (val_t c = cells; vis_pair(c); c = vcdr(c)) fwd = scm_cons(vcar(c), fwd);
            val_t q = r;
            for (val_t c = fwd; vis_pair(c) && vis_pair(q); c = vcdr(c), q = vcdr(q)) hash_set(*memo, vcar(c), q);
        }
    } else {
        Vector *vec = as_vec(v);
        Vector *nv = NULL;
        for (uint32_t i = 0; i < vec->len; i++) {
            val_t e = unwrap_rec(vec->data[i], memo);
            if (e != vec->data[i] && !nv) {
                nv = CURRY_NEW_FLEX(Vector, vec->len);
                nv->hdr.type = T_VECTOR; nv->hdr.flags = 0; nv->len = vec->len;
                for (uint32_t k = 0; k < vec->len; k++) nv->data[k] = vec->data[k];
            }
            if (nv) gc_wb_slot(&nv->data[i], e);
        }
        if (nv) r = vptr(nv);
    }
    hash_set(*memo, v, r);
    return r;
}

static val_t unwrap_rec(val_t v, val_t *memo) {
    check_c_stack_depth("syntax");
    if (vis_stx(v)) {
        Stx *s = as_stx(v);
        if (vis_symbol(s->datum)) return v;
        if (!is_mixed(s) && (vis_pair(s->datum) || vis_vector(s->datum))) {
            Plain pl = { V_FALSE, 4096, false };
            val_t r = unwrap_plain(s->datum, s, s->src, &pl);
            if (!pl.over) return r;
            Plain all = { hash_make(SET_CMP_EQ), 0, false };
            return unwrap_plain(s->datum, s, s->src, &all);
        }
        if (vis_pair(s->datum)) {
            /* the same datum reached again by another path, with the same
             * scopes and pending scopes, unwraps the same: its result. Each
             * path makes a syntax object of its own (child()), so the key
             * is the datum: -> ((stx . result) ...). */
            if (memo[1] == V_FALSE) memo[1] = hash_make(SET_CMP_EQ);
            val_t seen = hash_ref(memo[1], s->datum, V_NIL);
            for (val_t e = seen; vis_pair(e); e = vcdr(e)) {
                const Stx *o2 = as_stx(vcar(vcar(e)));
                if (o2->ops == s->ops && sset_equal(o2->scopes, s->scopes)) return vcdr(vcar(e));
            }
            val_t tail, items = stx_list(v, &tail);
            Out o = { V_NIL };
            for (val_t p = items; vis_pair(p); p = vcdr(p)) out_stx(&o, unwrap_rec(vcar(p), memo), vcar(p));
            val_t r = out_done(&o, vis_nil(tail) ? V_NIL : unwrap_rec(tail, memo));
            hash_set(memo[1], s->datum, scm_cons(scm_cons(v, r), hash_ref(memo[1], s->datum, V_NIL)));
            return r;
        }
        if (vis_vector(s->datum)) {
            Vector *vec = as_vec(s->datum);
            Vector *nv = CURRY_NEW_FLEX(Vector, vec->len);
            nv->hdr.type = T_VECTOR; nv->hdr.flags = 0; nv->len = vec->len;
            for (uint32_t i = 0; i < vec->len; i++) nv->data[i] = V_FALSE;
            for (uint32_t i = 0; i < vec->len; i++) gc_wb_slot(&nv->data[i], unwrap_rec(child(vec->data[i], s, s->src), memo));
            return vptr(nv);
        }
        return is_mixed(s) ? unwrap_rec(s->datum, memo) : s->datum;
    }
    if (vis_pair(v) || vis_vector(v)) return unwrap_raw(v, memo);
    return v;
}

static val_t proc_input(val_t in) { return ex_unwrap(in); }

/* Set only around a template's constants (ex_prune_record, ex_prune_only). */
/* A thread-local is no root for the collector: each points at what its
 * setter's frame holds (the drop set is also the XLazy's or the caller's;
 * the dropped set grows in a volatile local of ex_prune_record). */
static CURRY_THREAD_LOCAL ScopeSet *g_prune_only;            /* gc-ok: drop exactly these */
static CURRY_THREAD_LOCAL ScopeSet *volatile *g_prune_seen;  /* gc-ok: add what is dropped to *g_prune_seen */

static ScopeSet *prune_set(ScopeSet *set) {
    ScopeSet *r = set;
    if (g_prune_only) {
        for (const ScopeSet *p = set; p && p->n; p = p->rest)
            if (sset_has(g_prune_only, p->sc)) r = sset_remove(r, p->sc);
        return r;
    }
    for (const ScopeSet *p = set; p && p->n && p->sc->id >= g_prune_lo; p = p->rest)
        if (p->sc->binder) {
            r = sset_remove(r, p->sc);
            if (g_prune_seen) *g_prune_seen = sset_add(*g_prune_seen, p->sc);
        }
    return r;
}

/* A template constant, unwrapped (ex_unwrap), each identifier without the
 * binding scopes of the transformer's own code. memo: each pair and
 * vector's result, so shared data is walked once and stays shared, and a
 * part with nothing to prune is itself (#1002). */
static val_t prune_rec(val_t v, val_t memo) {
    check_c_stack_depth("syntax");
    if (vis_stx(v)) {
        Stx *s = as_stx(v);
        ScopeSet *set = prune_set(s->scopes);
        return set == s->scopes ? v : mk(s->datum, set, s->src, NULL, false);
    }
    if (!vis_pair(v) && !vis_vector(v)) return v;
    val_t done = hash_ref(memo, v, V_VOID);
    if (done != V_VOID) return done;
    hash_set(memo, v, v);   /* a cycle back here: as it is */
    val_t r = v;
    if (vis_pair(v)) {
        /* the spine walked in a loop, each cell's car through prune_rec */
        Out o = { V_NIL };
        bool changed = false;
        val_t p = v, cells = V_NIL;
        bool first = true;
        for (; vis_pair(p); p = vcdr(p)) {
            if (p != v || !first) {
                if (hash_has(memo, p)) break;   /* shared or circular tail */
                hash_set(memo, p, p);
            }
            first = false;
            val_t a = prune_rec(vcar(p), memo);
            if (a != vcar(p)) changed = true;
            out_add(&o, a, pair_src(p));
            cells = scm_cons(p, cells);   /* reversed */
        }
        val_t tail = vis_pair(p) ? hash_ref(memo, p, p) : prune_rec(p, memo);
        if (tail != p) changed = true;
        if (changed) {
            r = out_done(&o, tail);
            /* each cell's own result, for a path that reaches it later */
            val_t fwd = V_NIL;
            for (val_t c = cells; vis_pair(c); c = vcdr(c)) fwd = scm_cons(vcar(c), fwd);
            val_t q = r;
            for (val_t c = fwd; vis_pair(c) && vis_pair(q); c = vcdr(c), q = vcdr(q)) hash_set(memo, vcar(c), q);
        }
    } else {
        Vector *vec = as_vec(v);
        Vector *nv = NULL;
        for (uint32_t i = 0; i < vec->len; i++) {
            val_t e = prune_rec(vec->data[i], memo);
            if (e != vec->data[i] && !nv) {
                nv = CURRY_NEW_FLEX(Vector, vec->len);
                nv->hdr.type = T_VECTOR; nv->hdr.flags = 0; nv->len = vec->len;
                for (uint32_t k = 0; k < vec->len; k++) nv->data[k] = vec->data[k];
            }
            if (nv) gc_wb_slot(&nv->data[i], e);
        }
        if (nv) r = vptr(nv);
    }
    hash_set(memo, v, r);
    return r;
}

val_t ex_prune(val_t v) {
    v = ex_unwrap(v);
    if (!vis_pair(v) && !vis_vector(v)) return prune_rec(v, V_FALSE);
    return prune_rec(v, hash_make(SET_CMP_EQ));
}

/* The two modes are put back if the prune raises (it checks the C stack),
 * so no later prune_set sees them. */
val_t ex_prune_record(val_t v, ScopeSet **dropped) {
    ScopeSet *volatile *seen0 = g_prune_seen;
    ScopeSet *only0 = g_prune_only;
    ScopeSet *volatile seen = *dropped;   /* in this frame, which the collector scans */
    g_prune_seen = &seen;
    g_prune_only = NULL;
    volatile val_t r = V_FALSE;
    ExnHandler h;
    bool raised = false;
    SCM_PROTECT(h, r = ex_prune(v), raised = true);
    if (!raised) *dropped = seen;
    g_prune_seen = seen0;
    g_prune_only = only0;
    if (raised) scm_raise_val(h.exn);
    return r;
}

val_t ex_prune_only(val_t v, ScopeSet *drop) {
    ScopeSet *volatile *seen0 = g_prune_seen;
    ScopeSet *only0 = g_prune_only;
    g_prune_seen = NULL;
    g_prune_only = drop;
    volatile val_t r = V_FALSE;
    ExnHandler h;
    bool raised = false;
    SCM_PROTECT(h, r = ex_prune(v), raised = true);
    g_prune_seen = seen0;
    g_prune_only = only0;
    if (raised) scm_raise_val(h.exn);
    return r;
}

/* The expansion of v, a use of the macro mb. owner: the body whose
 * definitions drop the use-site scope, or NULL. */
static val_t expand_use_in(val_t v, MacroB *mb, Scope *owner, Scope **usep, bool defer);
static val_t expand_use(val_t v, MacroB *mb, Scope *owner) {
    return expand_use_in(v, mb, owner, NULL, true);
}

/* As expand_use; *usep (if not NULL) gets the use-site scope, which only
 * the use's own parts carry; defer: an error the transformer raises is
 * raised when the use runs (else now). */
static val_t expand_use_in(val_t v, MacroB *mb, Scope *owner, Scope **usep, bool defer) {
    Scope *intro = scope_new(), *use = scope_new();
    use->use_of = owner;
    if (usep) *usep = use;
    val_t in = stx_scope(stx_scope(v, intro, false), use, false);
    val_t out = V_VOID, exn = V_FALSE;
    ExnHandler h;
    if (mb->m) SCM_PROTECT(h, out = sr_apply(mb->m, in), exn = h.exn);
    else {
        MacroB *d0 = g_direct;
        /* the procedure may catch a raise out of an expansion it started
         * (guard), which left g_body_depth raised: put back below */
        int depth0 = g_body_depth;
        g_direct = mb->direct ? mb : NULL;
        val_t arg = mb->direct ? in : proc_input(in);
        SCM_PROTECT(h, {
            val_t got = apply(mb->proc, scm_cons(arg, V_NIL));
            /* its own input: the same use again. A transformer with state
             * may do that and then give something else, so it is an
             * error only the third time in a row (#992). */
            if (got != arg) g_same_mb = NULL;
            else if (g_same_mb != mb) { g_same_mb = mb; g_same_n = 1; }
            else if (++g_same_n >= 3) {
                g_same_mb = NULL;   /* the next use counts afresh */
                scm_raise(V_FALSE, "%s: the macro's transformer returned its input unchanged, so its expansion would never end",
                          vis_symbol(mb->name) ? sym_cstr(mb->name) : "macro");
            }
            out = proc_output(mb, got, v);
        }, { exn = h.exn; g_same_mb = NULL; });
        g_body_depth = depth0;
        g_direct = d0;
    }
    /* No rule matched (or the like): raised when the use runs, as the
     * compiler does, so that a guard around the use catches it. */
    if (exn != V_FALSE) {
        if (!defer) scm_raise_val(exn);
        return mk(compiler_deferred_raise(exn), g_top_set, src_of(v), NULL, false);
    }
    return stx_scope(out, intro, true);
}

/* A chain of macro uses each expanding to the next ends here: a macro that
 * expands to itself would otherwise run until memory ran out. A step of a
 * procedural macro (m: its binding, NULL for a splice) counts ten: such a
 * chain usually hands its own input identifiers on, each step adds a
 * use-site scope to them, and resolving them costs the length of their
 * scope set, so 10000 steps already take most of a second where a
 * syntax-rules chain, whose template makes fresh identifiers, does 100000
 * in less (#992). */
#define MAX_EXPANSIONS 100000
#define PROC_STEP_WEIGHT 10

static void count_expansion(unsigned *n, val_t v, const MacroB *m) {
    *n += m && !m->m ? PROC_STEP_WEIGHT : 1;
    if (*n <= MAX_EXPANSIONS) return;
    val_t h = vis_pair(as_stx(v)->datum) ? vcar(as_stx(v)->datum) : V_FALSE;
    if (vis_stx(h)) h = as_stx(h)->datum;
    /* the code a deep expansion raised when it ran out of C stack (#510) */
    scm_raise_code(EC_STACK_OVERFLOW, "%s: macro expansion does not end (too many expansions in a row)",
              vis_symbol(h) ? sym_cstr(h) : "macro");
}

/* The macro v is a use of, or NULL. */
static MacroB *macro_use(val_t v);

/* As bind_local, but an identifier equal to one already bound in the same
 * list (*seen: (id . u) ...) gets the same symbol, so the compiler reports
 * the duplicate as it does today. */
/* *seen is a list while it is short, then a hash table from each symbol
 * to its (id . u) list, so a let of many bindings costs linear time, not
 * quadratic (security review of 2e-1: 100000 bindings ran past 20 s). */
#define SEEN_LIST_MAX 16

static val_t bind_unique(val_t id, val_t *seen) {
    Stx *s = as_stx(id);
    bool table = !vis_nil(*seen) && !vis_pair(*seen);
    val_t same = table ? hash_ref(*seen, s->datum, V_NIL) : *seen;   /* candidates */
    int n = 0;
    for (val_t p = same; vis_pair(p); p = vcdr(p), n++) {
        Stx *o = as_stx(vcar(vcar(p)));
        if (o->datum == s->datum && sset_equal(o->scopes, s->scopes)) return vcdr(vcar(p));
    }
    val_t u = bind_local(id);
    val_t entry = scm_cons(id, u);
    if (table) {
        hash_set(*seen, s->datum, scm_cons(entry, same));
    } else if (n < SEEN_LIST_MAX) {
        *seen = scm_cons(entry, *seen);
    } else {   /* the list is full: move it into a table */
        val_t h = hash_make(SET_CMP_EQ);
        for (val_t p = scm_cons(entry, *seen); vis_pair(p); p = vcdr(p)) {
            val_t sym = as_stx(vcar(vcar(p)))->datum;
            hash_set(h, sym, scm_cons(vcar(p), hash_ref(h, sym, V_NIL)));
        }
        *seen = h;
    }
    return u;
}

/* Binds formals (an identifier, or a possibly dotted list of them) with sc
 * added; the renamed formals, or V_VOID if they are not identifiers. */
static val_t bind_formals(val_t f, Scope *sc, val_t *seen) {
    if (is_id(f)) return bind_unique(stx_scope(f, sc, false), seen);
    if (vis_nil(as_stx(f)->datum)) return V_NIL;
    if (!vis_pair(as_stx(f)->datum)) return V_VOID;
    val_t tail, items = stx_list(f, &tail);
    for (val_t p = items; vis_pair(p); p = vcdr(p))
        if (!is_id(vcar(p))) return V_VOID;
    if (!vis_nil(tail) && !is_id(tail)) return V_VOID;
    Out o = { V_NIL };
    for (val_t p = items; vis_pair(p); p = vcdr(p))
        out_stx(&o, bind_unique(stx_scope(vcar(p), sc, false), seen), vcar(p));
    val_t t = vis_nil(tail) ? V_NIL : bind_unique(stx_scope(tail, sc, false), seen);
    return out_done(&o, t);
}

/* ---- Expansion ---------------------------------------------------------- */

static val_t expand_body(val_t forms);

static val_t expand_exprs(val_t items) {   /* a list of syntax objects */
    Out o = { V_NIL };
    for (val_t p = items; vis_pair(p); p = vcdr(p)) out_stx(&o, expand_expr(vcar(p)), vcar(p));
    return out_done(&o, V_NIL);
}

static val_t head_out(int core) { return *core_forms[core].sym; }

/* (head . rest-out), sourced as v. Where a program hid the form's English
 * name (#557) and the use reached the form all the same (through an
 * Akkadian name, or a renamed import), a generated pair, which the
 * compiler reads as the form whatever hides the name (P1). */
static val_t form(val_t v, int core, val_t rest) {
    val_t e = head_out(core);
    uint32_t src = src_of(v);
    if (compiler_form_hidden(e)) src = PAIR_GENERATED | (uint32_t)PAIR_LINE(src);
    return scm_cons_src(e, rest, src);
}

/* The core form v passed through as written, for the compiler to read
 * (quote, a malformed define, ...), but with the form's English name: the
 * compiler knows no other (an Akkadian kīma is quote). passed_raw keeps
 * the renamed locals in it as strip_locals does. */
static val_t passed(val_t v, int core) { return form(v, core, vcdr(strip(v))); }
static val_t passed_raw(val_t v, int core) { return form(v, core, vcdr(strip_locals(v))); }

/* Raises the error for the derived form v, which is malformed (derived.c);
 * the compiler no longer knows these forms. */
__attribute__((noreturn)) static void malformed(val_t v, int core) {
    dv_malformed(head_out(core), vcdr(strip(v)));
}

/* A derived form (head . rest-out) as the core forms it means (derived.c);
 * any other form of K_EXPRS (if, and, ...) as it is, for the compiler. */
static val_t derived(val_t v, int core, val_t rest) {
    val_t out = dv_lower(head_out(core), rest, src_of(v));
    if (out != V_FALSE) return out;
    if (dv_is_derived(head_out(core))) malformed(v, core);
    return form(v, core, rest);
}

static int list_len(val_t l) { int n = 0; for (; vis_pair(l); l = vcdr(l)) n++; return n; }
static val_t nth(val_t l, int i) { while (i-- > 0) l = vcdr(l); return vcar(l); }
static val_t drop(val_t l, int i) { while (i-- > 0 && vis_pair(l)) l = vcdr(l); return l; }

/* The core form v's head names, or -1. */
static int core_of(val_t v) {
    if (!is_list_stx(v)) return -1;
    val_t d = as_stx(v)->datum;
    val_t h = vcar(d);
    val_t hs = child(h, as_stx(v), src_of(v));   /* with the scopes v owes it */
    if (!is_id(hs)) return -1;
    val_t b = resolve_head(hs);
    return vis_fixnum(b) ? (int)vunfix(b) : -1;
}

static MacroB *macro_use(val_t v) {
    if (!is_list_stx(v)) return NULL;
    val_t h = vcar(as_stx(v)->datum);
    val_t hs = child(h, as_stx(v), src_of(v));   /* with the scopes v owes it */
    if (!is_id(hs)) return NULL;
    val_t b = resolve_head(hs);
    return is_sr(b) ? mb_of(b) : NULL;
}

/* (formals body ...) of a lambda, a define's procedure form, or a named
 * let's loop: the renamed formals consed onto the expanded body, or V_VOID
 * if the formals are malformed. */
static val_t lambda_parts(val_t formals, val_t body) {
    Scope *sc = binder_scope();
    val_t seen = V_NIL;
    val_t f = bind_formals(formals, sc, &seen);
    if (f == V_VOID) return V_VOID;
    return scm_cons(f, expand_body(list_scope(body, sc)));
}

/* A binding (var init), (var) or var of let-like forms. *var and *init get
 * its parts (init V_VOID if absent); false if it is not one. */
static bool binding_parts(val_t b, val_t *var, val_t *init) {
    if (is_id(b)) { *var = b; *init = V_VOID; return true; }
    if (!is_list_stx(b)) return false;
    val_t tail, items = stx_list(b, &tail);
    int n = list_len(items);
    if (!vis_nil(tail) || n < 1 || n > 2 || !is_id(vcar(items))) return false;
    *var = vcar(items);
    *init = n == 2 ? nth(items, 1) : V_VOID;
    return true;
}

/* Output of a binding with renamed var u and expanded init (V_VOID: none),
 * in the shape of the input b. */
static val_t binding_out(val_t b, val_t u, val_t init_out) {
    if (is_id(b)) return u;
    val_t rest = init_out == V_VOID ? V_NIL : scm_cons(init_out, V_NIL);
    return scm_cons_src(u, rest, src_of(b));
}

/* A malformed let-like form: a named let, letrec or letrec* goes to the
 * compiler, which knows them and raises; the others are derived forms. */
static val_t let_bad(val_t v, int core, bool core_form) {
    if (!core_form) malformed(v, core);
    return passed(v, core);
}

/* (let bindings body ...) and (let name bindings body ...). */
static val_t expand_let(val_t v, int core, val_t items) {
    val_t bindings, body, name = V_FALSE;
    if (list_len(items) >= 3 && is_id(nth(items, 1))) {
        name = nth(items, 1); bindings = nth(items, 2); body = drop(items, 3);
    } else if (list_len(items) >= 2) {
        bindings = nth(items, 1); body = drop(items, 2);
    } else malformed(v, core);
    val_t bl = V_NIL, tail = V_NIL;
    if (is_list_stx(bindings)) { bl = stx_list(bindings, &tail); if (!vis_nil(tail)) return let_bad(v, core, name != V_FALSE); }
    else if (!vis_nil(as_stx(bindings)->datum)) return let_bad(v, core, name != V_FALSE);

    Scope *s1 = binder_scope(), *s2 = binder_scope();
    val_t seen = V_NIL;
    val_t name_out = V_FALSE;
    if (name != V_FALSE) name_out = bind_local(stx_scope(name, s1, false));
    Out o = { V_NIL };
    for (val_t p = bl; vis_pair(p); p = vcdr(p)) {
        val_t var, init;
        if (!binding_parts(vcar(p), &var, &init)) return let_bad(v, core, name != V_FALSE);
        val_t init_out = init == V_VOID ? V_VOID : expand_expr(init);   /* outside */
        val_t vs = stx_scope(var, s2, false);
        if (name != V_FALSE) vs = stx_scope(vs, s1, false);
        out_stx(&o, binding_out(vcar(p), bind_unique(vs, &seen), init_out), vcar(p));
    }
    val_t b = list_scope(body, s2);
    if (name != V_FALSE) b = list_scope(b, s1);
    val_t rest = scm_cons_src(out_done(&o, V_NIL), expand_body(b), src_of(bindings));
    if (name != V_FALSE) return form(v, core, scm_cons_src(name_out, rest, src_of(name)));
    return derived(v, core, rest);
}

/* let* and letrec / letrec*: sequential scopes, or one scope for all. */
static val_t expand_let_seq(val_t v, int core, val_t items, bool rec) {
    if (list_len(items) < 2) return let_bad(v, core, rec);
    val_t bindings = nth(items, 1), body = drop(items, 2);
    val_t bl = V_NIL, tail = V_NIL;
    if (is_list_stx(bindings)) { bl = stx_list(bindings, &tail); if (!vis_nil(tail)) return let_bad(v, core, rec); }
    else if (!vis_nil(as_stx(bindings)->datum)) return let_bad(v, core, rec);
    Out o = { V_NIL };
    if (rec) {
        Scope *sc = binder_scope();
        val_t seen = V_NIL;
        bl = list_scope(bl, sc);
        body = list_scope(body, sc);
        val_t us = V_NIL;
        for (val_t p = bl; vis_pair(p); p = vcdr(p)) {   /* bind every var first */
            val_t var, init;
            if (!binding_parts(vcar(p), &var, &init)) return let_bad(v, core, rec);
            us = scm_cons(bind_unique(var, &seen), us);
        }
        us = rev(us);
        for (val_t p = bl; vis_pair(p); p = vcdr(p), us = vcdr(us)) {
            val_t var, init;
            binding_parts(vcar(p), &var, &init);
            out_stx(&o, binding_out(vcar(p), vcar(us), init == V_VOID ? V_VOID : expand_expr(init)), vcar(p));
        }
    } else {
        Adds ad = { 0 };
        for (val_t p = bl; vis_pair(p); p = vcdr(p)) {
            val_t b = adds_apply(&ad, vcar(p));   /* the scopes of the earlier bindings */
            val_t var, init;
            if (!binding_parts(b, &var, &init)) return let_bad(v, core, rec);
            val_t init_out = init == V_VOID ? V_VOID : expand_expr(init);
            Scope *sc = binder_scope();
            val_t seen = V_NIL;
            val_t u = bind_unique(stx_scope(var, sc, false), &seen);
            out_stx(&o, binding_out(b, u, init_out), b);
            adds_push(&ad, sc);
        }
        body = adds_list(&ad, body);
    }
    val_t rest = scm_cons_src(out_done(&o, V_NIL), expand_body(body), src_of(bindings));
    return rec ? form(v, core, rest) : derived(v, core, rest);
}

/* let-values and let*-values: ((formals init) ...) body. */
static val_t expand_let_values(val_t v, int core, val_t items, bool seq) {
    if (list_len(items) < 2) malformed(v, core);
    val_t bindings = nth(items, 1), body = drop(items, 2);
    val_t bl = V_NIL, tail = V_NIL;
    if (is_list_stx(bindings)) { bl = stx_list(bindings, &tail); if (!vis_nil(tail)) malformed(v, core); }
    else if (!vis_nil(as_stx(bindings)->datum)) malformed(v, core);
    Scope *all = seq ? NULL : binder_scope();
    Out o = { V_NIL };
    val_t seen = V_NIL;   /* let-values: a name twice in all the formals is one variable, as in the compiler */
    Adds ad = { 0 };
    for (val_t p = bl; vis_pair(p); p = vcdr(p)) {
        val_t b = seq ? adds_apply(&ad, vcar(p)) : vcar(p);
        if (!is_list_stx(b)) malformed(v, core);
        val_t bt, bi = stx_list(b, &bt);
        if (!vis_nil(bt) || list_len(bi) != 2) malformed(v, core);
        val_t init_out = expand_expr(nth(bi, 1));
        Scope *sc = seq ? binder_scope() : all;
        if (seq) seen = V_NIL;   /* let*-values may rebind */
        val_t f = bind_formals(vcar(bi), sc, &seen);
        if (f == V_VOID) malformed(v, core);
        out_stx(&o, scm_cons_src(f, scm_cons(init_out, V_NIL), src_of(b)), b);
        if (seq) adds_push(&ad, sc);
    }
    body = seq ? adds_list(&ad, body) : list_scope(body, all);
    return derived(v, core, scm_cons_src(out_done(&o, V_NIL), expand_body(body), src_of(bindings)));
}

/* (do ((var init [step]) ...) (test res ...) command ...) */
static val_t expand_do(val_t v, int core, val_t items) {
    if (list_len(items) < 3) malformed(v, core);
    val_t specs = nth(items, 1), test = nth(items, 2), cmds = drop(items, 3);
    val_t sl = V_NIL, tail = V_NIL;
    if (is_list_stx(specs)) { sl = stx_list(specs, &tail); if (!vis_nil(tail)) malformed(v, core); }
    else if (!vis_nil(as_stx(specs)->datum)) malformed(v, core);
    if (!is_list_stx(test)) malformed(v, core);
    Scope *sc = binder_scope();
    val_t seen = V_NIL;
    val_t inits = V_NIL, us = V_NIL;
    for (val_t p = sl; vis_pair(p); p = vcdr(p)) {   /* inits outside; vars bound */
        if (!is_list_stx(vcar(p))) malformed(v, core);
        val_t st, si = stx_list(vcar(p), &st);
        int n = list_len(si);
        if (!vis_nil(st) || n < 2 || n > 3 || !is_id(vcar(si))) malformed(v, core);
        inits = scm_cons(expand_expr(nth(si, 1)), inits);
        us = scm_cons(bind_unique(stx_scope(vcar(si), sc, false), &seen), us);
    }
    inits = rev(inits); us = rev(us);
    Out o = { V_NIL };
    for (val_t p = sl; vis_pair(p); p = vcdr(p), inits = vcdr(inits), us = vcdr(us)) {
        val_t st, si = stx_list(vcar(p), &st);
        val_t rest = scm_cons(vcar(inits), V_NIL);
        if (list_len(si) == 3)
            rest = scm_cons(vcar(inits), scm_cons(expand_expr(stx_scope(nth(si, 2), sc, false)), V_NIL));
        out_stx(&o, scm_cons_src(vcar(us), rest, src_of(vcar(p))), vcar(p));
    }
    val_t tt, ti = stx_list(stx_scope(test, sc, false), &tt);
    if (!vis_nil(tt)) malformed(v, core);
    val_t te = expand_exprs(ti);   /* once: an include in it is read once */
    val_t test_out = scm_cons_src(vcar(te), vcdr(te), src_of(test));
    return derived(v, core, scm_cons_src(out_done(&o, V_NIL),
                scm_cons_src(test_out, expand_exprs(list_scope(cmds, sc)), src_of(test)),
                src_of(specs)));
}

/* A clause of cond or of guard: every part an expression (else and => come
 * out as their symbols when nothing binds them, as the compiler expects). */
static val_t expand_clause(val_t c, bool case_clause) {
    if (!is_list_stx(c)) return strip(c);
    val_t t, items = stx_list(c, &t);
    val_t head = vcar(items);
    val_t h = case_clause && !is_id(head) ? strip(head) : expand_expr(head);
    val_t rest = expand_exprs(vcdr(items));
    if (!vis_nil(t)) {   /* (test e ... . x): x as written, for derived.c to judge */
        val_t acc = strip(t), r = V_NIL;
        for (val_t p = rest; vis_pair(p); p = vcdr(p)) r = scm_cons(vcar(p), r);
        for (; vis_pair(r); r = vcdr(r)) acc = scm_cons(vcar(r), acc);
        rest = acc;
    }
    return scm_cons_src(h, rest, src_of(c));
}

static val_t expand_clauses(val_t items, bool case_clause) {
    Out o = { V_NIL };
    for (val_t p = items; vis_pair(p); p = vcdr(p)) out_stx(&o, expand_clause(vcar(p), case_clause), vcar(p));
    return out_done(&o, V_NIL);
}

/* quasiquote at depth n. */
/* v is the identifier sym, meaning what sym means at the top level: unbound
 * (unquote), or the core form of that name (quasiquote), not a local. */
static bool is_named(val_t v, val_t sym) {
    if (!is_id(v) || id_sym(v) != sym) return false;
    val_t b = resolve(v);
    return b == sym || (vis_fixnum(b) && *core_forms[vunfix(b)].sym == sym);
}

/* Which pairs and vectors of a quasiquote template hold unquote,
 * unquote-splicing or quasiquote (or, in a mixed object, a syntax object)
 * anywhere: memo gets V_TRUE or V_FALSE for each node reachable from x
 * that it does not hold yet. The nodes are collected, those holding a
 * marker directly are found, and the answer is carried to their parents:
 * linear in the nodes, exact for cycles and shared parts. One quasiquote
 * form shares memo across its levels, so each node is analysed once. */
static bool qq_leaf_marker(val_t c) {
    return vis_stx(c) || c == S_UNQUOTE || c == S_UNQUOTE_SPLICING || c == S_QUASIQUOTE;
}

static void qq_analyse(val_t x, val_t memo) {
    if (!compound(x) || hash_has(memo, x)) return;
    val_t parents = hash_make(SET_CMP_EQ);   /* a node found now -> its parents */
    val_t found = V_NIL, todo = scm_cons(x, V_NIL), up = V_NIL;
    hash_set(parents, x, V_NIL);
    while (vis_pair(todo)) {
        val_t n = vcar(todo);
        todo = vcdr(todo);
        found = scm_cons(n, found);
        bool direct = false;
        uint32_t len = vis_pair(n) ? 2 : as_vec(n)->len;
        for (uint32_t i = 0; i < len; i++) {
            val_t c = vis_pair(n) ? (i ? vcdr(n) : vcar(n)) : as_vec(n)->data[i];
            if (qq_leaf_marker(c)) { direct = true; continue; }
            if (!compound(c)) continue;
            val_t m = hash_ref(memo, c, V_NIL);   /* analysed before */
            if (m != V_NIL) { direct = direct || m == V_TRUE; continue; }
            val_t ps = hash_ref(parents, c, V_VOID);
            if (ps == V_VOID) { todo = scm_cons(c, todo); ps = V_NIL; }
            hash_set(parents, c, scm_cons(n, ps));
        }
        if (direct) up = scm_cons(n, up);
    }
    while (vis_pair(up)) {
        val_t n = vcar(up);
        up = vcdr(up);
        if (hash_ref(memo, n, V_NIL) == V_TRUE) continue;
        hash_set(memo, n, V_TRUE);
        for (val_t ps = hash_ref(parents, n, V_NIL); vis_pair(ps); ps = vcdr(ps))
            up = scm_cons(vcar(ps), up);
    }
    for (; vis_pair(found); found = vcdr(found))
        if (!hash_has(memo, vcar(found))) hash_set(memo, vcar(found), V_FALSE);
}

static bool has_qq_marker(val_t x, val_t memo) {
    qq_analyse(x, memo);
    return hash_ref(memo, x, V_FALSE) == V_TRUE;
}

/* unquote, unquote-splicing and quasiquote inside a template go by name,
 * bound or not, as the compiler (which gets the template) and the old
 * expander take them: (let ((unquote 5)) `(a ,unquote)) is (a 5) (#1008). */
static bool qq_kw(val_t v, val_t sym) { return is_id(v) && id_sym(v) == sym; }

/* The walk of a quasiquote template, as the compiler's expand_qq
 * (src/runtime.c) reads it, so that a part is expanded here exactly when
 * the compiler will evaluate it (#1025). d is expand_qq's depth: 0 where an
 * unquote's operand is code. A template's code is expanded by code(ctx, x),
 * the rest is data, as written; memo (or V_FALSE) keeps a part with no
 * unquote in it as it is, without a walk. */
typedef struct {
    val_t (*code)(void *ctx, val_t x);
    void  *ctx;
    val_t  memo;
} QqWalk;

static val_t qqw(QqWalk *w, val_t v, int d);

/* An element of a list or vector: at depth 0, (unquote e ...) and
 * (unquote-splicing e ...) have every operand as code (one, or R6RS's
 * several, #1015); an improper one is the compiler's error, left as
 * written. */
static val_t qq_elem(QqWalk *w, val_t e, int d) {
    if (d == 0 && is_list_stx(e)) {
        val_t t, items = stx_list(e, &t);
        val_t h = vcar(items);
        if (qq_kw(h, S_UNQUOTE) || qq_kw(h, S_UNQUOTE_SPLICING)) {
            if (!vis_nil(t)) return strip(e);
            Out o = { V_NIL };
            for (val_t p = vcdr(items); vis_pair(p); p = vcdr(p)) out_stx(&o, w->code(w->ctx, vcar(p)), vcar(p));
            return scm_cons_src(id_sym(h), out_done(&o, V_NIL), src_of(e));
        }
    }
    return qqw(w, e, d);
}

/* The list whose elements from items on are syntax objects, with tail (a
 * dotted tail's syntax, or V_NIL), read as expand_qq reads a pair: each
 * position is the head of the rest. (unquote . rest) is a dotted unquote
 * at depth 0 and takes the rest a level down above it; (quasiquote x ...)
 * takes x a level up and drops what follows, as the compiler does. */
static val_t qq_list(QqWalk *w, val_t items, val_t tail, int d) {
    Out o = { V_NIL };
    for (val_t p = items; ; p = vcdr(p)) {
        if (!vis_pair(p)) return out_done(&o, vis_nil(tail) ? V_NIL : qqw(w, tail, d));
        val_t h = vcar(p), r = vcdr(p);
        if (vis_pair(r) && qq_kw(h, S_UNQUOTE)) {
            if (d > 0) { out_stx(&o, S_UNQUOTE, h); d--; continue; }
            if (vis_pair(vcdr(r)) || !vis_nil(tail)) {   /* the compiler's error: as written */
                Out rest = { V_NIL };
                for (val_t q = p; vis_pair(q); q = vcdr(q)) out_stx(&rest, strip(vcar(q)), vcar(q));
                return out_done(&o, out_done(&rest, vis_nil(tail) ? V_NIL : strip(tail)));
            }
            out_stx(&o, S_UNQUOTE, h);
            return out_done(&o, scm_cons(w->code(w->ctx, vcar(r)), V_NIL));
        }
        if (vis_pair(r) && qq_kw(h, S_QUASIQUOTE)) {
            out_stx(&o, S_QUASIQUOTE, h);
            return out_done(&o, scm_cons(qqw(w, vcar(r), d + 1), V_NIL));
        }
        if (vis_pair(r) && d > 0 && qq_kw(h, S_UNQUOTE_SPLICING)) {
            out_stx(&o, S_UNQUOTE_SPLICING, h);
            d--;
            continue;
        }
        out_stx(&o, qq_elem(w, h, d), h);
    }
}

static val_t qqw(QqWalk *w, val_t v, int d) {
    check_c_stack_depth("expand");
    Stx *s = as_stx(v);
    /* a part with nothing unquoted is a constant, as written */
    if (w->memo != V_FALSE && !is_mixed(s) && compound(s->datum) && !has_qq_marker(s->datum, w->memo))
        return s->datum;
    if (vis_vector(s->datum)) {
        Vector *vec = as_vec(s->datum);
        Vector *nv = CURRY_NEW_FLEX(Vector, vec->len);
        nv->hdr.type = T_VECTOR; nv->hdr.flags = 0; nv->len = vec->len;
        for (uint32_t i = 0; i < vec->len; i++) nv->data[i] = V_FALSE;
        val_t keep = vptr(nv);
        for (uint32_t i = 0; i < vec->len; i++)
            gc_wb_slot(&nv->data[i], qq_elem(w, child(vec->data[i], s, s->src), d));
        return keep;
    }
    if (!vis_pair(s->datum)) return strip(v);
    val_t tail, items = stx_list(v, &tail);
    return qq_list(w, items, tail, d);
}

static val_t qq_code(void *ctx, val_t x) { (void)ctx; return expand_expr(x); }

/* (quasiquote template)'s template, expanded: depth 1 is the outermost. */
static val_t qq(val_t v, int depth, val_t memo) {
    QqWalk w = { qq_code, NULL, memo };
    return qqw(&w, v, depth - 1);
}

/* ---- Bodies -------------------------------------------------------------- */

/* The body of a cond-expand clause that matches, as syntax. */
static val_t cond_expand_pick(val_t v, val_t items) {
    for (val_t p = vcdr(items); vis_pair(p); p = vcdr(p)) {
        val_t c = vcar(p);
        if (!is_list_stx(c)) scm_raise(V_FALSE, "cond-expand: malformed clause (not a list)");
        bool matched = false;
        cond_expand_choose(scm_cons(strip(c), V_NIL), &matched);
        if (matched) { val_t t; return vcdr(stx_list(c, &t)); }
    }
    (void)v;
    scm_raise(V_FALSE, "cond-expand: no matching clause");
}

typedef struct { val_t forms; val_t ctx; } IncludeRead;
/* An (include "file" ...) form as read, with every name a string; its
 * fold-case flag in *fold. */
static bool raw_include(val_t x, bool *fold) {
    if (!vis_pair(x) || (vcar(x) != S_INCLUDE && vcar(x) != S_INCLUDE_CI) || !vis_pair(vcdr(x)))
        return false;
    for (val_t p = vcdr(x); vis_pair(p); p = vcdr(p))
        if (!vis_string(vcar(p))) return false;
    *fold = vcar(x) == S_INCLUDE_CI;
    return true;
}

static void include_collect(void *ud, val_t forms) {
    IncludeRead *r = ud;
    for (val_t p = forms; vis_pair(p); p = vcdr(p)) {
        /* An include among the included forms is read now, while the
         * reader's directory is this file's own, as the compiler does. */
        bool fold;
        if (raw_include(vcar(p), &fold)) {
            for (val_t q = vcdr(vcar(p)); vis_pair(q); q = vcdr(q))
                scm_with_included_forms(str_data(as_str(vcar(q))), fold, include_collect, r);
            continue;
        }
        compiler_check_acyclic(vcar(p));   /* a file's datum labels can make a cycle */
        Stx *c = as_stx(r->ctx);
        r->forms = scm_cons(mk(vcar(p), c->scopes, pair_src(vcar(p)) ? pair_src(vcar(p)) : c->src, NULL, false), r->forms);
    }
}

/* The forms of (include file ...), as syntax with the include form's
 * scopes (R7RS: the forms are read as if written in its place). A malformed
 * include gives V_VOID. */
static val_t include_forms(val_t v, val_t items, bool fold) {
    if (!vis_pair(vcdr(items))) return V_VOID;
    for (val_t p = vcdr(items); vis_pair(p); p = vcdr(p))
        if (!vis_string(as_stx(vcar(p))->datum)) return V_VOID;
    compiler_note_included_file();
    IncludeRead r = { V_NIL, v };
    for (val_t p = vcdr(items); vis_pair(p); p = vcdr(p))
        scm_with_included_forms(str_data(as_str(as_stx(vcar(p))->datum)), fold, include_collect, &r);
    return rev(r.forms);
}

/* The identifiers an R7RS define-record-type writes for the names it
 * defines, in record_type.c's order (constructor, predicate, then each
 * field's accessor and mutator), so each name takes its own scopes; or
 * V_FALSE for another shape (R6RS makes its names up from the type name's,
 * and those take the type name's scopes). n is the spec's count. */
static val_t record_name_ids(val_t items, int n) {
    if (list_len(items) < 4 || !is_list_stx(nth(items, 2))) return V_FALSE;
    val_t ct, ci = stx_list(nth(items, 2), &ct);
    if (!vis_pair(ci) || !is_id(vcar(ci)) || !is_id(nth(items, 3))) return V_FALSE;
    Out o = { V_NIL };
    out_add(&o, vcar(ci), 0);
    out_add(&o, nth(items, 3), 0);
    for (val_t p = drop(items, 4); vis_pair(p); p = vcdr(p)) {
        if (!is_list_stx(vcar(p))) return V_FALSE;
        val_t ft, fi = stx_list(vcar(p), &ft);
        int fl = list_len(fi);
        if (fl < 2 || !is_id(nth(fi, 1)) || (fl > 2 && !is_id(nth(fi, 2)))) return V_FALSE;
        out_add(&o, nth(fi, 1), 0);
        if (fl > 2) out_add(&o, nth(fi, 2), 0);
    }
    val_t ids = out_done(&o, V_NIL);
    return list_len(ids) == n ? ids : V_FALSE;
}

/* Binds the names a definition introduces into a body, without the body's
 * use-site scopes (owner: the body, or NULL if no macro was used in it). */
static void bind_definition(val_t f, int core, Scope *owner) {
    val_t t, items = stx_list(f, &t);
    if (!vis_nil(t) || list_len(items) < 2) return;
    val_t target = nth(items, 1);
    switch (core_forms[core].k) {
    case K_DEFINE:
        if (is_id(target)) { bind_local(unuse(target, owner)); return; }
        if (is_list_stx(target)) {
            val_t tt, ti = stx_list(target, &tt);
            if (is_id(vcar(ti))) bind_local(unuse(vcar(ti), owner));
        }
        return;
    case K_DEFINE_VALUES: {
        val_t seen = V_NIL;
        if (is_id(target)) { bind_unique(unuse(target, owner), &seen); return; }
        if (!is_list_stx(target)) return;
        val_t tt, ti = stx_list(target, &tt);
        for (val_t p = ti; vis_pair(p); p = vcdr(p)) if (is_id(vcar(p))) bind_unique(unuse(vcar(p), owner), &seen);
        if (is_id(tt)) bind_unique(unuse(tt, owner), &seen);
        return;
    }
    case K_DEFINE_SYNTAX:
        /* a malformed one binds nothing: the compiler reports it */
        if (is_id(target) && list_len(items) == 3) bind_macro(unuse(target, owner), nth(items, 2));
        return;
    case K_SYMBOLIC:
        for (val_t p = vcdr(items); vis_pair(p); p = vcdr(p))
            if (is_id(vcar(p))) bind_plain(unuse(vcar(p), owner));
        return;
    case K_DEFINE_RECORD_TYPE: {
        /* The names the compiler will define, R7RS or R6RS (where make-NAME,
         * NAME? and NAME-field are made up), from its own parser, each a
         * fresh local as a define's name is (expand_record defines them). An
         * R7RS name takes its own identifier's scopes, a made-up one the
         * type name's. A malformed form binds nothing; the compiler reports
         * it. */
        RecordTypeSpec spec;
        ExnHandler h;
        bool raised = false;
        SCM_PROTECT(h, record_type_build_spec(vcdr(strip(f)), V_FALSE, &spec), raised = true);
        if (raised) return;
        Stx *ts = as_stx(unuse(target, owner));
        val_t ids = record_name_ids(items, spec.count);
        for (int i = 0; i < spec.count; i++, ids = vis_pair(ids) ? vcdr(ids) : ids)
            if (vis_pair(ids)) bind_local(unuse(vcar(ids), owner));
            else if (vis_symbol(spec.bindings[i].name))
                bind_local(mk(spec.bindings[i].name, ts->scopes, ts->src, NULL, false));
        return;
    }
    case K_DEFINE_ALGEBRA:
        if (is_list_stx(target)) {   /* 'name */
            val_t tt, ti = stx_list(target, &tt);
            if (list_len(ti) == 2 && is_id(vcar(ti)) && vis_fixnum(resolve(vcar(ti))) &&
                core_forms[vunfix(resolve(vcar(ti)))].k == K_QUOTE && is_id(nth(ti, 1)))
                bind_plain(unuse(nth(ti, 1), owner));
        }
        return;
    default:
        return;
    }
}

/* A body: definitions are found first (splicing begin, include and
 * cond-expand), so every name a body defines is bound before any of its
 * expressions are expanded (R7RS 5.3.2, letrec* semantics). */
static val_t expand_body_in(val_t forms);
static val_t expand_body(val_t forms) {
    g_body_depth++;
    val_t r = expand_body_in(forms);
    g_body_depth--;
    return r;
}
static val_t expand_body_in(val_t forms) {
    Scope *b = binder_scope();
    val_t todo = list_scope(forms, b), flat = V_NIL;
    bool used = false;   /* a macro was used here: definitions drop use-site scopes */
    /* Each form's count of the expansions and splices that made it, beside
     * todo: a form spliced out of a begin (include, cond-expand) starts at
     * its parent's count plus one. So a macro that expands to (begin (m))
     * or (begin 1 (m)) still ends, and a body of many uses is not limited. */
    val_t counts = V_NIL;
    for (val_t p = todo; vis_pair(p); p = vcdr(p)) counts = scm_cons(vfix(0), counts);
    while (vis_pair(todo)) {
        val_t f = vcar(todo);
        todo = vcdr(todo);
        unsigned steps = (unsigned)vunfix(vcar(counts));
        counts = vcdr(counts);
        MacroB *m;
        while ((m = macro_use(f)) != NULL) {   /* as far as needed to see a definition */
            count_expansion(&steps, f, m);
            f = expand_use(f, m, b);
            used = true;
        }
        int core = core_of(f);
        if (core >= 0) {
            val_t t, items = stx_list(f, &t);
            Kind k = core_forms[core].k;
            if (vis_nil(t) && (k == K_BEGIN || k == K_COND_EXPAND || k == K_INCLUDE))
                count_expansion(&steps, f, NULL);
            if (vis_nil(t) && k == K_BEGIN) {
                val_t r = rev(vcdr(items));
                for (; vis_pair(r); r = vcdr(r)) { todo = scm_cons(vcar(r), todo); counts = scm_cons(vfix(steps), counts); }
                continue;
            }
            if (vis_nil(t) && k == K_COND_EXPAND) {
                val_t r = rev(cond_expand_pick(f, items));
                for (; vis_pair(r); r = vcdr(r)) { todo = scm_cons(vcar(r), todo); counts = scm_cons(vfix(steps), counts); }
                continue;
            }
            if (vis_nil(t) && k == K_INCLUDE) {
                val_t got = include_forms(f, items, *core_forms[core].sym == S_INCLUDE_CI);
                if (got != V_VOID) {
                    val_t r = rev(got);
                    for (; vis_pair(r); r = vcdr(r)) { todo = scm_cons(vcar(r), todo); counts = scm_cons(vfix(steps), counts); }
                    continue;
                }
            }
            bind_definition(f, core, used ? b : NULL);
        }
        flat = scm_cons(f, flat);
    }
    Out o = { V_NIL };
    for (val_t p = rev(flat); vis_pair(p); p = vcdr(p)) out_stx(&o, expand_expr(vcar(p)), vcar(p));
    return out_done(&o, V_NIL);
}

/* ---- syntax-case (piece 2c) -------------------------------------------------
 *
 * (syntax-case e (lit ...) clause ...) becomes
 *
 *   (let ((x e))
 *     (let ((next (lambda () <the next clause, or (no-match x)>)))
 *       (let ((m (match x 'pattern)))
 *         (if m (apply (lambda (pvar ...) body) m) (next)))))
 *
 * with a fender as (if (apply (lambda (pvar ...) fender) m) <body> (next)).
 * The clause's pattern variables are bound in a scope of its own to
 * (g_pv_tag local . depth); a (syntax template) in the body is compiled
 * with them (rules.c) and becomes (build 'template local ...). The
 * compiled pattern and template are C structures quoted into the code; the
 * .scc cache writes them as the syntax they were compiled from
 * (persist.c). with-syntax and quasisyntax are built on the same clause. */

/* kind (XCPTR_*, internal.h): what the .scc cache writes it as */
static val_t cptr_of(void *p, uint32_t kind) {
    CPtr *c = CURRY_NEW(CPtr);
    c->hdr.type = T_CPTR; c->hdr.flags = kind;
    c->ptr = p;
    return vptr(c);
}

static val_t quoted(val_t x) { return scm_cons(S_QUOTE, scm_cons(x, V_NIL)); }
static val_t list2(val_t a, val_t b) { return scm_cons(a, scm_cons(b, V_NIL)); }
static val_t list3(val_t a, val_t b, val_t c) { return scm_cons(a, list2(b, c)); }
static val_t list4(val_t a, val_t b, val_t c, val_t d) { return scm_cons(a, list3(b, c, d)); }

static val_t fresh_local(const char *name) {
    val_t u = sym_make_uninterned(name, (uint32_t)strlen(name));
    __atomic_fetch_or(&as_sym(u)->hdr.flags, SYM_RENAMED, __ATOMIC_RELAXED);
    return u;
}

/* (let ((x e)) body) */
static val_t let1(val_t x, val_t e, val_t body, uint32_t src) {
    return scm_cons_src(S_LET, list2(scm_cons(list2(x, e), V_NIL), body), src);
}

/* The pattern variables of p bound, with a new scope, to fresh locals;
 * the scope; the locals in *us, in order. */
static Scope *bind_pvars(const ScPattern *p, val_t *us) {
    Scope *sc = binder_scope();
    val_t r = V_NIL;
    for (uint32_t i = 0; i < sc_pattern_nvars(p); i++) {
        val_t id = stx_scope(sc_pattern_id(p, i), sc, false);
        Symbol *sy = as_sym(id_sym(id));
        val_t u = fresh_local(sy->data);
        scope_bind(id_sym(id), as_stx(id)->scopes,
                   scm_cons(g_pv_tag, scm_cons(u, vfix(sc_pattern_depth(p, i)))));
        r = scm_cons(u, r);
    }
    *us = rev(r);
    return sc;
}

/* One clause: x holds the input; us the pattern's locals; fender_out (or
 * V_VOID) and body (a list of expanded forms) already expanded; next_out
 * what runs if it does not match. */
static val_t sc_clause(val_t x, const ScPattern *p, val_t us, val_t fender_out, val_t body, val_t next_out, uint32_t src) {
    val_t next = fresh_local("next"), m = fresh_local("m");
    val_t call_next = scm_cons(next, V_NIL);
    val_t run = list3(S_APPLY, scm_cons(S_LAMBDA, scm_cons(us, body)), m);
    if (fender_out != V_VOID)
        run = list4(S_IF, list3(S_APPLY, list3(S_LAMBDA, us, fender_out), m), run, call_next);
    val_t test = list4(S_IF, m, run, call_next);
    val_t match = list3(quoted(g_p_match), x, quoted(cptr_of((void *)p, XCPTR_PATTERN)));
    return let1(next, list3(S_LAMBDA, V_NIL, next_out), let1(m, match, test, src), src);
}

static val_t pvar_of(val_t id) { val_t b = resolve(id); return is_pvar(b) ? b : V_FALSE; }

/* (syntax template), the template as syntax; for (direct) the clause body
 * of a direct macro (direct_spec), the template built as syntax when that
 * macro's procedure is run by expand_use. */
static val_t expand_template_for(val_t t, MacroB *direct) {
    ScTemplate *st = sc_template(t, pvar_of, pvar_depth);
    if (!st) scm_raise(V_FALSE, "syntax: malformed template (a misplaced ellipsis)");
    val_t c = sc_template_const(st);
    if (c != V_VOID) return quoted(ex_unwrap(c));
    val_t args = V_NIL;
    for (uint32_t i = sc_template_nvars(st); i-- > 0; )
        args = scm_cons(pvar_local(sc_template_bind(st, i)), args);
    if (direct) return scm_cons(quoted(g_p_build_direct),
                                scm_cons(quoted(cptr_of(st, XCPTR_TEMPLATE)), scm_cons(quoted(cptr_of(direct, XCPTR_DIRECT)), args)));
    return scm_cons(quoted(g_p_build), scm_cons(quoted(cptr_of(st, XCPTR_TEMPLATE)), args));
}
static val_t expand_template(val_t t) { return expand_template_for(t, NULL); }

static val_t literal_syms(val_t ls) {
    if (vis_nil(as_stx(ls)->datum)) return V_NIL;
    if (!is_list_stx(ls)) scm_raise(V_FALSE, "syntax-case: the literals must be a list");
    val_t lt, li = stx_list(ls, &lt), r = V_NIL;
    if (!vis_nil(lt)) scm_raise(V_FALSE, "syntax-case: the literals must be a list");
    for (; vis_pair(li); li = vcdr(li)) {
        if (!is_id(vcar(li))) scm_raise(V_FALSE, "syntax-case: a literal must be an identifier");
        r = scm_cons(id_sym(vcar(li)), r);
    }
    return r;
}

static val_t expand_syntax_case(val_t v, val_t items) {
    MacroB *direct = g_tail_for;   /* the direct macro's own syntax-case, or NULL */
    g_tail_for = NULL;
    int n = list_len(items);
    if (n < 3) scm_raise(V_FALSE, "syntax-case: expected (syntax-case expr (literal ...) clause ...)");
    val_t e_out = expand_expr(nth(items, 1));
    val_t lits = literal_syms(nth(items, 2));
    val_t x = fresh_local("x");
    /* each clause: (pattern us fender-out body-out), expanded in order */
    val_t done = V_NIL;
    for (val_t p = drop(items, 3); vis_pair(p); p = vcdr(p)) {
        val_t c = vcar(p);
        val_t ct = V_NIL, ci = is_list_stx(c) ? stx_list(c, &ct) : V_NIL;
        int cn = list_len(ci);
        if (!vis_nil(ct) || (cn != 2 && cn != 3))
            scm_raise(V_FALSE, "syntax-case: a clause is (pattern body) or (pattern fender body)");
        ScPattern *pat = sc_pattern(vcar(ci), lits);
        if (!pat) scm_raise(V_FALSE, "syntax-case: malformed pattern (a misplaced ellipsis)");
        val_t us;
        Scope *sc = bind_pvars(pat, &us);
        val_t fender_out = cn == 3 ? expand_expr(stx_scope(nth(ci, 1), sc, false)) : V_VOID;
        val_t body = stx_scope(nth(ci, cn - 1), sc, false);
        val_t bt = V_NIL, bi = direct && kind_of(body) == K_SYNTAX ? stx_list(body, &bt) : V_NIL;
        val_t body_out = vis_nil(bt) && list_len(bi) == 2 ? expand_template_for(nth(bi, 1), direct)
                                                          : expand_expr(body);
        done = scm_cons(list4(cptr_of(pat, 0), us, fender_out, scm_cons(body_out, V_NIL)), done);
    }
    val_t chain = list2(quoted(g_p_nomatch), x);
    for (; vis_pair(done); done = vcdr(done)) {
        val_t c = vcar(done);
        chain = sc_clause(x, (ScPattern *)as_cptr(nth(c, 0))->ptr, nth(c, 1), nth(c, 2), nth(c, 3), chain, src_of(v));
    }
    return let1(x, e_out, chain, src_of(v));
}

/* (with-syntax ((pattern e) ...) body ...): the patterns matched, as one
 * list, against the list of the values. */
static val_t expand_with_syntax(val_t v, val_t items) {
    if (list_len(items) < 3) scm_raise(V_FALSE, "with-syntax: expected (with-syntax ((pattern expr) ...) body ...)");
    val_t bs = nth(items, 1);
    val_t bt = V_NIL, bl = is_list_stx(bs) ? stx_list(bs, &bt) : V_NIL;
    if (!vis_nil(bt) || (!is_list_stx(bs) && !vis_nil(as_stx(bs)->datum)))
        scm_raise(V_FALSE, "with-syntax: the bindings must be a list");
    val_t pats = V_NIL, es = V_NIL;
    for (val_t p = bl; vis_pair(p); p = vcdr(p)) {
        val_t xt = V_NIL, xi = is_list_stx(vcar(p)) ? stx_list(vcar(p), &xt) : V_NIL;
        if (!vis_nil(xt) || list_len(xi) != 2) scm_raise(V_FALSE, "with-syntax: a binding is (pattern expr)");
        pats = scm_cons(vcar(xi), pats);
        es = scm_cons(expand_expr(nth(xi, 1)), es);
    }
    ScPattern *pat = sc_pattern(mk(rev(pats), g_top_set, src_of(bs), NULL, true), V_NIL);
    if (!pat) scm_raise(V_FALSE, "with-syntax: malformed pattern (a misplaced ellipsis)");
    val_t us;
    Scope *sc = bind_pvars(pat, &us);
    val_t body = expand_body(list_scope(drop(items, 2), sc));
    val_t x = fresh_local("x");
    val_t fail = list2(quoted(g_p_wsfail), x);
    return let1(x, scm_cons(quoted(g_p_list), rev(es)),
                sc_clause(x, pat, us, V_VOID, body, fail, src_of(v)), src_of(v));
}

/* quasisyntax: each (unsyntax e) at level 0 becomes a fresh pattern
 * variable t bound to e, each (unsyntax-splicing e) t ... with (t ...)
 * bound to e; the rest is the template. */
/* same: datum -> ((stx . level) ...), the parts already found to hold no
 * unsyntax at that level, so shared data is walked once (#1002). A part
 * that holds one is walked per path, so its expression is evaluated once
 * per place, as written. */
typedef struct { val_t pats, es, same; } QsBinds;

static val_t qs_temp(void) {
    return mk(sym_intern_cstr("t"), sset_add(g_top_set, scope_new()), 0, NULL, false);
}

static bool qs_form(val_t items, val_t tail, val_t sym) {
    return vis_nil(tail) && list_len(items) == 2 && is_named(vcar(items), sym);
}

static val_t qs_walk_in(val_t t, int level, QsBinds *b);

static val_t qs_walk(val_t t, int level, QsBinds *b) {
    const Stx *s = as_stx(t);
    if (!vis_pair(s->datum) && !vis_vector(s->datum)) return qs_walk_in(t, level, b);
    if (b->same == V_FALSE) b->same = hash_make(SET_CMP_EQ);
    for (val_t e = hash_ref(b->same, s->datum, V_NIL); vis_pair(e); e = vcdr(e)) {
        const Stx *o = as_stx(vcar(vcar(e)));
        if (vunfix(vcdr(vcar(e))) == level && o->ops == s->ops && sset_equal(o->scopes, s->scopes)) return t;
    }
    val_t r = qs_walk_in(t, level, b);
    if (r == t)
        hash_set(b->same, s->datum, scm_cons(scm_cons(t, vfix(level)), hash_ref(b->same, s->datum, V_NIL)));
    return r;
}

/* The items of a list template (tail its dotted tail, V_NIL if none),
 * walked at level: at level 0 an item #,@e splices, (t ...) with t bound
 * to e's list. The walked list (its items syntax), or V_VOID if nothing
 * changed. dotted: (a . #,e), read as (a unsyntax e), is a dotted
 * unsyntax; not in a vector's items, which have no tail. scopes and src
 * are the list's, for what is made. */
static val_t qs_walk_items(val_t items, val_t tail, int level, QsBinds *b, bool dotted,
                           ScopeSet *scopes, uint32_t src) {
    Out o = { V_NIL };
    bool changed = false;
    val_t nt = V_VOID;
    for (val_t p = items; vis_pair(p); p = vcdr(p)) {
        val_t c = vcar(p);
        /* (a . #`e) reads as (a quasisyntax e): a level up (#1022) */
        if (dotted && p != items && vis_nil(tail) && vis_pair(vcdr(p)) && vis_nil(vcdr(vcdr(p))) && is_named(c, S_QUASISYNTAX)) {
            val_t e = vcar(vcdr(p));
            nt = mk(list2(c, qs_walk(e, level + 1, b)), scopes, src, NULL, true);
            break;
        }
        /* (a . #,e) reads as (a unsyntax e) */
        if (dotted && p != items && vis_nil(tail) && vis_pair(vcdr(p)) && vis_nil(vcdr(vcdr(p))) && is_named(c, S_UNSYNTAX)) {
            val_t e = vcar(vcdr(p));
            if (level == 0) {
                nt = qs_temp();
                b->pats = scm_cons(nt, b->pats);
                b->es = scm_cons(e, b->es);
            } else {
                /* its operand goes down a level as a list, so that a #,@
                 * there splices, as in qs_walk_operands (#1015) */
                val_t r = qs_walk_items(vcdr(p), V_NIL, level - 1, b, false, scopes, src);
                if (r == V_VOID) r = vcdr(p);
                nt = mk(scm_cons(c, r), scopes, src, NULL, true);
            }
            changed = true;
            break;
        }
        if (level == 0 && is_list_stx(c)) {
            val_t ct, ci = stx_list(c, &ct);
            if (qs_form(ci, ct, S_UNSYNTAX_SPLICING)) {
                val_t tv = qs_temp();
                val_t ell = mk(S_REST, g_top_set, src_of(c), NULL, false);
                b->pats = scm_cons(mk(list2(tv, ell), g_top_set, src_of(c), NULL, true), b->pats);
                /* checked a list, for an error that names #,@ (#1021) */
                val_t chk = mk(list2(mk(sym_intern_cstr("%unsyntax-splicing-list"), g_top_set, src_of(c), NULL, false),
                                     nth(ci, 1)), g_top_set, src_of(c), NULL, true);
                b->es = scm_cons(chk, b->es);
                out_stx(&o, tv, c);
                out_stx(&o, ell, c);
                changed = true;
                continue;
            }
        }
        val_t w = qs_walk(c, level, b);
        changed = changed || w != c;
        out_stx(&o, w, c);
    }
    if (nt == V_VOID) nt = vis_nil(tail) ? V_NIL : qs_walk(tail, level, b);
    if (!changed && nt == tail) return V_VOID;
    return out_done(&o, nt);
}


/* (#, x) or (#,@ x) above level 0, t, whose head is items' first: its
 * operands go down a level as a list, so that one that is #,@ there
 * splices (#1015): #`(a #`(b #,#,@l)) with l (1 2) is (a #`(b #,1 2)). */
static val_t qs_walk_operands(val_t t, val_t items, int level, QsBinds *b) {
    const Stx *s = as_stx(t);
    val_t r = qs_walk_items(vcdr(items), V_NIL, level - 1, b, false, s->scopes, s->src);
    return r == V_VOID ? t : mk(scm_cons(vcar(items), r), s->scopes, s->src, NULL, true);
}

static val_t qs_walk_in(val_t t, int level, QsBinds *b) {
    check_c_stack_depth("quasisyntax");
    Stx *s = as_stx(t);
    if (vis_vector(s->datum)) {
        /* walked as the list of its items, so that #,@ splices (#1016) */
        Vector *vec = as_vec(s->datum);
        val_t l = V_NIL;
        for (uint32_t i = vec->len; i > 0; i--) l = scm_cons(child(vec->data[i - 1], s, s->src), l);
        val_t r = qs_walk_items(l, V_NIL, level, b, false, s->scopes, s->src);
        if (r == V_VOID) return t;
        uint32_t n = 0;
        for (val_t p = r; vis_pair(p); p = vcdr(p)) n++;
        Vector *nv = CURRY_NEW_FLEX(Vector, n);
        nv->hdr.type = T_VECTOR; nv->hdr.flags = 0; nv->len = n;
        for (uint32_t i = 0; i < n; i++, r = vcdr(r)) nv->data[i] = vcar(r);
        return mk(vptr(nv), s->scopes, s->src, NULL, true);
    }
    if (!vis_pair(s->datum)) return t;
    val_t tail, items = stx_list(t, &tail);
    if (qs_form(items, tail, S_UNSYNTAX)) {
        if (level == 0) {
            val_t tv = qs_temp();
            b->pats = scm_cons(tv, b->pats);
            b->es = scm_cons(nth(items, 1), b->es);
            return tv;
        }
        return qs_walk_operands(t, items, level, b);
    }
    /* #,@ above level 0 goes down a level as #, does (#1011); at level 0
     * it splices, which the list walk below handles */
    if (level > 0 && qs_form(items, tail, S_UNSYNTAX_SPLICING))
        return qs_walk_operands(t, items, level, b);
    if (qs_form(items, tail, S_QUASISYNTAX)) {
        val_t a = qs_walk(nth(items, 1), level + 1, b);
        return a == nth(items, 1) ? t : mk(list2(vcar(items), a), s->scopes, s->src, NULL, true);
    }
    val_t r = qs_walk_items(items, tail, level, b, true, s->scopes, s->src);
    return r == V_VOID ? t : mk(r, s->scopes, s->src, NULL, true);
}

static val_t expand_quasisyntax(val_t v, val_t items) {
    if (list_len(items) != 2) scm_raise(V_FALSE, "quasisyntax: expected (quasisyntax template)");
    QsBinds b = { V_NIL, V_NIL, V_FALSE };
    val_t t = qs_walk(nth(items, 1), 0, &b);
    if (vis_nil(b.pats)) return expand_template(t);
    Out eo = { V_NIL };
    for (val_t p = rev(b.es); vis_pair(p); p = vcdr(p)) out_stx(&eo, expand_expr(vcar(p)), vcar(p));
    ScPattern *pat = sc_pattern(mk(rev(b.pats), g_top_set, src_of(v), NULL, true), V_NIL);
    if (!pat) scm_raise(V_FALSE, "quasisyntax: internal error: malformed pattern");
    val_t us;
    Scope *sc = bind_pvars(pat, &us);
    val_t body = scm_cons(expand_template(stx_scope(t, sc, false)), V_NIL);
    val_t x = fresh_local("x");
    val_t fail = list2(quoted(g_p_wsfail), x);
    return let1(x, scm_cons(quoted(g_p_list), out_done(&eo, V_NIL)),
                sc_clause(x, pat, us, V_VOID, body, fail, src_of(v)), src_of(v));
}

/* ---- The procedures the output calls ---- */

/* Any value as syntax: data that is not syntax has no scopes. */
static val_t to_syntax(val_t x) {
    if (vis_stx(x)) return x;
    return mk(x, sset_empty(), 0, NULL, mixed_checked(x, "syntax-case"));
}

/* An XLazy's compiled form: the first thread to need it compiles it; one
 * that loses the race uses the winner's (both are the same, from the same
 * source). The CAS is the store, as in env_scope: its old value is NULL. */
static void *lazy_done(XLazy *z, bool pattern) {
    void *d = __atomic_load_n(&z->done, __ATOMIC_ACQUIRE);
    if (d) return d;
    void *fresh = pattern ? (void *)sc_pattern(z->src, z->lits)
                          : (void *)sc_template_replay(z->src, pvar_of, pvar_depth, z->drop);
    /* as expand_template_for and syntax-case's clauses raise for source */
    if (!fresh) scm_raise(V_FALSE, pattern ? "syntax-case: malformed pattern in a cache (a misplaced ellipsis)"
                                           : "syntax: malformed template in a cache (a misplaced ellipsis)");
    void *expected = NULL;
    if (__atomic_compare_exchange_n(&z->done, &expected, fresh, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return fresh;
    return expected;
}

/* The procedures below are reached from compiled code, which a forged
 * .scc file controls: every argument they take a pointer from is checked
 * to be the kind they expect. */
const ScPattern *ex_pattern_of(val_t v) {
    if (vis_cptr(v)) {
        CPtr *c = as_cptr(v);
        if (c->hdr.flags == XCPTR_PATTERN) return (const ScPattern *)c->ptr;
        if (c->hdr.flags == XCPTR_PATTERN_LAZY) return (const ScPattern *)lazy_done((XLazy *)c->ptr, true);
    }
    scm_raise(V_FALSE, "syntax-case: not a compiled pattern");
}
const ScTemplate *ex_template_of(val_t v) {
    if (vis_cptr(v)) {
        CPtr *c = as_cptr(v);
        if (c->hdr.flags == XCPTR_TEMPLATE) return (const ScTemplate *)c->ptr;
        if (c->hdr.flags == XCPTR_TEMPLATE_LAZY) return (const ScTemplate *)lazy_done((XLazy *)c->ptr, false);
    }
    scm_raise(V_FALSE, "syntax: not a compiled template");
}

static val_t prim_match(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    return sc_match(ex_pattern_of(av[1]), to_syntax(av[0]));
}
static val_t prim_build(int ac, val_t *av, void *ud) {
    (void)ud;
    return sc_build(ex_template_of(av[0]), ac - 1, av + 1);
}
/* (tmpl macro value ...): as syntax only when expand_use runs that macro
 * (not when a program calls the procedure itself). */
static val_t prim_build_direct(int ac, val_t *av, void *ud) {
    (void)ud;
    const ScTemplate *st = ex_template_of(av[0]);
    if (!vis_cptr(av[1]) || as_cptr(av[1])->hdr.flags != XCPTR_DIRECT)
        scm_raise(V_FALSE, "syntax: not a macro's record");
    if (g_direct == (MacroB *)as_cptr(av[1])->ptr) return sc_build_stx(st, ac - 2, av + 2);
    return sc_build(st, ac - 2, av + 2);
}
static val_t prim_nomatch(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    scm_raise(V_FALSE, "syntax-case: no matching clause");
}
static val_t prim_wsfail(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    scm_raise(V_FALSE, "with-syntax: a pattern does not match its value");
}
static val_t prim_list(int ac, val_t *av, void *ud) {
    (void)ud;
    val_t r = V_NIL;
    for (int i = ac - 1; i >= 0; i--) r = scm_cons(av[i], r);
    return r;
}

static val_t mkprim(const char *name, PrimFn fn, int min, int max) {
    Primitive *p = CURRY_NEW(Primitive);
    p->hdr.type = T_PRIMITIVE; p->hdr.flags = 0;
    p->name = name; p->min_args = min; p->max_args = max;
    p->fn = fn; p->ud = NULL;
    return vptr(p);
}

static void init_syntax_case(void) {
    g_pv_tag    = sym_make_uninterned("pattern-variable", 16);
    g_p_match   = mkprim("syntax-case-match", prim_match, 2, 2);
    g_p_build   = mkprim("syntax", prim_build, 1, -1);
    g_p_build_direct = mkprim("syntax", prim_build_direct, 2, -1);
    g_env_tag   = sym_make_uninterned("top-level", 9);
    g_p_nomatch = mkprim("syntax-case", prim_nomatch, 1, 1);
    g_p_wsfail  = mkprim("with-syntax", prim_wsfail, 1, 1);
    g_p_list    = mkprim("list", prim_list, 0, -1);
}

/* ---- For the syntax procedures of syntax_case.c ---- */

/* A copy of the pairs and vectors of x (finite: checked), sharing kept
 * (memo: old -> new), syntax objects and other data as they are. The
 * syntax procedures give and take copies, so that user code never holds,
 * and cannot mutate into a cycle, the lists inside a syntax object. */
static val_t copy_tree(val_t x, val_t memo) {
    check_c_stack_depth("syntax");
    if (!vis_pair(x) && !vis_vector(x)) return x;
    val_t had = hash_ref(memo, x, V_VOID);
    if (had != V_VOID) return had;
    if (vis_vector(x)) {
        Vector *vec = as_vec(x);
        Vector *nv = CURRY_NEW_FLEX(Vector, vec->len);
        nv->hdr.type = T_VECTOR; nv->hdr.flags = 0; nv->len = vec->len;
        for (uint32_t i = 0; i < vec->len; i++) nv->data[i] = V_FALSE;
        hash_set(memo, x, vptr(nv));
        for (uint32_t i = 0; i < vec->len; i++) gc_wb_slot(&nv->data[i], copy_tree(vec->data[i], memo));
        return vptr(nv);
    }
    /* a list: its spine in a loop, so a long list needs no deep stack */
    val_t head = V_NIL, last = V_NIL;
    while (vis_pair(x)) {
        val_t again = hash_ref(memo, x, V_VOID);
        if (again != V_VOID) { x = again; break; }   /* a shared tail */
        val_t cell = scm_cons_src(V_FALSE, V_NIL, pair_src(x));
        hash_set(memo, x, cell);
        gc_wb_slot(&as_pair(cell)->car, copy_tree(vcar(x), memo));
        if (vis_nil(head)) head = cell; else gc_wb_slot(&as_pair(last)->cdr, cell);
        last = cell;
        x = vcdr(x);
        if (!vis_pair(x)) x = copy_tree(x, memo);
    }
    if (vis_nil(head)) return x;
    gc_wb_slot(&as_pair(last)->cdr, x);
    return head;
}
static val_t copied(val_t x) {
    return vis_pair(x) || vis_vector(x) ? copy_tree(x, hash_make(SET_CMP_EQ)) : x;
}

/* x with every syntax object replaced by its datum, as a copy (see
 * copy_tree), each node once (memo), so shared structure costs its size. */
static val_t strip_copy(val_t x, val_t memo) {
    check_c_stack_depth("syntax");
    if (vis_stx(x)) {
        val_t d = as_stx(x)->datum;
        if (!vis_pair(d) && !vis_vector(d) && !vis_stx(d)) return d;
        val_t had = hash_ref(memo, x, V_VOID);
        if (had != V_VOID) return had;
        val_t r = strip_copy(d, memo);   /* a cycle back to x passes a pair or vector of d first */
        hash_set(memo, x, r);
        return r;
    }
    if (!vis_pair(x) && !vis_vector(x)) return x;
    val_t had = hash_ref(memo, x, V_VOID);
    if (had != V_VOID) return had;
    if (vis_vector(x)) {
        Vector *vec = as_vec(x);
        Vector *nv = CURRY_NEW_FLEX(Vector, vec->len);
        nv->hdr.type = T_VECTOR; nv->hdr.flags = 0; nv->len = vec->len;
        for (uint32_t i = 0; i < vec->len; i++) nv->data[i] = V_FALSE;
        hash_set(memo, x, vptr(nv));
        for (uint32_t i = 0; i < vec->len; i++) gc_wb_slot(&nv->data[i], strip_copy(vec->data[i], memo));
        return vptr(nv);
    }
    val_t head = V_NIL, last = V_NIL;
    while (vis_pair(x)) {
        val_t again = hash_ref(memo, x, V_VOID);
        if (again != V_VOID) { x = again; goto done; }
        val_t cell = scm_cons_src(V_FALSE, V_NIL, pair_src(x));
        hash_set(memo, x, cell);
        gc_wb_slot(&as_pair(cell)->car, strip_copy(vcar(x), memo));
        if (vis_nil(head)) head = cell; else gc_wb_slot(&as_pair(last)->cdr, cell);
        last = cell;
        x = vcdr(x);
    }
    x = strip_copy(x, memo);
done:
    if (vis_nil(head)) return x;
    gc_wb_slot(&as_pair(last)->cdr, x);
    return head;
}

/* Any run-time data (it may be circular): only data holding syntax objects
 * is rebuilt, and a cycle in such data is refused first. */
val_t expand_syntax_to_datum(val_t v) {
    if (vis_stx(v) && !vis_pair(as_stx(v)->datum) && !vis_vector(as_stx(v)->datum) && !vis_stx(as_stx(v)->datum))
        return as_stx(v)->datum;   /* an identifier or a constant */
    if (!vis_stx(v) && !has_stx_any(v)) return v;
    compiler_check_finite_datum(v, "syntax->datum");
    return strip_copy(v, hash_make(SET_CMP_EQ));
}

val_t expand_datum_to_syntax(val_t ctx, val_t d) {
    pthread_once(&g_once, init_core);
    if (vis_stx(d)) return d;
    /* the syntax procedures rebuild their data, which a cycle makes endless */
    compiler_check_finite_datum(d, "datum->syntax");
    Stx *c = as_stx(ctx);
    d = copied(d);
    return mk(d, c->scopes, c->src, NULL, has_stx_any(d));
}

bool expand_bound_identifier_eq(val_t a, val_t b) {
    return id_sym(a) == id_sym(b) && sset_equal(as_stx(a)->scopes, as_stx(b)->scopes);
}

bool expand_free_identifier_eq(val_t a, val_t b) {
    pthread_once(&g_once, init_core);
    return ex_same_binding(resolve(a), resolve(b));
}

val_t expand_temporary(void) {
    pthread_once(&g_once, init_core);
    return qs_temp();
}

/* ---- define-record-type (2e-2) ----------------------------------------------
 * A record type definition, as the plain definitions it means:
 *
 *   (begin (define make-name (lambda (f ...) (%record-ctor RTD f ...)))
 *          (define name? (lambda (o) (%record-pred? RTD o)))
 *          (define name-f (lambda (o) (%record-ref o 'i RTD))) ...
 *          (define name-f-set! (lambda (o v) (%record-set! o 'i v RTD))) ...
 *          (define RTD (%make-record-type 'name '(field ...) [parent]))
 *          [(define name RTD)]                       ; R6RS: the type's name
 *          (define HIDDEN (begin (%rtd-set-constructor! RTD make-name) ...)))
 *
 * record_type.c's parser (shared with the compiler) says what to define.
 * RTD is a fresh name (record_type_fresh_ref), unique across processes as
 * a .scc needs; the procedures' parameters are fresh uninterned locals. The
 * procedures are recorded on the type (for record-type-constructor and the
 * like) in one definition after the others, since a body takes no
 * expressions among its definitions; at top level, where it may, that is
 * a plain expression. A defined name means what bind_definition bound it
 * to (the type name's scopes); a (parent p) name is resolved where it is
 * written. Malformed: V_VOID, and the form goes to the compiler as before,
 * which raises its error. */

static val_t rgen(val_t head, val_t rest, uint32_t src) {
    return scm_cons_src(head, rest, PAIR_GENERATED | (uint32_t)PAIR_LINE(src));
}

/* record_type.c's body for a procedure, with each parameter replaced by
 * its fresh local (map: symbol -> local). A generated pair keeps its head
 * (a %-procedure, or quote for a field index); a parameter named quote or
 * %record-ctor is still a parameter everywhere else. */
static val_t rec_subst(val_t x, val_t map) {
    if (vis_symbol(x)) return hash_ref(map, x, x);
    if (!vis_pair(x)) return x;
    if (pair_generated(x)) {
        if (vcar(x) == S_QUOTE) return x;
        return scm_cons_src(vcar(x), rec_subst(vcdr(x), map), pair_src(x));
    }
    return scm_cons_src(rec_subst(vcar(x), map), rec_subst(vcdr(x), map), pair_src(x));
}

/* Fresh locals for params (a list, or a rest symbol), each also put in map. */
static val_t rec_temps(val_t params, val_t map) {
    if (vis_symbol(params)) {
        val_t t = fresh_local(as_sym(params)->data);
        hash_set(map, params, t);
        return t;
    }
    Out o = { V_NIL };
    for (; vis_pair(params); params = vcdr(params)) {
        val_t t = fresh_local(as_sym(vcar(params))->data);
        hash_set(map, vcar(params), t);
        out_add(&o, t, 0);
    }
    return out_done(&o, V_NIL);
}

static val_t expand_record(val_t v, val_t items) {
    if (list_len(items) < 2 || !is_id(nth(items, 1))) return V_VOID;
    val_t rtd = record_type_fresh_ref();
    RecordTypeSpec spec;
    ExnHandler h;
    bool raised = false;
    SCM_PROTECT(h, record_type_build_spec(vcdr(strip(v)), rtd, &spec), raised = true);
    if (raised) return V_VOID;
    uint32_t src = src_of(v);
    Stx *ts = as_stx(nth(items, 1));
    RecordType *rt = as_rtd(spec.rtd_val);
    val_t fields = V_NIL;
    for (int i = (int)rt->nfields - 1; i >= 0; i--) fields = scm_cons(rt->field_names[i], fields);
    val_t mk_args = scm_cons(rgen(S_QUOTE, scm_cons(rt->name, V_NIL), src),
                             scm_cons(rgen(S_QUOTE, scm_cons(fields, V_NIL), src), V_NIL));
    if (!vis_false(spec.parent)) {   /* the (parent p) clause's own p */
        val_t pid = V_FALSE;
        for (val_t p = drop(items, 2); vis_pair(p); p = vcdr(p)) {
            val_t c = vcar(p);
            if (!is_list_stx(c)) continue;
            val_t ct, ci = stx_list(c, &ct);
            if (vis_pair(ci) && is_id(vcar(ci)) && id_sym(vcar(ci)) == sym_intern_cstr("parent") &&
                vis_pair(vcdr(ci)) && is_id(vcadr(ci)))
                pid = vcadr(ci);
        }
        if (pid == V_FALSE) return V_VOID;
        mk_args = scm_cons(vcar(mk_args), scm_cons(vcadr(mk_args), scm_cons(var_of(pid), V_NIL)));
    }
    /* The procedures first, so an error about where the form stands names
     * one of them, as the compiler's did; they read RTD only when called. */
    Out o = { V_NIL }, set = { V_NIL }, typename = { V_NIL };
    val_t ids = record_name_ids(items, spec.count);
    for (int i = 0; i < spec.count; i++, ids = vis_pair(ids) ? vcdr(ids) : ids) {
        RecordBinding *b = &spec.bindings[i];
        val_t name = var_of(vis_pair(ids) ? vcar(ids) : mk(b->name, ts->scopes, ts->src, NULL, false));
        if (b->role == RTD_ROLE_TYPENAME) {
            out_add(&typename, rgen(S_DEFINE, scm_cons(name, scm_cons(rtd, V_NIL)), src), src);
            continue;
        }
        val_t map = hash_make(SET_CMP_EQ);
        val_t temps = rec_temps(b->params, map);
        val_t lam = rgen(S_LAMBDA, scm_cons(temps, rec_subst(b->body, map)), src);
        out_add(&o, rgen(S_DEFINE, scm_cons(name, scm_cons(lam, V_NIL)), src), src);
        const char *setter = b->role == RTD_ROLE_CONSTRUCTOR ? "%rtd-set-constructor!"
                           : b->role == RTD_ROLE_PREDICATE   ? "%rtd-set-predicate!"
                           : b->role == RTD_ROLE_ACCESSOR    ? "%rtd-set-accessor!" : "%rtd-set-mutator!";
        val_t args = scm_cons(name, V_NIL);
        if (b->role == RTD_ROLE_ACCESSOR || b->role == RTD_ROLE_MUTATOR)
            args = scm_cons(vfix(b->field_index), args);
        out_add(&set, rgen(sym_intern_cstr(setter), scm_cons(rtd, args), src), src);
    }
    /* RTD's value: ((lambda (t) (%rtd-set-...! t proc) ... t) (%make-record-type ...)),
     * the procedures being defined already. */
    val_t made = rgen(sym_intern_cstr("%make-record-type"), mk_args, src);
    val_t sets = out_done(&set, V_NIL);
    if (vis_pair(sets)) {
        val_t t = fresh_local("rtd");
        val_t map = hash_make(SET_CMP_EQ);
        hash_set(map, rtd, t);
        Out body = { V_NIL };
        for (val_t p = sets; vis_pair(p); p = vcdr(p)) out_add(&body, rec_subst(vcar(p), map), src);
        out_add(&body, t, src);
        made = rgen(rgen(S_LAMBDA, scm_cons(scm_cons(t, V_NIL), out_done(&body, V_NIL)), src),
                    scm_cons(made, V_NIL), src);
    }
    out_add(&o, rgen(S_DEFINE, scm_cons(rtd, scm_cons(made, V_NIL)), src), src);
    for (val_t p = out_done(&typename, V_NIL); vis_pair(p); p = vcdr(p)) out_add(&o, vcar(p), src);
    return rgen(S_BEGIN, out_done(&o, V_NIL), src);
}

/* ---- define-rule, define-ruleset (2e-2) ---------------------------------------
 * One (pattern -> template [#:when guard]) clause, as the compiler built it:
 *   (%define-rule! 'pattern '(pv ...) guard action ruleset)
 * action (lambda (pv ...) template), guard (lambda (pv ...) guard) or #f,
 * ruleset 'name or #f. The pattern's variables (sx_pattern_vars) are
 * bound as the lambdas' parameters, with the scopes the pattern is written
 * with; the template and guard are expanded where they stand, so a local
 * of the enclosing code is seen. V_VOID if the clause is malformed. */
static val_t rule_lambda(val_t ps, val_t pvars, val_t expr) {
    Scope *sc = binder_scope();
    val_t seen = V_NIL;
    Stx *pst = as_stx(ps);
    Out o = { V_NIL };
    for (val_t p = pvars; vis_pair(p); p = vcdr(p))
        out_add(&o, bind_unique(stx_scope(mk(vcar(p), pst->scopes, pst->src, NULL, false), sc, false), &seen), 0);
    return rgen(S_LAMBDA, scm_cons(out_done(&o, V_NIL), expand_body(list_scope(scm_cons(expr, V_NIL), sc))),
                src_of(expr));
}

static val_t rule_call(val_t clause_items, val_t ruleset, uint32_t src) {
    if (list_len(clause_items) < 3) return V_VOID;
    val_t ps = nth(clause_items, 0), tmpl = nth(clause_items, 2);
    val_t guard = V_FALSE;
    val_t trailing = drop(clause_items, 3);
    if (vis_pair(trailing) && strip(vcar(trailing)) == S_KW_WHEN && vis_pair(vcdr(trailing)))
        guard = vcadr(trailing);
    val_t pattern = strip(ps);
    val_t pvars = sx_pattern_vars(pattern);
    if (scm_list_length(pvars) < 0) return V_VOID;
    for (val_t p = pvars; vis_pair(p); p = vcdr(p)) if (!vis_symbol(vcar(p))) return V_VOID;
    val_t action = rule_lambda(ps, pvars, tmpl);
    val_t glam = guard == V_FALSE ? V_FALSE : rule_lambda(ps, pvars, guard);
    return rgen(sym_intern_cstr("%define-rule!"),
                scm_cons(rgen(S_QUOTE, scm_cons(pattern, V_NIL), src),
                 scm_cons(rgen(S_QUOTE, scm_cons(pvars, V_NIL), src),
                  scm_cons(glam, scm_cons(action, scm_cons(ruleset, V_NIL))))), src);
}

/* (define-rule clause ...) is one clause; (define-ruleset name clause ...)
 * a begin of one call per clause (a malformed clause skipped, as the
 * compiler did), or nothing (void) without one. */
static val_t expand_rules(val_t v, val_t items, bool set) {
    uint32_t src = src_of(v);
    if (!set) return rule_call(vcdr(items), V_FALSE, src);
    if (list_len(items) < 2) return V_VOID;
    val_t name = rgen(S_QUOTE, scm_cons(strip(nth(items, 1)), V_NIL), src);
    Out o = { V_NIL };
    for (val_t p = drop(items, 2); vis_pair(p); p = vcdr(p)) {
        if (!is_list_stx(vcar(p))) continue;
        val_t ct, ci = stx_list(vcar(p), &ct);
        if (list_len(ci) < 3) continue;
        val_t call = rule_call(ci, name, src);
        if (call == V_VOID) return V_VOID;
        out_add(&o, call, src);
    }
    val_t calls = out_done(&o, V_NIL);
    return vis_pair(calls) ? rgen(S_BEGIN, calls, src) : V_VOID;
}

/* ---- Core forms ------------------------------------------------------------ */

static val_t expand_core(val_t v, int core, val_t items) {
    Kind k = core_forms[core].k;
    int n = list_len(items);
    switch (k) {
    case K_QUOTE:
        return passed(v, core);
    case K_SYMBOLIC:   /* a core form, as define is: it defines wherever it stands (2e-2) */
        return passed(v, core);

    /* Passed through to the compiler, which reads them itself; a reference
     * to an enclosing local (a define-rule guard, a record protocol) must
     * still reach the renamed local. */
    case K_RAW:
        if (*core_forms[core].sym == S_DEFINE_RULE || *core_forms[core].sym == S_DEFINE_RULESET) {
            val_t out = expand_rules(v, items, *core_forms[core].sym == S_DEFINE_RULESET);
            if (out != V_VOID) return out;
        }
        return passed_raw(v, core);
    case K_DEFINE_RECORD_TYPE: {
        val_t out = expand_record(v, items);
        return out != V_VOID ? out : passed_raw(v, core);
    }

    case K_QUASIQUOTE:   /* (quasiquote t extra ...): the compiler takes t only */
        if (n < 2) return passed(v, core);
        return form(v, core, scm_cons(qq(nth(items, 1), 1, hash_make(SET_CMP_EQ)), V_NIL));

    case K_EXPRS:
        return derived(v, core, expand_exprs(vcdr(items)));   /* when, unless, delay ... */
    case K_BEGIN: {
        /* A define-syntax in a begin used as an expression (a curry
         * extension) is seen by the forms after it: at the top level it is
         * a top-level macro; in a body or a transformer expression, in a
         * scope of its own on them. */
        Out o = { V_NIL };
        for (val_t p = vcdr(items); vis_pair(p); p = vcdr(p)) {
            val_t f = vcar(p);
            if (kind_of(f) == K_DEFINE_SYNTAX) {
                val_t ft, fi = stx_list(f, &ft);
                if (vis_nil(ft) && list_len(fi) == 3 && is_id(nth(fi, 1))) {
                    val_t id = nth(fi, 1);
                    /* in a transformer expression, (define-syntax k (begin
                     * (define-syntax k inner) outer)), local as in a body: a
                     * top-level one took over the name being defined (#1042) */
                    if (g_body_depth == 0 && g_xform_depth != 0 && !has_binder_scope(as_stx(id)->scopes)) {
                        bind_top_macro(id, nth(fi, 2));
                    } else {
                        Scope *sc = binder_scope();
                        p = scm_cons(stx_scope(f, sc, false), list_scope(vcdr(p), sc));
                        f = vcar(p);
                        fi = stx_list(f, &ft);
                        bind_macro(nth(fi, 1), nth(fi, 2));
                    }
                }
            }
            out_stx(&o, expand_expr(f), f);
        }
        return form(v, core, out_done(&o, V_NIL));
    }

    case K_COND_EXPAND: {
        val_t body = cond_expand_pick(v, items);
        return scm_cons_src(S_BEGIN, expand_exprs(body), src_of(v));
    }

    case K_INCLUDE: {
        val_t got = include_forms(v, items, *core_forms[core].sym == S_INCLUDE_CI);
        if (got == V_VOID) return passed(v, core);
        return scm_cons_src(S_BEGIN, expand_exprs(got), src_of(v));
    }

    case K_DEFINE: {
        if (n < 2) return passed(v, core);
        val_t target = nth(items, 1);
        /* #557: a top-level define of a form name hides the form from here
         * on, for this define's own body too */
        {
            val_t nid = is_id(target) ? target : V_FALSE;
            if (is_list_stx(target)) { val_t t0, t1 = stx_list(target, &t0); nid = vcar(t1); }
            if (nid != V_FALSE && is_id(nid) && vis_fixnum(resolve(nid))) compiler_note_form_defined(id_sym(nid));
        }
        if (is_id(target))
            return form(v, core, scm_cons_src(var_of(target), expand_exprs(drop(items, 2)), src_of(target)));
        if (!is_list_stx(target)) return passed(v, core);
        val_t tt, ti = stx_list(target, &tt);
        if (!is_id(vcar(ti))) return passed(v, core);   /* curried define: the compiler's error */
        val_t name = var_of(vcar(ti));
        /* the formals: what follows the name, as syntax */
        Out fo = { V_NIL };
        for (val_t p = vcdr(ti); vis_pair(p); p = vcdr(p)) out_add(&fo, vcar(p), 0);
        val_t raw_formals = out_done(&fo, tt);
        val_t fs = vis_stx(raw_formals) ? raw_formals   /* (define (f . rest) ...) */
                 : mk(raw_formals, as_stx(target)->scopes, src_of(target), NULL, true);
        val_t lp = lambda_parts(fs, drop(items, 2));
        if (lp == V_VOID) return passed(v, core);
        return form(v, core, scm_cons_src(scm_cons_src(name, vcar(lp), src_of(target)), vcdr(lp), src_of(target)));
    }

    case K_DEFINE_VALUES: {
        if (n != 3) return passed(v, core);
        val_t target = nth(items, 1);
        val_t f;
        if (is_id(target)) f = var_of(target);
        else if (vis_nil(as_stx(target)->datum)) f = V_NIL;
        else if (is_list_stx(target)) {
            val_t tt, ti = stx_list(target, &tt);
            Out o = { V_NIL };
            for (val_t p = ti; vis_pair(p); p = vcdr(p)) {
                if (!is_id(vcar(p))) return passed(v, core);
                out_stx(&o, var_of(vcar(p)), vcar(p));
            }
            if (!vis_nil(tt) && !is_id(tt)) return passed(v, core);
            f = out_done(&o, vis_nil(tt) ? V_NIL : var_of(tt));
        } else return passed(v, core);
        return form(v, core, scm_cons_src(f, scm_cons(expand_expr(nth(items, 2)), V_NIL), src_of(target)));
    }

    case K_DEFINED_P:
        if (n != 2 || !is_id(nth(items, 1))) return passed(v, core);
        return form(v, core, scm_cons(var_of(nth(items, 1)), V_NIL));

    case K_SET:
        if (n != 3 || !is_id(nth(items, 1))) return passed(v, core);
        return form(v, core, scm_cons_src(var_of(nth(items, 1)),
                                          scm_cons(expand_expr(nth(items, 2)), V_NIL), src_of(nth(items, 1))));

    case K_LAMBDA: {
        if (n < 3) return passed(v, core);
        val_t lp = lambda_parts(nth(items, 1), drop(items, 2));
        if (lp == V_VOID) return passed(v, core);
        return form(v, core, lp);
    }

    case K_LET:               return expand_let(v, core, items);
    case K_LET_STAR:          return expand_let_seq(v, core, items, false);
    case K_LETREC:            return expand_let_seq(v, core, items, true);
    case K_LET_VALUES:        return expand_let_values(v, core, items, false);
    case K_LET_STAR_VALUES:   return expand_let_values(v, core, items, true);
    case K_DO:                return expand_do(v, core, items);

    case K_COND:
        return derived(v, core, expand_clauses(vcdr(items), false));

    case K_CASE:
        if (n < 2) malformed(v, core);
        return derived(v, core, scm_cons(expand_expr(nth(items, 1)), expand_clauses(drop(items, 2), true)));

    case K_RECEIVE: {
        if (n < 3) return form(v, core, expand_exprs(vcdr(items)));   /* (receive [t]): the actors' procedure */
        val_t e = expand_expr(nth(items, 2));
        Scope *sc = binder_scope();
        val_t seen = V_NIL;
        val_t f = bind_formals(nth(items, 1), sc, &seen);
        if (f == V_VOID) malformed(v, core);
        return derived(v, core, scm_cons(f, scm_cons(e, expand_body(list_scope(drop(items, 3), sc)))));
    }

    case K_CASE_LAMBDA: {
        /* each clause as a lambda's (formals body ...), then lowered */
        Out o = { V_NIL };
        for (val_t p = vcdr(items); vis_pair(p); p = vcdr(p)) {
            if (!is_list_stx(vcar(p))) malformed(v, core);
            val_t ct, ci = stx_list(vcar(p), &ct);
            if (!vis_nil(ct) || list_len(ci) < 2) malformed(v, core);
            val_t lp = lambda_parts(vcar(ci), vcdr(ci));
            if (lp == V_VOID) malformed(v, core);
            out_stx(&o, lp, vcar(p));
        }
        return derived(v, core, out_done(&o, V_NIL));
    }

    case K_PARAMETERIZE: {
        if (n < 2) malformed(v, core);
        val_t ps = nth(items, 1);
        val_t pl = V_NIL, pt = V_NIL;
        if (is_list_stx(ps)) { pl = stx_list(ps, &pt); if (!vis_nil(pt)) malformed(v, core); }
        else if (!vis_nil(as_stx(ps)->datum)) malformed(v, core);
        Out o = { V_NIL };
        for (val_t p = pl; vis_pair(p); p = vcdr(p)) {
            if (!is_list_stx(vcar(p))) malformed(v, core);
            val_t bt, bi = stx_list(vcar(p), &bt);
            if (!vis_nil(bt) || list_len(bi) != 2) malformed(v, core);
            out_stx(&o, scm_cons_src(expand_expr(vcar(bi)), scm_cons(expand_expr(nth(bi, 1)), V_NIL),
                                     src_of(vcar(p))), vcar(p));
        }
        return derived(v, core, scm_cons_src(out_done(&o, V_NIL), expand_body(drop(items, 2)), src_of(ps)));
    }

    case K_GUARD: {
        if (n < 2 || !is_list_stx(nth(items, 1))) malformed(v, core);
        val_t spec = nth(items, 1);
        val_t st, si = stx_list(spec, &st);
        if (!vis_nil(st) || !is_id(vcar(si))) malformed(v, core);
        Scope *sc = binder_scope();
        val_t u = bind_local(stx_scope(vcar(si), sc, false));
        val_t clauses = expand_clauses(list_scope(vcdr(si), sc), false);
        return derived(v, core, scm_cons_src(scm_cons_src(u, clauses, src_of(spec)),
                                             expand_body(drop(items, 2)), src_of(spec)));
    }

    case K_DEFINE_SYNTAX:
        /* (define-syntax name transformer): bound already (a body's first
         * pass, or expand_top), and every use is expanded here. A local one
         * (in a body) leaves nothing for the compiler; a top-level one is
         * defined in the environment, for later units, eval and the .scc
         * cache. */
        if (n != 3 || !is_id(nth(items, 1))) {
            /* in a body the compiler never sees it, so the error is here;
             * an extra operand is one anywhere */
            if (n >= 2 && is_id(nth(items, 1)) && (n > 3 || has_binder_scope(as_stx(nth(items, 1))->scopes)))
                scm_raise(V_FALSE, "define-syntax: expected (define-syntax keyword transformer)");
            if (n >= 2 && !is_id(nth(items, 1)))
                scm_raise(V_FALSE, "define-syntax: the keyword must be an identifier");
            return passed(v, core);   /* (define-syntax) or (define-syntax m): the compiler's error */
        }
        {   /* bound already (a body's first pass, expand_top, a begin), so
             * a macro now, or a form's name a macro took over (#557: the form
             * stays bound); anything else stands where no definition can,
             * an operand of when, say */
            val_t id = nth(items, 1);
            const Scope *home = as_stx(id)->scopes->env;
            /* (a top-level one whose keyword another library's template
             * wrote resolves there, not here: bind_top_macro bound it by
             * its name, as below) */
            bool foreign = g_body_depth == 0 && home && home != env_scope(target_env());
            val_t mb = resolve(id);
            if (!foreign && !is_sr_raw(mb) && !vis_fixnum(mb))
                scm_raise(V_FALSE, "define-syntax: only at the top level or in a body, before its expressions");
        }
        if (g_body_depth > 0)
            return scm_cons_src(S_BEGIN, V_NIL, src_of(v));
        if (has_binder_scope(as_stx(nth(items, 1))->scopes)) {
            /* A keyword with a binder scope at the top level is local (a
             * begin's, bound by bind_macro), unless expand_top bound it as a
             * top-level macro (bind_top_macro), as when a macro defined in a
             * let writes it: then the compiled code defines it too, or a run
             * from the .scc cache, which does not expand, did not have it
             * (#1045) */
            val_t id = nth(items, 1), b = resolve(id);
            if (!is_sr_raw(b) || b != resolve(top_id(id_sym(id), as_stx(id)->src)))
                return scm_cons_src(S_BEGIN, V_NIL, src_of(v));
        }
        {
            /* A top-level name is one name (bind_top_macro): a keyword a
             * library's template wrote is looked up as the program's own
             * name, where bind_top_macro put the macro. Looked up in the
             * library's environment, it was not found, and the transformer
             * went to the compiler as an expression ("unbound variable: _",
             * #1050). */
            val_t id = nth(items, 1);
            const Scope *home = as_stx(id)->scopes->env;
            if (home && home != env_scope(target_env())) id = top_id(id_sym(id), as_stx(id)->src);
            return form(v, core, scm_cons(id_sym(id), scm_cons(transformer_out(id, nth(items, 2)), V_NIL)));
        }

    case K_LET_SYNTAX: {
        /* (let-syntax ((name transformer) ...) body ...): the names are
         * bound in a scope on the body (and, for letrec-syntax, on the
         * transformers too), and every use is expanded here, so the
         * compiler gets (let () body ...), or for no body (begin). */
        bool rec = *core_forms[core].sym == S_LETREC_SYNTAX;
        const char *who = rec ? "letrec-syntax" : "let-syntax";
        if (n < 2) scm_raise(V_FALSE, "%s: the bindings are missing", who);
        val_t bindings = nth(items, 1), bt = V_NIL, bl = V_NIL;
        if (is_list_stx(bindings)) bl = stx_list(bindings, &bt);
        else if (!(vis_stx(bindings) && vis_nil(as_stx(bindings)->datum)))
            scm_raise(V_FALSE, "%s: the bindings must be a list", who);
        if (!vis_nil(bt)) scm_raise(V_FALSE, "%s: the bindings must be a list", who);
        for (val_t p = bl; vis_pair(p); p = vcdr(p)) {
            val_t xt = V_NIL, xi = is_list_stx(vcar(p)) ? stx_list(vcar(p), &xt) : V_NIL;
            if (!vis_nil(xt) || list_len(xi) != 2 || !is_id(vcar(xi)))
                scm_raise(V_FALSE, "%s: each binding must be (keyword transformer)", who);
        }
        Scope *sc = binder_scope();
        for (val_t p = bl; vis_pair(p); p = vcdr(p)) {
            val_t xt, xi = stx_list(vcar(p), &xt);
            bind_macro(stx_scope(vcar(xi), sc, false), rec ? stx_scope(nth(xi, 1), sc, false) : nth(xi, 1));
        }
        if (n < 3) return scm_cons_src(S_BEGIN, V_NIL, src_of(v));
        return scm_cons_src(S_LET, scm_cons_src(V_NIL, expand_body(list_scope(drop(items, 2), sc)),
                                                src_of(bindings)), src_of(v));
    }

    case K_WITH_ASSUMPTIONS: {
        if (n < 2) malformed(v, core);
        val_t cs = nth(items, 1);
        if (!vis_stx(cs) || !(vis_pair(as_stx(cs)->datum) || vis_nil(as_stx(cs)->datum)))
            malformed(v, core);
        val_t ct = V_NIL, ci = vis_nil(as_stx(cs)->datum) ? V_NIL : stx_list(cs, &ct);
        if (!vis_nil(ct)) malformed(v, core);
        Out o = { V_NIL };
        for (val_t p = ci; vis_pair(p); p = vcdr(p)) {
            val_t c = vcar(p);
            if (!is_list_stx(c)) { out_stx(&o, strip(c), c); continue; }
            val_t xt, xi = stx_list(c, &xt);
            val_t var = is_id(vcar(xi)) ? var_of(vcar(xi)) : strip(vcar(xi));
            Out ko = { V_NIL };
            for (val_t q = vcdr(xi); vis_pair(q); q = vcdr(q)) out_stx(&ko, strip(vcar(q)), vcar(q));
            out_stx(&o, scm_cons_src(var, out_done(&ko, vis_nil(xt) ? V_NIL : strip(xt)), src_of(c)), c);
        }
        return derived(v, core, scm_cons_src(out_done(&o, V_NIL), expand_body(drop(items, 2)), src_of(cs)));
    }

    case K_DEFINE_ALGEBRA:   /* a core form, as define is: it defines wherever it stands (2e-2) */
        return form(v, core, expand_exprs(vcdr(items)));

    case K_SYNTAX_CASE: return expand_syntax_case(v, items);
    case K_WITH_SYNTAX: return expand_with_syntax(v, items);
    case K_QUASISYNTAX: return expand_quasisyntax(v, items);
    case K_SYNTAX:
        if (n != 2) scm_raise(V_FALSE, "syntax: expected (syntax template)");
        return expand_template(nth(items, 1));
    }
    return passed(v, core);
}

static bool is_rules_head(val_t sym) {
    return sym == S_SYNTAX_RULES || lang_translate(sym) == S_SYNTAX_RULES;
}

/* (syntax-rules ...) as an expression, not a define-syntax's whole
 * transformer: in (begin (side-effect) (syntax-rules ...)), say. Its value
 * is the macro, parsed here with its scopes, as the whole transformer
 * would be; define-syntax and the environment's macros take it. */
static val_t expand_rules_expr(val_t v) {
    SrMacro *m = sr_parse(v, S_SYNTAX_RULES);
    if (!m) scm_raise(V_FALSE, "syntax-rules: malformed (expected (syntax-rules (literal ...) (pattern template) ...))");
    MacroB *mb = new_macro(S_SYNTAX_RULES, as_stx(v)->scopes);
    mb->m = m;
    return quoted(cptr_of(mb, XCPTR_MACRO));
}

/* A macro's keyword where an expression is: an error when it runs, as
 * "unbound variable" is for a name no one defined. (It was compiled as the
 * global variable of that name, and a global macro's transformer object
 * was its value, #1049; there are no identifier macros.) */
static val_t keyword_as_variable(val_t id) {
    val_t exn = V_FALSE;
    ExnHandler h;
    SCM_PROTECT(h, scm_raise(V_FALSE, "%s: a macro keyword cannot be used as a variable",
                             sym_cstr(id_sym(id))), exn = h.exn);
    return compiler_deferred_raise(exn);
}

/* Whether id, which resolves to the core form b, is an alias of it, a
 * name that is not one of the form's own spellings: (define-syntax my-if
 * if), a let-syntax's, an import's rename. As a variable an alias is a
 * keyword (at the top level the compiled code would read the Syntax
 * object); a core form's own names stay unbound variables. */
static bool form_alias_named(val_t id, val_t b) {
    int i = core_form_of(b);
    return i >= 0 && lang_translate(id_sym(id)) != expand_core_form_name(i);
}

static val_t expand_expr(val_t v) {
    check_c_stack_depth("expand");
    unsigned steps = 0;
    for (;;) {
        Stx *s = as_stx(v);
        val_t d = s->datum;
        if (vis_symbol(d)) {
            val_t b = resolve(v);
            return is_sr_raw(b) || form_alias_named(v, b) ? keyword_as_variable(v) : var_of(v);
        }
        if (!vis_pair(d)) return strip(v);
        /* the head first: a macro use is not taken apart (that would cost
         * the length of its operands at every step of a macro walking them) */
        val_t h = vcar(d);
        val_t hs = child(h, s, src_of(v));
        val_t b = is_id(hs) ? resolve_head(hs) : V_FALSE;
        if (is_sr(b)) {
            count_expansion(&steps, v, mb_of(b));
            v = expand_use(v, mb_of(b), NULL);
            continue;
        }
        val_t tail, items = stx_list(v, &tail);
        val_t head = vcar(items);
        if (is_id(head)) {
            if (vis_fixnum(b)) {
                if (!vis_nil(tail))   /* the message the compiler gave */
                    scm_raise(V_FALSE, "%s: malformed form (the operands are not a proper list)",
                              sym_cstr(head_out((int)vunfix(b))));
                return expand_core(v, (int)vunfix(b), items);
            }
            if (b == id_sym(head) && sym_is_interned(b) && is_rules_head(b) && !compiler_name_is_value(b))
                return expand_rules_expr(v);   /* not a program's own syntax-rules */
        }
        if (!vis_nil(tail)) return strip(v);   /* a dotted call: the compiler's error */
        return expand_exprs(items);
    }
}

/* A top-level form: macro uses are expanded until it is a core form;
 * begin, cond-expand and include splice, so a define-syntax in them is a
 * top-level one; a define-syntax binds its macro for the later forms. */
static val_t expand_top(val_t v) {
    check_c_stack_depth("expand");
    unsigned steps = 0;
    MacroB *m;
    while ((m = macro_use(v)) != NULL) {
        count_expansion(&steps, v, m);
        v = expand_use(v, m, NULL);
    }
    int core = core_of(v);
    if (core < 0) return expand_expr(v);
    val_t tail, items = stx_list(v, &tail);
    if (!vis_nil(tail)) return expand_expr(v);
    Kind k = core_forms[core].k;
    val_t parts = V_VOID;
    if (k == K_BEGIN) parts = vcdr(items);
    else if (k == K_COND_EXPAND) parts = cond_expand_pick(v, items);
    else if (k == K_INCLUDE) parts = include_forms(v, items, *core_forms[core].sym == S_INCLUDE_CI);
    if (parts != V_VOID) {
        Out o = { V_NIL };
        for (val_t p = parts; vis_pair(p); p = vcdr(p)) out_stx(&o, expand_top(vcar(p)), vcar(p));
        return scm_cons_src(S_BEGIN, out_done(&o, V_NIL), src_of(v));
    }
    int n = list_len(items);
    if (k == K_DEFINE_SYNTAX && n == 3 && is_id(nth(items, 1)))
        bind_top_macro(nth(items, 1), nth(items, 2));
    else if (k == K_DEFINE && n >= 2) {
        val_t t = nth(items, 1);
        if (is_list_stx(t)) { val_t tt; t = vcar(stx_list(t, &tt)); }
        unbind_top_macro(t);
    } else if (k == K_DEFINE_RECORD_TYPE) {
        RecordTypeSpec spec;
        ExnHandler h;
        bool raised = false;
        SCM_PROTECT(h, record_type_build_spec(vcdr(strip(v)), V_FALSE, &spec), raised = true);
        if (!raised)
            for (int i = 0; i < spec.count; i++)
                if (vis_symbol(spec.bindings[i].name))
                    unbind_top_macro(top_id(spec.bindings[i].name, src_of(v)));
    } else if (k == K_DEFINE_VALUES && n >= 2 && is_list_stx(nth(items, 1))) {
        val_t tt, ti = stx_list(nth(items, 1), &tt);
        for (; vis_pair(ti); ti = vcdr(ti)) unbind_top_macro(vcar(ti));
        unbind_top_macro(tt);
    } else if (k == K_DEFINE_VALUES && n >= 2) {
        unbind_top_macro(nth(items, 1));
    }
    return expand_core(v, core, items);
}

/* A use of a procedural macro that the compiler met (see tagged_proc):
 * the form expanded here, as an expression of the environment compiled in. */
static val_t xt_call(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    pthread_once(&g_once, init_core);
    val_t f = av[0];
    uint64_t lo = g_prune_lo;
    g_prune_lo = scope_next_id();
    val_t out = V_VOID;
    ExnHandler h;
    bool raised = false;
    int depth = g_body_depth, xform = g_xform_depth;   /* no compile's mark here: the form is top level */
    g_body_depth = 0;
    g_xform_depth = -1;
    SCM_PROTECT(h, out = expand_expr(stx_make(f, top_set(), pair_src(f))), raised = true);
    g_body_depth = depth;
    g_xform_depth = xform;
    g_prune_lo = lo;
    if (raised) scm_raise_val(h.exn);
    return out;
}

void expand_register(val_t env) {
    env_define(env, sym_intern_cstr("%expander-transformer"), mkprim("%expander-transformer", prim_xt, 2, 3));
    env_define(env, sym_intern_cstr("%form-alias"), mkprim("%form-alias", prim_form_alias_of, 1, 1));
}

val_t expand_toplevel(val_t f) {
    pthread_once(&g_once, init_core);
    uint32_t src = pair_src(f);
    uint64_t lo = g_prune_lo;
    g_prune_lo = scope_next_id();   /* a template in run-time code drops this form's binding scopes */
    val_t out = V_VOID;
    ExnHandler h;
    bool raised = false;
    SCM_PROTECT(h, out = expand_top(stx_make(f, top_set(), src)), raised = true);
    g_prune_lo = lo;
    if (raised) scm_raise_val(h.exn);
    return out;
}


/* ---- macroexpand (2f, D1 = A) ----------------------------------------- *
 *
 * One expansion step of a top-level form, as plain data. A name the macro
 * introduced and a core binding form in the output binds becomes a fresh
 * symbol that prints as written, and so does each reference to it in the
 * form's scope (the same identifier: the same name and scopes); every
 * other name is its symbol. So eval of the output means what the use
 * means, with one limit: what this walk leaves as written (a local
 * macro's transformer, a define-syntax, the operands of a macro use still
 * in the output, which may bind or quote them) keeps plain names, so where
 * one of those names clashes with a renamed binder, eval of the output can
 * differ from the use. Exact output there needs syntax objects. */

/* env: the bindings in scope, newest first, ((id . sym) ...); by: the
 * same entries chained by name (symbol -> list of entries), so a lookup
 * walks only the bindings of its own name. */
/* clash: the names that appear with more than one scope set in the output
 * (symbol -> #t); seen: each name's first scope set (symbol -> cptr). */
typedef struct { val_t env, by; Scope *use; val_t clash, seen; } Md;   /* use: the use-site scope */

static val_t md_expr(Md *m, val_t v);
static val_t md_map(Md *m, val_t items, val_t tail, val_t (*f)(Md *, val_t));

static bool md_same(val_t a, val_t b) {
    return id_sym(a) == id_sym(b) && sset_equal(as_stx(a)->scopes, as_stx(b)->scopes);
}

static val_t md_lookup(Md *m, val_t id) {
    for (val_t p = hash_ref(m->by, id_sym(id), V_NIL); vis_pair(p); p = vcdr(p))
        if (md_same(vcar(vcar(p)), id)) return vcdr(vcar(p));
    return V_FALSE;
}

/* id bound here. A name the output holds with two scope sets could capture
 * or be captured as plain data, so its binder (the macro's or the user's)
 * gets a fresh symbol printing as the name. Any other binder keeps its
 * name, so the places this walk leaves as written (a local macro's
 * template, a macro use's operands) still refer to it. */
static val_t md_bind(Md *m, val_t id) {
    val_t sym = id_sym(id);
    if (hash_has(m->clash, sym)) sym = fresh_local(sym_cstr(sym));
    val_t e = scm_cons(id, sym);
    m->env = scm_cons(e, m->env);
    hash_set(m->by, id_sym(id), scm_cons(e, hash_ref(m->by, id_sym(id), V_NIL)));
    return sym;
}

/* The names of local macros: bound to themselves, so a use of one in the
 * walked body is not taken for a renamed variable of the same name (the
 * transformer is left as written). A name the output also holds with
 * another scope set gets a fresh symbol printing as the name, written at
 * the definition and at the uses in the walked body, as md_bind does: a
 * plain mx-x there captured the program's own mx-x as data (a recursive
 * use inside the transformer itself still names it as written). */
static void md_bind_plain(Md *m, val_t id) {
    val_t sym = id_sym(id);
    if (hash_has(m->clash, sym)) sym = fresh_local(sym_cstr(sym));
    val_t e = scm_cons(id, sym);
    m->env = scm_cons(e, m->env);
    hash_set(m->by, id_sym(id), scm_cons(e, hash_ref(m->by, id_sym(id), V_NIL)));
}

/* The names of a let-syntax's bindings, each bound to itself. A function
 * of its own, so md_expr's frame (the depth it can recurse to) stays as it
 * was. */
static __attribute__((noinline)) void md_bind_syntax_names(Md *m, val_t bindings) {
    if (!is_list_stx(bindings)) return;
    val_t bt, bi = stx_list(bindings, &bt);
    for (val_t p = bi; vis_pair(p); p = vcdr(p))
        if (is_list_stx(vcar(p))) {
            val_t ct, ci = stx_list(vcar(p), &ct);
            if (is_id(vcar(ci))) md_bind_plain(m, vcar(ci));
        }
}

/* A let-syntax's bindings as data, each name as md_bind_syntax_names
 * bound it, the transformers as written. */
static val_t md_id(Md *m, val_t id);
static __attribute__((noinline)) val_t md_syntax_bindings(Md *m, val_t bindings) {
    if (!is_list_stx(bindings)) return strip(bindings);
    val_t bt, bi = stx_list(bindings, &bt);
    if (!vis_nil(bt)) return strip(bindings);
    val_t head = V_NIL, last = V_NIL;
    for (val_t p = bi; vis_pair(p); p = vcdr(p)) {
        val_t b = strip(vcar(p));
        if (is_list_stx(vcar(p))) {
            val_t ct, ci = stx_list(vcar(p), &ct);
            if (is_id(vcar(ci)) && vis_pair(b)) b = scm_cons_src(md_id(m, vcar(ci)), vcdr(b), src_of(vcar(p)));
        }
        val_t cell = scm_cons(b, V_NIL);
        if (vis_nil(head)) head = cell; else gc_wb_slot(&as_pair(last)->cdr, cell);
        last = cell;
    }
    return head;
}

/* Back to the bindings of saved (a tail of m->env). */
static void md_restore(Md *m, val_t saved) {
    for (; m->env != saved && vis_pair(m->env); m->env = vcdr(m->env)) {
        val_t k = id_sym(vcar(vcar(m->env)));
        hash_set(m->by, k, vcdr(hash_ref(m->by, k, V_NIL)));
    }
}

static val_t md_id(Md *m, val_t id) {
    val_t b = md_lookup(m, id);
    return b != V_FALSE ? b : id_sym(id);
}

/* A list of syntax objects (and a tail) as data, each through f. */
static val_t md_map(Md *m, val_t items, val_t tail, val_t (*f)(Md *, val_t)) {
    Out o = { V_NIL };
    for (val_t p = items; vis_pair(p); p = vcdr(p)) out_stx(&o, f(m, vcar(p)), vcar(p));
    return out_done(&o, vis_nil(tail) ? V_NIL : f(m, tail));
}

static val_t md_exprs(Md *m, val_t v) {   /* a syntax list, each an expression */
    if (!is_list_stx(v)) return md_expr(m, v);
    val_t t, items = stx_list(v, &t);
    return md_map(m, items, t, md_expr);
}

static val_t md_exprs_list(Md *m, val_t v) {   /* a syntax list of md_exprs */
    val_t t, items = stx_list(v, &t);
    return md_map(m, items, t, md_exprs);
}

/* Formals: each identifier bound. */
static val_t md_formals(Md *m, val_t f) {
    check_c_stack_depth("macroexpand");
    if (is_id(f)) return md_bind(m, f);
    if (!is_list_stx(f)) return strip(f);
    val_t t, items = stx_list(f, &t);
    return md_map(m, items, t, md_formals);
}

/* The core form kind v's head names, or 0. */
static int md_kind(Md *m, val_t v) {
    if (!is_list_stx(v)) return 0;
    val_t t, h = vcar(stx_list(v, &t));
    if (!is_id(h) || md_lookup(m, h) != V_FALSE) return 0;
    val_t b = resolve_head(h);
    return vis_fixnum(b) && vunfix(b) >= 0 && vunfix(b) < N_CORE ? (int)core_forms[vunfix(b)].k : 0;
}

/* The definitions at the start of a body (in a begin too) bound for the
 * whole body. */
static void md_body_defs(Md *m, val_t items) {
    check_c_stack_depth("macroexpand");
    for (val_t p = items; vis_pair(p); p = vcdr(p)) {
        val_t f = vcar(p);
        int k = md_kind(m, f);
        if (k == K_BEGIN) { val_t t; md_body_defs(m, vcdr(stx_list(f, &t))); continue; }
        if (k != K_DEFINE && k != K_DEFINE_VALUES && k != K_DEFINE_SYNTAX) continue;
        val_t t, fi = stx_list(f, &t);
        if (list_len(fi) < 2) continue;
        if (k == K_DEFINE_SYNTAX) { if (is_id(nth(fi, 1))) md_bind_plain(m, nth(fi, 1)); continue; }
        if (k == K_DEFINE_VALUES) { md_formals(m, nth(fi, 1)); continue; }
        val_t target = nth(fi, 1);
        for (int d = 0; is_list_stx(target) && d < 64; d++)   /* (define ((f a) b) ...) */
            target = vcar(stx_list(target, &t));
        if (is_id(target)) md_bind(m, target);
    }
}

static val_t md_body(Md *m, val_t items) {   /* a list of syntax objects */
    val_t env = m->env;
    md_body_defs(m, items);
    val_t r = md_map(m, items, V_NIL, md_expr);
    md_restore(m, env);
    return r;
}

/* The bindings ((var init ...) ...) of a let-like form, left bound: let
 * binds the vars after all the inits, let* each after its own init, letrec
 * before them. values: each var is formals (let-values). name: a named
 * let's name, bound after the inits and before the vars (V_VOID: none).
 * V_VOID if the bindings are not a proper list (the form stays as
 * written, and the compiler reports it). */
static val_t md_var(Md *m, val_t var, bool values) {
    return values ? md_formals(m, var) : is_id(var) ? md_bind(m, var) : strip(var);
}

static val_t md_bindings(Md *m, val_t bs, bool rec, bool seq, bool values, val_t name, val_t *name_sym) {
    if (!is_list_stx(bs)) return vis_stx(bs) && vis_nil(as_stx(bs)->datum) ? V_NIL : V_VOID;
    val_t t, items = stx_list(bs, &t);
    if (!vis_nil(t)) return V_VOID;
    int n = list_len(items);
    val_t *vars = (val_t *)gc_alloc_scratch((size_t)(n ? n : 1) * sizeof(val_t));
    val_t *inits = (val_t *)gc_alloc_scratch((size_t)(n ? n : 1) * sizeof(val_t));
    int i = 0;
    if (rec)
        for (val_t p = items; vis_pair(p); p = vcdr(p), i++) {
            val_t bt, bi = is_list_stx(vcar(p)) ? stx_list(vcar(p), &bt) : V_NIL;
            vars[i] = vis_pair(bi) ? md_var(m, vcar(bi), values) : V_VOID;
        }
    i = 0;
    for (val_t p = items; vis_pair(p); p = vcdr(p), i++) {
        val_t bt, bi = is_list_stx(vcar(p)) ? stx_list(vcar(p), &bt) : V_NIL;
        inits[i] = vis_pair(bi) ? md_map(m, vcdr(bi), bt, md_expr) : V_VOID;
        if (seq) vars[i] = vis_pair(bi) ? md_var(m, vcar(bi), values) : V_VOID;
    }
    if (name != V_VOID) *name_sym = md_bind(m, name);
    if (!rec && !seq) {
        i = 0;
        for (val_t p = items; vis_pair(p); p = vcdr(p), i++) {
            val_t bt, bi = is_list_stx(vcar(p)) ? stx_list(vcar(p), &bt) : V_NIL;
            vars[i] = vis_pair(bi) ? md_var(m, vcar(bi), values) : V_VOID;
        }
    }
    Out o = { V_NIL };
    i = 0;
    for (val_t p = items; vis_pair(p); p = vcdr(p), i++) {
        val_t b = vcar(p);
        if (inits[i] == V_VOID) out_stx(&o, is_id(b) ? md_id(m, b) : strip(b), b);
        else out_stx(&o, scm_cons_src(vars[i], inits[i], src_of(b)), b);
    }
    return out_done(&o, V_NIL);
}

static val_t md_qq(Md *m, val_t v, int depth);

static val_t md_qq_code(void *ctx, val_t x) { return md_expr((Md *)ctx, x); }

/* A quasiquote template as macroexpand shows it: the walk qq makes. */
static val_t md_qq(Md *m, val_t v, int depth) {
    if (!vis_stx(v)) return v;
    QqWalk w = { md_qq_code, m, V_FALSE };
    return qqw(&w, v, depth - 1);
}

/* Notes in m->clash each name that appears with two scope sets anywhere
 * in v, quoted data included (noting a name too many only renames a
 * binder that did not need it, which prints the same). A work list, not
 * recursion, so deep data cannot exhaust the C stack; each pair and
 * vector is visited once, so shared data is linear and circular data
 * ends. Keyed on the datum: a datum shared under two parents with
 * different pending scopes would be visited once only, but nothing builds
 * that today (syntax-rules copies carry the same scopes, datum->syntax
 * copies its datum). */
static void md_note(Md *m, val_t id) {
    val_t sym = id_sym(id);
    val_t first = hash_ref(m->seen, sym, V_FALSE);
    if (first == V_FALSE) hash_set(m->seen, sym, id);
    else if (!sset_equal(as_stx(first)->scopes, as_stx(id)->scopes)) hash_set(m->clash, sym, V_TRUE);
}

static void md_clashes(Md *m, val_t v) {
    val_t memo = hash_make(SET_CMP_EQ);
    val_t work = scm_cons(v, V_NIL);
    while (vis_pair(work)) {
        val_t x = vcar(work);
        work = vcdr(work);
        if (!vis_stx(x)) continue;
        if (is_id(x)) { md_note(m, x); continue; }
        const Stx *st = as_stx(x);
        val_t d = st->datum;
        if (!vis_pair(d) && !vis_vector(d)) continue;
        if (hash_has(memo, d)) continue;
        hash_set(memo, d, V_TRUE);
        if (vis_vector(d)) {
            Vector *vec = as_vec(d);
            for (uint32_t i = 0; i < vec->len; i++) work = scm_cons(child(vec->data[i], st, st->src), work);
            continue;
        }
        /* the car, and the rest of the list as its own syntax object */
        work = scm_cons(child(vcar(d), st, st->src), work);
        if (!vis_nil(vcdr(d))) work = scm_cons(child(vcdr(d), st, st->src), work);
    }
}

static val_t md_expr(Md *m, val_t v) {
    check_c_stack_depth("macroexpand");
    if (is_id(v)) return md_id(m, v);
    if (!is_list_stx(v)) return strip(v);
    int k = md_kind(m, v);
    val_t t, items = stx_list(v, &t);
    int n = list_len(items);
    val_t head = vcar(items), env = m->env, r;
    uint32_t src = src_of(v);
    #define HEAD(rest) scm_cons_src(id_sym(head), (rest), src)
    if (!vis_nil(t)) k = 0;   /* a dotted form: as written */
    switch (k) {
    case K_LET_SYNTAX:   /* (let-syntax ((name spec) ...) body ...): the specs as written */
        if (n < 2) return strip(v);
        md_bind_syntax_names(m, nth(items, 1));
        r = HEAD(scm_cons(md_syntax_bindings(m, nth(items, 1)), md_body(m, drop(items, 2))));
        md_restore(m, env);
        return r;
    case K_DEFINE_SYNTAX:   /* the name as the body bound it (md_body_defs), the transformer as written */
        if (n != 3 || !is_id(nth(items, 1))) return strip(v);
        return HEAD(scm_cons(md_id(m, nth(items, 1)), scm_cons(strip(nth(items, 2)), V_NIL)));
    case K_QUOTE: case K_RAW: case K_INCLUDE: case K_DEFINE_RECORD_TYPE:
    case K_SYMBOLIC: case K_DEFINE_ALGEBRA:
    case K_SYNTAX_CASE: case K_SYNTAX: case K_QUASISYNTAX: case K_WITH_SYNTAX:
        return strip(v);
    case K_QUASIQUOTE:
        if (n < 2) return strip(v);
        return HEAD(scm_cons(md_qq(m, nth(items, 1), 1), V_NIL));
    case K_LAMBDA:
        if (n < 2) return strip(v);
        r = md_formals(m, nth(items, 1));
        r = HEAD(scm_cons(r, md_body(m, drop(items, 2))));
        md_restore(m, env);
        return r;
    case K_DEFINE:
        if (n >= 2 && is_list_stx(nth(items, 1))) {   /* (define (f . formals) body ...) */
            val_t ft, fi = stx_list(nth(items, 1), &ft);
            val_t name = md_expr(m, vcar(fi));
            val_t fs = md_map(m, vcdr(fi), ft, md_formals);
            r = HEAD(scm_cons(scm_cons_src(name, fs, src_of(nth(items, 1))), md_body(m, drop(items, 2))));
            md_restore(m, env);
            return r;
        }
        return HEAD(md_map(m, vcdr(items), V_NIL, md_expr));
    case K_LET: case K_LET_STAR: case K_LETREC: case K_LET_VALUES: case K_LET_STAR_VALUES: {
        if (n < 2) return strip(v);
        bool named = k == K_LET && is_id(nth(items, 1));
        if (named && n < 3) return strip(v);
        val_t bs = nth(items, named ? 2 : 1);
        val_t nm = V_VOID;
        val_t bd = md_bindings(m, bs, k == K_LETREC, k == K_LET_STAR || k == K_LET_STAR_VALUES,
                               k == K_LET_VALUES || k == K_LET_STAR_VALUES,
                               named ? nth(items, 1) : V_VOID, &nm);
        if (bd == V_VOID) { md_restore(m, env); return strip(v); }
        val_t body = md_body(m, drop(items, named ? 3 : 2));
        r = HEAD(named ? scm_cons(nm, scm_cons(bd, body)) : scm_cons(bd, body));
        md_restore(m, env);
        return r;
    }
    case K_DO: {   /* (do ((var init step) ...) (test res ...) body ...) */
        if (n < 3 || !is_list_stx(nth(items, 1))) return strip(v);
        val_t bt, bi = stx_list(nth(items, 1), &bt);
        if (!vis_nil(bt)) return strip(v);   /* a dotted list: as written */
        for (val_t p = bi; vis_pair(p); p = vcdr(p)) {
            val_t ct;
            if (is_list_stx(vcar(p))) { stx_list(vcar(p), &ct); if (!vis_nil(ct)) return strip(v); }
        }
        Out inits = { V_NIL };
        for (val_t p = bi; vis_pair(p); p = vcdr(p)) {   /* inits first, outside */
            val_t ct, ci = is_list_stx(vcar(p)) ? stx_list(vcar(p), &ct) : V_NIL;
            out_add(&inits, list_len(ci) >= 2 ? md_expr(m, nth(ci, 1)) : V_VOID, 0);
        }
        val_t iv = out_done(&inits, V_NIL);
        for (val_t p = bi; vis_pair(p); p = vcdr(p)) {
            val_t ct, ci = is_list_stx(vcar(p)) ? stx_list(vcar(p), &ct) : V_NIL;
            if (vis_pair(ci) && is_id(vcar(ci))) md_bind(m, vcar(ci));
        }
        Out o = { V_NIL };
        for (val_t p = bi; vis_pair(p); p = vcdr(p), iv = vcdr(iv)) {
            val_t c = vcar(p), ct, ci = is_list_stx(c) ? stx_list(c, &ct) : V_NIL;
            if (list_len(ci) < 2 || !is_id(vcar(ci))) { out_stx(&o, strip(c), c); continue; }
            val_t steps = md_map(m, drop(ci, 2), V_NIL, md_expr);
            out_stx(&o, scm_cons_src(md_id(m, vcar(ci)), scm_cons(vcar(iv), steps), src_of(c)), c);
        }
        val_t bd = out_done(&o, V_NIL);
        val_t test = md_exprs(m, nth(items, 2));
        r = HEAD(scm_cons(bd, scm_cons(test, md_body(m, drop(items, 3)))));
        md_restore(m, env);
        return r;
    }
    case K_RECEIVE:   /* (receive formals expr body ...) */
        if (n < 3) return strip(v);
        {
            val_t e = md_expr(m, nth(items, 2));
            val_t f = md_formals(m, nth(items, 1));
            r = HEAD(scm_cons(f, scm_cons(e, md_body(m, drop(items, 3)))));
            md_restore(m, env);
            return r;
        }
    case K_GUARD:   /* (guard (var clause ...) body ...) */
        if (n < 2 || !is_list_stx(nth(items, 1))) return strip(v);
        {
            val_t body = md_body(m, drop(items, 2));
            val_t ct, ci = stx_list(nth(items, 1), &ct);
            if (!is_id(vcar(ci))) return strip(v);
            val_t var = md_bind(m, vcar(ci));
            val_t cl = md_map(m, vcdr(ci), ct, md_exprs);
            r = HEAD(scm_cons(scm_cons_src(var, cl, src_of(nth(items, 1))), body));
            md_restore(m, env);
            return r;
        }
    case K_CASE:   /* (case key (datums expr ...) ...): the datums are data */
        if (n < 2) return strip(v);
        {
            Out o = { V_NIL };
            for (val_t p = drop(items, 2); vis_pair(p); p = vcdr(p)) {
                val_t c = vcar(p);
                if (!is_list_stx(c)) { out_stx(&o, strip(c), c); continue; }
                val_t ct, ci = stx_list(c, &ct);
                val_t d = is_id(vcar(ci)) ? id_sym(vcar(ci)) : strip(vcar(ci));
                out_stx(&o, scm_cons_src(d, md_map(m, vcdr(ci), ct, md_expr), src_of(c)), c);
            }
            return HEAD(scm_cons(md_expr(m, nth(items, 1)), out_done(&o, V_NIL)));
        }
    case K_COND: case K_COND_EXPAND:   /* clauses, each a list of expressions */
        return HEAD(md_map(m, vcdr(items), V_NIL, md_exprs));
    case K_PARAMETERIZE: case K_WITH_ASSUMPTIONS:   /* (head (clause ...) body ...) */
        if (n < 2) return strip(v);
        {
            val_t cl = is_list_stx(nth(items, 1)) ? md_exprs_list(m, nth(items, 1)) : strip(nth(items, 1));
            return HEAD(scm_cons(cl, md_body(m, drop(items, 2))));
        }
    case K_BEGIN:
        return HEAD(md_map(m, vcdr(items), V_NIL, md_expr));
    default:   /* a call, a macro use, K_EXPRS, set!, define-values ... */
        return md_map(m, items, t, md_expr);
    }
    #undef HEAD
}

val_t expand_macroexpand_1(val_t form, bool *expanded) {
    pthread_once(&g_once, init_core);
    *expanded = false;
    if (!vis_pair(form)) return form;
    val_t v = stx_make(form, top_set(), pair_src(form));
    MacroB *mb = macro_use(v);
    if (!mb) return form;
    uint64_t lo = g_prune_lo;
    g_prune_lo = scope_next_id();
    Md m = { V_NIL, hash_make(SET_CMP_EQ), NULL, hash_make(SET_CMP_EQ), hash_make(SET_CMP_EQ) };
    val_t out = V_VOID;
    ExnHandler h;
    bool raised = false;
    SCM_PROTECT(h, {
        out = expand_use_in(v, mb, NULL, &m.use, false);
        md_clashes(&m, out);
        out = md_expr(&m, out);
    }, raised = true);
    g_prune_lo = lo;
    if (raised) scm_raise_val(h.exn);
    *expanded = true;
    return out;
}

/* ---- For the .scc cache (persist.c) ---- */

void      ex_init(void)                       { pthread_once(&g_once, init_core); }
val_t     ex_pv_tag(void)                     { return g_pv_tag; }
val_t     ex_env_tag(void)                    { return g_env_tag; }
int       ex_core_count(void)                 { return N_CORE; }
Scope    *ex_env_scope(val_t env)             { return env_scope(env); }
ScopeSet *ex_top_set(void)                    { return g_top_set; }
MacroB   *ex_new_macro(val_t name, ScopeSet *s) { return new_macro(name, s); }
val_t     ex_cptr(void *p, uint32_t kind)     { return cptr_of(p, kind); }
ScTemplate *ex_template(val_t t)              { return sc_template(t, pvar_of, pvar_depth); }

/* The procedures syntax-case output quotes, by a number that the .scc
 * cache writes: the order is part of its format. */
val_t ex_prim(int i) {
    switch (i) {
    case 0: return g_p_match;
    case 1: return g_p_build;
    case 2: return g_p_build_direct;
    case 3: return g_p_nomatch;
    case 4: return g_p_list;
    case 5: return g_p_wsfail;
    default: return V_FALSE;
    }
}
