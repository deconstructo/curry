/*
 * chunk.c — Bytecode chunk: allocation, constant pool, disassembler.
 *
 * PURPOSE
 *   A Chunk is the compiled unit of execution — it holds:
 *     code[]      byte stream of OpCode instructions and their operands
 *     constants[] pool of val_t values referenced by index in the code
 *     lines[]     source line number for each byte (parallel to code[])
 *
 *   chunk_new()      allocates an empty Chunk on the GC heap.
 *   chunk_emit()     appends a single byte with its source line.
 *   chunk_emit16()   appends a 2-byte little-endian value.
 *   chunk_patch16()  back-patches a 2-byte field (used by jump fixup).
 *   chunk_add_const() adds a constant to the pool; deduplicates where
 *                    possible (same pointer / numeric equality / string
 *                    content) to keep the pool compact.
 *   chunk_disasm()   pretty-prints bytecode to stderr for debugging.
 *
 * The Chunk* itself is stored as a raw val_t (cast to uintptr_t) in the
 * parent chunk's constant pool when OP_CLOSURE is emitted; the VM
 * extracts it back with vunptr(Chunk, v).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "chunk.h"
#include "opcode.h"
#include "gc.h"
#include "numeric.h"
#include "symbol.h"
#include "object.h"
#include "set.h"
#include "eval.h"

const char *opcode_name[OP_COUNT] = {
    [OP_CONST]          = "CONST",
    [OP_LOAD_GLOBAL_W]  = "LOAD_GLOBAL_W",
    [OP_STORE_GLOBAL_W] = "STORE_GLOBAL_W",
    [OP_DEF_GLOBAL_W]   = "DEF_GLOBAL_W",
    [OP_DEFINED_GLOBAL_W] = "DEFINED_GLOBAL_W",
    [OP_MODULE_FORM_W]  = "MODULE_FORM_W",
    [OP_CLOSURE_W]      = "CLOSURE_W",
    [OP_CALL_GLOBAL_W]  = "CALL_GLOBAL_W",
    [OP_TAIL_CALL_GLOBAL_W] = "TAIL_CALL_GLOBAL_W",
    [OP_VALUES_TO_LIST] = "VALUES_TO_LIST",
    [OP_FIX_FREE]       = "FIX_FREE",
    [OP_CONST_W]        = "CONST_W",
    [OP_TRUE]           = "TRUE",
    [OP_FALSE]          = "FALSE",
    [OP_NIL]            = "NIL",
    [OP_VOID]           = "VOID",
    [OP_LOAD_LOCAL]     = "LOAD_LOCAL",
    [OP_STORE_LOCAL]    = "STORE_LOCAL",
    [OP_LOAD_GLOBAL]    = "LOAD_GLOBAL",
    [OP_STORE_GLOBAL]   = "STORE_GLOBAL",
    [OP_DEF_GLOBAL]     = "DEF_GLOBAL",
    [OP_DEFINED_GLOBAL] = "DEFINED_GLOBAL",
    [OP_LOAD_UP]        = "LOAD_UP",
    [OP_POP]            = "POP",
    [OP_DUP]            = "DUP",
    [OP_SWAP]           = "SWAP",
    [OP_SLIDE]          = "SLIDE",
    [OP_ADD]            = "ADD",
    [OP_SUB]            = "SUB",
    [OP_MUL]            = "MUL",
    [OP_DIV]            = "DIV",
    [OP_NEG]            = "NEG",
    [OP_ABS]            = "ABS",
    [OP_EXPT]           = "EXPT",
    [OP_EQ]             = "EQ",
    [OP_LT]             = "LT",
    [OP_LE]             = "LE",
    [OP_GT]             = "GT",
    [OP_GE]             = "GE",
    [OP_NUMEQ]          = "NUMEQ",
    [OP_EQV]            = "EQV",
    [OP_EQUAL]          = "EQUAL",
    [OP_NOT]            = "NOT",
    [OP_CONS]           = "CONS",
    [OP_CAR]            = "CAR",
    [OP_CDR]            = "CDR",
    [OP_SETCAR]         = "SETCAR",
    [OP_SETCDR]         = "SETCDR",
    [OP_NULLP]          = "NULLP",
    [OP_PAIRP]          = "PAIRP",
    [OP_STRINGLEN]      = "STRINGLEN",
    [OP_STRINGREF]      = "STRINGREF",
    [OP_CHARTOFIX]      = "CHARTOFIX",
    [OP_FIXTOCHAR]      = "FIXTOCHAR",
    [OP_NUMBERP]        = "NUMBERP",
    [OP_STRINGP]        = "STRINGP",
    [OP_SYMBOLP]        = "SYMBOLP",
    [OP_CHARP]          = "CHARP",
    [OP_BOOLP]          = "BOOLP",
    [OP_PROCP]          = "PROCP",
    [OP_VECTORP]        = "VECTORP",
    [OP_MAKEVEC]        = "MAKEVEC",
    [OP_VECREF]         = "VECREF",
    [OP_VECSET]         = "VECSET",
    [OP_VECLEN]         = "VECLEN",
    [OP_JUMP]           = "JUMP",
    [OP_JUMP_FALSE]     = "JUMP_FALSE",
    [OP_JUMP_TRUE]      = "JUMP_TRUE",
    [OP_CALL]           = "CALL",
    [OP_TAIL_CALL]      = "TAIL_CALL",
    [OP_RETURN]         = "RETURN",
    [OP_SELF_TAIL_CALL]   = "SELF_TAIL_CALL",
    [OP_CALL_GLOBAL]      = "CALL_GLOBAL",
    [OP_TAIL_CALL_GLOBAL] = "TAIL_CALL_GLOBAL",
    [OP_MODULE_FORM] = "MODULE_FORM",
    [OP_CLOSURE]        = "CLOSURE",
    [OP_APPLY]          = "APPLY",
    [OP_TAIL_APPLY]     = "TAIL_APPLY",
    [OP_VALUES]         = "VALUES",
    [OP_VALUES_REF]     = "VALUES_REF",
    [OP_CALL_WITH_VALUES] = "CALL_WITH_VALUES",
    [OP_TAIL_CALL_WITH_VALUES] = "TAIL_CALL_WITH_VALUES",
    [OP_PUSH_HANDLER]   = "PUSH_HANDLER",
    [OP_POP_HANDLER]    = "POP_HANDLER",
    [OP_RAISE]          = "RAISE",
    [OP_HANDLER_RETURNED] = "HANDLER_RETURNED",
    [OP_DISPLAY]        = "DISPLAY",
    [OP_WRITE]          = "WRITE",
    [OP_NEWLINE]        = "NEWLINE",
    [OP_NOP]            = "NOP",
    [OP_CALL_CC]        = "CALL_CC",
    [OP_BOX_LOCAL]      = "BOX_LOCAL",
    [OP_UNBOX]          = "UNBOX",
    [OP_BOX_SET]        = "BOX_SET",
};

/* ── Chunk allocation ────────────────────────────────────────────────── */

Chunk *chunk_new(void) {
    Chunk *c = (Chunk *)gc_alloc(sizeof(Chunk));
    c->hdr.type   = T_CHUNK; c->hdr.flags = 0;
    c->code       = NULL; c->code_len = 0; c->code_cap = 0; c->max_label = -1;
    c->constants  = NULL; c->const_len = 0; c->const_cap = 0;
    c->lines      = NULL; c->line_cap = 0;
    c->arity      = 0;
    c->local_count = 0;
    c->upval_count = 0;
    c->name       = NULL;
    c->source_name = NULL;
    c->glob_cache = NULL;
    c->glob_shared = NULL;
    c->jit_calls = 0;
    c->module_form_cache = NULL;
    c->local_debug = NULL;
    c->const_ix = 0; c->const_ix_str = 0; c->const_ixn = 0;
    c->local_debug_len = 0;
    c->local_debug_cap = 0;
    c->src_lambda  = V_VOID;
    c->upval_names = NULL;
    c->target_env  = V_VOID;
    c->call_scan = 0;
    return c;
}

void chunk_set_source_name_recursive(Chunk *c, const char *name) {
    if (!c || c->source_name == name) return; /* already stamped: avoid re-walking */
    GC_WB_PTR(c, source_name, name);
    for (int i = 0; i < c->const_len; i++) {
        val_t v = c->constants[i];
        if (vis_type(v, T_CHUNK))
            chunk_set_source_name_recursive(vunptr(Chunk, v), name);
    }
}

/* ── Emit ────────────────────────────────────────────────────────────── */

static void ensure_code(Chunk *c, int need) {
    if (c->code_len + need <= c->code_cap) return;
    int cap = c->code_cap < 8 ? 8 : c->code_cap * 2;
    while (cap < c->code_len + need) cap *= 2;
    GC_WB_PTR(c, code, gc_realloc(c->code,  (size_t)cap));
    GC_WB_PTR(c, lines, gc_realloc(c->lines, (size_t)cap * sizeof(int)));
    c->code_cap = cap; c->line_cap = cap;
}

int chunk_emit(Chunk *c, uint8_t byte, int line) {
    ensure_code(c, 1);
    int off = c->code_len;
    c->code[off]  = byte;
    c->lines[off] = line;
    c->code_len++;
    return off;
}

void chunk_emit16(Chunk *c, uint16_t val, int line) {
    chunk_emit(c, (uint8_t)(val & 0xFF), line);
    chunk_emit(c, (uint8_t)(val >> 8),   line);
}

void chunk_patch16(Chunk *c, int at, uint16_t target) {
    if (target > c->max_label) c->max_label = target;
    c->code[at]     = (uint8_t)(target & 0xFF);
    c->code[at + 1] = (uint8_t)(target >> 8);
}

/* ── Local-variable debug info ───────────────────────────────────────── */

int chunk_local_debug_add(Chunk *c, val_t name, int slot, int start_pc) {
    if (c->local_debug_len == c->local_debug_cap) {
        int cap = c->local_debug_cap < 8 ? 8 : c->local_debug_cap * 2;
        /* holds val_t names — allocate traced+pinned like glob_cache */
        LocalDebugEntry *ne =
            (LocalDebugEntry *)gc_alloc((size_t)cap * sizeof(LocalDebugEntry));
        if (c->local_debug)
            memcpy(ne, c->local_debug,
                   (size_t)c->local_debug_len * sizeof(LocalDebugEntry));
        GC_WB_PTR(c, local_debug, ne);
        c->local_debug_cap = cap;
    }
    int idx = c->local_debug_len++;
    gc_wb_slot(&c->local_debug[idx].name, name);
    c->local_debug[idx].slot     = (uint16_t)slot;
    c->local_debug[idx].start_pc = start_pc;
    c->local_debug[idx].end_pc   = -1;
    return idx;
}

void chunk_local_debug_end(Chunk *c, int idx, int end_pc) {
    if (idx >= 0 && idx < c->local_debug_len)
        c->local_debug[idx].end_pc = end_pc;
}

void chunk_local_debug_finalize(Chunk *c) {
    for (int i = 0; i < c->local_debug_len; i++)
        if (c->local_debug[i].end_pc < 0)
            c->local_debug[i].end_pc = c->code_len;
}

/* ── Constants ───────────────────────────────────────────────────────── */

/* Below this many constants a chunk is searched in order; from it on,
 * through an index (#1052). */
#define CHUNK_CONST_IX_MIN 32

static void const_ix_add(Chunk *c, val_t v, int i) {
    val_t h = vis_string(v) ? c->const_ix_str : c->const_ix;
    if (!hash_has(h, v)) hash_set(h, v, vfix(i));   /* the first index, as the search gives */
}

/* The index of a constant equal to v (the same object, an eqv? number, or
 * a string of the same characters), or -1. */
static int const_find(Chunk *c, val_t v) {
    if (c->const_len < CHUNK_CONST_IX_MIN) {
        for (int i = 0; i < c->const_len; i++) {
            val_t e = c->constants[i];
            if (e == v) return i;                       /* same pointer / immediate */
            if (vis_number(e) && vis_number(v) && scm_eqv(e, v)) return i;
            if (vis_string(e) && vis_string(v) &&
                str_equal(as_str(e), as_str(v))) return i;
        }
        return -1;
    }
    if (!c->const_ix || c->const_ixn != c->const_len) {   /* none yet, or constants[] read from .scc */
        GC_WB(c, const_ix, hash_make(SET_CMP_EQV));
        GC_WB(c, const_ix_str, hash_make(SET_CMP_EQUAL));
        for (int i = 0; i < c->const_len; i++) const_ix_add(c, c->constants[i], i);
        c->const_ixn = c->const_len;
    }
    val_t r = hash_ref(vis_string(v) ? c->const_ix_str : c->const_ix, v, V_FALSE);
    return vis_fixnum(r) ? (int)vunfix(r) : -1;
}

int chunk_add_const(Chunk *c, val_t v) {
    /* Reuse existing constant if possible */
    int found = const_find(c, v);
    if (found >= 0) return found;
    /* An operand indexes constants[] with at most 2 bytes; a larger index would
     * wrap and load or call the wrong constant. */
    if (c->const_len >= CHUNK_MAX_CONSTS)
        scm_raise(V_FALSE, "compiler limit: too many distinct constants in one chunk (max %d)", CHUNK_MAX_CONSTS);
    if (c->const_len == c->const_cap) {
        int cap = c->const_cap < 8 ? 8 : c->const_cap * 2;
        GC_WB_PTR(c, constants, gc_realloc(c->constants, (size_t)cap * sizeof(val_t)));
        c->const_cap = cap;
        /* grow glob_cache parallel to constants — gc_alloc, not atomic, so the
         * collector traces the slot pointers it holds */
        val_t **new_gc = (val_t **)gc_alloc((size_t)cap * sizeof(val_t *));
        if (c->glob_cache)
            memcpy(new_gc, c->glob_cache, (size_t)c->const_len * sizeof(val_t *));
        memset(new_gc + c->const_len, 0,
               (size_t)(cap - c->const_len) * sizeof(val_t *));
        GC_WB_PTR(c, glob_cache, new_gc);
        uint8_t *new_sh = (uint8_t *)gc_alloc_atomic((size_t)cap);
        memset(new_sh, 0, (size_t)cap);
        if (c->glob_shared) memcpy(new_sh, c->glob_shared, (size_t)c->const_len);
        GC_WB_PTR(c, glob_shared, new_sh);
        /* Grow module_form_cache the same way, parallel to constants --
         * see chunk.h's Chunk::module_form_cache comment. */
        val_t *new_tc = (val_t *)gc_alloc((size_t)cap * sizeof(val_t));
        if (c->module_form_cache)
            memcpy(new_tc, c->module_form_cache, (size_t)c->const_len * sizeof(val_t));
        memset(new_tc + c->const_len, 0, (size_t)(cap - c->const_len) * sizeof(val_t));
        GC_WB_PTR(c, module_form_cache, new_tc);
    }
    int idx = c->const_len++;
    gc_wb_slot(&c->constants[idx], v);
    if (c->const_ix && c->const_ixn == idx) {   /* keep the index up to date */
        const_ix_add(c, v, idx);
        c->const_ixn = c->const_len;
    }
    return idx;
}

/* ── Disassembler ────────────────────────────────────────────────────── */

static int disasm_one(const Chunk *c, int off, FILE *out) {
    fprintf(out, "%04d ", off);
    if (off > 0 && c->lines[off] == c->lines[off-1])
        fprintf(out, "   | ");
    else
        fprintf(out, "%4d ", c->lines[off]);

    uint8_t op = c->code[off++];
    const char *name = (op < OP_COUNT) ? opcode_name[op] : "???";

    switch ((OpCode)op) {
    /* OP_CLOSURE has its own case, separate from the plain single-byte-
     * operand group below: its encoding is ci (1 byte) followed by
     * upval_count*2 more bytes (an (is_local, idx) pair per captured
     * upvalue -- see vm.c's OP_CLOSURE handler), a variable-length tail
     * this disassembler must skip or every subsequent instruction in the
     * chunk decodes from the wrong offset. Previously grouped with the
     * fixed single-operand cases below, which only consumed ci and never
     * skipped the upvalue table -- a real desync bug for any closure that
     * captures at least one upvalue (the common case), found while wiring
     * this up to a `disassemble` builtin/`,asm` REPL command. Also a
     * latent OOB-read risk: the resulting misaligned `off` could walk the
     * next fake "instruction" past code_len when this function's own
     * multi-byte-operand cases read code[off+1] without their own bounds
     * check, relying on this loop having decoded prior instructions
     * correctly to stay in range. */
    case OP_CLOSURE: case OP_CLOSURE_W: {
        int ci = c->code[off++];
        if (op == OP_CLOSURE_W) ci |= c->code[off++] << 8;
        fprintf(out, "%-16s %4d", name, ci);
        /* If the constant at ci isn't actually a chunk (out of range, or
         * present but the wrong type -- a corrupt/hostile .scc file could
         * shape one this way; read_chunk in scc.c does not validate
         * upval_count against anything), there is no reliable way to know
         * how many trailing upvalue-table bytes this instruction actually
         * has. Silently treating that as "0 upvalues" and continuing --
         * an earlier version of this fix did exactly that -- resumes
         * decoding at exactly the wrong offset, i.e. the desync bug this
         * whole case exists to fix, just made silent instead of loud
         * (found by independent review). Print a marker and stop
         * disassembling the rest of the chunk instead: a truncated-but-
         * honest listing beats a longer one that's silently wrong from
         * this point on. */
        if (ci >= c->const_len || !vis_type(c->constants[ci], T_CHUNK)) {
            fprintf(out, "  <bad chunk constant %d -- disassembly aborted>\n", ci);
            return c->code_len;
        }
        int n_upvals = vunptr(Chunk, c->constants[ci])->upval_count;
        if (n_upvals > 0) fprintf(out, "  upvals:");
        for (int i = 0; i < n_upvals; i++) {
            /* Bounds-check every pair read, not just the loop count: a
             * corrupt/hostile .scc's upval_count could claim more
             * upvalues than actually fit in the remaining code[] bytes.
             * Same "stop rather than silently misdecode" policy as above. */
            if (off + 1 >= c->code_len) {
                fprintf(out, "  <upvalue table runs past end of code -- disassembly aborted>\n");
                return c->code_len;
            }
            uint8_t is_local = c->code[off++];
            uint8_t idx      = c->code[off++];
            fprintf(out, " (%s %d)", is_local ? "local" : "up", idx);
        }
        fprintf(out, "\n");
        break;
    }
    case OP_FIX_FREE: {
        uint8_t a = c->code[off], b = c->code[off + 1], s = c->code[off + 2];
        off += 3;
        fprintf(out, "%-16s %4d %4d %4d\n", name, a, b, s);
        break;
    }
    case OP_CONST:
    case OP_LOAD_LOCAL: case OP_STORE_LOCAL:
    case OP_LOAD_GLOBAL: case OP_STORE_GLOBAL: case OP_DEF_GLOBAL:
    case OP_DEFINED_GLOBAL:
    case OP_LOAD_UP:
    case OP_CALL: case OP_TAIL_CALL: case OP_SELF_TAIL_CALL:
    case OP_VALUES: case OP_VALUES_REF: case OP_MAKEVEC: case OP_APPLY: case OP_TAIL_APPLY:
    case OP_SLIDE: case OP_MODULE_FORM: case OP_BOX_LOCAL:
    case OP_CAR: case OP_CDR: case OP_CONS: case OP_NULLP: case OP_PAIRP:
    case OP_ADD: case OP_SUB: case OP_MUL: case OP_NUMEQ:
    case OP_LT: case OP_LE: case OP_GT: case OP_GE: {
        uint8_t a = c->code[off++];
        fprintf(out, "%-16s %4d", name, a);
        if ((OpCode)op == OP_CONST || (OpCode)op == OP_LOAD_GLOBAL ||
            (OpCode)op == OP_STORE_GLOBAL || (OpCode)op == OP_DEF_GLOBAL ||
            (OpCode)op == OP_DEFINED_GLOBAL ||
            (OpCode)op == OP_CAR || (OpCode)op == OP_CDR ||
            (OpCode)op == OP_CONS || (OpCode)op == OP_NULLP ||
            (OpCode)op == OP_PAIRP ||
            (OpCode)op == OP_ADD || (OpCode)op == OP_SUB ||
            (OpCode)op == OP_MUL || (OpCode)op == OP_NUMEQ ||
            (OpCode)op == OP_LT || (OpCode)op == OP_LE ||
            (OpCode)op == OP_GT || (OpCode)op == OP_GE) {
            /* print constant value */
            if (a < c->const_len) {
                val_t v = c->constants[a];
                if (vis_fixnum(v))  fprintf(out, "  ; %ld", (long)vunfix(v));
                else if (vis_symbol(v)) fprintf(out, "  ; %s", as_sym(v)->data);
            }
        }
        fprintf(out, "\n");
        break;
    }
    case OP_LOAD_GLOBAL_W: case OP_STORE_GLOBAL_W: case OP_DEF_GLOBAL_W:
    case OP_DEFINED_GLOBAL_W: case OP_MODULE_FORM_W:
    case OP_CALL_GLOBAL_W: case OP_TAIL_CALL_GLOBAL_W: {
        int ci = c->code[off] | (c->code[off+1] << 8);
        off += 2;
        fprintf(out, "%-16s %4d", name, ci);
        if (op == OP_CALL_GLOBAL_W || op == OP_TAIL_CALL_GLOBAL_W)
            fprintf(out, " %4d", c->code[off++]);
        if (ci < c->const_len && vis_symbol(c->constants[ci]))
            fprintf(out, "  ; %s", as_sym(c->constants[ci])->data);
        fprintf(out, "\n");
        break;
    }
    case OP_CONST_W:
    case OP_JUMP: case OP_JUMP_FALSE: case OP_JUMP_TRUE:
    case OP_PUSH_HANDLER: {
        uint16_t b = (uint16_t)(c->code[off] | (c->code[off+1] << 8));
        off += 2;
        fprintf(out, "%-16s %4d\n", name, (int)b);
        break;
    }
    case OP_CALL_GLOBAL: case OP_TAIL_CALL_GLOBAL: {
        uint8_t a = c->code[off++];
        uint8_t b = c->code[off++];
        fprintf(out, "%-16s %4d %4d", name, a, b);
        if (a < c->const_len) {
            val_t v = c->constants[a];
            if (vis_symbol(v)) fprintf(out, "  ; %s", as_sym(v)->data);
        }
        fprintf(out, "\n");
        break;
    }
    default:
        fprintf(out, "%s\n", name);
        break;
    }
    return off;
}

void chunk_disasm(const Chunk *c, const char *label, FILE *out) {
    fprintf(out, "=== %s (%d bytes, %d consts) ===\n",
            label ? label : "<anon>", c->code_len, c->const_len);
    int off = 0;
    while (off < c->code_len)
        off = disasm_one(c, off, out);
}

/* Bytes of operands that follow the opcode at `pc`, or -1 if the opcode is
 * one the compiler never emits (verify_chunk in scc.c refuses the same). */
static int chunk_operand_bytes(const Chunk *c, int pc) {
    uint8_t op = c->code[pc];
    if (op >= OP_COUNT) return -1;
    const int opn = opcode_narrow(op), wide = opn != op, iw = wide ? 2 : 1;
    switch ((OpCode)opn) {
    case OP_CONST: case OP_APPLY: case OP_TAIL_APPLY: case OP_LOAD_UP:
    case OP_LOAD_LOCAL: case OP_STORE_LOCAL: case OP_SLIDE: case OP_CALL: case OP_TAIL_CALL:
    case OP_SELF_TAIL_CALL: case OP_VALUES: case OP_VALUES_REF:
    case OP_MAKEVEC: case OP_BOX_LOCAL:
        return 1;
    case OP_VECREF: case OP_VECSET: case OP_VECLEN: case OP_SETCAR: case OP_SETCDR:
        return -1;
    case OP_CONST_W: case OP_JUMP: case OP_JUMP_FALSE: case OP_JUMP_TRUE: case OP_PUSH_HANDLER:
        return 2;
    case OP_MODULE_FORM: case OP_LOAD_GLOBAL: case OP_STORE_GLOBAL: case OP_DEF_GLOBAL:
    case OP_DEFINED_GLOBAL: case OP_ADD: case OP_SUB: case OP_MUL: case OP_NUMEQ:
    case OP_LT: case OP_LE: case OP_GT: case OP_GE:
    case OP_CONS: case OP_CAR: case OP_CDR: case OP_NULLP: case OP_PAIRP:
        return iw;
    case OP_CALL_GLOBAL: case OP_TAIL_CALL_GLOBAL:
        return iw + 1;
    case OP_FIX_FREE:
        return 3;
    case OP_CLOSURE: {
        if (pc + iw >= c->code_len) return -1;   /* the operand bytes are not all there */
        int ci = c->code[pc + 1] | (wide ? c->code[pc + 2] << 8 : 0);
        if (ci >= c->const_len || !vis_type(c->constants[ci], T_CHUNK)) return -1;
        return iw + 2 * vunptr(Chunk, c->constants[ci])->upval_count;
    }
    default:
        return 0;
    }
}

int chunk_operand_len(const Chunk *c, int pc) { return chunk_operand_bytes(c, pc); }

/* chunk_prebind_global for each global load, store and call in c's code (a
 * chunk read from a .scc file; the compiler does it as it emits). */
void chunk_prebind_globals(Chunk *c) {
    for (int pc = 0; pc < c->code_len; ) {
        int n = chunk_operand_bytes(c, pc);
        if (n < 0 || pc + 1 + n > c->code_len) return;
        uint8_t op = c->code[pc];
        switch ((OpCode)opcode_narrow(op)) {
        case OP_LOAD_GLOBAL: case OP_STORE_GLOBAL: case OP_CALL_GLOBAL: case OP_TAIL_CALL_GLOBAL: {
            int ci = c->code[pc + 1] | (opcode_narrow(op) != op ? c->code[pc + 2] << 8 : 0);
            chunk_prebind_global(c, ci);
            break;
        }
        default: break;
        }
        pc += 1 + n;
    }
}

/* The offset of the instruction that ends exactly at ip, found by decoding
 * from the start of the chunk; -1 if ip is not on an instruction boundary. */
static int chunk_instr_ending_at(const Chunk *c, const uint8_t *ip) {
    if (!c || !c->code || ip <= c->code || ip > c->code + c->code_len) return -1;
    int target = (int)(ip - c->code), pc = 0, last = -1;
    while (pc < target) {
        int n = chunk_operand_bytes(c, pc);
        if (n < 0 || pc + 1 + n > c->code_len) return -1;
        last = pc;
        pc += 1 + n;
    }
    return pc == target ? last : -1;
}

int chunk_op_ending_at(const Chunk *c, const uint8_t *ip) {
    int last = chunk_instr_ending_at(c, ip);
    return last < 0 ? -1 : opcode_narrow(c->code[last]);
}

int chunk_pending_call(const Chunk *c, const uint8_t *ip, int *argc, bool *callee_slot, int *global_ci) {
    int last = chunk_instr_ending_at(c, ip);
    if (last < 0) return -1;
    uint8_t op = c->code[last];
    const int opn = opcode_narrow(op), iw = opn != op ? 2 : 1;
    if (global_ci) *global_ci = -1;
    if (opn == OP_CALL || opn == OP_TAIL_CALL) {
        *argc = c->code[last + 1]; *callee_slot = true;
        return opn == OP_CALL ? 1 : 2;
    }
    if (opn == OP_SELF_TAIL_CALL) {
        /* No callee slot: the callee is the running closure itself. The
         * interpreter hands the call to native code when the closure has
         * some, and waits for it like for any tail call. */
        *argc = c->code[last + 1]; *callee_slot = false;
        if (global_ci) *global_ci = CHUNK_CALLEE_SELF;
        return 2;
    }
    if (opn == OP_CALL_GLOBAL || opn == OP_TAIL_CALL_GLOBAL) {
        *argc = c->code[last + 1 + iw]; *callee_slot = false;
        if (global_ci) *global_ci = iw == 2 ? (c->code[last + 1] | (c->code[last + 2] << 8)) : c->code[last + 1];
        return opn == OP_CALL_GLOBAL ? 1 : 2;
    }
    return 0;
}

bool chunk_has_call(Chunk *c) {
    if (c->call_scan) return c->call_scan == 2;
    bool found = false;
    int pc = 0;
    while (pc < c->code_len) {
        int n = chunk_operand_bytes(c, pc);
        if (n < 0) { found = true; break; }          /* not decodable: assume the worst */
        int opn = opcode_narrow(c->code[pc]);
        /* OP_APPLY runs the callee as an ordinary frame, so a continuation can be
         * captured under it, as under OP_CALL */
        if (opn == OP_CALL || opn == OP_CALL_GLOBAL || opn == OP_APPLY) { found = true; break; }
        pc += 1 + n;
    }
    c->call_scan = found ? 2 : 1;
    return found;
}
