#ifndef CURRY_GC_H
#define CURRY_GC_H

/*
 * Garbage collector interface for Curry Scheme.
 *
 * The collector is curry's own (src/gc/, src/gc_own.h;
 * docs/thoughts/own-collector-design-2026-12-26.md): conservative,
 * non-moving and thread-safe. Boehm GC, the collector until 2.0, was
 * removed (core-rebuild-2026-12-25.md, D4.5). This header is the only way
 * into the collector.
 *
 * Objects never move, so a pointer to a heap object stays valid for as long as the
 * object is reachable, and C code may hold Scheme values in local variables,
 * in heap structs allocated with gc_alloc*, or in globals without any extra
 * registration.
 *
 * The experimental generational backend (--gc generational, src/gc_gen.c)
 * was removed: it moved objects that other threads could still see (issue
 * #226), it depended on every C store going through the write barrier
 * (issues #285, #286), and it measured no faster than Boehm. The plan for a
 * non-moving concurrent collector that keeps the hooks below is in
 * docs/reference/gc.md.
 *
 * Hooks for generations and concurrent marking (2.x):
 *   - gc_wb_slot / gc_wb_slot_atomic_relaxed / GC_WB / gc_wb_memmove / GC_WB_PTR:
 *     the write barrier.
 *     Keep routing pointer stores into existing objects through these.
 *   - gc_thread_park / gc_thread_unpark: brackets around blocking
 *     calls. A collection scans a parked thread without waiting for it to
 *     stop; concurrent marking will scan it the same way. (Per-thread
 *     handshakes, which would also use them, were dropped from 2.x on
 *     2026-12-29; see docs/reference/gc.md.)
 *     (The per-instruction safe-point poll was removed; vm.c's L_DISPATCH
 *     comment says where it would go.)
 *
 * Also removed with it: the shadow stack (GC_AUTOFRAME), the minor-GC
 * inhibit counter (gc_inhibit_minor/gc_resume_minor) and the ext-scanner
 * registry. They told a moving collector where pointers were; a non-moving
 * collector does not need them.
 *
 * Thread safety
 * ─────────────
 * Call gc_register_thread() at the start of every new pthread that touches
 * Scheme values, and gc_unregister_thread() from its exit path.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>    /* memmove, for gc_wb_memmove */
#include <pthread.h>
#ifndef __cplusplus
#include <stdatomic.h> /* C++ TUs (qt6.cpp) that include this header never
                         * call gc_wb_slot_atomic_relaxed below -- stdatomic.h
                         * is C11-only and its atomic_* macros collide with
                         * <atomic>/libc++ when pulled into a C++ TU, so it's
                         * guarded out entirely rather than risk that clash. */
#endif
#include "value.h" /* val_t, CURRY_THREAD_LOCAL */

/* ── Lifecycle ────────────────────────────────────────────────────────────── */

void gc_init(void);              /* call once at startup, before any allocation */
void gc_register_thread(void);   /* call once per new pthread                   */
void gc_unregister_thread(void); /* call once from that same pthread's exit path */
void gc_finalizer(void *obj, void (*fn)(void *, void *), void *cd);
/* A finalizer that runs even when the object is part of a cycle with other
 * finalizable objects (Boehm's "no order"): for objects whose finalizer
 * only frees C memory of their own (GMP limbs, MPFR data). */
void gc_finalizer_unordered(void *obj, void (*fn)(void *, void *), void *cd);
/* For a thread curry did not create (a C library's callback thread) that
 * gc_register_thread() registered: unregisters it if it is registered.
 * Call from that thread before it exits. */
void gc_unregister_foreign_thread(void);
/* The base (highest address) of this thread's C stack, or NULL when the
 * platform cannot tell. */
void *gc_stack_base(void);

/* GC tuning — safe to call after gc_init() */
void   gc_set_max_heap(size_t bytes);
void   gc_set_free_space_divisor(int n);
void   gc_enable_incremental(void);
size_t gc_heap_size(void);
size_t gc_free_bytes(void);
size_t gc_total_bytes(void);
size_t gc_collections(void);      /* collections since start-up          */
bool   gc_is_incremental(void);
int    gc_parallel_markers(void); /* marker threads besides the collecting one */

/* ── Allocation ───────────────────────────────────────────────────────────── */

/*
 * gc_alloc: an object that may contain GC pointers (scanned).
 * gc_alloc_atomic: pointer-free data (strings, flonums, byte buffers); never
 *   scanned, so it cannot keep anything alive by accident.
 * The collector never moves an object, so a raw C pointer into the heap
 * stays valid while the object is reachable (core-rebuild-2026-12-25.md,
 * section 6.2). There are no separate "pinned" allocations.
 * The scanned variants return zeroed memory; the _atomic variants do NOT
 * (GC_MALLOC_ATOMIC leaves old contents), so initialize every byte.
 */
/* A build with -DCURRY_GC_STRESS=ON collects every few allocations, so that a
 * value held where the collector does not look is lost at once instead of
 * once in many runs (#601). gc.c reads the interval from the environment. */
#ifdef CURRY_GC_STRESS
#ifdef __cplusplus
extern "C"
#endif
void gc_stress_tick(void);
#define GC_STRESS_POINT() gc_stress_tick()
#else
#define GC_STRESS_POINT() ((void)0)
#endif

/*
 * The backend header defines, inline:
 *   void *gc_alloc(size_t n);
 *   void *gc_alloc_atomic(size_t n);
 *   void *gc_realloc(void *p, size_t n);
 *   void *gc_alloc_uncollectable(size_t n);  never collected, and scanned for
 *       pointers: a root that lives until gc_free (the VM struct, symbol
 *       table buckets, global environments);
 *   void  gc_free(void *p);                  explicit free, for memory curry
 *       knows is dead (optional for collected memory, required for
 *       gc_alloc_uncollectable memory);
 *   void  gc_collect(void);
 *   void *gc_hide_pointer(void *p);          a pointer the collector must not
 *   void *gc_reveal_pointer(void *h);        see as a reference, and back;
 *   void *gc_alloc_scratch(size_t n);        scratch memory (below);
 *   void *gc_alloc_pair(size_t n);           a pair (scanned), and
 *   void *gc_alloc_flonum(size_t n);         a flonum (not scanned), and
 *   void *gc_alloc_srcpair(size_t n);        a source pair (scanned): each
 *       in segments of their own (design note, C2; source pairs:
 *       value-layout-2026-12-27.md, 5.4);
 *   bool  gc_is_srcpair(const void *p);      whether p is in a source-pair
 *       segment.
 */
#include "gc_own.h"

/* Run fn(arg) holding the collector's allocation lock, so no collection
 * starts meanwhile. fn must not allocate. */
void *gc_with_alloc_lock(void *(*fn)(void *), void *arg);

/* Whether p points into a source-pair segment (gc_alloc_srcpair). */
bool gc_is_srcpair(const void *p);
bool gc_is_headerless(const void *p);   /* a pair or flonum segment */

#define CURRY_NEW(T)              ((T *)gc_alloc(sizeof(T)))
#define CURRY_NEW_PAIR()          ((Pair *)gc_alloc_pair(sizeof(Pair)))
#define CURRY_NEW_FLEX(T, n)      ((T *)gc_alloc(sizeof(T) + (n)*sizeof(((T*)0)->data[0])))
#define CURRY_NEW_ATOM(T)         ((T *)gc_alloc_atomic(sizeof(T)))
#define CURRY_NEW_FLEX_ATOM(T, n) ((T *)gc_alloc_atomic(sizeof(T) + (n)*sizeof(((T*)0)->data[0])))

/* ── Roots ────────────────────────────────────────────────────────────────── */

/* Memory [lo, hi) outside the collected heap that holds values: scanned at
 * every collection until removed. */
void gc_add_roots(void *lo, void *hi);
void gc_remove_roots(void *lo, void *hi);
/* Scan the writable data of the loaded image (executable or shared library)
 * that contains addr, at every collection: called for each C module curry
 * loads. Boehm scans every image anyway; the own collector scans only
 * these (design note, D4.4). */
void gc_add_image_of(const void *addr);

/* A function the collector calls during marking, with the world stopped,
 * to report extra roots by calling gc_push_range. It must not allocate or
 * take locks. Pushers are called in the reverse order of registration. */
void gc_add_root_pusher(void (*fn)(void));
void gc_push_range(void *lo, void *hi);

/*
 * Register a val_t slot as a GC root. Needed only when the slot lives in
 * memory the collector does not scan: malloc'd memory, or thread-local
 * storage. gc.c keeps a copy of the value in an
 * uncollectable array, so the value registered last stays alive until
 * gc_unregister_root. gc_register_root_val stores v and registers in one
 * step.
 */
void gc_register_root(void *slot);
void gc_register_root_val(void *slot, val_t v);
void gc_unregister_root(void *slot);

/* ── Safe points (hooks for a future concurrent collector) ────────────────── */

/*
 * gc_thread_park()/gc_thread_unpark() bracket a long or unbounded
 * blocking call (mailbox receive, accept/recv, a work-queue wait). The
 * collector scans a parked thread on its behalf,
 * from the registers and stack it had when it parked, and does not wait for
 * it. So between the two calls, code must not touch the collected heap: no
 * allocation, and no heap pointer loaded or created then and kept only in a
 * register or a deeper frame. Values the caller already held are safe.
 */
#ifdef __cplusplus
extern "C" {
#endif
void gc_thread_park(void);
void gc_thread_unpark(void);
/* Stop here if a collection is waiting for this thread (interrupt.c calls
 * it when the VM's interrupt word says so). */
void gc_safepoint(void);
#ifdef __cplusplus
}
#endif

/* ── GC statistics ────────────────────────────────────────────────────────── */

/*
 * Collection and stop-the-world timing. Times are in nanoseconds. A
 * stop-the-world interval is the pause every registered thread sees.
 * gc_get_stw_ring copies up to
 * GC_STW_RING_N of the most recent stop-the-world durations out, oldest
 * first.
 */
#define GC_STW_RING_N 1024
#ifndef __cplusplus
extern _Atomic uint64_t gc_stat_major_count;
extern _Atomic uint64_t gc_stat_major_total_ns;
extern _Atomic uint64_t gc_stat_major_max_ns;
extern _Atomic uint64_t gc_stat_stw_count;
extern _Atomic uint64_t gc_stat_stw_total_ns;
extern _Atomic uint64_t gc_stat_stw_max_ns;
#endif
size_t gc_get_stw_ring(uint64_t *out);
void   gc_reset_stats(void);

/* ── Write barrier ────────────────────────────────────────────────────────── */

/*
 * GC_WB(obj, field, val): store val into obj->field. gc_wb_slot(&slot, val)
 * for array elements. Today these are plain stores; a generational or
 * concurrent collector (2.x) adds its work here.
 *
 * The rule: collected memory is of two kinds.
 *
 *   Object memory: everything from gc_alloc, gc_alloc_atomic and CURRY_NEW*,
 *   including an array that belongs to an object (a hash table's keys, a
 *   record type's accessors). Every store of a value into it goes through
 *   GC_WB or gc_wb_slot, whatever the value (an immediate too: a snapshot
 *   barrier logs the value overwritten). The one exception is filling in an
 *   object just allocated, when nothing that can allocate runs between the
 *   allocation and the store, the right-hand side included.
 *
 *   Scratch memory: from gc_alloc_scratch and CURRY_NEW_SCRATCH. Short-lived
 *   working memory of the compiler, the reader and the algebra code (an IR
 *   arena, an array of terms being collected). It is never promoted: a minor
 *   collection scans it if it is reachable. Stores into it need no barrier.
 *   A pointer to scratch memory may be kept only in a root (the stack, a C
 *   local or global, the VM struct) or in other scratch memory, never in
 *   object memory: a minor collection does not trace through old objects, so
 *   it would not find scratch memory reachable only from one, and could free
 *   the young objects it holds. Memory that an object, a continuation or a
 *   long-lived structure points to is object memory.
 *
 * Stores into the VM stack, C locals and static or uncollectable roots need
 * no barrier. gc_wb_slot must still accept such a slot, and do nothing
 * wrong there: one store path may serve both, as in a list built through a
 * tail pointer that starts at a C local and then moves to each pair's cdr.
 * tools/wb-audit.py lists stores that break the rule.
 */
static inline void gc_wb_slot(val_t *slot, val_t newval) {
    *slot = newval;
}

#define GC_WB(obj, field, newval) \
    do { val_t _gc_v = (newval); gc_wb_slot((val_t *)&(obj)->field, _gc_v); } while(0)

/*
 * gc_wb_memmove(dst, src, n): memmove n bytes into object memory that holds
 * references (val_t or other pointers), with the barrier for every slot
 * overwritten: vector-copy! and other copies into an object that already
 * existed. One call, not a barrier then a copy, because a snapshot barrier
 * must see the old values before they go. Filling in an object just
 * allocated, with nothing that can allocate in between, may use plain
 * memcpy, as with single stores.
 */
static inline void gc_wb_memmove(void *dst, const void *src, size_t n) {
    memmove(dst, src, n);
}

/*
 * GC_WB_PTR(obj, field, p) and GC_WB_PTR_AT(lvalue, p): store a pointer that
 * is not a val_t (an owned array, a Chunk *, a link to another structure)
 * into object memory, with the barrier. Needed only for a field that can hold
 * a pointer into the collected heap; a field that only ever holds other
 * pointers (a FILE *, a Qt object, a libffi type) needs none, and
 * tools/wb-audit.py tells the two apart by everything assigned to the field.
 * The sizeof checks the types without evaluating anything; the store itself
 * is a memcpy, which compiles to one store and is safe under C's aliasing
 * rules whatever the pointer type.
 */
static inline void gc_wb_ptr_slot(void *slot, const void *newval) {
    memcpy(slot, &newval, sizeof newval);
}
#define GC_WB_PTR_AT(lv, newval) \
    do { (void)sizeof((lv) = (newval)); gc_wb_ptr_slot(&(lv), (newval)); } while (0)
#define GC_WB_PTR(obj, field, newval) GC_WB_PTR_AT((obj)->field, newval)

/* Scratch memory (see above): gc_alloc_scratch is defined by the backend. */
#define CURRY_NEW_SCRATCH(T)      ((T *)gc_alloc_scratch(sizeof(T)))

/*
 * gc_wb_slot_atomic_relaxed: the same barrier for a slot that another thread
 * reads without a lock -- GLOBAL_ENV's vals[] (env.c, vm.c OP_STORE_GLOBAL)
 * and TVar.value (stm.c). The store is atomic-relaxed so it is not a data
 * race; the ordering readers need comes from each caller's own version or
 * seqlock counter (issues #153, #210).
 *
 * C-only (see the stdatomic.h include guard above).
 */
#ifndef __cplusplus
static inline void gc_wb_slot_atomic_relaxed(val_t *slot, val_t newval) {
    atomic_store_explicit((_Atomic val_t *)slot, newval, memory_order_relaxed);
}
/* The same for a pointer that is not a val_t (env.c's frame arrays). */
static inline void gc_wb_ptr_slot_atomic_relaxed(void *slot, void *newval) {
    atomic_store_explicit((void *_Atomic *)slot, newval, memory_order_relaxed);
}
/* Release and acquire versions for a pointer that publishes an object another
 * thread then reads through (vm.c's global cache: the pointer is to a cell,
 * and the reader must see the cell's value as initialised). */
static inline void gc_wb_ptr_slot_atomic_release(void *slot, void *newval) {
    atomic_store_explicit((void *_Atomic *)slot, newval, memory_order_release);
}
static inline void *gc_ptr_slot_load_acquire(void *slot) {
    return atomic_load_explicit((void *_Atomic *)slot, memory_order_acquire);
}
#endif

#endif /* CURRY_GC_H */
