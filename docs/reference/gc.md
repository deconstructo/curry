# Garbage Collector Reference

Curry uses the [Boehm–Demers–Weiser](https://www.hboehm.info/gc/) garbage
collector: conservative, non-moving, thread-safe, with parallel marking.

- **Non-moving:** an object stays at the same address for its whole life. A
  C pointer to a live object never goes stale, and `%object-id` is stable.
- **Conservative:** Boehm scans the C stacks, registers, global data and
  GC-allocated memory, and treats any word that looks like a pointer into
  the heap as one. C code can keep Scheme values in local variables, in
  GC-allocated structs and in globals without registering anything.
- **Stop-the-world:** each collection stops all registered threads while it
  marks. Pause length grows with the amount of live data (see
  [Pause times](#pause-times)).

Curry's own collector, which replaces Boehm in 2.0, can be built instead
with `-DCURRY_GC=own` (in development; see [Only through gc.h](#only-through-gch)).

`--gc boehm` is accepted on the command line for compatibility (`--gc own`
in a build with the own collector). The
experimental generational backend (`--gc generational`, `--gc-nursery-size`)
was removed: it moved objects that other threads could still see (issue
#226), depended on every C store going through the write barrier (#285,
#286), and measured no faster than Boehm. Passing either option now exits
with an error that says so. The full reasons, the measurements and the
alternatives considered are in
[`docs/archive/generational-gc-removal.md`](../archive/generational-gc-removal.md).

---

## Scheme API

All procedures below are available without any import form.

### `(gc)`

Force a full collection (`GC_gcollect()`). Returns `#<void>`.

### `(gc-mode)`

Returns the symbol `boehm`, or `own` in a build with `-DCURRY_GC=own`.

### `(gc-heap-size)`, `(gc-free-bytes)`, `(gc-total-bytes)`

Current heap size, estimated free bytes in the heap, and total bytes
allocated since the process started (fixnums).

### `(gc-stats)`

An alist of collector statistics. Times are in nanoseconds.

```scheme
(gc-stats)
; ⇒ ((heap-size        . 16769024)
;     (free-bytes       . 4374528)
;     (parallel-markers . 10)
;     (incremental      . #f)
;     (major-count      . 16)
;     (major-total-ns   . 120850000)
;     (major-max-ns     . 11809000)
;     (stw-count        . 16)
;     (stw-total-ns     . 110680000)
;     (stw-max-ns       . 10729000)
;     (stw-ring-ns      . #(612000 598000 ...)))
```

| Key | Meaning |
|---|---|
| `major-count`, `major-total-ns`, `major-max-ns` | Whole collections: count, total and longest duration. Boehm does not report these in incremental mode, so they stay 0 there. |
| `stw-count`, `stw-total-ns`, `stw-max-ns` | Stop-the-world intervals: the pauses every thread sees. In incremental mode one collection is split into several of them. |
| `stw-ring-ns` | The last 1024 stop-the-world durations, oldest first. Sort it for percentiles. |
| `parallel-markers` | Number of marker threads. Curry sets 1 (marking on the collecting thread alone, see "Defaults" below); Boehm's own default is one per core. Set with the `GC_MARKERS` environment variable. |
| `incremental` | `#t` when Boehm's incremental mode is on. |

### `(gc-stats-reset!)`

Zero all counters and clear the ring. Call before a benchmark run.

### `(gc-enable-incremental!)`

Switch Boehm to incremental mode: a collection is done in several shorter
stop-the-world steps. See [Pause times](#pause-times) for when this helps
and when it hurts. The environment variable `GC_ENABLE_INCREMENTAL=1` does
the same from process start, and `GC_PAUSE_TIME_TARGET=<ms>` sets the target
step length (Boehm's default is 15 ms).

### `(gc-set-free-space-divisor! n)`

Boehm's free-space divisor (default 3). Higher values collect more often
and keep the heap smaller.

### `(gc-set-max-heap! bytes)`

Cap the heap at `bytes` bytes. `0` means no limit (default). Same as the
`--gc-max-heap N` command-line option (suffixes K/M/G). The initial heap
(32 MB, see "Defaults") is reserved before the option is read, so a cap below
32 MB does not shrink it.

The digits of bignums, rationals and MPFR numbers are part of the number
object, so they count towards the cap and towards when the next collection
starts. (Before 2026-12-26 they were `malloc` memory freed by finalizers,
outside the heap.)

---

## Defaults

Curry sets two values that Boehm leaves to its own heuristics (#645):

| Setting | Curry's default | Boehm's own | Override |
|---|---|---|---|
| Initial heap | 32 MB | about 1.7 MB | `GC_INITIAL_HEAP_SIZE=64M` |
| Marker threads | 1 | one per core | `GC_MARKERS=4` |

Both environment variables win over the defaults, and `(gc-stats)` reports what is
in effect (`heap-size`, `parallel-markers`).

**Why a bigger initial heap.** A fresh process had a heap of about 1.7 MB, so a
loop that allocates 30 MB of flonums ran about 150 collections. Each one marked the
whole live set (the global environment, the compiled library code, the symbol
tables, about 1 MB) to free about 200 KB. The 32 MB is reserved with
`GC_expand_hp`; the pages are not touched, so resident memory at start-up is the
same (28 MB for a script that prints one number) and start-up time does not change.
If the address space is limited (`ulimit -v`) the reservation fails quietly and the
heap grows as before. 16 MB gave a little less, and 64 MB and 128 MB gave no more
than 32 MB did.

**Why one marker.** With one marker per core, every collection wakes all the
marker threads and waits for the slowest one. That cost more than the marking saved
at every live-set size measured, from 1 MB to 800 MB, and with several Scheme
threads the markers also compete with them for the cores. One marker means no
helper threads: the collecting thread marks alone.

Measured on an Apple M1 Max (10 cores: 8 performance, 2 efficiency), Boehm 8.2.12,
Release build with LLVM, median of 5 runs, one fresh process per run. "Old" is
Boehm's own defaults. "Pause" is the longest stop-the-world interval.

| Workload | old | new | pause old | pause new |
|---|---|---|---|---|
| 1M flonum additions | 59 ms | 40 ms | 0.6 ms | 0.6 ms |
| 100k short lists | 58 ms | 29 ms | 0.6 ms | 0.6 ms |
| 500k closures | 92 ms | 74 ms | 0.6 ms | 0.6 ms |
| 1M live pairs, then 1M flonums | 342 ms | 217 ms | 76 ms | 50 ms |
| 3M live pairs, then 1M flonums | 1136 ms | 560 ms | 274 ms | 128 ms |
| 6M live pairs (about 800 MB), then 3M flonums | 2038 ms | 1371 ms | 586 ms | 325 ms |
| parallel `map`, 30 x 4000 items | 1655 ms | 584 ms | 0.8 ms | 0.8 ms |
| 6 actors allocating | 274 ms | 109 ms | 0.7 ms | 0.6 ms |

The marker count on the 6M-pair workload, with the 32 MB heap: 1 marker 1.37 s,
2 markers 1.45 s, 4 markers 1.53 s, 8 markers 1.74 s, and Boehm's default of 10 gave
2.0 s. Two or four markers do not help the thread-heavy workloads (they are within
5% of the default there); only no helper threads at all does.

`tests/bench_numeric.scm`, 54 benchmarks: 2790 ms to 2672 ms in all. The floating
point and complex benchmarks are 15-20% faster; none is more than 6% slower (two
MPFR ones). This is where it is not measured: Linux, and machines with all
performance cores. A program with a very large live set on a many-core machine may
do better with parallel marking, and `GC_MARKERS=N` turns it back on.

---

## Pause times

Measured on an Apple M1 Max (10 cores), Boehm 8.2.12, median of 5 runs per
setting, with Boehm's own defaults (curry has set 1 marker and a 32 MB initial
heap since #645; see "Defaults" above). The `default` columns below mean Boehm's
own one marker per core. "max pause" is the longest stop-the-world interval.

| Workload | default | `GC_ENABLE_INCREMENTAL=1 GC_PAUSE_TIME_TARGET=5` | `GC_MARKERS=1` |
|---|---|---|---|
| short-lived allocation, small heap | 1.3 ms max, 4.1 s | 1.6 ms max, 4.8 s | 1.3 ms max, 4.1 s |
| ~3M live pairs, 314 MB heap | **91 ms** max, 4.3 s | **5.1 ms** max, 4.3 s | 68 ms max, 4.3 s |
| old objects pointing to new ones, ~1M live pairs | 11.8 ms max, 1.5 s | 5.1 ms max, 1.7 s | 13.5 ms max, 1.5 s |
| 6 actors allocating | 0.8 ms max, **1.24 s** | 1.6 ms max, 1.94 s | 1.5 ms max, **0.59 s** |
| parallel `map` (work pool) | 1.1 ms max, **5.65 s** | 2.8 ms max, 9.30 s | 2.4 ms max, **2.28 s** |

What this shows:

- Pauses grow with the amount of live data, not with the allocation rate.
- Incremental mode with a 5 ms target cuts long pauses on large heaps by
  more than 10× at about the same total time, but makes programs with many
  threads 55–80% slower (Boehm's incremental mode tracks changed pages with
  memory protection).
- With many Scheme threads (actors, the work pool), one marker thread was
  2–2.5× faster than Boehm's default of one per core, even though each
  pause was longer.

These are measurements of one machine; check your own workload with
`(gc-stats)` before changing settings.

---

## C API

### Allocation

```c
void *gc_alloc(size_t n);                   /* may contain GC pointers   */
void *gc_alloc_atomic(size_t n);            /* pointer-free data         */
```

The scanned variants return zeroed memory; the `_atomic` variants do not,
so initialize every byte. Use the `_atomic` variants for data that never
holds pointers (strings, numbers, byte buffers): Boehm does not scan it, so
it cannot keep other objects alive by accident.

The collector never moves an object, so a C pointer into a heap object
(a mutex, GMP data, a `jmp_buf`, a bytevector's bytes) stays valid as long
as the object is reachable. There are no separate "pinned" allocations; the
`_pinned` variants, `CURRY_NEW_PINNED` and `gc_pin`/`gc_unpin` were removed
on the `pre-2.0` branch (2026-12-25).

Macros: `CURRY_NEW(T)`, `CURRY_NEW_FLEX(T, n)`, `CURRY_NEW_ATOM(T)`,
`CURRY_NEW_FLEX_ATOM(T, n)`.

Memory from `malloc`, C++ `new`, and thread-local storage is **not scanned**.
A Scheme value stored only there can be collected while still in use.

### Root registration

```c
void gc_register_root(void *slot);
void gc_register_root_val(void *slot, val_t v);  /* store v, then register */
void gc_unregister_root(void *slot);
```

Registration keeps a copy of the slot's value **at the moment of
registration** alive, until `gc_unregister_root`. It does not follow later
changes to the slot. So:

- A slot in a global, a static array, a GC-allocated struct, or
  `GC_MALLOC_UNCOLLECTABLE` memory needs no registration: Boehm scans it.
- A slot in `malloc`/`new` memory that is set once and never changed:
  register it after storing the value (or use `gc_register_root_val`).
- A slot in `malloc`/`new` memory whose value changes: keep each new value
  reachable some other way (for example a list held in a global, as the Qt6
  module's `keep_alive` does), or move the slot into GC memory.

### Threads

Call `gc_register_thread()` at the start of every thread that touches
Scheme values and `gc_unregister_thread()` on its exit path. Threads
created with `pthread_create` in a file that includes `gc.h` go through
Boehm's `GC_pthread_create` redirect.

A thread that a C library created (a callback thread) and that called
`gc_register_thread()` calls `gc_unregister_foreign_thread()` before it
exits.

### Only through gc.h

The collector is chosen when curry is built, with `-DCURRY_GC`: `boehm`
(the default) or `own`, curry's own collector
(`docs/thoughts/own-collector-design-2026-12-26.md`). `src/gc.h` is the
interface and includes the backend's inline part (`src/gc_boehm.h` or
`src/gc_own.h`); `src/gc.c` holds what does not depend on the backend
(statistics, stress mode, registered roots, root pushers), and
`src/gc_boehm.c` or `src/gc/` the rest. They meet in `src/gc_backend.h`.

The own collector, in brief (the design note has the reasons):
- 64 KB segments, each holding objects of one kind (scanned, atomic,
  scratch, uncollectable, pair, flonum) and one size class; objects over
  8 KB get a mapping of their own (`src/gc/seg.c`).
- Each thread allocates by moving a cursor through a run of free slots
  (`src/gc_own.h`, `src/gc/own_heap.c`).
- A collection stops all threads: at a safe point (the VM's interrupt
  check, the allocation slow path), or parked in a blocking call, or, if a
  thread does neither within about 1 ms, suspended (`src/gc/own_threads.c`).
  `CURRY_GC_STOP_REPORT=1` prints one line per collection: the time to
  stop, the threads suspended, the pause and the live data.
- It marks conservatively from thread stacks and registers, the writable
  data of curry and of the C modules it loads (`gc_add_image_of`, called by
  `modules.c`), `gc_add_roots` ranges, root pushers and uncollectable
  objects, then sweeps in the pause (`src/gc/own_mark.c`).
- It reads `GC_INITIAL_HEAP_SIZE` and `GC_FREE_SPACE_DIVISOR`; it has one
  marker, and no incremental mode.
- In a C file that includes `gc.h`, `pthread_create` keeps the start
  argument alive until the new thread registers, as Boehm's `gc.h` does.

No file except `src/gc_boehm.c` and `src/gc_boehm.h` may call Boehm GC or
include its headers, not even `gc.c` and `gc.h`; the `gc_boundary` test
(`tools/check-gc-boundary.py`) fails if one does. This is what lets the
2.0 collector replace Boehm behind `gc.h`
(`docs/thoughts/core-rebuild-2026-12-25.md`). What `gc.h` offers besides
allocation and roots:

```c
void *gc_realloc(void *p, size_t n);
void *gc_alloc_uncollectable(size_t n);   /* scanned, never collected; free with gc_free */
void  gc_free(void *p);
void  gc_finalizer(void *obj, void (*fn)(void *, void *), void *cd);
void  gc_finalizer_unordered(void *obj, void (*fn)(void *, void *), void *cd);
void *gc_hide_pointer(void *p);           /* a pointer that keeps nothing alive */
void *gc_reveal_pointer(void *h);
void *gc_with_alloc_lock(void *(*fn)(void *), void *arg);   /* fn must not allocate */
void  gc_add_roots(void *lo, void *hi);   /* scan [lo, hi) until removed */
void  gc_remove_roots(void *lo, void *hi);
void  gc_add_root_pusher(void (*fn)(void));   /* fn calls gc_push_range during marking */
void  gc_push_range(void *lo, void *hi);
void *gc_stack_base(void);                /* NULL when the platform cannot tell */
size_t gc_collections(void);
bool   gc_is_incremental(void);
int    gc_parallel_markers(void);
```

### Write barrier

```c
GC_WB(obj, field, val);                  /* obj->field = val */
gc_wb_slot(&slot, val);                  /* slot = val       */
gc_wb_slot_atomic_relaxed(&slot, val);   /* atomic store, for slots read
                                            without a lock by other threads */
```

Today these are plain stores; a generational or concurrent collector adds
its work here (see [Future work](#future-work)). Collected memory is of two
kinds, and the rule depends on the kind:

- **Object memory**: everything from `gc_alloc`, `gc_alloc_atomic` and
  `CURRY_NEW*`, including an array that belongs to an object (a hash table's
  keys, a record type's accessors). Every store of a value into it goes
  through `GC_WB` or `gc_wb_slot`, whatever the value: an immediate such as
  `V_FALSE` too, because a snapshot barrier logs the value overwritten. The
  one exception is filling in an object just allocated, when nothing that can
  allocate runs between the allocation and the store, the right-hand side
  included. `e->message = make_string(...)` after `e` was allocated is not
  such a store: the call can allocate.
- **Scratch memory**: from `gc_alloc_scratch` and `CURRY_NEW_SCRATCH`.
  Short-lived working memory of the compiler, the reader and the algebra
  code. It is never promoted, so a minor collection scans it if it is
  reachable, and stores into it need no barrier. A pointer to scratch memory
  may be kept only in a root (the stack, a C local or global, the VM struct)
  or in other scratch memory, **never in object memory**: a minor collection
  does not trace through old objects, so it would not find scratch memory
  reachable only from one, and could free the young objects it holds. Memory
  that an object, a continuation or a long-lived structure points to (a
  dynamic-wind frame, a work item on the pool's queues) is object memory.

Stores into the VM stack, C locals and static or uncollectable roots need no
barrier. `gc_wb_slot` must still accept such a slot: one store path may serve
both, as in a list built through a tail pointer that starts at a C local and
then moves to each pair's `cdr`.

`tools/wb-audit.py BUILD_DIR` checks the rule with libclang, from a build
configured with `-DCMAKE_EXPORT_COMPILE_COMMANDS=ON`. For every store of a
`val_t` through a pointer it decides what memory the store writes, by
following the pointer's values through locals, arguments, return values,
pointer fields, globals and out-parameters, in every file. It fails on a store
into object memory that bypasses the barrier, on scratch memory stored in an
object's field, and on a store whose memory it cannot tell. Functions whose
callers it cannot read (the JIT's helpers, libffi's callback trampoline) are
listed in the tool (`UNSEEN_CALLERS`).

A `memcpy`, `memmove` or `memset` into object memory that holds references
(`val_t` or other pointers) must use `gc_wb_memmove(dst, src, n)` instead,
unless it fills in memory just allocated with nothing that can allocate in
between. The checker fails on one that does not.

A pointer that is not a `val_t` (an owned array, a `Chunk *`, a link to
another structure) is stored into object memory with `GC_WB_PTR(obj, field,
p)` or `GC_WB_PTR_AT(lvalue, p)`, under the same exception. This applies only
to a field that can hold a pointer into the collected heap. A field that only
ever holds other pointers (a `FILE *`, a Qt object, a libffi type) needs no
barrier; the checker decides from everything assigned to the field anywhere.
If a heap pointer is later stored into such a field, every store into it
needs the barrier from then on, and the checker says so.

### Blocking calls

```c
gc_thread_park();      /* immediately before a long or unbounded blocking call */
gc_thread_unpark();    /* immediately after it returns */
```

No-ops today. A collector that pauses threads at safe points would scan a
parked thread on its behalf instead of waiting for it. Never call
`gc_thread_unpark()` while holding a lock that another thread may need to
reach its own safe point (see `mailbox_push` in `src/actors.c`). C modules
use `curry_gc_thread_park()` / `curry_gc_thread_unpark()` from `curry.h`.

---

## Future work

The goal is collection without stopping all threads at once. The plan,
from the discussion that led to removing the generational backend (see
[`generational-gc-removal.md`](../archive/generational-gc-removal.md)):

1. **Write-barrier audit and checker.** Route every pointer store into an
   existing object through `GC_WB` / `gc_wb_slot`, and add a debug mode that
   finds stores that bypass it. Started: the rule above, and
   `tools/wb-audit.py`, which classifies every store of a `val_t` through a
   pointer, other pointers and bulk copies included, and finds none into
   object memory without the barrier; struct copies are checked like bulk
   copies. The JIT's generated code stores only into the VM stack and the
   VM's frames; object stores go through C helpers. Done (2026-12-26).
2. **Own non-moving collector, stop-the-world.** Segment-based allocator
   (BiBOP, see `docs/archive/performance-chez-kaappi.md` §3.2), per-thread
   allocation, conservative stack scanning, finalizers and weak links;
   replaces Boehm.
3. **Concurrent marking** with short start/end pauses that do not grow with
   the heap (as in Go).
4. **Per-thread handshakes instead of those pauses** (on-the-fly
   collection): no point at which all threads are stopped together.
5. Optionally, generational collection without moving objects (sticky mark
   bits).

Separately, the object header has an unused 8-byte `fwd` field
(`src/object.h`). Removing it would make every object 8 bytes smaller (a
pair would go from Boehm's 48-byte size class to 32).

## Stress mode

Boehm keeps only what it can reach from memory it scans. A value held only in
`malloc` memory or a thread-local variable can be collected while in use, and
normally that shows only when a collection happens at the wrong moment (#570).
A stress build makes collections frequent:

```bash
cmake -B build-stress -DCMAKE_BUILD_TYPE=Debug -DCURRY_GC_STRESS=ON
cmake --build build-stress -j$(nproc)
CURRY_GC_STRESS=1000 ctest --test-dir build-stress
```

`CURRY_GC_STRESS=N` collects once every N allocations made through the
`gc_alloc` functions (default 1000; 0 turns it off). Smaller numbers find more
and run much slower, and different numbers move the collections to different
places, so try several. It tests only code that runs, and direct `GC_MALLOC`
calls are not counted. Expect timeouts and failures in tests that measure time
or memory. Build in a directory inside the source tree, or the tests do not
find the library modules.

### Thread-local Scheme values

Boehm does not scan thread-local storage. A `CURRY_THREAD_LOCAL val_t` is safe
only when something it scans also holds the value: a C-stack local, a VM field
(`vm->sr_local_macros` is one, #600) or an uncollectable object. Each such
variable needs a `gc-ok:` comment saying which, on its line or the line above.
`tests/check_tls_values.sh` (the `tls_values` test) fails when one lacks it. The
audit in #601 found no other case: `malloc` memory in `src/` holds no `val_t`,
and wind frames, STM state and FFI callbacks are pinned or registered roots.
