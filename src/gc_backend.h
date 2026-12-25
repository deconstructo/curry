#ifndef CURRY_GC_BACKEND_H
#define CURRY_GC_BACKEND_H

/*
 * gc_backend.h: between gc.c (the parts that do not depend on the
 * collector) and the backend (gc_boehm.c). Internal to those files.
 */

#include <stddef.h>
#include <stdint.h>

/* gc.c, for the backend */
uint64_t gc_now_ns(void);
void gc_stat_collection(uint64_t ns);   /* a whole collection took ns       */
void gc_stat_pause(uint64_t ns);        /* all threads were stopped for ns  */
void gc_run_root_pushers(void);         /* call while marking roots         */
_Noreturn void gc_out_of_memory_exit(size_t bytes);

/* the backend, for gc.c */
/* Called once, with the allocation lock held, before the first root pusher
 * is registered: make the collector call gc_run_root_pushers. */
void gc_backend_hook_root_pushers(void);

#endif
