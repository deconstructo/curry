#ifndef CURRY_SAMPLER_H
#define CURRY_SAMPLER_H

/*
 * Sampling profiler.
 *
 * A helper thread wakes every N milliseconds and sends SIGPROF to each thread
 * that has a VM (the main thread and every actor or pool worker). The signal
 * handler runs ON the sampled thread, so the VM state it reads is that
 * thread's own. It copies the names of the Scheme frames into a fixed buffer
 * and does nothing else. The helper thread then folds the copy into two
 * tables: a flat table (self and inclusive samples per procedure) and a table
 * of whole stacks (the input of a flamegraph).
 *
 * What a sample sees: the VM's CallFrame array, innermost frame last. Time
 * spent in a primitive or a C module is charged to the Scheme procedure that
 * called it. Code running in the LLVM JIT does not push CallFrames, so it is
 * charged to its nearest bytecode caller.
 *
 * Inclusive time counts a procedure once per sample, however many times it
 * appears on the stack, so recursion is not double counted.
 */

#include "value.h"
#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>

struct VM;

/* Called by vm_init / vm_free_vm for every VM. Cheap; always active, so a
 * sampler started later finds threads that already exist. */
void sampler_register_vm(struct VM *v);
void sampler_unregister_vm(struct VM *v);

#define SAMPLER_MIN_MS 1
#define SAMPLER_MAX_MS 1000
#define SAMPLER_DEFAULT_MS 2

/* Start sampling every interval_ms (clamped to the range above). False if
 * already running or the helper thread could not start. */
bool sampler_start(int interval_ms);

/* Stop sampling and wait for the helper thread. Data is kept. */
void sampler_stop(void);

bool sampler_running(void);

/* Throw away all collected samples. */
void sampler_reset(void);

/* Samples taken (one per thread per tick), and ticks where a thread did not
 * answer in time. */
uint64_t sampler_samples(void);
uint64_t sampler_lost(void);

/* ((name . (self . inclusive)) ...) sorted by self samples, descending, at
 * most top_n entries (all if top_n <= 0). Names are symbols. */
val_t sampler_report(int top_n);

/* Write one line per distinct stack, "root;...;leaf count", the format read
 * by flamegraph.pl and speedscope. False if the file cannot be written. */
bool sampler_write_collapsed(const char *path);

/* Human-readable table, for --sample-profile. */
void sampler_print_report(FILE *f, int top_n);

#endif /* CURRY_SAMPLER_H */
