/*
 * seg.c: segments, the segment table, size classes, bitmaps (see seg.h).
 */

#define _DEFAULT_SOURCE          /* MAP_ANONYMOUS on glibc */
#include "seg.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif

/* ── The segment table ──────────────────────────────────────────────────────
 *
 * Two levels on the segment number (address >> SEG_SHIFT) of a 48-bit
 * address: 16 bits pick a second-level array, 16 bits an entry in it. Both
 * levels are mmap memory, not globals, so that a collector scanning curry's
 * data segments does not scan the table; untouched pages cost nothing. Words
 * with any of the top 16 bits set are never heap addresses. */

#define SEG_ADDR_BITS 48
#define L2_BITS       16
#define L1_BITS       (SEG_ADDR_BITS - SEG_SHIFT - L2_BITS)
#define L1_N          ((size_t)1 << L1_BITS)
#define L2_N          ((size_t)1 << L2_BITS)

typedef _Atomic(SegDesc *) SegEntry;

static _Atomic(SegEntry *) *seg_l1;          /* L1_N entries */
static pthread_mutex_t      seg_lock = PTHREAD_MUTEX_INITIALIZER;

static void *map_zero(size_t len) {
    void *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}

/* len bytes (a multiple of SEG_SIZE) aligned to SEG_SIZE: map SEG_SIZE more
 * and give back the unaligned head and tail. mmap returns page-aligned
 * memory and SEG_SIZE is a multiple of the page size (seg_init checks), so
 * both pieces are whole pages. */
static void *map_aligned(size_t len) {
    size_t total = len + SEG_SIZE;
    if (total < len) return NULL;
    char *p = map_zero(total);
    if (!p) return NULL;
    uintptr_t a = ((uintptr_t)p + SEG_SIZE - 1) & ~(uintptr_t)(SEG_SIZE - 1);
    size_t head = a - (uintptr_t)p;
    size_t tail = total - head - len;
    if (head) munmap(p, head);
    if (tail) munmap((char *)a + len, tail);
    return (void *)a;
}

SegDesc *seg_lookup(uintptr_t a) {
    if ((a >> SEG_ADDR_BITS) || !seg_l1) return NULL;
    SegEntry *l2 = atomic_load_explicit(&seg_l1[a >> (SEG_SHIFT + L2_BITS)], memory_order_acquire);
    if (!l2) return NULL;
    return atomic_load_explicit(&l2[(a >> SEG_SHIFT) & (L2_N - 1)], memory_order_acquire);
}

/* Map the second-level arrays that [base, base + span) needs. Caller holds
 * seg_lock. False if one cannot be mapped; the ones mapped stay (they are
 * never freed, and an empty one is harmless). Done before table_set, so that
 * a segment is never entered in part and then withdrawn while a lock-free
 * seg_lookup may have seen it. */
static bool table_reserve(uintptr_t base, size_t span) {
    for (uintptr_t s = base; s < base + span; s += SEG_SIZE) {
        size_t i1 = s >> (SEG_SHIFT + L2_BITS);
        if (atomic_load_explicit(&seg_l1[i1], memory_order_relaxed)) continue;
        SegEntry *l2 = map_zero(L2_N * sizeof(SegEntry));
        if (!l2) return false;
        atomic_store_explicit(&seg_l1[i1], l2, memory_order_release);
    }
    return true;
}

/* Enter d (or NULL) for every segment of [base, base + span). Caller holds
 * seg_lock, and table_reserve succeeded for the range when it was entered. */
static void table_set(uintptr_t base, size_t span, SegDesc *d) {
    for (uintptr_t s = base; s < base + span; s += SEG_SIZE) {
        SegEntry *l2 = atomic_load_explicit(&seg_l1[s >> (SEG_SHIFT + L2_BITS)], memory_order_relaxed);
        if (l2) atomic_store_explicit(&l2[(s >> SEG_SHIFT) & (L2_N - 1)], d, memory_order_release);
    }
}

/* ── Size classes ───────────────────────────────────────────────────────── */

#define SEG_MAX_CLASSES 64
static size_t  class_size[SEG_MAX_CLASSES];
static unsigned class_n;
static uint8_t class_of[SEG_SMALL_MAX / SEG_ALIGN + 1];   /* by ceil(n / 16) */

static void classes_init(void) {
    size_t s = SEG_ALIGN;
    class_n = 0;
    while (s < SEG_SMALL_MAX && class_n < SEG_MAX_CLASSES - 1) {
        class_size[class_n++] = s;
        size_t step = s < 128 ? SEG_ALIGN : (s / 8) & ~(size_t)(SEG_ALIGN - 1);
        s += step;
    }
    class_size[class_n++] = SEG_SMALL_MAX;
    unsigned c = 0;
    for (size_t q = 0; q <= SEG_SMALL_MAX / SEG_ALIGN; q++) {
        size_t n = q ? q * SEG_ALIGN : 1;
        while (class_size[c] < n) c++;
        class_of[q] = (uint8_t)c;
    }
}

unsigned seg_class_count(void)      { return class_n; }
size_t   seg_class_size(unsigned c) { return c < class_n ? class_size[c] : 0; }
unsigned seg_class_for(size_t n)    { return class_of[(n + SEG_ALIGN - 1) / SEG_ALIGN]; }

/* ── Init ───────────────────────────────────────────────────────────────── */

static pthread_once_t seg_once = PTHREAD_ONCE_INIT;
static bool seg_ok;       /* set once by seg_init_once; read after seg_init */

static void seg_init_once(void) {
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0 || (size_t)page > SEG_SIZE || SEG_SIZE % (size_t)page) return;
    seg_l1 = map_zero(L1_N * sizeof(*seg_l1));
    if (!seg_l1) return;
    classes_init();
    seg_ok = true;
}

bool seg_init(void) {
    pthread_once(&seg_once, seg_init_once);
    return seg_ok;
}

/* ── The region ─────────────────────────────────────────────────────────────
 *
 * Segments and large objects are spans of whole segments carved from chunks
 * of reserved address space (CHUNK_SEGS segments, or one span's size if that
 * is larger), so that a new segment or large object costs no system call. A
 * freed span joins its free neighbours and waits, by its length, in one of
 * NBINS bins: bin i holds spans of i + 1 segments, the last bin every span
 * of NBINS segments or more. There are two sets of bins: spans whose memory
 * is held, which are taken first, and spans given back or never used, so
 * that memory given back stays given back while held memory will do.
 * seg_trim gives the memory of free spans back to the system (madvise: the
 * address range stays reserved) and unmaps chunks that are wholly free and
 * given back. All under seg_lock.
 *
 * A free span's segments [tlo, thi) (counted from its first) may hold
 * memory and bytes other than zero; the others have never been used, or
 * were given back on Linux, and read as zero and hold nothing: they are
 * neither cleared nor given back. Joining keeps one such range, from the
 * first segment that may hold bytes to the last, so an untouched piece
 * between two touched ones counts as touched: for example a span given
 * back on Linux whose neighbours are both freed later. That over-counts
 * held memory (safe for the cap; the keep limit gives back sooner) and
 * clears zero pages on reuse. Two ranges per span would avoid it; it has
 * not shown in measurements.
 *
 * On macOS memory given back (MADV_FREE_REUSABLE) keeps its range and is
 * marked given_back; the part of it that a take uses is taken back
 * (MADV_FREE_REUSE) before it is written. When held memory joins a
 * given-back piece, the piece is taken back at the join, so a span is
 * either held or given back, never both.
 *
 * chunk->edge[i] is the free span whose first or last segment is i, or NULL:
 * set by span_link, cleared by span_unlink, so a span being freed finds its
 * free neighbours in two loads. Span records are malloc memory: the
 * collector frees segments only after threads run again (seg.h). */

#define CHUNK_SEGS 1024                          /* 64 MB */
#define NBINS      64

typedef struct Span  Span;
typedef struct Chunk Chunk;
struct Chunk {
    uintptr_t base;
    size_t    nseg, nfree;  /* segments; segments in free spans */
    Chunk    *next;
    Span    **edge;         /* nseg entries */
};
struct Span {
    Chunk   *chunk;
    size_t   first, nseg;   /* in segments, first counted from chunk->base */
    size_t   tlo, thi;      /* touched segments, from first; tlo == thi: none */
    uint64_t epoch;         /* seg_clock when last freed or joined */
    bool     committed;     /* the touched segments may hold memory */
    bool     given_back;    /* macOS: given back with MADV_FREE_REUSABLE */
    Span    *prev, *next;
};

static Chunk   *chunks;
static size_t   n_chunks;
static Span    *bins[2][NBINS];    /* [0]: holds memory, [1]: does not */
static uint64_t bin_mask[2];       /* bit i: bins[k][i] is not empty */
static uint64_t seg_clock;
static SegStats stats;

static unsigned bin_of(size_t nseg) { return nseg >= NBINS ? NBINS - 1 : (unsigned)(nseg - 1); }
static size_t   held(const Span *s) { return s->committed ? (s->thi - s->tlo) * SEG_SIZE : 0; }
static unsigned set_of(const Span *s) { return held(s) ? 0 : 1; }

static void span_link(Span *s) {
    unsigned b = bin_of(s->nseg), k = set_of(s);
    s->prev = NULL;
    s->next = bins[k][b];
    if (bins[k][b]) bins[k][b]->prev = s;
    bins[k][b] = s;
    bin_mask[k] |= (uint64_t)1 << b;
    s->chunk->edge[s->first] = s;
    s->chunk->edge[s->first + s->nseg - 1] = s;
    s->chunk->nfree += s->nseg;
    stats.free_committed += held(s);
}

static void span_unlink(Span *s) {
    unsigned b = bin_of(s->nseg), k = set_of(s);
    if (s->prev) s->prev->next = s->next;
    else bins[k][b] = s->next;
    if (s->next) s->next->prev = s->prev;
    if (!bins[k][b]) bin_mask[k] &= ~((uint64_t)1 << b);
    s->chunk->edge[s->first] = NULL;
    s->chunk->edge[s->first + s->nseg - 1] = NULL;
    s->chunk->nfree -= s->nseg;
    stats.free_committed -= held(s);
}

/* What a take gives: the span's place, the touched segments [tlo, thi)
 * counted from it, whether they held memory, and whether any of the
 * memory was given back (so it is new to the heap again). */
typedef struct { Chunk *chunk; size_t first, tlo, thi; bool committed, given_back; } Taken;

/* A free span of set k with at least nseg segments: the first of the
 * smallest exact bin that fits, or the smallest that fits in the last bin. */
static Span *span_find(unsigned k, size_t nseg) {
    unsigned b = bin_of(nseg);
    uint64_t m = bin_mask[k] & (~(uint64_t)0 << b);
    if (!m) return NULL;
    unsigned i = (unsigned)__builtin_ctzll(m);
    if (i < NBINS - 1) return bins[k][i];
    Span *s = NULL;
    for (Span *x = bins[k][i]; x; x = x->next)
        if (x->nseg >= nseg && (!s || x->nseg < s->nseg)) s = x;
    return s;
}

/* nseg segments from the start of a free span, one whose memory is held if
 * there is one. The rest of the span stays free. */
static bool span_take(size_t nseg, Taken *t) {
    Span *s = span_find(0, nseg);
    if (!s) s = span_find(1, nseg);
    if (!s) return false;
    span_unlink(s);
    size_t lo = s->tlo < nseg ? s->tlo : nseg, hi = s->thi < nseg ? s->thi : nseg;
    if (lo >= hi) lo = hi = 0;
    *t = (Taken){ s->chunk, s->first, lo, hi, s->committed && hi > lo, s->given_back && hi > lo };
#if defined(__APPLE__)
    /* Pages given back with MADV_FREE_REUSABLE are taken back before they
     * are written: those of this take only, so the rest still counts as
     * given back. */
    if (t->given_back)
        madvise((void *)(s->chunk->base + (s->first + lo) * SEG_SIZE),
                (hi - lo) * SEG_SIZE, MADV_FREE_REUSE);
#endif
    if (s->nseg > nseg) {
        s->first += nseg;
        s->nseg  -= nseg;
        s->tlo    = s->tlo > nseg ? s->tlo - nseg : 0;
        s->thi    = s->thi > nseg ? s->thi - nseg : 0;
        if (s->tlo >= s->thi) { s->tlo = s->thi = 0; s->given_back = false; }
        span_link(s);
    } else {
        free(s);
    }
    return true;
}

/* The touched range of two adjacent pieces, a (an segments) then b, as one. */
static void join_range(size_t an, size_t alo, size_t ahi, size_t blo, size_t bhi,
                       size_t *lo, size_t *hi) {
    if (alo == ahi && blo == bhi) { *lo = *hi = 0; return; }
    *lo = alo != ahi ? alo : an + blo;
    *hi = blo != bhi ? an + bhi : ahi;
}

/* Make [first, first + nseg) of c free, segments [tlo, thi) of it possibly
 * touched, joined with free neighbours. If no record can be allocated the
 * span is lost to reuse (not unmapped). */
static void span_put(Chunk *c, size_t first, size_t nseg, size_t tlo, size_t thi,
                     bool committed, bool given_back) {
    /* A free neighbour ends just before the span or starts just after it:
     * free spans do not overlap the span being freed. */
    Span *l = first > 0 ? c->edge[first - 1] : NULL;
    Span *r = first + nseg < c->nseg ? c->edge[first + nseg] : NULL;
    if (tlo >= thi) tlo = thi = 0;
    if (l) span_unlink(l);
    if (r) span_unlink(r);
#if defined(__APPLE__)
    bool any_held = (committed && !given_back && thi > tlo) ||
                    (l && l->committed && !l->given_back && l->thi > l->tlo) ||
                    (r && r->committed && !r->given_back && r->thi > r->tlo);
    if (any_held) {
        Span *g[2] = { l, r };
        for (int i = 0; i < 2; i++)
            if (g[i] && g[i]->given_back) {
                madvise((void *)(c->base + (g[i]->first + g[i]->tlo) * SEG_SIZE),
                        (g[i]->thi - g[i]->tlo) * SEG_SIZE, MADV_FREE_REUSE);
                g[i]->given_back = false;
                g[i]->committed  = true;
            }
    }
#endif
    if (l) {
        join_range(l->nseg, l->tlo, l->thi, tlo, thi, &tlo, &thi);
        first = l->first;
        nseg += l->nseg;
        committed |= l->committed; given_back |= l->given_back;
    }
    if (r) {
        join_range(nseg, tlo, thi, r->tlo, r->thi, &tlo, &thi);
        nseg += r->nseg;
        committed |= r->committed; given_back |= r->given_back;
    }
    Span *s = l ? l : r;
    if (l && r) free(r);
    if (!s) {
        s = malloc(sizeof *s);
        if (!s) return;
    }
    *s = (Span){ .chunk = c, .first = first, .nseg = nseg, .tlo = tlo, .thi = thi,
                 .epoch = seg_clock, .committed = committed && thi > tlo,
                 .given_back = given_back && thi > tlo };
    span_link(s);
}

/* Reserve a chunk for at least nseg segments, as one free span. */
static bool chunk_new(size_t nseg) {
    if (nseg < CHUNK_SEGS) nseg = CHUNK_SEGS;
    if (nseg > SIZE_MAX / SEG_SIZE - 1) return false;
    size_t len = nseg * SEG_SIZE;
    Chunk *c = calloc(1, sizeof *c);
    Span *s = malloc(sizeof *s);
    Span **edge = calloc(nseg, sizeof *edge);
    void *mem = c && s && edge ? map_aligned(len) : NULL;
    /* The table covers 48-bit addresses; a kernel with larger ones (5-level
     * paging, 52-bit arm64) may return memory above them if asked to. */
    if (mem && (((uintptr_t)mem + len - 1) >> SEG_ADDR_BITS)) { munmap(mem, len); mem = NULL; }
    if (!mem) { free(c); free(s); free(edge); return false; }
    c->base = (uintptr_t)mem;
    c->nseg = nseg;
    c->edge = edge;
    c->next = chunks;
    chunks = c;
    n_chunks++;
    *s = (Span){ .chunk = c, .first = 0, .nseg = nseg, .epoch = seg_clock };
    span_link(s);
    stats.reserved += len;
    stats.reservations++;
    return true;
}

/* Give the memory of a free span's touched segments back to the system.
 * On Linux private anonymous memory then reads as zero, so the span has no
 * touched segments left; elsewhere the pages may keep their bytes until
 * the system takes them, so they stay touched. */
static void span_give_back(Span *s) {
    if (!held(s)) return;
    void *p = (void *)(s->chunk->base + (s->first + s->tlo) * SEG_SIZE);
    size_t len = (s->thi - s->tlo) * SEG_SIZE;
    span_unlink(s);
#if defined(__APPLE__)
    if (madvise(p, len, MADV_FREE_REUSABLE) != 0) { span_link(s); return; }
    s->given_back = true;
#else
    if (madvise(p, len, MADV_DONTNEED) != 0) { span_link(s); return; }
#endif
    s->committed = false;
#if defined(__linux__)
    s->tlo = s->thi = 0;
#endif
    span_link(s);                          /* now in the other set */
}

void seg_trim(unsigned age, size_t keep) {
    pthread_mutex_lock(&seg_lock);
    /* span_give_back moves a span to the other set: take next first. */
    for (unsigned b = 0; b < NBINS; b++)
        for (Span *s = bins[0][b], *n; s; s = n) {
            n = s->next;
            if (seg_clock - s->epoch >= age) span_give_back(s);
        }
    /* Still more than keep: the largest spans first. */
    for (unsigned b = NBINS; b-- > 0 && stats.free_committed > keep;)
        for (Span *s = bins[0][b], *n; s && stats.free_committed > keep; s = n) {
            n = s->next;
            span_give_back(s);
        }
    /* Unmap chunks wholly free and holding nothing; one of the standard
     * size stays, so that a program that frees all and starts again does
     * not map again. */
    for (Chunk **pp = &chunks; *pp;) {
        Chunk *c = *pp;
        Span *s = c->edge[0];
        if (!s || s->first != 0 || s->nseg != c->nseg || held(s) ||
            (c->nseg == CHUNK_SEGS && n_chunks == 1)) {
            pp = &c->next;
            continue;
        }
        span_unlink(s);
        free(s);
        *pp = c->next;
        n_chunks--;
        stats.reserved -= c->nseg * SEG_SIZE;
        munmap((void *)c->base, c->nseg * SEG_SIZE);
        free(c->edge);
        free(c);
    }
    pthread_mutex_unlock(&seg_lock);
}

void seg_tick(void) {
    pthread_mutex_lock(&seg_lock);
    seg_clock++;
    pthread_mutex_unlock(&seg_lock);
}

void seg_stats(SegStats *out) {
    pthread_mutex_lock(&seg_lock);
    *out = stats;
    pthread_mutex_unlock(&seg_lock);
}

bool seg_held_fits(size_t span) {
    size_t nseg = (span + SEG_SIZE - 1) / SEG_SIZE;
    if (nseg == 0) return false;
    pthread_mutex_lock(&seg_lock);
    Span *s = span_find(0, nseg);
    /* Held memory will serve the whole take only if it covers it. */
    bool r = s && s->tlo == 0 && s->thi >= nseg;
    pthread_mutex_unlock(&seg_lock);
    return r;
}

/* ── Segments ───────────────────────────────────────────────────────────── */

static SegDesc *seg_new(SegKind kind, size_t span, size_t obj_size, unsigned cls) {
    if (!seg_ok) return NULL;                     /* seg_init not done, or failed */
    SegDesc *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    size_t nseg = span / SEG_SIZE;
    Taken t;
    pthread_mutex_lock(&seg_lock);
    bool ok = span_take(nseg, &t) || (chunk_new(nseg) && span_take(nseg, &t));
    pthread_mutex_unlock(&seg_lock);
    if (!ok) { free(d); return NULL; }
    /* Filled in before the table shows it: seg_lookup takes no lock. */
    d->base     = t.chunk->base + t.first * SEG_SIZE;
    d->span     = span;
    d->obj_size = obj_size;
    d->kind     = (uint8_t)kind;
    d->cls      = (uint8_t)cls;
    /* New to the heap unless all of it held memory already. */
    d->fresh    = !t.committed || t.given_back || t.tlo != 0 || t.thi != nseg;
    d->chunk    = t.chunk;
    if (cls == SEG_CLASS_LARGE) {
        d->nobj = 1;
        bm_set(d->alloc, 0);
    } else {
        seg_reset_small(d, kind, cls);
    }
    /* Only touched segments may hold bytes other than zero. */
    if (t.thi > t.tlo && cls == SEG_CLASS_LARGE && kind != SEG_ATOMIC && kind != SEG_FLONUM) {
        size_t lo = t.tlo * SEG_SIZE, hi = t.thi * SEG_SIZE;
        if (hi > obj_size) hi = obj_size;
        if (lo < hi) memset((void *)(d->base + lo), 0, hi - lo);
    }
    pthread_mutex_lock(&seg_lock);
    ok = table_reserve(d->base, span);
    if (ok) {
        table_set(d->base, span, d);
        stats.in_use += span;
    } else {
        /* Taken back already if it was given back: it is held now. */
        span_put(t.chunk, t.first, nseg, t.tlo, t.thi, t.committed || t.given_back, false);
    }
    pthread_mutex_unlock(&seg_lock);
    if (!ok) { free(d); return NULL; }
    return d;
}

SegDesc *seg_new_small(SegKind kind, unsigned cls) {
    if (cls >= class_n || kind <= SEG_FREE || kind >= SEG_KIND_N) return NULL;
    return seg_new(kind, SEG_SIZE, class_size[cls], cls);
}

void seg_reset_small(SegDesc *d, SegKind kind, unsigned cls) {
    size_t sz = class_size[cls];
    d->obj_size = sz;
    d->kind     = (uint8_t)kind;
    d->cls      = (uint8_t)cls;
    d->flags    = 0;
    d->owner    = NULL;
    d->epoch    = 0;
    d->next     = NULL;
    d->nobj     = (uint16_t)(SEG_SIZE / sz);
    d->recip    = (uint32_t)((((uint64_t)1 << 32) + sz - 1) / sz);
    memset(d->alloc, 0, sizeof d->alloc);
    memset(d->mark, 0, sizeof d->mark);
}

SegDesc *seg_new_large(SegKind kind, size_t n) {
    if (n == 0 || kind <= SEG_FREE || kind >= SEG_KIND_N) return NULL;
    size_t span = (n + SEG_SIZE - 1) & ~(SEG_SIZE - 1);
    if (span < n) return NULL;
    return seg_new(kind, span, n, SEG_CLASS_LARGE);
}

void seg_free(SegDesc *d) {
    if (!d) return;
    Chunk *c = d->chunk;
    size_t nseg = d->span / SEG_SIZE;
    pthread_mutex_lock(&seg_lock);
    table_set(d->base, d->span, NULL);
    span_put(c, (d->base - c->base) / SEG_SIZE, nseg, 0, nseg, true, false);
    stats.in_use -= d->span;
    pthread_mutex_unlock(&seg_lock);
    free(d);
}

/* ── Objects ────────────────────────────────────────────────────────────── */

void *seg_object_start(const SegDesc *d, uintptr_t a, unsigned *idx_out) {
    if (a < d->base) return NULL;
    uintptr_t off = a - d->base;
    unsigned i;
    if (d->cls == SEG_CLASS_LARGE) {
        if (off >= d->obj_size) return NULL;
        i = 0;
    } else {
        if (off >= SEG_SIZE) return NULL;
        /* Exact for off < 2^32 / obj_size, which holds: off < 2^16 and
         * obj_size <= 2^13. */
        i = (unsigned)(((uint64_t)off * d->recip) >> 32);
        if (i >= d->nobj) return NULL;
    }
    if (!bm_test(d->alloc, i)) return NULL;
    if (idx_out) *idx_out = i;
    return (void *)(d->base + (uintptr_t)i * d->obj_size);
}

void *seg_find_object(uintptr_t a, SegDesc **d_out, unsigned *idx_out) {
    SegDesc *d = seg_lookup(a);
    if (!d) return NULL;
    void *p = seg_object_start(d, a, idx_out);
    if (p && d_out) *d_out = d;
    return p;
}

unsigned seg_sweep(SegDesc *d) {
    memcpy(d->alloc, d->mark, sizeof d->alloc);
    memset(d->mark, 0, sizeof d->mark);
    return bm_count(d->alloc, d->nobj);
}

/* ── Bitmaps ────────────────────────────────────────────────────────────── */

void bm_set_range(uint64_t *bm, unsigned lo, unsigned hi) {
    while (lo < hi && (lo & 63)) bm_set(bm, lo++);
    while (lo + 64 <= hi) { bm[lo >> 6] = ~(uint64_t)0; lo += 64; }
    while (lo < hi) bm_set(bm, lo++);
}

/* The first bit at or after i, among the first n, whose value is `want`;
 * n if there is none. */
static unsigned bm_find(const uint64_t *bm, unsigned n, unsigned i, bool want) {
    while (i < n) {
        uint64_t w = want ? bm[i >> 6] : ~bm[i >> 6];
        w &= ~(uint64_t)0 << (i & 63);
        if (w) {
            unsigned j = (i & ~63u) + (unsigned)__builtin_ctzll(w);
            return j < n ? j : n;
        }
        i = (i & ~63u) + 64;
    }
    return n;
}

bool bm_next_clear_run(const uint64_t *bm, unsigned n, unsigned from,
                       unsigned *start, unsigned *end) {
    unsigned s = bm_find(bm, n, from, false);
    if (s >= n) return false;
    *start = s;
    *end = bm_find(bm, n, s, true);
    return true;
}

unsigned bm_count(const uint64_t *bm, unsigned n) {
    unsigned c = 0, w = 0;
    for (; (w + 1) * 64 <= n; w++) c += (unsigned)__builtin_popcountll(bm[w]);
    if (n & 63) c += (unsigned)__builtin_popcountll(bm[w] & (((uint64_t)1 << (n & 63)) - 1));
    return c;
}
