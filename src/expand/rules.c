/*
 * syntax-rules in the new expander (piece 2b; see
 * docs/thoughts/expander-design-2026-12-27.md, section 3.5).
 *
 * A macro's rules are compiled once, when it is defined: each pattern to a
 * tree of PNodes, each template to a tree of TNodes. A use matches the
 * pattern against the use's syntax objects and builds the template's
 * output from them. Nothing is renamed: an identifier the template
 * introduces keeps the scopes it had where the macro was defined, and the
 * caller (expand.c) flips the use's introduction scope on the output. That
 * is the whole of hygiene here.
 *
 * Pattern variables are told apart from other template identifiers with
 * bound-identifier=? (same symbol, same scopes), so a macro made by a macro
 * cannot mistake a use-site name for its own pattern variable. Literals
 * are matched with free-identifier=? (both sides refer to the same
 * binding, or are both unbound with the same name).
 *
 * R7RS 4.3.2: a custom ellipsis, (... ...) and (... template) escapes,
 * patterns with elements after the ellipsis and a dotted tail, vectors, _
 * (a literal if listed as one), and x ... ... in a template.
 */

#include "internal.h"
#include "../symbol.h"
#include "../gc.h"
#include "../eval.h"
#include "../builtins.h"
#include "../compiler.h"
#include "../lang_registry.h"
#include "../set.h"
#include <string.h>

typedef enum { P_ANY, P_VAR, P_LIT, P_DATUM, P_LIST, P_VEC } PKind;

typedef struct PNode {
    PKind          k;
    int32_t        var;     /* P_VAR */
    val_t          datum;   /* P_LIT: the literal as written (syntax); P_DATUM: the datum */
    struct PNode **item;    /* P_LIST, P_VEC */
    uint32_t       n;
    int32_t        ell;     /* the item an ellipsis follows, or -1 */
    uint32_t       ell_lo, ell_hi;   /* the variables under that item: [lo, hi) */
    struct PNode  *tail;    /* P_LIST: the pattern for a dotted tail; NULL for () */
} PNode;

typedef enum { T_CONST, T_VAR, T_LIST, T_VEC } TKind;

typedef struct TNode {
    TKind          k;
    int32_t        var;     /* T_VAR */
    val_t          stx;     /* the template part as written */
    struct TNode **item;    /* T_LIST, T_VEC */
    uint8_t       *ell;     /* per item: the ellipses after it */
    uint32_t       n;
    struct TNode  *tail;    /* T_LIST: a dotted tail, or NULL */
    /* An item followed by an ellipsis: the pattern variables used under it,
     * each with the fewest ellipses between this node and a use of it.
     * A variable drives the ellipsis if its depth left is more than that
     * (R7RS 4.3.2: in ((a b ...) ...), b's own ellipsis is inside). */
    int32_t       *vars;
    uint8_t       *inner;
    uint32_t       nvars;
} TNode;

typedef struct {
    PNode   *pat;     /* the pattern without its keyword */
    TNode   *tmpl;
    uint32_t nvars;
    uint8_t *depth;   /* per variable: the ellipses it is under */
    val_t   *ids;     /* per variable: its identifier (for errors) */
} Rule;

struct SrMacro {
    val_t    name;
    uint32_t nrules;
    Rule    *rule;
    val_t    spec;   /* the (syntax-rules ...) it was parsed from: the .scc cache keeps it */
};

/* ---- Shared helpers ------------------------------------------------------ */

static bool is_id(val_t v) { return stx_is_identifier(v); }
static val_t id_sym(val_t v) { return as_stx(v)->datum; }

static uint32_t list_len(val_t l) { uint32_t n = 0; for (; vis_pair(l); l = vcdr(l)) n++; return n; }

static val_t rev(val_t l) {
    val_t r = V_NIL;
    for (; vis_pair(l); l = vcdr(l)) r = scm_cons(vcar(l), r);
    return r;
}

/* The elements of a syntax object whose datum is a vector, as a list. */
static val_t vec_items(val_t v) {
    Stx *s = as_stx(v);
    Vector *vec = as_vec(s->datum);
    val_t r = V_NIL;
    for (uint32_t i = vec->len; i-- > 0; ) r = scm_cons(ex_child(vec->data[i], s, s->src), r);
    return r;
}

bool ex_same_binding(val_t a, val_t b) {
    if (a == b) return true;
    if (!vis_pair(a) || !vis_pair(b) || vcar(a) != vcar(b)) return false;
    if (vcdr(a) == vcdr(b)) return true;
    /* one macro: macro_binding makes a new (syntax-rules . #<cptr>) each
     * time it is called for the same MacroB */
    return vcar(a) == S_SYNTAX_RULES && vis_cptr(vcdr(a)) && vis_cptr(vcdr(b)) &&
           as_cptr(vcdr(a))->ptr == as_cptr(vcdr(b))->ptr;
}

/* ---- Patterns ------------------------------------------------------------ */

typedef struct {
    val_t    ell;    /* the ellipsis symbol, or V_FALSE */
    val_t    lits;   /* the literals' symbols */
    val_t    ids;    /* the variables' identifiers, newest first */
    val_t    depths; /* their depths, newest first */
    uint32_t nvars;
    bool     bad;
} PCtx;

static bool memq_(val_t l, val_t x) {
    for (; vis_pair(l); l = vcdr(l)) if (vcar(l) == x) return true;
    return false;
}

static bool is_ell(val_t ell, val_t v) { return ell != V_FALSE && is_id(v) && id_sym(v) == ell; }

static PNode *pnode(PKind k) {
    PNode *n = CURRY_NEW(PNode);
    memset(n, 0, sizeof *n);
    n->k = k;
    n->ell = -1;
    return n;
}

static PNode *pcomp(PCtx *cx, val_t p, uint32_t depth);

/* A list (or vector) of patterns, with a dotted tail (V_NIL: none). */
static PNode *pseq(PCtx *cx, PKind k, val_t items, val_t tail, uint32_t depth) {
    PNode *n = pnode(k);
    uint32_t len = list_len(items), cnt = 0;
    n->item = (PNode **)gc_alloc((len ? len : 1) * sizeof(PNode *));
    for (val_t p = items; vis_pair(p); p = vcdr(p)) {
        val_t it = vcar(p);
        if (is_ell(cx->ell, it)) {
            if (cnt == 0 || n->ell >= 0) { cx->bad = true; return n; }   /* first, or a second one */
            n->ell = (int32_t)cnt - 1;
            continue;
        }
        bool under = vis_pair(vcdr(p)) && is_ell(cx->ell, vcar(vcdr(p)));
        uint32_t lo = cx->nvars;
        n->item[cnt++] = pcomp(cx, it, under ? depth + 1 : depth);
        if (under) { n->ell_lo = lo; n->ell_hi = cx->nvars; }
    }
    n->n = cnt;
    if (!vis_nil(tail)) n->tail = pcomp(cx, tail, depth);
    return n;
}

static PNode *pcomp(PCtx *cx, val_t p, uint32_t depth) {
    check_c_stack_depth("syntax-rules");
    val_t d = as_stx(p)->datum;
    if (vis_symbol(d)) {
        if (memq_(cx->lits, d)) { PNode *n = pnode(P_LIT); n->datum = p; return n; }
        if (d == S_UNDERSCORE) return pnode(P_ANY);
        if (is_ell(cx->ell, p)) { cx->bad = true; return pnode(P_ANY); }
        PNode *n = pnode(P_VAR);
        n->var = (int32_t)cx->nvars++;
        cx->ids = scm_cons(p, cx->ids);
        cx->depths = scm_cons(vfix(depth), cx->depths);
        return n;
    }
    if (vis_pair(d)) {
        val_t tail, items = ex_stx_list(p, &tail);
        return pseq(cx, P_LIST, items, tail, depth);
    }
    if (vis_vector(d)) return pseq(cx, P_VEC, vec_items(p), V_NIL, depth);
    if (vis_nil(d)) return pnode(P_LIST);
    PNode *n = pnode(P_DATUM);
    n->datum = ex_strip(p);
    return n;
}

/* ---- Matching ------------------------------------------------------------ */

static bool pmatch(const PNode *n, val_t f, val_t *vals);

/* What is left of a list after the items a pattern took: items (syntax
 * objects) then tail (a syntax object or V_NIL), as one syntax object. */
static val_t rest_stx(val_t items, val_t tail, val_t ctx) {
    Stx *c = as_stx(ctx);
    if (!vis_pair(items))
        return vis_nil(tail) ? ex_mk(V_NIL, c->scopes, c->src, NULL, false) : tail;
    val_t r = tail;
    for (val_t p = rev(items); vis_pair(p); p = vcdr(p)) r = scm_cons(vcar(p), r);
    return ex_mk(r, c->scopes, c->src, NULL, true);
}

static bool mtail(const PNode *n, val_t items, val_t tail, val_t ctx, val_t *vals) {
    if (!n->tail) return vis_nil(items) && vis_nil(tail);
    return pmatch(n->tail, rest_stx(items, tail, ctx), vals);
}

/* items (syntax objects) and tail (V_NIL or a syntax object) against the
 * items and tail of n. */
static bool mseq(const PNode *n, val_t items, val_t tail, val_t ctx, val_t *vals) {
    if (n->ell < 0) {
        for (uint32_t i = 0; i < n->n; i++, items = vcdr(items))
            if (!vis_pair(items) || !pmatch(n->item[i], vcar(items), vals)) return false;
        return mtail(n, items, tail, ctx, vals);
    }
    uint32_t len = list_len(items), fixed = n->n - 1;
    if (len < fixed) return false;
    if (!n->tail && !vis_nil(tail)) return false;
    uint32_t e = (uint32_t)n->ell, reps = len - fixed;
    for (uint32_t i = 0; i < e; i++, items = vcdr(items))
        if (!pmatch(n->item[i], vcar(items), vals)) return false;
    uint32_t lo = n->ell_lo, nv = n->ell_hi - n->ell_lo;
    val_t *acc = nv ? (val_t *)gc_alloc(nv * sizeof(val_t)) : NULL;
    for (uint32_t v = 0; v < nv; v++) acc[v] = V_NIL;
    for (uint32_t r = 0; r < reps; r++, items = vcdr(items)) {
        if (!pmatch(n->item[e], vcar(items), vals)) return false;
        for (uint32_t v = 0; v < nv; v++) acc[v] = scm_cons(vals[lo + v], acc[v]);
    }
    for (uint32_t v = 0; v < nv; v++) vals[lo + v] = rev(acc[v]);
    for (uint32_t i = e + 1; i < n->n; i++, items = vcdr(items))
        if (!pmatch(n->item[i], vcar(items), vals)) return false;
    return mtail(n, items, tail, ctx, vals);
}

/* f (a syntax object), its first skip elements passed over, against the
 * items and tail of n, which has no ellipsis. Only the elements the
 * pattern names are made into syntax objects, and the rest of the list is
 * one: so (x . r) costs O(1), not the length of the list. */
static bool mwalk(const PNode *n, val_t f, uint32_t skip, val_t *vals) {
    const Stx *ctx = as_stx(f);
    val_t d = ctx->datum;
    uint32_t src = ctx->src;
    for (uint32_t i = 0; i < skip + n->n; i++) {
        while (vis_stx(d)) {   /* a list continued in a syntax object */
            val_t w = ex_child(d, ctx, src);
            ctx = as_stx(w);
            d = ctx->datum;
        }
        if (!vis_pair(d)) return false;
        uint32_t s = pair_src(d);
        if (s) src = s;
        if (i >= skip && !pmatch(n->item[i - skip], ex_child(vcar(d), ctx, src), vals)) return false;
        d = vcdr(d);
    }
    while (vis_stx(d)) {
        val_t w = ex_child(d, ctx, src);
        ctx = as_stx(w);
        d = ctx->datum;
    }
    if (!n->tail) return vis_nil(d);
    return pmatch(n->tail, ex_child(d, ctx, src), vals);
}

static bool pmatch(const PNode *n, val_t f, val_t *vals) {
    check_c_stack_depth("syntax-rules");
    switch (n->k) {
    case P_ANY:   return true;
    case P_VAR:   vals[n->var] = f; return true;
    case P_LIT:   return is_id(f) && ex_same_binding(ex_resolve(f), ex_resolve(n->datum));
    case P_DATUM: return scm_equal(ex_strip(f), n->datum);
    case P_LIST: {
        val_t d = as_stx(f)->datum;
        if (!vis_nil(d) && !vis_pair(d)) return false;
        if (n->ell < 0) return mwalk(n, f, 0, vals);
        if (vis_nil(d)) return mseq(n, V_NIL, V_NIL, f, vals);
        val_t tail, items = ex_stx_list(f, &tail);
        return mseq(n, items, tail, f, vals);
    }
    case P_VEC: {
        val_t d = as_stx(f)->datum;
        if (!vis_vector(d)) return false;
        if (n->ell < 0 && as_vec(d)->len != n->n) return false;
        return mseq(n, vec_items(f), V_NIL, f, vals);
    }
    }
    return false;
}

/* ---- Templates ----------------------------------------------------------- */

typedef struct {
    val_t     ell;
    val_t    *ids;     /* the rule's variables, oldest first */
    uint32_t  nvars;
    bool      bad;
    uint32_t *stamp;   /* per variable: the collect() round that saw it last */
    uint8_t  *inner;   /* per variable: its fewest ellipses in that round */
    int32_t  *found;   /* the variables that round saw */
    uint32_t  round, nfound;
    /* syntax-case (#'): a variable is an identifier that resolves to a
     * pattern variable's binding, one of binds[0..nvars); NULL for
     * syntax-rules, where it is bound-identifier=? to one of ids. */
    const val_t *binds;
    val_t      (*pvar)(val_t id);
    /* shared data (#1002): datum -> a TMemo, a part found to be constant,
     * so a part reached again by another path is not walked again (0:
     * not made yet). */
    val_t        memo;
} TCtx;

/* A part of a template found constant: reused for the same datum only
 * with the same scopes, pending scopes and escape, so it means the same. */
typedef struct { TNode *n; const ScopeSet *scopes; const StxOps *ops; bool esc; } TMemo;

/* The variable the identifier t is (bound-identifier=?), or -1. The last of
 * equal ones wins, as in the old expander. */
static int32_t find_var(const TCtx *cx, val_t t) {
    if (cx->binds) {
        val_t b = cx->pvar(t);
        if (b == V_FALSE) return -1;
        for (uint32_t i = 0; i < cx->nvars; i++) if (cx->binds[i] == b) return (int32_t)i;
        return -1;
    }
    Stx *s = as_stx(t);
    for (uint32_t i = cx->nvars; i-- > 0; ) {
        Stx *v = as_stx(cx->ids[i]);
        if (v->datum == s->datum && sset_equal(v->scopes, s->scopes)) return (int32_t)i;
    }
    return -1;
}

static TNode *tnode(TKind k, val_t stx) {
    TNode *n = CURRY_NEW(TNode);
    memset(n, 0, sizeof *n);
    n->k = k;
    n->stx = stx;
    return n;
}

/* The variables used under n, each with the fewest ellipses between n
 * and a use of it, into cx->found / cx->inner (one round per call of
 * set_vars). */
static void collect(TCtx *cx, const TNode *n, uint32_t inner) {
    check_c_stack_depth("syntax-rules");
    switch (n->k) {
    case T_CONST:
        return;
    case T_VAR: {
        uint32_t v = (uint32_t)n->var;
        uint8_t in = inner > 255 ? 255 : (uint8_t)inner;
        if (cx->stamp[v] != cx->round) {
            cx->stamp[v] = cx->round;
            cx->inner[v] = in;
            cx->found[cx->nfound++] = (int32_t)v;
        } else if (in < cx->inner[v]) {
            cx->inner[v] = in;
        }
        return;
    }
    case T_LIST:
    case T_VEC:
        for (uint32_t i = 0; i < n->n; i++) collect(cx, n->item[i], inner + n->ell[i]);
        if (n->tail) collect(cx, n->tail, inner);
        return;
    }
}

/* n is followed by an ellipsis: record its variables. */
static void set_vars(TCtx *cx, TNode *n) {
    cx->round++;
    cx->nfound = 0;
    collect(cx, n, 0);
    if (!cx->nfound) return;
    n->nvars = cx->nfound;
    n->vars = (int32_t *)gc_alloc_atomic(cx->nfound * sizeof(int32_t));
    n->inner = (uint8_t *)gc_alloc_atomic(cx->nfound);
    for (uint32_t k = 0; k < cx->nfound; k++) {
        n->vars[k] = cx->found[k];
        n->inner[k] = cx->inner[cx->found[k]];
    }
}

static TNode *tcomp(TCtx *cx, val_t t, bool esc);

static TNode *tseq(TCtx *cx, TKind k, val_t t, val_t items, val_t tail, bool esc) {
    TNode *n = tnode(k, t);
    uint32_t len = list_len(items), cnt = 0;
    n->item = (TNode **)gc_alloc((len ? len : 1) * sizeof(TNode *));
    n->ell = (uint8_t *)gc_alloc_atomic(len ? len : 1);
    bool changed = false;
    for (val_t p = items; vis_pair(p); p = vcdr(p)) {
        val_t it = vcar(p);
        if (!esc && is_ell(cx->ell, it)) {
            if (cnt == 0 || n->ell[cnt - 1] == 255) { cx->bad = true; return n; }
            n->ell[cnt - 1]++;
            continue;
        }
        n->ell[cnt] = 0;
        n->item[cnt] = tcomp(cx, it, esc);
        /* a constant that is not the item itself: an escape, (... x). By
         * datum: a remembered part (#1002) holds the syntax object of the
         * path that first reached it, with the same datum and scopes. */
        if (n->item[cnt]->k != T_CONST || as_stx(n->item[cnt]->stx)->datum != as_stx(it)->datum) changed = true;
        cnt++;
    }
    n->n = cnt;
    if (!vis_nil(tail)) {
        n->tail = tcomp(cx, tail, esc);
        if (n->tail->k != T_CONST || as_stx(n->tail->stx)->datum != as_stx(tail)->datum) changed = true;
    }
    for (uint32_t i = 0; i < cnt; i++)
        if (n->ell[i]) set_vars(cx, n->item[i]);
    /* nothing substituted, repeated or escaped, here or below: the part as
     * written */
    bool plain = !changed;
    for (uint32_t i = 0; i < cnt && plain; i++) plain = n->ell[i] == 0;
    if (plain) { n->k = T_CONST; n->item = NULL; n->ell = NULL; n->n = 0; n->tail = NULL; }
    return n;
}

static TNode *tcomp(TCtx *cx, val_t t, bool esc) {
    check_c_stack_depth("syntax-rules");
    val_t d = as_stx(t)->datum;
    if (vis_symbol(d)) {
        int32_t v = find_var(cx, t);
        if (v < 0) return tnode(T_CONST, t);
        TNode *n = tnode(T_VAR, t);
        n->var = v;
        return n;
    }
    if (!vis_pair(d) && !vis_vector(d)) return tnode(T_CONST, t);
    const Stx *st = as_stx(t);
    if (cx->memo) {
        val_t got = hash_ref(cx->memo, d, V_FALSE);
        if (got != V_FALSE) {
            const TMemo *m = (const TMemo *)as_cptr(got)->ptr;
            if (m->scopes == st->scopes && m->ops == st->ops && m->esc == esc) return m->n;
        }
    }
    TNode *n;
    if (vis_pair(d)) {
        val_t tail, items = ex_stx_list(t, &tail);
        /* (... template): the template with the ellipsis as data */
        if (!esc && vis_nil(tail) && list_len(items) == 2 && is_ell(cx->ell, vcar(items)))
            return tcomp(cx, vcar(vcdr(items)), true);
        n = tseq(cx, T_LIST, t, items, tail, esc);
    } else {
        n = tseq(cx, T_VEC, t, vec_items(t), V_NIL, esc);
    }
    if (n->k == T_CONST) {
        if (!cx->memo) cx->memo = hash_make(SET_CMP_EQ);
        TMemo *m = CURRY_NEW(TMemo);
        m->n = n; m->scopes = st->scopes; m->ops = st->ops; m->esc = esc;
        CPtr *c = CURRY_NEW(CPtr);
        c->hdr.type = T_CPTR; c->hdr.flags = 0;
        c->ptr = m;
        hash_set(cx->memo, d, vptr(c));
    }
    return n;
}

/* ---- Instantiation ------------------------------------------------------- */

typedef struct {
    const Rule *rule;
    val_t       use;
    uint32_t    src;   /* the use's: what the template builds is sourced there */
    const char *who;   /* for errors: syntax-rules or syntax */
} Inst;

static val_t tinst(const Inst *in, const TNode *n, val_t *vals, uint8_t *rd);

/* The outputs of n followed by k ellipses, consed onto *out (reversed). */
/* sub: an inner one of the ellipses after one item (x ... ...): a variable
 * of n was used up by the outer ones. */
static void tell(const Inst *in, const TNode *n, uint32_t k, bool sub, val_t *vals, uint8_t *rd, val_t *out) {
    uint32_t nv = in->rule->nvars;
    int32_t drv0 = -1;
    uint32_t reps = 0;
    for (uint32_t j = 0; j < n->nvars; j++) {
        int32_t v = n->vars[j];
        if (rd[v] <= n->inner[j]) continue;   /* a constant here, or repeated inside */
        uint32_t len = list_len(vals[v]);
        if (drv0 < 0) { drv0 = v; reps = len; }
        else if (len != reps)
            scm_raise(V_FALSE, "%s: the pattern variables %s and %s under one ellipsis matched %u and %u items", in->who,
                      sym_cstr(as_stx(in->rule->ids[drv0])->datum), sym_cstr(as_stx(in->rule->ids[v])->datum),
                      reps, len);
    }
    if (drv0 < 0) {
        /* A variable with depth left, all of it used by ellipses inside:
         * it is under more ellipses than in its pattern (R7RS: an error).
         * With no variable at all, nothing, as in the old expander. */
        for (uint32_t j = 0; j < n->nvars; j++)
            if (sub || rd[n->vars[j]] > 0)
                scm_raise(V_FALSE, "%s: the pattern variable %s is used under more ellipses than in its pattern", in->who,
                          sym_cstr(as_stx(in->rule->ids[n->vars[j]])->datum));
        return;
    }
    val_t   *v2  = (val_t *)gc_alloc(nv * sizeof(val_t));
    val_t   *cur = (val_t *)gc_alloc(nv * sizeof(val_t));
    uint8_t *r2  = (uint8_t *)gc_alloc_atomic(nv);
    memcpy(v2, vals, nv * sizeof(val_t));
    memcpy(r2, rd, nv);
    for (uint32_t j = 0; j < n->nvars; j++) {
        int32_t v = n->vars[j];
        if (rd[v] <= n->inner[j]) continue;
        r2[v] = rd[v] - 1;
        cur[v] = vals[v];
    }
    for (uint32_t i = 0; i < reps; i++) {
        for (uint32_t j = 0; j < n->nvars; j++) {
            int32_t v = n->vars[j];
            if (rd[v] <= n->inner[j]) continue;
            v2[v] = vcar(cur[v]);
            cur[v] = vcdr(cur[v]);
        }
        if (k > 1) tell(in, n, k - 1, true, v2, r2, out);
        else *out = scm_cons(tinst(in, n, v2, r2), *out);
    }
}

static val_t tinst(const Inst *in, const TNode *n, val_t *vals, uint8_t *rd) {
    check_c_stack_depth("syntax-rules");
    switch (n->k) {
    case T_CONST:
        return n->stx;
    case T_VAR:
        if (rd[n->var] > 0)
            scm_raise(V_FALSE, "%s: the pattern variable %s is used without its ellipsis", in->who,
                      sym_cstr(as_stx(n->stx)->datum));
        return vals[n->var];
    case T_LIST:
    case T_VEC: {
        val_t r = V_NIL;
        for (uint32_t i = 0; i < n->n; i++) {
            if (n->ell[i] == 0) r = scm_cons(tinst(in, n->item[i], vals, rd), r);
            else tell(in, n->item[i], n->ell[i], false, vals, rd, &r);
        }
        Stx *t = as_stx(n->stx);
        if (n->k == T_VEC) {
            uint32_t len = list_len(r);
            Vector *nv = CURRY_NEW_FLEX(Vector, len);
            nv->hdr.type = T_VECTOR; nv->hdr.flags = 0; nv->len = len;
            for (uint32_t i = len; i-- > 0; r = vcdr(r)) nv->data[i] = vcar(r);
            return ex_mk(vptr(nv), t->scopes, in->src, NULL, true);
        }
        val_t out = n->tail ? tinst(in, n->tail, vals, rd) : V_NIL;
        if (n->tail && r == V_NIL) return out;   /* (x ... . t) with no x: t itself, an identifier stays one */
        for (; vis_pair(r); r = vcdr(r)) out = scm_cons_src(vcar(r), out, in->src);
        return ex_mk(out, t->scopes, in->src, NULL, true);
    }
    }
    return V_VOID;
}

/* ---- Definition and use -------------------------------------------------- */

static val_t *list_to_array_rev(val_t l, uint32_t n) {   /* l newest first */
    val_t *a = (val_t *)gc_alloc((n ? n : 1) * sizeof(val_t));
    for (uint32_t i = n; i-- > 0; l = vcdr(l)) a[i] = vcar(l);
    return a;
}

/* One (pattern template) rule; false if it is malformed. */
static bool rule_comp(Rule *r, val_t rs, val_t ell, val_t lits) {
    if (!vis_stx(rs) || !vis_pair(as_stx(rs)->datum)) return false;
    val_t rt, ri = ex_stx_list(rs, &rt);
    if (!vis_nil(rt) || list_len(ri) != 2) return false;
    val_t pat = vcar(ri), tmpl = vcar(vcdr(ri));
    PCtx pc = { ell, lits, V_NIL, V_NIL, 0, false };
    if (vis_pair(as_stx(pat)->datum)) {
        val_t pt, pi = ex_stx_list(pat, &pt);   /* the keyword is ignored */
        r->pat = pseq(&pc, P_LIST, vcdr(pi), pt, 0);
    } else if (vis_vector(as_stx(pat)->datum)) {
        r->pat = NULL;   /* a vector never matches a use, which is a list */
    } else {
        scm_raise(V_FALSE, "syntax-rules: pattern must be a list or vector");
    }
    if (pc.bad) return false;
    r->nvars = pc.nvars;
    r->ids = list_to_array_rev(pc.ids, pc.nvars);
    r->depth = (uint8_t *)gc_alloc_atomic(pc.nvars ? pc.nvars : 1);
    val_t dl = pc.depths;
    for (uint32_t i = pc.nvars; i-- > 0; dl = vcdr(dl)) {
        intptr_t dep = vunfix(vcar(dl));
        if (dep > 255) return false;
        r->depth[i] = (uint8_t)dep;
    }
    uint32_t nv1 = r->nvars ? r->nvars : 1;
    TCtx tc = { ell, r->ids, r->nvars, false,
                (uint32_t *)gc_alloc_atomic(nv1 * sizeof(uint32_t)), (uint8_t *)gc_alloc_atomic(nv1),
                (int32_t *)gc_alloc_atomic(nv1 * sizeof(int32_t)), 0, 0, NULL, NULL, 0 };
    memset(tc.stamp, 0, nv1 * sizeof(uint32_t));
    r->tmpl = tcomp(&tc, tmpl, false);
    return !tc.bad;
}

SrMacro *sr_parse(val_t spec, val_t name) {
    if (!vis_stx(spec) || !vis_pair(as_stx(spec)->datum)) return NULL;
    val_t tail, items = ex_stx_list(spec, &tail);
    if (!vis_nil(tail)) return NULL;
    val_t head = vcar(items);
    if (!is_id(head)) return NULL;
    val_t hs = id_sym(head);
    if (hs != S_SYNTAX_RULES && lang_translate(hs) != S_SYNTAX_RULES) return NULL;
    val_t hb = ex_resolve(head);   /* syntax-rules itself, not a local of that name */
    if (!vis_symbol(hb) || !sym_is_interned(hb)) return NULL;
    if (compiler_name_is_value(hb)) return NULL;   /* nor a program's own procedure */
    /* A pattern or template with a cycle in it never ends (#776). */
    compiler_check_finite_datum(ex_strip(spec), "syntax-rules");

    val_t rest = vcdr(items), ell = S_REST;
    if (vis_pair(rest) && is_id(vcar(rest))) { ell = id_sym(vcar(rest)); rest = vcdr(rest); }
    if (!vis_pair(rest)) return NULL;
    val_t ls = vcar(rest), lits = V_NIL;
    rest = vcdr(rest);
    if (vis_pair(as_stx(ls)->datum)) {
        val_t lt, li = ex_stx_list(ls, &lt);
        if (!vis_nil(lt)) return NULL;
        for (; vis_pair(li); li = vcdr(li)) {
            if (!is_id(vcar(li))) return NULL;
            lits = scm_cons(id_sym(vcar(li)), lits);
        }
    } else if (!vis_nil(as_stx(ls)->datum)) {
        return NULL;
    }
    if (memq_(lits, ell)) ell = V_FALSE;   /* a literal ellipsis is no ellipsis */

    SrMacro *m = CURRY_NEW(SrMacro);
    m->name = name;
    m->spec = spec;
    m->nrules = list_len(rest);
    m->rule = (Rule *)gc_alloc((m->nrules ? m->nrules : 1) * sizeof(Rule));
    memset(m->rule, 0, (m->nrules ? m->nrules : 1) * sizeof(Rule));
    uint32_t i = 0;
    for (; vis_pair(rest); rest = vcdr(rest), i++)
        if (!rule_comp(&m->rule[i], vcar(rest), ell, lits)) return NULL;
    return m;
}

val_t sr_apply(SrMacro *m, val_t use) {
    val_t tail = V_NIL, args = V_VOID;   /* the operands, made only for a rule with an ellipsis */
    for (uint32_t i = 0; i < m->nrules; i++) {
        Rule *r = &m->rule[i];
        if (!r->pat) continue;
        val_t *vals = (val_t *)gc_alloc((r->nvars ? r->nvars : 1) * sizeof(val_t));
        if (r->pat->ell >= 0 && args == V_VOID) args = vcdr(ex_stx_list(use, &tail));
        if (r->pat->ell < 0 ? !mwalk(r->pat, use, 1, vals) : !mseq(r->pat, args, tail, use, vals)) continue;
        uint8_t *rd = (uint8_t *)gc_alloc_atomic(r->nvars ? r->nvars : 1);
        memcpy(rd, r->depth, r->nvars);
        Inst in = { r, use, as_stx(use)->src, "syntax-rules" };
        return tinst(&in, r->tmpl, vals, rd);
    }
    if (vis_symbol(m->name))
        scm_raise(V_FALSE, "syntax-rules: no matching pattern for %s", sym_cstr(m->name));
    scm_raise(V_FALSE, "syntax-rules: no matching pattern");
}

/* ---- syntax-case (piece 2c) ---------------------------------------------- */

struct ScPattern {
    PNode   *pat;
    uint32_t nvars;
    val_t   *ids;
    uint8_t *depth;
    val_t    src, lits;   /* what it was compiled from: the .scc cache keeps them */
};

ScPattern *sc_pattern(val_t pat, val_t lits) {
    compiler_check_finite_datum(ex_strip(pat), "syntax-case");
    PCtx pc = { S_REST, lits, V_NIL, V_NIL, 0, false };
    if (memq_(lits, S_REST)) pc.ell = V_FALSE;
    ScPattern *p = CURRY_NEW(ScPattern);
    p->src = pat;
    p->lits = lits;
    p->pat = pcomp(&pc, pat, 0);
    if (pc.bad) return NULL;
    p->nvars = pc.nvars;
    p->ids = list_to_array_rev(pc.ids, pc.nvars);
    p->depth = (uint8_t *)gc_alloc_atomic(pc.nvars ? pc.nvars : 1);
    val_t dl = pc.depths;
    for (uint32_t i = pc.nvars; i-- > 0; dl = vcdr(dl)) {
        intptr_t dep = vunfix(vcar(dl));
        if (dep > 255) return NULL;
        p->depth[i] = (uint8_t)dep;
    }
    return p;
}

uint32_t sc_pattern_nvars(const ScPattern *p) { return p->nvars; }
val_t    sc_pattern_src(const ScPattern *p, val_t *lits) { *lits = p->lits; return p->src; }
val_t    sr_macro_spec(const SrMacro *m, val_t *name) { *name = m->name; return m->spec; }
val_t    sc_pattern_id(const ScPattern *p, uint32_t i) { return p->ids[i]; }
uint32_t sc_pattern_depth(const ScPattern *p, uint32_t i) { return p->depth[i]; }

val_t sc_match(const ScPattern *p, val_t input) {
    val_t *vals = (val_t *)gc_alloc((p->nvars ? p->nvars : 1) * sizeof(val_t));
    if (!pmatch(p->pat, input, vals)) return V_FALSE;
    val_t r = V_NIL;
    /* left as syntax: a pattern variable is only seen through a template,
     * and sc_build unwraps what it builds */
    for (uint32_t i = p->nvars; i-- > 0; ) r = scm_cons(vals[i], r);
    return r;
}

struct ScTemplate {
    val_t    src;      /* what it was compiled from: the .scc cache keeps it */
    TNode   *t;
    Rule     r;        /* nvars, depth, ids (for errors) */
    val_t   *binds;    /* per variable: its pattern variable's binding */
    ScopeSet *dropped; /* the scopes pruning took off its constants */
};

/* The distinct pattern variables t refers to, into *acc (newest first) as
 * (binding . the first identifier naming it). */
/* seen: datum -> the syntax objects already scanned over it; one with the
 * same scopes and pending scopes finds the same pattern variables, so
 * shared data is scanned once per scope set, not once per path (#1002). */
static void sc_scan_in(val_t t, val_t (*pvar)(val_t), val_t *acc, uint32_t *n, val_t seen);

static void sc_scan(val_t t, val_t (*pvar)(val_t), val_t *acc, uint32_t *n) {
    sc_scan_in(t, pvar, acc, n, hash_make(SET_CMP_EQ));
}

static void sc_scan_in(val_t t, val_t (*pvar)(val_t), val_t *acc, uint32_t *n, val_t seen) {
    check_c_stack_depth("syntax");
    const Stx *st = as_stx(t);
    val_t d = st->datum;
    if (vis_pair(d) || vis_vector(d)) {
        val_t prev = hash_ref(seen, d, V_NIL);
        for (val_t e = prev; vis_pair(e); e = vcdr(e)) {
            const Stx *o = as_stx(vcar(e));
            if (o->ops == st->ops && sset_equal(o->scopes, st->scopes)) return;
        }
        hash_set(seen, d, scm_cons(t, prev));
    }
    if (vis_symbol(d)) {
        val_t b = pvar(t);
        if (b == V_FALSE) return;
        for (val_t p = *acc; vis_pair(p); p = vcdr(p)) if (vcar(vcar(p)) == b) return;
        *acc = scm_cons(scm_cons(b, t), *acc);
        ++*n;
        return;
    }
    if (vis_pair(d)) {
        val_t tail, items = ex_stx_list(t, &tail);
        for (; vis_pair(items); items = vcdr(items)) sc_scan_in(vcar(items), pvar, acc, n, seen);
        if (!vis_nil(tail)) sc_scan_in(tail, pvar, acc, n, seen);
        return;
    }
    if (vis_vector(d))
        for (val_t it = vec_items(t); vis_pair(it); it = vcdr(it)) sc_scan_in(vcar(it), pvar, acc, n, seen);
}

static void sc_prune(TNode *n, ScopeSet *drop, ScopeSet **dropped);

static ScTemplate *sc_template_in(val_t tmpl, val_t (*pvar)(val_t id), uint32_t (*depth_of)(val_t binding),
                                  ScopeSet *drop) {
    compiler_check_finite_datum(ex_strip(tmpl), "syntax");
    val_t acc = V_NIL;
    uint32_t n = 0;
    sc_scan(tmpl, pvar, &acc, &n);
    ScTemplate *st = CURRY_NEW(ScTemplate);
    st->src = tmpl;
    st->binds = (val_t *)gc_alloc((n ? n : 1) * sizeof(val_t));
    st->r.nvars = n;
    st->r.depth = (uint8_t *)gc_alloc_atomic(n ? n : 1);
    st->r.ids = (val_t *)gc_alloc((n ? n : 1) * sizeof(val_t));
    for (uint32_t i = n; i-- > 0; acc = vcdr(acc)) {
        st->binds[i] = vcar(vcar(acc));
        st->r.ids[i] = vcdr(vcar(acc));
        uint32_t dep = depth_of(st->binds[i]);
        st->r.depth[i] = (uint8_t)(dep > 255 ? 255 : dep);
    }
    uint32_t nv1 = n ? n : 1;
    TCtx tc = { S_REST, st->r.ids, n, false,
                (uint32_t *)gc_alloc_atomic(nv1 * sizeof(uint32_t)), (uint8_t *)gc_alloc_atomic(nv1),
                (int32_t *)gc_alloc_atomic(nv1 * sizeof(int32_t)), 0, 0, st->binds, pvar, 0 };
    memset(tc.stamp, 0, nv1 * sizeof(uint32_t));
    st->t = tcomp(&tc, tmpl, false);
    if (tc.bad) return NULL;
    st->dropped = drop ? drop : sset_empty();
    sc_prune(st->t, drop, &st->dropped);
    return st;
}

ScTemplate *sc_template(val_t tmpl, val_t (*pvar)(val_t id), uint32_t (*depth_of)(val_t binding)) {
    return sc_template_in(tmpl, pvar, depth_of, NULL);
}

ScTemplate *sc_template_replay(val_t tmpl, val_t (*pvar)(val_t id), uint32_t (*depth_of)(val_t binding),
                               ScopeSet *drop) {
    return sc_template_in(tmpl, pvar, depth_of, drop ? drop : sset_empty());
}

ScopeSet *sc_template_dropped(const ScTemplate *t) { return t->dropped; }

/* The template's constants pruned, once, when it is compiled: by the
 * expander's threshold (ex_prune_record, noting what is dropped), or, from
 * a cache, of exactly the scopes in drop. */
static void sc_prune(TNode *n, ScopeSet *drop, ScopeSet **dropped) {
    if (n->k == T_CONST) {
        n->stx = drop ? ex_prune_only(n->stx, drop) : ex_prune_record(n->stx, dropped);
        return;
    }
    for (uint32_t i = 0; i < n->n; i++) sc_prune(n->item[i], drop, dropped);
    if (n->tail) sc_prune(n->tail, drop, dropped);
}

uint32_t sc_template_nvars(const ScTemplate *t) { return t->r.nvars; }
val_t    sc_template_src(const ScTemplate *t) { return t->src; }
val_t    sc_template_bind(const ScTemplate *t, uint32_t i) { return t->binds[i]; }
val_t    sc_template_const(const ScTemplate *t) { return t->t->k == T_CONST ? t->t->stx : V_VOID; }

static val_t sc_build_raw(const ScTemplate *t, int nvals, const val_t *vals) {
    uint32_t nv = t->r.nvars;
    if ((uint32_t)nvals != nv) scm_raise(V_FALSE, "syntax: internal error: %d values for %u variables", nvals, nv);
    val_t *v = (val_t *)gc_alloc((nv ? nv : 1) * sizeof(val_t));
    for (uint32_t i = 0; i < nv; i++) {
        v[i] = vals[i];
        if (t->r.depth[i] > 0 && !vis_nil(v[i]) && !vis_pair(v[i]))
            scm_raise(V_FALSE, "syntax: a pattern variable with an ellipsis holds no list");
    }
    uint8_t *rd = (uint8_t *)gc_alloc_atomic(nv ? nv : 1);
    memcpy(rd, t->r.depth, nv);
    Inst in = { &t->r, V_FALSE, vis_stx(t->t->stx) ? as_stx(t->t->stx)->src : 0, "syntax" };
    return tinst(&in, t->t, v, rd);
}

/* The template built: as syntax (sc_build_stx), or unwrapped (sc_build). */
val_t sc_build_stx(const ScTemplate *t, int nvals, const val_t *vals) { return sc_build_raw(t, nvals, vals); }
val_t sc_build(const ScTemplate *t, int nvals, const val_t *vals) { return ex_unwrap(sc_build_raw(t, nvals, vals)); }
