/*
 * gc_boehm.c: the Boehm GC backend: start-up and its defaults, threads,
 * finalizers, settings, root ranges, and the hooks that feed gc.c's pause
 * statistics and root pushers. Allocation is inline in gc_boehm.h.
 */

#include "gc.h"
#include "gc_backend.h"
#include <gc/gc_mark.h>   /* GC_push_all, push_other_roots */
#include <stdlib.h>

/* ── Safe points (no-ops under Boehm; see gc.h) ───────────────────────────── */

void gc_thread_park(void)   {}
void gc_thread_unpark(void) {}
void gc_safepoint(void)     {}
void gc_add_image_of(const void *addr) { (void)addr; }

/* ── Pause statistics ─────────────────────────────────────────────────────── */

/* Boehm calls gc_boehm_event_cb with its allocation lock held, from the
 * thread running the collection, so the two start timestamps are only ever
 * touched by one thread at a time. A pause runs from GC_EVENT_PRE_STOP_WORLD
 * to GC_EVENT_POST_START_WORLD; a collection from GC_EVENT_START to
 * GC_EVENT_END. */
static uint64_t gc_stw_start_ns;    /* guarded by Boehm's allocation lock */
static uint64_t gc_major_start_ns;  /* ditto */

static void gc_boehm_event_cb(GC_EventType ev) {
    switch (ev) {
    case GC_EVENT_START:            gc_major_start_ns = gc_now_ns(); break;
    case GC_EVENT_END:              gc_stat_collection(gc_now_ns() - gc_major_start_ns); break;
    case GC_EVENT_PRE_STOP_WORLD:   gc_stw_start_ns = gc_now_ns(); break;
    case GC_EVENT_POST_START_WORLD: gc_stat_pause(gc_now_ns() - gc_stw_start_ns); break;
    default: break;
    }
}

/* ── Lifecycle ────────────────────────────────────────────────────────────── */

static void *gc_boehm_oom(size_t bytes) {
    gc_out_of_memory_exit(bytes);
}

/* Defaults for what Boehm leaves to its own heuristics (#645). A fresh process
 * got a heap of about 1.7 MB, so a loop that allocates 30 MB ran 150
 * collections, each marking the whole live set (the global environment and the
 * compiled library code, about 1 MB) to free about 200 KB. And with one marker
 * thread per core (ten on an M1 Max) every collection woke ten threads and
 * waited for the slowest: with several Scheme threads running (actors, the work
 * pool) the markers compete with them for the cores. One marker thread, that is
 * marking on the collecting thread alone, was faster at every live-set size
 * measured, from 1 MB to 800 MB, and its longest pause was shorter. See
 * "Defaults" in docs/reference/gc.md for the numbers.
 *
 * Both are only defaults: Boehm's own environment variables win. */
#define GC_DEFAULT_INITIAL_HEAP ((size_t)32 << 20)
#define GC_DEFAULT_MARKERS      1u

void gc_init(void) {
    GC_set_oom_fn(gc_boehm_oom);
    /* Must come before GC_INIT. GC_MARKERS, if set, is what the user asked for. */
    if (!getenv("GC_MARKERS"))
        GC_set_markers_count(GC_DEFAULT_MARKERS);
    GC_INIT();
    /* Reserve the heap up front. The pages are not touched, so this costs
     * address space and not memory; if the address space is limited
     * (ulimit -v, #626) the call fails quietly and the heap grows as before. */
    if (!getenv("GC_INITIAL_HEAP_SIZE") && GC_get_heap_size() < GC_DEFAULT_INITIAL_HEAP)
        (void)GC_expand_hp(GC_DEFAULT_INITIAL_HEAP - GC_get_heap_size());
    GC_allow_register_threads();
    GC_set_on_collection_event(gc_boehm_event_cb);
}

void gc_register_thread(void) {
    struct GC_stack_base sb;
    GC_get_stack_base(&sb);
    GC_register_my_thread(&sb);
}

/* Threads started with pthread_create in a file that includes gc.h go
 * through Boehm's GC_pthread_create redirect, which unregisters them on
 * exit by itself, so there is nothing to do here. Kept so every thread's
 * exit path has a matching call for a future collector. */
void gc_unregister_thread(void) {}

void gc_finalizer(void *obj, void (*fn)(void *, void *), void *cd) {
    GC_register_finalizer(obj, (GC_finalization_proc)fn, cd, NULL, NULL);
}

void   gc_set_max_heap(size_t bytes)    { GC_set_max_heap_size((GC_word)bytes); }
void   gc_set_free_space_divisor(int n) { GC_set_free_space_divisor((GC_word)n); }
void   gc_enable_incremental(void)      { GC_enable_incremental(); }
size_t gc_heap_size(void)               { return (size_t)GC_get_heap_size(); }
size_t gc_free_bytes(void)              { return (size_t)GC_get_free_bytes(); }
size_t gc_total_bytes(void)             { return (size_t)GC_get_total_bytes(); }
size_t gc_collections(void)             { return (size_t)GC_get_gc_no(); }
bool   gc_is_incremental(void)          { return GC_is_incremental_mode() != 0; }
int    gc_parallel_markers(void)        { return (int)GC_get_parallel(); }

void gc_finalizer_unordered(void *obj, void (*fn)(void *, void *), void *cd) {
    GC_register_finalizer_no_order(obj, (GC_finalization_proc)fn, cd, NULL, NULL);
}

void gc_unregister_foreign_thread(void) {
    if (GC_thread_is_registered()) GC_unregister_my_thread();
}

void *gc_stack_base(void) {
    struct GC_stack_base sb;
    return GC_get_stack_base(&sb) == GC_SUCCESS ? sb.mem_base : NULL;
}

void *gc_with_alloc_lock(void *(*fn)(void *), void *arg) {
    return GC_call_with_alloc_lock(fn, arg);
}

void gc_add_roots(void *lo, void *hi)    { GC_add_roots(lo, hi); }
void gc_remove_roots(void *lo, void *hi) { GC_remove_roots(lo, hi); }
void gc_push_range(void *lo, void *hi)   { GC_push_all(lo, hi); }

/* ── Root pushers: gc.c's table, run from Boehm's push_other_roots hook ──── */

static GC_push_other_roots_proc g_prev_push_other_roots = NULL;

static void gc_boehm_push_other_roots(void) {
    gc_run_root_pushers();
    if (g_prev_push_other_roots) g_prev_push_other_roots();
}

void gc_backend_hook_root_pushers(void) {
    g_prev_push_other_roots = GC_get_push_other_roots();
    GC_set_push_other_roots(gc_boehm_push_other_roots);
}
