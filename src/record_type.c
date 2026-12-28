#include "record_type.h"
#include "object.h"
#include "symbol.h"
#include "gc.h"
#include "eval.h"
#include "set.h"
#include <string.h>
#include <stdio.h>
#include <stdatomic.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>

/* Cons without going through the Scheme-level allocator wrappers — same
 * shape as runtime_internal.h's make_pair, duplicated here rather than
 * shared across a third translation unit since it's a one-line helper. */
static val_t rp_cons(val_t car, val_t cdr) {
    Pair *p = CURRY_NEW_PAIR();
    p->car = car; p->cdr = cdr;
    return vptr(p);
}

/* A call to an internal %-procedure in generated record code (#560). */
static val_t rp_gen(val_t head, val_t rest) {
    return scm_cons_src(head, rest, PAIR_GENERATED);
}

/* (quote x) in generated record code: a local named quote does not take it
 * over (#557). `rest` is (x). */
static val_t rp_quote(val_t rest) {
    return scm_cons_src(S_QUOTE, rest, PAIR_GENERATED);
}

static int rp_list_length(val_t lst) {
    int n = 0;
    while (vis_pair(lst)) { n++; lst = vcdr(lst); }
    return n;
}

/* (%record-ctor-apply <rtd-ref-expr> args): the constructor of a record type
 * with a parent. The parent's fields are only known when the program runs,
 * so the constructor takes a rest list and the primitive checks the count. */
static val_t rp_ctor_apply_body(val_t rtd_ref_expr, val_t args_sym) {
    return rp_cons(
        rp_gen(sym_intern_cstr("%record-ctor-apply"),
            rp_cons(rtd_ref_expr, rp_cons(args_sym, V_NIL))),
        V_NIL);
}

/* (%record-ctor <rtd-ref-expr> field0 field1 ...) */
static val_t rp_ctor_body(val_t rtd_ref_expr, val_t ctor_fields) {
    return rp_cons(
        rp_gen(sym_intern_cstr("%record-ctor"),
            rp_cons(rtd_ref_expr, ctor_fields)),
        V_NIL);
}

/* (%record-pred? <rtd-ref-expr> x) */
static val_t rp_pred_body(val_t rtd_ref_expr, val_t x_sym) {
    return rp_cons(
        rp_gen(sym_intern_cstr("%record-pred?"),
            rp_cons(rtd_ref_expr, rp_cons(x_sym, V_NIL))),
        V_NIL);
}

/* (%record-ref x 'field-index <rtd-ref-expr>): the rtd argument makes the
 * primitive check that x is a record of this type (#544). */
static val_t rp_getter_body(val_t x_sym, val_t fi_val, val_t rtd_ref_expr) {
    return rp_cons(
        rp_gen(sym_intern_cstr("%record-ref"),
            rp_cons(x_sym,
                rp_cons(rp_quote(rp_cons(fi_val, V_NIL)),
                        rp_cons(rtd_ref_expr, V_NIL)))),
        V_NIL);
}

/* (%record-set! x 'field-index v <rtd-ref-expr>) */
static val_t rp_setter_body(val_t x_sym, val_t fi_val, val_t v_sym, val_t rtd_ref_expr) {
    return rp_cons(
        rp_gen(sym_intern_cstr("%record-set!"),
            rp_cons(x_sym,
                rp_cons(rp_quote(rp_cons(fi_val, V_NIL)),
                        rp_cons(v_sym, rp_cons(rtd_ref_expr, V_NIL))))),
        V_NIL);
}

void record_type_build_spec(val_t rest, val_t rtd_ref, RecordTypeSpec *spec) {
    /* A malformed `(define-record-type)` (rest==V_NIL) used to SIGSEGV
     * here on `vcar(rest)` -- confirmed present on main too, unrelated to
     * any of tonight's other work; part of a wider, project-wide sweep of
     * this exact bug class across every special form's own compile-time
     * operand-list handling (see compiler.c's require_min_args). */
    if (!vis_pair(rest))
        scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS,
                        "define-record-type: ill-formed special form");
    val_t name_sym = vcar(rest);
    /* Issue #135 (second round, found by independent review): a
     * non-symbol record name -- `(define-record-type 42 (fields a))`,
     * `(define-record-type (x) (fields a))` -- previously reached
     * sym_cstr(name_sym) below (both branches share this variable) and
     * either crashed outright or read a non-Symbol object's memory at
     * the wrong struct-field offset, feeding whatever bytes were there
     * into snprintf -- a real out-of-bounds heap read, not just a
     * missing-check crash, since it's reachable from untrusted source
     * (or a programmatically-built form via `eval`) and its result
     * (a corrupted generated binding name) is then observable by user
     * code. Checked once here, covering both the R6RS and R7RS
     * branches below since both use name_sym the same way. */
    if (!vis_symbol(name_sym))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "define-record-type: name must be a symbol");
    bool is_r6rs = vis_pair(vcdr(rest)) &&
                   vis_pair(vcadr(rest)) &&
                   (vcar(vcadr(rest)) == S_FIELDS  ||
                    vcar(vcadr(rest)) == sym_intern_cstr("parent") ||
                    vcar(vcadr(rest)) == sym_intern_cstr("protocol") ||
                    vcar(vcadr(rest)) == sym_intern_cstr("sealed") ||
                    vcar(vcadr(rest)) == sym_intern_cstr("opaque") ||
                    vcar(vcadr(rest)) == sym_intern_cstr("nongenerative"));

    val_t x_sym = sym_intern_cstr("x");
    val_t v_sym = sym_intern_cstr("v");

    if (is_r6rs) {
        /* R6RS define-record-type: auto-generate make-<name>, <name>?,
         * <name>-<field>, and <name>-<field>-set! from the (fields ...)
         * clause. */
        const char *ns = sym_cstr(name_sym);
        char buf[256];

        val_t field_list = V_NIL;
        val_t parent_name = V_FALSE;
        val_t c = vcdr(rest);
        while (vis_pair(c)) {
            val_t cl = vcar(c);
            if (vis_pair(cl) && vcar(cl) == S_FIELDS) field_list = vcdr(cl);
            else if (vis_pair(cl) && vcar(cl) == sym_intern_cstr("parent")) {
                /* #542: (parent <record-name>) */
                if (!vis_pair(vcdr(cl)) || !vis_symbol(vcadr(cl)))
                    scm_raise_code(EC_WRONG_TYPE_ARGUMENT,
                                    "define-record-type: ill-formed parent clause");
                parent_name = vcadr(cl);
            }
            c = vcdr(c);
        }
        spec->parent = parent_name;

        /* Issue #135 (second round): a field-spec that's a pair but
         * too short -- `(fields (mutable))`, missing the field name --
         * previously reached vcadr(fspec) below (three separate loops
         * all re-derive fspec from this same field_list) on a nil cdr.
         * A field-spec that's a pair whose cadr isn't itself a symbol
         * -- `(fields (mutable 42))` -- previously reached sym_cstr on
         * a non-Symbol value, the same out-of-bounds-read class as
         * name_sym above. Each fspec is either a bare symbol (an
         * immutable field named directly) or `(mutable|immutable
         * name)` per R6RS; validated once here rather than in each of
         * the three loops that would otherwise re-derive the same
         * unchecked fname. */
        for (val_t fchk = field_list; vis_pair(fchk); fchk = vcdr(fchk)) {
            val_t fspec = vcar(fchk);
            if (vis_pair(fspec)) {
                if (!vis_pair(vcdr(fspec)) || !vis_symbol(vcadr(fspec)))
                    scm_raise_code(EC_WRONG_TYPE_ARGUMENT,
                                    "define-record-type: ill-formed field spec");
            } else if (!vis_symbol(fspec)) {
                scm_raise_code(EC_WRONG_TYPE_ARGUMENT,
                                "define-record-type: ill-formed field spec");
            }
        }

        uint32_t nfields = (uint32_t)rp_list_length(field_list);
        RecordType *rtd = (RecordType *)gc_alloc(
            sizeof(RecordType) + nfields * sizeof(val_t));
        rtd->hdr.type = T_RECORD_TYPE; rtd->hdr.flags = 0;
        rtd->name = name_sym; rtd->nfields = nfields;
        rtd->constructor = V_FALSE; rtd->predicate = V_FALSE;
        rtd->parent = V_FALSE; rtd->nparent = 0;
        GC_WB_PTR(rtd, accessors, (val_t *)gc_alloc(nfields * sizeof(val_t)));
        GC_WB_PTR(rtd, mutators, (val_t *)gc_alloc(nfields * sizeof(val_t)));
        for (uint32_t k = 0; k < nfields; k++) { gc_wb_slot(&rtd->accessors[k], V_FALSE); gc_wb_slot(&rtd->mutators[k], V_FALSE); }

        val_t fs = field_list; uint32_t fi = 0;
        while (vis_pair(fs)) {
            val_t fspec = vcar(fs);
            val_t fname = vis_pair(fspec) ? vcadr(fspec) : fspec;
            gc_wb_slot(&rtd->field_names[fi++], fname);
            fs = vcdr(fs);
        }
        val_t rtd_val = vptr(rtd);
        spec->rtd_val = rtd_val;
        val_t rtd_ref_expr = vis_false(rtd_ref)
            ? rp_quote(rp_cons(rtd_val, V_NIL)) : rtd_ref;

        /* Build ordered field-name param list for constructor */
        val_t ctor_fields = V_NIL;
        fs = field_list;
        while (vis_pair(fs)) {
            val_t fspec = vcar(fs);
            val_t fname = vis_pair(fspec) ? vcadr(fspec) : fspec;
            ctor_fields = rp_cons(fname, ctor_fields);
            fs = vcdr(fs);
        }
        { val_t rev = V_NIL, p = ctor_fields;
          while (vis_pair(p)) { rev = rp_cons(vcar(p), rev); p = vcdr(p); }
          ctor_fields = rev; }

        spec->bindings = (RecordBinding *)gc_alloc_scratch(
            (size_t)(3 + 2 * (int)nfields) * sizeof(RecordBinding));
        int n = 0;

        /* The type's name, bound to its descriptor, so that a later
         * (parent <name>) can name it (#542). */
        spec->bindings[n].name   = name_sym;
        spec->bindings[n].params = V_NIL;
        spec->bindings[n].body   = V_NIL;
        spec->bindings[n].role   = RTD_ROLE_TYPENAME;
        n++;

        /* Constructor: make-<name>.  With a parent it takes the parent's
         * fields, then its own; the count is checked when it is called. */
        snprintf(buf, sizeof(buf), "make-%s", ns);
        spec->bindings[n].name   = sym_intern_cstr(buf);
        if (!vis_false(parent_name)) {
            val_t args_sym = sym_intern_cstr("%args");
            spec->bindings[n].params = args_sym;
            spec->bindings[n].body   = rp_ctor_apply_body(rtd_ref_expr, args_sym);
        } else {
            spec->bindings[n].params = ctor_fields;
            spec->bindings[n].body   = rp_ctor_body(rtd_ref_expr, ctor_fields);
        }
        spec->bindings[n].role   = RTD_ROLE_CONSTRUCTOR;
        n++;

        /* Predicate: <name>? */
        snprintf(buf, sizeof(buf), "%s?", ns);
        spec->bindings[n].name   = sym_intern_cstr(buf);
        spec->bindings[n].params = rp_cons(x_sym, V_NIL);
        spec->bindings[n].body   = rp_pred_body(rtd_ref_expr, x_sym);
        spec->bindings[n].role   = RTD_ROLE_PREDICATE;
        n++;

        /* Accessors and mutators */
        fs = field_list; fi = 0;
        while (vis_pair(fs)) {
            val_t fspec      = vcar(fs);
            val_t fname      = vis_pair(fspec) ? vcadr(fspec) : fspec;
            bool  is_mutable = !vis_pair(fspec) || (vcar(fspec) == S_MUTABLE);
            val_t fi_val     = vfix((intptr_t)fi);

            snprintf(buf, sizeof(buf), "%s-%s", ns, sym_cstr(fname));
            spec->bindings[n].name        = sym_intern_cstr(buf);
            spec->bindings[n].params      = rp_cons(x_sym, V_NIL);
            spec->bindings[n].body        = rp_getter_body(x_sym, fi_val, rtd_ref_expr);
            spec->bindings[n].role        = RTD_ROLE_ACCESSOR;
            spec->bindings[n].field_index = (int)fi;
            n++;

            if (is_mutable) {
                snprintf(buf, sizeof(buf), "%s-%s-set!", ns, sym_cstr(fname));
                spec->bindings[n].name        = sym_intern_cstr(buf);
                spec->bindings[n].params      = rp_cons(x_sym, rp_cons(v_sym, V_NIL));
                spec->bindings[n].body        = rp_setter_body(x_sym, fi_val, v_sym, rtd_ref_expr);
                spec->bindings[n].role        = RTD_ROLE_MUTATOR;
                spec->bindings[n].field_index = (int)fi;
                n++;
            }
            fi++; fs = vcdr(fs);
        }
        spec->count = n;
        return;
    }

    /* R7RS: (define-record-type name (ctor-name field...) pred
     *        (field acc [mut])...) */
    /* Issue #135: unlike every other special form in curry (#124-#132),
     * this shape is destructured identically by BOTH the compiler and
     * the tree-walker via this one shared function, so a single fix
     * here closes both paths at once. `(define-record-type x)` (no
     * ctor-form/pred at all) and `(define-record-type (x))` (name_sym
     * itself a list, so vcdr(rest) is nil) previously fell straight
     * into vcadr(rest)/vcaddr(rest) below and SIGSEGVed. */
    if (!vis_pair(vcdr(rest)) || !vis_pair(vcdr(vcdr(rest))))
        scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS,
                        "define-record-type: ill-formed special form");
    val_t ctor_form    = vcadr(rest);
    val_t pred_sym     = vcaddr(rest);
    val_t field_specs  = vcdr(vcddr(rest));

    /* `(define-record-type point ctor-name point? ...)` -- ctor_form
     * itself not a `(ctor-name field...)` list -- previously reached
     * vcar(ctor_form)/vcdr(ctor_form) below on a non-pair. */
    if (!vis_pair(ctor_form))
        scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS,
                        "define-record-type: ill-formed special form");

    /* `(define-record-type point (mk-point x) point? y)` -- a bare
     * field-spec, not `(field-name getter [setter])` -- previously
     * reached vcar(vcar(fs)) (the nfields-counting loop below) and
     * vcadr(fspec) (the binding-building loop further down) on a
     * non-pair. Both loops re-derive fspec from the same field_specs
     * list, so validating once up front covers both. */
    for (val_t fchk = field_specs; vis_pair(fchk); fchk = vcdr(fchk))
        if (!vis_pair(vcar(fchk)) || !vis_pair(vcdr(vcar(fchk))))
            scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS,
                            "define-record-type: ill-formed field spec");

    uint32_t nfields = (uint32_t)rp_list_length(field_specs);
    RecordType *rtd = (RecordType *)gc_alloc(sizeof(RecordType) + nfields * sizeof(val_t));
    rtd->hdr.type = T_RECORD_TYPE; rtd->hdr.flags = 0;
    rtd->name = name_sym; rtd->nfields = nfields;
    rtd->constructor = V_FALSE; rtd->predicate = V_FALSE;
    rtd->parent = V_FALSE; rtd->nparent = 0;
    GC_WB_PTR(rtd, accessors, (val_t *)gc_alloc(nfields * sizeof(val_t)));
    GC_WB_PTR(rtd, mutators, (val_t *)gc_alloc(nfields * sizeof(val_t)));
    for (uint32_t k = 0; k < nfields; k++) { gc_wb_slot(&rtd->accessors[k], V_FALSE); gc_wb_slot(&rtd->mutators[k], V_FALSE); }
    val_t fs = field_specs; uint32_t fi = 0;
    while (vis_pair(fs)) { gc_wb_slot(&rtd->field_names[fi++], vcar(vcar(fs))); fs = vcdr(fs); }

    val_t rtd_val = vptr(rtd);
    spec->rtd_val = rtd_val;
    val_t rtd_ref_expr = vis_false(rtd_ref)
        ? rp_quote(rp_cons(rtd_val, V_NIL)) : rtd_ref;

    val_t ctor_name   = vcar(ctor_form);
    val_t ctor_fields = vcdr(ctor_form);

    spec->parent = V_FALSE;
    spec->bindings = (RecordBinding *)gc_alloc_scratch(
        (size_t)(2 + 2 * (int)nfields) * sizeof(RecordBinding));
    int n = 0;

    /* Constructor. R7RS 5.5: each of its field names says which field the
     * argument initialises, whatever the order; a field it does not name
     * starts as #f. So %record-ctor gets one value per field, in field
     * order (#1004: it used to get the arguments by position). */
    /* Each name fills a new field or raises, so the walk stops by the
     * (nfields+1)th name. A field's index: a scan, or a table for many. */
    val_t index = nfields > 16 ? hash_make(SET_CMP_EQ) : V_NIL;
    if (index != V_NIL)
        for (uint32_t k = 0; k < nfields; k++)   /* a name twice: the first, as the scan finds */
            if (hash_ref(index, rtd->field_names[k], V_FALSE) == V_FALSE)
                hash_set(index, rtd->field_names[k], vfix((intptr_t)k));
    val_t *init = (val_t *)gc_alloc_scratch((nfields ? nfields : 1) * sizeof(val_t));
    for (uint32_t k = 0; k < nfields; k++) init[k] = V_FALSE;
    val_t p = ctor_fields;
    for (; vis_pair(p); p = vcdr(p)) {
        val_t f = vcar(p);
        if (!vis_symbol(f))
            scm_raise_code(EC_WRONG_TYPE_ARGUMENT,
                            "define-record-type: a constructor field must be a symbol");
        uint32_t k = 0;
        if (index != V_NIL) {
            val_t at = hash_ref(index, f, V_FALSE);
            k = vis_fixnum(at) ? (uint32_t)vunfix(at) : nfields;
        } else {
            while (k < nfields && rtd->field_names[k] != f) k++;
        }
        if (k == nfields)
            scm_raise_code(EC_WRONG_TYPE_ARGUMENT,
                           "define-record-type: the constructor names %s, which is not a field", sym_cstr(f));
        if (init[k] != V_FALSE)
            scm_raise_code(EC_WRONG_TYPE_ARGUMENT,
                           "define-record-type: the constructor names %s twice", sym_cstr(f));
        init[k] = f;
    }
    if (!vis_nil(p))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "define-record-type: ill-formed constructor");
    val_t ctor_args = V_NIL;
    for (uint32_t k = nfields; k > 0; k--) ctor_args = rp_cons(init[k - 1], ctor_args);
    spec->bindings[n].name   = ctor_name;
    spec->bindings[n].params = ctor_fields;
    spec->bindings[n].body   = rp_ctor_body(rtd_ref_expr, ctor_args);
    spec->bindings[n].role   = RTD_ROLE_CONSTRUCTOR;
    n++;

    /* Predicate */
    spec->bindings[n].name   = pred_sym;
    spec->bindings[n].params = rp_cons(x_sym, V_NIL);
    spec->bindings[n].body   = rp_pred_body(rtd_ref_expr, x_sym);
    spec->bindings[n].role   = RTD_ROLE_PREDICATE;
    n++;

    /* Field accessors and mutators */
    fs = field_specs; fi = 0;
    while (vis_pair(fs)) {
        val_t fspec       = vcar(fs);
        /* fspec = (field-name getter [setter]) */
        val_t getter_name = vcadr(fspec);
        val_t fi_val      = vfix((intptr_t)fi);

        spec->bindings[n].name        = getter_name;
        spec->bindings[n].params      = rp_cons(x_sym, V_NIL);
        spec->bindings[n].body        = rp_getter_body(x_sym, fi_val, rtd_ref_expr);
        spec->bindings[n].role        = RTD_ROLE_ACCESSOR;
        spec->bindings[n].field_index = (int)fi;
        n++;

        if (vis_pair(vcddr(fspec))) {
            val_t setter_name = vcaddr(fspec);
            spec->bindings[n].name        = setter_name;
            spec->bindings[n].params      = rp_cons(x_sym, rp_cons(v_sym, V_NIL));
            spec->bindings[n].body        = rp_setter_body(x_sym, fi_val, v_sym, rtd_ref_expr);
            spec->bindings[n].role        = RTD_ROLE_MUTATOR;
            spec->bindings[n].field_index = (int)fi;
            n++;
        }
        fi++; fs = vcdr(fs);
    }
    spec->count = n;
}

/* The hidden variable that holds a record type. Its name is baked into
 * compiled code, which a .scc cache carries into later processes, so a
 * counter that starts at 0 in every process repeated a cached name and a
 * later define-record-type took over the earlier type's variable (#544
 * review). A random per-process tag makes names from different processes
 * differ; the counter is atomic for compiles on several threads. */
val_t record_type_fresh_ref(void) {
    static _Atomic uint64_t rtd_counter = 0;
    static _Atomic uint64_t rtd_tag = 0;
    uint64_t tag = atomic_load(&rtd_tag);
    if (!tag) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        uint64_t t = ((uint64_t)ts.tv_sec * 1000000007u) ^ (uint64_t)ts.tv_nsec
                   ^ ((uint64_t)getpid() << 32) ^ (uint64_t)(uintptr_t)&ts;
        t ^= t >> 33; t *= 0xff51afd7ed558ccdull; t ^= t >> 33;   /* mix the bits */
        if (!t) t = 1;
        uint64_t expected = 0;
        atomic_compare_exchange_strong(&rtd_tag, &expected, t);
        tag = atomic_load(&rtd_tag);
    }
    char buf[64];
    snprintf(buf, sizeof(buf), "%%%%rtd.%016llx.%llu", (unsigned long long)tag,
             (unsigned long long)atomic_fetch_add(&rtd_counter, 1));
    return sym_intern_cstr(buf);
}
