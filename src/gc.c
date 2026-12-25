/*
 * gc.c: the parts of the collector interface that do not depend on the
 * backend: pause statistics, stress mode, registered roots, root pushers,
 * the out-of-memory message. The backend (gc_boehm.c) does the rest; the
 * two meet in gc_backend.h.
 */

#include "gc.h"
#include "gc_backend.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

/* ── GC statistics ────────────────────────────────────────────────────────── */

/* The backend reports each collection and each interval in which threads
 * were stopped (gc_stat_collection, gc_stat_pause), from the collecting
 * thread. The counters are atomic because (gc-stats) reads them from any
 * thread.
 *
 * A pause is what mutator threads see: every registered thread is stopped
 * for that long. A collection is the whole cycle, which in Boehm's
 * incremental mode is split into several pauses with mutator work in
 * between. */
_Atomic uint64_t gc_stat_major_count     = 0;
_Atomic uint64_t gc_stat_stw_count       = 0;
_Atomic uint64_t gc_stat_stw_total_ns    = 0;
_Atomic uint64_t gc_stat_stw_max_ns      = 0;
_Atomic uint64_t gc_stat_major_total_ns  = 0;
_Atomic uint64_t gc_stat_major_max_ns    = 0;

static _Atomic uint64_t gc_stw_ring[GC_STW_RING_N];
static _Atomic size_t   gc_stw_ring_head = 0;

uint64_t gc_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

static void gc_stat_max(_Atomic uint64_t *slot, uint64_t v) {
    uint64_t old = atomic_load_explicit(slot, memory_order_relaxed);
    while (v > old &&
           !atomic_compare_exchange_weak_explicit(slot, &old, v,
                                                  memory_order_relaxed,
                                                  memory_order_relaxed))
        ;
}

void gc_stat_collection(uint64_t ns) {
    atomic_fetch_add_explicit(&gc_stat_major_count, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&gc_stat_major_total_ns, ns, memory_order_relaxed);
    gc_stat_max(&gc_stat_major_max_ns, ns);
}

void gc_stat_pause(uint64_t ns) {
    atomic_fetch_add_explicit(&gc_stat_stw_count, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&gc_stat_stw_total_ns, ns, memory_order_relaxed);
    gc_stat_max(&gc_stat_stw_max_ns, ns);
    size_t i = atomic_fetch_add_explicit(&gc_stw_ring_head, 1, memory_order_relaxed);
    atomic_store_explicit(&gc_stw_ring[i % GC_STW_RING_N], ns, memory_order_relaxed);
}

size_t gc_get_stw_ring(uint64_t *out) {
    size_t head = atomic_load_explicit(&gc_stw_ring_head, memory_order_relaxed);
    size_t n = head < GC_STW_RING_N ? head : GC_STW_RING_N;
    size_t first = head - n;
    for (size_t i = 0; i < n; i++)
        out[i] = atomic_load_explicit(&gc_stw_ring[(first + i) % GC_STW_RING_N],
                                      memory_order_relaxed);
    return n;
}

void gc_reset_stats(void) {
    atomic_store_explicit(&gc_stat_stw_count,      0, memory_order_relaxed);
    atomic_store_explicit(&gc_stat_stw_total_ns,   0, memory_order_relaxed);
    atomic_store_explicit(&gc_stat_stw_max_ns,     0, memory_order_relaxed);
    atomic_store_explicit(&gc_stat_major_total_ns, 0, memory_order_relaxed);
    atomic_store_explicit(&gc_stat_major_max_ns,   0, memory_order_relaxed);
    atomic_store_explicit(&gc_stw_ring_head,       0, memory_order_relaxed);
}

/* ── Stress mode (see gc.h) ───────────────────────────────────────────────── */

#ifdef CURRY_GC_STRESS
#define GC_STRESS_DEFAULT 1000

void gc_stress_tick(void) {
    static _Atomic long interval = -1;          /* -1: not read yet; 0: off */
    static _Atomic unsigned long count = 0;
    long n = atomic_load_explicit(&interval, memory_order_relaxed);
    if (n < 0) {
        const char *s = getenv("CURRY_GC_STRESS");
        n = s ? atol(s) : GC_STRESS_DEFAULT;
        if (n < 0) n = GC_STRESS_DEFAULT;
        atomic_store_explicit(&interval, n, memory_order_relaxed);
    }
    if (n && atomic_fetch_add_explicit(&count, 1, memory_order_relaxed) % (unsigned long)n == 0)
        gc_collect();
}
#endif

/* ── Registered roots ─────────────────────────────────────────────────────── */

#define GC_ROOTS_INIT_CAP 32

static val_t **g_roots;         /* registered val_t* slots                    */
static size_t  g_roots_count;
static size_t  g_roots_cap;
static val_t  *g_roots_shadow;  /* gc_alloc_uncollectable copies of *g_roots[i]
                                 * taken at registration, so the registered
                                 * value stays alive even when the slot itself
                                 * is in memory Boehm does not scan */

static pthread_mutex_t g_roots_lock_mtx = PTHREAD_MUTEX_INITIALIZER;

static void ensure_roots(void) {
    if (!g_roots) {
        g_roots        = gc_alloc_uncollectable(GC_ROOTS_INIT_CAP * sizeof(val_t *));
        g_roots_shadow = gc_alloc_uncollectable(GC_ROOTS_INIT_CAP * sizeof(val_t));
        g_roots_cap = GC_ROOTS_INIT_CAP;
    }
}

static void register_root_locked(void *slot) {
    ensure_roots();
    if (g_roots_count == g_roots_cap) {
        size_t nc = g_roots_cap * 2;
        val_t **nr = gc_alloc_uncollectable(nc * sizeof(val_t *));
        val_t  *ns = gc_alloc_uncollectable(nc * sizeof(val_t));
        memcpy(nr, g_roots,        g_roots_count * sizeof(val_t *));
        memcpy(ns, g_roots_shadow, g_roots_count * sizeof(val_t));
        gc_free(g_roots); gc_free(g_roots_shadow);
        g_roots = nr; g_roots_shadow = ns; g_roots_cap = nc;
    }
    size_t idx = g_roots_count++;
    g_roots[idx]        = (val_t *)slot;
    g_roots_shadow[idx] = *(val_t *)slot;
    /* No gc_add_roots call needed: the shadow array is uncollectable, so the
     * collector scans it and keeps the pointed-to object alive. (Boehm's
     * GC_add_roots has a fixed-size table, about 1024 entries, that overflows
     * when many JIT literals are registered.) */
}

void gc_register_root(void *slot) {
    pthread_mutex_lock(&g_roots_lock_mtx);
    register_root_locked(slot);
    pthread_mutex_unlock(&g_roots_lock_mtx);
}

/* Stores v into *slot and registers it as a root in one critical section. */
void gc_register_root_val(void *slot, val_t v) {
    pthread_mutex_lock(&g_roots_lock_mtx);
    *(val_t *)slot = v;
    register_root_locked(slot);
    pthread_mutex_unlock(&g_roots_lock_mtx);
}

void gc_unregister_root(void *slot) {
    pthread_mutex_lock(&g_roots_lock_mtx);
    for (size_t i = 0; i < g_roots_count; i++) {
        if (g_roots[i] == (val_t *)slot) {
            size_t last = --g_roots_count;
            g_roots[i]        = g_roots[last];
            g_roots_shadow[i] = g_roots_shadow[last];
            pthread_mutex_unlock(&g_roots_lock_mtx);
            return;
        }
    }
    pthread_mutex_unlock(&g_roots_lock_mtx);
}

/* ── Out of memory ────────────────────────────────────────────────────────── */

/* The collector returns NULL when it cannot get memory (the address space is
 * limited, or the machine is out of memory), and most callers write through
 * what they are given, so that was a crash with no message (#626). Say what
 * happened and stop. Only async-signal-safe calls: this runs inside the
 * allocator, with its lock held. */
void gc_out_of_memory_exit(size_t bytes) {
    char msg[96];
    int n = snprintf(msg, sizeof msg, "curry: out of memory (cannot allocate %zu bytes)\n", bytes);
    if (n > 0) { ssize_t w = write(2, msg, (size_t)n); (void)w; }
    _exit(1);
}

/* ── Root pushers ─────────────────────────────────────────────────────────── */

/* Functions that push extra root ranges (gc_push_range) at every collection.
 * Registration is rare (once per subsystem), so a small fixed table is
 * enough. It is changed under the allocation lock, so no collection runs
 * gc_run_root_pushers meanwhile. */
#define GC_MAX_ROOT_PUSHERS 8
static void (*g_root_pushers[GC_MAX_ROOT_PUSHERS])(void);
static int g_root_pusher_count = 0;

void gc_run_root_pushers(void) {
    for (int i = g_root_pusher_count - 1; i >= 0; i--) g_root_pushers[i]();
}

typedef struct { void (*fn)(void); bool ok; } RootPusherReq;

static void *gc_add_root_pusher_locked(void *p) {
    RootPusherReq *req = (RootPusherReq *)p;
    if (g_root_pusher_count == 0) gc_backend_hook_root_pushers();
    req->ok = g_root_pusher_count < GC_MAX_ROOT_PUSHERS;
    if (req->ok) g_root_pushers[g_root_pusher_count++] = req->fn;
    return NULL;
}

void gc_add_root_pusher(void (*fn)(void)) {
    RootPusherReq req = { fn, false };
    gc_with_alloc_lock(gc_add_root_pusher_locked, &req);
    if (!req.ok) {
        fputs("gc_add_root_pusher: too many root pushers\n", stderr);
        abort();
    }
}
