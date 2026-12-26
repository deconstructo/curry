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

/* ── Segments ───────────────────────────────────────────────────────────── */

static SegDesc *seg_new(SegKind kind, size_t span, size_t obj_size, unsigned cls) {
    if (!seg_ok) return NULL;                     /* seg_init not done, or failed */
    SegDesc *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    void *mem = map_aligned(span);
    if (!mem) { free(d); return NULL; }
    /* The table covers 48-bit addresses; a kernel with larger ones (5-level
     * paging, 52-bit arm64) may return memory above them if asked to. */
    if (((uintptr_t)mem + span - 1) >> SEG_ADDR_BITS) { munmap(mem, span); free(d); return NULL; }
    d->base     = (uintptr_t)mem;
    d->span     = span;
    d->obj_size = obj_size;
    d->kind     = (uint8_t)kind;
    d->cls      = (uint8_t)cls;
    if (cls == SEG_CLASS_LARGE) {
        d->nobj = 1;
        bm_set(d->alloc, 0);
    } else {
        seg_reset_small(d, kind, cls);
    }
    pthread_mutex_lock(&seg_lock);
    bool ok = table_reserve(d->base, span);
    if (ok) table_set(d->base, span, d);
    pthread_mutex_unlock(&seg_lock);
    if (!ok) { munmap(mem, span); free(d); return NULL; }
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
    pthread_mutex_lock(&seg_lock);
    table_set(d->base, d->span, NULL);
    pthread_mutex_unlock(&seg_lock);
    munmap((void *)d->base, d->span);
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
