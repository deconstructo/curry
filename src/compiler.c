/*
 * compiler.c — AST-to-bytecode compiler for Curry: foundation + public API.
 *
 * This is the surviving foundation half of the old single-file compiler.c
 * (split for navigability -- pure code motion, no behavior change): Compiler
 * lifecycle (init_compiler/end_compiler), the low-level emit/scope/local/
 * upvalue helpers every compile path builds on, and the public API entry
 * points (compiler_compile, compiler_compile_script, compiler_set_source_name,
 * compiler_set_target_env/compiler_clear_target_env, compiler_ir_lower_for_jit).
 * The rest of what used to live here now lives in:
 *
 *   compiler_classic.c   -- the classic (pre-IR) compile_ family, compile(),
 *                           and classify_head.
 *   ir_lower.c            -- Tier 2.1 IR lowering (ir_lower/ir_lower_*) and
 *                           Tier 2.2 optimization (ir_optimize).
 *   ir_emit.c             -- Tier 2.1 IR bytecode emission (ir_emit) plus the
 *                           Tier 2.3 local inliner (ir_emit_inline_call).
 *   compiler_ir_checks.c  -- the differential self-check test infrastructure
 *                           (compiler_ir_self_check/compiler_ir_optimize_check/
 *                           compiler_ir_inline_fired_check).
 *
 * Symbols shared across these five files are declared in
 * compiler_internal.h (the real `Compiler` struct body lives there too),
 * the same pattern src/runtime_internal.h uses for eval.c/runtime.c.
 *
 * SCOPE MODEL
 *   Each lambda creates a nested Compiler struct linked to its enclosing
 *   Compiler via `enclosing`.  Variables are resolved at compile time:
 *     1. Local    — found in c->locals[]         → OP_LOAD/STORE_LOCAL
 *     2. Upvalue  — found in an enclosing frame   → OP_LOAD_UP (a set! goes
 *                   through its box)
 *     3. Global   — falls through to GLOBAL_ENV   → OP_LOAD/STORE_GLOBAL
 *
 * UPVALUE CAPTURE
 *   When an inner lambda references a variable in an outer lambda, the
 *   outer local is marked `captured = true`.  OP_CLOSURE emits [is_local,
 *   index] pairs for each captured variable; the VM copies each value into
 *   the closure (flat closures: see BcClosure in vm.h, FreeFix below).
 *
 * SPECIAL FORMS
 *   quote, if, begin, define, set!, lambda, let (including named let),
 *   let*, letrec, letrec*, and, or, cond (with => support), when, unless,
 *   do, values, apply.  Akkadian/cuneiform synonyms are translated by
 *   lang_translate() before dispatch, so Akkadian source compiles identically.
 *
 * TAIL CALLS
 *   The `tail` flag propagates through the compile tree.  Calls in tail
 *   position emit OP_TAIL_CALL instead of OP_CALL, enabling TCO for
 *   self-recursive and mutually recursive BcClosure calls.
 *
 * INTERNAL DEFINES
 *   Lambda bodies are pre-scanned for internal (define …) forms; their
 *   names are pre-declared as locals with a sentinel depth of -1 (uninit).
 *   This gives letrec* semantics: later definitions can reference earlier
 *   ones but not the other way around.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <pthread.h>

#include "port.h"
#include "compiler.h"
#include "compiler_internal.h"
#include "chunk.h"
#include "modules.h"
#include "ir.h"
#include "opcode.h"
#include "value.h"
#include "object.h"
#include "symbol.h"
#include "gc.h"
#include "numeric.h"
#include "env.h"
#include "eval.h"
#include "vm.h"
#include "builtins.h"
#include "lang_registry.h"
#include "profiling.h"
#include "reader.h"
#include "record_type.h"
#include "syntax_rules.h"
#include "syntax_case.h"
#include "sx_algebra.h"
#include "sx_pattern.h"
#include "curry_features.h"
#include "set.h"
#include "expand/expand.h"

/* ── Compiler lifecycle ──────────────────────────────────────────────── */

static CURRY_THREAD_LOCAL const char *g_compile_source_name = NULL;
static CURRY_THREAD_LOCAL val_t       g_compile_target_env   = V_VOID;  /* gc-ok: also in chunk->target_env and the first argument of the caller */
/* Set by compile_let's named-let branch right before compiling the loop
 * lambda's own body, consumed-and-cleared by init_compiler below the same
 * way g_compile_target_env is -- see Compiler::self_tail_name's own
 * comment. Mirrors the established thread-local hand-off pattern used
 * throughout this file rather than adding a parameter to compile_lambda
 * (which has many other callers that don't care about this at all).
 * Declared extern in compiler_internal.h: written by compile_let
 * (compiler_classic.c) right before compiling a named-let's loop lambda,
 * and read/cleared here by init_compiler; also read by ir_emit's own
 * IR_LET/IR_LETREC named-let handling (ir_emit.c), which sets it the same
 * way compile_let does for its own child Compiler. */
CURRY_THREAD_LOCAL val_t g_compile_self_tail_name    = V_FALSE;  /* gc-ok: a symbol, also held by the form being compiled */
CURRY_THREAD_LOCAL bool  g_compile_self_tail_mutated = false;

/* Tier 2.3: guards against mutual/indirect recursion inlining itself
 * arbitrarily deep. body_contains_symbol (ir_lower.c) only rejects DIRECT
 * self-reference (f's own body mentioning f) -- two or more candidates
 * calling each other in a cycle (A's body calls B, B's body calls A)
 * would otherwise pass every per-candidate eligibility gate and only be
 * stopped once the shared inline-effort budget (ir_arena_take_inline_
 * budget) runs out. That bounds total compile cost, but isn't a clean
 * "don't do this" signal -- it wastes budget on doomed splice attempts
 * that could otherwise go to legitimately-inlinable call sites elsewhere
 * in the same top-level form. Tracks the raw body val_t IDENTITY (eq?
 * comparison -- the exact same cons cells are reused every time a given
 * candidate is spliced, since KnownLambda.body is never copied) of every
 * inline currently in progress on the C call stack; ir_emit_inline_call
 * (ir_emit.c) pushes/pops around its own body-processing. Declared extern
 * in compiler_internal.h (MAX_INLINE_DEPTH lives there too, since the
 * array's declared size must match between this definition and ir_emit.c's
 * own bounds check). */
CURRY_THREAD_LOCAL val_t g_inlining_bodies[MAX_INLINE_DEPTH];  /* gc-ok: compared by address only; the IR walk holds the body */
CURRY_THREAD_LOCAL int   g_inlining_depth = 0;

bool currently_inlining(val_t body) {
    for (int i = 0; i < g_inlining_depth; i++)
        if (g_inlining_bodies[i] == body) return true;
    return false;
}

void compiler_set_source_name(const char *name) { g_compile_source_name = name; }

void compiler_set_target_env(val_t env) { g_compile_target_env = env; }
val_t compiler_get_target_env(void)     { return g_compile_target_env; }
void compiler_clear_target_env(void)    { g_compile_target_env = V_VOID; }

void init_compiler(Compiler *c, Compiler *enc, const char *name) {
    c->enclosing   = enc;
    c->chunk       = chunk_new();
    c->name        = name;
    c->locals = NULL;  c->known = NULL;  c->local_cap = 0;  c->local_count = 0;
    c->scope_depth = 0;
    c->upvals = NULL;  c->upval_cap = 0;  c->upval_count = 0;
    c->syntax_locals = NULL;  c->syntax_local_cap = 0;  c->syntax_local_count = 0;
    GC_WB_PTR(c->chunk, name, name);
    GC_WB_PTR(c->chunk, source_name, g_compile_source_name);
    GC_WB(c->chunk, target_env, g_compile_target_env);
    c->self_tail_name     = g_compile_self_tail_name;
    c->self_tail_mutated  = g_compile_self_tail_mutated;
    c->no_box             = false;
    c->fixes = NULL;  c->fix_count = 0;  c->fix_cap = 0;
    c->scan_pc = 0;  c->scan_bad = -1;  c->scan_touch = NULL;
    c->prescan_expansions = V_NIL;
    c->prescan_syntax     = V_NIL;
    c->prescan_vars       = V_NIL;
    c->prescan_macros     = V_NIL;
    c->prescan_reuse      = V_NIL;
    c->prescan_sr_built   = false;
    c->prescan_var_count  = 0;
    g_compile_self_tail_name    = V_FALSE;
    g_compile_self_tail_mutated = false;
    /* Eagerly allocated for every root Compiler (enc == NULL): compile()
     * now genuinely routes through ir_lower/ir_emit for most forms (see
     * IR_OR_CLASSIC), so by the time any caller's compile() call returns
     * this is essentially always needed anyway -- unlike the landing
     * that introduced this field, where compile() never touched
     * ir_lower/ir_emit at all and eager allocation here was pure waste
     * (and, per an independent security review at the time, a leak on
     * every ordinary compile-time error, since nothing freed it on the
     * exception path). That leak risk is now handled at the two real
     * root-Compiler call sites instead of being avoided by not
     * allocating: compiler_compile/compiler_compile_script wrap their
     * whole compile() call in SCM_PROTECT and free c.ir_arena
     * unconditionally afterward (success or raise) -- see their own
     * comments. A child Compiler (enc != NULL) still just inherits its
     * parent's arena, same as always. */
    c->ir_arena = enc ? enc->ir_arena : ir_arena_new();

    /* Tier 2.3: g_inlining_depth (currently_inlining's own guard stack)
     * has no SCM_PROTECT around ir_emit_inline_call's push/pop, so a
     * Scheme condition raised (longjmp) while compiling INSIDE an
     * inlined body's splice -- e.g. a malformed internal define --
     * skips the matching pop, leaking depth for the rest of the
     * thread's lifetime (after MAX_INLINE_DEPTH such leaks, silently
     * disabling cycle detection for every later compile on this thread,
     * caught by independent code review). Rather than wrap every
     * ir_emit_inline_call invocation in its own SCM_PROTECT (real cost,
     * for a guard that's only ever meaningful within ONE top-level
     * compile's own recursive descent anyway), reset it here for every
     * ROOT Compiler only (enc == NULL, never a child -- resetting
     * unconditionally would wrongly wipe an in-progress inline's own
     * tracking the moment any ordinary nested lambda inside that inlined
     * body gets its own child Compiler). A raise abandons its entire
     * enclosing top-level compile (see compiler_compile's own
     * SCM_PROTECT), so it's always safe -- and, after a leak, necessary
     * -- for the NEXT one to start clean. */
    if (!enc) g_inlining_depth = 0;
}

Chunk *end_compiler(Compiler *c) {
    fixes_drop_from(c, 0);
    /* Return whatever the body left on the stack (compile_seq always leaves
       one value; for tail-called BcClosures the frame is reused so OP_RETURN
       here is dead code, but it still needs to be well-formed). */
    chunk_emit(c->chunk, OP_RETURN, 0);
    c->chunk->upval_count = c->upval_count;
    chunk_local_debug_finalize(c->chunk);
    return c->chunk;
}

/* ── Emit helpers ────────────────────────────────────────────────────── */

void emit(Compiler *c, uint8_t op, int line) {
    chunk_emit(c->chunk, op, line);
}

void emit_const(Compiler *c, val_t v, int line) {
    int idx = chunk_add_const(c->chunk, v);
    if (idx < 256) {
        emit(c, OP_CONST, line);
        chunk_emit(c->chunk, (uint8_t)idx, line);
    } else {
        emit(c, OP_CONST_W, line);
        chunk_emit16(c->chunk, (uint16_t)idx, line);
    }
}

void emit_ab(Compiler *c, uint8_t op, uint8_t a, int line) {
    chunk_emit(c->chunk, op, line);
    chunk_emit(c->chunk, a,  line);
}

/* `op` (a narrow opcode) with the constant index idx, in its wide form if
 * idx does not fit a byte. */
void emit_constop(Compiler *c, uint8_t op, int idx, int line) {
    if (idx < 256) { emit_ab(c, op, (uint8_t)idx, line); return; }
    uint8_t wide = op == OP_LOAD_GLOBAL    ? OP_LOAD_GLOBAL_W
                 : op == OP_STORE_GLOBAL   ? OP_STORE_GLOBAL_W
                 : op == OP_DEF_GLOBAL     ? OP_DEF_GLOBAL_W
                 : op == OP_DEFINED_GLOBAL ? OP_DEFINED_GLOBAL_W
                 : op == OP_MODULE_FORM    ? OP_MODULE_FORM_W
                 : OP_CLOSURE_W;
    emit(c, wide, line);
    chunk_emit16(c->chunk, (uint16_t)idx, line);
}

/* A fused call of the global named by constant idx, in its wide form if
 * idx does not fit a byte. */
void emit_call_global(Compiler *c, bool tail, int idx, int argc, int line) {
    if (idx < 256) {
        emit_abc(c, tail ? OP_TAIL_CALL_GLOBAL : OP_CALL_GLOBAL,
                 (uint8_t)idx, (uint8_t)argc, line);
        return;
    }
    emit(c, tail ? OP_TAIL_CALL_GLOBAL_W : OP_CALL_GLOBAL_W, line);
    chunk_emit16(c->chunk, (uint16_t)idx, line);
    chunk_emit(c->chunk, (uint8_t)argc, line);
}

/* Opcode + two single-byte operands (e.g. OP_CALL_GLOBAL's const-pool
 * index and argc) */
void emit_abc(Compiler *c, uint8_t op, uint8_t a, uint8_t b, int line) {
    chunk_emit(c->chunk, op, line);
    chunk_emit(c->chunk, a,  line);
    chunk_emit(c->chunk, b,  line);
}

/* Emit a jump; returns offset of the 16-bit placeholder to patch later */
int emit_jump(Compiler *c, uint8_t op, int line) {
    emit(c, op, line);
    int off = chunk_pos(c->chunk);
    chunk_emit16(c->chunk, 0xFFFF, line);  /* placeholder */
    return off;
}

void patch_jump(Compiler *c, int placeholder) {
    int target = chunk_pos(c->chunk);
    if (target > 0xFFFF)
        scm_raise(V_FALSE, "compiler: jump target out of range (the function is too large)");
    chunk_patch16(c->chunk, placeholder, (uint16_t)target);
}

/* ── Scope / locals ──────────────────────────────────────────────────── */

void begin_scope(Compiler *c) { c->scope_depth++; }

/* Issue #570 diagnostic: CURRY_DEBUG_COMPILE_SYM=<name> logs, to stderr,
 * every place the compiler binds, drops or loads a variable of that name,
 * with the compiler's local list. Off unless the variable is set. */
static const char *dbg_compile_sym(void) {
    static int init = 0;
    static const char *s = NULL;
    if (!init) { s = getenv("CURRY_DEBUG_COMPILE_SYM"); init = 1; }
    return s;
}
static bool dbg_compile_match(val_t name) {
    const char *s = dbg_compile_sym();
    return s && vis_symbol(name) && strcmp(s, sym_cstr(name)) == 0;
}
static void dbg_compile_locals(const Compiler *c, const char *what, val_t name) {
    fprintf(stderr, "[curry-debug-compile] %s %s: compiler=%p fn=%s count=%d depth=%d locals=[",
            what, vis_symbol(name) ? sym_cstr(name) : "?", (const void *)c,
            c->chunk && c->chunk->name ? c->chunk->name : "(none)",
            c->local_count, c->scope_depth);
    for (int i = 0; i < c->local_count; i++)
        fprintf(stderr, "%s%s@%d", i ? " " : "",
                vis_symbol(c->locals[i].name) ? sym_cstr(c->locals[i].name) : "?",
                c->locals[i].depth);
    fprintf(stderr, "]\n");
}

/* Called by ir_emit_inline_call for each inlined parameter it names. With
 * CURRY_DEBUG_COMPILE_SYM set, logs every such binding (the name may be a
 * non-symbol if the parameter list was damaged). */
void dbg_compile_inline_bind(Compiler *c, int slot, val_t name) {
    if (!dbg_compile_sym()) return;
    if (vis_symbol(name)) {
        fprintf(stderr, "[curry-debug-compile] inline bind %s: slot=%d compiler=%p fn=%s count=%d depth=%d%s\n",
                sym_cstr(name), slot, (const void *)c,
                c->chunk && c->chunk->name ? c->chunk->name : "(none)",
                c->local_count, c->scope_depth,
                dbg_compile_match(name) ? " <== match" : "");
    } else {
        fprintf(stderr, "[curry-debug-compile] inline bind NOT A SYMBOL: val=0x%llx slot=%d compiler=%p fn=%s\n",
                (unsigned long long)name, slot, (const void *)c,
                c->chunk && c->chunk->name ? c->chunk->name : "(none)");
    }
}

void end_scope(Compiler *c, int line) {
    c->scope_depth--;
    int keep = c->local_count;
    while (keep > 0 && c->locals[keep - 1].depth > c->scope_depth) keep--;
    fixes_drop_from(c, keep);
    int n = 0;
    while (c->local_count > 0 &&
           c->locals[c->local_count - 1].depth > c->scope_depth) {
        chunk_local_debug_end(c->chunk,
                              c->locals[c->local_count - 1].dbg_idx,
                              chunk_pos(c->chunk));
        if (dbg_compile_match(c->locals[c->local_count - 1].name))
            dbg_compile_locals(c, "end_scope drops", c->locals[c->local_count - 1].name);
        c->local_count--;
        n++;
    }
    /* Slide TOS (the scope's result) past all the local slots below it. */
    if (n > 0)
        emit_ab(c, OP_SLIDE, (uint8_t)n, line);
    /* Local macros (let-syntax/letrec-syntax/internal define-syntax) leave
     * no VM stack footprint — just drop them from compile-time bookkeeping. */
    while (c->syntax_local_count > 0 &&
           c->syntax_locals[c->syntax_local_count - 1].depth > c->scope_depth)
        c->syntax_local_count--;
}

/* Grow a compiler table so index `count` is valid, capped at `max`. New
 * memory is zeroed (GC allocation). Callers have already checked count < max. */
static int grow_cap(int cap, int count, int max) {
    int n = cap ? cap * 2 : 8;
    if (n <= count) n = count + 1;
    return n > max ? max : n;
}

/* locals[] and known[] are parallel, so they grow together. */
static void ensure_local_capacity(Compiler *c) {
    if (c->local_count < c->local_cap) return;
    int n = grow_cap(c->local_cap, c->local_count, MAX_LOCALS);
    Local *l = (Local *)gc_alloc_scratch((size_t)n * sizeof(Local));
    KnownLambda *k = (KnownLambda *)gc_alloc_scratch((size_t)n * sizeof(KnownLambda));
    if (c->local_cap) {
        memcpy(l, c->locals, (size_t)c->local_cap * sizeof(Local));
        memcpy(k, c->known, (size_t)c->local_cap * sizeof(KnownLambda));
    }
    c->locals = l;  c->known = k;  c->local_cap = n;
}

static void ensure_upval_capacity(Compiler *c) {
    if (c->upval_count < c->upval_cap) return;
    int n = grow_cap(c->upval_cap, c->upval_count, MAX_UPVALS);
    UpvalDesc *u = (UpvalDesc *)gc_alloc_scratch((size_t)n * sizeof(UpvalDesc));
    if (c->upval_cap) memcpy(u, c->upvals, (size_t)c->upval_cap * sizeof(UpvalDesc));
    c->upvals = u;  c->upval_cap = n;
}

static void ensure_syntax_local_capacity(Compiler *c) {
    if (c->syntax_local_count < c->syntax_local_cap) return;
    int n = grow_cap(c->syntax_local_cap, c->syntax_local_count, MAX_SYNTAX_LOCALS);
    SyntaxLocal *s = (SyntaxLocal *)gc_alloc_scratch((size_t)n * sizeof(SyntaxLocal));
    if (c->syntax_local_cap) memcpy(s, c->syntax_locals, (size_t)c->syntax_local_cap * sizeof(SyntaxLocal));
    c->syntax_locals = s;  c->syntax_local_cap = n;
}

/* Register a macro visible from here to the end of the enclosing scope
 * (and to any nested lambda compiled within it, via resolve_macro's
 * walk up ->enclosing) — used by internal define-syntax and by
 * let-syntax/letrec-syntax. */
int add_syntax_local(Compiler *c, val_t name, val_t transformer) {
    /* These limits used to print a message and carry on with slot 0,
     * which compiled wrong code silently; a compile error is the only
     * safe answer (bytecode operands are one byte). */
    if (c->syntax_local_count == MAX_SYNTAX_LOCALS)
        scm_raise(V_FALSE, "compile: too many local macros in one scope (max %d)",
                  MAX_SYNTAX_LOCALS);
    ensure_syntax_local_capacity(c);
    SyntaxLocal *s = &c->syntax_locals[c->syntax_local_count];
    mark_name_bound(name);   /* #514 */
    s->name        = name;
    s->transformer = transformer;
    s->depth       = c->scope_depth;
    s->seq         = next_bind_seq();
    return c->syntax_local_count++;
}

/* #507: a counter stamped on every local variable and local macro when
 * it is bound, so the inner of two bindings of one name in the same
 * Compiler is the one with the larger number. Scopes nest, and end_scope
 * drops both kinds of binding together, so the most recently bound live
 * binding is the innermost one. */
static _Thread_local unsigned long bind_seq;
unsigned long next_bind_seq(void) { return ++bind_seq; }

static bool list_memq(val_t list, val_t x) {
    for (; vis_pair(list); list = vcdr(list))
        if (vcar(list) == x) return true;
    return false;
}

/* Is the head `name` a macro use here, and with which transformer? The
 * innermost binding of `name` decides (#507): walking this Compiler and
 * then each enclosing one, a local variable or parameter hides a macro
 * bound outside it (a local macro of an enclosing scope, a library's or
 * the global environment's macro), and a local macro (let-syntax,
 * letrec-syntax, a body's define-syntax) hides what is bound outside it.
 * Within one Compiler the later binding (Local::seq, SyntaxLocal::seq) is
 * the inner one. While the body prescan runs, the names the body defines
 * (prescan_vars) count as local variables of this Compiler, since their
 * slots are reserved only after the prescan has expanded the body. With
 * no local binding, a binding in the library's environment (target_env)
 * decides, whatever its value; then GLOBAL_ENV.
 *
 * Every place that asks "is this head a macro" calls this, so they cannot
 * disagree: classify_head, the prescan's expansion, ir_lower's
 * head_is_macro, expr_mentions_set_target.
 *
 * On a local-macro match, also marks Chunk::uses_local_macro (chunk.h) on
 * every compiler from `c` up to and including the one whose own
 * syntax_locals table owns the match -- not just `c->chunk` itself. The
 * LLVM JIT tier (src/llvm/codegen.cpp's emit_lambda) compiles a nested
 * lambda literal INLINE into its enclosing function's native code, so
 * every chunk whose own JIT promotion could pull this macro use in needs
 * the flag; maybe_jit_bcc (runtime.c) refuses such a chunk (issue #114).
 * Callers that only use the boolean result for analysis get the marking
 * too -- harmless, since a true result there means the same head will be
 * classified for real compilation of the same body. */
static bool macro_named(Compiler *c, val_t name, val_t *out_transformer) {
    if (!vis_symbol(name)) return false;
    if (c->prescan_vars != V_NIL && list_memq(c->prescan_vars, name))
        return false;
    for (Compiler *cc = name_may_be_local(name) ? c : NULL; cc; cc = cc->enclosing) {   /* #514 */
        int li = resolve_local(cc, name);
        int si = -1;
        for (int i = cc->syntax_local_count - 1; i >= 0; i--)
            if (cc->syntax_locals[i].name == name) { si = i; break; }
        if (si >= 0 && (li < 0 || cc->syntax_locals[si].seq > cc->locals[li].seq)) {
            *out_transformer = cc->syntax_locals[si].transformer;
            for (Compiler *m = c; m; m = m->enclosing) {
                m->chunk->uses_local_macro = true;
                if (m == cc) break;
            }
            return true;
        }
        if (li >= 0) return false;
    }
    if (c->chunk->target_env != V_VOID) {
        val_t *slot = env_lookup_slot(c->chunk->target_env, name);
        if (slot) {
            val_t v = env_slot_load(slot);
            if (!vis_syntax(v)) return false;
            modules_note_macro_use(name, slot);   /* a file's top level reaches GLOBAL_ENV */
            *out_transformer = as_syntax(v)->transformer;
            return true;
        }
    }
    val_t *slot = env_lookup_slot(GLOBAL_ENV, name);
    if (!slot) return false;
    val_t v = env_slot_load(slot);
    if (!vis_syntax(v)) return false;
    modules_note_macro_use(name, slot);
    *out_transformer = as_syntax(v)->transformer;
    return true;
}

/* Under the new expander every macro use is expanded before the compiler
 * sees the form, so a head is never a macro here: a name the expander left
 * as it is (a macro defined later in a top-level begin, #862; a program's
 * macro a library or an (environment ...) does not import, #782, #1038)
 * is a variable. */
bool resolve_macro(Compiler *c, val_t name, val_t *out_transformer) {
    if (expand_enabled()) return false;
    return macro_named(c, name, out_transformer);
}

/* What a define-syntax, let-syntax or letrec-syntax transformer expression
 * xfm means here. A name that a macro binds (a local one, or one in the
 * library or global environment) is that macro: an alias (#1017). The
 * expression is evaluated only otherwise; a macro's name evaluated as an
 * expression is not its transformer, and a local macro's name has no value
 * at all. */
val_t transformer_value(Compiler *c, val_t xfm) {
    val_t t;
    if (xfm == V_FALSE) return V_FALSE;   /* the new expander's local alias: nothing to run */
    if (vis_symbol(xfm) && macro_named(c, xfm, &t)) return t;   /* an alias */
    t = compile_time_eval(xfm);
    /* A name resolve_macro did not take, whose global value is a macro: a
     * local variable hides that macro here. Evaluated without the locals,
     * it gave the macro, which became a macro wrapped in another. */
    if (vis_symbol(xfm) && vis_syntax(t))
        scm_raise(V_FALSE, "define-syntax: %s is not a macro here (a local variable hides it)",
                  sym_cstr(xfm));
    return t;
}

/* Is name a macro of the old expander where the current form is compiled
 * (the library being compiled, then the global environment)? The new
 * expander passes a use of one through as data until 2b. */
bool compiler_global_macro_p(val_t name) {
    if (g_compile_target_env != V_VOID) {
        val_t *slot = env_lookup_slot(g_compile_target_env, name);
        if (slot) return vis_syntax(env_slot_load(slot));
    }
    val_t *slot = env_lookup_slot(GLOBAL_ENV, name);
    return slot && vis_syntax(env_slot_load(slot));
}

/* Is name bound to a value, not a macro, where the current form is
 * compiled (a program's own procedure named syntax-rules, say)? */
bool compiler_name_is_value(val_t name) {
    if (g_compile_target_env != V_VOID) {
        val_t *slot = env_lookup_slot(g_compile_target_env, name);
        if (slot) return !vis_syntax(env_slot_load(slot));
    }
    val_t *slot = env_lookup_slot(GLOBAL_ENV, name);
    return slot && !vis_syntax(env_slot_load(slot));
}

/* ---- Top-level definitions that hide a form (#557) ----
 * R7RS lets a program or library define a variable with the name of a
 * syntactic keyword; from then on, in that scope, the name is a variable.
 * Names of the forms the compiler handles itself are in two groups:
 *   - core syntax (quote, if, define, lambda, let, cond, ...): not
 *     overridable, a definition of one is an ordinary variable that the
 *     compiler never sees as a head. Code built from these forms by the
 *     compiler and by macros depends on their meaning.
 *   - the rest (when, unless, apply, values, receive, guard, ...): a
 *     top-level `define` of the name registers (target environment, name),
 *     and later forms in that environment treat the name as a variable.
 * A define-syntax of such a name registers it too, so a program's or
 * library's own macro of that name is used. A script registers a name when
 * its define is compiled, so the forms after it see it; a library body is
 * pre-scanned for define (modules.c), so there the order of its defines
 * does not matter, but a define-syntax takes over from its definition on,
 * as in a program. The names live on each environment (hidden_forms). */
#define SYM_DEFINED_GLOBAL 0x2u   /* Symbol::hdr.flags, see SYM_BOUND_LOCAL */

static bool form_name_overridable(val_t name) {
    return name == S_WHEN || name == S_UNLESS || name == S_DELAY ||
           name == S_DELAY_FORCE || name == S_VALUES || name == S_APPLY ||
           name == S_CALL_WITH_VALUES || name == S_PARAMETERIZE ||
           name == S_GUARD || name == S_RECEIVE || name == S_CASE_LAMBDA ||
           name == S_WITH_EXCEPTION_HANDLER || name == S_SYMBOLIC ||
           name == S_WITH_ASSUMPTIONS || name == S_DEFINE_RULE ||
           name == S_DEFINE_RULESET || name == S_DEFINE_ALGEBRA ||
           name == S_DEFINED_P;
}

/* The names are kept on each environment (EnvFrame.hidden_forms), so that
 * they die with it and nothing caps them: a global table kept every
 * environment alive and, full at 4096 entries, stopped recording without a
 * word, and each import of a library defining a form's name added one. */
static pthread_mutex_t g_shadow_lock = PTHREAD_MUTEX_INITIALIZER;

static val_t shadow_env_key(val_t target_env) {
    return target_env == V_VOID ? GLOBAL_ENV : target_env;
}

static bool env_hides(val_t env, val_t name) {
    if (!vis_env(env)) return false;
    pthread_mutex_lock(&g_shadow_lock);
    val_t l = as_env(env)->hidden_forms;
    bool found = false;
    for (; l && vis_pair(l) && !found; l = vcdr(l)) found = vcar(l) == name;
    pthread_mutex_unlock(&g_shadow_lock);
    return found;
}

void compiler_note_defined_name(val_t target_env, val_t name) {
    if (!vis_symbol(name) || !form_name_overridable(name)) return;
    val_t env = shadow_env_key(target_env);
    if (!vis_env(env)) return;
    pthread_mutex_lock(&g_shadow_lock);
    EnvFrame *f = as_env(env);
    val_t l = f->hidden_forms ? f->hidden_forms : V_NIL;
    bool found = false;
    for (val_t p = l; vis_pair(p) && !found; p = vcdr(p)) found = vcar(p) == name;
    if (!found) {
        GC_WB(f, hidden_forms, scm_cons(name, l));
        __atomic_fetch_or(&as_sym(name)->hdr.flags, SYM_DEFINED_GLOBAL, __ATOMIC_RELAXED);
    }
    pthread_mutex_unlock(&g_shadow_lock);
}

bool global_definition_hides(Compiler *c, val_t name) {
    if (!(__atomic_load_n(&as_sym(name)->hdr.flags, __ATOMIC_RELAXED) & SYM_DEFINED_GLOBAL))
        return false;
    return env_hides(shadow_env_key(c->chunk->target_env), name);
}

/* True if `name` was defined at top level in `env` as a hidden form name
 * (modules.c: an import of that name from a library hides the form too). */
bool compiler_name_defined_in(val_t env, val_t name) {
    if (!vis_symbol(name)) return false;
    if (!(__atomic_load_n(&as_sym(name)->hdr.flags, __ATOMIC_RELAXED) & SYM_DEFINED_GLOBAL))
        return false;
    return env_hides(shadow_env_key(env), name);
}

/* For the source-backend JIT (llvm/codegen.cpp), which classifies forms itself:
 * true if a top-level definition in the global environment hides the form. */
bool compiler_global_hides_form(val_t name) {
    if (!vis_symbol(name)) return false;
    if (!(__atomic_load_n(&as_sym(name)->hdr.flags, __ATOMIC_RELAXED) & SYM_DEFINED_GLOBAL))
        return false;
    return env_hides(GLOBAL_ENV, name);
}

/* For the new expander (expand.c), which classifies heads before the
 * compiler sees them: does a top-level definition where the current form is
 * compiled hide the form name? And: record one, met while expanding a
 * script whose earlier forms are not compiled yet. */
bool compiler_form_hidden(val_t name) {
    return vis_symbol(name) && form_name_overridable(name) &&
           compiler_name_defined_in(g_compile_target_env, name);
}
void compiler_note_form_defined(val_t name) {
    compiler_note_defined_name(g_compile_target_env, name);
}
/* Whether a top-level definition (define or define-syntax) of name hides
 * the form of that name: for the new expander's define-syntax. */
bool compiler_form_overridable(val_t name) {
    return vis_symbol(name) && form_name_overridable(name);
}

/* Called as a top-level (define ...) is compiled, before its value, so the
 * body of (define (when x) ... (when ...)) already sees the new meaning. */
void compiler_note_toplevel_define(Compiler *c, val_t args) {
    if (c->enclosing || c->scope_depth != 0 || !vis_pair(args)) return;
    val_t target = vcar(args);
    if (vis_pair(target)) target = vcar(target);
    compiler_note_defined_name(c->chunk->target_env, target);
}

bool keyword_shadowed(Compiler *c, val_t form) {
    if (!vis_pair(form) || !vis_symbol(vcar(form))) return false;
    if (pair_generated(form)) return false;
    val_t name = vcar(form);
    if (c->prescan_vars != V_NIL && list_memq(c->prescan_vars, name)) return true;
    if (name_may_be_local(name)) {   /* #514: never-bound names skip the walk */
        for (Compiler *cc = c; cc; cc = cc->enclosing) {
            if (resolve_local(cc, name) >= 0) return true;
            for (int i = 0; i < cc->syntax_local_count; i++)
                if (cc->syntax_locals[i].name == name) return true;
        }
    }
    return global_definition_hides(c, name);
}

val_t form_keyword(Compiler *c, val_t form) {
    return keyword_shadowed(c, form) ? V_FALSE : lang_translate(vcar(form));
}

void check_call_argc(int argc) {
    if (argc > MAX_CALL_ARGS)
        scm_raise(V_FALSE, "compile: too many arguments in one call (%d, max %d); "
                  "use apply with a list for more", argc, MAX_CALL_ARGS);
}

int add_local(Compiler *c, val_t name) {
    if (c->local_count == MAX_LOCALS)
        scm_raise(V_FALSE, "compile: too many local variables in one procedure (max %d)",
                  MAX_LOCALS);
    ensure_local_capacity(c);
    Local *l = &c->locals[c->local_count];
    mark_name_bound(name);   /* #514 */
    l->name     = name;
    l->depth    = c->scope_depth;
    l->captured = false;
    l->box_id   = -1;
    l->boxed    = false;
    l->pending_init = false;
    l->seq      = next_bind_seq();
    l->dbg_idx  = chunk_local_debug_add(c->chunk, name, c->local_count,
                                        chunk_pos(c->chunk));
    /* Tier 2.3: this physical slot may have most recently held some other,
     * unrelated local from an already-exited scope with a live
     * known-lambda registration (known[] is keyed by physical slot index,
     * not by variable identity) -- clear it so `name` doesn't inherit
     * that stale entry. */
    c->known[c->local_count].valid = false;
    if (dbg_compile_match(name)) dbg_compile_locals(c, "add_local", name);
    return c->local_count++;
}

/* Tier 2.3 local inliner: reserves a compile-time-only placeholder local
 * slot -- no bytecode emitted, no name, never resolvable by
 * resolve_local -- for a value that is CURRENTLY sitting on the real VM
 * stack but isn't itself a named local: specifically, an already-emitted
 * sibling argument of a call/self-tail-call/tail-call whose OWN
 * evaluation isn't finished yet (more arguments remain to be compiled
 * before the single call/self-tail-call instruction consumes all of
 * them at once).
 *
 * Why this is needed: add_local (and therefore ir_emit_inline_call,
 * which uses it to bind an inlined call's params) assumes `c->local_count`
 * always equals the TRUE current depth of the real VM stack relative to
 * this frame's base -- i.e. that nothing is sitting on the stack above
 * `c->locals[c->local_count-1]` except what add_local itself put there.
 * That invariant holds for every call site that existed before Tier 2.3:
 * a lambda body's own params/internal-defines are the ONLY things ever
 * on the stack when add_local runs, because any nested lambda/let/letrec
 * gets its OWN brand-new child Compiler with local_count starting fresh
 * at 0, and CALLING CONVENTION guarantees that child's frame->slots base
 * is computed fresh (vm->sp - argc) at the exact moment of the real
 * OP_CALL that creates it -- so nothing else can possibly be pending.
 *
 * The local inliner breaks that guarantee: it's the first thing that can
 * call add_local against the SAME, already-in-progress Compiler `c`
 * while evaluating one of several sibling arguments to an OUTER call
 * still being accumulated on the stack (e.g. `(+ (square 3) (square
 * 4))`: while inlining the second `(square 4))`, the first `(square 3))`'s
 * already-computed result is sitting on the stack, untracked by
 * `c->local_count`, and inlining's own add_local would otherwise
 * silently claim that SAME physical stack slot for the second call's own
 * `x` -- confirmed as a real, reproduced miscompilation (`(+ (square 3)
 * (square 4))` returned 90 instead of 25) before this fix.
 *
 * Bracketing every call-argument-evaluation loop with
 * reserve_pending_slot (after each argument is pushed) and
 * release_pending_slots (once, right before the real call instruction
 * that actually consumes them) keeps `c->local_count` accurate for the
 * whole time a nested inline call might run, without emitting any extra
 * bytecode -- the real call instruction consumes the runtime values
 * regardless of how compile-time bookkeeping numbered them. */
/* Capacity note (flagged by independent code review): this is now called
 * for every argument of every call, self-tail-call, and tail/ordinary
 * call -- not just at an inlined call site -- so it widens exposure to
 * MAX_LOCALS(256) overflow beyond what add_local alone already risked
 * (which has the IDENTICAL "silently return an aliased, already-in-use
 * slot on overflow" behavior, unchanged by this file, and whose callers
 * likewise don't check for it). None of this function's own call sites
 * check its -1 return either. Reaching this in practice requires an
 * extreme, deliberately-pathological program (on the order of 256
 * simultaneously pending call arguments to a single call site) -- not
 * something realistic hand-written or generated Scheme code produces --
 * and the actual array accesses here and in add_local are always
 * guarded before the write (see both functions' own bounds checks), so
 * this cannot produce an out-of-bounds access; the failure mode, if ever
 * reached, is a wrong compile of that one pathological call site, with
 * add_local's existing "too many locals" diagnostic on stderr. Accepted
 * as a pre-existing class of limitation this landing makes marginally
 * easier to reach, not a new one -- a proper fix (making Compiler-level
 * local-slot exhaustion a clean, callable-checked failure everywhere,
 * not just here) is a broader change than this landing's own scope. */
int reserve_pending_slot(Compiler *c) {
    if (c->local_count == MAX_LOCALS) return -1;
    ensure_local_capacity(c);
    int slot = c->local_count++;
    c->locals[slot].name     = V_FALSE;   /* never matches a real name */
    c->locals[slot].captured = false;
    c->locals[slot].box_id   = -1;
    c->locals[slot].boxed    = false;
    c->locals[slot].pending_init = false;
    /* Must match c->scope_depth (the CURRENT depth, not deeper): this
     * physical array slot may retain a stale, deeper .depth value from
     * whatever local last occupied it (e.g. an earlier sibling argument's
     * own inlined call's param, already popped). end_scope only pops
     * locals whose depth is STRICTLY GREATER than the scope it's
     * exiting -- setting depth to the current level makes this
     * placeholder look like it belongs to an OUTER scope, so a nested
     * inline call's own end_scope correctly leaves it alone instead of
     * wrongly popping/OP_SLIDE-ing it away along with its own real
     * locals (confirmed as a second real bug, caught immediately after
     * fixing the first: manifested as a runtime type error instead of a
     * silently wrong numeric result). */
    c->locals[slot].depth    = c->scope_depth;
    c->known[slot].valid     = false;
    return slot;
}

void release_pending_slots(Compiler *c, int saved_local_count) {
    if (dbg_compile_sym())
        for (int i = saved_local_count; i < c->local_count; i++)
            if (dbg_compile_match(c->locals[i].name))
                dbg_compile_locals(c, "release_pending_slots drops", c->locals[i].name);
    c->local_count = saved_local_count;
}

/* Mark the most-recently added local as initialised at current depth */
void mark_initialised(Compiler *c) {
    if (c->local_count > 0)
        c->locals[c->local_count - 1].depth = c->scope_depth;
}

/* ── Upvalue resolution ───────────────────────────────────────────────── */

int add_upvalue(Compiler *c, int index, bool is_local, val_t name) {
    for (int i = 0; i < c->upval_count; i++)
        if (c->upvals[i].index == index && c->upvals[i].is_local == is_local)
            return i;
    if (c->upval_count == MAX_UPVALS)
        scm_raise(V_FALSE, "compile: a procedure captures too many variables (max %d)",
                  MAX_UPVALS);
    ensure_upval_capacity(c);
    c->upvals[c->upval_count].index    = index;
    c->upvals[c->upval_count].is_local = is_local;
    c->upvals[c->upval_count].name     = name;
    c->upvals[c->upval_count].boxed    = false;
    c->chunk->upval_count = ++c->upval_count;
    return c->upval_count - 1;
}

int resolve_local(Compiler *c, val_t name) {
    for (int i = c->local_count - 1; i >= 0; i--)
        if (c->locals[i].name == name) return i;
    return -1;
}

/* Tier 2.3 local inliner: unconditionally invalidates any known-lambda
 * registration for `name`, walking the ->enclosing chain -- a set!
 * reaching a local via an upvalue (mutated from a NESTED closure, not the
 * frame that originally bound it) must still poison the registration, or
 * a stale, now-wrong known[] entry stays live after a real mutation. No
 * re-marking after poisoning: deliberately simple and conservative. */
void poison_known(Compiler *c, val_t name) {
    if (!name_may_be_local(name)) return;   /* #514 */
    for (Compiler *cc = c; cc; cc = cc->enclosing) {
        int slot = resolve_local(cc, name);
        if (slot >= 0) { cc->known[slot].valid = false; return; }
    }
}

int resolve_upvalue(Compiler *c, val_t name) {
    check_c_stack_depth("compile");
    if (!c->enclosing) return -1;
    if (!name_may_be_local(name)) return -1;   /* #514: never a local, so a global */
    int local = resolve_local(c->enclosing, name);
    if (local >= 0) {
        c->enclosing->locals[local].captured = true;
        box_mark_captured(c->enclosing, local);
        int u = add_upvalue(c, local, true, name);
        c->upvals[u].boxed = c->enclosing->locals[local].boxed;
        return u;
    }
    int up = resolve_upvalue(c->enclosing, name);
    if (up >= 0) {
        int u = add_upvalue(c, up, false, name);
        c->upvals[u].boxed = c->enclosing->upvals[up].boxed;
        return u;
    }
    return -1;
}

/* Read-only version of resolve_upvalue's reachability check: does `name`
 * resolve as a local anywhere up the ->enclosing chain, without any of
 * resolve_upvalue's own side effects (marking the enclosing local
 * captured, registering a real upvalue-capture descriptor in
 * c->upvals[]/chunk->upval_count). For a caller that only needs to know
 * WHETHER a name is reachable, not to actually load it -- compile_defined_p
 * is the motivating case (see its own comment): calling the mutating
 * resolve_upvalue there to answer a boolean query gave every closure
 * containing a (defined? outer-var) check a real, otherwise-unused
 * upvalue capture, needlessly enlarging it (independent code review). */
bool is_upvalue_reachable(Compiler *c, val_t name) {
    if (!name_may_be_local(name)) return false;   /* #514 */
    for (Compiler *cc = c->enclosing; cc; cc = cc->enclosing)
        if (resolve_local(cc, name) >= 0) return true;
    return false;
}

/* ── Variable load / store ───────────────────────────────────────────── */

void emit_load(Compiler *c, val_t name, int line) {
    int local = resolve_local(c, name);
    if (local >= 0 && c->locals[local].depth < 0) {
        /* A letrec or internal-define variable read in the same function before its
         * init has run (depth -1): (letrec ((a b) (b 1)) a). Raise when the read
         * runs, not when it compiles, so a branch that is never taken still works.
         * A read from a nested lambda goes through an upvalue and is not checked:
         * it may well run after the init (#752). */
        emit_constop(c, OP_LOAD_GLOBAL, chunk_add_const(c->chunk, sym_intern_cstr("%unassigned-variable")), line);
        emit_const(c, name, line);
        emit_ab(c, OP_CALL, 1, line);
        return;
    }
    if (local >= 0) {
        emit_ab(c, OP_LOAD_LOCAL, (uint8_t)local, line);
        if (c->locals[local].boxed) emit(c, OP_UNBOX, line);
        return;
    }
    int up = resolve_upvalue(c, name);
    if (up >= 0) {
        emit_ab(c, OP_LOAD_UP, (uint8_t)up, line);
        if (c->upvals[up].boxed) emit(c, OP_UNBOX, line);
        return;
    }
    if (dbg_compile_match(name)) dbg_compile_locals(c, "emit_load GLOBAL", name);
    emit_constop(c, OP_LOAD_GLOBAL, chunk_add_const(c->chunk, name), line);
}

void emit_store(Compiler *c, val_t name, int line) {
    box_mark_assigned(c, name);
    int local = resolve_local(c, name);
    if (local >= 0) {
        if (c->locals[local].boxed) {   /* [value] -> [value, box] -> [] */
            emit_ab(c, OP_LOAD_LOCAL, (uint8_t)local, line);
            emit(c, OP_BOX_SET, line);
        } else {
            emit_ab(c, OP_STORE_LOCAL, (uint8_t)local, line);
        }
        return;
    }
    int up = resolve_upvalue(c, name);
    if (up >= 0) {
        if (!c->upvals[up].boxed) {
            /* A closure holds a copy of what it captured, so a set! of a
             * captured variable needs its box. This pass did not give it one
             * (box_mark_assigned above has asked for it), so compile_boxed
             * throws this pass's code away and compiles the form again with
             * the box: the store below is never run. A local that can have no
             * box would be miscompiled. */
            if (box_id_of(c, name) < 0)
                scm_raise(V_FALSE,
                          "compile: internal error: set! of the captured variable %s, "
                          "which cannot be given a box; please report it", sym_cstr(name));
            emit(c, OP_POP, line);
            return;
        }
        emit_ab(c, OP_LOAD_UP, (uint8_t)up, line);
        emit(c, OP_BOX_SET, line);
        return;
    }
    emit_constop(c, OP_STORE_GLOBAL, chunk_add_const(c->chunk, name), line);
}

static void emit_slot_store(Compiler *c, int slot, int line) {
    if (c->locals[slot].boxed) {   /* [value] -> [value, box] -> [] */
        emit_ab(c, OP_LOAD_LOCAL, (uint8_t)slot, line);
        emit(c, OP_BOX_SET, line);
    } else {
        emit_ab(c, OP_STORE_LOCAL, (uint8_t)slot, line);
    }
}

/* ── Closures that captured a placeholder (FreeFix) ─────────────────────
 * Section 4 of docs/thoughts/flat-closures-2026-12-21.md. A body define, a
 * letrec binding and a named let's loop name get a slot holding a
 * placeholder before their value is computed (Local::pending_init). A
 * closure made in between captures the placeholder. emit_closure records
 * each such capture; emit_init_store, at the local's store, either emits an
 * OP_FIX_FREE that gives the closure the value, or marks the local for a
 * box (BOX_UNINIT), and the next pass boxes it, so the closure captures
 * the box. A boxed local records nothing: its box exists from the start. */

static void fix_unfixable(Compiler *c, const FreeFix *f) {
    box_mark_uninit(f->box_id, c->locals[f->slot].name);
}

/* Closures waiting for a local at slot >= from, or stored in one, are
 * not fixed up (the scope or function is ending): their locals get boxes. */
void fixes_drop_from(Compiler *c, int from) {
    int k = 0;
    for (int i = 0; i < c->fix_count; i++) {
        FreeFix *f = &c->fixes[i];
        if (f->slot >= from || f->target >= from) fix_unfixable(c, f);
        else c->fixes[k++] = *f;
    }
    c->fix_count = k;
}

/* Scan the code emitted since the last scan, each instruction once, for
 * what emit_init_store needs: where the last instruction that is not inert
 * starts, and where each local slot was last stored or loaded. Inert is
 * everything a run of define stores, closures and boxes emits; anything
 * else (a call, a jump, an arithmetic op that may raise to a handler) could
 * run a closure or copy its captured values. Code is only ever appended, and
 * patching a jump changes no opcode, so what was scanned stays right. */
static void fix_scan(Compiler *c) {
    const Chunk *ch = c->chunk;
    if (!c->scan_touch) {
        c->scan_touch = (int *)gc_alloc_atomic(MAX_LOCALS * sizeof(int));
        for (int i = 0; i < MAX_LOCALS; i++) c->scan_touch[i] = -1;
    }
    int pc = c->scan_pc;
    while (pc < ch->code_len) {
        int n = chunk_operand_len(ch, pc);
        if (n < 0) { c->scan_bad = ch->code_len; pc = ch->code_len; break; }
        switch ((OpCode)opcode_narrow(ch->code[pc])) {
        case OP_STORE_LOCAL: case OP_LOAD_LOCAL:
            c->scan_touch[ch->code[pc + 1]] = pc;
            break;
        case OP_VOID: case OP_POP: case OP_CLOSURE: case OP_BOX_LOCAL:
        case OP_BOX_SET: case OP_UNBOX:
        case OP_FIX_FREE: case OP_CONST: case OP_TRUE: case OP_FALSE: case OP_NIL:
            break;
        default:
            c->scan_bad = pc;
            break;
        }
        pc += 1 + n;
    }
    c->scan_pc = pc;
}

void emit_closure(Compiler *parent, const Compiler *child, Chunk *ch, int line) {
    int ci = chunk_add_const(parent->chunk, (val_t)(uintptr_t)ch);
    int start = chunk_pos(parent->chunk);
    emit_constop(parent, OP_CLOSURE, ci, line);
    for (int i = 0; i < child->upval_count; i++) {
        chunk_emit(parent->chunk, child->upvals[i].is_local ? 1 : 0, line);
        chunk_emit(parent->chunk, (uint8_t)child->upvals[i].index,   line);
    }
    int end = chunk_pos(parent->chunk);
    for (int i = 0; i < child->upval_count; i++) {
        if (!child->upvals[i].is_local) continue;
        int slot = child->upvals[i].index;
        Local *l = &parent->locals[slot];
        if (!l->pending_init || l->boxed) continue;
        if (parent->fix_count == parent->fix_cap) {
            int ncap = parent->fix_cap ? parent->fix_cap * 2 : 8;
            FreeFix *nf = (FreeFix *)gc_alloc_atomic((size_t)ncap * sizeof(FreeFix));
            if (parent->fix_count)
                memcpy(nf, parent->fixes, (size_t)parent->fix_count * sizeof(FreeFix));
            parent->fixes = nf; parent->fix_cap = ncap;
        }
        parent->fixes[parent->fix_count++] =
            (FreeFix){ .slot = slot, .box_id = l->box_id, .index = i, .start = start,
                       .end = end, .target = -1, .after = -1 };
    }
}

/* The value of a pending_init local is on top of the stack: store it, then
 * give it to the closures that captured its placeholder. */
void emit_init_store(Compiler *c, int slot, int line) {
    int here = chunk_pos(c->chunk);
    fix_scan(c);   /* up to here: the range a fix-up checks ends here */
    /* A closure made by the instruction just before is this local's value. */
    for (int i = 0; i < c->fix_count; i++)
        if (c->fixes[i].target < 0 && c->fixes[i].end == here)
            c->fixes[i].target = slot;
    emit_slot_store(c, slot, line);
    int after = chunk_pos(c->chunk);
    for (int i = 0; i < c->fix_count; i++)
        if (c->fixes[i].target == slot && c->fixes[i].after < 0)
            c->fixes[i].after = after;
    c->locals[slot].pending_init = false;
    int k = 0;
    for (int i = 0; i < c->fix_count; i++) {
        FreeFix *f = &c->fixes[i];
        if (f->slot != slot) { c->fixes[k++] = *f; continue; }
        /* The target's store is either this one (after == the position
         * after it) or an earlier one; the range checked starts after it. */
        /* The fix-up is right only if the target still holds this closure,
         * not yet run, when it runs:
         * - no jump or handler lands in (OP_CLOSURE, here]: every path here
         *   made the closure and stored it (an `if` whose other branch is
         *   some other value would otherwise get the fix-up). Every target
         *   is patched when the code reaches it, so all are <= here, and the
         *   largest one so far is enough;
         * - after the target's store, nothing that is not inert, and no
         *   access to the target slot (a set! of it is a STORE_LOCAL, or a
         *   LOAD_LOCAL and BOX_SET). The range ends here for another
         *   target, and is empty when the closure fixes its own variable. */
        int to = f->target == slot ? f->after : here;
        if (f->target >= 0 && f->after >= 0 &&
            c->chunk->max_label <= f->start &&
            (to == f->after ||
             (c->scan_bad < f->after && c->scan_touch[f->target] < f->after))) {
            chunk_emit(c->chunk, OP_FIX_FREE, line);
            chunk_emit(c->chunk, (uint8_t)f->target, line);
            chunk_emit(c->chunk, (uint8_t)f->index,  line);
            chunk_emit(c->chunk, (uint8_t)slot,      line);
        } else {
            fix_unfixable(c, f);
        }
    }
    c->fix_count = k;
}

void emit_slot_load(Compiler *c, int slot, int line) {
    emit_ab(c, OP_LOAD_LOCAL, (uint8_t)slot, line);
    if (c->locals[slot].boxed) emit(c, OP_UNBOX, line);
}

/* ── Parameter list helpers ───────────────────────────────────────────── */

/* Returns arity; -1 if rest param (improper list).
   Declares each param as a local in c. */
/* The parameters of one lambda are the only locals its fresh Compiler has
 * while they are being added, so a name already there is a repeat:
 * (lambda (x x) x) is an error (#752). */
static void param_check_unique(Compiler *c, val_t name) {
    for (int i = 0; i < c->local_count; i++)
        if (c->locals[i].name == name)
            scm_raise(V_FALSE, "lambda: duplicate parameter %s", sym_cstr(name));
}

int compile_params(Compiler *c, val_t params) {
    int arity = 0;
    val_t p = params;
    while (vis_pair(p)) {
        val_t name = vcar(p);
        if (!vis_symbol(name)) {
            scm_raise(V_FALSE, "lambda: a parameter must be a symbol");
        }
        param_check_unique(c, name);
        add_local(c, name);
        mark_initialised(c);
        box_bind(c, c->local_count - 1);
        arity++;
        p = vcdr(p);
    }
    if (!vis_nil(p)) {
        /* Rest parameter: (lambda (a b . rest) ...) */
        /* (lambda 5 ...) and (lambda (a . 5) ...) were taken as variadic
         * with nothing bound; let*-values and receive pass their formals
         * here, so they were accepted too. */
        if (!vis_symbol(p))
            scm_raise(V_FALSE, "lambda: a rest parameter must be a symbol");
        param_check_unique(c, p);
        add_local(c, p);
        mark_initialised(c);
        box_bind(c, c->local_count - 1);
        return -(arity + 1);  /* negative signals variadic */
    }
    return arity;
}

/* ── Lambda compilation ───────────────────────────────────────────────── */

/* Best-effort: if `form`'s head is a macro (not already one of the
 * define-family keywords or `symbolic`, which the caller already
 * recognizes without expansion), expand it and re-check, repeatedly, up
 * to a bounded number of steps. Returns the possibly-expanded form.
 *
 * Why this exists: lambda_prescan below decides what to reserve as a
 * letrec*-style local purely by matching a form's head against a fixed
 * list of literal special-form symbols (S_DEFINE, S_DEFINE_VALUES, ...)
 * -- correct only for a literal `(define ...)`, not for a user macro
 * that itself EXPANDS to one (e.g. `(define-foreign-library name path)`
 * expanding to `(define name (%ffi-load path))`). Without this, a macro-
 * expanded internal define compiled through the VM silently doesn't bind
 * anything: no slot gets reserved here, so when compile_seq later
 * expands the same form for real and compiles the resulting `(define
 * ...)`, compile_define's "no pre-declared slot" fallback path doesn't
 * follow the same reservation protocol every other internal define
 * relies on, and the store lands somewhere the body's later reference to
 * the name never reads back correctly (GitHub issue #253; the tree-
 * walker -- eval.c -- has no equivalent prescan and was never affected).
 *
 * Uses the exact same three-tier macro lookup (local syntax -> chunk's
 * target_env -> GLOBAL_ENV) as ir_lower.c's head_is_macro / compiler_
 * classic.c's own inline SF_MACRO lookup, and the same apply()-the-
 * transformer expansion call (with the same sr_current_env save/restore
 * for template hygiene) compiler_classic.c's SF_MACRO case already uses
 * for the real, authoritative expansion -- this is deliberately a SEPARATE
 * expansion, not a cache of that one: the two run independently (this
 * one discarded after prescan, that one driving actual codegen), which
 * is safe because a macro of this shape (the caller's own argument
 * substituted directly as the bound name, not synthesized) binds the
 * identical symbol both times -- the only thing this function's result
 * is used for is discovering that name early enough to reserve its slot.
 * Never raises: expansion failure here just means "give up, don't
 * expand" (`form` unchanged) -- a genuinely malformed macro use still
 * gets a real, properly-reported error when compile_seq expands it again
 * for real; this prescan step is not the place to report it.
 *
 * Iteration cap: deliberately generous (100000), not a tight "this
 * shouldn't normally happen" guard -- compile_seq's own real SF_MACRO
 * expansion (compiler_classic.c) recurses with NO analogous step bound
 * at all, so a tight cap here doesn't just guard against pathological
 * input, it silently REINTRODUCES issue #253 for any well-behaved
 * macro-to-macro indirection chain deeper than the cap (confirmed via a
 * 70-level macro-redirection chain during review: a 64-iteration cap
 * left the 70th level's define unrecognized here while the real pass
 * still expanded and compiled it, exactly the original bug). A
 * genuinely pathological or non-terminating macro is still bounded by
 * the same safety net the real pass already relies on for the identical
 * apply() call -- the C-stack-depth guard's own stack-overflow
 * exception (see check_c_stack_depth, src/runtime.c) -- caught here by
 * the existing SCM_PROTECT below the same as any other expansion
 * failure. This cap exists only so the function is provably terminating
 * on its own, not as the thing actually expected to stop a runaway
 * expansion in practice. */
static val_t prescan_macroexpand_defines(Compiler *c, val_t form) {
    for (int steps = 0; steps < 100000; steps++) {
        if (!vis_pair(form) || !vis_symbol(vcar(form))) return form;
        /* A head a local binding hides is no keyword (#557), but it may
         * still be a local macro, which resolve_macro finds. */
        val_t head = keyword_shadowed(c, form) ? vcar(form) : lang_translate(vcar(form));
        if (keyword_shadowed(c, form)) {
            /* fall through to the macro lookup */
        } else if (head == S_DEFINE || head == S_DEFINE_SYNTAX || head == S_DEFINE_VALUES ||
            head == S_DEFINE_RECORD_TYPE || head == S_DEFINE_RULE ||
            head == S_DEFINE_RULESET || head == S_DEFINE_ALGEBRA || head == S_SYMBOLIC)
            return form; /* already recognized as-is -- nothing to expand */

        val_t transformer;
        if (!resolve_macro(c, head, &transformer)) return form;

        ExnHandler h;
        val_t expanded = V_FALSE;
        bool raised = false;
        val_t saved_sr_env = sr_get_current_env();
        sr_set_current_env(c->chunk->target_env != V_VOID ? c->chunk->target_env : GLOBAL_ENV);
        SCM_PROTECT(h,
            expanded = sc_apply_transformer(transformer, form),
            raised = true);
        sr_set_current_env(saved_sr_env);
        if (raised) return form;
        /* Kept for the real compile, which uses this expansion when it
         * resolves the head to the same transformer (#501). */
        if (c->prescan_expansions == V_NIL) c->prescan_expansions = hash_make(SET_CMP_EQ);
        hash_set(c->prescan_expansions, form, scm_cons(transformer, expanded));
        form = expanded;
    }
    return form; /* expansion budget exhausted -- back off, let the real pass report it */
}

/* Remove and return the value stored for `key` (compared by identity) in
 * the alist *list; V_VOID if there is none. */
static val_t take_entry(val_t *list, val_t key) {
    val_t prev = V_FALSE;
    for (val_t p = *list; vis_pair(p); prev = p, p = vcdr(p)) {
        val_t entry = vcar(p);
        if (vcar(entry) == key) {
            if (prev == V_FALSE) *list = vcdr(p);
            else GC_WB(as_pair(prev), cdr, vcdr(p));
            return vcdr(entry);
        }
    }
    return V_VOID;
}

/* The expansion the body prescan made for the macro use `form` (the same
 * cell, compared by identity), removed from the table; V_VOID if there is
 * none, or if the prescan expanded it with a different transformer than
 * `transformer`, the one the real compile resolved (a body-local macro the
 * prescan does not build shadowing a global one, or the same cell reached
 * again inside a let-syntax). Each entry is used once: a cell compiled a
 * second time (a template that copies a subform) is expanded afresh, as
 * before. (#501) */
val_t take_prescan_expansion(Compiler *c, val_t form, val_t transformer) {
    if (c->prescan_expansions == V_NIL) return V_VOID;
    val_t e = hash_ref(c->prescan_expansions, form, V_VOID);
    if (e == V_VOID) return V_VOID;
    hash_delete(c->prescan_expansions, form);
    if (vcar(e) != transformer) return V_VOID;
    return vcdr(e);
}

/* The transformer the body prescan built for the body-local
 * (define-syntax name (syntax-rules ...)) whose operand list is `args`
 * (the cdr of the form, compared by identity), removed from the table;
 * V_VOID if there is none. compile_define_syntax uses it, so a macro use
 * the prescan expanded with it resolves to the same transformer. (#501) */
/* Each prescan_syntax entry is (args . (value . failed)): failed is #t
 * when evaluating the transformer expression raised in the prescan, and
 * value is then the condition, which the real compile raises instead of
 * evaluating the expression again (#509: evaluating it twice made a
 * transformer whose own body has a failing define-syntax cost 2^depth
 * evaluations). The flag is part of the entry, not of the value, so no
 * transformer value can pass for a failure. */
static val_t prescan_entry(val_t value, bool failed) {
    return scm_cons(value, failed ? V_TRUE : V_FALSE);
}

val_t take_prescan_syntax(Compiler *c, val_t args, bool *failed) {
    val_t e = take_entry(&c->prescan_syntax, args);
    *failed = false;
    if (e == V_VOID) return V_VOID;
    *failed = vcdr(e) == V_TRUE;
    return vcar(e);
}

/* True if a body define of `name` already has its slot reserved in this
 * prescan (a name defined twice in one body gets one slot, #494). */
static bool prescan_reserved(Compiler *c, val_t name) {
    for (int i = c->local_count - 1; i >= 0 && c->locals[i].depth < 0; i--)
        if (c->locals[i].name == name) return true;
    return false;
}

/* Reserve an uninitialised local slot for a body define of `name`; in the
 * dry pass (#501) only add the name to *collect. */
static void prescan_reserve(Compiler *c, val_t name, int line, val_t *collect) {
    if (collect) { *collect = scm_cons(name, *collect); return; }
    add_local(c, name);
    c->locals[c->local_count - 1].depth = -1; /* uninitialised */
    c->locals[c->local_count - 1].pending_init = true;
    emit(c, OP_VOID, line); /* reserve stack slot */
    box_bind(c, c->local_count - 1);   /* #448: boxed if captured and assigned */
}

/* The forms of a body as the prescan sees them: a (begin ...) at body level
 * is spliced in (R7RS: its definitions are the body's definitions, #497), and
 * a macro use that expands to a define or a begin is expanded. Used only to
 * find what to reserve; the real compile still sees the original forms. */
static void form_defined_names(Compiler *c, val_t form, val_t *names, int *count);

static void prescan_flatten(Compiler *c, val_t body, val_t *rev) {
    check_c_stack_depth("compile");
    for (; vis_pair(body); body = vcdr(body)) {
        val_t form = prescan_macroexpand_defines(c, vcar(body));
        if (vis_pair(form) && vis_symbol(vcar(form)) &&
            form_keyword(c, form) == S_BEGIN && scm_list_length(vcdr(form)) >= 0)
            prescan_flatten(c, vcdr(form), rev);
        else {
            /* The names of every definition reached, also one a macro use
             * produced or one inside a (begin ...) a macro produced, hide
             * a global macro in the rest of the body from now on (#507). */
            form_defined_names(c, form, &c->prescan_vars, &c->prescan_var_count);
            /* A body-local (define-syntax n transformer) is registered now,
             * so a later macro use in the same body that expands to a
             * define is expanded here too (#498) -- whatever the
             * transformer is: syntax-rules, or a procedure such as a
             * syntax-case lambda (#509). compile_define_syntax takes the
             * transformer built here (take_prescan_syntax) instead of
             * evaluating the expression again. A failure is left for that
             * real pass to report. */
            if (vis_pair(form) && vis_symbol(vcar(form)) &&
                form_keyword(c, form) == S_DEFINE_SYNTAX &&
                scm_list_length(form) == 3 && vis_symbol(vcar(vcdr(form)))) {
                val_t xfm = vcar(vcdr(vcdr(form)));
                {
                    /* Built as compile_define_syntax builds it: its own name
                     * and the body's variables are not renamed in its
                     * templates. The real compile uses the expansions made
                     * with it (#501), so they must be the same. */
                    val_t name = vcar(vcdr(form));
                    val_t saved_locals = sr_get_current_local_macros();
                    val_t saved_vars   = sr_get_current_local_vars();
                    val_t vars = with_visible_local_macros(c, visible_local_names(c));
                    for (val_t p = c->prescan_vars; vis_pair(p); p = vcdr(p))
                        vars = scm_cons(vcar(p), vars);
                    for (val_t p = c->prescan_macros; vis_pair(p); p = vcdr(p))
                        vars = scm_cons(vcar(p), vars);
                    sr_set_current_local_macros(scm_cons(name, saved_locals));
                    sr_set_current_local_vars(vars);
                    ExnHandler h;
                    bool raised = false;
                    val_t t = V_VOID;
                    /* In the second pass, a transformer the first pass
                     * built that does not depend on the local names (not
                     * syntax-rules), or a failure, is reused. */
                    val_t reuse = V_VOID;
                    for (val_t p = c->prescan_reuse; vis_pair(p); p = vcdr(p))
                        if (vcar(vcar(p)) == vcdr(form)) {
                            val_t e = vcdr(vcar(p)), l, r, el;
                            if (vcdr(e) == V_TRUE ||
                                !sr_transformer_data(vcar(e), &l, &r, &el))
                                reuse = e;
                            break;
                        }
                    if (reuse != V_VOID) {
                        t = vcar(reuse);
                        raised = vcdr(reuse) == V_TRUE;
                    } else {
                        SCM_PROTECT(h, t = transformer_value(c, xfm), {
                            raised = true;
                            t = h.exn;
                        });
                    }
                    sr_set_current_local_macros(saved_locals);
                    sr_set_current_local_vars(saved_vars);
                    if (!raised) {
                        val_t l, r, el;
                        add_syntax_local(c, name, t);
                        if (sr_transformer_data(t, &l, &r, &el)) c->prescan_sr_built = true;
                    }
                    c->prescan_syntax = scm_cons(scm_cons(vcdr(form), prescan_entry(t, raised)),
                                                c->prescan_syntax);
                }
            }
            *rev = scm_cons(form, *rev);
        }
    }
}

/* Scan a lambda body for internal defines and pre-declare them as locals
 * (letrec* semantics), enforcing R7RS's "definitions must precede all
 * expressions in the body". Factored out of compile_lambda so ir_emit's
 * IR_LAMBDA case (compiler.c, Tier 2.1 IR section) can run the identical
 * prescan against its own freshly-created child Compiler -- this step is
 * inherently imperative (add_local + immediate OP_VOID emission in
 * lockstep, so a later real store lands on the exact stack slot the
 * reservation carved out) and has no natural IR-tree representation, so
 * both callers just run it directly rather than duplicating it. */
static void prescan_body(Compiler *c, val_t rev, int line, val_t *collect) {
    val_t bscan = V_NIL;
    for (; vis_pair(rev); rev = vcdr(rev)) bscan = scm_cons(vcar(rev), bscan);
    bool body_has_expr = false;
    while (vis_pair(bscan)) {
        val_t form = prescan_macroexpand_defines(c, vcar(bscan));
        bool is_def = vis_pair(form) && vis_symbol(vcar(form)) &&
                      (form_keyword(c, form) == S_DEFINE ||
                       form_keyword(c, form) == S_DEFINE_SYNTAX ||
                       form_keyword(c, form) == S_DEFINE_VALUES ||
                       form_keyword(c, form) == S_DEFINE_RECORD_TYPE ||
                       form_keyword(c, form) == S_DEFINE_RULE ||
                       form_keyword(c, form) == S_DEFINE_RULESET ||
                       form_keyword(c, form) == S_DEFINE_ALGEBRA);
        /* (symbolic x y z ...) binds each name as a fresh runtime value
         * (see compile_symbolic) — not an R7RS-style internal definition
         * (no ordering restriction relative to expressions, matching its
         * pre-existing tree-walker behavior), but it DOES need its bound
         * names reserved as locals ahead of time: compile_define's
         * "New local" fallback (used for a name with no pre-declared slot)
         * assumes the compiled value is already at the correct physical VM
         * stack position for OP_STORE_LOCAL, which only holds when reached
         * through the same prescan-then-store protocol ordinary internal
         * defines use — skipping that reservation corrupted the local slot
         * layout (confirmed: a local `symbolic` variable read back an
         * unrelated value). */
        if (vis_pair(form) && vis_symbol(vcar(form)) &&
            form_keyword(c, form) == S_SYMBOLIC) {
            for (val_t p = vcdr(form); vis_pair(p); p = vcdr(p)) {
                if (!vis_symbol(vcar(p))) continue;
                prescan_reserve(c, vcar(p), line, collect);
            }
        }

        if (is_def) {
            if (body_has_expr)
                scm_raise(V_FALSE, "internal definition after expression in body (R7RS violation)");
            if (form_keyword(c, form) == S_DEFINE_RECORD_TYPE) {
                /* define-record-type doesn't bind its own type-name symbol
                 * (matching record_type_build_spec/eval.c) — it binds a
                 * constructor, a predicate, and one accessor/mutator pair
                 * per field.  Reserve locals for all of those so the record
                 * type is usable as an internal definition, not just at
                 * top level. */
                RecordTypeSpec spec;
                record_type_build_spec(vcdr(form), V_FALSE, &spec);
                for (int i = 0; i < spec.count; i++) {
                    prescan_reserve(c, spec.bindings[i].name, line, collect);
                }
            } else if (form_keyword(c, form) == S_DEFINE_SYNTAX) {
                /* Macro registration is pure compile-time bookkeeping (see
                 * add_syntax_local/resolve_macro) — no VM stack slot
                 * to reserve.  compile_define_syntax registers it into
                 * c.syntax_locals sequentially as compile_seq reaches this
                 * form for real, so later forms in this same body see it. */
            } else if (form_keyword(c, form) == S_DEFINE_RULE ||
                       form_keyword(c, form) == S_DEFINE_RULESET) {
                /* Neither binds a name into the enclosing scope: define-rule
                 * registers a global rewrite rule and binds nothing;
                 * define-ruleset's "name" argument is a rule-grouping label
                 * (sx_rule_add's ruleset field), not a variable. Nothing to
                 * reserve. Falling into the generic branch below (as these
                 * did before compile_define_rule/compile_define_ruleset
                 * existed) misread the pattern/ruleset-name as a bound
                 * variable name and reserved a bogus, permanently-
                 * uninitialised local slot — confirmed: it could shadow an
                 * unrelated global (e.g. define-algebra's quoted operator
                 * form made the second element `quote`, silently turning a
                 * later bare reference to the special form name `quote`
                 * into a read of an uninitialised local instead of the
                 * expected unbound-variable error). */
            } else if (form_keyword(c, form) == S_DEFINE_ALGEBRA) {
                /* Only the compile-time-literal-quoted-operator case
                 * ((define-algebra 'sym ...), by far the common usage — see
                 * compile_define_algebra) gets a real lexical binding for
                 * its auto-bound operator procedure. A runtime-computed
                 * operator name has no local binding to reserve: the same
                 * fundamental limit as any (define <computed-name> ...) in
                 * a slot-based compiled VM, where every local's slot index
                 * is fixed at compile time. */
                val_t op_expr = vis_pair(vcdr(form)) ? vcar(vcdr(form)) : V_FALSE;
                val_t sym;
                if (is_quoted_symbol(op_expr, &sym)) {
                    prescan_reserve(c, sym, line, collect);
                }
            } else if (form_keyword(c, form) == S_DEFINE_VALUES) {
                /* (define-values (var...) expr) binds N names, not one --
                 * falling into the generic (define name ...) case below
                 * would misread (var...) itself as a single defname (via
                 * vis_pair(defname) → add_local(vcar(defname))), reserving
                 * exactly one bogus, wrongly-named slot instead of one per
                 * formal. Reserve one uninitialised local per name, same
                 * pattern as every other multi-binding case above
                 * (define-record-type). Only reserves for a well-formed
                 * proper list of symbols -- a bare-symbol or dotted/rest
                 * `vars` reserves nothing here and will raise a clear
                 * compile-time error when compile_define_values itself
                 * runs for real (see that function's own comment); no
                 * need to duplicate that validation in the prescan. */
                val_t vars = vis_pair(vcdr(form)) ? vcar(vcdr(form)) : V_NIL;
                val_t p = vars;
                for (; vis_pair(p) && vis_symbol(vcar(p)); p = vcdr(p)) {
                    prescan_reserve(c, vcar(p), line, collect);
                }
                if (vis_symbol(p)) prescan_reserve(c, p, line, collect);   /* a rest formal (#1010) */
            } else {
                /* (define) with no operand reserves nothing; compile_define
                 * raises for it (#567). */
                val_t defname = vis_pair(vcdr(form)) ? vcar(vcdr(form)) : V_FALSE;
                if (vis_symbol(defname) && prescan_reserved(c, defname)) {
                    /* defined twice: the first reservation serves both */
                } else if (vis_symbol(defname)) {
                    /* simple (define x ...) */
                    prescan_reserve(c, defname, line, collect);
                } else if (vis_pair(defname) && vis_symbol(vcar(defname)) &&
                           prescan_reserved(c, vcar(defname))) {
                    /* defined twice, see above */
                } else if (vis_pair(defname)) {
                    /* (define (f ...) ...) sugar */
                    prescan_reserve(c, vcar(defname), line, collect);
                }
            }
        } else {
            body_has_expr = true;
        }
        bscan = vcdr(bscan);
    }
}

/* Scan a lambda body for internal defines and pre-declare them as locals
 * (see prescan_body). The real compile uses the expansions made here (#501),
 * so a body-local macro the prescan builds must be the one the real compile
 * would build, which treats every name the body defines as a local
 * variable. Those names are known only after expansion: when the first
 * expansion registered a body-local macro, its names are collected, the
 * expansions and macros are dropped, and the body is expanded again with
 * the names known. */
/* Add the names the definition `form` binds to *names: (define name ...),
 * (define (name ...) ...) (also curried), (define-values formals ...),
 * define-record-type (R7RS or R6RS: what record_type_build_spec binds).
 * Anything else adds nothing. A name already in the list is not added
 * again, and at most MAX_LOCALS + 1 names are added: more fails to compile
 * anyway, and the cap keeps resolve_macro's search of the list short. */
static void add_name(val_t name, val_t *names, int *count) {
    if (vis_symbol(name) && *count <= MAX_LOCALS && !list_memq(*names, name)) {
        *names = scm_cons(name, *names);
        (*count)++;
    }
}

static void form_defined_names(Compiler *c, val_t form, val_t *names, int *count) {
    if (!vis_pair(form) || !vis_symbol(vcar(form)) || !vis_pair(vcdr(form)))
        return;
    val_t head = form_keyword(c, form);
    val_t target = vcar(vcdr(form));
    if (head == S_DEFINE) {
        for (int i = 0; i < 64 && vis_pair(target); i++) target = vcar(target);
        add_name(target, names, count);
    } else if (head == S_DEFINE_VALUES) {
        for (; vis_pair(target); target = vcdr(target)) add_name(vcar(target), names, count);
        add_name(target, names, count);
    } else if (head == S_DEFINE_RECORD_TYPE) {
        /* The names prescan_body reserves, from the same parser, so the two
         * agree for R7RS and R6RS record types. A malformed one adds
         * nothing; the real compile reports it. */
        RecordTypeSpec spec;
        ExnHandler h;
        bool raised = false;
        SCM_PROTECT(h, record_type_build_spec(vcdr(form), V_FALSE, &spec), raised = true);
        if (!raised)
            for (int i = 0; i < spec.count; i++) add_name(spec.bindings[i].name, names, count);
    }
}

/* The names a body's literal definitions bind (form_defined_names), also
 * inside a body-level (begin ...), without expanding any macro. The
 * prescan treats them as local variables while it expands the body
 * (resolve_macro, #507), so a use of a body variable that is also the
 * name of a global macro is not expanded as that macro. prescan_flatten
 * adds the names of a definition a macro use produces as it expands it. */
static void literal_body_names(Compiler *c, val_t body, val_t *names, int *count, int depth) {
    if (depth > 64) return;
    /* The body's own macros are not registered yet: a form headed by one
     * is a use of it, whatever its name (#557). */
    val_t macros = V_NIL;
    for (val_t p = body; vis_pair(p); p = vcdr(p)) {
        val_t f = vcar(p);
        if (vis_pair(f) && vis_symbol(vcar(f)) && vis_pair(vcdr(f)) &&
            form_keyword(c, f) == S_DEFINE_SYNTAX && vis_symbol(vcar(vcdr(f)))) {
            macros = scm_cons(vcar(vcdr(f)), macros);
            c->prescan_macros = scm_cons(vcar(vcdr(f)), c->prescan_macros);
        }
    }
    for (; vis_pair(body) && *count <= MAX_LOCALS; body = vcdr(body)) {
        val_t form = vcar(body);
        if (macros != V_NIL && vis_pair(form) && vis_symbol(vcar(form)) &&
            list_memq(macros, vcar(form)))
            continue;
        if (vis_pair(form) && vis_symbol(vcar(form)) &&
            form_keyword(c, form) == S_BEGIN)
            literal_body_names(c, vcdr(form), names, count, depth + 1);
        else
            form_defined_names(c, form, names, count);
    }
}

/* An upper bound on the locals a body's definitions add to the frame it
 * is spliced into (a let, a literal lambda call, an inlined known lambda,
 * a let-syntax body; see ir_emit's IR_CALL and compile_let_syntax).
 *
 * Only body-level forms (the body, and a begin there) are looked at:
 * everything else that adds locals guards itself when it is compiled,
 * with the frame as it then is (pending argument slots included): a
 * nested let or lambda call has the same guard, a let-syntax has it in
 * compile_let_syntax (its definitions are local to it), and a definition
 * anywhere else is an error.
 *
 * A definition counts every symbol in it, since it spells each name it
 * defines; a define-record-type twice its symbols plus three (a
 * constructor, a predicate, an accessor and a mutator per field, the
 * hidden descriptor), without being parsed. A body-level use of a
 * syntax-rules macro is expanded and its expansion counted the same way
 * (only the old expander leaves macro uses to the compiler): such a
 * transformer has no side effects, so running it once more here changes
 * nothing, and the prescan and the real compile expand the same form to
 * the same shape. A use of any other macro, an expansion that raises, more
 * than LB_MAX_EXPANSIONS expansions, or a define-syntax at body level make
 * the body "does not fit". A head is a macro use when compile() or the
 * prescan would take it for one (see lb_body); a definition keyword counts
 * even when a local binding hides it, which only makes the bound larger. The count saturates at MAX_LOCALS; a node
 * budget and a depth limit end the walk with "does not fit". */
#define LB_MAX_EXPANSIONS 64
typedef struct { Compiler *c; long budget; int n; int expansions; } LocalsBound;

static bool lb_spend(LocalsBound *lb, int depth) {
    if (--lb->budget < 0 || depth > 1000) { lb->n = MAX_LOCALS; return false; }
    return lb->n < MAX_LOCALS;
}

/* Every symbol in x; a define-record-type, twice its symbols plus three. */
static void lb_count_all(LocalsBound *lb, val_t x, int depth) {
    for (;; x = vcdr(x)) {
        if (!lb_spend(lb, depth)) return;
        if (vis_symbol(x)) { lb->n++; return; }
        if (vis_vector(x)) {
            Vector *v = as_vec(x);
            for (uint32_t i = 0; i < v->len; i++) lb_count_all(lb, v->data[i], depth + 1);
            return;
        }
        if (!vis_pair(x)) return;
        if (vis_symbol(vcar(x)) && lang_translate(vcar(x)) == S_DEFINE_RECORD_TYPE) {
            int before = lb->n;
            lb_count_all(lb, vcdr(x), depth + 1);
            if (lb->n >= MAX_LOCALS) { lb->n = MAX_LOCALS; return; }   /* saturate: */
            long t = (long)lb->n + 2L * (lb->n - before) + 3;           /* nested ones */
            lb->n = t < MAX_LOCALS ? (int)t : MAX_LOCALS;               /* would triple */
            return;
        }
        lb_count_all(lb, vcar(x), depth + 1);
    }
}

/* The expansion of the macro use f by the transformer t into *out, if t is
 * a syntax-rules transformer, the expansion budget is not spent and the
 * expansion does not raise. */
static bool lb_expand(LocalsBound *lb, val_t t, val_t f, val_t *out) {
    val_t lits, rules, ell;
    if (!sr_transformer_data(t, &lits, &rules, &ell)) return false;
    if (++lb->expansions > LB_MAX_EXPANSIONS) return false;
    Compiler *c = lb->c;
    ExnHandler h;
    bool raised = false;
    val_t expanded = V_FALSE;
    val_t saved_sr_env = sr_get_current_env();
    sr_set_current_env(c->chunk->target_env != V_VOID ? c->chunk->target_env : GLOBAL_ENV);
    SCM_PROTECT(h,
        expanded = sc_apply_transformer(t, f),
        raised = true);
    sr_set_current_env(saved_sr_env);
    if (raised) return false;
    *out = expanded;
    return true;
}

static void lb_body(LocalsBound *lb, val_t body, int depth) {
    for (; vis_pair(body); body = vcdr(body)) {
        if (!lb_spend(lb, depth)) return;
        val_t f = vcar(body);
        if (!vis_pair(f) || !vis_symbol(vcar(f))) continue;
        /* A macro use when compile() takes it for one (classify_head: a
         * core keyword wins over a global macro of the same name, unless a
         * local binding hides the keyword). The prescan expands a few more:
         * any head but a definition keyword whose English name is a macro
         * (prescan_macroexpand_defines), and reserves slots for what that
         * expansion defines. Then both are counted: the expansion, and the
         * form as the keyword it is. */
        val_t t = V_FALSE;
        bool  sh = keyword_shadowed(lb->c, f);
        val_t h = lang_translate(vcar(f));
        bool  def_kw = h == S_DEFINE || h == S_DEFINE_VALUES || h == S_DEFINE_RECORD_TYPE ||
                       h == S_SYMBOLIC || h == S_DEFINE_RULE || h == S_DEFINE_RULESET ||
                       h == S_DEFINE_ALGEBRA;
        bool  as_macro = classify_head(lb->c, sh ? vcar(f) : h, vcdr(f), sh, &t) == SF_MACRO;
        bool  prescan_only = !as_macro && !sh && !def_kw && h != S_DEFINE_SYNTAX &&
                             resolve_macro(lb->c, h, &t);
        if (as_macro || prescan_only) {
            val_t out;
            if (!lb_expand(lb, t, f, &out)) { lb->n = MAX_LOCALS; return; }
            lb_body(lb, scm_cons(out, V_NIL), depth + 1);
            if (lb->n >= MAX_LOCALS) return;
            if (as_macro) continue;
        }
        if (h == S_DEFINE_SYNTAX) { lb->n = MAX_LOCALS; return; }
        if (h == S_BEGIN) {
            lb_body(lb, vcdr(f), depth + 1);
        } else if (def_kw) {
            lb_count_all(lb, f, depth + 1);
        }
    }
}

int body_locals_bound(Compiler *c, val_t body) {
    check_c_stack_depth("compile");
    LocalsBound lb = { c, 1L << 16, 0, 0 };
    lb_body(&lb, body, 0);
    return lb.n >= 0 && lb.n < MAX_LOCALS ? lb.n : MAX_LOCALS;
}

void lambda_prescan(Compiler *c, val_t body, int line) {
    /* This body's expansions go into a table of their own, merged into the
     * Compiler's table at the end, so the first expansion's entries can be
     * dropped when the body is expanded a second time. */
    int   saved_syntax = c->syntax_local_count;
    val_t saved_exp    = c->prescan_expansions;
    val_t saved_syn    = c->prescan_syntax;
    val_t rev = V_NIL;
    ExnHandler h;
    val_t exn = V_VOID;
    bool raised = false;
    val_t saved_vars   = c->prescan_vars;
    bool  saved_sr     = c->prescan_sr_built;
    val_t literal      = V_NIL;
    int   nliteral     = 0;
    val_t saved_macros = c->prescan_macros;
    c->prescan_macros  = V_NIL;
    literal_body_names(c, body, &literal, &nliteral, 0);
    c->prescan_expansions = V_NIL;
    int   saved_count  = c->prescan_var_count;
    c->prescan_vars       = literal;
    c->prescan_var_count  = nliteral;
    c->prescan_sr_built   = false;
    SCM_PROTECT(h, {
        prescan_flatten(c, body, &rev);
        /* The first pass built its syntax-rules macros knowing the body's
         * literal definitions. Only when one was built and a macro use
         * defines a name the literal scan did not see is the body expanded
         * again with every name known; otherwise the first pass's macros
         * are already the ones the real compile would build. */
        val_t names = V_NIL;
        bool  again = false;
        if (c->prescan_sr_built) {
            prescan_body(c, rev, line, &names);
            for (val_t p = names; vis_pair(p); p = vcdr(p))
                if (!list_memq(literal, vcar(p))) { again = true; break; }
        }
        if (again) {
            c->syntax_local_count = saved_syntax;
            c->prescan_expansions = V_NIL;
            c->prescan_reuse      = c->prescan_syntax;
            c->prescan_syntax     = saved_syn;
            /* Every name known, deduplicated and capped like the first
             * pass's list (add_name). */
            val_t all = literal;
            int   nall = nliteral;
            for (val_t p = names; vis_pair(p); p = vcdr(p))
                add_name(vcar(p), &all, &nall);
            c->prescan_vars       = all;
            c->prescan_var_count  = nall;
            rev = V_NIL;
            prescan_flatten(c, body, &rev);
        }
        prescan_body(c, rev, line, NULL);
    }, { exn = h.exn; raised = true; });
    val_t mine = c->prescan_expansions;
    c->prescan_expansions = saved_exp;
    c->prescan_vars = saved_vars;
    c->prescan_var_count = saved_count;
    c->prescan_macros = saved_macros;
    c->prescan_reuse = V_NIL;
    c->prescan_sr_built = saved_sr;
    if (raised) scm_raise_val(exn);
    if (mine == V_NIL) return;
    if (saved_exp == V_NIL) { c->prescan_expansions = mine; return; }
    for (val_t p = hash_to_alist(mine); vis_pair(p); p = vcdr(p))
        hash_set(saved_exp, vcar(vcar(p)), vcdr(vcar(p)));
}

/* Raises a catchable EC_WRONG_NUMBER_OF_ARGUMENTS condition if `args` (a
 * special form's own operand list, e.g. the `(test then else)` after
 * `if`) has fewer than `min` elements, instead of letting the caller's
 * own unchecked vcar/vcdr walk off the end of a too-short (or non-pair,
 * e.g. `(if . 5)`) list. Found and fixed as a real, confirmed, WIDESPREAD
 * bug: every special-form compile_* / ir_lower_* function in this file
 * originally read its own operands with bare vcar/vcdr and no arity
 * check at all, so a malformed source form -- `(if)`, `(if 1)`, `(let)`,
 * `(let*)`, `(letrec)`, `(lambda)`, `(define)`, `(set!)`, `(case)`,
 * `(when)`, `(unless)`, `(do)`, `(guard)`, `(let-values)`,
 * `(parameterize)`, `(define-record-type)` -- SIGSEGV'd the whole
 * process instead of raising a catchable condition (confirmed present on
 * `main` too, not introduced by any of tonight's other work; confirmed
 * via direct testing of all of the above). Reuses
 * EC_WRONG_NUMBER_OF_ARGUMENTS rather than minting a new stable error
 * code (docs/reference/error-codes.md): this genuinely is an arity
 * problem, just for a special form's own operand list rather than a
 * procedure call's argument list. Every call site below passes a literal
 * string naming the exact form for the error message, matching every
 * other hand-written error message already in this file. */
void require_min_args(val_t args, int min, const char *form_name) {
    val_t p = args;
    for (int i = 0; i < min; i++) {
        if (!vis_pair(p))
            scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS,
                            "%s: ill-formed special form", form_name);
        p = vcdr(p);
    }
}

/* A special form takes exactly between `min` and `max` operands: (if 1 2 3 4)
 * and (quote 1 2) are errors, not forms that ignore the extras (#752). */
void require_arg_range(val_t args, int min, int max, const char *form_name) {
    int n = scm_list_length(args);
    if (n < min || n > max)
        scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS,
                       "%s: ill-formed special form", form_name);
}

/* Tier 2.6 step 1 -- see compiler.h's own comment on this function for
 * the full contract (what "the IR" does and does NOT mean here: lazily
 * lowered, nested lambda bodies stay raw S-expression, variable
 * references stay unresolved symbols -- this is not a standalone tree a
 * from-scratch consumer can just walk). This function's own job is
 * narrow: produce that tree safely, from a context (an eventual JIT
 * trigger, called from C++) that must never let a raised Scheme
 * condition longjmp past it -- ir_lower/ir_optimize can scm_raise on
 * malformed input (unbound variable, bad special-form syntax, ...) the
 * exact same way compiler_ir_self_check's own SCM_PROTECT usage already
 * guards against, but crossing into C++ frames via a raw longjmp (no
 * destructor unwinding) is a hazard of its own -- so a raise here is
 * caught and converted to a plain NULL return, mirroring
 * curry_llvm_jit_compile_chunk's own existing "silent failure, fall back to
 * bytecode" philosophy (curry_llvm.cpp) rather than ever propagating an
 * exception across the C/C++ boundary. */
IRNode *compiler_ir_lower_for_jit(val_t expr, IRArena **out_arena) {

    Compiler c;
    init_compiler(&c, NULL, "<jit>");

    int   line   = g_reader_last_line;
    IRNode *result = NULL;
    bool  raised = false;

    ExnHandler h;
    SCM_PROTECT(h, {
        IRNode *ir = ir_lower(&c, expr, false, line);
        result = ir_optimize(ir);
    }, {
        raised = true;
    });


    if (raised) {
        ir_arena_free(c.ir_arena);
        *out_arena = NULL;
        return NULL;
    }
    *out_arena = c.ir_arena;
    return result;
}

/* Tier 2.6 (docs/archive/tier2-6-llvm-ir-retargeting-plan-2026-08-25.md,
 * "Phase A"): compiler_ir_lower_for_jit above lowers exactly one top-level
 * expression per call, against a throwaway Compiler that never survives
 * past that single call -- fine for a JIT-eligible chunk's own top-level
 * src_lambda, but not enough for a consumer (an LLVM codegen dispatcher)
 * that needs to lower a WHOLE function body, one form at a time,
 * interleaved with its own per-form consumption -- the same "lower this
 * form, consume it immediately, THEN lower the next one" contract
 * ir_emit's own IR_SEQ/IR_LAMBDA cases already rely on (see ir.h's own
 * comments on IRNode::as.seq and IRNode::as.lambda for why: an internal
 * define-syntax registered by form i must be visible when form i+1 is
 * classified, which only holds if lowering happens interleaved with
 * consumption, never as one eager batch upfront).
 *
 * This is genuinely new territory: every other Compiler in this file
 * lives on one C function's own stack frame for the duration of a single,
 * synchronous compile call. A session Compiler instead needs to survive
 * across multiple, separate calls INTO this file from external (C++)
 * code, so it must be heap-allocated -- gc_alloc, not GC_MALLOC or
 * a plain malloc, since Compiler holds live val_t references (chunk,
 * syntax_locals[].name/transformer, self_tail_name) that need to stay
 * reachable to Boehm's collector for as long as this session lives, the
 * same way every other long-lived, GC-participating struct in this
 * codebase is allocated (see e.g. chunk_new's own gc_alloc call).
 * A plain stack Compiler would only be traced by Boehm's conservative
 * stack scan for the lifetime of ONE C stack frame -- wrong here, since
 * the session outlives the call that created it. */
Compiler *compiler_ir_session_new_root(const char *name, IRArena **out_arena) {
    Compiler *c = CURRY_NEW_SCRATCH(Compiler);
    init_compiler(c, NULL, name);
    *out_arena = c->ir_arena;
    return c;
}

/* Child session for a nested lambda body -- mirrors ir_emit's own
 * IR_LAMBDA case creating a child Compiler for the body it's about to
 * walk. Shares the parent's arena (init_compiler's own enc != NULL
 * branch); needs no separate `out_arena` parameter since it's always the
 * same arena the root session already returned. `enclosing` linkage is
 * the one thing that actually matters for correctness here even though
 * this session never populates real locals[]/upvals[] (nothing during
 * LOWERING reads those -- see this function's own header note below) --
 * resolve_macro walks ->enclosing to find a macro registered in
 * an outer scope, so a nested lambda's own body must chain to its
 * parent's session Compiler to see macros defined above it. */
Compiler *compiler_ir_session_new_child(Compiler *parent, const char *name) {
    Compiler *c = CURRY_NEW_SCRATCH(Compiler);
    init_compiler(c, parent, name);
    return c;
}

/* Lowers ONE form against this session's Compiler, immediately -- the
 * interleaved half of the "lower this form, consume it immediately" loop
 * a caller (e.g. an LLVM codegen dispatcher walking IR_SEQ/IR_LAMBDA
 * bodies) needs to drive itself. `tail` marks whether this form is in
 * tail position (the last form of a body); `line` is the caller's own
 * source-line tracking for this form (this function does not read
 * g_reader_last_line the way compiler_ir_lower_for_jit does, since a
 * session's forms don't necessarily come from an active read -- an
 * LLVM-JIT-triggered recompile walks an ALREADY-read val_t body list, see
 * Chunk's own per-statement line tracking for the shape a caller should
 * mirror).
 *
 * Verified during this landing that lowering itself never actually reads
 * this Compiler's locals[]/known[]/upvals[]/local_count/chunk fields --
 * only ->enclosing (macro visibility, resolve_macro) and
 * ->syntax_locals[] (macro registration/lookup) are ever touched by
 * ir_lower's own dispatch (classify_head checks resolve_macro,
 * never resolve_local/resolve_upvalue -- variable/call-site resolution
 * is entirely an ir_emit-time concern, deferred by design, see ir.h's own
 * comments on IR_VAR_REF/IR_CALL). This session API deliberately does
 * NOT populate real locals/upvals for that reason: an LLVM consumer's own
 * resolution (its own scope-tracking, entirely separate from this
 * Compiler) is what actually resolves an IR_VAR_REF/IR_CALL once it
 * consumes the node this function returns, exactly mirroring how
 * ir_emit's own resolve_local/resolve_upvalue calls are what resolve
 * those nodes for the VM bytecode backend -- two independent consumers,
 * two independent resolutions, one shared lowering pass.
 *
 * Returns NULL if lowering raises a catchable Scheme condition (malformed
 * special-form syntax, etc.) -- caught here via SCM_PROTECT so it can
 * never cross into a C++ caller as a raw longjmp (the same hazard
 * compiler_ir_lower_for_jit's own header comment describes), converted to
 * a plain NULL instead, mirroring curry_llvm_jit_compile_chunk's existing
 * "silent failure, fall back to bytecode" philosophy. On NULL, the caller
 * must abort the whole in-progress session (this function does NOT free
 * the arena itself on a raise -- earlier forms already lowered through
 * this same session may still be referenced by the caller, and a session
 * may have live children sharing the one arena, so freeing here could
 * invalidate state the caller hasn't finished inspecting yet; the caller
 * owns exactly when to call ir_arena_free on the arena
 * compiler_ir_session_new_root returned, same single-owner contract every
 * other IRArena in this codebase already has). */
IRNode *compiler_ir_session_lower_next(Compiler *c, val_t form, bool tail, int line) {

    IRNode *result = NULL;
    bool    raised = false;

    ExnHandler h;
    SCM_PROTECT(h, {
        IRNode *ir = ir_lower(c, form, tail, line);
        result = ir_optimize(ir);
    }, {
        raised = true;
    });


    return raised ? NULL : result;
}

/* ── Public API ──────────────────────────────────────────────────────── */

/* ── Boxes for captured, assigned variables (#448) ──────────────────────
 * docs/archive/assignment-conversion-448-2026-11-29.md. A variable that a
 * closure captures and a set! assigns lives in a box (a pair used as a
 * cell), so every closure on every thread shares it. Whether a variable is
 * both is known only after the whole top-level form is compiled, so the form
 * is compiled twice: the first pass records, per boxable local (numbered in
 * the order they are bound), whether it was captured and whether it was
 * assigned; if any is both, the second pass compiles the same form with
 * those locals boxed.
 *
 * The plan is indexed by bind order, so it fits pass 2 only if pass 2
 * compiles the same program. It may not: a define-syntax that pass 1
 * registers is visible to pass 2, including at uses before it in the same
 * top-level begin (#862), and then pass 2 binds other locals. So pass 2's
 * code is kept only if every local that pass 2 itself finds captured and
 * assigned got a box from the plan (an extra box is slower but never
 * wrong). If not, the form is compiled again with pass 2's own plan: pass 1
 * has already made its compile-time definitions, so pass 3 compiles the
 * same program as pass 2 and agrees with it. A form that never agrees is a
 * compile error that names it (gap G1 in
 * docs/thoughts/flat-closures-2026-12-21.md). Until 2026-12-22 a pass 2
 * that bound a different number of locals kept pass 1's unboxed code, and
 * one that bound the same number of other locals boxed the wrong ones;
 * with flat closures either would lose a set!. */
enum { BOX_CAPTURED = 1, BOX_ASSIGNED = 2, BOX_UNINIT = 4 };

/* The compile-time evaluations (macro transformers) a compile makes, in
 * order: each expression and its result. Pass 1 records them and later
 * passes replay them, so a transformer with a side effect runs once. A
 * result is replayed only to the same expression object (a later pass
 * compiles the same source pairs): replaying by position gave a macro
 * another macro's transformer when a pass compiled a different program
 * (#862, #864). The log is read in order and each entry at most once; an
 * expression not found ahead of the cursor is evaluated for real. An
 * expression made by a macro expansion is a new object in each pass, so it
 * is evaluated again in each later pass. */
typedef struct { val_t *e, *v; int n, cap; } CteLog;

typedef struct BoxSession {
    int      next_id;      /* ids handed out so far in this pass            */
    int      cap;
    uint8_t *flags;        /* per id: BOX_CAPTURED | BOX_ASSIGNED            */
    Chunk  **owner;        /* per id: the chunk of the function that binds it */
    const uint8_t *plan;   /* per id, from the previous pass: box it (or NULL) */
    int      plan_n;
    CteLog  *log;          /* compile-time evaluations: recorded by pass 1, replayed by pass 2 */
    int      cte_next;     /* replay position */
    struct BoxSession *prev;
} BoxSession;

static CURRY_THREAD_LOCAL BoxSession *g_box_session = NULL;

void box_bind(Compiler *c, int slot) {
    BoxSession *s = g_box_session;
    Local *l = &c->locals[slot];
    l->box_id = -1; l->boxed = false;
    if (!s || c->no_box) return;
    int id = s->next_id++;
    if (id >= s->cap) {
        int ncap = s->cap ? s->cap * 2 : 64;
        uint8_t *nf = (uint8_t *)gc_alloc_atomic((size_t)ncap);
        memset(nf, 0, (size_t)ncap);
        if (s->flags) memcpy(nf, s->flags, (size_t)s->cap);
        Chunk **no = (Chunk **)gc_alloc_scratch((size_t)ncap * sizeof(Chunk *));
        if (s->owner) memcpy(no, s->owner, (size_t)s->cap * sizeof(Chunk *));
        s->flags = nf; s->owner = no; s->cap = ncap;
    }
    s->owner[id] = c->chunk;
    l->box_id = id;
    if (s->plan && id < s->plan_n && s->plan[id]) {
        l->boxed = true;
        emit_ab(c, OP_BOX_LOCAL, (uint8_t)slot, 0);
        if (l->dbg_idx >= 0 && l->dbg_idx < c->chunk->local_debug_len)
            c->chunk->local_debug[l->dbg_idx].slot |= LDBG_BOXED;
    }
}

/* A FreeFix that cannot be done: its local needs a box. One that cannot
 * have one would be miscompiled, so it is an error. */
void box_mark_uninit(int box_id, val_t name) {
    BoxSession *s = g_box_session;
    if (box_id < 0 || !s)
        scm_raise(V_FALSE,
                  "compile: internal error: %s is captured by a closure before it has "
                  "a value, and it cannot be given a box; please report it",
                  vis_symbol(name) ? sym_cstr(name) : "a variable");
    if (box_id < s->cap) s->flags[box_id] |= BOX_UNINIT;
}

void box_mark_captured(Compiler *c, int slot) {
    BoxSession *s = g_box_session;
    int id = c->locals[slot].box_id;
    if (s && id >= 0 && id < s->cap) s->flags[id] |= BOX_CAPTURED;
}

/* The box id of the local that `name` resolves to from c, wherever up the
 * chain it is; -1 if it has none, or if no box pass is running. */
int box_id_of(Compiler *c, val_t name) {
    if (!g_box_session || !name_may_be_local(name)) return -1;
    for (Compiler *cc = c; cc; cc = cc->enclosing) {
        int slot = resolve_local(cc, name);
        if (slot >= 0) return cc->locals[slot].box_id;
    }
    return -1;
}

/* The local that `name` resolves to from c, wherever up the chain it is. */
void box_mark_assigned(Compiler *c, val_t name) {
    BoxSession *s = g_box_session;
    if (!s) return;
    if (!name_may_be_local(name)) return;   /* #514 */
    for (Compiler *cc = c; cc; cc = cc->enclosing) {
        int slot = resolve_local(cc, name);
        if (slot >= 0) {
            int id = cc->locals[slot].box_id;
            if (id >= 0 && id < s->cap) s->flags[id] |= BOX_ASSIGNED;
            return;
        }
    }
}

/* The compile-time evaluations (compile_time_eval in compiler_classic.c):
 * a later pass replays pass 1's results (see CteLog). Returns true and sets
 * *out when it did. */
bool box_cte_replay(val_t expr, val_t *out) {
    BoxSession *s = g_box_session;
    if (!s || !s->plan || !s->log) return false;
    for (int i = s->cte_next; i < s->log->n; i++) {
        if (s->log->e[i] == expr) {   /* entries skipped over stay unused */
            *out = s->log->v[i];
            s->cte_next = i + 1;
            return true;
        }
    }
    return false;   /* not in the log ahead: evaluate it; the cursor stays */
}

void box_cte_record(val_t expr, val_t v) {
    BoxSession *s = g_box_session;
    if (!s || s->plan || !s->log) return;
    if (s->log->n == s->log->cap) {
        int ncap = s->log->cap ? s->log->cap * 2 : 8;
        val_t *ne = (val_t *)gc_alloc_scratch((size_t)ncap * sizeof(val_t));
        val_t *nv = (val_t *)gc_alloc_scratch((size_t)ncap * sizeof(val_t));
        if (s->log->n) {
            memcpy(ne, s->log->e, (size_t)s->log->n * sizeof(val_t));
            memcpy(nv, s->log->v, (size_t)s->log->n * sizeof(val_t));
        }
        s->log->e = ne; s->log->v = nv; s->log->cap = ncap;
    }
    s->log->e[s->log->n] = expr;
    s->log->v[s->log->n++] = v;
}

/* Run one pass of a top-level compile under a session. `body` does the
 * compile and returns the closure. On return `*need_plan` is a freshly
 * allocated plan (one byte per id) if a second pass is wanted, else NULL;
 * `*ids` is the number of boxable locals the pass bound. */
typedef val_t (*CompilePass)(void *arg);
static val_t compile_pass(CompilePass body, void *arg, const uint8_t *plan, int plan_n, CteLog *log,
                          uint8_t **need_plan, int *ids) {
    BoxSession s = { 0, 0, NULL, NULL, plan, plan_n, log, 0, g_box_session };
    g_box_session = &s;
    val_t result = V_VOID;
    ExnHandler h;
    bool raised = false;
    SCM_PROTECT(h, { result = body(arg); }, { raised = true; });
    g_box_session = s.prev;
    if (raised) scm_raise_val(h.exn);
    *ids = s.next_id;
    *need_plan = NULL;
    for (int i = 0; i < s.next_id; i++) {
        /* A captured, assigned local is boxed so that every closure shares it
         * (#448). With full continuations, re-entering a copy of the stack
         * restores every unboxed slot, so a set! on a local that no closure
         * captures would be undone by the re-entry; such a local is boxed too
         * when its function has a call, because only a frame that is waiting
         * for a call to return can be restored from a copy. A function with no
         * call can never be captured while it runs and keeps its plain slots
         * (a counting loop that assigns locals and calls nothing pays nothing). */
        /* A local captured while it held its placeholder by a closure that
         * cannot be fixed up (FreeFix) is boxed too. */
        if ((s.flags[i] & BOX_UNINIT) ||
            ((s.flags[i] & BOX_ASSIGNED) &&
             ((s.flags[i] & BOX_CAPTURED) || (s.owner[i] && chunk_has_call(s.owner[i]))))) {
            if (!*need_plan) {
                *need_plan = (uint8_t *)gc_alloc_atomic((size_t)s.next_id);
                memset(*need_plan, 0, (size_t)s.next_id);
            }
            (*need_plan)[i] = 1;
        }
    }
    return result;
}

/* No pass agreed with its plan (see above). `form` is what was compiled:
 * one form, or a script's list of forms. The message shows the start of it
 * as written. */
static void box_pass_mismatch(val_t form) __attribute__((noreturn));
static void box_pass_mismatch(val_t form) {
    enum { SHOWN = 160 };
    char shown[SHOWN + 4] = "";
    val_t port = port_open_output_string();
    scm_write(form, port);
    String *str = as_str(port_get_output_string(port));
    uint32_t n;
    const char *bytes = str_view(str, &n);
    uint32_t keep = n <= SHOWN ? n : SHOWN;
    while (keep < n && keep > 0 && ((unsigned char)bytes[keep] & 0xC0) == 0x80)
        keep--;                                   /* do not cut a UTF-8 character */
    if (keep > 0) memcpy(shown, bytes, keep);
    if (keep < n) memcpy(shown + keep, "...", 4); else shown[keep] = '\0';
    scm_raise(V_FALSE,
              "compile: internal error: the compiler could not decide which "
              "variables of this form need a box, so its code cannot be "
              "trusted; please report it: %s",
              shown);
}

/* Does `plan` (plan_n entries) box every local that `need` (need_n entries,
 * or NULL for none) says needs a box? */
static bool plan_covers(const uint8_t *plan, int plan_n, const uint8_t *need, int need_n) {
    if (!need) return true;
    for (int i = 0; i < need_n; i++)
        if (need[i] && !(i < plan_n && plan[i])) return false;
    return true;
}

/* Compile with boxes: pass 1, then passes with a plan until one agrees with
 * its plan (see above). `form` is only for the error message. */
static val_t compile_boxed(CompilePass body, void *arg, val_t form) {
    enum { MAX_PASSES = 4 };   /* pass 3 already agrees when pass 2 does not */
    uint8_t *plan; int plan_n;
    CteLog log = { NULL, NULL, 0, 0 };
    val_t result = compile_pass(body, arg, NULL, 0, &log, &plan, &plan_n);
    if (!plan) return result;
#ifndef NDEBUG
    /* Test hook (tests/test_box_pass_mismatch.sh): no pass agrees, to reach
     * the error below. Debug builds only. */
    static int force = -1;
    if (force < 0) force = getenv("CURRY_DEBUG_BOX_MISMATCH") != NULL;
#endif
    for (int pass = 2; pass <= MAX_PASSES; pass++) {
        uint8_t *need; int need_n;
        ExnHandler h;
        bool raised = false;
        SCM_PROTECT(h, { result = compile_pass(body, arg, plan, plan_n, &log, &need, &need_n); },
                       { raised = true; });
        if (raised) {   /* a raise can leave the self-tail state armed for a Compiler that never ran */
            g_compile_self_tail_name = V_FALSE; g_compile_self_tail_mutated = false;
            scm_raise_val(h.exn);   /* this pass's own error, whatever it is */
        }
        bool agrees = plan_covers(plan, plan_n, need, need_n);
#ifndef NDEBUG
        if (force) agrees = false;
#endif
        if (agrees) return result;
        plan = need; plan_n = need_n;
    }
    box_pass_mismatch(form);
}

/* compile_boxed for the IR self-checks (compiler_ir_checks.c), whose
 * compiles must run the box pass like any other: closures are flat, so a
 * captured variable that is assigned, or captured before it has a value,
 * needs its box. */
val_t compiler_compile_boxed(val_t (*body)(void *), void *arg, val_t form) {
    return compile_boxed(body, arg, form);
}

typedef struct { val_t expr; } CompileOne;
static val_t compile_one_pass(void *arg) {
    CompileOne *a = (CompileOne *)arg;
    Compiler c;
    init_compiler(&c, NULL, "<toplevel>");

    int   line   = g_reader_last_line;
    val_t result = V_VOID;
    bool  raised = false;
    val_t exn    = V_FALSE;

    /* SCM_PROTECT'd since compile() genuinely raises on malformed input
     * and, now that init_compiler allocates c.ir_arena eagerly for every
     * root Compiler (see its own comment), that's memory
     * that would otherwise wait for a collection on every ordinary compile-time error --
     * matches compiler_ir_self_check's own reasoning for the identical
     * pattern. */
    ExnHandler h;
    SCM_PROTECT(h, {
        compile(&c, a->expr, false, line);
        chunk_emit(c.chunk, OP_RETURN, line);
        c.chunk->upval_count = 0;
        result = vptr(vm_make_closure(c.chunk, 0));
    }, {
        raised = true;
        exn    = h.exn;
    });

    ir_arena_free(c.ir_arena);

    if (raised) scm_raise_val(exn);
    return result;
}

/* #546: is a form free of circular lists? The walk skips data: the datum of
 * (quote d) and the datums of case clauses. First a plain walk with a step
 * budget (cars by recursion, a tortoise on each cdr chain), enough for any
 * ordinary form. A form that uses it up (a big form, or shared structure
 * built at run time, which a plain walk visits once per occurrence:
 * exponential for a DAG) is walked again with a table that marks each pair
 * as on the current path or done, so every pair is visited once and a cycle
 * is an edge back to a pair on the path. */
#define ACYC_FAST_BUDGET 10000
typedef struct {
    val_t seen; long budget;
    bool all;               /* data too: no (quote d) or case skipping, and vectors are walked */
    const char *what;       /* names the thing checked in the error */
} AcycWalk;

static bool acyc_is(val_t h, val_t sym) {
    return h == sym || (vis_synobj(h) && as_synobj(h)->name == sym);
}

static void acyc_raise(AcycWalk *w) {
    scm_raise(V_FALSE, "%s: contains a circular list", w->what);
}

static bool acyc_walk(AcycWalk *w, val_t v);

/* A list's elements, each checked as a form (a case clause's body). */
static bool acyc_each(AcycWalk *w, val_t body) {
    val_t slow = body;
    bool step = false;
    for (val_t b = body; vis_pair(b); b = vcdr(b)) {
        if (w->seen == V_FALSE && --w->budget < 0) return false;
        if (!acyc_walk(w, vcar(b))) return false;
        if (step) { slow = vcdr(slow); if (slow == vcdr(b) && vis_pair(slow)) acyc_raise(w); }
        step = !step;
    }
    return true;
}

/* Is clauses the clause list of a case form: a proper list (no cycle) of
 * clauses each headed by a proper datum list or else? Only then are the datums
 * skipped; a list that merely starts with the symbol case (a cond clause, a
 * do binding) is walked like any other (#546 re-review). */
static bool acyc_case_shaped(val_t clauses) {
    if (scm_list_length(clauses) < 0) return false;
    for (val_t c = clauses; vis_pair(c); c = vcdr(c)) {
        val_t clause = vcar(c);
        if (!vis_pair(clause)) return false;
        val_t d = vcar(clause);
        /* A datum list is a proper list (its elements may be circular). */
        if (!(acyc_is(d, S_ELSE) || scm_list_length(d) >= 0)) return false;
    }
    return true;
}

/* The clauses of a case form: each clause's datums are data, its body
 * expressions are code, each one checked on its own. */
static bool acyc_case_clauses(AcycWalk *w, val_t clauses) {
    for (val_t c = clauses; vis_pair(c); c = vcdr(c)) {
        if (w->seen == V_FALSE && --w->budget < 0) return false;
        if (!acyc_each(w, vcdr(vcar(c)))) return false;
    }
    return true;
}

/* A vector, when data is walked too: each element is a child. */
static bool acyc_vector(AcycWalk *w, val_t v) {
    if (w->seen != V_FALSE) {
        val_t st = hash_ref(w->seen, v, V_FALSE);
        if (st == vfix(2)) return true;
        if (st == vfix(1)) acyc_raise(w);
        hash_set(w->seen, v, vfix(1));
    } else if (--w->budget < 0) {
        return false;
    }
    Vector *vec = as_vec(v);
    for (uint32_t i = 0; i < vec->len; i++)
        if (!acyc_walk(w, vec->data[i])) return false;
    if (w->seen != V_FALSE) hash_set(w->seen, v, vfix(2));
    return true;
}

static bool acyc_walk(AcycWalk *w, val_t v) {
    check_c_stack_depth("compile");
    if (w->all && vis_vector(v)) return acyc_vector(w, v);
    if (!vis_pair(v)) return true;
    val_t head = vcar(v);
    /* (quote d), exactly: its datum is data and may be circular. */
    if (!w->all && acyc_is(head, S_QUOTE) && vis_pair(vcdr(v)) && vis_nil(vcdr(vcdr(v)))) return true;
    val_t start = v, slow = v;
    bool step = false;
    bool is_case = !w->all && acyc_is(head, S_CASE) && vis_pair(vcdr(v)) &&
                   acyc_case_shaped(vcdr(vcdr(v)));
    int pos = 0;
    while (vis_pair(v)) {
        if (w->seen != V_FALSE) {
            val_t st = hash_ref(w->seen, v, V_FALSE);
            if (st == vfix(2)) break;            /* done: the rest was checked */
            if (st == vfix(1)) acyc_raise(w);     /* on the current path */
            hash_set(w->seen, v, vfix(1));
        } else if (--w->budget < 0) {
            return false;
        }
        if (is_case && pos == 2) {               /* (case key clause ...) */
            if (!acyc_case_clauses(w, v)) return false;
            /* v stays at the clause list: the done marking below stops
             * before it, so its cells are not taken as checked code if
             * the same cells turn up as code elsewhere (#546 re-review). */
            if (w->seen != V_FALSE) hash_delete(w->seen, v);
            break;
        }
        if (!acyc_walk(w, vcar(v))) return false;
        v = vcdr(v);
        pos++;
        if (w->seen == V_FALSE) {
            if (step) { slow = vcdr(slow); if (slow == v && vis_pair(v)) acyc_raise(w); }
            step = !step;
        }
    }
    /* a vector as the tail of a dotted list is a child too */
    if (w->all && vis_vector(v) && !acyc_walk(w, v)) return false;
    if (w->seen != V_FALSE)                      /* this chain is done */
        for (val_t c = start; vis_pair(c) && c != v; c = vcdr(c)) {
            if (hash_ref(w->seen, c, V_FALSE) == vfix(2)) break;
            hash_set(w->seen, c, vfix(2));
        }
    return true;
}

void compiler_check_acyclic(val_t v) {
    AcycWalk w = { V_FALSE, ACYC_FAST_BUDGET, false, "compile: the form" };
    if (acyc_walk(&w, v)) return;
    w.seen = hash_make(SET_CMP_EQ);
    acyc_walk(&w, v);
}

/* The pairs and vectors of a datum, quoted parts included, form no cycle. The
 * syntax-rules and syntax-case expanders copy a template, quoted data and all,
 * so a template with a cycle in it never finished (#776). Every node is
 * visited once, so shared structure is cheap. */
void compiler_check_finite_datum(val_t v, const char *what) {
    AcycWalk w = { V_FALSE, 0, true, what };
    w.seen = hash_make(SET_CMP_EQ);
    acyc_walk(&w, v);
}

static val_t compile_entry(val_t expr, bool expand) {
    static bool lang_ready = false;
    if (!lang_ready) { lang_registry_init(); lang_ready = true; }
    compiler_check_acyclic(expr);   /* #546: eval of a form built at run time */
    if (!expand) {   /* within a compile that has its own mark */
        CompileOne a = { expr };
        return compile_boxed(compile_one_pass, &a, expr);
    }
    ExpandMark mark = expand_mark();
    val_t r = V_VOID;
    ExnHandler h;
    bool raised = false;
    SCM_PROTECT(h, {
        if (expand_enabled()) expr = expand_toplevel(expr);   /* the new expander (piece 2) */
        CompileOne a = { expr };
        r = compile_boxed(compile_one_pass, &a, expr);
    }, raised = true);
    expand_done(mark);
    if (raised) scm_raise_val(h.exn);
    return r;
}

val_t compiler_compile(val_t expr) { return compile_entry(expr, true); }

/* The old expander's compile-time evaluation of a macro transformer: its
 * syntax-rules templates are data to the old expander, not code, so the new
 * one must not rename their variables. Goes when 2b moves macros. */
val_t compiler_compile_unexpanded(val_t expr) { return compile_entry(expr, false); }

typedef struct { val_t list; } CompileScript;
static val_t compile_script_pass(void *arg) {
    CompileScript *a = (CompileScript *)arg;
    Compiler c;
    init_compiler(&c, NULL, "<script>");
    c.chunk->arity = 0;

    val_t result = V_VOID;
    bool  raised = false;
    val_t exn    = V_FALSE;

    /* SCM_PROTECT'd for the same reason compile_one_pass is -- see its
     * own comment. */
    ExnHandler h;
    SCM_PROTECT(h, {
        compile_seq(&c, a->list, false, 0);
        chunk_emit(c.chunk, OP_RETURN, 0);
        c.chunk->upval_count = 0;
        result = vptr(vm_make_closure(c.chunk, 0));
    }, {
        raised = true;
        exn    = h.exn;
    });

    ir_arena_free(c.ir_arena);

    if (raised) scm_raise_val(exn);
    return result;
}

val_t compiler_compile_script(val_t expr_list) {
    compiler_check_acyclic(expr_list);   /* #546 */
    ExpandMark mark = expand_mark();
    val_t r = V_VOID;
    ExnHandler h;
    bool raised = false;
    SCM_PROTECT(h, {
        if (expand_enabled()) {   /* the new expander, form by form (C2) */
            val_t e = V_NIL;
            for (val_t p = expr_list; vis_pair(p); p = vcdr(p))
                e = scm_cons_src(expand_toplevel(vcar(p)), e, pair_src(p));
            val_t out = V_NIL;
            for (; vis_pair(e); e = vcdr(e)) out = scm_cons_src(vcar(e), out, pair_src(e));
            expr_list = out;
        }
        CompileScript a = { expr_list };
        r = compile_boxed(compile_script_pass, &a, expr_list);
    }, raised = true);
    expand_done(mark);
    if (raised) scm_raise_val(h.exn);
    return r;
}
