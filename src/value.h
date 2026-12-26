#ifndef CURRY_VALUE_H
#define CURRY_VALUE_H

/*
 * Core value representation for Curry Scheme.
 *
 * A val_t is a 64-bit tagged integer encoding either an immediate value or a
 * pointer to a GC-managed heap object.  The low 2 bits are the tag:
 *
 *   00  heap pointer  (object is 8-byte aligned; low 3 bits are zero)
 *   01  fixnum        (62-bit signed integer; value = (intptr_t)v >> 2)
 *   10  character     (Unicode codepoint; value = v >> 8)
 *   11  immediate     (#f, #t, '(), void, eof, ...)
 *
 * R7RS truth: everything except #f is truthy.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

/* _Thread_local is a C11 keyword, not a C++ one -- g++ (confirmed on
 * Raspberry Pi / Linaro ARM GCC) rejects it outright with "does not name a
 * type", unlike Clang, which accepts it in C++ mode too as a compatibility
 * extension (why this never surfaced building on macOS). The LLVM JIT
 * backend's .cpp files (under src/llvm) are C++ and transitively include every header
 * below that declares thread-local externs (vm.h, gc.h, eval.h, actors.h,
 * compiler_internal.h, reader.h, mpfr_num.h, workpool.h), so this macro
 * belongs in value.h -- the one header all of them already include -- not
 * duplicated ad hoc in each one. */
#ifdef __cplusplus
#define CURRY_THREAD_LOCAL thread_local
#else
#define CURRY_THREAD_LOCAL _Thread_local
#endif

typedef uintptr_t val_t;

/* ---- Tag constants ---- */
#define VTAG_MASK  ((val_t)0x3)
#define VTAG_PTR   ((val_t)0x0)
#define VTAG_FIX   ((val_t)0x1)
#define VTAG_CHR   ((val_t)0x2)
#define VTAG_IMM   ((val_t)0x3)

/* ---- Immediate sentinels (all have VTAG_IMM in low 2 bits) ---- */
#define V_FALSE  ((val_t)0x03)   /* #f              */
#define V_TRUE   ((val_t)0x07)   /* #t              */
#define V_NIL    ((val_t)0x0B)   /* '() empty list  */
#define V_VOID   ((val_t)0x0F)   /* unspecified     */
#define V_EOF    ((val_t)0x13)   /* eof-object      */
#define V_UNDEF  ((val_t)0x17)   /* unassigned slot */

/* ---- Tag extraction ---- */
#define vtag(v)         ((v) & VTAG_MASK)
#define vis_ptr(v)      (vtag(v) == VTAG_PTR && (v) != 0)
#define vis_fixnum(v)   (vtag(v) == VTAG_FIX)
#define vis_char(v)     (vtag(v) == VTAG_CHR)
#define vis_imm(v)      (vtag(v) == VTAG_IMM)

/* ---- Boolean ---- */
#define vis_bool(v)     ((v) == V_TRUE || (v) == V_FALSE)
#define vis_false(v)    ((v) == V_FALSE)
#define vis_true(v)     ((v) != V_FALSE)
#define vbool(b)        ((b) ? V_TRUE : V_FALSE)

/* ---- Other immediates ---- */
#define vis_nil(v)      ((v) == V_NIL)
#define vis_void(v)     ((v) == V_VOID)
#define vis_eof(v)      ((v) == V_EOF)

/* ---- Fixnum ---- */
#define vfix(n)         (((val_t)((uintptr_t)(intptr_t)(n) << 2)) | VTAG_FIX)
#define vunfix(v)       ((intptr_t)(v) >> 2)
/* vfix/vunfix shift by 2 (the 2-bit tag), leaving 62 value bits — a signed
 * 62-bit range is [-2^61, 2^61-1]. UINTPTR_MAX >> 3 gives exactly 2^61-1
 * (removing 3 bits from a 64-bit unsigned max yields a 61-bit unsigned
 * max). The previous `(UINTPTR_MAX >> 3) >> 1` shifted one bit too many,
 * halving the documented/usable fixnum range to 2^60-1 — every value in
 * [2^60, 2^61-1] was promoted to a bignum one range earlier than it
 * needed to be. No call site depended on the narrower range (the sole
 * user, numeric.c's overflow check, just compares against whatever this
 * expands to), so widening it back to the correct value is a pure fix. */
#define FIXNUM_MAX      ((intptr_t)(UINTPTR_MAX >> 3))
#define FIXNUM_MIN      (-FIXNUM_MAX - 1)
#define in_fixnum_range(n) ((intptr_t)(n) >= FIXNUM_MIN && (intptr_t)(n) <= FIXNUM_MAX)

/* ---- Character ---- */
#define vchr(c)         (((val_t)(uint32_t)(c) << 8) | VTAG_CHR)
#define vunchr(v)       ((uint32_t)((v) >> 8))

/* ---- Heap pointer ----
 * Every heap object is 16-byte aligned, so a heap value has low two bits
 * 00 (VTAG_PTR) and bits 2-3 free. They say what the object is
 * (docs/thoughts/value-layout-2026-12-27.md, L1 = A):
 *   0000  an object with a header (Hdr): vtype() reads its type
 *   0100  a pair, with no header: 16 bytes, car and cdr
 *   1000  a flonum, with no header: the double
 *   1100  a bytecode closure (header kept), so a call needs no load to
 *         tell it from other procedures
 * The value of a tagged object is its address plus the tag; a constant
 * offset folds into the load, so vcar is still one load. */
#define VPTAG_MASK      ((val_t)0xF)
#define VPTAG_HDR       ((val_t)0x0)
#define VPTAG_PAIR      ((val_t)0x4)
#define VPTAG_FLO       ((val_t)0x8)
#define VPTAG_BCC       ((val_t)0xC)
#define vptag(v)        ((v) & VPTAG_MASK)
#define vis_hdrptr(v)   (vptag(v) == VPTAG_HDR && (v) != 0)

/* vptr: from a pointer to an object with a header. object.h replaces this
 * with a version that also tags pairs, flonums and bytecode closures by
 * the pointer's type; a file that sees only value.h cannot name those. */
#define vptr(p)         ((val_t)(uintptr_t)(p))
/* vunptr: from a value to a pointer to an object with a header. Use
 * as_pair, as_flo and as_bcclosure for the tagged kinds. */
#define vunptr(T, v)    ((T *)(uintptr_t)(v))

#endif /* CURRY_VALUE_H */
