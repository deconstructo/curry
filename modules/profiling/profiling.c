/*
 * curry_profiling — profiling consumer module for Curry Scheme.
 *
 * The instrumentation lives in src/profiling.c (always compiled into the
 * main binary).  This module exposes the controls and report as Scheme
 * procedures and keeps the Scheme binding **eval-profiler** in sync.
 *
 * Scheme API:
 *   (profiler-start [level])          — enable at level 1..3 (default 1)
 *   (profiler-stop)                   — set level to 0
 *   (profiler-reset)                  — clear all accumulated data
 *   (profiler-level)                  — current level as fixnum
 *   (profiler-report)                 — alist: ((name . (calls . ns)) ...)
 *   (profiler-report/top n)           — top N entries by call count
 *
 * Sampling profiler (src/sampler.c): a helper thread samples the Scheme call
 * stack of every thread, so it costs little and sees where time goes.
 *   (sampler-start [interval-ms])     — begin, default 2 ms; #f if running
 *   (sampler-stop)                    — stop; the data is kept
 *   (sampler-reset)                   — discard the samples
 *   (sampler-running?)
 *   (sampler-samples)                 — samples taken so far
 *   (sampler-report [n])              — ((name . (self . inclusive)) ...),
 *                                       busiest self time first
 *   (sampler-write-collapsed path)    — stacks for flamegraph.pl / speedscope
 *
 * ns values are wall-clock nanoseconds (non-zero only for apply() paths
 * at level >= 2; TCO calls are counted but not timed).
 */

#include <curry.h>
#include "profiling.h"
#include "env.h"
#include "symbol.h"
#include "builtins.h"
#include "sampler.h"
#include "gc.h"
#include <string.h>

static void sync_scheme_binding(int level) {
    extern val_t GLOBAL_ENV;
    env_set(GLOBAL_ENV, S_EVAL_PROFILER, vfix(level));
}

static val_t prim_profiler_start(int argc, val_t *argv, void *ud) {
    (void)ud;
    int level = (argc >= 1 && vis_fixnum(argv[0])) ? (int)vunfix(argv[0]) : 1;
    profiling_set_level(level);
    sync_scheme_binding(curry_profiling_level);
    return V_VOID;
}

static val_t prim_profiler_stop(int argc, val_t *argv, void *ud) {
    (void)argc; (void)argv; (void)ud;
    profiling_set_level(0);
    sync_scheme_binding(0);
    return V_VOID;
}

static val_t prim_profiler_reset(int argc, val_t *argv, void *ud) {
    (void)argc; (void)argv; (void)ud;
    profiling_reset();
    return V_VOID;
}

static val_t prim_profiler_level(int argc, val_t *argv, void *ud) {
    (void)argc; (void)argv; (void)ud;
    return vfix(curry_profiling_level);
}

static val_t prim_profiler_report(int argc, val_t *argv, void *ud) {
    (void)argc; (void)argv; (void)ud;
    return profiling_report();
}

/* Return the top N entries by call count as an alist.
 * If n <= 0, return all entries (same as profiler-report). */
static val_t prim_profiler_report_top(int argc, val_t *argv, void *ud) {
    (void)ud;
    int n = (argc >= 1 && vis_fixnum(argv[0])) ? (int)vunfix(argv[0]) : 0;
    val_t full = profiling_report();
    if (n <= 0) return full;
    /* full is already sorted descending by call count; take first n */
    val_t result = V_NIL;
    val_t tail   = V_NIL;
    int   count  = 0;
    for (val_t p = full; vis_pair(p) && count < n; p = as_pair(p)->cdr) {
        val_t entry = scm_cons(as_pair(p)->car, V_NIL);
        if (vis_nil(result)) {
            result = tail = entry;
        } else {
            GC_WB(as_pair(tail), cdr, entry);
            tail = entry;
        }
        count++;
    }
    return result;
}

static val_t prim_sampler_start(int argc, val_t *argv, void *ud) {
    (void)ud;
    int ms = SAMPLER_DEFAULT_MS;
    if (argc >= 1) {
        if (!vis_fixnum(argv[0])) curry_error("sampler-start: interval must be an integer");
        intptr_t v = vunfix(argv[0]);
        ms = v < SAMPLER_MIN_MS ? SAMPLER_MIN_MS : v > SAMPLER_MAX_MS ? SAMPLER_MAX_MS : (int)v;
    }
    return sampler_start(ms) ? V_TRUE : V_FALSE;
}

static val_t prim_sampler_stop(int argc, val_t *argv, void *ud) {
    (void)argc; (void)argv; (void)ud;
    sampler_stop();
    return V_VOID;
}

static val_t prim_sampler_reset(int argc, val_t *argv, void *ud) {
    (void)argc; (void)argv; (void)ud;
    sampler_reset();
    return V_VOID;
}

static val_t prim_sampler_running(int argc, val_t *argv, void *ud) {
    (void)argc; (void)argv; (void)ud;
    return sampler_running() ? V_TRUE : V_FALSE;
}

static val_t prim_sampler_samples(int argc, val_t *argv, void *ud) {
    (void)argc; (void)argv; (void)ud;
    return vfix((intptr_t)sampler_samples());
}

static val_t prim_sampler_report(int argc, val_t *argv, void *ud) {
    (void)ud;
    int n = 0;
    if (argc >= 1) {
        if (!vis_fixnum(argv[0])) curry_error("sampler-report: count must be an integer");
        intptr_t v = vunfix(argv[0]);
        n = v < 0 ? 0 : v > 1000000 ? 1000000 : (int)v;
    }
    return sampler_report(n);
}

static val_t prim_sampler_write_collapsed(int argc, val_t *argv, void *ud) {
    (void)argc; (void)ud;
    if (!curry_is_string(argv[0])) {
        curry_error("sampler-write-collapsed: path must be a string");
    }
    /* A path with an embedded NUL would be cut short by fopen. */
    /* The call comes first: path_len is set by it, and the operands of !=
     * are not sequenced. */
    uint32_t path_len;
    const char *path = curry_string_view(argv[0], &path_len);
    if (strlen(path) != path_len) {
        curry_error("sampler-write-collapsed: path contains a NUL");
    }
    return sampler_write_collapsed(path) ? V_TRUE : V_FALSE;
}

void curry_module_init(CurryVM *vm) {
    curry_define_fn(vm, "profiler-start",      prim_profiler_start,      0, 1, NULL);
    curry_define_fn(vm, "profiler-stop",       prim_profiler_stop,       0, 0, NULL);
    curry_define_fn(vm, "profiler-reset",      prim_profiler_reset,      0, 0, NULL);
    curry_define_fn(vm, "profiler-level",      prim_profiler_level,      0, 0, NULL);
    curry_define_fn(vm, "profiler-report",     prim_profiler_report,     0, 0, NULL);
    curry_define_fn(vm, "profiler-report/top", prim_profiler_report_top, 0, 1, NULL);
    curry_define_fn(vm, "sampler-start",           prim_sampler_start,           0, 1, NULL);
    curry_define_fn(vm, "sampler-stop",            prim_sampler_stop,            0, 0, NULL);
    curry_define_fn(vm, "sampler-reset",           prim_sampler_reset,           0, 0, NULL);
    curry_define_fn(vm, "sampler-running?",        prim_sampler_running,         0, 0, NULL);
    curry_define_fn(vm, "sampler-samples",         prim_sampler_samples,         0, 0, NULL);
    curry_define_fn(vm, "sampler-report",          prim_sampler_report,          0, 1, NULL);
    curry_define_fn(vm, "sampler-write-collapsed", prim_sampler_write_collapsed, 1, 1, NULL);
}
