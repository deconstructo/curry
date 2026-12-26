/*
 * test_gc_seg.c: unit tests for the segment layer of curry's own collector
 * (src/gc/seg.[ch]). Built from the sources directly, not from curry_core,
 * because curry does not use the segment layer yet.
 *
 * Covers the parts that are easy to get wrong (design draft, section 10):
 * the aligned mapping, the reciprocal used to find an object from an
 * interior address, at every size class and every offset; bitmap searches
 * at word and segment ends; large objects that cover several table entries;
 * words that are not heap addresses; and the table under several threads.
 */

#include "../src/gc/seg.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(cond, ...) do {                                         \
        if (!(cond)) {                                                \
            failures++;                                               \
            fprintf(stderr, "%s:%d: CHECK(%s) failed: ", __FILE__, __LINE__, #cond); \
            fprintf(stderr, __VA_ARGS__);                             \
            fputc('\n', stderr);                                      \
            if (failures > 20) exit(1);                               \
        }                                                             \
    } while (0)

static void test_classes(void) {
    unsigned n = seg_class_count();
    CHECK(n > 8 && n < 64, "class count %u", n);
    CHECK(seg_class_size(0) == 16, "first class %zu", seg_class_size(0));
    CHECK(seg_class_size(n - 1) == SEG_SMALL_MAX, "last class %zu", seg_class_size(n - 1));
    CHECK(seg_class_size(n) == 0, "class past the end");
    for (unsigned c = 0; c < n; c++) {
        size_t s = seg_class_size(c);
        CHECK(s % SEG_ALIGN == 0, "class %u size %zu not a multiple of 16", c, s);
        if (c == 0) continue;
        size_t p = seg_class_size(c - 1);
        CHECK(s > p, "class %u not larger than the one before", c);
        if (s <= 128) CHECK(s - p == 16, "class %u: step %zu below 128", c, s - p);
        else CHECK((s - p) * 8 <= p, "class %u: step %zu over 12.5%% of %zu", c, s - p, p);
    }
    for (size_t b = 0; b <= SEG_SMALL_MAX; b++) {
        unsigned c = seg_class_for(b);
        size_t need = b ? b : 1;
        CHECK(c < n && seg_class_size(c) >= need, "class_for(%zu) = %u too small", b, c);
        CHECK(c == 0 || seg_class_size(c - 1) < need, "class_for(%zu) = %u not the smallest", b, c);
    }
}

static void test_reciprocal_every_offset(void) {
    for (unsigned c = 0; c < seg_class_count(); c++) {
        SegDesc *d = seg_new_small(SEG_OBJECT, c);
        CHECK(d != NULL, "seg_new_small class %u", c);
        if (!d) continue;
        size_t size = seg_class_size(c);
        CHECK(d->nobj == SEG_SIZE / size, "class %u nobj %u", c, d->nobj);
        bm_set_range(d->alloc, 0, d->nobj);
        for (uintptr_t off = 0; off < SEG_SIZE; off++) {
            unsigned idx = 0;
            void *p = seg_object_start(d, d->base + off, &idx);
            if (off < (uintptr_t)d->nobj * size) {
                if (p != (void *)(d->base + (off / size) * size) || idx != off / size) {
                    CHECK(0, "class %u (size %zu) offset %lu: got index %u", c, size,
                          (unsigned long)off, idx);
                    break;
                }
            } else if (p != NULL) {
                CHECK(0, "class %u offset %lu in the tail resolved to an object", c,
                      (unsigned long)off);
                break;
            }
        }
        seg_free(d);
    }
}

static void test_alignment_and_lookup(void) {
    enum { N = 64 };
    SegDesc *d[N];
    for (int i = 0; i < N; i++) {
        d[i] = seg_new_small(i % 2 ? SEG_ATOMIC : SEG_OBJECT, (unsigned)i % seg_class_count());
        CHECK(d[i] != NULL, "seg_new_small %d", i);
        if (!d[i]) return;
        CHECK((d[i]->base & (SEG_SIZE - 1)) == 0, "segment %d not aligned: %lx", i,
              (unsigned long)d[i]->base);
        memset((void *)d[i]->base, 0xA5, SEG_SIZE);   /* writable, whole */
        CHECK(seg_lookup(d[i]->base) == d[i], "lookup of base %d", i);
        CHECK(seg_lookup(d[i]->base + 1) == d[i], "lookup of base+1 %d", i);
        CHECK(seg_lookup(d[i]->base + SEG_SIZE - 1) == d[i], "lookup of last byte %d", i);
    }
    for (int i = 0; i < N; i++) {
        SegDesc *after = seg_lookup(d[i]->base + SEG_SIZE);
        CHECK(after != d[i], "lookup one past segment %d gave the same segment", i);
    }
    for (int i = 0; i < N; i++) {
        uintptr_t b = d[i]->base;
        seg_free(d[i]);
        CHECK(seg_lookup(b) == NULL, "lookup after free %d", i);
    }
}

static void test_not_heap(void) {
    int local = 0;
    static int global;
    uintptr_t words[] = {
        0, 1, 16, (uintptr_t)&local, (uintptr_t)&global, (uintptr_t)&test_not_heap,
        (uintptr_t)1 << 48, ~(uintptr_t)0, ~(uintptr_t)0 << 47, (uintptr_t)0x0000ffffffffffffu,
    };
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++) {
        CHECK(seg_lookup(words[i]) == NULL, "word %lx looked like heap", (unsigned long)words[i]);
        CHECK(seg_find_object(words[i], NULL, NULL) == NULL, "word %lx found an object",
              (unsigned long)words[i]);
    }
}

static void test_object_start(void) {
    unsigned c = seg_class_for(32);
    SegDesc *d = seg_new_small(SEG_PAIR, c);
    CHECK(d != NULL, "pair segment");
    if (!d) return;
    CHECK(seg_class_size(c) == 32, "32-byte class is %zu", seg_class_size(c));
    uintptr_t b = d->base;
    CHECK(seg_find_object(b, NULL, NULL) == NULL, "unallocated object found");
    bm_set(d->alloc, 0);
    bm_set(d->alloc, 2);
    SegDesc *got = NULL;
    unsigned idx = 99;
    CHECK(seg_find_object(b + 31, &got, &idx) == (void *)b && got == d && idx == 0,
          "interior pointer of object 0");
    CHECK(seg_find_object(b + 32, NULL, NULL) == NULL,
          "one past object 0 is object 1, which is free");
    CHECK(seg_find_object(b + 64 + 8, NULL, &idx) == (void *)(b + 64) && idx == 2, "object 2");
    bm_set(d->mark, 2);
    unsigned live = seg_sweep(d);
    CHECK(live == 1, "sweep kept %u", live);
    CHECK(!bm_test(d->alloc, 0) && bm_test(d->alloc, 2), "sweep: allocated := marked");
    CHECK(bm_count(d->mark, d->nobj) == 0, "sweep cleared the marks");
    /* reuse for another class: offsets resolve with the new size */
    unsigned c2 = seg_class_for(48);
    seg_reset_small(d, SEG_OBJECT, c2);
    CHECK(d->obj_size == 48 && d->nobj == SEG_SIZE / 48 && d->kind == SEG_OBJECT,
          "reset to 48-byte objects");
    CHECK(bm_count(d->alloc, d->nobj) == 0, "reset clears the bitmaps");
    bm_set(d->alloc, 1);
    CHECK(seg_find_object(b + 48 + 47, NULL, &idx) == (void *)(b + 48) && idx == 1,
          "object 1 of the 48-byte class");
    seg_free(d);
}

static void test_large(void) {
    size_t n = 2 * SEG_SIZE + 100;       /* three segments */
    SegDesc *d = seg_new_large(SEG_ATOMIC, n);
    CHECK(d != NULL, "large object");
    if (!d) return;
    CHECK(d->span == 3 * SEG_SIZE && (d->base & (SEG_SIZE - 1)) == 0, "large span/alignment");
    memset((void *)d->base, 0x5A, n);
    uintptr_t probes[] = { 0, 1, SEG_SIZE - 1, SEG_SIZE, 2 * SEG_SIZE, n - 1 };
    for (size_t i = 0; i < sizeof probes / sizeof probes[0]; i++)
        CHECK(seg_find_object(d->base + probes[i], NULL, NULL) == (void *)d->base,
              "large interior offset %lu", (unsigned long)probes[i]);
    CHECK(seg_find_object(d->base + n, NULL, NULL) == NULL, "one past a large object");
    CHECK(seg_lookup(d->base + 3 * SEG_SIZE) != d, "lookup past the large mapping");
    uintptr_t b = d->base;
    seg_free(d);
    CHECK(seg_lookup(b) == NULL && seg_lookup(b + 2 * SEG_SIZE) == NULL, "large after free");
    CHECK(seg_new_large(SEG_OBJECT, 0) == NULL, "large of 0 bytes");
    CHECK(seg_new_large(SEG_OBJECT, ~(size_t)0) == NULL, "large of SIZE_MAX bytes");
    CHECK(seg_new_small(SEG_FREE, 0) == NULL && seg_new_small(SEG_OBJECT, 999) == NULL,
          "bad kind or class");
}

static void test_bitmaps(void) {
    uint64_t bm[SEG_BITMAP_WORDS];
    unsigned s, e;
    memset(bm, 0, sizeof bm);
    CHECK(bm_next_clear_run(bm, SEG_MAX_OBJS, 0, &s, &e) && s == 0 && e == SEG_MAX_OBJS,
          "empty bitmap: one run, got [%u,%u)", s, e);
    bm_set_range(bm, 3, 130);
    CHECK(bm_count(bm, SEG_MAX_OBJS) == 127, "set_range count %u", bm_count(bm, SEG_MAX_OBJS));
    CHECK(!bm_test(bm, 2) && bm_test(bm, 3) && bm_test(bm, 63) && bm_test(bm, 64) &&
          bm_test(bm, 129) && !bm_test(bm, 130), "set_range edges");
    CHECK(bm_next_clear_run(bm, SEG_MAX_OBJS, 0, &s, &e) && s == 0 && e == 3, "run [0,3)");
    CHECK(bm_next_clear_run(bm, SEG_MAX_OBJS, 3, &s, &e) && s == 130 && e == SEG_MAX_OBJS,
          "run after the set range, got [%u,%u)", s, e);
    /* n not a multiple of 64: bits past n do not count, and runs stop at n */
    memset(bm, 0, sizeof bm);
    bm_set_range(bm, 0, 100);
    CHECK(bm_next_clear_run(bm, 100, 0, &s, &e) == false, "full bitmap of 100");
    CHECK(bm_next_clear_run(bm, 2047, 100, &s, &e) && s == 100 && e == 2047, "run to n");
    bm_set(bm, 2050);
    CHECK(bm_count(bm, 2047) == 100, "count ignores bits past n");
    /* a run that ends exactly on a word boundary */
    memset(bm, 0xff, sizeof bm);
    for (unsigned i = 120; i < 192; i++) bm_clear(bm, i);
    CHECK(bm_next_clear_run(bm, SEG_MAX_OBJS, 0, &s, &e) && s == 120 && e == 192,
          "run [120,192), got [%u,%u)", s, e);
    CHECK(bm_next_clear_run(bm, SEG_MAX_OBJS, 192, &s, &e) == false, "none after 192");
    bm_set_range(bm, 4000, 4000);   /* empty range: no change, no crash */
}

/* Several threads making and freeing segments while others look up
 * addresses: lookups must give the right descriptor or none, never another
 * segment's. */
enum { THREADS = 6, ROUNDS = 400 };

static void *churn(void *arg) {
    unsigned seed = (unsigned)(uintptr_t)arg;
    for (int r = 0; r < ROUNDS; r++) {
        seed = seed * 1103515245u + 12345u;
        SegDesc *d = (seed >> 16) % 4 == 0
            ? seg_new_large(SEG_OBJECT, SEG_SIZE + (seed % 50000))
            : seg_new_small(SEG_OBJECT, (seed >> 8) % seg_class_count());
        if (!d) return (void *)1;
        for (uintptr_t off = 0; off < d->span; off += 4096)
            if (seg_lookup(d->base + off) != d) return (void *)2;
        seg_free(d);
    }
    return NULL;
}

/* The region: spans of whole segments carved from reserved chunks, freed
 * spans joined with free neighbours and reused. A loop of ever larger large
 * objects, each freed once the next exists (a bignum loop), must reuse the
 * room and reserve no new memory after the first chunk; reused memory of a
 * scanned kind must read as zero; seg_trim gives free memory back. */
static void test_region(void) {
    SegStats s0, s1;
    seg_stats(&s0);
    SegDesc *prev = NULL;
    for (int i = 0; i < 2000; i++) {
        size_t n = SEG_SMALL_MAX + 1 + (size_t)i * 300;    /* 8 KB to about 600 KB */
        SegDesc *d = seg_new_large(SEG_OBJECT, n);
        CHECK(d != NULL, "growing large object %d", i);
        if (!d) return;
        memset((void *)d->base, 0xA5, n);
        if (prev) seg_free(prev);
        prev = d;
    }
    seg_free(prev);
    seg_stats(&s1);
    CHECK(s1.reservations - s0.reservations <= 1,
          "growing objects reserved %lu times", s1.reservations - s0.reservations);
    CHECK(s1.in_use == s0.in_use, "in use %zu after all freed, %zu before", s1.in_use, s0.in_use);

    /* Reused memory of a scanned kind is zero; the spans just freed are dirty. */
    for (int k = 0; k < 2; k++) {
        size_t n = 5 * SEG_SIZE + 123;
        SegDesc *d = seg_new_large(SEG_OBJECT, n);
        CHECK(d != NULL, "reuse %d", k);
        if (!d) return;
        size_t nonzero = 0;
        for (size_t j = 0; j < n; j++) nonzero += ((unsigned char *)d->base)[j] != 0;
        CHECK(nonzero == 0, "reuse %d: %zu bytes not zero", k, nonzero);
        memset((void *)d->base, 0x5A, n);
        seg_free(d);
        if (k == 0) seg_trim(0, 0);          /* the second round reuses given-back memory */
    }
    seg_trim(0, 0);
    seg_stats(&s1);
    CHECK(s1.free_committed == 0, "after seg_trim(0, 0): %zu bytes still committed", s1.free_committed);

    /* An object larger than a chunk: its own chunk, unmapped once free and trimmed. */
    size_t huge = (size_t)100 << 20;
    seg_stats(&s0);
    SegDesc *h = seg_new_large(SEG_ATOMIC, huge);
    CHECK(h != NULL, "100 MB object");
    if (!h) return;
    ((char *)h->base)[0] = 1;
    ((char *)h->base)[huge - 1] = 1;
    CHECK(seg_find_object(h->base + huge - 1, NULL, NULL) == (void *)h->base, "last byte of 100 MB");
    seg_free(h);
    seg_trim(0, 0);
    seg_stats(&s1);
    CHECK(s1.reserved <= s0.reserved, "100 MB chunk still reserved: %zu then %zu", s0.reserved, s1.reserved);

    /* Small segments come from the same chunks, and a freed one is reused. */
    seg_stats(&s0);
    for (int i = 0; i < 500; i++) {
        SegDesc *d = seg_new_small(SEG_PAIR, 1);
        CHECK(d != NULL, "small %d", i);
        if (!d) return;
        seg_free(d);
    }
    seg_stats(&s1);
    CHECK(s1.reservations - s0.reservations <= 1,
          "small segments reserved %lu times", s1.reservations - s0.reservations);
}

/* SegDesc.fresh says whether a span's memory was in use before, which the
 * collector uses to decide whether new memory counts towards its cap.
 * Memory reused while held is not fresh; memory given back by seg_trim
 * and then reused is, on every platform (macOS takes it back with
 * MADV_FREE_REUSE, Linux zero-fills it). */
static void test_fresh(void) {
    size_t n = 3 * SEG_SIZE;
    SegDesc *d = seg_new_large(SEG_ATOMIC, n);
    CHECK(d != NULL, "fresh: first");
    if (!d) return;
    memset((void *)d->base, 1, n);
    seg_free(d);
    d = seg_new_large(SEG_ATOMIC, n);              /* held memory: not fresh */
    CHECK(d != NULL && !d->fresh, "reused held memory marked fresh");
    if (!d) return;
    memset((void *)d->base, 1, n);
    seg_free(d);
    seg_trim(0, 0);
    d = seg_new_large(SEG_ATOMIC, n);              /* given back: fresh */
    CHECK(d != NULL && d->fresh, "reused given-back memory not marked fresh");
    if (d) seg_free(d);
    seg_trim(0, 0);
}

/* On Linux memory given back reads as zero and holds nothing, so a freed
 * span that joins a given-back neighbour adds only its own segments to the
 * held free memory. */
static void test_join_given_back(void) {
#if defined(__linux__)
    enum { N = 64 };
    SegDesc *d[N];
    int a = -1, b = -1;
    seg_trim(0, 0);
    for (int i = 0; i < N; i++) {
        d[i] = seg_new_large(SEG_OBJECT, SEG_SIZE);
        CHECK(d[i] != NULL, "join: object %d", i);
        if (!d[i]) return;
        memset((void *)d[i]->base, 7, SEG_SIZE);
    }
    for (int i = 0; i < N && a < 0; i++)
        for (int j = 0; j < N; j++)
            if (d[j]->base == d[i]->base + SEG_SIZE) { a = i; b = j; break; }
    CHECK(a >= 0, "no two adjacent spans among %d", N);
    for (int i = 0; i < N; i++)
        if (i != a && i != b) seg_free(d[i]);
    if (a < 0) return;
    seg_free(d[a]);
    seg_trim(0, 0);                                /* a's span: given back, zero */
    SegStats s0, s1;
    seg_stats(&s0);
    seg_free(d[b]);                                /* joins a's span */
    seg_stats(&s1);
    CHECK(s1.free_committed - s0.free_committed == SEG_SIZE,
          "freeing one segment next to given-back memory held %zu bytes more",
          s1.free_committed - s0.free_committed);
    seg_trim(0, 0);
#endif
}

static void test_threads(void) {
    pthread_t t[THREADS];
    for (int i = 0; i < THREADS; i++)
        pthread_create(&t[i], NULL, churn, (void *)(uintptr_t)(i + 1));
    for (int i = 0; i < THREADS; i++) {
        void *res = NULL;
        pthread_join(t[i], &res);
        CHECK(res == NULL, "thread %d: %s", i,
              res == (void *)1 ? "out of memory" : "lookup gave another descriptor");
    }
}

int main(void) {
    /* Before seg_init: nothing is made, nothing is found, nothing crashes. */
    CHECK(seg_new_large(SEG_OBJECT, 100000) == NULL, "seg_new_large before seg_init");
    CHECK(seg_new_small(SEG_OBJECT, 0) == NULL, "seg_new_small before seg_init");
    CHECK(seg_lookup((uintptr_t)&failures) == NULL, "seg_lookup before seg_init");
    if (!seg_init()) {
        fprintf(stderr, "seg_init failed\n");
        return 1;
    }
    CHECK(seg_init(), "seg_init twice");
    test_classes();
    test_reciprocal_every_offset();
    test_alignment_and_lookup();
    test_not_heap();
    test_object_start();
    test_large();
    test_bitmaps();
    test_region();
    test_fresh();
    test_join_given_back();
    test_threads();
    if (failures) {
        fprintf(stderr, "gc_seg: %d failure(s)\n", failures);
        return 1;
    }
    printf("gc_seg: all passed (%u size classes)\n", seg_class_count());
    return 0;
}
