#ifndef CURRY_GC_OWN_H
#define CURRY_GC_OWN_H

/*
 * gc_own.h: the inline part of curry's own collector (CURRY_GC=own).
 * Included only by src/gc.h, never directly. The collector is in src/gc/
 * (own-collector-design-2026-12-26.md).
 *
 * Allocation fast path (design note, section 3): each thread allocates from
 * a run of free slots per segment kind and size class, by moving a cursor;
 * everything else is gc_own_alloc_slow. C++ files take the slow path every
 * time: a C _Thread_local is not reliably reachable from C++, and C++ code
 * in curry allocates little.
 */

#ifndef CURRY_GC_H
#error "include gc.h, not gc_own.h"
#endif

/* Segment kinds, as SegKind in src/gc/seg.h. */
enum {
    GC_K_OBJECT = 1, GC_K_ATOMIC, GC_K_SCRATCH, GC_K_UNCOLLECTABLE, GC_K_PAIR, GC_K_FLONUM,
    GC_K_SRCPAIR,
    GC_K_N
};
#define GC_OWN_NCLASS    48      /* at least the segment layer's class count */
#define GC_OWN_SMALL_MAX 8192

typedef struct { char *cursor, *limit; } GcRun;

#ifdef __cplusplus
extern "C" {
#endif
extern unsigned char gc_own_class_of[GC_OWN_SMALL_MAX / 16 + 1];
extern unsigned int  gc_own_class_size[GC_OWN_NCLASS];
void *gc_own_alloc_slow(int kind, size_t n);
void *gc_own_alloc_uncollectable(size_t n);
void  gc_own_free(void *p);
void *gc_own_realloc(void *p, size_t n);
void  gc_own_collect(void);
#ifdef __cplusplus
}
#endif

#ifndef __cplusplus
/* pthread_create, in C files that include gc.h, keeps the start argument
 * alive until the new thread calls gc_register_thread (or ends): until then
 * the argument is only in the new thread's registers, which no collection
 * scans. Boehm's gc.h does the same with GC_pthread_create. The new thread
 * is not registered by this: a thread that never touches the heap stays
 * unregistered, and costs collections nothing. */
int gc_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg);
#define pthread_create gc_pthread_create

/* This thread's runs, [kind * GC_OWN_NCLASS + class]; NULL until the thread
 * is registered. */
extern _Thread_local GcRun *gc_own_runs;

static inline void *gc_own_alloc(int kind, size_t n) {
    GcRun *runs = gc_own_runs;
    if (n <= GC_OWN_SMALL_MAX && runs) {
        unsigned c = gc_own_class_of[(n + 15) >> 4];
        GcRun *r = &runs[kind * GC_OWN_NCLASS + c];
        char *p = r->cursor;
        size_t sz = gc_own_class_size[c];
        if ((size_t)(r->limit - p) >= sz) { r->cursor = p + sz; return p; }
    }
    return gc_own_alloc_slow(kind, n);
}
#else
static inline void *gc_own_alloc(int kind, size_t n) { return gc_own_alloc_slow(kind, n); }
#endif

static inline void *gc_alloc(size_t n)                { GC_STRESS_POINT(); return gc_own_alloc(GC_K_OBJECT, n); }
static inline void *gc_alloc_atomic(size_t n)         { GC_STRESS_POINT(); return gc_own_alloc(GC_K_ATOMIC, n); }
static inline void *gc_alloc_scratch(size_t n)        { GC_STRESS_POINT(); return gc_own_alloc(GC_K_SCRATCH, n); }
static inline void *gc_alloc_pair(size_t n)           { GC_STRESS_POINT(); return gc_own_alloc(GC_K_PAIR, n); }
static inline void *gc_alloc_flonum(size_t n)         { GC_STRESS_POINT(); return gc_own_alloc(GC_K_FLONUM, n); }
static inline void *gc_alloc_srcpair(size_t n)        { GC_STRESS_POINT(); return gc_own_alloc(GC_K_SRCPAIR, n); }
static inline void *gc_realloc(void *p, size_t n)     { GC_STRESS_POINT(); return gc_own_realloc(p, n); }
static inline void *gc_alloc_uncollectable(size_t n)  { GC_STRESS_POINT(); return gc_own_alloc_uncollectable(n); }
static inline void  gc_free(void *p)                  { gc_own_free(p); }
static inline void  gc_collect(void)                  { gc_own_collect(); }
/* The marker ignores words outside its segments; the complement of a heap
 * address is never inside one (the table covers 48-bit addresses). */
static inline void *gc_hide_pointer(void *p)   { return (void *)~(uintptr_t)p; }
static inline void *gc_reveal_pointer(void *h) { return (void *)~(uintptr_t)h; }

#endif
