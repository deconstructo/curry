/*
 * Tree-walking special-form dispatch for Curry Scheme (R7RS).
 *
 * This is the doomed half of the old eval.c
 * (docs/thoughts/eval-elimination-migration-plan-2026-07-23.md, phase 1):
 * the surviving exception/dynamic-wind/JIT-depth/apply machinery now lives
 * in runtime.c.  What remains here is eval() itself, plus helpers that are
 * exclusively internal to its dispatch (the parameterize WindFrame plumbing,
 * eval_call_cc).  Shared helpers (make_pair, list_length, is_definition,
 * wind_unwind_to) live in runtime.c and are declared in runtime_internal.h.
 *
 * Continuations: escape-only in phase 1 (call/cc captures the C stack via
 * setjmp; only upward escapes work).  Full first-class continuations via
 * stack copying are deferred to phase 2.
 *
 * Error handling: scm_raise() throws a C exception via longjmp (runtime.c).
 * Each eval() call site can install a handler with scm_with_exception_handler().
 */

#include "eval.h"
#include "runtime_internal.h"
#include "sx_rules.h"
#include "sx_pattern.h"
#include "sx_algebra.h"
#include "record_type.h"
#include "vm.h"
#include "object.h"
#include "symbol.h"
#include "numeric.h"
#include "env.h"
#include "gc.h"
#include "akkadian.h"
#include "lang_registry.h"
#include "symbolic.h"
#include "quantum.h"
#include "surreal.h"
#include "profiling.h"
#include "syntax_rules.h"
#include "syntax_case.h"
#include "curry_features.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- with-assumptions cleanup (#428) ---- */
typedef struct { val_t *vars; uint32_t *flags; int n; } AssumptionRestore;
static void restore_assumptions(void *arg) {
    AssumptionRestore *ar = arg;
    for (int i = 0; i < ar->n; i++)
        as_symvar(ar->vars[i])->hdr.flags = ar->flags[i];
    for (int i = 0; i < ar->n; i++)
        sx_invalidate_simplify_cache_var(as_symvar(ar->vars[i])->name);
}

/* ---- parameterize WindFrame helpers ---- */

typedef struct {
    int    n;
    val_t *params;
    val_t *newvals;
    val_t *oldvals;
} ParamBindings;

static val_t param_before_fn(int ac, val_t *av, void *ud) {
    (void)ac; (void)av;
    ParamBindings *pb = ud;
    for (int i = 0; i < pb->n; i++) {
        Parameter *p = as_param(pb->params[i]);
        gc_wb_slot(&p->init, pb->newvals[i]);
    }
    return V_VOID;
}

static val_t param_after_fn(int ac, val_t *av, void *ud) {
    (void)ac; (void)av;
    ParamBindings *pb = ud;
    for (int i = 0; i < pb->n; i++) {
        Parameter *p = as_param(pb->params[i]);
        gc_wb_slot(&p->init, pb->oldvals[i]);
    }
    return V_VOID;
}

static val_t make_prim_thunk(PrimFn fn, void *ud) {
    Primitive *p = CURRY_NEW_PINNED(Primitive);
    p->hdr.type = T_PRIMITIVE; p->hdr.flags = 0;
    p->name = "thunk"; p->min_args = 0; p->max_args = 0;
    p->fn = fn; p->ud = ud;
    return vptr(p);
}

/* ---- call/cc helper ---- */

/* Boxes argc >= 2 values into a T_VALUES object -- see eval.h's own
 * comment on the shared declaration. Mirrors prim_values' allocation
 * exactly (src/builtins.c), just with argc pre-validated by callers. */
val_t make_values_from_arr(int argc, val_t *arr) {
    Values *mv = (Values *)gc_alloc_obj(sizeof(Values) + (size_t)argc * sizeof(val_t));
    mv->hdr.type = T_VALUES; mv->hdr.flags = 0; mv->count = (uint32_t)argc;
    for (int i = 0; i < argc; i++) mv->vals[i] = arr[i];
    return vptr(mv);
}

val_t make_values_from_list(val_t lst) {
    int n = 0;
    for (val_t p = lst; vis_pair(p); p = vcdr(p)) n++;
    Values *mv = (Values *)gc_alloc_obj(sizeof(Values) + (size_t)n * sizeof(val_t));
    mv->hdr.type = T_VALUES; mv->hdr.flags = 0; mv->count = (uint32_t)n;
    int i = 0;
    for (val_t p = lst; vis_pair(p); p = vcdr(p)) mv->vals[i++] = vcar(p);
    return vptr(mv);
}

static void restore_sr_env(void *arg) { sr_set_current_env(*(val_t *)arg); }

/* noinline ensures the setjmp jmp_buf lives in this function's own stable
 * stack frame.  eval() uses a goto-based TCO loop, so the optimizer may
 * allocate locals in caller-saved registers that longjmp doesn't restore;
 * isolating the setjmp in a dedicated noinline function avoids that.
 * All variables used in the longjmp path (cont, saved_*) are in callee-saved
 * registers for this smaller function and are valid after longjmp. */
__attribute__((noinline))
static val_t eval_call_cc(val_t proc) {
    Continuation *cont = CURRY_NEW_PINNED(Continuation);
    cont->hdr.type = T_CONTINUATION; cont->hdr.flags = 0;
    cont->jmpbuf   = gc_alloc_raw_pinned(sizeof(jmp_buf));
    cont->result   = V_VOID;
    cont->wind_top = current_wind;
    /* VM state — only meaningful when the VM is active (vm may be NULL in
     * pure tree-walker mode, e.g. test_core.c which skips vm_init). */
    int saved_fc   = vm ? vm->frame_count : 0;
    val_t *saved_sp = vm ? vm->sp : NULL;
    /* Mirrors SCM_PROTECT's own save/restore (eval.h): a longjmp back into
     * this frame bypasses every normal-return cleanup between here and the
     * jump's origin, so the VM state above and g_jit_call_depth must be
     * restored by hand. Without the latter, a jump across a JIT call
     * boundary leaves g_jit_call_depth incremented, permanently
     * downgrading this closure to the bytecode interpreter. */
    int   saved_jit_depth = jit_depth_save();
    ExnHandler *saved_handler = current_handler;     /* see prim_call_cc */
    int   saved_hcount = vm ? vm->handler_count : 0;
    cc_push(cont, (uintptr_t)__builtin_frame_address(0));
    if (setjmp(*(jmp_buf *)cont->jmpbuf) != 0) {
        cc_pop(cont);
        jit_depth_restore(saved_jit_depth);
        current_handler = saved_handler;
        if (vm) vm->handler_count = saved_hcount;
        if (vm) {
            vm_close_upvalues(saved_sp);   /* see vm_close_upvalues in vm.c */
            vm->frame_count   = saved_fc;
            vm->sp            = saved_sp;
        }
        /* Force a real memory load: clang (ARM64 -O2) constant-folds cont->result
         * to V_VOID because it was V_VOID at setjmp time and doesn't see the write
         * done by invoke_continuation before longjmp.  The volatile cast prevents
         * that folding and guarantees an ldr instruction. */
        return *(volatile val_t *)&cont->result;
    }
    val_t r = apply(proc, make_pair(vptr(cont), V_NIL));
    cc_pop(cont);
    return r;
}


/* Which clause of a guard applies to a raised object, and what is left to run
 * of it. The tests are tried in order, where the guard sees the raise: in
 * place for raise-continuable (guard_in_place below), at the guard for a
 * plain raise. The clause body is not run here: it runs after control has
 * left the dynamic-wind frames between the raise and the guard, so their
 * after thunks come first, as R7RS 6.11 has it (#431). */
enum { GS_NONE, GS_VALUE, GS_BODY, GS_ARROW };
typedef struct {
    int   kind;
    val_t env;       /* the guard's environment, the variable bound to the object */
    val_t body;      /* GS_BODY: the clause's expressions; GS_ARROW: (receiver) */
    val_t value;     /* GS_VALUE: the result; GS_ARROW: the test's value */
} GuardSel;

static void guard_select(val_t exn, val_t var, val_t clauses, val_t env, GuardSel *sel) {
    sel->kind = GS_NONE;
    val_t guard_env = env_extend(env);
    env_define(guard_env, var, exn);
    sel->env = guard_env;
    val_t cs = clauses;
    while (vis_pair(cs)) {
        val_t clause = vcar(cs);
        /* A guard clause shares cond's own shape, including a valid
         * bare-test `(test)` form with no body -- unlike every other
         * binding this file validates, require_binding_shape's "cdr
         * must also be a pair" is too strict here, so this only
         * checks that the clause itself is a pair (issue #124: an
         * empty clause, (), previously SIGSEGV'd on the vcar(clause)
         * just below). */
        if (!vis_pair(clause))
            scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "guard: ill-formed special form");
        val_t test   = vcar(clause);
        val_t cbody  = vcdr(clause);
        cs = vcdr(cs);
        if (test == S_ELSE) {
            /* `(guard (e (else)) ...)` / `(guard (e (else . 2)) ...)`
             * -- a missing or improper else-body -- found by a later
             * review round; unlike cond's else (which shares this
             * exact validate-then-nil-means-void shape, from #127),
             * this branch had never been guarded at all. */
            if (!vis_nil(cbody) && !vis_pair(cbody))
                scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "guard: ill-formed special form");
            if (vis_nil(cbody)) { sel->kind = GS_VALUE; sel->value = V_VOID; return; }
            sel->kind = GS_BODY; sel->body = cbody;
            return;
        }
        val_t tv = eval(test, guard_env);
        if (vis_true(tv)) {
            /* `!vis_pair(cbody)` (not just vis_nil) so an improper
             * body like `(guard (e (#t . 2)) ...)` -- found by the
             * same review round -- also falls back to returning the
             * test's own value rather than crashing on vcdr(cbody)
             * below; matches the compiled path's own confirmed
             * (if slightly odd) leniency for this exact shape. */
            if (!vis_pair(cbody)) { sel->kind = GS_VALUE; sel->value = tv; return; }
            /* (test => receiver): the value is (receiver v), v the test's
             * value. => was evaluated as a variable (#422). */
            if (vcar(cbody) == S_ARROW) {
                if (!vis_pair(vcdr(cbody)) || !vis_nil(vcdr(vcdr(cbody))))
                    scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "guard: a => clause takes one receiver");
                sel->kind = GS_ARROW; sel->body = vcdr(cbody); sel->value = tv;
                return;
            }
            sel->kind = GS_BODY; sel->body = cbody;
            return;
        }
    }
}

/* Runs what guard_select chose. noinline: eval_guard reads the selection back
 * after a longjmp, and this call makes it load the fields from memory. */
static __attribute__((noinline)) val_t guard_finish(const GuardSel *sel) {
    switch (sel->kind) {
    case GS_VALUE: return sel->value;
    case GS_ARROW: {
        val_t recv = eval(vcar(sel->body), sel->env);
        return apply(recv, make_pair(sel->value, V_NIL));
    }
    case GS_BODY: {
        val_t cbody = sel->body;
        while (vis_pair(vcdr(cbody))) { eval(vcar(cbody), sel->env); cbody = vcdr(cbody); }
        return eval(vcar(cbody), sel->env);
    }
    default: return V_VOID;
    }
}

/* A guard's handler as raise-continuable sees it (#406). scm_raise_continuable
 * calls a frame's handler_proc in place, with the raise point still there.
 * Its clause tests are tried there. A clause that applies ends the guard: the
 * dynamic-wind frames entered since the guard are left (their after thunks
 * run), then control jumps to the guard's own frame, which runs the clause's
 * body (#431). With no clause the object is raised again continuably
 * to the handlers outside (R7RS 4.2.7), and what they return is returned
 * to the original raise-continuable. */
typedef struct {
    val_t var, clauses, env;
    void *jmpbuf;       /* heap-allocated jmp_buf, set in the guard's frame (as call/cc does) */
    void *wind_top;     /* current_wind when the guard was entered */
    uintptr_t frame_mark; /* the guard's stack position, for cc_unwind_to */
    GuardSel sel;       /* the clause that applied */
} GuardInPlace;

static val_t guard_in_place(int argc, val_t *argv, void *ud) {
    (void)argc;
    GuardInPlace *g = (GuardInPlace *)ud;
    GuardSel sel;
    guard_select(argv[0], g->var, g->clauses, g->env, &sel);
    if (sel.kind == GS_NONE) return scm_raise_continuable(argv[0]);
    g->sel = sel;
    /* The dynamic-wind frames between the raise point and the guard are
     * left now. Their own handler frames are still installed here (raise-
     * continuable keeps them while a handler runs in place); with them, an
     * after thunk that raised was caught by its own frame, run a second
     * time, and its exception then missed this guard's outer handlers. */
    while (current_handler && current_handler->handler_proc == V_TRUE)
        current_handler = current_handler->prev;
    wind_unwind_to((WindFrame *)g->wind_top);
    cc_unwind_to(g->frame_mark);
    longjmp(*(jmp_buf *)g->jmpbuf, 1);
}

/* ---- Evaluator ---- */

/* A `(var init)`-shaped let / let* / letrec / do binding, or one of do's own
 * `(var init step)` specs, was destructured via unchecked vcar/vcdr
 * chains throughout this file with no check that the binding itself is
 * even a pair -- (eval '(let ((a)) 1) ...) SIGSEGV'd the whole process
 * instead of raising a catchable error (issue #124, found via
 * independent review of the analogous compiler-side bug; the compiler
 * already has an equivalent helper, require_min_args, but that lives in
 * compiler_internal.h, scoped to the bytecode compiler's own files --
 * this is the tree-walker's separate copy of the same tiny check,
 * matching its exact behavior and error message). */
/* Issue #132: independent security review of the #127/#128 fix found
 * the identical unchecked-`rest`-destructure crash across a much wider
 * set of special forms than any single prior issue tracked (if/lambda/
 * define/set!/define-values/quasiquote/call-with-values/call/cc/guard
 * all SIGSEGVed on a too-short argument list). This is the tree-
 * walker's own copy of compiler.c's require_min_args (same exact
 * shape-checking loop, same error), used at every one of those sites
 * below rather than hand-rolling an equivalent `!vis_pair(...)` check
 * per site as the earlier one-off fixes did. */
static void require_min_args(val_t args, int min, const char *form_name) {
    val_t p = args;
    for (int i = 0; i < min; i++) {
        if (!vis_pair(p))
            scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "%s: ill-formed special form", form_name);
        p = vcdr(p);
    }
}

static void require_binding_shape(val_t binding, const char *form_name) {
    require_min_args(binding, 2, form_name);
}

/* A second round of independent review of the #132 fix found more
 * crashes in the exact same class, one level down: several of the
 * "if (vis_nil(body)) return V_VOID; while (vis_pair(vcdr(body))) ..."
 * body-loops the earlier fixes added only guarded the NIL case (no
 * body forms at all) -- an IMPROPER (non-nil, non-pair) body, e.g.
 * `(let* () . 5)` or `((lambda () . 5))`, still reaches vcdr(body) on
 * a non-pair and crashes. This checks both invalid shapes in one call;
 * callers still need their own `if (vis_nil(body)) return V_VOID;`
 * (or equivalent) for the legitimate empty-body case -- this only
 * rejects what's actually malformed. */
static void require_body_shape(val_t body, const char *form_name) {
    if (!vis_nil(body) && !vis_pair(body))
        scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "%s: ill-formed special form", form_name);
}

/* The tree-walker's guard. Kept out of eval() on purpose: it holds two
 * setjmp calls, and a function with several setjmp calls and as many locals
 * as eval() is compiled badly by gcc 15 at -O2 (a closure built before the
 * guard case was read back as zeros, on Ubuntu 26.04 only: #424). In a
 * function of its own the setjmp state stays small. Every path returns or
 * raises, so nothing here needs eval()'s `goto tail`. */
static __attribute__((noinline)) val_t eval_guard(val_t rest, val_t env) {
    /* (guard (var clause...) body...) */
    /* Issue #132: `(guard)` -- no var/clauses list at all -- and
     * `(guard ())` -- an empty one, missing var -- previously fell
     * straight into vcar(rest)/vcar(var_clauses) below and
     * SIGSEGVed. Matches compile_guard's own two require_min_args
     * calls (one for each level). A missing BODY, by contrast, is
     * intentionally left lenient below (matches the compiled
     * path's own leniency: `(guard (e))` compiles to a no-op
     * returning void, not an error). */
    require_min_args(rest, 1, "guard");
    val_t var_clauses = vcar(rest);
    require_min_args(var_clauses, 1, "guard");
    val_t var         = vcar(var_clauses);
    val_t clauses     = vcdr(var_clauses);
    val_t body        = vcdr(rest);
    /* `(guard (e) . 5)` -- an improper body -- found by a later
     * review round; the nil case remains intentionally lenient
     * (see comment above), only the genuinely malformed shape
     * raises. */
    require_body_shape(body, "guard");

    val_t result = V_VOID;
    ExnHandler h;
    h.prev = current_handler;
    h.saved_jit_depth = jit_depth_save();
    vm_exn_state_save(&h.saved_vm_frame_count, &h.saved_vm_sp, &h.saved_vm_open_upvalues);
    h.saved_vm_handler_count = vm_handler_count_get();
    /* raise-continuable calls this handler in place; a plain raise
     * unwinds to h.jmp below (see guard_in_place). The primitive is
     * only reached through this frame's handler_proc, and this frame
     * outlives every call of it. */
    GuardInPlace *gip = (GuardInPlace *)gc_alloc(sizeof(GuardInPlace));
    gip->var = var; gip->clauses = clauses; gip->env = env;
    gip->jmpbuf = gc_alloc_raw_pinned(sizeof(jmp_buf));
    gip->wind_top = current_wind; gip->sel.kind = GS_NONE;
    gip->frame_mark = (uintptr_t)&h;
    Primitive *gp = CURRY_NEW(Primitive);
    gp->hdr.type = T_PRIMITIVE; gp->hdr.flags = 0;
    gp->name = "guard"; gp->min_args = 1; gp->max_args = 1;
    gp->fn = guard_in_place; gp->ud = gip;
    if (setjmp(*(jmp_buf *)gip->jmpbuf) != 0) {
        /* a clause applied in place, at the raise point */
        CTL_UNLINK_HANDLER(h);
        jit_depth_restore(h.saved_jit_depth);
        vm_handler_count_set(h.saved_vm_handler_count);
        vm_exn_state_restore(h.saved_vm_frame_count, h.saved_vm_sp, h.saved_vm_open_upvalues);
        return guard_finish(&gip->sel);
    }
    h.handler_proc = vptr(gp); CTL_LINK_HANDLER(h);
    if (setjmp(h.jmp) == 0) {
        if (!vis_nil(body)) {
            while (vis_pair(vcdr(body))) { eval(vcar(body), env); body = vcdr(body); }
            result = eval(vcar(body), env);
        }
        CTL_UNLINK_HANDLER(h);
        return result;
    }
    CTL_UNLINK_HANDLER(h);
    jit_depth_restore(h.saved_jit_depth);
    vm_handler_count_set(h.saved_vm_handler_count);
    vm_exn_state_restore(h.saved_vm_frame_count, h.saved_vm_sp, h.saved_vm_open_upvalues);
    val_t exn = h.exn;

    /* Try each clause */
    GuardSel sel;
    guard_select(exn, var, clauses, env, &sel);
    if (sel.kind != GS_NONE) return guard_finish(&sel);
    /* No clause matched: re-raise */
    scm_raise_val(exn);

}

val_t eval(val_t expr, val_t env) {
    /* Detects an approaching real C-stack overflow from unbounded
     * non-tail recursion through eval() -- goto-tail iterations below
     * don't grow the C stack and never reach this check at all; only
     * genuine recursive C-level re-entry into eval() (a non-tail
     * sub-expression, e.g. deep (+ 1 (deep-sum (- n 1)))) does. Without
     * this, that recursion SIGSEGVs the whole process once the OS stack
     * is exhausted -- unlike the bytecode VM's own compiled path, which
     * has an explicit, catchable frame-count guard (vm.c, "call stack
     * overflow (max N frames)"). Reproduced: a define-library-defined
     * function doing non-tail recursion to depth ~1,000,000 previously
     * segfaulted immediately (define-library bodies are tree-walked,
     * not compiled -- see modules.c's define_library_clause). Shared
     * with ir_emit.c's own unbounded recursion (issue #125) -- see
     * check_c_stack_depth's own comment in runtime.c. */
    check_c_stack_depth("eval");
    /* op/rest are declared before the tail: label so goto tail can
     * re-assign them each iteration without crossing their declarations. */
    val_t op = V_NIL, rest = V_NIL;
tail:
    /* Non-pointer immediates: fixnum (tag=01), char (tag=10), bool/nil/void/eof (tag=11) */
    if (expr & 3) return expr;
    /* Heap object: dispatch on type */
    {
        uint32_t t = ((Hdr *)(void *)expr)->type;
        if (t == T_SYMBOL) {
            /* #:keyword symbols (Guile/Racket-style) are self-evaluating */
            Symbol *sym = as_sym(expr);
            if (sym->len >= 2 && sym->data[0] == '#' && sym->data[1] == ':')
                return expr;
            return env_lookup(env, expr);
        }
        if (t != T_PAIR)   return expr;   /* string, number, vector, etc. — self-eval */
    }

    op   = lang_translate(vcar(expr));   /* Akkadian/cuneiform → English */
    rest = vcdr(expr);

    /* ---- Special forms ---- */

    if (op == S_QUOTE) {
        return vis_pair(rest) ? vcar(rest) : V_VOID;
    }

    if (op == S_IF) {
        /* Issue #132: `(if)` and `(if test)` (missing the consequent)
         * previously fell straight into vcar(rest)/vcar(vcdr(rest))
         * below and SIGSEGVed. The alternate branch is genuinely
         * optional (checked separately below via vis_nil(alt)), but
         * test and consequent are not. */
        require_min_args(rest, 2, "if");
        val_t cond = eval(vcar(rest), env);
        rest = vcdr(rest);
        if (vis_true(cond)) {
            expr = vcar(rest); goto tail;
        } else {
            val_t alt = vcdr(rest);
            if (vis_nil(alt)) return V_VOID;
            expr = vcar(alt); goto tail;
        }
    }

    if (op == S_LAMBDA) {
        /* Issue #132: `(lambda)` -- no params list at all -- previously
         * fell straight into vcar(rest) below and SIGSEGVed. A zero-
         * body lambda (rest = (params) only) is fine -- confirmed the
         * compiled path already accepts and compiles `(lambda ())` as
         * a no-op returning void when called. */
        require_min_args(rest, 1, "lambda");
        /* `((lambda () . 5))` -- an improper (non-nil, non-pair) body --
         * previously stored straight into c->body and crashed the FIRST
         * time this closure was ever called (the shared closure-
         * application trampoline, below, does vcdr(body) unconditionally).
         * Checked once here at creation time rather than on every call. */
        require_body_shape(vcdr(rest), "lambda");
        Closure *c = CURRY_NEW_PINNED(Closure);
        c->hdr.type  = T_CLOSURE;
        c->hdr.flags = 0;
        c->params = vcar(rest);
        c->body   = vcdr(rest);
        c->env    = as_env(env);
        c->name   = V_FALSE;
        return vptr(c);
    }

    if (op == S_BEGIN) {
        /* `(begin . 5)` -- an improper (non-nil, non-pair) body --
         * previously reached vcdr(rest) on a non-pair and crashed;
         * found by a second round of independent review, and relevant
         * beyond `begin` itself since named let's own tail call
         * delegates to `(begin . body)` (see S_LET below), so this
         * closes that path too. */
        require_body_shape(rest, "begin");
        if (vis_nil(rest)) return V_VOID;
        while (vis_pair(vcdr(rest))) {
            eval(vcar(rest), env);
            rest = vcdr(rest);
        }
        expr = vcar(rest); goto tail;
    }

    if (op == S_DEFINE) {
        /* Issue #132: `(define)` -- no name/expr at all -- previously
         * fell straight into vcar(rest) below and SIGSEGVed. A missing
         * value expression (`(define x)`) is already handled safely
         * just below (vis_nil(vcdr(rest)) ? V_VOID : ...), and a
         * non-symbol/non-pair name_form already raises via the final
         * else branch -- only the totally-missing-rest case was
         * unguarded. */
        require_min_args(rest, 1, "define");
        val_t name_form = vcar(rest);
        val_t val;
        if (vis_symbol(name_form)) {
            /* (define name expr) */
            /* `(define x . 5)` -- an improper tail -- found by a third
             * review round: the comment above claims a missing value
             * expression is "already handled safely" by the ternary
             * just below, which is true only for a NIL tail; vcdr(rest)
             * being improper (non-nil, non-pair) still reached
             * vcadr(rest) -> vcar(5) and crashed. */
            require_body_shape(vcdr(rest), "define");
            val = vis_nil(vcdr(rest)) ? V_VOID : eval(vcadr(rest), env);
            if (vis_closure(val) && vis_false(as_clos(val)->name))
                as_clos(val)->name = name_form;
        } else if (vis_pair(name_form)) {
            /* (define (name params...) body...) */
            /* `(define (f) . 5)` -- see S_LAMBDA's identical comment. */
            require_body_shape(vcdr(rest), "define");
            val_t name   = vcar(name_form);
            val_t params = vcdr(name_form);
            Closure *c   = CURRY_NEW_PINNED(Closure);
            c->hdr.type  = T_CLOSURE; c->hdr.flags = 0;
            c->params = params;
            c->body   = vcdr(rest);
            c->env    = as_env(env);
            c->name   = name;
            val  = vptr(c);
            name_form = name;
        } else {
            scm_raise(V_FALSE, "invalid define form");
        }
        env_define(env, name_form, val);
        return V_VOID;
    }

    if (op == S_SET) {
        /* Issue #132: `(set!)` / `(set! x)` -- missing the symbol
         * and/or value expression -- previously fell straight into
         * vcar(rest)/vcadr(rest) below and SIGSEGVed. */
        require_min_args(rest, 2, "set!");
        val_t sym = vcar(rest);
        /* `(set! 1 2)` -- a non-symbol name -- found by independent
         * security review to be a type-confusion bug, not just a
         * missing-check crash: sym_cstr(sym) below unconditionally
         * reads sym as if it were a Symbol object's own header/data
         * layout, so a fixnum crashes outright and a String reads
         * memory at the wrong struct-field offset and %s-formats
         * whatever's there into the raised error message -- an
         * out-of-bounds heap read reachable from untrusted source, not
         * just a segfault. */
        if (!vis_symbol(sym))
            scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "set!: not a symbol");
        val_t val = eval(vcadr(rest), env);
        if (!env_set(env, sym, val))
            scm_raise_code(EC_UNBOUND_VARIABLE, "set!: unbound variable: %s", sym_cstr(sym));
        if (sym == S_EVAL_PROFILER && vis_fixnum(val))
            profiling_set_level((int)vunfix(val));
        else if (sym == S_GC_PROFILER && vis_fixnum(val))
            gc_profiling_set_level((int)vunfix(val));
        return V_VOID;
    }

    if (op == S_DEFINE_VALUES) {
        /* (define-values (var...) expr) */
        /* Issue #132: `(define-values)` / `(define-values (a))` --
         * missing the vars list and/or expr -- previously fell
         * straight into vcar(rest)/vcadr(rest) below and SIGSEGVed. */
        require_min_args(rest, 2, "define-values");
        val_t vars = vcar(rest);
        val_t val  = eval(vcadr(rest), env);
        if (!vis_values(val)) {
            /* Single value -> first var */
            if (vis_pair(vars)) env_define(env, vcar(vars), val);
        } else {
            Values *mv = as_vals(val);
            int i = 0;
            while (vis_pair(vars) && (uint32_t)i < mv->count) {
                env_define(env, vcar(vars), mv->vals[i++]);
                vars = vcdr(vars);
            }
        }
        return V_VOID;
    }

    /* (let ((x v) ...) body...) */
    if (op == S_LET) {
        /* Issue #132 (missed in the first pass, found by a second round
         * of independent review): `(let)` -- no bindings/body at all --
         * previously fell straight into vcar(rest) below and SIGSEGVed. */
        require_min_args(rest, 1, "let");
        val_t bindings = vcar(rest);
        val_t body     = vcdr(rest);

        /* Named let: (let name ((var init)...) body...) */
        if (vis_symbol(bindings)) {
            val_t loop_name = bindings;
            if (!vis_pair(body))
                scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "let: ill-formed special form");
            bindings = vcar(body);
            body     = vcdr(body);
            /* `(let loop () . 5)` -- see S_LAMBDA's identical comment;
             * this closure's body is invoked via the same shared
             * closure-application trampoline every ordinary call is. */
            require_body_shape(body, "let");

            val_t new_env = env_extend(env);
            /* Collect params and inits */
            val_t params = V_NIL, inits_list = V_NIL;
            val_t b = bindings;
            while (vis_pair(b)) {
                require_binding_shape(vcar(b), "let");
                params      = make_pair(vcar(vcar(b)), params);
                inits_list  = make_pair(vcadr(vcar(b)), inits_list);
                b = vcdr(b);
            }
            /* Reverse both */
            val_t rp = V_NIL; b = params;
            while (vis_pair(b)) { rp = make_pair(vcar(b), rp); b = vcdr(b); }
            params = rp;
            val_t ri = V_NIL; b = inits_list;
            while (vis_pair(b)) { ri = make_pair(vcar(b), ri); b = vcdr(b); }
            inits_list = ri;

            Closure *c = CURRY_NEW_PINNED(Closure);
            c->hdr.type=T_CLOSURE; c->hdr.flags=0;
            c->params=params; c->body=body; c->env=as_env(new_env); c->name=loop_name;
            env_define(new_env, loop_name, vptr(c));

            /* Evaluate inits in original env */
            val_t arg_vals = V_NIL;
            b = inits_list;
            while (vis_pair(b)) {
                arg_vals = make_pair(eval(vcar(b), env), arg_vals); b = vcdr(b);
            }
            /* Reverse */
            val_t ra = V_NIL; b = arg_vals;
            while (vis_pair(b)) { ra = make_pair(vcar(b), ra); b = vcdr(b); }
            arg_vals = ra;

            /* Call: TCO via tail position */
            env = env_bind_args(new_env, params, arg_vals);
            expr = make_pair(S_BEGIN, body); goto tail;
        }

        /* Regular let: evaluate inits in current env */
        val_t new_env = env_extend(env);
        val_t b = bindings;
        while (vis_pair(b)) {
            val_t bind = vcar(b);
            require_binding_shape(bind, "let");
            val_t v    = eval(vcadr(bind), env);
            env_define(new_env, vcar(bind), v);
            b = vcdr(b);
        }
        env = new_env;
        require_body_shape(body, "let");
        if (vis_nil(body)) return V_VOID;
        while (vis_pair(vcdr(body))) { eval(vcar(body), env); body = vcdr(body); }
        expr = vcar(body); goto tail;
    }

    if (op == S_LET_STAR) {
        /* `(let*)` -- see S_LET's identical comment just above. */
        require_min_args(rest, 1, "let*");
        val_t bindings = vcar(rest), body = vcdr(rest);
        val_t cur_env = env_extend(env);
        while (vis_pair(bindings)) {
            val_t bind = vcar(bindings);
            require_binding_shape(bind, "let*");
            env_define(cur_env, vcar(bind), eval(vcadr(bind), cur_env));
            bindings = vcdr(bindings);
        }
        env = cur_env;
        require_body_shape(body, "let*");
        if (vis_nil(body)) return V_VOID;
        while (vis_pair(vcdr(body))) { eval(vcar(body), env); body = vcdr(body); }
        expr = vcar(body); goto tail;
    }

    if (op == S_LETREC || op == S_LETREC_STAR) {
        /* `(letrec)` / `(letrec*)` -- see S_LET's identical comment above. */
        require_min_args(rest, 1, op == S_LETREC ? "letrec" : "letrec*");
        val_t bindings = vcar(rest), body = vcdr(rest);
        val_t new_env = env_extend(env);
        /* Pre-define all vars as undefined */
        val_t b = bindings;
        while (vis_pair(b)) {
            require_binding_shape(vcar(b), op == S_LETREC ? "letrec" : "letrec*");
            env_define(new_env, vcar(vcar(b)), V_UNDEF);
            b = vcdr(b);
        }
        /* Evaluate and set */
        b = bindings;
        while (vis_pair(b)) {
            val_t sym = vcar(vcar(b));
            val_t v   = eval(vcadr(vcar(b)), new_env);
            env_set(new_env, sym, v);
            b = vcdr(b);
        }
        env = new_env;
        require_body_shape(body, op == S_LETREC ? "letrec" : "letrec*");
        if (vis_nil(body)) return V_VOID;
        while (vis_pair(vcdr(body))) { eval(vcar(body), env); body = vcdr(body); }
        expr = vcar(body); goto tail;
    }

    if (op == S_LET_VALUES || op == S_LET_STAR_VALUES) {
        /* (let-values  (((a b) producer) ...) body...)
         * (let*-values (((a b) producer) ...) body...) */
        /* Independent review of the #128 fix found `(let-values)` /
         * `(let*-values)` -- no bindings list at all -- still reached
         * vcar(rest) below unguarded; the per-binding check just below
         * only covers a MALFORMED bindings list, not a MISSING one. */
        if (!vis_pair(rest))
            scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS,
                            op == S_LET_VALUES ? "let-values: ill-formed special form"
                                                : "let*-values: ill-formed special form");
        val_t bindings = vcar(rest), body = vcdr(rest);
        val_t new_env = env_extend(env);
        val_t b = bindings;
        while (vis_pair(b)) {
            val_t bind   = vcar(b);
            /* Issue #128: `(let-values (1) 1)` / `(let-values ((a)) 1)`
             * previously fell straight into vcar/vcadr below and
             * SIGSEGVed instead of raising. */
            require_binding_shape(bind, op == S_LET_VALUES ? "let-values" : "let*-values");
            val_t formals = vcar(bind);
            val_t init_e  = vcadr(bind);
            val_t produced = eval(init_e, op == S_LET_STAR_VALUES ? new_env : env);
            /* Collect produced values into a list */
            val_t vals;
            if (vis_values(produced)) {
                Values *mv = as_vals(produced);
                vals = V_NIL;
                for (int i = (int)mv->count - 1; i >= 0; i--)
                    vals = make_pair(mv->vals[i], vals);
            } else {
                vals = make_pair(produced, V_NIL);
            }
            /* Bind formals */
            val_t fms = formals;
            while (vis_pair(fms) && vis_pair(vals)) {
                env_define(new_env, vcar(fms), vcar(vals));
                fms = vcdr(fms); vals = vcdr(vals);
            }
            /* Rest argument: (a . rest) or just symbol */
            if (vis_symbol(fms)) env_define(new_env, fms, vals);
            b = vcdr(b);
        }
        env = new_env;
        require_body_shape(body, op == S_LET_VALUES ? "let-values" : "let*-values");
        if (vis_nil(body)) return V_VOID;
        while (vis_pair(vcdr(body))) { eval(vcar(body), env); body = vcdr(body); }
        expr = vcar(body); goto tail;
    }

    if (op == S_AND) {
        val_t v = V_TRUE;
        while (vis_pair(rest)) {
            if (vis_nil(vcdr(rest))) { expr = vcar(rest); goto tail; }
            v = eval(vcar(rest), env);
            if (vis_false(v)) return V_FALSE;
            rest = vcdr(rest);
        }
        return v;
    }

    if (op == S_OR) {
        while (vis_pair(rest)) {
            if (vis_nil(vcdr(rest))) { expr = vcar(rest); goto tail; }
            val_t v = eval(vcar(rest), env);
            if (vis_true(v)) return v;
            rest = vcdr(rest);
        }
        return V_FALSE;
    }

    if (op == S_COND) {
        while (vis_pair(rest)) {
            val_t clause = vcar(rest);
            /* Issue #127: a clause that isn't itself a pair (e.g.
             * `(cond ())`, `(cond 1)`) previously fell straight into
             * vcar/vcdr below and SIGSEGVed instead of raising. */
            if (!vis_pair(clause))
                scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "cond: ill-formed special form");
            val_t test   = vcar(clause);
            val_t body   = vcdr(clause);
            /* Independent security review of the first #127 fix found
             * more crashes this alone didn't cover: `(cond (1 . 2))`
             * and `(cond (else . 2))` -- an improper (non-nil, non-
             * pair) clause tail -- still reached vcar(body) below on a
             * non-pair. A clause's own body, once past the test, must
             * be either empty or a proper list starting point. */
            if (!vis_nil(body) && !vis_pair(body))
                scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "cond: ill-formed special form");
            rest = vcdr(rest);

            if (test == S_ELSE) {
                if (vis_nil(body)) return V_VOID;
                while (vis_pair(vcdr(body))) { eval(vcar(body), env); body = vcdr(body); }
                expr = vcar(body); goto tail;
            }
            /* SRFI-61: (generator guard => receiver) -- distinguished
             * from the standard 2-element arrow clause (body = (=> proc))
             * by shape: here body = (guard => receiver), three elements
             * with `=>` as the SECOND one. `test` here is a *generator*
             * that may produce multiple values (via call-with-values
             * semantics, not plain truthiness); `guard` decides whether
             * `receiver` fires. See issue #81 and compile_cond's mirror
             * of this same check. */
            if (vis_pair(body) && vis_pair(vcdr(body)) && vcar(vcdr(body)) == S_ARROW &&
                vis_pair(vcdr(vcdr(body))) && vis_nil(vcdr(vcdr(vcdr(body))))) {
                val_t guard_expr    = vcar(body);
                val_t receiver_expr = vcar(vcdr(vcdr(body)));
                val_t produced = eval(test, env);
                val_t args;
                if (vis_values(produced)) {
                    Values *mv = as_vals(produced);
                    args = V_NIL;
                    for (int i = (int)mv->count - 1; i >= 0; i--)
                        args = make_pair(mv->vals[i], args);
                } else {
                    args = make_pair(produced, V_NIL);
                }
                val_t guard_proc = eval(guard_expr, env);
                if (vis_true(apply(guard_proc, args)))
                    return apply(eval(receiver_expr, env), args);
                continue;
            }
            val_t result = eval(test, env);
            if (vis_true(result)) {
                if (vis_nil(body)) return result;
                if (vcar(body) == S_ARROW) {
                    /* (test => proc) -- also found by the same review:
                     * `(cond (1 =>))` has no receiver expression at all,
                     * so vcadr(body) below would read past the end. */
                    if (!vis_pair(vcdr(body)))
                        scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "cond: ill-formed special form");
                    val_t proc = eval(vcadr(body), env);
                    return apply(proc, make_pair(result, V_NIL));
                }
                while (vis_pair(vcdr(body))) { eval(vcar(body), env); body = vcdr(body); }
                expr = vcar(body); goto tail;
            }
        }
        return V_VOID;
    }

    if (op == S_CASE) {
        /* Issue #127: `(case)` with no key at all previously fell
         * straight into vcar(rest) below and SIGSEGVed. */
        if (!vis_pair(rest))
            scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "case: ill-formed special form");
        val_t key = eval(vcar(rest), env);
        val_t clauses = vcdr(rest);
        while (vis_pair(clauses)) {
            val_t clause = vcar(clauses);
            /* Same shape check as S_COND above: a non-pair clause (e.g.
             * `(case 1 1)`, `(case 1 ())`) previously SIGSEGVed here. */
            if (!vis_pair(clause))
                scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "case: ill-formed special form");
            val_t datums = vcar(clause);
            val_t body   = vcdr(clause);
            /* Independent review of the first #127 fix found more
             * crashes: an improper (non-nil, non-pair) clause body --
             * `(case 1 ((1) . 2))` -- still reached vcar(body) below.
             * Same check as S_COND's identical fix just above. */
            if (!vis_nil(body) && !vis_pair(body))
                scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "case: ill-formed special form");
            clauses = vcdr(clauses);
            if (datums == S_ELSE) {
                /* `(case 1 (else))` -- an else clause with no body at
                 * all -- previously reached vcar(body)/vcdr(body) on a
                 * nil body with no guard; the matched-datum branch below
                 * already had this check, else's own copy did not. */
                if (vis_nil(body)) return V_VOID;
                if (vcar(body) == S_ARROW) {
                    /* `(case 1 (else =>))` -- no receiver expression --
                     * would read vcadr(body) past the end without this. */
                    if (!vis_pair(vcdr(body)))
                        scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "case: ill-formed special form");
                    return apply(eval(vcadr(body), env), make_pair(key, V_NIL));
                }
                while (vis_pair(vcdr(body))) { eval(vcar(body), env); body = vcdr(body); }
                expr = vcar(body); goto tail;
            }
            /* Check key against each datum using eqv? */
            val_t d = datums;
            while (vis_pair(d)) {
                val_t datum = vcar(d);
                /* eqv?: pointer eq or numeric eq */
                bool match = (datum == key) ||
                    (vis_fixnum(datum) && vis_fixnum(key) && vunfix(datum) == vunfix(key)) ||
                    (vis_char(datum) && vis_char(key) && vunchr(datum) == vunchr(key));
                if (match) {
                    if (vis_nil(body)) return V_VOID;
                    if (vcar(body) == S_ARROW) {
                        /* `(case 1 ((1) =>))` -- same missing-receiver
                         * gap as else's own arrow form just above. */
                        if (!vis_pair(vcdr(body)))
                            scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "case: ill-formed special form");
                        return apply(eval(vcadr(body), env), make_pair(key, V_NIL));
                    }
                    while (vis_pair(vcdr(body))) { eval(vcar(body), env); body = vcdr(body); }
                    expr = vcar(body); goto tail;
                }
                d = vcdr(d);
            }
        }
        return V_VOID;
    }

    if (op == S_WHEN) {
        /* Issue #128: `(when)` with no test at all previously fell
         * straight into vcar(rest) below and SIGSEGVed. */
        if (!vis_pair(rest))
            scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "when: ill-formed special form");
        val_t cond = eval(vcar(rest), env);
        if (vis_false(cond)) return V_VOID;
        val_t body = vcdr(rest);
        /* `(when #t)` -- a true test with no body forms at all -- hit
         * the same missing-body gap #124/#125 fixed for let* / letrec:
         * vcdr(body) on a nil body crashed instead of returning void.
         * `(when #t . 5)` -- an improper body -- hit the sibling gap a
         * later review round found (see require_body_shape's comment). */
        require_body_shape(body, "when");
        if (vis_nil(body)) return V_VOID;
        while (vis_pair(vcdr(body))) { eval(vcar(body), env); body = vcdr(body); }
        expr = vcar(body); goto tail;
    }

    if (op == S_UNLESS) {
        if (!vis_pair(rest))
            scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "unless: ill-formed special form");
        val_t cond = eval(vcar(rest), env);
        if (vis_true(cond)) return V_VOID;
        val_t body = vcdr(rest);
        require_body_shape(body, "unless");
        if (vis_nil(body)) return V_VOID;
        while (vis_pair(vcdr(body))) { eval(vcar(body), env); body = vcdr(body); }
        expr = vcar(body); goto tail;
    }

    if (op == S_DO) {
        /* (do ((var init step)...) (test expr...) body...) */
        if (!vis_pair(rest) || !vis_pair(vcdr(rest)))
            scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "do: ill-formed special form");
        val_t var_specs = vcar(rest);
        val_t term      = vcadr(rest);
        val_t body      = vcddr(rest);
        if (!vis_pair(term))
            scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "do: ill-formed special form");

        val_t do_env = env_extend(env);
        /* Initialize */
        val_t vs = var_specs;
        while (vis_pair(vs)) {
            val_t spec = vcar(vs);
            require_binding_shape(spec, "do");
            env_define(do_env, vcar(spec), eval(vcadr(spec), env));
            vs = vcdr(vs);
        }

        while (1) {
            val_t test_expr = vcar(term);
            val_t test_val  = eval(test_expr, do_env);
            if (vis_true(test_val)) {
                /* Termination */
                val_t result = vcdr(term);
                /* `(do () (#t . 2))` -- an improper result-clause tail --
                 * found by a later review round. */
                require_body_shape(result, "do");
                if (vis_nil(result)) return V_VOID;
                while (vis_pair(vcdr(result))) { eval(vcar(result), do_env); result = vcdr(result); }
                expr = vcar(result); env = do_env; goto tail;
            }
            /* Execute body */
            val_t b = body;
            while (vis_pair(b)) { eval(vcar(b), do_env); b = vcdr(b); }
            /* Step: evaluate new values in current do_env, then assign */
            val_t new_vals = V_NIL;
            vs = var_specs;
            while (vis_pair(vs)) {
                val_t spec = vcar(vs);
                /* !vis_pair (not just vis_nil) so an improper dotted tail
                 * like (i 0 . 5) -- found via independent security review
                 * to crash vcaddr on the non-pair tail -- is also treated
                 * as "no step expression" rather than dereferenced,
                 * mirroring compiler_classic.c's own do step-expr check
                 * (vis_pair(vcdr(vcdr(spec)))). */
                val_t step = !vis_pair(vcddr(spec)) ? env_lookup(do_env, vcar(spec))
                                                     : eval(vcaddr(spec), do_env);
                new_vals = make_pair(make_pair(vcar(spec), step), new_vals);
                vs = vcdr(vs);
            }
            /* Assign */
            while (vis_pair(new_vals)) {
                env_set(do_env, vcar(vcar(new_vals)), vcdr(vcar(new_vals)));
                new_vals = vcdr(new_vals);
            }
        }
    }

    if (op == S_DELAY) {
        /* `(delay . 5)` -- see S_LAMBDA's identical comment; this
         * closure's body is forced via the same shared closure-
         * application trampoline every ordinary call is. */
        require_body_shape(rest, "delay");
        Promise *p = CURRY_NEW(Promise);
        p->hdr.type=T_PROMISE; p->hdr.flags=0;
        p->state = PROMISE_LAZY;
        /* Wrap body in a thunk */
        Closure *c = CURRY_NEW_PINNED(Closure);
        c->hdr.type=T_CLOSURE; c->hdr.flags=0;
        c->params=V_NIL; c->body=rest; c->env=as_env(env); c->name=V_FALSE;
        p->val = vptr(c);
        return vptr(p);
    }

    if (op == S_DELAY_FORCE) {
        require_body_shape(rest, "delay-force");
        Promise *p = CURRY_NEW(Promise);
        p->hdr.type=T_PROMISE; p->hdr.flags=0;
        p->state = PROMISE_LAZY;
        Closure *c = CURRY_NEW_PINNED(Closure);
        c->hdr.type=T_CLOSURE; c->hdr.flags=0;
        c->params=V_NIL; c->body=rest; c->env=as_env(env); c->name=V_FALSE;
        p->hdr.flags = 1; /* lazy-force flag */
        p->val = vptr(c);
        return vptr(p);
    }

    if (op == S_QUASIQUOTE) {
        /* Issue #132: `(quasiquote)` -- no operand at all -- previously
         * fell straight into vcar(rest) below and SIGSEGVed. */
        require_min_args(rest, 1, "quasiquote");
        val_t expanded = expand_qq(vcar(rest), env, 0);
        expr = expanded; goto tail;
    }

    if (op == S_DEFINE_SYNTAX) {
        /* Issue #128: `(define-syntax)` with no name/transformer at all
         * previously fell straight into vcar(rest) below and SIGSEGVed.
         * require_binding_shape checks rest is a pair whose cdr is also
         * a pair -- exactly the (name transformer-expr) shape needed. */
        require_binding_shape(rest, "define-syntax");
        val_t name        = vcar(rest);
        val_t transformer = eval(vcadr(rest), env);
        Syntax *syn = CURRY_NEW(Syntax);
        syn->hdr.type=T_SYNTAX; syn->hdr.flags=0;
        syn->transformer = transformer;
        env_define(env, name, vptr(syn));
        return V_VOID;
    }

    if (op == S_LET_SYNTAX || op == S_LETREC_SYNTAX) {
        /* `(let-syntax)` -- see S_LET's identical comment above -- and
         * `(let-syntax ())` -- valid empty bindings but no body at all,
         * confirmed the compiled path already accepts this leniently
         * (returns void) -- previously crashed on vcar(rest) and on
         * vcdr(body) respectively; neither was guarded before. */
        require_min_args(rest, 1, op == S_LET_SYNTAX ? "let-syntax" : "letrec-syntax");
        val_t bindings = vcar(rest), body = vcdr(rest);
        val_t new_env = env_extend(env);
        while (vis_pair(bindings)) {
            val_t bind = vcar(bindings);
            require_binding_shape(bind, "let-syntax");
            val_t name = vcar(bind);
            val_t xfm  = eval(vcadr(bind), op == S_LET_SYNTAX ? env : new_env);
            Syntax *syn = CURRY_NEW(Syntax);
            syn->hdr.type=T_SYNTAX; syn->hdr.flags=0; syn->transformer=xfm;
            env_define(new_env, name, vptr(syn));
            bindings = vcdr(bindings);
        }
        env = new_env;
        require_body_shape(body, op == S_LET_SYNTAX ? "let-syntax" : "letrec-syntax");
        if (vis_nil(body)) return V_VOID;
        while (vis_pair(vcdr(body))) { eval(vcar(body), env); body = vcdr(body); }
        expr = vcar(body); goto tail;
    }

    if (op == S_DEFINE_RECORD_TYPE) {
        /* Parsing/RTD-construction is shared with compiler.c's native
         * codegen via record_type_build_spec — see record_type.h. This
         * tree-walker case stays even after the compiler gained native
         * support, because library/define-library bodies (modules.c) are
         * always tree-walked, never compiled. */
        RecordTypeSpec spec;
        record_type_build_spec(rest, V_FALSE, &spec);
        RecordType *rtd = as_rtd(spec.rtd_val);
        for (int i = 0; i < spec.count; i++) {
            Closure *c = CURRY_NEW_PINNED(Closure);
            c->hdr.type = T_CLOSURE; c->hdr.flags = 0;
            c->params = spec.bindings[i].params;
            c->body   = spec.bindings[i].body;
            c->env    = as_env(env);
            c->name   = spec.bindings[i].name;
            val_t cv = vptr(c);
            env_define(env, spec.bindings[i].name, cv);
            /* Stash each binding's closure back onto the RTD so
             * record-type-constructor/-predicate/-accessors/-mutators
             * can retrieve it later (SRFI-279's rtd-properties). */
            switch (spec.bindings[i].role) {
                case RTD_ROLE_CONSTRUCTOR: rtd->constructor = cv; break;
                case RTD_ROLE_PREDICATE:   rtd->predicate   = cv; break;
                case RTD_ROLE_ACCESSOR:    rtd->accessors[spec.bindings[i].field_index] = cv; break;
                case RTD_ROLE_MUTATOR:     rtd->mutators[spec.bindings[i].field_index]  = cv; break;
            }
        }
        return V_VOID;
    }

    if (op == S_INCLUDE) {
        val_t r = V_VOID;
        while (vis_pair(rest)) {
            if (!vis_string(vcar(rest)))
                scm_raise(V_FALSE, "include: filename must be a string");
            r = scm_load(str_data(as_str(vcar(rest))), env);
            rest = vcdr(rest);
        }
        return r;
    }

    if (op == S_COND_EXPAND) {
        bool matched;
        val_t body = cond_expand_choose(rest, &matched);
        if (!matched)
            scm_raise(V_FALSE, "cond-expand: no matching clause");
        if (!vis_pair(body)) return V_VOID;
        while (vis_pair(vcdr(body))) { eval(vcar(body), env); body = vcdr(body); }
        expr = vcar(body); goto tail;
    }

    if (op == S_VALUES) {
        int n = list_length(rest);
        if (n == 1) return eval(vcar(rest), env);
        Values *mv = (Values *)gc_alloc_obj(sizeof(Values) + (size_t)n * sizeof(val_t));
        mv->hdr.type=T_VALUES; mv->hdr.flags=0; mv->count=(uint32_t)n;
        for (int i = 0; i < n; i++) { mv->vals[i] = eval(vcar(rest), env); rest = vcdr(rest); }
        return vptr(mv);
    }

    if (op == S_CALL_WITH_VALUES) {
        /* Issue #132: `(call-with-values)` / `(call-with-values p)` --
         * missing the producer and/or consumer -- previously fell
         * straight into vcar(rest)/vcadr(rest) below and SIGSEGVed. */
        require_min_args(rest, 2, "call-with-values");
        val_t producer = eval(vcar(rest), env);
        val_t consumer = eval(vcadr(rest), env);
        val_t produced = apply(producer, V_NIL);
        if (vis_values(produced)) {
            Values *mv = as_vals(produced);
            val_t args = V_NIL;
            for (int i = (int)mv->count - 1; i >= 0; i--)
                args = make_pair(mv->vals[i], args);
            return apply(consumer, args);
        }
        return apply(consumer, make_pair(produced, V_NIL));
    }

    if (op == S_CALL_CC || op == S_CALL_WITH_CC) {
        /* Issue #132: `(call/cc)` -- no operand at all -- previously
         * fell straight into vcar(rest) below and SIGSEGVed. */
        require_min_args(rest, 1, op == S_CALL_CC ? "call/cc" : "call-with-current-continuation");
        val_t proc = eval(vcar(rest), env);
        return eval_call_cc(proc);
    }

    if (op == S_PARAMETERIZE) {
        /* (parameterize ((param val)...) body...) */
        /* Register a WindFrame so escape continuations trigger parameter
         * restoration via wind_unwind_to, not just normal-exit cleanup. */
        /* Independent review of the #128 fix found `(parameterize)` --
         * no bindings list at all -- still reached vcar(rest) below
         * unguarded; the per-binding check further down only covers a
         * MALFORMED bindings list, not a MISSING one. Matches
         * compile_parameterize's own require_min_args(args, 1, ...). */
        if (!vis_pair(rest))
            scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "parameterize: ill-formed special form");
        val_t bindings = vcar(rest), body = vcdr(rest);
        /* `(parameterize ((p 1)) . 5)` -- an improper body -- found by a
         * later review round; checked up front rather than after the
         * wind-frame machinery below is already set up. */
        require_body_shape(body, "parameterize");
        int n = list_length(bindings);

        ParamBindings *pb = gc_alloc_raw_pinned(sizeof(ParamBindings));
        pb->n       = n;
        pb->params  = gc_alloc_raw_pinned((size_t)n * sizeof(val_t));
        pb->newvals = gc_alloc_raw_pinned((size_t)n * sizeof(val_t));
        pb->oldvals = gc_alloc_raw_pinned((size_t)n * sizeof(val_t));

        val_t b = bindings;
        for (int i = 0; i < n; i++, b = vcdr(b)) {
            val_t pair  = vcar(b);
            /* Issue #128: `(parameterize (1) 1)` -- a non-pair binding --
             * previously fell straight into vcar/vcadr below and
             * SIGSEGVed. Matches compile_parameterize's own
             * require_min_args(binding, 2, "parameterize") check. */
            require_binding_shape(pair, "parameterize");
            val_t param = eval(vcar(pair), env);
            /* `(parameterize ((car)) 1)` -- an expression that evaluates
             * to something other than an actual parameter object --
             * previously read ->converter off whatever T_* header
             * happened to be there instead of raising. The compiled
             * path (compile_parameterize) never needs this check: it
             * desugars to an ordinary call through the value as if it
             * WERE a parameter procedure, so a non-parameter fails
             * naturally via normal application (e.g. arity or
             * not-a-procedure) instead of an explicit check here; this
             * function calls as_param directly rather than going
             * through apply, so it needs its own check to match. */
            if (!vis_param(param))
                scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "parameterize: not a parameter");
            val_t val   = eval(vcadr(pair), env);
            if (!vis_false(as_param(param)->converter))
                val = apply(as_param(param)->converter, make_pair(val, V_NIL));
            pb->params[i]  = param;
            pb->newvals[i] = val;
            pb->oldvals[i] = as_param(param)->init;
        }

        /* GC-heap WindFrame so longjmp cannot invalidate it. */
        WindFrame *wf = gc_alloc_raw_pinned(sizeof(WindFrame));
        wf->before = make_prim_thunk(param_before_fn, pb);
        wf->after  = make_prim_thunk(param_after_fn,  pb);
        wf->prev   = current_wind;
        wf->outer_handler = current_handler;

        apply(wf->before, V_NIL);
        CTL_LINK_WIND(wf);

        val_t result = V_VOID;
        ExnHandler h;
        bool raised = false;
        val_t exn_val = V_VOID;
        h.prev = current_handler;
        h.saved_jit_depth = jit_depth_save();
        h.handler_proc = V_TRUE; CTL_LINK_HANDLER(h);   /* cleanup and re-raise */
        if (setjmp(h.jmp) == 0) {
            /* `(parameterize ((p v)))` / `(parameterize ())` -- no body
             * forms at all -- previously reached vcar(body) on a nil
             * body and crashed. The compiled path (compile_parameterize)
             * is lenient here: it desugars to `(lambda () . body)`,
             * and a zero-body lambda compiles to a no-op returning void
             * (compile_seq's own vis_nil(list) case) rather than
             * raising, so match that instead of introducing a stricter
             * tree-walker-only rejection for the same input. Found via
             * independent review of the #128 fix. */
            if (!vis_nil(body)) {
                while (vis_pair(vcdr(body))) { eval(vcar(body), env); body = vcdr(body); }
                result = eval(vcar(body), env);
            }
            CTL_UNLINK_HANDLER(h);
        } else {
            CTL_UNLINK_HANDLER(h);
            jit_depth_restore(h.saved_jit_depth);
            raised = true; exn_val = h.exn;
        }

        CTL_UNLINK_WIND(wf);
        apply(wf->after, V_NIL);

        if (raised) scm_raise_val(exn_val);
        return result;
    }

    if (op == S_GUARD)
        return eval_guard(rest, env);

    if (op == S_IMPORT) {
        /* Handled in modules.c; forward to the module system.
         *
         * Supports both the traditional R7RS filter wrapper forms:
         *   (import (prefix (curry redis) r/))
         *   (import (only   (curry redis) connect get))
         *
         * And the keyword-argument forms (more readable for single imports):
         *   (import (curry redis) #:prefix r/)
         *   (import (curry redis) #:only   (connect get))
         *   (import (curry redis) #:except (internal-helper))
         *   (import (curry redis) #:rename ((connect r/connect)))
         *
         * After consuming a module spec, peek at the next element: if it is
         * a #:keyword symbol (starts with "#:") treat it as a modifier and
         * the element after it as the argument, then build the equivalent
         * traditional filter form before passing to modules_import.
         */
        extern val_t modules_import(val_t spec, val_t env);
        extern val_t scm_cons(val_t, val_t);
        while (vis_pair(rest)) {
            val_t spec = vcar(rest);
            rest = vcdr(rest);

            /* Check for an immediately following #:keyword modifier */
            if (vis_pair(rest) && vis_symbol(vcar(rest))) {
                const char *kw = sym_cstr(vcar(rest));
                if (kw[0] == '#' && kw[1] == ':') {
                    val_t kw_sym = vcar(rest); rest = vcdr(rest);
                    /* Issue #132: a #:keyword modifier with no argument
                     * after it at all (e.g. `(import (curry redis)
                     * #:prefix)`) previously fell straight into
                     * vcar(rest) below on a nil rest and SIGSEGVed. */
                    if (!vis_pair(rest))
                        scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS,
                                        "import: missing argument after %s", sym_cstr(kw_sym));
                    val_t kw_arg = vcar(rest); rest = vcdr(rest);
                    const char *name = sym_cstr(kw_sym) + 2; /* skip "#:" */

                    if (!strcmp(name, "prefix")) {
                        /* (prefix spec pfx-sym) */
                        spec = scm_cons(S_PREFIX,
                               scm_cons(spec,
                               scm_cons(kw_arg, V_NIL)));
                    } else if (!strcmp(name, "only")) {
                        /* (only spec sym...) — kw_arg is a list */
                        spec = scm_cons(S_ONLY, scm_cons(spec, kw_arg));
                    } else if (!strcmp(name, "except")) {
                        spec = scm_cons(S_EXCEPT, scm_cons(spec, kw_arg));
                    } else if (!strcmp(name, "rename")) {
                        /* (rename spec (old new)...) — kw_arg is a list of pairs */
                        spec = scm_cons(S_RENAME, scm_cons(spec, kw_arg));
                    }
                    /* Unknown #:keyword: fall through, import spec as-is */
                }
            }

            modules_import(spec, env);
        }
        return V_VOID;
    }

    if (op == S_DEFINED_P) {
        /* (defined? sym) — #t if sym is bound in the current environment,
         * #f otherwise.  Special form so the symbol is not evaluated. */
        if (!vis_pair(rest) || !vis_symbol(vcar(rest)))
            scm_raise(V_FALSE, "defined?: expected a symbol");
        return !vis_false(env_lookup_or_false(env, vcar(rest))) ? V_TRUE : V_FALSE;
    }

    if (op == S_DEFINE_LIBRARY) {
        extern val_t modules_define_library(val_t form, val_t env);
        return modules_define_library(expr, env);
    }

    if (op == S_LIBRARY) {
        extern val_t modules_define_r6rs_library(val_t form, val_t env);
        return modules_define_r6rs_library(expr, env);
    }

    /* ---- (symbolic x y z ...) — bind names as symbolic unknowns ---- */
    if (op == S_SYMBOLIC) {
        val_t p = rest;
        while (vis_pair(p)) {
            val_t name = vcar(p);
            if (!vis_symbol(name))
                scm_raise(V_FALSE, "symbolic: expected symbol, got non-symbol");
            env_define(env, name, sx_make_var(name));
            p = vcdr(p);
        }
        return V_VOID;
    }

    /* ---- Macro / syntax transformer ---- */
    /* ---- define-rule / define-ruleset ---- */

    if (op == S_DEFINE_RULE) {
        /* (define-rule PATTERN → TEMPLATE [#:when GUARD]) */
        if (!vis_pair(rest) || !vis_pair(vcdr(rest)) || !vis_pair(vcddr(rest)))
            scm_raise(V_FALSE, "define-rule: expected (define-rule pattern → template)");
        val_t pattern  = vcar(rest);
        /* skip → (second element) */
        val_t tmpl     = vcar(vcddr(rest));
        val_t trailing = vcdr(vcddr(rest));

        val_t guard_expr = V_FALSE;
        if (vis_pair(trailing) && vcar(trailing) == S_KW_WHEN && vis_pair(vcdr(trailing)))
            guard_expr = vcadr(trailing);

        val_t pvars = sx_pattern_vars(pattern);

        /* Compile action: (lambda (pvars...) template) */
        val_t lam_form = make_pair(S_LAMBDA, make_pair(pvars, make_pair(tmpl, V_NIL)));
        val_t action_fn = eval(lam_form, env);

        val_t guard_fn = V_FALSE;
        if (guard_expr != V_FALSE) {
            val_t g_form = make_pair(S_LAMBDA, make_pair(pvars, make_pair(guard_expr, V_NIL)));
            guard_fn = eval(g_form, env);
        }

        sx_rule_add(pattern, pvars, guard_fn, action_fn, V_FALSE);
        return V_VOID;
    }

    if (op == S_DEFINE_RULESET) {
        /* (define-ruleset NAME [PATTERN → TEMPLATE [#:when GUARD]] ...) */
        if (!vis_pair(rest))
            scm_raise(V_FALSE, "define-ruleset: expected (define-ruleset name clause ...)");
        val_t name    = vcar(rest);
        val_t clauses = vcdr(rest);

        while (vis_pair(clauses)) {
            val_t clause = vcar(clauses);
            clauses = vcdr(clauses);
            if (!vis_pair(clause) || !vis_pair(vcdr(clause)) || !vis_pair(vcddr(clause)))
                continue; /* skip malformed clause */

            val_t pattern  = vcar(clause);
            /* skip → */
            val_t tmpl     = vcar(vcddr(clause));
            val_t trailing = vcdr(vcddr(clause));

            val_t guard_expr = V_FALSE;
            if (vis_pair(trailing) && vcar(trailing) == S_KW_WHEN && vis_pair(vcdr(trailing)))
                guard_expr = vcadr(trailing);

            val_t pvars = sx_pattern_vars(pattern);

            val_t lam_form  = make_pair(S_LAMBDA, make_pair(pvars, make_pair(tmpl, V_NIL)));
            val_t action_fn = eval(lam_form, env);

            val_t guard_fn = V_FALSE;
            if (guard_expr != V_FALSE) {
                val_t g_form = make_pair(S_LAMBDA, make_pair(pvars, make_pair(guard_expr, V_NIL)));
                guard_fn = eval(g_form, env);
            }

            sx_rule_add(pattern, pvars, guard_fn, action_fn, name);
        }
        return V_VOID;
    }

    if (op == S_DEFINE_ALGEBRA) {
        /* (define-algebra 'OP [#:commutative? BOOL] [#:associative? BOOL]
                              [#:identity VAL] [#:absorbing VAL] [#:relations FN]) */
        if (!vis_pair(rest))
            scm_raise(V_FALSE, "define-algebra: expected operator as first argument");
        val_t op_name = eval(vcar(rest), env);
        if (!vis_symbol(op_name))
            scm_raise(V_FALSE, "define-algebra: operator must be a symbol");

        bool commutative = false, associative = false;
        val_t identity = V_VOID, absorbing = V_VOID, relations_fn = V_FALSE;

        val_t kws = vcdr(rest);
        while (vis_pair(kws) && vis_pair(vcdr(kws))) {
            val_t kw  = vcar(kws);
            val_t val = eval(vcadr(kws), env);
            kws = vcdr(vcdr(kws));
            if (kw == S_KW_COMMUTATIVE) commutative  = !vis_false(val);
            else if (kw == S_KW_ASSOCIATIVE) associative = !vis_false(val);
            else if (kw == S_KW_IDENTITY)    identity     = val;
            else if (kw == S_KW_ABSORBING)   absorbing    = val;
            else if (kw == S_KW_RELATIONS)   relations_fn = val;
        }
        sx_algebra_define(op_name, commutative, associative,
                          identity, absorbing, relations_fn);
        /* Auto-bind operator name → (lambda args (apply sym-expr op args)) */
        {
            val_t sym_expr_sym = sym_intern_cstr("sym-expr");
            val_t apply_sym    = sym_intern_cstr("apply");
            val_t args_sym     = sym_intern_cstr("args");
            val_t op_quoted    = make_pair(S_QUOTE, make_pair(op_name, V_NIL));
            /* body: (apply sym-expr op 'args) → actually:
               (lambda args (apply sym-expr 'op args)) */
            val_t body = make_pair(apply_sym,
                           make_pair(sym_expr_sym,
                             make_pair(op_quoted,
                               make_pair(args_sym, V_NIL))));
            val_t rest_params = make_pair(args_sym, V_NIL);  /* dotted: just rest */
            /* (lambda args body) — variadic, rest args bound to 'args */
            val_t lam  = make_pair(S_LAMBDA,
                           make_pair(args_sym,     /* dotted rest parameter */
                             make_pair(body, V_NIL)));
            val_t proc = eval(lam, env);
            env_define(env, op_name, proc);
        }
        return V_VOID;
    }

    if (op == S_WITH_ASSUMPTIONS) {
        /* (with-assumptions ((VAR ASSUMPTION...) ...) BODY...) */
        if (!vis_pair(rest))
            scm_raise(V_FALSE, "with-assumptions: missing binding list");
        val_t clauses = vcar(rest);
        val_t body    = vcdr(rest);

        /* Save flags and apply new assumptions */
        val_t    saved_vars[32];
        uint32_t saved_flags[32];
        int nv = 0;
        val_t cl = clauses;
        while (vis_pair(cl) && nv < 32) {
            val_t clause = vcar(cl);
            if (!vis_pair(clause)) { cl = vcdr(cl); continue; }
            val_t var = eval(vcar(clause), env);
            if (!vis_symvar(var)) { cl = vcdr(cl); continue; }
            saved_vars[nv]  = var;
            saved_flags[nv] = as_symvar(var)->hdr.flags;
            val_t assumptions = vcdr(clause);
            while (vis_pair(assumptions)) {
                uint32_t flag = sx_assumption_flag(vcar(assumptions));
                if (flag) as_symvar(var)->hdr.flags |= flag;
                assumptions = vcdr(assumptions);
            }
            nv++;
            cl = vcdr(cl);
        }
        /* Issue #137/#195 follow-up (found by independent code review):
         * sx_simplify's own memoization cache is keyed only on rule/
         * algebra registration generation, not on SymVar assumption
         * flags -- but simplification results (e.g. sqrt(x^2) -> |x|
         * vs. x) also depend on those flags. Without invalidating here,
         * a node simplified before entering this form could be served
         * stale from cache inside the body, even though its variable's
         * assumptions just changed. Scoped per-variable (by NAME, since
         * that's how the rest of symbolic.c treats same-named SymVars
         * as the same logical variable) rather than a global bump. */
        for (int i = 0; i < nv; i++)
            sx_invalidate_simplify_cache_var(as_symvar(saved_vars[i])->name);

        val_t result = V_VOID;
        /* Restore the flags on every exit: normal, an exception (before it
         * is re-raised), or a continuation escape (#428). */
        AssumptionRestore ar = { saved_vars, saved_flags, nv };
        WindFrame *wf = wind_push_cleanup(restore_assumptions, &ar);
        ExnHandler h;
        h.prev = current_handler;
        h.saved_jit_depth = jit_depth_save();
        h.handler_proc = V_TRUE; CTL_LINK_HANDLER(h);   /* cleanup and re-raise */
        if (setjmp(h.jmp) == 0) {
            result = eval_body(body, env);
            CTL_UNLINK_HANDLER(h);
        } else {
            CTL_UNLINK_HANDLER(h);
            jit_depth_restore(h.saved_jit_depth);
            wind_pop_cleanup(wf);
            scm_raise_val(h.exn);
        }
        wind_pop_cleanup(wf);
        return result;
    }

    val_t op_val = vis_symbol(op) ? env_lookup(env, op) : eval(op, env);
    if (vis_syntax(op_val)) {
        /* Apply transformer. Save/set/restore syntax_rules.c's "current
         * env" thread-local around this call -- it's how sr_compile_fn
         * (itself invoked exactly like this, since "syntax-rules" is
         * this same kind of T_SYNTAX value) learns the environment a
         * (syntax-rules ...) expression is being evaluated in, to
         * capture as the resulting transformer's def_env. Save/restore
         * (not a bare one-way set) so nested macro expansion -- this
         * transformer's own output itself containing another macro use,
         * or a (syntax-rules ...) evaluated while already inside some
         * outer transformer's apply() -- doesn't leak the wrong env
         * into an unrelated later expansion once this call returns.
         * SCM_PROTECT, not a bare set/call/set, so a transformer that
         * raises (a malformed macro use, a procedural transformer's own
         * error) still restores the saved value before the exception
         * continues propagating -- otherwise a later, unrelated
         * (syntax-rules ...) evaluation in the same thread could pick up
         * this stale env instead of its own correct one. */
        val_t saved_sr_env = sr_get_current_env();
        sr_set_current_env(env);
        val_t transformed = V_VOID;
        /* On the wind list too, so a continuation escape out of the
         * transformer restores it (#433). */
        WindFrame *sr_wf = wind_push_cleanup(restore_sr_env, &saved_sr_env);
        ExnHandler sr_h;
        SCM_PROTECT(sr_h,
            transformed = sc_apply_transformer(as_syntax(op_val)->transformer, expr),
            { wind_pop_cleanup(sr_wf); scm_raise_val(sr_h.exn); });
        wind_pop_cleanup(sr_wf);
        expr = transformed; goto tail;
    }

    /* ---- Function application ---- */
    {
        val_t proc = vis_symbol(op) ? op_val : eval(op, env);

        /* Evaluate arguments directly into an array — no cons allocation.
         * Sized to the actual argument-expression count (list_length on
         * the still-unevaluated `rest`, which costs nothing extra to
         * compute), not a bare fixed 64-slot cap: the previous
         * `argc < 64` loop bound silently STOPPED EVALUATING expressions
         * past the 64th, so a >64-argument call not only truncated the
         * argument values but dropped the side effects of every later
         * argument expression entirely, with no error — worse than the
         * equivalent bug fixed in runtime.c's apply(), which just
         * mis-sized an already-evaluated array. Only reachable via the
         * tree-walker (`-l`/`load`, or library/define-library bodies,
         * which stay permanently tree-walked by design), not compiled
         * code.
         *
         * gc_alloc (GC-managed; never GC_MALLOC_ATOMIC — a val_t may be a
         * heap pointer) rather than malloc for the rare >64 case, and no
         * matching free() anywhere below: an earlier version of this fix
         * used malloc + a free() before every one of this block's many
         * exit points (several returns, a goto tail, a longjmp) — review
         * found several of those exits are reached by an ordinary raised
         * condition (a wrong-type/wrong-arity argument, arity mismatch in
         * env_bind_arr, etc.), which longjmps past the textually-later
         * free(), leaking the buffer on what is a completely mundane,
         * everyday error path, not a rare one (confirmed empirically:
         * ~190MB over 200k guard-wrapped iterations). GC allocation has
         * no such window — nothing needs to free it, so nothing can
         * forget to, on any exit path, present or future. */
        int argc_total = list_length(rest);
        val_t stack_arr[64];
        val_t *arr = (argc_total <= 64) ? stack_arr
                                         : (val_t *)gc_alloc((size_t)argc_total * sizeof(val_t));
        int argc = 0;
        for (val_t r = rest; vis_pair(r); r = vcdr(r))
            arr[argc++] = eval(vcar(r), env);

        if (vis_prim(proc)) {
            Primitive *prim = as_prim(proc);
            if (prim->min_args >= 0 && argc < prim->min_args)
                scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "%s: too few arguments (got %d, need %d)",
                          prim->name, argc, prim->min_args);
            if (prim->max_args >= 0 && argc > prim->max_args)
                scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "%s: too many arguments (got %d, max %d)",
                          prim->name, argc, prim->max_args);
            if (curry_profiling_level >= 3)
                profiling_record_prim(sym_intern_cstr(prim->name));
            return prim->fn(argc, arr, prim->ud);
        }

        if (vis_closure(proc)) {
            Closure *c = as_clos(proc);
            if (curry_profiling_level >= 2 && vis_symbol(c->name)) {
                /* Level 2+: sacrifice TCO for named closures to get wall-clock
                 * timing.  Skip when re-entering the same closure (self-tail-
                 * recursive loops) — otherwise the stack grows without bound. */
                static CURRY_THREAD_LOCAL val_t prof2_current = 0;
                if (proc != prof2_current) {
                    val_t saved = prof2_current;
                    prof2_current = proc;
                    val_t benv = env_bind_arr(vptr(c->env), c->params, argc, arr);
                    uint64_t t0 = profiling_now_ns();
                    val_t r = eval_body(c->body, benv);
                    profiling_record_timed(c->name, t0);
                    prof2_current = saved;
                    return r;
                }
            }
            if (curry_profiling_level >= 1 && vis_symbol(c->name))
                profiling_record_call_tco(c->name);
            env = env_bind_arr(vptr(c->env), c->params, argc, arr);
            val_t body = c->body;
            bool body_in_body = false;
            while (vis_pair(vcdr(body))) {
                val_t bform = vcar(body);
                if (is_definition(bform)) {
                    if (body_in_body)
                        scm_raise(V_FALSE, "internal definition after expression in body (R7RS violation)");
                } else { body_in_body = true; }
                eval(bform, env);
                body = vcdr(body);
            }
            expr = vcar(body); goto tail;
        }

        if (vis_cont(proc)) {
            Continuation *cont = as_cont(proc);
            cc_check_live(cont);
            /* Matches prim_values' own convention exactly: exactly one
             * value stays unboxed, 0 or 2+ values become a T_VALUES
             * object -- so (k) delivers zero values, same as (values). */
            cont->result = argc == 1 ? arr[0] : make_values_from_arr(argc, arr);
            /* Memory barrier: clang (ARM64 -O2) dead-store-eliminates the write
             * to cont->result because longjmp() is declared noreturn and the
             * store appears dead.  The barrier forces the write to memory so
             * eval_call_cc's volatile reload sees the correct value after longjmp. */
            __asm__ volatile("" ::: "memory");
            ctl_check("continuation call");
            wind_unwind_to((WindFrame *)cont->wind_top);
            cc_unwind_to(cont->frame_mark);
            longjmp(*(jmp_buf *)cont->jmpbuf, 1);
        }

        if (vis_param(proc)) {
            Parameter *p = as_param(proc);
            if (argc == 0) return p->init;
            val_t newval = arr[0];
            if (!vis_false(p->converter)) newval = apply(p->converter, make_pair(newval, V_NIL));
            gc_wb_slot(&p->init, newval);
            return V_VOID;
        }

        if (vis_traced(proc)) {
            return apply_arr(proc, argc, arr);
        }

        if (vis_bcclosure(proc)) {
            return apply_arr(proc, argc, arr);
        }

        if (vis_symfn(proc)) {
            /* Applying a symbolic function — create SX_APPLY node */
            return sx_make_apply(proc, argc, arr);
        }

        scm_raise_code(EC_NOT_A_PROCEDURE, "not a procedure: %s",
                  vis_symbol(op) ? sym_cstr(op) : "#<value>");
    }
}

