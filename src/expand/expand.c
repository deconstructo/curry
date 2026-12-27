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
 * section 4). A macro of any other kind (syntax-case, er-macro-transformer)
 * is still the old expander's, which the compiler runs on this output: a
 * use of one is passed through as data, enclosing locals renamed (until
 * 2c). So are the macros of a library or of an (environment ...): a library
 * is expanded with the top-level scope only, and its macros stay the old
 * expander's until 2d gives each library its own scope.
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
#include "../env.h"
#include "../gc.h"
#include "../eval.h"
#include "../builtins.h"
#include "../compiler.h"
#include "../curry_features.h"
#include "../lang_registry.h"
#include "../set.h"
#include "../record_type.h"
#include <stdio.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/* ---- The core forms -------------------------------------------------- */

typedef enum {
    K_QUOTE = 1, K_QUASIQUOTE, K_EXPRS, K_BEGIN, K_COND_EXPAND, K_INCLUDE, K_RAW,
    K_DEFINE, K_DEFINE_VALUES, K_DEFINED_P, K_SET, K_LAMBDA, K_LET, K_LET_STAR,
    K_LETREC, K_LET_VALUES, K_LET_STAR_VALUES, K_COND, K_CASE, K_DO,
    K_PARAMETERIZE, K_GUARD, K_RECEIVE, K_DEFINE_RECORD_TYPE, K_DEFINE_SYNTAX,
    K_LET_SYNTAX, K_SYMBOLIC, K_WITH_ASSUMPTIONS, K_DEFINE_ALGEBRA,
} Kind;

/* Every head classify_head (compiler_classic.c) treats as a special form.
 * The binding of each name is its index here, as a fixnum. K_EXPRS: every
 * operand is an expression. K_RAW: passed through as written. */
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
    { &S_RECEIVE, K_RECEIVE }, { &S_DEFINE_RECORD_TYPE, K_DEFINE_RECORD_TYPE },
    { &S_DEFINE_SYNTAX, K_DEFINE_SYNTAX }, { &S_LET_SYNTAX, K_LET_SYNTAX },
    { &S_LETREC_SYNTAX, K_LET_SYNTAX }, { &S_SYMBOLIC, K_SYMBOLIC },
    { &S_WITH_ASSUMPTIONS, K_WITH_ASSUMPTIONS }, { &S_DEFINE_RULE, K_RAW },
    { &S_DEFINE_RULESET, K_RAW }, { &S_DEFINE_ALGEBRA, K_DEFINE_ALGEBRA },
    { &S_IMPORT, K_RAW }, { &S_DEFINE_LIBRARY, K_RAW }, { &S_LIBRARY, K_RAW },
};
#define N_CORE ((int)(sizeof core_forms / sizeof core_forms[0]))

/* The top-level scope: the core forms are bound in it. The forms of the
 * global environment (scripts, the REPL, eval in the interaction
 * environment) also have g_user, where their top-level macros are bound;
 * a library's forms do not, so a script's macros cannot reach into a
 * library or the reverse. Reached from these statics, which the collector
 * scans (curry's own image). */
static Scope    *g_top, *g_user;
static ScopeSet *g_top_set, *g_user_set;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;

static void init_core(void) {
    g_top = scope_new();
    g_top_set = sset_add(sset_empty(), g_top);
    scope_set_root(g_top);
    for (int i = 0; i < N_CORE; i++)
        scope_bind(*core_forms[i].sym, g_top_set, vfix(i));
    g_user = scope_new();
    g_user_set = sset_add(g_top_set, g_user);
}

/* The scopes of a top-level form compiled now. */
static ScopeSet *top_set(void) {
    val_t env = compiler_get_target_env();
    return env == V_VOID || env == GLOBAL_ENV ? g_user_set : g_top_set;
}

bool expand_enabled(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("CURRY_EXPANDER");
        on = e && strcmp(e, "new") == 0;
    }
    return on != 0;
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

static bool has_stx(val_t x) {
    check_c_stack_depth("expand");
    for (;;) {
        if (vis_stx(x)) return true;
        if (vis_vector(x)) {
            Vector *vec = as_vec(x);
            for (uint32_t i = 0; i < vec->len; i++)
                if (has_stx(vec->data[i])) return true;
            return false;
        }
        if (!vis_pair(x)) return false;
        if (has_stx(vcar(x))) return true;
        x = vcdr(x);
    }
}

static val_t strip_raw(val_t x) {
    check_c_stack_depth("expand");
    while (vis_stx(x)) {
        if (!is_mixed(as_stx(x))) return as_stx(x)->datum;
        x = as_stx(x)->datum;
    }
    if (!has_stx(x)) return x;
    if (vis_vector(x)) {
        Vector *vec = as_vec(x);
        Vector *nv = CURRY_NEW_FLEX(Vector, vec->len);
        nv->hdr.type = T_VECTOR; nv->hdr.flags = 0; nv->len = vec->len;
        for (uint32_t i = 0; i < vec->len; i++) nv->data[i] = strip_raw(vec->data[i]);
        return vptr(nv);
    }
    /* a pair: rebuild the spine, keeping each pair's source */
    val_t cars = V_NIL, srcs = V_NIL;
    while (vis_pair(x)) {
        cars = scm_cons(strip_raw(vcar(x)), cars);
        srcs = scm_cons(vfix(pair_src(x)), srcs);
        x = vcdr(x);
        if (vis_stx(x)) break;   /* the rest is stripped as a whole, below */
    }
    val_t out = strip_raw(x);
    for (; vis_pair(cars); cars = vcdr(cars), srcs = vcdr(srcs))
        out = scm_cons_src(vcar(cars), out, (uint32_t)vunfix(vcar(srcs)));
    return out;
}

static val_t strip(val_t v) { return strip_raw(v); }
val_t ex_strip(val_t v) { return strip_raw(v); }

static val_t resolve(val_t id);

/* What the old expander takes as data: a macro transformer, or the operands
 * of a use of an old-expander macro (both go when 2b moves macros here).
 * A local of the context must still be reachable from it (#361), but the
 * local has been renamed. So the locals it names outside quoted data are
 * found first, and every occurrence of those, pattern and template alike
 * (so pattern variables still match), becomes the renamed symbol. A name
 * that appears only quoted stays as written.
 *
 * Read data (a pure syntax object) has one scope set throughout, so it is
 * walked as raw data, each pair once (a shared structure stays linear, a
 * circular one ends), and with no local to rename it is returned as it
 * is, its sharing kept, as the old expander expects. */
static bool memq_(val_t l, val_t x) {
    for (; vis_pair(l); l = vcdr(l)) if (vcar(l) == x) return true;
    return false;
}

/* The local the symbol names with these scopes, or V_FALSE. */
static val_t local_of(val_t sym, const ScopeSet *set) {
    val_t b;
    if (scope_resolve(sym, set, &b) == RESOLVE_OK && vis_symbol(b) && !sym_is_interned(b)) return b;
    return V_FALSE;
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
 * an interned symbol (a global, bound or not), (syntax-rules . macro) or
 * (define-syntax . name) (an old-expander macro). */
static val_t resolve(val_t id) {
    Stx *s = as_stx(id);
    val_t b;
    switch (scope_resolve(s->datum, s->scopes, &b)) {
    case RESOLVE_OK:        return b;
    case RESOLVE_AMBIGUOUS: scm_raise(V_FALSE, "%s: the identifier is ambiguous here",
                                      sym_cstr(s->datum));
    default:                return s->datum;
    }
}
val_t ex_resolve(val_t id) { return resolve(id); }

static bool is_old_macro(val_t b) { return vis_pair(b) && vcar(b) == S_DEFINE_SYNTAX; }
/* What a (syntax-rules . #<cptr>) binding points to. A top-level macro
 * also notes the compiler's global of its name when it was bound: the
 * compiler can replace that global in ways this expander does not see (an
 * old-expander macro's define, a record type made by eval ...), and then
 * the macro is stale. */
typedef struct {
    SrMacro *m;
    bool     top, had;   /* had: the global was bound then, to v0 */
    val_t    name, v0;
} MacroB;

static bool is_sr_raw(val_t b) { return vis_pair(b) && vcar(b) == S_SYNTAX_RULES; }
static MacroB *mb_of(val_t b) { return (MacroB *)as_cptr(vcdr(b))->ptr; }

static val_t *global_slot(val_t name) { return env_lookup_slot(GLOBAL_ENV, name); }

/* A top-level macro whose global the compiler has since given another
 * value, not a macro. */
static bool stale(const MacroB *mb) {
    if (!mb->top) return false;
    val_t *slot = global_slot(mb->name);
    if (!slot) return false;
    val_t cur = env_slot_load(slot);
    if (vis_syntax(cur)) return false;
    return !(mb->had && cur == mb->v0);
}

static bool is_sr(val_t b) { return is_sr_raw(b) && !stale(mb_of(b)); }
static SrMacro *sr_of(val_t b) { return mb_of(b)->m; }

/* As resolve, for the head of a form: an Akkadian or cuneiform name of a
 * core form is that form (until piece 3 binds the aliases themselves). */
static val_t resolve_head(val_t id) {
    val_t b = resolve(id);
    if (vis_fixnum(b) && compiler_form_hidden(id_sym(id))) return id_sym(id);   /* #557 */
    if (b == id_sym(id) && vis_symbol(b)) {
        val_t en = lang_translate(b);
        val_t eb;
        if (en != b && scope_resolve(en, as_stx(id)->scopes, &eb) == RESOLVE_OK && vis_fixnum(eb))
            return eb;
    }
    return b;
}

/* The variable id names in the output: a keyword's own name if it is one. */
static val_t var_of(val_t id) {
    val_t b = resolve(id);
    if (is_old_macro(b)) return vcdr(b);   /* an old-expander macro: its name */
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

/* Binds id to the macro spec (its transformer, as syntax) defines: a
 * syntax-rules macro this expander runs, bound as (syntax-rules . macro),
 * or else an old-expander macro, bound as (define-syntax . name), whose
 * uses are passed through as data. In a body a macro shadows a core form
 * of its name, as the compiler's local macros do. */
static void bind_macro(val_t id, val_t spec, bool top) {
    SrMacro *m = sr_parse(spec, id_sym(id));
    val_t b;
    if (m) {
        MacroB *mb = CURRY_NEW(MacroB);
        mb->m = m;
        mb->top = top;
        mb->name = id_sym(id);
        val_t *slot = top ? global_slot(mb->name) : NULL;
        mb->had = slot != NULL;
        mb->v0 = slot ? env_slot_load(slot) : V_FALSE;
        CPtr *c = CURRY_NEW(CPtr);
        c->hdr.type = T_CPTR; c->hdr.flags = 0;
        c->ptr = mb;
        b = scm_cons(S_SYNTAX_RULES, vptr(c));
    } else {
        b = scm_cons(S_DEFINE_SYNTAX, id_sym(id));
    }
    scope_bind(id_sym(id), as_stx(id)->scopes, b);
}

/* The identifier for sym at the top level of the global environment. */
static val_t top_id(val_t sym, uint32_t src) { return mk(sym, g_user_set, src, NULL, false); }

/* A top-level define-syntax. A top-level name is one name, whatever scopes
 * it was written with (as the compiler's global definitions are), so the
 * macro is bound with the top-level scopes. A core form's name keeps the
 * form, as in the compiler, which reads the form before a global macro of
 * that name. In a library or an (environment ...) nothing is bound: the old
 * expander has the macro there (until 2d). */
static void bind_top_macro(val_t id, val_t spec) {
    if (top_set() != g_user_set) return;
    val_t t = top_id(id_sym(id), as_stx(id)->src);
    if (vis_fixnum(resolve(t))) return;
    bind_macro(t, spec, true);
}

/* A top-level definition of a variable: a macro of that name is gone. */
static void unbind_top_macro(val_t id) {
    if (!is_id(id) || top_set() != g_user_set) return;
    val_t b = resolve(top_id(id_sym(id), 0));
    if (is_sr_raw(b) || is_old_macro(b)) scope_bind(id_sym(id), g_user_set, id_sym(id));
}

/* A top-level import: the names it brings may be macros' names, and this
 * expander cannot see which until imports are its own (2d). So the
 * global environment's top-level scope starts again: the macros defined
 * before go back to the old expander, which the compiler runs (it has
 * them, and the import's own) as it does today. */
static void forget_top_macros(void) {
    if (top_set() != g_user_set) return;
    g_user = scope_new();
    g_user_set = sset_add(g_top_set, g_user);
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

/* The expansion of v, a use of the syntax-rules macro m. owner: the body
 * whose definitions drop the use-site scope, or NULL. */
static val_t expand_use(val_t v, SrMacro *m, Scope *owner) {
    Scope *intro = scope_new(), *use = scope_new();
    use->use_of = owner;
    val_t in = stx_scope(stx_scope(v, intro, false), use, false);
    val_t out = V_VOID, exn = V_FALSE;
    ExnHandler h;
    SCM_PROTECT(h, out = sr_apply(m, in), exn = h.exn);
    /* No rule matched (or the like): raised when the use runs, as the
     * compiler does, so that a guard around the use catches it. */
    if (exn != V_FALSE) return mk(compiler_deferred_raise(exn), g_top_set, src_of(v), NULL, false);
    return stx_scope(out, intro, true);
}

/* A chain of macro uses each expanding to the next ends here: a macro that
 * expands to itself would otherwise run until memory ran out. */
#define MAX_EXPANSIONS 100000

static void count_expansion(unsigned *n, val_t v) {
    if (++*n <= MAX_EXPANSIONS) return;
    val_t h = vis_pair(as_stx(v)->datum) ? vcar(as_stx(v)->datum) : V_FALSE;
    if (vis_stx(h)) h = as_stx(h)->datum;
    /* the code a deep expansion raised when it ran out of C stack (#510) */
    scm_raise_code(EC_STACK_OVERFLOW, "%s: macro expansion does not end (%d expansions in a row)",
              vis_symbol(h) ? sym_cstr(h) : "macro", MAX_EXPANSIONS);
}

/* The syntax-rules macro v is a use of, or NULL. */
static SrMacro *macro_use(val_t v);

/* As bind_local, but an identifier equal to one already bound in the same
 * list (*seen: (id . u) ...) gets the same symbol, so the compiler reports
 * the duplicate as it does today. */
static val_t bind_unique(val_t id, val_t *seen) {
    Stx *s = as_stx(id);
    for (val_t p = *seen; vis_pair(p); p = vcdr(p)) {
        Stx *o = as_stx(vcar(vcar(p)));
        if (o->datum == s->datum && sset_equal(o->scopes, s->scopes)) return vcdr(vcar(p));
    }
    val_t u = bind_local(id);
    *seen = scm_cons(scm_cons(id, u), *seen);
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

static val_t expand_expr(val_t v);
static val_t expand_body(val_t forms);

static val_t expand_exprs(val_t items) {   /* a list of syntax objects */
    Out o = { V_NIL };
    for (val_t p = items; vis_pair(p); p = vcdr(p)) out_stx(&o, expand_expr(vcar(p)), vcar(p));
    return out_done(&o, V_NIL);
}

static val_t head_out(int core) { return *core_forms[core].sym; }

/* (head . rest-out), sourced as v. */
static val_t form(val_t v, int core, val_t rest) {
    return scm_cons_src(head_out(core), rest, src_of(v));
}

static int list_len(val_t l) { int n = 0; for (; vis_pair(l); l = vcdr(l)) n++; return n; }
static val_t nth(val_t l, int i) { while (i-- > 0) l = vcdr(l); return vcar(l); }
static val_t drop(val_t l, int i) { while (i-- > 0 && vis_pair(l)) l = vcdr(l); return l; }

/* The core form v's head names, or -1. */
static int core_of(val_t v) {
    if (!is_list_stx(v)) return -1;
    val_t d = as_stx(v)->datum;
    val_t h = vcar(d);
    val_t hs = vis_stx(h) ? h : child(h, as_stx(v), src_of(v));
    if (!is_id(hs)) return -1;
    val_t b = resolve_head(hs);
    return vis_fixnum(b) ? (int)vunfix(b) : -1;
}

static SrMacro *macro_use(val_t v) {
    if (!is_list_stx(v)) return NULL;
    val_t h = vcar(as_stx(v)->datum);
    val_t hs = vis_stx(h) ? h : child(h, as_stx(v), src_of(v));
    if (!is_id(hs)) return NULL;
    val_t b = resolve_head(hs);
    return is_sr(b) ? sr_of(b) : NULL;
}

/* (formals body ...) of a lambda, a define's procedure form, or a named
 * let's loop: the renamed formals consed onto the expanded body, or V_VOID
 * if the formals are malformed. */
static val_t lambda_parts(val_t formals, val_t body) {
    Scope *sc = scope_new();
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

/* (let bindings body ...) and (let name bindings body ...). */
static val_t expand_let(val_t v, int core, val_t items) {
    val_t bindings, body, name = V_FALSE;
    if (list_len(items) >= 3 && is_id(nth(items, 1))) {
        name = nth(items, 1); bindings = nth(items, 2); body = drop(items, 3);
    } else if (list_len(items) >= 2) {
        bindings = nth(items, 1); body = drop(items, 2);
    } else return strip(v);
    val_t bl = V_NIL, tail = V_NIL;
    if (is_list_stx(bindings)) { bl = stx_list(bindings, &tail); if (!vis_nil(tail)) return strip(v); }
    else if (!vis_nil(as_stx(bindings)->datum)) return strip(v);

    Scope *s1 = scope_new(), *s2 = scope_new();
    val_t seen = V_NIL;
    val_t name_out = V_FALSE;
    if (name != V_FALSE) name_out = bind_local(stx_scope(name, s1, false));
    Out o = { V_NIL };
    for (val_t p = bl; vis_pair(p); p = vcdr(p)) {
        val_t var, init;
        if (!binding_parts(vcar(p), &var, &init)) return strip(v);
        val_t init_out = init == V_VOID ? V_VOID : expand_expr(init);   /* outside */
        val_t vs = stx_scope(var, s2, false);
        if (name != V_FALSE) vs = stx_scope(vs, s1, false);
        out_stx(&o, binding_out(vcar(p), bind_unique(vs, &seen), init_out), vcar(p));
    }
    val_t b = list_scope(body, s2);
    if (name != V_FALSE) b = list_scope(b, s1);
    val_t rest = scm_cons_src(out_done(&o, V_NIL), expand_body(b), src_of(bindings));
    if (name != V_FALSE) rest = scm_cons_src(name_out, rest, src_of(name));
    return form(v, core, rest);
}

/* let* and letrec / letrec*: sequential scopes, or one scope for all. */
static val_t expand_let_seq(val_t v, int core, val_t items, bool rec) {
    if (list_len(items) < 2) return strip(v);
    val_t bindings = nth(items, 1), body = drop(items, 2);
    val_t bl = V_NIL, tail = V_NIL;
    if (is_list_stx(bindings)) { bl = stx_list(bindings, &tail); if (!vis_nil(tail)) return strip(v); }
    else if (!vis_nil(as_stx(bindings)->datum)) return strip(v);
    Out o = { V_NIL };
    if (rec) {
        Scope *sc = scope_new();
        val_t seen = V_NIL;
        bl = list_scope(bl, sc);
        body = list_scope(body, sc);
        val_t us = V_NIL;
        for (val_t p = bl; vis_pair(p); p = vcdr(p)) {   /* bind every var first */
            val_t var, init;
            if (!binding_parts(vcar(p), &var, &init)) return strip(v);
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
            if (!binding_parts(b, &var, &init)) return strip(v);
            val_t init_out = init == V_VOID ? V_VOID : expand_expr(init);
            Scope *sc = scope_new();
            val_t seen = V_NIL;
            val_t u = bind_unique(stx_scope(var, sc, false), &seen);
            out_stx(&o, binding_out(b, u, init_out), b);
            adds_push(&ad, sc);
        }
        body = adds_list(&ad, body);
    }
    return form(v, core, scm_cons_src(out_done(&o, V_NIL), expand_body(body), src_of(bindings)));
}

/* let-values and let*-values: ((formals init) ...) body. */
static val_t expand_let_values(val_t v, int core, val_t items, bool seq) {
    if (list_len(items) < 2) return strip(v);
    val_t bindings = nth(items, 1), body = drop(items, 2);
    val_t bl = V_NIL, tail = V_NIL;
    if (is_list_stx(bindings)) { bl = stx_list(bindings, &tail); if (!vis_nil(tail)) return strip(v); }
    else if (!vis_nil(as_stx(bindings)->datum)) return strip(v);
    Scope *all = seq ? NULL : scope_new();
    Out o = { V_NIL };
    val_t seen = V_NIL;   /* let-values: a name twice in all the formals is one variable, as in the compiler */
    Adds ad = { 0 };
    for (val_t p = bl; vis_pair(p); p = vcdr(p)) {
        val_t b = seq ? adds_apply(&ad, vcar(p)) : vcar(p);
        if (!is_list_stx(b)) return strip(v);
        val_t bt, bi = stx_list(b, &bt);
        if (!vis_nil(bt) || list_len(bi) != 2) return strip(v);
        val_t init_out = expand_expr(nth(bi, 1));
        Scope *sc = seq ? scope_new() : all;
        if (seq) seen = V_NIL;   /* let*-values may rebind */
        val_t f = bind_formals(vcar(bi), sc, &seen);
        if (f == V_VOID) return strip(v);
        out_stx(&o, scm_cons_src(f, scm_cons(init_out, V_NIL), src_of(b)), b);
        if (seq) adds_push(&ad, sc);
    }
    body = seq ? adds_list(&ad, body) : list_scope(body, all);
    return form(v, core, scm_cons_src(out_done(&o, V_NIL), expand_body(body), src_of(bindings)));
}

/* (do ((var init [step]) ...) (test res ...) command ...) */
static val_t expand_do(val_t v, int core, val_t items) {
    if (list_len(items) < 3) return strip(v);
    val_t specs = nth(items, 1), test = nth(items, 2), cmds = drop(items, 3);
    val_t sl = V_NIL, tail = V_NIL;
    if (is_list_stx(specs)) { sl = stx_list(specs, &tail); if (!vis_nil(tail)) return strip(v); }
    else if (!vis_nil(as_stx(specs)->datum)) return strip(v);
    if (!is_list_stx(test)) return strip(v);
    Scope *sc = scope_new();
    val_t seen = V_NIL;
    val_t inits = V_NIL, us = V_NIL;
    for (val_t p = sl; vis_pair(p); p = vcdr(p)) {   /* inits outside; vars bound */
        if (!is_list_stx(vcar(p))) return strip(v);
        val_t st, si = stx_list(vcar(p), &st);
        int n = list_len(si);
        if (!vis_nil(st) || n < 2 || n > 3 || !is_id(vcar(si))) return strip(v);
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
    if (!vis_nil(tt)) return strip(v);
    val_t te = expand_exprs(ti);   /* once: an include in it is read once */
    val_t test_out = scm_cons_src(vcar(te), vcdr(te), src_of(test));
    return form(v, core, scm_cons_src(out_done(&o, V_NIL),
                scm_cons_src(test_out, expand_exprs(list_scope(cmds, sc)), src_of(test)),
                src_of(specs)));
}

/* A clause of cond or of guard: every part an expression (else and => come
 * out as their symbols when nothing binds them, as the compiler expects). */
static val_t expand_clause(val_t c, bool case_clause) {
    if (!is_list_stx(c)) return strip(c);
    val_t t, items = stx_list(c, &t);
    if (!vis_nil(t)) return strip(c);
    val_t head = vcar(items);
    val_t h = case_clause && !is_id(head) ? strip(head) : expand_expr(head);
    return scm_cons_src(h, expand_exprs(vcdr(items)), src_of(c));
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

static val_t qq(val_t v, int depth, val_t memo) {
    check_c_stack_depth("expand");
    Stx *s = as_stx(v);
    /* a part with nothing unquoted is a constant, as written */
    if (!is_mixed(s) && compound(s->datum) && !has_qq_marker(s->datum, memo))
        return s->datum;
    if (vis_vector(s->datum)) {
        Vector *vec = as_vec(s->datum);
        Vector *nv = CURRY_NEW_FLEX(Vector, vec->len);
        nv->hdr.type = T_VECTOR; nv->hdr.flags = 0; nv->len = vec->len;
        for (uint32_t i = 0; i < vec->len; i++) nv->data[i] = qq(child(vec->data[i], s, s->src), depth, memo);
        return vptr(nv);
    }
    if (!vis_pair(s->datum)) return strip(v);
    val_t tail, items = stx_list(v, &tail);
    val_t h = vcar(items);
    if (vis_nil(tail) && list_len(items) == 2) {
        if (is_named(h, S_UNQUOTE) || is_named(h, S_UNQUOTE_SPLICING)) {
            val_t arg = nth(items, 1);
            val_t a = depth == 1 ? expand_expr(arg) : qq(arg, depth - 1, memo);
            return scm_cons_src(id_sym(h), scm_cons(a, V_NIL), s->src);
        }
        if (is_named(h, S_QUASIQUOTE))
            return scm_cons_src(S_QUASIQUOTE, scm_cons(qq(nth(items, 1), depth + 1, memo), V_NIL), s->src);
    }
    Out o = { V_NIL };
    val_t t = V_NIL;
    for (val_t p = items; vis_pair(p); p = vcdr(p)) {
        /* (a . ,b) reads as (a unquote b) */
        if (vis_nil(tail) && vis_pair(vcdr(p)) && vis_nil(vcdr(vcdr(p))) &&
            (is_named(vcar(p), S_UNQUOTE) || is_named(vcar(p), S_UNQUOTE_SPLICING)) && p != items) {
            val_t arg = vcar(vcdr(p));
            val_t a = depth == 1 ? expand_expr(arg) : qq(arg, depth - 1, memo);
            t = scm_cons(id_sym(vcar(p)), scm_cons(a, V_NIL));
            break;
        }
        out_stx(&o, qq(vcar(p), depth, memo), vcar(p));
    }
    if (!vis_nil(tail)) t = qq(tail, depth, memo);
    return out_done(&o, t);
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
        if (is_id(target)) bind_macro(unuse(target, owner), list_len(items) == 3 ? nth(items, 2) : V_FALSE, false);
        return;
    case K_SYMBOLIC:
        for (val_t p = vcdr(items); vis_pair(p); p = vcdr(p))
            if (is_id(vcar(p))) bind_plain(unuse(vcar(p), owner));
        return;
    case K_DEFINE_RECORD_TYPE: {
        /* The names the compiler will define, R7RS or R6RS (where make-NAME,
         * NAME? and NAME-field are made up), from its own parser. They take
         * the scopes of the type name. A malformed form binds nothing; the
         * compiler reports it. */
        RecordTypeSpec spec;
        ExnHandler h;
        bool raised = false;
        SCM_PROTECT(h, record_type_build_spec(vcdr(strip(f)), V_FALSE, &spec), raised = true);
        if (raised) return;
        Stx *ts = as_stx(unuse(target, owner));
        for (int i = 0; i < spec.count; i++)
            if (vis_symbol(spec.bindings[i].name))
                bind_plain(mk(spec.bindings[i].name, ts->scopes, ts->src, NULL, false));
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
static val_t expand_body(val_t forms) {
    Scope *b = scope_new();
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
        SrMacro *m;
        while ((m = macro_use(f)) != NULL) {   /* as far as needed to see a definition */
            count_expansion(&steps, f);
            f = expand_use(f, m, b);
            used = true;
        }
        int core = core_of(f);
        if (core >= 0) {
            val_t t, items = stx_list(f, &t);
            Kind k = core_forms[core].k;
            if (vis_nil(t) && (k == K_BEGIN || k == K_COND_EXPAND || k == K_INCLUDE))
                count_expansion(&steps, f);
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

/* ---- Core forms ------------------------------------------------------------ */

static val_t expand_core(val_t v, int core, val_t items) {
    Kind k = core_forms[core].k;
    int n = list_len(items);
    switch (k) {
    case K_QUOTE:
    case K_SYMBOLIC:
        return strip(v);

    /* Passed through to the compiler, which reads them itself; a reference
     * to an enclosing local (a define-rule guard, a record protocol) must
     * still reach the renamed local. */
    case K_RAW:
    case K_DEFINE_RECORD_TYPE:
        return strip_locals(v);

    case K_QUASIQUOTE:
        if (n != 2) return strip(v);
        return form(v, core, scm_cons(qq(nth(items, 1), 1, hash_make(SET_CMP_EQ)), V_NIL));

    case K_EXPRS:
    case K_BEGIN:
        return form(v, core, expand_exprs(vcdr(items)));

    case K_COND_EXPAND: {
        val_t body = cond_expand_pick(v, items);
        return scm_cons_src(S_BEGIN, expand_exprs(body), src_of(v));
    }

    case K_INCLUDE: {
        val_t got = include_forms(v, items, *core_forms[core].sym == S_INCLUDE_CI);
        if (got == V_VOID) return strip(v);
        return scm_cons_src(S_BEGIN, expand_exprs(got), src_of(v));
    }

    case K_DEFINE: {
        if (n < 2) return strip(v);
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
        if (!is_list_stx(target)) return strip(v);
        val_t tt, ti = stx_list(target, &tt);
        if (!is_id(vcar(ti))) return strip(v);   /* curried define: the compiler's error */
        val_t name = var_of(vcar(ti));
        /* the formals: what follows the name, as syntax */
        Out fo = { V_NIL };
        for (val_t p = vcdr(ti); vis_pair(p); p = vcdr(p)) out_add(&fo, vcar(p), 0);
        val_t raw_formals = out_done(&fo, tt);
        val_t fs = vis_stx(raw_formals) ? raw_formals   /* (define (f . rest) ...) */
                 : mk(raw_formals, as_stx(target)->scopes, src_of(target), NULL, true);
        val_t lp = lambda_parts(fs, drop(items, 2));
        if (lp == V_VOID) return strip(v);
        return form(v, core, scm_cons_src(scm_cons_src(name, vcar(lp), src_of(target)), vcdr(lp), src_of(target)));
    }

    case K_DEFINE_VALUES: {
        if (n != 3) return strip(v);
        val_t target = nth(items, 1);
        val_t f;
        if (is_id(target)) f = var_of(target);
        else if (vis_nil(as_stx(target)->datum)) f = V_NIL;
        else if (is_list_stx(target)) {
            val_t tt, ti = stx_list(target, &tt);
            Out o = { V_NIL };
            for (val_t p = ti; vis_pair(p); p = vcdr(p)) {
                if (!is_id(vcar(p))) return strip(v);
                out_stx(&o, var_of(vcar(p)), vcar(p));
            }
            if (!vis_nil(tt) && !is_id(tt)) return strip(v);
            f = out_done(&o, vis_nil(tt) ? V_NIL : var_of(tt));
        } else return strip(v);
        return form(v, core, scm_cons_src(f, scm_cons(expand_expr(nth(items, 2)), V_NIL), src_of(target)));
    }

    case K_DEFINED_P:
        if (n != 2 || !is_id(nth(items, 1))) return strip(v);
        return form(v, core, scm_cons(var_of(nth(items, 1)), V_NIL));

    case K_SET:
        if (n != 3 || !is_id(nth(items, 1))) return strip(v);
        return form(v, core, scm_cons_src(var_of(nth(items, 1)),
                                          scm_cons(expand_expr(nth(items, 2)), V_NIL), src_of(nth(items, 1))));

    case K_LAMBDA: {
        if (n < 3) return strip(v);
        val_t lp = lambda_parts(nth(items, 1), drop(items, 2));
        if (lp == V_VOID) return strip(v);
        return form(v, core, lp);
    }

    case K_LET:               return expand_let(v, core, items);
    case K_LET_STAR:          return expand_let_seq(v, core, items, false);
    case K_LETREC:            return expand_let_seq(v, core, items, true);
    case K_LET_VALUES:        return expand_let_values(v, core, items, false);
    case K_LET_STAR_VALUES:   return expand_let_values(v, core, items, true);
    case K_DO:                return expand_do(v, core, items);

    case K_COND:
        return form(v, core, expand_clauses(vcdr(items), false));

    case K_CASE:
        if (n < 2) return strip(v);
        return form(v, core, scm_cons(expand_expr(nth(items, 1)), expand_clauses(drop(items, 2), true)));

    case K_RECEIVE: {
        if (n < 4) return form(v, core, expand_exprs(vcdr(items)));   /* not the form: a call */
        val_t e = expand_expr(nth(items, 2));
        Scope *sc = scope_new();
        val_t seen = V_NIL;
        val_t f = bind_formals(nth(items, 1), sc, &seen);
        if (f == V_VOID) return strip(v);
        return form(v, core, scm_cons(f, scm_cons(e, expand_body(list_scope(drop(items, 3), sc)))));
    }

    case K_PARAMETERIZE: {
        if (n < 3) return strip(v);
        val_t ps = nth(items, 1);
        val_t pl = V_NIL, pt = V_NIL;
        if (is_list_stx(ps)) { pl = stx_list(ps, &pt); if (!vis_nil(pt)) return strip(v); }
        else if (!vis_nil(as_stx(ps)->datum)) return strip(v);
        Out o = { V_NIL };
        for (val_t p = pl; vis_pair(p); p = vcdr(p)) {
            if (!is_list_stx(vcar(p))) return strip(v);
            val_t bt, bi = stx_list(vcar(p), &bt);
            if (!vis_nil(bt) || list_len(bi) != 2) return strip(v);
            out_stx(&o, scm_cons_src(expand_expr(vcar(bi)), scm_cons(expand_expr(nth(bi, 1)), V_NIL),
                                     src_of(vcar(p))), vcar(p));
        }
        return form(v, core, scm_cons_src(out_done(&o, V_NIL), expand_body(drop(items, 2)), src_of(ps)));
    }

    case K_GUARD: {
        if (n < 3 || !is_list_stx(nth(items, 1))) return strip(v);
        val_t spec = nth(items, 1);
        val_t st, si = stx_list(spec, &st);
        if (!vis_nil(st) || !is_id(vcar(si))) return strip(v);
        Scope *sc = scope_new();
        val_t u = bind_local(stx_scope(vcar(si), sc, false));
        val_t clauses = expand_clauses(list_scope(vcdr(si), sc), false);
        return form(v, core, scm_cons_src(scm_cons_src(u, clauses, src_of(spec)),
                                          expand_body(drop(items, 2)), src_of(spec)));
    }

    case K_DEFINE_SYNTAX:
        /* (define-syntax name transformer): bound already (a body's first
         * pass, or expand_top). The name is plain, and the compiler still
         * gets the form: the old expander has the macro too, for uses it
         * gets as data (the operands of an old-expander macro use). */
        if (n != 3 || !is_id(nth(items, 1))) return strip(v);
        return form(v, core, scm_cons(id_sym(nth(items, 1)), scm_cons(strip_transformer(nth(items, 2)), V_NIL)));

    case K_LET_SYNTAX: {
        /* (let-syntax ((name transformer) ...) body ...): the names are
         * bound in a scope on the body (and, for letrec-syntax, on the
         * transformers too); each name is output as written, since the
         * compiler registers the macro under it, and each transformer
         * with its references to enclosing locals renamed. */
        if (n < 3) return strip(v);
        bool rec = *core_forms[core].sym == S_LETREC_SYNTAX;
        val_t bindings = nth(items, 1);
        if (!is_list_stx(bindings)) return form(v, core, scm_cons(strip(bindings), expand_body(drop(items, 2))));
        Scope *sc = scope_new();
        val_t bt, bl = stx_list(bindings, &bt);
        for (val_t p = bl; vis_pair(p); p = vcdr(p)) {
            if (!is_list_stx(vcar(p))) continue;
            val_t xt, xi = stx_list(vcar(p), &xt);
            if (is_id(vcar(xi)))
                bind_macro(stx_scope(vcar(xi), sc, false),
                           !vis_pair(vcdr(xi)) ? V_FALSE : rec ? stx_scope(nth(xi, 1), sc, false) : nth(xi, 1),
                           false);
        }
        Out o = { V_NIL };
        for (val_t p = bl; vis_pair(p); p = vcdr(p)) {
            val_t b = vcar(p);
            if (!is_list_stx(b)) { out_stx(&o, strip(b), b); continue; }
            val_t xt, xi = stx_list(b, &xt);
            Out so = { V_NIL };
            for (val_t q = vcdr(xi); vis_pair(q); q = vcdr(q))
                out_stx(&so, strip_transformer(rec ? stx_scope(vcar(q), sc, false) : vcar(q)), vcar(q));
            val_t name = is_id(vcar(xi)) ? id_sym(vcar(xi)) : strip(vcar(xi));
            out_stx(&o, scm_cons_src(name, out_done(&so, V_NIL), src_of(b)), b);
        }
        return form(v, core, scm_cons_src(out_done(&o, bt == V_NIL ? V_NIL : strip(bt)),
                                          expand_body(list_scope(drop(items, 2), sc)), src_of(bindings)));
    }

    case K_WITH_ASSUMPTIONS: {
        if (n < 3) return strip(v);
        val_t cs = nth(items, 1);
        if (!is_list_stx(cs)) return strip(v);
        val_t ct, ci = stx_list(cs, &ct);
        if (!vis_nil(ct)) return strip(v);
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
        return form(v, core, scm_cons_src(out_done(&o, V_NIL), expand_body(drop(items, 2)), src_of(cs)));
    }

    case K_DEFINE_ALGEBRA:
        return form(v, core, expand_exprs(vcdr(items)));
    }
    return strip(v);
}

static val_t expand_expr(val_t v) {
    check_c_stack_depth("expand");
    unsigned steps = 0;
    for (;;) {
        Stx *s = as_stx(v);
        val_t d = s->datum;
        if (vis_symbol(d)) return var_of(v);
        if (!vis_pair(d)) return strip(v);
        /* the head first: a macro use is not taken apart (that would cost
         * the length of its operands at every step of a macro walking them) */
        val_t h = vcar(d);
        val_t hs = vis_stx(h) ? h : child(h, s, src_of(v));
        val_t b = is_id(hs) ? resolve_head(hs) : V_FALSE;
        if (is_sr(b)) {
            count_expansion(&steps, v);
            v = expand_use(v, sr_of(b), NULL);
            continue;
        }
        val_t tail, items = stx_list(v, &tail);
        val_t head = vcar(items);
        if (is_id(head)) {
            if (vis_fixnum(b)) {
                if (!vis_nil(tail)) return strip(v);   /* the compiler's "malformed form" */
                return expand_core(v, (int)vunfix(b), items);
            }
            /* a use of an old-expander macro: data to it, locals renamed */
            if (is_old_macro(b) || (b == id_sym(head) && sym_is_interned(b) && compiler_global_macro_p(b)))
                return strip_locals(v);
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
    SrMacro *m;
    while ((m = macro_use(v)) != NULL) {
        count_expansion(&steps, v);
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
    } else if (*core_forms[core].sym == S_IMPORT) {
        forget_top_macros();
    } else if (k == K_DEFINE_VALUES && n >= 2 && is_list_stx(nth(items, 1))) {
        val_t tt, ti = stx_list(nth(items, 1), &tt);
        for (; vis_pair(ti); ti = vcdr(ti)) unbind_top_macro(vcar(ti));
        unbind_top_macro(tt);
    } else if (k == K_DEFINE_VALUES && n >= 2) {
        unbind_top_macro(nth(items, 1));
    }
    return expand_core(v, core, items);
}

val_t expand_toplevel(val_t f) {
    pthread_once(&g_once, init_core);
    uint32_t src = pair_src(f);
    return expand_top(stx_make(f, top_set(), src));
}
