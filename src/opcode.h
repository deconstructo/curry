#ifndef CURRY_OPCODE_H
#define CURRY_OPCODE_H

/*
 * Curry VM — stack-based bytecode instruction set
 *
 * Operand conventions:
 *   A  = uint8_t  immediate index (0–255)
 *   B  = uint16_t immediate index (0–65535, encoded as two bytes)
 *   All multi-byte operands are little-endian.
 *
 * Stack discipline:
 *   Instructions pop their inputs and push their result.
 *   The stack holds val_t values (same tagged union as the rest of Curry).
 */

typedef enum {
    /* ── Constants ──────────────────────────────────────────────────── */
    OP_CONST,       /* A: push constants[A]                             */
    OP_CONST_W,     /* B: push constants[B]  (wide, 2-byte index)       */
    OP_TRUE,        /* push #t                                           */
    OP_FALSE,       /* push #f                                           */
    OP_NIL,         /* push '()                                          */
    OP_VOID,        /* push void                                         */

    /* ── Local variables (current call frame) ───────────────────────── */
    OP_LOAD_LOCAL,  /* A: push frame->locals[A]                         */
    OP_STORE_LOCAL, /* A: frame->locals[A] = pop()  (value stays)       */

    /* ── Global variables ───────────────────────────────────────────── */
    OP_LOAD_GLOBAL, /* A: push global binding for constants[A] (symbol) */
    OP_STORE_GLOBAL,/* A: set global binding for constants[A] = pop()   */
    OP_DEF_GLOBAL,  /* A: define global constants[A] = pop()            */
    OP_DEFINED_GLOBAL, /* A: push #t if constants[A] (symbol) is bound in
                            TARGET_ENV, #f otherwise -- the non-raising
                            counterpart to OP_LOAD_GLOBAL, backing
                            (defined? sym) for a symbol that isn't a
                            compile-time-resolvable local/upvalue (see
                            compile_defined_p, compiler.c). No inline
                            cache: unlike OP_LOAD_GLOBAL this isn't a
                            hot-path lookup, and caching a *miss* would
                            need its own invalidation story (a global
                            that's *since become* bound), not worth it
                            for what's normally an occasional feature-
                            detection check.                          */

    /* ── Closure captures ────────────────────────────────────────────── */
    OP_LOAD_UP,     /* A: push current closure's captured value A        */

    /* ── Stack manipulation ─────────────────────────────────────────── */
    OP_POP,         /* discard top of stack                              */
    OP_DUP,         /* duplicate top of stack                            */
    OP_SWAP,        /* swap top two stack values                         */
    OP_SLIDE,       /* A: move TOS past A items below it (scope cleanup) */

    /* ── Arithmetic (numeric tower, same semantics as num_add etc.) ───
     * Tier 2.5 step 2 (open-coding, extended from car/cdr/cons/pair?/
     * null? -- see THAT group's own comment further down for the shared
     * redefinition-safety design this reuses exactly). OP_ADD/OP_SUB/
     * OP_MUL/OP_NUMEQ/OP_LT/OP_LE/OP_GT/OP_GE each take one operand (A =
     * const-pool index of the callee symbol, same convention) and are
     * only ever emitted for the exact 2-argument call shape (`(+ a b)`,
     * never `(+ a b c)` or `(+)` or `(+ a)` -- see compiler.c's own
     * emission-site comment for why). On a match, calls the REAL
     * primitive (prim_add/prim_num_lt/etc., builtins.h) directly, NOT
     * this opcode's own separate fixnum-fast-path body below (kept
     * unchanged, still genuinely dead code, deliberately NOT reused here
     * -- found while landing this: prim_num_lt/le/gt/ge's own 2-arg case
     * dispatches to sx_lt/sx_le/sx_gt/sx_ge for a symbolic (CAS) operand,
     * which the fixnum-or-else-num_lt logic below does not replicate at
     * all -- reusing it would have silently done the wrong thing for an
     * open-coded `(< x 5)` where `x` is a sym-var). OP_DIV/OP_NEG/
     * OP_ABS/OP_EXPT and OP_EQ are all still genuinely unemitted dead
     * code, untouched by this landing. */
    OP_ADD,         /* A: see above -- push (+ a b) if global(A) is really the + primitive, else a real call */
    OP_SUB,         /* A: see above -- push (- a b) if global(A) is really the - primitive, else a real call */
    OP_MUL,         /* A: see above -- push (* a b) if global(A) is really the * primitive, else a real call */
    OP_DIV,         /* push num_div(a, b)                                */
    OP_NEG,         /* push num_neg(pop())                               */
    OP_ABS,         /* push num_abs(pop())                               */
    OP_EXPT,        /* push num_expt(a, b)                               */

    /* ── Comparison ─────────────────────────────────────────────────── */
    OP_EQ,          /* push num_eq(a,b)  → #t/#f                        */
    OP_LT,          /* A: see arithmetic group's own comment -- push (< a b) if global(A) is really the < primitive, else a real call */
    OP_LE,          /* A: see arithmetic group's own comment -- push (<= a b) if global(A) is really the <= primitive, else a real call */
    OP_GT,          /* A: see arithmetic group's own comment -- push (> a b) if global(A) is really the > primitive, else a real call */
    OP_GE,          /* A: see arithmetic group's own comment -- push (>= a b) if global(A) is really the >= primitive, else a real call */
    OP_NUMEQ,       /* A: see arithmetic group's own comment -- push (= a b) if global(A) is really the = primitive, else a real call */

    /* ── Identity / equivalence ─────────────────────────────────────── */
    OP_EQV,         /* push scm_eqv(a,b)                                */
    OP_EQUAL,       /* push scm_equal(a,b)                              */
    OP_NOT,         /* push (not pop())                                  */

    /* ── Pairs / lists ──────────────────────────────────────────────── */
    /* Tier 2.5 step 1 (open-coding, docs/archive/performance-chez-kaappi.md
     * §5): A = const-pool index of the symbol ('car/'cdr/'cons/'pair?/
     * 'null?, same convention OP_CALL_GLOBAL's own `ci` operand uses --
     * looked up via the same glob_cache infrastructure, load_global_cached,
     * vm.c). Each of these is an ordinary, user-redefinable global binding
     * (`(define car ...)` is legal R7RS) -- unlike a truly sealed VM
     * primitive, every one of these opcodes must re-verify at every
     * execution that the symbol's CURRENT binding is still the real
     * primitive before taking the fast path, comparing against the
     * matching prim_*'s actual C function pointer (builtins.h), not any
     * value captured at compile time (compiler.c's own emission-site
     * comment explains why a compile-time-captured snapshot is actually
     * unsafe here, not just unnecessary). On a mismatch (redefined since
     * compile time) each falls back to an ordinary call against whatever's
     * bound now. Never emitted for any OTHER opcode shape -- these were
     * previously defined but completely unemitted dead code (verified:
     * zero compiler call sites), safely repurposed here since nothing
     * depended on the old 0-operand "always unchecked, never verified"
     * contract their comments used to describe. */
    OP_CONS,        /* A: see above -- push cons(a,b) if global(A) is really the cons primitive, else a real call */
    OP_CAR,         /* A: see above -- push car of TOS if global(A) is really the car primitive, else a real call */
    OP_CDR,         /* A: see above -- push cdr of TOS if global(A) is really the cdr primitive, else a real call */
    OP_SETCAR,      /* set-car!(pair, val) — both popped                 */
    OP_SETCDR,      /* set-cdr!(pair, val)                               */
    OP_NULLP,       /* A: see above -- push (null? TOS) if global(A) is really the null? primitive, else a real call */
    OP_PAIRP,       /* A: see above -- push (pair? TOS) if global(A) is really the pair? primitive, else a real call */

    /* ── Strings / chars ────────────────────────────────────────────── */
    OP_STRINGLEN,   /* push (string-length pop())                        */
    OP_STRINGREF,   /* push (string-ref s i)                             */
    OP_CHARTOFIX,   /* push (char->integer pop())                        */
    OP_FIXTOCHAR,   /* push (integer->char pop())                        */

    /* ── Type predicates ────────────────────────────────────────────── */
    OP_NUMBERP,
    OP_STRINGP,
    OP_SYMBOLP,
    OP_CHARP,
    OP_BOOLP,
    OP_PROCP,
    OP_VECTORP,

    /* ── Vectors ────────────────────────────────────────────────────── */
    OP_MAKEVEC,     /* A: push make-vector(pop_len, pop_fill)            */
    OP_VECREF,      /* push vector-ref(vec, idx)                         */
    OP_VECSET,      /* vector-set!(vec, idx, val)                        */
    OP_VECLEN,      /* push vector-length(pop())                         */

    /* ── Control flow ───────────────────────────────────────────────── */
    OP_JUMP,        /* B: unconditional jump to offset B (signed)        */
    OP_JUMP_FALSE,  /* B: jump if pop() is #f                            */
    OP_JUMP_TRUE,   /* B: jump if pop() is not #f                        */

    /* ── Calls ──────────────────────────────────────────────────────── */
    OP_CALL,        /* A: call top-of-stack with A args below it         */
    OP_TAIL_CALL,   /* A: tail call (reuses current frame)               */
    OP_RETURN,      /* return top of stack to caller                     */
    OP_SELF_TAIL_CALL, /* A: tail-call the CURRENTLY EXECUTING closure with
                         A args already on the stack (no callee pushed) --
                         compiler-proven self-recursion only (named-let
                         loops whose own name is never set!'d); see
                         compile_call's own comment in compiler.c for the
                         safety argument                                  */
    OP_CALL_GLOBAL,      /* A: constants[A] const-pool index of the global
                            symbol to look up (via the same cache
                            OP_LOAD_GLOBAL uses) and call; B: argc, args
                            already on the stack, no callee pushed        */
    OP_TAIL_CALL_GLOBAL, /* same as OP_CALL_GLOBAL but tail (reuses frame) */
    OP_MODULE_FORM, /* A: constants[A] holds a raw form still punted to
                            the tree-walker (import/define-library/library
                            -- see compiler.c's tree-eval punt block);
                            chunk->module_form_cache[A] memoizes the result
                            of already having run it through eval() once,
                            so repeated executions of this exact bytecode
                            site (e.g. an import nested inside a function
                            called from a loop) only actually evaluate it
                            the first time. See chunk.h's Chunk::
                            module_form_cache comment for why this cache is
                            deliberately not .scc-persisted             */

    /* ── Closures ───────────────────────────────────────────────────── */
    OP_CLOSURE,     /* A: push new closure wrapping constants[A] (Chunk*)
                         followed by A upvalue capture instructions      */

    /* ── apply / values ─────────────────────────────────────────────── */
    OP_APPLY,       /* (apply f args-list) — f and list on stack         */
    OP_TAIL_APPLY,  /* A: tail-position (apply f args-list) — reuses the
                        current frame exactly like OP_TAIL_CALL, when fn
                        turns out to be a BcClosure. See issue #102: this
                        opcode not existing was why apply could never be
                        tail-called at all, so a self-recursive procedure
                        built on apply (case-lambda's own dispatch, most
                        visibly) stack-overflowed instead of looping. */
    OP_VALUES,      /* A: bundle A values into a multiple-values object  */
    OP_VALUES_REF,  /* A: pop TOS (a multiple-values object or a plain
                         single value); push component A. If TOS is a
                         T_VALUES object, requires A < its count; if it's
                         a plain value, requires A == 0 (a single value
                         behaves as if it were a one-element values
                         object). Raises on an out-of-range A either way
                         -- the read-side counterpart OP_VALUES never
                         needed: OP_VALUES only ever BUILDS a values
                         object (used by (values ...) itself), nothing
                         previously needed to pull one back apart other
                         than OP_CALL_WITH_VALUES's own inline unpack
                         (vm.c), which hands the pieces straight to a
                         call rather than leaving them addressable on the
                         stack. compile_define_values (compiler.c) is the
                         first caller: define-values needs each bound
                         name's value individually, stored one at a time
                         via the same global/local dispatch an ordinary
                         define uses, which OP_CALL_WITH_VALUES's
                         call-shaped unpack can't provide.            */
    OP_CALL_WITH_VALUES, /* consumer, thunk on stack                     */
    OP_TAIL_CALL_WITH_VALUES, /* consumer, thunk on stack; tail-calls the
                                  consumer, reusing the current frame if
                                  it's a BcClosure (same idea as
                                  OP_TAIL_CALL vs OP_CALL)                */

    /* ── Exception handling ─────────────────────────────────────────── */
    OP_PUSH_HANDLER,/* B: push exception handler, jump offset B on exn   */
    OP_POP_HANDLER, /* pop exception handler frame                       */
    OP_RAISE,       /* guard's re-raise: pop unwound flag, pop exception */
    OP_HANDLER_RETURNED, /* a handler returned from a non-continuable raise: raise a secondary exception (#407) */

    /* ── I/O ────────────────────────────────────────────────────────── */
    OP_DISPLAY,     /* display pop() to current-output-port              */
    OP_WRITE,       /* write pop() to current-output-port                */
    OP_NEWLINE,     /* newline to current-output-port                    */

    /* ── Tail markers ───────────────────────────────────────────────── */
    OP_NOP,         /* no-op (for alignment / patching)                  */

    /* Added after OP_NOP so that the numbers of the opcodes above do not
     * change: a cached .scc file is keyed on its source text only. */
    OP_CALL_CC,     /* pop a procedure, call it with the current
                       continuation, push the result (guard's own
                       call/cc: see compile_guard)                      */

    /* Boxes for a variable that is captured by a closure and assigned
     * (#448, docs/archive/assignment-conversion-448-2026-11-29.md). A box is
     * a pair used as a cell: its car is the value. Added after OP_CALL_CC so
     * that the numbers above do not change. */
    OP_BOX_LOCAL,   /* A: replace the value in local slot A with a box
                       holding it                                       */
    OP_UNBOX,       /* replace the box on top of the stack with its
                       contents                                         */
    OP_BOX_SET,     /* [value, box] -> []: store value in the box       */

    /* The forms of the constant-index instructions for an index above 255
     * (#747): the operand is 2 bytes (B), and the rest is as for the narrow
     * opcode. The compiler emits them only for such an index. The open-coded
     * primitives have no wide form: they compile to a wide global call, which,
     * like them, looks the callee up after the arguments are evaluated, so a
     * call means the same whatever its index. Added at the end so that the
     * numbers above do not change. */
    OP_LOAD_GLOBAL_W,
    OP_STORE_GLOBAL_W,
    OP_DEF_GLOBAL_W,
    OP_DEFINED_GLOBAL_W,
    OP_MODULE_FORM_W,
    OP_CLOSURE_W,
    OP_CALL_GLOBAL_W,      /* B: callee, then 1 byte argc */
    OP_TAIL_CALL_GLOBAL_W,

    OP_VALUES_TO_LIST, /* replace TOS, a multiple-values object or a plain value,
                          with the list of its values; (call-with-values p c)
                          compiles to  c p SWAP CALL 0 VALUES_TO_LIST APPLY 2
                          so neither call is a C call (full continuations)   */

    OP_FIX_FREE,    /* A B C: the closure in local slot A (or in the box
                       there) gets captured value B = local slot C. A
                       closure made before a variable of its letrec group
                       had a value captured a placeholder; this runs right
                       after the variable's own store (section 4 of
                       docs/thoughts/flat-closures-2026-12-21.md). Closures
                       are flat since then: OP_STORE_UP and OP_CLOSE_UP
                       were removed, which renumbered the opcodes (.scc
                       format v18)                                       */

    OP_COUNT        /* sentinel — number of opcodes                      */
} OpCode;

/* The most constants a chunk can hold: what a 2-byte operand can index. */
#define CHUNK_MAX_CONSTS 65536

/* The narrow opcode of a wide one, any other opcode unchanged. */
static inline int opcode_narrow(int op) {
    switch (op) {
    case OP_LOAD_GLOBAL_W:    return OP_LOAD_GLOBAL;
    case OP_STORE_GLOBAL_W:   return OP_STORE_GLOBAL;
    case OP_DEF_GLOBAL_W:     return OP_DEF_GLOBAL;
    case OP_DEFINED_GLOBAL_W: return OP_DEFINED_GLOBAL;
    case OP_MODULE_FORM_W:    return OP_MODULE_FORM;
    case OP_CLOSURE_W:        return OP_CLOSURE;
    case OP_CALL_GLOBAL_W:    return OP_CALL_GLOBAL;
    case OP_TAIL_CALL_GLOBAL_W: return OP_TAIL_CALL_GLOBAL;
    default:                  return op;
    }
}

/* Human-readable names, indexed by OpCode */
extern const char *opcode_name[OP_COUNT];

#endif /* CURRY_OPCODE_H */
