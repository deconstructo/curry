/* syntax_case.c -- the procedures on syntax objects (see syntax_case.h). */

#include "syntax_case.h"
#include "object.h"
#include "symbol.h"
#include "builtins.h"
#include "eval.h"
#include "expand/expand.h"
#include "expand/scope.h"
#include <stdio.h>

/* A plain symbol counts as an identifier with no scopes. */
static bool sc_is_ident(val_t v) { return vis_symbol(v) || stx_is_identifier(v); }
static val_t sc_ident_name(val_t v) { return vis_stx(v) ? as_stx(v)->datum : v; }

static val_t prim_syntax_to_datum(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    return expand_syntax_to_datum(av[0]);
}

/* (datum->syntax context datum): datum with the context identifier's
 * scopes. A plain symbol as the context has none: datum comes back as it
 * is. */
static val_t prim_datum_to_syntax(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!sc_is_ident(av[0]))
        scm_raise(V_FALSE, "datum->syntax: the context must be an identifier");
    if (vis_stx(av[0])) return expand_datum_to_syntax(av[0], av[1]);
    return av[1];
}

static val_t prim_identifier_p(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    return vbool(sc_is_ident(av[0]));
}

static val_t prim_bound_identifier_eq(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!sc_is_ident(av[0]) || !sc_is_ident(av[1]))
        scm_raise(V_FALSE, "bound-identifier=?: expected two identifiers");
    if (vis_stx(av[0]) && vis_stx(av[1])) return vbool(expand_bound_identifier_eq(av[0], av[1]));
    return vbool(vis_symbol(av[0]) && vis_symbol(av[1]) && av[0] == av[1]);
}

static val_t prim_free_identifier_eq(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    if (!sc_is_ident(av[0]) || !sc_is_ident(av[1]))
        scm_raise(V_FALSE, "free-identifier=?: expected two identifiers");
    if (vis_stx(av[0]) && vis_stx(av[1])) return vbool(expand_free_identifier_eq(av[0], av[1]));
    return vbool(sc_ident_name(av[0]) == sc_ident_name(av[1]));
}

static val_t prim_generate_temporaries(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    int n = scm_list_length(expand_syntax_to_datum(av[0]));
    if (n < 0) scm_raise(V_FALSE, "generate-temporaries: expected a list");
    val_t r = V_NIL;
    for (int i = 0; i < n; i++) r = scm_cons(expand_temporary(), r);
    return r;
}

static const char *sc_text(val_t v, char *buf, size_t n) {
    if (vis_string(v)) { uint32_t sl; const char *sd = str_view(as_str(v), &sl); snprintf(buf, n, "%.*s", (int)sl, sd); return buf; }
    if (vis_symbol(v)) return sym_cstr(v);
    if (stx_is_identifier(v)) return sym_cstr(as_stx(v)->datum);
    return NULL;
}

/* (syntax-violation who message form [subform]) */
static val_t prim_syntax_violation(int ac, val_t *av, void *ud) {
    (void)ac; (void)ud;
    char wbuf[256], mbuf[512];
    const char *who = sc_text(av[0], wbuf, sizeof wbuf);
    const char *msg = sc_text(av[1], mbuf, sizeof mbuf);
    if (!msg) msg = "invalid syntax";
    if (who) scm_raise(V_FALSE, "%s: %s", who, msg);
    scm_raise(V_FALSE, "%s", msg);
}

void syntax_case_register(val_t env) {
    defprim(env, "syntax->datum",        prim_syntax_to_datum,       1, 1);
    defprim(env, "datum->syntax",        prim_datum_to_syntax,       2, 2);
    defprim(env, "identifier?",          prim_identifier_p,          1, 1);
    defprim(env, "bound-identifier=?",   prim_bound_identifier_eq,   2, 2);
    defprim(env, "free-identifier=?",    prim_free_identifier_eq,    2, 2);
    defprim(env, "generate-temporaries", prim_generate_temporaries,  1, 1);
    defprim(env, "syntax-violation",     prim_syntax_violation,      3, 4);
}
