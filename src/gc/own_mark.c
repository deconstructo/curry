/*
 * own_mark.c: marking, roots, finalizers, and the collection itself, for
 * curry's own collector; also gc_init and the rest of the backend interface.
 *
 * A collection: take the five locks, stop the other threads
 * (own_threads.c), set the allocated bits of every thread's current runs,
 * mark conservatively from the roots, keep finalizer client data alive,
 * queue unreachable finalizable objects (and keep them alive until their
 * finalizer has run), sweep, restart the threads. Each thread keeps the
 * runs it was allocating from.
 *
 * Roots: thread stacks and registers; the writable data of curry's own
 * images (the executable and the C modules it loads, D4.4), found when they
 * are added, because the system's image lists take locks a suspended thread
 * may hold; ranges from gc_add_roots; root pushers; uncollectable objects;
 * the finalizer queue.
 */

#define _GNU_SOURCE              /* dladdr, dl_iterate_phdr */
#include "own.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#else
#include <link.h>
#endif

static _Atomic size_t gc_count;

/* ── The mark stack (mmap memory) ───────────────────────────────────────── */

typedef struct { const char *lo, *hi; } Range;
static Range *mstack;
static size_t mtop, mcap;

static void mpush(const void *lo, const void *hi) {
    if (mtop == mcap) {
        size_t nc = mcap ? mcap * 2 : 4096;
        Range *n = mmap(NULL, nc * sizeof *n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (n == MAP_FAILED) gc_out_of_memory_exit(nc * sizeof *n);
        if (mstack) { memcpy(n, mstack, mtop * sizeof *n); munmap(mstack, mcap * sizeof *n); }
        mstack = n;
        mcap = nc;
    }
    mstack[mtop].lo = lo;
    mstack[mtop].hi = hi;
    mtop++;
}

/* Mark object i of d; true if it was not marked before. */
static bool mark_obj_idx(SegDesc *d, unsigned i) {
    if (bm_test(d->mark, i)) return false;
    bm_set(d->mark, i);
    if (own_kind_scanned(d->kind)) {
        const char *p = (const char *)(d->base + (uintptr_t)i * d->obj_size);
        mpush(p, p + d->obj_size);
    }
    return true;
}

static void mark_obj_cb(SegDesc *d, unsigned i) { mark_obj_idx(d, i); }

static bool mark_word(uintptr_t w) {
    SegDesc *d = seg_lookup(w);
    if (!d) return false;
    unsigned i;
    if (!seg_object_start(d, w, &i)) return false;
    return mark_obj_idx(d, i);
}

static size_t scanned_bytes;          /* for CURRY_GC_STOP_REPORT */

static void scan_now(const void *lo, const void *hi) {
    if (hi > lo) scanned_bytes += (size_t)((const char *)hi - (const char *)lo);
    uintptr_t p = ((uintptr_t)lo + sizeof(uintptr_t) - 1) & ~(uintptr_t)(sizeof(uintptr_t) - 1);
    for (; p + sizeof(uintptr_t) <= (uintptr_t)hi; p += sizeof(uintptr_t))
        mark_word(*(const uintptr_t *)p);
}

static void drain(void) {
    while (mtop) {
        Range r = mstack[--mtop];
        scan_now(r.lo, r.hi);
    }
}

void gc_push_range(void *lo, void *hi) { if (lo < hi) mpush(lo, hi); }

/* ── Root ranges ────────────────────────────────────────────────────────── */

/* Ranges from gc_add_roots and from images: a malloc array, changed only
 * under roots_lock, outside collections. */
static Range *roots;
static size_t n_roots, cap_roots;

static void add_root_locked(const void *lo, const void *hi) {
    if (n_roots == cap_roots) {
        size_t nc = cap_roots ? cap_roots * 2 : 64;
        Range *n = realloc(roots, nc * sizeof *n);
        if (!n) gc_out_of_memory_exit(nc * sizeof *n);
        roots = n;
        cap_roots = nc;
    }
    roots[n_roots].lo = lo;
    roots[n_roots].hi = hi;
    n_roots++;
}

void gc_add_roots(void *lo, void *hi) {
    own_lock(&roots_lock);
    add_root_locked(lo, hi);
    pthread_mutex_unlock(&roots_lock);
}

void gc_remove_roots(void *lo, void *hi) {
    own_lock(&roots_lock);
    for (size_t i = 0; i < n_roots; i++)
        if (roots[i].lo == lo && roots[i].hi == hi) { roots[i] = roots[--n_roots]; break; }
    pthread_mutex_unlock(&roots_lock);
}

#ifndef __APPLE__
/* dl_iterate_phdr callback: if this object is the one loaded at fbase, add
 * its writable PT_LOAD segments (roots_lock held). */
static int add_image_cb(struct dl_phdr_info *pi, size_t sz, void *data) {
    (void)sz;
    const void *fbase = *(const void **)data;
    bool mine = false;
    for (int i = 0; i < pi->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &pi->dlpi_phdr[i];
        if (ph->p_type != PT_LOAD) continue;
        uintptr_t lo = pi->dlpi_addr + ph->p_vaddr;
        if ((uintptr_t)fbase >= lo && (uintptr_t)fbase < lo + ph->p_memsz) { mine = true; break; }
    }
    if (!mine) return 0;
    for (int i = 0; i < pi->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &pi->dlpi_phdr[i];
        if (ph->p_type == PT_LOAD && (ph->p_flags & PF_W))
            add_root_locked((const void *)(pi->dlpi_addr + ph->p_vaddr),
                            (const void *)(pi->dlpi_addr + ph->p_vaddr + ph->p_memsz));
    }
    return 1;
}
#endif

/* The writable segments of the image that contains addr. */
void own_add_image_of(const void *addr) {
    Dl_info info;
    if (!dladdr(addr, &info) || !info.dli_fbase) return;
    own_lock(&roots_lock);
#ifdef __APPLE__
    const struct mach_header_64 *mh = (const struct mach_header_64 *)info.dli_fbase;
    intptr_t slide = 0;
    for (uint32_t i = 0; i < _dyld_image_count(); i++)
        if ((const void *)_dyld_get_image_header(i) == (const void *)mh) {
            slide = _dyld_get_image_vmaddr_slide(i);
            break;
        }
    const struct load_command *lc = (const struct load_command *)(mh + 1);
    for (uint32_t i = 0; i < mh->ncmds; i++) {
        if (lc->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *sc = (const struct segment_command_64 *)lc;
            if ((sc->initprot & VM_PROT_WRITE) && sc->vmsize)
                add_root_locked((const void *)(sc->vmaddr + (uintptr_t)slide),
                                (const void *)(sc->vmaddr + (uintptr_t)slide + sc->vmsize));
        }
        lc = (const struct load_command *)((const char *)lc + lc->cmdsize);
    }
#else
    const void *fbase = info.dli_fbase;
    dl_iterate_phdr(add_image_cb, &fbase);
#endif
    pthread_mutex_unlock(&roots_lock);
}


void gc_add_image_of(const void *addr) { own_add_image_of(addr); }

/* ── Root pushers: gc.c's table, called while marking ──────────────────── */

void gc_backend_hook_root_pushers(void) {}

/* ── Finalizers ─────────────────────────────────────────────────────────── */

/* Open addressing on the object's address; malloc memory, so the table
 * itself keeps nothing alive. A finalizer's client data stays alive while
 * its object does (builtins.c relies on that); registering again for the
 * same object replaces the entry, and a NULL function removes it (Boehm's
 * behaviour, which curry uses). The queue holds entries whose object was
 * unreachable, until the finalizer thread runs them; it is a root. Its
 * capacity always covers the table, so a collection never grows it. */
typedef struct { uintptr_t obj; void (*fn)(void *, void *); void *cd; bool ordered; } Fin;
#define FIN_EMPTY ((uintptr_t)0)
#define FIN_GONE  ((uintptr_t)1)
static Fin    *fin_tab;
static size_t  fin_cap, fin_n, fin_used;      /* fin_used counts tombstones too */
static Fin    *fin_q;
static size_t  fin_qcap, fin_qhead, fin_qlen;
static pthread_cond_t fin_cond = PTHREAD_COND_INITIALIZER;
static bool fin_thread_started;

static size_t fin_hash(uintptr_t p) { return (size_t)((p >> 4) * 0x9E3779B97F4A7C15u); }

static void fin_put(uintptr_t obj, void (*fn)(void *, void *), void *cd, bool ordered);

/* Rebuild the table without tombstones, sized from the live entries: at
 * most a quarter full afterwards, so a table full of tombstones keeps its
 * size or shrinks instead of doubling (every finalized object leaves one).
 * fin_lock held; calls calloc, so never while threads are stopped. */
static void fin_rebuild(void) {
    Fin *old = fin_tab;
    size_t oc = fin_cap;
    size_t nc = 256;
    while (nc < (fin_n + 1) * 4) nc *= 2;
    fin_cap = nc;
    fin_tab = calloc(fin_cap, sizeof *fin_tab);
    if (!fin_tab) gc_out_of_memory_exit(fin_cap * sizeof *fin_tab);
    fin_n = fin_used = 0;
    for (size_t i = 0; i < oc; i++)
        if (old[i].obj > FIN_GONE) fin_put(old[i].obj, old[i].fn, old[i].cd, old[i].ordered);
    free(old);
}

static void fin_put(uintptr_t obj, void (*fn)(void *, void *), void *cd, bool ordered) {
    size_t m = fin_cap - 1, i = fin_hash(obj) & m, tomb = (size_t)-1;
    for (;; i = (i + 1) & m) {
        if (fin_tab[i].obj == obj) {
            if (fn) { fin_tab[i].fn = fn; fin_tab[i].cd = cd; fin_tab[i].ordered = ordered; }
            else { fin_tab[i].obj = FIN_GONE; fin_n--; }
            return;
        }
        if (fin_tab[i].obj == FIN_GONE && tomb == (size_t)-1) tomb = i;
        if (fin_tab[i].obj == FIN_EMPTY) break;
    }
    if (!fn) return;
    if (tomb != (size_t)-1) i = tomb; else fin_used++;
    fin_tab[i].obj = obj;
    fin_tab[i].fn = fn;
    fin_tab[i].cd = cd;
    fin_tab[i].ordered = ordered;
    fin_n++;
}

static void *fin_thread_main(void *arg);

static void register_finalizer(void *obj, void (*fn)(void *, void *), void *cd, bool ordered) {
    if (!obj) return;
    own_lock(&fin_lock);
    if ((fin_used + 1) * 2 > fin_cap) fin_rebuild();
    fin_put((uintptr_t)obj, fn, cd, ordered);
    size_t need = fin_n + fin_qlen + 1;
    if (need > fin_qcap) {
        size_t nc = fin_qcap ? fin_qcap : 256;
        while (nc < need) nc *= 2;
        Fin *nq = malloc(nc * sizeof *nq);
        if (!nq) gc_out_of_memory_exit(nc * sizeof *nq);
        for (size_t k = 0; k < fin_qlen; k++) nq[k] = fin_q[(fin_qhead + k) % fin_qcap];
        free(fin_q);
        fin_q = nq;
        fin_qcap = nc;
        fin_qhead = 0;
    }
    bool start = !fin_thread_started && fn;
    if (start) fin_thread_started = true;
    pthread_mutex_unlock(&fin_lock);
    if (start) {
        pthread_t th;
        pthread_attr_t a;
        pthread_attr_init(&a);
        pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&th, &a, fin_thread_main, NULL) != 0) {
            fputs("curry: cannot start the finalizer thread\n", stderr);
            abort();
        }
        pthread_attr_destroy(&a);
    }
}

void gc_finalizer(void *obj, void (*fn)(void *, void *), void *cd)           { register_finalizer(obj, fn, cd, true); }
void gc_finalizer_unordered(void *obj, void (*fn)(void *, void *), void *cd) { register_finalizer(obj, fn, cd, false); }

static void *fin_thread_main(void *arg) {
    (void)arg;
    gc_register_thread();
    for (;;) {
        own_lock(&fin_lock);
        while (fin_qlen == 0) {
            gc_thread_park();
            pthread_cond_wait(&fin_cond, &fin_lock);
            gc_thread_unpark();        /* no collection can run: we hold fin_lock */
        }
        Fin e = fin_q[fin_qhead];
        fin_qhead = (fin_qhead + 1) % fin_qcap;
        fin_qlen--;
        pthread_mutex_unlock(&fin_lock);
        e.fn((void *)e.obj, e.cd);
    }
    return NULL;
}

/* Collection steps (all locks held, threads stopped). */
static void fin_mark_client_data(void) {
    for (bool again = true; again;) {
        again = false;
        for (size_t i = 0; i < fin_cap; i++) {
            Fin *f = &fin_tab[i];
            if (f->obj <= FIN_GONE || !f->cd) continue;
            SegDesc *d = seg_lookup(f->obj);
            unsigned k;
            if (!d || !seg_object_start(d, f->obj, &k) || !bm_test(d->mark, k)) continue;
            if (mark_word((uintptr_t)f->cd)) { drain(); again = true; }
        }
    }
}

/* Is the entry's object unmarked? Entries whose object is not a heap
 * object (any more) are dropped. */
static bool fin_unmarked(Fin *f) {
    SegDesc *d = seg_lookup(f->obj);
    unsigned k;
    if (!d || !seg_object_start(d, f->obj, &k)) { f->obj = FIN_GONE; fin_n--; return false; }
    return !bm_test(d->mark, k);
}

static void fin_enqueue(Fin *f) {
    fin_q[(fin_qhead + fin_qlen) % fin_qcap] = *f;         /* capacity covers fin_n */
    fin_qlen++;
    f->obj = FIN_GONE;
    fin_n--;
}

/* Boehm's two kinds. An unordered finalizer runs once its object is
 * unreachable. An ordered one (gc_finalizer) waits while its object is
 * reachable from another unreachable finalizable object, so that the
 * other's finalizer can still use it: mark from the contents of each
 * unreachable ordered object (not from the object itself) and queue only
 * the ordered objects still unmarked. A cycle of ordered objects is never
 * finalized, as with Boehm. */
static void fin_queue_unreachable(void) {
    for (size_t i = 0; i < fin_cap; i++) {
        Fin *f = &fin_tab[i];
        if (f->obj > FIN_GONE && !f->ordered && fin_unmarked(f)) fin_enqueue(f);
    }
    for (size_t i = 0; i < fin_cap; i++) {
        Fin *f = &fin_tab[i];
        if (f->obj <= FIN_GONE || !f->ordered || !fin_unmarked(f)) continue;
        SegDesc *d = seg_lookup(f->obj);
        if (own_kind_scanned(d->kind)) {
            const char *p = (const char *)seg_object_start(d, f->obj, NULL);
            mpush(p, p + d->obj_size);
            drain();
        }
    }
    /* Ordered objects just marked keep their client data too. */
    fin_mark_client_data();
    for (size_t i = 0; i < fin_cap; i++) {
        Fin *f = &fin_tab[i];
        if (f->obj > FIN_GONE && f->ordered && fin_unmarked(f)) fin_enqueue(f);
    }
    for (size_t k = 0; k < fin_qlen; k++) {
        Fin *f = &fin_q[(fin_qhead + k) % fin_qcap];
        mark_word(f->obj);
        if (f->cd) mark_word((uintptr_t)f->cd);
    }
    drain();
}

/* ── The collection ─────────────────────────────────────────────────────── */

/* Bytes scanned from each kind of root, transitive marking included, and
 * when the roots were done: for CURRY_GC_STOP_REPORT. */
static size_t stat_stacks, stat_ranges, stat_pushers, stat_uncoll;
static uint64_t stat_t_roots, stat_t_marked;

__attribute__((noinline)) static void collect_stopped(GcThread *self) {
    __builtin_unwind_init();           /* every callee-saved register in this frame */
    jmp_buf regs;
    setjmp(regs);                      /* this thread's registers, on its stack */
    for (GcThread *t = gc_threads; t; t = t->next) own_flush_runs(t);
    size_t s0 = scanned_bytes;
    if (self && self->stack_base)
        scan_now(own_frame_below(), self->stack_base);
    scan_now(&regs, (char *)&regs + sizeof regs);
    own_scan_threads(self, scan_now);
    drain();                           /* so the report counts what stacks reach */
    size_t s1 = scanned_bytes;
    for (size_t i = 0; i < n_roots; i++) mpush(roots[i].lo, roots[i].hi);
    drain();
    size_t s2 = scanned_bytes;
    gc_run_root_pushers();
    drain();
    size_t s3 = scanned_bytes;
    own_mark_uncollectable(mark_obj_cb);
    drain();
    size_t s4 = scanned_bytes;
    stat_stacks = s1 - s0; stat_ranges = s2 - s1; stat_pushers = s3 - s2; stat_uncoll = s4 - s3;
    stat_t_roots = gc_now_ns();
    for (size_t k = 0; k < fin_qlen; k++) {
        Fin *f = &fin_q[(fin_qhead + k) % fin_qcap];
        mark_word(f->obj);
        if (f->cd) mark_word((uintptr_t)f->cd);
    }
    drain();
    fin_mark_client_data();
    fin_queue_unreachable();
    stat_t_marked = gc_now_ns();
    /* A thread held parked is in a blocking call, not in the allocation
     * fast path, so its runs can go back to the heap; the others keep
     * theirs (own_sweep). */
    for (GcThread *t = gc_threads; t; t = t->next)
        if (t != self && atomic_load(&t->state) == GC_HELD) own_drop_runs(t);
    own_sweep();
}

static void collect(bool only_if_due) {
    GcThread *self = gc_self;
    if (!self) { gc_register_thread(); self = gc_self; }
    own_lock(&collect_lock);
    /* Several threads can pass the threshold together; the first to get
     * the lock collects, and the others find nothing due. */
    if (only_if_due && !own_collection_due()) { pthread_mutex_unlock(&collect_lock); return; }
    own_lock(&thread_lock);
    own_lock(&heap_lock);
    own_lock(&fin_lock);
    own_lock(&roots_lock);
    uint64_t t0 = gc_now_ns();
    own_stop_threads(self);
    uint64_t t_stopped = gc_now_ns();
    collect_stopped(self);
    own_restart_threads();
    uint64_t d = gc_now_ns() - t0;
    /* CURRY_GC_STOP_REPORT=1: one line per collection on stderr, to find
     * threads that should park (design note, section 5). */
    static int report = -1;
    if (report < 0) { const char *s = getenv("CURRY_GC_STOP_REPORT"); report = s && *s && *s != '0'; }
    if (report)
        fprintf(stderr, "gc: stop %llu us (%u suspended), pause %llu us, live %zu KB; "
                "scanned KB from stacks %zu, ranges %zu, pushers %zu, uncollectable %zu; "
                "roots %llu us, rest of mark %llu us, sweep %llu us; "
                "finalizers %zu in a table of %zu, %zu queued\n",
                (unsigned long long)((t_stopped - t0) / 1000), own_last_suspended,
                (unsigned long long)(d / 1000), own_live_bytes() / 1024,
                stat_stacks / 1024, stat_ranges / 1024, stat_pushers / 1024, stat_uncoll / 1024,
                (unsigned long long)((stat_t_roots - t_stopped) / 1000),
                (unsigned long long)((stat_t_marked - stat_t_roots) / 1000),
                (unsigned long long)((t0 + d - stat_t_marked) / 1000),
                fin_n, fin_cap, fin_qlen);
    gc_stat_pause(d);
    gc_stat_collection(d);
    atomic_fetch_add(&gc_count, 1);
    if (fin_qlen) pthread_cond_signal(&fin_cond);
    /* Threads run again, and fin_lock is still held: shrink a table that
     * this collection mostly emptied, since each collection walks it. */
    if (fin_cap > 256 && fin_n * 16 < fin_cap) fin_rebuild();   /* rebuilt at most 1/4 full */
    pthread_mutex_unlock(&roots_lock);
    pthread_mutex_unlock(&fin_lock);
    own_after_collection();
    pthread_mutex_unlock(&heap_lock);
    pthread_mutex_unlock(&thread_lock);
    pthread_mutex_unlock(&collect_lock);
}

void gc_own_collect(void)     { collect(false); }
void own_collect_if_due(void) { collect(true); }

size_t gc_collections(void) { return atomic_load(&gc_count); }

void *gc_with_alloc_lock(void *(*fn)(void *), void *arg) {
    own_lock(&collect_lock);
    void *r = fn(arg);
    pthread_mutex_unlock(&collect_lock);
    return r;
}

/* ── Init ───────────────────────────────────────────────────────────────── */

void gc_init(void) {
    if (!own_heap_init() || !own_threads_init()) {
        fputs("curry: the collector could not start (segment table or threads)\n", stderr);
        exit(1);
    }
    gc_register_thread();
    own_add_image_of(&gc_count);       /* any address in curry's own image */
}
