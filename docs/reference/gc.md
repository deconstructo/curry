# Garbage Collector Reference

Curry has its own garbage collector (`src/gc/`, behind `src/gc.h`):
conservative, non-moving, thread-safe and stop-the-world. Its design and the
reasons for it are in
[`docs/thoughts/own-collector-design-2026-12-26.md`](../thoughts/own-collector-design-2026-12-26.md).

- **Non-moving:** an object stays at the same address for its whole life. A
  C pointer to a live object never goes stale, and `%object-id` is stable.
- **Conservative:** the collector scans the C stacks, registers, the
  writable data of curry and its C modules, and collected memory, and treats
  any word that points into an object as a reference to it. C code can keep
  Scheme values in local variables, in collected structs and in globals
  without registering anything.
- **Stop-the-world:** each collection stops all registered threads while it
  marks and sweeps. Pause length grows with the amount of live data.

Until 2.0 curry used the [Boehm–Demers–Weiser](https://www.hboehm.info/gc/)
collector. It was removed in 2.0 (`docs/thoughts/core-rebuild-2026-12-25.md`,
D4.5): the value layout of 2.0 needs segments that hold one type each, which
only curry's own collector has. The 1.x releases on `main` still use Boehm,
and their copy of this page describes it.

`--gc own` is accepted on the command line for compatibility; any other
`--gc` value exits with an error. The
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

Force a full collection. Returns `#<void>`.

### `(gc-mode)`

Returns the symbol `own`. (Under 1.x it returned `boehm`.)

### `(gc-heap-size)`, `(gc-free-bytes)`, `(gc-total-bytes)`

Current heap size, estimated free bytes in the heap, and total bytes
allocated since the process started (fixnums).

### `(gc-stats)`

An alist of collector statistics. Times are in nanoseconds.

```scheme
(gc-stats)
; ⇒ ((heap-size        . 33554432)
;     (free-bytes       . 4374528)
;     (parallel-markers . 1)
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
| `major-count`, `major-total-ns`, `major-max-ns` | Whole collections: count, total and longest duration. |
| `stw-count`, `stw-total-ns`, `stw-max-ns` | Stop-the-world intervals: the pauses every thread sees. Today one per collection. |
| `stw-ring-ns` | The last 1024 stop-the-world durations, oldest first. Sort it for percentiles. |
| `parallel-markers` | Always 1: the collecting thread marks alone. |
| `incremental` | Always `#f`: the collector has no incremental mode. |

### `(gc-stats-reset!)`

Zero all counters and clear the ring. Call before a benchmark run.

### `(gc-enable-incremental!)`

Accepted and does nothing: the collector has no incremental mode. (Under 1.x
it switched Boehm to incremental mode.)

### `(gc-set-free-space-divisor! n)`

After each collection the next one starts once the program has allocated
`max(32 MB, live × 3 / n)` bytes, where `live` is what the collection kept.
The default is 3. Higher values collect more often and keep the heap
smaller. The environment variable `GC_FREE_SPACE_DIVISOR` sets it from
process start.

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

| Setting | Default | Override |
|---|---|---|
| Initial heap, and the least allocation between collections | 32 MB | `GC_INITIAL_HEAP_SIZE=64M` (suffixes K, M, G) |
| Free-space divisor | 3 | `GC_FREE_SPACE_DIVISOR=n` or `(gc-set-free-space-divisor! n)` |
| Heap limit | none | `--gc-max-heap N` or `(gc-set-max-heap! bytes)` |

The 32 MB comes from measurements under Boehm (#645): with a heap of about
1.7 MB, a loop that allocates 30 MB of flonums ran about 150 collections,
each marking the whole live set to free little. The address space is
reserved; pages are used only when allocated into, so resident memory at
start-up does not grow with it.

`CURRY_GC_STOP_REPORT=1` prints one line per collection: the time to stop
every thread, the threads suspended, the pause and the live data.

---

## C API

### Allocation

```c
void *gc_alloc(size_t n);                   /* may contain GC pointers   */
void *gc_alloc_atomic(size_t n);            /* pointer-free data         */
```

The scanned variants return zeroed memory; the `_atomic` variants do not,
so initialize every byte. Use the `_atomic` variants for data that never
holds pointers (strings, numbers, byte buffers): the collector does not scan it, so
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
  `gc_alloc_uncollectable` memory needs no registration: the collector scans it.
- A slot in `malloc`/`new` memory that is set once and never changed:
  register it after storing the value (or use `gc_register_root_val`).
- A slot in `malloc`/`new` memory whose value changes: keep each new value
  reachable some other way (for example a list held in a global, as the Qt6
  module's `keep_alive` does), or move the slot into GC memory.

### Threads

Call `gc_register_thread()` at the start of every thread that touches
Scheme values and `gc_unregister_thread()` on its exit path. Threads
created with `pthread_create` in a file that includes `gc.h` go through a
redirect that keeps the start argument alive until the new thread
registers.

A thread that a C library created (a callback thread) and that called
`gc_register_thread()` calls `gc_unregister_foreign_thread()` before it
exits.

### Only through gc.h

`src/gc.h` is the interface to the collector and includes its inline part
(`src/gc_own.h`); `src/gc.c` holds what does not depend on the collector
(statistics, stress mode, registered roots, root pushers), and `src/gc/` the
rest. They meet in `src/gc_backend.h`.

The collector, in brief (the design note has the reasons):
- 64 KB segments, each holding objects of one kind (scanned, atomic,
  scratch, uncollectable, pair, flonum, source pair) and one size class; objects over
  8 KB get spans of whole segments. Segments and large objects come from
  64 MB reserved chunks, and free memory is given back to the system after
  a few collections without use (`src/gc/seg.c`).
- Each thread allocates by moving a cursor through a run of free slots
  (`src/gc_own.h`, `src/gc/own_heap.c`).
- A collection stops all threads: at a safe point (the VM's interrupt
  check, the allocation slow path), or parked in a blocking call, or, if a
  thread does neither within about 1 ms, suspended (`src/gc/own_threads.c`).
- It marks conservatively from thread stacks and registers, the writable
  data of curry and of the C modules it loads (`gc_add_image_of`, called by
  `modules.c`), `gc_add_roots` ranges, root pushers and uncollectable
  objects, then sweeps in the pause (`src/gc/own_mark.c`).
- It has one marker, and no incremental mode.

Nothing outside `src/gc.h`, `src/gc.c`, `src/gc_own.h`, `src/gc_backend.h`
and `src/gc/` touches the collector's internals. What `gc.h` offers besides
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

The collector scans a parked thread on its behalf, from the registers and
stack it had when it parked, and does not wait for it. So between the two
calls, code must not touch the collected heap: no allocation, and no heap
pointer loaded or created then and kept only in a register or a deeper
frame (`src/gc.h` has the details). Never call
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
   allocation, conservative stack scanning, finalizers. Done: it replaced
   Boehm in 2.0.
3. **Concurrent marking** with short start/end pauses that do not grow with
   the heap (as in Go). This is the goal for 2.x.
4. Optionally, generational collection without moving objects (sticky mark
   bits).

Per-thread handshakes instead of those pauses (on-the-fly collection: no
point at which all threads are stopped together) were stage 4 of this plan.
They were dropped from 2.x on 2026-12-29: short pauses are enough for now.
Nothing built so far rules them out later: the safe points and the parking
of blocking calls that they would need are part of the current collector.

The value layout of 2.0 (`docs/thoughts/value-layout-2026-12-27.md`) gives
pairs and flonums no header at all; the header of every other object is
8 bytes since the unused forwarding word was removed. A pair, flonum or
bytecode closure value is the object's address plus a tag of 4, 8 or 12
(`src/value.h`), so it points inside the object. The marker needs nothing
for this: it already finds the start of an object from any address inside
it (`seg_object_start`). C code must make such values with `vptr` on a
`Pair *`, `Flonum *` or `BcClosure *`, never through `void *`; Debug
builds stop at once if a pair or flonum reaches `vptr` untyped
(`gc_is_headerless`).

## Stress mode

The collector keeps only what it can reach from memory it scans. A value held only in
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
places, so try several. It tests only code that runs. Expect timeouts and failures in tests that measure time
or memory. Build in a directory inside the source tree, or the tests do not
find the library modules.

### Thread-local Scheme values

The collector does not scan thread-local storage. A `CURRY_THREAD_LOCAL val_t` is safe
only when something it scans also holds the value: a C-stack local, a VM field
(`vm->sr_local_macros` is one, #600) or an uncollectable object. Each such
variable needs a `gc-ok:` comment saying which, on its line or the line above.
`tests/check_tls_values.sh` (the `tls_values` test) fails when one lacks it. The
audit in #601 found no other case: `malloc` memory in `src/` holds no `val_t`,
and wind frames, STM state and FFI callbacks are pinned or registered roots.
