#include "profiling.h"
#include "scc.h"
#include "symbol.h"
#include "object.h"
#include "gc.h"
#include "env.h"
#include <pthread.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <stdio.h>

int curry_profiling_level    = 0;
int curry_gc_profiling_level = 0;

/* ---- Pipeline stage timings (--timings) ---- */

bool     curry_timings_enabled   = false;
uint64_t curry_timing_read_ns    = 0;
uint64_t curry_timing_expand_ns  = 0;
uint64_t curry_timing_compile_ns = 0;
uint64_t curry_timing_execute_ns = 0;

bool curry_timings_cache_checked = false;
bool curry_timings_cache_hit     = false;

static double ns_to_ms(uint64_t ns) { return (double)ns / 1000000.0; }

void curry_timings_report(void) {
    if (!curry_timings_enabled) return;
    /* compile_ns includes expand_ns (macro transformers run inside
     * compiler_compile) — subtract so the printed lines don't double-count. */
    uint64_t compile_only_ns = curry_timing_compile_ns > curry_timing_expand_ns
        ? curry_timing_compile_ns - curry_timing_expand_ns : 0;
    uint64_t total_ns = curry_timing_read_ns + curry_timing_expand_ns +
                        compile_only_ns + curry_timing_execute_ns;
    fprintf(stderr, "\n--timings (ms):\n");
    if (curry_timings_cache_checked)
        fprintf(stderr, "  cache    %12s\n", curry_timings_cache_hit ? "HIT" : "MISS");
    {
        unsigned hits, compiled;
        scc_lib_counts(&hits, &compiled);
        if (hits || compiled)
            fprintf(stderr, "  libraries %4u cached %4u compiled\n", hits, compiled);
    }
    fprintf(stderr, "  read     %12.3f\n", ns_to_ms(curry_timing_read_ns));
    fprintf(stderr, "  expand   %12.3f\n", ns_to_ms(curry_timing_expand_ns));
    fprintf(stderr, "  compile  %12.3f\n", ns_to_ms(compile_only_ns));
    fprintf(stderr, "  execute  %12.3f\n", ns_to_ms(curry_timing_execute_ns));
    fprintf(stderr, "  total    %12.3f\n", ns_to_ms(total_ns));
}

/* ---- Hash table ---- */

#define PROF_SLOTS  4096
#define PROF_MASK   (PROF_SLOTS - 1)
#define PROF_LOAD   3072   /* resize/warn threshold — 75% */

typedef struct {
    val_t    key;       /* interned symbol val_t; 0 = empty slot */
    uint64_t calls;
    uint64_t ns_total;
} ProfSlot;

static ProfSlot          prof_table[PROF_SLOTS];
static int               prof_count = 0;
static pthread_mutex_t   prof_mutex = PTHREAD_MUTEX_INITIALIZER;
static uint64_t          prof_reset_ns = 0;  /* when the table was cleared */

static ProfSlot *slot_for(val_t key) {
    uint32_t h = (uint32_t)(key >> 3) & PROF_MASK;
    for (uint32_t i = 0; i < PROF_SLOTS; i++) {
        uint32_t idx = (h + i) & PROF_MASK;
        if (prof_table[idx].key == 0 || prof_table[idx].key == key)
            return &prof_table[idx];
    }
    return NULL; /* table full — shouldn't happen at 75% load */
}

/* The slot for `key`, claiming an empty one the first time. */
static ProfSlot *claim_locked(val_t key) {
    ProfSlot *s = slot_for(key);
    if (s && s->key == 0) { s->key = key; prof_count++; }
    return s;
}

/* ---- Public hook functions ---- */

uint64_t profiling_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

void profiling_record_call(val_t name_sym) {
    pthread_mutex_lock(&prof_mutex);
    ProfSlot *s = claim_locked(name_sym);
    if (s) s->calls++;
    pthread_mutex_unlock(&prof_mutex);
}

void profiling_record_time(val_t name_sym, uint64_t start_ns) {
    uint64_t elapsed = profiling_now_ns() - start_ns;
    pthread_mutex_lock(&prof_mutex);
    /* A call that began before the last profiler-reset adds nothing. */
    ProfSlot *s = slot_for(name_sym);
    if (s && s->key == name_sym && start_ns >= prof_reset_ns) s->ns_total += elapsed;
    pthread_mutex_unlock(&prof_mutex);
}

void profiling_reset(void) {
    pthread_mutex_lock(&prof_mutex);
    memset(prof_table, 0, sizeof(prof_table));
    prof_reset_ns = profiling_now_ns();
    prof_count = 0;
    pthread_mutex_unlock(&prof_mutex);
}

void profiling_set_level(int level) {
    curry_profiling_level = (level < 0) ? 0 : (level > 3) ? 3 : level;
}

void gc_profiling_set_level(int level) {
    curry_gc_profiling_level = (level < 0) ? 0 : (level > 1) ? 1 : level;
}

/* ---- Report ---- */

/* qsort comparator: descending by calls */
static int cmp_slots(const void *a, const void *b) {
    const ProfSlot *sa = (const ProfSlot *)a;
    const ProfSlot *sb = (const ProfSlot *)b;
    return (sb->calls > sa->calls) ? 1 : (sb->calls < sa->calls) ? -1 : 0;
}

static val_t make_pair_gc(val_t car, val_t cdr) {
    Pair *p = CURRY_NEW_PAIR();
    p->car = car; p->cdr = cdr;
    return vptr(p);
}

val_t profiling_report(void) {
    pthread_mutex_lock(&prof_mutex);

    /* Collect non-empty slots into a scratch array */
    ProfSlot scratch[PROF_SLOTS];
    int n = 0;
    for (int i = 0; i < PROF_SLOTS; i++)
        if (prof_table[i].key != 0)
            scratch[n++] = prof_table[i];

    pthread_mutex_unlock(&prof_mutex);

    qsort(scratch, (size_t)n, sizeof(ProfSlot), cmp_slots);

    /* Build alist: ((name . (total-calls . ns)) ...) */
    val_t result = V_NIL;
    for (int i = n - 1; i >= 0; i--) {
        ProfSlot *s = &scratch[i];
        val_t calls_val = vfix((intptr_t)s->calls);
        val_t ns_val    = vfix((intptr_t)s->ns_total);
        val_t inner     = make_pair_gc(calls_val, ns_val);
        val_t entry     = make_pair_gc(s->key, inner);
        result          = make_pair_gc(entry, result);
    }
    return result;
}

/* ---- Init ---- */

void profiling_init(val_t env) {
    val_t sym_ep = sym_intern_cstr("**eval-profiler**");
    val_t sym_gp = sym_intern_cstr("**gc-profiler**");
    env_define(env, sym_ep, vfix(0));
    env_define(env, sym_gp, vfix(0));
}
