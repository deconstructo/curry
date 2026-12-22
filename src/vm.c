/*
 * vm.c — Stack-based bytecode virtual machine for Curry.
 *
 * PURPOSE
 *   Executes Chunk bytecode produced by compiler.c.  Each Scheme lambda
 *   compiles to a Chunk; at runtime it becomes a BcClosure (chunk +
 *   captured upvalues).  vm_run() is the entry point for executing a
 *   BcClosure.
 *
 * VALUE STACK
 *   A flat array of val_t (VM_STACK_MAX entries).  vm->sp points one past
 *   the top of the stack.  Each call frame records a `slots` pointer into
 *   the stack; LOAD_LOCAL i / STORE_LOCAL i index relative to `slots`.
 *
 * CALLING CONVENTION
 *   Before OP_CALL n:  stack = [... | callee | arg0 | ... | argN-1 ]
 *                                              ^
 *                                         new frame's slots
 *   The callee itself sits one slot below slots (at slots[-1]).
 *   On RETURN: result replaces the callee + args window; sp is reset to
 *   slots - 1 (removing callee) and result is pushed.
 *
 * TAIL CALLS
 *   OP_TAIL_CALL reuses the current frame instead of pushing a new one:
 *   new args are memmove'd over the current slots, ip is reset to the
 *   new closure's code.  Non-BcClosure callables are dispatched via
 *   apply_arr() and the current frame is immediately returned.
 *
 * UPVALUES (open/closed protocol, same as Lua 5)
 *   While a captured variable is live on the stack, Upvalue.location
 *   points into the stack.  When the enclosing scope exits
 *   (vm_close_upvalues), the value is copied into Upvalue.closed and
 *   location is redirected there so the value lives on the GC heap.
 *
 * INTEROPERABILITY
 *   BcClosure   — fully executed by the VM's dispatch loop.
 *   Primitive   — called directly (fn pointer).
 *   Everything else (tree-walker Closure, continuations, …) is handed to
 *   apply_arr() from eval.c so both execution engines can call each other
 *   freely during the transition to full-VM execution.
 *
 * GLOBALS
 *   Global variable operations (OP_LOAD_GLOBAL, OP_STORE_GLOBAL,
 *   OP_DEF_GLOBAL) operate on each chunk's own target environment (the
 *   TARGET_ENV macro below, reading Chunk::target_env), which defaults to
 *   GLOBAL_ENV -- every chunk compiled without an explicit
 *   compiler_set_target_env() call gets GLOBAL_ENV, the same environment
 *   the tree-walker uses for ordinary top-level code, keeping one shared
 *   namespace there. A define-library body compiled against its own
 *   isolated env_new_root() frame instead is the one exception: see
 *   chunk.h's own comment on Chunk::target_env.
 *
 * OPCODE REFERENCE  (see also opcode.h for the full enum and comments)
 *
 *   Format codes used below:
 *     –       : no operand
 *     A       : 1-byte immediate (uint8_t)
 *     B       : 2-byte little-endian immediate (uint16_t)
 *
 *   Constants & literals
 *     OP_CONST   A   push constants[A]
 *     OP_CONST_W B   push constants[B]            (wide index, > 255 consts)
 *     OP_TRUE    –   push #t
 *     OP_FALSE   –   push #f
 *     OP_NIL     –   push '()
 *     OP_VOID    –   push void
 *
 *   Local variables  (frame->slots[A])
 *     OP_LOAD_LOCAL  A   push slots[A]
 *     OP_STORE_LOCAL A   slots[A] = pop()      (no push; define/set! follow with OP_VOID)
 *
 *   Global variables (constant pool holds the symbol; TARGET_ENV is
 *   GLOBAL_ENV unless the chunk was compiled with an explicit target env)
 *     OP_LOAD_GLOBAL  A   push TARGET_ENV[constants[A]]
 *     OP_STORE_GLOBAL A   TARGET_ENV[constants[A]] = pop()   (set! — symbol must exist)
 *     OP_DEF_GLOBAL   A   TARGET_ENV[constants[A]] = pop()   (define — creates binding)
 *
 *   Upvalues (closure's upvals[] array)
 *     OP_LOAD_UP  A   push *upvals[A]->location
 *     OP_STORE_UP A   *upvals[A]->location = pop()
 *
 *   Stack manipulation
 *     OP_POP  –   discard TOS
 *     OP_DUP  –   push copy of TOS
 *     OP_SWAP –   exchange TOS and TOS-1
 *     OP_NOP  –   no-op
 *     OP_CALL_CC – pop a procedure, call it with the current continuation
 *
 *   Arithmetic  (numeric tower: fixnum → bignum → rational → flonum → …)
 *     OP_ADD  –   push num_add(a, b)    ; a = second-from-top, b = top
 *     OP_SUB  –   push num_sub(a, b)
 *     OP_MUL  –   push num_mul(a, b)
 *     OP_DIV  –   push num_div(a, b)
 *     OP_NEG  –   push num_neg(TOS)
 *     OP_ABS  –   push num_abs(TOS)
 *     OP_EXPT –   push num_expt(a, b)   ; a^b
 *
 *   Comparison  (return #t or #f)
 *     OP_EQ    –   (= a b)   numeric equality
 *     OP_LT    –   (< a b)
 *     OP_LE    –   (<= a b)
 *     OP_GT    –   (> a b)
 *     OP_GE    –   (>= a b)
 *     OP_NUMEQ –   alias for OP_EQ (= a b)
 *
 *   Identity & equivalence
 *     OP_EQV   –   (eqv? a b)
 *     OP_EQUAL –   (equal? a b)
 *     OP_NOT   –   push #f iff TOS is #f, else #t
 *
 *   Pairs & lists (OP_CONS/OP_CAR/OP_CDR/OP_NULLP/OP_PAIRP: Tier 2.5
 *   open-coding, not the unconditional 0-operand ops this summary once
 *   described -- each takes a const-pool operand and only takes the fast
 *   path shown below if that global hasn't been redefined since compile
 *   time; see opcode.h's own comment on this opcode group for the full
 *   redefinition-safety design, and never open-coded at all in tail
 *   position -- see compiler.c's own emission-site comment for why)
 *     OP_CONS   –   push (cons a b)
 *     OP_CAR    –   push car(TOS)
 *     OP_CDR    –   push cdr(TOS)
 *     OP_SETCAR –   set-car!(pair val)   → void
 *     OP_SETCDR –   set-cdr!(pair val)   → void
 *     OP_NULLP  –   push (null? TOS)
 *     OP_PAIRP  –   push (pair? TOS)
 *
 *   Strings & characters
 *     OP_STRINGLEN –   push (string-length TOS)
 *     OP_STRINGREF –   push (string-ref str idx)   ; UTF-8 aware via builtin
 *     OP_CHARTOFIX –   push (char->integer TOS)
 *     OP_FIXTOCHAR –   push (integer->char TOS)
 *
 *   Type predicates
 *     OP_NUMBERP –   (number? TOS)
 *     OP_STRINGP –   (string? TOS)
 *     OP_SYMBOLP –   (symbol? TOS)
 *     OP_CHARP   –   (char? TOS)
 *     OP_BOOLP   –   (boolean? TOS)
 *     OP_PROCP   –   (procedure? TOS)   ; true for BcClosure too
 *     OP_VECTORP –   (vector? TOS)
 *
 *   Vectors
 *     OP_MAKEVEC A   push make-vector(len fill)  ; A = arg count (1 or 2)
 *     OP_VECREF  –   push vector-ref(vec idx)
 *     OP_VECSET  –   vector-set!(vec idx val)    → void
 *     OP_VECLEN  –   push vector-length(vec)
 *
 *   Control flow  (targets are absolute byte offsets from chunk start)
 *     OP_JUMP       B   unconditional jump to B
 *     OP_JUMP_FALSE B   jump to B if TOS is #f  (pops TOS)
 *     OP_JUMP_TRUE  B   jump to B if TOS is not #f (pops TOS)
 *
 *   Calls
 *     OP_CALL      A   call; A = argc.  Stack: [... callee arg0 … argA-1]
 *                      For BcClosure: push new CallFrame.
 *                      For others: apply_arr() → push result.
 *     OP_TAIL_CALL A   tail call; A = argc.
 *                      For BcClosure: reuse current frame (proper TCO).
 *                      For others: apply_arr() + RETURN current frame.
 *     OP_RETURN    –   return TOS to caller; pops current CallFrame.
 *
 *   Closures
 *     OP_CLOSURE A     push new BcClosure wrapping constants[A] (a Chunk*).
 *                      The next 2*upval_count bytes are capture descriptors:
 *                        [is_local:u8, index:u8]  per upvalue.
 *                      is_local=1 → capture slots[index] of current frame.
 *                      is_local=0 → inherit upvals[index] of current closure.
 *     OP_CLOSE_UP –    close open upvalue at TOS (move to heap) and pop.
 *
 *   Apply & multiple values
 *     OP_APPLY         A   (apply fn arg1 … rest-list); A = total stack items
 *                          including fn.  Flattens intermediate args and
 *                          last-list, then calls fn.
 *     OP_VALUES        A   bundle A stack values; single value is a no-op.
 *     OP_CALL_WITH_VALUES –  (call-with-values thunk consumer); simplified.
 *
 *   Exceptions
 *     OP_PUSH_HANDLER B   push exception handler frame; B = fallback offset.
 *                         (Not fully implemented; reserved for future use.)
 *     OP_POP_HANDLER  –   pop exception handler frame.
 *     OP_RAISE        –   re-raise for guard: pops unwound flag and exception.
 *     OP_HANDLER_RETURNED – the handler returned from a non-continuable raise:
 *                       raise a secondary exception (#407).
 *
 *   I/O
 *     OP_DISPLAY –   (display TOS)  → void
 *     OP_WRITE   –   (write TOS)    → void
 *     OP_NEWLINE –   emit '\n'      → void
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
#include <stdatomic.h>

#include "vm.h"
#include "modules.h"
#include "debug.h"
#include "interrupt.h"
#include "profiling.h"
#include "sampler.h"
#include "compiler.h"
#include "chunk.h"
#include "opcode.h"
#include "value.h"
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>
#include <pthread.h>
#include "object.h"
#include "gc.h"
#include <gc/gc_mark.h>
#include "numeric.h"
#include "symbol.h"
#include "env.h"
#include "eval.h"
#include "set.h"
#include "builtins.h"
#include "bcjit_rt.h"

/* ── Global VM state ─────────────────────────────────────────────────── */

CURRY_THREAD_LOCAL VM *vm = NULL;

__attribute__((noreturn)) void vm_stack_overflow(void) {
    vm_note_overflow();
    scm_raise_code(EC_STACK_OVERFLOW, "value stack overflow (max %d slots)", vm->stack_max);
}

static val_t vm_cstr_to_string(const char *s) {
    if (!s) return V_FALSE;
    uint32_t len = (uint32_t)strlen(s);
    String *str = (String *)gc_alloc_atomic(sizeof(String) + len + 1);
    str->hdr.type = T_STRING; str->hdr.flags = 0;
    str->ilen = len; str->hash = 0; str->orig_cap = len; str->ext = NULL;
    memcpy(str->data, s, len + 1);
    return vptr(str);
}

/* Issue #292: with ~a million frames possible, a full backtrace of a deep
 * recursion cost hundreds of MB (a list and two strings per frame). Keep
 * the outermost and innermost frames and one entry saying how many were
 * left out between them. */
#define VM_BT_OUTER 8
#define VM_BT_INNER 48

val_t vm_capture_backtrace(void) {
    if (!vm) return V_NIL;
    val_t bt = V_NIL;
    int n = vm->frame_count;
    for (int i = 0; i < n; i++) {
        if (n > VM_BT_OUTER + VM_BT_INNER + 1 && i == VM_BT_OUTER) {
            char buf[64];
            snprintf(buf, sizeof buf, "... %d more frames ...", n - VM_BT_OUTER - VM_BT_INNER);
            val_t gap = scm_cons(vm_cstr_to_string(buf), scm_cons(V_FALSE, scm_cons(V_FALSE, V_NIL)));
            bt = scm_cons(gap, bt);
            i = n - VM_BT_INNER - 1;
            continue;
        }
        CallFrame *fr = &vm->frames[i];
        Chunk *ch = fr->closure->chunk;
        int off = (int)(fr->ip - ch->code);
        int line = 0;
        bool have_line = ch->lines && ch->code_len > 0;
        if (have_line) {
            int idx = off - 1;
            if (idx < 0) idx = 0;
            if (idx >= ch->code_len) idx = ch->code_len - 1;
            line = ch->lines[idx];
        }
        val_t name = vm_cstr_to_string(ch->name);
        val_t file = vm_cstr_to_string(ch->source_name);
        val_t lineval = have_line ? vfix(line) : V_FALSE;
        val_t frame = scm_cons(name, scm_cons(file, scm_cons(lineval, V_NIL)));
        bt = scm_cons(frame, bt);
    }
    return bt;
}

/* ── Lifecycle ───────────────────────────────────────────────────────── */

/*
 * Issue #292: each VM's value stack and call frames live in their own
 * anonymous mmap reservations. Nothing ever moves them (CallFrame.slots,
 * vm->sp, saved handler sp and open Upvalue.location all point into the
 * stack), and pages get real memory only when first touched.
 *
 * Boehm does not scan mmap memory, and scanning the whole reservation
 * would be slow anyway, so a push-other-roots callback pushes just the
 * used part of every live VM: [stack, sp + VM_GC_SLACK) and
 * [frames, frames + frame_count + 1). The slack covers a value written
 * just above sp by a thread that was stopped before incrementing sp (that
 * value is normally also in a register, but this costs nothing). The
 * registry of live VMs is a list changed only under Boehm's allocation
 * lock, which collections also hold, so the callback needs no lock of its
 * own (it must not take one: a stopped thread could hold it).
 */
#define VM_GC_SLACK 16

static VM *g_vm_list = NULL;          /* guarded by Boehm's allocation lock */
static GC_push_other_roots_proc g_prev_push_other_roots = NULL;

static void vm_push_roots(void) {
    for (VM *v = g_vm_list; v; v = v->gc_next) {
        /* Scan up to the mapped room, relaxed or not: a landing that ends the
         * relaxation too early must not hide live slots from the collector. */
        val_t *top = v->sp + VM_GC_SLACK;
        val_t *cap = v->stack + v->stack_soft + VM_RELAX_SLOTS + VM_STACK_GUARD;
        if (top > cap) top = cap;
        if (v->sp >= v->stack) GC_push_all(v->stack, top);
        int nf = v->frame_count + 1;
        if (nf > v->frames_soft + VM_RELAX_FRAMES) nf = v->frames_soft + VM_RELAX_FRAMES;
        if (nf > 0) GC_push_all(v->frames, v->frames + nf);
    }
    if (g_prev_push_other_roots) g_prev_push_other_roots();
}

static void vm_install_push_roots(void) {
    g_prev_push_other_roots = GC_get_push_other_roots();
    GC_set_push_other_roots(vm_push_roots);
}

static void *vm_list_add(void *p) {
    VM *v = (VM *)p;
    v->gc_prev = NULL;
    v->gc_next = g_vm_list;
    if (g_vm_list) g_vm_list->gc_prev = v;
    g_vm_list = v;
    return NULL;
}

static void *vm_list_remove(void *p) {
    VM *v = (VM *)p;
    if (v->gc_prev) v->gc_prev->gc_next = v->gc_next;
    else            g_vm_list = v->gc_next;
    if (v->gc_next) v->gc_next->gc_prev = v->gc_prev;
    v->gc_prev = v->gc_next = NULL;
    return NULL;
}

static void *vm_try_reserve(size_t bytes) {
    void *p = mmap(NULL, bytes, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANON
#ifdef MAP_NORESERVE
                   | MAP_NORESERVE
#endif
                   , -1, 0);
    return p == MAP_FAILED ? NULL : p;
}

static size_t vm_stack_bytes(int stack_soft) {
    return ((size_t)stack_soft + VM_RELAX_SLOTS + VM_STACK_GUARD) * sizeof(val_t);
}
static size_t vm_frames_bytes(int frames_soft) {
    return ((size_t)frames_soft + VM_RELAX_FRAMES) * sizeof(CallFrame);
}

/* Where to start the reservation search. A limit on the address space
 * (ulimit -v) counts every reservation, and each thread has a VM: with the
 * full size each, a few worker threads left the collector no room for its
 * heap (#626). With a finite limit, each VM asks for at most 1/32 of it,
 * leaving room for about thirty threads and everything else. */
static int vm_first_shift(void) {
#ifdef RLIMIT_AS
    struct rlimit rl;
    if (getrlimit(RLIMIT_AS, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY) {
        size_t full  = vm_stack_bytes(VM_STACK_MAX) + vm_frames_bytes(VM_FRAMES_MAX);
        size_t share = (size_t)rl.rlim_cur / 32;
        int shift = 0;
        while (shift < 6 && (full >> shift) > share) shift += 2;
        return shift;
    }
#endif
    return 0;
}

void vm_init(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, vm_install_push_roots);

    /* Use GC_MALLOC_UNCOLLECTABLE so Boehm GC never frees the VM struct even
     * though the only reference is a CURRY_THREAD_LOCAL pointer (TLS is not scanned
     * as a GC root).  GC still scans the struct's interior for live val_t refs. */
    vm = (VM *)GC_MALLOC_UNCOLLECTABLE(sizeof(VM));

    /* Full size first; where address space is limited (Linux with strict
     * overcommit ignores MAP_NORESERVE and charges the whole reservation;
     * ulimit -v counts it too), fall back to smaller limits rather than
     * abort the process. Even the smallest step (1/64) allows 16,384
     * frames, 64 times the old fixed 256. */
    for (int shift = vm_first_shift(); shift <= 6; shift += 2) {
        int sm = VM_STACK_MAX >> shift, fm = VM_FRAMES_MAX >> shift;
        void *st = vm_try_reserve(vm_stack_bytes(sm));
        void *fr = st ? vm_try_reserve(vm_frames_bytes(fm)) : NULL;
        if (st && fr) {
            vm->stack = (val_t *)st;   vm->stack_max  = vm->stack_soft  = sm;
            vm->frames = (CallFrame *)fr; vm->frames_max = vm->frames_soft = fm;
            break;
        }
        if (st) munmap(st, vm_stack_bytes(sm));
    }
    if (!vm->stack) {
        fprintf(stderr, "[vm] cannot reserve memory for a VM stack (even %zu bytes)\n",
                vm_stack_bytes(VM_STACK_MAX >> 6) + vm_frames_bytes(VM_FRAMES_MAX >> 6));
        abort();
    }
    vm->sp = vm->stack;
    vm->frame_count = 0;
    vm->cap_low = 0; vm->last_cap = NULL;
    vm->open_upvalues = NULL;
    vm->handler_count = 0;
    vm->sr_local_macros = V_NIL;   /* #600 */
    vm->sr_local_vars   = V_NIL;
    vm->param_bindings  = V_NIL;   /* #504 */
    GC_call_with_alloc_lock(vm_list_add, vm);
    sampler_register_vm(vm);
}

val_t vm_param_binding(val_t param) {
    if (!vm) return V_FALSE;
    for (val_t l = vm->param_bindings; vis_pair(l); l = vcdr(l)) {
        val_t b = vcar(l);
        if (vcar(b) == param) return b;
    }
    return V_FALSE;
}

val_t vm_param_snapshot(void) {
    if (!vm) return V_NIL;
    /* Copied innermost last and consed on, so the order is kept. The list is
     * short (one entry per live parameterize binding), so walk it twice
     * instead of using a temporary array. */
    int n = 0;
    for (val_t l = vm->param_bindings; vis_pair(l); l = vcdr(l)) n++;
    val_t copy = V_NIL;
    for (int skip = n - 1; skip >= 0; skip--) {
        val_t l = vm->param_bindings;
        for (int i = 0; i < skip; i++) l = vcdr(l);
        val_t b = vcar(l);
        copy = scm_cons(scm_cons(vcar(b), vcdr(b)), copy);
    }
    return copy;
}

/* Free a VM given by pointer, without reading the thread-local `vm`
 * (ffi.c's thread-exit destructor runs after macOS has torn TLS down). */
void vm_free_vm(VM *v) {
    if (!v) return;
    /* A closure that outlives this thread (e.g. sent to another actor before
     * this one died with an error) must not keep pointing into a stack that
     * is about to be unmapped. */
    while (v->open_upvalues) {
        Upvalue *up = v->open_upvalues;
        gc_wb_slot(&up->closed, *up->location);
        up->location = &up->closed;
        v->open_upvalues = up->next;
    }
    sampler_unregister_vm(v);   /* before the frames are unmapped */
    GC_call_with_alloc_lock(vm_list_remove, v);
    munmap(v->stack,  vm_stack_bytes(v->stack_soft));
    munmap(v->frames, vm_frames_bytes(v->frames_soft));
    GC_FREE(v);
}

void vm_free(void) {
    vm_free_vm(vm);
    vm = NULL;
}

/* See the SCM_PROTECT / ExnHandler comment in eval.h: this is the partial,
 * dynamic-extent-scoped counterpart to vm_reset()'s full reset-to-base — it
 * rewinds only what the protected region itself pushed, so it's safe to call
 * from a nested guard/with-exception-handler without discarding legitimate
 * outer VM frames. */
/* The number of OP_PUSH_HANDLER frames in use. A C-level handler frame
 * (SCM_PROTECT, the tree-walker's guard, the with-exception-handler
 * primitive) saves it when it is set up and puts it back when it catches:
 * raise-continuable runs a compiled frame's handler in place with that frame
 * still counted, and if the handler leaves by raising to a C frame further
 * out, nothing else lowers the count again. Each such exit leaked one of the
 * VM_HANDLERS_MAX slots; after 64 every guard failed with "handler stack
 * overflow", or crashed. */
int  vm_handler_count_get(void)  { return vm ? vm->handler_count : 0; }
void vm_handler_count_set(int n) { if (vm) vm->handler_count = n; }

void vm_exn_state_save(int *frame_count, void **sp, void **open_upvalues) {
    if (!vm) { *frame_count = 0; *sp = NULL; *open_upvalues = NULL; return; }
    *frame_count = vm->frame_count;
    *sp = (void *)vm->sp;
    *open_upvalues = (void *)vm->open_upvalues;
}

/* After a stack-overflow error has unwound: replace the pages above the
 * current top of the value stack and frame array with fresh untouched
 * ones (mmap MAP_FIXED over the same addresses), which hands the memory
 * the deep recursion used back to the OS on every platform. Nothing
 * points above the current tops. */
static void vm_release_range(void *from, void *end) {
    uintptr_t pg = (uintptr_t)sysconf(_SC_PAGESIZE);
    uintptr_t a  = ((uintptr_t)from + pg - 1) & ~(pg - 1);
    uintptr_t b  = (uintptr_t)end;
    if (a >= b) return;
    void *p = mmap((void *)a, b - a, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANON | MAP_FIXED
#ifdef MAP_NORESERVE
                   | MAP_NORESERVE
#endif
                   , -1, 0);
    (void)p;   /* on failure the old pages simply stay; nothing else changes */
}

static void vm_release_overflow_pages(void) {
    if (!vm || !vm->overflowed) return;
    vm->overflowed = false;
    vm_release_range(vm->sp + VM_GC_SLACK, vm->stack + vm->stack_soft + VM_RELAX_SLOTS + VM_STACK_GUARD);
    vm_release_range(vm->frames + vm->frame_count + 1, vm->frames + vm->frames_soft + VM_RELAX_FRAMES);
}

/* ── Room for an unwind action after an overflow (#466) ───────────────
 * An unwind action runs at the raise point, where the stack may be exactly
 * full. vm_relax_enter raises the limits by VM_RELAX_* for the duration of
 * the action; it returns true if this call did it (the caller then calls
 * vm_relax_leave), false if an enclosing action already had. An action
 * that escapes leaves the relaxation on: the landing code calls
 * vm_relax_landing, which ends it when the VM is back at or below the depth
 * where it began (a landing inside the action keeps it). */
bool vm_relax_enter(void) {
    if (!vm || vm->relaxed) return false;
    vm->relaxed = true;
    vm->relax_floor = vm->frame_count;
    vm->frames_max = vm->frames_soft + VM_RELAX_FRAMES;
    vm->stack_max  = vm->stack_soft  + VM_RELAX_SLOTS;
    return true;
}

static void vm_relax_end(void) {
    vm->relaxed = false;
    vm->frames_max = vm->frames_soft;
    vm->stack_max  = vm->stack_soft;
}

void vm_relax_leave(bool owner) {
    if (owner && vm && vm->relaxed) vm_relax_end();
}

void vm_relax_landing(void) {
    if (vm && vm->relaxed && vm->frame_count <= vm->relax_floor) vm_relax_end();
}

void vm_exn_state_restore(int frame_count, void *sp, void *open_upvalues) {
    if (!vm) return;
    /* After closing, the open-upvalue list is exactly the still-live ones.
     * Do not put back the list saved at save time: an upvalue opened since
     * then for a slot below sp (a closure made after the save capturing an
     * older local) would be dropped while still open (#292 review). */
    (void)open_upvalues;
    vm_close_upvalues((val_t *)sp);
    vm->frame_count = frame_count;
    vm->cap_low = 0;
    vm->sp = (val_t *)sp;
    vm_relax_landing();
    vm_release_overflow_pages();
}

void vm_reset(void) {
    vm_close_upvalues(vm->stack);
    vm->sp = vm->stack;
    vm->frame_count = 0;
    vm->cap_low = 0; vm->last_cap = NULL;
    vm->open_upvalues = NULL;
    vm->handler_count = 0;
    vm_relax_landing();
    vm_release_overflow_pages();
}

/* Forward declaration — defined in eval.c where scm_cons / symbol.h are available. */
void maybe_jit_bcc(BcClosure *cl);
void jit_adopt_shared(BcClosure *cl);   /* runtime.c: take the chunk's compiled code, if any */

/* Quick inline guard: skip the call for the common case where jit_val is
 * already decided. */
/* A closure made after its chunk was compiled has no native code yet; give it
 * the chunk's before the call site decides how to run it. */
static inline void vm_adopt_jit(BcClosure *cl) {
    if (cl->jit_val == V_VOID) jit_adopt_shared(cl);
}

static inline void vm_maybe_jit(BcClosure *cl) {
    if (vm_debug_active) return;  /* JIT'd code bypasses breakpoints */
    if (cl->jit_val != V_VOID) return;
    maybe_jit_bcc(cl);   /* marks closures the JIT refuses V_FALSE (jit_gate) */
}

/* ── BcClosure allocation ────────────────────────────────────────────── */

BcClosure *vm_make_closure(Chunk *chunk, int nupvals) {
    BcClosure *cl = (BcClosure *)gc_alloc_pinned(
        sizeof(BcClosure) + (size_t)nupvals * sizeof(Upvalue *));
    cl->hdr.type    = T_BCCLOSURE;
    cl->hdr.flags   = 0;
    cl->hdr.fwd     = 0;
    cl->chunk       = chunk;
    cl->upval_count = nupvals;
    cl->jit_val     = V_VOID;
    for (int i = 0; i < nupvals; i++) cl->upvals[i] = NULL;
    return cl;
}

/* OP_FIX_FREE t i s: the closure in slots[t] (or in the box there) made
 * before slots[s] had its value gets captured value i = slots[s] (section 4
 * of docs/thoughts/flat-closures-2026-12-21.md). With shared Upvalues the
 * closure already sees the slot, so this only checks, in a Debug build,
 * that the compiler named the right capture. */
void vm_fix_free(val_t *slots, int t, int i, int s) {
    val_t v = slots[t];
    if (vis_pair(v)) v = vcar(v);   /* a boxed local (#448) */
    if (!vis_bcclosure(v) || i >= as_bcclosure(v)->upval_count)
        scm_raise(V_FALSE, "internal error: FIX_FREE on something that is not a closure");
#ifndef NDEBUG
    Upvalue *up = as_bcclosure(v)->upvals[i];
    if (!up || up->location != &slots[s])
        scm_raise(V_FALSE, "internal error: FIX_FREE names the wrong captured variable");
#else
    (void)s;
#endif
}

/* ── Upvalue management ──────────────────────────────────────────────── */

/* Find or create an open Upvalue for `slot` in the open-upvalue list.
   The list is kept in descending stack-address order. */
static Upvalue *open_upvalue(val_t *slot) {
    Upvalue *prev = NULL;
    Upvalue *up   = vm->open_upvalues;
    while (up && up->location > slot) { prev = up; up = up->next; }
    if (up && up->location == slot) return up;   /* already open */

    Upvalue *n  = CURRY_NEW_PINNED(Upvalue);
    n->hdr.type = T_UPVALUE; n->hdr.flags = 0; n->hdr.fwd = 0;
    n->location = slot;
    n->closed   = V_VOID;
    n->next     = up;
    if (prev) prev->next = n;
    else      vm->open_upvalues = n;
    return n;
}

/* Close all open upvalues at or above `last` on the stack.
   Called on scope exit (OP_CLOSE_UP) and frame pop (RETURN / TAIL_CALL). */
/* Close every open upvalue whose slot is at or above `last`: copy the
 * slot's value into the Upvalue and point it there. Must run on EVERY path
 * that lowers vm->sp below live slots -- normal returns, and also each
 * exception/continuation restore (vm_exn_state_restore, vm_reset, the
 * in-VM handler unwind, call/cc, with-restarts, the debugger, the embedding
 * API) and vm_free. Otherwise a closure that escaped the abandoned frames
 * keeps pointing at slots that the GC no longer scans (it scans only up to
 * sp), that later calls overwrite, or that are unmapped (issue #292
 * reviews). */
void vm_close_upvalues(val_t *last) {
    while (vm->open_upvalues && vm->open_upvalues->location >= last) {
        Upvalue *up  = vm->open_upvalues;
        gc_wb_slot(&up->closed, *up->location);
        up->location = &up->closed;
        vm->open_upvalues = up->next;
    }
}

/* See vm.h for why this exists (actor_spawn's cross-thread upvalue race).
 *
 * This does NOT close `bc`'s upvalues in place — an earlier version of
 * this fix did, and review caught a real regression: an open Upvalue is
 * shared (by pointer) by every closure that captured the same variable
 * from the same still-live scope, e.g. two sibling closures over one
 * named-let loop variable, or the enclosing frame's own OP_LOAD_LOCAL/
 * OP_STORE_LOCAL access to that exact stack slot. Force-closing the
 * shared object in place freezes the value for ALL of them the instant
 * one of them escapes to spawn — not just the one being spawned — which
 * is observably wrong for anything still running in the spawning thread:
 * confirmed with a repro where a sibling closure sharing the spawned
 * closure's loop variable, mutated and re-read after the spawn call,
 * silently saw the pre-spawn value instead of the mutation. vm_close_upvalues
 * itself never has this problem because it only ever runs at genuine scope
 * exit, when the local slot will provably never be read again by anyone.
 *
 * Instead, this builds an independent COPY of `bc` — same chunk, but with
 * every upvalue slot replaced by a fresh, already-closed snapshot of its
 * current value. The original closure object (and everything else that
 * may still reference its shared, still-open upvalues) is left completely
 * untouched, so same-thread sharers keep observing the live, mutable
 * variable exactly as they always have, right up to its normal scope-exit
 * close. Only the actor's private copy is frozen — snapshotting even an
 * already-closed upvalue too, rather than sharing it, since a "closed"
 * Upvalue can still be mutated later via OP_STORE_UP through any other
 * closure that shares it, which would otherwise still be an unsynchronized
 * cross-thread write/read race on that shared object. */
BcClosure *vm_snapshot_closure_for_escape(BcClosure *bc) {
    BcClosure *copy = vm_make_closure(bc->chunk, bc->upval_count);
    for (int i = 0; i < bc->upval_count; i++) {
        Upvalue *up  = bc->upvals[i];
        Upvalue *snap = CURRY_NEW_PINNED(Upvalue);
        snap->hdr.type = T_UPVALUE; snap->hdr.flags = 0; snap->hdr.fwd = 0;
        snap->closed = *up->location;
        snap->location = &snap->closed;
        snap->next = NULL;
        copy->upvals[i] = snap;
    }
    return copy;
}

/* ── Foreign call helper ─────────────────────────────────────────────── */

#ifndef NDEBUG
static void vm_check_pending_call(int argc);
#else
#define vm_check_pending_call(argc) ((void)0)
#endif
static val_t call_foreign(val_t callee, int argc, val_t *args) {
    vm_check_pending_call(argc);
    return apply_arr(callee, argc, args);
}

/* The compiler's own names for chunks that are not procedures the user wrote:
   top-level forms, and the loops and bodies made for `do` and `letrec`. The
   profiler does not report them. */
static bool is_internal_chunk(const char *name) {
    return !strcmp(name, "<toplevel>") || !strcmp(name, "<script>") ||
           !strcmp(name, "<jit>") || !strcmp(name, "<do>") ||
           !strcmp(name, "<letrec>");
}

/* Profiling hooks (#594, #623). With profiling off, which is the case that
   matters for speed, a call costs one store and one test of the global level,
   and a return one test of `frame->prof_cl`, a field of a frame it is already
   using. `prof_cl` is also the validity key: `prof_start_ns` is only written,
   and only read, when it is non-NULL. So a frame needs no clearing when
   profiling is switched on part way through a run, and the slow work stays
   out of line, where it does not enlarge vm_run. */

/* Start profiling `frame`, which is about to run `cl`; `counted` is false for
   a self tail call. Callers do this after vm_bind_args, so that a call with
   the wrong number of arguments is not counted on any path. */
static __attribute__((noinline)) void prof_frame_begin_slow(CallFrame *frame,
        const BcClosure *cl, bool counted) {
    if (cl->chunk->name && !is_internal_chunk(cl->chunk->name)) {
        frame->prof_cl = cl;
        frame->prof_start_ns = 0;
        if (counted)
            profiling_record_call(sym_intern_cstr(cl->chunk->name));
        if (curry_profiling_level >= 2)
            frame->prof_start_ns = profiling_now_ns();
    }
}

static inline void prof_frame_begin(CallFrame *frame, const BcClosure *cl,
                                    bool counted) {
    frame->prof_cl = NULL;
    if (__builtin_expect(curry_profiling_level >= 1, 0))
        prof_frame_begin_slow(frame, cl, counted);
}

/* Add the time spent in `frame` to the procedure it is charged to. Calls are
   counted on entry, so an exit that misses this loses time but never a call. */
static __attribute__((noinline)) void prof_frame_end_slow(const CallFrame *frame) {
    if (curry_profiling_level >= 2 && frame->prof_start_ns)
        profiling_record_time(sym_intern_cstr(frame->prof_cl->chunk->name),
                              frame->prof_start_ns);
}

static inline void prof_frame_end(const CallFrame *frame) {
    if (__builtin_expect(frame->prof_cl != NULL, 0))
        prof_frame_end_slow(frame);
}

/* A tail call to `cl` is about to reuse `frame`. An internal chunk is part of
   the procedure that tail-calls it, so that procedure stays charged. Otherwise
   the old procedure's time ends here; a self tail call is not counted. */
static __attribute__((noinline)) void prof_frame_tail_slow(CallFrame *frame,
        const BcClosure *cl) {
    if (cl->chunk->name && is_internal_chunk(cl->chunk->name))
        return;
    bool counted = cl != frame->prof_cl;
    prof_frame_end(frame);
    frame->prof_cl = NULL;
    if (curry_profiling_level >= 1)
        prof_frame_begin_slow(frame, cl, counted);
}

static inline void prof_frame_tail(CallFrame *frame, const BcClosure *cl) {
    if (__builtin_expect(curry_profiling_level >= 1 || frame->prof_cl != NULL, 0))
        prof_frame_tail_slow(frame, cl);
}

/* ── Return helper (shared by RETURN and non-BcClosure TAIL_CALL) ───── */

/* Pop the current frame and push `result` onto the caller's stack.
   Returns true if this was the outermost frame (caller should return). */
/* The rare part of pop_frame: `frame` was restored by a full continuation and
 * was made from C, and it has just been popped (vm->sp is below it). Its C
 * caller is gone, so the caller is a VM frame waiting for a call, and the
 * operands of that call are still on the stack: remove them. If the pending
 * call was a tail call the caller returns this value too, so go on. */
static bool __attribute__((noinline, cold)) pop_frame_fixup(CallFrame **frame_ptr, val_t result) {
    for (;;) {
        CallFrame *caller = &vm->frames[vm->frame_count - 1];
        int pargc = 0; bool pslot = false;
        int kind = chunk_pending_call(caller->closure->chunk, caller->ip, &pargc, &pslot, NULL);
        if (kind < 1 || vm->sp - vm->stack < pargc + (pslot ? 1 : 0))
            scm_raise_code(EC_CONTINUATION_EXPIRED,
                           "full continuation: a restored frame has no call to return to (internal error)");
        vm->sp -= pargc + (pslot ? 1 : 0);
        if (kind == 1) break;
        /* A tail call: the caller returns too. */
        prof_frame_end(caller);
        vm_close_upvalues(caller->slots);
        vm->frame_count--;
        if (vm->frame_count < vm->cap_low) vm->cap_low = vm->frame_count;
        if (vm->frame_count == 0) {
            vm->sp = vm->stack;
            *vm->sp++ = result;
            return true;
        }
        vm->sp = caller->slots - ((caller->flags & FRAME_CALLEE_SLOT) ? 1 : 0);
        if (!(caller->flags & FRAME_FIXUP)) break;
    }
    *vm->sp++ = result;
    *frame_ptr = &vm->frames[vm->frame_count - 1];
    return false;
}

static inline __attribute__((always_inline)) bool pop_frame(CallFrame **frame_ptr, val_t result) {
    CallFrame *frame = *frame_ptr;
    prof_frame_end(frame);
    vm_close_upvalues(frame->slots);
    vm->frame_count--;
    if (__builtin_expect(vm->frame_count < vm->cap_low, 0)) vm->cap_low = vm->frame_count;
    if (vm->frame_count == 0) {
        /* Restore stack to clean state and signal top-level return */
        vm->sp = vm->stack;
        *vm->sp++ = result;
        return true;
    }
    /* Remove callee (if this frame's calling convention reserved one --
     * see CallFrame::flags' own comment, vm.h) + args. */
    uint8_t flags = frame->flags;
    vm->sp = frame->slots - ((flags & FRAME_CALLEE_SLOT) ? 1 : 0);
    if (__builtin_expect(flags & FRAME_FIXUP, 0)) return pop_frame_fixup(frame_ptr, result);
    *vm->sp++ = result;
    *frame_ptr = &vm->frames[vm->frame_count - 1];
    return false;
}

/* ── Full continuations (prototype) ──────────────────────────────────────
 *
 * A full continuation is a copy of the VM's frames and value stack. The
 * interpreter keeps every frame's resume point in frame->ip (nothing is
 * cached in a C local across a call), and native code (bcjit.cpp) keeps its
 * values in the same stack slots and marks frame->ip before every call, so
 * the copy is a complete snapshot of both. Open upvalues are closed first: a
 * captured-and-assigned variable is boxed by the compiler (#448), so closing
 * copies a value that cannot change.
 *
 * C frames. A frame made from C (FRAME_FROM_C: a nested vm_run, or native
 * code) has a C caller that a copy does not contain. Two kinds exist.
 *  - Plumbing: the caller's pending call names a bytecode closure, so the C
 *    frames between are bcjit_call, apply_arr, jit_invoke, a nested vm_run
 *    and a native function. They hold no state of their own. A continuation
 *    may be captured through them and entered from them: entering abandons
 *    them (a longjmp to the outermost vm_run) and resumes every restored
 *    frame in the interpreter, and a restored FROM_C frame is marked
 *    FRAME_FIXUP so that pop_frame also removes the caller's pending operands.
 *  - Barriers: the pending call names anything else, a primitive such as map,
 *    apply or for-each. Its C frame holds state, so capture and entry are
 *    refused (continuation-expired, naming the limit) until it is converted.
 *
 * Other prototype limits: the same exception handlers and control-record
 * depth at the call as at the capture, and no exception handler installed
 * when entering from deeper in the C stack (the handlers' jmp_bufs are in the
 * frames that are abandoned). The wind chain is recorded and rewound on entry
 * (wind_rewind in runtime.c); a C primitive's cleanup frame on either side is
 * refused. */
typedef struct FullCont {
    VM       *owner;       /* the VM (thread) it was captured on             */
    int       nframes;     /* frames copied                                  */
    int       nslots;      /* value-stack slots copied; the result goes here */
    int       handlers;    /* vm->handler_count at capture                   */
    VmHandlerInfo *hsnap;  /* copy of vm->handler_stack[0 .. handlers)       */
    int       ctl;         /* ctl_depth() at capture                         */
    WindFrame *wind;       /* current_wind at capture, and its length: the
                              frames are immutable and chained by `prev`      */
    int       nwind;
    bool      ret;         /* the continuation is the return of the top frame (a tail call made
                              from a frame that has a C caller): deliver the value, then return */
    /* The copy is in pieces. This node holds frames [sf, nframes) and stack
     * slots [ss, nslots); frames [0, sf) and slots [0, ss) are the parent's
     * (and the parent's own parents'), which this capture found unchanged
     * since the parent was made. A node's frames are immutable. */
    struct FullCont *parent;
    int       sf, ss;      /* first frame and first slot held here           */
    int       depth;       /* nodes below this one in the chain              */
    CallFrame *frames;     /* frames [sf, nframes), indexed from 0; slots holds an offset from vm->stack */
    val_t     *stack;      /* vm->stack[ss .. nslots), indexed from 0         */
} FullCont;

/* A chain longer than this is flattened by the next capture (copied whole),
 * which bounds the work of entering one and what a long chain keeps alive. */
#define FULL_CONT_CHAIN_MAX 512

/* What the outermost vm_run (one that starts with no frames) leaves on the
 * control stack: the target of a full continuation entered from deeper in the
 * C stack. Being a record, it is gone when anything unwinds past that vm_run,
 * so it is never found stale. The jmp_buf is in vm_run, not in the dispatch
 * loop: a setjmp in that function slowed tight loops by 2%. The cost is that
 * the loop's own C frame is abandoned too, and the handlers of
 * OP_PUSH_HANDLER keep their jmp_bufs in it, so entering from deeper is
 * refused while one is installed. */
typedef struct ReentryRec {
    jmp_buf  jb;
    int      jit_depth;    /* g_jit_call_depth when the vm_run started */
} ReentryRec;

static const char *vm_frames_barrier(void);
static const char *vm_frames_barrier_prim(const char **prim);

/* A plain call/cc about to be called with the stack as it is: copy the VM for
 * it, or, where the stack cannot be copied, record why, so that the
 * escape-only continuation's error can say so (#843). prim_call_cc takes
 * either if the stack is still as it was. */
static val_t full_cont_capture(int argc, bool has_callee_slot, bool tail);
static void vm_pend_call_cc(int argc, bool has_callee_slot, bool tail) {
    const char *prim = NULL;
    const char *why = vm_frames_barrier_prim(&prim);
    if (why) {
        vm->pend_cc          = V_FALSE;
        vm->pend_cc_why      = prim ? prim : why;
        vm->pend_cc_why_prim = prim != NULL;
    } else {
        vm->pend_cc          = full_cont_capture(argc, has_callee_slot, tail);
        vm->pend_cc_why      = NULL;
        vm->pend_cc_why_prim = false;
    }
    vm->pend_cc_sp     = vm->sp;
    vm->pend_cc_frames = vm->frame_count;
}

static void full_cont_refuse(const char *why) {
    scm_raise_code(EC_CONTINUATION_EXPIRED, "full continuation: %s", why);
}

/* The continuation of the call at the top frame: `argc` operands (and the
 * callee if has_callee_slot) are still on the stack and are not part of it;
 * its result goes where they are. If `tail`, the call is the frame's last
 * act, so the continuation is the frame's own return. */
static val_t __attribute__((noinline)) full_cont_capture(int argc, bool has_callee_slot, bool tail) {
    const char *why = vm_frames_barrier();
    if (why) full_cont_refuse(why);
    CallFrame *top = &vm->frames[vm->frame_count - 1];
    int nframes = vm->frame_count;
    val_t *end  = vm->sp - argc - (has_callee_slot ? 1 : 0);
    bool ret = false;
    if (tail) {
        if (top->flags & FRAME_FROM_C) {
            /* Native code makes a tail call as a call followed by a return,
             * and a nested vm_run frame has a C caller. Keep the frame: the
             * value is delivered to it and it returns, which pop_frame does
             * with the caller's pending-call fixup. */
            ret = true;
        } else {
            nframes -= 1;
            end = top->slots - ((top->flags & FRAME_CALLEE_SLOT) ? 1 : 0);
        }
    }
    vm_close_upvalues(vm->stack);
    FullCont *fc = (FullCont *)gc_alloc(sizeof *fc);
    fc->owner    = vm;
    fc->nframes  = nframes;
    fc->nslots   = (int)(end - vm->stack);
    fc->handlers = vm->handler_count;
    fc->hsnap    = (VmHandlerInfo *)gc_alloc((size_t)(fc->handlers ? fc->handlers : 1) * sizeof(VmHandlerInfo));
    memcpy(fc->hsnap, vm->handler_stack, (size_t)fc->handlers * sizeof(VmHandlerInfo));
    fc->ctl      = ctl_depth_noescape();
    fc->wind     = current_wind;
    fc->nwind    = wind_length(current_wind);
    fc->ret      = ret;
    /* Share what has not run since the last capture. Frames below cap_low-1
     * are unchanged (a frame only changes while it is the running one, and
     * the lowest running index since then is cap_low-1); take one frame fewer
     * than that, so that the slot where the first copied frame starts is
     * read from a frame that is itself unchanged. The parent is the node of
     * the last capture's chain that holds the last shared frame; nodes that
     * hold only frames above it are left out, or a generator that yields a
     * million times would keep a million nodes. */
    int sf = 0;
    FullCont *parent = NULL;
    FullCont *last = (FullCont *)vm->last_cap;
    if (last && last->depth < FULL_CONT_CHAIN_MAX) {
        int lim = vm->cap_low - 2;
        if (lim > last->nframes) lim = last->nframes;
        if (lim > nframes) lim = nframes;
        if (lim > 0) {
            FullCont *n = last;
            while (n && n->sf >= lim) n = n->parent;
            if (n) { parent = n; sf = lim; }
        }
    }
    int ss = 0;
    if (parent) {
        CallFrame *f = &vm->frames[sf];
        ss = (int)(f->slots - vm->stack) - ((f->flags & FRAME_CALLEE_SLOT) ? 1 : 0);
    }
    fc->parent   = parent;
    fc->sf       = sf;
    fc->ss       = ss;
    fc->depth    = parent ? parent->depth + 1 : 0;
    fc->frames   = (CallFrame *)gc_alloc((size_t)(nframes - sf ? nframes - sf : 1) * sizeof(CallFrame));
    fc->stack    = (val_t *)gc_alloc((size_t)(fc->nslots - ss ? fc->nslots - ss : 1) * sizeof(val_t));
    memcpy(fc->stack, vm->stack + ss, (size_t)(fc->nslots - ss) * sizeof(val_t));
    for (int i = sf; i < nframes; i++) {
        fc->frames[i - sf] = vm->frames[i];
        fc->frames[i - sf].slots = (val_t *)(intptr_t)(vm->frames[i].slots - vm->stack);
    }
    vm->last_cap = fc;
    vm->cap_low  = vm->frame_count;
    Continuation *k = CURRY_NEW_PINNED(Continuation);
    k->hdr.type = T_CONTINUATION; k->hdr.flags = 0;
    k->jmpbuf = NULL; k->result = V_VOID; k->full = fc;
    return vptr(k);
}

/* Put the copy in place of the VM's frames and stack and give it `result`.
 * Returns true if the vm_run must return the value now (the continuation is
 * the end of the program or of the form), false if the interpreter continues
 * in the new top frame (*frame_out). */
static bool __attribute__((noinline)) full_cont_install(FullCont *fc, val_t result, CallFrame **frame_out) {
    vm_close_upvalues(vm->stack);   /* the frames being left keep their values in the closures */
    if (fc->nslots + 1 > vm->stack_max || fc->nframes > vm->frames_max)
        scm_raise_code(EC_STACK_OVERFLOW, "full continuation: stack too deep");
    /* The pieces, newest first: each holds the indices from its own start up
     * to where the piece above it starts. */
    int up_f = fc->nframes, up_s = fc->nslots;
    for (FullCont *n = fc; n; n = n->parent) {
        memcpy(vm->stack + n->ss, n->stack, (size_t)(up_s - n->ss) * sizeof(val_t));
        for (int i = n->sf; i < up_f; i++) {
            vm->frames[i] = n->frames[i - n->sf];
            vm->frames[i].slots = vm->stack + (intptr_t)n->frames[i - n->sf].slots;
        }
        up_f = n->sf; up_s = n->ss;
    }
    vm->last_cap = NULL;   /* the frames are rebuilt: share nothing with the next capture */
    vm->cap_low  = 0;
    for (int i = 0; i < fc->nframes; i++) {
        /* Profiling state is a start time taken at the original call; the
         * time since then is not this procedure's. prof_cl is the validity key. */
        vm->frames[i].prof_cl = NULL;
        vm->frames[i].prof_start_ns = 0;
        /* The C caller of a frame made from C is not in the copy; when this
         * frame returns, pop_frame must remove the caller's pending operands. */
        if (i > 0 && (vm->frames[i].flags & FRAME_FROM_C)) vm->frames[i].flags |= FRAME_FIXUP;
    }
    vm->frame_count = fc->nframes;
    vm->sp = vm->stack + fc->nslots;
    *vm->sp++ = result;
    if (fc->nframes == 0) return true;
    *frame_out = &vm->frames[fc->nframes - 1];
    if (fc->ret) {
        val_t r = *--vm->sp;
        bool done = pop_frame(frame_out, r);
        return done;
    }
    return false;
}

/* Enter a full continuation with `result`. `deep` is true when C frames of
 * the current stack lie between here and the outermost vm_run (a nested
 * vm_run, or native code): they are plumbing (checked), so they are
 * abandoned by a longjmp to the outermost vm_run, which then installs the
 * copy. Otherwise the interpreter installs it in place. Returns as
 * full_cont_install; with `deep` it does not return. */
static bool __attribute__((noinline)) full_cont_enter(Continuation *k, val_t result, bool deep, CallFrame **frame_out) {
    FullCont *fc = (FullCont *)k->full;
    /* The frames and slots are a copy of one thread's VM. Another thread has
     * its own stack and its own control records, and copying these in would
     * run this thread on frames of a different one. */
    if (fc->owner != vm) full_cont_refuse("called on a different thread than it was captured on");
    if (vm->handler_count != fc->handlers)
        full_cont_refuse("entered under a different exception handler or control record than it was captured under");
    /* The wind chain may differ: the frames being left run their `after`
     * thunks and the ones being entered their `before` thunks (R7RS). Check
     * first that it can be done, since the thunks have effects. */
    {
        const char *wwhy = wind_rewind_check(fc->wind, fc->nwind, fc->ctl);
        if (wwhy) full_cont_refuse(wwhy);
    }
    /* The same number of handlers is not the same handlers. A handler's catch
     * code and its jmp_buf belong to one vm_run activation, and its record
     * names a frame and an offset; once the frames are replaced, a raise would
     * jump to that offset in whatever function the copied frame now holds.
     * Enter only under the very handlers the continuation was captured under. */
    for (int i = 0; i < fc->handlers; i++) {
        const VmHandlerInfo *a = &vm->handler_stack[i], *b = &fc->hsnap[i];
        if (a->run_id != b->run_id || a->frame_idx != b->frame_idx ||
            a->frame_count != b->frame_count || a->sp != b->sp ||
            a->catch_offset != b->catch_offset)
            full_cont_refuse("entered under a different exception handler than it was captured under "
                             "(for example, from another top-level form)");
    }
    ReentryRec *rr = NULL;
    if (deep) {
        const char *why = vm_frames_barrier();
        if (why) full_cont_refuse(why);
        /* The handlers' jmp_bufs are in the dispatch loops' C frames, which
         * are about to be abandoned (all of them, the outermost loop too). */
        if (vm->handler_count != 0)
            full_cont_refuse("entered from deeper in the C stack (a nested vm_run or native code) "
                             "while an exception handler is installed");
        rr = (ReentryRec *)ctl_find_reentry();
        if (!rr) full_cont_refuse("there is no outermost vm_run to return to");
        /* Plumbing pushes no control records, so any record above the
         * outermost vm_run's belongs to a C frame that is about to be
         * abandoned (an escape continuation's jmp_buf, a C cleanup): a
         * frame the classification above took for plumbing when it was not
         * (see vm_frames_barrier). Its record would outlive its frame. A
         * Scheme dynamic-wind frame belongs to no C frame and may stay. */
        if (!ctl_only_winds_and_escapes_above(rr))
            full_cont_refuse("entered from deeper in the C stack while a C primitive has control records "
                             "installed (call/cc, with-mutex, ...)");
    }
    /* Every refusal is above: the thunks have effects. They run here, on the
     * stack of the call that entered, before the copy replaces it. */
    wind_rewind(fc->wind, fc->nwind);
    if (deep) {
        ctl_drop_escapes_above(rr);   /* their C frames are abandoned just below */
        vm->pend_k = vptr(k);
        vm->pend_val = result;
        _longjmp(rr->jb, 1);
    }
    return full_cont_install(fc, result, frame_out);
}

val_t prim_call_cc_full(int ac, val_t *av, void *ud) {
    (void)ac; (void)av; (void)ud;
    scm_raise_code(EC_CONTINUATION_EXPIRED,
                   "call/cc-full: not called directly from the interpreter or native code");
}

/* What the call opcodes do with a callee that is not a bytecode closure and
 * is one of the two things the interpreter must handle itself:
 *   1  callee was call/cc-full: *callee_out is now proc and the one
 *      argument on the stack is k (with a callee slot, it holds proc too);
 *      the opcode goes on as a call of proc
 *   2  callee was a full continuation: the interpreter is in the new top
 *      frame (*frame_out), the result is pushed
 *   3  the same, but vm_run must return the pushed value
 *   0  neither
 * `entry_depth` is the vm_run's: not 0 means C frames lie between this loop
 * and the outermost vm_run. */
static int __attribute__((noinline)) vm_special_call(val_t callee, int argc, bool has_callee_slot, bool tail,
                           int entry_depth, CallFrame **frame_out, val_t *callee_out) {
    if (vis_prim(callee) && as_prim(callee)->fn == prim_call_cc_full && argc == 1) {
        val_t k = full_cont_capture(argc, has_callee_slot, tail);
        val_t proc = vm->sp[-1];
        if (!vis_proc(proc)) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "call/cc-full: not a procedure");
        vm->sp[-1] = k;                                  /* the argument is k  */
        if (has_callee_slot) vm->sp[-2] = proc;          /* the callee is proc */
        *callee_out = proc;
        return 1;
    }
    if (vis_prim(callee) && as_prim(callee)->fn == prim_call_cc && argc == 1) {
        /* Plain call/cc: copy the VM now, so that the continuation can be
         * entered again after the call/cc has returned; prim_call_cc takes the
         * copy and adds the escape record that today's behaviour needs. Under a
         * C frame that cannot be re-entered there is no copy: escape-only. */
        if (vis_proc(vm->sp[-1])) vm_pend_call_cc(argc, has_callee_slot, tail);
        return 0;
    }
    if (vis_cont(callee) && as_cont(callee)->full && !(as_cont(callee)->jmpbuf && cc_is_live(as_cont(callee)))) {
        val_t result;
        val_t *args = vm->sp - argc;
        if (argc == 1) result = args[0];
        else {
            val_t lst = V_NIL;
            for (int i = argc - 1; i >= 0; i--) lst = scm_cons(args[i], lst);
            result = make_values_from_list(lst);
        }
        vm->sp -= argc + (has_callee_slot ? 1 : 0);
        return full_cont_enter(as_cont(callee), result, entry_depth != 0, frame_out) ? 3 : 2;
    }
    return 0;
}

/*
 * Validate argc against cl's declared arity, raising
 * EC_WRONG_NUMBER_OF_ARGUMENTS on mismatch. Fixed-arity (chunk->arity >= 0):
 * argc must equal arity exactly. Variadic (chunk->arity < 0, meaning
 * `fixed = -arity-1` required params plus one rest-list param): argc must
 * be >= fixed. Does not touch the stack or build the rest-arg list —
 * callers that need that done (the bytecode interpreter's calling
 * convention, see vm_bind_args below) do it themselves; the LLVM JIT's
 * generated function prologue does it internally via curry_jit_list_tail
 * once this check has confirmed argc is valid (src/llvm/codegen.cpp
 * emit_lambda, src/llvm/jit.cpp curry_jit_list_tail).
 *
 * Shared by vm_bind_args and every JIT-fast-path call site (apply_arr in
 * eval.c, and the vis_jitclosure branches of OP_CALL/OP_TAIL_CALL below) —
 * before this existed, JIT-compiled closures had no arity check at all,
 * same bug class as the bytecode interpreter, fixed the same way.
 */
void vm_check_arity(BcClosure *cl, int argc) {
    int arity = cl->chunk->arity;
    const char *nm = cl->chunk->name ? cl->chunk->name : "#<procedure>";
    if (arity >= 0) {
        if (argc < arity)
            scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS,
                "%s: too few arguments (got %d, need %d)", nm, argc, arity);
        if (argc > arity)
            scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS,
                "%s: too many arguments (got %d, need %d)", nm, argc, arity);
        return;
    }
    int fixed = -arity - 1;
    if (argc < fixed)
        scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS,
            "%s: too few arguments (got %d, need at least %d)", nm, argc, fixed);
}

/*
 * Validate (via vm_check_arity) and, for variadic closures, repack the
 * trailing arguments into a proper list — the bytecode interpreter's
 * calling convention, where arguments live as raw values in the callee's
 * local-variable window on vm->stack.
 *
 * `base` points at the `argc` already-pushed argument values (the callee's
 * about-to-be local-variable window). For a fixed-arity closure this
 * leaves the stack untouched. For a variadic closure the trailing
 * `argc - fixed` values at base[fixed..argc) are consed into a list stored
 * at base[fixed], and vm->sp is truncated to base+fixed+1 — the exact
 * local-window size compile_params() declared.
 *
 * Without this, OP_CALL/OP_TAIL_CALL/vm_run previously just set
 * slots=base, slot_count=argc unconditionally: a fixed-arity closure called
 * with the wrong argc silently read uninitialized stack slots for missing
 * params (or left extra args as live but unreferenced stack cells), and a
 * variadic closure's rest parameter ended up holding the raw last-pushed
 * argument instead of a list.
 *
 * Returns the slot_count to store in the CallFrame.
 */
static int vm_bind_args(BcClosure *cl, val_t *base, int argc) {
    vm_check_arity(cl, argc);
    int arity = cl->chunk->arity;
    if (arity >= 0) return argc;
    int fixed = -arity - 1;
    val_t rest = V_NIL;
    for (int i = argc - 1; i >= fixed; i--) rest = scm_cons(base[i], rest);
    base[fixed] = rest;
    vm->sp = base + fixed + 1;
    return fixed + 1;
}

/* Issue #162: a Chunk's glob_cache is shared by every actor thread
 * executing that compiled chunk concurrently (the normal case for N
 * actors spawned from one shared lambda literal). root->version is
 * already read/written with proper acquire/release (matching env.c's
 * seqlock release store on frame_grow), but cache[ci].slot/.version
 * themselves were plain, unsynchronized reads/writes -- so one thread's
 * write could race another's read with no ordering between them,
 * letting a reader observe a torn pair (a fresh version stamped next to
 * a stale slot, or vice versa, mixed from two different writers) and
 * wrongly take the fast path through a slot that doesn't correspond to
 * the version it appears to match.
 *
 * Fixed the same way root->version already is: version is the
 * synchronizing field (release on write, acquire on read); slot is
 * relaxed but always written BEFORE version's release and read AFTER
 * version's acquire, so a reader that observes a fresh version is
 * guaranteed -- by the release/acquire pairing -- to also observe the
 * slot write that preceded it, never a stale one from THE SAME writer.
 * Reading version first (rather than checking slot != NULL first, as
 * this code used to) is what makes that guarantee hold: the old order
 * let a reader load a possibly-stale slot before even checking whether
 * version had changed underneath it.
 *
 * That acquire/release pairing alone only protects one writer against
 * concurrent readers -- it does NOT protect one writer against another
 * concurrent writer. Two threads racing a cache-fill for the SAME entry
 * (e.g. both miss around a concurrent GLOBAL_ENV frame_grow, so thread A
 * computes a pre-grow (slot, ver) and thread B computes a post-grow
 * (slot, ver) for the same index) could interleave their two independent
 * stores into a torn pair neither of them produced: A's slot store, then
 * B's slot store, then B's version release, then A's version release
 * leaves (B's slot, A's version) visible -- a combination from neither
 * writer. gcache_lock/gcache_unlock below close that by serializing
 * WRITES only (reads stay fully lock-free through gcache_load, which is
 * still what makes the fast path fast); see chunk.h's own comment on
 * Chunk.glob_cache_lock for why a spinlock is cheap enough here (fills
 * are rare, never the hot read path). */
static inline void gcache_load(GlobCacheEntry *e, val_t **slot_out, uint32_t *ver_out) {
    *ver_out  = atomic_load_explicit((_Atomic uint32_t *)&e->version, memory_order_acquire);
    *slot_out = atomic_load_explicit((_Atomic(val_t *) *)&e->slot, memory_order_relaxed);
}
static inline void gcache_lock(Chunk *chunk) {
    int expected = 0;
    while (!atomic_compare_exchange_weak_explicit(
               (_Atomic int *)&chunk->glob_cache_lock, &expected, 1,
               memory_order_acquire, memory_order_relaxed)) {
        expected = 0; /* CAS clobbers expected on failure; reset before retry */
    }
}
static inline void gcache_unlock(Chunk *chunk) {
    atomic_store_explicit((_Atomic int *)&chunk->glob_cache_lock, 0, memory_order_release);
}
static inline void gcache_store(Chunk *chunk, int ci, val_t *slot, uint32_t ver) {
    gcache_lock(chunk);
    GlobCacheEntry *e = &chunk->glob_cache[ci];
    atomic_store_explicit((_Atomic(val_t *) *)&e->slot, slot, memory_order_relaxed);
    atomic_store_explicit((_Atomic uint32_t *)&e->version, ver, memory_order_release);
    gcache_unlock(chunk);
}

/* Issue #153: every slot dereferenced here (whether freshly looked up via
 * frame_lookup_versioned or fetched from a warm glob_cache entry) always
 * points into a ROOT EnvFrame's vals[] -- that's what OP_LOAD_GLOBAL/
 * OP_STORE_GLOBAL/OP_CALL_GLOBAL/load_global_cached mean by "global" --
 * which a DIFFERENT actor thread's frame_set/frame_define can write
 * concurrently, lock-free. A plain `*slot` read or write here is a data
 * race by the letter of C11 (see env.c's own doc comment on this same
 * class of bug); load_global_cached/OP_LOAD_GLOBAL's own root->version
 * check only validates the SLOT POINTER is still current, it says
 * nothing about the VALUE stored there being torn-read-safe against a
 * concurrent frame_set (frame_set never bumps version at all -- see
 * env.c). Relaxed suffices: ordering comes from the version check above
 * these calls, not from the value load/store itself. */
static inline val_t gslot_load(val_t *slot) {
    return atomic_load_explicit((_Atomic val_t *)slot, memory_order_relaxed);
}
static inline void gslot_store(val_t *slot, val_t v) {
    gc_wb_slot_atomic_relaxed(slot, v);
}

/* Shared cached global-variable lookup for OP_CALL_GLOBAL/
 * OP_TAIL_CALL_GLOBAL, which need this exact lookup fused with a call
 * rather than as a separate dispatch. Mirrors (does not replace)
 * OP_LOAD_GLOBAL's own inline copy below -- deliberately NOT refactored
 * to share one implementation, since OP_LOAD_GLOBAL's copy carries a
 * detailed comment about the acquire/release memory-ordering contract
 * with env.c's seqlock and is exactly the kind of already-reviewed,
 * concurrency-sensitive code not worth touching for a de-dup that isn't
 * otherwise necessary. Takes `chunk` explicitly (rather than the frame-
 * local CONSTS/GCACHE/TARGET_ENV macros below) so it reads as a plain,
 * self-contained function. Raises unbound-variable the same way. */
/* A module file loaded without define-library runs in a child of GLOBAL_ENV
 * (load_scheme_module): a name it does not define itself is found in the
 * parent frames. The slot found there is not cached: the cache is keyed on the
 * version of the target frame, which says nothing about a parent's slots. A
 * library root frame has no parent, so for it this is the plain lookup. */
static inline val_t *lookup_global_slot(EnvFrame *root, val_t sym, uint32_t *ver, bool *inherited) {
    val_t *slot = frame_lookup_versioned(root, sym, ver);
    *inherited = false;
    for (EnvFrame *p = root->parent; !slot && p; p = p->parent) {
        slot = frame_lookup_versioned(p, sym, ver);
        *inherited = slot != NULL;
    }
    return slot;
}

/* #526: a load (never a store) of a name the target frames do not bind falls
 * back to the core frame when the name is one the compiler's desugarings call
 * (%memv for case, %cons/%list/%append for quasiquote, %parameterize,
 * %define-syntax!, %make-record-type, ...; a closed list, modules.c), so these
 * forms work in a library that imports little or nothing. The slot is not
 * cached (it is not in the target frame). */
static val_t *lookup_global_slot_for_load(EnvFrame *root, val_t sym, uint32_t *ver, bool *inherited) {
    val_t *slot = lookup_global_slot(root, sym, ver, inherited);
    if (__builtin_expect(slot != NULL, 1)) return slot;
    slot = modules_core_slot(sym, ver);   /* NULL unless a desugaring name */
    *inherited = slot != NULL;
    return slot;
}

/* Issue #570: a flaky "unbound variable" seen only on CI. With
 * CURRY_DEBUG_UNBOUND set, a failed global lookup first prints what the
 * lookup saw (the symbol, the chunk and its environment, and whether the
 * symbol exists in the global environment) and the chunk's bytecode.
 * Without it, only the usual error is raised. Cold path. */
static void raise_unbound_global(Chunk *chunk, val_t sym, EnvFrame *root, const char *what)
    __attribute__((noreturn, cold, noinline));
static void raise_unbound_global(Chunk *chunk, val_t sym, EnvFrame *root, const char *what) {
    if (getenv("CURRY_DEBUG_UNBOUND")) {
        uint32_t ver = 0;
        bool inh = false;
        val_t *in_global = lookup_global_slot_for_load(as_env(GLOBAL_ENV), sym, &ver, &inh);
        fprintf(stderr,
                "[curry-debug-unbound] %s: %s\n"
                "  chunk %p name=%s source=%s\n"
                "  target_env=%s root=%p global_env=%p root_version=%u\n"
                "  symbol present in GLOBAL_ENV: %s\n",
                what, sym_cstr(sym), (void *)chunk,
                chunk->name ? chunk->name : "(none)",
                chunk->source_name ? chunk->source_name : "(none)",
                chunk->target_env == V_VOID ? "(void, uses GLOBAL_ENV)" : "(library or local env)",
                (void *)root, (void *)as_env(GLOBAL_ENV),
                (unsigned)atomic_load_explicit((_Atomic uint32_t *)&root->version,
                                               memory_order_acquire),
                in_global ? "yes" : "no");
        chunk_disasm(chunk, "chunk with the failed global lookup", stderr);
        fflush(stderr);
    }
    scm_raise_code(EC_UNBOUND_VARIABLE, "%s: %s", what, sym_cstr(sym));
}

static inline val_t load_global_cached(Chunk *chunk, int ci) {
    GlobCacheEntry *cache = chunk->glob_cache;
    EnvFrame *root = as_env(chunk->target_env == V_VOID ? GLOBAL_ENV : chunk->target_env);
    uint32_t root_ver = atomic_load_explicit((_Atomic uint32_t *)&root->version, memory_order_acquire);
    if (cache) {
        val_t *cslot; uint32_t cver;
        gcache_load(&cache[ci], &cslot, &cver);
        if (__builtin_expect(cslot != NULL && cver == root_ver, 1))
            return gslot_load(cslot);
    }
    val_t sym = chunk->constants[ci];
    uint32_t ver; bool inherited;
    val_t *slot = lookup_global_slot_for_load(root, sym, &ver, &inherited);
    if (!slot) raise_unbound_global(chunk, sym, root, "unbound variable");
    if (cache && !inherited) gcache_store(chunk, ci, slot, ver);
    return gslot_load(slot);
}

/* Why the C frames under the current VM frames cannot be abandoned or copied,
 * or NULL when there are none that matter. A frame made from C has a C caller
 * that is on the C stack now, and what that caller is decides everything:
 * the frame below it (its caller in the frame stack) is waiting for a call,
 * and if that call is of a bytecode closure, the C frames between are
 * plumbing; any other callee (a primitive such as map) is a C function with
 * state of its own. A frame already marked FRAME_FIXUP lost its C caller in a
 * re-entry. (A global callee is looked up now, not when the call was made, so
 * a program that redefines a global during the call can make a barrier look
 * like plumbing. A callee that was pushed is read from the stack and is exact.
 * The cost of the mistake is bounded where it would matter: entering from
 * deeper refuses unless only Scheme wind records and call/cc escape records
 * lie above the outermost vm_run's record (the escape records are dropped:
 * their C frames are abandoned); a handler or a C cleanup record refuses it. A
 * misclassified frame that only holds a lock or a pinned buffer is abandoned
 * and leaks it.)
 *
 * `(call/cc-full f)` with a global call/cc-full is plumbing too: the frame of
 * f hangs off the capture, and call/cc-full itself has no C frame. */
static const char *vm_frames_barrier(void) { return vm_frames_barrier_prim(NULL); }

/* As vm_frames_barrier; when the frame in the way belongs to a C primitive
 * that calls back into Scheme, and prim is not NULL, *prim is its name. */
static const char *vm_frames_barrier_prim(const char **prim) {
    /* The debugger's hook runs Scheme (vm_eval) between two instructions, where
     * the saved ip is not after a call, so a frame it starts cannot be
     * classified from its caller's code. */
    if (vm_debug_active) return "the debugger is active";
    /* Frames below cap_low-2 have not run since the last capture, which was made
     * only because every frame then passed this check: start above them. (The
     * verdict for a frame made from C looks up its callee global as it is now,
     * so a global rebound since then is not looked at again; the full scan was
     * no better, since it also read the current binding.) */
    int from = 1;
    if (vm->last_cap && vm->cap_low - 2 > 1) from = vm->cap_low - 2;
    for (int i = from; i < vm->frame_count; i++) {
        const CallFrame *f = &vm->frames[i];
        if (!(f->flags & FRAME_FROM_C) || (f->flags & FRAME_FIXUP)) continue;
        const CallFrame *caller = &vm->frames[i - 1];
        int argc = 0, gci = -1; bool cslot = false;
        int kind = chunk_pending_call(caller->closure->chunk, caller->ip, &argc, &cslot, &gci);
        if (kind < 1)
            /* guard runs its body under OP_CALL_CC, which calls call/cc from C */
            return chunk_op_ending_at(caller->closure->chunk, caller->ip) == OP_CALL_CC
                 ? "used inside a guard body"
                 : "used through a C frame that is not a call";
        if (!cslot && gci == CHUNK_CALLEE_SELF) continue;   /* the running closure called itself */
        val_t callee;
        if (cslot) {
            const val_t *ops_top = f->slots - ((f->flags & FRAME_CALLEE_SLOT) ? 1 : 0);
            if (ops_top - vm->stack < argc + 1) return "used through a C frame (unexpected stack layout)";
            callee = ops_top[-argc - 1];
        } else {
            const Chunk *ch = caller->closure->chunk;
            if (gci < 0 || gci >= ch->const_len) return "used through a C frame (unexpected call site)";
            EnvFrame *root = as_env(ch->target_env == V_VOID ? GLOBAL_ENV : ch->target_env);
            uint32_t ver; bool inherited;
            val_t *slot = lookup_global_slot_for_load(root, ch->constants[gci], &ver, &inherited);
            if (!slot) return "used through a C frame (the callee is not bound)";
            callee = gslot_load(slot);
        }
        if (vis_prim(callee) && (as_prim(callee)->fn == prim_call_cc_full || as_prim(callee)->fn == prim_call_cc)) continue;
        if (!vis_bcclosure(callee)) {
            if (prim && vis_prim(callee) && as_prim(callee)->name) *prim = as_prim(callee)->name;
            return "used through a C frame (a primitive such as map, apply or for-each)";
        }
    }
    return NULL;
}

/* Tier 2.5 step 1: shared fast path for every open-coded 1-argument
 * primitive opcode (OP_CAR/OP_CDR/OP_NULLP/OP_PAIRP) -- see opcode.h's
 * own comment on this whole opcode group for the full redefinition-
 * safety design this implements. `expected` is the specific prim_* this
 * call site was compiled for (compiler.c only ever emits one of these
 * opcodes when it already knows which primitive it's checking against);
 * calling THROUGH that same function pointer on a match, rather than a
 * per-opcode hardcoded call, is what lets one helper serve all four
 * opcodes instead of four near-identical copies (flagged by independent
 * code review). */
static inline val_t open_coded_unary1(Chunk *chunk, uint8_t ci, val_t x, PrimFn expected) {
    val_t current = load_global_cached(chunk, ci);
    if (__builtin_expect(vis_prim(current) && as_prim(current)->fn == expected, 1))
        return expected(1, &x, NULL);
    return call_foreign(current, 1, &x);
}

/* Tier 2.5 step 2: same shape as open_coded_unary1 above, for the
 * 2-argument open-coded arithmetic/comparison opcodes (OP_ADD/OP_SUB/
 * OP_MUL/OP_NUMEQ/OP_LT/OP_LE/OP_GT/OP_GE). Calls THROUGH `expected`
 * (the real prim_add/prim_num_lt/etc.) on a match rather than any
 * separate inline fast-path logic -- see builtins.h's own comment on
 * these opcodes' declarations for why that's required for correctness
 * (prim_num_lt/le/gt/ge's own 2-arg case dispatches to sx_lt/sx_le/
 * sx_gt/sx_ge for a symbolic operand, which a hand-rolled fixnum-or-
 * num_lt fast path would not replicate). */
static inline val_t open_coded_binary2(Chunk *chunk, uint8_t ci, val_t a, val_t b, PrimFn expected) {
    val_t current = load_global_cached(chunk, ci);
    val_t args2[2]; args2[0] = a; args2[1] = b;
    if (__builtin_expect(vis_prim(current) && as_prim(current)->fn == expected, 1))
        return expected(2, args2, NULL);
    return call_foreign(current, 2, args2);
}

/* A box for an assigned, captured variable (#448): a pair used as a cell. */
static inline val_t vm_make_box(val_t v) {
    Pair *p = (Pair *)gc_alloc_obj(sizeof(Pair));
    p->hdr.type = T_PAIR; p->hdr.flags = 0;
    p->car = v; p->cdr = V_NIL;
    return vptr(p);
}

/* OP_STORE_GLOBAL's body (also bcjit_store_global, for JIT-compiled code). */
static inline void store_global_cached(Chunk *chunk, int ci, val_t val) {
    GlobCacheEntry *cache = chunk->glob_cache;
    val_t target = chunk->target_env == V_VOID ? GLOBAL_ENV : chunk->target_env;
    EnvFrame *root = as_env(target);
    uint32_t root_ver = atomic_load_explicit((_Atomic uint32_t *)&root->version, memory_order_acquire);
    /* Compiled top-level set! on a bytecode-VM-compiled chunk goes
     * straight through this opcode -- gc_wb_slot below, never
     * env_set (env.c) -- so it must also hook the arithmetic-
     * redefinition taint check (issue #118) directly here.
     * env_define's OP_DEF_GLOBAL counterpart already routes
     * through env_define itself and needs no separate hook.
     * target == GLOBAL_ENV mirrors env_set's own check: a
     * set! against some other root frame (a define-library body)
     * isn't a real global-arithmetic redefinition. */
    if (target == GLOBAL_ENV)
        jit_maybe_taint_global_arith(chunk->constants[ci], val);
    val_t *cslot = NULL; uint32_t cver = 0;
    if (cache) gcache_load(&cache[ci], &cslot, &cver);
    if (__builtin_expect(cslot != NULL && cver == root_ver, 1)) {
        gslot_store(cslot, val);
    } else {
        val_t sym = chunk->constants[ci];
        uint32_t ver; bool inherited;
        val_t *slot = lookup_global_slot(root, sym, &ver, &inherited);
        /* #541: R7RS says assigning an unbound variable is an error; it
         * used to print a message and carry on. */
        if (!slot) scm_raise_code(EC_UNBOUND_VARIABLE, "set!: unbound variable: %s", sym_cstr(sym));
        {
            /* the slot belongs to GLOBAL_ENV when it was inherited from it */
            if (inherited && target != GLOBAL_ENV) jit_maybe_taint_global_arith(chunk->constants[ci], val);
            gslot_store(slot, val);
            if (cache && !inherited) gcache_store(chunk, ci, slot, ver);
        }
    }
}

/* OP_DEF_GLOBAL's body (also bcjit_def_global). */
static inline void def_global_cached(Chunk *chunk, int ci, val_t val) {
    val_t sym = chunk->constants[ci];
    val_t target = chunk->target_env == V_VOID ? GLOBAL_ENV : chunk->target_env;
    env_define(target, sym, val);
    /* #557: a script run from its .scc cache never reaches the compiler that
     * registers a definition hiding a form, so register it as it runs too. */
    compiler_note_defined_name(chunk->target_env, sym);
    /* Fill cache after define, using the (slot, version) pair from
     * one atomic frame_lookup_versioned call rather than fetching
     * the slot and then separately re-reading root->version — the
     * latter leaves a window where a second, concurrent define (on
     * another actor thread) could grow the frame again in between,
     * stamping this slot (valid for the generation env_define just
     * produced) with a newer version than the one it's actually
     * from, which would make every future cache hit trust it
     * regardless of whether it's since gone stale. */
    GlobCacheEntry *cache = chunk->glob_cache;
    if (cache) {
        EnvFrame *root = as_env(target);
        uint32_t ver;
        val_t *slot = frame_lookup_versioned(root, sym, &ver);
        if (slot) gcache_store(chunk, ci, slot, ver);
    }
}

/* OP_CONS's body (also bcjit_cons). Tier 2.5 step 1: open-coded cons -- see
 * opcode.h's own comment on this opcode group. The caller keeps a and b
 * reachable (on the VM stack, or in its own C frame) across the
 * allocation. */
static inline val_t open_coded_cons(Chunk *chunk, uint8_t ci, val_t a, val_t b) {
    val_t current = load_global_cached(chunk, ci);
    if (__builtin_expect(vis_prim(current) && as_prim(current)->fn == prim_cons, 1)) {
        Pair *p = (Pair *)gc_alloc_obj(sizeof(Pair));
        p->hdr.type = T_PAIR; p->hdr.flags = 0;
        p->car = a; p->cdr = b;
        return vptr(p);
    }
    val_t args2[2]; args2[0] = a; args2[1] = b;
    return call_foreign(current, 2, args2);
}

/* OP_CLOSURE's body (also bcjit_closure): a closure of `ch` created by
 * `encl` running with frame `slots`. `caps` is the (is_local, idx) byte
 * pair per upvalue that follows the opcode's operand. */
static inline BcClosure *make_closure_capturing(BcClosure *encl, val_t *slots,
                                                Chunk *ch, const uint8_t *caps) {
    BcClosure *cl = vm_make_closure(ch, ch->upval_count);
    for (int i = 0; i < ch->upval_count; i++) {
        uint8_t is_local = caps[2 * i];
        uint8_t idx      = caps[2 * i + 1];
        cl->upvals[i] = is_local ? open_upvalue(&slots[idx]) : encl->upvals[idx];
    }
    return cl;
}

#ifndef NDEBUG
/* Debug check of chunk_pending_call (full-continuations design, 4.3). When the
 * interpreter (call_foreign) or native code (bcjit_call) calls a procedure
 * through C, the frame on top of the VM stack is the caller and its saved ip
 * is the offset after the call instruction. The decoder must agree with what
 * the call site knows: the argument count. A disagreement means the saved ip
 * is not the offset after the call, or an operand size in the decoder is
 * wrong, and a re-entered continuation would put its result in the wrong
 * slot. 0 (an apply, say) is fine. Only every 64th call is checked
 * after the first 4096, because the decoder walks the caller's code from its
 * start. */
static void vm_check_pending_call(int argc) {
    static _Atomic unsigned n;
    unsigned k = atomic_fetch_add_explicit(&n, 1, memory_order_relaxed);
    if (k >= 4096 && (k & 63)) return;
    if (vm->frame_count < 1) return;
    const CallFrame *caller = &vm->frames[vm->frame_count - 1];
    int dargc = 0; bool slot = false;
    int r = chunk_pending_call(caller->closure->chunk, caller->ip, &dargc, &slot, NULL);
    if (r < 0 || ((r == 1 || r == 2) && dargc != argc)) {
        fprintf(stderr, "curry: pending call at ip offset %d of %s decoded as %d (argc %d, expected %d)\n",
                (int)(caller->ip - caller->closure->chunk->code),
                caller->closure->chunk->name ? caller->closure->chunk->name : "?", r, dargc, argc);
        abort();
    }
}
#else
#define vm_check_pending_call(argc) ((void)0)
#endif

/* ── Main dispatch loop ──────────────────────────────────────────────── */

static val_t vm_run_loop(BcClosure *top_closure, int argc) __attribute__((noinline));

/* vm_run starts a dispatch loop for top_closure. The one that starts with no
 * frames, the outermost, also leaves a CTL_REENTRY record: a full continuation
 * entered from deeper in the C stack (a nested vm_run, native code) abandons
 * those frames, the outermost loop's own among them, with a longjmp to it,
 * and a new loop installs the continuation (top_closure NULL). The record
 * lives with this activation and is removed here; an exception that unwinds
 * past it removes it with the other control records. */
val_t vm_run(BcClosure *top_closure, int argc) {
    if (__builtin_expect(vm->frame_count != 0, 1)) return vm_run_loop(top_closure, argc);
    ReentryRec rr;
    rr.jit_depth = g_jit_call_depth;
    ctl_push(CTL_REENTRY, &rr);
    volatile bool resume = false;
    if (_setjmp(rr.jb) != 0) {   /* _setjmp: no signal mask to save or restore (a syscall on macOS) */
        resume = true;
        g_jit_call_depth = rr.jit_depth;
    }
    val_t r = resume ? vm_run_loop(NULL, 0) : vm_run_loop(top_closure, argc);
    ctl_remove(&rr);
    return r;
}

static val_t vm_run_loop(BcClosure *top_closure, int argc) {
    /* jmp_bufs for OP_PUSH_HANDLER frames active in this vm_run invocation.
     * Indexed by vm->handler_count at push time.  Must live on this C frame
     * so that longjmp targets remain valid for the duration of this call.
     *
     * Invariant: vm->handler_count at entry is entry_handler_count.  After
     * vm_run returns, handler_count is restored (handlers are always paired
     * with OP_POP_HANDLER in normal execution; longjmp unwinds the rest). */
    /* Every nested vm_run is a big C frame (the handler table below is
     * kilobytes), and a primitive that calls back into Scheme -- apply, map,
     * for-each, sort, ... -- starts a new one per level of recursion through it.
     * Nothing bounded that: (define (f n) (+ 1 (apply f (list (- n 1)))))
     * killed the process with SIGSEGV after a few hundred levels, past any
     * guard. Raise a catchable stack-overflow instead (#376). */
    check_c_stack_depth("call");

    ExnHandler vm_exn_handlers[VM_HANDLERS_MAX];
    (void)vm_exn_handlers; /* suppress unused-var warning if no handlers pushed */
    const uint32_t my_run = ++vm->run_serial;   /* identifies this activation in handler records */

    int entry_depth = top_closure ? vm->frame_count : 0;  /* used to detect return from nested calls */
    int module_ci = 0;                  /* operand of OP_MODULE_FORM(_W) */
    int global_ci = 0;                  /* callee of OP_(TAIL_)CALL_GLOBAL(_W) */
    CallFrame *frame;
    if (top_closure) {
        if (vm->frame_count >= vm->frames_max)
            { vm_note_overflow(); scm_raise_code(EC_STACK_OVERFLOW, "call stack overflow (max %d frames)", vm->frames_max); }
        frame             = &vm->frames[vm->frame_count++];
        frame->closure    = top_closure;
        frame->flags      = FRAME_CALLEE_SLOT | FRAME_FROM_C;  /* the outermost frame: pop_frame's
                                            frame_count==0 path never reads the
                                            callee bit; FROM_C is read by
                                            vm_frames_barrier, but only for
                                            frames above index 0 */
        frame->ip         = top_closure->chunk->code;
        frame->slots      = vm->sp - argc;
        frame->slot_count = vm_bind_args(top_closure, frame->slots, argc);
        prof_frame_begin(frame, top_closure, true);
    } else {
        /* vm_run's longjmp from full_cont_enter: the C frames above it are gone,
         * and so is the loop that was running. Install the continuation that
         * was being entered and go on in its top frame. */
        Continuation *rk = as_cont(vm->pend_k);
        val_t rv = vm->pend_val;
        vm->pend_k = vm->pend_val = V_FALSE;
        if (full_cont_install((FullCont *)rk->full, rv, &frame)) return *--vm->sp;
    }

#define READ_U8()    (*frame->ip++)
#define READ_U16()   (frame->ip += 2, \
                      (uint16_t)(frame->ip[-2] | ((unsigned)frame->ip[-1] << 8)))
#define JUMP_ABS(t)  (frame->ip = frame->closure->chunk->code + (t))
#define CONSTS       (frame->closure->chunk->constants)
#define GCACHE       (frame->closure->chunk->glob_cache)
/* V_VOID means "this chunk was compiled without an explicit target env"
 * (every chunk before this field existed, and every ordinary top-level/
 * REPL/script compile today) -- falls back to GLOBAL_ENV. See chunk.h's
 * own comment on Chunk::target_env. */
#define TARGET_ENV   (frame->closure->chunk->target_env == V_VOID \
                        ? GLOBAL_ENV : frame->closure->chunk->target_env)
#define PUSH(v)      do { \
    if (vm->sp >= vm->stack + vm->stack_max) \
        { vm_note_overflow(); scm_raise_code(EC_STACK_OVERFLOW, "value stack overflow (max %d slots)", vm->stack_max); } \
    *vm->sp++ = (v); } while (0)
#define POP()        (*--vm->sp)
#define PEEK(n)      (vm->sp[-1-(n)])

#ifdef __GNUC__
    /* Threaded dispatch: each opcode handler jumps directly to the next
     * without going through a shared switch discriminator.  ~20% faster
     * on CPU-bound code (better branch-predictor utilisation per site). */
    static const void *const dt[OP_COUNT] = {
        [OP_LOAD_GLOBAL_W] = &&L_OP_LOAD_GLOBAL_W, [OP_STORE_GLOBAL_W] = &&L_OP_STORE_GLOBAL_W,
        [OP_DEF_GLOBAL_W]  = &&L_OP_DEF_GLOBAL_W, [OP_DEFINED_GLOBAL_W] = &&L_OP_DEFINED_GLOBAL_W,
        [OP_MODULE_FORM_W] = &&L_OP_MODULE_FORM_W, [OP_CLOSURE_W]    = &&L_OP_CLOSURE_W,
        [OP_CALL_GLOBAL_W] = &&L_OP_CALL_GLOBAL_W, [OP_TAIL_CALL_GLOBAL_W] = &&L_OP_TAIL_CALL_GLOBAL_W,
        [OP_CONST]       = &&L_OP_CONST,       [OP_CONST_W]      = &&L_OP_CONST_W,
        [OP_TRUE]        = &&L_OP_TRUE,        [OP_FALSE]        = &&L_OP_FALSE,
        [OP_NIL]         = &&L_OP_NIL,         [OP_VOID]         = &&L_OP_VOID,
        [OP_LOAD_LOCAL]  = &&L_OP_LOAD_LOCAL,  [OP_STORE_LOCAL]  = &&L_OP_STORE_LOCAL,
        [OP_LOAD_GLOBAL] = &&L_OP_LOAD_GLOBAL, [OP_STORE_GLOBAL] = &&L_OP_STORE_GLOBAL,
        [OP_DEF_GLOBAL]  = &&L_OP_DEF_GLOBAL, [OP_DEFINED_GLOBAL] = &&L_OP_DEFINED_GLOBAL,
        [OP_LOAD_UP]     = &&L_OP_LOAD_UP,     [OP_STORE_UP]     = &&L_OP_STORE_UP,
        [OP_POP]         = &&L_OP_POP,         [OP_DUP]          = &&L_OP_DUP,
        [OP_SWAP]        = &&L_OP_SWAP,        [OP_SLIDE]        = &&L_OP_SLIDE,
        [OP_ADD]         = &&L_OP_ADD,         [OP_SUB]          = &&L_OP_SUB,
        [OP_MUL]         = &&L_OP_MUL,         [OP_DIV]          = &&L_OP_DIV,
        [OP_NEG]         = &&L_OP_NEG,         [OP_ABS]          = &&L_OP_ABS,
        [OP_EXPT]        = &&L_OP_EXPT,
        [OP_EQ]          = &&L_OP_EQ,          [OP_LT]           = &&L_OP_LT,
        [OP_LE]          = &&L_OP_LE,          [OP_GT]           = &&L_OP_GT,
        [OP_GE]          = &&L_OP_GE,          [OP_NUMEQ]        = &&L_OP_NUMEQ,
        [OP_EQV]         = &&L_OP_EQV,         [OP_EQUAL]        = &&L_OP_EQUAL,
        [OP_NOT]         = &&L_OP_NOT,
        [OP_CONS]        = &&L_OP_CONS,        [OP_CAR]          = &&L_OP_CAR,
        [OP_CDR]         = &&L_OP_CDR,         [OP_SETCAR]       = &&L_OP_SETCAR,
        [OP_SETCDR]      = &&L_OP_SETCDR,      [OP_NULLP]        = &&L_OP_NULLP,
        [OP_PAIRP]       = &&L_OP_PAIRP,
        [OP_STRINGLEN]   = &&L_OP_STRINGLEN,   [OP_STRINGREF]    = &&L_OP_STRINGREF,
        [OP_CHARTOFIX]   = &&L_OP_CHARTOFIX,   [OP_FIXTOCHAR]    = &&L_OP_FIXTOCHAR,
        [OP_NUMBERP]     = &&L_OP_NUMBERP,     [OP_STRINGP]      = &&L_OP_STRINGP,
        [OP_SYMBOLP]     = &&L_OP_SYMBOLP,     [OP_CHARP]        = &&L_OP_CHARP,
        [OP_BOOLP]       = &&L_OP_BOOLP,       [OP_PROCP]        = &&L_OP_PROCP,
        [OP_VECTORP]     = &&L_OP_VECTORP,
        [OP_MAKEVEC]     = &&L_OP_MAKEVEC,     [OP_VECREF]       = &&L_OP_VECREF,
        [OP_VECSET]      = &&L_OP_VECSET,      [OP_VECLEN]       = &&L_OP_VECLEN,
        [OP_JUMP]        = &&L_OP_JUMP,        [OP_JUMP_FALSE]   = &&L_OP_JUMP_FALSE,
        [OP_JUMP_TRUE]   = &&L_OP_JUMP_TRUE,
        [OP_CALL]        = &&L_OP_CALL,        [OP_TAIL_CALL]    = &&L_OP_TAIL_CALL,
        [OP_RETURN]      = &&L_OP_RETURN,
        [OP_SELF_TAIL_CALL]   = &&L_OP_SELF_TAIL_CALL,
        [OP_CALL_GLOBAL]      = &&L_OP_CALL_GLOBAL,
        [OP_TAIL_CALL_GLOBAL] = &&L_OP_TAIL_CALL_GLOBAL,
        [OP_MODULE_FORM] = &&L_OP_MODULE_FORM,
        [OP_CLOSURE]     = &&L_OP_CLOSURE,     [OP_CLOSE_UP]     = &&L_OP_CLOSE_UP,
        [OP_APPLY]       = &&L_OP_APPLY,       [OP_TAIL_APPLY]   = &&L_OP_TAIL_APPLY,
        [OP_VALUES]       = &&L_OP_VALUES,
        [OP_VALUES_REF]  = &&L_OP_VALUES_REF,
        [OP_CALL_WITH_VALUES] = &&L_OP_CALL_WITH_VALUES,
        [OP_TAIL_CALL_WITH_VALUES] = &&L_OP_TAIL_CALL_WITH_VALUES,
        [OP_PUSH_HANDLER]= &&L_OP_PUSH_HANDLER,[OP_POP_HANDLER]  = &&L_OP_POP_HANDLER,
        [OP_RAISE]       = &&L_OP_RAISE,
        [OP_HANDLER_RETURNED] = &&L_OP_HANDLER_RETURNED,
        [OP_DISPLAY]     = &&L_OP_DISPLAY,     [OP_WRITE]        = &&L_OP_WRITE,
        [OP_NEWLINE]     = &&L_OP_NEWLINE,     [OP_NOP]          = &&L_OP_NOP,
        [OP_CALL_CC]     = &&L_OP_CALL_CC,
        [OP_BOX_LOCAL]   = &&L_OP_BOX_LOCAL,   [OP_UNBOX]        = &&L_OP_UNBOX,
        [OP_BOX_SET]     = &&L_OP_BOX_SET,
        [OP_VALUES_TO_LIST] = &&L_OP_VALUES_TO_LIST,
        [OP_FIX_FREE]    = &&L_OP_FIX_FREE,
    };
#   define CASE(op)  L_##op:
#   define NEXT      goto L_DISPATCH
    goto L_DISPATCH;  /* prime the pump */
#else /* no computed goto */
#   define CASE(op)  case op:
#   define NEXT      break
    for (;;) {
        if (__builtin_expect(vm_debug_active, 0)) vm_debug_hook(frame);
        /* Same interrupt safepoint as the computed-goto L_DISPATCH below --
         * see the comment there. Without this, a build on a compiler
         * without computed-goto support (anything not __GNUC__) would
         * silently never honor vm_interrupt_request(). */
        if (__builtin_expect(vm_interrupt_pending(), 0) && vm_interrupt_pending_and_clear())
            scm_raise_code(EC_INTERRUPTED, "interrupted");
        switch (READ_U8()) {
#endif

        /* ── Constants ──────────────────────────────────────────────── */
        CASE(OP_CONST)   PUSH(CONSTS[READ_U8()]);   NEXT;
        CASE(OP_CONST_W) PUSH(CONSTS[READ_U16()]);  NEXT;
        CASE(OP_TRUE)    PUSH(V_TRUE);               NEXT;
        CASE(OP_FALSE)   PUSH(V_FALSE);              NEXT;
        CASE(OP_NIL)     PUSH(V_NIL);                NEXT;
        CASE(OP_VOID)    PUSH(V_VOID);               NEXT;

        /* ── Locals ─────────────────────────────────────────────────── */
        CASE(OP_LOAD_LOCAL) {
            uint8_t i = READ_U8();
            PUSH(frame->slots[i]);
            NEXT;
        }
        CASE(OP_STORE_LOCAL) {
            uint8_t i = READ_U8();
            frame->slots[i] = POP();
            NEXT;
        }

        /* ── Globals ─────────────────────────────────────────────────── */
        CASE(OP_LOAD_GLOBAL) {
            uint8_t ci = READ_U8();
            GlobCacheEntry *cache = GCACHE;
            EnvFrame *root = as_env(TARGET_ENV);
            /* Acquire load: pairs with the release store in env.c's
             * seq_end_write, so a match against the cache entry's version
             * here guarantees its slot (stamped from the same
             * frame_lookup_versioned call that validated that version) is
             * still a slot in the CURRENT root->vals, not a stale one from
             * before a since-completed frame_grow. See env.c for why an
             * unsynchronized global-environment frame is unsafe when actor
             * threads share it. gcache_load/gcache_store (see issue #162,
             * above load_global_cached) give the cache entry ITSELF the
             * same acquire/release treatment -- two actors executing this
             * same compiled chunk concurrently would otherwise race on the
             * entry's own slot/version fields. */
            uint32_t root_ver = atomic_load_explicit((_Atomic uint32_t *)&root->version, memory_order_acquire);
            val_t loaded_gval;
            val_t *cslot = NULL; uint32_t cver = 0;
            if (cache) gcache_load(&cache[ci], &cslot, &cver);
            if (__builtin_expect(cslot != NULL && cver == root_ver, 1)) {
                loaded_gval = gslot_load(cslot);
            } else {
                val_t sym = CONSTS[ci];
                uint32_t ver; bool inherited;
                val_t *slot = lookup_global_slot_for_load(root, sym, &ver, &inherited);
                if (!slot) raise_unbound_global(frame->closure->chunk, sym, root, "unbound variable");
                if (cache && !inherited) gcache_store(frame->closure->chunk, ci, slot, ver);
                loaded_gval = gslot_load(slot);
            }
            PUSH(loaded_gval);
            NEXT;
        }
        CASE(OP_STORE_GLOBAL) {
            uint8_t ci = READ_U8();
            val_t val = POP();
            store_global_cached(frame->closure->chunk, ci, val);
            NEXT;
        }
        CASE(OP_DEF_GLOBAL) {
            uint8_t ci = READ_U8();
            val_t val = POP();
            def_global_cached(frame->closure->chunk, ci, val);
            NEXT;
        }
        /* The wide forms (#747): cold, so through the shared helpers. */
        CASE(OP_LOAD_GLOBAL_W) {
            int ci = READ_U16();
            PUSH(load_global_cached(frame->closure->chunk, ci));
            NEXT;
        }
        CASE(OP_STORE_GLOBAL_W) {
            int ci = READ_U16();
            val_t val = POP();
            store_global_cached(frame->closure->chunk, ci, val);
            NEXT;
        }
        CASE(OP_DEF_GLOBAL_W) {
            int ci = READ_U16();
            val_t val = POP();
            def_global_cached(frame->closure->chunk, ci, val);
            NEXT;
        }
        CASE(OP_DEFINED_GLOBAL_W) {
            val_t sym = CONSTS[READ_U16()];
            uint32_t ver; bool inherited;
            val_t *slot = lookup_global_slot_for_load(as_env(TARGET_ENV), sym, &ver, &inherited);
            PUSH(slot ? V_TRUE : V_FALSE);
            NEXT;
        }
        CASE(OP_DEFINED_GLOBAL) {
            /* Non-raising counterpart to OP_LOAD_GLOBAL (see opcode.h's
             * own comment) -- same TARGET_ENV-aware lookup, no inline
             * cache (not a hot path), pushes #t/#f instead of raising or
             * pushing the value itself. */
            uint8_t ci = READ_U8();
            val_t sym = CONSTS[ci];
            EnvFrame *root = as_env(TARGET_ENV);
            uint32_t ver; bool inherited;
            val_t *slot = lookup_global_slot_for_load(root, sym, &ver, &inherited);
            PUSH(slot ? V_TRUE : V_FALSE);
            NEXT;
        }

        /* ── Upvalues ───────────────────────────────────────────────── */
        CASE(OP_LOAD_UP) {
            uint8_t i = READ_U8();
            PUSH(*frame->closure->upvals[i]->location);
            NEXT;
        }
        CASE(OP_STORE_UP) {
            uint8_t i = READ_U8();
            val_t v = POP();
            gc_wb_slot(frame->closure->upvals[i]->location, v);
            NEXT;
        }

        /* ── Stack manipulation ─────────────────────────────────────── */
        CASE(OP_POP)  POP(); NEXT;
        CASE(OP_DUP)  { val_t v = PEEK(0); PUSH(v); NEXT; }
        CASE(OP_SWAP) { val_t a = POP(), b = POP(); PUSH(a); PUSH(b); NEXT; }
        CASE(OP_NOP)  NEXT;
        CASE(OP_BOX_LOCAL) {
            uint8_t a = READ_U8();
            frame->slots[a] = vm_make_box(frame->slots[a]);
            NEXT;
        }
        CASE(OP_UNBOX) {
            val_t b = PEEK(0);
            if (__builtin_expect(!vis_pair(b), 0)) scm_raise(V_FALSE, "internal error: UNBOX of a non-box");
            vm->sp[-1] = as_pair(b)->car;
            NEXT;
        }
        CASE(OP_BOX_SET) {
            val_t b = POP();
            val_t v = POP();
            if (__builtin_expect(!vis_pair(b), 0)) scm_raise(V_FALSE, "internal error: BOX_SET of a non-box");
            gc_wb_slot(&as_pair(b)->car, v);
            NEXT;
        }
        CASE(OP_CALL_CC) {
            /* guard's own call/cc. Not a call of the variable call/cc: code
             * that uses guard need not have that name bound, or may have
             * bound it to something else (#423). */
            val_t proc = POP();
            val_t r = scm_call_cc(proc);
            PUSH(r);
            NEXT;
        }

        /* ── Arithmetic ─────────────────────────────────────────────── */
        /* Tier 2.5 step 2: open-coded +, -, * -- see opcode.h's own comment
         * on this opcode group, and builtins.h's comment on prim_add/
         * prim_sub/prim_mul, for the full design (same redefinition-
         * safety guard as OP_CAR/OP_CDR/OP_CONS above, via
         * open_coded_binary2). Never emitted for a tail call -- same
         * reason as OP_CAR/OP_CDR/OP_CONS, see compiler.c's emission-site
         * comment. */
        CASE(OP_ADD) {
            uint8_t ci = READ_U8();
            val_t b = POP(), a = POP();
            PUSH(open_coded_binary2(frame->closure->chunk, ci, a, b, prim_add));
            NEXT;
        }
        CASE(OP_SUB) {
            uint8_t ci = READ_U8();
            val_t b = POP(), a = POP();
            PUSH(open_coded_binary2(frame->closure->chunk, ci, a, b, prim_sub));
            NEXT;
        }
        CASE(OP_MUL) {
            uint8_t ci = READ_U8();
            val_t b = POP(), a = POP();
            PUSH(open_coded_binary2(frame->closure->chunk, ci, a, b, prim_mul));
            NEXT;
        }
        CASE(OP_DIV) { val_t b = POP(), a = POP(); PUSH(num_div(a, b)); NEXT; }
        CASE(OP_NEG) { PUSH(num_neg(POP())); NEXT; }
        CASE(OP_ABS) { PUSH(num_abs(POP())); NEXT; }
        CASE(OP_EXPT) { val_t b = POP(), a = POP(); PUSH(num_expt(a, b)); NEXT; }

        /* ── Comparison ─────────────────────────────────────────────── */
        /* OP_EQ: genuinely unemitted dead code (see opcode.h), left with
         * its old 0-operand behavior -- deliberately NOT merged with
         * OP_NUMEQ below anymore (they used to share this body via
         * fallthrough; separated so OP_NUMEQ could take the new operand
         * without changing OP_EQ's contract). */
        CASE(OP_EQ) {
            val_t b = POP(), a = POP();
            if (__builtin_expect(vis_fixnum(a) & vis_fixnum(b), 1))
                PUSH(a == b ? V_TRUE : V_FALSE);
            else
                PUSH(num_eq(a, b) ? V_TRUE : V_FALSE);
            NEXT;
        }
        /* Tier 2.5 step 2: open-coded =/</<=/>/>= -- see the arithmetic
         * group's own comment just above for the design; open_coded_binary2
         * is what makes this safe for symbolic operands (see builtins.h). */
        CASE(OP_NUMEQ) {
            uint8_t ci = READ_U8();
            val_t b = POP(), a = POP();
            PUSH(open_coded_binary2(frame->closure->chunk, ci, a, b, prim_num_eq));
            NEXT;
        }
        CASE(OP_LT) {
            uint8_t ci = READ_U8();
            val_t b = POP(), a = POP();
            PUSH(open_coded_binary2(frame->closure->chunk, ci, a, b, prim_num_lt));
            NEXT;
        }
        CASE(OP_LE) {
            uint8_t ci = READ_U8();
            val_t b = POP(), a = POP();
            PUSH(open_coded_binary2(frame->closure->chunk, ci, a, b, prim_num_le));
            NEXT;
        }
        CASE(OP_GT) {
            uint8_t ci = READ_U8();
            val_t b = POP(), a = POP();
            PUSH(open_coded_binary2(frame->closure->chunk, ci, a, b, prim_num_gt));
            NEXT;
        }
        CASE(OP_GE) {
            uint8_t ci = READ_U8();
            val_t b = POP(), a = POP();
            PUSH(open_coded_binary2(frame->closure->chunk, ci, a, b, prim_num_ge));
            NEXT;
        }

        /* ── Identity / equivalence ─────────────────────────────────── */
        CASE(OP_EQV) {
            val_t b = POP(), a = POP();
            PUSH(scm_eqv(a, b) ? V_TRUE : V_FALSE);
            NEXT;
        }
        CASE(OP_EQUAL) {
            val_t b = POP(), a = POP();
            PUSH(scm_equal(a, b) ? V_TRUE : V_FALSE);
            NEXT;
        }
        CASE(OP_NOT) {
            PUSH(POP() == V_FALSE ? V_TRUE : V_FALSE);
            NEXT;
        }

        /* ── Pairs ──────────────────────────────────────────────────── */
        /* Tier 2.5 step 1: open-coded cons -- see opcode.h's own comment
         * on this group of opcodes for the full redefinition-safety
         * design. On the fast path this keeps the args on the REAL VM
         * stack and allocates directly from it, unchanged from before
         * this landing (gc_alloc may trigger a collection; args still on
         * vm->sp are found by it same as always). Only the rare mismatch
         * (redefined) path pops into C locals to call_foreign -- the same
         * "pass the address of a C-stack val_t" pattern OP_CAR/OP_CDR's
         * own fallback already uses, safe for the same reason (Boehm's
         * conservative stack scan covers it same as any other C local). */
        CASE(OP_CONS) {
            uint8_t ci = READ_U8();
            /* The operands stay on the VM stack until the pair exists. */
            val_t r = open_coded_cons(frame->closure->chunk, ci, vm->sp[-2], vm->sp[-1]);
            vm->sp -= 2;
            PUSH(r);
            NEXT;
        }
        /* Tier 2.5 step 1: open-coded car/cdr/null?/pair? -- see opcode.h's
         * own comment on this whole opcode group for the full
         * redefinition-safety design. Each CASE below is a thin wrapper
         * around open_coded_unary1 (this file, just above the dispatch
         * loop) -- collapsed into one shared helper (flagged by
         * independent code review: four near-identical 9-line blocks
         * differing only in which prim_* to compare/call) parameterized
         * on the specific primitive's own function pointer, so a future
         * fix to the guard logic only needs to change one place. Never
         * emitted at all for a call already known to be in tail position
         * -- see compiler.c's own emission-site comment for why: this
         * opcode's fallback (redefined-to-a-BcClosure) path always goes
         * through call_foreign, which recurses via apply_arr -> a nested
         * vm_run() rather than reusing the current CallFrame the way
         * OP_TAIL_CALL/OP_TAIL_CALL_GLOBAL do, so open-coding a genuine
         * tail call here would silently break proper tail-call
         * optimization for a redefined name called recursively -- a real,
         * confirmed regression caught by independent code review before
         * this comment existed, fixed by restricting open-coding to
         * non-tail call sites entirely rather than teaching this opcode
         * its own frame-reuse path. */
        CASE(OP_CAR) {
            uint8_t ci = READ_U8();
            val_t x = POP();
            PUSH(open_coded_unary1(frame->closure->chunk, ci, x, prim_car));
            NEXT;
        }
        CASE(OP_CDR) {
            uint8_t ci = READ_U8();
            val_t x = POP();
            PUSH(open_coded_unary1(frame->closure->chunk, ci, x, prim_cdr));
            NEXT;
        }
        CASE(OP_SETCAR) {
            val_t v = POP(), p = POP();
            GC_WB(as_pair(p), car, v);
            PUSH(V_VOID);
            NEXT;
        }
        CASE(OP_SETCDR) {
            val_t v = POP(), p = POP();
            GC_WB(as_pair(p), cdr, v);
            PUSH(V_VOID);
            NEXT;
        }
        CASE(OP_NULLP) {
            uint8_t ci = READ_U8();
            val_t x = POP();
            PUSH(open_coded_unary1(frame->closure->chunk, ci, x, prim_null_p));
            NEXT;
        }
        CASE(OP_PAIRP) {
            uint8_t ci = READ_U8();
            val_t x = POP();
            PUSH(open_coded_unary1(frame->closure->chunk, ci, x, prim_pair_p));
            NEXT;
        }

        /* ── Strings / chars ─────────────────────────────────────────── */
        CASE(OP_STRINGLEN) {
            /* Delegate: string-length returns char count, not byte length. */
            val_t v = POP();
            val_t fn = env_lookup(GLOBAL_ENV, sym_intern_cstr("string-length"));
            val_t args[1] = {v};
            PUSH(call_foreign(fn, 1, args));
            NEXT;
        }
        CASE(OP_STRINGREF) {
            /* UTF-8 indexing is complex; delegate to the existing builtin. */
            val_t args[2]; args[1] = POP(); args[0] = POP();
            val_t fn = env_lookup(GLOBAL_ENV, sym_intern_cstr("string-ref"));
            PUSH(call_foreign(fn, 2, args));
            NEXT;
        }
        CASE(OP_CHARTOFIX) { PUSH(vfix((intptr_t)vunchr(POP()))); NEXT; }
        CASE(OP_FIXTOCHAR) { PUSH(vchr((uint32_t)vunfix(POP()))); NEXT; }

        /* ── Type predicates ─────────────────────────────────────────── */
        CASE(OP_NUMBERP) { PUSH(vis_number(POP())              ? V_TRUE : V_FALSE); NEXT; }
        CASE(OP_STRINGP) { PUSH(vis_string(POP())              ? V_TRUE : V_FALSE); NEXT; }
        CASE(OP_SYMBOLP) { PUSH(vis_symbol(POP())              ? V_TRUE : V_FALSE); NEXT; }
        CASE(OP_CHARP)   { PUSH(vis_char(POP())                ? V_TRUE : V_FALSE); NEXT; }
        CASE(OP_BOOLP)   {
            val_t v = POP();
            PUSH((v == V_TRUE || v == V_FALSE)             ? V_TRUE : V_FALSE);
            NEXT;
        }
        CASE(OP_PROCP) {
            val_t v = POP();
            PUSH((vis_proc(v) || vis_bcclosure(v))         ? V_TRUE : V_FALSE);
            NEXT;
        }
        CASE(OP_VECTORP) { PUSH(vis_vector(POP())              ? V_TRUE : V_FALSE); NEXT; }

        /* ── Vectors ─────────────────────────────────────────────────── */
        CASE(OP_MAKEVEC) {
            uint8_t argc2 = READ_U8();
            val_t *args   = vm->sp - argc2;
            val_t fn = env_lookup(GLOBAL_ENV, sym_intern_cstr("make-vector"));
            val_t result = call_foreign(fn, (int)argc2, args);
            vm->sp -= argc2;
            PUSH(result);
            NEXT;
        }
        CASE(OP_VECREF) {
            val_t idx = POP(), vec = POP();
            PUSH(as_vec(vec)->data[vunfix(idx)]);
            NEXT;
        }
        CASE(OP_VECSET) {
            val_t val = POP(), idx = POP(), vec = POP();
            gc_wb_slot(&as_vec(vec)->data[vunfix(idx)], val);
            PUSH(V_VOID);
            NEXT;
        }
        CASE(OP_VECLEN) {
            PUSH(vfix((intptr_t)as_vec(POP())->len));
            NEXT;
        }

        /* ── Control flow ────────────────────────────────────────────── */
        CASE(OP_JUMP) {
            uint16_t target = READ_U16();
            JUMP_ABS(target);
            NEXT;
        }
        CASE(OP_JUMP_FALSE) {
            uint16_t target = READ_U16();
            val_t cond = POP();
            if (cond == V_FALSE) JUMP_ABS(target);
            NEXT;
        }
        CASE(OP_JUMP_TRUE) {
            uint16_t target = READ_U16();
            val_t cond = POP();
            if (cond != V_FALSE) JUMP_ABS(target);
            NEXT;
        }

        /* ── Calls ───────────────────────────────────────────────────── */
        CASE(OP_CALL) {
            uint8_t argc2 = READ_U8();
            val_t callee  = PEEK(argc2);

retry_call:
            if (vis_bcclosure(callee)) {
                BcClosure *cl = as_bcclosure(callee);
                /* Tiered JIT: hot-swap to native code once compiled. */
                vm_adopt_jit(cl);
                if (vis_jitclosure(cl->jit_val) && g_jit_call_depth < JIT_CALL_DEPTH_LIMIT && !jit_arith_tainted()
                    && curry_profiling_level == 0 && !vm_debug_active) {
                    vm_check_arity(cl, argc2);
                    val_t *call_args = vm->sp - argc2;
                    val_t result = jit_invoke(cl, (int)argc2, call_args);
                    vm->sp -= argc2 + 1;
                    PUSH(result);
                    NEXT;
                }
                vm_maybe_jit(cl);
                if (vm->frame_count >= vm->frames_max)
                    { vm_note_overflow(); scm_raise_code(EC_STACK_OVERFLOW, "call stack overflow (max %d frames)", vm->frames_max); }
                CallFrame *nf  = &vm->frames[vm->frame_count++];
                nf->closure    = cl;
                nf->flags      = FRAME_CALLEE_SLOT;  /* PEEK(argc2) above found the
                                                 callee already on the
                                                 stack below the args */
                nf->ip         = cl->chunk->code;
                nf->slots      = vm->sp - argc2;
                nf->slot_count = vm_bind_args(cl, nf->slots, argc2);
                prof_frame_begin(nf, cl, true);
                frame = nf;
            } else {
                {   /* call/cc-full and full continuations are the interpreter's own (see vm_special_call) */
                    int special = vm_special_call(callee, argc2, true, false, entry_depth, &frame, &callee);
                    if (special == 1) goto retry_call;
                    if (special == 2) NEXT;
                    if (special == 3) return *--vm->sp;
                }
                val_t *call_args = vm->sp - argc2;
                val_t result     = call_foreign(callee, (int)argc2, call_args);
                vm->sp -= argc2 + 1;   /* pop args + callee */
                PUSH(result);
            }
            NEXT;
        }

        CASE(OP_TAIL_CALL) {
            uint8_t argc2 = READ_U8();
            val_t callee  = PEEK(argc2);
retry_tail:
            if (vis_bcclosure(callee)) {
                BcClosure *cl = as_bcclosure(callee);
                /* Tiered JIT: hot-swap to native code once compiled. */
                vm_adopt_jit(cl);
                if (vis_jitclosure(cl->jit_val) && g_jit_call_depth < JIT_CALL_DEPTH_LIMIT && !jit_arith_tainted()
                    && curry_profiling_level == 0 && !vm_debug_active
                    && !(frame->flags & FRAME_FIXUP)) {   /* see #831 */
                    vm_check_arity(cl, argc2);
                    val_t *call_args = vm->sp - argc2;
                    val_t result = jit_invoke(cl, (int)argc2, call_args);
                    vm->sp -= argc2 + 1;
                    if (pop_frame(&frame, result)) return *--vm->sp;
                    if (vm->frame_count == entry_depth) return *--vm->sp;
                    NEXT;
                }
                vm_maybe_jit(cl);
                val_t *new_args = vm->sp - argc2;
                vm_close_upvalues(frame->slots);
                memmove(frame->slots, new_args, argc2 * sizeof(val_t));
                vm->sp            = frame->slots + argc2;
                frame->closure    = cl;
                frame->ip         = cl->chunk->code;
                frame->slot_count = vm_bind_args(cl, frame->slots, argc2);
                prof_frame_tail(frame, cl);
            } else {
                {   /* call/cc-full and full continuations are the interpreter's own (see vm_special_call) */
                    int special = vm_special_call(callee, argc2, true, true, entry_depth, &frame, &callee);
                    if (special == 1) goto retry_tail;
                    if (special == 2) NEXT;
                    if (special == 3) return *--vm->sp;
                }
                /* Non-BcClosure in tail position: call then return. */
                val_t *call_args = vm->sp - argc2;
                val_t result     = call_foreign(callee, (int)argc2, call_args);
                vm->sp -= argc2 + 1;
                if (pop_frame(&frame, result)) return *--vm->sp;
                if (vm->frame_count == entry_depth) return *--vm->sp;
            }
            NEXT;
        }

        CASE(OP_SELF_TAIL_CALL) {
            /* Tail-call the CURRENTLY EXECUTING closure -- the compiler
             * only ever emits this when it has proven (compile_call,
             * compiler.c) the callee is always this exact closure (a
             * named-let loop's own private, never-set!'d upvalue self-
             * reference), so no PEEK/vis_bcclosure branch is needed at
             * all: cl is definitionally frame->closure, and there is no
             * callee slot on the stack to skip past when reading args or
             * adjusting sp -- unlike OP_TAIL_CALL, argc2 args are the
             * ENTIRE stack contribution of this call. */
            uint8_t argc2 = READ_U8();
            BcClosure *cl = frame->closure;
            /* Tiered JIT: hot-swap to native code once compiled. jit_val
             * is dynamic per-closure state a hot self-recursive loop's
             * own iterations can cross the promotion threshold during --
             * unlike callee identity (statically proven), jit_val is NOT
             * statically known and must still be checked every
             * iteration. */
            vm_adopt_jit(cl);
            if (vis_jitclosure(cl->jit_val) && g_jit_call_depth < JIT_CALL_DEPTH_LIMIT && !jit_arith_tainted()
                && curry_profiling_level == 0 && !vm_debug_active
                    && !(frame->flags & FRAME_FIXUP)) {   /* see #831 */
                vm_check_arity(cl, argc2);
                val_t *call_args = vm->sp - argc2;
                val_t result = jit_invoke(cl, (int)argc2, call_args);
                vm->sp -= argc2;
                if (pop_frame(&frame, result)) return *--vm->sp;
                if (vm->frame_count == entry_depth) return *--vm->sp;
                NEXT;
            }
            vm_maybe_jit(cl);
            val_t *new_args = vm->sp - argc2;
            vm_close_upvalues(frame->slots);
            memmove(frame->slots, new_args, argc2 * sizeof(val_t));
            vm->sp            = frame->slots + argc2;
            frame->ip         = cl->chunk->code;
            frame->slot_count = vm_bind_args(cl, frame->slots, argc2);
            prof_frame_tail(frame, cl);
            NEXT;
        }

        CASE(OP_CALL_GLOBAL_W) {
            global_ci = READ_U16();
            goto call_global;
        }
        CASE(OP_CALL_GLOBAL) {
            global_ci = READ_U8();
        call_global:;
            /* Fused OP_LOAD_GLOBAL + OP_CALL: one dispatch instead of two
             * for the most common call shape (calling a plain top-level
             * function), with NO callee slot pushed at all -- unlike an
             * earlier version of this opcode, which inserted the looked-
             * up callee back onto the stack via memmove to match OP_CALL's
             * layout. That worked but measured no real performance win
             * (the memmove roughly cancelled out the dispatch savings);
             * CallFrame::flags (FRAME_CALLEE_SLOT) (vm.h) now lets pop_frame handle
             * a frame with no callee slot correctly, so the callee is
             * simply never pushed, matching Kaappi's own design (see
             * docs/archive/performance-chez-kaappi.md §4.1) and actually
             * delivering the dispatch-iteration saving. Every non-
             * BcClosure callee still goes through call_foreign here
             * exactly as OP_CALL itself does, which is what makes this
             * safe for every callee type curry has (primitives,
             * continuations, parameter objects, FFI functions), not just
             * closures -- the specific failure Kaappi's own postmortem
             * documented for a naively-fused call opcode that only
             * dispatched two callee types directly instead of reusing the
             * universal trampoline. */
            uint8_t argc2  = READ_U8();
            val_t callee   = load_global_cached(frame->closure->chunk, global_ci);

retry_callg:
            if (vis_bcclosure(callee)) {
                BcClosure *cl = as_bcclosure(callee);
                vm_adopt_jit(cl);
                if (vis_jitclosure(cl->jit_val) && g_jit_call_depth < JIT_CALL_DEPTH_LIMIT && !jit_arith_tainted()
                    && curry_profiling_level == 0 && !vm_debug_active) {
                    vm_check_arity(cl, argc2);
                    val_t *call_args = vm->sp - argc2;
                    val_t result = jit_invoke(cl, (int)argc2, call_args);
                    vm->sp -= argc2;
                    PUSH(result);
                    NEXT;
                }
                vm_maybe_jit(cl);
                if (vm->frame_count >= vm->frames_max)
                    { vm_note_overflow(); scm_raise_code(EC_STACK_OVERFLOW, "call stack overflow (max %d frames)", vm->frames_max); }
                CallFrame *nf  = &vm->frames[vm->frame_count++];
                nf->closure    = cl;
                nf->flags      = 0;  /* no callee pushed above */
                nf->ip         = cl->chunk->code;
                nf->slots      = vm->sp - argc2;
                nf->slot_count = vm_bind_args(cl, nf->slots, argc2);
                prof_frame_begin(nf, cl, true);
                frame = nf;
            } else {
                {   /* call/cc-full and full continuations are the interpreter's own (see vm_special_call) */
                    int special = vm_special_call(callee, argc2, false, false, entry_depth, &frame, &callee);
                    if (special == 1) goto retry_callg;
                    if (special == 2) NEXT;
                    if (special == 3) return *--vm->sp;
                }
                val_t *call_args = vm->sp - argc2;
                val_t result     = call_foreign(callee, (int)argc2, call_args);
                vm->sp -= argc2;
                PUSH(result);
            }
            NEXT;
        }

        CASE(OP_TAIL_CALL_GLOBAL_W) {
            global_ci = READ_U16();
            goto tail_call_global;
        }
        CASE(OP_TAIL_CALL_GLOBAL) {
            global_ci = READ_U8();
        tail_call_global:;
            /* Fused OP_LOAD_GLOBAL + OP_TAIL_CALL -- see OP_CALL_GLOBAL's
             * comment just above for the full rationale (no callee slot
             * pushed at all, CallFrame::flags (FRAME_CALLEE_SLOT) lets pop_frame
             * handle it). This branch never creates a new CallFrame (a
             * tail call reuses the current one in place), so it never
             * touches flags -- that flag describes how the
             * CURRENT frame was originally entered, unaffected by which
             * opcode later tail-calls within it. */
            uint8_t argc2  = READ_U8();
            val_t callee   = load_global_cached(frame->closure->chunk, global_ci);

retry_tailg:
            if (vis_bcclosure(callee)) {
                BcClosure *cl = as_bcclosure(callee);
                vm_adopt_jit(cl);
                if (vis_jitclosure(cl->jit_val) && g_jit_call_depth < JIT_CALL_DEPTH_LIMIT && !jit_arith_tainted()
                    && curry_profiling_level == 0 && !vm_debug_active
                    && !(frame->flags & FRAME_FIXUP)) {   /* see #831 */
                    vm_check_arity(cl, argc2);
                    val_t *call_args = vm->sp - argc2;
                    val_t result = jit_invoke(cl, (int)argc2, call_args);
                    vm->sp -= argc2;
                    if (pop_frame(&frame, result)) return *--vm->sp;
                    if (vm->frame_count == entry_depth) return *--vm->sp;
                    NEXT;
                }
                vm_maybe_jit(cl);
                val_t *new_args = vm->sp - argc2;
                vm_close_upvalues(frame->slots);
                memmove(frame->slots, new_args, argc2 * sizeof(val_t));
                vm->sp            = frame->slots + argc2;
                frame->closure    = cl;
                frame->ip         = cl->chunk->code;
                frame->slot_count = vm_bind_args(cl, frame->slots, argc2);
                prof_frame_tail(frame, cl);
            } else {
                {   /* call/cc-full and full continuations are the interpreter's own (see vm_special_call) */
                    int special = vm_special_call(callee, argc2, false, true, entry_depth, &frame, &callee);
                    if (special == 1) goto retry_tailg;
                    if (special == 2) NEXT;
                    if (special == 3) return *--vm->sp;
                }
                val_t *call_args = vm->sp - argc2;
                val_t result     = call_foreign(callee, (int)argc2, call_args);
                vm->sp -= argc2;
                if (pop_frame(&frame, result)) return *--vm->sp;
                if (vm->frame_count == entry_depth) return *--vm->sp;
            }
            NEXT;
        }

        CASE(OP_MODULE_FORM_W) {
            module_ci = READ_U16();
            goto module_form;
        }
        CASE(OP_MODULE_FORM) {
            module_ci = READ_U8();
        module_form:;
            /* See chunk.h's Chunk::module_form_cache and opcode.h's own
             * comment. Not tail/non-tail-distinguished -- eval()'s
             * dispatch for import/define-library/library always returns
             * normally (side-effecting declarations, never altering
             * control flow), so this is a plain value-producing
             * instruction regardless of the surrounding call's tail
             * position, unlike an ordinary call.
             *
             * The chunk this cache lives in is shared VERBATIM (not
             * copied) across actor threads (vm_snapshot_closure_for_escape
             * only snapshots upvalues), so two actors can race on the same
             * cache slot for the same chunk. A plain load/store of a
             * val_t across threads with no ordering is a data race under
             * the C11 memory model even though every write here happens
             * to store the exact same value (V_VOID -- import/
             * define-library/library's result is always immediate, never
             * a heap pointer, so there is nothing to lose from two
             * threads both losing the race and both calling eval() once
             * each; the redundant eval() is no worse than what happened
             * every time before this cache existed). Use acquire/release
             * atomics on the slot itself so the race is well-defined
             * instead of relying on that coincidence.
             *
             * Deliberately NOT gc_wb_slot(): that is a plain store, and
             * mixing it with the atomic store below on the same slot is
             * undefined behavior under C11 (found by independent security
             * review). Every value cached here is the immediate V_VOID, so
             * no barrier is needed; if this cache ever holds heap
             * objects, a concurrent collector would need an atomic
             * barrier variant here. */
            int ci = module_ci;
            Chunk *chunk = frame->closure->chunk;
            _Atomic val_t *slot = chunk->module_form_cache
                ? (_Atomic val_t *)&chunk->module_form_cache[ci] : NULL;
            val_t cached = slot ? atomic_load_explicit(slot, memory_order_acquire) : 0;
            if (cached != 0) {
                PUSH(cached);
            } else {
                val_t result = modules_eval_form(chunk->constants[ci], TARGET_ENV);
                if (slot)
                    atomic_store_explicit(slot, result, memory_order_release);
                PUSH(result);
            }
            NEXT;
        }

        CASE(OP_RETURN) {
            val_t result = POP();
            if (pop_frame(&frame, result)) return *--vm->sp;
            /* Nested vm_run: all our frames are done — return the result. */
            if (vm->frame_count == entry_depth) return *--vm->sp;
            NEXT;
        }

        /* ── Closures ────────────────────────────────────────────────── */
        CASE(OP_CLOSURE) {
            uint8_t ci  = READ_U8();
            Chunk *ch   = vunptr(Chunk, CONSTS[ci]);
            BcClosure *cl = make_closure_capturing(frame->closure, frame->slots, ch, frame->ip);
            frame->ip += 2 * ch->upval_count;
            PUSH(vptr(cl));
            NEXT;
        }

        CASE(OP_CLOSURE_W) {
            int ci      = READ_U16();
            Chunk *ch   = vunptr(Chunk, CONSTS[ci]);
            BcClosure *cl = make_closure_capturing(frame->closure, frame->slots, ch, frame->ip);
            frame->ip += 2 * ch->upval_count;
            PUSH(vptr(cl));
            NEXT;
        }

        CASE(OP_CLOSE_UP) {
            /* Close the open upvalue for frame->slots[A] (no stack pop).
               vm_close_upvalues closes all upvalues >= that address; since
               end_scope processes locals from highest slot down, any higher
               slots have already been closed before this is reached. */
            uint8_t slot = READ_U8();
            vm_close_upvalues(&frame->slots[slot]);
            NEXT;
        }

        CASE(OP_SLIDE) {
            /* Move TOS past A items below it (scope-exit cleanup).
               Stack before: [... | local0 | ... | localN-1 | result]
               Stack after:  [... | result]                           */
            uint8_t n = READ_U8();
            val_t result = POP();
            vm->sp -= n;
            PUSH(result);
            NEXT;
        }

        /* ── apply ───────────────────────────────────────────────────── */
        /* (apply f a ... list): the A operands are [f, a, ..., list]. Both opcodes
         * lay the flattened arguments out on the stack as an ordinary call has them
         * (no callee slot) and then run f without a C frame: a closure gets a VM
         * frame, so a continuation captured inside it can be copied and re-entered
         * (full continuations, step 5b); call/cc-full and full continuations are
         * handled as OP_CALL handles them (vm_special_call); anything else is a
         * primitive and is called directly. Before 5b OP_APPLY went through
         * call_foreign, which starts a nested vm_run for a closure.
         *
         * OP_APPLY does not hand a hot closure to its native code, as OP_TAIL_APPLY
         * never did: the number of arguments is only known at run time, which the
         * decoder of a pending call (chunk_pending_call) cannot see, so a native
         * frame under it could not be classified. The closure runs in the
         * interpreter; vm_maybe_jit still counts the call. */
#define APPLY_FLATTEN()                                                              \
            uint8_t total = READ_U8();                                               \
            /* (apply f) compiles to operand 1: the function would be the list */    \
            if (total < 2)                                                           \
                scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS,                         \
                               "apply: needs a procedure and a list of arguments");  \
            val_t *base     = vm->sp - total;                                        \
            val_t callee    = base[0];                                               \
            val_t last_list = base[total - 1];                                       \
            int   n_fixed   = (int)total - 2;   /* between f and the list */         \
            /* The last argument must be a proper list: a non-list was silently */   \
            /* ignored ((apply + 5) was 0), and a circular one counted forever. */   \
            /* scm_list_length is -1 for both (#389). */                             \
            int n_tail = scm_list_length(last_list);                                 \
            if (n_tail < 0)                                                          \
                scm_raise_code(EC_WRONG_TYPE_ARGUMENT,                               \
                               "apply: the last argument must be a proper list");    \
            int argc2 = n_fixed + n_tail;                                            \
            /* The arguments take the place of the operands, from base. The value */ \
            /* stack is bounded by vm_push for every other call; this path writes */ \
            /* it directly, and the list is data-controlled. */                      \
            if (base + argc2 > vm->stack + vm->stack_max)                            \
                { vm_note_overflow();                                                \
                  scm_raise_code(EC_STACK_OVERFLOW,                                  \
                                 "value stack overflow (max %d slots)", vm->stack_max); } \
            for (int k = 0; k < n_fixed; k++) base[k] = base[1 + k];                 \
            { val_t lp = last_list;                                                  \
              for (int k = 0; k < n_tail; k++) { base[n_fixed + k] = vcar(lp); lp = vcdr(lp); } } \
            vm->sp = base + argc2

        CASE(OP_APPLY) {
            APPLY_FLATTEN();
        retry_apply:
            if (vis_bcclosure(callee)) {
                BcClosure *cl = as_bcclosure(callee);
                vm_maybe_jit(cl);
                if (vm->frame_count >= vm->frames_max)
                    { vm_note_overflow(); scm_raise_code(EC_STACK_OVERFLOW, "call stack overflow (max %d frames)", vm->frames_max); }
                CallFrame *nf  = &vm->frames[vm->frame_count++];
                nf->closure    = cl;
                nf->flags      = 0;              /* no callee slot below the arguments */
                nf->ip         = cl->chunk->code;
                nf->slots      = vm->sp - argc2;
                nf->slot_count = vm_bind_args(cl, nf->slots, argc2);
                prof_frame_begin(nf, cl, true);
                frame = nf;
            } else {
                int special = vm_special_call(callee, argc2, false, false, entry_depth, &frame, &callee);
                if (special == 1) goto retry_apply;
                if (special == 2) NEXT;
                if (special == 3) return *--vm->sp;
                val_t result = call_foreign(callee, argc2, vm->sp - argc2);
                vm->sp -= argc2;
                PUSH(result);
            }
            NEXT;
        }

        /* A tail call, as OP_TAIL_CALL: a closure reuses the current frame (this
         * opcode not existing was issue #102: an apply-based loop hit the C stack). */
        CASE(OP_TAIL_APPLY) {
            APPLY_FLATTEN();
        retry_tail_apply:
            if (vis_bcclosure(callee)) {
                BcClosure *cl = as_bcclosure(callee);
                vm_maybe_jit(cl);
                /* The arguments are at vm->sp - argc2, at or above this frame's slots
                 * (the stack bound was checked above), so moving them down stays
                 * inside the stack. vm_bind_args checks the arity: a negative count
                 * cannot get here ((apply f) is refused above). */
                val_t *new_args = vm->sp - argc2;
                vm_close_upvalues(frame->slots);
                memmove(frame->slots, new_args, (size_t)argc2 * sizeof(val_t));
                vm->sp            = frame->slots + argc2;
                frame->closure    = cl;
                frame->ip         = cl->chunk->code;
                frame->slot_count = vm_bind_args(cl, frame->slots, argc2);
                prof_frame_tail(frame, cl);
            } else {
                int special = vm_special_call(callee, argc2, false, true, entry_depth, &frame, &callee);
                if (special == 1) goto retry_tail_apply;
                if (special == 2) NEXT;
                if (special == 3) return *--vm->sp;
                val_t result = call_foreign(callee, argc2, vm->sp - argc2);
                vm->sp -= argc2;
                if (pop_frame(&frame, result)) return *--vm->sp;
                if (vm->frame_count == entry_depth) return *--vm->sp;
            }
            NEXT;
        }
#undef APPLY_FLATTEN

        /* [consumer, v] -> [consumer, (v ...)]: v is what a producer returned, a
         * multiple-values object or a single value. (call-with-values p c) is
         * c p SWAP CALL 0 VALUES_TO_LIST APPLY 2. */
        CASE(OP_FIX_FREE) {
            uint8_t t = READ_U8(), i = READ_U8(), s = READ_U8();
            vm_fix_free(frame->slots, t, i, s);
            NEXT;
        }

        CASE(OP_VALUES_TO_LIST) {
            val_t top = vm->sp[-1];
            val_t lst = V_NIL;
            if (vis_values(top)) {
                Values *mv = as_vals(top);
                for (int i = (int)mv->count - 1; i >= 0; i--) lst = scm_cons(mv->vals[i], lst);
            } else {
                lst = scm_cons(top, V_NIL);
            }
            vm->sp[-1] = lst;
            NEXT;
        }

        /* ── Multiple values ─────────────────────────────────────────── */
        CASE(OP_VALUES) {
            uint8_t n = READ_U8();
            if (n == 1) { NEXT; }
            /* n == 0 falls through to the general path below and builds a
             * genuine zero-count Values object, matching eval.c's S_VALUES
             * tree-walker case -- NOT V_VOID. A prior version special-cased
             * n == 0 as V_VOID, which broke call-with-values: its consumer
             * checks vis_values(produced) to decide how many arguments to
             * apply, and V_VOID (indistinguishable from any OTHER
             * void-returning single value) doesn't say "zero values" --
             * it was applied as ONE argument, so
             * (call-with-values (lambda () (values)) (lambda () ...))
             * failed with "too many arguments (got 1, need 0)". */
            Values *mv = (Values *)gc_alloc_obj(sizeof(Values) + (size_t)n * sizeof(val_t));
            mv->hdr.type = T_VALUES; mv->hdr.flags = 0; mv->count = n;
            val_t *base = vm->sp - n;
            for (int i = 0; i < (int)n; i++) mv->vals[i] = base[i];
            vm->sp -= n;
            PUSH(vptr(mv));
            NEXT;
        }

        CASE(OP_VALUES_REF) {
            uint8_t a = READ_U8();
            val_t top = POP();
            /* Generic message, not "define-values:" -- this opcode is a
             * general read-side counterpart to OP_VALUES (see opcode.h),
             * not exclusive to define-values' own codegen even though
             * that's its only caller today; a future second caller
             * shouldn't inherit a misleading error prefix (independent
             * code review). */
            if (vis_values(top)) {
                Values *mv = as_vals(top);
                if (a >= mv->count)
                    scm_raise(V_FALSE,
                        "too few values (need index %d, got %u)",
                        (int)a, mv->count);
                PUSH(mv->vals[a]);
            } else {
                if (a != 0)
                    scm_raise(V_FALSE,
                        "too few values (need index %d, got 1)",
                        (int)a);
                PUSH(top);
            }
            NEXT;
        }

        CASE(OP_CALL_WITH_VALUES) {
            val_t consumer = POP();
            val_t thunk    = POP();
            val_t produced = call_foreign(thunk, 0, NULL);
            val_t result;
            if (vis_values(produced)) {
                Values *mv = as_vals(produced);
                result = call_foreign(consumer, (int)mv->count, mv->vals);
            } else {
                val_t cargs[1] = {produced};
                result = call_foreign(consumer, 1, cargs);
            }
            PUSH(result);
            NEXT;
        }

        /* Same idea as OP_TAIL_CALL vs OP_CALL: reuses the current frame
         * when the consumer is a BcClosure, instead of always going
         * through call_foreign (which, for a BcClosure argument, starts a
         * whole NEW nested vm_run() that only unwinds once the consumer's
         * entire continuation finishes -- exactly the bug this opcode
         * exists to avoid, since a call-with-values/receive/let-values in
         * tail position of a self-recursive loop previously accumulated
         * one such nested frame PER ITERATION, hitting the call-stack
         * limit instead of looping forever. */
        CASE(OP_TAIL_CALL_WITH_VALUES) {
            val_t consumer = POP();
            val_t thunk    = POP();
            val_t produced = call_foreign(thunk, 0, NULL);
            int argc2;
            if (vis_values(produced)) {
                Values *mv = as_vals(produced);
                argc2 = (int)mv->count;
                for (int i = 0; i < argc2; i++) PUSH(mv->vals[i]);
            } else {
                argc2 = 1;
                PUSH(produced);
            }
            if (vis_bcclosure(consumer)) {
                BcClosure *cl = as_bcclosure(consumer);
                vm_maybe_jit(cl);
                val_t *new_args = vm->sp - argc2;
                vm_close_upvalues(frame->slots);
                memmove(frame->slots, new_args, (size_t)argc2 * sizeof(val_t));
                vm->sp            = frame->slots + argc2;
                frame->closure    = cl;
                frame->ip         = cl->chunk->code;
                frame->slot_count = vm_bind_args(cl, frame->slots, argc2);
                prof_frame_tail(frame, cl);
            } else {
                val_t *call_args = vm->sp - argc2;
                val_t result     = call_foreign(consumer, argc2, call_args);
                vm->sp -= argc2;
                if (pop_frame(&frame, result)) return *--vm->sp;
                if (vm->frame_count == entry_depth) return *--vm->sp;
            }
            NEXT;
        }

        /* ── Exception handling ──────────────────────────────────────── */
        CASE(OP_PUSH_HANDLER) {
            /* Layout emitted by compile_with_exception_handler:
             *   <handler on stack>
             *   OP_PUSH_HANDLER catch_off   ← here; sp saved past handler
             *   <thunk on stack>
             *   OP_CALL 0                   ← runs thunk; result replaces it
             *   OP_POP_HANDLER
             *   OP_SWAP; OP_POP; OP_JUMP end
             *  catch_off:
             *   <exception pushed by recovery, handler still below>
             *   OP_CALL 1                   ← calls handler(exn)
             *  end: */
            uint16_t catch_off = READ_U16();
            int hi = vm->handler_count;
            if (hi >= VM_HANDLERS_MAX)
                scm_raise_code(EC_STACK_OVERFLOW, "handler stack overflow (max %d)", VM_HANDLERS_MAX);

            /* Save VM state so the catch block can restore it. */
            vm->handler_stack[hi].frame_count   = vm->frame_count;
            vm->handler_stack[hi].sp            = vm->sp;
            vm->handler_stack[hi].open_upvalues = vm->open_upvalues;
            vm->handler_stack[hi].catch_offset  = catch_off;
            vm->handler_stack[hi].frame_idx     = (int)(frame - vm->frames);
            vm->handler_stack[hi].run_id        = my_run;
            vm->handler_count++;

            /* Record the ExnHandler in the control records.  The jmp_buf
             * lives in vm_exn_handlers[] on this C frame (valid until vm_run
             * returns), so longjmp back here is always safe. */
            ExnHandler *eh = &vm_exn_handlers[hi];
            eh->exn  = V_FALSE;
            /* the handler: on the stack just below the thunk. #t and #f are the
             * frame markers (see ExnHandler::handler_proc): a non-procedure
             * handler becomes #<void>, which raise-continuable then reports
             * as "not a procedure". */
            eh->handler_proc = (vm->sp[-1] == V_TRUE || vm->sp[-1] == V_FALSE) ? V_VOID : vm->sp[-1];
            eh->saved_jit_depth = jit_depth_save();
            ctl_push(CTL_HANDLER, eh);

            if (setjmp(eh->jmp) != 0) {
                /* An exception was raised and caught by this handler.
                 * Restore VM state from the saved snapshot. */
                /* This frame's own index, not handler_count - 1: raise-continuable
                 * calls a handler in place while entries above this one may exist
                 * (guard inside the handler), and a raise from there lands here
                 * with handler_count already past them. Every raise longjmps to
                 * the catching record with this frame's handler on top, so it is its own
                 * entry. Not `hi`: that is local to this case's block, whose
                 * stack slot other cases reuse once it has been left, so after a
                 * longjmp it holds whatever a later case wrote (unoptimised
                 * builds crashed). */
                int chi = (int)((ExnHandler *)ctl_top_handler() - vm_exn_handlers);
                val_t caught = vm_exn_handlers[chi].exn;
                ctl_remove(&vm_exn_handlers[chi]);
                jit_depth_restore(vm_exn_handlers[chi].saved_jit_depth);
                vm_close_upvalues(vm->handler_stack[chi].sp);
                vm->handler_count = chi;
                vm->frame_count   = vm->handler_stack[chi].frame_count;
                vm->cap_low       = 0;
                /* Bytecode that popped below the handler's saved stack
                 * pointer (a loaded file can: #518) leaves slots between sp
                 * and the saved one that the collector did not scan, so
                 * what they hold may be freed. Make them void before they
                 * are live again. Compiled code never does this. */
                for (val_t *p = vm->sp; p < vm->handler_stack[chi].sp; p++) *p = V_VOID;
                vm->sp            = vm->handler_stack[chi].sp;
                /* open_upvalues: not restored from the snapshot -- see
                 * vm_exn_state_restore. vm_close_upvalues above left the
                 * list exactly right. */
                vm_relax_landing();
                vm_release_overflow_pages();
                frame = &vm->frames[vm->handler_stack[chi].frame_idx];
                PUSH(caught);
                JUMP_ABS(vm->handler_stack[chi].catch_offset);
                NEXT;
            }
            NEXT;
        }
        CASE(OP_POP_HANDLER) {
            /* Normal exit from a protected region — remove the handler. */
            if (vm->handler_count > 0) {
                vm->handler_count--;
                ctl_remove(&vm_exn_handlers[vm->handler_count]);
            }
            NEXT;
        }
        CASE(OP_RAISE) {
            /* The re-raise of a guard with no matching clause (compile_guard):
             * [exn unwound]. unwound is () when the guard's handler was
             * called in place by raise-continuable: the exception goes on to
             * the outer handlers continuably, and what they return is the
             * value of the original raise-continuable. Otherwise the raise
             * has already unwound to the guard, and this is a plain raise. */
            val_t unwound = POP();
            val_t exn = POP();
            if (vis_nil(unwound)) { PUSH(scm_raise_continuable(exn)); NEXT; }
            scm_raise_val(exn);
            NEXT; /* unreachable */
        }

        CASE(OP_HANDLER_RETURNED) {
            /* [handler's value] after a with-exception-handler handler was
             * called for a raise that unwound to it. R7RS 6.11: a secondary
             * exception is raised in the handler's dynamic environment, which
             * is where the handler ran: the handlers outside this one. */
            (void)POP();
            scm_handler_returned();
            NEXT; /* unreachable */
        }

        /* ── I/O ─────────────────────────────────────────────────────── */
        CASE(OP_DISPLAY) {
            val_t v   = POP();
            val_t fn  = env_lookup(GLOBAL_ENV, sym_intern_cstr("display"));
            val_t args[1] = {v};
            call_foreign(fn, 1, args);
            PUSH(V_VOID);
            NEXT;
        }
        CASE(OP_WRITE) {
            val_t v   = POP();
            val_t fn  = env_lookup(GLOBAL_ENV, sym_intern_cstr("write"));
            val_t args[1] = {v};
            call_foreign(fn, 1, args);
            PUSH(V_VOID);
            NEXT;
        }
        CASE(OP_NEWLINE) {
            putchar('\n');
            fflush(stdout);
            PUSH(V_VOID);
            NEXT;
        }

#ifdef __GNUC__
    /* Between instructions: the current op has committed its result to
     * vm->stack and the next op has not started. A collector that needs a
     * per-thread safe point would poll here and at eval.c's tail: label. */
    L_DISPATCH:
        if (__builtin_expect(vm_debug_active, 0)) vm_debug_hook(frame);
        /* Cross-thread interrupt request (e.g. the Jupyter kernel's
         * control-channel handler, on its own thread) -- same point as
         * the debugger hook above.
         * Raising here unwinds through the ordinary ExnHandler/
         * SCM_PROTECT longjmp path like any other Scheme exception. */
        if (__builtin_expect(vm_interrupt_pending(), 0) && vm_interrupt_pending_and_clear())
            scm_raise_code(EC_INTERRUPTED, "interrupted");
        goto *dt[READ_U8()];
#else  /* no computed goto */
        default:
            fprintf(stderr, "vm: unknown opcode %d at offset %d\n",
                    op, (int)(frame->ip - 1 - frame->closure->chunk->code));
            return V_VOID;
    } }  /* end switch; end for */
#endif

#undef READ_U8
#undef READ_U16
#undef JUMP_ABS
#undef CONSTS
#undef PUSH
#undef POP
#undef PEEK
}

/* ── vm_eval ─────────────────────────────────────────────────────────── */

/* Compile a single Scheme expression and immediately run it in the VM,
   with global operations in the compiled code targeting `env` (GLOBAL_ENV
   for every caller today; a define-library body's own isolated
   env_new_root() frame once Track 2 of the eval-elimination migration
   switches modules.c to call this instead of eval() — see chunk.h's
   Chunk::target_env comment).

   SCM_PROTECT'd around compiler_compile(): a library body that fails to
   compile (e.g. a malformed internal-define form) raises mid-compile, and
   without this the thread-local g_compile_target_env was left pointing at
   this call's `env` instead of being cleared — confirmed via a real repro
   (independent code review): after such a failure, a later, unrelated
   top-level `(define ...)` compiled with no g_compile_target_env caller of
   its own silently inherited the stale value and got written into that
   orphaned library env instead of GLOBAL_ENV, invisible to `,env` and any
   other code for the rest of the process. Re-raises the same exception
   after restoring, so callers still see the original failure. Doesn't
   protect vm_run() itself (a runtime error, as opposed to a compile
   error, occurs after compiler_clear_target_env() already ran normally).

   The closure is pushed as the callee before vm_run: pop_frame's normal
   return path does sp = slots - 1 to drop callee + args, so a frame
   entered without a pushed callee eats one slot of the caller's stack.
   Top-level callers never noticed (the frame_count == 0 path resets sp
   to the stack base), but nested evaluation — the debugger's p command
   runs inside a paused vm_run — corrupts the suspended frame without it. */
val_t vm_eval(val_t expr, val_t env) {
    /* Put back what was set, not clear it: eval can run while an outer
     * compile (a define-library body, a macro transformer) has its own target. */
    val_t outer_env = compiler_get_target_env();
    compiler_set_target_env(env);
    val_t cl_val = V_VOID;
    ExnHandler h;
    SCM_PROTECT(h,
        cl_val = compiler_compile(expr),
        { compiler_set_target_env(outer_env); scm_raise_val(h.exn); });
    compiler_set_target_env(outer_env);
    BcClosure *cl = as_bcclosure(cl_val);
    vm_push(cl_val);
    return vm_run(cl, 0);
}

/* ── Helpers for JIT-compiled bytecode (bcjit_rt.h) ──────────────────── */

#ifdef BUILD_LLVM

val_t *bcjit_enter(BcClosure *self, int32_t argc, val_t *args,
                   BcJitFrame *out, int32_t max_height) {
    VM *v = vm;
    /* The translated code indexes self->upvals[i] for i below the chunk's
     * upvalue count, which it checked at translation time. Make that
     * invariant local instead of relying on every closure's creator. */
    if (self->upval_count != self->chunk->upval_count)
        scm_raise_code(EC_NOT_A_PROCEDURE, "apply: malformed closure");
    out->entry_sp = v->sp;
    out->sp_addr  = &v->sp;
    val_t *limit = v->stack + v->stack_max;
    /* The frame is always a copy of the arguments on top of the VM stack,
     * never the caller's own array: the function binds a rest list and
     * assigns to its parameters in place, and a C caller (a primitive that
     * calls its procedure argument several times with the same argv) must
     * not see that. */
    val_t *base = v->sp;
    if (argc < 0 || limit - base < (ptrdiff_t)argc)
        { vm_note_overflow(); scm_raise_code(EC_STACK_OVERFLOW, "value stack overflow (max %d slots)", v->stack_max); }
    memmove(base, args, (size_t)argc * sizeof(val_t));
    v->sp = base + argc;
    /* Every stack position the function can use, checked once here
     * instead of at each push. */
    if (limit - base < (ptrdiff_t)max_height)
        { vm_note_overflow(); scm_raise_code(EC_STACK_OVERFLOW, "value stack overflow (max %d slots)", v->stack_max); }
    if (v->frame_count >= v->frames_max)
        { vm_note_overflow(); scm_raise_code(EC_STACK_OVERFLOW, "call stack overflow (max %d frames)", v->frames_max); }
    CallFrame *f = &v->frames[v->frame_count++];
    f->closure         = self;
    f->ip              = self->chunk->code;
    f->slots           = base;
    f->prof_start_ns   = 0;
    f->prof_cl         = NULL;
    f->flags           = FRAME_FROM_C;   /* no callee bit, and never read: bcjit_leave pops this frame */
    f->slot_count      = vm_bind_args(self, base, argc);
    out->ip_addr       = &f->ip;
    return base;
}

void bcjit_leave(val_t *slots, val_t *entry_sp) {
    vm_close_upvalues(slots);
    vm->frame_count--;
    if (__builtin_expect(vm->frame_count < vm->cap_low, 0)) vm->cap_low = vm->frame_count;
    vm->sp = entry_sp;
}

void bcjit_poll(void) {
    if (__builtin_expect(vm_interrupt_pending(), 0) && vm_interrupt_pending_and_clear())
        scm_raise_code(EC_INTERRUPTED, "interrupted");
}

/* Aligned to a cache line: this runs once per iteration of a compiled loop, and a
 * change elsewhere in this file that moved it by a few bytes made such loops 20%
 * slower (5b: 7.9 against 6.6 ns an iteration, identical instructions). */
__attribute__((aligned(64)))
void bcjit_self_tail(BcClosure *self, val_t *slots, int32_t argc, val_t *new_args) {
    vm_close_upvalues(slots);
    memmove(slots, new_args, (size_t)argc * sizeof(val_t));
    vm->sp = slots + argc;
    vm->frames[vm->frame_count - 1].slot_count = vm_bind_args(self, slots, argc);
    bcjit_poll();
}

val_t bcjit_load_global(Chunk *ch, int32_t ci) {
    return load_global_cached(ch, ci);
}

void bcjit_store_global(Chunk *ch, int32_t ci, val_t v) {
    store_global_cached(ch, ci, v);
}

void bcjit_def_global(Chunk *ch, int32_t ci, val_t v) {
    def_global_cached(ch, ci, v);
}

void bcjit_store_up(BcClosure *self, int32_t i, val_t v) {
    gc_wb_slot(self->upvals[i]->location, v);
}

val_t bcjit_binary(Chunk *ch, int32_t ci, val_t a, val_t b, int32_t op) {
    PrimFn expected;
    switch (op) {
    case OP_ADD:   expected = prim_add;    break;
    case OP_SUB:   expected = prim_sub;    break;
    case OP_MUL:   expected = prim_mul;    break;
    case OP_NUMEQ: expected = prim_num_eq; break;
    case OP_LT:    expected = prim_num_lt; break;
    case OP_LE:    expected = prim_num_le; break;
    case OP_GT:    expected = prim_num_gt; break;
    default:       expected = prim_num_ge; break;   /* OP_GE */
    }
    return open_coded_binary2(ch, ci, a, b, expected);
}

val_t bcjit_unary(Chunk *ch, int32_t ci, val_t x, int32_t op) {
    PrimFn expected;
    switch (op) {
    case OP_CAR:   expected = prim_car;    break;
    case OP_CDR:   expected = prim_cdr;    break;
    case OP_NULLP: expected = prim_null_p; break;
    default:       expected = prim_pair_p; break;   /* OP_PAIRP */
    }
    return open_coded_unary1(ch, ci, x, expected);
}

void bcjit_box_local(val_t *slot) {
    *slot = vm_make_box(*slot);
}

val_t bcjit_unbox_slow(val_t x) {
    if (vis_pair(x)) return as_pair(x)->car;
    scm_raise(V_FALSE, "internal error: UNBOX of a non-box");
}

void bcjit_box_set(val_t box, val_t v) {
    if (!vis_pair(box)) scm_raise(V_FALSE, "internal error: BOX_SET of a non-box");
    gc_wb_slot(&as_pair(box)->car, v);
}

val_t bcjit_cons(Chunk *ch, int32_t ci, val_t a, val_t b) {
    return open_coded_cons(ch, ci, a, b);
}

/* (call/cc-full proc) made by native code. The frame on top of the VM stack is
 * the native function's; its saved ip is the offset after the call, so the
 * decoder says whether the callee was pushed and whether the call is a tail
 * call. The operands are at args (with the callee just below when pushed),
 * and vm->sp is just above them. Then proc is called with k as the interpreter
 * does it: k replaces proc as the argument and proc takes the callee slot. */
static val_t bcjit_call_cc_full(val_t *args) {
    const CallFrame *top = &vm->frames[vm->frame_count - 1];
    int pargc = 0; bool pslot = false;
    int kind = chunk_pending_call(top->closure->chunk, top->ip, &pargc, &pslot, NULL);
    if (kind < 1 || pargc != 1 || args + 1 != vm->sp)
        full_cont_refuse("native code made the call in a way that cannot be captured");
    val_t k = full_cont_capture(1, pslot, kind == 2);
    val_t proc = args[0];
    if (!vis_proc(proc)) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "call/cc-full: not a procedure");
    args[0] = k;
    if (pslot) args[-1] = proc;
    return bcjit_call(proc, 1, args);
}

val_t bcjit_call(val_t callee, int32_t argc, val_t *args) {
    /* One more level of C stack: apply_arr may run a nested vm_run, whose
     * frame is large (its handler table). Counting it here, as the source
     * backend's curry_jit_apply_arr does, makes the depth limit in
     * jit_invoke send deep native/bytecode alternation back to bytecode
     * before the C stack runs out.
     *
     * A thread-local variable is a function call on macOS, so this function
     * looks g_jit_call_depth up once. The common case, a callee that already
     * has native code, is called directly: it does what apply_arr and
     * jit_invoke do for it (the same checks, the same two depth levels:
     * one for this function, one for the invocation) without the two extra
     * calls and the lookups they make. */
    int *depth = &g_jit_call_depth;
    vm_check_pending_call(argc);
    if (vis_bcclosure(callee)) {
        BcClosure *cl = as_bcclosure(callee);
        vm_adopt_jit(cl);
        if (vis_jitclosure(cl->jit_val) && *depth + 1 < JIT_CALL_DEPTH_LIMIT && !jit_arith_tainted()
            && curry_profiling_level == 0) {
            vm_check_arity(cl, argc);
            typedef uint64_t (*jit_fn_t)(int32_t, uint64_t *, uint64_t *);
            JitClosure *jc = as_jitclos(cl->jit_val);
            uint64_t *third = (jc->hdr.flags & JITC_BYTECODE) ? (uint64_t *)cl : (uint64_t *)jc->caps;
            *depth += 2;
            val_t r = (val_t)((jit_fn_t)GC_REVEAL_POINTER(jc->fn))(argc, (uint64_t *)args, third);
            *depth -= 2;
            return r;
        }
    }
    /* call/cc-full and a full continuation are native code's own to handle,
     * as the interpreter handles them in vm_special_call. */
    if (vis_prim(callee) && as_prim(callee)->fn == prim_call_cc_full && argc == 1)
        return bcjit_call_cc_full(args);
    if (vis_prim(callee) && as_prim(callee)->fn == prim_call_cc && argc == 1) {
        /* plain call/cc from native code: the copy as vm_special_call makes it */
        const CallFrame *top = &vm->frames[vm->frame_count - 1];
        int pargc = 0; bool pslot = false;
        int kind = chunk_pending_call(top->closure->chunk, top->ip, &pargc, &pslot, NULL);
        if (kind >= 1 && pargc == 1 && args + 1 == vm->sp && vis_proc(args[0]))
            vm_pend_call_cc(1, pslot, kind == 2);
    }
    if (vis_cont(callee) && as_cont(callee)->full && !(as_cont(callee)->jmpbuf && cc_is_live(as_cont(callee)))) {
        val_t result;
        if (argc == 1) result = args[0];
        else {
            val_t lst = V_NIL;
            for (int i = argc - 1; i >= 0; i--) lst = scm_cons(args[i], lst);
            result = make_values_from_list(lst);
        }
        CallFrame *unused = NULL;
        full_cont_enter(as_cont(callee), result, true, &unused);   /* does not return */
        scm_raise_code(EC_CONTINUATION_EXPIRED, "full continuation: could not be entered from native code");
    }
    (*depth)++;
    val_t r = apply_arr(callee, argc, args);
    (*depth)--;
    return r;
}

val_t bcjit_closure(BcClosure *self, val_t *slots, int32_t pc) {
    const uint8_t *code = self->chunk->code;
    int wide = code[pc] == OP_CLOSURE_W;
    int ci = code[pc + 1] | (wide ? code[pc + 2] << 8 : 0);
    Chunk *ch = vunptr(Chunk, self->chunk->constants[ci]);
    return vptr(make_closure_capturing(self, slots, ch, code + pc + 2 + wide));
}

void bcjit_fix_free(val_t *slots, int32_t t, int32_t i, int32_t s) {
    vm_fix_free(slots, t, i, s);
}

void bcjit_close_up(val_t *slot) {
    vm_close_upvalues(slot);
}

#endif /* BUILD_LLVM */
