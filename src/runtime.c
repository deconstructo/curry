/*
 * Runtime support for Curry Scheme (formerly the surviving half of eval.c;
 * the tree-walking evaluator was deleted in phase B2,
 * docs/archive/eval-elimination-b2-2026-11-29.md).
 *
 * This file holds everything eval.h exposes: the control records and the
 * exception/condition system, dynamic-wind, the JIT call-depth guard,
 * apply/apply_arr (the universal call trampoline used by the VM's
 * call_foreign(), map/sort/for-each, FFI callbacks, etc.), scm_load,
 * expand_qq (a compile-time dependency of the compiler), and eval_init.
 */

/* pthread_getattr_np (used by check_c_stack_depth below to query the real
 * per-thread stack size on Linux) is a glibc extension gated behind
 * _GNU_SOURCE. Harmless on macOS, where the __APPLE__ branch uses
 * pthread_get_stacksize_np instead and never calls it. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <pthread.h>

#include "eval.h"
#include "runtime_internal.h"
#include "spinlock.h"
#include "vm.h"
#include "bcjit_rt.h"
#include "compiler.h"
#ifdef BUILD_LLVM
#  include "llvm/curry_llvm.h"
#endif
#include "object.h"
#include "symbol.h"
#include "numeric.h"
#include "env.h"
#include "port.h"
#include "reader.h"
#include "gc.h"
#include "akkadian.h"
#include "lang_registry.h"
#include "symbolic.h"
#include "surreal.h"
#include "profiling.h"
#include "builtins.h"
#include "scc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

/* ---- Shared helpers (also used by eval.c's dispatch) ---- */

val_t make_pair(val_t car, val_t cdr) {
    Pair *p = CURRY_NEW_PAIR();
    p->car = car; p->cdr = cdr;
    return vptr(p);
}

/* The argument list of apply(): a circular list hung the plain loop (#892). */
int list_length(val_t lst) {
    int n = scm_list_length(lst);
    if (n < 0) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "apply: the last argument must be a proper list");
    return n;
}

int list_to_arr(val_t lst, val_t *arr, int max) {
    int n = 0;
    while (vis_pair(lst) && n < max) {
        arr[n++] = vcar(lst);
        lst = vcdr(lst);
    }
    return n;
}

bool is_definition(val_t form) {
    if (!vis_pair(form)) return false;
    val_t op = vcar(form);
    return op == S_DEFINE || op == S_DEFINE_SYNTAX ||
           op == S_DEFINE_VALUES || op == S_DEFINE_RECORD_TYPE ||
           op == S_DEFINE_RULE || op == S_DEFINE_RULESET ||
           op == S_DEFINE_ALGEBRA;
}

/* ---- Exception handling and dynamic wind ---- */

CURRY_THREAD_LOCAL WindFrame   *current_wind         = NULL;
CURRY_THREAD_LOCAL CondHandler *current_cond_handler = NULL;
CURRY_THREAD_LOCAL RestartFrame *current_restart_frame = NULL;

/* C accessors for TLS vars — used by C++ dylibs (eval.h) to avoid the
 * C++ TLS wrappers (__ZTW...) which are not exported from the main binary. */
WindFrame  **curry_current_wind_ptr(void)    { return &current_wind; }


/* ---- Control records (see eval.h) ---- */

#define CTL_INLINE 32
typedef struct { CtlKind kind; void *p; } CtlRec;
typedef struct { CtlRec *recs; int n, cap; CtlRec inl[CTL_INLINE]; } CtlStack;
static CURRY_THREAD_LOCAL CtlStack ctl_stack;
static CURRY_THREAD_LOCAL uintptr_t ctl_relax_from = 0;   /* see ctl_pop_to */

void ctl_push(CtlKind kind, void *p) {
    CtlStack *s = &ctl_stack;
    if (!s->recs) { s->recs = s->inl; s->cap = CTL_INLINE; }
    if (s->n == s->cap) {
        int ncap = s->cap * 2;
        CtlRec *nr = malloc(sizeof(CtlRec) * (size_t)ncap);
        if (!nr) abort();
        memcpy(nr, s->recs, sizeof(CtlRec) * (size_t)s->n);
        if (s->recs != s->inl) free(s->recs);
        s->recs = nr; s->cap = ncap;
    }
    s->recs[s->n].kind = kind;
    s->recs[s->n].p    = p;
    s->n++;
}

void ctl_remove(void *p) {
    CtlStack *s = &ctl_stack;
    /* A frame that lands after an action jumped out of the unwinder is shallower
     * than the unwinder: the relaxation (see ctl_pop_to) is over. One removed
     * inside an action is deeper and keeps it. */
    if (ctl_relax_from && (uintptr_t)__builtin_frame_address(0) > ctl_relax_from) ctl_relax_from = 0;
    for (int i = s->n - 1; i >= 0; i--)
        if (s->recs[i].p == p) { s->n = i; return; }
}

int ctl_depth(void) { return ctl_stack.n; }

void ctl_truncate(int depth) {
    if (depth >= 0 && depth < ctl_stack.n) ctl_stack.n = depth;
}


/* The nearest handler record a raise can reach. A CTL_SKIP record hides the
 * records from `lo` upward: raise-continuable puts one down while a handler
 * runs in place, so that handler sees only the handlers outside the frame it
 * belongs to. Being a record, it goes away with whatever unwinds past it. */
/* While the unwinder runs a wind action it is already deep in the stack that
 * overflowed. The stack guard keeps a margin for exactly this; ctl_relax_from
 * is the stack position of the unwinder's frame, and a check made deeper than
 * it (inside the action) may use half of that margin. A jump out of an action
 * leaves the value behind; the frame that lands (ctl_remove) or the next
 * ctl_pop_to from a shallower position clears it. */
static CURRY_THREAD_LOCAL size_t    c_stack_extra  = 0;

/* ctl_pop_to skipped a Scheme after thunk for lack of C stack, and nobody has
 * been told yet. Every caller that leaves by a longjmp consumes it. */
static CURRY_THREAD_LOCAL bool ctl_thunk_skipped = false;

static int ctl_find_catch(void) {
    CtlStack *s = &ctl_stack;
    for (int i = s->n - 1; i >= 0; i--) {
        if (s->recs[i].kind == CTL_HANDLER) return i;
        if (s->recs[i].kind == CTL_SKIP)    i = (int)(intptr_t)s->recs[i].p;  /* the loop's i-- steps below lo */
    }
    return -1;
}

bool ctl_is_top(void *p) {
    return ctl_stack.n > 0 && ctl_stack.recs[ctl_stack.n - 1].p == p;
}

void *ctl_find_reentry(void) {
    for (int i = ctl_stack.n - 1; i >= 0; i--)
        if (ctl_stack.recs[i].kind == CTL_REENTRY) return ctl_stack.recs[i].p;
    return NULL;
}

void *ctl_top_handler(void) {
    for (int i = ctl_stack.n - 1; i >= 0; i--)
        if (ctl_stack.recs[i].kind == CTL_HANDLER) return ctl_stack.recs[i].p;
    return NULL;
}

/* Leave the frames above `depth`, newest first. A record is popped before its
 * action runs, so an after thunk or a cleanup runs with exactly the records
 * outside it, and one that raises or escapes continues the unwinding from
 * there (it runs once). The wind chain is still kept in step. */
static void ctl_pop_to(int depth) {
    if (ctl_relax_from && (uintptr_t)__builtin_frame_address(0) > ctl_relax_from) ctl_relax_from = 0;
    while (ctl_stack.n > depth) {
        CtlRec r = ctl_stack.recs[--ctl_stack.n];
        switch (r.kind) {
        case CTL_WIND: {
            WindFrame *wf = r.p;
            current_wind = wf->prev;
            uintptr_t outer_relax = ctl_relax_from;
            if (!outer_relax) ctl_relax_from = (uintptr_t)__builtin_frame_address(0);
            bool vm_owner = vm_relax_enter();   /* VM frames and slots too (#466) */
            if (wf->c_after) wf->c_after(wf->c_arg);
            /* A Scheme after thunk runs only while there is C stack for it,
             * margin included (#517). After thunks that raise each start an
             * unwind inside the one before, so the stack grows once per wind
             * frame; when even the margin is used up, a thunk could only fail
             * the check again one level deeper, and so on until the process
             * crashed. It is skipped instead, and raise_unwind gives the
             * handler a stack-overflow (#597). A C cleanup needs little stack
             * and always runs. Measured here, below ctl_relax_from, so the
             * margin counts. */
            else if (!c_stack_exhausted()) {
                /* A thunk that returns has dealt with anything skipped inside
                 * it, by handling the stack-overflow it got there. */
                bool skipped = ctl_thunk_skipped;
                apply(wf->after, V_NIL);
                ctl_thunk_skipped = skipped;
            }
            else ctl_thunk_skipped = true;
            vm_relax_leave(vm_owner);
            ctl_relax_from = outer_relax;
            break;
        }
        default: break;
        }
    }
}

static void ctl_remove_skip(void *lo) {
    for (int i = ctl_stack.n - 1; i >= 0; i--)
        if (ctl_stack.recs[i].kind == CTL_SKIP && ctl_stack.recs[i].p == lo) { ctl_stack.n = i; return; }
}

/* A retry jumped past frames: their handler, call/cc and skip records are dead
 * (the frames are gone) but their wind records still owe an after thunk. Drop
 * the dead ones above `depth` now, so the after thunks that run next cannot
 * find a handler to jump to or a continuation to enter in a frame that is gone. */
void ctl_drop_dead(int depth) {
    int w = depth;
    for (int i = depth; i < ctl_stack.n; i++)
        if (ctl_stack.recs[i].kind == CTL_WIND) ctl_stack.recs[w++] = ctl_stack.recs[i];
    if (ctl_stack.n > w) ctl_stack.n = w;
}

void *ctl_handler_below(void *h) {
    for (int i = ctl_stack.n - 1; i >= 0; i--)
        if (ctl_stack.recs[i].p == h) {
            for (int j = i - 1; j >= 0; j--)
                if (ctl_stack.recs[j].kind == CTL_HANDLER) return ctl_stack.recs[j].p;
            return NULL;
        }
    return NULL;
}

/* True when an after thunk was skipped for lack of C stack (#598): the caller
 * must tell the program instead of delivering the continuation's value. */
bool ctl_unwind_above(void *p) {
    for (int i = ctl_stack.n - 1; i >= 0; i--)
        if (ctl_stack.recs[i].p == p) { ctl_pop_to(i + 1); break; }
    bool skipped = ctl_thunk_skipped;
    ctl_thunk_skipped = false;
    return skipped;
}

#ifndef NDEBUG
/* Is every element of the chain (walked from the newest) a record, in the
 * same order? i is the position in the records, scanned downward. */
static void ctl_check_chain(const char *where, const char *what, CtlKind kind,
                            void *first, void *(*next)(void *)) {
    CtlStack *s = &ctl_stack;
    int i = s->n - 1;
    for (void *c = first; c; c = next(c)) {
        while (i >= 0 && !(s->recs[i].kind == kind && s->recs[i].p == c)) i--;
        if (i < 0) {
            fprintf(stderr, "control records disagree at %s: %s %p has no record "
                            "(or is out of order); %d records\n", where, what, c, s->n);
            abort();
        }
        i--;
    }
}
static void *ctl_next_wind(void *p)    { return ((WindFrame *)p)->prev; }
#endif

void ctl_check(const char *where) {
#ifndef NDEBUG
    ctl_check_chain(where, "wind frame", CTL_WIND, current_wind, ctl_next_wind);
#else
    (void)where;
#endif
}

/* Leave the wind frames above `target` (NULL: all of them). Used by the
 * retry paths of atomically; a raise and a continuation call unwind through
 * ctl_pop_to. True when an after thunk was skipped for lack of C stack (#598). */
bool wind_unwind_to(WindFrame *target) {
    while (current_wind != target) {
        WindFrame *wf = current_wind;
        int i = ctl_stack.n - 1;
        while (i >= 0 && ctl_stack.recs[i].p != wf) i--;
        if (i < 0) { current_wind = wf->prev; continue; }   /* no record: nothing above it */
        ctl_pop_to(i);
    }
    bool skipped = ctl_thunk_skipped;
    ctl_thunk_skipped = false;
    return skipped;
}

/* A call/cc is live while its CTL_ESCAPE record is on the stack (#443): the
 * record goes when the call/cc returns, and when a jump or an unwind leaves
 * its frame. */
void cc_push(Continuation *cont) { ctl_push(CTL_ESCAPE, cont); }

void cc_pop(Continuation *cont) { ctl_remove(cont); }

bool cc_is_live(Continuation *cont) {
    for (int i = ctl_stack.n - 1; i >= 0; i--)
        if (ctl_stack.recs[i].kind == CTL_ESCAPE && ctl_stack.recs[i].p == cont) return true;
    return false;
}

int ctl_depth_noescape(void) {
    int n = 0;
    for (int i = 0; i < ctl_stack.n; i++) if (ctl_stack.recs[i].kind != CTL_ESCAPE) n++;
    return n;
}

bool ctl_only_winds_and_escapes_above(void *p) {
    for (int i = ctl_stack.n - 1; i >= 0; i--) {
        if (ctl_stack.recs[i].p == p) return true;
        CtlKind k = ctl_stack.recs[i].kind;
        if (k == CTL_ESCAPE) continue;
        if (k != CTL_WIND || ((WindFrame *)ctl_stack.recs[i].p)->c_after) return false;
    }
    return false;
}

void ctl_drop_escapes_above(void *p) {
    int base = -1;
    for (int i = ctl_stack.n - 1; i >= 0; i--) if (ctl_stack.recs[i].p == p) { base = i; break; }
    if (base < 0) return;
    int w = base + 1;
    for (int i = base + 1; i < ctl_stack.n; i++)
        if (ctl_stack.recs[i].kind != CTL_ESCAPE) ctl_stack.recs[w++] = ctl_stack.recs[i];
    ctl_stack.n = w;
}

void cc_check_live(Continuation *cont) {
    for (int i = ctl_stack.n - 1; i >= 0; i--)
        if (ctl_stack.recs[i].kind == CTL_ESCAPE && ctl_stack.recs[i].p == cont) return;
    /* An escape-only continuation: say why no copy was made at the capture
     * (#843). Without a recorded reason, call/cc was called from C itself. */
    const char *why = cont->nocopy_why;
    if (why && (cont->hdr.flags & CONT_NOCOPY_PRIM))
        scm_raise_code(EC_CONTINUATION_EXPIRED,
                       "continuation invoked after its call/cc returned, and it cannot be entered "
                       "again: it was captured inside %s, a C primitive that calls back into Scheme, "
                       "so it can only leave", why);
    scm_raise_code(EC_CONTINUATION_EXPIRED,
                   "continuation invoked after its call/cc returned, and it cannot be entered "
                   "again: it was captured where its frames cannot be copied (%s), so it can only leave",
                   why ? why : "call/cc was not called by the interpreter or native code: through apply, or handed to a C primitive as a value");
}

WindFrame *wind_push_cleanup(void (*fn)(void *), void *arg) {
    WindFrame *wf = gc_alloc(sizeof(WindFrame));
    wf->before        = V_VOID;
    wf->after         = V_VOID;
    wf->prev          = current_wind;
    wf->c_after       = fn;
    wf->c_arg         = arg;
    CTL_LINK_WIND(wf);
    return wf;
}

void wind_drop(WindFrame *wf) {
    for (WindFrame *p = current_wind; p; p = p->prev) {
        if (p == wf) { CTL_UNLINK_WIND(wf); return; }
    }
}

/* ---- Wind frames of the Scheme dynamic-wind, and re-entry (step 5c) ---- */

WindFrame *wind_scheme_push(val_t before, val_t after) {
    WindFrame *wf = gc_alloc(sizeof(WindFrame));
    wf->before  = before;
    wf->after   = after;
    wf->prev    = current_wind;
    wf->c_after = NULL;
    wf->c_arg   = NULL;
    CTL_LINK_WIND(wf);
    return wf;
}

void wind_scheme_pop(WindFrame *wf) {
    if (current_wind != wf || wf->c_after)
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "dynamic-wind: the wind list is out of step");
    CTL_UNLINK_WIND(wf);
}

int wind_length(WindFrame *w) {
    int n = 0;
    for (; w; w = w->prev) n++;
    return n;
}

/* The newest frame the chain of `a` and the chain of `b` (length nb) share. */
static WindFrame *wind_common(WindFrame *a, WindFrame *b, int nb, int *len_out) {
    int na = wind_length(a);
    while (na > nb) { a = a->prev; na--; }
    while (nb > na) { b = b->prev; nb--; }
    while (a != b)  { a = a->prev; b = b->prev; na--; }
    *len_out = na;
    return a;
}

const char *wind_rewind_check(WindFrame *target, int nt, int target_ctl) {
    int lc;
    WindFrame *common = wind_common(current_wind, target, nt, &lc);
    int k = 0;
    int i = ctl_stack.n - 1;     /* call/cc escape records between the winds are not counted: they are dropped on entry */
    for (WindFrame *f = current_wind; f != common; f = f->prev, k++) {
        if (f->c_after)
            return "leaving a C primitive's cleanup (with-output-to-file, with-mutex, ...)";
        while (i >= 0 && ctl_stack.recs[i].kind == CTL_ESCAPE) i--;
        if (i < 0 || ctl_stack.recs[i].kind != CTL_WIND || ctl_stack.recs[i].p != f)
            return "entered under a different control record than it was captured under";
        i--;
    }
    for (WindFrame *f = target; f != common; f = f->prev)
        if (f->c_after)
            return "re-entering a C primitive's cleanup (with-output-to-file, with-mutex, ...)";
    if (ctl_depth_noescape() - k + (nt - lc) != target_ctl)
        return "entered under a different exception handler or control record than it was captured under";
    return NULL;
}

void wind_rewind(WindFrame *target, int nt) {
    int lc;
    WindFrame *common = wind_common(current_wind, target, nt, &lc);
    if (current_wind != common && wind_unwind_to(common))
        scm_raise_code(EC_STACK_OVERFLOW, "full continuation: an after thunk was skipped for lack of C stack");
    int n = nt - lc;
    if (n == 0) return;
    WindFrame **path = (WindFrame **)gc_alloc_scratch((size_t)n * sizeof(WindFrame *));
    WindFrame *f = target;
    for (int i = n - 1; i >= 0; i--, f = f->prev) path[i] = f;
    /* oldest first; each before thunk runs with the frames outside it linked */
    for (int i = 0; i < n; i++) {
        apply(path[i]->before, V_NIL);
        ctl_push(CTL_WIND, path[i]);
        current_wind = path[i];
    }
}

bool ctl_only_scheme_winds_above(void *p) {
    for (int i = ctl_stack.n - 1; i >= 0; i--) {
        if (ctl_stack.recs[i].p == p) return true;
        if (ctl_stack.recs[i].kind != CTL_WIND || ((WindFrame *)ctl_stack.recs[i].p)->c_after) return false;
    }
    return false;
}

/* Run the cleanup unless a continuation escape already did: wind_unwind_to
 * pops a frame before it runs it, so a frame no longer on the list has been
 * cleaned up.  Frames above wf that were left on the list are dropped too. */
void wind_pop_cleanup(WindFrame *wf) {
    for (WindFrame *p = current_wind; p; p = p->prev) {
        if (p == wf) {
            CTL_UNLINK_WIND(wf);
            wf->c_after(wf->c_arg);
            return;
        }
    }
}

static void raise_unwind(val_t exn) __attribute__((noreturn));
static val_t make_error(val_t kind, val_t code, const char *msg);

static bool is_stack_overflow(val_t exn) {
    return vis_error(exn) && as_err(exn)->code == EC_STACK_OVERFLOW;
}

/* Walk the non-unwinding handler chain.  Each matching handler is called
 * with the chain below it active (prevents re-entrance on the same handler).
 * If a handler calls invoke-restart it longjmps away and never returns here.
 * If all handlers return normally, this function returns.
 *
 * A handler that raises: its raise ran with only the handlers outside it
 * bound (as in CL: a handler runs with the bindings in effect when its
 * handler-bind was entered), so those have seen the new condition already.
 * It is not offered again: it goes straight on to its catch frame. It used
 * to be raised again over the whole chain, this handler included, so the
 * handler was called again with its own condition; on a stack overflow it
 * failed the check again one level deeper each time, until the process
 * crashed (#523), and the outer handlers saw each condition twice (2^n
 * calls for n nested raising handlers). The chain is whole again before the
 * unwind, so after thunks see it and a guard inside the handler-bind keeps
 * the handler-bind's handler.
 *
 * With the C stack used up, no handler is called: it could only fail the
 * stack check again. The raise goes on to its catch frame (#523). */
void walk_cond_handlers(val_t exn, CondHandler *h) {
    for (; h; h = h->prev) {
        if (c_stack_exhausted()) return;
        bool matches = vis_false(h->type_sym);  /* V_FALSE = catch-all */
        if (!matches) {
            /* Match by condition type symbol or parent hierarchy.
             * condition_is_a is declared in condition.h and defined in condition.c. */
            extern bool condition_is_a(val_t exn, val_t type_sym);
            matches = condition_is_a(exn, h->type_sym);
        }
        if (!matches) continue;
        CondHandler *saved    = current_cond_handler;
        current_cond_handler  = h->prev; /* prevent re-entrance on this handler */
        bool  raised = false;
        val_t rexn   = V_FALSE;
        ExnHandler eh;
        SCM_PROTECT(eh, { apply_arr(h->proc, 1, &exn); }, {
            raised = true; rexn = eh.exn;
        });
        current_cond_handler = saved;
        if (raised) raise_unwind(rexn);
        /* Handler returned normally: continue with handlers below h */
    }
}

/* (raise-continuable obj). R7RS: the handler is called in the dynamic
 * environment of the raise, except that the current handler is the one that
 * was installed when the handler's own with-exception-handler was entered
 * (the outer one), and the values it returns are returned by raise-continuable.
 *
 * with-exception-handler is implemented by unwinding to its frame and then
 * calling the handler, so the raise point is gone by then. For the common
 * case, where the nearest frame is a with-exception-handler frame (which holds
 * its handler in handler_proc), call the handler right here instead and return
 * what it returns. Any other nearest frame (a C-level catch, dynamic-wind's
 * cleanup, ...) wants the exception unwound to it, as for raise. (#377) */
extern val_t scm_cons(val_t, val_t);

/* Undo the handler-chain splice below if the handler leaves by a continuation
 * escape (#429): without it a later raise would skip the with-exception-handler
 * frame whose handler was running. */
val_t scm_raise_continuable(val_t exn) {
    int hi = ctl_find_catch();
    if (hi >= 0) {
        ExnHandler *h = ctl_stack.recs[hi].p;
        if (h->handler_proc != V_FALSE) {
            if (current_cond_handler)
                walk_cond_handlers(exn, current_cond_handler);
            val_t proc = h->handler_proc;
            /* The handler runs in place, in the dynamic extent of the raise, with
             * only the handlers outside h visible: a SKIP record hides h and
             * everything entered after it. If the handler raises, the raise
             * unwinds past the marker and it is gone with the rest. */
            ctl_push(CTL_SKIP, (void *)(intptr_t)hi);
            void *mark = (void *)(intptr_t)hi;
            val_t r = apply(proc, scm_cons(exn, V_NIL));
            ctl_remove_skip(mark);
            return r;
        }
    }
    scm_raise_val(exn);
}

void scm_handler_returned(void) {
    scm_raise_code(EC_HANDLER_RETURNED,
                   "with-exception-handler: the handler returned from a non-continuable raise");
}

void scm_raise_val(val_t exn) {
    /* Step 1: offer to non-unwinding handler-bind handlers.
     * If any handler calls invoke-restart, we never reach step 2. */
    if (current_cond_handler)
        walk_cond_handlers(exn, current_cond_handler);
    raise_unwind(exn);
}

/* Step 2 of a raise: unwind to the nearest ExnHandler (guard /
 * handler-case), or report the exception and abort when there is none. The
 * handler-bind handlers are not offered it here: walk_cond_handlers sends a
 * handler's own raise on through this, its outer handlers having seen it
 * already (#523). */
static void raise_unwind(val_t exn) {
    ctl_check("raise");
    int ti = ctl_find_catch();
    if (ti >= 0) {
        ExnHandler *h = ctl_stack.recs[ti].p;
        GC_WB(h, exn, exn);
        ctl_pop_to(ti + 1);     /* leave what was entered after the handler; its own record stays for the frame that lands */
        /* An after thunk was left out: the handler must hear of that, not of
         * whatever was being raised. Which of the two it was used to depend on
         * where the stack limit fell among the thunks (#597). */
        /* invoke-restart travels this way too; it is a jump, not an error. */
        if (ctl_thunk_skipped) {
            ctl_thunk_skipped = false;
            if (!is_stack_overflow(h->exn) && !vis_restart(h->exn)) {
                vm_note_overflow();
                GC_WB(h, exn, make_error(V_FALSE, EC_STACK_OVERFLOW,
                                    "dynamic-wind: call stack overflow, after thunks skipped"));
            }
        }
        longjmp(h->jmp, 1);
    }
    /* Unhandled: print and abort. */
    /* Independent security review of #133 (the printer's own stack-
     * depth guard) found this path could recurse without bound instead
     * of aborting: raising an UNCAUGHT exception whose payload is
     * itself deeply CAR-nested makes scm_write_shared below hit
     * check_c_stack_depth's guard (we're already deep in the C stack --
     * that's WHY it fired), which raises a stack-overflow condition by
     * calling scm_raise_val again; with no handler record that lands
     * right back at this same "Unhandled: print" code, which tries to
     * print AGAIN while still at (or past) the same stack depth,
     * firing the guard again immediately -- an unbounded print-raise
     * cycle observed to print thousands of "Unhandled exception:"
     * lines before eventually SIGSEGVing anyway once even the
     * guard's own emergency margin is exhausted. A thread-local re-
     * entrancy flag breaks the cycle: the second (or later) entry
     * skips the recursive-printer call entirely and goes straight to
     * abort() with a plain, non-recursive fallback message. */
    static CURRY_THREAD_LOCAL bool in_unhandled_exception = false;
    if (in_unhandled_exception) {
        fprintf(stderr, "\n(unhandled exception while printing a previous unhandled exception)\n");
        abort();
    }
    in_unhandled_exception = true;
    fprintf(stderr, "Unhandled exception: ");
    scm_write_shared(exn, PORT_STDERR);
    fprintf(stderr, "\n");
    abort();
}

static val_t make_error(val_t kind, val_t code, const char *msg) {
    /* Prepend Akkadian preamble — as the scribes demanded */
    char preamble[256];
    akkadian_preamble(preamble, sizeof(preamble), msg);
    char full[800];
    snprintf(full, sizeof(full), "%s:\n  %s", preamble, msg);

    /* Build error object */
    ErrorObj *e = CURRY_NEW(ErrorObj);
    e->hdr.type  = T_ERROR;
    e->hdr.flags = 0;

    uint32_t len = (uint32_t)strlen(full);
    String *s = (String *)gc_alloc_atomic(sizeof(String) + len + 1);
    s->hdr.type=T_STRING; s->hdr.flags=0; s->ilen=len; s->hash=0; s->orig_cap=len; s->ext=NULL;
    memcpy(s->data, full, len+1);
    GC_WB(e, message, vptr(s));
    GC_WB(e, irritants, V_NIL);
    GC_WB(e, kind, vis_symbol(kind) ? kind : S_ERROR);
    GC_WB(e, backtrace, vm_capture_backtrace());
    GC_WB(e, code, code);
    return vptr(e);
}

static void raise_formatted(val_t kind, val_t code, const char *fmt, va_list ap)
    __attribute__((noreturn));

static void raise_formatted(val_t kind, val_t code, const char *fmt, va_list ap) {
    char msg[512];
    vsnprintf(msg, sizeof(msg), fmt, ap);
    scm_raise_val(make_error(kind, code, msg));
}

void scm_raise(val_t kind, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    raise_formatted(kind, V_FALSE, fmt, ap);
    va_end(ap); /* unreachable: raise_formatted never returns */
}

/* Like scm_raise, but stamps a stable machine-legible code (e.g.
 * 'wrong-type-argument) on the resulting error object, readable via
 * (error-object-code e) / (condition-code e). Used at the call sites most
 * frequently hit in practice; most scm_raise() sites remain uncoded — see
 * docs/reference/error-codes.md for the registry and rationale. */
void scm_raise_code(val_t code, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    raise_formatted(V_FALSE, code, fmt, ap);
    va_end(ap); /* unreachable: raise_formatted never returns */
}

/* Like scm_raise_code, with irritants (a list), as (error-object-irritants e)
 * gives them. */
void scm_raise_irritants(val_t code, val_t irritants, const char *fmt, ...) {
    char msg[512];
    va_list ap; va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    val_t e = make_error(V_FALSE, code, msg);
    GC_WB(as_err(e), irritants, irritants);
    scm_raise_val(e);
}

/* ---- Quasiquote expansion (used by compiler at compile time) ---- */

/* A call the expander builds to an internal procedure (%cons, ...): no
 * local binding takes the name over (#560). */
static val_t make_gen_pair(val_t head, val_t rest) {
    return scm_cons_src(head, rest, PAIR_GENERATED);
}

/* (quote x) built by the expander: marked generated, so a local binding
 * named quote does not take it over (#557). `rest` is (x). */
static val_t make_quote_form(val_t rest) {
    return scm_cons_src(S_QUOTE, rest, PAIR_GENERATED);
}

/* Whether a quasiquote template has an unquote or unquote-splicing anywhere
 * in it (through pairs and vectors). A cycle is walked only as far as the
 * stack check allows; the expansion itself would not end on one either. */
static bool qq_has_unquote(val_t form) {
    check_c_stack_depth("quasiquote");
    /* The cdr chain with a tortoise: a circular one ends the walk (the
     * vector then stays a constant, as before #539) instead of looping. */
    val_t slow = form;
    bool step = false;
    while (vis_pair(form)) {
        val_t h = vcar(form);
        if (h == S_UNQUOTE || h == S_UNQUOTE_SPLICING) return true;
        if (qq_has_unquote(h)) return true;
        form = vcdr(form);
        if (step) { slow = vcdr(slow); if (slow == form) return false; }
        step = !step;
    }
    if (vis_vector(form)) {
        Vector *v = as_vec(form);
        for (uint32_t i = 0; i < v->len; i++)
            if (qq_has_unquote(v->data[i])) return true;
    }
    return false;
}

/* At depth 0, an element (unquote e ...) or (unquote-splicing e ...) of a
 * list or vector, with other than one operand, onto acc, the rest's
 * expansion: R6RS 11.17, each operand's value is an element (or each is
 * spliced). Such forms come from a nested ,,@ (#1015): the second stage of
 * `(a `(b ,,@l)) is `(b (unquote 1 2)), which is (b 1 2). V_VOID if elt
 * is not one. One operand stays with the cases in expand_qq. */
static bool qq_is_multi(val_t elt) {
    if (!vis_pair(elt) || (vcar(elt) != S_UNQUOTE && vcar(elt) != S_UNQUOTE_SPLICING)) return false;
    int n = scm_list_length(vcdr(elt));
    return n >= 0 && n != 1;
}
static val_t qq_multi_element(val_t elt, val_t acc) {
    if (!qq_is_multi(elt)) return V_VOID;
    val_t ops = scm_reverse(vcdr(elt));
    const char *f = vcar(elt) == S_UNQUOTE ? "%cons" : "%append";
    for (; vis_pair(ops); ops = vcdr(ops))
        acc = make_gen_pair(sym_intern_cstr(f), make_pair(vcar(ops), make_pair(acc, V_NIL)));
    return acc;
}

val_t expand_qq(val_t form, val_t env, int depth) {
    check_c_stack_depth("quasiquote");
    /* A vector template (#539): expanded as the list of its elements, then
     * made a vector again, so `#(a ,x ,@l) works; one with no unquote in it
     * stays a constant. %list->vector, like %cons, is the core procedure
     * whatever the program or library binds (#526). */
    if (vis_vector(form) && qq_has_unquote(form)) {
        /* Element by element, as the list case does for each car: a plain
         * `unquote` symbol among the elements is data, not a dotted
         * unquote of the rest (#539 review: `#(1 ,x unquote y) raised). */
        Vector *v = as_vec(form);
        val_t acc = make_quote_form(make_pair(V_NIL, V_NIL));
        for (uint32_t i = v->len; i > 0; i--) {
            val_t e = v->data[i - 1];
            val_t m = depth == 0 ? qq_multi_element(e, acc) : V_VOID;
            if (m != V_VOID) {
                acc = m;
            } else if (vis_pair(e) && vcar(e) == S_UNQUOTE_SPLICING && vis_pair(vcdr(e)) && depth == 0) {
                if (scm_list_length(vcdr(e)) < 0)   /* as in a list: the tail was dropped */
                    scm_raise(V_FALSE, "quasiquote: unquote-splicing with an improper list of operands");
                acc = make_gen_pair(sym_intern_cstr("%append"),
                        make_pair(vcadr(e), make_pair(acc, V_NIL)));
            } else {
                acc = make_gen_pair(sym_intern_cstr("%cons"),
                        make_pair(expand_qq(e, env, depth), make_pair(acc, V_NIL)));
            }
        }
        return make_gen_pair(sym_intern_cstr("%list->vector"), make_pair(acc, V_NIL));
    }
    if (!vis_pair(form)) return make_quote_form(make_pair(form, V_NIL));

    val_t head = vcar(form);
    val_t rest = vcdr(form);

    /* (unquote x) and (quasiquote x) take one operand; without one (`(a
     * unquote) is the list (a unquote)) they are data, as they are in
     * quote. vcar of the missing operand crashed (#538 re-review). */
    /* Above depth 0, (unquote x ...) and (unquote-splicing x ...) keep
     * their head, and their operands go down a level as a list, so that
     * one that is ,@ at depth 0 splices (#1015, R7RS 4.2.8):
     * `(a `(b ,,@l)) with l (1 2) is (a `(b (unquote 1 2))). */
    if (head == S_UNQUOTE && vis_pair(rest)) {
        if (depth == 0) {
            if (!vis_nil(vcdr(rest)))
                scm_raise(V_FALSE, vis_pair(vcdr(rest))
                    ? "quasiquote: unquote with more than one operand outside a list"
                    : "quasiquote: unquote with an improper list of operands");
            return vcar(rest);
        }
        return make_gen_pair(sym_intern_cstr("%cons"), make_pair(
            make_quote_form(make_pair(S_UNQUOTE, V_NIL)),
            make_pair(expand_qq(rest, env, depth-1), V_NIL)));
    }
    if (head == S_QUASIQUOTE && vis_pair(rest)) {
        return make_gen_pair(sym_intern_cstr("%list"), make_pair(
            make_quote_form(make_pair(S_QUASIQUOTE, V_NIL)),
            make_pair(expand_qq(vcar(rest), env, depth+1), V_NIL)));
    }

    /* ,@ in the car splices at depth 0. At a deeper level it is kept as
     * (unquote-splicing <x one level down>), consed on like any other
     * element: R7RS `(a `(b ,@(c d))) is (a `(b ,@(c d))); it was spliced. */
    if (depth == 0 && qq_is_multi(head))
        return qq_multi_element(head, expand_qq(rest, env, depth));
    if (depth == 0 && vis_pair(head) && (vcar(head) == S_UNQUOTE || vcar(head) == S_UNQUOTE_SPLICING) &&
        vis_pair(vcdr(head)) && scm_list_length(vcdr(head)) < 0)
        scm_raise(V_FALSE, "quasiquote: %s with an improper list of operands",
                  vcar(head) == S_UNQUOTE ? "unquote" : "unquote-splicing");
    if (vis_pair(head) && vcar(head) == S_UNQUOTE_SPLICING && vis_pair(vcdr(head)) && depth == 0) {
        val_t tail_qq = expand_qq(rest, env, depth);
        return make_gen_pair(sym_intern_cstr("%append"),
               make_pair(vcadr(head), make_pair(tail_qq, V_NIL)));
    }
    if (head == S_UNQUOTE_SPLICING && vis_pair(rest) && depth > 0) {
        return make_gen_pair(sym_intern_cstr("%cons"), make_pair(
            make_quote_form(make_pair(S_UNQUOTE_SPLICING, V_NIL)),
            make_pair(expand_qq(rest, env, depth-1), V_NIL)));
    }

    val_t car_qq = expand_qq(head, env, depth);
    val_t cdr_qq = expand_qq(rest, env, depth);
    return make_gen_pair(sym_intern_cstr("%cons"), make_pair(car_qq, make_pair(cdr_qq, V_NIL)));
}

/* ---- Apply ---- */

/* Copy a Scheme list's `n` elements (n = list_length(args), computed by
 * the caller) into a C array sized to match — `inline_buf` (caller's
 * on-stack array) for the common case, a fresh GC allocation for anything
 * larger. This replaces three call sites that used to copy into a fixed
 * 64-slot buffer via list_to_arr(args, arr, 64) while a SEPARATE, uncapped
 * list_length() supplied the count used afterward: for the BcClosure and
 * symbolic-apply paths, that meant reading arr[64..n-1] — past the end of
 * the 64-slot buffer, straight off the C stack, and pushing that garbage
 * as real Scheme values (a real, exploitable-from-Scheme information leak:
 * `(apply f big-list)` called indirectly, e.g. `(define ap apply) (ap f
 * big-list)`, since the compiler only special-cases a *literal*
 * `(apply f args)` call site into a safe, correctly-sized OP_APPLY). For
 * the primitive-call path it didn't read out of bounds (that one already
 * capped its own `n` at 64 via list_to_arr's return value) but silently
 * dropped every argument past #64 with no error — a separate, purely-
 * logic bug.
 *
 * Allocated via gc_alloc (GC-managed, holds val_t which may be heap
 * pointers — never GC_MALLOC_ATOMIC) rather than malloc/free or a
 * persistent scratch buffer, for two reasons found by review of an
 * earlier version of this fix that DID use malloc/free:
 *   1. Reentrancy: `apply` is reentrant (a primitive called through this
 *      path can itself call back into `apply`, e.g. map/for-each
 *      internals) — a single shared/thread-local buffer would let a
 *      nested large-argc call overwrite an outer call's still-in-use argv
 *      out from under it. Each call getting its own allocation avoids
 *      this regardless of how it's allocated.
 *   2. free()-based cleanup requires a free() call on every exit path,
 *      and this function's callers (below) call into things — prim->fn,
 *      vm_run, sx_make_apply — that can raise a Scheme condition (a
 *      longjmp) for entirely mundane reasons (a wrong-type argument, an
 *      arity mismatch two frames down), not just rare fatal errors.
 *      Every such raise skips a textually-later free(), leaking the
 *      buffer — confirmed empirically (~190MB over 200k iterations of a
 *      >64-arg call that raises inside a guard). GC allocation has no
 *      such window: nothing needs to free it, so nothing can forget to. */
static val_t *args_to_arr(val_t args, int n, val_t *inline_buf, int inline_cap) {
    val_t *arr = (n <= inline_cap) ? inline_buf : (val_t *)gc_alloc_scratch((size_t)n * sizeof(val_t));
    /* Fewer than n: another thread shortened the list since it was counted,
     * and the rest of arr (C stack, for inline_buf) would be pushed (#892). */
    if (list_to_arr(args, arr, n) < n)
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "apply: the list changed while it was read");
    return arr;
}

val_t apply(val_t proc, val_t args) {
    if (vis_bcclosure(proc)) {
        BcClosure *cl = as_bcclosure(proc);
        int n = list_length(args);
        val_t stack_arr[64];
        val_t *arr = args_to_arr(args, n, stack_arr, 64);
        val_t *saved_sp = vm->sp;
        vm_push(proc);
        for (int i = 0; i < n; i++) vm_push(arr[i]);
        val_t result = vm_run(cl, n);
        vm->sp = saved_sp;
        return result;
    }
    if (vis_prim(proc)) {
        Primitive *prim = as_prim(proc);
        int n = list_length(args);
        /* The same arity check as apply_arr: a primitive reads its declared
         * arguments from the array without counting, so (car) through here
         * read past it, and a C caller that passes a user's procedure
         * ((dynamic-wind car ...), (parameterize ((car 5)) ...)) crashed. */
        if (prim->min_args >= 0 && n < prim->min_args)
            scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "%s: too few arguments (got %d, need %d)",
                      prim->name, n, prim->min_args);
        if (prim->max_args >= 0 && n > prim->max_args)
            scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "%s: too many arguments (got %d, max %d)",
                      prim->name, n, prim->max_args);
        val_t stack_arr[64];
        val_t *arr = args_to_arr(args, n, stack_arr, 64);
        if (curry_profiling_level >= 3 && prim->name)
            profiling_record_call(sym_intern_cstr(prim->name));
        val_t r = prim->fn(n, arr, prim->ud);
        return r;
    }
    if (vis_cont(proc)) {
        Continuation *cont = as_cont(proc);
        /* A full continuation is entered only by the interpreter's own call
         * opcodes (vm_special_call in vm.c). Here a C primitive (apply, map,
         * call-with-values, ...) or native code is calling it, and neither can be left. */
        if (cont->full && !(cont->jmpbuf && cc_is_live(cont)))
            scm_raise_code(EC_CONTINUATION_EXPIRED,
                           "full continuation: called through a C frame (vector-for-each, string-for-each, sort, ...)");
        cc_check_live(cont);
        /* Matches prim_values' own convention exactly: exactly one
         * value stays unboxed, 0 or 2+ values become a T_VALUES object
         * -- so (k) delivers zero values, same as (values). */
        GC_WB(cont, result, (vis_pair(args) && vis_nil(vcdr(args))) ? vcar(args) : make_values_from_list(args));
        __asm__ volatile("" ::: "memory");
        ctl_check("continuation call");
        if (ctl_unwind_above(cont)) {
            /* An after thunk was left out, so the jump would deliver the value
             * as if every one had run. The handler hears of that instead,
             * the way a raise does (#597, #598). */
            vm_note_overflow();
            raise_unwind(make_error(V_FALSE, EC_STACK_OVERFLOW,
                                    "continuation: call stack overflow, after thunks skipped"));
        }
        longjmp(*(jmp_buf *)cont->jmpbuf, 1);
    }
    if (vis_param(proc)) {
        Parameter *p = as_param(proc);
        /* A binding made by parameterize on this thread wins over the
         * default (#504). Setting changes the binding if there is one. */
        val_t b = vm_param_binding(proc);
        /* The standard-port parameters read the PORT_STD* global when nothing
         * binds them (#797). */
        val_t *port_global = port_param_global(p->hdr.flags);
        if (vis_nil(args)) return vis_pair(b) ? vcdr(b) : port_global ? *port_global : p->init;
        val_t newval = vcar(args);
        if (!vis_false(p->converter)) newval = apply(p->converter, make_pair(newval, V_NIL));
        if (vis_pair(b)) gc_wb_slot(&as_pair(b)->cdr, newval);
        else if (port_global) *port_global = newval;
        else gc_wb_slot(&p->init, newval);
        return V_VOID;
    }
    if (vis_traced(proc)) {
        Traced *t = as_traced(proc);
        const char *nm = vis_symbol(t->name) ? as_sym(t->name)->data : "?";
        port_write_string(PORT_STDERR, "[trace] --> (", 13);
        port_write_string(PORT_STDERR, nm, (uint32_t)strlen(nm));
        for (val_t a = args; vis_pair(a); a = vcdr(a)) {
            port_write_char(PORT_STDERR, ' ');
            scm_write_shared(vcar(a), PORT_STDERR);
        }
        port_write_string(PORT_STDERR, ")\n", 2);
        val_t result = apply(t->proc, args);
        port_write_string(PORT_STDERR, "[trace] <-- ", 12);
        port_write_string(PORT_STDERR, nm, (uint32_t)strlen(nm));
        port_write_string(PORT_STDERR, " = ", 3);
        scm_write_shared(result, PORT_STDERR);
        port_write_char(PORT_STDERR, '\n');
        return result;
    }
    if (vis_symfn(proc)) {
        int n = list_length(args);
        val_t stack_arr[64];
        val_t *arr = args_to_arr(args, n, stack_arr, 64);
        return sx_make_apply(proc, n, arr);
    }
    /* Issue #289: a lambda created inside JIT-compiled code is a
     * T_JITCLOSURE. apply_arr already calls those; this list-argument
     * entry point (used by map, for-each, apply and the work pool) had no
     * case for them and raised "not a procedure". */
    if (vis_jitclosure(proc)) {
        int n = list_length(args);
        val_t stack_arr[64];
        val_t *arr = args_to_arr(args, n, stack_arr, 64);
        return apply_arr(proc, n, arr);
    }
    scm_raise_code(EC_NOT_A_PROCEDURE, "apply: not a procedure");
}

/* ── Tiered JIT ──────────────────────────────────────────────────────── */

extern val_t scm_cons(val_t, val_t);

/* After this many calls, a BcClosure is compiled to native code. */
#define JIT_THRESHOLD 50

/* Max C-stack depth for JIT→JIT calls.  Once exceeded, apply_arr falls
 * back to the bytecode interpreter which uses O(1) C-stack via OP_TAIL_CALL.
 * This prevents stack overflow for deeply-recursive functions that hit the
 * JIT threshold before the recursion unwinds. */
#define JIT_CALL_DEPTH_LIMIT 512
CURRY_THREAD_LOCAL int g_jit_call_depth = 0;

/* C-linkage wrappers for jit.cpp — avoids C++ TLS wrapper ABI mismatch. */
void jit_depth_push(void) { g_jit_call_depth++; }
void jit_depth_pop(void)  { g_jit_call_depth--; }

/* Used by every exception-unwind path to keep g_jit_call_depth from leaking
 * across a caught exception raised from inside a JIT-to-JIT call chain —
 * see ExnHandler.saved_jit_depth in eval.h. */
int  jit_depth_save(void)        { return g_jit_call_depth; }
void jit_depth_restore(int saved) { g_jit_call_depth = saved; }

/* ---- Shared C-stack-depth guard (issue #125) ----
 *
 * Originally eval()'s own private mechanism (eval.c) to detect an
 * approaching real C-stack overflow from unbounded non-tail recursion
 * through the tree-walker -- goto-tail iterations don't grow the C
 * stack and never reach this check at all; only genuine recursive
 * C-level re-entry does. Without it, that recursion SIGSEGVs the whole
 * process once the OS stack is exhausted, unlike the bytecode VM's own
 * compiled path, which has an explicit, catchable frame-count guard
 * (vm.c, "call stack overflow (max N frames)").
 *
 * Extracted here, and made a single shared instance rather than one
 * private copy per subsystem, when ir_emit.c's own C-level recursion
 * (ir_emit <-> ir_emit_inline_call, unbounded by a flat let* / letrec*
 * chain of local bindings -- see issue #125) turned out to have the
 * identical gap: eval() and ir_emit() run on the SAME thread and
 * consume the SAME physical C stack, so there is exactly one real
 * "how close to the top" answer regardless of which caller asks --
 * duplicating the thread-local base/limit state per subsystem would
 * just be two answers to the same question, computed twice. */
static CURRY_THREAD_LOCAL void   *c_stack_base  = NULL;
static CURRY_THREAD_LOCAL size_t  c_stack_limit = 0;

/* Real per-thread stack size, queried once and cached alongside
 * c_stack_base. A fixed byte budget here (e.g. "assume ~8MB, leave 1MB
 * headroom") was found by independent security review to be unsafe:
 * curry's own parallel map/reduce/for-each worker pool (src/workpool.c)
 * spawns threads with a NULL pthread_attr_t, i.e. the platform default
 * stack size -- 512KB on macOS at the time -- so a hardcoded 7MB threshold never
 * fires there and the real stack still exhausts and crashes first,
 * exactly as before this guard existed. Querying the actual size makes
 * the guard correct on any thread, whatever its real stack turns out to
 * be, instead of assuming every thread matches curry's own actor
 * convention (actors.c does explicitly request 8MB; workpool.c and an
 * externally-lowered main-thread ulimit do not). */
/* Clamp to a plausible ceiling: independent security review found that
 * `ulimit -s unlimited` (a real, common setting -- e.g. the default for
 * services on several Linux distros) makes pthread_getattr_np/
 * pthread_attr_getstack report a synthetic ~93TB stack size on Linux
 * (observed on Ubuntu 24.04 arm64), which would push c_stack_limit out
 * past any depth of recursion actually reachable before a real SIGSEGV
 * -- silently disabling this guard exactly on the systems where an
 * unbounded stack makes a runaway recursion most dangerous to run
 * unguarded. 512MB is comfortably above every real thread-stack size
 * curry itself ever requests (actors: 8MB, workpool: platform default,
 * typically 512KB-8MB) while still being a hard ceiling no legitimate
 * query should exceed. */
#define STACK_SIZE_CEILING (512u * 1024u * 1024u)

static size_t query_thread_stack_size(void) {
#if defined(__APPLE__)
    size_t size = pthread_get_stacksize_np(pthread_self());
#else
    size_t size = 8u * 1024u * 1024u; /* conservative fallback if the query itself fails */
    pthread_attr_t attr;
    if (pthread_getattr_np(pthread_self(), &attr) == 0) {
        void *addr;
        if (pthread_attr_getstack(&attr, &addr, &size) != 0)
            size = 8u * 1024u * 1024u;
        pthread_attr_destroy(&attr);
    }
#endif
    if (size > STACK_SIZE_CEILING) size = STACK_SIZE_CEILING;
    return size;
}

/* True when this thread's C stack is used past the guard's limit: the
 * test check_c_stack_depth raises on, for callers that report failure by
 * a return value instead (the .scc reader). */
bool c_stack_exhausted(void) {
    if (__builtin_expect(!c_stack_base, 0)) {
        void *base = gc_stack_base();
        /* gc_stack_base can fail (returns NULL) on a platform
         * Boehm GC doesn't support this query on -- independent security
         * review found the unchecked case left the base indeterminate,
         * which corrupts the "used" computation below into either a huge
         * bogus value (spurious stack-overflow raised on every single
         * eval/compile on this thread from then on, since c_stack_base is
         * cached) or silently disables the guard. Fall back to this
         * frame's own address as the base on failure: an underestimate of
         * the true base (stack grows down from something higher), so
         * "used" is an overestimate -- the guard fires somewhat earlier
         * than ideal instead of not at all, the safe direction to err. */
        c_stack_base = base ? base : (void *)&base;
        size_t stack_size = query_thread_stack_size();
        /* Reserve 1/8 of the real stack (min 64KB) for whatever C stack
         * the raise/longjmp unwind path itself still needs once
         * triggered -- scales down with small stacks (e.g. a 512KB
         * thread) instead of a fixed byte count that could exceed the
         * whole stack on a small thread. */
        size_t margin = stack_size / 8;
        if (margin < 64u * 1024u) margin = 64u * 1024u;
        c_stack_limit = stack_size > margin ? stack_size - margin : stack_size / 2;
        c_stack_extra = stack_size > margin ? margin / 2 : 0;
    }
    char stack_probe;
    size_t used = (size_t)((uintptr_t)c_stack_base - (uintptr_t)&stack_probe);
    size_t limit = c_stack_limit;
    if (ctl_relax_from && (uintptr_t)&stack_probe <= ctl_relax_from) limit += c_stack_extra;
    return used > limit;
}

/* `context` names the caller for the raised error message (e.g. "eval",
 * "compile") -- purely diagnostic, no behavioral difference. */
void check_c_stack_depth(const char *context) {
    if (__builtin_expect(c_stack_exhausted(), 0)) {
        vm_note_overflow();
        spin_release_held();    /* raised from inside a table or port section (#452) */
        scm_raise_code(EC_STACK_OVERFLOW, "%s: call stack overflow", context);
    }
}

/* ---- Arithmetic-fast-path deopt (issue #118) ----
 *
 * codegen.cpp's ARITH2/ARITH1 tables open-code +, -, *, /, <, sqrt, etc.
 * as direct C-helper calls, assuming those names are never redefined --
 * cheaper than a real global-variable lookup + generic call on every
 * arithmetic operation, but wrong if a program later does
 * (define (+ a b) ...) or (set! + ...). Rather than pay a per-call
 * runtime guard to check this on every arithmetic operation (which
 * would erase most of the fast path's benefit) or track precisely which
 * already-JIT-compiled closures assumed which specific operator names
 * (a much larger undertaking), this uses one global, permanent, one-way
 * flag: the instant ANY watched arithmetic name is redefined away from
 * its original builtin value, ALL arithmetic fast-pathing -- for every
 * closure, whether or not it uses the redefined name specifically --
 * stops forever. This is coarse (an unrelated closure loses a
 * performance optimization it never needed to lose) but simple and
 * definitely correct, matching the expectation that redefining core
 * arithmetic operators at runtime is vanishingly rare in practice.
 *
 * Two consumers:
 *   - Every already-JIT-compiled closure's native-fast-call dispatch
 *     (apply_arr below, and the OP_CALL/OP_TAIL_CALL-family inline fast
 *     paths in vm.c) checks jit_arith_tainted() before ever invoking a
 *     closure's compiled native code -- this is the actual "deopt": a
 *     closure whose native code still contains a now-stale direct call
 *     to num_add (baked in at compile time, impossible to patch in
 *     place) simply stops being reachable through the fast dispatch and
 *     falls through to the bytecode interpreter instead, which always
 *     reads GLOBAL_ENV's CURRENT binding correctly. No need to reset
 *     the closure's jit_val to force recompilation: since the taint is
 *     permanent, there would be nothing to gain from ever recompiling
 *     it, so it's simply never called through the native path again.
 *   - codegen.cpp checks jit_arith_tainted() before consulting ARITH2/
 *     ARITH1 at all, so any closure compiled (or recompiled) after the
 *     taint occurred never takes the fast path in the first place. */
#ifdef BUILD_LLVM
/* Plain int, NOT _Atomic-qualified: __atomic_load_n/__atomic_store_n are
 * GCC/Clang's low-level intrinsics, which operate directly on an
 * ordinary variable's address -- they reject a C11 _Atomic-qualified
 * type outright (that qualifier is for the separate stdatomic.h
 * atomic_load/atomic_store function-style API instead). Matches every
 * other atomic variable already in this file (cl->jit_val in BcClosure,
 * ch->jit_calls in Chunk), all plain-typed. */
static int g_jit_arith_snapshot_ready = 0;
static int g_jit_arith_tainted        = 0;

/* Every name ARITH2/ARITH1 (src/llvm/codegen.cpp) open-codes. Kept in
 * sync by hand -- small, stable list, not worth a shared header just
 * for this. */
static const char *const JIT_ARITH_WATCHED_NAMES[] = {
    "+", "-", "*", "/", "<", ">", "<=", ">=", "=",
    "inexact", "exact->inexact", "log", "exp", "sqrt",
    "sin", "cos", "abs", "floor", "ceiling", "truncate", "round",
    /* the bytecode backend (bcjit.cpp) inlines these as well */
    "car", "cdr", "null?", "pair?", "cons",
};
#define JIT_ARITH_WATCHED_COUNT \
    (sizeof(JIT_ARITH_WATCHED_NAMES) / sizeof(JIT_ARITH_WATCHED_NAMES[0]))

static val_t g_jit_arith_watched_syms[JIT_ARITH_WATCHED_COUNT];
static val_t g_jit_arith_originals[JIT_ARITH_WATCHED_COUNT];
#endif

/* Called once, at the very end of builtins_register() (builtins.c) --
 * every watched name is guaranteed bound to its real builtin by then.
 * Snapshotting here, rather than treating "unset" as "never redefined",
 * means the registration writes builtins_register() itself performs
 * are never mistaken for a user redefinition. */
void jit_arith_snapshot_init(void) {
#ifdef BUILD_LLVM
    for (size_t i = 0; i < JIT_ARITH_WATCHED_COUNT; i++) {
        val_t sym = sym_intern_cstr(JIT_ARITH_WATCHED_NAMES[i]);
        g_jit_arith_watched_syms[i] = sym;
        g_jit_arith_originals[i]    = env_lookup_or_false(GLOBAL_ENV, sym);
    }
    __atomic_store_n(&g_jit_arith_snapshot_ready, true, __ATOMIC_RELEASE);
#endif
}

void jit_maybe_taint_global_arith(val_t sym, val_t new_val) {
#ifdef BUILD_LLVM
    if (__atomic_load_n(&g_jit_arith_tainted, __ATOMIC_RELAXED)) return;
    if (!__atomic_load_n(&g_jit_arith_snapshot_ready, __ATOMIC_ACQUIRE)) return;
    for (size_t i = 0; i < JIT_ARITH_WATCHED_COUNT; i++) {
        if (g_jit_arith_watched_syms[i] == sym) {
            if (new_val != g_jit_arith_originals[i])
                __atomic_store_n(&g_jit_arith_tainted, true, __ATOMIC_RELEASE);
            return;
        }
    }
#else
    (void)sym; (void)new_val;
#endif
}

bool jit_arith_tainted(void) {
#ifdef BUILD_LLVM
    return __atomic_load_n(&g_jit_arith_tainted, __ATOMIC_ACQUIRE);
#else
    return false;
#endif
}

#ifdef BUILD_LLVM
/* ── JIT configuration and reporting ─────────────────────────────────────
 *
 * CURRY_JIT=on     (default) compile a closure after JIT_THRESHOLD calls
 * CURRY_JIT=off    never compile; jit-compile! does nothing
 * CURRY_JIT=force  compile on the first call (for testing: every closure
 *                  the JIT accepts runs as native code from the start)
 *
 * CURRY_JIT_LOG=1  print a summary to stderr at exit: chunks compiled, and
 *                  chunks refused, by reason
 * CURRY_JIT_LOG=2  also print one line per chunk when it is compiled or
 *                  refused
 *
 * The JIT translates the chunk's bytecode (src/llvm/bcjit.cpp); see
 * docs/archive/jit-bytecode-translator-plan-2026-11-15.md. There used to
 * be a second backend that compiled hot closures from their source form
 * (CURRY_JIT_BACKEND=source); it is gone, with src/llvm/codegen.cpp.
 *
 * A refusal is recorded once per chunk in Chunk::jit_refusal (the first
 * reason wins) and can be read with (jit-refusal-reason proc). */
enum { JIT_MODE_ON = 0, JIT_MODE_OFF, JIT_MODE_FORCE };

typedef enum {
    JR_NONE = 0,
    JR_DISABLED,
    JR_CODEGEN,
    JR_COUNT
} JitRefusal;

static const char *const jit_refusal_text[JR_COUNT] = {
    [JR_NONE]        = "",
    [JR_DISABLED]    = "JIT disabled (CURRY_JIT=off)",
    [JR_CODEGEN]     = "code generator refused the procedure",
};

static int            g_jit_mode = JIT_MODE_ON;
static int            g_jit_log  = 0;
static pthread_once_t g_jit_config_once = PTHREAD_ONCE_INIT;
static uint32_t       g_jit_n_compiled;
static uint32_t       g_jit_n_refused[JR_COUNT];

static void jit_report_atexit(void) {
    uint32_t refused = 0;
    for (int i = 1; i < JR_COUNT; i++)
        refused += __atomic_load_n(&g_jit_n_refused[i], __ATOMIC_RELAXED);
    fprintf(stderr, "[jit] %u chunks compiled, %u refused\n",
            __atomic_load_n(&g_jit_n_compiled, __ATOMIC_RELAXED), refused);
    for (int i = 1; i < JR_COUNT; i++) {
        uint32_t n = __atomic_load_n(&g_jit_n_refused[i], __ATOMIC_RELAXED);
        if (n) fprintf(stderr, "[jit]   %6u  %s\n", n, jit_refusal_text[i]);
    }
}

static void jit_config_init(void) {
    const char *m = getenv("CURRY_JIT");
    if (m && strcmp(m, "off") == 0)        g_jit_mode = JIT_MODE_OFF;
    else if (m && strcmp(m, "force") == 0) g_jit_mode = JIT_MODE_FORCE;
    else if (m && *m && strcmp(m, "on") != 0)
        fprintf(stderr, "[jit] CURRY_JIT=%s not understood (use on, off or force); using on\n", m);
    const char *b = getenv("CURRY_JIT_BACKEND");
    if (b && *b && strcmp(b, "bytecode") != 0)
        fprintf(stderr, "[jit] CURRY_JIT_BACKEND=%s: only the bytecode backend exists now; using it\n", b);
    const char *l = getenv("CURRY_JIT_LOG");
    if (l && *l) g_jit_log = (l[0] == '2') ? 2 : (l[0] == '0') ? 0 : 1;
    if (g_jit_log >= 1) atexit(jit_report_atexit);
}

static inline void jit_config(void) { pthread_once(&g_jit_config_once, jit_config_init); }

/* Print one CURRY_JIT_LOG=2 line. Procedure names and code-generator
 * messages come from the program being run and can hold any bytes, so
 * control characters (newlines, terminal escapes) are replaced: one event
 * is always exactly one line. */
static void jit_log_line(const char *what, const Chunk *ch, const char *detail) {
    char line[512];
    snprintf(line, sizeof line, "[jit] %s %s%s%s", what,
             ch->name ? ch->name : "#<procedure>",
             detail ? ": " : "", detail ? detail : "");
    for (char *p = line; *p; p++)
        if ((unsigned char)*p < 0x20 || *p == 0x7f) *p = '?';
    fprintf(stderr, "%s\n", line);
}

bool jit_disabled(void) {
    jit_config();
    return g_jit_mode == JIT_MODE_OFF;
}

/* Why this closure may not be handed to the code generator at all, or
 * JR_NONE. The one place these conditions are written down: maybe_jit_bcc,
 * jit-compile!, curry-jit-call and jit-refusal-reason all ask here. The
 * translator needs no other refusal: it does not read the source form, it
 * uses the chunk's own target_env and the closure's own upvalues, and macros
 * are already expanded. What it cannot translate it refuses itself
 * (JR_CODEGEN). */
static JitRefusal jit_gate(const BcClosure *cl) {
    (void)cl;
    jit_config();
    return g_jit_mode == JIT_MODE_OFF ? JR_DISABLED : JR_NONE;
}

/* Record why `ch` was refused (once; the first reason wins), count it, and
 * log it at CURRY_JIT_LOG=2. `detail`, when given, is the code generator's
 * own message and is stored instead of the generic text. */
static void jit_note_refusal(Chunk *ch, JitRefusal why, const char *detail) {
    /* Not a property of the chunk, and it would be one line per chunk. */
    if (why == JR_DISABLED) return;
    /* Already recorded: the usual case for a chunk with many closures, so
     * skip the copy and the compare-and-swap on the shared Chunk. */
    if (__atomic_load_n(&ch->jit_refusal, __ATOMIC_ACQUIRE)) return;
    const char *text = jit_refusal_text[why];
    if (detail && *detail) {
        size_t n = strlen(detail) + 1;
        char *copy = (char *)gc_alloc_atomic(n);
        memcpy(copy, detail, n);
        text = copy;
    }
    const char *expected = NULL;
    if (!__atomic_compare_exchange_n(&ch->jit_refusal, &expected, text,
                                     /*weak=*/false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return;
    __atomic_fetch_add(&g_jit_n_refused[why], 1u, __ATOMIC_RELAXED);
    if (g_jit_log >= 2)
        jit_log_line("refused", ch, text);
}

/* Issue #288: the JIT code for a chunk, compiled at most once and shared by
 * every closure of that chunk (callers only pass chunks whose closures have
 * no upvalues, so the code is the same for all of them). Returns the
 * T_JITCLOSURE, or V_FALSE if the chunk is being compiled by another thread
 * right now or cannot be compiled. */
static val_t jit_chunk_code(Chunk *ch) {
    val_t shared = __atomic_load_n(&ch->jit_shared, __ATOMIC_ACQUIRE);
    if (shared != 0) return shared;      /* compiled, or V_FALSE */
    val_t expected = 0;
    if (!__atomic_compare_exchange_n(&ch->jit_shared, &expected, V_FALSE,
                                     /*weak=*/false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return expected;                 /* another thread got there first */
    char err[256];
    val_t compiled = curry_llvm_jit_compile_chunk(ch, err, sizeof err);
    if (!vis_jitclosure(compiled)) {     /* stays V_FALSE */
        jit_note_refusal(ch, JR_CODEGEN, err);
        return V_FALSE;
    }
    __atomic_store_n(&ch->jit_shared, compiled, __ATOMIC_RELEASE);
    __atomic_fetch_add(&g_jit_n_compiled, 1u, __ATOMIC_RELAXED);
    if (g_jit_log >= 2)
        jit_log_line("compiled", ch, NULL);
    return compiled;
}

/* Compile `cl` now if the JIT accepts it (jit-compile!, curry-jit-call). */
void jit_compile_closure_now(BcClosure *cl) {
    JitRefusal why = jit_gate(cl);
    if (why != JR_NONE) { jit_note_refusal(cl->chunk, why, NULL); return; }
    val_t compiled = jit_chunk_code(cl->chunk);
    if (vis_jitclosure(compiled))
        __atomic_store_n(&cl->jit_val, compiled, __ATOMIC_RELEASE);
}

/* True if `cl` has native code: its own, or the chunk's shared code that it
 * adopts on its next call. Call sites still run bytecode while the debugger
 * or the profiler is active, and after the arithmetic taint (#118). */
bool jit_closure_compiled(const BcClosure *cl) {
    if (vis_jitclosure(__atomic_load_n(&cl->jit_val, __ATOMIC_ACQUIRE))) return true;
    return jit_gate(cl) == JR_NONE &&
           vis_jitclosure(__atomic_load_n(&cl->chunk->jit_shared, __ATOMIC_ACQUIRE));
}

/* Why `cl` is not, and will not be, JIT-compiled; NULL if it is compiled or
 * has simply not been tried yet. */
const char *jit_closure_refusal(const BcClosure *cl) {
    if (jit_closure_compiled(cl)) return NULL;
    JitRefusal why = jit_gate(cl);
    if (why != JR_NONE) return jit_refusal_text[why];
    return __atomic_load_n(&cl->chunk->jit_refusal, __ATOMIC_ACQUIRE);
}
#endif

/* A closure made after its chunk was compiled starts with no native code of
 * its own. Give it the chunk's now, so that its first call is native: a
 * closure made in a loop is often called only once. Compiling is left to
 * maybe_jit_bcc; this only adopts code that exists. */
void jit_adopt_shared(BcClosure *cl) {
#ifdef BUILD_LLVM
    if (__atomic_load_n(&cl->jit_val, __ATOMIC_ACQUIRE) != V_VOID) return;
    val_t shared = __atomic_load_n(&cl->chunk->jit_shared, __ATOMIC_ACQUIRE);
    if (vis_jitclosure(shared) && jit_gate(cl) == JR_NONE)
        __atomic_store_n(&cl->jit_val, shared, __ATOMIC_RELEASE);
#else
    (void)cl;
#endif
}

/* Called from vm.c (OP_CALL / OP_TAIL_CALL inline) and apply_arr below. */
void maybe_jit_bcc(BcClosure *cl) {
#ifdef BUILD_LLVM
    if (__atomic_load_n(&cl->jit_val, __ATOMIC_ACQUIRE) != V_VOID) return;
    /* Refused before the code generator is even asked (see jit_gate). The
     * answer depends only on the chunk and the closure's upvalue count,
     * neither of which changes, so remember it in jit_val. */
    JitRefusal why = jit_gate(cl);
    if (why != JR_NONE) {
        jit_note_refusal(cl->chunk, why, NULL);
        __atomic_store_n(&cl->jit_val, V_FALSE, __ATOMIC_RELEASE);
        return;
    }
    /* Issue #288: reuse the code already compiled for this chunk instead of
     * compiling it again for every new closure instance. */
    Chunk *ch = cl->chunk;
    val_t shared = __atomic_load_n(&ch->jit_shared, __ATOMIC_ACQUIRE);
    if (vis_jitclosure(shared)) {
        __atomic_store_n(&cl->jit_val, shared, __ATOMIC_RELEASE);
        return;
    }
    if (shared == V_FALSE) return;   /* being compiled, or not compilable */
    uint32_t threshold = (g_jit_mode == JIT_MODE_FORCE) ? 1u : JIT_THRESHOLD;
    if (__atomic_fetch_add(&ch->jit_calls, 1u, __ATOMIC_RELAXED) + 1 < threshold) return;
    /* Only one thread compiles a chunk; the others stay on bytecode until
     * the result is stored, and nobody retries a chunk that failed. */
    val_t compiled = jit_chunk_code(ch);
    if (vis_jitclosure(compiled))
        __atomic_store_n(&cl->jit_val, compiled, __ATOMIC_RELEASE);
#else
    (void)cl;
#endif
}

val_t apply_arr(val_t proc, int argc, val_t *argv) {
    if (vis_bcclosure(proc)) {
        BcClosure *cl = as_bcclosure(proc);

        /* Tiered JIT: redirect to native code once compiled.
         * Depth guard prevents C-stack overflow for deeply-recursive functions:
         * beyond JIT_CALL_DEPTH_LIMIT we fall through to the bytecode
         * interpreter which reuses its frame via OP_TAIL_CALL (O(1) C-stack). */
        jit_adopt_shared(cl);   /* a new closure of a compiled chunk runs its code at once */
        if (vis_jitclosure(cl->jit_val) && g_jit_call_depth < JIT_CALL_DEPTH_LIMIT && !jit_arith_tainted()
            && curry_profiling_level == 0) {
            vm_check_arity(cl, argc);
            return jit_invoke(cl, argc, argv);
        }
        maybe_jit_bcc(cl);
        val_t *saved_sp = vm->sp;
        vm_push(proc);
        for (int i = 0; i < argc; i++) vm_push(argv[i]);
        val_t result = vm_run(cl, argc);
        vm->sp = saved_sp;
        return result;
    }
    if (vis_jitclosure(proc)) {
        JitClosure *jc = as_jitclos(proc);
        /* Code translated from bytecode needs its BcClosure as third
         * argument; it is only ever reached through jit_invoke. */
        if (jc->hdr.flags & JITC_BYTECODE)
            scm_raise_code(EC_NOT_A_PROCEDURE, "apply: not a procedure");
        typedef uint64_t (*jit_fn_t)(int32_t, uint64_t *, uint64_t *);
        val_t r = (val_t)((jit_fn_t)gc_reveal_pointer(jc->fn))((int32_t)argc,
                                                                (uint64_t *)argv,
                                                                (uint64_t *)jc->caps);
        return r;
    }
    if (vis_symfn(proc)) return sx_make_apply(proc, argc, argv);
    if (vis_prim(proc)) {
        Primitive *prim = as_prim(proc);
        if (prim->min_args >= 0 && argc < prim->min_args)
            scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "%s: too few arguments (got %d, need %d)",
                      prim->name, argc, prim->min_args);
        if (prim->max_args >= 0 && argc > prim->max_args)
            scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS, "%s: too many arguments (got %d, max %d)",
                      prim->name, argc, prim->max_args);
        if (curry_profiling_level >= 3 && prim->name)
            profiling_record_call(sym_intern_cstr(prim->name));
        val_t r = prim->fn(argc, argv, prim->ud);
        return r;
    }
    if (vis_traced(proc)) {
        val_t args = V_NIL;
        for (int i = argc - 1; i >= 0; i--) args = make_pair(argv[i], args);
        return apply(proc, args);
    }
    /* cont, param, error — rare paths, build list */
    val_t args = V_NIL;
    for (int i = argc - 1; i >= 0; i--)
        args = make_pair(argv[i], args);
    return apply(proc, args);
}


/* Boxes argc >= 2 values into a T_VALUES object -- see eval.h's own
 * comment on the shared declaration. Mirrors prim_values' allocation
 * exactly (src/builtins.c), just with argc pre-validated by callers. */
val_t make_values_from_arr(int argc, val_t *arr) {
    Values *mv = (Values *)gc_alloc(sizeof(Values) + (size_t)argc * sizeof(val_t));
    mv->hdr.type = T_VALUES; mv->hdr.flags = 0; mv->count = (uint32_t)argc;
    for (int i = 0; i < argc; i++) mv->vals[i] = arr[i];
    return vptr(mv);
}

val_t make_values_from_list(val_t lst) {
    /* #892: a proper list, and the second walk bounded by the count: a
     * list that grew in between was written past the object. */
    int n = scm_list_length(lst);
    if (n < 0) scm_raise_code(EC_WRONG_TYPE_ARGUMENT, "values: not a proper list");
    Values *mv = (Values *)gc_alloc(sizeof(Values) + (size_t)n * sizeof(val_t));
    mv->hdr.type = T_VALUES; mv->hdr.flags = 0;
    int i = 0;
    for (val_t p = lst; vis_pair(p) && i < n; p = vcdr(p)) mv->vals[i++] = vcar(p);
    mv->count = (uint32_t)i;   /* fewer if it shrank */
    return vptr(mv);
}

/* ---- Load file ----
 *
 * A relative `path` (no leading '/') resolves against the directory of
 * whichever file is currently being loaded -- not the process's current
 * working directory -- via a small stack of directories, so a chain of
 * nested (include ...)/(load ...) calls (e.g. a define-library's own
 * (include "helper.scm") declaration, itself reached while loading some
 * other .sld from a directory that isn't the process's cwd) resolves
 * relative to the file that named it, the same way #include/require/
 * import typically works in other languages. Previously every load
 * resolved relative to cwd unconditionally, which meant a library whose
 * own directory wasn't the cwd could never portably (include ...) a
 * sibling file -- found while testing a multi-file SRFI-279 port that
 * follows exactly that layout.
 *
 * Mark/release, not push/pop: load_dir_mark() snapshots the current
 * depth; load_dir_release(mark) pops everything back down to it. This
 * (rather than a single paired push+pop per call) is what makes the API
 * safe under both of the ways a single push/pop pairing broke:
 *   - Exception unwind: if eval() below raises, a plain "push then pop
 *     after the loop" leaves the pushed entry (and any it nested)
 *     permanently on the stack -- not just a leak, but stale state that
 *     then corrupts a *later, unrelated* load's path resolution if the
 *     exception is caught (guard/with-exception-handler) and execution
 *     continues in the same process. scm_load and load_scheme_module
 *     both now release back to their entry mark from inside SCM_PROTECT's
 *     exception path before re-raising, the same pattern
 *     call-with-precision (builtins.c) uses to restore tl_mpfr_prec.
 *   - Stack overflow desync: load_push_dir silently no-ops past
 *     MAX_LOAD_DEPTH (pathological nesting) without incrementing
 *     load_dir_depth -- a fixed push/pop pairing would then have its
 *     matching "pop" fire anyway, freeing/popping the *outer*, still-
 *     active frame one level early. Releasing to a saved mark is
 *     self-correcting: a skipped push never advanced load_dir_depth
 *     past the mark, so releasing to that mark is a correct no-op for
 *     it regardless.
 *
 * load_scheme_module (modules.c) uses the same mark/release around its
 * own read/eval loop for .sld/.scm module files, since that's a second,
 * independent file-reading loop (not implemented in terms of scm_load)
 * that (include ...) declarations inside a define-library can be
 * reached from. main.c's positional-script-argument path marks/releases
 * around running the script itself, so a top-level script's own
 * (load "relative/path.scm") resolves against the script's directory
 * too, not just files reached via -l/(include ...)/module loading.
 */

/* CURRY_THREAD_LOCAL, matching the control records/current_wind/g_jit_call_depth
 * above -- curry's actor system runs each actor in its own detached
 * POSIX thread (src/actors.c), any of which can call scm_load/
 * load_scheme_module concurrently. A plain (non-thread-local) static
 * stack here is a real cross-thread data race and worse -- verified via
 * ThreadSanitizer: load_dir_release()'s free() on a stack slot races
 * against a concurrent read of that same slot in another thread's
 * scm_load(), a genuine use-after-free of the dir_of()-allocated
 * buffer, not just a lost-update. "What directory am I currently
 * loading relative to" is inherently per-thread call-stack context
 * anyway, the same way the handler records are. */
#define MAX_LOAD_DEPTH 64
static CURRY_THREAD_LOCAL char *load_dir_stack[MAX_LOAD_DEPTH];
static CURRY_THREAD_LOCAL int   load_dir_depth = 0;

static char *dir_of(const char *path) {
    const char *slash = strrchr(path, '/');
    if (!slash) return NULL; /* no directory component -- caller's cwd-relative open already matches */
    size_t len = (size_t)(slash - path);
    char *dir = malloc(len + 1);
    memcpy(dir, path, len);
    dir[len] = '\0';
    return dir;
}

void load_push_dir(const char *path) {
    /* Pathological nesting (64+ deep): stop tracking rather than
     * overflow the array. load_dir_depth stops advancing, so relative-
     * path resolution beyond this point keeps resolving against the
     * last successfully-tracked directory (not truly cwd-relative)
     * until the stack unwinds back under the cap -- verified this
     * degrades to a clean "file not found" for a load whose real
     * parent is beyond the cap, not a crash or wrong-file open. */
    if (load_dir_depth >= MAX_LOAD_DEPTH) return;
    load_dir_stack[load_dir_depth++] = dir_of(path);
}

/* A freshly-spawned actor thread otherwise starts with an *empty*
 * load_dir_stack (that's the whole point of it being CURRY_THREAD_LOCAL --
 * no cross-thread sharing) -- so an actor's own (load "relative.scm")
 * would silently fall back to cwd instead of inheriting whatever
 * directory context the thread that spawned it was in. Confirmed by
 * testing: 20 actors each doing (load "dirA-or-dirB/inner.scm") pass
 * reliably when the process's cwd happens to equal the spawning
 * script's own directory (an easy coincidence to test under without
 * noticing), and fail every single time once cwd differs -- e.g. when
 * ctest runs a script from the build directory rather than the
 * script's own directory, exactly the scenario this whole feature
 * exists to make work correctly.
 *
 * actor_spawn (actors.c) calls load_dir_snapshot() on the *spawning*
 * thread (where the correct context still lives) and stashes the result
 * in ActorStart; actor_thread (running on the new thread) calls
 * load_dir_adopt_snapshot() once at startup, before running the actor's
 * body, to seed its own thread-local stack from it. */
char **load_dir_snapshot(int *out_count) {
    if (load_dir_depth == 0) { *out_count = 0; return NULL; }
    char **snap = malloc((size_t)load_dir_depth * sizeof(char *));
    for (int i = 0; i < load_dir_depth; i++)
        snap[i] = load_dir_stack[i] ? strdup(load_dir_stack[i]) : NULL;
    *out_count = load_dir_depth;
    return snap;
}

void load_dir_adopt_snapshot(char **snap, int count) {
    int n = count < MAX_LOAD_DEPTH ? count : MAX_LOAD_DEPTH;
    for (int i = 0; i < n; i++) load_dir_stack[i] = snap[i];
    load_dir_depth = n;
    /* Only reachable if the source thread's own stack was somehow deeper
     * than MAX_LOAD_DEPTH, which load_push_dir never lets happen -- kept
     * as a defensive leak-avoider, not an expected path. */
    for (int i = n; i < count; i++) free(snap[i]);
    free(snap);
}

int load_dir_mark(void) { return load_dir_depth; }

void load_dir_release(int mark) {
    while (load_dir_depth > mark) {
        load_dir_depth--;
        free(load_dir_stack[load_dir_depth]);
        load_dir_stack[load_dir_depth] = NULL;
    }
}

void load_cleanup(void *arg) {
    LoadCleanup *lc = arg;
    load_dir_release(lc->mark);
    port_close(lc->port);
}

val_t scm_load(const char *path, val_t env) {
    char resolved[4096];
    if (path[0] != '/' && load_dir_depth > 0 && load_dir_stack[load_dir_depth - 1]) {
        snprintf(resolved, sizeof(resolved), "%s/%s", load_dir_stack[load_dir_depth - 1], path);
        path = resolved;
    }

    val_t port = port_open_file(path, PORT_INPUT);
    if (vis_false(port))
        scm_raise(V_FALSE, "load: cannot open file: %s", path);
    scc_note_dep(NULL, path, fileno(as_port(port)->u.fp));   /* #859: its macros reach the caller's code */

    LoadCleanup lc = { load_dir_mark(), port };
    load_push_dir(path);
    val_t result = V_VOID;
    WindFrame *wf = wind_push_cleanup(load_cleanup, &lc);
    {
        val_t v;
        while (!vis_eof((v = scm_read_source(port)))) {
            result = vm_eval(v, env);   /* one form at a time: a macro defined by a form is used by the next */
        }
    }
    wind_pop_cleanup(wf);
    return result;
}

void scm_with_included_forms(const char *path, bool fold_case, IncludeFn fn, void *ud) {
    char resolved[4096];
    if (path[0] != '/' && load_dir_depth > 0 && load_dir_stack[load_dir_depth - 1]) {
        snprintf(resolved, sizeof(resolved), "%s/%s", load_dir_stack[load_dir_depth - 1], path);
        path = resolved;
    }
    val_t port = port_open_file(path, PORT_INPUT);
    if (vis_false(port))
        scm_raise(S_FILE_ERROR, "include: cannot open file: %s", path);
    if (fold_case) as_port(port)->flags |= PORT_FOLD_CASE;
    /* its forms are compiled into the caller's code: a dependency of the
     * program's and of a library's cache (#859) */
    scc_note_dep(NULL, path, fileno(as_port(port)->u.fp));

    LoadCleanup lc = { load_dir_mark(), port };
    load_push_dir(path);
    WindFrame *wf = wind_push_cleanup(load_cleanup, &lc);
    /* consed on in reverse and turned round, as the reader does for a list */
    val_t rev = V_NIL, v;
    while (!vis_eof((v = scm_read_source(port)))) rev = scm_cons(v, rev);
    val_t forms = V_NIL;
    for (; vis_pair(rev); rev = vcdr(rev)) forms = scm_cons(vcar(rev), forms);
    fn(ud, forms);
    wind_pop_cleanup(wf);
}

void eval_init(void) { lang_registry_init(); symbolic_init(); surreal_init(); }
