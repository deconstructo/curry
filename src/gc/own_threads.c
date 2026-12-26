/*
 * own_threads.c: registered threads, parking, safe points, and stopping
 * threads for a collection (design note section 5, with the fallback Scáth
 * chose on 2026-12-26): a thread stops itself at a safe point; a parked
 * thread is held parked and scanned from the state it saved; a thread that
 * does neither within GC_STOP_WAIT_NS is suspended, by thread_suspend on
 * macOS and by a signal on Linux, and scanned from where it is.
 */

#define _GNU_SOURCE              /* pthread_getattr_np */
#include "own.h"
#include "../interrupt.h"

#include <errno.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef __APPLE__
#include <mach/thread_act.h>
#else
#include <semaphore.h>
#endif

#undef pthread_create              /* gc_own.h's redirect; the real one here */

#define GC_STOP_WAIT_NS 1000000     /* 1 ms before the fallback */

pthread_mutex_t collect_lock = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t thread_lock  = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t heap_lock    = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t fin_lock     = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t roots_lock   = PTHREAD_MUTEX_INITIALIZER;

GcThread *gc_threads;
_Thread_local GcThread *gc_self;
_Thread_local GcRun *gc_own_runs;
_Atomic int gc_stop_flag;
GcThread *gc_collector;

static pthread_mutex_t stop_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  stop_cond  = PTHREAD_COND_INITIALIZER;
static pthread_key_t   self_key;

/* ── Stacks ─────────────────────────────────────────────────────────────── */

char *own_stack_base(void) {
#ifdef __APPLE__
    return (char *)pthread_get_stackaddr_np(pthread_self());
#else
    pthread_attr_t a;
    void *addr = NULL;
    size_t size = 0;
    if (pthread_getattr_np(pthread_self(), &a) != 0) return NULL;
    pthread_attr_getstack(&a, &addr, &size);
    pthread_attr_destroy(&a);
    return (char *)addr + size;
#endif
}

void *gc_stack_base(void) {
    return gc_self ? gc_self->stack_base : own_stack_base();
}

__attribute__((noinline)) char *own_frame_below(void) {
    char *p = (char *)__builtin_frame_address(0);
    __asm__ volatile("" : : "r"(p) : "memory");   /* stay a real call */
    return p;
}

/* ── Waiting for a collection to end ───────────────────────────────────── */

static void wait_for_collection_end(void) {
    pthread_mutex_lock(&stop_mutex);
    while (atomic_load(&gc_stop_flag)) pthread_cond_wait(&stop_cond, &stop_mutex);
    pthread_mutex_unlock(&stop_mutex);
}

/* Leave a state that a collection relies on (STOPPED) for RUNNING. Done
 * under stop_mutex with no collection in progress: the collector sets
 * gc_stop_flag under the same mutex before it looks at any state, so it
 * either sees RUNNING or finds the thread still waiting. */
static void leave_for_running(GcThread *t, int from) {
    pthread_mutex_lock(&stop_mutex);
    while (atomic_load(&gc_stop_flag)) pthread_cond_wait(&stop_cond, &stop_mutex);
    int s = from;
    atomic_compare_exchange_strong(&t->state, &s, GC_RUNNING);
    pthread_mutex_unlock(&stop_mutex);
}

/* ── Parking ────────────────────────────────────────────────────────────── */

/* gc_thread_park returns before its caller blocks, so its own frame is
 * gone while the thread is parked, and with it the caller's register
 * values that park's prologue saved. So: __builtin_unwind_init makes the
 * prologue save every callee-saved register (whatever setjmp would do with
 * them; glibc mangles rbp), park copies its own frame, from below it up to
 * the caller's stack pointer, into the thread record, and the collector
 * scans that copy and the stack from the caller's stack pointer up. Values
 * in caller-saved registers are on the caller's stack already: the call
 * spilled them. Not inlined, so that frame is park's own.
 * The copy holds what exists when park is called: code between park and
 * unpark must not create or load heap pointers that it keeps only in
 * registers (the rule in gc.h). */
__attribute__((noinline)) void gc_thread_park(void) {
    __builtin_unwind_init();
    GcThread *t = gc_self;
    if (!t || t->park_depth++ > 0) return;
    /* The caller's stack pointer at the call (the CFA). The compilers
     * differ, as measured on arm64: clang keeps the frame record (frame
     * pointer and return address) at the top of the frame, two words below
     * the CFA, and its __builtin_dwarf_cfa returns the frame address
     * instead; gcc keeps the frame record at the bottom (the CFA was 208
     * bytes above it in a test), and its __builtin_dwarf_cfa is right. */
    char *fa = (char *)__builtin_frame_address(0);
#if defined(__clang__)
    char *cfa = fa + 2 * sizeof(void *);
#elif defined(__GNUC__)
    char *cfa = (char *)__builtin_dwarf_cfa();
#else
#error "own collector: no way to find the caller's stack pointer with this compiler"
#endif
    char *lo = own_frame_below();
    size_t len = (size_t)(cfa - lo);
    if (cfa < fa + 2 * sizeof(void *) || cfa <= lo || len > sizeof t->park_copy) {
        fputs("curry: gc_thread_park: cannot copy its frame (stack layout)\n", stderr);
        abort();
    }
    memcpy(t->park_copy, lo, len);
    t->park_len = len;
    t->stack_top = cfa;
    /* A CAS, not a store: the collector may be suspending this thread
     * (SUSPENDED), and must find that state when it restarts threads. It
     * sets RUNNING again before it resumes us, or at once if it gave up. */
    for (;;) {
        int s = GC_RUNNING;
        if (atomic_compare_exchange_strong(&t->state, &s, GC_PARKED)) break;
        sched_yield();
    }
}

void gc_thread_unpark(void) {
    GcThread *t = gc_self;
    if (!t || --t->park_depth > 0) return;
    for (;;) {
        int s = GC_PARKED;
        if (atomic_compare_exchange_strong(&t->state, &s, GC_RUNNING)) break;
        wait_for_collection_end();          /* held parked by a collection */
    }
    if (atomic_load(&gc_stop_flag)) gc_safepoint();
}

void own_lock(pthread_mutex_t *m) {
    if (pthread_mutex_trylock(m) == 0) return;
    gc_thread_park();
    pthread_mutex_lock(m);
    gc_thread_unpark();
}

/* ── Safe points ────────────────────────────────────────────────────────── */

__attribute__((noinline)) void gc_safepoint(void) {
    __builtin_unwind_init();           /* every callee-saved register in this frame */
    GcThread *t = gc_self;
    if (!t || t == gc_collector || !atomic_load(&gc_stop_flag)) return;
    setjmp(t->regs);
    t->stack_top = own_frame_below();
    int s = GC_RUNNING;
    if (atomic_compare_exchange_strong(&t->state, &s, GC_STOPPED)) {
        leave_for_running(t, GC_STOPPED);
    } else {
        /* The collector is suspending this thread (GC_SUSPENDED): it is
         * scanned from wherever the suspension finds it. */
        wait_for_collection_end();
    }
}

/* ── Starting threads ───────────────────────────────────────────────────── */

/* The start record is uncollectable, so it keeps arg alive; the new thread
 * frees it when it registers, or when fn returns if it never does. */
typedef struct { void *(*fn)(void *); void *arg; } StartRec;
static _Thread_local StartRec *pending_start;

static void *start_trampoline(void *p) {
    StartRec *rec = p;
    pending_start = rec;
    void *r = rec->fn(rec->arg);
    if (pending_start) { gc_free(pending_start); pending_start = NULL; }
    return r;
}

int gc_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg) {
    StartRec *rec = gc_alloc_uncollectable(sizeof *rec);
    rec->fn = fn;
    rec->arg = arg;
    int rc = pthread_create(t, a, start_trampoline, rec);
    if (rc != 0) gc_free(rec);
    return rc;
}

/* ── Registration ───────────────────────────────────────────────────────── */

static void unregister(GcThread *t) {
    own_release_runs(t);                    /* takes heap_lock */
    gc_thread_park();
    pthread_mutex_lock(&thread_lock);
    for (GcThread **pp = &gc_threads; *pp; pp = &(*pp)->next)
        if (*pp == t) { *pp = t->next; break; }
    pthread_mutex_unlock(&thread_lock);
    if (gc_self == t) { gc_self = NULL; gc_own_runs = NULL; }
    free(t);
}

static void self_key_destructor(void *p) {
    if (p) unregister((GcThread *)p);
}

void gc_register_thread(void) {
    if (gc_self) return;
    GcThread *t = calloc(1, sizeof *t);
    if (!t) gc_out_of_memory_exit(sizeof *t);
    t->tid = pthread_self();
#ifdef __APPLE__
    t->port = pthread_mach_thread_np(t->tid);
#endif
    t->stack_base = own_stack_base();
    atomic_store(&t->state, GC_RUNNING);
    /* gc_self first: once t is in the list a collection may suspend this
     * thread, and the Linux handler finds the thread through gc_self. */
    gc_self = t;
    gc_own_runs = t->runs;
    pthread_mutex_lock(&thread_lock);       /* not registered yet: nothing to park */
    t->next = gc_threads;
    gc_threads = t;
    pthread_mutex_unlock(&thread_lock);
    pthread_setspecific(self_key, t);
    /* The thread's stack now holds what the start record kept alive. */
    if (pending_start) { gc_free(pending_start); pending_start = NULL; }
}

void gc_unregister_thread(void) {
    GcThread *t = gc_self;
    if (!t) return;
    pthread_setspecific(self_key, NULL);
    unregister(t);
}

void gc_unregister_foreign_thread(void) { gc_unregister_thread(); }

/* ── The fallback: suspending a thread ──────────────────────────────────── */

#ifndef __APPLE__
#define SIG_SUSPEND SIGPWR
#define SIG_RESUME  SIGXCPU
/* The handler posts suspend_ack twice: when it has stopped (or declined),
 * and when it leaves after the resume. The collector waits for both, so a
 * handler never outlives its collection, and SIG_RESUME stays blocked in
 * the handler except inside sigsuspend, so no resume is lost. */
static sem_t suspend_ack;
static _Atomic int susp_declined;       /* one suspension at a time */

static void suspend_handler(int sig, siginfo_t *si, void *uc) {
    (void)sig; (void)si; (void)uc;
    int saved_errno = errno;
    GcThread *t = gc_self;
    if (!t || t->in_alloc) {            /* in_alloc: see gc_own_alloc_slow */
        atomic_store(&susp_declined, 1);
        sem_post(&suspend_ack);
        errno = saved_errno;
        return;
    }
    /* The kernel saved the registers in a ucontext on this stack, above this
     * frame (no SA_ONSTACK), so scanning from here covers them. */
    t->stack_top = own_frame_below();
    sigset_t wait_mask;
    sigfillset(&wait_mask);
    sigdelset(&wait_mask, SIG_RESUME);
    sem_post(&suspend_ack);
    while (!atomic_load(&t->resume)) sigsuspend(&wait_mask);
    sem_post(&suspend_ack);
    errno = saved_errno;
}

static void resume_handler(int sig) { (void)sig; }
#endif

/* SUSP_OK: suspended. SUSP_BUSY: in the allocation slow path, left
 * running; try again. SUSP_FAILED: cannot be suspended (it has exited). */
enum { SUSP_OK, SUSP_BUSY, SUSP_FAILED };

static int suspend(GcThread *t) {
#ifdef __APPLE__
    if (thread_suspend(t->port) != KERN_SUCCESS) return SUSP_FAILED;
    if (t->in_alloc) { thread_resume(t->port); return SUSP_BUSY; }
#if defined(__aarch64__)
    arm_thread_state64_t st;
    mach_msg_type_number_t n = ARM_THREAD_STATE64_COUNT;
    if (thread_get_state(t->port, ARM_THREAD_STATE64, (thread_state_t)&st, &n) != KERN_SUCCESS) {
        thread_resume(t->port);
        return SUSP_FAILED;
    }
    unsigned k = 0;
    for (int i = 0; i < 29; i++) t->susp_regs[k++] = (uintptr_t)st.__x[i];
    t->susp_regs[k++] = (uintptr_t)arm_thread_state64_get_fp(st);
    t->susp_regs[k++] = (uintptr_t)arm_thread_state64_get_lr(st);
    t->n_susp_regs = k;
    t->stack_top = (char *)arm_thread_state64_get_sp(st) - 128;   /* red zone */
#elif defined(__x86_64__)
    x86_thread_state64_t st;
    mach_msg_type_number_t n = x86_THREAD_STATE64_COUNT;
    if (thread_get_state(t->port, x86_THREAD_STATE64, (thread_state_t)&st, &n) != KERN_SUCCESS) {
        thread_resume(t->port);
        return SUSP_FAILED;
    }
    uintptr_t r[] = { st.__rax, st.__rbx, st.__rcx, st.__rdx, st.__rdi, st.__rsi, st.__rbp,
                      st.__r8, st.__r9, st.__r10, st.__r11, st.__r12, st.__r13, st.__r14, st.__r15 };
    for (unsigned i = 0; i < sizeof r / sizeof r[0]; i++) t->susp_regs[i] = r[i];
    t->n_susp_regs = sizeof r / sizeof r[0];
    t->stack_top = (char *)st.__rsp - 128;
#else
#error "own collector: no thread suspension for this architecture"
#endif
    return SUSP_OK;
#else
    atomic_store(&t->resume, 0);
    atomic_store(&susp_declined, 0);
    if (pthread_kill(t->tid, SIG_SUSPEND) != 0) return SUSP_FAILED;
    while (sem_wait(&suspend_ack) != 0 && errno == EINTR) {}
    return atomic_load(&susp_declined) ? SUSP_BUSY : SUSP_OK;
#endif
}

static void resume(GcThread *t) {
#ifdef __APPLE__
    thread_resume(t->port);
#else
    atomic_store(&t->resume, 1);
    if (pthread_kill(t->tid, SIG_RESUME) == 0)
        while (sem_wait(&suspend_ack) != 0 && errno == EINTR) {}
#endif
}

/* ── Stopping and restarting ────────────────────────────────────────────── */

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

unsigned own_last_suspended;

void own_stop_threads(GcThread *self) {
    own_last_suspended = 0;
    pthread_mutex_lock(&stop_mutex);        /* see leave_for_running */
    gc_collector = self;
    atomic_store(&gc_stop_flag, 1);
    pthread_mutex_unlock(&stop_mutex);
    atomic_fetch_or(&vm_interrupt_flag, VM_INT_GC);
    uint64_t deadline = now_ns() + GC_STOP_WAIT_NS;
    for (unsigned spins = 0;; spins++) {
        bool waiting = false, late = now_ns() >= deadline;
        for (GcThread *t = gc_threads; t; t = t->next) {
            if (t == self) continue;
            int s = atomic_load(&t->state);
            if (s == GC_PARKED) {
                if (!atomic_compare_exchange_strong(&t->state, &s, GC_HELD)) waiting = true;
            } else if (s == GC_RUNNING) {
                if (late && atomic_compare_exchange_strong(&t->state, &s, GC_SUSPENDED)) {
                    int r = suspend(t);
                    if (r == SUSP_OK) own_last_suspended++;
                    if (r == SUSP_BUSY) {
                        int x = GC_SUSPENDED;
                        atomic_compare_exchange_strong(&t->state, &x, GC_RUNNING);
                        waiting = true;
                    } else if (r == SUSP_FAILED) {
                        /* A registered thread that exited without
                         * unregistering (its pthread key destructor
                         * registered it again, say): never scanned again. */
                        atomic_store(&t->state, GC_GONE);
                    }
                } else {
                    waiting = true;
                }
            }
        }
        if (!waiting) break;
        if (spins < 64) sched_yield();
        else { struct timespec ts = { 0, 20000 }; nanosleep(&ts, NULL); }
    }
}

void own_restart_threads(void) {
    /* Resume suspended threads before taking stop_mutex: one may have been
     * suspended while holding it. */
    for (GcThread *t = gc_threads; t; t = t->next) {
        int s = atomic_load(&t->state);
        if (s == GC_SUSPENDED) { atomic_store(&t->state, GC_RUNNING); resume(t); }
        else if (s == GC_HELD) atomic_store(&t->state, GC_PARKED);
    }
    pthread_mutex_lock(&stop_mutex);
    atomic_store(&gc_stop_flag, 0);
    atomic_fetch_and(&vm_interrupt_flag, ~(unsigned)VM_INT_GC);
    gc_collector = NULL;
    pthread_cond_broadcast(&stop_cond);
    pthread_mutex_unlock(&stop_mutex);
}

/* Each stopped thread's saved registers and live stack; the collector's own
 * comes from the caller (own_mark.c), which is still running. */
void own_scan_threads(GcThread *self, void (*scan)(const void *lo, const void *hi)) {
    for (GcThread *t = gc_threads; t; t = t->next) {
        if (t == self) continue;
        int s = atomic_load(&t->state);
        if (s == GC_GONE) continue;
        if (s == GC_SUSPENDED) {
#ifdef __APPLE__
            scan(t->susp_regs, t->susp_regs + t->n_susp_regs);
#endif
        } else if (s == GC_HELD) {
            scan(t->park_copy, (char *)t->park_copy + t->park_len);
        } else {
            scan(&t->regs, (char *)&t->regs + sizeof t->regs);
        }
        if (t->stack_top && t->stack_base && t->stack_top < t->stack_base)
            scan(t->stack_top, t->stack_base);
    }
}

/* ── Init ───────────────────────────────────────────────────────────────── */

bool own_threads_init(void) {
    if (pthread_key_create(&self_key, self_key_destructor) != 0) return false;
#ifndef __APPLE__
    if (sem_init(&suspend_ack, 0, 0) != 0) return false;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = suspend_handler;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigfillset(&sa.sa_mask);                /* SIG_RESUME too: see suspend_ack */
    if (sigaction(SIG_SUSPEND, &sa, NULL) != 0) return false;
    struct sigaction ra;
    memset(&ra, 0, sizeof ra);
    ra.sa_handler = resume_handler;
    ra.sa_flags = SA_RESTART;
    sigfillset(&ra.sa_mask);
    if (sigaction(SIG_RESUME, &ra, NULL) != 0) return false;
#endif
    return true;
}
