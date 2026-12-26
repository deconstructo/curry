#ifndef CURRY_GC_OWN_INTERNAL_H
#define CURRY_GC_OWN_INTERNAL_H

/*
 * own.h: shared by the files of curry's own collector (src/gc/own_*.c).
 * Design: docs/thoughts/own-collector-design-2026-12-26.md.
 *
 * Locks, always taken in this order, each with own_lock (which parks the
 * thread while it waits, so a collection never waits for a thread blocked
 * on one of them):
 *   collect_lock   one collection at a time; gc_with_alloc_lock
 *   thread_lock    the thread list
 *   heap_lock      segment lists, large objects, uncollectable objects
 *   fin_lock       finalizer table and queue
 *   roots_lock     root ranges
 * A collection takes all five before it stops other threads, so no stopped
 * thread holds one. While threads are stopped the collector calls neither
 * malloc nor free nor stdio: a thread suspended by the fallback may hold
 * their locks. Memory it needs then is mmap memory.
 */

#include "../gc.h"
#include "../gc_backend.h"
#include "seg.h"

#include <pthread.h>
#include <setjmp.h>
#include <stdatomic.h>
#include <stdbool.h>
#ifdef __APPLE__
#include <mach/mach.h>
#endif

/* Thread states (design note, section 5). */
enum {
    GC_RUNNING = 0,   /* running; stops at its next safe point           */
    GC_PARKED,        /* in a blocking call; scanned from its saved state */
    GC_HELD,          /* parked, and held parked by a collection          */
    GC_STOPPED,       /* stopped itself at a safe point                   */
    GC_SUSPENDED,     /* suspended by the collector (fallback)            */
    GC_GONE           /* could not be suspended: taken to have exited     */
};

typedef struct { SegDesc *seg; unsigned run_start; } GcRunSeg;

typedef struct GcThread {
    struct GcThread *next;
    pthread_t   tid;
#ifdef __APPLE__
    mach_port_t port;
    uintptr_t   susp_regs[64];   /* registers of a suspended thread */
    unsigned    n_susp_regs;
#endif
    char       *stack_base;      /* highest address of the stack         */
    char *volatile stack_top;    /* lowest live address when not running */
    jmp_buf     regs;            /* registers saved when stopped          */
    size_t      park_len;        /* bytes in park_copy while parked       */
    uintptr_t   park_copy[128];  /* gc_thread_park's frame, copied        */
    _Atomic int state;
    int         park_depth;
    _Atomic int resume;          /* Linux fallback: set before the resume signal */
    volatile int in_alloc;       /* in the allocation slow path: not suspended */
    size_t      pending_bytes;   /* allocated, not yet added to the total */
    GcRun       runs[GC_K_N * GC_OWN_NCLASS];
    GcRunSeg    rs[GC_K_N * GC_OWN_NCLASS];
} GcThread;

extern pthread_mutex_t collect_lock, thread_lock, heap_lock, fin_lock, roots_lock;
extern GcThread *gc_threads;                 /* under thread_lock */
extern _Thread_local GcThread *gc_self;
extern _Atomic int gc_stop_flag;             /* a collection is stopping or has stopped threads */
extern GcThread *gc_collector;               /* the collecting thread, while collecting */

void own_lock(pthread_mutex_t *m);           /* park, lock, unpark */
/* The frame address of a function called from the caller: lower than every
 * slot of the caller's frame, including where its prologue saved the
 * callee-saved registers (below the caller's own frame pointer on arm64
 * and x86_64). A stopping thread scans from here after setjmp, so a value
 * that its caller kept in such a register is seen (Boehm does the same in
 * GC_with_callee_saves_pushed). */
char *own_frame_below(void);
/* gc_own_collect, unless another thread collected while this one waited
 * for the lock: for the allocation threshold, not for (gc). */
void own_collect_if_due(void);
char *own_stack_base(void);

/* own_threads.c */
bool own_threads_init(void);
void own_stop_threads(GcThread *self);       /* all locks held */
extern unsigned own_last_suspended;          /* threads the last stop suspended */
void own_restart_threads(void);
void own_scan_threads(GcThread *self, void (*scan)(const void *lo, const void *hi));

/* own_heap.c */
bool own_heap_init(void);
void own_flush_runs(GcThread *t);            /* allocated bits for the used part of each run */
void own_drop_runs(GcThread *t);             /* the thread gives up its current runs */
void own_release_runs(GcThread *t);          /* a thread leaves: flush, give back its segments */
void own_mark_uncollectable(void (*mark_obj)(SegDesc *, unsigned));
void own_sweep(void);
void own_after_collection(void);             /* threads running again; heap_lock held */
size_t own_live_bytes(void);
bool own_collection_due(void);               /* the allocation threshold is passed */

/* own_mark.c */
bool own_mark_init(void);
void own_add_image_of(const void *addr);

static inline bool own_kind_scanned(int kind) {
    return kind != SEG_ATOMIC && kind != SEG_FLONUM;
}
static inline size_t own_obj_size(const SegDesc *d) { return d->obj_size; }

#endif
