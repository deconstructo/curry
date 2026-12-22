/*
 * compiler_ir_checks.c — Tier 2.1/2.2/2.3 differential self-check
 * infrastructure.
 *
 * Split out of the old single-file compiler.c (pure code motion, no
 * behavior change -- see compiler.c's own header comment for the full
 * five-way split). Holds compiler_ir_self_check (byte-for-byte bytecode
 * comparison between compile_classic() and ir_lower+ir_emit),
 * compiler_ir_optimize_check (result comparison between the two,
 * exercising ir_optimize), and compiler_ir_inline_fired_check (proves the
 * Tier 2.3 local inliner actually fired for a given expression, via total
 * compiled-bytecode-size growth -- chunk_total_code_len is its own private
 * helper). These are test-only tools, not part of any live compile path.
 *
 * Shared symbols (the real `Compiler` struct, compile_classic defined in
 * compiler_classic.c, ir_lower/ir_optimize defined in ir_lower.c, ir_emit
 * defined in ir_emit.c) are declared in compiler_internal.h.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

#include "compiler.h"
#include "compiler_internal.h"
#include "chunk.h"
#include "ir.h"
#include "opcode.h"
#include "value.h"
#include "object.h"
#include "symbol.h"
#include "gc.h"
#include "numeric.h"
#include "env.h"
#include "eval.h"
#include "vm.h"
#include "builtins.h"
#include "lang_registry.h"
#include "profiling.h"
#include "reader.h"
#include "record_type.h"
#include "syntax_rules.h"
#include "sx_algebra.h"
#include "sx_pattern.h"
#include "curry_features.h"
#include "set.h"

/* One side of a check, compiled the way compiler_compile compiles: in a
 * root Compiler of its own, through the box pass (compiler_compile_boxed),
 * which may call this more than once. CHECK_CLASSIC is compile_classic; the
 * others are ir_lower + ir_emit, with ir_optimize for CHECK_IR_OPT. Returns
 * the chunk, ending in OP_RETURN. */
enum { CHECK_CLASSIC, CHECK_IR, CHECK_IR_OPT };
typedef struct { val_t expr; int mode; int line; const char *name; } CheckSide;

static val_t check_side_pass(void *arg) {
    CheckSide *a = (CheckSide *)arg;
    Compiler c;
    init_compiler(&c, NULL, a->name);
    bool  raised = false;
    val_t exn    = V_FALSE;
    /* compile()/ir_lower/ir_emit can scm_raise on malformed input; the
     * arena is freed either way (independent security review). */
    ExnHandler h;
    SCM_PROTECT(h, {
        if (a->mode == CHECK_CLASSIC) {
            compile_classic(&c, a->expr, false, a->line);
        } else {
            IRNode *ir = ir_lower(&c, a->expr, false, a->line);
            if (a->mode == CHECK_IR_OPT) ir = ir_optimize(ir);
            ir_emit(&c, ir);
        }
        chunk_emit(c.chunk, OP_RETURN, a->line);
        c.chunk->upval_count = 0;
    }, {
        raised = true;
        exn    = h.exn;
    });
    ir_arena_free(c.ir_arena);
    if (raised) scm_raise_val(exn);
    return (val_t)(uintptr_t)c.chunk;
}

static Chunk *check_side(val_t expr, int mode, int line, const char *name) {
    CheckSide a = { expr, mode, line, name };
    return (Chunk *)(uintptr_t)compiler_compile_boxed(check_side_pass, &a, expr);
}

bool compiler_ir_self_check(val_t expr) {
    int line = g_reader_last_line;
    Chunk *old_ch = check_side(expr, CHECK_CLASSIC, line, "<ir-check-old>");
    Chunk *new_ch = check_side(expr, CHECK_IR,      line, "<ir-check-new>");

    bool same = old_ch->code_len == new_ch->code_len &&
                memcmp(old_ch->code, new_ch->code, (size_t)old_ch->code_len) == 0;
    /* Also compare per-byte source lines: code-identical but
     * lines[]-divergent output is a real, silent bug class a code-only
     * comparison would miss entirely (this is exactly how the IR_SEQ
     * pop_lines bug -- see ir.h's field comment -- initially got past this
     * same self-check; found by independent code review). */
    if (same)
        same = memcmp(old_ch->lines, new_ch->lines,
                      (size_t)old_ch->code_len * sizeof(int)) == 0;
    if (!same) {
        fprintf(stderr, "ir self-check: MISMATCH\n--- old (direct compile) ---\n");
        chunk_disasm(old_ch, "old", stderr);
        fprintf(stderr, "--- new (ir_lower + ir_emit) ---\n");
        chunk_disasm(new_ch, "new", stderr);
    }
    return same;
}

bool compiler_ir_optimize_check(val_t expr) {
    int line = g_reader_last_line;
    Chunk *old_ch = check_side(expr, CHECK_CLASSIC, line, "<ir-opt-check-old>");
    Chunk *new_ch = check_side(expr, CHECK_IR_OPT,  line, "<ir-opt-check-new>");
    BcClosure *old_cl = vm_make_closure(old_ch, 0);
    BcClosure *new_cl = vm_make_closure(new_ch, 0);
    vm_push(vptr(old_cl));
    val_t old_result = vm_run(old_cl, 0);
    vm_push(vptr(new_cl));
    val_t new_result = vm_run(new_cl, 0);
    return scm_equal(old_result, new_result);
}

/* Tier 2.3 local-inliner positive-firing check: compiler_ir_optimize_check
 * above already differentially verifies inlining's CORRECTNESS for free
 * (inlining's decision logic lives entirely inside ir_emit's IR_CALL case,
 * not in ir_optimize, so the live IR path it already runs exercises it
 * whenever an input expression happens to trigger it) -- but a pure
 * result-comparison check can pass even with inlining silently disabled
 * entirely (a no-op fallback to an ordinary call is still "correct"). This
 * is the proof the feature actually exists: for an expr whose eligible
 * candidate is called `call_count` times, a genuinely-firing inliner
 * duplicates the candidate's body at each call site instead of a compact
 * OP_LOAD_LOCAL+OP_CALL sequence, so the live-IR chunk's compiled bytecode
 * length must come out LARGER than classic compilation's -- a simple,
 * robust, opcode-format-agnostic signal that doesn't require decoding
 * individual instructions. Same compile-both-sides shape as
 * compiler_ir_optimize_check, minus the result-equality assertion (this
 * function's caller is expected to also call compiler_ir_optimize_check
 * on the same expr for that). */
/* Tier 2.4: sums code_len recursively across `c` and every chunk nested
 * (transitively) in its constant pool -- the TOTAL compiled bytecode size
 * of the whole unit, regardless of which particular chunk boundary any of
 * it happens to live behind. Wrapper elision (this same landing) merely
 * RELOCATES a let / let-star / letrec wrapper's own body bytecode from a nested
 * child chunk into its parent chunk directly -- it does not duplicate
 * anything, so it leaves this total essentially unchanged (a few bytes
 * either way from the closure-creation opcodes it removes). Genuine
 * named-candidate duplication (the thing this check actually exists to
 * prove) does grow this total, because the candidate's body bytecode then
 * appears more than once somewhere in the whole tree. This replaces an
 * earlier single-chunk-comparison approach (see git history) that assumed
 * a let-shaped expr's interesting body always lived at a fixed, predictable
 * nesting depth -- an assumption wrapper elision broke, since the IR side
 * of that comparison could end up anchored on an unrelated inner closure's
 * own chunk instead once the previously-reliable outer wrapper chunk
 * stopped being created at all. */
static int chunk_total_code_len(Chunk *c) {
    int total = c->code_len;
    for (int i = 0; i < c->const_len; i++)
        if (vis_type(c->constants[i], T_CHUNK))
            total += chunk_total_code_len(vunptr(Chunk, c->constants[i]));
    return total;
}

bool compiler_ir_inline_fired_check(val_t expr) {
    int line = g_reader_last_line;
    Chunk *old_ch = check_side(expr, CHECK_CLASSIC, line, "<inline-fired-check-old>");
    Chunk *new_ch = check_side(expr, CHECK_IR_OPT,  line, "<inline-fired-check-new>");
    /* Tier 2.4: compare TOTAL compiled bytecode size across the whole
     * unit on each side (see chunk_total_code_len's own comment) --
     * robust to wrapper elision relocating a let/letrec wrapper's own
     * body bytecode up into its parent chunk, which a single fixed-
     * nesting-depth chunk comparison is not. */
    return chunk_total_code_len(new_ch) > chunk_total_code_len(old_ch);
}
