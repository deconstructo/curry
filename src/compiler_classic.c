/*
 * compiler_classic.c — the classic (pre-IR) special-form dispatcher.
 *
 * Split out of the old single-file compiler.c (pure code motion, no
 * behavior change -- see compiler.c's own header comment for the full
 * five-way split). Holds every classic compile_* special-form compiler,
 * classify_head (shared with ir_lower's own dispatch), and compile()/
 * compile_classic()/compile_seq() -- the top-level dispatcher, its
 * genuinely-IR-free reference-implementation variant (used by
 * compiler_ir_checks.c's differential self-checks), and the body/script
 * sequencer.
 *
 * Shared symbols (the real `Compiler` struct, foundation helpers defined in
 * compiler.c, the IR pipeline entry points defined in ir_lower.c/ir_emit.c)
 * are declared in compiler_internal.h.
 */

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <time.h>
#include <stdatomic.h>
#include <string.h>
#include <stdbool.h>

#include "compiler.h"
#include "compiler_internal.h"
#include "chunk.h"
#include "ir.h"
#include "opcode.h"
#include "value.h"
#include "object.h"
#include "symbol.h"
#include "gc.h"
#include "numeric.h"
#include "port.h"
#include "env.h"
#include "eval.h"
#include "vm.h"
#include "builtins.h"
#include "lang_registry.h"
#include "profiling.h"
#include "reader.h"
#include "record_type.h"
#include "syntax_case.h"
#include "expand/expand.h"
#include "sx_algebra.h"
#include "sx_pattern.h"
#include "curry_features.h"
#include "set.h"

/* Forces compile()'s own dispatch (specifically IR_OR_CLASSIC, below) to
 * always take the classic compile_X path, never ir_lower/ir_emit --
 * checked once per compile() call, so it applies to the WHOLE recursive
 * compile tree for as long as it's set, not just the top-level call.
 * That matters because compile_if/compile_let/etc. call compile()
 * itself (not some pluggable alternative) for their own subexpressions
 * -- a thread-local flag compile() checks at its own entry is what makes
 * "classic all the way down" achievable without duplicating compile()'s
 * entire dispatch switch a second time just to keep it classic-only
 * (which would also need to stay in sync with the real one forever).
 * Set/cleared by compile_classic (below), never anywhere else -- see its
 * own comment for why compiler_ir_self_check/compiler_ir_optimize_check
 * need this now that compile() itself routes through the IR. */
static CURRY_THREAD_LOCAL bool g_force_classic_compile = false;

COMPILE_NOINLINE static void compile_lambda(Compiler *parent, val_t params, val_t body,
                            const char *name, int line) {
    if (scm_list_length(body) < 0) {
        /* the caller of a named let armed these for the child compiler */
        g_compile_self_tail_name = V_FALSE; g_compile_self_tail_mutated = false;
        scm_raise(V_FALSE, "lambda: malformed body (not a proper list)");
    }
    Compiler *c = CURRY_NEW_SCRATCH(Compiler);  /* heap: a Compiler is ~20 KB; see #304 */
    init_compiler(c, parent, name);

    int arity = compile_params(c, params);
    c->chunk->arity = arity;
    begin_scope(c);  /* body scope: depth 1+, so compile_define uses OP_STORE_LOCAL */

    lambda_prescan(c, body, line);

    compile_seq(c, body, true, line);
    Chunk *ch = end_compiler(c);

    /* Preserve source AST and upvalue names for tiered JIT hot-swap. */
    GC_WB(ch, src_lambda, kw_cons(S_LAMBDA, scm_cons(params, body)));
    if (c->upval_count > 0) {
        GC_WB_PTR(ch, upval_names, (val_t *)gc_alloc((size_t)c->upval_count * sizeof(val_t)));
        for (int i = 0; i < c->upval_count; i++)
            gc_wb_slot(&ch->upval_names[i], c->upvals[i].name);
    }

    /* In parent: emit OP_CLOSURE followed by upvalue descriptors */
    emit_closure(parent, c, ch, line);
}

/* ── Special forms ───────────────────────────────────────────────────── */

COMPILE_NOINLINE static void compile_if(Compiler *c, val_t args, bool tail, int line) {
    require_arg_range(args, 2, 3, "if");
    val_t test  = vcar(args);  args = vcdr(args);
    val_t then  = vcar(args);  args = vcdr(args);
    val_t els   = vis_pair(args) ? vcar(args) : V_VOID;

    compile(c, test, false, line);
    int else_jmp = emit_jump(c, OP_JUMP_FALSE, line);

    compile(c, then, tail, line);
    int end_jmp  = emit_jump(c, OP_JUMP, line);

    patch_jump(c, else_jmp);
    compile(c, els, tail, line);
    patch_jump(c, end_jmp);
}

/* Store half of a define, minus the trailing "define returns void": the
 * computed value must already be on top of the stack. Factored out of
 * emit_define_store (below) so compile_define_values can call it once
 * per bound name without accumulating one OP_VOID per name -- only ONE
 * OP_VOID should represent the whole define-values form's return, not
 * one per variable. */
void emit_define_store_novoid(Compiler *c, val_t name, int line) {
    if (c->scope_depth == 0) {
        /* Top-level: DEF_GLOBAL */
        emit_constop(c, OP_DEF_GLOBAL, chunk_add_const(c->chunk, name), line);
    } else {
        /* Internal define: check if pre-declared local slot exists */
        int slot = resolve_local(c, name);
        if (slot >= 0 && c->locals[slot].depth < 0) {
            /* Initialise the pre-declared slot (#448: a box was made at the
             * reservation; closures made since may need fixing up) */
            c->locals[slot].depth = c->scope_depth;
            emit_init_store(c, slot, line);
        } else if (slot >= 0 && c->locals[slot].depth == c->scope_depth) {
            /* The name is already defined in this scope (#494): the second
             * define assigns it, as it does at top level. */
            emit_store(c, name, line);
        } else {
            /* No slot was reserved for this name: the define is not at the
             * start of a body (inside when, if, a do body, ...), which R7RS
             * does not allow (#497). */
            scm_raise(V_FALSE, "define: a definition must be at the start of a body, not here (%s)",
                      sym_cstr(name));
        }
    }
}

/* Emit the store half of a define: the computed value must already be on
 * top of the stack. Shared by compile_define (after compiling an ordinary
 * value expression) and compile_symbolic (after emitting hand-rolled,
 * lookup-hygienic call bytecode instead of a compilable AST value). */
void emit_define_store(Compiler *c, val_t name, int line) {
    emit_define_store_novoid(c, name, line);
    emit(c, OP_VOID, line);   /* define returns void */
}

COMPILE_NOINLINE static void compile_define(Compiler *c, val_t args, int line) {
    require_min_args(args, 1, "define");
    val_t target = vcar(args);
    val_t rest   = vcdr(args);

    val_t name;
    val_t value;

    if (vis_symbol(target)) {
        /* (define x expr) */
        name  = target;
        value = vis_pair(rest) ? vcar(rest) : V_VOID;
        compile(c, value, false, line);
    } else if (vis_pair(target)) {
        /* (define (f params...) body...) → lambda sugar */
        name = vcar(target);
        if (!vis_symbol(name)) scm_raise(V_FALSE, "define: the procedure name must be a symbol");
        val_t params = vcdr(target);
        compile_lambda(c, params, rest, as_sym(name)->data, line);
    } else {
        scm_raise(V_FALSE, "define: malformed form");
    }

    emit_define_store(c, name, line);
}

/* (define-values (var...) expr) — R7RS. Unlike `receive` (lowered by the
 * expander, expand/derived.c), this can't desugar to a call-with-values + consumer lambda: its
 * targets are bindings in the ENCLOSING scope, and a consumer lambda's
 * formals are a different, inner scope with no way to reach back out and
 * populate the outer scope's locals/globals via ordinary recompiled
 * Scheme source. Direct codegen instead: compile expr once, then peel
 * off one component at a time with OP_VALUES_REF (the read-side
 * counterpart to OP_VALUES; see its own comment in opcode.h) and store
 * each with the same global/local dispatch an ordinary define uses.
 *
 * A bare symbol (`(define-values all expr)`) or a dotted tail
 * (`(define-values (a . rest) expr)`) first turns expr into one that
 * gives the rest as one more value (#1010), below. */
COMPILE_NOINLINE static void compile_define_values(Compiler *c, val_t args, int line) {
    /* vcar/vcdr are unchecked casts (object.h) -- (define-values) with no
     * formals/expr at all makes `args` V_NIL, and vcar(V_NIL) dereferences
     * near-address 0xB, segfaulting the whole process rather than raising
     * a catchable compile error (independent code review, confirmed via
     * repro: `curry -e '(define-values)'` crashed before this guard). */
    if (!vis_pair(args))
        scm_raise(V_FALSE, "define-values: missing formals and expression");
    if (!vis_pair(vcdr(args)))
        scm_raise(V_FALSE, "define-values: missing expression");
    val_t vars = vcar(args);
    val_t expr = vcar(vcdr(args));

    int count = 0;
    for (val_t p = vars; vis_pair(p); p = vcdr(p)) {
        if (!vis_symbol(vcar(p)))
            scm_raise(V_FALSE, "define-values: expected a symbol in formals");
        /* OP_VALUES_REF's operand is a uint8_t component index (0-255,
         * matching every other single-byte opcode operand in this VM).
         * Past 256 formals, (uint8_t)i below would silently wrap --
         * v256 would overwrite v0's value, v257 v1's, etc., with no
         * error, just wrong bindings (independent security review).
         * Raise a clear compiler-limit error instead, mirroring
         * OP_VALUES_REF's one-byte index. */
        if (count >= 256)
            scm_raise(V_FALSE,
                "define-values: too many formals (compiler limit: max 256)");
        /* A name twice is an error (R7RS 5.3.3), as in let (#1003). At most
         * 256 names, so a scan is enough. */
        for (val_t q = vars; q != p; q = vcdr(q))
            if (vcar(q) == vcar(p))
                scm_raise(V_FALSE, "define-values: duplicate variable %s", sym_cstr(vcar(p)));
        count++;
    }
    val_t rest = vars;
    for (int i = 0; i < count; i++) rest = vcdr(rest);
    if (!vis_nil(rest)) {
        /* (a ... . r) or r (#1010): expr becomes
         *   (call-with-values (lambda () expr) (lambda (t ... . tr) (values t ... tr)))
         * and the names the proper list (a ... r), defined below as any
         * other: expr is evaluated before any name is defined. The
         * temporaries are uninterned and the heads generated, so nothing
         * the program binds can capture or hide them. */
        if (!vis_symbol(rest))
            scm_raise(V_FALSE, "define-values: the rest formal must be a symbol");
        for (val_t q = vars; vis_pair(q); q = vcdr(q))
            if (vcar(q) == rest)
                scm_raise(V_FALSE, "define-values: duplicate variable %s", sym_cstr(rest));
        /* the names and the rest are one call's arguments (max 255) */
        if (count >= 255)
            scm_raise(V_FALSE, "define-values: too many formals (compiler limit: 254 and a rest)");
        val_t rt = sym_make_uninterned("r", 1);
        __atomic_fetch_or(&as_sym(rt)->hdr.flags, SYM_RENAMED, __ATOMIC_RELAXED);
        val_t temps = rt, outs = scm_cons(rt, V_NIL), names = scm_cons(rest, V_NIL);
        val_t rev_vars = V_NIL;
        for (val_t q = vars; vis_pair(q); q = vcdr(q)) rev_vars = scm_cons(vcar(q), rev_vars);
        for (val_t q = rev_vars; vis_pair(q); q = vcdr(q)) {   /* last name first */
            val_t t = sym_make_uninterned("t", 1);
            __atomic_fetch_or(&as_sym(t)->hdr.flags, SYM_RENAMED, __ATOMIC_RELAXED);
            temps = scm_cons(t, temps);
            outs = scm_cons(t, outs);
            names = scm_cons(vcar(q), names);
        }
        val_t thunk = kw_cons(S_LAMBDA, scm_cons(V_NIL, scm_cons(expr, V_NIL)));
        val_t consumer = kw_cons(S_LAMBDA, scm_cons(temps, scm_cons(kw_cons(S_VALUES, outs), V_NIL)));
        expr = kw_cons(S_CALL_WITH_VALUES, scm_cons(thunk, scm_cons(consumer, V_NIL)));
        vars = names;
        count++;
    }

    compile(c, expr, false, line);

    if (count == 0) {
        emit(c, OP_POP, line);   /* evaluated for effect only, R7RS */
    } else {
        val_t p = vars;
        for (int i = 0; i < count; i++) {
            val_t name = vcar(p);
            bool  last = (i == count - 1);
            if (!last) emit(c, OP_DUP, line);
            emit_ab(c, OP_VALUES_REF, (uint8_t)i, line);
            emit_define_store_novoid(c, name, line);
            p = vcdr(p);
        }
    }
    emit(c, OP_VOID, line);   /* define-values returns void, like define */
}

/* (defined? sym) — R7RS-adjacent extension (see eval.c's own S_DEFINED_P
 * case). Special form so `sym` is never evaluated. Resolution is split
 * between compile time and runtime:
 *
 *   - A local or upvalue reference (resolve_local/resolve_upvalue) is
 *     lexically ALWAYS bound once compiled -- emit #t directly, no
 *     runtime check.
 *   - Otherwise, a genuine runtime check against TARGET_ENV/GLOBAL_ENV
 *     (OP_DEFINED_GLOBAL, opcode.h/vm.c), since a global can be defined
 *     or not across separately-compiled top-level forms.
 *
 * Documented divergence from eval.c's dynamic env_lookup_or_false check:
 * the tree-walker's defined? on a forward-referenced internal define
 * (letrec* semantics) reads #f before that define's own form has
 * executed, since env_define only happens at that point in sequential
 * execution. Compiled locals don't have an equivalent "not yet run"
 * runtime state to check -- once compile_lambda's prescan reserves a
 * local's slot, it's lexically real for the rest of that scope, same as
 * every other forward-declared internal define this compiler already
 * treats this way (e.g. mutual recursion). defined? on such a name
 * therefore reads #t as soon as it's in lexical scope, not only after
 * its own definition has run. This matches the ordinary/expected use of
 * defined? (checking whether some top-level/global binding exists) and
 * diverges only on the edge case of asking whether a not-yet-reached
 * internal define has run yet -- not tracked, since the VM has no
 * per-slot "assigned yet" bit today. */
COMPILE_NOINLINE static void compile_defined_p(Compiler *c, val_t args, int line) {
    if (!vis_pair(args) || !vis_symbol(vcar(args)))
        scm_raise(V_FALSE, "defined?: expected a symbol");
    val_t sym = vcar(args);
    /* is_upvalue_reachable, not resolve_upvalue: a boolean query has no
     * business registering a real (otherwise unused) upvalue capture as
     * a side effect -- see that function's own comment. */
    if (resolve_local(c, sym) >= 0 || is_upvalue_reachable(c, sym)) {
        emit(c, OP_TRUE, line);
        return;
    }
    int ci = chunk_add_const(c->chunk, sym);
    emit_constop(c, OP_DEFINED_GLOBAL, ci, line);
}

/* (define-record-type name ctor-form pred field-spec...) — R7RS, or
 * (define-record-type name (fields ...) ...) — R6RS. record_type_build_spec
 * (shared with eval.c's tree-walker case, still needed for library bodies)
 * builds the RTD and every (name params body) triple that needs binding;
 * compile each as an ordinary define so the usual local/global/upvalue
 * machinery in compile_define applies — including the letrec* semantics
 * from this function's pre-declared locals when used inside a lambda body.
 *
 * Passes a gensym'd local/global name as record_type_build_spec's rtd_ref,
 * rather than V_FALSE (which would embed the built RTD as a quoted
 * constant independently in each of the ctor/pred/accessor/mutator
 * closures — safe in memory, but each gets serialized to a .scc file as an
 * independent copy and reconstructed into a non-eq? object on load,
 * breaking %record-pred?'s pointer-equality check; found by testing: a
 * cache-hit run of a script using define-record-type failed its own
 * predicate). Emitting (define <gensym> (%make-record-type 'name
 * 'field-names)) once, ahead of the bindings, and having every binding
 * reference that single shared variable instead keeps identity correct
 * within one execution (fresh or replayed from cache) without embedding
 * the RTD as a constant at all.
 *
 * The gensym'd variable itself is NOT covered by compile_lambda's prescan
 * (which only reserves slots for the record's real, user-visible bindings)
 * — so, when local, its own local slot is reserved right here, immediately
 * before compiling its value, rather than relying on compile_define's
 * "New local" fallback (add a slot, store into it, immediately followed by
 * emit_define_store's trailing OP_VOID). That fallback silently corrupts
 * the slot when nothing reserved it ahead of time: OP_STORE_LOCAL writes
 * to a frame-relative position that, at that exact moment, coincides with
 * the current stack top, and the very next instruction — the trailing
 * OP_VOID — pushes onto that same now-freed position, overwriting the
 * value that was just stored (the same bug found and fixed for `symbolic`,
 * confirmed by re-deriving OP_STORE_LOCAL's frame-relative semantics in
 * vm.c). Reserving first (add_local + a placeholder OP_VOID, mirroring
 * what a prescan reservation does) separates the reserved slot from the
 * position the trailing OP_VOID lands at, avoiding the collision — done
 * inline here rather than by extending the prescan, since the gensym only
 * needs to be unique within this one function call, not coordinated across
 * two separate passes over the body. */
COMPILE_NOINLINE static void compile_define_record_type(Compiler *c, val_t rest, int line) {
    val_t rtd_ref = record_type_fresh_ref();

    RecordTypeSpec spec;
    record_type_build_spec(rest, rtd_ref, &spec);

    RecordType *rtd = as_rtd(spec.rtd_val);
    val_t field_names = V_NIL;
    for (int i = (int)rtd->nfields - 1; i >= 0; i--)
        field_names = scm_cons(rtd->field_names[i], field_names);
    /* #542: a child type passes its parent's descriptor, which is the
     * variable the parent's own define-record-type bound to its name. */
    val_t make_rtd_args = vis_false(spec.parent) ? V_NIL : scm_cons(spec.parent, V_NIL);
    val_t make_rtd_call = kw_cons(sym_intern_cstr("%make-record-type"),
        scm_cons(kw_cons(S_QUOTE, scm_cons(rtd->name, V_NIL)),
         scm_cons(kw_cons(S_QUOTE, scm_cons(field_names, V_NIL)), make_rtd_args)));

    if (c->scope_depth > 0) {
        add_local(c, rtd_ref);
        c->locals[c->local_count - 1].depth = -1; /* uninitialised */
        emit(c, OP_VOID, line); /* reserve stack slot */
    }
    compile_define(c, scm_cons(rtd_ref, scm_cons(make_rtd_call, V_NIL)), line);

    for (int i = 0; i < spec.count; i++) {
        emit(c, OP_POP, line); /* discard the previous binding's OP_VOID */
        if (spec.bindings[i].role == RTD_ROLE_TYPENAME) {
            /* (define <name> <rtd>): nothing to stash on the descriptor */
            compile_define(c, scm_cons(spec.bindings[i].name,
                                       scm_cons(rtd_ref, V_NIL)), line);
            continue;
        }
        val_t lam = kw_cons(S_LAMBDA,
                     scm_cons(spec.bindings[i].params, spec.bindings[i].body));
        val_t def_args = scm_cons(spec.bindings[i].name, scm_cons(lam, V_NIL));
        compile_define(c, def_args, line);

        /* Stash this binding's freshly-defined closure back onto the
         * RUNTIME RTD (referenced via rtd_ref, not the compile-time-only
         * `rtd` above -- that one only exists to extract name/nfields/
         * field_names for the %make-record-type call emitted earlier and
         * is never itself the object %make-record-type builds at
         * runtime) so record-type-constructor/-predicate/-accessors/
         * -mutators can retrieve it later (SRFI-279's rtd-properties). */
        val_t stash_call;
        switch (spec.bindings[i].role) {
            case RTD_ROLE_CONSTRUCTOR:
                stash_call = kw_cons(sym_intern_cstr("%rtd-set-constructor!"),
                    scm_cons(rtd_ref, scm_cons(spec.bindings[i].name, V_NIL)));
                break;
            case RTD_ROLE_PREDICATE:
                stash_call = kw_cons(sym_intern_cstr("%rtd-set-predicate!"),
                    scm_cons(rtd_ref, scm_cons(spec.bindings[i].name, V_NIL)));
                break;
            case RTD_ROLE_ACCESSOR:
                stash_call = kw_cons(sym_intern_cstr("%rtd-set-accessor!"),
                    scm_cons(rtd_ref, scm_cons(vfix((intptr_t)spec.bindings[i].field_index),
                        scm_cons(spec.bindings[i].name, V_NIL))));
                break;
            case RTD_ROLE_MUTATOR:
                stash_call = kw_cons(sym_intern_cstr("%rtd-set-mutator!"),
                    scm_cons(rtd_ref, scm_cons(vfix((intptr_t)spec.bindings[i].field_index),
                        scm_cons(spec.bindings[i].name, V_NIL))));
                break;
            default:
                stash_call = V_VOID;
                break;
        }
        emit(c, OP_POP, line); /* discard this binding's own OP_VOID */
        compile(c, stash_call, false, line);
    }
}

/* (symbolic x y z ...) — bind each name as a fresh symbolic unknown.
 * Unlike define-syntax's transformer, sym-var produces an ordinary RUNTIME
 * value (a SymVar), not a compile-time macro, so this needs no
 * compile_time_eval — it's a plain (sym-var 'name) call per name, using
 * emit_define_store for the same local/global store logic compile_define
 * uses, exactly like define-record-type's bindings.
 *
 * The call to sym-var is emitted by hand — OP_LOAD_GLOBAL for the symbol
 * `sym-var`, bypassing the local/upvalue checks emit_load would otherwise
 * do — rather than compiling an ordinary AST call form referencing the
 * symbol `sym-var`. This isn't optional: a local variable literally named
 * sym-var would otherwise shadow the primitive and silently change what
 * `symbolic` does (found by review — `(let ((sym-var ...)) (symbolic a)
 * a)` returned the shadowing lambda's result instead of a SymVar). The
 * tree-walker's S_SYMBOLIC case never had this hazard: it calls
 * sx_make_var(name) directly in C, never through a Scheme-level binding.
 *
 * An earlier version of this fix instead embedded the ALREADY-RESOLVED
 * sym-var Primitive value directly as a bytecode constant (compile-time
 * env_lookup_or_false, then quote the result). That's wrong for a
 * different reason: a Primitive closes over a C function pointer, which
 * cannot be serialized into a .scc file — confirmed by testing, it
 * segfaults even on a single fresh (non-cached) run, since the
 * script-execution loop unconditionally writes a .scc cache after
 * compiling each top-level form. OP_LOAD_GLOBAL only embeds the SYMBOL
 * `sym-var` (always plain, serializable data) and looks it up in
 * GLOBAL_ENV fresh at runtime — hygienic (bypasses local shadowing) without
 * embedding a non-serializable object, and it still calls sym-var fresh
 * each time this code executes (not caching/sharing sym-var's RESULT,
 * which would incorrectly share one SymVar across repeated calls to an
 * enclosing function — a different, worse bug avoided by construction). */
COMPILE_NOINLINE static void compile_symbolic(Compiler *c, val_t rest, int line) {
    val_t sym_var_sym = sym_intern_cstr("%sym-var");   /* #526: core, not the importer's */
    bool first = true;
    for (val_t p = rest; vis_pair(p); p = vcdr(p)) {
        val_t name = vcar(p);
        if (!vis_symbol(name)) {
            scm_raise(V_FALSE, "symbolic: expected a symbol, got a non-symbol");
        }
        if (!first) emit(c, OP_POP, line); /* discard previous intermediate OP_VOID */
        emit_constop(c, OP_LOAD_GLOBAL, chunk_add_const(c->chunk, sym_var_sym), line);
        emit_const(c, name, line);
        emit_ab(c, OP_CALL, 1, line);
        emit_define_store(c, name, line);
        first = false;
    }
    if (first) emit(c, OP_VOID, line); /* (symbolic) with no names */
}

/* Compile expr as an independent, parent-less top-level unit and run it
 * immediately — used to evaluate macro-transformer expressions
 * (define-syntax/let-syntax/letrec-syntax) at compile time.  Having no
 * parent Compiler means expr cannot resolve an enclosing lambda's locals or
 * upvalues as compiler-tracked variables; it can only see GLOBAL_ENV,
 * exactly like top-level define-syntax always could.  That's not a new
 * restriction: a transformer-constructing expression referencing a
 * not-yet-computed runtime-only local is meaningless anyway, since macro
 * expansion happens at compile time, before the enclosing function has ever
 * run.  compiler_compile()/vm_run() are already invoked reentrantly
 * elsewhere (e.g. apply() during use-site macro expansion below can itself
 * trigger vm_run for a compiled transformer), so nesting them here follows
 * an established pattern rather than introducing a new one — but that
 * pattern requires pushing the closure as the callee before vm_run (see
 * vm_eval's own comment in vm.c): pop_frame's return path assumes a pushed
 * callee+args below the frame, so a reentrant vm_run entered without one
 * (e.g. this call firing while the debugger's `,debug`/`p` command has
 * vm_run paused mid-frame) would corrupt the suspended frame's stack by one
 * slot. Top-level (non-reentrant) callers wouldn't have noticed, since
 * frame_count == 0 takes pop_frame's full-reset path instead.
 *
 * Exception-safe: a transformer expression that raises during compilation
 * or evaluation (a bad syntax-rules form, an unbound reference, etc.)
 * longjmps out of this function. SCM_PROTECT restores the VM state and JIT
 * call depth, then this re-raises the same exception so normal error
 * reporting (REPL, guard, etc.) is unaffected. */
val_t compile_time_eval(val_t expr) {
    val_t replayed;
    if (box_cte_replay(expr, &replayed)) return replayed;   /* a later pass of a boxed compile */
    if (expand_take_transformer(expr, &replayed)) {   /* the new expander evaluated it (2c) */
        box_cte_record(expr, replayed);
        return replayed;
    }
    ExnHandler h;
    val_t result = V_VOID;
    bool  raised = false;
    SCM_PROTECT(h, {
        val_t cl_val  = compiler_compile_unexpanded(expr);
        BcClosure *cl = as_bcclosure(cl_val);
        vm_push(cl_val);
        result = vm_run(cl, 0);
    }, {
        raised = true;
    });
    if (raised) scm_raise_val(h.exn);
    box_cte_record(expr, result);
    return result;
}


/* The irritants of a macro-expansion error, as data the .scc cache can store:
 * a symbol, string, number, character, boolean, nil, or a pair or vector of
 * those is kept; anything else (a procedure, a port, a hash table, ...) is
 * replaced by its printed form, a string. Deeper than 64 levels, or past 4096
 * nodes in all, the rest is cut off with the string "...". */
static val_t deferred_cstr(const char *text) {
    uint32_t len = (uint32_t)strlen(text);
    String *str = (String *)gc_alloc_atomic(sizeof(String) + len + 1);
    str->hdr.type = T_STRING; str->hdr.flags = 0;
    str->ilen = len; str->hash = 0; str->orig_cap = len; str->ext = NULL;
    memcpy(str->data, text, len + 1);
    return vptr(str);
}

static val_t deferred_plain_data(val_t v, int depth) {
    static CURRY_THREAD_LOCAL int nodes;
    if (depth == 0) nodes = 0;
    if (depth > 64 || ++nodes > 4096) return deferred_cstr("...");
    if (!vis_ptr(v)) return v;
    switch (vtype(v)) {
    case T_SYMBOL: case T_STRING: case T_FLONUM: case T_BIGNUM: case T_RATIONAL:
    case T_COMPLEX:
        return v;
    case T_PAIR: {
        /* Walk the spine in a loop and sanitize each car. */
        val_t items = V_NIL, t = v;
        for (; vis_pair(t); t = vcdr(t)) {
            if (nodes > 4096) break;
            items = scm_cons(deferred_plain_data(vcar(t), depth + 1), items);
        }
        val_t out = vis_pair(t) ? deferred_cstr("...") : deferred_plain_data(t, depth + 1);
        for (; vis_pair(items); items = vcdr(items)) out = scm_cons(vcar(items), out);
        return out;
    }
    case T_VECTOR: {
        Vector *vec = as_vec(v);
        Vector *nv = CURRY_NEW_FLEX(Vector, vec->len);
        nv->hdr.type = T_VECTOR; nv->hdr.flags = 0; nv->len = vec->len;
        for (uint32_t i = 0; i < vec->len; i++)
            gc_wb_slot(&nv->data[i], deferred_plain_data(vec->data[i], depth + 1));
        return vptr(nv);
    }
    default: {
        val_t port = port_open_output_string();
        scm_write_shared(v, port);
        return port_get_output_string(port);
    }
    }
}

/* A failed macro expansion, deferred to run time, so that a guard around
 * the use catches it: the form that raises exn. An error object cannot go
 * into the constant pool as it is: the .scc cache cannot store one (it
 * printed "constant of type 26 ... (not written)" and skipped the cache,
 * issue #380). Its message, irritants, kind and code go as plain data and
 * %raise-deferred-error rebuilds it. Any other raised value is quoted. */
val_t compiler_deferred_raise(val_t exn_val) {
    if (vis_error(exn_val)) {
        ErrorObj *eo = as_err(exn_val);
        val_t desc = scm_cons(eo->message,
                       scm_cons(deferred_plain_data(eo->irritants, 0),
                         scm_cons(eo->kind, scm_cons(eo->code, V_NIL))));
        return kw_cons(sym_intern_cstr("%raise-deferred-error"),
                       scm_cons(kw_cons(S_QUOTE, scm_cons(desc, V_NIL)), V_NIL));
    }
    return kw_cons(sym_intern_cstr("%raise"),   /* #526 */
                   scm_cons(kw_cons(S_QUOTE, scm_cons(exn_val, V_NIL)), V_NIL));
}
/* (define-syntax name transformer) at the top level, as the expander gives
 * it: a body's define-syntax and let-syntax leave nothing for the
 * compiler, since the expander expands every use. The transformer is the
 * parsed syntax-rules macro (a quoted XCPTR_MACRO), an expression the
 * expander evaluated already (expand_take_transformer, through
 * compile_time_eval), or a macro's name for an alias (transformer_value).
 *
 * The macro is defined now, in the environment the code is compiled for (a
 * library's own when its body is compiled, #257), so a later form compiled
 * in the same run sees it; and the code defines it again when it runs, so
 * a run from the .scc cache has it too. That second definition evaluates
 * the transformer expression again, except in the process that compiled
 * the code (#987: a token recorded now), so its side effects run once. */
COMPILE_NOINLINE static void compile_define_syntax(Compiler *c, val_t args, int line) {
    /* Only a top-level define-syntax reaches here: the expander leaves
     * nothing of a body's. It may still be inside a form the compiler
     * makes a lambda of, (delay (begin (define-syntax m ...) (m))) say,
     * so scope_depth is not 0: it is a top-level macro all the same, as
     * the expander bound it. */
    require_min_args(args, 2, "define-syntax");
    val_t name     = vcar(args);
    val_t xfm_expr = vcar(vcdr(args));
    val_t transformer = transformer_value(c, xfm_expr);

    /* #557: a program's or library's own macro named like a form that a
     * definition may take over (when, receive, case-lambda, ...) is that
     * macro from here on, as a define of the name is a variable */
    compiler_note_defined_name(c->chunk->target_env, name);
    val_t def_env = c->chunk->target_env != V_VOID ? c->chunk->target_env : GLOBAL_ENV;
    Syntax *syn = CURRY_NEW(Syntax);
    syn->hdr.type = T_SYNTAX; syn->hdr.flags = 0;
    syn->transformer = transformer;
    env_define(def_env, name, vptr(syn));

    val_t token = scm_cons(name, V_NIL);
    syntax_token_record(token);
    /* #526: in a library (or another non-global frame) %define-syntax-in!,
     * which a library with no imports reaches through the core fallback
     * and which refuses GLOBAL_ENV; %define-syntax! is not on that list. */
    bool in_global = c->chunk->target_env == V_VOID || c->chunk->target_env == GLOBAL_ENV;
    val_t call = scm_cons(sym_intern_cstr(in_global ? "%define-syntax!" : "%define-syntax-in!"),
                  scm_cons(kw_cons(S_QUOTE, scm_cons(name, V_NIL)),
                   scm_cons(xfm_expr,
                    scm_cons(kw_cons(S_QUOTE, scm_cons(c->chunk->target_env, V_NIL)), V_NIL))));
    /* (if (%syntax-not-compiled-here? 'token) call) */
    call = kw_cons(S_IF, scm_cons(scm_cons(sym_intern_cstr("%syntax-not-compiled-here?"),
                                           scm_cons(kw_cons(S_QUOTE, scm_cons(token, V_NIL)), V_NIL)),
                                  scm_cons(call, V_NIL)));
    compile_seq(c, scm_cons(call, V_NIL), false, line);
}

COMPILE_NOINLINE static void compile_set(Compiler *c, val_t args, int line) {
    require_min_args(args, 2, "set!");
    val_t name = vcar(args);
    if (!vis_symbol(name) && !vis_pair(name))
        scm_raise(V_FALSE, "set!: the variable must be a symbol");
    val_t expr = vcar(vcdr(args));
    compile(c, expr, false, line);
    emit_store(c, name, line);
    emit(c, OP_VOID, line);
}

COMPILE_NOINLINE static void compile_begin(Compiler *c, val_t body, bool tail, int line) {
    if (vis_nil(body)) { emit(c, OP_VOID, line); return; }
    compile_seq(c, body, tail, line);
}

/* What (include ...) compiles once a file's forms are read: them, in place, as
 * a (begin ...). It runs while the including file's directory context is the
 * included file's own, so an include inside it is found from there. */
typedef struct { Compiler *c; bool tail; int line; } IncludeCompile;
static volatile bool g_included_file = false;
bool compiler_included_file(void) { return g_included_file; }
void compiler_note_included_file(void) { g_included_file = true; }
static void include_compile_forms(void *ud, val_t forms) {
    IncludeCompile *ic = ud;
    compile_begin(ic->c, forms, ic->tail, ic->line);
}

COMPILE_NOINLINE static void compile_and(Compiler *c, val_t args, bool tail, int line) {
    if (vis_nil(args)) { emit(c, OP_TRUE, line); return; }

    int patches[MAX_LOCALS]; int np = 0;
    while (vis_pair(args)) {
        val_t next = vcdr(args);
        bool last  = vis_nil(next);
        compile(c, vcar(args), last && tail, line);
        if (!last) {
            patches[np++] = emit_jump(c, OP_JUMP_FALSE, line);
        }
        args = next;
    }
    /* All true: fall through with the last value on stack */
    int end = emit_jump(c, OP_JUMP, line);
    /* Patch all short-circuit points to emit #f */
    int false_pos = chunk_pos(c->chunk);
    emit(c, OP_FALSE, line);
    patch_jump(c, end);
    /* Patch all OP_JUMP_FALSE to false_pos */
    for (int i = 0; i < np; i++)
        chunk_patch16(c->chunk, patches[i], (uint16_t)false_pos);
}

COMPILE_NOINLINE static void compile_or(Compiler *c, val_t args, bool tail, int line) {
    if (vis_nil(args)) { emit(c, OP_FALSE, line); return; }

    int patches[MAX_LOCALS]; int np = 0;
    while (vis_pair(args)) {
        val_t next = vcdr(args);
        bool last  = vis_nil(next);
        /* the last operand is in a tail context (R7RS 3.5), as for and */
        compile(c, vcar(args), last && tail, line);
        if (!last) {
            emit(c, OP_DUP, line);
            patches[np++] = emit_jump(c, OP_JUMP_TRUE, line);
            emit(c, OP_POP, line);
        }
        args = next;
    }
    /* Fall through: last value is the result */
    int end = chunk_pos(c->chunk);
    (void)end;
    for (int i = 0; i < np; i++)
        patch_jump(c, patches[i]);
}

/* Conservative textual scan: does `expr` (or anything nested inside it,
 * except inside a (quote ...) subform) contain (set! name ...) anywhere?
 * Deliberately ignores lexical shadowing -- a false positive (an inner
 * binding that happens to share `name` but isn't really the same
 * variable) only costs a missed optimization. The expander has expanded
 * every macro use before the compiler sees the body, so a set! a macro
 * produced is written out here. (Before it, a macro use was a separate,
 * unconditional bail-out: a plain textual
 * scan of the RAW body can only ever see set! forms written literally in
 * source -- it is blind to a macro that itself EXPANDS to (set! name
 * ...), since expansion happens later, during compile(). A named-let
 * loop whose body used a macro that expanded to `(set! loop other-fn)`
 * previously still got OP_SELF_TAIL_CALL (the scan found no literal
 * set!), so the compiler kept trusting "this call always means myself"
 * even after the loop variable was reassigned to something else --
 * confirmed: the loop silently kept calling the stale closure instead of
 * the reassigned one. Rather than expanding every macro here just to
 * scan the result (duplicating compile()'s own expansion machinery), any
 * macro use anywhere in the body unconditionally disables the
 * optimization -- correct by construction (no expansion result can ever
 * need scanning if the whole body already bails out), at the cost of
 * also declining the optimization for named-let loops that happen to use
 * some unrelated macro that doesn't touch the loop variable at all. That
 * tradeoff is deliberate: only a hard NO is guaranteed to never regress
 * to a wrong answer as new macros get written.
 *
 * It does not descend into quote. */
static bool expr_mentions_set_target(Compiler *c, val_t expr, val_t name) {
    check_c_stack_depth("compile");
    if (!vis_pair(expr)) return false;
    val_t raw_head = vcar(expr);
    val_t head = vis_symbol(raw_head) ? form_keyword(c, expr) : raw_head;
    if (head == S_QUOTE) return false;
    if (head == S_SET && vis_pair(vcdr(expr)) && vcar(vcdr(expr)) == name)
        return true;
    for (val_t p = expr; vis_pair(p); p = vcdr(p))
        if (expr_mentions_set_target(c, vcar(p), name)) return true;
    return false;
}

bool body_mentions_set_target(Compiler *c, val_t body, val_t name) {
    for (val_t p = body; vis_pair(p); p = vcdr(p))
        if (expr_mentions_set_target(c, vcar(p), name)) return true;
    return false;
}


COMPILE_NOINLINE static void compile_let(Compiler *c, val_t args, bool tail, int line) {
    require_min_args(args, 1, "let");
    val_t bindings = vcar(args);
    val_t body     = vcdr(args);

    /* Named let: (let loop ((x v) ...) body)
       Semantics: letrec ((loop (lambda (x ...) body))) (loop v ...)

       Compiled as an outer wrapper (arity = argc, one param per loop
       variable) to isolate the loop's frame:
         parent (c): compile each init value; OP_CLOSURE outer-wrapper;
                     OP_CALL/OP_TAIL_CALL argc
         outer-wrapper:
           params 0..argc-1 = the loop variables (ordinary arguments,
             already-computed values received from the parent's call --
             ISSUE #120: an earlier version of this instead had outer
             itself both hold loop_name's slot AND compile the init
             expressions, at zero arity, computing/receiving them
             internally rather than as call arguments -- which meant
             loop_name was already a valid local (add_local'd before
             compiling the inits) *while compiling* each init
             expression, and by the time the inits actually RAN (after
             OP_STORE_LOCAL had already written the real closure into
             that slot), any init referencing loop_name saw the fully-
             constructed closure instead of R7RS's mandated "loop_name
             is not yet bound while evaluating its own inits, which run
             in the ENCLOSING scope". Moving init compilation to run
             in `c` (this function's own parameter, the true enclosing
             scope) instead of `outer` fixes this outright, mirroring
             exactly how the plain (non-named) let branch a few lines
             below already computes its own args in `c` before calling
             into a freshly compiled lambda.
           slot argc = loop_name (void initially, then the closure)
           push void placeholder
           push OP_CLOSURE for loop (captures slot argc as upvalue)
           OP_STORE_LOCAL argc      ; slot argc = closure
           OP_LOAD_LOCAL argc       ; push closure as callee
           OP_LOAD_LOCAL 0..argc-1  ; forward outer's own params as args
           OP_TAIL_CALL argc        ; jump into the loop */
    if (vis_symbol(bindings)) {
        val_t loop_name = bindings;
        require_min_args(body, 1, "let");  /* named-let's own bindings list */
        bindings = vcar(body);
        body     = vcdr(body);

        int argc = 0;
        val_t b = bindings;
        while (vis_pair(b) && argc <= MAX_CALL_ARGS) { argc++; b = vcdr(b); }   /* #546 */
        check_call_argc(argc);

        /* Validates every binding before either loop below destructures
         * it -- see ir_lower_let's identical comment (issue #124). Not
         * reachable from ordinary compilation today (classify_head's
         * S_LET dispatch always routes through ir_lower's own IR path,
         * which has the analogous fix; this function only runs via the
         * test-only g_force_classic_compile switch), but fixed anyway
         * since it's the same shape and the same one-line idiom. */
        for (val_t b2 = bindings; vis_pair(b2); b2 = vcdr(b2))
            require_min_args(vcar(b2), 2, "let");

        /* Build forward-order params list */
        val_t params = V_NIL;
        b = bindings;
        while (vis_pair(b)) { params = scm_cons(vcar(vcar(b)), params); b = vcdr(b); }
        val_t fwd = V_NIL;
        while (vis_pair(params)) { fwd = scm_cons(vcar(params), fwd); params = vcdr(params); }

        /* Outer wrapper, now with arity = argc instead of 0 */
        Compiler *outer = CURRY_NEW_SCRATCH(Compiler);  /* heap, see compile_lambda / #304 */
        init_compiler(outer, c, as_sym(loop_name)->data);
        /* Its params are forwarded raw, see below, so they get no box; the
         * loop name gets one if the body set!s it (gap G2/G3, flat closures;
         * same as ir_emit.c). */
        outer->no_box = true;
        /* Slots 0..argc-1 = the loop variables, matching an ordinary
         * function's own param-binding convention exactly (same helper
         * compile_lambda itself uses). */
        outer->chunk->arity = compile_params(outer, fwd);
        outer->no_box = false;

        /* One more slot (argc) = loop_name's own self-reference
         * placeholder, captured as an upvalue by the inner recursive
         * lambda below -- unchanged from before, just moved from slot 0
         * to slot argc now that the params occupy 0..argc-1. */
        add_local(outer, loop_name);
        mark_initialised(outer);
        outer->locals[argc].pending_init = true;   /* until the loop closure is stored */
        emit(outer, OP_VOID, line);
        box_bind(outer, argc);

        /* Inner loop lambda; loop_name resolves as upvalue from outer's
         * slot argc. Arm the self-tail-call thread-local so a tail-
         * position call to loop_name within this exact body compiles to
         * OP_SELF_TAIL_CALL instead of the ordinary upvalue-load-then-
         * call sequence -- see Compiler::self_tail_name's comment and
         * compile_call. The set!-scan runs over the RAW (uncompiled)
         * body once, up front, so every self-tail-call site compiled
         * anywhere in this body consistently sees the same answer
         * regardless of where in the body a set! to loop_name might
         * textually appear relative to a given tail call. */
        g_compile_self_tail_name    = loop_name;
        g_compile_self_tail_mutated = body_mentions_set_target(c, body, loop_name);
        compile_lambda(outer, fwd, body, as_sym(loop_name)->data, line);
        emit_init_store(outer, argc, line);  /* store closure → slot argc */
        emit_slot_load(outer, argc, line);   /* callee */
        for (int i = 0; i < argc; i++)
            emit_ab(outer, OP_LOAD_LOCAL, (uint8_t)i, line);  /* forward outer's own params as args */
        emit_ab(outer, OP_TAIL_CALL, (uint8_t)argc, line);
        Chunk *och = end_compiler(outer);
        emit_closure(c, outer, och, line);
        /* Compile each init value in c's OWN scope -- the true
         * enclosing environment R7RS mandates -- rather than outer's,
         * pushed after the callee exactly like the plain-let branch
         * below does for its own lambda's call args. See issue #120. */
        b = bindings;
        while (vis_pair(b)) {
            compile(c, vcar(vcdr(vcar(b))), false, line);
            b = vcdr(b);
        }
        emit_ab(c, tail ? OP_TAIL_CALL : OP_CALL, (uint8_t)argc, line);
        return;
    }

    /* Plain let: compile as ((lambda (x y ...) body) v_x v_y ...)
       The lambda creates a fresh frame, so slot 0 = first init arg
       regardless of what else is on the caller's stack. */
    {
        /* Validates every binding before either loop below destructures
         * it -- see this function's own named-let branch above (issue
         * #124); same non-reachability caveat applies. */
        for (val_t b2 = bindings; vis_pair(b2); b2 = vcdr(b2))
            require_min_args(vcar(b2), 2, "let");

        /* Build params list in forward order */
        val_t params = V_NIL;
        int argc = 0;
        val_t b = bindings;
        while (vis_pair(b) && argc <= MAX_CALL_ARGS) { params = scm_cons(vcar(vcar(b)), params); argc++; b = vcdr(b); }   /* #546 */
        check_call_argc(argc);
        val_t fwd = V_NIL;
        while (vis_pair(params)) { fwd = scm_cons(vcar(params), fwd); params = vcdr(params); }

        /* Closure pushed first (callee), then init values.  Named with the
           enclosing chunk's name: a let frame is still lexically "in" it,
           which is what a backtrace should say. */
        compile_lambda(c, fwd, body, c->name, line);
        b = bindings;
        while (vis_pair(b)) {
            compile(c, vcar(vcdr(vcar(b))), false, line);
            b = vcdr(b);
        }
        emit_ab(c, tail ? OP_TAIL_CALL : OP_CALL, (uint8_t)argc, line);
    }
}

COMPILE_NOINLINE static void compile_letrec(Compiler *c, val_t args, bool tail, int line) {
    require_min_args(args, 1, "letrec");
    val_t bindings = vcar(args);
    val_t body     = vcdr(args);

    /* Wrap in a zero-arg lambda to get a clean frame, so slot 0 = first
       letrec binding regardless of what is already on the caller's stack. */
    Compiler *lc = CURRY_NEW_SCRATCH(Compiler);  /* heap, see compile_lambda / #304 */
    init_compiler(lc, c, "<letrec>");
    lc->chunk->arity = 0;

    begin_scope(lc);

    /* Count bindings */
    int nb = 0;
    val_t bcount = bindings;
    while (vis_pair(bcount)) { nb++; bcount = vcdr(bcount); }

    /* See compile_let's identical comment (issue #124); same
     * non-reachability caveat. */
    for (val_t b0 = bindings; vis_pair(b0); b0 = vcdr(b0))
        require_min_args(vcar(b0), 2, "letrec");

    /* Pre-declare all locals with void placeholders */
    val_t b = bindings;
    while (vis_pair(b)) {
        val_t name = vcar(vcar(b));
        add_local(lc, name);
        lc->locals[lc->local_count - 1].depth = -1;   /* uninitialised until its init has run (#752) */
        lc->locals[lc->local_count - 1].pending_init = true;
        emit(lc, OP_VOID, line);
        box_bind(lc, lc->local_count - 1);   /* as a body define (prescan_reserve) */
        b = vcdr(b);
    }

    int base_slot = lc->local_count - nb;

    /* Compile and store each init (they can reference each other via upvalues) */
    b = bindings;
    int i = 0;
    while (vis_pair(b)) {
        val_t init = vcar(vcdr(vcar(b)));
        compile(lc, init, false, line);
        emit_init_store(lc, base_slot + i, line);
        lc->locals[base_slot + i].depth = lc->scope_depth;   /* initialised */
        b = vcdr(b); i++;
    }

    compile_seq(lc, body, true, line);
    end_scope(lc, line);

    Chunk *lch = end_compiler(lc);
    emit_closure(c, lc, lch, line);
    emit_ab(c, tail ? OP_TAIL_CALL : OP_CALL, 0, line);
}

/* ── with-exception-handler native compilation ───────────────────────── */

/* for_guard: the handler is the one the expander builds for
 * a guard (expand/derived.c). When it is called
 * here, after the raise has unwound to this frame, it gets a second argument
 * (#t); raise-continuable calls a handler in place with the exception alone.
 * That is how a guard with no matching clause knows whether its re-raise can
 * be continuable (see guard in expand/derived.c). */
COMPILE_NOINLINE static void compile_with_exception_handler(Compiler *c, val_t args,
                                           bool tail, int line, bool for_guard) {
    /* (with-exception-handler handler thunk)
     *
     * Emitted bytecode:
     *   <handler>               ← pushed first; lives below the call
     *   OP_PUSH_HANDLER catch   ← installs setjmp; saves sp (past handler)
     *   <thunk>                 ← pushed after the save point
     *   OP_CALL 0               ← (thunk) → result; stack: [handler result]
     *   OP_POP_HANDLER          ← normal exit: remove handler
     *   OP_SWAP; OP_POP         ← discard handler, keep result
     *   OP_JUMP end
     *  catch:
     *   ; sp restored to past handler, exception pushed → [handler exn]
     *   OP_CALL 1               ← (handler exn); returning is an error:
     *   OP_HANDLER_RETURNED       raises a secondary exception (#407)
     *  end:
     * A guard's handler never returns (it escapes or re-raises), so its
     * catch path is left as it was: a tail call with the extra argument.
     */
    require_min_args(args, 2, "with-exception-handler");
    val_t handler_expr = vcar(args);
    val_t thunk_expr   = vcar(vcdr(args));

    /* Tier 2.4 fix (same bug class, same fix, as SF_VALUES/SF_APPLY/
     * SF_CALL_WITH_VALUES's own "Tier 2.4 fix" comments
     * elsewhere in this file): handler_expr's own fresh result is a
     * still-pending value on the physical stack while thunk_expr
     * compiles below -- if thunk_expr is itself (or evaluates via) a
     * let / let* / letrec / letrec* / named-let, its own splice must not treat
     * `c->local_count` as if it already accounted for handler's value,
     * or its own new locals alias handler's physical stack slot.
     * Confirmed as a real bug: `(with-exception-handler (lambda (e)
     * 'handled) (let ((f (lambda () 42))) f))` returned 'handled instead
     * of calling the thunk and returning 42. */
    int saved = c->local_count;

    /* Compile handler (stays below the protected call on the stack) */
    compile(c, handler_expr, false, line);
    reserve_pending_slot(c);

    /* OP_PUSH_HANDLER: saves sp at this point (past handler, before thunk) */
    int catch_placeholder = emit_jump(c, OP_PUSH_HANDLER, line);

    /* Compile thunk and call it with no arguments */
    compile(c, thunk_expr, false, line);
    reserve_pending_slot(c);
    release_pending_slots(c, saved);
    emit_ab(c, OP_CALL, 0, line);          /* (thunk) → result */

    /* Normal path: remove handler, discard it, keep result */
    emit(c, OP_POP_HANDLER, line);
    emit(c, OP_SWAP, line);                /* [result handler] */
    emit(c, OP_POP, line);                 /* [result] */
    int end_jmp = emit_jump(c, OP_JUMP, line);

    /* Catch path: exception is on top, handler is below */
    patch_jump(c, catch_placeholder);
    if (for_guard) {
        emit(c, OP_TRUE, line);                         /* (handler exn #t) */
        emit_ab(c, tail ? OP_TAIL_CALL : OP_CALL, 2, line);
    } else {
        /* Not a tail call: when the handler returns, the raise was not
         * continuable, so that is an error (#407). */
        emit_ab(c, OP_CALL, 1, line);                   /* (handler exn) */
        emit(c, OP_HANDLER_RETURNED, line);
    }

    patch_jump(c, end_jmp);
}

/* True iff expr is literally (quote SYM) for some symbol SYM — the shape a
 * source-level 'sym reader-expands to. Used by compile_define_algebra (and
 * its matching internal-define prescan case in compile_lambda above) to
 * detect the overwhelmingly common case where an operator name is a
 * compile-time-known literal rather than a runtime-computed expression.
 * An Akkadian or cuneiform spelling of quote (kīma) is quote here: the
 * expander writes every form's English name. */
bool is_quoted_symbol(val_t expr, val_t *out_sym) {
    if (vis_pair(expr) && vcar(expr) == S_QUOTE &&
        vis_pair(vcdr(expr)) && vis_symbol(vcar(vcdr(expr))) &&
        vcdr(vcdr(expr)) == V_NIL) {
        *out_sym = vcar(vcdr(expr));
        return true;
    }
    return false;
}

/* Shared by compile_define_rule and compile_define_ruleset: parse one
 * (pattern -> template [#:when guard]) clause. Mirrors eval.c's
 * S_DEFINE_RULE/S_DEFINE_RULESET parsing exactly — the arrow token's own
 * value is never checked, only its position (element 1), matching the
 * pre-existing tree-walker's leniency there. */
static void parse_rule_clause(val_t clause, val_t *pattern, val_t *tmpl, val_t *guard_expr) {
    *pattern = vcar(clause);
    *tmpl    = vcar(vcdr(vcdr(clause)));
    val_t trailing = vcdr(vcdr(vcdr(clause)));
    *guard_expr = V_FALSE;
    if (vis_pair(trailing) && vcar(trailing) == S_KW_WHEN && vis_pair(vcdr(trailing)))
        *guard_expr = vcar(vcdr(trailing));
}

/* Build one (%define-rule! 'pattern 'pvars guard-lambda action-lambda
 * ruleset-name-ast) call — the runtime registration this clause desugars
 * to. pvars is computed HERE, at compile time, via sx_pattern_vars: the
 * pattern is always static source syntax (never evaluated, matching the
 * tree-walker), so there is no need to re-derive it at runtime on every
 * call the way eval.c's tree-walker case does on every invocation.
 * ruleset_name_ast is (quote NAME) for define-ruleset or V_FALSE (itself,
 * self-evaluating) for a standalone define-rule. */
static val_t build_define_rule_call(val_t pattern, val_t tmpl, val_t guard_expr,
                                     val_t ruleset_name_ast) {
    val_t pvars = sx_pattern_vars(pattern);

    val_t pattern_quoted = kw_cons(S_QUOTE, scm_cons(pattern, V_NIL));
    val_t pvars_quoted   = kw_cons(S_QUOTE, scm_cons(pvars, V_NIL));

    val_t action_lam = kw_cons(S_LAMBDA, scm_cons(pvars, scm_cons(tmpl, V_NIL)));
    val_t guard_lam  = (guard_expr != V_FALSE)
        ? kw_cons(S_LAMBDA, scm_cons(pvars, scm_cons(guard_expr, V_NIL)))
        : V_FALSE;

    val_t reg_sym = sym_intern_cstr("%define-rule!");
    return kw_cons(reg_sym,
            scm_cons(pattern_quoted,
             scm_cons(pvars_quoted,
              scm_cons(guard_lam,
               scm_cons(action_lam,
                scm_cons(ruleset_name_ast, V_NIL))))));
}

/* (define-rule pattern -> template [#:when guard]) — one rewrite rule.
 * Desugars to a single build_define_rule_call, compiled as an ordinary
 * call. Unlike define-record-type/symbolic/with-assumptions, this needs no
 * internal-define prescan slot reservation: it binds no name into the
 * enclosing scope at all (see compile_lambda's prescan, S_DEFINE_RULE
 * case) — it only registers a rule into sx_rules.c's process-wide rule
 * table, so there is no lexical-scoping bug to fix here, only the
 * tree-walker's guard/template closures being built against GLOBAL_ENV
 * unconditionally (via tree-eval) instead of the actual enclosing lexical
 * environment, which broke any guard/template referencing a local
 * variable. Native codegen fixes that the same way compile_lambda always
 * has: ordinary closures over the real enclosing scope. */
COMPILE_NOINLINE static void compile_define_rule(Compiler *c, val_t rest, bool tail, int line) {
    if (!vis_pair(rest) || !vis_pair(vcdr(rest)) || !vis_pair(vcdr(vcdr(rest)))) {
        scm_raise(V_FALSE, "define-rule: expected (define-rule pattern -> template)");
    }
    val_t pattern, tmpl, guard_expr;
    parse_rule_clause(rest, &pattern, &tmpl, &guard_expr);
    val_t call = build_define_rule_call(pattern, tmpl, guard_expr, V_FALSE);
    compile(c, call, tail, line);
}

/* (define-ruleset name (pattern -> template [#:when guard]) ...) — same
 * per-clause desugaring as compile_define_rule, looped over every clause
 * and tagged with the ruleset name (a bare, never-evaluated symbol,
 * matching the tree-walker — quoted here since it's compile-time-known).
 * Malformed clauses are skipped, matching eval.c's per-clause `continue`. */
COMPILE_NOINLINE static void compile_define_ruleset(Compiler *c, val_t rest, bool tail, int line) {
    if (!vis_pair(rest)) {
        scm_raise(V_FALSE, "define-ruleset: expected (define-ruleset name clause ...)");
    }
    val_t name         = vcar(rest);
    val_t name_quoted  = kw_cons(S_QUOTE, scm_cons(name, V_NIL));

    /* Collect in reverse (cheap prepend), then reverse back so rules
     * register — and therefore fire, per sx_rules.c's append-to-chain-end
     * ordering — in source order, matching the tree-walker. */
    val_t calls_rev = V_NIL;
    int n = 0;
    for (val_t cl = vcdr(rest); vis_pair(cl); cl = vcdr(cl)) {
        val_t clause = vcar(cl);
        if (!vis_pair(clause) || !vis_pair(vcdr(clause)) || !vis_pair(vcdr(vcdr(clause))))
            continue; /* skip malformed clause, matching eval.c */
        val_t pattern, tmpl, guard_expr;
        parse_rule_clause(clause, &pattern, &tmpl, &guard_expr);
        calls_rev = scm_cons(build_define_rule_call(pattern, tmpl, guard_expr, name_quoted),
                              calls_rev);
        n++;
    }
    if (n == 0) { emit(c, OP_VOID, line); return; }

    val_t calls = V_NIL;
    for (val_t p = calls_rev; vis_pair(p); p = vcdr(p)) calls = scm_cons(vcar(p), calls);

    compile_seq(c, calls, tail, line);
}

/* (define-algebra op-expr [#:commutative? b] [#:associative? b]
 *                 [#:identity v] [#:absorbing v] [#:relations fn])
 * Registers algebra info for op-expr's value and auto-binds it to
 * (lambda args (apply sym-expr 'op args)) — see eval.c's S_DEFINE_ALGEBRA.
 *
 * The registration call is always the same shape: (%define-algebra!
 * op-expr kw1 val1-expr kw2 val2-expr ...), with keyword values compiled
 * as ordinary runtime expressions (matching the tree-walker, which
 * evaluates them too — only the keyword tokens themselves are literal).
 *
 * The auto-bind's scoping is where this diverges from a pure mechanical
 * translation, and is worth spelling out: when op-expr is a literal
 * (quote sym) — by far the common usage, see tests/sx_algebra_tests.scm —
 * the bound name is known at COMPILE time, so it gets a real lexical
 * binding via an ordinary (define sym ...), exactly like
 * compile_define_record_type's bindings: correct at top level AND
 * correctly local when used inside a lambda body, unlike the tree-walker's
 * env_define(env, op_name, proc), which — reached only via tree-eval's
 * hardcoded GLOBAL_ENV — always leaked the binding to global scope even
 * when define-algebra appeared inside a function (confirmed: `(define (f)
 * (define-algebra 'myop ...) ...)` left `myop` callable at top level after
 * calling f once).
 *
 * When op-expr is NOT a literal quoted symbol (its value is only known at
 * runtime), there is no way to give it a real lexical binding in a
 * slot-based compiled VM — every local's stack slot is fixed at compile
 * time, the same fundamental limit R7RS's own (define <computed-name> ...)
 * runs into. This rare case is left on the pre-existing tree-eval path
 * (dynamic env_define against GLOBAL_ENV), which is the correct place for
 * a genuinely dynamic top-level-only binding to live, not a bug to fix. */
COMPILE_NOINLINE static void compile_define_algebra(Compiler *c, val_t rest, bool tail, int line) {
    if (!vis_pair(rest)) {
        scm_raise(V_FALSE, "define-algebra: expected operator as first argument");
    }
    val_t op_expr = vcar(rest);
    val_t kws     = vcdr(rest);

    val_t sym;
    if (!is_quoted_symbol(op_expr, &sym)) {
        /* Dynamic operator name: registered at run time, and the name is bound
         * in the global environment (see the comment above). */
        val_t op_v   = sym_intern_cstr("%%da-op");
        val_t reg    = kw_cons(sym_intern_cstr("%define-algebra!"), scm_cons(op_v, kws));
        val_t lam_d  = kw_cons(S_LAMBDA, scm_cons(sym_intern_cstr("args"),
                        scm_cons(kw_cons(sym_intern_cstr("%sym-expr-list"),
                          scm_cons(op_v, scm_cons(sym_intern_cstr("args"), V_NIL))), V_NIL)));
        val_t defg   = kw_cons(sym_intern_cstr("%define-global!"),
                        scm_cons(op_v, scm_cons(lam_d, V_NIL)));
        val_t let_f  = kw_cons(S_LET, scm_cons(scm_cons(scm_cons(op_v, scm_cons(op_expr, V_NIL)), V_NIL),
                        scm_cons(reg, scm_cons(defg, V_NIL))));
        compile_seq(c, scm_cons(let_f, V_NIL), tail, line);
        return;
    }

    val_t reg_sym  = sym_intern_cstr("%define-algebra!");
    val_t reg_call = kw_cons(reg_sym, scm_cons(op_expr, kws));

    val_t args_sym     = sym_intern_cstr("args");
    val_t op_quoted    = kw_cons(S_QUOTE, scm_cons(sym, V_NIL));
    val_t body = kw_cons(sym_intern_cstr("%sym-expr-list"),
                  scm_cons(op_quoted, scm_cons(args_sym, V_NIL)));
    val_t lam      = kw_cons(S_LAMBDA, scm_cons(args_sym, scm_cons(body, V_NIL)));
    val_t def_form = kw_cons(S_DEFINE, scm_cons(sym, scm_cons(lam, V_NIL)));
    /* Not at the start of a body (no slot was reserved for the name): a local
     * define is not possible there (#497), so bind the operator globally, as
     * the dynamic-name case above does. */
    int rslot = resolve_local(c, sym);
    if (c->scope_depth > 0 && !(rslot >= 0 && c->locals[rslot].depth < 0))
        def_form = kw_cons(sym_intern_cstr("%define-global!"),
                            scm_cons(op_quoted, scm_cons(lam, V_NIL)));

    compile_seq(c, scm_cons(reg_call, scm_cons(def_form, V_NIL)), tail, line);
}

/* ── Application compilation ─────────────────────────────────────────── */

/* Matches compile()'s own "#:keyword symbols are self-evaluating" check
 * (below) so compile_call's fused-global-call fast path can defer to it:
 * a #:keyword head must still compile to "push the symbol itself as a
 * constant, then try to call it" (raising not-a-procedure at runtime),
 * not "look it up as a global variable" (raising unbound-variable) --
 * the fast path bypasses compile()'s general symbol handling entirely,
 * so without this guard it silently changed the error a caller sees for
 * `(#:foo 1 2)` from one condition type to another (found by code
 * review). */
bool is_keyword_symbol(val_t v) {
    Symbol *s = as_sym(v);
    return s->len >= 2 && s->data[0] == '#' && s->data[1] == ':';
}

COMPILE_NOINLINE static void compile_call(Compiler *c, val_t head, val_t args, bool tail, int line) {
    /* Count args */
    int argc = 0;
    val_t a = args;
    while (vis_pair(a) && argc <= MAX_CALL_ARGS) { argc++; a = vcdr(a); }   /* #546: a circular list */
    check_call_argc(argc);

    /* Self-tail-call: a tail-position call whose head is exactly the
     * enclosing named-let loop's own self-reference (Compiler::
     * self_tail_name, set up by compile_let's named-let branch). Trusted
     * at compile time ONLY because that reference is a private upvalue
     * slot no code outside this one lambda body can ever reach, and the
     * set!-scan (body_mentions_set_target, run once up front over the
     * whole raw body) already ruled out this body ever mutating it.
     * resolve_local guards against an inner local of the same name
     * shadowing the loop variable at THIS call site specifically (e.g. a
     * nested (let ((loop 5)) (loop)) inside the loop body must resolve to
     * the LOCAL 5, not the outer loop closure). */
    if (tail && vis_symbol(head) && c->self_tail_name != V_FALSE &&
        head == c->self_tail_name && !c->self_tail_mutated &&
        resolve_local(c, head) < 0) {
        /* Still register the self-reference as a captured upvalue (for
         * its SIDE EFFECT, discarding the returned index -- the bytecode
         * itself never loads it via OP_LOAD_UP, since OP_SELF_TAIL_CALL
         * needs no callee on the stack at all) rather than skipping this
         * call entirely. Without this, the closure's own upval_count/
         * upvals[] never gets the self-capture entry that maybe_jit_bcc
         * (src/runtime.c) depends on to detect "this is a self-
         * referencing named-let loop, never promote it to native code" --
         * omitting it let a hot loop cross the JIT threshold and hit a
         * real, previously-dormant JIT codegen bug for self-referencing
         * closures the very guard this restores exists to prevent
         * (confirmed by reproducing: an identical loop failed with
         * "unbound variable: loop" past ~50 iterations before this fix,
         * worked correctly after). */
        resolve_upvalue(c, head);
        /* Tier 2.3: reserve/release brackets this loop -- see
         * reserve_pending_slot's own comment (compiler.c) for why: an
         * argument compiled here can recurse back into ir_emit's IR_CALL
         * inline branch (via compile()'s own IR_OR_CLASSIC), which must
         * not alias an earlier, still-pending sibling argument's stack
         * slot. */
        {
            int saved = c->local_count;
            a = args;
            while (vis_pair(a)) {
                compile(c, vcar(a), false, line);
                reserve_pending_slot(c);
                a = vcdr(a);
            }
            release_pending_slots(c, saved);
        }
        emit_ab(c, OP_SELF_TAIL_CALL, (uint8_t)argc, line);
        return;
    }

    /* Fused global call: a call whose head is a symbol resolving to
     * neither a local nor an upvalue (the same condition emit_load uses
     * to fall through to OP_LOAD_GLOBAL) -- look the global up and call
     * it in one dispatch instead of two. Every non-BcClosure callee type
     * still goes through call_foreign inside the opcode handler itself,
     * exactly as OP_CALL/OP_TAIL_CALL already do -- see the vm.c handler's
     * own comment for why this is safe for every callee type curry has
     * (primitives, continuations, parameter objects, FFI functions), not
     * just closures -- the specific failure Kaappi's own postmortem
     * documented for a naively-fused call opcode that only dispatched two
     * of the possible callee types directly. resolve_upvalue has the
     * side effect of marking an enclosing local captured/registering the
     * upvalue slot if `head` turns out to resolve as one -- unavoidable
     * and harmless here: that bookkeeping is required regardless of
     * which call opcode ultimately gets emitted. */
    if (vis_symbol(head) && !is_keyword_symbol(head) &&
        resolve_local(c, head) < 0 && resolve_upvalue(c, head) < 0) {
        int ci = chunk_add_const(c->chunk, head);
        /* Tier 2.3: see the self-tail-call branch's own comment above. */
        {
            int saved = c->local_count;
            a = args;
            while (vis_pair(a)) {
                compile(c, vcar(a), false, line);
                reserve_pending_slot(c);
                a = vcdr(a);
            }
            release_pending_slots(c, saved);
        }
        emit_call_global(c, tail, ci, argc, line);
        return;
    }

    /* Tier 2.3: the callee itself is ALSO a pending value while args are
     * compiled below -- reserve it too, not just the args. */
    {
        int saved = c->local_count;
        compile(c, head, false, line);
        reserve_pending_slot(c);
        a = args;
        while (vis_pair(a)) {
            compile(c, vcar(a), false, line);
            reserve_pending_slot(c);
            a = vcdr(a);
        }
        release_pending_slots(c, saved);
    }

    emit_ab(c, tail ? OP_TAIL_CALL : OP_CALL, (uint8_t)argc, line);
}

/* ── Main dispatch ───────────────────────────────────────────────────── */

/* Every compound-form classification compile()'s own dispatch below can
 * reach, in the same order compile() tests for them. Shared with
 * ir_lower (via classify_head, below) so the Tier 2.1 IR's own "is this
 * actually a plain call?" decision for IR_CALL can never drift out of
 * sync with what compile() itself would do -- a hand-duplicated second
 * copy of this same ~35-symbol chain was rejected as exactly the
 * two-lists-that-must-stay-in-sync hazard this project's own IR_SEQ/
 * IR_VAR_REF postmortems (see ir.h) warn about. `SpecialForm` itself is
 * declared in compiler_internal.h, shared with ir_lower.c's dispatch. */

/* Classification only -- never executes a handler, never mutates `c`.
 * Conditions and their order are copied
 * verbatim from compile()'s own dispatch chain below -- keep the two in
 * sync by construction: compile() switches on this function's result
 * rather than re-testing `head` itself. */
SpecialForm classify_head(Compiler *c, val_t head, val_t args, bool shadowed) {
    (void)c;
    if (shadowed) return SF_NONE;   /* #557: a local binding of that name */
    if (head == S_QUOTE) return SF_QUOTE;
    if (head == S_QUASIQUOTE) return SF_QUASIQUOTE;
    if (head == S_IF) return SF_IF;
    if (head == S_BEGIN) return SF_BEGIN;
    if (head == S_COND_EXPAND) return SF_COND_EXPAND;
    if (head == S_INCLUDE || head == S_INCLUDE_CI) return SF_INCLUDE;
    if (head == S_SYNTAX_ERROR) return SF_SYNTAX_ERROR;
    if (head == S_DEFINE) return SF_DEFINE;
    if (head == S_DEFINE_VALUES) return SF_DEFINE_VALUES;
    if (head == S_DEFINED_P) return SF_DEFINED_P;
    if (head == S_SET) return SF_SET;
    if (head == S_LAMBDA) return SF_LAMBDA;
    if (head == S_LET) return SF_LET;
    if (head == S_LETREC || head == S_LETREC_STAR) return SF_LETREC;
    if (head == S_AND) return SF_AND;
    if (head == S_OR) return SF_OR;
    if (head == S_VALUES) return SF_VALUES;
    if (head == S_APPLY) return SF_APPLY;
    if (head == S_CALL_WITH_VALUES && vis_pair(args) &&
        vis_pair(vcdr(args)) && vis_nil(vcdr(vcdr(args))))
        return SF_CALL_WITH_VALUES;
    if (head == S_WITH_EXCEPTION_HANDLER) return SF_WITH_EXCEPTION_HANDLER;
    if (head == S_GUARD_WEH) return SF_GUARD_WEH;
    if (head == S_GUARD_RERAISE) return SF_GUARD_RERAISE;
    if (head == S_GUARD_EQ) return SF_GUARD_EQ;
    if (head == S_GUARD_CALL_CC) return SF_GUARD_CALL_CC;
    if (head == S_DEFINE_RECORD_TYPE) return SF_DEFINE_RECORD_TYPE;
    if (head == S_DEFINE_SYNTAX) return SF_DEFINE_SYNTAX;
    if (head == S_SYMBOLIC) return SF_SYMBOLIC;
    if (head == S_DEFINE_RULE) return SF_DEFINE_RULE;
    if (head == S_DEFINE_RULESET) return SF_DEFINE_RULESET;
    if (head == S_DEFINE_ALGEBRA) return SF_DEFINE_ALGEBRA;
    if (head == S_IMPORT || head == S_DEFINE_LIBRARY || head == S_LIBRARY)
        return SF_MODULE_FORM;
    return SF_NONE;
}

/* Tries the Tier 2.1/2.2 IR pipeline (ir_lower -> ir_optimize -> ir_emit)
 * for the current `expr`/`tail`/`line` (all in scope wherever this is
 * used, inside compile()'s own switch below); if ir_lower can't actually
 * lower this specific case (falls back to IR_FALLBACK -- only possible
 * for SF_DEFINE today, whose malformed-target shape compile_define
 * itself handles gracefully rather than crashing, so ir_lower can't
 * safely claim unconditional coverage the way SF_IF/SF_LAMBDA/etc. do;
 * see ir_lower's own S_LAMBDA/S_LET comments), falls back to
 * `classic_stmt` instead of calling ir_emit -- calling ir_emit on an
 * IR_FALLBACK node would call compile() again on this SAME expr, which
 * re-classifies to this SAME case and re-enters this SAME macro: an
 * infinite loop on malformed input (found during design review, before
 * compile() ever called ir_lower live -- no existing test exercised
 * malformed input through the live dispatch to catch it). Applied
 * uniformly to every case below, including ones where ir_lower is
 * already known to have unconditional coverage (SF_IF, SF_SET, SF_AND,
 * SF_OR, SF_LAMBDA, SF_LET, SF_LET_STAR, SF_LETREC, and the SF_NONE/
 * ordinary-call fallthrough) -- redundant but cheap for those, and
 * removes any need to keep a second, driftable list of "which cases are
 * actually safe" in sync with ir_lower's own guards.
 *
 * Also checks g_force_classic_compile first -- see its own comment --
 * so compile_classic can force a genuinely IR-free compile of the WHOLE
 * recursive tree for compiler_ir_self_check/compiler_ir_optimize_check's
 * "old" side, which needs one now that this macro means compile() no
 * longer IS classic-only by default. */
#define IR_OR_CLASSIC(classic_stmt) do {                              \
        if (g_force_classic_compile) { classic_stmt; return; }        \
        IRNode *_ir = ir_lower(c, expr, tail, line);                  \
        if (_ir->kind == IR_FALLBACK) { classic_stmt; return; }       \
        ir_emit(c, ir_optimize(_ir));                                 \
        return;                                                       \
    } while (0)

void compile(Compiler *c, val_t expr, bool tail, int line) {
    check_c_stack_depth("compile");

    /* Reader-annotated source line: the reader makes each cons cell of
       source a source pair holding the 1-based line its car's datum started
       on (0 for pairs built by macros/runtime, which inherit the enclosing
       line). */
    if (pair_line(expr))
        line = pair_line(expr);

    /* ── Self-evaluating atoms ── */
    if (vis_fixnum(expr) || vis_flonum(expr) || vis_bignum(expr) ||
        vis_rational(expr) || vis_complex(expr) || vis_string(expr) ||
        vis_char(expr)) {
        emit_const(c, expr, line);
        return;
    }
    if (expr == V_TRUE)  { emit(c, OP_TRUE,  line); return; }
    if (expr == V_FALSE) { emit(c, OP_FALSE, line); return; }
    if (expr == V_NIL)   { emit(c, OP_NIL,   line); return; }
    if (expr == V_VOID)  { emit(c, OP_VOID,  line); return; }

    /* ── Symbol → variable load ── */
    if (vis_symbol(expr)) {
        /* #:keyword symbols (Guile/Racket-style) are self-evaluating */
        Symbol *ksym = as_sym(expr);
        if (ksym->len >= 2 && ksym->data[0] == '#' && ksym->data[1] == ':') {
            emit_const(c, expr, line);
            return;
        }
        emit_load(c, expr, line);
        return;
    }

    /* ── Non-pair non-symbol: quote it ── */
    if (!vis_pair(expr)) {
        emit_const(c, expr, line);
        return;
    }

    /* ── Compound form (head . args) ── */
    bool shadowed = keyword_shadowed(c, expr);
    val_t head = vcar(expr);
    val_t args = vcdr(expr);

    SpecialForm sf = classify_head(c, head, args, shadowed);
    /* A special form's operands are a proper list: (when . 1) or
     * (let ((x 1)) . 2) is a syntax error, raised here like the tree-walker
     * did, not skipped over. */
    if (sf != SF_NONE && scm_list_length(args) < 0)
        scm_raise(V_FALSE, "%s: malformed form (the operands are not a proper list)",
                  vis_symbol(head) ? sym_cstr(head) : "special form");
    switch (sf) {

    /* quote */
    case SF_QUOTE:
        require_arg_range(args, 1, 1, "quote");
        emit_const(c, vcar(args), line);
        return;

    /* quasiquote — expand to list-construction code, then compile that */
    case SF_QUASIQUOTE: {
        if (!vis_pair(args)) scm_raise(V_FALSE, "quasiquote: missing operand");
        val_t expanded = expand_qq(vcar(args), GLOBAL_ENV, 0);
        compile(c, expanded, tail, line);
        return;
    }

    /* if -- routed through the Tier 2.1 IR (see IR_OR_CLASSIC's comment) */
    case SF_IF: IR_OR_CLASSIC(compile_if(c, args, tail, line));

    /* begin */
    case SF_BEGIN: IR_OR_CLASSIC(compile_begin(c, args, tail, line));

    /* cond-expand — resolved entirely at compile time: pick the first
     * satisfied clause's body (see features.c) and compile it in place,
     * exactly as if it had been written as (begin body...) here. */
    case SF_COND_EXPAND: {
        bool matched;
        val_t body = cond_expand_choose(args, &matched);
        if (!matched) scm_raise(V_FALSE, "cond-expand: no matching clause");
        compile_begin(c, body, tail, line);
        return;
    }

    /* (include "file" ...) and (include-ci "file" ...) (R7RS 4.1.7): the
     * forms of the files are read now and compiled in place as (begin ...).
     * A relative name is looked up from the directory of the file being
     * compiled, as a library's include declaration is. */
    case SF_INCLUDE: {
        bool fold = vcar(expr) == S_INCLUDE_CI;
        const char *who = fold ? "include-ci" : "include";
        if (!vis_pair(args)) scm_raise(V_FALSE, "%s: needs at least one file name", who);
        /* every name is checked before any file is read */
        for (val_t a = args; vis_pair(a); a = vcdr(a))
            if (!vis_string(vcar(a))) scm_raise(V_FALSE, "%s: a file name must be a string", who);
        g_included_file = true;
        for (val_t a = args; vis_pair(a); a = vcdr(a)) {
            IncludeCompile ic = { c, tail && vis_nil(vcdr(a)), line };
            scm_with_included_forms(str_data(as_str(vcar(a))), fold, include_compile_forms, &ic);
            if (vis_pair(vcdr(a))) emit(c, OP_POP, line);   /* only the last file's value is the value */
        }
        return;
    }

    /* (syntax-error "message" form ...) (R7RS 4.3.3): reaching it while
     * compiling is the error; in a syntax-rules template, that is a use of the
     * macro the template does not allow. */
    case SF_SYNTAX_ERROR: {
        if (!vis_pair(args) || !vis_string(vcar(args)))
            scm_raise(V_FALSE, "syntax-error: the first argument must be a message string");
        ErrorObj *e = CURRY_NEW(ErrorObj);
        e->hdr.type = T_ERROR; e->hdr.flags = 0;
        e->message = vcar(args); e->irritants = vcdr(args); e->kind = S_ERROR;
        e->backtrace = V_NIL; e->code = V_FALSE;
        scm_raise_val(vptr(e));
    }

    /* define -- the one case where IR_OR_CLASSIC's fallback path is
     * actually reachable (a malformed target); see its own comment. */
    case SF_DEFINE:
        compiler_note_toplevel_define(c, args);   /* #557 */
        IR_OR_CLASSIC(compile_define(c, args, line));

    /* define-values */
    case SF_DEFINE_VALUES: compile_define_values(c, args, line); return;

    /* defined? */
    case SF_DEFINED_P: compile_defined_p(c, args, line); return;

    /* set! */
    case SF_SET: IR_OR_CLASSIC(compile_set(c, args, line));

    /* lambda */
    case SF_LAMBDA: IR_OR_CLASSIC({
        require_min_args(args, 1, "lambda");
        val_t params = vcar(args);
        val_t body   = vcdr(args);
        compile_lambda(c, params, body, NULL, line);
    });

    /* let */
    case SF_LET:      IR_OR_CLASSIC(compile_let(c, args, tail, line));
    case SF_LETREC:   IR_OR_CLASSIC(compile_letrec(c, args, tail, line));

    /* and / or */
    case SF_AND: IR_OR_CLASSIC(compile_and(c, args, tail, line));
    case SF_OR:  IR_OR_CLASSIC(compile_or(c, args, tail, line));

    /* values */
    case SF_VALUES: {
        /* Tier 2.4 fix (found via a real, confirmed miscompilation:
         * `(values 1 (let ((x 5)) x) 2)` returned (1 1 2) instead of
         * (1 5 2)): this loop predates Tier 2.3's reserve_pending_slot
         * convention and was never updated for it -- compile_call's own
         * identical argument loop already has this bracketing (see its
         * own "Tier 2.3" comment), but SF_VALUES/SF_APPLY/
         * SF_CALL_WITH_VALUES below are classic special forms with no IR-
         * native form of their own, so they never got the same pass. Any
         * one of these several already-pushed-but-untracked pending
         * values (e.g. `1` above) is exactly the "still-pending sibling
         * argument" reserve_pending_slot's own comment warns about: a
         * LATER item that happens to be a let / let* / letrec / letrec* /
         * named-let now splices real locals directly into `c` (Tier 2.4), and
         * without this bracketing it computes its own new slot indices
         * against a `c->local_count` that doesn't yet account for the
         * earlier items' own already-pushed values -- aliasing physical
         * stack positions that are still very much in use. */
        int n = 0;
        val_t a = args;
        int saved = c->local_count;
        while (vis_pair(a)) {
            compile(c, vcar(a), false, line);
            reserve_pending_slot(c);
            n++; a = vcdr(a);
        }
        release_pending_slots(c, saved);
        check_call_argc(n);   /* operand is one byte (#297 review) */
        emit_ab(c, OP_VALUES, (uint8_t)n, line);
        return;
    }

    /* apply — (apply f arg1 ... rest-list) */
    case SF_APPLY: {
        /* Tier 2.4 fix -- see SF_VALUES's own comment just above for the
         * full rationale; same bug, same fix, this is the actual site
         * where it was originally found: `(apply + (list 1 (let ((x 5))
         * x) 2))` returned 4 instead of 8. */
        int n = 0;
        val_t a = args;
        int saved = c->local_count;
        while (vis_pair(a)) {
            compile(c, vcar(a), false, line);
            reserve_pending_slot(c);
            n++; a = vcdr(a);
        }
        release_pending_slots(c, saved);
        check_call_argc(n);   /* operand is one byte (#297 review) */
        emit_ab(c, tail ? OP_TAIL_APPLY : OP_APPLY, (uint8_t)n, line); /* n = fn + intermediates + last-list */
        return;
    }

    /* call-with-values — (call-with-values producer consumer), literal
     * 2-argument syntactic position only (same unconditional special-
     * casing convention as `apply`/`values` above, not checking for local
     * shadowing of the name; still callable indirectly as an ordinary
     * value through a rebound identifier, just without this fast path).
     * OP_TAIL_CALL_WITH_VALUES vs OP_CALL_WITH_VALUES exists for exactly
     * the same reason OP_TAIL_CALL vs OP_CALL does: prim_call_with_values
     * (builtins.c) invokes its consumer via a real nested C call, so a
     * receive/let-values/let*-values/with-values in tail position of a
     * self-recursive loop would otherwise accumulate one nested call
     * frame per iteration instead of looping forever. Shape already
     * verified by classify_head. */
    case SF_CALL_WITH_VALUES: {
        /* Tier 2.4 fix -- see SF_VALUES's own comment above for the full
         * rationale; same bug (the producer thunk is a still-pending
         * value while the consumer is compiled). */
        int saved = c->local_count;
        compile(c, vcar(args), false, line);
        reserve_pending_slot(c);
        compile(c, vcar(vcdr(args)), false, line);
        reserve_pending_slot(c);
        release_pending_slots(c, saved);
        /* The stack holds [producer, consumer]. Call the producer with an ordinary
         * call, turn what it returned into an argument list, and apply the
         * consumer to it with OP_APPLY, which runs a closure as a VM frame: no C
         * frame is left under either call, so a continuation can be captured and
         * re-entered inside them. (OP_CALL_WITH_VALUES / OP_TAIL_CALL_WITH_VALUES
         * stay in the VM for chunks cached before format version 0x10.) */
        emit(c, OP_SWAP, line);                 /* [consumer, producer]          */
        emit_ab(c, OP_CALL, 0, line);           /* [consumer, produced]          */
        emit(c, OP_VALUES_TO_LIST, line);       /* [consumer, (v ...)]           */
        emit_ab(c, tail ? OP_TAIL_APPLY : OP_APPLY, 2, line);
        return;
    }

    case SF_GUARD_WEH:
        compile_with_exception_handler(c, args, tail, line, true);
        return;

    /* (%guard-call/cc proc): see guard in expand/derived.c. */
    case SF_GUARD_CALL_CC:
        require_min_args(args, 1, "guard");
        compile(c, vcar(args), false, line);
        emit(c, OP_CALL_CC, line);
        return;

    /* (%guard-eq a b): eqv? as an opcode, not a call of the variable eqv?, so a
     * library that imports neither eqv? nor eq? can use guard. See guard in expand/derived.c. */
    case SF_GUARD_EQ: {
        require_min_args(args, 2, "guard");
        int saved = c->local_count;
        compile(c, vcar(args), false, line);
        reserve_pending_slot(c);
        compile(c, vcar(vcdr(args)), false, line);
        release_pending_slots(c, saved);
        emit(c, OP_EQV, line);
        return;
    }

    /* (%guard-reraise exn unwound): see guard in expand/derived.c. */
    case SF_GUARD_RERAISE: {
        require_min_args(args, 2, "guard");
        int saved = c->local_count;
        compile(c, vcar(args), false, line);
        reserve_pending_slot(c);
        compile(c, vcar(vcdr(args)), false, line);
        release_pending_slots(c, saved);
        emit(c, OP_RAISE, line);
        return;
    }

    case SF_WITH_EXCEPTION_HANDLER:
        compile_with_exception_handler(c, args, tail, line, false);
        return;

    case SF_DEFINE_RECORD_TYPE:
        compile_define_record_type(c, args, line);
        return;

    case SF_DEFINE_SYNTAX:
        compile_define_syntax(c, args, line);
        return;

    case SF_SYMBOLIC:
        compile_symbolic(c, args, line);
        return;

    case SF_DEFINE_RULE:
        compile_define_rule(c, args, tail, line);
        return;

    case SF_DEFINE_RULESET:
        compile_define_ruleset(c, args, tail, line);
        return;

    case SF_DEFINE_ALGEBRA:
        compile_define_algebra(c, args, tail, line);
        return;

    /* Forms the compiler delegates to the tree-walker at runtime:
       import, define-library, library.
       Emitted as OP_MODULE_FORM, not a (tree-eval '<form>) call --
       see chunk.h's Chunk::module_form_cache and opcode.h's own comment.
       Memoizes per call SITE (this exact bytecode instruction, keyed by
       constant-pool index), not globally: re-executing the SAME chunk
       (e.g. an import nested inside a function called from a loop) only
       actually runs the form through eval() once. No tail/non-tail
       distinction needed -- these forms are side-effecting declarations
       that always return normally, never altering control flow. */
    case SF_MODULE_FORM: {
        int ci = chunk_add_const(c->chunk, expr);
        emit_constop(c, OP_MODULE_FORM, ci, line);
        return;
    }

    case SF_NONE:
        break;
    }

    /* Fallthrough: function call -- routed through the IR too. */
    IR_OR_CLASSIC(compile_call(c, head, args, tail, line));
}

/* Compiles `expr` via compile()'s ORIGINAL, pre-IR dispatch -- guaranteed
 * to never touch ir_lower/ir_emit anywhere in the resulting tree, however
 * deep. Needed because compile_if/compile_let/etc. call compile() itself
 * (not a pluggable alternative) for their own subexpressions -- once
 * compile()'s own dispatch routes through the IR (IR_OR_CLASSIC, above),
 * merely calling a classic per-form function once at the top no longer
 * guarantees the WHOLE recursive tree stays IR-free, since that
 * function's own nested compile() calls would immediately route back
 * through the IR again. Setting g_force_classic_compile before calling
 * compile() sidesteps that: it's a thread-local IR_OR_CLASSIC itself
 * checks, so it stays in effect for every nested compile() call in the
 * same dynamic extent, not just this one.
 *
 * This exists for exactly one reason: compiler_ir_self_check and
 * compiler_ir_optimize_check need a genuine, independent classic
 * implementation to compare the IR pipeline against. Before compile()
 * routed through the IR, compile() itself WAS that independent
 * implementation; now it isn't, so this recovers it. Without this,
 * "old_c" and "new_c" in both those functions would silently collapse
 * into the exact same code path, and their comparison would trivially
 * pass regardless of any future bug in ir_lower/ir_emit -- a tautology,
 * not a test (found during design review, before compile() ever called
 * ir_lower live).
 *
 * SCM_PROTECT'd so a raise mid-compile still restores the flag -- a
 * naive save/set/compile/restore would leave it stuck at `true` for the
 * rest of the process on any compile-time error, silently disabling the
 * IR pipeline for every later compile on this thread. */
void compile_classic(Compiler *c, val_t expr, bool tail, int line) {
    bool saved = g_force_classic_compile;
    g_force_classic_compile = true;

    ExnHandler h;
    bool raised = false;
    SCM_PROTECT(h, {
        compile(c, expr, tail, line);
    }, {
        raised = true;
    });

    g_force_classic_compile = saved;
    if (raised) scm_raise_val(h.exn);
}

/* Compile a list of expressions; only the last is in tail position */
void compile_seq(Compiler *c, val_t list, bool tail, int line) {
    if (vis_nil(list)) { emit(c, OP_VOID, line); return; }
    while (vis_pair(list)) {
        val_t expr = vcar(list);
        val_t rest = vcdr(list);
        bool  last = vis_nil(rest);
        /* track the sequence's own cons-cell line so glue ops (OP_POP)
           are stamped with the form they follow, not the seq's first line */
        if (pair_line(list))
            line = pair_line(list);
        compile(c, expr, tail && last, line);
        if (!last) emit(c, OP_POP, line);
        list = rest;
    }
}
