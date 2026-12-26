#ifndef CURRY_GC_BOEHM_H
#define CURRY_GC_BOEHM_H

/*
 * gc_boehm.h: the inline part of the Boehm GC backend. Included only by
 * src/gc.h, never directly (see the interface there).
 *
 * GC_THREADS before <gc/gc.h> also turns pthread_create into Boehm's
 * GC_pthread_create in every file that includes gc.h, which registers and
 * unregisters threads with Boehm by itself.
 */

#ifndef CURRY_GC_H
#error "include gc.h, not gc_boehm.h"
#endif

#define CURRY_GC_BOEHM 1
#define GC_THREADS
#include <gc/gc.h>

static inline void *gc_alloc(size_t n)                   { GC_STRESS_POINT(); return GC_MALLOC(n); }
static inline void *gc_alloc_atomic(size_t n)            { GC_STRESS_POINT(); return GC_MALLOC_ATOMIC(n); }
static inline void *gc_alloc_pair(size_t n)   { GC_STRESS_POINT(); return GC_MALLOC(n); }
static inline void *gc_alloc_flonum(size_t n) { GC_STRESS_POINT(); return GC_MALLOC_ATOMIC(n); }
static inline void *gc_realloc(void *p, size_t n)       { GC_STRESS_POINT(); return GC_REALLOC(p, n); }
static inline void *gc_alloc_uncollectable(size_t n)    { GC_STRESS_POINT(); return GC_MALLOC_UNCOLLECTABLE(n); }
static inline void  gc_free(void *p)                     { GC_FREE(p); }
static inline void  gc_collect(void)                     { GC_gcollect(); }
static inline void *gc_hide_pointer(void *p)   { return (void *)GC_HIDE_POINTER(p); }
static inline void *gc_reveal_pointer(void *h) { return (void *)GC_REVEAL_POINTER((GC_hidden_pointer)h); }
/* Boehm has no scratch kind: scratch memory is ordinary scanned memory. */
static inline void *gc_alloc_scratch(size_t n)           { return gc_alloc(n); }

#endif
