#ifndef CURRY_EVAL_H
#define CURRY_EVAL_H

/*
 * Runtime interface for Curry Scheme (R7RS): apply, the control records
 * (handlers, dynamic-wind, call/cc), raise, load. Code runs on the VM
 * (vm.h); the tree-walking evaluator no longer exists.
 *
 * Continuations: escape-only (call/cc captures the C stack via setjmp; only
 * upward escapes work).  Full first-class continuations are deferred.
 *
 * Error handling: scm_raise() throws via longjmp to the nearest handler
 * record; SCM_PROTECT installs one.
 */

#include "value.h"
#include "env.h"
#include <setjmp.h>
#include <stdarg.h>

/* Everything below has C linkage. Wrapping the whole header (rather than
 * guarding each declaration individually) means a C++ translation unit that
 * includes eval.h unwrapped (e.g. a module's .cpp) can never again hit the
 * qt6.so bug: vm_exn_state_save/vm_exn_state_restore were declared without
 * extern "C" here, so qt6.cpp's C++ compilation mangled the names while
 * vm.c (compiled as C) exported them unmangled, and qt6.so failed to dlopen
 * with an undefined symbol at runtime. The per-declaration extern "C" blocks
 * below (for WindFrame/jit_depth/etc.) still special-case
 * their own C-vs-C++ ABI differences (thread_local wrapper avoidance) and
 * are left as-is; this outer wrap is a backstop for everything else. */
#ifdef __cplusplus
extern "C" {
#endif

/* Initialize the evaluator (call after sym_init, env_init, num_init) */
void eval_init(void);

/* Apply a procedure to an argument list */
val_t apply(val_t proc, val_t args);

/* Apply with a C array of arguments */
val_t apply_arr(val_t proc, int argc, val_t *argv);

/* Boxes argc values (argc >= 2) into a T_VALUES object, matching
 * prim_values' own single-value-stays-unboxed convention -- shared by
 * every continuation-invoke site (eval.c's tree-walker, runtime.c's
 * compiled-code apply) so a continuation called with multiple
 * arguments delivers all of them, not just the first. Caller must
 * ensure argc >= 2; use the bare value directly for argc <= 1. */
val_t make_values_from_arr(int argc, val_t *arr);

/* Same, but from a proper Scheme list of length >= 2 (the VM/compiled-
 * code apply path passes arguments as a list, not a C array). */
val_t make_values_from_list(val_t lst);

/* ---- Dynamic wind stack ---- */

/* One frame per active dynamic-wind call.  Stack-allocated inside
 * prim_dynamic_wind; valid only while that C frame is live (escape
 * continuations only — sufficient for phase 1). */
typedef struct WindFrame {
    val_t             before;
    val_t             after;
    struct WindFrame *prev;
    /* A native cleanup in place of `after` (#428): when c_after is set,
     * wind_unwind_to calls it instead of applying `after`. */
    void             (*c_after)(void *);
    void              *c_arg;
} WindFrame;

/* Thread-local wind stack (NULL = empty) */
#ifdef __cplusplus
extern "C" WindFrame **curry_current_wind_ptr(void);
#define current_wind (*curry_current_wind_ptr())
#else
extern CURRY_THREAD_LOCAL WindFrame *current_wind;
#endif

/* ---- Exception system ---- */

typedef struct ExnHandler {
    jmp_buf         jmp;
    val_t           exn;    /* filled on raise */
    val_t           handler_proc; /* the handler procedure of a with-exception-handler
                                     frame; V_TRUE is no longer used (cleanups are wind
                                     records); V_FALSE for every
                                     other kind of frame (one that really catches).
                                     raise-continuable calls it in place, without
                                     unwinding, and returns its value (#377). Every
                                     site that pushes a handler record
                                     must set it (SCM_PROTECT does). */
    int             saved_jit_depth; /* g_jit_call_depth at setjmp time — restored on longjmp;
                                         without this, an exception raised from inside a
                                         JIT-to-JIT call chain (curry_jit_apply_arr) skips the
                                         matching jit_depth_pop()/g_jit_call_depth-- on unwind,
                                         permanently inflating the counter until it pins at
                                         JIT_CALL_DEPTH_LIMIT and silently disables the JIT
                                         fast path for the rest of the thread's lifetime. */
    int             saved_vm_frame_count; /* vm->frame_count at setjmp time — restored on longjmp */
    int             saved_vm_handler_count; /* vm->handler_count at setjmp time — restored on longjmp
                                         (see vm_handler_count_get, vm.c). Set by SCM_PROTECT and
                                         the frames that catch without it; not by frames that
                                         only clean up and raise again. */
    void           *saved_vm_sp;          /* vm->sp at setjmp time — restored on longjmp */
    void           *saved_vm_open_upvalues; /* vm->open_upvalues at setjmp time — restored on longjmp;
                                         together with the two fields above, mirrors what
                                         OP_PUSH_HANDLER already saves/restores for purely
                                         in-VM catches (VmHandlerInfo in vm.h). Without this, a
                                         protected body that calls into VM-compiled bytecode
                                         (e.g. a guard around a call to a bytecode closure) which
                                         then raises leaves vm->sp/frame_count pointing wherever
                                         the raise happened deep inside vm_run(), because the
                                         longjmp back to this handler unwinds straight past
                                         apply()/apply_arr()'s own "restore saved_sp after
                                         vm_run() returns" cleanup — that cleanup only runs on a
                                         normal return, never on a longjmp past it. The corrupted
                                         vm->sp then makes the *next* VM opcode read garbage
                                         stack slots as if they were arguments, surfacing as
                                         nonsensical "too few arguments" or type errors on
                                         whatever unrelated code runs after the handler catches. */
} ExnHandler;

/* The handler records live in the control stack (runtime.c); these read it.
 * ctl_top_handler is the innermost handler record's ExnHandler, ctl_handler_below
 * the one outside h (NULL at the end). */
#ifdef __cplusplus
extern "C" {
#endif
void *ctl_top_handler(void);
/* The record the outermost vm_run pushes (CTL_REENTRY): what a full continuation
 * longjmps to when it is entered from deeper in the C stack. NULL if no
 * outermost vm_run is live; being a record, it goes away with whatever
 * unwinds past it, exactly as a handler's jmp_buf does. */
void *ctl_find_reentry(void);
/* True when p's record is the newest one: nothing was entered after it. */
bool ctl_is_top(void *p);
void *ctl_handler_below(void *h);
#ifdef __cplusplus
}
#endif

/* JIT call depth guard — defined in eval.c, C-linkage helpers used by jit.cpp
 * to avoid C++ TLS wrapper ABI mismatch on macOS/arm64. save/restore are used
 * by every exception-unwind path (SCM_PROTECT, the VM's OP_PUSH_HANDLER, and
 * eval.c's guard) to keep g_jit_call_depth from leaking across a caught
 * exception raised from inside a JIT-to-JIT call. */
#ifdef __cplusplus
extern "C" {
    void jit_depth_push(void);
    void jit_depth_pop(void);
    int  jit_depth_save(void);
    void jit_depth_restore(int saved);
}
#else
extern CURRY_THREAD_LOCAL int g_jit_call_depth;
int  jit_depth_save(void);
void jit_depth_restore(int saved);

/* Live call/cc frames (runtime.c, #443): a call/cc is live while its
 * CTL_ESCAPE record is on the control stack. Invoking a continuation that is
 * not live raises continuation-expired instead of jumping into a frame that is
 * gone. */
struct Continuation;
void cc_push(struct Continuation *cont);
void cc_pop(struct Continuation *cont);
void cc_check_live(struct Continuation *cont);
bool cc_is_live(struct Continuation *cont);   /* its call/cc has not returned */

/* Shared C-stack-depth guard (runtime.c) -- raises EC_STACK_OVERFLOW,
 * naming `context` in the message, once this thread's real C stack
 * usage crosses the cached per-thread limit. Originally eval()'s own
 * private mechanism; shared with ir_emit.c's own unbounded recursion
 * (issue #125) since both consume the same physical C stack on the
 * same thread. */
void check_c_stack_depth(const char *context);
bool c_stack_exhausted(void);   /* the same test, without raising */

/* Arithmetic-fast-path deopt (issue #118) -- see runtime.c's own comment
 * above their definitions for the full design. jit_arith_snapshot_init()
 * must be called exactly once, at the very end of builtins_register()
 * (builtins.c), after every watched arithmetic name is guaranteed bound
 * to its real builtin. jit_arith_tainted() is also declared to
 * src/llvm/codegen.cpp's extern "C" block, so its signature here must
 * stay C-compatible. */
void jit_arith_snapshot_init(void);
bool jit_arith_tainted(void);
#define JIT_CALL_DEPTH_LIMIT 512
#endif

/* ---- CL-style condition / restart chains ---- */

/* Non-unwinding handler established by handler-bind.
 * Handlers are called in-place (stack intact); if a handler returns
 * normally the next handler in the chain is tried. */
typedef struct CondHandler {
    val_t              type_sym; /* condition type to match, or V_FALSE = any */
    val_t              proc;     /* 1-arg Scheme procedure */
    struct CondHandler *prev;
} CondHandler;

/* Restart frame established by with-restarts.
 *
 * invoke-restart raises the Restart object itself as an exception rather than
 * longjmping directly.  The SCM_PROTECT inside with-restarts catches it; if
 * it belongs to this frame the thunk is run, otherwise it is re-raised.  This
 * uses the normal ExnHandler unwind path so the VM state is never corrupted. */
typedef struct RestartFrame {
    val_t               restarts;   /* list of Restart objects */
    struct RestartFrame *prev;
} RestartFrame;

#ifndef __cplusplus
extern CURRY_THREAD_LOCAL CondHandler  *current_cond_handler;
extern CURRY_THREAD_LOCAL RestartFrame *current_restart_frame;
#endif

/* Walk the non-unwinding CondHandler chain; called by scm_raise_val and
 * condition_signal.  Defined in eval.c. */
void walk_cond_handlers(val_t exn, CondHandler *h);
/* (raise-continuable obj): call the nearest with-exception-handler handler in
 * place and return its value; behaves like scm_raise_val if the nearest
 * handler frame is of another kind. */
val_t scm_raise_continuable(val_t exn);
/* A handler returned from a non-continuable raise: R7RS 6.11 says a secondary
 * exception is raised in the handler's dynamic environment (#407). */
void scm_handler_returned(void) __attribute__((noreturn));

/* Raise an exception (never returns) */
void scm_raise(val_t kind, const char *fmt, ...) __attribute__((noreturn, format(printf, 2, 3)));
void scm_raise_val(val_t exn) __attribute__((noreturn));

/* Native cleanup for the C-level with-... forms (#428).  The form calls
 * wind_push_cleanup before it installs its own ExnHandler frame and
 * wind_pop_cleanup on its normal and exception paths.  A continuation escape
 * that leaves the form runs fn(arg) through wind_unwind_to; the pop then finds
 * the frame gone and does not run it again.  fn runs once either way, so
 * `arg` must stay valid until wind_pop_cleanup (a local of the form is fine,
 * since the escape runs fn before it jumps away). */
WindFrame *wind_push_cleanup(void (*fn)(void *), void *arg);
void       wind_pop_cleanup(WindFrame *wf);
/* Unlink wf without running its cleanup: for a frame whose exception path
 * only re-raises and has nothing of its own to undo. */
void       wind_drop(WindFrame *wf);

/* Wind frames made by the Scheme dynamic-wind (src/core.scm), which has no C
 * frame to own them: wind_scheme_push links a frame whose `before` has just
 * run, wind_scheme_pop unlinks the newest one (and checks it is wf). The frame
 * is returned to Scheme as a token that the dynamic-wind closure keeps in a
 * stack slot: that, and a full continuation's copy of the stack, keep it alive
 * (current_wind and the control records are thread-local and not scanned).
 *
 * A full continuation records the wind chain it was captured under. Entering
 * it from another chain runs the `after` thunks of the frames being left
 * (newest first) and the `before` thunks of the frames being entered (oldest
 * first), as R7RS says; wind_rewind_check says why that cannot be done (a C
 * cleanup frame is on either side, or other control records are in the way)
 * and wind_rewind does it. `nt` is the target chain's length, `target_ctl` the
 * control-record depth at capture. */
WindFrame *wind_scheme_push(val_t before, val_t after);
void       wind_scheme_pop(WindFrame *wf);
int        wind_length(WindFrame *w);
const char *wind_rewind_check(WindFrame *target, int nt, int target_ctl);
void       wind_rewind(WindFrame *target, int nt);
/* True when every control record above p's is a Scheme wind frame (one that
 * belongs to no C frame, so it outlives a longjmp past the C stack). */
bool       ctl_only_scheme_winds_above(void *p);
/* Entering a full continuation from deeper in the C stack abandons the C frames above
 * the outermost vm_run. What they left on the control stack must be Scheme wind
 * records, which stay, and call/cc escape records, which go (the call/cc has not
 * returned, but never will): the check, then the drop. */
bool       ctl_only_winds_and_escapes_above(void *p);
void       ctl_drop_escapes_above(void *p);
int        ctl_depth_noescape(void);   /* ctl_depth() without the call/cc escape records */

/* Like scm_raise, but stamps a stable machine-legible symbol code (e.g.
 * 'wrong-type-argument) on the error object; see docs/reference/error-codes.md. */
void scm_raise_code(val_t code, const char *fmt, ...) __attribute__((noreturn, format(printf, 2, 3)));

/* VM operand-stack/frame/upvalue state — saved/restored across an ExnHandler
 * unwind the same way OP_PUSH_HANDLER already does for purely in-VM catches
 * (VmHandlerInfo in vm.h). Defined in vm.c; opaque void* types here so
 * SCM_PROTECT can be used from translation units that don't include vm.h.
 * Without this, a protected body that calls into VM-compiled bytecode which
 * then raises leaves vm->sp/frame_count pointing wherever the raise happened
 * deep inside vm_run() — the longjmp back to the handler unwinds straight
 * past apply()/apply_arr()'s own "restore saved sp after vm_run() returns"
 * cleanup, which only runs on a normal return, never on a longjmp past it. */
#ifdef __cplusplus
extern "C" {
#endif
void vm_exn_state_save(int *frame_count, void **sp, void **open_upvalues);
void vm_exn_state_restore(int frame_count, void *sp, void *open_upvalues);
int  vm_handler_count_get(void);
void vm_handler_count_set(int n);
#ifdef __cplusplus
}
#endif

/* ---- Control records (phase B1, docs/thoughts/exception-model-design.md) ----
 *
 * One thread-local stack, in the order frames were entered, with one record
 * for each ExnHandler, WindFrame and live call/cc on this thread. The wind
 * chain (current_wind) is still kept beside them. In a debug build every
 * raise and continuation call checks that the wind chain is a subsequence of
 * the records, so a link site that forgets to record, or a record left behind
 * by a missed unlink, is found by the test suite instead of by a user.
 *
 * ctl_remove(p) drops the record of p and every record above it: frames nest,
 * so what was entered after p is gone when p is. It does nothing when p has
 * no record (a longjmp already removed it), which is why unlink sites need
 * no care about which exit path they are on. */
typedef enum { CTL_HANDLER = 1, CTL_WIND = 2, CTL_ESCAPE = 3, CTL_SKIP = 4, CTL_REENTRY = 5 } CtlKind;
void ctl_push(CtlKind kind, void *p);
void ctl_remove(void *p);
int  ctl_depth(void);
bool ctl_unwind_above(void *p); /* pop what was entered after p's record, running wind cleanups; p's record stays.
                                 * True when an after thunk was skipped for lack of C stack (#598). */
void ctl_drop_dead(int depth);  /* a retry's landing: drop the records of frames the jump left, keep the wind ones */
void ctl_truncate(int depth);   /* drop records until `depth` remain (a retry that jumped past frames) */
void ctl_check(const char *where);

#define CTL_LINK_HANDLER(h)   do { ctl_push(CTL_HANDLER, &(h)); } while (0)
#define CTL_UNLINK_HANDLER(h) do { ctl_remove(&(h)); } while (0)
#define CTL_LINK_WIND(wf)     do { ctl_push(CTL_WIND, (wf)); current_wind = (wf); } while (0)
#define CTL_UNLINK_WIND(wf)   do { current_wind = (wf)->prev; ctl_remove(wf); } while (0)

/* Install/remove a handler frame (used by guard, with-exception-handler) */
#define SCM_PROTECT(h, body, on_exn) do {              \
    (h).handler_proc   = V_FALSE;                       \
    (h).saved_jit_depth = jit_depth_save();             \
    (h).saved_vm_handler_count = vm_handler_count_get(); \
    vm_exn_state_save(&(h).saved_vm_frame_count,        \
                       &(h).saved_vm_sp,                \
                       &(h).saved_vm_open_upvalues);    \
    ctl_push(CTL_HANDLER, &(h));                        \
    if (setjmp((h).jmp) == 0) {                        \
        body;                                           \
        CTL_UNLINK_HANDLER(h);                          \
    } else {                                            \
        CTL_UNLINK_HANDLER(h);                          \
        jit_depth_restore((h).saved_jit_depth);         \
        vm_handler_count_set((h).saved_vm_handler_count); \
        vm_exn_state_restore((h).saved_vm_frame_count,  \
                              (h).saved_vm_sp,           \
                              (h).saved_vm_open_upvalues); \
        on_exn;                                         \
    }                                                   \
} while (0)

/* ---- Load / include ---- */
val_t scm_load(const char *path, val_t env);

/* Directory-context stack scm_load() resolves relative paths against
 * (runtime.c) -- mark/release, not push/pop, so releasing back to a
 * saved mark is correct even across an exception unwind or a silently-
 * skipped push past MAX_LOAD_DEPTH (see the header comment on this
 * block in runtime.c for why a fixed push/pop pairing isn't safe here).
 * Exposed so load_scheme_module (modules.c) and main.c's positional-
 * script-argument path, both independent file-reading loops not
 * implemented in terms of scm_load, can mark/release the same way
 * around their own read/eval loops. */
void load_push_dir(const char *path);
int  load_dir_mark(void);
void load_dir_release(int mark);
/* (include "file") and (include-ci "file") (R7RS 4.1.7): read every form of the
 * file (with #!fold-case on for include-ci), then call fn(ud, forms) with
 * them as a list. The name is looked up from the directory of the file being
 * loaded or compiled, and fn runs with the included file's own directory as
 * the context, so an include it makes is found from there. */
typedef void (*IncludeFn)(void *ud, val_t forms);
void scm_with_included_forms(const char *path, bool fold_case, IncludeFn fn, void *ud);
/* Release the directory context back to `mark` and close the port; the
 * wind_push_cleanup callback of a load (#428), arg is a LoadCleanup. */
typedef struct { int mark; val_t port; } LoadCleanup;
void load_cleanup(void *arg);

/* Cross-thread inheritance for actor_spawn (actors.c): call
 * load_dir_snapshot() on the spawning thread to capture its current
 * directory-context stack, then load_dir_adopt_snapshot() on the new
 * actor thread (before it runs any Scheme code) to seed its own
 * thread-local stack from that snapshot -- otherwise a freshly-spawned
 * thread's CURRY_THREAD_LOCAL stack starts empty and its own relative loads
 * silently fall back to cwd instead of inheriting context. */
char **load_dir_snapshot(int *out_count);
void   load_dir_adopt_snapshot(char **snap, int count);

/* ---- Quasiquote expansion (used by compiler) ---- */
val_t expand_qq(val_t form, val_t env, int depth);

#ifdef __cplusplus
}
#endif

#endif /* CURRY_EVAL_H */
