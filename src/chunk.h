#ifndef CURRY_CHUNK_H
#define CURRY_CHUNK_H

#include <stdint.h>
#include <stdio.h>
#include "value.h"
#include "opcode.h"
#include "object.h"

/*
 * Chunk — a compiled unit of bytecode.
 *
 * Produced by the compiler for each lambda (top-level or nested).
 * The VM executes chunks; closures wrap a chunk with captured upvalues.
 *
 * Memory: chunks are GC-managed (T_CHUNK).  The code and constants
 * arrays are resized via realloc during compilation then frozen.
 */

/* Monomorphic inline cache entry for OP_LOAD_GLOBAL / OP_STORE_GLOBAL.
 * slot points directly into the EnvFrame vals array; version mirrors
 * the root frame's version so we can detect if it reallocated. */
typedef struct { val_t *slot; uint32_t version; } GlobCacheEntry;

/* Debug info: one local variable's name and the bytecode range where its
 * stack slot holds it.  Slots are reused across scopes, so the same slot
 * may appear in several entries with disjoint [start_pc, end_pc) ranges.
 * Not persisted in .scc files (matching name/source_name). */
typedef struct {
    val_t    name;      /* interned symbol                              */
    uint16_t slot;      /* frame slot index                             */
    int      start_pc;  /* first bytecode offset where the local exists */
    int      end_pc;    /* one past the last offset; -1 until closed    */
} LocalDebugEntry;

typedef struct {
    Hdr       hdr;        /* type = T_CHUNK; must be first               */
    uint8_t  *code;       /* bytecode stream                             */
    int       code_len;   /* used bytes                                  */
    int       max_label;  /* compile time: the largest jump target patched
                             so far (chunk_patch16), -1 for none; see
                             emit_init_store in compiler.c              */
    int       code_cap;   /* allocated bytes                             */

    val_t    *constants;  /* constant pool (numbers, strings, symbols,
                             nested Chunk* wrapped as val_t)             */
    int       const_len;
    int       const_cap;

    int      *lines;      /* source line number per bytecode byte        */
    int       line_cap;

    int       arity;      /* >=0: exact required arg count.
                             <0: variadic; fixed (required) count is
                             -arity-1, plus one rest-list parameter.       */
    int       local_count;/* number of local variable slots              */
    int       upval_count;/* number of captured upvalues                 */
    const char *name;     /* function name for error messages (or NULL)  */
    const char *source_name; /* source file/unit for backtraces (or NULL);
                                 caller-owned, must outlive the chunk     */

    GlobCacheEntry *glob_cache; /* parallel to constants[], filled lazily; GC-traced */
    /* Issue #162 follow-up: a coarse spinlock (0=unlocked, 1=locked)
     * serializing WRITES to glob_cache entries only -- reads stay fully
     * lock-free via vm.c's gcache_load. Without this, two actor threads
     * racing a cache-fill for the SAME entry (e.g. both miss around a
     * concurrent GLOBAL_ENV frame_grow) could interleave their two
     * independent field writes into a torn (slot, version) pair that
     * neither writer produced -- gcache_load/gcache_store's acquire/
     * release pairing only protects one writer against readers, not
     * writer against writer. Cache fills are infrequent (a miss, or an
     * explicit define/set!), never the hot read path, so a spinlock here
     * costs nothing in practice. Zero-initialized like every other Chunk
     * field (chunk_new), so unlocked by default with no explicit init
     * needed on the .scc-load path either. */
    int glob_cache_lock;

    /* Per-call-site cache for OP_MODULE_FORM (the tree-eval
     * passthrough for import/define-library/library -- see
     * compiler.c's tree-eval punt block). Parallel to constants[] like
     * glob_cache, grown alongside it in chunk_add_const. NULL/unset
     * slots hold 0 (not a valid heap pointer, matching glob_cache's own
     * NULL-slot convention); a non-zero slot holds the memoized result
     * of already having run constants[i] through eval() once.
     *
     * Deliberately NEVER touched by src/scc.c's serializer, the same way
     * glob_cache never is: every chunk, whether freshly compiled or
     * loaded from .scc, starts with this NULL and rebuilds lazily during
     * execution. This is what makes the cache safe to have at all --
     * .scc writes happen AFTER the compiling process has already run the
     * chunk once (see main.c's write_pending_scc_atexit), so if this
     * array's post-execution state were serialized, a "already imported"
     * cached slot would leak into the file; a FRESH process loading that
     * .scc would then wrongly skip re-running import/define-library
     * against its own empty GLOBAL_ENV. Not serializing it at all sidesteps
     * that entirely, at the cost (same as glob_cache) of the cache
     * starting cold again on every new process -- fine, since it only
     * ever helps within one process's repeated execution of the same
     * chunk (e.g. an import nested inside a function called from a loop),
     * never across process boundaries anyway. */
    val_t *module_form_cache;

    LocalDebugEntry *local_debug; /* debugger's slot→name map; may be NULL */
    int       local_debug_len;
    int       local_debug_cap;

    /* Tiered JIT: source AST preserved for hot-swap to native code.
     * src_lambda = (lambda params body...) form; V_VOID if unavailable.
     * upval_names[i] = interned symbol for upvalue i; NULL if unavailable. */
    val_t  src_lambda;
    val_t *upval_names;

    /* Which environment OP_LOAD_GLOBAL/OP_STORE_GLOBAL/OP_DEF_GLOBAL
     * target for this chunk. V_VOID (the default) means "use GLOBAL_ENV",
     * matching every chunk compiled before this field existed. Set via
     * compiler_set_target_env() before compiling a define-library body,
     * so a library's own top-level defines/references resolve against
     * its isolated root environment instead of the shared global one --
     * see compiler.c's init_compiler() and vm.c's TARGET_ENV macro. A
     * compile-time-fixed property of the code (like source_name above),
     * not a per-call-site or per-closure one: a nested lambda compiled
     * as part of a library body must keep resolving its global refs
     * against that same library's env regardless of which unrelated
     * code later calls it.
     *
     * NOT YET SAFE for a target_env other than V_VOID/GLOBAL_ENV to be
     * reachable from more than one thread until Track 2 of the
     * eval-elimination migration lands (see docs/thoughts/ and project
     * memory) -- env.c's frame_is_global() was widened to cover any root
     * frame, not just literal GLOBAL_ENV, specifically so a
     * define-library body's env_new_root() frame gets the same seqlock
     * protection GLOBAL_ENV always has once it becomes possible to call
     * into it from two actor threads at once, but this has not yet been
     * verified end-to-end with an actual concurrent test (nothing
     * currently compiles a chunk with target_env != V_VOID). Also not
     * yet handled: src/scc.c's .scc cache serializer does not persist
     * this field, so a chunk compiled against a non-default target_env
     * would silently revert to GLOBAL_ENV after a cache round-trip --
     * must be resolved before Track 2 relies on .scc caching for
     * define-library bodies. */
    val_t  target_env;

    /* Set by resolve_macro (compiler.c) whenever compiling this
     * chunk's body -- or a lambda nested textually inside it, arbitrarily
     * many levels deep -- resolves a macro use via a let-syntax/letrec-
     * syntax-local binding, as opposed to one bound by top-level
     * define-syntax (visible in GLOBAL_ENV, and already safely detected
     * there by the LLVM JIT's own codegen.cpp guard). A let-syntax-local
     * macro's binding is invisible outside the lexical form that
     * introduced it, so it has no GLOBAL_ENV entry for that guard to
     * find -- and the enclosing let-syntax form itself is never part of
     * a nested lambda's own src_lambda (just above; the let-syntax
     * wrapper is evaluated once at define time to produce the closure,
     * then discarded), so codegen.cpp's unsupported-forms name list
     * can't catch it by string-matching the AST either. Marked on every
     * enclosing chunk up to the one owning the macro, not just the
     * innermost one actually referencing it, because codegen.cpp's
     * emit_lambda compiles a nested lambda literal INLINE into its
     * enclosing closure's own native code rather than through that
     * nested lambda's independent maybe_jit_bcc gate -- an unmarked
     * outer chunk would still get JIT-promoted and inline-compile
     * straight through, missing the correctly-set inner flag entirely.
     * maybe_jit_bcc (runtime.c) checks this flag and permanently
     * declines JIT promotion for such a chunk, the same way it already
     * does for target_env above -- see issue #114. */
    bool   uses_local_macro;
    uint8_t call_scan;   /* chunk_has_call cache: 0 not scanned, 1 no call, 2 has a call (not persisted) */

    /* LLVM JIT code shared by every closure of this chunk (issue #288):
     * 0 = not compiled yet, V_FALSE = being compiled or not compilable,
     * a T_JITCLOSURE = compiled. Every closure of the chunk uses it,
     * upvalues included: the native function takes its closure as an
     * argument. Without this cache each new closure instance reached the
     * call threshold on its own and was compiled again, and
     * LLVM keeps every compiled module. */
    val_t  jit_shared;

    /* Calls made to closures of this chunk, all instances together, counted
     * until the chunk is compiled. Per chunk, not per closure: a closure
     * made in a loop is called once, and a per-closure count never reached
     * the threshold, so every call of it ran in a nested interpreter. */
    uint32_t jit_calls;

    /* Why the JIT refused this chunk, or NULL if it has not refused it
     * (not tried yet, or compiled). Set once (first reason wins) by
     * jit_note_refusal in runtime.c; read by (jit-refusal-reason proc) and
     * the CURRY_JIT_LOG report. Points at a static string or a GC-allocated
     * copy of the code generator's error message. Not persisted in .scc. */
    const char *jit_refusal;
} Chunk;

/* Allocate a fresh empty chunk */
Chunk *chunk_new(void);

/* Stamp source_name on this chunk and every nested chunk reachable through
 * its constant pool (lambdas compiled inside it). Used to attach a source
 * file to chunks loaded from .scc, which does not persist source_name. */
void chunk_set_source_name_recursive(Chunk *c, const char *name);

/* Does the code contain a non-tail call instruction (OP_CALL, OP_CALL_GLOBAL)?
 * Only such a frame can be waiting for a call to return, so only its slots can
 * be restored from a captured continuation (full-continuations design, 4.1);
 * the compiler boxes the assigned locals of exactly these functions. The
 * answer is cached in the chunk; call it only once the chunk is complete. */
bool chunk_has_call(Chunk *c);

/* The call instruction that ends exactly at `ip` (the saved ip of a frame
 * that is waiting for a call to return is the offset after the call). Returns
 * 1 if it is OP_CALL or OP_CALL_GLOBAL(_W); 2 if it is OP_TAIL_CALL or
 * OP_TAIL_CALL_GLOBAL(_W) (native code makes a tail call as a call followed
 * by a return, so a frame can wait on one: when the callee returns, this
 * frame returns the same value); 0 if the instruction before `ip` is
 * something else; -1 if the walk from the start of the
 * code does not land on `ip`, which means `ip` is not an instruction boundary
 * or an operand size here is wrong. For OP_CALL,
 * *callee_slot is true (the callee was pushed below the arguments); for the
 * global forms it is false (the callee is looked up, not pushed), and
 * *global_ci (if not NULL) is the constant-pool index of the callee's name;
 * it is -1 for OP_CALL and OP_TAIL_CALL, and CHUNK_CALLEE_SELF for
 * OP_SELF_TAIL_CALL (the callee is the running closure; kind 2, no callee
 * slot). The operand sizes are those of verify_chunk in scc.c. */
#define CHUNK_CALLEE_SELF (-2)
int chunk_pending_call(const Chunk *c, const uint8_t *ip, int *argc, bool *callee_slot, int *global_ci);
/* The (narrow) opcode of the instruction that ends exactly at ip, or -1. */
int chunk_op_ending_at(const Chunk *c, const uint8_t *ip);
/* Bytes of operands after the opcode at pc, or -1 for one the compiler never emits. */
int chunk_operand_len(const Chunk *c, int pc);

/* Emit one byte; returns byte offset of the emitted byte */
int chunk_emit(Chunk *c, uint8_t byte, int line);

/* Emit a wide 16-bit operand (little-endian) */
void chunk_emit16(Chunk *c, uint16_t val, int line);

/* Add a constant to the pool; returns its index */
int chunk_add_const(Chunk *c, val_t v);

/* Patch a 16-bit jump target at offset `at` */
void chunk_patch16(Chunk *c, int at, uint16_t target);

/* Record a local variable for the debugger; returns the entry index.
 * end_pc starts at -1; close it with chunk_local_debug_end when the local
 * leaves scope, or leave it for chunk_local_debug_finalize. */
/* A boxed local (#448) is marked by this bit of its slot number; readers of
 * LocalDebugEntry.slot mask it with LDBG_SLOT_MASK. */
#define LDBG_BOXED     0x8000
#define LDBG_SLOT_MASK 0x7fff
int  chunk_local_debug_add(Chunk *c, val_t name, int slot, int start_pc);
void chunk_local_debug_end(Chunk *c, int idx, int end_pc);
/* Stamp code_len as end_pc on every still-open entry (params, top-levels). */
void chunk_local_debug_finalize(Chunk *c);

/* Current write position (for computing jump offsets) */
static inline int chunk_pos(const Chunk *c) { return c->code_len; }

/* Disassemble to stderr (debug) */
void chunk_disasm(const Chunk *c, const char *label, FILE *out);

#endif /* CURRY_CHUNK_H */
