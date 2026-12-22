#ifndef CURRY_VM_H
#define CURRY_VM_H

#include <stdint.h>
#include "value.h"
#include "object.h"
#include "chunk.h"

/* Issue #292: the value stack and call frames are virtual-memory
 * reservations (vm_init), not arrays inside the VM struct, so these limits
 * cost only address space: the OS gives a page real memory the first time
 * it is touched. They used to be 4096 slots / 256 frames, which made any
 * non-tail recursion deeper than 256 calls raise stack-overflow. */
#define VM_STACK_MAX  (1 << 23)   /* value-stack slots: 64 MB reserved   */
#define VM_FRAMES_MAX (1 << 20)   /* call frames                          */
/* Reserved but never counted as usable, past vm->stack_max: a variadic
 * call with no rest arguments writes its empty rest list at sp, one slot
 * past the checked top (vm_bind_args). */
#define VM_STACK_GUARD 64

/* Extra room, reserved beyond the limits above, that exists only while an
 * unwind action (a dynamic-wind after thunk, a cleanup) runs after a stack
 * overflow raised it: the action needs frames and slots of its own, and
 * running it at the raise point means the stack is full (#466). */
#define VM_RELAX_FRAMES 1024
#define VM_RELAX_SLOTS  (1 << 16)

/*
 * Upvalue — a captured variable that may be open (still on the stack)
 * or closed (moved to the heap when the enclosing scope exits).
 *
 * Open:  location points into the stack
 * Closed: location points to the closed field within this struct
 */
typedef struct Upvalue {
    Hdr            hdr;      /* type = T_UPVALUE; must be first           */
    val_t        *location; /* points to the live value                  */
    val_t         closed;   /* storage once closed off the stack         */
    struct Upvalue *next;   /* intrusive list of open upvalues           */
} Upvalue;

/*
 * BcClosure — a compiled chunk + captured upvalues (bytecode VM closure).
 * Distinct from the tree-walker's Closure (object.h T_CLOSURE=13).
 * Every lambda compiles to a Chunk; when evaluated it becomes a BcClosure
 * (which may capture zero upvalues for top-level functions).
 */
typedef struct {
    Hdr      hdr;         /* T_BCCLOSURE                                 */
    Chunk   *chunk;
    int      upval_count;
    val_t    jit_val;     /* V_VOID until compiled; T_JITCLOSURE after   */
    Upvalue *upvals[];    /* flexible array                               */
} BcClosure;

#define vis_bcclosure(v)  vis_type(v, T_BCCLOSURE)
#define as_bcclosure(v)   vunptr(BcClosure, v)

/*
 * Call frame — one activation record on the call stack.
 */
typedef struct {
    BcClosure *closure;   /* function being executed                     */
    uint8_t  *ip;         /* instruction pointer into closure->chunk     */
    val_t    *slots;      /* base of this frame's window into vm->stack  */
    int       slot_count; /* number of slots (locals + args)             */
    uint64_t  prof_start_ns; /* profiling: call entry time (level 2+)   */
    const BcClosure *prof_cl; /* procedure that time is charged to   */
    /* FRAME_CALLEE_SLOT: was a callee value pushed onto the stack directly
     * below `slots` when this frame was created (set: OP_CALL's convention -- callee,
     * then args) or not (clear: OP_CALL_GLOBAL's convention -- the
     * callee is resolved by the opcode handler itself via a fused
     * lookup, never pushed at all)? pop_frame() (vm.c) needs this to
     * know how many slots to remove on return: `frame->slots - 1` only
     * when a callee slot genuinely exists. Set once, at frame creation
     * (OP_CALL/OP_CALL_GLOBAL); UNCHANGED by a tail call that reuses
     * this same frame in place (OP_TAIL_CALL/OP_SELF_TAIL_CALL/
     * OP_TAIL_CALL_GLOBAL/OP_TAIL_CALL_WITH_VALUES) -- a tail call
     * doesn't add or remove the callee slot this frame was originally
     * entered with, it just changes which closure/code is running in it.
     * Found the hard way: an earlier version of OP_CALL_GLOBAL skipped
     * the callee slot without telling pop_frame, which unconditionally
     * assumed one always existed and silently clobbered the CALLER's own
     * next-lower stack slot on every return -- see git history / PR
     * discussion for the (+ 1 (g 5)) repro that caught it. */
    /* Who made this frame, in the same byte so that making a frame is still
     * one store. FRAME_FROM_C: made from C (a nested vm_run from apply_arr, or
     * bcjit_enter for native code) rather than by the interpreter's OP_CALL /
     * OP_CALL_GLOBAL. Such a frame has a C caller that a copied stack does not
     * contain, so a continuation needs to know it: when the frame returns
     * after a re-entry, its result goes where the VM caller's pending call
     * (found with chunk_pending_call) expects it, not to a C frame. Nothing
     * but vm_frames_barrier (which classifies a stack for capture and entry)
     * and the code that sets FRAME_FIXUP below.
     * FRAME_FIXUP: set on a FRAME_FROM_C frame when a full continuation is
     * entered. Its C caller is gone, so when it returns, pop_frame also
     * removes the operands of the caller's pending call (found with
     * chunk_pending_call) and, if that call was a tail call, returns from the
     * caller too (full-continuations design, section 4.3). */
    uint8_t   flags;   /* FRAME_CALLEE_SLOT | FRAME_FROM_C | FRAME_FIXUP */
} CallFrame;
/* CallFrame::flags */
enum { FRAME_CALLEE_SLOT = 1, FRAME_FROM_C = 2, FRAME_FIXUP = 4 };

/*
 * VmHandlerInfo — saved VM state for one OP_PUSH_HANDLER frame.
 * The jmp_buf lives in vm_run()'s local vm_exn_handlers[] array (C stack),
 * indexed by the same handler_count slot.  That array stays valid until
 * vm_run() returns, which is always after any longjmp that targets it.
 */
#define VM_HANDLERS_MAX 64
typedef struct {
    int      frame_count;    /* vm->frame_count at push time             */
    val_t   *sp;             /* vm->sp at push time (before pushing thunk) */
    Upvalue *open_upvalues;  /* vm->open_upvalues at push time           */
    uint16_t catch_offset;   /* bytecode byte offset for the catch block */
    int      frame_idx;      /* which vm->frames[] entry is catching     */
    uint32_t run_id;         /* which vm_run activation pushed it (VM.run_serial) */
} VmHandlerInfo;

/*
 * VM — the top-level execution state.
 * One VM per thread (thread-local in the future; global for now).
 */
typedef struct VM {
    val_t     *stack;                /* stack_max (+ guard) slots, mmap reserved */
    val_t     *sp;                   /* stack pointer (next free slot)   */

    CallFrame *frames;               /* frames_max frames, mmap reserved */
    int        frame_count;

    /* The limits this VM actually got: VM_STACK_MAX / VM_FRAMES_MAX, or a
     * fraction of them if that much address space could not be reserved
     * (strict overcommit, ulimit -v). See vm_init. */
    int        stack_max;        /* the limit in force; raised while relaxed */
    int        frames_max;
    int        stack_soft;       /* the normal limits (what stack_max/frames_max */
    int        frames_soft;      /* return to when the relaxation ends)          */
    bool       relaxed;          /* VM_RELAX_* extra room is in use              */
    int        relax_floor;      /* frame_count when the relaxation began        */

    Upvalue   *open_upvalues;        /* linked list of open upvalues     */

    VmHandlerInfo handler_stack[VM_HANDLERS_MAX]; /* exception save state */
    int           handler_count;                  /* active handler depth */
    /* Full-continuation captures share what has not run since the last one
     * (vm.c, full_cont_capture). cap_low is the lowest frame_count reached
     * since then: the frame at index cap_low-1 was running, so frames with an
     * index below cap_low-1 have not changed; a capture shares those below
     * cap_low-2 (one fewer, see full_cont_capture). Everything that lowers or replaces
     * frame_count sets it (pop_frame and bcjit_leave to the new count, the
     * rest to 0, which turns sharing off until the next capture). */
    int           cap_low;
    void         *last_cap;                       /* FullCont of the last capture, or NULL */
    uint32_t      run_serial;                     /* vm_run activations started (a handler's jmp_buf lives in one) */
    val_t         pend_k;                         /* a full continuation being entered from deep in the C stack ... */
    val_t         pend_val;                       /* ... and the value it is given (read by the outermost vm_run) */
    /* A call of call/cc that the interpreter or native code has already copied the
     * VM for (see vm_special_call): prim_call_cc takes it, if the stack is still as
     * it was, and gives the continuation its escape record as well. */
    val_t         pend_cc;
    val_t        *pend_cc_sp;                     /* vm->sp at the call; NULL when nothing is pending */
    int           pend_cc_frames;                 /* vm->frame_count at the call */
    /* When pend_cc is #f: why that call/cc gets no copy (a static string, or a
     * primitive's name if pend_cc_why_prim), for its continuation's error (#843). */
    const char   *pend_cc_why;
    bool          pend_cc_why_prim;

    /* Registry of live VMs, read by the GC root callback in vm.c. Only
     * changed while holding Boehm's allocation lock. */
    struct VM    *gc_prev, *gc_next;

    /* Set when a stack-overflow error is raised; the next restore after
     * unwinding (vm_release_overflow_pages) gives the pages the deep
     * recursion touched back to the OS. */
    bool          overflowed;

    /* #600: the names of the enclosing local macros and local variables,
     * which the syntax-rules code reads while a transformer expression runs
     * (sr_get_current_local_macros and sr_get_current_local_vars). They are
     * here, not in thread-local variables, because the collector scans this
     * struct but not thread-local storage. */
    val_t         sr_local_macros;
    val_t         sr_local_vars;

    /* #504: the bindings `parameterize` has made on this thread, innermost
     * first, as a list of (parameter . value) pairs. A parameter's own cell
     * holds only its default; a call looks here first. It is here, not in a
     * thread-local variable, for the same reason as the two fields above. */
    val_t         param_bindings;
} VM;

/* Per-thread VM instance — each thread must call vm_init() before use */
extern CURRY_THREAD_LOCAL VM *vm;

/* Call this before setting vm->frame_count to `n` by anything but a return (an
 * escape, a restore after an error). Lowering it is a return of the frames
 * above, as far as full-continuation sharing is concerned; raising it brings
 * back frames the mark knows nothing about, so sharing is turned off. */
static inline void vm_frames_set_note(int n) {
    if (n > vm->frame_count || n < 0) vm->cap_low = 0;
    else if (n < vm->cap_low) vm->cap_low = n;
}

/* Lifecycle */
void vm_init(void);
void vm_free(void);
void vm_free_vm(struct VM *v);   /* free a given VM; does not touch `vm` */

/* Parameter bindings of this thread (#504). vm_param_binding returns the
 * (parameter . value) pair that applies to `param`, or #f if this thread has
 * none, in which case the parameter's default applies. vm_param_snapshot
 * returns a copy of this thread's bindings for a thread about to start, so
 * that a child sees what its parent saw but a later change in either does
 * not reach the other. */
val_t vm_param_binding(val_t param);
val_t vm_param_snapshot(void);

/* Reset stack after a caught exception (longjmp leaves VM in unknown state). */
void vm_reset(void);

/* Mark that a stack-overflow error is being raised (see VM.overflowed). */
static inline void vm_note_overflow(void) { if (vm) vm->overflowed = true; }

/* Execute a closure with argc arguments already on the stack.
   Returns the result value. */
val_t vm_run(BcClosure *closure, int argc);

/* call/cc-full (prototype): the interpreter handles a direct call of this
   primitive itself (vm_special_call); this body only runs when it is called
   some other way, and raises. */
val_t prim_call_cc_full(int ac, val_t *av, void *ud);
val_t prim_call_cc(int ac, val_t *av, void *ud);   /* builtins.c */

/* Convenience: compile and run a top-level expression */
val_t vm_eval(val_t expr, val_t env);

/* Stack overflow — noreturn, defined in vm.c */
void vm_stack_overflow(void);

/* Validate argc against cl's declared arity, raising
 * EC_WRONG_NUMBER_OF_ARGUMENTS on mismatch (exact match if fixed-arity,
 * argc >= required-fixed-count if variadic). Used by every call path that
 * bypasses the bytecode interpreter's own argument binding — currently the
 * LLVM JIT fast path in apply_arr (eval.c) and the vis_jitclosure branches
 * of OP_CALL/OP_TAIL_CALL (vm.c) — since the JIT-compiled function's own
 * prologue handles rest-arg collection but never checked argc first. */
void vm_check_arity(BcClosure *cl, int argc);

/* Capture the current call stack as a list of (name file line) frames,
   innermost first, for attaching to a raised error. name/file are strings
   or #f when unknown; line is a fixnum or #f. Returns V_NIL if no VM frame
   is active (e.g. error raised outside vm_run, such as during read). */
val_t vm_capture_backtrace(void);

/* Stack helpers (inline for speed) */
static inline void   vm_push(val_t v)  {
    if (vm->sp >= vm->stack + vm->stack_max) vm_stack_overflow();
    *vm->sp++ = v;
}
static inline val_t  vm_pop(void)      { return *--vm->sp; }
static inline val_t  vm_peek(int dist) { return vm->sp[-1 - dist]; }

/* Make a closure from a chunk (upvalues filled in by OP_CLOSURE) */
BcClosure *vm_make_closure(Chunk *chunk, int nupvals);

/* Close all open upvalues up to and including `last` stack slot */
void vm_close_upvalues(val_t *last);
void vm_fix_free(val_t *slots, int t, int i, int s);   /* OP_FIX_FREE */

/* Room for an unwind action after an overflow (#466), see vm.c. */
bool vm_relax_enter(void);
void vm_relax_leave(bool owner);
void vm_relax_landing(void);

/* Build a private copy of `bc` — same chunk, but every upvalue replaced
 * with an independent, already-closed snapshot of its current value —
 * safe to hand to a brand-new thread (actor_spawn). The original closure
 * is left completely untouched: this does NOT close `bc`'s own upvalues
 * in place, since an open Upvalue can be shared by other same-thread
 * closures (or the enclosing frame's own local-variable access) that must
 * keep observing the live, mutable variable normally. Without a snapshot
 * of some kind, an actor spawned from inside a tail-recursive loop can
 * race the spawning thread's next iteration reusing the same stack slot
 * and read a stale/wrong value with no error (see actors.c: actor_spawn,
 * and vm.c for the full reasoning and the in-place-close approach this
 * replaced after review found it corrupts same-thread sharers). Must be
 * called from the thread that owns the current `vm` (the one that opened
 * `bc`'s upvalues, if any are still open). */
BcClosure *vm_snapshot_closure_for_escape(BcClosure *bc);

/* JIT state of one closure (runtime.c; defined only when BUILD_LLVM is on).
 * jit_compile_closure_now compiles `cl` immediately if the JIT accepts it.
 * jit_closure_compiled is true if it has native code (call sites still use
 * bytecode while the debugger or the profiler is active).
 * jit_closure_refusal is the reason it is not and will not be compiled, or
 * NULL if it is compiled or has not been tried yet. */
bool        jit_disabled(void);   /* CURRY_JIT=off */
void        jit_compile_closure_now(BcClosure *cl);
bool        jit_closure_compiled(const BcClosure *cl);
const char *jit_closure_refusal(const BcClosure *cl);

#endif /* CURRY_VM_H */
