#ifndef CURRY_GC_SEG_H
#define CURRY_GC_SEG_H

/*
 * seg.h: the segment layer of curry's own collector (step 2 of
 * docs/thoughts/own-collector-design-2026-12-26.md, section 8; the design
 * of segments is in step4-own-collector-design-2026-12-22.md, section 5).
 *
 * The heap is made of segments of SEG_SIZE bytes, aligned to SEG_SIZE, so
 * the segment of an address is addr & ~(SEG_SIZE - 1). A small segment holds
 * objects of one size class and one kind; a large object has a mapping of
 * its own, a whole number of segments. Each segment, or large object, has a
 * descriptor kept apart from its memory, so that the memory is all objects.
 *
 * The segment table maps an address to its descriptor with two loads, so
 * that a conservative marker can decide whether a word points into the heap.
 *
 * Not yet used by curry: built into the tests (gc_seg) only. Thread safety:
 * seg_init once; seg_new_* and seg_free take a lock; seg_lookup takes none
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
    void     *owner;       /* the thread allocating from it, or NULL      */
    uint64_t  epoch;       /* free for the allocator                      */
    struct SegDesc *next;  /* free for the allocator's lists              */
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
 * bitmaps clear. NULL when out of memory. */
SegDesc *seg_new_small(SegKind kind, unsigned cls);
/* Make an existing small segment, with no allocated objects, hold objects
 * of another kind and class: bitmaps cleared, owner and links reset. The
 * memory is not cleared. */
void     seg_reset_small(SegDesc *d, SegKind kind, unsigned cls);
/* A new large object of n bytes (n > 0), its own mapping rounded up to whole
 * segments, entered in the table for every segment it covers, allocated bit
 * set. NULL when out of memory. */
SegDesc *seg_new_large(SegKind kind, size_t n);
/* Remove from the table and give the memory back to the system. */
void     seg_free(SegDesc *d);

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
