/*
 * own_heap.c: allocation and sweeping for curry's own collector.
 *
 * A thread allocates from runs of free slots in segments it owns
 * (gc_own.h's fast path; design note section 3). Here: the next run in the
 * same segment (no lock), another segment under heap_lock (partly free
 * ones first, then empty ones, then a new mapping), large objects,
 * uncollectable objects, gc_free and gc_realloc. The sweep runs inside the
 * pause, after marking: allocated := marked for every segment, and the
 * lists of partly free and empty segments are rebuilt. (The lazy sweep of
 * the draft is a later optimisation.)
 */

#include "own.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

unsigned char gc_own_class_of[GC_OWN_SMALL_MAX / 16 + 1];
unsigned int  gc_own_class_size[GC_OWN_NCLASS];

/* All small segments, for marking and sweeping: an mmap array, so that the
 * collector never needs malloc while threads are stopped. Under heap_lock. */
static SegDesc **all_segs;
static size_t    n_segs, cap_segs;
static SegDesc  *partial[GC_K_N][GC_OWN_NCLASS];   /* collectable, some slots free */
static SegDesc  *empty_segs;                       /* no object allocated */
static size_t    empty_seg_bytes;                  /* SEG_SIZE per segment on it */
static SegDesc  *large_objs;                       /* linked through next */
static SegDesc  *dead_large;                       /* freed after the pause */
/* Dead large mappings kept for reuse, so that a program making many large
 * objects of similar size (bignums, long strings and vectors) does not map
 * and unmap one each time. Bit 0 of a cached mapping's alloc bitmap is
 * clear, so marking ignores pointers into it. The cache holds at most
 * LARGE_CACHE_MIN bytes of mappings, or four times the allocation between
 * collections if that is more (a mapping is up to 64 KB for an object of
 * just over 8 KB, and what one cycle frees is what the next one needs).
 * It never holds more than was already mapped, and a mapping unused for
 * LARGE_CACHE_AGE collections is unmapped. */
#define LARGE_CACHE_MIN ((size_t)64 << 20)
#define LARGE_CACHE_AGE 4
static SegDesc  *large_cache;
static size_t    large_cache_bytes;
static uint64_t  sweeps;                           /* collections so far */
static SegDesc  *uncoll_hint[GC_OWN_NCLASS];

/* Accounting, under heap_lock unless atomic. */
static _Atomic size_t alloc_since_gc;   /* bytes handed out since the last collection */
static _Atomic size_t total_alloc;
static size_t mapped_bytes, live_bytes;
static size_t threshold;
static size_t min_heap = (size_t)32 << 20;
static int    divisor = 3;
static size_t max_heap;                 /* 0: no limit; under heap_lock */
static atomic_bool have_cap;            /* max_heap != 0, readable without the lock */
/* Set (under heap_lock) when the heap maps new memory near the max-heap
 * cap, so that a collection comes before the cap is reached: the
 * allocation count alone can lag behind the mapped size (a large object
 * counts its pages, but maps up to 64 KB, and the large cache holds dead
 * mappings). Cleared by a collection, and not re-checked after it: small
 * segments stay mapped when their objects die, so after a peak the mapped
 * size stays near the cap while the heap reuses those segments, and a
 * re-check would start a collection at every segment refill
 * (tests/gc_cap_peak_tests.scm). */
static atomic_bool near_cap;
static void note_mapped(void) {
    size_t cap = max_heap;
    if (!cap) return;
    /* Cached large mappings and empty segments do not count: the heap can
     * reuse them, and over_max_heap unmaps them before the cap is reached. */
    size_t used = mapped_bytes - large_cache_bytes - empty_seg_bytes;
    size_t live = live_bytes < cap ? live_bytes : cap;
    if (used >= cap - (cap - live) / 4) atomic_store(&near_cap, true);
}

/* ── Init ───────────────────────────────────────────────────────────────── */

/* A size in bytes with an optional K, M or G, as Boehm reads
 * GC_INITIAL_HEAP_SIZE; 0 if it is not one. */
static size_t parse_size(const char *s) {
    char *end;
    unsigned long long n = strtoull(s, &end, 10);
    if (end == s) return 0;
    unsigned shift = 0;
    switch (*end) {
    case 'k': case 'K': shift = 10; end++; break;
    case 'm': case 'M': shift = 20; end++; break;
    case 'g': case 'G': shift = 30; end++; break;
    default: break;
    }
    if (*end || n > (SIZE_MAX >> shift)) return 0;
    return (size_t)n << shift;
}

bool own_heap_init(void) {
    if (!seg_init() || seg_class_count() > GC_OWN_NCLASS) return false;
    for (unsigned c = 0; c < seg_class_count(); c++) gc_own_class_size[c] = (unsigned)seg_class_size(c);
    for (size_t q = 0; q <= GC_OWN_SMALL_MAX / 16; q++)
        gc_own_class_of[q] = (unsigned char)seg_class_for(q * 16);
    const char *s = getenv("GC_INITIAL_HEAP_SIZE");
    if (s && parse_size(s) > 0) min_heap = parse_size(s);
    s = getenv("GC_FREE_SPACE_DIVISOR");
    if (s && atoi(s) > 0) divisor = atoi(s);
    threshold = min_heap;
    return true;
}

static void add_seg(SegDesc *d) {
    if (n_segs == cap_segs) {
        size_t nc = cap_segs ? cap_segs * 2 : 1024;
        SegDesc **na = mmap(NULL, nc * sizeof *na, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANON, -1, 0);
        if (na == MAP_FAILED) gc_out_of_memory_exit(nc * sizeof *na);
        if (all_segs) {
            memcpy(na, all_segs, n_segs * sizeof *na);
            munmap(all_segs, cap_segs * sizeof *na);
        }
        all_segs = na;
        cap_segs = nc;
    }
    all_segs[n_segs++] = d;
    mapped_bytes += SEG_SIZE;
    note_mapped();
}

/* ── Collection trigger ─────────────────────────────────────────────────── */

static void maybe_collect(GcThread *t) {
    if (t->pending_bytes) {
        atomic_fetch_add(&alloc_since_gc, t->pending_bytes);
        atomic_fetch_add(&total_alloc, t->pending_bytes);
        t->pending_bytes = 0;
    }
    if (own_collection_due()) own_collect_if_due();
}

/* Read under collect_lock by own_collect_if_due. */
bool own_collection_due(void) {
    return atomic_load(&alloc_since_gc) >= threshold || atomic_load(&near_cap);
}

static void large_cache_drop(SegDesc *d);

/* An empty segment off the list, or NULL. heap_lock held. */
static SegDesc *take_empty(void) {
    SegDesc *d = empty_segs;
    if (d) { empty_segs = d->next; empty_seg_bytes -= SEG_SIZE; }
    return d;
}

/* Unmap empty segments until `need` more bytes fit under the cap, or none
 * is left. They leave all_segs in one pass. heap_lock held, threads
 * running (no collection is scanning all_segs). */
static void release_empty_segments(size_t need) {
    SegDesc *gone = NULL;
    while (mapped_bytes + need > max_heap && empty_segs) {
        SegDesc *d = take_empty();
        d->flags |= 1;                     /* leaving all_segs */
        d->next = gone;
        gone = d;
        mapped_bytes -= SEG_SIZE;
    }
    if (!gone) return;
    size_t j = 0;
    for (size_t i = 0; i < n_segs; i++)
        if (!(all_segs[i]->flags & 1)) all_segs[j++] = all_segs[i];
    n_segs = j;
    while (gone) {
        SegDesc *d = gone;
        gone = d->next;
        seg_free(d);
    }
}

/* Called with heap_lock held, threads running. Before the cap is declared
 * reached, cached large mappings and then empty segments are unmapped. */
static void over_max_heap(size_t need) {
    if (!max_heap) return;
    while (mapped_bytes + need > max_heap && large_cache) large_cache_drop(large_cache);
    if (mapped_bytes + need > max_heap) release_empty_segments(need);
    if (mapped_bytes + need > max_heap) gc_out_of_memory_exit(need);
}

/* ── Runs ───────────────────────────────────────────────────────────────── */

static void set_run(GcThread *t, int ix, SegDesc *d, unsigned s, unsigned e) {
    size_t sz = d->obj_size;
    t->rs[ix].run_start = s;
    t->runs[ix].cursor = (char *)(d->base + (uintptr_t)s * sz);
    t->runs[ix].limit  = (char *)(d->base + (uintptr_t)e * sz);
    if (own_kind_scanned(d->kind)) memset(t->runs[ix].cursor, 0, (size_t)(e - s) * sz);
    t->pending_bytes += (size_t)(e - s) * sz;
}

/* Set the allocated bits for the used part of run ix. */
static void flush_run(GcThread *t, int ix) {
    SegDesc *d = t->rs[ix].seg;
    if (!d || !t->runs[ix].cursor) return;
    unsigned used_end = (unsigned)(((uintptr_t)t->runs[ix].cursor - d->base) / d->obj_size);
    bm_set_range(d->alloc, t->rs[ix].run_start, used_end);
    t->rs[ix].run_start = used_end;
}

/* The next run in the current segment; false (and the segment let go) if
 * there is none. */
static bool next_run(GcThread *t, int ix) {
    SegDesc *d = t->rs[ix].seg;
    if (!d) return false;
    flush_run(t, ix);
    unsigned from = t->runs[ix].cursor
        ? (unsigned)(((uintptr_t)t->runs[ix].cursor - d->base) / d->obj_size) : 0;
    unsigned s, e;
    if (bm_next_clear_run(d->alloc, d->nobj, from, &s, &e)) { set_run(t, ix, d, s, e); return true; }
    d->owner = NULL;
    t->rs[ix].seg = NULL;
    t->runs[ix].cursor = t->runs[ix].limit = NULL;
    return false;
}

static void take_segment(GcThread *t, int kind, unsigned c, int ix) {
    own_lock(&heap_lock);
    SegDesc *d = partial[kind][c];
    if (d) partial[kind][c] = d->next;
    else if ((d = take_empty())) seg_reset_small(d, (SegKind)kind, c);
    else {
        over_max_heap(SEG_SIZE);
        d = seg_new_small((SegKind)kind, c);
        if (!d) gc_out_of_memory_exit(SEG_SIZE);
        add_seg(d);
    }
    d->next = NULL;
    d->owner = t;
    pthread_mutex_unlock(&heap_lock);
    t->rs[ix].seg = d;
    t->runs[ix].cursor = t->runs[ix].limit = NULL;
    unsigned s, e;
    if (bm_next_clear_run(d->alloc, d->nobj, 0, &s, &e)) set_run(t, ix, d, s, e);
}

/* ── Large objects ──────────────────────────────────────────────────────── */

/* Unmap a cached mapping and take it off the cache. heap_lock held. */
static void large_cache_drop(SegDesc *d) {
    for (SegDesc **pp = &large_cache; *pp; pp = &(*pp)->next)
        if (*pp == d) { *pp = d->next; break; }
    large_cache_bytes -= d->span;
    mapped_bytes -= d->span;
    seg_free(d);
}

/* A cached mapping of exactly the span n needs, taken off the cache. */
static SegDesc *large_from_cache(size_t n) {
    size_t span = (n + SEG_SIZE - 1) & ~(size_t)(SEG_SIZE - 1);
    for (SegDesc **pp = &large_cache; *pp; pp = &(*pp)->next) {
        SegDesc *d = *pp;
        if (d->span != span) continue;
        *pp = d->next;
        large_cache_bytes -= d->span;
        return d;
    }
    return NULL;
}

static void *alloc_large(int kind, size_t n) {
    own_lock(&heap_lock);
    SegDesc *d = large_from_cache(n);
    if (d) {
        d->kind     = (uint8_t)kind;
        d->obj_size = n;
        memset(d->mark, 0, sizeof d->mark);
        /* The scanned kinds return zeroed memory (gc.h). */
        if (kind != SEG_ATOMIC) memset((void *)d->base, 0, n);
        bm_set(d->alloc, 0);
    } else {
        over_max_heap((n + SEG_SIZE - 1) & ~(size_t)(SEG_SIZE - 1));   /* the span mapped */
        d = seg_new_large((SegKind)kind, n);
        if (!d) gc_out_of_memory_exit(n);
        mapped_bytes += d->span;
        note_mapped();
    }
    d->next = large_objs;
    large_objs = d;
    pthread_mutex_unlock(&heap_lock);
    /* Count the pages the object uses, not the whole span: untouched pages
     * of a mapping cost nothing, and a 9 KB object would otherwise count as
     * 64 KB towards the next collection. */
    atomic_fetch_add(&alloc_since_gc, (n + 4095) & ~(size_t)4095);
    atomic_fetch_add(&total_alloc, n);
    return (void *)d->base;
}

/* ── The slow path ──────────────────────────────────────────────────────── */

/* Would a new mapping for an n-byte large object pass the cap, counting
 * cached large mappings and empty segments as free? Takes heap_lock. */
static bool large_needs_collection(size_t n) {
    if (!atomic_load(&have_cap)) return false;   /* no cap: no lock taken */
    own_lock(&heap_lock);
    bool r = false;
    if (max_heap) {
        size_t span = (n + SEG_SIZE - 1) & ~(size_t)(SEG_SIZE - 1);
        size_t used = mapped_bytes - large_cache_bytes - empty_seg_bytes;
        r = span > max_heap || used > max_heap - span;
    }
    pthread_mutex_unlock(&heap_lock);
    return r;
}

/* The slow path changes the thread's segment bitmaps without a lock, so
 * the collector does not suspend a thread inside it (in_alloc); it is a
 * safe point at both ends instead. */
static void *alloc_slow(GcThread *t, int kind, size_t n) {
    if (n > GC_OWN_SMALL_MAX) {
        maybe_collect(t);
        /* A large object that would not fit under the cap even with the
         * reusable memory given back: collect once first. Dead objects not
         * yet counted towards a collection may hold the room (the margin
         * near_cap leaves cannot cover one request larger than itself). */
        if (large_needs_collection(n)) gc_own_collect();
        return alloc_large(kind, n);
    }
    unsigned c = gc_own_class_of[(n + 15) >> 4];
    int ix = kind * GC_OWN_NCLASS + (int)c;
    size_t sz = gc_own_class_size[c];
    for (;;) {
        GcRun *r = &t->runs[ix];
        if (r->cursor && r->cursor <= r->limit && (size_t)(r->limit - r->cursor) >= sz) {
            char *p = r->cursor;
            r->cursor = p + sz;
            return p;
        }
        if (next_run(t, ix)) continue;
        maybe_collect(t);
        take_segment(t, kind, c, ix);
    }
}

void *gc_own_alloc_slow(int kind, size_t n) {
    GcThread *t = gc_self;
    if (!t) { gc_register_thread(); t = gc_self; }
#ifndef NDEBUG
    if (t->park_depth) {
        fputs("curry: heap allocation between gc_thread_park and gc_thread_unpark\n", stderr);
        abort();
    }
#endif
    if (atomic_load(&gc_stop_flag)) gc_safepoint();
    t->in_alloc = 1;
    atomic_signal_fence(memory_order_seq_cst);
    void *p = alloc_slow(t, kind, n);
    atomic_signal_fence(memory_order_seq_cst);
    t->in_alloc = 0;
    if (atomic_load(&gc_stop_flag)) gc_safepoint();   /* p is in a register or on the stack */
    return p;
}

/* ── Uncollectable objects ──────────────────────────────────────────────── */

void *gc_own_alloc_uncollectable(size_t n) {
    if (!gc_self) gc_register_thread();
    if (n > GC_OWN_SMALL_MAX) return alloc_large(SEG_UNCOLLECTABLE, n);
    unsigned c = gc_own_class_of[(n + 15) >> 4];
    own_lock(&heap_lock);
    SegDesc *d = uncoll_hint[c];
    unsigned s = 0, e;
    if (!d || !bm_next_clear_run(d->alloc, d->nobj, 0, &s, &e)) {
        d = NULL;
        for (size_t i = 0; i < n_segs; i++) {
            SegDesc *x = all_segs[i];
            if (x->kind == SEG_UNCOLLECTABLE && x->cls == c &&
                bm_next_clear_run(x->alloc, x->nobj, 0, &s, &e)) { d = x; break; }
        }
        if (!d) {
            if ((d = take_empty())) seg_reset_small(d, SEG_UNCOLLECTABLE, c);
            else {
                over_max_heap(SEG_SIZE);
                d = seg_new_small(SEG_UNCOLLECTABLE, c);
                if (!d) gc_out_of_memory_exit(SEG_SIZE);
                add_seg(d);
            }
            d->next = NULL;
            s = 0;
        }
        uncoll_hint[c] = d;
    }
    bm_set(d->alloc, s);
    void *p = (void *)(d->base + (uintptr_t)s * d->obj_size);
    memset(p, 0, d->obj_size);
    pthread_mutex_unlock(&heap_lock);
    atomic_fetch_add(&total_alloc, d->obj_size);
    return p;
}

void gc_own_free(void *p) {
    if (!p) return;
    SegDesc *d = seg_lookup((uintptr_t)p);
    if (!d || d->kind != SEG_UNCOLLECTABLE) return;    /* collectable: reclaimed when dead */
    own_lock(&heap_lock);
    unsigned i;
    if (seg_object_start(d, (uintptr_t)p, &i) == p) {
        if (d->cls == SEG_CLASS_LARGE) {
            for (SegDesc **pp = &large_objs; *pp; pp = &(*pp)->next)
                if (*pp == d) { *pp = d->next; break; }
            mapped_bytes -= d->span;
            seg_free(d);
        } else {
            bm_clear(d->alloc, i);
        }
    }
    pthread_mutex_unlock(&heap_lock);
}

void *gc_own_realloc(void *p, size_t n) {
    if (!p) return gc_alloc(n);
    if (n == 0) { gc_own_free(p); return NULL; }
    /* Not seg_object_start: an object in a thread's current run has no
     * allocated bit yet. p must be the start of a slot. */
    SegDesc *d = seg_lookup((uintptr_t)p);
    if (!d || (uintptr_t)p < d->base || ((uintptr_t)p - d->base) % d->obj_size != 0 ||
        ((uintptr_t)p - d->base) / d->obj_size >= (d->cls == SEG_CLASS_LARGE ? 1u : d->nobj)) {
        fputs("curry: gc_realloc of memory that is not the start of a heap object\n", stderr);
        abort();
    }
    size_t old = d->obj_size;
    void *q = d->kind == SEG_UNCOLLECTABLE ? gc_own_alloc_uncollectable(n)
                                           : gc_own_alloc_slow(d->kind, n);
    memcpy(q, p, old < n ? old : n);
    if (d->kind == SEG_UNCOLLECTABLE) gc_own_free(p);
    return q;
}

/* ── Collection support (all locks held, threads stopped) ───────────────── */

void own_flush_runs(GcThread *t) {
    for (int ix = 0; ix < GC_K_N * GC_OWN_NCLASS; ix++) flush_run(t, ix);
}

void own_drop_runs(GcThread *t) {
    for (int ix = 0; ix < GC_K_N * GC_OWN_NCLASS; ix++) {
        if (t->rs[ix].seg) t->rs[ix].seg->owner = NULL;
        t->rs[ix].seg = NULL;
        t->runs[ix].cursor = t->runs[ix].limit = NULL;
    }
}

void own_release_runs(GcThread *t) {
    own_lock(&heap_lock);
    own_flush_runs(t);
    own_drop_runs(t);
    if (t->pending_bytes) {
        atomic_fetch_add(&alloc_since_gc, t->pending_bytes);
        atomic_fetch_add(&total_alloc, t->pending_bytes);
        t->pending_bytes = 0;
    }
    pthread_mutex_unlock(&heap_lock);
}

void own_mark_uncollectable(void (*mark_obj)(SegDesc *, unsigned)) {
    for (size_t i = 0; i < n_segs; i++) {
        SegDesc *d = all_segs[i];
        if (d->kind != SEG_UNCOLLECTABLE) continue;
        for (unsigned k = 0; k < d->nobj; k++)
            if (bm_test(d->alloc, k)) mark_obj(d, k);
    }
    for (SegDesc *d = large_objs; d; d = d->next)
        if (d->kind == SEG_UNCOLLECTABLE) mark_obj(d, 0);
}

void own_sweep(void) {
    memset(partial, 0, sizeof partial);
    empty_segs = NULL;
    empty_seg_bytes = 0;
    size_t live = 0;
    for (size_t i = 0; i < n_segs; i++) {
        SegDesc *d = all_segs[i];
        d->next = NULL;
        if (d->kind == SEG_UNCOLLECTABLE) {
            memset(d->mark, 0, sizeof d->mark);
            live += (size_t)bm_count(d->alloc, d->nobj) * d->obj_size;
            continue;
        }
        unsigned n = seg_sweep(d);
        live += (size_t)n * d->obj_size;
        /* A segment a thread allocates from stays its own: its current run
         * [cursor, limit) has no allocated bits, and a thread suspended in
         * the inline fast path finishes its allocation from that run when
         * it resumes. */
        if (d->owner) continue;
        if (n == 0) { d->next = empty_segs; empty_segs = d; empty_seg_bytes += SEG_SIZE; }
        else if (n < d->nobj) { d->next = partial[d->kind][d->cls]; partial[d->kind][d->cls] = d; }
    }
    for (SegDesc **pp = &large_objs; *pp;) {
        SegDesc *d = *pp;
        if (d->kind == SEG_UNCOLLECTABLE || bm_test(d->mark, 0)) {
            memset(d->mark, 0, sizeof d->mark);
            live += d->obj_size;
            pp = &d->next;
        } else {
            *pp = d->next;
            d->next = dead_large;
            dead_large = d;
        }
    }
    live_bytes = live;
    sweeps++;
    size_t grow = live * 3 / (size_t)divisor;
    threshold = grow > min_heap ? grow : min_heap;
    atomic_store(&alloc_since_gc, 0);
}

/* Threads run again; heap_lock still held. Now free may be called. */
void own_after_collection(void) {
    /* Unmap cached mappings that have not been reused for a while. */
    for (SegDesc **pp = &large_cache; *pp;) {
        SegDesc *d = *pp;
        if (sweeps - d->epoch < LARGE_CACHE_AGE) { pp = &d->next; continue; }
        *pp = d->next;
        large_cache_bytes -= d->span;
        mapped_bytes -= d->span;
        seg_free(d);
    }
    atomic_store(&near_cap, false);
    while (dead_large) {
        SegDesc *d = dead_large;
        dead_large = d->next;
        size_t cap = threshold > LARGE_CACHE_MIN / 4 ? threshold * 4 : LARGE_CACHE_MIN;
        if (d->kind != SEG_UNCOLLECTABLE && large_cache_bytes + d->span <= cap) {
            bm_clear(d->alloc, 0);        /* marking now ignores it */
            d->epoch = sweeps;
            d->next = large_cache;
            large_cache = d;
            large_cache_bytes += d->span;
            continue;
        }
        mapped_bytes -= d->span;
        seg_free(d);
    }
}

size_t own_live_bytes(void) { return live_bytes; }

/* ── Settings and statistics ────────────────────────────────────────────── */

void gc_set_max_heap(size_t bytes) {
    own_lock(&heap_lock);
    max_heap = bytes;
    atomic_store(&have_cap, bytes != 0);
    note_mapped();                         /* a lower cap: collect before the next mapping */
    pthread_mutex_unlock(&heap_lock);
}
void   gc_set_free_space_divisor(int n) { if (n > 0) divisor = n; }
void   gc_enable_incremental(void)      {}
bool   gc_is_incremental(void)          { return false; }
int    gc_parallel_markers(void)        { return 0; }
/* The heap's size is what it may fill before the next collection, or what
 * is mapped if that is more: Boehm maps its initial heap at once, this
 * collector maps segments as they are needed. */
static size_t heap_size(void) {
    size_t lim = live_bytes + threshold;
    return mapped_bytes > lim ? mapped_bytes : lim;
}
size_t gc_heap_size(void)               { return heap_size(); }
size_t gc_free_bytes(void)              { size_t h = heap_size(); return h > live_bytes ? h - live_bytes : 0; }
size_t gc_total_bytes(void)             { return atomic_load(&total_alloc); }
