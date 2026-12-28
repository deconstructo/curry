#ifndef CURRY_COMPILER_INTERNAL_H
#define CURRY_COMPILER_INTERNAL_H

/*
 * Private structures and helpers shared between the files that together
 * implement compiler.c's old, single-file compiler:
 *
 *   compiler.c         -- foundation: Compiler lifecycle, emit/scope/local/
 *                          upvalue helpers, and the public API entry points
 *                          (compiler_compile, compiler_compile_script, ...).
 *   compiler_classic.c -- the classic (pre-IR) compile_ family, compile(),
 *                          and classify_head.
 *   ir_lower.c          -- Tier 2.1 IR lowering (ir_lower/ir_lower_*) and
 *                          Tier 2.2 optimization (ir_optimize).
 *   ir_emit.c           -- Tier 2.1 IR bytecode emission (ir_emit) plus the
 *                          Tier 2.3 local inliner (ir_emit_inline_call).
 *   compiler_ir_checks.c -- the differential self-check test infrastructure
 *                          (compiler_ir_self_check/compiler_ir_optimize_check/
 *                          compiler_ir_inline_fired_check).
 *
 * This is the same pattern src/runtime_internal.h uses for eval.c/runtime.c:
 * what used to be file-scope `static` symbols in one big compiler.c are
 * declared here as ordinary extern symbols so they can cross the new file
 * boundaries. Not part of the public API -- do not include outside these
 * five files. The real `Compiler` struct body lives here; compiler.h only
 * ever exposes it as an opaque `typedef struct Compiler Compiler;` to
 * external callers (e.g. the LLVM codegen retargeting work).
 */

#include "compiler.h"
#include "builtins.h"
#include "chunk.h"
#include "ir.h"
#include "value.h"

/* ── Compiler scope structures ───────────────────────────────────────── */

/* For the special-form compilers compile() dispatches to: compile()
 * recurses once per nesting level and per macro-expansion step, so its own
 * frame sets how deep a program can go on the C stack. GCC otherwise
 * inlines whichever of them fit its budget (compile_cond, 2 KB of frame,
 * once tripled compile()'s frame in a Linux Release build). */
#if defined(__GNUC__) || defined(__clang__)
#define COMPILE_NOINLINE __attribute__((noinline))
#else
#define COMPILE_NOINLINE
#endif
#define MAX_LOCALS  256
#define MAX_UPVALS  256
#define MAX_CALL_ARGS 255   /* OP_CALL & co. carry argc in one byte */

/* A call with more arguments than one bytecode operand byte can hold used
 * to have its count wrap modulo 256 -- (+ 1 1 ...) with 300 ones gave 44.
 * Raise a compile error instead. (apply with a list has no such limit.) */
void check_call_argc(int argc);
#define MAX_SYNTAX_LOCALS 64

/* Tier 2.3 local inliner: guards against mutual/indirect recursion
 * inlining itself arbitrarily deep -- see currently_inlining's own
 * comment in compiler.c. */
#define MAX_INLINE_DEPTH 64

/* Tier 2.3 local inliner: size budget on a candidate lambda's raw body
 * (see ir_count_ast_nodes). Deliberately generous for a first landing --
 * this bounds worst-case code growth per inlined call site, not overall
 * compile-tree effort (see IR_ARENA_DEFAULT_INLINE_BUDGET, ir.c, for
 * that). */
#define INLINE_MAX_BODY_NODES 64

typedef struct {
    val_t  name;       /* interned symbol                                */
    int    depth;      /* scope depth at declaration                     */
    bool   captured;   /* captured by an inner closure?                  */
    int    dbg_idx;    /* index into chunk->local_debug for this local   */
    int    box_id;     /* #448: identity of a boxable local within one top-level
                          compile (BoxSession), or -1 for one that never is  */
    bool   boxed;      /* #448: lives in a box (OP_BOX_LOCAL after binding)  */
    unsigned long seq; /* #507: when the name was bound (next_bind_seq); the
                          later of a local and a local macro of one name in
                          the same Compiler is the inner binding           */
    bool   pending_init; /* holds a placeholder until emit_init_store: a body
                          define, a letrec binding or a named let's loop name.
                          A closure made meanwhile captures the placeholder
                          (see FreeFix)                                    */
} Local;

/* A closure that captured a local while it still held its placeholder
 * (Local::pending_init). It is given the real value by an OP_FIX_FREE
 * right after the local's store, if the closure is itself the value of a
 * local of the same group (target) and no code that could call it runs in
 * between. Otherwise the local is boxed (BOX_UNINIT), so the closure holds
 * the box. Section 4 of docs/thoughts/flat-closures-2026-12-21.md. */
typedef struct {
    int slot;      /* the captured local                                  */
    int box_id;    /* its box_id when captured (-1: it cannot be boxed)   */
    int index;     /* its index among the closure's captured values       */
    int start;     /* chunk position of the OP_CLOSURE                    */
    int end;       /* chunk position just after it                        */
    int target;    /* the local the closure was stored in, or -1          */
    int after;     /* chunk position just after the target's store        */
} FreeFix;

typedef struct {
    bool  is_local;    /* captures from enclosing frame locals (true)
                          or from enclosing closure's upvalues (false)  */
    int   index;
    val_t name;        /* interned symbol — for JIT upval_names table   */
    bool  boxed;       /* #448: the captured variable lives in a box       */
} UpvalDesc;

/* Tier 2.3 local inliner: recorded for a local slot bound by an internal
 * `(define name (lambda ...))` whose value compiled as a fully CLOSED
 * lambda (zero captured upvalues -- see g_last_lambda_upval_count's own
 * comment for why that's the soundness condition that makes it safe to
 * re-lower `params`/`body` unchanged at a different call site later).
 * `params`/`body` are raw, unprocessed val_t forms, same representation
 * IRNode::as.lambda already uses (ir.h) -- ir_emit_inline_call re-lowers
 * them fresh against the calling Compiler at each inlined call site, the
 * same way ir_lower_let already re-lowers a let's own lambda body lazily.
 * `valid` is cleared (never re-set once cleared) the moment this local is
 * `set!` anywhere reachable (see poison_known) or when its physical slot
 * index is reused by an unrelated later local (see add_local) -- kept
 * deliberately simple/conservative: no re-marking after either event. */
typedef struct {
    bool  valid;
    val_t params;
    val_t body;
    int   argc;
} KnownLambda;

/* A macro visible only within this compilation and its nested lambdas —
 * established by let-syntax/letrec-syntax or an internal (non-top-level)
 * define-syntax.  Pure compile-time bookkeeping: `transformer` is the
 * already-evaluated callable (a Closure/Primitive/BcClosure val_t), never
 * touching the VM stack the way a Local does.  See resolve_syntax_local. */
typedef struct {
    val_t name;
    val_t transformer;
    int   depth;
    unsigned long seq; /* #507: see Local::seq */
} SyntaxLocal;

struct Compiler {
    struct Compiler *enclosing;

    Chunk     *chunk;
    const char *name;

    /* locals[] and known[] (parallel, see below) and upvals[] and
     * syntax_locals[] start empty and grow on demand (ensure_*_capacity
     * in compiler.c); the MAX_* limits above still apply. Fixed arrays
     * made a Compiler about 20 KB, one per nested lambda/letrec/do/named
     * let (#335). */
    Local     *locals;
    int        local_cap;
    int        local_count;
    int        scope_depth;

    /* Tier 2.3 local inliner -- parallel to locals[] by physical slot
     * index (known[i] describes locals[i]). See KnownLambda's own comment
     * above. */
    KnownLambda *known;      /* same capacity as locals */

    UpvalDesc *upvals;
    int        upval_cap;
    int        upval_count;

    SyntaxLocal *syntax_locals;
    int         syntax_local_cap;
    int         syntax_local_count;

    /* Named-let self-tail-call (OP_SELF_TAIL_CALL, see compile_call and
     * compile_let's named-let branch): self_tail_name is the loop's own
     * symbol when this Compiler is compiling exactly that loop's body
     * (V_FALSE otherwise); self_tail_mutated is set once, before body
     * compilation begins, if the raw body ever textually targets that
     * name with set! anywhere (conservative, shadowing-unaware --see
     * body_mentions_set_target) -- when true, every self-tail-call site
     * in this body falls back to the ordinary call path instead. */
    val_t self_tail_name;
    bool  self_tail_mutated;

    /* #501: macro expansions the body prescan made (lambda_prescan), as an
     * eq hash table use-form -> (transformer . expansion), V_NIL until the
     * first entry. The real compile takes an expansion from here instead of
     * expanding the use again: a template-introduced name gets a fresh rename on every
     * expansion, so a second expansion would define a different name from
     * the one the prescan reserved a slot for. */
    val_t prescan_expansions;
    /* #501: (operands-of-define-syntax . transformer) for each body-local
     * syntax-rules macro the prescan built; compile_define_syntax takes its
     * transformer from here instead of building another. */
    val_t prescan_syntax;
    /* #501: the names the body defines, known on the prescan's second
     * expansion; a body-local syntax-rules macro registered by the prescan
     * treats them as local variables, as compile_define_syntax would
     * (visible_local_names). */
    val_t prescan_vars;
    int   prescan_var_count;   /* length of prescan_vars (add_name's cap) */
    /* #1018: the names of the body's own define-syntax forms (the literal
     * ones, as literal_body_names finds them), during its prescan. A
     * transformer the prescan builds does not rename them in its templates,
     * as the real compile does not (with_visible_local_macros): a macro
     * defined later in the body is still the body's. */
    val_t prescan_macros;
    /* #509: the first prescan pass's prescan_syntax entries, during the
     * second pass only. A procedural (not syntax-rules) body-local
     * transformer does not depend on the local-name lists the second pass
     * changes, so it is reused instead of evaluating its expression a
     * second time. */
    val_t prescan_reuse;
    /* #509: set when the current prescan's first pass built a body-local
     * syntax-rules transformer (the only kind that depends on the local
     * variable names, so the only reason for a second pass). */
    bool  prescan_sr_built;

    /* #448: this Compiler's parameters are read raw by generated code (a
     * named-let's outer wrapper forwards them with OP_LOAD_LOCAL), so none
     * of its locals may be boxed. */
    bool  no_box;

    /* Closures waiting for a local's value (FreeFix). */
    FreeFix *fixes;
    int      fix_count, fix_cap;
    /* emit_init_store's scan of the code, each instruction once: up to
     * scan_pc, the start of the last instruction that is not inert
     * (scan_bad, -1 for none) and of the last access to each local slot
     * (scan_touch, MAX_LOCALS entries, -1 for none). */
    int      scan_pc, scan_bad;
    int     *scan_touch;

    /* Tier 2.1 IR arena (src/ir.h) -- one per top-level compiled form,
     * shared by every nested Compiler in that form's compile tree (a
     * child Compiler inherits its enclosing's pointer rather than
     * allocating its own, see init_compiler). Created by the root
     * Compiler, freed once by whichever of compiler_compile/
     * compiler_compile_script created that root -- never freed by a
     * child. */
    IRArena *ir_arena;
};

/* Every compound-form classification compile()'s own dispatch can reach,
 * in the same order compile() tests for them. Shared with ir_lower's
 * dispatch (classify_head is the single source of truth for "is this an
 * ordinary call or a special form/macro use"). */
typedef enum {
    SF_NONE = 0,    /* none of the below matched -- an ordinary call */
    SF_QUOTE, SF_QUASIQUOTE, SF_IF, SF_BEGIN, SF_COND_EXPAND, SF_INCLUDE, SF_SYNTAX_ERROR, SF_DEFINE,
    SF_DEFINE_VALUES, SF_DEFINED_P, SF_SET, SF_LAMBDA, SF_LET, SF_LET_STAR,
    SF_LETREC, SF_LET_VALUES, SF_LET_STAR_VALUES, SF_AND, SF_OR, SF_COND,
    SF_CASE, SF_WHEN, SF_UNLESS, SF_DELAY, SF_DELAY_FORCE, SF_DO,
    SF_VALUES, SF_APPLY, SF_CALL_WITH_VALUES, SF_PARAMETERIZE, SF_GUARD,
    SF_WITH_EXCEPTION_HANDLER, SF_GUARD_WEH, SF_GUARD_RERAISE, SF_GUARD_EQ, SF_GUARD_CALL_CC, SF_RECEIVE, SF_CASE_LAMBDA, SF_DEFINE_RECORD_TYPE,
    SF_DEFINE_SYNTAX, SF_LET_SYNTAX, SF_SYMBOLIC, SF_WITH_ASSUMPTIONS,
    SF_DEFINE_RULE, SF_DEFINE_RULESET, SF_DEFINE_ALGEBRA, SF_MODULE_FORM,
    SF_MACRO,
} SpecialForm;

/* ── Thread-locals shared across file boundaries ─────────────────────────
 * (defined in compiler.c; see that file for the full comments on each). */

/* Set by compile_let's named-let branch right before compiling the loop
 * lambda's own body, consumed-and-cleared by init_compiler. */
extern CURRY_THREAD_LOCAL val_t g_compile_self_tail_name;
extern CURRY_THREAD_LOCAL bool  g_compile_self_tail_mutated;

/* Tier 2.3: guards against mutual/indirect recursion inlining itself
 * arbitrarily deep -- see currently_inlining's own comment in compiler.c. */
extern CURRY_THREAD_LOCAL val_t g_inlining_bodies[MAX_INLINE_DEPTH];
extern CURRY_THREAD_LOCAL int   g_inlining_depth;

/* ── compiler.c: lifecycle / emit / scope / locals / upvalues ──────────── */

void   init_compiler(Compiler *c, Compiler *enc, const char *name);
Chunk *end_compiler(Compiler *c);

void emit(Compiler *c, uint8_t op, int line);
void emit_const(Compiler *c, val_t v, int line);
void emit_ab(Compiler *c, uint8_t op, uint8_t a, int line);
void    emit_constop(Compiler *c, uint8_t op, int idx, int line);
void    emit_call_global(Compiler *c, bool tail, int idx, int argc, int line);
void emit_abc(Compiler *c, uint8_t op, uint8_t a, uint8_t b, int line);
int  emit_jump(Compiler *c, uint8_t op, int line);
void patch_jump(Compiler *c, int placeholder);

/* #448: boxing of captured, assigned variables -- see compiler.c, BoxSession. */
val_t compile_time_eval(val_t expr);    /* compiler_classic.c */
void syntax_token_record(val_t token);  /* builtins_curry.c, #987 */
void box_bind(Compiler *c, int slot);   /* a boxable local was just initialised */
void box_mark_assigned(Compiler *c, val_t name);
void box_mark_captured(Compiler *c, int slot);
void box_mark_uninit(int box_id, val_t name);
val_t compiler_compile_boxed(val_t (*body)(void *), void *arg, val_t form);
int  box_id_of(Compiler *c, val_t name);   /* a placeholder capture that cannot be fixed up */
void fixes_drop_from(Compiler *c, int from);
bool box_cte_replay(val_t expr, val_t *out);   /* a later pass of a boxed compile: reuse pass 1's result for expr */
void box_cte_record(val_t expr, val_t v);

void begin_scope(Compiler *c);
void end_scope(Compiler *c, int line);

int  add_syntax_local(Compiler *c, val_t name, val_t transformer);
bool resolve_macro(Compiler *c, val_t name, val_t *out_transformer);
val_t transformer_value(Compiler *c, val_t xfm);   /* #1017: a macro's name is that macro */
/* #557: is `form`'s head, a special form's name, bound as a local variable
 * or local macro here (and the form not built by the compiler)? */
/* #514: keyword_shadowed and resolve_macro walk every enclosing Compiler for
 * each form, which made deeply nested code compile in quadratic time. A
 * symbol that has never been bound as a local variable or a local macro
 * cannot be shadowed, so every place that binds one marks the symbol, and
 * those two functions skip the walk for an unmarked head. The mark is never
 * cleared (a later form with the same head takes the slow path, which is
 * correct, only slower). Bit 0x1 of Symbol::hdr.flags; the other bits are
 * listed in symbol.h. */
#define SYM_BOUND_LOCAL 0x1u
static inline void mark_name_bound(val_t name) {
    if (vis_symbol(name))
        __atomic_fetch_or(&as_sym(name)->hdr.flags, SYM_BOUND_LOCAL, __ATOMIC_RELAXED);
}
static inline bool name_may_be_local(val_t name) {
    if (!vis_symbol(name)) return true;   /* not a symbol: no shortcut */
    return (__atomic_load_n(&as_sym(name)->hdr.flags, __ATOMIC_RELAXED) & SYM_BOUND_LOCAL) != 0;
}
bool keyword_shadowed(Compiler *c, val_t form);
void compiler_note_toplevel_define(Compiler *c, val_t args);   /* #557 */
bool global_definition_hides(Compiler *c, val_t name);       /* #557: a top-level define hides this form name */
/* scm_cons for a form the compiler builds with a special-form head. */
static inline val_t kw_cons(val_t keyword, val_t rest) {
    return scm_cons_src(keyword, rest, PAIR_GENERATED);
}
/* The special-form symbol `form`'s head stands for (Akkadian names
 * translated), or V_FALSE when a local binding hides it. */
val_t form_keyword(Compiler *c, val_t form);
unsigned long next_bind_seq(void);
/* A bound on the locals the definitions in body add to a frame (compiler.c). */
int body_locals_bound(Compiler *c, val_t body);

int  add_local(Compiler *c, val_t name);
int  reserve_pending_slot(Compiler *c);
void release_pending_slots(Compiler *c, int saved_local_count);
void mark_initialised(Compiler *c);

int  add_upvalue(Compiler *c, int index, bool is_local, val_t name);
int  resolve_local(Compiler *c, val_t name);
void poison_known(Compiler *c, val_t name);
int  resolve_upvalue(Compiler *c, val_t name);
bool is_upvalue_reachable(Compiler *c, val_t name);

void emit_load(Compiler *c, val_t name, int line);
void emit_store(Compiler *c, val_t name, int line);
/* A local of c by slot number, through its box if it has one: the store
 * pops the value on top of the stack into the slot, the load pushes it. */
void emit_slot_load(Compiler *c, int slot, int line);
void emit_init_store(Compiler *c, int slot, int line);   /* the first store of a pending_init local */
void emit_closure(Compiler *parent, const Compiler *child, Chunk *ch, int line);

int  compile_params(Compiler *c, val_t params);
void lambda_prescan(Compiler *c, val_t body, int line);
val_t take_prescan_expansion(Compiler *c, val_t form, val_t transformer);
val_t take_prescan_syntax(Compiler *c, val_t args, bool *failed);
val_t visible_local_names(Compiler *c);
val_t with_visible_local_macros(Compiler *c, val_t names);

void require_min_args(val_t args, int min, const char *form_name);
void require_arg_range(val_t args, int min, int max, const char *form_name);
void dbg_compile_inline_bind(Compiler *c, int slot, val_t name);   /* #570 diagnostic */
bool currently_inlining(val_t body);

/* ── compiler_classic.c: classic (pre-IR) dispatcher ────────────────────── */

void compile(Compiler *c, val_t expr, bool tail, int line);
void compile_seq(Compiler *c, val_t list, bool tail, int line);
void compile_classic(Compiler *c, val_t expr, bool tail, int line);

SpecialForm classify_head(Compiler *c, val_t head, val_t args,
                           bool shadowed, val_t *transformer_out);

bool is_quoted_symbol(val_t expr, val_t *out_sym);
void emit_define_store_novoid(Compiler *c, val_t name, int line);
void emit_define_store(Compiler *c, val_t name, int line);
bool is_keyword_symbol(val_t v);
bool body_mentions_set_target(Compiler *c, val_t body, val_t name);

/* ── ir_lower.c: Tier 2.1 lowering + Tier 2.2 optimization ──────────────── */

IRNode *ir_lower(Compiler *c, val_t expr, bool tail, int line);
IRNode *ir_optimize(IRNode *n);
bool ir_known_body_closed_here(Compiler *c, val_t params, val_t body);
IRNode *ir_lower_lambda(Compiler *c, val_t params, val_t body,
                         const char *name, int line);

int  ir_count_ast_nodes(val_t expr, int budget);
bool params_proper_arity(val_t params, int *argc_out);
bool expr_contains_symbol(val_t expr, val_t name);
bool body_contains_symbol(val_t body, val_t name);

/* ── ir_emit.c: Tier 2.1 bytecode emission ──────────────────────────────── */

void ir_emit(Compiler *c, IRNode *n);

#endif /* CURRY_COMPILER_INTERNAL_H */
