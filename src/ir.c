#include "ir.h"
#include "gc.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* Simple growable bump allocator. Blocks double in size (starting at 4K)
 * and are never individually freed until ir_arena_free tears down the
 * whole chain -- IRNode trees are short-lived (one top-level form's
 * compile) and small, so per-node free() bookkeeping would be pure
 * overhead. Not thread-shared: each Compiler tree gets its own arena
 * (see ir.h's lifetime comment), and compilation of one top-level form
 * runs on a single thread. */

#define IR_ARENA_INITIAL_BLOCK 4096

typedef struct IRArenaBlock {
    struct IRArenaBlock *next;
    size_t used;
    size_t cap;
    char   data[];
} IRArenaBlock;

/* Tier 2.3 (cp0-style local inliner): a per-top-level-compile inline-effort
 * budget lives here rather than on Compiler, because every child Compiler
 * in a top-level form's compile tree shares this one arena pointer (see
 * ir.h's lifetime comment) -- so a single counter here naturally caps
 * total inlining work across the WHOLE form (every nested lambda/let/
 * letrec), not just one Compiler's own locals, without any extra plumbing
 * to thread a shared counter through init_compiler. */
#define IR_ARENA_DEFAULT_INLINE_BUDGET 32

struct IRArena {
    IRArenaBlock *head;
    int           inline_budget;
};

static IRArenaBlock *ir_arena_block_new(size_t min_cap) {
    size_t cap = IR_ARENA_INITIAL_BLOCK;
    while (cap < min_cap) cap *= 2;
    /* The nodes hold Scheme values, some of them the only reference (the
     * parameter list built for a `let`), so the collector must scan the
     * block. In malloc memory such a list was collected and its cells reused
     * during the compile, which renamed a variable (#570). */
    IRArenaBlock *b = (IRArenaBlock *)gc_alloc_scratch(sizeof(IRArenaBlock) + cap);
    if (!b) { fprintf(stderr, "ir: out of memory\n"); abort(); }
    b->next = NULL;
    b->used = 0;
    b->cap  = cap;
    return b;
}

IRArena *ir_arena_new(void) {
    /* Collected memory too: the root Compiler on the C stack keeps it alive,
     * and an arena abandoned by a continuation escape out of a macro
     * transformer is reclaimed. */
    IRArena *a = (IRArena *)gc_alloc_scratch(sizeof(IRArena));
    if (!a) { fprintf(stderr, "ir: out of memory\n"); abort(); }
    a->head = ir_arena_block_new(IR_ARENA_INITIAL_BLOCK);
    a->inline_budget = IR_ARENA_DEFAULT_INLINE_BUDGET;
    return a;
}

bool ir_arena_take_inline_budget(IRArena *a) {
    if (a->inline_budget <= 0) return false;
    a->inline_budget--;
    return true;
}

void ir_arena_free(IRArena *a) {
    if (!a) return;
    IRArenaBlock *b = a->head;
    while (b) {
        IRArenaBlock *next = b->next;
        gc_free(b);
        b = next;
    }
    gc_free(a);
}

/* Round up to 8-byte alignment -- every IRNode member (val_t, pointers,
 * int/bool) is at most 8-byte aligned on every platform curry targets. */
static size_t align8(size_t n) { return (n + 7u) & ~(size_t)7u; }

void *ir_arena_alloc(IRArena *a, size_t size) {
    size = align8(size);
    IRArenaBlock *b = a->head;
    if (b->used + size > b->cap) {
        IRArenaBlock *nb = ir_arena_block_new(size);
        nb->next = b;
        a->head = nb;
        b = nb;
    }
    void *p = b->data + b->used;
    b->used += size;
    return p;
}

IRNode *ir_node_new(IRArena *a, IRKind kind, bool tail, int line) {
    IRNode *n = (IRNode *)ir_arena_alloc(a, sizeof(IRNode));
    memset(n, 0, sizeof(IRNode));
    n->kind = kind;
    n->tail = tail;
    n->line = line;
    return n;
}
