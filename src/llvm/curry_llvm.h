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
 * Chunk (bytecode)
 *   │
 *   ▼ curry::bcjit_translate()      (bcjit.cpp)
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

/* ---- Query ---- */

/* True when LLVM backend is compiled in and initialised. */
bool curry_llvm_available(void);

/* Dump the LLVM IR for the most recently compiled (bytecode) module to stderr. */
void curry_llvm_dump_last(void);

/* Tiered JIT (bcjit.cpp): translate a Chunk's bytecode. `chunk` is a
 * Chunk *. Returns a T_JITCLOSURE whose hdr.flags has JITC_BYTECODE set
 * (bcjit_rt.h), or V_VOID if the JIT is unavailable or the translator
 * refuses the chunk. On failure, if errbuf is not NULL, the reason is
 * copied into it (at most errlen bytes, always NUL-terminated). */
val_t curry_llvm_jit_compile_chunk(void *chunk, char *errbuf, size_t errlen);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* CURRY_LLVM_H */
