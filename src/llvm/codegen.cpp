/*
 * Curry → LLVM IR code generator.
 *
 * Compilation pipeline:
 *
 *   Scheme S-expression
 *     └─► emit_expr()   — recursive AST → SSA
 *           ├─ literals, quote           → i64 immediates
 *           ├─ symbol                    → load local slot or curry_jit_global_lookup
 *           ├─ (if t c a)               → branch + phi
 *           ├─ (cond ...)               → nested branches
 *           ├─ (case key ...)           → cond with eqv? tests
 *           ├─ (and ...) / (or ...)     → short-circuit branches
 *           ├─ (when c e...) / (unless) → if + begin
 *           ├─ (begin e...)             → sequential, last value survives
 *           ├─ (lambda params body...)  → emit_lambda → JIT closure alloc
 *           ├─ (define ...)             → local binding or curry_jit_global_define
 *           ├─ (let ...)               → emit_let (regular and named)
 *           ├─ (let* ...)              → sequential let
 *           ├─ (letrec / letrec* ...)  → pre-bind then fill
 *           ├─ (set! v e)              → store to slot or error
 *           ├─ (do ...)               → loop with step vars
 *           └─ (f args...)             → gc.statepoint call sequence
 *
 * gc.statepoint invariant (must hold from day 1):
 *   Every call that may allocate is emitted as an llvm.experimental.gc.statepoint.
 *   GC root enumeration (gc_args) is empty: Boehm scans the stack
 *   conservatively and objects never move.
 *   All emitted functions carry  gc "curry-statepoint"  and  nounwind.
 */

#include "codegen.h"
#include "gc_strategy.h"
#include <optional>

extern "C" {
#include "../object.h"
#include "../value.h"
#include "../symbol.h"
#include "../env.h"
#include "../builtins.h"
#include "../gc.h"
#include "../lang_registry.h"
/* Declared directly rather than pulling in the much larger eval.h (its
 * actual home, runtime.c) -- matches how vm.c forward-declares
 * maybe_jit_bcc locally instead of a full-header include. See eval.h's
 * own comment and runtime.c's definition for the full design (issue
 * #118): once true, permanently, ARITH2/ARITH1 below must never be
 * consulted again for any future compilation. */
bool jit_arith_tainted(void);
/* compiler.c (#557): a top-level definition hides a form in the global env */
bool compiler_global_hides_form(val_t name);
}

#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/IR/Intrinsics.h>
#include <llvm/IR/GCStrategy.h>
#include <llvm/IR/Statepoint.h>
#include <llvm/Transforms/Utils/BasicBlockUtils.h>
#include <llvm/Bitcode/BitcodeWriter.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/raw_ostream.h>

#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <string>
#include <vector>
#include <atomic>

using namespace llvm;

namespace curry {

/* ---- Interned special-form symbols (cached once per process) ---- */

static val_t S(const char *name) { return sym_intern_cstr(name); }

/* ---- Type helpers ---- */

static Type *val_type(LLVMContext &ctx) { return Type::getInt64Ty(ctx); }

static FunctionType *scheme_fn_type(LLVMContext &ctx) {
    return FunctionType::get(
        val_type(ctx),
        { Type::getInt32Ty(ctx), PointerType::getUnqual(ctx) },
        false);
}

static Function *declare_helper(llvm::Module &M, const char *name, FunctionType *ft) {
    if (auto *f = M.getFunction(name)) return f;
    auto *f = Function::Create(ft, Function::ExternalLinkage, name, M);
    f->setCallingConv(CallingConv::C);
    return f;
}

/* ---- Compile context ---- */

struct Binding {
    AllocaInst *slot;
    bool        is_mutable;
    bool        is_cell;   /* slot holds a GC cell address (i64), not a direct value */
    /* Sentinel entry (slot == nullptr) bound under the loop's own name at
     * the same scope as its loop variables, purely so ordinary scope
     * lookup -- already correct, battle-tested shadowing logic -- can
     * answer "does a call to this name mean the loop itself, or does some
     * OTHER binding of the same name shadow it here" without a parallel,
     * error-prone scope-depth bookkeeping scheme. See emit_call's named-
     * let self-call check (issue #117) for how this is used. Every OTHER
     * site that can dereference a Binding's slot (emit_expr's symbol
     * reference, set!, internal define, and emit_lambda's capture-array
     * fill -- collect_free_vars recurses into a call's operator position
     * too, so a nested lambda merely calling the loop's own name lists it
     * as needing capture) checks is_named_let first and throws instead:
     * referencing a named let's own name as a value (rather than calling
     * it) has no real slot to load, and was already unsupported before
     * this sentinel existed -- the bytecode VM has no notion of it as a
     * first-class value either -- but used to at least compile to
     * something (a global lookup that raised a clean "unbound variable")
     * rather than a null AllocaInst reaching LLVM's IR builder. Found by
     * independent review: a null slot passed silent-but-invalid IR past
     * verifyModule on an assertions-disabled LLVM build; an assertions-
     * enabled one would have asserted inside LoadInst's own constructor. */
    bool        is_named_let = false;
};

/* Tracks an active named-let loop so self-calls emit backedges instead of
 * recursive function calls. */
struct NamedLetCtx {
    std::string             name;
    std::vector<AllocaInst*> slots;     /* one per loop variable */
    BasicBlock             *loop_bb;    /* branch target for self-call */
    BasicBlock             *exit_bb;    /* branch target when loop exits */
    AllocaInst             *result_slot; /* result written by exit paths */
};

struct CompileCtx {
    LLVMContext    &llvm_ctx;
    llvm::Module   &M;
    IRBuilder<>   B;
    Function     *fn;
    bool          top_level;   /* true in file/expr context, false inside lambda */

    std::vector<std::unordered_map<std::string, Binding>> scopes;
    std::vector<AllocaInst *> gc_roots;
    std::vector<NamedLetCtx>  named_lets;   /* innermost-last stack */

    Type     *i64_t;
    Type     *i32_t;
    Type     *ptr_t;
    Constant *V_VOID_c;
    Constant *V_FALSE_c;
    Constant *V_TRUE_c;
    Constant *V_NIL_c;

    CompileCtx(LLVMContext &ctx, llvm::Module &mod, Function *f, bool tl = false)
        : llvm_ctx(ctx), M(mod), B(ctx), fn(f), top_level(tl)
        , i64_t(Type::getInt64Ty(ctx))
        , i32_t(Type::getInt32Ty(ctx))
        , ptr_t(PointerType::getUnqual(ctx))
        , V_VOID_c(ConstantInt::get(Type::getInt64Ty(ctx), 0x0F))
        , V_FALSE_c(ConstantInt::get(Type::getInt64Ty(ctx), 0x03))
        , V_TRUE_c(ConstantInt::get(Type::getInt64Ty(ctx), 0x07))
        , V_NIL_c(ConstantInt::get(Type::getInt64Ty(ctx), 0x0B))
    {
        B.SetInsertPoint(&f->getEntryBlock());
    }

    void push_scope() { scopes.emplace_back(); }
    void pop_scope()  { scopes.pop_back(); }

    Binding *lookup(const std::string &name) {
        for (int i = (int)scopes.size() - 1; i >= 0; --i) {
            auto it = scopes[i].find(name);
            if (it != scopes[i].end()) return &it->second;
        }
        return nullptr;
    }

    void bind(const std::string &name, AllocaInst *slot, bool mut = true, bool cell = false) {
        if (scopes.empty()) scopes.emplace_back();
        scopes.back()[name] = Binding{slot, mut, cell, false};
    }

    /* See Binding::is_named_let's comment. */
    void bind_named_let(const std::string &name) {
        if (scopes.empty()) scopes.emplace_back();
        scopes.back()[name] = Binding{nullptr, false, false, true};
    }

    AllocaInst *alloc_root(const std::string &name = "") {
        IRBuilder<> eb(&fn->getEntryBlock(), fn->getEntryBlock().begin());
        auto *a = eb.CreateAlloca(i64_t, nullptr, name);
        eb.CreateStore(V_FALSE_c, a);
        gc_roots.push_back(a);
        return a;
    }

    /* A scratch array of n i64 slots, allocated once in the entry block.
     * An alloca emitted at the current insertion point is dynamic when that
     * point sits inside a named-let loop body: it runs on every iteration
     * and the stack space is not released until the function returns, so a
     * loop that made a call per iteration exhausted the C stack (#421). */
    AllocaInst *alloc_entry_array(uint32_t n, const std::string &name = "") {
        IRBuilder<> eb(&fn->getEntryBlock(), fn->getEntryBlock().begin());
        return eb.CreateAlloca(i64_t, ConstantInt::get(i32_t, n > 0 ? n : 1), name);
    }

    bool terminated() const {
        /* NOT `getTerminator() != nullptr` -- that was the actual bug
         * behind issue #99 (crash on LLVM 23.1.0, "cannot get terminator
         * of non-well-formed block"). getTerminator() asserts the block
         * is ALREADY terminated before returning anything; it was never
         * meant to double as an is-it-terminated test.
         *
         * NOT `hasTerminator()` either (a prior version of this fix used
         * it): that member is a newer addition to BasicBlock, present on
         * the Homebrew LLVM used during that fix but absent from LLVM 15
         * -- the project's own documented minimum -- causing a hard build
         * break there. Inline the same check hasTerminator() itself
         * performs (`!empty() && back().isTerminator()`), which only
         * depends on BasicBlock::empty()/back() and Instruction::
         * isTerminator(), all long-stable across LLVM releases. */
        BasicBlock *bb = B.GetInsertBlock();
        return !bb->empty() && bb->back().isTerminator();
    }

    void branch_if_open(BasicBlock *target) {
        if (!terminated()) B.CreateBr(target);
    }
};

/* ---- Forward declarations ---- */
static Value *emit_expr(CompileCtx &cc, val_t expr);
static Value *emit_body(CompileCtx &cc, val_t forms);

/* ---- Statepoint call emission ---- */
/*
 * Wraps every potentially-allocating call in an llvm.experimental.gc.statepoint.
 * GCArgs is empty: Boehm conservatively scans the C stack, and objects never
 * move, so JIT alloca slots need no relocation. A precise collector would
 * populate GCArgs from cc.gc_roots.
 */
static Value *emit_statepoint_call(CompileCtx &cc, Value *callee,
                                   FunctionType *ftype,
                                   ArrayRef<Value *> call_args) {

#if LLVM_VERSION_MAJOR >= 17
    std::optional<ArrayRef<Value *>> deopt_args;
#else
    llvm::Optional<ArrayRef<Value *>> deopt_args;
#endif
    auto *sp = cc.B.CreateGCStatepointCall(
        /*ID=*/0, /*NumPatchBytes=*/0,
        FunctionCallee(ftype, callee),
        SmallVector<Value *, 8>(call_args.begin(), call_args.end()),
        deopt_args,
        /*GCArgs=*/ArrayRef<Value *>{});

    Value *result;
    if (ftype->getReturnType()->isVoidTy())
        result = cc.V_VOID_c;
    else
        result = cc.B.CreateGCResult(sp, ftype->getReturnType());

    return result;
}

/* ---- Argument-count check ---- */
/*
 * Issue #289: every JIT function reads its fixed parameters straight from
 * argv[0..n_fixed-1], so a call with too few arguments read past the end of
 * the caller's argument array, and a call with too many silently ignored the
 * extras. The bytecode VM checks arity before switching to native code
 * (vm_check_arity), but C callers (apply_arr, and through it map, for-each,
 * apply) call a T_JITCLOSURE directly. Emitted first in the function, before
 * any argv load.
 */
static void emit_arity_check(CompileCtx &cc, Value *argc_arg,
                             int n_fixed, bool has_rest) {
    Value *bad = has_rest
        ? cc.B.CreateICmpSLT(argc_arg, ConstantInt::get(cc.i32_t, n_fixed))
        : cc.B.CreateICmpNE(argc_arg, ConstantInt::get(cc.i32_t, n_fixed));
    Function *fn = cc.B.GetInsertBlock()->getParent();
    auto *bad_bb = BasicBlock::Create(cc.llvm_ctx, "arity_bad", fn);
    auto *ok_bb  = BasicBlock::Create(cc.llvm_ctx, "arity_ok", fn);
    cc.B.CreateCondBr(bad, bad_bb, ok_bb);

    cc.B.SetInsertPoint(bad_bb);
    auto *err_ft = FunctionType::get(Type::getVoidTy(cc.llvm_ctx),
                                     { cc.i32_t, cc.i32_t, cc.i32_t }, false);
    emit_statepoint_call(cc, declare_helper(cc.M, "curry_jit_arity_error", err_ft),
                         err_ft,
                         { argc_arg,
                           ConstantInt::get(cc.i32_t, n_fixed),
                           ConstantInt::get(cc.i32_t, has_rest ? 1 : 0) });
    cc.B.CreateUnreachable();

    cc.B.SetInsertPoint(ok_bb);
}

/* ---- Literal emission ---- */

static Value *emit_literal(CompileCtx &cc, val_t v) {
    /* Non-pointer values (fixnums, chars, booleans, nil, void) are immediates
     * encoded in the val_t itself — always safe to embed as 64-bit constants. */
    if (!vis_ptr(v))   return ConstantInt::get(cc.i64_t, (uint64_t)v);
    /* Symbols are interned and never freed, so embedding is safe. */
    if (vis_symbol(v)) return ConstantInt::get(cc.i64_t, (uint64_t)v);
    /* General heap objects (flonums, pairs, strings, etc.): store the value
     * in an uncollectable cell, which keeps the object alive for as long as
     * the JIT code exists, and emit a load from it. The load is not needed
     * while objects never move (the pointer could be baked in directly);
     * it is kept so a future moving collector only has to update the cell. */
    val_t *root = (val_t *)GC_MALLOC_UNCOLLECTABLE(sizeof(val_t));
    gc_register_root_val(root, v);
    auto *root_addr = ConstantInt::get(cc.i64_t, (uint64_t)root);
    auto *root_ptr  = cc.B.CreateIntToPtr(root_addr, cc.ptr_t);
    return cc.B.CreateLoad(cc.i64_t, root_ptr, "heap_const");
}

/* ---- Global helpers ---- */

static Value *emit_global_lookup(CompileCtx &cc, val_t sym) {
    auto *ft = FunctionType::get(cc.i64_t, { cc.i64_t }, false);
    auto *fn = declare_helper(cc.M, "curry_jit_global_lookup", ft);
    return emit_statepoint_call(cc, fn, ft,
        { ConstantInt::get(cc.i64_t, (uint64_t)sym) });
}

static Value *emit_global_define(CompileCtx &cc, val_t sym, Value *val_v) {
    auto *ft = FunctionType::get(Type::getVoidTy(cc.llvm_ctx),
                                  { cc.i64_t, cc.i64_t }, false);
    auto *fn = declare_helper(cc.M, "curry_jit_global_define", ft);
    emit_statepoint_call(cc, fn, ft,
        { ConstantInt::get(cc.i64_t, (uint64_t)sym), val_v });
    return cc.V_VOID_c;
}

/* set! of a free (global) variable: curry_jit_global_set raises when the
 * name is unbound, like the VM's OP_STORE_GLOBAL (#541). */
static Value *emit_global_set(CompileCtx &cc, val_t sym, Value *val_v) {
    auto *ft = FunctionType::get(Type::getVoidTy(cc.llvm_ctx),
                                  { cc.i64_t, cc.i64_t }, false);
    auto *fn = declare_helper(cc.M, "curry_jit_global_set", ft);
    emit_statepoint_call(cc, fn, ft,
        { ConstantInt::get(cc.i64_t, (uint64_t)sym), val_v });
    return cc.V_VOID_c;
}

/* ---- Procedure call ---- */

static Value *emit_apply(CompileCtx &cc, Value *callee_v,
                         const SmallVector<Value *, 8> &arg_vals) {
    uint32_t argc = (uint32_t)arg_vals.size();
    AllocaInst *argv_alloca = cc.alloc_entry_array(argc, "argv");
    for (uint32_t i = 0; i < argc; ++i) {
        auto *gep = cc.B.CreateGEP(cc.i64_t, argv_alloca,
                                    ConstantInt::get(cc.i32_t, i));
        cc.B.CreateStore(arg_vals[i], gep);
    }
    auto *apply_ft = FunctionType::get(
        cc.i64_t, { cc.i64_t, cc.i32_t, cc.ptr_t }, false);
    auto *apply_fn = declare_helper(cc.M, "curry_jit_apply_arr", apply_ft);
    return emit_statepoint_call(cc, apply_fn, apply_ft,
        { callee_v,
          ConstantInt::get(cc.i32_t, argc),
          cc.B.CreateBitCast(argv_alloca, cc.ptr_t) });
}

/* Known 2-argument arithmetic operators → direct C helper (skip global lookup
 * + apply dispatch).  Comparison wrappers are defined in jit.cpp.           */
static const std::unordered_map<std::string, const char *> ARITH2 = {
    {"+",  "num_add"}, {"-",  "num_sub"}, {"*",  "num_mul"}, {"/",  "num_div"},
    {"<",  "curry_jit_lt"},  {">",  "curry_jit_gt"},
    {"<=", "curry_jit_le"},  {">=", "curry_jit_ge"},
    {"=",  "curry_jit_num_eq"},
};

/* Known 1-argument numeric functions. */
static const std::unordered_map<std::string, const char *> ARITH1 = {
    {"inexact",          "num_inexact"},
    {"exact->inexact",   "num_inexact"},
    {"log",   "num_log"},  {"exp",  "num_exp"},  {"sqrt", "num_sqrt"},
    {"sin",   "num_sin"},  {"cos",  "num_cos"},  {"abs",  "num_abs"},
    {"floor", "num_floor"},{"ceiling","num_ceiling"},{"truncate","num_truncate"},
    {"round", "num_round"},
};

static Value *emit_call(CompileCtx &cc, val_t fn_expr, val_t args) {

    /* ---- Named-let self-call → loop backedge ----
     * Gated on cc.lookup(nm) resolving to the loop's OWN sentinel binding
     * (Binding::is_named_let, bound into the loop's own scope by emit_let's
     * named-let branch) rather than some OTHER binding of the same name.
     * A first attempt at this fix used a blanket `!cc.lookup(nm)` check,
     * which broke the opposite direction: a named let's own name correctly
     * shadows an ENCLOSING binding of the same name (e.g. `(let ((loop ...))
     * (let loop ((i 0)) ... (loop ...)))` must still self-recurse), but
     * `cc.lookup` alone can't distinguish "found the enclosing real
     * binding" from "found nothing" -- both looked like "not shadowed" or
     * "shadowed" incorrectly depending on scope ordering. Consulting the
     * sentinel instead of a bare null-check reuses the scope stack's own
     * already-correct inner-shadows-outer resolution: a REAL binding
     * introduced inside the loop body (deeper scope) is found first and
     * has is_named_let == false (ordinary call, issue #117's actual
     * repro); an enclosing same-named binding sits in a shallower scope
     * than the loop's own sentinel, so the sentinel is still found first
     * (correct self-call, the regression the first attempt introduced);
     * and with nothing bound at all, lookup returns nullptr (also
     * correctly falls through, though this can't happen for the loop's
     * own name specifically since bind_named_let always registers it). */
    if (vis_symbol(fn_expr) && !cc.named_lets.empty()) {
        std::string nm = as_sym(fn_expr)->data;
        Binding *b = cc.lookup(nm);
        for (int i = (int)cc.named_lets.size() - 1; b && b->is_named_let && i >= 0; --i) {
            if (cc.named_lets[i].name == nm) {
                /* A copy, not a reference: an argument expression may hold
                 * another named let, whose push_back onto cc.named_lets can
                 * reallocate the vector while this call is being emitted. */
                NamedLetCtx nlet = cc.named_lets[i];
                /* Evaluate all new argument values BEFORE storing (avoid
                 * reading a slot after it may have been updated). */
                /* A self-call with the wrong number of arguments is an
                 * arity error on bytecode; leave it there to raise. */
                size_t n_args = 0;
                for (val_t a = args; vis_pair(a); a = as_pair(a)->cdr) ++n_args;
                if (n_args != nlet.slots.size())
                    throw std::runtime_error(
                        "JIT: named-let self-call with wrong argument count");
                SmallVector<Value *, 8> new_vals;
                for (val_t a = args; vis_pair(a); a = as_pair(a)->cdr)
                    new_vals.push_back(emit_expr(cc, as_pair(a)->car));
                for (int j = 0; j < (int)new_vals.size(); ++j)
                    cc.B.CreateStore(new_vals[j], nlet.slots[j]);
                cc.B.CreateBr(nlet.loop_bb);
                return cc.V_VOID_c;   /* unreachable, but emit_body needs a value */
            }
        }
    }

    /* ---- Direct arithmetic (skip global lookup + apply dispatch) ----
     * Gated on !cc.lookup(op_nm): without this, a hot function that
     * locally shadows +, -, *, / etc (e.g. `(let ((+ (lambda (a b) 99)))
     * (+ 1 2))`) had the shadow silently ignored -- this fast path matched the
     * name directly against the builtin table with no regard for local
     * scope, unlike the macro/unsupported-form guard following this
     * function (added for #111) and the named-let backedge check just
     * above (added for #117), which both check cc.lookup first. Silently
     * wrong numeric results with no error at all once the function got
     * hot enough to JIT-promote (issue #115), a worse failure mode than
     * #111's, since that one at least raised a catchable error. Note
     * emit_expr's own special-form dispatch (if/let/cond/set!/etc, above
     * this function) does NOT check cc.lookup either, but shadowing one
     * of those keywords is R7RS-nonconformant on the plain interpreter
     * tier too (no tier-specific divergence) -- a separate, pre-existing
     * question, not a JIT-only bug like this one.
     *
     * Also gated on !jit_arith_tainted() (issue #118): a hot function's
     * fast-pathed arithmetic still silently ignored a GLOBAL redefinition
     * of +, -, *, / etc (e.g. (define (+ a b) 99) at top level, after some
     * OTHER function using + was already JIT-compiled) -- cc.lookup only
     * ever consults this codegen's own local scope stack, never
     * GLOBAL_ENV. jit_arith_tainted() is a global, permanent, one-way
     * flag set the instant any watched arithmetic name is ever globally
     * redefined (env.c hooks env_define/env_set); once true, this
     * function -- for every future compilation, not just ones touching
     * the specific redefined name -- must fall through to the generic
     * call path below instead of consulting ARITH2/ARITH1 at all.
     * apply_arr/vm.c's OP_CALL-family fast dispatch (runtime.c) checks
     * the same flag before ever invoking an ALREADY-compiled closure's
     * native code, which is what actually deoptimizes a closure whose
     * baked-in fast path predates the taint. */
    if (vis_symbol(fn_expr) && !cc.lookup(as_sym(fn_expr)->data) && !jit_arith_tainted()) {
        std::string op_nm = as_sym(fn_expr)->data;

        /* Variadic fold: (+), (*) → identity; (- x) → negate; (op a b c…) → fold */
        {
            auto it = ARITH2.find(op_nm);
            /* Count arguments */
            int argc = 0;
            for (val_t a = args; vis_pair(a); a = as_pair(a)->cdr) ++argc;
            /* The left fold below is only right for the arithmetic
             * operators. A comparison chains instead: (<= a b c) means
             * (and (<= a b) (<= b c)), not (<= (<= a b) c), which
             * compared a boolean with c and raised a wrong-type error
             * once the function was JIT-compiled (#309). (< x) and (<) are
             * #t, (-) / (/) are arity errors, and (+ x) / (* x) must still
             * type-check x, so those shapes also go through the generic call
             * to the real primitive. */
            bool is_cmp = op_nm == "<" || op_nm == ">" || op_nm == "<=" ||
                          op_nm == ">=" || op_nm == "=";
            bool generic_only = (is_cmp && argc != 2) ||
                                ((op_nm == "-" || op_nm == "/") && argc == 0) ||
                                ((op_nm == "+" || op_nm == "*") && argc == 1);
            if (it != ARITH2.end() && !generic_only) {

                if (argc == 1) {
                    /* (+ v) → v;  (* v) → v;  (- v) → num_sub(0,v);  (/ v) → num_div(1,v) */
                    Value *v = emit_expr(cc, as_pair(args)->car);
                    if (op_nm == "-") {
                        auto *ft = FunctionType::get(cc.i64_t, {cc.i64_t, cc.i64_t}, false);
                        auto *fn = declare_helper(cc.M, "num_sub", ft);
                        Value *zero = ConstantInt::get(cc.i64_t,
                            (uint64_t)vfix(0));
                        return emit_statepoint_call(cc, fn, ft, {zero, v});
                    }
                    if (op_nm == "/") {
                        auto *ft = FunctionType::get(cc.i64_t, {cc.i64_t, cc.i64_t}, false);
                        auto *fn = declare_helper(cc.M, "num_div", ft);
                        Value *one = ConstantInt::get(cc.i64_t,
                            (uint64_t)vfix(1));
                        return emit_statepoint_call(cc, fn, ft, {one, v});
                    }
                    return v; /* (+) and (*) identity */
                }

                if (argc >= 2) {
                    /* Fold left: (op a b c) → op(op(a,b),c) */
                    auto *ft = FunctionType::get(cc.i64_t, {cc.i64_t, cc.i64_t}, false);
                    auto *fn = declare_helper(cc.M, it->second, ft);
                    val_t cur = args;
                    Value *acc = emit_expr(cc, as_pair(cur)->car);
                    cur = as_pair(cur)->cdr;
                    while (vis_pair(cur)) {
                        Value *rhs = emit_expr(cc, as_pair(cur)->car);
                        acc = emit_statepoint_call(cc, fn, ft, {acc, rhs});
                        cur = as_pair(cur)->cdr;
                    }
                    return acc;
                }
                /* argc == 0: (+) → 0, (*) → 1 */
                if (op_nm == "*")
                    return ConstantInt::get(cc.i64_t, (uint64_t)vfix(1));
                return ConstantInt::get(cc.i64_t, (uint64_t)vfix(0));
            }
        }

        /* ---- Direct 1-arg numeric (single arg) ---- */
        if (vis_pair(args) && vis_nil(as_pair(args)->cdr)) {
            auto it = ARITH1.find(op_nm);
            if (it != ARITH1.end()) {
                Value *a = emit_expr(cc, as_pair(args)->car);
                auto *ft = FunctionType::get(cc.i64_t, {cc.i64_t}, false);
                auto *fn = declare_helper(cc.M, it->second, ft);
                return emit_statepoint_call(cc, fn, ft, {a});
            }
        }
    }

    /* ---- Generic call through apply_arr ---- */
    Value *callee_v = emit_expr(cc, fn_expr);
    SmallVector<Value *, 8> arg_vals;
    for (val_t a = args; vis_pair(a); a = as_pair(a)->cdr)
        arg_vals.push_back(emit_expr(cc, as_pair(a)->car));
    return emit_apply(cc, callee_v, arg_vals);
}

/* ---- Free variable analysis ---- */

/* Nesting limit for the source walks below (collect_free_vars,
 * scan_captures). Deeper input makes the compile fail -- the caller falls
 * back to bytecode -- instead of overflowing the C stack. */
static const int JIT_SCAN_DEPTH_MAX = 2000;   /* code generation itself
                                                 * (emit_expr) uses about two
                                                 * C frames per level and has
                                                 * no guard of its own: it
                                                 * crashed at ~6,000-7,000 */

/* (name expr) binding lists: every element a pair whose car is a symbol and
 * whose cdr is a pair. */
static bool well_formed_bindings(val_t b) {
    for (; vis_pair(b); b = as_pair(b)->cdr) {
        val_t bnd = as_pair(b)->car;
        if (!vis_pair(bnd) || !vis_symbol(as_pair(bnd)->car) || !vis_pair(as_pair(bnd)->cdr))
            return false;
    }
    return vis_nil(b);
}

/*
 * Collect the free variables of `expr` (relative to `bound`) into `free`.
 * Every special-form case first checks the form has the shape it expects;
 * anything else -- a malformed form, or data that only looks like one, such
 * as a case datum ((lambda) 'x) or a quasiquote template `(let ,b ,@body)
 * -- goes to the generic walk below, which only follows real pairs. That
 * can only add free names, never miss one, which is the safe direction.
 * Before this, such data crashed the process (as_pair on a non-pair) as
 * soon as the function holding it got hot.
 */
static void collect_free_vars(val_t expr,
                               const std::unordered_set<std::string> &bound,
                               std::unordered_set<std::string> &free,
                               int depth = 0) {
    if (depth > JIT_SCAN_DEPTH_MAX)
        throw std::runtime_error("JIT: expression nesting too deep");
    if (vis_symbol(expr)) {
        std::string n = as_sym(expr)->data;
        if (!bound.count(n)) free.insert(n);
        return;
    }
    if (!vis_pair(expr)) return;

    /* Translate Akkadian/cuneiform synonyms the same way emit_expr does, so
     * e.g. epēšum is treated as lambda here too (issue #291 review). */
    val_t op  = lang_translate(as_pair(expr)->car);
    val_t rst = as_pair(expr)->cdr;
    int   d   = depth + 1;

    if (vis_symbol(op)) {
        val_t s = op;
        if (s == S("quote")) return;

        if (s == S("lambda") && vis_pair(rst)) {
            val_t params = as_pair(rst)->car;
            val_t body   = as_pair(rst)->cdr;
            auto nb = bound;
            val_t p = params;
            while (vis_pair(p)) {
                if (vis_symbol(as_pair(p)->car))
                    nb.insert(as_sym(as_pair(p)->car)->data);
                p = as_pair(p)->cdr;
            }
            if (vis_symbol(p)) nb.insert(as_sym(p)->data);
            for (val_t e = body; vis_pair(e); e = as_pair(e)->cdr)
                collect_free_vars(as_pair(e)->car, nb, free, d);
            return;
        }

        if (s == S("let") && vis_pair(rst)) {
            val_t bindings = as_pair(rst)->car;
            val_t body     = as_pair(rst)->cdr;
            if (vis_symbol(bindings) && vis_pair(body) &&
                well_formed_bindings(as_pair(body)->car)) {
                /* named let */
                std::string loop_nm = as_sym(bindings)->data;
                val_t real_b    = as_pair(body)->car;
                val_t real_body = as_pair(body)->cdr;
                for (val_t b = real_b; vis_pair(b); b = as_pair(b)->cdr)
                    collect_free_vars(as_pair(as_pair(as_pair(b)->car)->cdr)->car, bound, free, d);
                auto nb = bound;
                nb.insert(loop_nm);
                for (val_t b = real_b; vis_pair(b); b = as_pair(b)->cdr)
                    nb.insert(as_sym(as_pair(as_pair(b)->car)->car)->data);
                for (val_t e = real_body; vis_pair(e); e = as_pair(e)->cdr)
                    collect_free_vars(as_pair(e)->car, nb, free, d);
                return;
            }
            if (well_formed_bindings(bindings)) {
                auto nb = bound;
                for (val_t b = bindings; vis_pair(b); b = as_pair(b)->cdr) {
                    val_t bnd = as_pair(b)->car;
                    collect_free_vars(as_pair(as_pair(bnd)->cdr)->car, bound, free, d);
                    nb.insert(as_sym(as_pair(bnd)->car)->data);
                }
                for (val_t e = body; vis_pair(e); e = as_pair(e)->cdr)
                    collect_free_vars(as_pair(e)->car, nb, free, d);
                return;
            }
        }

        if ((s == S("let*") || s == S("letrec") || s == S("letrec*")) &&
            vis_pair(rst) && well_formed_bindings(as_pair(rst)->car)) {
            val_t bindings = as_pair(rst)->car;
            val_t body     = as_pair(rst)->cdr;
            /* letrec/letrec*: every name is in scope in every init. let*:
             * a name is in scope only AFTER its own init, so (let* ((x (+ x
             * 1))) ...) reads the OUTER x -- binding it first made that x
             * look bound here, so emit_lambda did not capture it and the JIT
             * compiled it as a global reference (wrong results). */
            bool sequential = (s == S("let*"));
            auto nb = bound;
            if (!sequential)
                for (val_t b = bindings; vis_pair(b); b = as_pair(b)->cdr)
                    nb.insert(as_sym(as_pair(as_pair(b)->car)->car)->data);
            for (val_t b = bindings; vis_pair(b); b = as_pair(b)->cdr) {
                val_t bnd = as_pair(b)->car;
                collect_free_vars(as_pair(as_pair(bnd)->cdr)->car, nb, free, d);
                if (sequential) nb.insert(as_sym(as_pair(bnd)->car)->data);
            }
            for (val_t e = body; vis_pair(e); e = as_pair(e)->cdr)
                collect_free_vars(as_pair(e)->car, nb, free, d);
            return;
        }

        if (s == S("define") && vis_pair(rst)) {
            val_t first = as_pair(rst)->car;
            if (vis_symbol(first) && vis_pair(as_pair(rst)->cdr)) {
                collect_free_vars(as_pair(as_pair(rst)->cdr)->car, bound, free, d);
                return;
            }
            if (vis_pair(first)) {
                auto nb = bound;
                val_t p = as_pair(first)->cdr;
                for (; vis_pair(p); p = as_pair(p)->cdr)
                    if (vis_symbol(as_pair(p)->car))
                        nb.insert(as_sym(as_pair(p)->car)->data);
                if (vis_symbol(p)) nb.insert(as_sym(p)->data);
                for (val_t e = as_pair(rst)->cdr; vis_pair(e); e = as_pair(e)->cdr)
                    collect_free_vars(as_pair(e)->car, nb, free, d);
                return;
            }
        }

        if (s == S("set!") && vis_pair(rst) && vis_symbol(as_pair(rst)->car) &&
            vis_pair(as_pair(rst)->cdr)) {
            std::string n = as_sym(as_pair(rst)->car)->data;
            if (!bound.count(n)) free.insert(n);
            collect_free_vars(as_pair(as_pair(rst)->cdr)->car, bound, free, d);
            return;
        }
    }

    /* Default (and every malformed shape above): recurse on every subform. */
    collect_free_vars(as_pair(expr)->car, bound, free, d);
    for (val_t e = rst; vis_pair(e); e = as_pair(e)->cdr)
        collect_free_vars(as_pair(e)->car, bound, free, d);
}

/* ---- Captured-variable assignment check (issue #291) ---- */
/*
 * emit_lambda copies a captured variable into the new closure unless the
 * binding is already a cell (letrec / named let / internal define). So if
 * a local variable is captured by a nested lambda and also changed with
 * set! -- inside that lambda or outside it -- the two sides each have
 * their own copy and stop seeing each other's changes: silently wrong
 * results (a JIT'd counter or accumulator). Until such variables get
 * cells, refuse to compile any form where it can happen; the caller falls
 * back to the bytecode VM, which shares variables correctly.
 *
 * The check is by name and ignores shadowing, so it can refuse code that
 * would have been fine. That only costs speed, never correctness.
 */
namespace {
struct CaptureScan {
    std::unordered_set<std::string> assigned;  /* targets of set!          */
    std::unordered_set<std::string> binders;   /* names bound locally      */
    std::vector<std::pair<val_t, val_t>> lambdas; /* (params, body) pairs  */
};
}

static void add_param_names(val_t params, std::unordered_set<std::string> &out) {
    val_t p = params;
    for (; vis_pair(p); p = as_pair(p)->cdr)
        if (vis_symbol(as_pair(p)->car)) out.insert(as_sym(as_pair(p)->car)->data);
    if (vis_symbol(p)) out.insert(as_sym(p)->data);
}

static void scan_captures(val_t e, CaptureScan &cs, int depth = 0) {
    if (!vis_pair(e)) return;
    if (depth > JIT_SCAN_DEPTH_MAX)
        throw std::runtime_error("JIT: expression nesting too deep");
    /* emit_expr compiles Akkadian/cuneiform synonyms (šanûm = set!,
     * epēšum = lambda, leqûm = let, ...) as the English forms, so the
     * scan must see them the same way or they bypass this check. */
    val_t op  = lang_translate(as_pair(e)->car);
    val_t rst = as_pair(e)->cdr;
    if (vis_symbol(op)) {
        if (op == S("quote")) return;
        if (op == S("set!") && vis_pair(rst) && vis_symbol(as_pair(rst)->car))
            cs.assigned.insert(as_sym(as_pair(rst)->car)->data);
        if (op == S("lambda") && vis_pair(rst)) {
            add_param_names(as_pair(rst)->car, cs.binders);
            cs.lambdas.emplace_back(as_pair(rst)->car, as_pair(rst)->cdr);
        }
        if (op == S("define") && vis_pair(rst)) {
            val_t target = as_pair(rst)->car;
            if (vis_pair(target)) {           /* (define (name . params) body...) */
                if (vis_symbol(as_pair(target)->car))
                    cs.binders.insert(as_sym(as_pair(target)->car)->data);
                add_param_names(as_pair(target)->cdr, cs.binders);
                cs.lambdas.emplace_back(as_pair(target)->cdr, as_pair(rst)->cdr);
            } else if (vis_symbol(target)) {
                cs.binders.insert(as_sym(target)->data);
            }
        }
        if ((op == S("let") || op == S("let*") || op == S("letrec") ||
             op == S("letrec*") || op == S("do")) && vis_pair(rst)) {
            val_t bindings = as_pair(rst)->car;
            if (vis_symbol(bindings)) {       /* named let */
                cs.binders.insert(as_sym(bindings)->data);
                val_t b2 = as_pair(rst)->cdr;
                bindings = vis_pair(b2) ? as_pair(b2)->car : V_NIL;
            }
            for (val_t b = bindings; vis_pair(b); b = as_pair(b)->cdr) {
                val_t bnd = as_pair(b)->car;
                if (vis_pair(bnd) && vis_symbol(as_pair(bnd)->car))
                    cs.binders.insert(as_sym(as_pair(bnd)->car)->data);
            }
        }
    }
    for (val_t x = e; vis_pair(x); x = as_pair(x)->cdr)
        scan_captures(as_pair(x)->car, cs, depth + 1);
}

/* Throws (so the caller falls back to bytecode) if any form in `forms`
 * (a list) has a local variable that is both captured and assigned. */
static void reject_captured_assignment(val_t forms, val_t params = V_NIL) {
    CaptureScan cs;
    add_param_names(params, cs.binders);
    for (val_t f = forms; vis_pair(f); f = as_pair(f)->cdr)
        scan_captures(as_pair(f)->car, cs);

    /* A local named like a special form makes emit_expr compile its calls
     * as plain calls (#557, #566). collect_free_vars, scan_captures and
     * self_calls_all_tail still classify by the head symbol alone, so they
     * would miss captures or approve a non-tail self-call. Rather than
     * teach each walker the scope, stay on bytecode when it happens. */
    static const char *const forms_hidden[] = {
        "quote", "quasiquote", "lambda", "define", "set!", "let", "let*",
        "letrec", "letrec*", "do", "if", "cond", "case", "and", "or",
        "when", "unless", "begin", "named-lambda", "define-values",
        "let-values", "let*-values", "receive", "guard", "delay",
        "delay-force", "make-promise", "parameterize", "case-lambda", nullptr };
    for (const char *const *f = forms_hidden; *f; ++f)
        if (cs.binders.count(*f) || compiler_global_hides_form(sym_intern_cstr(*f)))   /* #557 */
            throw std::runtime_error(
                std::string("JIT: a local named '") + *f +
                "' hides a special form; staying on bytecode (#566)");

    if (cs.assigned.empty()) return;
    for (auto &lam : cs.lambdas) {
        std::unordered_set<std::string> bound, free;
        add_param_names(lam.first, bound);
        for (val_t e = lam.second; vis_pair(e); e = as_pair(e)->cdr)
            collect_free_vars(as_pair(e)->car, bound, free);
        for (auto &n : free)
            if (cs.assigned.count(n) && cs.binders.count(n))
                throw std::runtime_error(
                    "JIT: local variable '" + n + "' is captured by a lambda "
                    "and assigned with set!; staying on bytecode (issue #291)");
    }
}

/* ---- Named-let self-call position check (issue #370) ---- */
/*
 * emit_call compiles a call to a named let's own name as a jump back to the
 * top of the loop. That is only right when the call is in tail position of
 * the loop body: a jump never comes back, so anything that should run after
 * the call returns is lost (silently wrong results, or IR that fails
 * verification). self_calls_all_tail returns true only if every use of
 * `name` in `expr` is a call in tail position; the caller refuses to compile
 * the function otherwise and it stays on bytecode.
 *
 * `tail` says whether `expr` itself is in tail position of the loop body.
 * Forms this walk does not know (macros, unsupported special forms, data
 * that only looks like code) get the generic treatment: every subform is
 * non-tail. A form that rebinds `name` is handled conservatively -- at
 * worst the function is refused, which only costs speed.
 */
static bool self_calls_all_tail(val_t expr, val_t name, bool tail, int depth = 0);

static bool self_calls_seq(val_t forms, val_t name, bool tail, int depth) {
    for (val_t e = forms; vis_pair(e); e = as_pair(e)->cdr) {
        bool last = !vis_pair(as_pair(e)->cdr);
        if (!self_calls_all_tail(as_pair(e)->car, name, tail && last, depth))
            return false;
    }
    return true;
}

static bool params_bind(val_t params, val_t name) {
    val_t p = params;
    for (; vis_pair(p); p = as_pair(p)->cdr)
        if (as_pair(p)->car == name) return true;
    return p == name;
}

static bool self_calls_all_tail(val_t expr, val_t name, bool tail, int depth) {
    if (depth > JIT_SCAN_DEPTH_MAX)
        throw std::runtime_error("JIT: expression nesting too deep");
    if (vis_symbol(expr)) return expr != name;   /* used as a value */
    if (!vis_pair(expr)) return true;

    val_t op  = lang_translate(as_pair(expr)->car);
    val_t rst = as_pair(expr)->cdr;
    int   d   = depth + 1;

    if (op == name) {                            /* a self-call */
        if (!tail) return false;
        return self_calls_seq(rst, name, false, d);
    }

    if (vis_symbol(op)) {
        if (op == S("quote")) return true;

        if (op == S("if") && vis_pair(rst)) {
            if (!self_calls_all_tail(as_pair(rst)->car, name, false, d)) return false;
            for (val_t b = as_pair(rst)->cdr; vis_pair(b); b = as_pair(b)->cdr)
                if (!self_calls_all_tail(as_pair(b)->car, name, tail, d)) return false;
            return true;
        }

        if (op == S("begin") || op == S("and") || op == S("or"))
            return self_calls_seq(rst, name, tail, d);

        if ((op == S("when") || op == S("unless")) && vis_pair(rst))
            return self_calls_all_tail(as_pair(rst)->car, name, false, d) &&
                   self_calls_seq(as_pair(rst)->cdr, name, tail, d);

        if (op == S("cond")) {
            for (val_t c = rst; vis_pair(c); c = as_pair(c)->cdr) {
                val_t clause = as_pair(c)->car;
                if (!vis_pair(clause)) {
                    if (!self_calls_all_tail(clause, name, false, d)) return false;
                    continue;
                }
                val_t test = as_pair(clause)->car;
                val_t body = as_pair(clause)->cdr;
                bool arrow = false;   /* (test => proc), (gen guard => proc) */
                for (val_t b = body; vis_pair(b); b = as_pair(b)->cdr)
                    if (as_pair(b)->car == S("=>")) arrow = true;
                if (arrow) {
                    /* proc is called afterwards: nothing here is tail. */
                    if (!self_calls_seq(clause, name, false, d)) return false;
                    continue;
                }
                if (test != S("else") && !self_calls_all_tail(test, name, false, d))
                    return false;
                if (!self_calls_seq(body, name, tail, d)) return false;
            }
            return true;
        }

        if (op == S("case") && vis_pair(rst)) {
            if (!self_calls_all_tail(as_pair(rst)->car, name, false, d)) return false;
            for (val_t c = as_pair(rst)->cdr; vis_pair(c); c = as_pair(c)->cdr) {
                val_t clause = as_pair(c)->car;
                if (!vis_pair(clause)) {
                    if (!self_calls_all_tail(clause, name, false, d)) return false;
                    continue;
                }
                /* car is a datum list (or else): data, not code. In
                 * (data => proc), proc is called afterwards: not tail. */
                val_t cbody = as_pair(clause)->cdr;
                bool arrow = vis_pair(cbody) && as_pair(cbody)->car == S("=>");
                if (!self_calls_seq(cbody, name, tail && !arrow, d)) return false;
            }
            return true;
        }

        if (op == S("lambda") && vis_pair(rst)) {
            if (params_bind(as_pair(rst)->car, name)) return true;   /* shadowed */
            return self_calls_seq(as_pair(rst)->cdr, name, false, d);
        }

        if (op == S("let") && vis_pair(rst)) {
            val_t first = as_pair(rst)->car;
            val_t body  = as_pair(rst)->cdr;
            val_t bindings = first;
            bool shadowed = false;
            if (vis_symbol(first) && vis_pair(body) &&
                well_formed_bindings(as_pair(body)->car)) {       /* named let */
                shadowed = (first == name);
                bindings = as_pair(body)->car;
                body     = as_pair(body)->cdr;
            } else if (!well_formed_bindings(first)) {
                return self_calls_seq(expr, name, false, d);
            }
            for (val_t b = bindings; vis_pair(b); b = as_pair(b)->cdr) {
                val_t bnd = as_pair(b)->car;
                if (as_pair(bnd)->car == name) shadowed = true;
                if (!self_calls_all_tail(as_pair(as_pair(bnd)->cdr)->car, name, false, d))
                    return false;
            }
            return shadowed || self_calls_seq(body, name, tail, d);
        }

        if ((op == S("let*") || op == S("letrec") || op == S("letrec*")) &&
            vis_pair(rst) && well_formed_bindings(as_pair(rst)->car)) {
            for (val_t b = as_pair(rst)->car; vis_pair(b); b = as_pair(b)->cdr) {
                val_t bnd = as_pair(b)->car;
                if (as_pair(bnd)->car == name) return false;   /* rebinds: refuse */
                if (!self_calls_all_tail(as_pair(as_pair(bnd)->cdr)->car, name, false, d))
                    return false;
            }
            return self_calls_seq(as_pair(rst)->cdr, name, tail, d);
        }
    }

    /* Everything else -- ordinary calls, define, set!, do, unknown forms,
     * malformed shapes: every subform is a non-tail use. */
    return self_calls_seq(expr, name, false, d);
}

/* ---- Cell allocation ---- */
/*
 * Allocates a GC-managed heap cell initialised to init_val and returns its
 * address as an i64.  Used by letrec / named let so that lambdas capture the
 * cell address rather than the stale #f present at lambda-creation time.
 */
static Value *emit_alloc_cell(CompileCtx &cc, Value *init_val) {
    auto *ft = FunctionType::get(cc.i64_t, { cc.i64_t }, false);
    auto *fn = declare_helper(cc.M, "curry_jit_alloc_cell", ft);
    return emit_statepoint_call(cc, fn, ft, { init_val });
}

/* ---- Lambda emitter ---- */

static std::atomic<uint64_t> g_lambda_seq{0};

static Value *emit_lambda(CompileCtx &cc, val_t params_val, val_t body_val) {
    /* --- Parse parameter list --- */
    std::vector<std::string> fixed_params;
    std::string rest_param;
    bool has_rest = false;

    if (vis_symbol(params_val)) {
        rest_param = as_sym(params_val)->data;
        has_rest   = true;
    } else {
        val_t p = params_val;
        while (vis_pair(p)) {
            val_t pn = as_pair(p)->car;
            if (!vis_symbol(pn))
                throw std::runtime_error("lambda: non-symbol parameter");
            fixed_params.push_back(as_sym(pn)->data);
            p = as_pair(p)->cdr;
        }
        if (vis_symbol(p)) {
            rest_param = as_sym(p)->data;
            has_rest   = true;
        }
    }

    /* --- Free variable analysis --- */
    std::unordered_set<std::string> bound_by(fixed_params.begin(),
                                               fixed_params.end());
    if (has_rest) bound_by.insert(rest_param);

    std::unordered_set<std::string> free_set;
    for (val_t e = body_val; vis_pair(e); e = as_pair(e)->cdr)
        collect_free_vars(as_pair(e)->car, bound_by, free_set);

    std::vector<std::string> captured;
    std::vector<bool>        captured_is_cell;
    for (const auto &nm : free_set) {
        if (Binding *b = cc.lookup(nm)) {
            captured.push_back(nm);
            captured_is_cell.push_back(b->is_cell);
        }
    }

    /* --- Emit the lambda as a new LLVM function in the same module ---
     * ABI: i64 fn(i32 argc, ptr argv, ptr caps) */
    std::string fn_name = "lambda_" + std::to_string(g_lambda_seq.fetch_add(1));

    auto *lambda_ft = FunctionType::get(
        cc.i64_t, { cc.i32_t, cc.ptr_t, cc.ptr_t }, false);
    auto *lambda_fn = Function::Create(
        lambda_ft, Function::ExternalLinkage, fn_name, cc.M);
    lambda_fn->setGC("curry-statepoint");
    lambda_fn->addFnAttr(Attribute::NoUnwind);

    /* Save caller's insertion point. */
    BasicBlock *saved_bb = cc.B.GetInsertBlock();
    BasicBlock::iterator saved_ip = cc.B.GetInsertPoint();

    BasicBlock::Create(cc.llvm_ctx, "entry", lambda_fn);
    CompileCtx lcc(cc.llvm_ctx, cc.M, lambda_fn, /*top_level=*/false);

    auto *argc_arg = lambda_fn->getArg(0); argc_arg->setName("argc");
    auto *argv_arg = lambda_fn->getArg(1); argv_arg->setName("argv");
    auto *caps_arg = lambda_fn->getArg(2); caps_arg->setName("caps");

    emit_arity_check(lcc, argc_arg, (int)fixed_params.size(), has_rest);

    lcc.push_scope();

    /* Load captured values from the caps array.
     * Cell-typed caps carry a cell address; the binding is marked is_cell=true
     * so that reads/writes go through the cell indirection. */
    for (int i = 0; i < (int)captured.size(); ++i) {
        auto *gep = lcc.B.CreateGEP(lcc.i64_t, caps_arg,
                                     ConstantInt::get(lcc.i32_t, i));
        auto *cell_or_val = lcc.B.CreateLoad(lcc.i64_t, gep, captured[i]);
        auto *slot = lcc.alloc_root(captured[i]);
        lcc.B.CreateStore(cell_or_val, slot);
        lcc.bind(captured[i], slot, true, captured_is_cell[i]);
    }

    /* Load fixed parameters from argv. */
    for (int i = 0; i < (int)fixed_params.size(); ++i) {
        const auto &pn = fixed_params[i];
        auto *gep = lcc.B.CreateGEP(lcc.i64_t, argv_arg,
                                     ConstantInt::get(lcc.i32_t, i));
        auto *val = lcc.B.CreateLoad(lcc.i64_t, gep, pn);
        auto *slot = lcc.alloc_root(pn);
        lcc.B.CreateStore(val, slot);
        lcc.bind(pn, slot);
    }

    /* Rest parameter: collect remaining args into a list. */
    if (has_rest) {
        int n_fixed = (int)fixed_params.size();
        auto *list_ft = FunctionType::get(lcc.i64_t,
            { lcc.ptr_t, lcc.i32_t }, false);
        auto *list_fn = declare_helper(lcc.M, "curry_jit_list_tail", list_ft);
        auto *rest_argv = lcc.B.CreateGEP(lcc.i64_t, argv_arg,
                                            ConstantInt::get(lcc.i32_t, n_fixed));
        auto *rest_n   = lcc.B.CreateSub(argc_arg,
                                          ConstantInt::get(lcc.i32_t, n_fixed));
        auto *rest_val = emit_statepoint_call(lcc, list_fn, list_ft,
                                               { rest_argv, rest_n });
        auto *slot = lcc.alloc_root(rest_param);
        lcc.B.CreateStore(rest_val, slot);
        lcc.bind(rest_param, slot);
    }

    /* Emit body (handles internal defines via emit_body). */
    Value *result = emit_body(lcc, body_val);
    if (!lcc.terminated()) lcc.B.CreateRet(result);
    lcc.pop_scope();

    /* Restore enclosing function's insertion point. */
    cc.B.SetInsertPoint(saved_bb, saved_ip);

    /* --- At call site: build capture array and create a JIT closure --- */
    Value *caps_ptr;
    if (!captured.empty()) {
        caps_ptr = cc.alloc_entry_array((uint32_t)captured.size(), "caps");
        for (int i = 0; i < (int)captured.size(); ++i) {
            Binding *cb = cc.lookup(captured[i]);
            /* See emit_expr's symbol-reference case for why a named let's
             * own sentinel binding (Binding::is_named_let) must never be
             * treated as a real, storable slot -- collect_free_vars'
             * default case recurses into a call's operator position too,
             * so a nested lambda merely CALLING an enclosing named let's
             * own name (rather than being the loop body itself) can list
             * that name as something needing capture. */
            if (cb->is_named_let)
                throw std::runtime_error(
                    "JIT: a named let's own name cannot be captured by a nested lambda");
            auto *cv = cc.B.CreateLoad(cc.i64_t, cb->slot, captured[i]);
            cc.B.CreateStore(cv, cc.B.CreateGEP(cc.i64_t, caps_ptr,
                                                  ConstantInt::get(cc.i32_t, i)));
        }
    } else {
        caps_ptr = ConstantPointerNull::get(cast<PointerType>(cc.ptr_t));
    }

    auto *make_ft = FunctionType::get(cc.i64_t,
        { cc.ptr_t, cc.i32_t, cc.ptr_t }, false);
    auto *make_fn = declare_helper(cc.M, "curry_jit_make_closure", make_ft);
    return emit_statepoint_call(cc, make_fn, make_ft,
        { lambda_fn,
          ConstantInt::get(cc.i32_t, (int)captured.size()),
          caps_ptr });
}

/* ---- Body emitter (handles internal defines as letrec*) ---- */

static void require_form_shape(val_t op, val_t rst);

static Value *emit_body(CompileCtx &cc, val_t forms) {
    /* Pre-scan leading defines: collect (name, init-expr) pairs.
     * Skipped at top level — defines there go to global env via emit_expr. */
    struct DefSpec { std::string name; val_t init; };
    std::vector<DefSpec> defs;
    val_t rest = forms;

    if (!cc.top_level) {
        while (vis_pair(rest)) {
            val_t form = as_pair(rest)->car;
            if (!vis_pair(form)) break;
            val_t op = as_pair(form)->car;
            if (!vis_symbol(op) || op != S("define")) break;
            if (cc.lookup(as_sym(op)->data)) break;   /* a local named define (#557) */
            require_form_shape(op, as_pair(form)->cdr);   /* #576 */

            val_t first = as_pair(as_pair(form)->cdr)->car;
            if (vis_symbol(first)) {
                defs.push_back({ as_sym(first)->data,
                                 as_pair(as_pair(as_pair(form)->cdr)->cdr)->car });
            } else if (vis_pair(first)) {
                val_t name_sym = as_pair(first)->car;
                val_t params   = as_pair(first)->cdr;
                val_t body2    = as_pair(as_pair(form)->cdr)->cdr;
                val_t lam_form = scm_cons(S("lambda"), scm_cons(params, body2));
                defs.push_back({ as_sym(name_sym)->data, lam_form });
            } else {
                break;
            }
            rest = as_pair(rest)->cdr;
        }
    }

    if (!defs.empty()) {
        /* Internal defines: letrec* semantics with GC cells so that
         * mutually-recursive lambdas capture cell addresses, not stale #f. */
        for (auto &d : defs) {
            auto *slot = cc.alloc_root(d.name);
            Value *cell = emit_alloc_cell(cc, cc.V_FALSE_c);
            cc.B.CreateStore(cell, slot);
            cc.bind(d.name, slot, true, /*is_cell=*/true);
        }
        for (auto &d : defs) {
            Value *v = emit_expr(cc, d.init);
            Value *cell_addr = cc.B.CreateLoad(cc.i64_t, cc.lookup(d.name)->slot);
            Value *cell_ptr  = cc.B.CreateIntToPtr(cell_addr, cc.ptr_t);
            cc.B.CreateStore(v, cell_ptr);
        }
    }

    Value *result = cc.V_VOID_c;
    for (val_t e = rest; vis_pair(e); e = as_pair(e)->cdr)
        result = emit_expr(cc, as_pair(e)->car);
    return result;
}

/* ---- and / or ---- */

static Value *emit_and(CompileCtx &cc, val_t args) {
    if (vis_nil(args)) return cc.V_TRUE_c;

    auto *slot    = cc.alloc_root("and_r");
    auto *done_bb = BasicBlock::Create(cc.llvm_ctx, "and_done", cc.fn);

    val_t a = args;
    while (vis_pair(a)) {
        Value *v = emit_expr(cc, as_pair(a)->car);
        if (!cc.terminated()) cc.B.CreateStore(v, slot);
        a = as_pair(a)->cdr;
        if (vis_nil(a)) break;
        auto *next = BasicBlock::Create(cc.llvm_ctx, "and_next", cc.fn);
        if (!cc.terminated())
            cc.B.CreateCondBr(cc.B.CreateICmpEQ(v, cc.V_FALSE_c), done_bb, next);
        cc.B.SetInsertPoint(next);
    }
    cc.branch_if_open(done_bb);
    cc.B.SetInsertPoint(done_bb);
    return cc.B.CreateLoad(cc.i64_t, slot, "and_result");
}

static Value *emit_or(CompileCtx &cc, val_t args) {
    if (vis_nil(args)) return cc.V_FALSE_c;

    auto *slot    = cc.alloc_root("or_r");
    cc.B.CreateStore(cc.V_FALSE_c, slot);
    auto *done_bb = BasicBlock::Create(cc.llvm_ctx, "or_done", cc.fn);

    val_t a = args;
    while (vis_pair(a)) {
        Value *v = emit_expr(cc, as_pair(a)->car);
        if (!cc.terminated()) cc.B.CreateStore(v, slot);
        a = as_pair(a)->cdr;
        if (vis_nil(a)) break;
        auto *next = BasicBlock::Create(cc.llvm_ctx, "or_next", cc.fn);
        if (!cc.terminated())
            cc.B.CreateCondBr(cc.B.CreateICmpNE(v, cc.V_FALSE_c), done_bb, next);
        cc.B.SetInsertPoint(next);
    }
    cc.branch_if_open(done_bb);
    cc.B.SetInsertPoint(done_bb);
    return cc.B.CreateLoad(cc.i64_t, slot, "or_result");
}

/* ---- cond ---- */
/*
 * Uses a result-slot (alloca + store/load) instead of phi nodes so that
 * when a branch is terminated by a named-let backedge we can simply skip
 * the store/branch without corrupting the phi's incoming-value list.
 * LLVM mem2reg converts the slot back to SSA phi nodes at -O1+.
 */

static Value *emit_cond(CompileCtx &cc, val_t clauses);

static Value *emit_cond(CompileCtx &cc, val_t clauses) {
    if (vis_nil(clauses)) return cc.V_VOID_c;

    val_t clause = as_pair(clauses)->car;
    val_t rest   = as_pair(clauses)->cdr;
    val_t test   = as_pair(clause)->car;
    val_t body   = as_pair(clause)->cdr;

    /* (else ...) */
    if (vis_symbol(test) && test == S("else")) {
        Value *r = cc.V_VOID_c;
        for (val_t e = body; vis_pair(e); e = as_pair(e)->cdr)
            r = emit_expr(cc, as_pair(e)->car);
        return r;
    }

    Value *test_v = emit_expr(cc, test);
    auto *result_slot = cc.alloc_root("cond_r");

    /* (test => proc) */
    if (vis_pair(body) && vis_symbol(as_pair(body)->car) &&
        as_pair(body)->car == S("=>")) {
        val_t proc_expr = as_pair(as_pair(body)->cdr)->car;
        auto *test_slot = cc.alloc_root("cond_v");
        cc.B.CreateStore(test_v, test_slot);

        auto *then_bb  = BasicBlock::Create(cc.llvm_ctx, "cond_then", cc.fn);
        auto *else_bb  = BasicBlock::Create(cc.llvm_ctx, "cond_else", cc.fn);
        auto *merge_bb = BasicBlock::Create(cc.llvm_ctx, "cond_mrg",  cc.fn);

        cc.B.CreateCondBr(cc.B.CreateICmpNE(test_v, cc.V_FALSE_c), then_bb, else_bb);

        cc.B.SetInsertPoint(then_bb);
        Value *tv    = cc.B.CreateLoad(cc.i64_t, test_slot);
        Value *proc  = emit_expr(cc, proc_expr);
        Value *then_v = emit_apply(cc, proc, { tv });
        if (!cc.terminated()) { cc.B.CreateStore(then_v, result_slot); cc.B.CreateBr(merge_bb); }

        cc.B.SetInsertPoint(else_bb);
        Value *else_v = emit_cond(cc, rest);
        if (!cc.terminated()) { cc.B.CreateStore(else_v, result_slot); cc.B.CreateBr(merge_bb); }

        cc.B.SetInsertPoint(merge_bb);
        return cc.B.CreateLoad(cc.i64_t, result_slot, "cond_val");
    }

    /* SRFI-61 (generator guard => receiver): not implemented here, and
     * compiling it as an ordinary clause reads `=>` as a variable (#372). */
    for (val_t b = body; vis_pair(b); b = as_pair(b)->cdr)
        if (as_pair(b)->car == S("=>"))
            throw std::runtime_error(
                "JIT: cond clause with a guard and => is not supported");

    /* Normal (test expr...) clause */
    auto *then_bb  = BasicBlock::Create(cc.llvm_ctx, "cond_then", cc.fn);
    auto *else_bb  = BasicBlock::Create(cc.llvm_ctx, "cond_else", cc.fn);
    auto *merge_bb = BasicBlock::Create(cc.llvm_ctx, "cond_mrg",  cc.fn);

    cc.B.CreateCondBr(cc.B.CreateICmpNE(test_v, cc.V_FALSE_c), then_bb, else_bb);

    cc.B.SetInsertPoint(then_bb);
    Value *then_v;
    if (vis_nil(body)) {
        then_v = test_v;   /* (cond (test)) → return test value */
    } else {
        then_v = cc.V_VOID_c;
        for (val_t e = body; vis_pair(e); e = as_pair(e)->cdr)
            then_v = emit_expr(cc, as_pair(e)->car);
    }
    if (!cc.terminated()) { cc.B.CreateStore(then_v, result_slot); cc.B.CreateBr(merge_bb); }

    cc.B.SetInsertPoint(else_bb);
    Value *else_v = emit_cond(cc, rest);
    if (!cc.terminated()) { cc.B.CreateStore(else_v, result_slot); cc.B.CreateBr(merge_bb); }

    cc.B.SetInsertPoint(merge_bb);
    return cc.B.CreateLoad(cc.i64_t, result_slot, "cond_val");
}

/* ---- do ---- */

static Value *emit_do(CompileCtx &cc, val_t rst) {
    val_t var_specs   = as_pair(rst)->car;
    val_t test_clause = as_pair(as_pair(rst)->cdr)->car;
    val_t body        = as_pair(as_pair(rst)->cdr)->cdr;

    val_t test_expr  = as_pair(test_clause)->car;
    val_t result_seq = as_pair(test_clause)->cdr;

    struct VarSpec { std::string name; val_t init; val_t step; bool has_step; };
    std::vector<VarSpec> vars;
    for (val_t vs = var_specs; vis_pair(vs); vs = as_pair(vs)->cdr) {
        val_t spec      = as_pair(vs)->car;
        std::string nm  = as_sym(as_pair(spec)->car)->data;
        val_t init      = as_pair(as_pair(spec)->cdr)->car;
        val_t step_cell = as_pair(as_pair(spec)->cdr)->cdr;
        bool  has_step  = vis_pair(step_cell);
        val_t step      = has_step ? as_pair(step_cell)->car : as_pair(spec)->car;
        vars.push_back({ nm, init, step, has_step });
    }

    auto *loop_bb = BasicBlock::Create(cc.llvm_ctx, "do_loop", cc.fn);
    auto *body_bb = BasicBlock::Create(cc.llvm_ctx, "do_body", cc.fn);
    auto *done_bb = BasicBlock::Create(cc.llvm_ctx, "do_done", cc.fn);

    cc.push_scope();
    std::vector<AllocaInst *> slots;
    for (auto &vs : vars) {
        Value *iv   = emit_expr(cc, vs.init);
        auto  *slot = cc.alloc_root(vs.name);
        cc.B.CreateStore(iv, slot);
        cc.bind(vs.name, slot);
        slots.push_back(slot);
    }
    cc.B.CreateBr(loop_bb);

    cc.B.SetInsertPoint(loop_bb);
    Value *tv   = emit_expr(cc, test_expr);
    cc.B.CreateCondBr(cc.B.CreateICmpNE(tv, cc.V_FALSE_c), done_bb, body_bb);

    cc.B.SetInsertPoint(body_bb);
    for (val_t e = body; vis_pair(e); e = as_pair(e)->cdr)
        emit_expr(cc, as_pair(e)->car);
    /* Compute all step values before storing any (parallel step semantics). */
    std::vector<Value *> new_vals;
    for (int i = 0; i < (int)vars.size(); ++i)
        new_vals.push_back(emit_expr(cc, vars[i].step));
    for (int i = 0; i < (int)vars.size(); ++i)
        cc.B.CreateStore(new_vals[i], slots[i]);
    cc.B.CreateBr(loop_bb);

    cc.B.SetInsertPoint(done_bb);
    Value *result = cc.V_VOID_c;
    for (val_t e = result_seq; vis_pair(e); e = as_pair(e)->cdr)
        result = emit_expr(cc, as_pair(e)->car);
    cc.pop_scope();
    return result;
}

/* ---- Main expression emitter ---- */

/* ---- Special-form shape check (issue #576) ----
 * emit_expr reads operands with as_pair without checking them, so a
 * malformed form such as (define) or (set! 1 2) crashed the process. This
 * checks the shapes those reads rely on and throws, so the JIT falls back
 * to bytecode, which reports the error. */
static void require_form_shape(val_t op, val_t rst) {
    if (!vis_symbol(op)) return;
    struct Min { const char *name; int n; };
    static const Min mins[] = {
        {"quote", 1}, {"cond", 0}, {"if", 2}, {"case", 1}, {"when", 1}, {"unless", 1},
        {"lambda", 2}, {"define", 2}, {"let", 2}, {"let*", 2},
        {"letrec", 2}, {"letrec*", 2}, {"set!", 2}, {"do", 2}, {nullptr, 0} };
    for (const Min *m = mins; m->name; ++m) {
        if (op != S(m->name)) continue;
        int n = 0;
        val_t p = rst;
        for (; vis_pair(p); p = as_pair(p)->cdr) ++n;
        if (p != V_NIL || n < m->n)
            throw std::runtime_error(std::string("JIT: ill-formed ") + m->name);
        if (n == 0) return;
        val_t first = as_pair(rst)->car;
        if (op == S("set!") && !vis_symbol(first))
            throw std::runtime_error("JIT: ill-formed set!");
        if (op == S("define")) {
            if (!vis_symbol(first) && !(vis_pair(first) && vis_symbol(as_pair(first)->car)))
                throw std::runtime_error("JIT: ill-formed define");
        }
        if (op == S("do")) {
            /* (do ((var init [step]) ...) (test expr ...) body ...) */
            val_t test_clause = as_pair(as_pair(rst)->cdr)->car;
            if (!vis_pair(test_clause))
                throw std::runtime_error("JIT: ill-formed do");
            for (val_t b = first; ; b = as_pair(b)->cdr) {
                if (b == V_NIL) break;
                if (!vis_pair(b)) throw std::runtime_error("JIT: ill-formed do");
                val_t spec = as_pair(b)->car;
                if (!vis_pair(spec) || !vis_symbol(as_pair(spec)->car) ||
                    !vis_pair(as_pair(spec)->cdr))
                    throw std::runtime_error("JIT: ill-formed do");
            }
            return;
        }
        if (op == S("cond")) {
            for (val_t c = rst; c != V_NIL; c = as_pair(c)->cdr) {
                if (!vis_pair(c) || !vis_pair(as_pair(c)->car))
                    throw std::runtime_error("JIT: ill-formed cond");
                /* (test => proc) needs the proc */
                val_t body = as_pair(as_pair(c)->car)->cdr;
                if (vis_pair(body) && as_pair(body)->car == S("=>") &&
                    !vis_pair(as_pair(body)->cdr))
                    throw std::runtime_error("JIT: ill-formed cond");
            }
            return;
        }
        if (op == S("case")) {
            /* (case key (datums expr ...) ... [(else expr ...)]) */
            for (val_t c = as_pair(rst)->cdr; c != V_NIL; c = as_pair(c)->cdr) {
                if (!vis_pair(c) || !vis_pair(as_pair(c)->car))
                    throw std::runtime_error("JIT: ill-formed case");
            }
            return;
        }
        if (op == S("let") || op == S("let*") || op == S("letrec") ||
            op == S("letrec*")) {
            val_t b = first;
            if (op == S("let") && vis_symbol(b)) {          /* named let */
                if (n < 3) throw std::runtime_error("JIT: ill-formed let");
                b = as_pair(as_pair(rst)->cdr)->car;
            }
            for (; vis_pair(b); b = as_pair(b)->cdr) {
                val_t bnd = as_pair(b)->car;
                if (!vis_pair(bnd) || !vis_symbol(as_pair(bnd)->car) ||
                    !vis_pair(as_pair(bnd)->cdr))
                    throw std::runtime_error(std::string("JIT: ill-formed ") + m->name);
            }
            if (b != V_NIL)
                throw std::runtime_error(std::string("JIT: ill-formed ") + m->name);
        }
        return;
    }
}

static Value *emit_expr(CompileCtx &cc, val_t expr) {

    /* ---- Symbol — variable reference ---- */
    if (vis_symbol(expr)) {
        const char *name = as_sym(expr)->data;
        if (Binding *b = cc.lookup(name)) {
            /* A named let's own name (Binding::is_named_let) has no real
             * slot -- it exists purely so emit_call's self-call check can
             * ask "does this call mean the loop itself" via ordinary
             * scope-shadowing lookup. Referencing it as a plain VALUE
             * (not calling it) was already unsupported before this
             * sentinel existed -- the bytecode VM has no notion of the
             * loop name as a first-class value either, since curry
             * compiles named-let purely as a backedge construct, never
             * allocating a real closure for the loop name -- but it used
             * to at least compile to SOMETHING (a global-variable lookup
             * that then raised a clean "unbound variable"). Bailing out
             * of JIT compilation entirely here, rather than dereferencing
             * a null slot into invalid IR, preserves that same clean
             * failure mode instead of relying on verifyModule to catch a
             * malformed load. */
            if (b->is_named_let)
                throw std::runtime_error(
                    "JIT: a named let's own name cannot be used as a value");
            if (b->is_cell) {
                Value *cell_addr = cc.B.CreateLoad(cc.i64_t, b->slot,
                                                   std::string(name) + "_cell");
                Value *cell_ptr  = cc.B.CreateIntToPtr(cell_addr, cc.ptr_t);
                return cc.B.CreateLoad(cc.i64_t, cell_ptr, name);
            }
            return cc.B.CreateLoad(cc.i64_t, b->slot, name);
        }
        return emit_global_lookup(cc, expr);
    }

    /* ---- Self-evaluating atoms ---- */
    if (!vis_pair(expr))
        return emit_literal(cc, expr);

    /* Translate an Akkadian/cuneiform special-form synonym to its
     * canonical English symbol before any dispatch below, exactly as
     * eval() does (compiler_classic.c's classify_head does too). Without
     * this, a supported form spelled in Akkadian (e.g. šumma for "if")
     * matched none of the string comparisons below and fell all the way
     * through to the macro/unsupported-form guard and then emit_call,
     * getting silently miscompiled the same way an actual macro call
     * did before that guard existed (issue #111) -- lang_translate() is a
     * no-op for symbols with no registered synonym, including plain
     * English ones, so this is safe to apply unconditionally. */
    val_t op  = lang_translate(as_pair(expr)->car);
    val_t rst = as_pair(expr)->cdr;

    /* A local binding hides a special form of the same name (#557, #566).
     * Only the head as written counts: a local named `if` does not hide
     * the alias spelling of `if`. Such a call is a plain call, and
     * emit_call handles named-let self-calls. */
    if (vis_symbol(as_pair(expr)->car) &&
        cc.lookup(as_sym(as_pair(expr)->car)->data))
        return emit_call(cc, as_pair(expr)->car, rst);

    require_form_shape(op, rst);

    /* ---- (quote datum) ---- */
    if (vis_symbol(op) && op == S("quote"))
        return emit_literal(cc, vis_pair(rst) ? as_pair(rst)->car : V_NIL);

    /* ---- (if test consequent [alternate]) ---- */
    if (vis_symbol(op) && op == S("if")) {
        val_t test = as_pair(rst)->car;
        val_t cons = as_pair(as_pair(rst)->cdr)->car;
        val_t alt  = vis_pair(as_pair(as_pair(rst)->cdr)->cdr)
                       ? as_pair(as_pair(as_pair(rst)->cdr)->cdr)->car
                       : V_VOID;

        Value *tv = emit_expr(cc, test);
        auto *then_bb  = BasicBlock::Create(cc.llvm_ctx, "then", cc.fn);
        auto *else_bb  = BasicBlock::Create(cc.llvm_ctx, "else", cc.fn);
        auto *merge_bb = BasicBlock::Create(cc.llvm_ctx, "merge", cc.fn);
        auto *result_slot = cc.alloc_root("if_r");

        cc.B.CreateCondBr(cc.B.CreateICmpNE(tv, cc.V_FALSE_c), then_bb, else_bb);

        cc.B.SetInsertPoint(then_bb);
        Value *then_v = emit_expr(cc, cons);
        if (!cc.terminated()) { cc.B.CreateStore(then_v, result_slot); cc.B.CreateBr(merge_bb); }

        cc.B.SetInsertPoint(else_bb);
        Value *else_v = emit_expr(cc, alt);
        if (!cc.terminated()) { cc.B.CreateStore(else_v, result_slot); cc.B.CreateBr(merge_bb); }

        cc.B.SetInsertPoint(merge_bb);
        return cc.B.CreateLoad(cc.i64_t, result_slot, "if_result");
    }

    /* ---- (cond clause...) ---- */
    if (vis_symbol(op) && op == S("cond"))
        return emit_cond(cc, rst);

    /* ---- (case key clause...) ---- */
    if (vis_symbol(op) && op == S("case")) {
        val_t key_expr = as_pair(rst)->car;
        val_t clauses  = as_pair(rst)->cdr;
        Value *key_v  = emit_expr(cc, key_expr);
        auto  *key_slot = cc.alloc_root("case_key");
        cc.B.CreateStore(key_v, key_slot);

        auto *lookup_ft  = FunctionType::get(cc.i64_t, { cc.i64_t }, false);
        auto *lookup_fn  = declare_helper(cc.M, "curry_jit_global_lookup", lookup_ft);
        val_t  eqv_sym_v = S("eqv?");
        Value *eqv_proc  = emit_statepoint_call(cc, lookup_fn, lookup_ft,
            { ConstantInt::get(cc.i64_t, (uint64_t)eqv_sym_v) });

        std::function<Value*(val_t)> emit_case_clauses = [&](val_t cls) -> Value * {
            if (vis_nil(cls)) return cc.V_VOID_c;
            val_t clause = as_pair(cls)->car;
            val_t datums = as_pair(clause)->car;
            val_t cbody  = as_pair(clause)->cdr;
            /* (data => proc) would be compiled with `=>` read as a
             * variable (#372). */
            if (vis_pair(cbody) && as_pair(cbody)->car == S("=>"))
                throw std::runtime_error(
                    "JIT: case clause with => is not supported");

            if (vis_symbol(datums) && datums == S("else")) {
                Value *r = cc.V_VOID_c;
                for (val_t e = cbody; vis_pair(e); e = as_pair(e)->cdr)
                    r = emit_expr(cc, as_pair(e)->car);
                return r;
            }

            Value *match_v = cc.V_FALSE_c;
            for (val_t d = datums; vis_pair(d); d = as_pair(d)->cdr) {
                val_t datum = as_pair(d)->car;
                Value *kv = cc.B.CreateLoad(cc.i64_t, key_slot);
                Value *r  = emit_apply(cc, eqv_proc,
                    { kv, emit_literal(cc, datum) });
                auto *slot2 = cc.alloc_root("case_m");
                cc.B.CreateStore(match_v, slot2);
                Value *cur  = cc.B.CreateLoad(cc.i64_t, slot2);
                auto *merged = cc.B.CreateSelect(
                    cc.B.CreateICmpNE(r, cc.V_FALSE_c), cc.V_TRUE_c, cur);
                match_v = merged;
            }

            auto *then_bb  = BasicBlock::Create(cc.llvm_ctx, "case_t", cc.fn);
            auto *else_bb  = BasicBlock::Create(cc.llvm_ctx, "case_e", cc.fn);
            auto *mrg_bb   = BasicBlock::Create(cc.llvm_ctx, "case_m", cc.fn);

            cc.B.CreateCondBr(cc.B.CreateICmpNE(match_v, cc.V_FALSE_c),
                               then_bb, else_bb);

            /* A branch that ended in a named-let self-call (a jump back to
             * the loop) is already terminated and does not reach mrg_bb. */
            cc.B.SetInsertPoint(then_bb);
            Value *tv = cc.V_VOID_c;
            for (val_t e = cbody; vis_pair(e); e = as_pair(e)->cdr)
                tv = emit_expr(cc, as_pair(e)->car);
            bool t_open = !cc.terminated();
            if (t_open) cc.B.CreateBr(mrg_bb);
            BasicBlock *te = cc.B.GetInsertBlock();

            cc.B.SetInsertPoint(else_bb);
            Value *ev = emit_case_clauses(as_pair(cls)->cdr);
            bool e_open = !cc.terminated();
            if (e_open) cc.B.CreateBr(mrg_bb);
            BasicBlock *ee = cc.B.GetInsertBlock();

            cc.B.SetInsertPoint(mrg_bb);
            if (!t_open && !e_open) return cc.V_VOID_c;   /* mrg_bb unreachable */
            auto *phi = cc.B.CreatePHI(cc.i64_t, 2);
            if (t_open) phi->addIncoming(tv, te);
            if (e_open) phi->addIncoming(ev, ee);
            return phi;
        };
        return emit_case_clauses(clauses);
    }

    /* ---- (and e...) ---- */
    if (vis_symbol(op) && op == S("and")) return emit_and(cc, rst);

    /* ---- (or e...) ---- */
    if (vis_symbol(op) && op == S("or"))  return emit_or(cc, rst);

    /* ---- (when test e...) ---- */
    if (vis_symbol(op) && op == S("when")) {
        Value *tv = emit_expr(cc, as_pair(rst)->car);
        auto *then_bb = BasicBlock::Create(cc.llvm_ctx, "when_t", cc.fn);
        auto *done_bb = BasicBlock::Create(cc.llvm_ctx, "when_d", cc.fn);
        /* The value is the last body expression's, or void when the body
         * does not run -- the same as on bytecode. */
        auto *result_slot = cc.alloc_root("when_r");
        cc.B.CreateStore(cc.V_VOID_c, result_slot);
        cc.B.CreateCondBr(cc.B.CreateICmpNE(tv, cc.V_FALSE_c), then_bb, done_bb);
        cc.B.SetInsertPoint(then_bb);
        Value *last = cc.V_VOID_c;
        for (val_t e = as_pair(rst)->cdr; vis_pair(e); e = as_pair(e)->cdr)
            last = emit_expr(cc, as_pair(e)->car);
        /* A tail self-call of a named let has already jumped. */
        if (!cc.terminated()) { cc.B.CreateStore(last, result_slot); cc.B.CreateBr(done_bb); }
        cc.B.SetInsertPoint(done_bb);
        return cc.B.CreateLoad(cc.i64_t, result_slot, "when_val");
    }

    /* ---- (unless test e...) ---- */
    if (vis_symbol(op) && op == S("unless")) {
        Value *tv = emit_expr(cc, as_pair(rst)->car);
        auto *then_bb = BasicBlock::Create(cc.llvm_ctx, "unls_t", cc.fn);
        auto *done_bb = BasicBlock::Create(cc.llvm_ctx, "unls_d", cc.fn);
        /* The value is the last body expression's, or void when the body
         * does not run -- the same as on bytecode. */
        auto *result_slot = cc.alloc_root("unls_r");
        cc.B.CreateStore(cc.V_VOID_c, result_slot);
        cc.B.CreateCondBr(cc.B.CreateICmpEQ(tv, cc.V_FALSE_c), then_bb, done_bb);
        cc.B.SetInsertPoint(then_bb);
        Value *last = cc.V_VOID_c;
        for (val_t e = as_pair(rst)->cdr; vis_pair(e); e = as_pair(e)->cdr)
            last = emit_expr(cc, as_pair(e)->car);
        /* A tail self-call of a named let has already jumped. */
        if (!cc.terminated()) { cc.B.CreateStore(last, result_slot); cc.B.CreateBr(done_bb); }
        cc.B.SetInsertPoint(done_bb);
        return cc.B.CreateLoad(cc.i64_t, result_slot, "unls_val");
    }

    /* ---- (begin e...) ---- */
    if (vis_symbol(op) && op == S("begin")) {
        Value *result = cc.V_VOID_c;
        for (val_t es = rst; vis_pair(es); es = as_pair(es)->cdr)
            result = emit_expr(cc, as_pair(es)->car);
        return result;
    }

    /* ---- (lambda params body...) ---- */
    if (vis_symbol(op) && op == S("lambda")) {
        val_t params = as_pair(rst)->car;
        val_t body   = as_pair(rst)->cdr;
        return emit_lambda(cc, params, body);
    }

    /* ---- (define ...) ---- */
    if (vis_symbol(op) && op == S("define")) {
        val_t first = as_pair(rst)->car;
        std::string nm;
        Value *val_v;

        if (vis_symbol(first)) {
            nm    = as_sym(first)->data;
            val_v = emit_expr(cc, as_pair(as_pair(rst)->cdr)->car);
        } else if (vis_pair(first)) {
            val_t name_sym = as_pair(first)->car;
            val_t params   = as_pair(first)->cdr;
            val_t body2    = as_pair(rst)->cdr;
            nm    = as_sym(name_sym)->data;
            val_v = emit_lambda(cc, params, body2);
        } else {
            throw std::runtime_error("define: invalid form");
        }

        if (cc.top_level) {
            return emit_global_define(cc, S(nm.c_str()), val_v);
        } else {
            if (Binding *b = cc.lookup(nm)) {
                /* See emit_expr's symbol-reference case for why a named
                 * let's own sentinel binding (Binding::is_named_let) must
                 * never be treated as a real, storable slot. */
                if (b->is_named_let)
                    throw std::runtime_error(
                        "JIT: a named let's own name cannot be redefined");
                if (b->is_cell) {
                    Value *cell_addr = cc.B.CreateLoad(cc.i64_t, b->slot);
                    Value *cell_ptr  = cc.B.CreateIntToPtr(cell_addr, cc.ptr_t);
                    cc.B.CreateStore(val_v, cell_ptr);
                } else {
                    cc.B.CreateStore(val_v, b->slot);
                }
            } else {
                auto *slot = cc.alloc_root(nm);
                cc.B.CreateStore(val_v, slot);
                cc.bind(nm, slot);
            }
            return cc.V_VOID_c;
        }
    }

    /* ---- (let bindings body...) and (let name bindings body...) ---- */
    if (vis_symbol(op) && op == S("let")) {
        val_t first = as_pair(rst)->car;

        if (vis_symbol(first)) {
            /* Named let: (let name ((v e)...) body...)
             *
             * Compiled as an LLVM loop with a backedge rather than a recursive
             * lambda, so self-calls become branches (no C-stack growth).
             * When emit_call sees a call to `name` inside the body it stores
             * the new argument values to the variable slots and branches to
             * loop_bb.  Any other tail value stores to result_slot and falls
             * through to exit_bb.
             */
            std::string loop_nm = as_sym(first)->data;
            val_t bindings = as_pair(as_pair(rst)->cdr)->car;
            val_t body     = as_pair(as_pair(rst)->cdr)->cdr;

            /* Issue #370: the loop is compiled as a jump, which is only
             * right for self-calls in tail position. */
            if (!self_calls_seq(body, first, /*tail=*/true, 0))
                throw std::runtime_error(
                    "JIT: named let '" + loop_nm + "' calls itself outside "
                    "tail position; staying on bytecode (issue #370)");

            SmallVector<std::string, 8> var_names;
            SmallVector<val_t, 8>       init_exprs;
            for (val_t b = bindings; vis_pair(b); b = as_pair(b)->cdr) {
                val_t bnd = as_pair(b)->car;
                var_names.push_back(as_sym(as_pair(bnd)->car)->data);
                init_exprs.push_back(as_pair(as_pair(bnd)->cdr)->car);
            }

            auto *loop_bb    = BasicBlock::Create(cc.llvm_ctx, "nlet_loop",   cc.fn);
            auto *exit_bb    = BasicBlock::Create(cc.llvm_ctx, "nlet_exit",   cc.fn);
            auto *result_slot = cc.alloc_root("nlet_result");

            /* Compute every init expression BEFORE the loop's own scope
             * (and its is_named_let sentinel, below) exists -- a named
             * let's inits are evaluated in the ENCLOSING scope, same as
             * an ordinary `let`, so one legitimately referencing an
             * outer binding that happens to share the loop's own name
             * (e.g. `(let ((loop f)) (let loop ((i (loop 5))) ...))`)
             * must still resolve to that outer binding, not to a
             * not-yet-real sentinel for the loop being defined. Emitting
             * these after push_scope/bind_named_let (an earlier version
             * of this fix did) let such an init resolve to the sentinel
             * instead -- a Binding with slot == nullptr -- corrupting
             * the generated IR (caught only by verifyModule/an
             * assertions-disabled LLVM; would segfault inside
             * LoadInst's constructor on an assertions-enabled build).
             * Found by independent review. */
            SmallVector<Value *, 8> init_vals;
            for (int i = 0; i < (int)init_exprs.size(); ++i)
                init_vals.push_back(emit_expr(cc, init_exprs[i]));

            cc.push_scope();
            /* Bind the loop's own name into its own scope as a sentinel
             * (see Binding::is_named_let) -- this makes ordinary,
             * already-correct scope-lookup shadowing rules the single
             * source of truth for emit_call's self-call check below,
             * instead of a second, parallel bookkeeping scheme. */
            cc.bind_named_let(loop_nm);
            std::vector<AllocaInst *> var_slots;
            for (int i = 0; i < (int)var_names.size(); ++i) {
                auto *slot = cc.alloc_root(var_names[i]);
                cc.B.CreateStore(init_vals[i], slot);
                cc.bind(var_names[i], slot);
                var_slots.push_back(slot);
            }

            cc.B.CreateBr(loop_bb);
            cc.B.SetInsertPoint(loop_bb);

            cc.named_lets.push_back(NamedLetCtx{loop_nm, var_slots, loop_bb, exit_bb, result_slot});

            Value *body_result = emit_body(cc, body);

            cc.named_lets.pop_back();

            if (!cc.terminated()) {
                cc.B.CreateStore(body_result, result_slot);
                cc.B.CreateBr(exit_bb);
            }

            cc.pop_scope();
            cc.B.SetInsertPoint(exit_bb);
            return cc.B.CreateLoad(cc.i64_t, result_slot, "nlet_val");
        }

        /* Regular let. */
        val_t bindings = first;
        val_t body     = as_pair(rst)->cdr;
        cc.push_scope();
        for (val_t b = bindings; vis_pair(b); b = as_pair(b)->cdr) {
            val_t bnd = as_pair(b)->car;
            const char *vn = as_sym(as_pair(bnd)->car)->data;
            Value *iv      = emit_expr(cc, as_pair(as_pair(bnd)->cdr)->car);
            auto  *slot    = cc.alloc_root(vn);
            cc.B.CreateStore(iv, slot);
            cc.bind(vn, slot);
        }
        Value *result = emit_body(cc, body);
        cc.pop_scope();
        return result;
    }

    /* ---- (let* bindings body...) ---- */
    if (vis_symbol(op) && op == S("let*")) {
        val_t bindings = as_pair(rst)->car;
        val_t body     = as_pair(rst)->cdr;
        cc.push_scope();
        for (val_t b = bindings; vis_pair(b); b = as_pair(b)->cdr) {
            val_t bnd  = as_pair(b)->car;
            const char *vn = as_sym(as_pair(bnd)->car)->data;
            Value *iv  = emit_expr(cc, as_pair(as_pair(bnd)->cdr)->car);
            auto  *slot = cc.alloc_root(vn);
            cc.B.CreateStore(iv, slot);
            cc.bind(vn, slot);
        }
        Value *result = emit_body(cc, body);
        cc.pop_scope();
        return result;
    }

    /* ---- (letrec / letrec* bindings body...) ---- */
    if (vis_symbol(op) && (op == S("letrec") || op == S("letrec*"))) {
        val_t bindings = as_pair(rst)->car;
        val_t body     = as_pair(rst)->cdr;
        cc.push_scope();
        struct BSpec { std::string name; val_t init; AllocaInst *slot; };
        std::vector<BSpec> specs;
        for (val_t b = bindings; vis_pair(b); b = as_pair(b)->cdr) {
            val_t bnd  = as_pair(b)->car;
            std::string nm = as_sym(as_pair(bnd)->car)->data;
            auto *slot = cc.alloc_root(nm);
            Value *cell = emit_alloc_cell(cc, cc.V_FALSE_c);
            cc.B.CreateStore(cell, slot);
            cc.bind(nm, slot, true, /*is_cell=*/true);
            specs.push_back({ nm, as_pair(as_pair(bnd)->cdr)->car, slot });
        }
        for (auto &sp : specs) {
            Value *v = emit_expr(cc, sp.init);
            Value *cell_addr = cc.B.CreateLoad(cc.i64_t, sp.slot);
            Value *cell_ptr  = cc.B.CreateIntToPtr(cell_addr, cc.ptr_t);
            cc.B.CreateStore(v, cell_ptr);
        }
        Value *result = emit_body(cc, body);
        cc.pop_scope();
        return result;
    }

    /* ---- (set! var val) ---- */
    if (vis_symbol(op) && op == S("set!")) {
        const char *vn   = as_sym(as_pair(rst)->car)->data;
        Value     *val_v = emit_expr(cc, as_pair(as_pair(rst)->cdr)->car);
        if (Binding *b = cc.lookup(vn)) {
            /* See emit_expr's symbol-reference case for why a named let's
             * own sentinel binding (Binding::is_named_let) must never be
             * treated as a real, storable slot. */
            if (b->is_named_let)
                throw std::runtime_error(
                    "JIT: a named let's own name cannot be set!");
            if (b->is_cell) {
                Value *cell_addr = cc.B.CreateLoad(cc.i64_t, b->slot);
                Value *cell_ptr  = cc.B.CreateIntToPtr(cell_addr, cc.ptr_t);
                cc.B.CreateStore(val_v, cell_ptr);
            } else {
                cc.B.CreateStore(val_v, b->slot);
            }
            return cc.V_VOID_c;
        }
        return emit_global_set(cc, S(vn), val_v);
    }

    /* ---- (do var-specs (test result...) body...) ---- */
    if (vis_symbol(op) && op == S("do"))
        return emit_do(cc, rst);

    /* ---- Bail out on macros / unimplemented special forms (issue #111) ----
     * The forms above are everything this codegen understands. Anything
     * else falling through to "procedure call" below either (a) is a user
     * macro invocation -- the operator position holds a T_SYNTAX
     * transformer, not a callable value -- or (b) is a special form
     * curry's own bytecode compiler knows about (compiler_internal.h's
     * SF_* enum) that this JIT tier has simply never implemented
     * (quasiquote, let-values, case-lambda, ...). Compiling either as an
     * ordinary call silently produces wrong results with misleading
     * errors ("apply: not a procedure", "unbound variable") instead of
     * declining JIT promotion, since maybe_jit_bcc compiles a chunk's raw,
     * un-macro-expanded src_lambda with no eligibility check at all.
     * Throwing here is caught by the entry point (curry_jit_eval_expr falls
     * back to the bytecode compiler). The automatic tiering that used to
     * compile a chunk's src_lambda through here, and pinned a refused
     * closure to the interpreter, has been removed: only curry-jit-eval and
     * curry_emit_llvm reach this code now. */
    if (vis_symbol(op) && !cc.lookup(as_sym(op)->data)) {
        static const std::unordered_set<std::string> UNSUPPORTED_FORMS = {
            "quasiquote", "unquote", "unquote-splicing",
            "let-values", "let*-values", "define-values",
            "delay", "delay-force",
            "parameterize", "guard", "with-exception-handler",
            "receive", "define-record-type",
            "define-syntax", "let-syntax", "letrec-syntax",
            "syntax-rules", "cond-expand", "case-lambda",
            "symbolic", "with-assumptions",
            "defined?", "define-rule", "define-ruleset", "define-algebra",
        };
        const char *name = as_sym(op)->data;
        if (UNSUPPORTED_FORMS.count(name))
            throw std::runtime_error(
                std::string("JIT: unsupported special form '") + name + "'");

        /* GLOBAL_ENV-only lookup here is fine: a macro introduced by a
         * let-syntax/letrec-syntax that lexically encloses this closure
         * -- e.g. (let-syntax ((m ...)) (lambda (n) (m n))) -- has no
         * GLOBAL_ENV binding, and the closure's own src_lambda is just
         * the inner (lambda (n) (m n)); the enclosing let-syntax form
         * itself is never part of that captured AST, so it never trips
         * the "let-syntax" entry in UNSUPPORTED_FORMS above either. That
         * gap (issue #114) is closed at the bytecode-compiler level
         * instead, upstream of codegen ever running: resolve_macro
         * (compiler.c) marks Chunk::uses_local_macro (chunk.h) on every
         * chunk from a local-macro reference up to the one owning it. The
         * automatic source JIT used that flag to refuse such chunks before
         * calling this function; it has been removed, and curry-jit-eval and
         * curry_emit_llvm compile a form directly, without a chunk. */
        val_t *slot = env_lookup_slot(GLOBAL_ENV, S(name));
        /* Issue #153: GLOBAL_ENV slot, concurrently writable -- see
         * jit.cpp's curry_jit_global_lookup for the identical fix. */
        if (slot && vis_syntax(env_slot_load(slot)))
            throw std::runtime_error(
                std::string("JIT: macro invocation '") + name + "' not supported");
    }

    /* ---- procedure call ---- */
    return emit_call(cc, op, rst);
}

/* ---- Module entry points ---- */

static std::unique_ptr<llvm::Module> make_module(LLVMContext &llvm_ctx,
                                                   const std::string &name) {
    register_gc_strategy();
    auto M = std::make_unique<llvm::Module>(name, llvm_ctx);
    M->setDataLayout("");
    return M;
}

static Function *make_fn(llvm::Module &M, LLVMContext &ctx,
                          const std::string &name,
                          FunctionType *ft) {
    auto *f = Function::Create(ft, Function::ExternalLinkage, name, M);
    f->setGC("curry-statepoint");
    f->addFnAttr(Attribute::NoUnwind);
    BasicBlock::Create(ctx, "entry", f);
    return f;
}

std::unique_ptr<llvm::Module> codegen_thunk(LLVMContext &llvm_ctx,
                                       val_t thunk,
                                       const std::string &name) {
    if (!vis_closure(thunk))
        throw std::runtime_error("codegen_thunk: not a T_CLOSURE");
    reject_captured_assignment(as_clos(thunk)->body);

    auto M  = make_module(llvm_ctx, name);
    auto *ft = FunctionType::get(Type::getInt64Ty(llvm_ctx), {}, false);
    auto *fn = make_fn(*M, llvm_ctx, name, ft);

    CompileCtx cc(llvm_ctx, *M, fn, /*top_level=*/false);
    cc.push_scope();
    Closure *cl = as_clos(thunk);
    Value *result = emit_body(cc, cl->body);
    cc.pop_scope();
    if (!cc.terminated()) cc.B.CreateRet(result);

    std::string err;
    llvm::raw_string_ostream es(err);
    if (verifyModule(*M, &es))
        throw std::runtime_error("codegen_thunk: " + err);
    return M;
}

std::unique_ptr<llvm::Module> codegen_procedure(LLVMContext &llvm_ctx,
                                           val_t proc,
                                           const std::string &name) {
    if (!vis_closure(proc))
        throw std::runtime_error("codegen_procedure: not a T_CLOSURE");
    reject_captured_assignment(as_clos(proc)->body, as_clos(proc)->params);

    auto M  = make_module(llvm_ctx, name);
    auto *ft = scheme_fn_type(llvm_ctx);
    auto *fn = make_fn(*M, llvm_ctx, name, ft);

    CompileCtx cc(llvm_ctx, *M, fn, /*top_level=*/false);
    auto *argc_arg = fn->getArg(0); argc_arg->setName("argc");
    auto *argv_arg = fn->getArg(1); argv_arg->setName("argv");

    Closure *cl = as_clos(proc);

    /* Fixed parameters, then an optional rest parameter (a dotted tail or
     * a bare symbol), same as emit_lambda. */
    int n_fixed = 0;
    val_t ps = cl->params;
    for (; vis_pair(ps); ps = as_pair(ps)->cdr, ++n_fixed)
        if (!vis_symbol(as_pair(ps)->car))
            throw std::runtime_error("codegen_procedure: non-symbol param");
    bool has_rest = vis_symbol(ps);
    if (!has_rest && !vis_nil(ps))
        throw std::runtime_error("codegen_procedure: malformed parameter list");

    emit_arity_check(cc, argc_arg, n_fixed, has_rest);

    cc.push_scope();
    int idx = 0;
    for (ps = cl->params; vis_pair(ps); ps = as_pair(ps)->cdr, ++idx) {
        const char *pstr = as_sym(as_pair(ps)->car)->data;
        auto *gep  = cc.B.CreateGEP(cc.i64_t, argv_arg,
                                     ConstantInt::get(cc.i32_t, idx));
        auto *pval = cc.B.CreateLoad(cc.i64_t, gep, pstr);
        auto *slot = cc.alloc_root(pstr);
        cc.B.CreateStore(pval, slot);
        cc.bind(pstr, slot);
    }
    if (has_rest) {
        const char *rstr = as_sym(ps)->data;
        auto *list_ft = FunctionType::get(cc.i64_t, { cc.ptr_t, cc.i32_t }, false);
        auto *list_fn = declare_helper(cc.M, "curry_jit_list_tail", list_ft);
        auto *rest_argv = cc.B.CreateGEP(cc.i64_t, argv_arg,
                                          ConstantInt::get(cc.i32_t, n_fixed));
        auto *rest_n = cc.B.CreateSub(argc_arg, ConstantInt::get(cc.i32_t, n_fixed));
        auto *rest_val = emit_statepoint_call(cc, list_fn, list_ft, { rest_argv, rest_n });
        auto *slot = cc.alloc_root(rstr);
        cc.B.CreateStore(rest_val, slot);
        cc.bind(rstr, slot);
    }
    Value *result = emit_body(cc, cl->body);
    cc.pop_scope();
    if (!cc.terminated()) cc.B.CreateRet(result);

    std::string err;
    llvm::raw_string_ostream es(err);
    if (verifyModule(*M, &es))
        throw std::runtime_error("codegen_procedure: " + err);
    return M;
}

std::unique_ptr<llvm::Module> codegen_file(LLVMContext &llvm_ctx,
                                            val_t forms,
                                            const std::string &module_name) {
    reject_captured_assignment(forms);
    auto M  = make_module(llvm_ctx, module_name);
    auto *ft = FunctionType::get(Type::getInt64Ty(llvm_ctx), {}, false);
    auto *fn = make_fn(*M, llvm_ctx, "_curry_toplevel", ft);

    CompileCtx cc(llvm_ctx, *M, fn, /*top_level=*/true);
    cc.push_scope();
    Value *result = emit_body(cc, forms);
    cc.pop_scope();
    if (!cc.terminated()) cc.B.CreateRet(result);

    std::string err;
    llvm::raw_string_ostream es(err);
    if (verifyModule(*M, &es))
        throw std::runtime_error("codegen_file: " + err);
    return M;
}

std::unique_ptr<llvm::Module> codegen_expr(LLVMContext &llvm_ctx,
                                            val_t expr,
                                            const std::string &name) {
    reject_captured_assignment(scm_cons(expr, V_NIL));
    auto M  = make_module(llvm_ctx, name);
    auto *ft = FunctionType::get(Type::getInt64Ty(llvm_ctx), {}, false);
    auto *fn = make_fn(*M, llvm_ctx, name, ft);

    CompileCtx cc(llvm_ctx, *M, fn, /*top_level=*/true);
    cc.push_scope();
    Value *result = emit_expr(cc, expr);
    cc.pop_scope();
    if (!cc.terminated()) cc.B.CreateRet(result);

    std::string err;
    llvm::raw_string_ostream es(err);
    if (verifyModule(*M, &es))
        throw std::runtime_error("codegen_expr: " + err);
    return M;
}

bool codegen_emit_ir(llvm::Module &M, const std::string &path) {
    std::error_code ec;
    llvm::raw_fd_ostream out(path, ec, llvm::sys::fs::OF_Text);
    if (ec) return false;
    M.print(out, nullptr);
    return true;
}

bool codegen_emit_bc(llvm::Module &M, const std::string &path) {
    std::error_code ec;
    llvm::raw_fd_ostream out(path, ec, llvm::sys::fs::OF_None);
    if (ec) return false;
    WriteBitcodeToFile(M, out);
    return true;
}

} /* namespace curry */
