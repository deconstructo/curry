/*
 * Curry LLVM backend — public C interface.
 *
 * The backend is an optional compile target (BUILD_LLVM=ON).  When present,
 * hot BcClosure objects are JIT-compiled to native code via LLVM ORC v2
 * and run in place of the bytecode VM.  The bytecode VM is always available
 * as a fallback.
 *
 * Architecture overview
 * ---------------------
 * Source AST (tree-walker Closure)
 *   │
 *   ▼ curry::codegen_procedure()
 * LLVM IR Module  — opaque-pointer mode, gc "curry-statepoint" on every fn
 *   │
 *   ▼ LLJIT::addIRModule()
 * Native code  — called directly; GC stack maps emitted by LLVM
 *
 * GC invariants (MUST be maintained from day 1, cannot be retrofitted):
 *   - Every function bears  gc "curry-statepoint"  in its LLVM IR.
 *   - Every call site that can trigger GC is a gc.statepoint intrinsic.
 *   - Object references are  ptr  (opaque, LLVM 15+); no  i64*  casts.
 *   - Write barriers use  llvm.gcwrite  at every heap-to-heap pointer store.
 *
 * Threading: one LLJIT instance per thread (thread-local singleton).
 */

#ifndef CURRY_LLVM_H
#define CURRY_LLVM_H

#include "../value.h"
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Initialisation ---- */

/* Initialise LLVM targets, JIT session, and register the curry-statepoint
 * GC strategy.  Call once after gc_init() and before any compile request. */
void curry_llvm_init(void);

/* Tear down — called at process exit. */
void curry_llvm_fini(void);

/* #547: waits for a JIT compile in progress on any thread and keeps any
 * other from starting, for the rest of the process. Called just before the
 * process exits: exit() then destroys LLVM's own global objects, which a
 * detached actor thread could otherwise still be compiling with. */
void curry_llvm_stop(void);

/* ---- Top-level entry points ---- */

/* JIT-compile and immediately call thunk (a Scheme lambda of 0 args).
 * Falls back to apply_arr if compilation fails.
 * Returns the Scheme value produced by the thunk. */
val_t curry_jit_call(val_t thunk);

/* JIT-compile and immediately evaluate a raw S-expression (bypasses the
 * bytecode compiler).  expr is a single Scheme form.
 * Falls back to scheme_eval() if LLVM compilation fails. */
val_t curry_jit_eval_expr(val_t expr);

/* ---- Query ---- */

/* True when LLVM backend is compiled in and initialised. */
bool curry_llvm_available(void);

/* Dump the LLVM IR for the most recently compiled module to stderr. */
void curry_llvm_dump_last(void);

/* Tiered JIT: compile a (lambda params body...) AST to a T_JITCLOSURE.
 * Returns V_VOID if JIT is unavailable or compilation fails; prints
 * nothing. On failure, if errbuf is not NULL, the reason is copied into it
 * (at most errlen bytes, always NUL-terminated). */
val_t curry_llvm_jit_compile(val_t src_lambda, char *errbuf, size_t errlen);

/* Tiered JIT, bytecode backend (bcjit.cpp): translate a Chunk's bytecode.
 * `chunk` is a Chunk *. Returns a T_JITCLOSURE whose hdr.flags has
 * JITC_BYTECODE set (bcjit_rt.h), or V_VOID with the reason in errbuf, as
 * for curry_llvm_jit_compile. */
val_t curry_llvm_jit_compile_chunk(void *chunk, char *errbuf, size_t errlen);

/*
 * Compile a list of top-level S-expressions (parsed from a .scm file) and
 * write the resulting LLVM IR to `out_path`.
 *
 * fmt: 'l' → .ll (human-readable IR text)
 *      'b' → .bc (LLVM bitcode)
 *
 * Returns true on success.
 */
bool curry_emit_llvm(val_t forms, const char *out_path, char fmt);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* CURRY_LLVM_H */
