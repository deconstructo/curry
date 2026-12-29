/*
 * scc.c — Scheme Compiled Cache: serialize / deserialize Chunk trees.
 *
 * The constant pool can contain:
 *   immediates  — fixnum, bool, char, nil, void, eof  (raw uint64_t)
 *   T_FLONUM    — double
 *   T_BIGNUM    — GMP mpz, written as hex string
 *   T_RATIONAL  — GMP mpq, written as "num/den" hex string
 *   T_COMPLEX   — two recursively-tagged constants (real, imag)
 *   T_QUATERNION— four doubles
 *   T_OCTONION  — eight doubles
 *   T_STRING    — uint32_t len + UTF-8 bytes
 *   T_SYMBOL    — uint32_t len + UTF-8 bytes (re-interned on load; a file
 *                 with an uninterned symbol in its constants is not written)
 *   T_PAIR      — two recursively-tagged constants (car, cdr); from quoted lists
 *   T_VECTOR    — uint32_t len + recursively-tagged elements; from quoted vectors
 *   T_BYTEVECTOR— uint32_t len + raw bytes; from #u8(...) literals
 *   T_RECORD_TYPE — name (recursively-tagged) + uint32_t nfields +
 *                   nfields recursively-tagged field names; from
 *                   define-record-type's compiled RTD constant
 *   Chunk*      — stored as raw val_t for OP_CLOSURE; serialized recursively
 *
 * const_kind() is a closed enumeration by design: any OTHER heap type
 * embedded as a bytecode constant (a Closure, Primitive, etc.) has no
 * serializable representation and is a compiler bug, not something this
 * format degrades gracefully for — see const_kind()'s default case.
 */

#include "eval.h"
#include "scc.h"
#include "version.h"
#include "opcode.h"
#include "scc_build_id.h"   /* generated: cmake/SccBuildId.cmake */
#include "gc.h"
#include "object.h"
#include "symbol.h"
#include "set.h"
#include "numeric.h"
#include "modules.h"
#include "expand/expand.h"
#include "builtins.h"   /* scm_cons */
#include "scc_io.h"   /* the new expander's data (expand/persist.c) */

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>

/* ── Format constants ───────────────────────────────────────────────────── */

#define SCC_MAGIC       "CURRYBC"   /* 7 bytes, no NUL */
/* v11: no change to the layout. New opcodes (OP_BOX_LOCAL, OP_UNBOX,
 * OP_BOX_SET, #448) that an older binary does not know; the compiler will
 * emit them for a captured, assigned variable.
 * v10: no change to the layout. with-exception-handler compiles to different
 * code (#407: OP_HANDLER_RETURNED follows the handler call, which is no longer
 * a tail call; the opcode is new and shifts the numbers after it), and the
 * cache is keyed on the source text only.
 * v9: no change to the layout. guard compiles to different code (#406: its
 * handler takes a second argument, OP_RAISE pops two values, OP_CALL_CC is
 * new), and the cache is keyed on the source text only, so without a new
 * number a script cached by an older binary would keep its old guard code.
 * v12: no change to the layout. case, quasiquote, symbolic and define-algebra
 * call %-names (#526: %memv, %cons, %list, %append, %sym-var, %sym-expr), so
 * a script cached by an older binary would keep calling the plain names, and
 * one cached by this binary fails on an older one.
 * v13: no change to the layout. Record accessors and mutators pass their
 * record type to %record-ref/%record-set! (#544), so cached code from an
 * older binary would keep accessors that do not check the type.
 * v14: no change to the layout. A quasiquote vector template with an
 * unquote compiles to a %list->vector call (#539); cached code from an
 * older binary would keep the unexpanded vector constant.
 * v15: no change to the layout. An assigned local that no closure captures is
 * boxed when its function contains a call (full continuations); cached code
 * from an older binary keeps it in a plain slot, which a re-entered
 * continuation would restore to its old value.
 * v16: no change to the layout. New opcode OP_VALUES_TO_LIST, appended;
 * (call-with-values p c) compiles to a call, a conversion and an OP_APPLY
 * instead of OP_CALL_WITH_VALUES, and OP_APPLY counts as a call for the
 * boxing rule. Cached code from an older binary would keep the C-frame
 * versions, which a continuation cannot pass through.
 * v17: two new header fields after the version string: the build ID
 * (CURRY_SCC_BUILD_ID, a u64 hash of the compiler's sources, written by
 * cmake/SccBuildId.cmake) and the opcode count (OP_COUNT, a u32). The reader
 * refuses a file whose ID or count differs from its own, so a binary built
 * from changed sources never loads code another build compiled, whether or
 * not this number was raised. The number still has to be raised for a
 * change to the file layout.
 * v18: no change to the layout. Flat closures
 * (docs/thoughts/flat-closures-2026-12-21.md): OP_STORE_UP and OP_CLOSE_UP
 * are gone, which renumbers the opcodes after them, and OP_FIX_FREE is new.
 * The build ID and opcode count already refuse an older file; the number is
 * raised to record the change.
 * v19: a list of the files the script depends on, after the source hash
 * (#859; see scc.h).
 * v20: CTAG_RENAMED, a local renamed by the new expander (an uninterned
 * symbol with SYM_RENAMED): its index in the file and its name.
 * v21: library caches (expander piece 4). A kind byte after the opcode
 * count: 0 a program, 1 a library (scc_lib_load). CTAG_ENV, an environment
 * the file's code is compiled in, by its index in the file's list of them;
 * and each chunk's target_env, after uses_local_macro.
 * v22: CTAG_EXPAND, the new expander's data: syntax objects with their
 * scopes and the scopes' bindings, compiled patterns, templates and
 * macros, and the procedures syntax-case output calls (expand/persist.c,
 * expander piece 4). */
#define SCC_FMT_VER     '\x16'   /* v8: persist Chunk.uses_local_macro (issue
                                    #114 -- a let-syntax/letrec-syntax-local
                                    macro use has no GLOBAL_ENV binding and
                                    isn't textually present in src_lambda, so
                                    maybe_jit_bcc (runtime.c) needs this flag,
                                    set by classify_head at compile time, to
                                    know to decline JIT promotion for such a
                                    chunk. Not persisting it would silently
                                    lose the #114 fix's protection on the
                                    very next run of the same script once its
                                    .scc cache exists. (Chunk's target_env,
                                    a few lines above it in chunk.h, is
                                    persisted too since v21, for library
                                    caches.)
                                  v7: OP_TAIL_APPLY inserted into the opcode
                                    enum (issue #102 -- apply is now tail-
                                    callable), shifting every subsequent
                                    opcode's numeric value. Same bytecode-
                                    encoding-change treatment as v5 below.
                                  v6: persist Chunk.src_lambda (the original
                                    (lambda params . body) source form, used for
                                    tiered-JIT hot-swap and now also for the
                                    procedure-lambda/procedure-arglist introspection
                                    primitives) -- previously never written, so a
                                    cache HIT silently lost it (returned #f) even
                                    though the same script's first-ever run (a cache
                                    MISS, compiled fresh in memory) had it. Found via
                                    the (srfi 279) inspect test suite failing only
                                    on its second run, never its first.
                                  v5: OP_TAIL_CALL_WITH_VALUES inserted into the
                                    opcode enum, shifting every subsequent opcode's
                                    numeric value -- any .scc compiled by an older
                                    binary encodes bytecode using the OLD numbering,
                                    which the new binary would silently misinterpret
                                    as different opcodes rather than refuse to load.
                                    Bump this on any opcode.h reordering/insertion,
                                    not just cache-*structure* changes (v4 above was
                                    that kind); this one is a bytecode *encoding*
                                    change and needs the same treatment. */
#define SCC_SENTINEL    0xCAFEBEEFu
#define SCC_SHEBANG     "#!/usr/bin/env curry\n"

/* Constant-pool type tags written before each constant */
#define CTAG_IMM        0
#define CTAG_FLONUM     1
#define CTAG_BIGNUM     2
#define CTAG_RATIONAL   3
#define CTAG_COMPLEX    4
#define CTAG_QUAT       5
#define CTAG_OCT        6
#define CTAG_STRING     7
#define CTAG_SYMBOL     8
#define CTAG_CHUNK      9
#define CTAG_PAIR       10
#define CTAG_VECTOR     11
#define CTAG_BYTEVEC    12
#define CTAG_RECORD_TYPE 13
#define CTAG_RENAMED    14   /* v20: a local the new expander renamed (SYM_RENAMED) */
#define CTAG_ENV        15   /* v21: one of the file's environments, by index */
#define CTAG_EXPAND     16   /* v22: the new expander's data, written by expand/persist.c */

#define SCC_KIND_PROGRAM 0
#define SCC_KIND_LIBRARY 1

/* ── Write helpers ──────────────────────────────────────────────────────── */

/* Every stream written here is this write's own (the file it opened, or a
 * memory stream for one unit) and no other thread uses it, so the bytes go
 * out with putc_unlocked: fputc and fwrite lock the stream on each call,
 * and with one call per field that locking took most of a write's time. */
static bool wb(FILE *f, uint8_t v) { return putc_unlocked(v, f) != EOF; }

static bool wu32(FILE *f, uint32_t v) {
    for (int i = 0; i < 4; i++, v >>= 8)
        if (putc_unlocked((uint8_t)v, f) == EOF) return false;
    return true;
}

static bool wi32(FILE *f, int32_t v)  { return wu32(f, (uint32_t)v); }

static bool wu64(FILE *f, uint64_t v) {
    for (int i = 0; i < 8; i++, v >>= 8)
        if (putc_unlocked((uint8_t)v, f) == EOF) return false;
    return true;
}

static bool wbytes(FILE *f, const void *p, uint32_t n) {
    if (n > 64) return fwrite(p, 1, n, f) == n;
    const uint8_t *b = p;
    for (uint32_t i = 0; i < n; i++)
        if (putc_unlocked(b[i], f) == EOF) return false;
    return true;
}

static bool wstr(FILE *f, const char *s, uint32_t len) {
    return wu32(f, len) && wbytes(f, s, len);
}

/* ── Read helpers ───────────────────────────────────────────────────────── */

/* A file being loaded, read into memory whole (scc_slurp): fields are read
 * from the buffer, not with a stdio call each, which cost 70-85 ns a call on
 * macOS and made reading a cache as slow as compiling its source. */
struct SccIn { const uint8_t *p, *end; };

/* The whole of a regular file. #518: a file whose size we cannot get (a
 * pipe) is not loaded. buf is malloc'd: free it after the load. */
#define SCC_MAX_FILE (1ull << 30)
static bool scc_slurp(FILE *f, uint8_t **buf, SccIn *in) {
    struct stat st;
    *buf = NULL;
    if (fstat(fileno(f), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0
        || (uint64_t)st.st_size > SCC_MAX_FILE) return false;
    size_t n = (size_t)st.st_size;
    uint8_t *b = malloc(n ? n : 1);
    if (!b) return false;
    if (n && fread(b, 1, n, f) != n) { free(b); return false; }
    uint8_t extra;
    if (fread(&extra, 1, 1, f) != 0) { free(b); return false; }   /* it grew since fstat */
    *buf = b;
    in->p = b;
    in->end = b + n;
    return true;
}

/* Skip a shebang line (#! ...\n) if present. */
static void skip_shebang(SccIn *f) {
    if (f->end - f->p < 2 || f->p[0] != '#' || f->p[1] != '!') return;
    const uint8_t *nl = memchr(f->p, '\n', (size_t)(f->end - f->p));
    f->p = nl ? nl + 1 : f->end;
}

static bool rbytes(SccIn *f, void *out, size_t n) {
    if ((size_t)(f->end - f->p) < n) return false;
    if (n) memcpy(out, f->p, n);
    f->p += n;
    return true;
}

static bool rb(SccIn *f, uint8_t *v) {
    if (f->p >= f->end) return false;
    *v = *f->p++;
    return true;
}

static bool ru32(SccIn *f, uint32_t *v) {
    if (f->end - f->p < 4) return false;
    const uint8_t *b = f->p;
    *v = (uint32_t)b[0] | ((uint32_t)b[1]<<8)
       | ((uint32_t)b[2]<<16) | ((uint32_t)b[3]<<24);
    f->p += 4;
    return true;
}

static bool ri32(SccIn *f, int32_t *v) {
    uint32_t u;
    if (!ru32(f, &u)) return false;
    *v = (int32_t)u;
    return true;
}

static bool ru64(SccIn *f, uint64_t *v) {
    if (f->end - f->p < 8) return false;
    const uint8_t *b = f->p;
    *v = (uint64_t)b[0]        | ((uint64_t)b[1]<<8)
       | ((uint64_t)b[2]<<16)  | ((uint64_t)b[3]<<24)
       | ((uint64_t)b[4]<<32)  | ((uint64_t)b[5]<<40)
       | ((uint64_t)b[6]<<48)  | ((uint64_t)b[7]<<56);
    f->p += 8;
    return true;
}

/* #518: a count or length read from the file is checked against the bytes
 * left in the file before anything is allocated for it, so a ~100-byte file
 * cannot ask for gigabytes. */
static uint64_t scc_left(const SccIn *f) {
    return (uint64_t)(f->end - f->p);
}

/* True if `count` items of at least `min_bytes` each can still be in the file. */
static bool scc_fits(const SccIn *f, uint64_t count, uint64_t min_bytes) {
    uint64_t left = scc_left(f);
    return min_bytes == 0 || count <= left / min_bytes;
}

/* Read a length-prefixed byte string into a malloc'd NUL-terminated buffer.
   Returns NULL on failure.  Caller must free(). */
static char *rstr(SccIn *f, uint32_t *len_out) {
    uint32_t len;
    if (!ru32(f, &len)) return NULL;
    if (len == UINT32_MAX) return NULL;  /* would wrap malloc(len+1) */
    if (!scc_fits(f, len, 1)) return NULL;   /* #518 */
    char *buf = malloc(len + 1);
    if (!buf) return NULL;
    if (!rbytes(f, buf, len)) { free(buf); return NULL; }
    buf[len] = '\0';
    if (len_out) *len_out = len;
    return buf;
}

/* ── Forward declarations ───────────────────────────────────────────────── */

static bool write_chunk(FILE *f, const Chunk *c);
static bool read_chunk(SccIn *f, Chunk *c);
static bool write_const_body(FILE *f, val_t v);
/* Set when the last write was refused for an uninterned symbol, so that
 * --compile can say why (scc_refused_gensym). */
static CURRY_THREAD_LOCAL bool scc_saw_uninterned;
/* Likewise for the new expander's data that cannot be written (a scope of
 * another library's environment, a local procedural macro). */
static CURRY_THREAD_LOCAL bool scc_saw_syntax;
/* The new expander's renamed locals (SYM_RENAMED) in the file being written
 * or read: symbol -> index when writing, index -> symbol when reading. Each
 * is written as its index in order of first appearance, and its name; the
 * reader makes one fresh uninterned symbol per index, so two locals stay
 * distinct and every use of one stays eq?. Unlike a symbol made by gensym
 * (refused, #975), which running code makes and may compare with a cached
 * constant, a renamed local comes only from expanding this file, so nothing
 * outside the file can make it, and a fresh symbol per load cannot be told
 * apart. (Until piece 2b one can become a value: an old-expander macro that
 * quotes an operand naming a local. It is still made by this file alone.) V_FALSE outside a write or a load. */
static CURRY_THREAD_LOCAL val_t    scc_renamed = V_FALSE;   /* gc-ok: also in the frame of the write or load that set it */
/* A raise out of a write can leave it set; every use sets it first. */
static CURRY_THREAD_LOCAL uint32_t scc_renamed_n;
#define SCC_MAX_RENAMED (1u << 24)
static bool read_const_body(SccIn *f, val_t *out);
static bool verify_chunk(const Chunk *c);

/* Constants (and the chunks inside them) nest at most this deep in a .scc
 * file. The writer and the reader share the limit, so a file the writer
 * produces is one the reader accepts: with only a stack check on each side,
 * a constant nested 50000 deep was written and then refused on every load,
 * since the reader's frames are bigger. A deeper constant is not cached
 * (the script still runs from source). The stack check stays as well, for
 * a thread whose stack is small. */
#define SCC_MAX_DEPTH 10000
static CURRY_THREAD_LOCAL int scc_depth;

/* v21: the environments the code of the file being written or read is
 * compiled in: a library file's own frame first, then one per library it
 * defines (modules.c). A constant or a chunk's target_env that is one of
 * them is written as its index; any other environment is not written, and
 * the unit is not cached. NULL outside a library's write or load. */
static CURRY_THREAD_LOCAL const val_t *scc_envs;   /* gc-ok: the array is in the frame of the write or load that set it */
static CURRY_THREAD_LOCAL uint32_t     scc_n_envs;
#define SCC_MAX_ENVS 4096

#define SCC_TE_DEFAULT UINT32_MAX
#define SCC_TE_GLOBAL  (UINT32_MAX - 1)

static int env_index(val_t env) {
    for (uint32_t i = 0; i < scc_n_envs; i++)
        if (scc_envs[i] == env) return (int)i;
    return -1;
}

/* ── For expand/persist.c (scc_io.h) ───────────────────────────────────── */

static bool write_const(FILE *f, val_t v);
static bool read_const(SccIn *f, val_t *out);

bool scc_io_u8(FILE *f, uint8_t v)         { return wb(f, v); }
bool scc_io_u32(FILE *f, uint32_t v)       { return wu32(f, v); }
bool scc_io_const(FILE *f, val_t v)        { return write_const(f, v); }
bool scc_in_u8(SccIn *f, uint8_t *v)       { return rb(f, v); }
bool scc_in_u32(SccIn *f, uint32_t *v)     { return ru32(f, v); }
bool scc_in_const(SccIn *f, val_t *out)    { return read_const(f, out); }
bool scc_in_fits(SccIn *f, uint64_t n, size_t each) { return scc_fits(f, n, each); }
int      scc_io_env_index(val_t env) { return env_index(env); }
uint32_t scc_io_env_count(void)      { return scc_n_envs; }
val_t    scc_io_env_at(uint32_t i)   { return i < scc_n_envs ? scc_envs[i] : V_FALSE; }

/* The renamed locals a unit's write added to scc_renamed, so that a unit
 * that is then not written (kept as source instead) takes them out again:
 * the reader requires the indexes in order of first appearance. malloc'd;
 * the symbols are also keys of scc_renamed until they are taken out. */
static CURRY_THREAD_LOCAL val_t   *scc_rlog;   /* gc-ok: malloc'd; each symbol is also a key of scc_renamed while it is here */
static CURRY_THREAD_LOCAL uint32_t scc_rlog_n, scc_rlog_cap;
static CURRY_THREAD_LOCAL bool     scc_rlog_on;

static bool write_const(FILE *f, val_t v) {
    if (scc_depth >= SCC_MAX_DEPTH || c_stack_exhausted()) return false;
    scc_depth++;
    bool ok = write_const_body(f, v);
    scc_depth--;
    return ok;
}
static bool read_const(SccIn *f, val_t *out) {
    if (scc_depth >= SCC_MAX_DEPTH || c_stack_exhausted()) return false;
    scc_depth++;
    bool ok = read_const_body(f, out);
    scc_depth--;
    return ok;
}

/* ── Classify a constant-pool value ────────────────────────────────────── */

static int const_kind(val_t v) {
    if (!vis_ptr(v)) return CTAG_IMM;
    switch (vtype(v)) {
        case T_FLONUM:      return CTAG_FLONUM;
        case T_BIGNUM:      return CTAG_BIGNUM;
        case T_RATIONAL:    return CTAG_RATIONAL;
        case T_COMPLEX:     return CTAG_COMPLEX;
        case T_QUATERNION:  return CTAG_QUAT;
        case T_OCTONION:    return CTAG_OCT;
        case T_STRING:      return CTAG_STRING;
        case T_SYMBOL:
            return (as_sym(v)->hdr.flags & SYM_RENAMED) ? CTAG_RENAMED : CTAG_SYMBOL;
        case T_PAIR:        return CTAG_PAIR;
        case T_VECTOR:      return CTAG_VECTOR;
        case T_BYTEVECTOR:  return CTAG_BYTEVEC;
        case T_RECORD_TYPE: return CTAG_RECORD_TYPE;
        case T_CHUNK:       return CTAG_CHUNK;
        case T_ENV:
            /* one of the file's environments (v21); another is not cached */
            return env_index(v) >= 0 ? CTAG_ENV : -1;
        case T_STX:
        case T_CPTR:
        case T_PRIMITIVE:
            /* What the new expander owns is written before this is asked
             * (expand_persist_owns); any other is not written, and the unit
             * runs from source, as one with an uninterned symbol does. */
            scc_saw_syntax = true;
            return -1;
        default:
            /* Every other heap type (Closure, Primitive, Continuation, ...)
             * has no serializable representation and must never reach here
             * as a bytecode constant — falling through to CTAG_CHUNK (as
             * this used to do, relying on Chunk* being the only "leftover"
             * case) would reinterpret an unrelated struct's bytes as a
             * Chunk and crash or corrupt the .scc file on write (found by
             * testing: define-record-type's compiled RTD constant hit
             * exactly this path before T_RECORD_TYPE got its own case
             * above). Any future compiler.c codegen that embeds a new kind
             * of heap object as a constant needs a matching case here —
             * this default is deliberately a hard stop, not a silent
             * guess. */
            fprintf(stderr,
                "scc: internal error: constant of type %d has no .scc "
                "serialization support (not written)\n", (int)vtype(v));
            return -1;
    }
}

/* ── Write one constant ─────────────────────────────────────────────────── */

static bool write_const_body(FILE *f, val_t v) {
    if (expand_persist_owns(v)) {   /* v22 */
        bool ok = wb(f, CTAG_EXPAND) && expand_persist_write(f, v);
        if (!ok) scc_saw_syntax = true;
        return ok;
    }
    int kind = const_kind(v);
    if (kind < 0) return false;   /* not written: the script runs from source */
    if (!wb(f, (uint8_t)kind)) return false;
    switch (kind) {
    case CTAG_IMM:
        return wu64(f, (uint64_t)v);
    case CTAG_FLONUM: {
        uint64_t bits;
        double d = as_flo(v)->value;
        memcpy(&bits, &d, 8);
        return wu64(f, bits);
    }
    case CTAG_BIGNUM: {
        char *s = mpz_get_str(NULL, 16, as_big(v)->z);
        bool ok = wstr(f, s, (uint32_t)strlen(s));
        free(s);
        return ok;
    }
    case CTAG_RATIONAL: {
        char *s = mpq_get_str(NULL, 16, as_rat(v)->q);
        bool ok = wstr(f, s, (uint32_t)strlen(s));
        free(s);
        return ok;
    }
    case CTAG_COMPLEX: {
        Complex *cx = as_cpx(v);
        return write_const(f, cx->real) && write_const(f, cx->imag);
    }
    case CTAG_QUAT: {
        Quaternion *q = as_quat(v);
        uint64_t bits[4];
        memcpy(&bits[0], &q->a, 8); memcpy(&bits[1], &q->b, 8);
        memcpy(&bits[2], &q->c, 8); memcpy(&bits[3], &q->d, 8);
        return wu64(f, bits[0]) && wu64(f, bits[1])
            && wu64(f, bits[2]) && wu64(f, bits[3]);
    }
    case CTAG_OCT: {
        Octonion *o = as_oct(v);
        for (int i = 0; i < 8; i++) {
            uint64_t bits;
            memcpy(&bits, &o->e[i], 8);
            if (!wu64(f, bits)) return false;
        }
        return true;
    }
    case CTAG_STRING: {
        String *s = as_str(v);
        { uint32_t n; const char *d = str_view(s, &n); return wstr(f, d, n); }
    }
    case CTAG_SYMBOL: {
        Symbol *s = as_sym(v);
        /* An uninterned symbol (gensym, #975) cannot be cached: the loader
         * would have to make a new one, and code that made the symbol when
         * it ran makes another, so the two would no longer be eq?. The file
         * is not written and the script runs from source, as with datum
         * labels. */
        if (!sym_is_interned(v)) { scc_saw_uninterned = true; return false; }
        return wstr(f, s->data, s->len);
    }
    case CTAG_RENAMED: {
        Symbol *s = as_sym(v);
        if (scc_renamed == V_FALSE) { scc_saw_uninterned = true; return false; }
        val_t idx = hash_ref(scc_renamed, v, V_FALSE);
        if (idx == V_FALSE) {
            if (scc_renamed_n >= SCC_MAX_RENAMED) return false;
            if (scc_rlog_on) {
                if (scc_rlog_n == scc_rlog_cap) {
                    uint32_t cap = scc_rlog_cap ? scc_rlog_cap * 2 : 16;
                    val_t *nl = realloc(scc_rlog, cap * sizeof *nl);
                    if (!nl) return false;
                    scc_rlog = nl; scc_rlog_cap = cap;
                }
                scc_rlog[scc_rlog_n++] = v;
            }
            idx = vfix(scc_renamed_n++);
            hash_set(scc_renamed, v, idx);
        }
        return wu32(f, (uint32_t)vunfix(idx)) && wstr(f, s->data, s->len);
    }
    case CTAG_PAIR: {
        Pair *p = as_pair(v);
        return write_const(f, p->car) && write_const(f, p->cdr);
    }
    case CTAG_VECTOR: {
        Vector *vec = as_vec(v);
        if (!wu32(f, vec->len)) return false;
        for (uint32_t i = 0; i < vec->len; i++)
            if (!write_const(f, vec->data[i])) return false;
        return true;
    }
    case CTAG_BYTEVEC: {
        Bytevector *bv = as_bytes(v);
        return wu32(f, bv->len) && wbytes(f, bv->data, bv->len);
    }
    case CTAG_RECORD_TYPE: {
        /* define-record-type embeds its compile-time-built RTD as a
         * quoted constant (see record_type.c/compile_define_record_type);
         * name and field_names are always plain symbols, so this is fully
         * reconstructible on load — see the CTAG_RECORD_TYPE read_const
         * case. */
        RecordType *rtd = vunptr(RecordType, v);
        if (!write_const(f, rtd->name)) return false;
        if (!wu32(f, rtd->nfields)) return false;
        for (uint32_t i = 0; i < rtd->nfields; i++)
            if (!write_const(f, rtd->field_names[i])) return false;
        return true;
    }
    case CTAG_CHUNK:
        return write_chunk(f, vunptr(Chunk, v));
    case CTAG_ENV:
        return wu32(f, (uint32_t)env_index(v));
    }
    return false;
}

/* ── Write a Chunk ──────────────────────────────────────────────────────── */

static bool write_chunk(FILE *f, const Chunk *c) {
    if (c_stack_exhausted()) return false;   /* nested too deep: not cached / not loaded */
    if (!wi32(f, c->arity))       return false;
    if (!wi32(f, c->local_count)) return false;
    if (!wi32(f, c->upval_count)) return false;

    uint32_t nlen = c->name ? (uint32_t)strlen(c->name) : 0;
    if (!wu32(f, nlen)) return false;
    if (nlen && !wbytes(f, c->name, nlen)) return false;

    if (!wi32(f, c->code_len)) return false;
    if (!wbytes(f, c->code, (uint32_t)c->code_len)) return false;

    for (int i = 0; i < c->code_len; i++)
        if (!wi32(f, c->lines[i])) return false;

    if (!wi32(f, c->const_len)) return false;
    for (int i = 0; i < c->const_len; i++)
        if (!write_const(f, c->constants[i])) return false;

    /* Local-variable debug table (v3+): the debugger's slot→name map */
    if (!wi32(f, c->local_debug_len)) return false;
    for (int i = 0; i < c->local_debug_len; i++) {
        const LocalDebugEntry *e = &c->local_debug[i];
        Symbol *s = as_sym(e->name);
        if (!wstr(f, s->data, s->len)) return false;
        if (!wu32(f, e->slot))         return false;
        if (!wi32(f, e->start_pc))     return false;
        if (!wi32(f, e->end_pc))       return false;
    }

    /* Upvalue names (v3+): debugger + JIT metadata; may be absent */
    uint8_t have_upnames = (c->upval_names != NULL);
    if (!wb(f, have_upnames)) return false;
    if (have_upnames) {
        for (int i = 0; i < c->upval_count; i++) {
            Symbol *s = as_sym(c->upval_names[i]);
            if (!wstr(f, s->data, s->len)) return false;
        }
    }

    /* Source lambda form (v6+): tiered-JIT hot-swap + procedure-lambda/
     * procedure-arglist introspection. write_const already handles an
     * arbitrary S-expression (including V_VOID when unavailable), so
     * this is just one more constant, not a new serialization format.
     * Independent security review noted write_const's CTAG_PAIR case
     * recurses non-tail on cdr with no depth limit, and this is the
     * first caller to hand it something that can be an entire lambda
     * BODY (previously only ever short quoted literals from the
     * constant pool) -- a pre-existing exposure in shared code, not new
     * here, but this call makes it reachable more often. Not fixed as
     * part of this change (would mean converting write_const/read_const's
     * whole pair-recursion to iterative, a larger refactor of code this
     * change doesn't otherwise touch); flagged here for whoever picks
     * that up. */
    if (!write_const(f, c->src_lambda)) return false;

    /* uses_local_macro (v8+): see SCC_FMT_VER's comment. */
    if (!wb(f, (uint8_t)c->uses_local_macro)) return false;

    /* target_env (v21): the default, the global environment, or one of the
     * file's environments by index. */
    uint32_t te;
    if (c->target_env == V_VOID) te = SCC_TE_DEFAULT;
    else if (c->target_env == GLOBAL_ENV) te = SCC_TE_GLOBAL;
    else {
        int i = env_index(c->target_env);
        if (i < 0) return false;
        te = (uint32_t)i;
    }
    if (!wu32(f, te)) return false;

    return true;
}

/* ── Read one constant ──────────────────────────────────────────────────── */

static bool read_const_body(SccIn *f, val_t *out) {
    uint8_t kind;
    if (!rb(f, &kind)) return false;

    switch (kind) {
    case CTAG_IMM: {
        uint64_t raw;
        if (!ru64(f, &raw)) return false;
        /* #518: an immediate is a fixnum, a char or one of the sentinels. A
         * raw heap pointer here would be dereferenced as an object. */
        {
            val_t v = (val_t)raw;
            bool ok_imm = (vtag(v) == VTAG_FIX) || (vtag(v) == VTAG_CHR) ||
                          v == V_FALSE || v == V_TRUE || v == V_NIL ||
                          v == V_VOID || v == V_EOF || v == V_UNDEF;
            if (!ok_imm) return false;
        }
        gc_wb_slot(out, (val_t)raw);
        return true;
    }
    case CTAG_FLONUM: {
        uint64_t bits;
        if (!ru64(f, &bits)) return false;
        double d;
        memcpy(&d, &bits, 8);
        gc_wb_slot(out, num_make_float(d));
        return true;
    }
    case CTAG_BIGNUM: {
        uint32_t len;
        char *buf = rstr(f, &len);
        if (!buf) return false;
        gc_wb_slot(out, num_make_bignum_str(buf, 16));
        free(buf);
        return !vis_false(*out);   /* #f: not a number, a corrupt file */
    }
    case CTAG_RATIONAL: {
        /* mpq_get_str writes "num/den" in base 16 */
        uint32_t len;
        char *buf = rstr(f, &len);
        if (!buf) return false;
        /* Split on '/' into numerator and denominator hex strings */
        char *slash = strchr(buf, '/');
        val_t num_v, den_v;
        if (slash) {
            *slash = '\0';
            num_v = num_make_bignum_str(buf,       16);
            den_v = num_make_bignum_str(slash + 1, 16);
        } else {
            /* No '/' means integer-valued rational (denominator 1) */
            num_v = num_make_bignum_str(buf, 16);
            den_v = vfix(1);
        }
        free(buf);
        /* A corrupt file: not numbers, or a zero denominator (SIGFPE in mpq). */
        if (vis_false(num_v) || vis_false(den_v) || (vis_fixnum(den_v) && vunfix(den_v) == 0))
            return false;
        gc_wb_slot(out, num_make_rational(num_v, den_v));
        return true;
    }
    case CTAG_COMPLEX: {
        val_t re, im;
        if (!read_const(f, &re) || !read_const(f, &im)) return false;
        if (!num_is_complex_part(re) || !num_is_complex_part(im)) return false;   /* parts are real (#513) */
        gc_wb_slot(out, num_make_complex(re, im));
        return true;
    }
    case CTAG_QUAT: {
        uint64_t bits[4];
        for (int i = 0; i < 4; i++)
            if (!ru64(f, &bits[i])) return false;
        double a, b, c, d;
        memcpy(&a, &bits[0], 8); memcpy(&b, &bits[1], 8);
        memcpy(&c, &bits[2], 8); memcpy(&d, &bits[3], 8);
        gc_wb_slot(out, num_make_quat(a, b, c, d));
        return true;
    }
    case CTAG_OCT: {
        double e[8];
        for (int i = 0; i < 8; i++) {
            uint64_t bits;
            if (!ru64(f, &bits)) return false;
            memcpy(&e[i], &bits, 8);
        }
        gc_wb_slot(out, num_make_oct(e));
        return true;
    }
    case CTAG_STRING: {
        uint32_t len;
        char *buf = rstr(f, &len);
        if (!buf) return false;
        String *s = (String *)gc_alloc_atomic(sizeof(String) + len + 1);
        s->hdr.type = T_STRING; s->hdr.flags = 0;
        s->ilen = len; s->hash = 0; s->orig_cap = len; s->ext = NULL;
        memcpy(s->data, buf, len + 1);
        free(buf);
        gc_wb_slot(out, vptr(s));
        return true;
    }
    case CTAG_SYMBOL: {
        uint32_t len;
        char *buf = rstr(f, &len);
        if (!buf) return false;
        gc_wb_slot(out, sym_intern(buf, len));
        free(buf);
        return true;
    }
    case CTAG_RENAMED: {
        uint32_t idx, len;
        if (!ru32(f, &idx)) return false;
        char *buf = rstr(f, &len);
        if (!buf) return false;
        val_t sym = V_FALSE;
        if (scc_renamed != V_FALSE) {
            if (idx < scc_renamed_n) sym = hash_ref(scc_renamed, vfix(idx), V_FALSE);
            else if (idx == scc_renamed_n && idx < SCC_MAX_RENAMED) {   /* first use: in order */
                sym = sym_make_uninterned(buf, len);
                __atomic_fetch_or(&as_sym(sym)->hdr.flags, SYM_RENAMED, __ATOMIC_RELAXED);
                hash_set(scc_renamed, vfix(idx), sym);
                scc_renamed_n++;
            }
        }
        free(buf);
        if (sym == V_FALSE) return false;
        gc_wb_slot(out, sym);
        return true;
    }
    case CTAG_ENV: {
        uint32_t idx;
        if (!ru32(f, &idx) || idx >= scc_n_envs) return false;
        gc_wb_slot(out, scc_envs[idx]);
        return true;
    }
    case CTAG_EXPAND:
        return expand_persist_read(f, out);
    case CTAG_PAIR: {
        Pair *p = CURRY_NEW_PAIR();
        p->car = V_NIL; p->cdr = V_NIL;
        gc_wb_slot(out, vptr(p));
        /* Read car and cdr after setting *out so GC can find the pair */
        val_t car, cdr;
        if (!read_const(f, &car) || !read_const(f, &cdr)) return false;
        GC_WB(p, car, car); GC_WB(p, cdr, cdr);
        return true;
    }
    case CTAG_VECTOR: {
        uint32_t len;
        if (!ru32(f, &len)) return false;
        if (!scc_fits(f, len, 1)) return false;   /* #518: each element is at least a tag byte */
        Vector *vec = (Vector *)gc_alloc(sizeof(Vector) + (size_t)len * sizeof(val_t));
        if (!vec) return false;
        vec->hdr.type = T_VECTOR; vec->hdr.flags = 0; vec->len = len;
        gc_wb_slot(out, vptr(vec));
        for (uint32_t i = 0; i < len; i++) {
            val_t elem;
            if (!read_const(f, &elem)) return false;
            gc_wb_slot(&vec->data[i], elem);
        }
        return true;
    }
    case CTAG_BYTEVEC: {
        /* rstr() only writes *len_out on its success path (every other
         * call site checks `if (!buf) return false;` without touching
         * len — this one read len on the failure path too, an
         * uninitialized-variable read (UB), and even in the case where
         * the garbage happened to be 0, `!buf && len > 0` is false, so a
         * genuine decode failure fell through to silently building an
         * empty bytevector instead of reporting the error. */
        uint32_t len;
        char *buf = rstr(f, &len);
        if (!buf) return false;
        Bytevector *bv = (Bytevector *)gc_alloc_atomic(sizeof(Bytevector) + len);
        bv->hdr.type = T_BYTEVECTOR; bv->hdr.flags = 0; bv->len = len;
        if (len) memcpy(bv->data, buf, len);
        if (buf) free(buf);
        gc_wb_slot(out, vptr(bv));
        return true;
    }
    case CTAG_RECORD_TYPE: {
        val_t name;
        if (!read_const(f, &name)) return false;
        uint32_t nfields;
        if (!ru32(f, &nfields)) return false;
        if (!scc_fits(f, nfields, 1)) return false;   /* #518 */
        RecordType *rtd = (RecordType *)gc_alloc(
            sizeof(RecordType) + (size_t)nfields * sizeof(val_t));
        if (!rtd) return false;
        rtd->hdr.type = T_RECORD_TYPE; rtd->hdr.flags = 0;
        rtd->name = name; rtd->nfields = nfields;
        rtd->parent = V_FALSE; rtd->nparent = 0;   /* a quoted type never has a parent (#542) */
        /* #518: set up as record_type.c does, so a forged type has no NULL
         * accessor or mutator table for %rtd-set-accessor! to write through. */
        rtd->constructor = V_FALSE; rtd->predicate = V_FALSE;
        GC_WB_PTR(rtd, accessors, (val_t *)gc_alloc((size_t)nfields * sizeof(val_t) + sizeof(val_t)));
        GC_WB_PTR(rtd, mutators, (val_t *)gc_alloc((size_t)nfields * sizeof(val_t) + sizeof(val_t)));
        if (!rtd->accessors || !rtd->mutators) return false;
        for (uint32_t i = 0; i < nfields; i++) {
            gc_wb_slot(&rtd->accessors[i], V_FALSE); gc_wb_slot(&rtd->mutators[i], V_FALSE);
            gc_wb_slot(&rtd->field_names[i], V_FALSE);
        }
        gc_wb_slot(out, vptr(rtd));   /* published before the reads below, so the GC sees it */
        if (!vis_symbol(name)) return false;
        for (uint32_t i = 0; i < nfields; i++) {
            if (!read_const(f, &rtd->field_names[i])) return false;
            if (!vis_symbol(rtd->field_names[i])) return false;
        }
        return true;
    }
    case CTAG_CHUNK: {
        Chunk *sub = chunk_new();
        if (!read_chunk(f, sub)) return false;
        gc_wb_slot(out, vptr(sub));
        return true;
    }
    default:
        return false;
    }
}

/* Duplicated from compiler_internal.h's MAX_UPVALS rather than including
 * that header here: it's explicitly documented as private to the five
 * compiler.c-split files (compiler.c/compiler_classic.c/ir_lower.c/
 * ir_emit.c/compiler_ir_checks.c), not to be included elsewhere. Keep
 * this in sync if that value ever changes. */
#define SCC_MAX_UPVALS 256

/* ── Read a Chunk ───────────────────────────────────────────────────────── */

static bool read_chunk(SccIn *f, Chunk *c) {
    if (c_stack_exhausted()) return false;   /* nested too deep: not cached / not loaded */
    if (!ri32(f, &c->arity))       return false;
    if (!ri32(f, &c->local_count)) return false;
    if (!ri32(f, &c->upval_count)) return false;
    /* Unlike code_len/const_len/local_debug_len just below, this field had
     * NO validation at all before this check -- neither a negative-value
     * rejection nor an upper bound -- despite two real consumers trusting
     * it unconditionally: vm.c's OP_CLOSURE handler loops upval_count
     * times doing unchecked byte reads, and chunk.c's disassembler (fixed
     * separately for its own read to bound-check and abort cleanly) reads
     * the same untrusted field. A corrupted or hand-crafted .scc could
     * previously drive an allocation request that silently wraps via
     * (size_t)(-1) * sizeof(...) below (confirmed: produced an "18
     * exabyte" GC warning rather than a clean error). Bounding it against
     * the same cap the compiler itself enforces when constructing a chunk
     * (MAX_UPVALS) makes a corrupt/incompatible .scc fail cleanly here
     * instead. */
    if (c->upval_count < 0 || c->upval_count > SCC_MAX_UPVALS) return false;

    /* Name */
    uint32_t nlen;
    if (!ru32(f, &nlen)) return false;
    if (nlen) {
        if (nlen == UINT32_MAX) return false;
        if (!scc_fits(f, nlen, 1)) return false;   /* #518 */
        char *nbuf = malloc(nlen + 1);
        if (!nbuf) return false;
        if (!rbytes(f, nbuf, nlen)) { free(nbuf); return false; }
        nbuf[nlen] = '\0';
        /* Store in GC-managed memory so the pointer stays valid. */
        char *gc_name = (char *)gc_alloc_atomic(nlen + 1);
        memcpy(gc_name, nbuf, nlen + 1);
        free(nbuf);
        GC_WB_PTR(c, name, gc_name);
    }

    /* Code */
    if (!ri32(f, &c->code_len)) return false;
    if (c->code_len < 0) return false;
    /* #518: the code bytes and a 4-byte line number for each follow. */
    if (!scc_fits(f, (uint64_t)c->code_len, 5)) return false;
    c->code_cap = c->code_len;
    /* Pointer-free GC memory, like the compiler's own GC_REALLOC'd code
     * buffers (chunk.c's chunk_reserve). */
    GC_WB_PTR(c, code, (uint8_t *)gc_alloc_atomic((size_t)c->code_len + 1));
    if (!c->code) return false;
    if (!rbytes(f, c->code, (size_t)c->code_len))
        return false;

    /* Lines */
    c->line_cap = c->code_len;
    GC_WB_PTR(c, lines, (int *)gc_alloc((size_t)c->code_len * sizeof(int)));
    if (c->code_len && !c->lines) return false;
    for (int i = 0; i < c->code_len; i++)
        if (!ri32(f, &c->lines[i])) return false;

    /* Constants */
    if (!ri32(f, &c->const_len)) return false;
    if (c->const_len < 0) return false;
    if (!scc_fits(f, (uint64_t)c->const_len, 1)) return false;   /* #518 */
    c->const_cap = c->const_len;
    GC_WB_PTR(c, constants, (val_t *)gc_alloc((size_t)c->const_len * sizeof(val_t)));
    if (c->const_len && !c->constants) return false;
    for (int i = 0; i < c->const_len; i++)
        if (!read_const(f, &c->constants[i])) return false;
    /* The caches that chunk_add_const grows alongside constants[]: a chunk read
     * from the cache had none, so every global load, global call and open-coded
     * primitive did a full environment lookup, every time. Zeroed: filled lazily. */
    if (c->const_len) {
        GC_WB_PTR(c, glob_cache, (GlobCacheEntry *)gc_alloc((size_t)c->const_len * sizeof(GlobCacheEntry)));
        GC_WB_PTR(c, module_form_cache, (val_t *)gc_alloc((size_t)c->const_len * sizeof(val_t)));
        if (!c->glob_cache || !c->module_form_cache) return false;
        /* No memset: gc_alloc returns zeroed memory (gc.h). */
    }

    /* Local-variable debug table (v3+) */
    if (!ri32(f, &c->local_debug_len)) return false;
    if (c->local_debug_len < 0) return false;
    if (!scc_fits(f, (uint64_t)c->local_debug_len, 16)) return false;   /* #518: name length, slot, two pcs */
    c->local_debug_cap = c->local_debug_len;
    if (c->local_debug_len) {
        GC_WB_PTR(c, local_debug, (LocalDebugEntry *)
            gc_alloc((size_t)c->local_debug_len * sizeof(LocalDebugEntry)));
        if (!c->local_debug) return false;
        for (int i = 0; i < c->local_debug_len; i++) {
            LocalDebugEntry *e = &c->local_debug[i];
            uint32_t len;
            char *buf = rstr(f, &len);
            if (!buf) return false;
            GC_WB(e, name, sym_intern(buf, len));
            free(buf);
            uint32_t slot;
            if (!ru32(f, &slot)) return false;
            e->slot = (uint16_t)slot;
            if (!ri32(f, &e->start_pc)) return false;
            if (!ri32(f, &e->end_pc))   return false;
        }
    }

    /* Upvalue names (v3+) */
    uint8_t have_upnames;
    if (!rb(f, &have_upnames)) return false;
    if (have_upnames) {
        GC_WB_PTR(c, upval_names, (val_t *)
            gc_alloc((size_t)c->upval_count * sizeof(val_t)));
        if (c->upval_count && !c->upval_names) return false;
        for (int i = 0; i < c->upval_count; i++) {
            uint32_t len;
            char *buf = rstr(f, &len);
            if (!buf) return false;
            gc_wb_slot(&c->upval_names[i], sym_intern(buf, len));
            free(buf);
        }
    }

    /* Source lambda form (v6+) */
    if (!read_const(f, &c->src_lambda)) return false;

    /* uses_local_macro (v8+): see SCC_FMT_VER's comment. */
    uint8_t local_macro;
    if (!rb(f, &local_macro)) return false;
    c->uses_local_macro = (bool)local_macro;

    /* target_env (v21) */
    uint32_t te;
    if (!ru32(f, &te)) return false;
    if (te == SCC_TE_DEFAULT) GC_WB(c, target_env, V_VOID);
    else if (te == SCC_TE_GLOBAL) GC_WB(c, target_env, GLOBAL_ENV);
    else if (te < scc_n_envs) GC_WB(c, target_env, scc_envs[te]);
    else return false;

    return verify_chunk(c);   /* #518 */
}

/* ── Validate a loaded Chunk (#518) ─────────────────────────────────────── */

/* The VM trusts a chunk's bytecode: it reads constants[A] without a bounds
 * check, jumps to any offset, and reads operands past the end of the code.
 * A .scc file is not trusted, so after a chunk is read, walk its code once.
 * Every instruction must be a known opcode with all its operand bytes
 * inside the code; constant indexes must be in range and name the kind of
 * constant the instruction uses (a symbol for a global, a chunk for
 * OP_CLOSURE); upvalue indexes must be in range; jump targets must be the
 * start of an instruction; and the code must end in an instruction that
 * does not fall off the end. The operand layouts below are the ones
 * chunk.c's disasm_one decodes: keep the two in step.
 *
 * Local slots, stack depth and the pairing of OP_PUSH_HANDLER with
 * OP_POP_HANDLER are checked by verify_stack below. */

/* A local is a stack position counted from the frame base, and the VM never
 * compares a slot index or a pop with the stack pointer. Find the lowest
 * stack height (above the frame base) at which each reachable instruction
 * can start: no instruction may pop more than that, or name a slot at or
 * above it. The lowest height rather than one exact height, so that paths
 * which meet at different heights are still accepted. Heights only go down,
 * so the loop ends. next[pc] is the offset of the following instruction.
 * bcjit.cpp's analyse() does the same for the JIT: keep the effects in step.
 *
 * The number of handlers pushed must be the same on every path to an
 * instruction, and zero where the frame is left: a handler that outlives its
 * frame makes a later raise longjmp into a returned C function.
 *
 * Popping below a live handler's saved stack pointer is not refused here:
 * the VM makes the slots a catch exposes void instead (OP_PUSH_HANDLER).
 *
 * A closure copies what it captures (flat closures), so popping a captured
 * slot leaves nothing pointing at it; until v18 the open upvalues were
 * followed here too. */
static bool verify_stack(const Chunk *c, const int *next) {
    /* The compiler allows 256 locals, parameters included. */
    if (c->arity > 256 || c->arity < -257) return false;
    int entry = c->arity >= 0 ? c->arity : -c->arity;
    const uint8_t *code = c->code;
    int len = c->code_len;
    int *height = (int *)malloc((size_t)len * sizeof(int));
    int *work   = (int *)malloc((size_t)len * sizeof(int));
    uint8_t *queued = (uint8_t *)calloc((size_t)len, 1);
    int *handlers = (int *)malloc((size_t)len * sizeof(int));
    bool ok = false;
    int n_work = 0;
    if (!height || !work || !queued || !handlers) goto done;
    for (int i = 0; i < len; i++) height[i] = INT_MAX;

    /* The target is queued again when its height goes down. */
#define REACH(target, h_, n_) do {                                  \
        int t_ = (target), v_ = (h_), d_ = (n_);                    \
        if (t_ >= len) goto done;                                   \
        if (height[t_] == INT_MAX) handlers[t_] = d_;               \
        else if (handlers[t_] != d_) goto done;                     \
        if (v_ < height[t_]) {                                      \
            height[t_] = v_;                                        \
            if (!queued[t_]) { queued[t_] = 1; work[n_work++] = t_; } \
        }                                                           \
    } while (0)

    REACH(0, entry, 0);
    while (n_work > 0) {
        int pc = work[--n_work];
        queued[pc] = 0;
        int h = height[pc];
        const int opn = opcode_narrow(code[pc]), wide = opn != code[pc];
        int a = next[pc] > pc + 1 ? code[pc + 1] : 0;
        if (wide) a |= code[pc + 2] << 8;
        int pops = 0, pushes = 0;
        bool falls = true;
        switch ((OpCode)opn) {
        case OP_CONST: case OP_CONST_W: case OP_TRUE: case OP_FALSE:
        case OP_NIL: case OP_VOID: case OP_LOAD_GLOBAL: case OP_DEFINED_GLOBAL:
        case OP_LOAD_UP: case OP_MODULE_FORM: case OP_NEWLINE:
            pushes = 1; break;
        case OP_LOAD_LOCAL:
            if (a >= h) goto done;
            pushes = 1; break;
        case OP_STORE_LOCAL:
            if (a >= h) goto done;
            pops = 1; break;
        case OP_BOX_LOCAL:
            if (a >= h) goto done;
            break;
        case OP_FIX_FREE:
            if (a >= h || code[pc + 3] >= h) goto done;
            break;
        case OP_CLOSURE: {
            int n = vunptr(Chunk, c->constants[a])->upval_count;
            const uint8_t *caps = code + pc + 2 + wide;
            for (int i = 0; i < n; i++)
                if (caps[2 * i] && caps[2 * i + 1] >= h) goto done;
            pushes = 1; break;
        }
        case OP_STORE_GLOBAL: case OP_DEF_GLOBAL: case OP_POP:
            pops = 1; break;
        case OP_DUP:      pops = 1; pushes = 2; break;
        case OP_SWAP:     pops = 2; pushes = 2; break;
        case OP_BOX_SET:  pops = 2; break;
        case OP_SLIDE:    pops = a + 1; pushes = 1; break;
        case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV: case OP_EXPT:
        case OP_EQ: case OP_LT: case OP_LE: case OP_GT: case OP_GE:
        case OP_NUMEQ: case OP_EQV: case OP_EQUAL: case OP_CONS:
        case OP_STRINGREF: case OP_CALL_WITH_VALUES: case OP_RAISE:
            pops = 2; pushes = 1; break;
        case OP_NEG: case OP_ABS: case OP_NOT: case OP_CAR: case OP_CDR:
        case OP_NULLP: case OP_PAIRP: case OP_STRINGLEN: case OP_CHARTOFIX:
        case OP_FIXTOCHAR: case OP_NUMBERP: case OP_STRINGP: case OP_SYMBOLP:
        case OP_CHARP: case OP_BOOLP: case OP_PROCP: case OP_VECTORP:
        case OP_UNBOX: case OP_VALUES_REF: case OP_CALL_CC: case OP_VALUES_TO_LIST:
        case OP_DISPLAY: case OP_WRITE:
            pops = 1; pushes = 1; break;
        case OP_MAKEVEC: case OP_APPLY:
            pops = a; pushes = 1; break;
        case OP_VALUES:
            pops = a; pushes = 1; break;
        case OP_CALL:             pops = a + 1; pushes = 1; break;
        case OP_CALL_GLOBAL:      pops = code[pc + 2 + wide]; pushes = 1; break;
        case OP_TAIL_CALL:        pops = a + 1; falls = false; break;
        case OP_TAIL_CALL_GLOBAL: pops = code[pc + 2 + wide]; falls = false; break;
        case OP_SELF_TAIL_CALL: case OP_TAIL_APPLY:
            pops = a; falls = false; break;
        case OP_TAIL_CALL_WITH_VALUES: pops = 2; falls = false; break;
        case OP_RETURN: case OP_HANDLER_RETURNED: pops = 1; falls = false; break;
        case OP_JUMP:       falls = false; break;
        case OP_JUMP_FALSE: case OP_JUMP_TRUE: pops = 1; break;
        case OP_PUSH_HANDLER:
            if (h < 1) goto done;   /* the VM reads the handler at sp[-1] */
            break;
        case OP_POP_HANDLER: case OP_NOP: break;
        /* refused by verify_chunk */
        case OP_SETCAR: case OP_SETCDR: case OP_VECREF: case OP_VECSET:
        case OP_VECLEN: case OP_COUNT:
        /* opn is never a wide form */
        case OP_LOAD_GLOBAL_W: case OP_STORE_GLOBAL_W: case OP_DEF_GLOBAL_W:
        case OP_DEFINED_GLOBAL_W: case OP_MODULE_FORM_W: case OP_CLOSURE_W:
        case OP_CALL_GLOBAL_W: case OP_TAIL_CALL_GLOBAL_W:
            goto done;
        }
        if (h < pops) goto done;
        int after = h - pops + pushes;
        int depth = handlers[pc], depth_after = depth;
        switch ((OpCode)opn) {
        case OP_PUSH_HANDLER: depth_after++; break;
        case OP_POP_HANDLER:
            if (depth == 0) goto done;
            depth_after--;
            break;
        case OP_RETURN: case OP_TAIL_CALL: case OP_TAIL_CALL_GLOBAL:
        case OP_SELF_TAIL_CALL: case OP_TAIL_APPLY: case OP_TAIL_CALL_WITH_VALUES:
            if (depth != 0) goto done;
            break;
        default: break;
        }
        if (falls) REACH(next[pc], after, depth_after);
        switch ((OpCode)opn) {
        case OP_JUMP: case OP_JUMP_FALSE: case OP_JUMP_TRUE:
            REACH(code[pc + 1] | (code[pc + 2] << 8), after, depth_after);
            break;
        case OP_PUSH_HANDLER:   /* entered with the saved stack plus the exception */
            REACH(code[pc + 1] | (code[pc + 2] << 8), h + 1, depth);
            break;
        default: break;
        }
    }
#undef REACH
    ok = true;
done:
    free(height);
    free(work);
    free(queued);
    free(handlers);
    return ok;
}

static bool verify_chunk(const Chunk *c) {
    if (c->code_len <= 0 || c->const_len < 0) return false;
    const uint8_t *code = c->code;
    int len = c->code_len;
    uint8_t *starts = (uint8_t *)calloc((size_t)len + 1, 1);
    int *next = (int *)malloc((size_t)len * sizeof(int));
    bool ok = false;
    if (!starts || !next) goto out;
    int pc = 0, last_op = -1;

    while (pc < len) {
        uint8_t op = code[pc];
        if (op >= OP_COUNT) goto out;
        starts[pc] = 1;
        int operands = 0;
        /* a wide form is checked as its narrow opcode, with a 2-byte index (#747) */
        const int opn = opcode_narrow(op), wide = opn != op, iw = wide ? 2 : 1;
        last_op = opn;
        int ci = 0;
        if (pc + iw < len) ci = code[pc + 1] | (wide ? code[pc + 2] << 8 : 0);
        switch ((OpCode)opn) {
        case OP_CONST:
            operands = 1;
            if (pc + 1 >= len) goto out;
            if (code[pc + 1] >= c->const_len) goto out;
            break;
        case OP_MODULE_FORM:   /* the constant is a form: the VM takes its car and cdr */
            operands = iw;
            if (pc + iw >= len) goto out;
            if (ci >= c->const_len || !vis_pair(c->constants[ci])) goto out;
            break;
        case OP_APPLY: case OP_TAIL_APPLY:
            operands = 1;
            if (pc + 1 >= len) goto out;
            break;   /* the VM refuses an operand below 2 (the compiler emits 1 for (apply f)) */
        case OP_VECREF: case OP_VECSET: case OP_VECLEN: case OP_SETCAR: case OP_SETCDR:
            /* The VM runs these without type or bounds checks and the compiler
             * never emits them, so a file that has one is not ours. */
            goto out;
        case OP_CONST_W:
            operands = 2;
            if (pc + 2 >= len) goto out;
            if ((code[pc + 1] | (code[pc + 2] << 8)) >= c->const_len) goto out;
            break;
        case OP_LOAD_GLOBAL: case OP_STORE_GLOBAL: case OP_DEF_GLOBAL:
        case OP_DEFINED_GLOBAL:
        case OP_ADD: case OP_SUB: case OP_MUL: case OP_NUMEQ:
        case OP_LT: case OP_LE: case OP_GT: case OP_GE:
        case OP_CONS: case OP_CAR: case OP_CDR: case OP_NULLP: case OP_PAIRP:
            operands = iw;
            if (pc + iw >= len) goto out;
            if (ci >= c->const_len || !vis_symbol(c->constants[ci])) goto out;
            break;
        case OP_CALL_GLOBAL: case OP_TAIL_CALL_GLOBAL:
            operands = iw + 1;
            if (pc + iw + 1 >= len) goto out;
            if (ci >= c->const_len || !vis_symbol(c->constants[ci])) goto out;
            break;
        case OP_LOAD_UP:
            operands = 1;
            if (pc + 1 >= len) goto out;
            if (code[pc + 1] >= c->upval_count) goto out;
            break;
        case OP_LOAD_LOCAL: case OP_STORE_LOCAL: case OP_SLIDE:
        case OP_CALL: case OP_TAIL_CALL: case OP_SELF_TAIL_CALL:
        case OP_VALUES: case OP_VALUES_REF: case OP_MAKEVEC:
        case OP_BOX_LOCAL:
            operands = 1;
            if (pc + 1 >= len) goto out;
            break;
        case OP_JUMP: case OP_JUMP_FALSE: case OP_JUMP_TRUE: case OP_PUSH_HANDLER:
            operands = 2;
            if (pc + 2 >= len) goto out;
            break;   /* targets are checked once every instruction start is known */
        case OP_FIX_FREE:   /* the captured-value index is checked when it runs */
            operands = 3;
            if (pc + 3 >= len) goto out;
            break;
        case OP_CLOSURE: {
            if (pc + iw >= len) goto out;
            if (ci >= c->const_len || !vis_type(c->constants[ci], T_CHUNK)) goto out;
            int n = vunptr(Chunk, c->constants[ci])->upval_count;
            if (n < 0 || n > SCC_MAX_UPVALS) goto out;
            operands = iw + 2 * n;
            if (pc + operands >= len) goto out;
            /* each capture is (is_local, index); a non-local index names one
             * of this chunk's own upvalues */
            for (int i = 0; i < n; i++) {
                uint8_t is_local = code[pc + 1 + iw + 2 * i];
                uint8_t idx      = code[pc + 2 + iw + 2 * i];
                if (!is_local && idx >= c->upval_count) goto out;
            }
            break;
        }
        default:
            break;   /* no operands */
        }
        next[pc] = pc + 1 + operands;
        pc += 1 + operands;
    }
    if (pc != len) goto out;
    switch ((OpCode)last_op) {
    case OP_RETURN: case OP_JUMP: case OP_TAIL_CALL: case OP_TAIL_CALL_GLOBAL:
    case OP_SELF_TAIL_CALL: case OP_TAIL_APPLY: case OP_TAIL_CALL_WITH_VALUES:
    case OP_RAISE: case OP_HANDLER_RETURNED:
        break;
    default:
        goto out;
    }
    /* second pass: jump targets */
    for (pc = 0; pc < len; pc = next[pc]) {
        uint8_t op = code[pc];
        if (op == OP_JUMP || op == OP_JUMP_FALSE || op == OP_JUMP_TRUE || op == OP_PUSH_HANDLER) {
            int t = code[pc + 1] | (code[pc + 2] << 8);
            if (t >= len || !starts[t]) goto out;
        }
    }
    ok = verify_stack(c, next);
out:
    free(next);
    free(starts);
    return ok;
}

/* ── Source file content hash (cache key) ────────────────────────────────── */

/* FNV-1a 64-bit hash of the source file's full contents — keys .scc cache
 * validity. Content-hash keyed rather than mtime/size (the pre-v4 scheme):
 * mtime survives things that don't change content but do touch the
 * filesystem timestamp (git checkout, cp -p, some editors' save-in-place),
 * which either falsely invalidates a still-good cache or, worse, can look
 * "unchanged" after a real edit if a tool preserves the old mtime — a
 * content hash can't be fooled either way. Not a cryptographic hash: this
 * only needs to detect accidental changes to a build cache key, not resist
 * a deliberate collision attack.
 *
 * Refuses non-regular files (stat()'d up front, before any read — a stat
 * doesn't consume pipe data) rather than hashing them: a process
 * substitution or named-pipe "source path" (e.g. bash's `curry <(...)`,
 * used by tests/test_mcp.sh) is a one-shot, non-seekable stream — reading
 * it here to compute a hash would drain it, leaving nothing for the real
 * read-and-compile pass that follows a cache-miss verdict. mtime/size
 * (the pre-v4 scheme) didn't have this failure mode: stat() alone never
 * touches file content. Both write_scc and load_chunks_from_file already
 * treat a false return here as "cache unusable" (write fails harmlessly;
 * load falls through to a normal miss), so refusing up front is exactly
 * the right degradation — these inputs simply never get cached, matching
 * what already happened in practice (an ephemeral pipe's content differs
 * across invocations, so a stat-based cache never usefully hit on one
 * anyway; the difference is doing so no longer has a content side effect). */
/* The hashes this process has taken, by file: a library's cache, the caches
 * of the libraries it imports and the program's cache list many of the same
 * files, and each was hashed in full at each check. A file is known by its
 * device, inode, size, and modification and change times; one written since
 * changes the change time at least, and is hashed again. */
#ifdef __APPLE__
#define ST_MTIME_NS(st) ((int64_t)(st)->st_mtimespec.tv_sec * 1000000000 + (st)->st_mtimespec.tv_nsec)
#define ST_CTIME_NS(st) ((int64_t)(st)->st_ctimespec.tv_sec * 1000000000 + (st)->st_ctimespec.tv_nsec)
#else
#define ST_MTIME_NS(st) ((int64_t)(st)->st_mtim.tv_sec * 1000000000 + (st)->st_mtim.tv_nsec)
#define ST_CTIME_NS(st) ((int64_t)(st)->st_ctim.tv_sec * 1000000000 + (st)->st_ctim.tv_nsec)
#endif
typedef struct { dev_t dev; ino_t ino; off_t size; int64_t mtime, ctime; uint64_t hash; bool used; } HashMemo;
#define HASH_MEMO_N 512   /* a power of two; when full, an entry is replaced */
static HashMemo hash_memo[HASH_MEMO_N];
static pthread_mutex_t hash_memo_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t hash_memo_slot(const struct stat *st) {
    uint64_t k = (uint64_t)st->st_ino * 0x9e3779b97f4a7c15ull ^ (uint64_t)st->st_dev;
    return (uint32_t)(k >> 32) & (HASH_MEMO_N - 1);
}

static bool hash_memo_same(const HashMemo *m, const struct stat *st) {
    return m->used && m->dev == st->st_dev && m->ino == st->st_ino && m->size == st->st_size
        && m->mtime == ST_MTIME_NS(st) && m->ctime == ST_CTIME_NS(st);
}

static bool hash_memo_get(const struct stat *st, uint64_t *h) {
    bool hit = false;
    pthread_mutex_lock(&hash_memo_lock);
    uint32_t i = hash_memo_slot(st);
    for (int k = 0; k < 8; k++) {
        const HashMemo *m = &hash_memo[(i + k) & (HASH_MEMO_N - 1)];
        if (hash_memo_same(m, st)) { *h = m->hash; hit = true; break; }
    }
    pthread_mutex_unlock(&hash_memo_lock);
    return hit;
}

static void hash_memo_put(const struct stat *st, uint64_t h) {
    /* Not a file changed in the last two seconds: where the times are kept
     * to the second, a rewrite of the same size in the same second would
     * look the same. One changed later than that has a later change time. */
    struct timespec now;
    if (clock_gettime(CLOCK_REALTIME, &now) != 0) return;
    if ((int64_t)now.tv_sec * 1000000000 - ST_CTIME_NS(st) < 2000000000LL) return;
    pthread_mutex_lock(&hash_memo_lock);
    uint32_t i = hash_memo_slot(st), at = i;
    for (int k = 0; k < 8; k++) {
        HashMemo *m = &hash_memo[(i + k) & (HASH_MEMO_N - 1)];
        if (!m->used || (m->dev == st->st_dev && m->ino == st->st_ino)) { at = (i + k) & (HASH_MEMO_N - 1); break; }
    }
    hash_memo[at] = (HashMemo){ st->st_dev, st->st_ino, st->st_size,
                                ST_MTIME_NS(st), ST_CTIME_NS(st), h, true };
    pthread_mutex_unlock(&hash_memo_lock);
}

static bool src_hash(const char *src_path, uint64_t *hash_out) {
    /* Open first, then fstat() the resulting descriptor rather than
     * stat()-then-fopen() on the path: the latter has a TOCTOU window in
     * which src_path could be replaced (e.g. a symlink swap) between the
     * check and the open, so the fread loop below could end up hashing a
     * different file than the one just verified regular. O_NONBLOCK keeps
     * the open from blocking if src_path names a FIFO with no writer yet
     * (POSIX says O_NONBLOCK has no effect on a regular file's own I/O, so
     * it's dropped again below once S_ISREG is confirmed, purely so a
     * blocking fread loop behaves exactly as it did before this fix). */
    int fd = open(src_path, O_RDONLY | O_NONBLOCK);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) { close(fd); return false; }
    if (hash_memo_get(&st, hash_out)) { close(fd); return true; }
    int flags = fcntl(fd, F_GETFL);
    if (flags >= 0) fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);

    FILE *f = fdopen(fd, "rb");
    if (!f) { close(fd); return false; }
    uint64_t h = 14695981039346656037ULL; /* FNV-1a 64 offset basis */
    unsigned char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) {
        for (size_t i = 0; i < n; i++) {
            h ^= buf[i];
            h *= 1099511628211ULL; /* FNV-1a 64 prime */
        }
    }
    bool ok = !ferror(f);
    /* the file as it was hashed: one written meanwhile is not remembered */
    struct stat after;
    bool same = ok && fstat(fileno(f), &after) == 0
                && after.st_size == st.st_size && ST_MTIME_NS(&after) == ST_MTIME_NS(&st)
                && ST_CTIME_NS(&after) == ST_CTIME_NS(&st);
    fclose(f);
    if (ok) *hash_out = h;
    if (same) hash_memo_put(&st, h);
    return ok;
}

/* ── Files the compiled code depends on (#859) ──────────────────────────── */

/* Every Scheme library file and every file that load read in this process,
 * and every library name that was looked for and not found, recorded by
 * scc_note_dep and scc_note_absent. Any thread may load a library, hence the
 * lock. The strings are malloc'd and live as long as the process.
 *
 *   lib     the library's path name ("mylib/m"), or NULL for a loaded file
 *   opened  for a loaded file, the path it was opened by, made absolute but
 *           not resolved: a symbolic link on it may later point elsewhere
 *   path    the file's real path; NULL for a library that was not found
 */
typedef struct { char *lib; char *opened; char *path; uint64_t hash; } SccDep;

#define SCC_MAX_DEPS     4096   /* more than this: the script is not cached */
#define SCC_MAX_DEP_STR  4096   /* longest name or path a reader accepts */

/* A list of dependencies. broken: a file that could not be recorded, or
 * that changed between two reads: the code compiled with this list cannot be
 * checked, so it is not written to the automatic cache. */
typedef struct { SccDep *d; uint32_t n, cap; bool broken; } DepList;

/* The process's list, for a program's cache. Any thread may load a library,
 * hence the lock. */
static pthread_mutex_t dep_lock = PTHREAD_MUTEX_INITIALIZER;
static DepList g_deps;

/* v21: the lists of the library compiles in progress on this thread,
 * innermost first (scc_deps_push). A dependency is noted in each, and in the
 * process's list: a library compiled inside another one's compile (an
 * import) is a dependency of both, since the outer code holds the inner
 * library's macros expanded. Only this thread's: a library another thread
 * loads meanwhile is not. */
struct SccDepFrame { DepList l; struct SccDepFrame *outer; };
static CURRY_THREAD_LOCAL SccDepFrame *dep_frames;

static bool src_hash(const char *src_path, uint64_t *hash_out);

static bool same_str(const char *a, const char *b) {
    return a == b || (a && b && strcmp(a, b) == 0);
}

static bool fits_dep_str(const char *s) {
    return !s || strlen(s) <= SCC_MAX_DEP_STR;
}

/* FNV-1a 64 of an open regular file, read with pread from offset 0, so the
 * file position (and a FILE* opened on fd that has read nothing yet) is left
 * as it was. */
static bool fd_hash(int fd, uint64_t *hash_out) {
    struct stat st;
    bool known = fstat(fd, &st) == 0 && S_ISREG(st.st_mode);
    if (known && hash_memo_get(&st, hash_out)) return true;
    uint64_t h = 14695981039346656037ULL;
    unsigned char buf[8192];
    off_t off = 0;
    for (;;) {
        ssize_t n = pread(fd, buf, sizeof buf, off);
        if (n < 0 && errno == EINTR) continue;   /* the collector's signals */
        if (n < 0) return false;
        if (n == 0) break;
        for (ssize_t i = 0; i < n; i++) { h ^= buf[i]; h *= 1099511628211ULL; }
        off += n;
    }
    *hash_out = h;
    struct stat after;   /* the file as it was hashed (see src_hash) */
    if (known && fstat(fd, &after) == 0 && after.st_size == st.st_size
        && ST_MTIME_NS(&after) == ST_MTIME_NS(&st) && ST_CTIME_NS(&after) == ST_CTIME_NS(&st))
        hash_memo_put(&st, h);
    return true;
}

/* Append an entry to L, with copies of the strings.  For the process's list,
 * called with dep_lock. */
static void dep_add(DepList *L, const char *lib, const char *opened,
                    const char *path, uint64_t h) {
    for (uint32_t i = 0; i < L->n; i++) {
        SccDep *d = &L->d[i];
        if (path && d->path && strcmp(d->path, path) == 0 && d->hash != h) {
            L->broken = true;     /* changed between two reads */
            return;
        }
        if (same_str(d->lib, lib) && same_str(d->opened, opened)
            && same_str(d->path, path) && d->hash == h)
            return;               /* already recorded */
    }
    if (L->n >= SCC_MAX_DEPS) { L->broken = true; return; }
    if (L->n == L->cap) {
        uint32_t cap = L->cap ? L->cap * 2 : 16;
        SccDep *nd = realloc(L->d, cap * sizeof *nd);
        if (!nd) { L->broken = true; return; }
        L->d = nd; L->cap = cap;
    }
    char *l = lib ? strdup(lib) : NULL;
    char *o = opened ? strdup(opened) : NULL;
    char *p = path ? strdup(path) : NULL;
    if ((lib && !l) || (opened && !o) || (path && !p)) {
        free(l); free(o); free(p);
        L->broken = true;
        return;
    }
    L->d[L->n++] = (SccDep){ l, o, p, h };
}

static void dep_list_free(DepList *L) {
    for (uint32_t i = 0; i < L->n; i++) {
        free(L->d[i].lib); free(L->d[i].opened); free(L->d[i].path);
    }
    free(L->d);
    *L = (DepList){ NULL, 0, 0, false };
}

/* Note a dependency, or with ok false one that could not be recorded, in the
 * process's list and in each of this thread's compile lists. */
static void dep_note_all(bool ok, const char *lib, const char *opened,
                         const char *path, uint64_t h) {
    pthread_mutex_lock(&dep_lock);
    if (ok) dep_add(&g_deps, lib, opened, path, h);
    else g_deps.broken = true;
    pthread_mutex_unlock(&dep_lock);
    for (SccDepFrame *fr = dep_frames; fr; fr = fr->outer) {
        if (ok) dep_add(&fr->l, lib, opened, path, h);
        else fr->l.broken = true;
    }
}

struct SccDepSet { DepList l; };

static SccDepSet *dep_set_copy(const DepList *L) {
    if (L->broken) return NULL;
    SccDepSet *set = calloc(1, sizeof *set);
    if (!set) return NULL;
    for (uint32_t i = 0; i < L->n; i++)
        dep_add(&set->l, L->d[i].lib, L->d[i].opened, L->d[i].path, L->d[i].hash);
    if (set->l.broken) { dep_list_free(&set->l); free(set); return NULL; }
    return set;
}

SccDepSet *scc_deps_snapshot(SccDepFrame *fr) { return fr ? dep_set_copy(&fr->l) : NULL; }

void scc_deps_renote(const SccDepSet *set) {
    for (SccDepFrame *fr = dep_frames; fr; fr = fr->outer)
        for (uint32_t i = 0; i < set->l.n; i++) {
            const SccDep *d = &set->l.d[i];
            dep_add(&fr->l, d->lib, d->opened, d->path, d->hash);
        }
}

bool scc_deps_active(void) { return dep_frames != NULL; }

bool scc_deps_each_lib(const SccDepSet *set,
                       bool (*fn)(const char *lib, const char *path, void *ud), void *ud) {
    if (!set) return true;
    for (uint32_t i = 0; i < set->l.n; i++)
        if (set->l.d[i].lib && !fn(set->l.d[i].lib, set->l.d[i].path, ud)) return false;
    return true;
}

void scc_deps_free(SccDepSet *set) {
    if (!set) return;
    dep_list_free(&set->l);
    free(set);
}

void scc_deps_break(void) {
    for (SccDepFrame *fr = dep_frames; fr; fr = fr->outer) fr->l.broken = true;
}

SccDepFrame *scc_deps_push(void) {
    SccDepFrame *fr = calloc(1, sizeof *fr);
    if (!fr) return NULL;
    fr->outer = dep_frames;
    dep_frames = fr;
    return fr;
}

void scc_deps_pop(SccDepFrame *fr) {
    if (!fr) return;
    /* the innermost, or else (a raise past an inner one) every one above it */
    while (dep_frames && dep_frames != fr) {
        SccDepFrame *in = dep_frames;
        dep_frames = in->outer;
        dep_list_free(&in->l);
        free(in);
    }
    if (dep_frames == fr) dep_frames = fr->outer;
    dep_list_free(&fr->l);
    free(fr);
}

void scc_note_dep(const char *lib_path, const char *file_path, int fd) {
    /* The disk is read outside the lock. */
    char real[PATH_MAX], opened[PATH_MAX];
    struct stat fst, pst;
    uint64_t h = 0;
    bool ok = fd >= 0 && fstat(fd, &fst) == 0 && S_ISREG(fst.st_mode)
              && realpath(file_path, real)
              /* the real path names the file that was opened */
              && stat(real, &pst) == 0
              && pst.st_dev == fst.st_dev && pst.st_ino == fst.st_ino
              && fd_hash(fd, &h);
    if (ok && !lib_path) {
        if (file_path[0] == '/') {
            ok = strlen(file_path) < sizeof opened;
            if (ok) strcpy(opened, file_path);
        } else {
            char cwd[PATH_MAX];
            int n = getcwd(cwd, sizeof cwd)
                    ? snprintf(opened, sizeof opened, "%s/%s", cwd, file_path) : -1;
            ok = n > 0 && (size_t)n < sizeof opened;
        }
    }
    ok = ok && fits_dep_str(lib_path) && fits_dep_str(real)
            && (lib_path || fits_dep_str(opened));

    dep_note_all(ok, lib_path, ok && !lib_path ? opened : NULL, ok ? real : NULL, h);
}

void scc_note_absent(const char *lib_path) {
    dep_note_all(lib_path && fits_dep_str(lib_path), lib_path, NULL, NULL, 0);
}

static bool wdepstr(FILE *f, const char *s) {
    if (!s) s = "";
    return wstr(f, s, (uint32_t)strlen(s));
}

/* Write the dependency list.  with_deps false writes an empty one: a file
 * that -c wrote runs only when named, and is never checked against them. */
static bool write_deps(FILE *f, const DepList *L, bool with_deps) {
    if (!with_deps) return wu32(f, 0);
    bool global = L == &g_deps;
    if (global) pthread_mutex_lock(&dep_lock);
    bool ok = !L->broken && wu32(f, L->n);
    for (uint32_t i = 0; i < L->n && ok; i++)
        ok = wdepstr(f, L->d[i].lib) && wdepstr(f, L->d[i].opened)
          && wdepstr(f, L->d[i].path) && wu64(f, L->d[i].hash);
    if (global) pthread_mutex_unlock(&dep_lock);
    return ok;
}

/* One dependency read from a file, checked against the disk as it is now. */
static bool dep_holds(const char *lib, const char *opened, const char *path,
                      uint64_t h) {
    char found[PATH_MAX];
    uint64_t now;
    if (*lib && !*path)                 /* a library that was not found */
        /* A file that exists but did not load (a .so whose own libraries
         * are missing) was recorded as absent too, so such a script misses
         * every time: again a lost cache, never a stale one. */
        return !modules_find_file(lib, found);
    if (!*path) return false;
    if (*lib) {
        /* Still the file the name resolves to.  modules_find_file only looks
         * for a file that exists; modules_try_load moves on past one it
         * cannot load, so then the cache misses every time: a lost cache,
         * never a stale one. */
        if (!modules_find_file(lib, found) || strcmp(found, path) != 0)
            return false;
    } else {
        /* Still the file its path leads to, through any symbolic link. */
        if (!*opened || !realpath(opened, found) || strcmp(found, path) != 0)
            return false;
    }
    return src_hash(path, &now) && now == h;
}

/* Read the dependency list.  With check, false unless every dependency still
 * holds (dep_holds).  Without check (a .scc named on the command line), the
 * list is only read past. */
static bool read_deps(SccIn *f, bool check, DepList *seen) {
    uint32_t n;
    if (!ru32(f, &n) || n > SCC_MAX_DEPS) return false;
    if (!scc_fits(f, n, 20)) return false;   /* three lengths and a hash */
    for (uint32_t i = 0; i < n; i++) {
        char *s[3] = { NULL, NULL, NULL };
        uint32_t len[3];
        bool ok = true;
        for (int k = 0; k < 3 && ok; k++) {
            s[k] = rstr(f, &len[k]);
            ok = s[k] && len[k] <= SCC_MAX_DEP_STR && strlen(s[k]) == len[k];
        }
        uint64_t h;
        ok = ok && ru64(f, &h);
        if (ok && check) ok = dep_holds(s[0], s[1], s[2], h);
        /* "" was written for an absent string */
        if (ok && seen) dep_add(seen, *s[0] ? s[0] : NULL, *s[1] ? s[1] : NULL,
                                *s[2] ? s[2] : NULL, h);
        for (int k = 0; k < 3; k++) free(s[k]);
        if (!ok) return false;
    }
    return true;
}

/* ── Cache path helpers ─────────────────────────────────────────────────── */

/* Replace the last extension in path with ".scc" (or append if none).
   Writes into out (which must have room for strlen(path)+5 bytes). */
static void set_scc_ext(char *out, const char *path) {
    size_t len = strlen(path);
    memcpy(out, path, len + 1);
    char *dot = strrchr(out, '.');
    char *sep = strrchr(out, '/');
    if (dot && (!sep || dot > sep))
        strcpy(dot, ".scc");
    else
        strcpy(out + len, ".scc");
}

/* Recursively create directories for the given file path (mkdir -p on parent). */
static void mkdirs_for(const char *file_path) {
    char tmp[4096];
    size_t len = strlen(file_path);
    if (len >= sizeof(tmp)) return;
    memcpy(tmp, file_path, len + 1);
    char *slash = strrchr(tmp, '/');
    if (!slash) return;
    *slash = '\0';
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0700);
            *p = '/';
        }
    }
    mkdir(tmp, 0700);
}

/* Cache path: ~/.cache/curry/<abs-path-mirrored>.scc
   The only place a cache is read from or written to automatically (#518): a
   .scc beside a source file may have come with the source from somewhere
   else, and it, not the source, would be what runs.
   Uses realpath to resolve symlinks / relative paths.
   Returns malloc'd string, or NULL if realpath fails or HOME is unset or not
   absolute (a relative HOME would put the cache under the current
   directory). */
static char *cache_home;   /* set once, before any thread starts (scc_init) */
static bool  cache_home_set;

void scc_init(void) {
    const char *home = getenv("HOME");
    cache_home = home ? strdup(home) : NULL;
    cache_home_set = true;
}

static char *cache_path_kind(const char *src_path, bool lib) {
    const char *home = cache_home_set ? cache_home : getenv("HOME");
    if (!home || home[0] != '/') return NULL;

    char abs[4096];
    if (!realpath(src_path, abs)) return NULL;

    /* Build: home + "/.cache/curry" + abs (abs already starts with '/') */
    const char *infix = "/.cache/curry";
    size_t hlen  = strlen(home);
    size_t ilen  = strlen(infix);
    size_t alen  = strlen(abs);
    char *out = malloc(hlen + ilen + alen + 9);
    if (!out) return NULL;

    memcpy(out, home, hlen);
    memcpy(out + hlen, infix, ilen);
    memcpy(out + hlen + ilen, abs, alen + 1);
    /* A library's cache keeps the source's whole name, and a suffix that a
     * program's cache never has (it always ends in ".scc" after a dot or a
     * name): a program and a library are never one file. */
    if (lib) memcpy(out + hlen + ilen + alen, ".lscc", 6);
    else set_scc_ext(out + hlen + ilen, out + hlen + ilen);
    return out;
}

static char *cache_path(const char *src_path) { return cache_path_kind(src_path, false); }

/* ── Low-level write / read a single .scc file ──────────────────────────── */

/* private_file: an automatic cache, readable and writable by its owner only.
 * It holds the source's constants and lambda forms, and whoever can write it
 * decides what runs. */
/* The build ID a file records: the compiler's sources, and which expander
 * compiled it (CURRY_EXPANDER=old selects the old one), so neither loads the other's code. The
 * two share a file name, so switching expanders recompiles. */
static uint64_t scc_build_id(void) {
    return (uint64_t)CURRY_SCC_BUILD_ID ^ (expand_enabled() ? 0x9e3779b97f4a7c15ull : 0);
}

/* The file is written beside scc_path under a temporary name and renamed
 * over it only when complete, so a write that fails (or raises) part-way
 * leaves whatever scc_path held, and no reader sees a half-written file
 * (#977). */
/* What a file holds after its header: a program's chunks, or a library's
 * environments and plan (scc_lib_write). */
typedef struct {
    uint8_t        kind;       /* SCC_KIND_* */
    Chunk        **chunks;     /* a program */
    int            n_chunks;
    const DepList *deps;       /* a library: its compile's list; a program: the process's */
    const val_t   *envs;       /* a library */
    uint32_t       n_envs;
    val_t          plan;
} SccBody;

static bool write_lib_plan(FILE *f, const SccBody *b);

static int write_scc_file(FILE *f, uint64_t hash, const SccBody *b,
                          bool executable, bool private_file) {
    bool ok = true;
    if (executable)
        ok = ok && (fwrite(SCC_SHEBANG, 1, sizeof(SCC_SHEBANG)-1, f) == sizeof(SCC_SHEBANG)-1);
    ok = ok && (fwrite(SCC_MAGIC, 1, 7, f) == 7);
    ok = ok && wb(f, (uint8_t)SCC_FMT_VER);

    uint8_t vlen = (uint8_t)strlen(CURRY_VERSION);
    ok = ok && wb(f, vlen);
    ok = ok && wbytes(f, CURRY_VERSION, vlen);

    ok = ok && wu64(f, scc_build_id());
    ok = ok && wu32(f, (uint32_t)OP_COUNT);
    ok = ok && wb(f, b->kind);   /* v21 */

    ok = ok && wu64(f, hash);
    ok = ok && write_deps(f, b->deps, private_file);   /* #859 */

    volatile val_t renamed = hash_make(SET_CMP_EQ);   /* kept in this frame */
    scc_renamed = renamed;
    scc_renamed_n = 0;
    void *volatile xp = expand_persist_begin();   /* kept in this frame */
    scc_saw_uninterned = false; scc_saw_syntax = false;
    scc_depth = 0;   /* a raise out of an earlier write cannot leave it set */
    scc_envs = NULL;   /* a raise out of a library's write or load can leave it set */
    scc_n_envs = 0;
    if (b->kind == SCC_KIND_LIBRARY) {
        scc_envs = b->envs;
        scc_n_envs = b->n_envs;
        ok = ok && write_lib_plan(f, b);
        scc_envs = NULL;
        scc_n_envs = 0;
    } else {
        ok = ok && wu32(f, (uint32_t)b->n_chunks);
        for (int i = 0; i < b->n_chunks && ok; i++)
            ok = write_chunk(f, b->chunks[i]);
    }
    scc_renamed = V_FALSE;
    expand_persist_end();
    (void)renamed;
    (void)xp;

    ok = ok && wu32(f, SCC_SENTINEL);
    return ok ? 0 : -1;
}

/* The folder holding path belongs to us or to root, and no one else can
 * unlink files in it. */
static bool dir_is_ours(const char *path) {
    const char *slash = strrchr(path, '/');
    struct stat ds;
    int r;
    if (!slash) r = stat(".", &ds);
    else if (slash == path) r = stat("/", &ds);
    else {
        size_t n = (size_t)(slash - path);
        char *dir = malloc(n + 1);
        if (!dir) return false;
        memcpy(dir, path, n);
        dir[n] = 0;
        r = stat(dir, &ds);
        free(dir);
    }
    if (r != 0 || (ds.st_uid != geteuid() && ds.st_uid != 0)) return false;
    /* and nobody else may unlink in it: not writable by group or others,
     * or sticky (where only an entry's owner may unlink it) */
    return (ds.st_mode & (S_IWGRP | S_IWOTH)) == 0 || (ds.st_mode & S_ISVTX) != 0;
}

/* The file written in place, as before #977: for a target that is not a
 * regular file, or where no file can be made beside it (a read-only
 * folder, a name too long for a temporary one). A regular file that fails
 * part-way is removed, where the folder allows it; in a read-only folder
 * it cannot be, and the part-written file is left (the loader refuses it,
 * as before #977). A FIFO or device is never removed. */
static int write_scc_in_place(const char *scc_path, uint64_t hash, const SccBody *b,
                              bool executable, bool private_file, const struct stat *seen) {
    bool existed = seen != NULL;
    /* #590: O_NOFOLLOW so a symlink at the output path is not written
     * through to whatever it points at (it fails with ELOOP instead). */
    /* a target absent at the lstat is created, never opened: a file put
     * there since is not ours to write */
    int fd = open(scc_path, O_WRONLY | O_CREAT | O_NOFOLLOW | (existed ? 0 : O_EXCL),
                  private_file ? 0600 : 0666);
    if (fd < 0) return -1;
    /* what was opened, not what lstat saw earlier: a regular file with
     * other hard links is not truncated through them; only then emptied */
    struct stat ost;
    if (fstat(fd, &ost) != 0) { close(fd); return -1; }
    /* the file lstat saw, not one put at the path since (a swapped file or
     * folder gives another inode) */
    if (existed && (ost.st_dev != seen->st_dev || ost.st_ino != seen->st_ino)) {
        close(fd); errno = EAGAIN; return -1;
    }
    if (S_ISREG(ost.st_mode)) {
        if (ost.st_nlink > 1) { close(fd); errno = EMLINK; return -1; }
        if (ftruncate(fd, 0) != 0) { close(fd); return -1; }
    }
    if (private_file && fchmod(fd, 0600) != 0) { close(fd); return -1; }
    FILE *f = fdopen(fd, "wb");
    if (!f) { close(fd); return -1; }
    volatile int rc = -1;
    ExnHandler h;
    bool raised = false;
    SCM_PROTECT(h, rc = write_scc_file(f, hash, b, executable, private_file),
                { raised = true; scc_renamed = V_FALSE; scc_envs = NULL; scc_n_envs = 0; scc_rlog_on = false; expand_persist_end(); });
    if (!raised && rc == 0 && executable && fchmod(fileno(f), 0755) != 0) rc = -1;
    struct stat fst;
    bool regular = fstat(fileno(f), &fst) == 0 && S_ISREG(fst.st_mode);
    if (fclose(f) != 0) rc = -1;
    if (raised || rc != 0) {
        if (regular) remove(scc_path);
        if (raised) scm_raise_val(h.exn);
        return -1;
    }
    return 0;
}

static int write_scc(const char *scc_path, uint64_t hash,
                     const SccBody *b, bool executable,
                     bool private_file) {
    /* #590: a symlink at the output path is not written through to
     * whatever it points at, nor replaced: the write fails (ELOOP). */
    struct stat st;
    bool existed = lstat(scc_path, &st) == 0;
    if (existed && S_ISLNK(st.st_mode)) { errno = ELOOP; return -1; }
    /* a target that is not a regular file (a FIFO, a device) is written
     * as before, not replaced; one we may not write is refused, as open()
     * refused it before */
    if (existed && !S_ISREG(st.st_mode))
        return write_scc_in_place(scc_path, hash, b, executable, private_file, existed ? &st : NULL);
    if (existed && access(scc_path, W_OK) != 0) return -1;

    static unsigned long counter;
    size_t len = strlen(scc_path) + 64;
    char *tmp = malloc(len);
    if (!tmp) return -1;
    int fd = -1;
    for (int tries = 0; tries < 100 && fd < 0; tries++) {
        snprintf(tmp, len, "%s.tmp.%ld.%lu", scc_path, (long)getpid(),
                 __atomic_add_fetch(&counter, 1, __ATOMIC_RELAXED));
        fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL, private_file ? 0600 : 0666);
        if (fd < 0 && errno != EEXIST) break;
    }
    if (fd < 0) {
        int e = errno;
        free(tmp);
        /* no file can be made beside it: written in place, as before */
        /* (a file with other hard links is not truncated through them:
         * in a folder we may not write, its owner could have linked one
         * of ours there) */
        if (e == EACCES || e == EROFS || e == ENAMETOOLONG || e == EPERM) {
            if (existed && st.st_nlink > 1) { errno = EMLINK; return -1; }
            /* An existing file in a folder owned by someone else is not
             * written in place: its owner could link one of our files
             * there and unlink it again between our open and fstat, and
             * nothing in the opened file would show it. */
            if (existed && !dir_is_ours(scc_path)) { errno = EACCES; return -1; }
            return write_scc_in_place(scc_path, hash, b, executable, private_file, existed ? &st : NULL);
        }
        return -1;
    }
    /* the mode: a private cache 0600; an output keeps the permission bits
     * of the file it replaces (open() kept them before), else 0666 less
     * umask. Not setuid/setgid/sticky, and the group's bits only if the
     * new file's group is the old one's (else they would be granted to
     * another group). */
    int mode_ok = 0;
    if (private_file) mode_ok = fchmod(fd, 0600);
    else if (existed && S_ISREG(st.st_mode)) {
        mode_t mode = st.st_mode & 0777;
        struct stat now;
        if (fstat(fd, &now) != 0) mode_ok = -1;
        else {
            if (now.st_gid != st.st_gid && fchown(fd, (uid_t)-1, st.st_gid) != 0) mode &= ~(mode_t)0070;
            mode_ok = fchmod(fd, mode);
        }
    }
    FILE *f = mode_ok == 0 ? fdopen(fd, "wb") : NULL;
    if (!f) { close(fd); remove(tmp); free(tmp); return -1; }

    volatile int rc = -1;
    ExnHandler h;
    bool raised = false;
    SCM_PROTECT(h, rc = write_scc_file(f, hash, b, executable, private_file),
                { raised = true; scc_renamed = V_FALSE; scc_envs = NULL; scc_n_envs = 0; scc_rlog_on = false; expand_persist_end(); });
    if (!raised && rc == 0 && executable && fchmod(fileno(f), 0755) != 0) rc = -1;
    if (fclose(f) != 0) rc = -1;
    if (raised || rc != 0 || rename(tmp, scc_path) != 0) {
        remove(tmp);
        free(tmp);
        if (raised) scm_raise_val(h.exn);
        return -1;
    }
    free(tmp);
    return 0;
}

/* The header of a file being loaded, up to and including its dependencies:
 * false unless it is a file of this kind that this binary wrote, for the
 * source at src_path as it is now, whose dependencies still hold. With
 * src_path NULL (a .scc named on the command line) the hash and the
 * dependencies are only read past. seen, if not NULL, gets the dependencies. */
static bool read_header(SccIn *f, uint8_t want_kind, const char *src_path, DepList *seen) {
    char magic[8];
    if (!rbytes(f, magic, 8)) return false;
    if (memcmp(magic, SCC_MAGIC, 7) != 0) return false;
    if (magic[7] != SCC_FMT_VER) return false;

    uint8_t vlen;
    if (!rb(f, &vlen)) return false;
    char vbuf[256];
    if (!rbytes(f, vbuf, vlen)) return false;
    vbuf[vlen] = '\0';
    if (strcmp(vbuf, CURRY_VERSION) != 0) return false;

    /* v17: code compiled by a binary built from other sources, or with a
     * different opcode set, is not loaded (see SCC_FMT_VER). */
    uint64_t build_id;
    if (!ru64(f, &build_id) || build_id != scc_build_id()) return false;
    uint32_t op_count;
    if (!ru32(f, &op_count) || op_count != (uint32_t)OP_COUNT) return false;
    uint8_t kind;   /* v21 */
    if (!rb(f, &kind) || kind != want_kind) return false;

    if (src_path) {
        uint64_t src_h;
        if (!src_hash(src_path, &src_h)) return false;
        uint64_t cached_h;
        if (!ru64(f, &cached_h)) return false;
        if (cached_h != src_h) return false;
    } else {
        uint64_t skip;
        if (!ru64(f, &skip)) return false;
    }
    if (!read_deps(f, src_path != NULL, seen)) return false;   /* #859 */

    return true;
}

/* Load chunks from an already-open SCC file.  If src_path is non-NULL,
   validates the cached content hash against the source file; otherwise
   skips those 8 bytes (used when loading a .scc directly without a source). */
static bool load_chunks_from_file(SccIn *f, const char *src_path,
                                   Chunk ***chunks_out, int *n_out) {
    scc_envs = NULL;   /* a program has no environments of its own (CTAG_ENV); */
    scc_n_envs = 0;    /* a raise out of a library's load can leave them set */
    skip_shebang(f);

    bool ok = false;
    Chunk **chunks = NULL;
    int n = 0;

    if (!read_header(f, SCC_KIND_PROGRAM, src_path, NULL)) goto done;

    uint32_t n_chunks;
    if (!ru32(f, &n_chunks)) goto done;
    if (!scc_fits(f, n_chunks, 8)) goto done;   /* #518 */

    chunks = gc_alloc(n_chunks * sizeof(Chunk *));
    if (!chunks && n_chunks > 0) goto done;

    volatile val_t renamed = hash_make(SET_CMP_EQ);   /* kept in this frame */
    scc_renamed = renamed;
    scc_renamed_n = 0;
    void *volatile xp = expand_persist_begin();   /* kept in this frame */
    (void)xp;
    for (uint32_t i = 0; i < n_chunks; i++) {
        GC_WB_PTR_AT(chunks[i], chunk_new());
        scc_depth = 0;   /* a raise out of an earlier load cannot leave it set */
        if (!read_chunk(f, chunks[i])) { n = (int)i; goto done; }
        /* #518: main.c runs a top-level chunk in a closure with no upvalues */
        if (chunks[i]->upval_count != 0) { n = (int)i; goto done; }
    }
    n = (int)n_chunks;
    scc_renamed = V_FALSE;
    (void)renamed;

    uint32_t sentinel;
    if (!ru32(f, &sentinel) || sentinel != SCC_SENTINEL) goto done;

    ok = true;

done:
    scc_renamed = V_FALSE;   /* the table dies with this frame */
    expand_persist_end();
    if (!ok) { chunks = NULL; n = 0; }
    *chunks_out = chunks;
    *n_out = n;
    return ok;
}

/* An automatic cache, opened for reading: only the user's own file, not
 * another user's (a shared HOME), nor one that others can write. */
static FILE *open_own_cache(const char *scc_path) {
    FILE *f = fopen(scc_path, "rb");
    if (!f) return NULL;
    struct stat st;
    if (fstat(fileno(f), &st) != 0 || st.st_uid != geteuid() ||
        (st.st_mode & (S_IWGRP | S_IWOTH))) {
        fclose(f);
        return NULL;
    }
    return f;
}

static bool read_scc(const char *scc_path, const char *src_path,
                     Chunk ***chunks_out, int *n_out) {
    FILE *f = open_own_cache(scc_path);
    if (!f) return false;
    uint8_t *buf;
    SccIn in;
    bool ok = scc_slurp(f, &buf, &in) && load_chunks_from_file(&in, src_path, chunks_out, n_out);
    if (!ok) { *chunks_out = NULL; *n_out = 0; }
    free(buf);
    fclose(f);
    return ok;
}

/* ── Library caches (v21, expander piece 4) ────────────────────────────── */

/* After the header and the dependencies, a library's file holds:
 *   u32 the number of environments: the file's own frame, then one per
 *       library the file defines (modules.c's order);
 *   u32 the number of steps of the plan, then each step:
 *       0, a constant: a step modules.c replays (a list of data);
 *       1, a chunk: a unit, compiled;
 *       2, a constant: a unit kept as its source form, compiled at load (one
 *          the cache cannot hold: a gensym symbol, or new-expander data
 *          persist.c does not write).
 * scc_lib_write is given the plan as a list whose units are pairs
 * (chunk . form); scc_lib_load gives back a list whose units are chunks, or
 * pairs (#f . form) for those kept as source. */

#define SCC_STEP_CONST  0
#define SCC_STEP_CHUNK  1
#define SCC_STEP_SOURCE 2

static bool is_unit_step(val_t step) {
    return vis_pair(step) && vis_type(vcar(step), T_CHUNK);
}

/* One unit, compiled, or else as its source: written to memory first, so
 * that a chunk the cache cannot hold leaves nothing in the file. */
static bool write_unit(FILE *f, val_t step) {
    char *buf = NULL;
    size_t size = 0;
    FILE *ms = open_memstream(&buf, &size);
    uint32_t renamed_n0 = scc_renamed_n;
    uint64_t scopes0 = expand_persist_mark();
    scc_rlog_n = 0;
    scc_rlog_on = true;
    bool ok = ms && write_chunk(ms, vunptr(Chunk, vcar(step)));
    scc_rlog_on = false;
    if (ms && fclose(ms) != 0) ok = false;
    ok = ok && size <= UINT32_MAX;
    if (ok) ok = wb(f, SCC_STEP_CHUNK) && wbytes(f, buf, (uint32_t)size);
    else {
        /* the renamed locals it numbered are numbered again by the next unit */
        for (uint32_t i = 0; i < scc_rlog_n; i++) hash_delete(scc_renamed, scc_rlog[i]);
        scc_renamed_n = renamed_n0;
        expand_persist_rollback(scopes0);   /* and the scopes */
        ok = wb(f, SCC_STEP_SOURCE) && write_const(f, vcdr(step));
    }
    scc_rlog_n = 0;
    free(buf);
    return ok;
}

static bool write_lib_plan(FILE *f, const SccBody *b) {
    uint32_t n = 0;
    for (val_t p = b->plan; vis_pair(p); p = vcdr(p)) n++;
    if (!wu32(f, b->n_envs) || !wu32(f, n)) return false;
    for (val_t p = b->plan; vis_pair(p); p = vcdr(p)) {
        val_t step = vcar(p);
        bool ok = is_unit_step(step) ? write_unit(f, step)
                                     : wb(f, SCC_STEP_CONST) && write_const(f, step);
        if (!ok) return false;
    }
    return true;
}

static bool lib_cache_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("CURRY_LIB_CACHE");
        on = !(e && (strcmp(e, "off") == 0 || strcmp(e, "0") == 0));
    }
    return on != 0;
}

static bool lib_reads_skipped;   /* --clear-cache: set once, before any thread starts */

static unsigned lib_n_cached, lib_n_compiled;   /* --timings */
void scc_lib_counts(unsigned *cached, unsigned *compiled) {
    *cached = __atomic_load_n(&lib_n_cached, __ATOMIC_RELAXED);
    *compiled = __atomic_load_n(&lib_n_compiled, __ATOMIC_RELAXED);
}
void scc_lib_count_compiled(void) { __atomic_add_fetch(&lib_n_compiled, 1, __ATOMIC_RELAXED); }

void scc_lib_skip_reads(void) { lib_reads_skipped = true; }

SccKey scc_lib_key(const char *src_path) {
    SccKey k = { NULL, 0, false };
    if (!lib_cache_on()) return k;
    char *p = cache_path_kind(src_path, true);
    if (!p) return k;
    if (!src_hash(src_path, &k.hash)) { free(p); return k; }
    k.path = p;
    k.ok = true;
    return k;
}

bool scc_lib_write(SccKey *key, SccDepFrame *fr, val_t envs, val_t plan) {
    if (!key->ok || !fr || fr->l.broken) return false;
    uint32_t n_envs = 0;
    for (val_t p = envs; vis_pair(p); p = vcdr(p)) n_envs++;
    if (n_envs == 0 || n_envs > SCC_MAX_ENVS) return false;
    val_t *volatile arr = (val_t *)gc_alloc((size_t)n_envs * sizeof(val_t));   /* kept in this frame */
    if (!arr) return false;
    uint32_t i = 0;
    for (val_t p = envs; vis_pair(p); p = vcdr(p)) gc_wb_slot(&arr[i++], vcar(p));
    mkdirs_for(key->path);
    SccBody b = { SCC_KIND_LIBRARY, NULL, 0, &fr->l, arr, n_envs, plan };
    return write_scc(key->path, key->hash, &b, false, true) == 0;
}

static bool load_lib_from_file(SccIn *f, const char *src_path, val_t mod_env,
                               val_t *envs_out, val_t *plan_out, DepList *seen) {
    if (!read_header(f, SCC_KIND_LIBRARY, src_path, seen)) return false;

    uint32_t n_envs, n_steps;
    if (!ru32(f, &n_envs) || n_envs == 0 || n_envs > SCC_MAX_ENVS) return false;
    if (!ru32(f, &n_steps) || !scc_fits(f, n_steps, 2)) return false;   /* #518 */
    val_t *volatile envs = (val_t *)gc_alloc((size_t)n_envs * sizeof(val_t));
    if (!envs) return false;
    gc_wb_slot(&envs[0], mod_env);
    for (uint32_t i = 1; i < n_envs; i++) gc_wb_slot(&envs[i], env_new_root());

    bool ok = false;
    volatile val_t steps = V_NIL;   /* in reverse */
    volatile val_t renamed = hash_make(SET_CMP_EQ);   /* kept in this frame */
    scc_renamed = renamed;
    scc_renamed_n = 0;
    scc_envs = envs;
    scc_n_envs = n_envs;
    void *volatile xp = expand_persist_begin();   /* kept in this frame; after scc_envs */
    (void)xp;
    for (uint32_t i = 0; i < n_steps; i++) {
        uint8_t tag;
        val_t step = V_FALSE;
        scc_depth = 0;
        if (!rb(f, &tag)) goto done;
        if (tag == SCC_STEP_CONST) {
            if (!read_const(f, &step)) goto done;
            /* a unit only as SCC_STEP_CHUNK, where its upvalues are checked */
            if (vis_type(step, T_CHUNK)) goto done;
        } else if (tag == SCC_STEP_CHUNK) {
            Chunk *c = chunk_new();
            step = vptr(c);   /* kept in this frame while it is read */
            if (!read_chunk(f, c)) goto done;
            /* #518: modules.c runs a unit in a closure with no upvalues */
            if (c->upval_count != 0) goto done;
        } else if (tag == SCC_STEP_SOURCE) {
            val_t form;
            if (!read_const(f, &form)) goto done;
            step = scm_cons(V_FALSE, form);
        } else goto done;
        steps = scm_cons(step, steps);
    }
    uint32_t sentinel;
    if (!ru32(f, &sentinel) || sentinel != SCC_SENTINEL) goto done;

    val_t plan = V_NIL, el = V_NIL;
    for (val_t p = steps; vis_pair(p); p = vcdr(p)) plan = scm_cons(vcar(p), plan);
    for (uint32_t i = n_envs; i > 0; i--) el = scm_cons(envs[i - 1], el);
    *plan_out = plan;
    *envs_out = el;
    ok = true;
done:
    expand_persist_end();
    scc_renamed = V_FALSE;
    scc_envs = NULL;
    scc_n_envs = 0;
    (void)renamed;
    return ok;
}

bool scc_lib_load(const char *src_path, val_t mod_env, val_t *envs_out, val_t *plan_out,
                  SccDepSet **deps_out) {
    *deps_out = NULL;
    if (!lib_cache_on() || lib_reads_skipped) return false;
    char *p = cache_path_kind(src_path, true);
    if (!p) return false;
    FILE *f = open_own_cache(p);
    free(p);
    if (!f) return false;
    DepList seen = { NULL, 0, 0, false };
    uint8_t *buf;
    SccIn in;
    bool ok = scc_slurp(f, &buf, &in)
              && load_lib_from_file(&in, src_path, mod_env, envs_out, plan_out, &seen);
    free(buf);
    fclose(f);
    if (ok) __atomic_add_fetch(&lib_n_cached, 1, __ATOMIC_RELAXED);
    /* what this library's code depends on, the code compiled now does too */
    if (ok)
        for (uint32_t i = 0; i < seen.n; i++)
            dep_note_all(true, seen.d[i].lib, seen.d[i].opened, seen.d[i].path, seen.d[i].hash);
    if (ok && seen.broken) dep_note_all(false, NULL, NULL, NULL, 0);
    if (ok) *deps_out = dep_set_copy(&seen);
    dep_list_free(&seen);
    return ok;
}

/* ── Public API ─────────────────────────────────────────────────────────── */

SccKey scc_key(const char *src_path) {
    SccKey k = { NULL, 0, false };
    char *p = cache_path(src_path);
    if (!p) return k;
    if (!src_hash(src_path, &k.hash)) { free(p); return k; }
    k.path = p;
    k.ok = true;
    return k;
}

void scc_write_key(SccKey *key, Chunk **chunks, int n_chunks) {
    if (!key->ok) return;
    mkdirs_for(key->path);
    SccBody b = { SCC_KIND_PROGRAM, chunks, n_chunks, &g_deps, NULL, 0, V_NIL };
    write_scc(key->path, key->hash, &b, false, true);
}

void scc_key_free(SccKey *key) {
    free(key->path);
    key->path = NULL;
    key->ok = false;
}

bool scc_refused_gensym(void) { return scc_saw_uninterned; }
bool scc_refused_syntax(void) { return scc_saw_syntax; }

bool scc_write_beside(const char *src_path, Chunk **chunks, int n_chunks) {
    scc_saw_uninterned = false; scc_saw_syntax = false;   /* before any early return: see scc_refused_gensym */
    uint64_t hash;
    if (!src_hash(src_path, &hash)) return false;
    char *p = malloc(strlen(src_path) + 5);
    if (!p) return false;
    set_scc_ext(p, src_path);
    SccBody b = { SCC_KIND_PROGRAM, chunks, n_chunks, &g_deps, NULL, 0, V_NIL };
    bool ok = write_scc(p, hash, &b, false, false) == 0;
    free(p);
    return ok;
}

bool scc_write_to(const char *out_path, const char *src_path,
                  Chunk **chunks, int n_chunks, bool executable) {
    scc_saw_uninterned = false; scc_saw_syntax = false;   /* before any early return: see scc_refused_gensym */
    uint64_t hash;
    if (!src_hash(src_path, &hash)) return false;
    SccBody b = { SCC_KIND_PROGRAM, chunks, n_chunks, &g_deps, NULL, 0, V_NIL };
    return write_scc(out_path, hash, &b, executable, false) == 0;
}

void scc_clear(const char *src_path) {
    char *p = cache_path(src_path);
    if (p) { remove(p); free(p); }
}

bool scc_load(const char *src_path, Chunk ***chunks_out, int *n_out) {
    char *p = cache_path(src_path);
    if (!p) return false;
    bool hit = read_scc(p, src_path, chunks_out, n_out);
    free(p);
    return hit;
}

bool scc_load_direct(const char *scc_path, Chunk ***chunks_out, int *n_out) {
    FILE *f = fopen(scc_path, "rb");
    if (!f) return false;
    uint8_t *buf;
    SccIn in;
    bool ok = scc_slurp(f, &buf, &in) && load_chunks_from_file(&in, NULL, chunks_out, n_out);
    if (!ok) { *chunks_out = NULL; *n_out = 0; }
    free(buf);
    fclose(f);
    return ok;
}
