#ifndef CURRY_GC_SEG_H
#define CURRY_GC_SEG_H

/*
 * seg.h: the segment layer of curry's own collector (step 2 of
 * docs/thoughts/own-collector-design-2026-12-26.md, section 8; the design
 * of segments is in step4-own-collector-design-2026-12-22.md, section 5).
 *
 * The heap is made of segments of SEG_SIZE bytes, aligned to SEG_SIZE, so
 * the segment of an address is addr & ~(SEG_SIZE - 1). A small segment holds
 * objects of one size class and one kind; a large object has a span of
 * whole segments to itself. Segments and spans are carved from chunks of
 * reserved address space (the region, seg.c), and a freed span is joined
 * with its free neighbours and reused, so that making one costs no system
 * call; seg_trim gives free memory back. Each segment, or large object, has
 * a descriptor kept apart from its memory, so that the memory is all
 * objects.
 *
 * The segment table maps an address to its descriptor with two loads, so
 * that a conservative marker can decide whether a word points into the heap.
 *
 * Thread safety: seg_init once; seg_new_*, seg_free, seg_trim, seg_tick and
 * seg_stats take a lock; seg_lookup takes none
 * and may run beside seg_new_* (the table entries are atomic), and beside
 * seg_free of other segments. A lookup that can meet the segment being freed
 * would read a freed descriptor: the collector frees segments only while it
 * is the only thread looking up addresses (threads stopped, or after
 * marking).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SEG_SHIFT        16
#define SEG_SIZE         ((size_t)1 << SEG_SHIFT)        /* 64 KB */
#define SEG_ALIGN        16                              /* every object */
#define SEG_MAX_OBJS     (SEG_SIZE / SEG_ALIGN)          /* 4096 */
#define SEG_BITMAP_WORDS (SEG_MAX_OBJS / 64)             /* 64 */
#define SEG_SMALL_MAX    8192    /* larger objects are large objects */
#define SEG_CLASS_LARGE  0xff

/* Segment kinds (design note section 4). */
typedef enum {
    SEG_FREE = 0,
    SEG_OBJECT,          /* gc_alloc: scanned, zeroed              */
    SEG_ATOMIC,          /* gc_alloc_atomic: not scanned           */
    SEG_SCRATCH,         /* gc_alloc_scratch: scanned, zeroed      */
    SEG_UNCOLLECTABLE,   /* gc_alloc_uncollectable: a root         */
    SEG_PAIR,            /* pairs: scanned                         */
    SEG_FLONUM,          /* flonums: not scanned                   */
    SEG_SRCPAIR,         /* source pairs (a pair and its line): scanned */
    SEG_KIND_N
} SegKind;

typedef struct SegDesc {
    uintptr_t base;        /* first byte, SEG_SIZE-aligned                */
    size_t    span;        /* bytes mapped: SEG_SIZE, or more if large    */
    size_t    obj_size;    /* bytes per object; a large object's size     */
    uint32_t  recip;       /* ceil(2^32 / obj_size), small segments only  */
    uint16_t  nobj;        /* objects in the segment; 1 if large          */
    uint8_t   kind;        /* SegKind                                     */
    uint8_t   cls;         /* size class, or SEG_CLASS_LARGE              */
    uint8_t   flags;       /* free for the allocator                      */
    uint8_t   fresh;       /* set by seg_new_*: its memory was not in use */
                           /* since mapped or given back (seg_trim)       */
    void     *owner;       /* the thread allocating from it, or NULL      */
    uint64_t  epoch;       /* free for the allocator                      */
    struct SegDesc *next;  /* free for the allocator's lists              */
    void     *chunk;       /* seg.c's: the chunk it was carved from       */
    uint64_t  alloc[SEG_BITMAP_WORDS];  /* one bit per object: allocated  */
    uint64_t  mark[SEG_BITMAP_WORDS];   /* one bit per object: marked     */
} SegDesc;

/* Once, before anything else. False if the table cannot be mapped or the
 * page size is larger than SEG_SIZE. */
bool seg_init(void);

/* ── Size classes ───────────────────────────────────────────────────────── */

/* Multiples of 16 up to 128 bytes, then steps of at most 12.5% (rounded to
 * 16) up to SEG_SMALL_MAX. */
unsigned seg_class_count(void);
size_t   seg_class_size(unsigned cls);
/* The smallest class that holds n bytes (n <= SEG_SMALL_MAX; 0 counts as 1). */
unsigned seg_class_for(size_t n);

/* ── Segments ───────────────────────────────────────────────────────────── */

/* A new segment for objects of class cls, entered in the table, with its
 * bitmaps clear. Its memory may hold old bytes. NULL when out of memory. */
SegDesc *seg_new_small(SegKind kind, unsigned cls);
/* Make an existing small segment, with no allocated objects, hold objects
 * of another kind and class: bitmaps cleared, owner and links reset. The
 * memory is not cleared. */
void     seg_reset_small(SegDesc *d, SegKind kind, unsigned cls);
/* A new large object of n bytes (n > 0), a span of its own rounded up to
 * whole segments, entered in the table for every segment it covers,
 * allocated bit set. Its n bytes read as zero unless kind is SEG_ATOMIC or
 * SEG_FLONUM. NULL when out of memory. */
SegDesc *seg_new_large(SegKind kind, size_t n);
/* Remove from the table and make its span free for reuse. The memory stays
 * mapped until seg_trim gives it back. */
void     seg_free(SegDesc *d);

/* ── The region ─────────────────────────────────────────────────────────── */

typedef struct {
    size_t        reserved;        /* bytes of address space in chunks      */
    size_t        in_use;          /* bytes of spans given out by seg_new_* */
    size_t        free_committed;  /* bytes of free spans that may hold     */
                                   /* memory (an upper bound)               */
    unsigned long reservations;    /* chunks reserved so far                */
} SegStats;
void     seg_stats(SegStats *s);
/* Advance the clock that seg_free stamps free spans with (once per
 * collection). */
void     seg_tick(void);
/* Give back the memory of free spans freed `age` or more ticks ago, then
 * of more free spans, largest first, until at most `keep` bytes of free
 * spans hold memory. Then unmap chunks wholly free and given back (one
 * chunk of the standard size is kept). seg_trim(0, 0) gives back all. */
void     seg_trim(unsigned age, size_t keep);
/* True if a free span whose memory is held would serve a span of `span`
 * bytes whole, so taking it needs no new memory. */
bool     seg_held_fits(size_t span);

/* The descriptor of the segment holding address a, or NULL if a is not in a
 * segment of ours. Any word may be passed. */
SegDesc *seg_lookup(uintptr_t a);

/* The start of the allocated object that contains address a, in d, or NULL
 * (a is past the last object, or the object is not allocated). Interior
 * pointers count; a pointer one past an object's end belongs to the next
 * object (design note, decision C3). *idx_out, if given, is its index. */
void *seg_object_start(const SegDesc *d, uintptr_t a, unsigned *idx_out);
/* seg_lookup and seg_object_start in one. */
void *seg_find_object(uintptr_t a, SegDesc **d_out, unsigned *idx_out);

/* After marking: allocated := marked, marked := 0. Returns the number of
 * objects that stay allocated. */
unsigned seg_sweep(SegDesc *d);

/* ── Bitmaps ────────────────────────────────────────────────────────────── */

static inline bool bm_test(const uint64_t *bm, unsigned i) { return (bm[i >> 6] >> (i & 63)) & 1; }
static inline void bm_set(uint64_t *bm, unsigned i)        { bm[i >> 6] |= (uint64_t)1 << (i & 63); }
static inline void bm_clear(uint64_t *bm, unsigned i)      { bm[i >> 6] &= ~((uint64_t)1 << (i & 63)); }

/* Set bits [lo, hi). */
void     bm_set_range(uint64_t *bm, unsigned lo, unsigned hi);
/* The first run of clear bits at or after `from`, among the first n bits:
 * true and [*start, *end) if there is one. */
bool     bm_next_clear_run(const uint64_t *bm, unsigned n, unsigned from,
                           unsigned *start, unsigned *end);
/* Set bits among the first n. */
unsigned bm_count(const uint64_t *bm, unsigned n);

#endif
