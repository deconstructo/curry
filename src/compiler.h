#ifndef CURRY_COMPILER_H
#define CURRY_COMPILER_H

#include "value.h"
#include "chunk.h"
#include "vm.h"
#include "ir.h"

/* Opaque -- struct body is private to the compiler's own implementation
 * files (compiler.c, compiler_classic.c, ir_lower.c, ir_emit.c,
 * compiler_ir_checks.c; see compiler_internal.h). Forward-declared here so
 * a future external (e.g. C++ LLVM codegen) caller could hold a handle to
 * one without seeing its internals -- no such caller exists yet in this
 * tree. Never dereferenced outside those five files -- the incomplete type
 * here makes that a compile error anywhere else, same as any other
 * opaque-pointer C API. */
typedef struct Compiler Compiler;

/*
 * Compiler — AST (val_t) → bytecode (Chunk / Closure)
 *
 * The reader produces Scheme ASTs as standard cons-cell lists (val_t).
 * The compiler walks them and emits bytecode into a Chunk.
 *
 * Globals are resolved at runtime against the existing GLOBAL_ENV so
 * the VM and the tree-walker share one namespace during migration.
 */

/* Compile a single top-level expression; returns a Closure (val_t). */
val_t compiler_compile(val_t expr);
val_t compiler_compile_unexpanded(val_t expr);   /* already expanded */
/* The form that raises exn, a failed macro expansion, at run time. */
val_t compiler_deferred_raise(val_t exn);
bool  compiler_name_is_value(val_t name);       /* expand.c, rules.c */
bool  compiler_form_hidden(val_t name);          /* #557, for expand.c */
bool  compiler_form_hidden_in(val_t env, val_t name);   /* #1043: in another environment */
void  compiler_note_form_defined(val_t name);    /* #557, for expand.c */
bool  compiler_form_overridable(val_t name);     /* #557, for expand.c */

/* True once any (include ...) or (include-ci ...) was compiled in this process.
 * The .scc cache is keyed on the script's own text, so code that has another
 * file's forms compiled into it must not be cached: the file could change
 * and the cache would still run the old forms. */
bool compiler_included_file(void);
/* The new expander read an include file (expand/expand.c): the script's
 * .scc must not be kept, as for one the compiler included. */
void compiler_note_included_file(void);

/* Set the source name (file path, "<repl>", "<expr>", ...) stamped onto
   every chunk compiled from this point on, for use in backtraces. The
   string must outlive any chunk compiled while it is set (pass a literal
   or a buffer with process lifetime, e.g. argv[]). */
void compiler_set_source_name(const char *name);

/* Set the target environment stamped onto every chunk compiled from this
   point on -- which environment that chunk's OP_LOAD_GLOBAL/STORE_GLOBAL/
   DEF_GLOBAL operate against. Pass V_VOID (the default at process start,
   and after compiler_clear_target_env()) for the ordinary "use GLOBAL_ENV"
   behavior every chunk had before this existed; pass a define-library
   body's own env_new_root() frame to compile that library's top-level
   forms against its isolated environment instead. Thread-local, like
   compiler_set_source_name -- must be reset (or explicitly re-set) before
   the next unrelated compile, since it otherwise stays in effect. */
void compiler_set_target_env(val_t env);
val_t compiler_get_target_env(void);
void compiler_clear_target_env(void);

/* Compile a list of top-level expressions as a script chunk.
   Returns a zero-argument Closure whose body executes all forms
   left-to-right and returns the value of the last one. */
val_t compiler_compile_script(val_t expr_list);

/* #546: raises when form has a circular list in it (outside quote), which
 * the compiler's walks over a form would never finish. Checked on what eval
 * and load hand to the compiler and on what a procedural macro returns. */
void compiler_check_acyclic(val_t form);

/* Raises "<what>: contains a circular list" when the datum, quoted parts and
 * vectors included, holds a cycle (#776). */
void compiler_check_finite_datum(val_t datum, const char *what);

/* Tier 2.1 IR differential self-check (docs/thoughts/
 * performance-chez-kaappi.md §5, src/ir.h): compiles `expr` twice, once
 * via compile_classic() (compile()'s own original, pre-IR dispatch,
 * forced classic-all-the-way-down via a thread-local flag -- see its own
 * comment in compiler.c for why a plain call to compile() no longer
 * suffices now that compile() itself routes through ir_lower/ir_emit)
 * and once via the standalone ir_lower()+ir_emit() path, and returns
 * true iff the resulting bytecode is byte-for-byte identical. Prints a
 * disassembly of both sides to stderr on mismatch. Neither compile run
 * has any side effect outside its own scratch Compiler/Chunk (does not
 * touch GLOBAL_ENV, does not produce a runnable closure) -- this is a
 * verification tool, not part of any live compile path itself, though
 * compile() (the actual live path) now shares the same ir_lower/
 * ir_optimize/ir_emit machinery this function verifies. */
bool compiler_ir_self_check(val_t expr);

/* Tier 2.2 optimizer check: compiles `expr` twice -- once via
 * compile_classic() (unoptimized, genuinely IR-free -- see
 * compiler_ir_self_check's own comment for why compile() itself no
 * longer serves this role), once via ir_lower()+ir_optimize()+
 * ir_emit() (dead-branch elimination on IR_IF, boolean simplification on
 * IR_AND/IR_OR) -- actually RUNS both resulting closures and compares
 * their RESULTS with scm_equal, not their bytecode. Unlike
 * compiler_ir_self_check, byte-identical comparison doesn't apply here:
 * the whole point of ir_optimize is to produce DIFFERENT (shorter)
 * bytecode for inputs where it can prove something, so `expr` must be a
 * self-contained expression safe to actually evaluate (no free/unbound
 * variables, no observable side effects a second run would double up)
 * -- this is a stricter contract than compiler_ir_self_check's, which
 * never executes anything. */
bool compiler_ir_optimize_check(val_t expr);

/* Tier 2.3 local-inliner positive-firing check: compiler_ir_optimize_check
 * above already differentially verifies inlining's correctness for free
 * (its decision logic lives inside ir_emit, not ir_optimize), but a pure
 * result-comparison check can pass even with inlining silently disabled.
 * This proves the feature actually fired for `expr`: true iff the live-IR
 * compile produced strictly MORE bytecode than classic compilation, the
 * signature of a candidate's body being duplicated at its call site(s)
 * instead of compactly loaded-and-called. See its own comment in
 * compiler.c for the full contract. */
bool compiler_ir_inline_fired_check(val_t expr);

/* Tier 2.6 step 1 (docs/archive/performance-chez-kaappi.md §5, item 2.6):
 * exposes ir_lower()+ir_optimize() as a public entry point, real
 * groundwork toward eventually pointing src/llvm/codegen.cpp at the IR
 * instead of raw S-expressions -- but NOT, on its own, a tree codegen.cpp
 * (or anything else) can walk standalone yet. Read this contract
 * carefully before building on it:
 *
 * The IR is LAZILY lowered by design (see ir.h's own comments on
 * IR_VAR_REF and IR_LAMBDA's `body` field) -- ir_lower() alone does NOT
 * recursively lower an entire program in one pass the way a "the IR" of
 * a from-scratch compiler normally would:
 *   - IR_VAR_REF nodes carry only a raw symbol; resolving it to a local
 *     slot / upvalue index / global happens at ir_emit() time, against
 *     whichever Compiler is actively walking that node then -- there is
 *     no standalone, Compiler-independent "resolved" form.
 *   - IR_LAMBDA's body is deliberately left as a raw, un-lowered val_t
 *     list; ir_emit() lowers each body form immediately before emitting
 *     it (interleaved, one statement at a time), not upfront.
 * So the tree returned here is real IR, but every nested lambda body
 * inside it is still raw S-expression, and every variable reference is
 * still an unresolved symbol -- exactly the same lazy contract ir_emit()
 * itself has always worked under. A future codegen.cpp rewrite needs its
 * OWN resolution/nested-lowering machinery (mirroring resolve_local/
 * resolve_upvalue's role), not just a call to this function, to get a
 * tree it can walk standalone. That machinery is the real remaining
 * scope of Tier 2.6's IR-retargeting -- deliberately not attempted here.
 *
 * `expr` is lowered (and optimized) against a fresh, throwaway root
 * Compiler with no enclosing scope -- appropriate for a JIT-eligible
 * chunk's own top-level src_lambda (already isolated: JIT promotion is
 * refused for closures with unresolved free-variable upvalues that
 * aren't first baked in as constants -- see maybe_jit_bcc's own comment,
 * runtime.c), not for an arbitrary nested subexpression that depends on
 * an enclosing scope's locals.
 *
 * Returns the optimized tree; `*out_arena` receives the IRArena it was
 * allocated from (transferring ownership -- the caller must
 * ir_arena_free() it once done reading the tree, exactly the same
 * lifetime contract every other IRArena in this codebase already has,
 * see ir.h's own header comment). */
IRNode *compiler_ir_lower_for_jit(val_t expr, IRArena **out_arena);

/* Tier 2.6 Phase A (docs/archive/tier2-6-llvm-ir-retargeting-plan-
 * 2026-08-25.md): an interleaved-lowering session for a caller (an LLVM
 * codegen dispatcher) that needs to lower a WHOLE function body one form
 * at a time, immediately consuming each form's IR before lowering the
 * next -- unlike compiler_ir_lower_for_jit above, which only ever lowers
 * one single top-level expression per call. See
 * compiler_ir_session_lower_next's own comment (compiler.c) for the full
 * contract, including why lowering never needs this session's
 * locals/upvals to be real, and why each lowering call brackets its own
 * GC-inhibit pair rather than leaving that open across the session.
 *
 *   IRArena *arena;
 *   Compiler *root = compiler_ir_session_new_root("<jit-fn>", &arena);
 *   for each top-level form in the function body, in order:
 *     IRNode *n = compiler_ir_session_lower_next(root, form, is_last, line);
 *     if (!n) { ir_arena_free(arena); abort this JIT attempt; }
 *     ... consume `n` immediately (LLVM-emit it) before lowering the next
 *         form -- required for internal define-syntax registration
 *         ordering, see compiler_ir_session_lower_next's own comment ...
 *   // for a nested (lambda ...) form encountered while consuming:
 *   Compiler *child = compiler_ir_session_new_child(root, "<nested>");
 *   // ... lower/consume the nested body against `child`, same loop shape ...
 *   ir_arena_free(arena);  // once the WHOLE top-level function is done,
 *                          // success or abort -- single owner, same as
 *                          // every other IRArena in this codebase.
 *
 * `name` lifetime (found missing from an earlier version of this comment
 * by independent code review): stored UNOWNED on the session's Compiler,
 * exactly the same contract compiler_set_source_name's own comment above
 * already documents for that similar case -- the string must outlive the
 * session, since a named-let form lowered through it embeds this same
 * pointer into a persisted IR_LAMBDA node kept alive in the session's
 * arena (ir_lower_let -> ir_lower_lambda). Pass a
 * literal or a buffer with process lifetime, never a transient stack
 * buffer or a temporary std::string's c_str() that won't outlive the
 * call that created it.
 */
Compiler *compiler_ir_session_new_root(const char *name, IRArena **out_arena);
Compiler *compiler_ir_session_new_child(Compiler *parent, const char *name);
IRNode   *compiler_ir_session_lower_next(Compiler *c, val_t form, bool tail, int line);

/* #557: a top-level definition of `name` in `target_env` (V_VOID: the global
 * environment) hides the form of that name, if it is one that may be hidden.
 * modules.c calls this for a library body before running it. */
void compiler_note_defined_name(val_t target_env, val_t name);
/* ir_emit open-coded a call of name (the core's binding of it) in target_env, a
 * library or environment frame; compiler_open_coded_in asks, for env.c's define. */
void compiler_note_open_coded(val_t target_env, val_t name);
bool compiler_open_coded_in(val_t env, val_t name);
void ir_emit_init_open_code(void);
/* A top-level define of name, which is the core's open-coded cell now, has been
 * compiled in target_env: calls of name compiled after it are not open-coded. */
void compiler_note_defining_core(val_t target_env, val_t name);
bool compiler_defining_core_in(val_t target_env, val_t name);
bool ir_emit_open_code_cell_p(const val_t *slot);
bool compiler_name_defined_in(val_t env, val_t name);

#endif /* CURRY_COMPILER_H */
