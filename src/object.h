#ifndef CURRY_OBJECT_H
#define CURRY_OBJECT_H

/*
 * Heap object layout for Curry Scheme.
 *
 * Every heap object starts with an Hdr containing a 32-bit type tag.
 * Memory is managed by curry's collector (gc.h); no manual rooting or
 * freeing is needed.
 *
 * Numeric tower (most specific first):
 *   fixnum  -> bignum  -> rational          (exact integer/rational)
 *   flonum                                  (inexact real)
 *   complex (real+imag, any numeric parts)  (inexact/exact complex)
 *   quaternion (4 inexact components)
 *   octonion   (8 inexact components)
 */

#include "value.h"
#include <gmp.h>
#include <stdio.h>

/* C11 _Atomic is not a keyword in C++; map it away when included from C++ */
#ifdef __cplusplus
#  define CURRY_ATOMIC
#else
#  define CURRY_ATOMIC _Atomic
#endif
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <pthread.h>


/* ---- Object type tags ---- */
typedef enum {
    T_PAIR          =  1,
    T_VECTOR        =  2,
    T_STRING        =  3,
    T_SYMBOL        =  4,  /* pointer equality is identity; interned unless SYM_UNINTERNED (symbol.h) */
    T_FLONUM        =  5,
    T_BIGNUM        =  6,  /* GMP mpz_t internal limb pointer */
    T_RATIONAL      =  7,  /* GMP mpq_t internal limb pointer */
    T_COMPLEX       =  8,
    T_QUATERNION    =  9,
    T_OCTONION      = 10,
    T_BYTEVECTOR    = 11,
    T_PORT          = 12,  /* OS file descriptor */
    T_CLOSURE       = 13,  /* unused since the tree-walker was deleted (B2); the number stays reserved */
    T_PRIMITIVE     = 14,  /* function pointer, no heap data */
    T_CONTINUATION  = 15,  /* holds a setjmp buffer */
    T_ACTOR         = 16,  /* POSIX thread reference */
    T_MAILBOX       = 17,  /* mutex/condvar inside */
    T_SET           = 18,  /* buckets[] is GC_MALLOC, scanned in place */
    T_HASHTABLE     = 19,  /* keys[]/vals[] are GC_MALLOC, scanned in place */
    T_RECORD_TYPE   = 20,  /* Record.rtd is a raw C pointer to it */
    T_RECORD        = 21,
    T_MODULE        = 22,  /* module registry holds raw Module* */
    T_ENV           = 23,  /* eval.c holds raw EnvFrame* */
    T_VALUES        = 24,
    T_SYNTAX        = 25,
    T_ERROR         = 26,
    T_PROMISE       = 27,
    T_PARAMETER     = 28,  /* dynamic parameter (make-parameter) */
    T_SYMVAR        = 29,  /* symbolic unknown (a variable in an expression) */
    T_SYMEXPR       = 30,  /* symbolic compound expression */
    T_QUANTUM       = 31,  /* quantum superposition of values */
    T_SURREAL       = 32,  /* surreal number (Hahn-series form) */
    T_MULTIVECTOR   = 33,  /* Clifford algebra element in Cl(p,q,r) */
    T_TRACED        = 34,  /* procedure wrapped with trace instrumentation */
    T_MATRIX        = 35,  /* 2D matrix of doubles (row-major) */
    T_TENSOR        = 36,  /* N-dimensional tensor of doubles (row-major) */
    T_F64VEC        = 37,  /* typed flat double[] */
    T_SYMFN         = 38,  /* symbolic unknown function */
    T_UP            = 39,  /* contravariant up-tuple */
    T_DOWN          = 40,  /* covariant down-tuple */
    T_BCCLOSURE     = 41,  /* vm.c frames hold raw BcClosure* */
    T_TVAR          = 42,  /* mutex/condvar inside */
    T_CHANNEL       = 43,  /* mutex/condvar inside */
    T_JITCLOSURE    = 44,  /* JIT native code page cannot move */
    T_SPINOR        = 45,  /* Weyl/Dirac/Majorana spinor */
    T_CONDITION     = 46,  /* CL-style condition object */
    T_RESTART       = 47,  /* named restart */
    T_CPTR          = 48,  /* opaque user void* (not a GC pointer) */
    T_FOREIGN_LIB   = 49,  /* dlopen handle inside */
    T_FOREIGN_FN    = 50,  /* libffi CIF inside */
    T_MPFR          = 51,  /* MPFR mpfr_t internal pointer */
    T_INTERVAL      = 52,  /* lo/hi are val_t (MPFR values) */
    T_CHUNK         = 53,  /* BcClosure.chunk is raw ptr */
    T_CELL          = 54,  /* a global binding: one value, never moved (cells, piece 1 of docs/thoughts/closed-units-2026-12-27.md); was T_UPVALUE */
    T_TYPEDVEC      = 55,  /* SRFI-4 typed vector (u8/s8/u16/s16/u32/s32/u64/s64/f32/f64);
                               one shared struct for all 9 kinds, not 9 separate types -- see
                               TV_KIND_* in object.h and modules/typedvec/typedvec.c. Distinct
                               from the existing T_F64VEC (a separate, math/BLAS-flavored
                               module with its own different operation set) -- deliberately not
                               unified with it, to avoid destabilizing that already-shipped API. */
    T_FOREIGN_CALLBACK = 56, /* libffi closure inside */
    T_FFI_STRUCT_TYPE  = 57, /* libffi struct ffi_type inside */
    T_UNUSED_58        = 58, /* free: was the old expander's syntax object (deleted in expander piece 5) */
    T_STX              = 59, /* a syntax object of the new expander (src/expand/scope.h) */
} ObjType;

/*
 * All heap objects start with this header: 8 bytes. The collector never
 * moves objects, so there is no forwarding word (removed 2026-12, D1 step 1
 * in docs/thoughts/value-layout-2026-12-27.md).
 */
typedef struct {
    uint32_t  type;   /* ObjType                  */
    uint32_t  flags;  /* type-specific bit flags  */
} Hdr;
#ifdef __cplusplus   /* the LLVM sources include this header too */
static_assert(sizeof(Hdr) == 8, "Hdr is 8 bytes");
#else
_Static_assert(sizeof(Hdr) == 8, "Hdr is 8 bytes");
#endif

#ifdef __cplusplus
#define CURRY_C_DECL extern "C"
#else
#define CURRY_C_DECL
#endif
#ifndef NDEBUG
CURRY_C_DECL void curry_bad_header_value(val_t v, uint32_t type);   /* builtins.c; aborts */
#endif

/* Get the type of a heap value (0 if not a heap pointer). Pairs, flonums
 * and bytecode closures are told by their tag (value.h) with no load: the
 * tag, times two, is the shift that picks their type out of
 * VTYPE_BY_TAG. Kept small and forced inline: every numeric dispatch
 * calls it, and an out-of-line call cost oct-add 40%. */
#define VTYPE_BY_TAG ((uint32_t)T_PAIR << 8 | (uint32_t)T_FLONUM << 16 | (uint32_t)T_BCCLOSURE << 24)
#ifdef __cplusplus
static_assert(T_PAIR < 256 && T_FLONUM < 256 && T_BCCLOSURE < 256, "VTYPE_BY_TAG holds bytes");
#else
_Static_assert(T_PAIR < 256 && T_FLONUM < 256 && T_BCCLOSURE < 256, "VTYPE_BY_TAG holds bytes");
#endif
static inline __attribute__((always_inline)) uint32_t vtype(val_t v) {
    if (!vis_ptr(v)) return 0;
    if (vptag(v) != VPTAG_HDR) return (VTYPE_BY_TAG >> ((v & VPTAG_MASK) << 1)) & 0xFF;
    uint32_t t = ((Hdr *)(uintptr_t)v)->type;
#ifndef NDEBUG
    /* A bytecode closure reached through an untagged value: a pointer
     * was turned into a value without its tag (vptr from void *). */
    if (t == T_BCCLOSURE) curry_bad_header_value(v, t);
#endif
    return t;
}

/* Type predicates. Pairs, flonums and bytecode closures are told by the
 * tag alone, with no load. */
/* For a type with a header (every type but the three tagged kinds, whose
 * own tests follow), vis_type is the old cost: a bit test and one load.
 * The conditional folds away when t is a constant. */
#ifdef NDEBUG
#define vis_hdr_type(v,t) (vis_hdrptr(v) && ((Hdr *)(uintptr_t)(v))->type == (uint32_t)(t))
#else
/* Debug: also stop on an untagged bytecode closure, as vtype does. */
#define vis_hdr_type(v,t) (vis_hdrptr(v) && vtype(v) == (uint32_t)(t))
#endif
#define vis_type(v,t)   ((uint32_t)(t) == T_PAIR      ? vptag(v) == VPTAG_PAIR : \
                         (uint32_t)(t) == T_FLONUM    ? vptag(v) == VPTAG_FLO  : \
                         (uint32_t)(t) == T_BCCLOSURE ? vptag(v) == VPTAG_BCC  : \
                         vis_hdr_type(v, t))
#define vis_pair(v)     (vptag(v) == VPTAG_PAIR)
#define vis_vector(v)   vis_type(v, T_VECTOR)
#define vis_string(v)   vis_type(v, T_STRING)
#define vis_symbol(v)   vis_type(v, T_SYMBOL)
#define vis_flonum(v)   (vptag(v) == VPTAG_FLO)
#define vis_bignum(v)   vis_type(v, T_BIGNUM)
#define vis_rational(v) vis_type(v, T_RATIONAL)
#define vis_complex(v)  vis_type(v, T_COMPLEX)
#define vis_quat(v)     vis_type(v, T_QUATERNION)
#define vis_oct(v)      vis_type(v, T_OCTONION)
#define vis_bytes(v)    vis_type(v, T_BYTEVECTOR)
#define vis_port(v)     vis_type(v, T_PORT)
#define vis_closure(v)  vis_type(v, T_CLOSURE)
#define vis_prim(v)     vis_type(v, T_PRIMITIVE)
#define vis_cont(v)     vis_type(v, T_CONTINUATION)
#define vis_actor(v)    vis_type(v, T_ACTOR)
#define vis_mailbox(v)  vis_type(v, T_MAILBOX)
#define vis_set(v)      vis_type(v, T_SET)
#define vis_hash(v)     vis_type(v, T_HASHTABLE)
#define vis_rtd(v)      vis_type(v, T_RECORD_TYPE)
#define vis_record(v)   vis_type(v, T_RECORD)
#define vis_module(v)   vis_type(v, T_MODULE)
#define vis_env(v)      vis_type(v, T_ENV)
#define vis_cell(v)     vis_type(v, T_CELL)
#define vis_values(v)   vis_type(v, T_VALUES)
#define vis_syntax(v)   vis_type(v, T_SYNTAX)
#define vis_error(v)    vis_type(v, T_ERROR)
#define vis_promise(v)  vis_type(v, T_PROMISE)
#define vis_param(v)    vis_type(v, T_PARAMETER)
#define vis_symvar(v)   vis_type(v, T_SYMVAR)
#define vis_symexpr(v)  vis_type(v, T_SYMEXPR)
#define vis_symfn(v)    vis_type(v, T_SYMFN)
#define vis_symbolic(v) (vis_symvar(v) || vis_symexpr(v))
#define vis_quantum(v)  vis_type(v, T_QUANTUM)
#define vis_surreal(v)  vis_type(v, T_SURREAL)
#define vis_mv(v)       vis_type(v, T_MULTIVECTOR)
#define vis_traced(v)   vis_type(v, T_TRACED)
#define vis_matrix(v)   vis_type(v, T_MATRIX)
#define vis_tensor(v)   vis_type(v, T_TENSOR)
#define vis_f64vec(v)   vis_type(v, T_F64VEC)
#define vis_typedvec(v) vis_type(v, T_TYPEDVEC)
#define vis_up(v)       vis_type(v, T_UP)
#define vis_down(v)     vis_type(v, T_DOWN)
#define vis_tuple(v)    (vis_up(v) || vis_down(v))

#define vis_jitclosure(v) vis_type(v, T_JITCLOSURE)
#define vis_proc(v)     (vis_type(v, T_BCCLOSURE) || vis_prim(v) || vis_cont(v) || vis_traced(v) || vis_jitclosure(v))

#define vis_mpfr(v)     vis_type(v, T_MPFR)
#define vis_ival(v)     vis_type(v, T_INTERVAL)
#define as_mpfr(v)      vunptr(Mpfr,     v)
#define as_ival(v)      vunptr(Interval, v)

#define vis_number(v)   (vis_fixnum(v) || vis_flonum(v) || vis_bignum(v) || \
                         vis_rational(v) || vis_complex(v) || \
                         vis_quat(v) || vis_oct(v) || vis_surreal(v) || \
                         vis_mpfr(v))
#define vis_exact(v)    (vis_fixnum(v) || vis_bignum(v) || vis_rational(v))
#define vis_inexact(v)  (vis_flonum(v) || vis_mpfr(v))
#define vis_integer(v)  (vis_fixnum(v) || vis_bignum(v) || \
                         (vis_rational(v) /* denom=1 check in numeric.c */))
#define vis_list(v)     (vis_nil(v) || vis_pair(v))

/* ---- Concrete heap types ---- */

/* A pair has no header; its value carries VPTAG_PAIR. */
typedef struct {
    val_t  car;
    val_t  cdr;
} Pair;

/*
 * Source pairs. The reader, when it reads source for the compiler
 * (scm_read_source), and the expanders make pairs that carry a source word:
 * the source line of the pair's car (0: none) and, in the top bit, a mark
 * for a form the compiler built itself, whose special-form head no user
 * binding can hide (#557). They are ordinary pairs to everything else, kept
 * in segments of their own (gc_alloc_srcpair), so ordinary pairs carry
 * nothing extra (docs/thoughts/value-layout-2026-12-27.md, 5.4).
 */
typedef struct {
    Pair     pair;
    uint32_t src;
} SrcPair;

#define PAIR_GENERATED 0x80000000u
#define PAIR_LINE(src) ((int)((src) & ~PAIR_GENERATED))

/* A pair with source word src; an ordinary pair when src is 0. */
val_t    scm_cons_src(val_t car, val_t cdr, uint32_t src);
/* p's source word: 0 for an ordinary pair or a value that is not a pair. */
uint32_t pair_src(val_t p);
static inline int  pair_line(val_t p)      { return PAIR_LINE(pair_src(p)); }
static inline bool pair_generated(val_t p) { return (pair_src(p) & PAIR_GENERATED) != 0; }

typedef struct {
    Hdr      hdr;
    uint32_t len;
    val_t    data[];
} Vector;

/* hdr.flags bits for String — a small per-string cache over its own UTF-8
 * content, letting index-by-character operations (string-ref, string-set!,
 * substring, ...) avoid rescanning from byte 0 every single call. Every
 * String constructor already explicitly zeroes hdr.flags (see the many
 * "s->hdr.flags = 0" call sites across the codebase), so STR_META_VALID
 * starts unset for every freshly allocated string with no further
 * initialization needed — the cursor is only ever read once
 * STR_CURSOR_VALID is set, and that only ever happens after it has been
 * populated, so its uninitialized value never matters.
 *   STR_META_VALID   — nchars and STR_IS_ASCII (below) are up to date.
 *   STR_IS_ASCII     — every character is one byte, so byte offset == char index
 *                       directly and no scan/cache is ever needed at all.
 *   STR_CURSOR_VALID — `cursor` holds a character index and its byte offset,
 *                       a point to scan from in either direction
 *                       (only meaningful when META_VALID is set and STR_IS_ASCII is NOT — an ASCII string never
 *                       needs this). Only ever set for non-ASCII strings,
 *                       to make the common "increasing sequence of
 *                       string-ref calls" access pattern (the cursor-based
 *                       parsers in (curry csv)/(curry toml)/(curry yaml)
 *                       all use exactly this pattern) amortized O(1)
 *                       instead of O(n) per call.
 * Any mutation of a string's bytes (string-set!, string-fill!,
 * string-copy!) must bring the cache up to date (str_note_replaced() in
 * builtins.c) or discard it (str_invalidate_cache()), so a stale cache is
 * never read as if it were current. */
#define STR_META_VALID    0x1u
#define STR_IS_ASCII      0x2u
#define STR_CURSOR_VALID  0x4u

/* A string's bytes live either inline (data[], length ilen) or, after
 * string-set! changes a character's UTF-8 width, in a separate StrExt that
 * carries its own length. Readers take (pointer, length) from ONE load of
 * ext (str_view), so a thread reading a string while another thread resizes
 * it always sees a matching pair: an old string or a new one, never the new
 * buffer with the old length (#633). ilen never changes after allocation;
 * use str_len()/str_view(), never ilen, to learn a string's length. */
typedef struct {
    uint32_t len;      /* byte length, excluding NUL */
    char     data[];
} StrExt;

typedef struct {
    Hdr      hdr;
    uint32_t ilen;     /* inline length, set at allocation; see StrExt */
    uint32_t hash;
    uint32_t orig_cap; /* inline data[] capacity set at allocation; never shrinks */
    StrExt  *ext;      /* NULL -> use inline data[]; set by string-set! on width change */
    uint32_t nchars;      /* cached codepoint count; valid iff STR_META_VALID */
    /* The last character index looked up (low half) and its byte offset (high
     * half); valid iff STR_CURSOR_VALID. One word, because threads reading the
     * same string update it: stored apart, one thread's index could be paired
     * with another's offset (#773). */
    uint64_t cursor;
    char     data[];   /* original inline storage */
} String;

/* The live bytes of a String and their length, as a consistent pair. */
static inline char *str_view(String *s, uint32_t *len) {
    StrExt *e = __atomic_load_n(&s->ext, __ATOMIC_ACQUIRE);
    if (e) { *len = e->len; return e->data; }
    *len = s->ilen;
    return s->data;
}
static inline uint32_t str_len(String *s) { uint32_t n; (void)str_view(s, &n); return n; }
/* Same bytes? Each side is read as one consistent (pointer, length) pair. */
static inline bool str_equal(String *a, String *b) {
    uint32_t na, nb; const char *pa = str_view(a, &na), *pb = str_view(b, &nb);
    return na == nb && memcmp(pa, pb, na) == 0;
}
/* Pointer only: for C-string uses (file names, strcmp). Every buffer is NUL-terminated,
 * so this is always in bounds; when you also need the length, use str_view. */
static inline char *str_data(String *s) { uint32_t n; return str_view(s, &n); }

typedef struct {
    Hdr      hdr;
    uint32_t len;
    uint32_t hash;
    char     data[];  /* UTF-8, NUL-terminated */
} Symbol;

/* A flonum has no header; its value carries VPTAG_FLO. 8 bytes, in a
 * 16-byte slot of a flonum segment. */
typedef struct {
    double value;
} Flonum;

/* Bignums, rationals and MPFR numbers keep their digits inside the object,
 * after the struct: one pointer-free allocation, no malloc and no
 * finalizer. The GMP and MPFR values are set up over that memory
 * (mpz_roinit_n, mpfr_custom_init_set) and are read-only for GMP's
 * purposes: never pass one as a destination that could need more room,
 * never clear, swap, reallocate or change its precision. A result is
 * computed into an ordinary temporary and copied into a new object
 * (numeric.c, mpfr_num.c). */
typedef struct {
    Hdr   hdr;
    mpz_t z;   /* read-only: limbs follow the struct */
} Bignum;

typedef struct {
    Hdr   hdr;
    mpq_t q;   /* canonical; read-only: numerator then denominator limbs follow */
} Rational;

/* Complex: exact or inexact parts (any two numeric val_t) */
typedef struct {
    Hdr   hdr;
    val_t real;
    val_t imag;
} Complex;

/* Quaternion: a + bi + cj + dk  (all inexact / IEEE double) */
typedef struct {
    Hdr    hdr;
    double a, b, c, d;
} Quaternion;

/* Octonion: e0..e7  (all inexact / IEEE double) */
typedef struct {
    Hdr    hdr;
    double e[8];
} Octonion;

#include <mpfr.h>
/* MPFR arbitrary-precision float: the mantissa follows the struct (see the
 * comment above Bignum). MPFR writes into it in place, at its fixed
 * precision; it never reallocates it. */
typedef struct {
    Hdr    hdr;
    mpfr_t x;
} Mpfr;

/* Interval [lo, hi] — both endpoints are arbitrary real numeric val_t's
 * (typically MPFR with directed rounding for certified bounds). */
typedef struct {
    Hdr   hdr;
    val_t lo;
    val_t hi;
} Interval;

/* F64Vec: typed flat array of doubles — no GC pointers, use CURRY_NEW_FLEX_ATOM */
typedef struct {
    Hdr      hdr;
    uint32_t len;
    double   data[];
} F64Vec;

/* SRFI-4 element kind, stored in hdr.flags -- one shared struct for all
 * 8 integer typed-vector kinds rather than 8 separate ObjTypes/structs
 * (f64 is deliberately NOT included here: curry already has a full,
 * separately-shipped (curry f64vector) module with its own F64Vec type
 * and a much larger BLAS-flavored operation set; (srfi 4) re-exports
 * that module's f64vector rather than introducing a second, competing
 * f64 vector type that would collide on every name if both modules
 * were ever imported together). See modules/typedvec/typedvec.c. */
typedef enum {
    TV_U8, TV_S8, TV_U16, TV_S16, TV_U32, TV_S32, TV_U64, TV_S64
} TVKind;

/* Element byte width per kind -- shared by the typedvec module and the
 * core. Inline rather than a lookup table: TVKind is a small,
 * fixed, ordered enum, so a switch compiles to a jump table anyway. */
static inline uint32_t tv_elem_size(TVKind k) {
    switch (k) {
        case TV_U8: case TV_S8:   return 1;
        case TV_U16: case TV_S16: return 2;
        case TV_U32: case TV_S32: return 4;
        case TV_U64: case TV_S64: return 8;
    }
    return 1; /* unreachable */
}

/* TypedVec: flat array of raw bytes, element width determined by the
 * TVKind in hdr.flags -- no GC pointers, use CURRY_NEW_FLEX_ATOM
 * (data[] sized in BYTES, not elements: allocate len * tv_elem_size(kind)). */
typedef struct {
    Hdr      hdr;      /* hdr.flags = TVKind */
    uint32_t len;      /* element count, not byte count */
    uint8_t  data[];
} TypedVec;

typedef struct {
    Hdr      hdr;
    uint32_t len;
    uint8_t  data[];
} Bytevector;

/* Port flags */
#define PORT_INPUT   0x01u
#define PORT_OUTPUT  0x02u
#define PORT_BINARY  0x04u
#define PORT_STRING  0x08u
#define PORT_CLOSED  0x10u
#define PORT_HAS_LABELS 0x40u   /* a datum label has been read from this port */
#define PORT_FOLD_CASE 0x20u   /* #!fold-case read on this port (R7RS 2.1, #550) */

typedef struct {
    Hdr     hdr;
    uint8_t flags;
    int     peeked_cp;   /* one-codepoint lookahead buffer; -2 = empty */
    int     line;        /* 1-based line of the next unread character;
                             tracked for reader backtraces (see reader.c) */
    uint32_t lock;       /* string ports: guards u.str.buf/len/cap (spinlock.h) */
    union {
        FILE *fp;
        struct {
            char   *buf;
            size_t  pos;
            size_t  len;
            size_t  cap;
        } str;
    } u;
} Port;

/* Forward declarations */
struct EnvFrame;
struct Actor;
struct VM;

/* Closure: compiled lambda */
typedef struct {
    Hdr              hdr;
    val_t            params;   /* symbol, or list of symbols, or improper list for rest */
    val_t            body;     /* list of expressions (implicit begin) */
    struct EnvFrame *env;
    val_t            name;     /* symbol or #f */
} Closure;

/* Primitive: built-in C procedure */
typedef val_t (*PrimFn)(int argc, val_t *argv, void *ud);

typedef struct {
    Hdr        hdr;
    const char *name;
    int         min_args;
    int         max_args;  /* -1 = variadic */
    PrimFn      fn;
    void       *ud;
} Primitive;

/* JIT-compiled native closure produced by the LLVM backend.
 * fn: i64 (*)(i32 argc, i64 *argv, i64 *caps) from the source-based JIT;
 * with JITC_BYTECODE (bcjit_rt.h), i64 (*)(i32 argc, i64 *argv,
 * BcClosure *self, VM *v).
 *
 * fn is stored as gc_hide_pointer(real_fn) so the conservative collector
 * does not follow it as a heap pointer into JIT code pages.  Use
 * gc_reveal_pointer(jc->fn) before calling. */
typedef struct {
    Hdr      hdr;
    void    *fn;     /* gc_hide_pointer'd — not a raw callable pointer */
    uint32_t n_caps;
    val_t    caps[];
} JitClosure;

/* Continuation: captured for call/cc.
 * Phase 1: escape-only continuations via setjmp/longjmp.
 * Full delimited continuations are a future extension. */
typedef struct Continuation {
    Hdr   hdr;
    void *jmpbuf;    /* heap-allocated jmp_buf; NULL for a full continuation */
    val_t result;    /* written before longjmp */
    void *full;      /* FullCont (vm.c): a copy of the VM frames and stack, which
                        can be entered more than once; NULL for an escape-only
                        continuation. See docs/archive/full-continuations-design-2026-12-19.md */
    const char *nocopy_why; /* escape-only: why the stack could not be copied at the
                               capture (a static string, or with CONT_NOCOPY_PRIM the
                               name of the C primitive in the way); NULL if unknown (#843) */
} Continuation;
#define CONT_NOCOPY_PRIM 1u   /* Hdr.flags: nocopy_why is a primitive's name */

/* Message queue (ring buffer, grown as needed) */
typedef struct {
    val_t  *msgs;
    size_t  head, tail, cap;
} MsgQueue;

/* Mailbox: per-actor message queue */
typedef struct Mailbox {
    Hdr            hdr;
    pthread_mutex_t mutex;
    pthread_cond_t  cond;
    MsgQueue        q;
} Mailbox;

/* Actor / Scheme process */
typedef struct Actor {
    Hdr             hdr;
    uint64_t        id;
    pthread_t       thread;
    struct Mailbox *mailbox;
    val_t           closure;  /* the actor's body closure */
    struct Actor   *parent;
    val_t           name;     /* symbol or #f */
    bool            alive;
    pthread_mutex_t lock;
    /* profiling counters — written by actor thread, readable from any thread */
    CURRY_ATOMIC uint64_t msgs_received;   /* total messages dequeued via receive */
    CURRY_ATOMIC uint64_t msgs_sent;       /* total messages sent by this actor   */
    CURRY_ATOMIC uint64_t ns_in_body;      /* nanoseconds spent running user code  */
    CURRY_ATOMIC uint32_t mailbox_depth;   /* current queue depth (snapshot)      */
    uint64_t         spawn_ns;        /* monotonic ns at spawn time           */
} Actor;

/* STM transactional variable */
typedef struct TVar {
    Hdr              hdr;
    val_t            value;     /* current committed value                */
    uint64_t         version;   /* global-clock version when last written */
    pthread_mutex_t  lock;      /* held only during commit                */
    pthread_cond_t   changed;   /* signalled after every successful write */
    int              n_waiters; /* count of threads blocked in retry      */
} TVar;

#define vis_tvar(v)   vis_type(v, T_TVAR)
#define as_tvar(v)    vunptr(TVar, v)

/* CSP buffered channel — ring buffer protected by one mutex + two condvars */
typedef struct Channel {
    Hdr             hdr;
    pthread_mutex_t lock;
    pthread_cond_t  not_full;   /* senders wait here when buf is full     */
    pthread_cond_t  not_empty;  /* receivers wait here when buf is empty  */
    val_t          *buf;        /* GC-managed ring buffer                 */
    uint32_t        head;
    uint32_t        tail;
    uint32_t        count;
    uint32_t        cap;        /* 0 = synchronous (rendezvous)           */
    bool            closed;
} Channel;

#define vis_channel(v)  vis_type(v, T_CHANNEL)
#define as_channel(v)   vunptr(Channel, v)

/* Spinor kinds — stored in Spinor.kind */
#define SPINOR_WEYL_L   0   /* left-handed Weyl ψ_α  (2 complex components) */
#define SPINOR_WEYL_R   1   /* right-handed Weyl ψ̄_α̇ (2 complex components) */
#define SPINOR_DIRAC    2   /* Dirac bispinor (ψ_L, ψ_R); 4 complex components */
#define SPINOR_MAJORANA 3   /* Majorana (self-conjugate Dirac); 4 complex components */

/* Spinor: complex spinor with proper SL(2,C) / Lorentz transform law.
 * Spinors are NOT tensors — the transform law is distinct and enforced by type.
 * Layout: Spinor header + 2*ncomp doubles (re0,im0, re1,im1, ...). */
typedef struct {
    Hdr     hdr;
    uint8_t kind;    /* SPINOR_WEYL_L / _R / SPINOR_DIRAC / SPINOR_MAJORANA */
    uint8_t ncomp;   /* 2 for Weyl, 4 for Dirac/Majorana */
    double  data[];  /* 2*ncomp doubles: re0,im0,re1,im1,... */
} Spinor;

#define vis_spinor(v)   vis_type(v, T_SPINOR)
#define as_spinor(v)    vunptr(Spinor, v)

/* Hash-based set (open addressing) */
#define SET_CMP_EQ     0  /* eq?     - pointer identity */
#define SET_CMP_EQV    1  /* eqv?    */
#define SET_CMP_EQUAL  2  /* equal?  - structural */

typedef struct {
    Hdr      hdr;
    uint32_t size;     /* live elements */
    uint32_t used;     /* live elements + tombstones; drives rehashing */
    uint32_t cap;
    val_t   *buckets;  /* V_UNDEF = empty, V_EOF = tombstone */
    int      cmp;
    uint32_t lock;     /* 0 = free, else the holder's token; see set.c */
} Set;

/* Hash table (same open-addressing scheme) */
typedef struct {
    Hdr      hdr;
    uint32_t size;     /* live entries */
    uint32_t used;     /* live entries + tombstones; drives rehashing */
    uint32_t cap;
    val_t   *keys;
    val_t   *vals;
    int      cmp;
    uint32_t lock;     /* 0 = free, else the holder's token; see set.c */
} Hashtable;

/* Record type descriptor (RTD)
 *
 * constructor/predicate/accessors/mutators are populated AFTER the RTD
 * itself is built (record_type_build_spec only constructs the RTD and
 * describes what bindings need creating -- the actual closures don't
 * exist until compiler.c/eval.c finish compiling/evaluating each one),
 * via %rtd-set-constructor!/%rtd-set-predicate!/%rtd-set-accessor!/
 * %rtd-set-mutator! (src/builtins.c) called once per binding right
 * after it's defined. All four are V_FALSE (constructor/predicate) or
 * per-slot V_FALSE (accessors/mutators -- accessors are always real
 * procedures once populated since every field has one; mutators are
 * V_FALSE for fields declared immutable) until then, and accessors/
 * mutators stay V_FALSE forever for an R6RS/R7RS record type built
 * with rtd_ref = V_FALSE (the tree-walker's eval.c path builds these
 * directly in C and populates all four eagerly instead -- see its own
 * S_DEFINE_RECORD_TYPE case). */
typedef struct {
    Hdr      hdr;
    val_t    name;        /* symbol */
    uint32_t nfields;
    val_t    constructor; /* procedure, or V_FALSE if not yet/never set */
    val_t    predicate;   /* procedure, or V_FALSE if not yet/never set */
    val_t   *accessors;   /* val_t[nfields], GC-visible heap array; NULL until allocated */
    val_t   *mutators;    /* val_t[nfields], V_FALSE per immutable field; NULL until allocated */
    val_t    parent;      /* parent RecordType (R6RS), or V_FALSE (#542) */
    uint32_t nparent;     /* the parent's nfields: this type's own fields start here */
    val_t    field_names[]; /* the parent's fields, then this type's own -- must stay last */
} RecordType;

/* Record instance */
typedef struct {
    Hdr        hdr;
    RecordType *rtd;
    val_t       fields[];
} Record;

/* Module */
typedef struct {
    Hdr              hdr;
    val_t            name;      /* symbol or list */
    struct EnvFrame *env;
    val_t            exports;   /* list of exported symbol names */
    bool             has_exports; /* true if an explicit (export ...) clause was
                                    * seen — false means "no export list", which
                                    * exports every binding (C modules, plain
                                    * .scm files loaded without define-library) */
    void            *dl_handle; /* dlopen handle for C modules, NULL otherwise */
    /* Library caches (modules.c, expander piece 4): where the module came
     * from, for code that imports it while a library file is compiled.
     * MOD_ORIGIN_FILE: a library file; scc_deps, the files its definition
     * depended on (scc.h's SccDepSet). MOD_ORIGIN_PENDING: a library file
     * still loading (owner, its modules.c record). file: the file's real path. MOD_ORIGIN_OTHER: defined
     * by a program, eval or the REPL, or by a file whose dependencies are not
     * known: an importer's cache cannot be checked against it. 0: built in,
     * or a C module. */
    uint8_t          origin;
    void            *scc_deps;
    void            *owner;
    char            *file;      /* MOD_ORIGIN_FILE: the real path of its file (malloc'd) */
} Module;

enum { MOD_ORIGIN_BUILTIN = 0, MOD_ORIGIN_FILE, MOD_ORIGIN_PENDING, MOD_ORIGIN_OTHER };

/* Environment frame — also the T_ENV heap object.
 * Small frames (< FRAME_HASH_THRESHOLD) use linear scan.
 * Large frames build a parallel open-addressing hash index for O(1) lookup.
 * The frame IS the GC-managed env value; no separate Env wrapper is needed. */
#define FRAME_HASH_THRESHOLD 16
/* hdr.flags bit of an EnvFrame: a sealed environment is one that (environment ...),
 * (null-environment 5) or (scheme-report-environment 5) made. What it holds was
 * fixed when it was made, so it refuses import and define-library: with them,
 * code evaluated in it could import (scheme repl) and reach the global
 * environment through interaction-environment (#787). */
#define ENV_SEALED 1u
/* Per-binding flags of an EnvFrame (EnvFrame.bflags). BF_SHARED: the binding's
 * cell belongs to another environment (an import, or a core binding): this
 * frame sees it but does not own it. A define of the name makes a new cell here
 * and leaves the exporter's alone (closed-units note, C1); assigning it is an
 * error (C3). */
#define BF_SHARED 1u
typedef struct EnvFrame {
    Hdr              hdr;    /* type = T_ENV; must be first */
    uint32_t         size;
    uint32_t         cap;
    val_t           *syms;
    val_t           *vals;   /* the val_t of each name's Cell pointer (see env.c) */
    uint8_t         *bflags; /* BF_* flags of each binding, parallel to syms and vals */
    struct EnvFrame *parent;
    uint32_t        *hidx;   /* hash index: hcap slots → index in syms/vals, or UINT32_MAX */
    uint32_t         hcap;   /* power-of-2; 0 = no hash */
    uint32_t         version; /* bumped on frame_grow, used to invalidate glob caches */
    void            *xscope;  /* the new expander's scope for this environment
                                 (src/expand/expand.c, env_scope); NULL until
                                 first needed. Kept here, not in a table, so
                                 that it dies with the environment. */
    val_t            hidden_forms; /* #557: the form names a top-level definition
                                 here took over (compiler.c), a list of
                                 symbols; 0 or V_NIL if none. Kept here so
                                 that it dies with the environment. */
} EnvFrame;

/* A global binding (closed-units note, section 3.1): one value in an object
 * of its own. The collector does not move objects, so the address of `value`
 * is good for as long as the cell is reachable (the collector counts a
 * pointer into the middle of an object as a reference to it), and a frame
 * that grows moves only its arrays of cell pointers. A frame binds each of
 * its names to one cell. hdr.flags is for the cell's properties (immutable,
 * known) in later pieces; it is 0 for now. */
typedef struct {
    Hdr   hdr;    /* type = T_CELL; must be first */
    val_t value;  /* V_UNDEF until the binding is assigned */
} Cell;

/* Multiple return values */
typedef struct {
    Hdr      hdr;
    uint32_t count;
    val_t    vals[];
} Values;

/* Syntax transformer (syntax-rules / explicit renaming) */
typedef struct {
    Hdr   hdr;
    val_t transformer;  /* closure: (transformer form use-env def-env) */
    val_t xb;           /* the new expander's binding for it, made when first
                           needed (expand.c); 0 until then */
} Syntax;

/* Error object (R7RS error-object?) */
typedef struct {
    Hdr   hdr;
    val_t message;   /* string */
    val_t irritants; /* list */
    val_t kind;      /* symbol: error | file-error | read-error */
    val_t backtrace; /* list of (name file line) frames, innermost first;
                         V_NIL if captured outside the VM or unavailable */
    val_t code;      /* stable machine-legible symbol (e.g. 'wrong-type-argument),
                         or V_FALSE for the (still large) majority of call sites
                         not yet assigned one — see docs/reference/error-codes.md */
} ErrorObj;

/* CL-style condition object */
typedef struct {
    Hdr   hdr;
    val_t type_sym;  /* symbol naming the condition type */
    val_t fields;    /* alist of (field-name . value) pairs */
    val_t message;   /* string or #f */
} Condition;

#define vis_condition(v)  vis_type(v, T_CONDITION)
#define as_condition(v)   vunptr(Condition, v)

/* Named restart */
typedef struct {
    Hdr   hdr;
    val_t name;        /* symbol */
    val_t description; /* string */
    val_t thunk;       /* 0-arg procedure */
} Restart;

#define vis_restart(v)  vis_type(v, T_RESTART)
#define as_restart(v)   vunptr(Restart, v)

/* Opaque C pointer — wraps a void* for passing to/from foreign functions */
typedef struct { Hdr hdr; void *ptr; } CPtr;
#define vis_cptr(v)      vis_type(v, T_CPTR)
#define as_cptr(v)       vunptr(CPtr, v)

/* Loaded shared library (dlopen handle) */
typedef struct { Hdr hdr; void *handle; val_t path; } ForeignLib;
#define vis_foreignlib(v) vis_type(v, T_FOREIGN_LIB)
#define as_foreignlib(v)  vunptr(ForeignLib, v)

/* Foreign function descriptor.
 * cif, cif_atypes, arg_tags and name are GC memory. arg_tags is a copy of the
 * caller's list, which the caller can change later (#897).
 *
 * variadic: when true, `nargs`/`arg_tags`/cif_atypes describe only the
 * FIXED leading parameters (e.g. printf's format string). `cif` is the
 * cif for calling with zero variadic arguments (the nfixed==ntotal case,
 * valid on its own per libffi's ffi_prep_cif_var docs); a call that
 * supplies variadic arguments builds its own throwaway cif on the C
 * stack each time (see ffi_call_fn_variadic in ffi.c) because libffi
 * variadic cifs are shaped by each individual call's actual argument
 * types/count, not knowable in advance the way a fixed signature is. */
typedef struct {
    Hdr     hdr;
    void   *fn;          /* resolved symbol address                 */
    void   *cif;         /* ffi_cif* — opaque to non-FFI code       */
    void   *cif_atypes;  /* ffi_type** array — kept for GC scanning */
    val_t  *arg_tags;    /* nargs type tags                         */
    val_t   ret_tag;     /* return type symbol                      */
    int     nargs;
    bool    variadic;    /* true: nargs/arg_tags cover the fixed prefix only */
    char   *name;        /* C function name (for diagnostics)       */
} ForeignFn;
#define vis_foreignfn(v) vis_type(v, T_FOREIGN_FN)
#define as_foreignfn(v)  vunptr(ForeignFn, v)

/* Foreign callback: a Scheme procedure exposed to C as a real, callable
 * function pointer (a libffi closure/trampoline), for handing to a C
 * function that expects a callback (comparators, event handlers, ...).
 * `closure`/`code` are what ffi_closure_alloc/ffi_prep_closure_loc give
 * back — `code` is the executable address to hand to C as the function
 * pointer, `closure` is the (possibly different, W^X-split) writable
 * handle libffi itself needs to free it later. `cif`/`cif_atypes`
 * describe the CALLBACK'S OWN signature (what C calls it with), built
 * once via a plain ffi_prep_cif (fixed-arity only — no variadic
 * callbacks; see ffi_make_callback in ffi.c). `arg_tags` is a copy, as in
 * ForeignFn.
 *
 * Lifetime is the caller's responsibility, not GC's: freed only via an
 * explicit %ffi-callback-free!, never a finalizer -- a C library that
 * still holds this callback's function pointer could invoke it at any
 * time until told otherwise, and a GC finalizer has no way to know
 * whether that's still true. `freed` guards against a double
 * ffi_closure_free.
 *
 * CURRY_NEW is an ORDINARY COLLECTIBLE allocation (gc_alloc is
 * GC_MALLOC; see gc.h). It does NOT make this struct immortal, and nothing
 * outside curry's own GC-managed heap keeps a bare C function pointer
 * (the only thing handed to the C library) reachable from Boehm's
 * perspective. `gc_root_slot` closes that gap explicitly: it points at a
 * GC_MALLOC_UNCOLLECTABLE val_t (allocated and registered via
 * gc_register_root_val in ffi_make_callback, only once
 * ffi_prep_closure_loc has actually succeeded) holding this object's own
 * vptr — Boehm scans GC_MALLOC_UNCOLLECTABLE memory but never collects
 * it, so as long as that registration stands, this struct is reachable
 * regardless of whether anything on the Scheme side still references it.
 * ffi_callback_free unregisters and frees this slot as part of freeing
 * the callback, at which point the object becomes ordinary
 * GC-reachability-governed memory again (harmless, since nothing should
 * still be calling through a freed closure's code pointer anyway). NULL
 * until that registration happens. */
typedef struct {
    Hdr     hdr;
    void   *closure;     /* ffi_closure* — the writable handle to free later */
    void   *code;        /* executable address — this IS the C function pointer */
    void   *cif;         /* ffi_cif* — the callback's own signature */
    void   *cif_atypes;  /* ffi_type** array — kept for GC scanning */
    val_t   proc;        /* the Scheme procedure invoked on each call */
    val_t  *arg_tags;    /* nargs type tags — for unmarshaling C's args */
    val_t   ret_tag;     /* return type symbol — for marshaling the return value */
    int     nargs;
    bool    freed;
    void   *gc_root_slot; /* val_t* — see doc comment above */
} ForeignCallback;
#define vis_foreigncallback(v) vis_type(v, T_FOREIGN_CALLBACK)
#define as_foreigncallback(v)  vunptr(ForeignCallback, v)

/* FFI struct type descriptor: describes a flat (non-nested — no field may
 * itself be a struct type, v1 scope limit, see ffi_make_struct_type in
 * ffi.c) C struct's layout, so it can be used as a define-foreign
 * argument or return type for passing/receiving a struct BY VALUE.
 *
 * `ffi_type_ptr` is a real libffi struct ffi_type (type == FFI_TYPE_STRUCT,
 * ->elements a NULL-terminated array of each field's scalar ffi_type*,
 * ->size/->alignment computed by libffi itself, not hand-rolled --
 * platform struct padding/alignment rules are exactly the kind of thing
 * worth never re-deriving by hand). `elements` is the array
 * that `ffi_type_ptr->elements` points to. All of it is GC memory, and a
 * ForeignFn that uses this type keeps it alive through its own tags. `offsets[i]` is field
 * i's byte offset within an instance, from ffi_get_struct_offsets --
 * again libffi's own computation, not hand-rolled.
 *
 * A struct INSTANCE is a plain bytevector of `size` bytes (T_BYTEVECTOR,
 * not a new heap type) -- consistent with how (curry ffi) already treats
 * raw buffers elsewhere (with-pinned-bytevector, %ffi-peek-bytes); this
 * descriptor is only the reusable layout/type metadata, looked up once
 * per field access rather than duplicated per instance. */
typedef struct {
    Hdr     hdr;
    void   *ffi_type_ptr;  /* ffi_type* — FFI_TYPE_STRUCT, ->elements below */
    void   *elements;      /* ffi_type** array — backs ffi_type_ptr->elements */
    void   *offsets;       /* size_t* array, one per field */
    val_t  *field_tags;    /* nfields type tags, in order (a copy, #897) */
    val_t  *field_names;   /* nfields field-name symbols (a copy),
                             * or NULL if this struct type wasn't given names --
                             * ffi-struct-ref/-set! then only accept an integer
                             * index, not a symbol. Lets a named field be looked
                             * up by name entirely at runtime (ffi_struct_ref/
                             * ffi_struct_set in ffi.c), so define-c-struct
                             * (ffi.scm) never needs to synthesize new
                             * identifiers like "point-x" from "point" and "x"
                             * -- something a hygienic syntax-rules macro can't
                             * do at all without a non-hygienic escape hatch
                             * this codebase doesn't have. */
    int     nfields;
    size_t  size;          /* struct's total byte size (== ffi_type_ptr->size) */
} FfiStructType;
#define vis_ffistructtype(v) vis_type(v, T_FFI_STRUCT_TYPE)
#define as_ffistructtype(v)  vunptr(FfiStructType, v)

/* Promise (delay / delay-force) */
#define PROMISE_LAZY   0  /* not yet forced */
#define PROMISE_FORCED 1  /* already forced */
typedef struct {
    Hdr   hdr;
    int   state;   /* PROMISE_LAZY | PROMISE_FORCED */
    val_t val;     /* thunk or forced value */
} Promise;

/* Dynamic parameter (make-parameter). hdr.flags of the three standard-port
 * parameters (current-input-port, current-output-port, current-error-port)
 * says which one it is: with no binding they read the PORT_STD* global, not
 * init, so a module that redirects that global (the Jupyter kernel) still
 * works (#797). */
#define PARAM_PORT_IN  1u
#define PARAM_PORT_OUT 2u
#define PARAM_PORT_ERR 3u
typedef struct {
    Hdr   hdr;
    val_t init;
    val_t converter; /* #f or a procedure */
} Parameter;

/* Symbolic variable — an unknown in a symbolic expression */
typedef struct {
    Hdr   hdr;
    val_t name;   /* a symbol */
} SymVar;

/* Symbolic compound expression: (op arg0 arg1 ...) */
typedef struct {
    Hdr      hdr;
    val_t    op;       /* a symbol: "+", "*", "expt", "sin", ... */
    uint32_t nargs;
    /* Issue #195 (per-operator/per-variable scoped memoization, superseding
     * #140's single global generation counter): op_deps/var_deps are
     * membership bitmasks into symbolic.c's op_generation_table (256 slots,
     * 4 words) and var_generation_table (128 slots, 2 words) -- one bit per
     * slot, the last slot of each table reserved as a safe "overflow"
     * catch-all (see symbolic.c). max_gen is the max, AT THE TIME this node
     * was cached, of every tracked slot's generation counter (all counters
     * are monotonic, so a single scalar max suffices for a sound validity
     * check -- see sx_simplify's cache-hit path). 0 means "never cached"
     * (sx_make_expr zero-initializes everything, and every real generation
     * value starts at 1 and skips 0 on wraparound, matching #140's
     * convention, so 0 can never collide with a genuine cached value).
     * Replaces #137/#140's single simplify_gen field + global
     * g_sx_simplify_generation counter -- see symbolic.c's long comment
     * above sx_simplify_impl for the full history and rationale. */
    uint64_t op_deps[4];
    uint64_t var_deps[2];
    uint64_t max_gen;
    val_t    args[];   /* flex array of sub-expressions */
} SymExpr;

/* Symbolic function object: an unknown function f(x,y,...) whose ∂ produces derivative sym-fns */
typedef struct {
    Hdr   hdr;
    val_t name;    /* interned symbol — 'u, 'f, etc. */
    val_t params;  /* Scheme list of sym-vars (natural variables); V_NIL if none */
    val_t parent;  /* parent T_SYMFN if this is a derivative of another; V_FALSE otherwise */
    val_t d_param; /* sym-var this was differentiated w.r.t. (element of parent's params); V_FALSE */
} SymFn;

/* Tuple: up (contravariant) or down (covariant) ordered collection.
 * Componentwise addition/negation; (down u) · (up v) = Σ uᵢvᵢ (contraction). */
typedef struct {
    Hdr      hdr;    /* type = T_UP or T_DOWN */
    uint32_t len;
    val_t    data[]; /* len components */
} Tuple;

/* Quantum superposition: Σᵢ αᵢ|vᵢ⟩
 * data layout: amp0, val0, amp1, val1, ... (2n entries) */
typedef struct {
    Hdr   hdr;
    int   n;         /* number of basis states */
    val_t data[];    /* 2n entries: amplitude, value alternating */
} Quantum;

/* Multivector in Cl(p,q,r): 2^n double components (n = p+q+r, max 8).
 * Blades indexed by bitmap: bit k set → basis vector e_{k+1} present.
 * Storage is GC-atomic (doubles only, no pointer fields). */
typedef struct {
    Hdr      hdr;
    uint8_t  p, q, r;   /* metric signature */
    uint8_t  n;          /* p+q+r */
    uint32_t dim;        /* 2^n */
    double   c[];        /* dim components, c[blade_bitmap] */
} Multivector;

/* Surreal number in Hahn-series form: Σᵢ cᵢ·ωᵉⁱ
 * Terms are stored in DESCENDING order of exponent.
 * Exponents and coefficients are val_t numbers (typically rational).
 * data layout: exp0, coeff0, exp1, coeff1, ... (2*nterms entries) */
typedef struct {
    Hdr   hdr;
    int   nterms;
    val_t data[];    /* 2*nterms entries: exp, coeff alternating */
} Surreal;

/* Traced procedure — wraps a procedure with enter/exit printing */
typedef struct {
    Hdr   hdr;
    val_t proc;   /* the wrapped procedure */
    val_t name;   /* symbol name, or V_FALSE */
} Traced;

/* Matrix: a 2D array of doubles stored in row-major order.
 * GC-atomic (no interior val_t pointers). */
typedef struct {
    Hdr      hdr;
    uint32_t rows;
    uint32_t cols;
    double   data[];   /* rows*cols elements, row-major */
} Matrix;

/* Tensor: an N-dimensional array of doubles stored in row-major order.
 * Layout: Tensor header, dims[ndim] uint32_t, four bytes of padding if ndim is
 * odd (so that the doubles are aligned, #751), then data[size] double. Get the
 * data with tensor_data() and the allocation size with tensor_bytes().
 * GC-atomic (no interior val_t pointers). */
typedef struct {
    Hdr      hdr;
    uint32_t ndim;     /* number of dimensions */
    uint32_t size;     /* total element count = product of dims */
    uint32_t dims[];   /* ndim dimension sizes; see above for the doubles */
} Tensor;

#ifdef __cplusplus   /* the LLVM sources include this header too */
static_assert(sizeof(Tensor) % alignof(double) == 0, "Tensor data would be misaligned");
#else
_Static_assert(sizeof(Tensor) % _Alignof(double) == 0, "Tensor data would be misaligned");
#endif

/* The bytes before the doubles. */
static inline size_t tensor_data_offset(uint32_t ndim) {
    return sizeof(Tensor) + ((size_t)ndim + (ndim & 1)) * sizeof(uint32_t);
}
static inline size_t tensor_bytes(uint32_t ndim, uint32_t size) {
    return tensor_data_offset(ndim) + (size_t)size * sizeof(double);
}
static inline double *tensor_data(Tensor *t) {
    return (double *)((char *)t + tensor_data_offset(t->ndim));
}

/* ---- From a pointer to a value ----
 * vptr tags by the pointer's static type: Pair *, Flonum * and
 * BcClosure * get their tag, anything else (an object with a header)
 * none. A pair or flonum must therefore never reach vptr as void * or
 * Hdr *; Debug builds check the segment kind there, and vtype checks for
 * an untagged bytecode closure. */
typedef struct BcClosure BcClosure;     /* vm.h */
CURRY_C_DECL bool gc_is_headerless(const void *p);  /* gc/own_heap.c: a pair or flonum segment */
#ifndef NDEBUG
CURRY_C_DECL void curry_bad_vptr(const void *p);    /* builtins.c; aborts */
#endif
static inline val_t vptr_pair(const Pair *p)       { return (val_t)(uintptr_t)p + VPTAG_PAIR; }
static inline val_t vptr_flo(const Flonum *p)      { return (val_t)(uintptr_t)p + VPTAG_FLO; }
static inline val_t vptr_bcclo(const BcClosure *p) { return (val_t)(uintptr_t)p + VPTAG_BCC; }
static inline val_t vptr_hdr(const void *p) {
#ifndef NDEBUG
    if (p && gc_is_headerless(p)) curry_bad_vptr(p);
#endif
    return (val_t)(uintptr_t)p;
}
#undef vptr
#ifdef __cplusplus
/* Overloads cannot have C linkage, and some C++ files include this header
 * inside extern "C". */
extern "C++" {
static inline val_t curry_vptr(const Pair *p)      { return vptr_pair(p); }
static inline val_t curry_vptr(const Flonum *p)    { return vptr_flo(p); }
static inline val_t curry_vptr(const BcClosure *p) { return vptr_bcclo(p); }
static inline val_t curry_vptr(const void *p)      { return vptr_hdr(p); }
}
#define vptr(p) curry_vptr(p)
#else
#define vptr(p) _Generic((p),                                   \
    Pair *: vptr_pair,           const Pair *: vptr_pair,       \
    Flonum *: vptr_flo,          const Flonum *: vptr_flo,      \
    BcClosure *: vptr_bcclo,     const BcClosure *: vptr_bcclo, \
    default: vptr_hdr)(p)
#endif

/* ---- From a value to a pointer ----
 * The tagged kinds subtract their tag, which folds into the load's offset.
 * Functions rather than macros, so that passing a pointer by mistake is
 * diagnosed (an error in clang and gcc 14 or later, a -Wint-conversion
 * warning in older gcc) rather than silent pointer arithmetic. */
static inline Pair   *as_pair(val_t v) { return (Pair *)(uintptr_t)(v - VPTAG_PAIR); }
static inline Flonum *as_flo(val_t v)  { return (Flonum *)(uintptr_t)(v - VPTAG_FLO); }

/* ---- Convenience casts ---- */
#define as_vec(v)     vunptr(Vector,     v)
#define as_str(v)     vunptr(String,     v)
#define as_sym(v)     vunptr(Symbol,     v)
#define as_big(v)     vunptr(Bignum,     v)
#define as_rat(v)     vunptr(Rational,   v)
#define as_cpx(v)     vunptr(Complex,    v)
#define as_quat(v)    vunptr(Quaternion, v)
#define as_oct(v)     vunptr(Octonion,   v)
#define as_f64v(v)    vunptr(F64Vec,     v)
#define as_typedvec(v) vunptr(TypedVec,  v)
#define as_bytes(v)   vunptr(Bytevector, v)
#define as_port(v)    vunptr(Port,       v)
#define as_clos(v)    vunptr(Closure,    v)
#define as_prim(v)    vunptr(Primitive,  v)
#define as_cont(v)    vunptr(Continuation, v)
#define as_jitclos(v) vunptr(JitClosure, v)
#define as_actor(v)   vunptr(Actor,      v)
#define as_mbox(v)    vunptr(Mailbox,    v)
#define as_set(v)     vunptr(Set,        v)
#define as_hash(v)    vunptr(Hashtable,  v)
#define as_rtd(v)     vunptr(RecordType, v)
#define as_rec(v)     vunptr(Record,     v)
#define as_module(v)  vunptr(Module,     v)
#define as_env(v)     vunptr(EnvFrame,   v)
#define as_cell(v)    vunptr(Cell,       v)
#define as_vals(v)    vunptr(Values,     v)
#define as_syntax(v)  vunptr(Syntax,     v)
#define as_err(v)     vunptr(ErrorObj,   v)
#define as_promise(v) vunptr(Promise,    v)
#define as_param(v)   vunptr(Parameter,  v)
#define as_symvar(v)  vunptr(SymVar,      v)
#define as_symexpr(v) vunptr(SymExpr,     v)
#define as_symfn(v)   vunptr(SymFn,       v)
#define as_tuple(v)   vunptr(Tuple,       v)
#define as_quantum(v) vunptr(Quantum,     v)
#define as_surreal(v) vunptr(Surreal,     v)
#define as_mv(v)      vunptr(Multivector, v)
#define as_traced(v)  vunptr(Traced,      v)
#define as_matrix(v)  vunptr(Matrix,      v)
#define as_tensor(v)  vunptr(Tensor,      v)

/* Pair accessors */
#define vcar(v)       (as_pair(v)->car)
#define vcdr(v)       (as_pair(v)->cdr)
#define vcaar(v)      vcar(vcar(v))
#define vcadr(v)      vcar(vcdr(v))
#define vcdar(v)      vcdr(vcar(v))
#define vcddr(v)      vcdr(vcdr(v))
#define vcaddr(v)     vcar(vcddr(v))
#define vcadddr(v)    vcar(vcdr(vcddr(v)))

/* Flonum value shorthand */
#define vfloat(v)     (as_flo(v)->value)

#endif /* CURRY_OBJECT_H */
