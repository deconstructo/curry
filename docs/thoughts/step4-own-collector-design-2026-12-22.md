# Step 4, option C: a collector of our own (design draft, 2026-12-22)

Status: **first draft for Scáth.** Nothing is built. Section 12 lists the decisions that are needed before any code is written.

**Revised 2026-12-26** by `own-collector-design-2026-12-26.md` for phase 1, step 3 of the core rebuild. Where the two differ, the revision wins; this draft is kept unchanged as the record.

Background: `step4-allocation-across-cores-2026-12-22.md`. On 10 cores, code that allocates runs at most 1.5× faster than on one, because each thread refills its free list from Boehm's global allocation lock once per 4 KB heap block. Larger heap blocks helped (2.1×) but Boehm does not support blocks larger than a page, so on Linux they abort (section 2.6 there). Scáth chose option C on 2026-12-22: a collector of our own.

## 1. What this replaces, and what it does not

**Earlier decision.** The same morning, Scáth chose "an allocator of our own under Boehm first" (option B; `architecture-direction-2026-12-20.md`, Q2). Option C replaces that as the next step. B's open question (how much memory chunks kept alive under Boehm would cost) does not arise in C. **To confirm (question 1):** B is skipped, not done first.

**Full replacement, not a split.** The earlier note described C as "our own small objects, Boehm for large objects". In that split, each collector must find the pointers that the other's objects hold: Boehm would have to scan all our segments as roots (dead objects too, keeping Boehm objects alive by mistake), and our marker would have to look inside Boehm's objects, which Boehm offers only through its custom mark procedures. Two collectors, two stop-the-world mechanisms and two heaps to keep consistent cost more than a large-object space of our own (section 5.5). This draft therefore replaces Boehm entirely, as stage 2 of the existing plan in `docs/reference/gc.md` ("Own non-moving collector, stop-the-world"). Boehm stays available as a build option while the new collector is proved (section 9).

**What it is not (yet).** It stops all threads to mark, as Boehm does. Concurrent marking and per-thread handshakes (stages 3 and 4 of the plan in `gc.md`) come later. This draft only makes sure that nothing here rules them out.

## 2. Goals and how they are measured

1. **Allocation scales across cores.** A thread takes a global lock once per segment (thousands of objects), not once per 4 KB block. Measured with `tests/bench_blackhole.scm` (10 threads; today 11.1 s, 1.53×) and the parallel live-heap workload. The target is a number to beat, not a promise: at least the 2.1× that 16 KB blocks gave, on Linux as well as macOS.
2. **No slower on one thread.** r7rs-benchmarks and `bench_ci` within noise of Boehm, or faster.
3. **Pauses no longer than Boehm's** with one marker (`gc.md`, "Pause times"), and no sweep inside the pause.
4. **Memory no worse than Boehm's** (peak resident size) on the same workloads.
5. **The same guarantees to C code:** objects never move, C code may keep values in local variables without registering them (conservative stack scanning), and the documented rules for globals, `malloc` memory and thread-local storage stay as they are.
6. **Same on macOS and Linux**, x86-64 and arm64, any page size.

## 3. What Boehm does for curry today

Every use of Boehm in `src/` and `modules/` (counted on main at 918f7d00), and what replaces it:

| Boehm feature | Uses | In the new collector |
|---|---|---|
| `GC_MALLOC` (scanned, zeroed) | 15 direct, plus `gc_alloc*` | scanned kinds (section 5.2) |
| `GC_MALLOC_ATOMIC` (not scanned, not zeroed) | 5 direct, plus `gc_alloc_atomic*` | atomic kind |
| `GC_MALLOC_UNCOLLECTABLE` (scanned, never freed until `GC_FREE`) | 12 | uncollectable kind, a root while it lives |
| `GC_FREE` | 8 | frees uncollectable memory; a no-op for collectable memory (section 5.8) |
| `GC_REALLOC` | 5 | allocate, copy, return the new block |
| finalizers (`GC_register_finalizer_no_order`, `gc_finalizer`) | 6: bignum, rational, MPFR, string extension, ports | finalization queue (section 5.9) |
| scanning of stacks and registers of registered threads | all threads | conservative stack scanning (section 6) |
| scanning of global data of the executable and loaded libraries | implicit | data segments of curry and its modules (section 6.3) |
| `GC_push_other_roots` (VM stacks and frames) | `src/vm.c` | root scanners registered with the collector |
| `GC_add_root`, `GC_remove_root`, `gc_register_root*` | 3 | root ranges |
| `GC_call_with_alloc_lock` | `src/vm.c` (the VM list) | a mutex of its own |
| `GC_HIDE_POINTER` | JIT code pointers | not needed (our marker ignores addresses outside its heap); kept as a no-op macro |
| `GC_pthread_create` redirect, `GC_register_my_thread` | threads | `gc_register_thread`, as CLAUDE.md already requires |
| statistics, `GC_set_on_collection_event`, heap size settings | `src/gc.c` | our own counters, same `(gc-stats)` keys |

Weak references and disappearing links: curry uses none today, so they are not needed for the first version; the design leaves room for a weak kind.

## 4. Overview

- The heap is made of **segments**: aligned blocks of memory (64 KB to start with; section 5.1) that each hold objects of **one size class and one kind**.
- Each thread allocates from **segments it owns**, without a lock. It takes the global lock only to get another segment.
- A collection **stops all threads**, marks from the roots (stacks, registers, data segments, registered roots), conservatively, with one marker.
- There is **no sweep inside the pause**. A segment's mark bits become its allocation bits the next time a thread takes the segment, so sweeping is spread over the allocating threads, without a lock (section 5.4).
- Objects larger than the largest size class go to a **large-object space**, one mapping each (section 5.5).

## 5. The heap

### 5.1 Segments and the segment table

A segment is `SEG` bytes, aligned to `SEG`, so the segment of any address is `addr & ~(SEG-1)`. Our code maps memory with `mmap` and trims the ends to get that alignment (map `SEG` extra, unmap the unaligned head and tail): this is exactly what Boehm 8.2 does not do, and the reason its 16 KB blocks fail on 4 KB pages.

To decide whether a word on a stack points into the heap, the collector looks its segment address up in a **segment table**: a two-level radix table on the address (as Boehm's block index), with one entry per segment holding its descriptor, or nothing. A lookup is two loads.

Each segment has a descriptor (kept apart from the segment's data, so that the data can be all objects): kind, size class, object size and its reciprocal (for finding an object's start from an interior address without division), owner thread, the epoch of its last sweep, and two bitmaps of one bit per object: **allocated** and **marked**.

`SEG` starts at 64 KB: 2,048 pairs or flonums of 32 bytes per segment, against 128 per lock acquisition today. It is one constant, to be tuned between 32 KB and 256 KB in milestone 3: larger means fewer lock acquisitions, but more memory held by threads in partly used segments (one per size class in use per thread).

### 5.2 Size classes and kinds

**Size classes:** multiples of 16 bytes up to 128, then steps of no more than 12.5% up to 8 KB (about 40 classes). Objects are 16-byte aligned, as `malloc` memory is, because C modules allocate C structs with `gc_alloc`.

There is **no extra byte per object.** Boehm adds one in interior-pointer mode, so that a pointer just past the end of an object keeps it alive; that byte is why a 32-byte pair takes 48 bytes today. Without it, a pair is in the 32-byte class: **pairs a third smaller, with no change to the object layout and nothing broken for C modules.** The cost: a pointer exactly one past the end of an object counts as a pointer to the next object, so the object itself is not kept alive by it alone. Curry's C code does not hold only an end pointer into a heap object while it allocates, as far as is known; milestone 1 includes a search for such loops, and the stress mode (section 10) is the check.

**Kinds** (a segment holds one kind):

| Kind | Scanned | Zeroed at allocation | Freed by |
|---|---|---|---|
| scanned | yes, every word, conservatively | yes | collection |
| atomic | no | no (as `GC_MALLOC_ATOMIC`) | collection |
| uncollectable | yes, as a root | yes | `gc_free` only |

The uncollectable kind is not rare: **every interned symbol is an uncollectable object** (`src/symbol.c`), besides VM structs and root arrays. So uncollectable objects live in segments like the others, and the marker scans those segments' allocated objects as roots, instead of keeping a list of separate root ranges.

Later, a **typed** kind for objects with a curry header (`Hdr.type` tells which words are pointers), scanned precisely instead of conservatively, which keeps less dead data alive by mistake (section 11).

### 5.3 Allocating

Each thread has an allocation context (registered as a root range; thread-local storage is not otherwise scanned): for each kind and size class, the segment it is filling and a cursor into it.

**Fast path,** inline in the core and an exported function for C modules: find the next object in the current segment whose allocated bit is clear (`ctz` over the inverted bitmap word), set the bit, zero the object for scanned kinds, return. No lock, no atomic operation: only the owner writes these bits outside a collection.

**Slow path,** when the segment is full: give it back and take another segment of the same class with free objects, or an empty segment, from a global pool, **under the one global lock**. This is the only lock on the allocation path, taken once per segment. The pool is a list per size class, so the critical section is a few pointer operations. If contention shows up in milestone 3 anyway, the pool can be split per CPU.

Bytes allocated are counted per thread and added to a global counter at each slow path, never per object. When the global count passes the collection threshold (section 5.7), the thread that passed it starts a collection.

### 5.4 Sweeping without a sweep phase

After marking, an object is live if and only if its marked bit is set. So the sweep of a segment is: **allocated bits := marked bits, marked bits := 0.** Instead of doing this for every segment inside the pause, the collector advances a global epoch, and a segment whose epoch is older than the current one is swept by the next thread that takes it from the pool (a copy of two small bitmaps: 256 bytes for a 64 KB segment of 32-byte objects), before it allocates from it. A segment that no thread takes is swept by the marker at the start of the next collection, before marking.

Consequences:
- No sweep in the pause, and no sweep under a lock: each allocating thread sweeps the segments it uses.
- The memory of dead objects is not written at sweep time; scanned objects are zeroed when they are allocated again, and atomic ones never are.
- A segment whose allocated bits are all clear after its sweep is empty; empty segments go back to a shared pool for any size class, and memory is returned to the system (`madvise`) when the pool stays large across collections.

### 5.5 Large objects

Above 8 KB, each object has its own mapping, rounded up to pages, with a descriptor in the segment table for every `SEG`-sized piece it covers (so that interior pointers anywhere in a large vector or string are found). A large object is freed when it is not marked at the end of a collection. Large objects are allocated under the global lock; they are rare enough by count.

### 5.6 Interior pointers and object starts

A word `w` on a stack or in a scanned object is a pointer to object `o` if: `w`'s segment is in the table; the segment's kind is not free; `i = (w - data_start) * reciprocal` is a valid index; and object `i`'s allocated bit is set. Then `o` = `data_start + i * size`. Words that point to free slots, outside the heap, or to the descriptor area are ignored. Interior pointers count everywhere, as with Boehm today (C code holds `str_data(s)` pointers into strings, for example).

### 5.7 When to collect

Collect when the bytes allocated since the last collection pass `max(min_heap, live_after_last * (1 + 1/divisor))`. `min_heap` defaults to 32 MB, as curry's Boehm default, so that small programs do not collect often; `GC_INITIAL_HEAP_SIZE` and `GC_FREE_SPACE_DIVISOR` keep their meaning. `gc-set-max-heap!` keeps its meaning (allocation fails with an out-of-memory error above it, after a collection).

### 5.8 Freeing and reallocating

`gc_free(p)`: for uncollectable memory, frees it. For collectable memory, nothing: the object is reclaimed when it is unreachable. Of the 8 `GC_FREE` calls today, those in `vm.c`, `ffi.c`, `compiler.c`, `symbol.c` and `gc.c` free uncollectable memory (checked); the two in `ir.c` free collectable arena blocks early, and become no-ops.

`gc_realloc(p, n)`: allocate `n` of the same kind, copy `min(old, n)`, return the new pointer. The old object is reclaimed when unreachable.

### 5.9 Finalizers

A table maps an object to its finalizer. After marking, every unmarked object in the table is marked (with everything it reaches) and moved to a queue, so that its memory is not reused before the finalizer has run. A finalizer thread of our own (registered) runs the queue. This is Boehm's "no order" behaviour, which is what curry asks for everywhere except `gc_finalizer` (ports), where the order between ports does not matter either.

## 6. Roots

### 6.1 Stacks and registers

Every registered thread's stack, from its current top to its base, and its registers, are scanned conservatively, as Boehm does. How the collector gets a consistent top and registers depends on how threads are stopped (section 7).

### 6.2 Registered roots and root scanners

- `gc_register_root` and friends: ranges scanned at every collection, as today.
- Root scanners: functions called during marking that push ranges (replacing `GC_set_push_other_roots`, used by `vm.c` for VM stacks and frames, which live in uncollectable memory or `malloc` memory).
- Each thread's allocation context.

### 6.3 Global data

Boehm scans the writable data of every loaded image, the system libraries included. The new collector scans the data and BSS of **the curry executable and of the modules it loads** (found with `dladdr` / `dl_iterate_phdr` on Linux and `_dyld_register_func_for_add_image` with `getsectiondata` on macOS, filtered to curry's own images). A Scheme value kept only in a system library's globals is not supported today in practice (`gc.md` already says that memory curry did not allocate is not scanned), so this narrows nothing documented, and it shortens every pause by the size of the system libraries' data. **To decide (question 4):** this is a behavioural change for any C module that kept a Scheme value in a global of a library it links, not of its own.

## 7. Stopping threads

Two ways, and the choice matters beyond this draft.

**S1. Signals and thread suspension, as Boehm does.** On Linux, a signal to each thread; its handler saves the registers on its stack and waits. On macOS, `thread_suspend` and `thread_get_state` from Mach. Works whatever the thread is doing, in any C code.
- For: no change to the VM or JIT; C modules need nothing new.
- Against: platform code that is hard to get right (signal safety, `EINTR` in every blocking call, Mach thread states per architecture); and it leads nowhere: concurrent marking with per-thread handshakes (plan stage 4) needs threads that stop themselves at known points anyway.

**S2. Cooperative safe points.** A thread stops itself when it sees a request: in the allocation slow path, at VM calls and backward jumps, at JIT loop back-edges, and in `gc_thread_unpark`. A thread that is blocked or running native code that does not touch the heap is **parked** (`gc_thread_park`, which curry already calls around blocking calls; FFI calls would park automatically), and the collector scans it on its behalf from the top and registers it saved when it parked.
- For: no signals, the same code on every platform, and it is the mechanism stage 4 needs.
- Against: a poll at VM calls and backward jumps (a load and a branch, to be measured; it was removed once, `vm.c`'s `L_DISPATCH` comment says where); the JIT must emit polls; and a thread running a long C builtin (a huge GMP multiplication, a C sort) delays every collection until it returns. A debug mode reports threads that take more than a set time to stop.

**Recommendation: S2,** with automatic parking around FFI calls and around known long-running builtins. **This is question 2.**

Either way, `fork()` in a threaded curry must leave the collector usable in the child (Boehm uses `pthread_atfork`); curry runs subprocesses with `posix_spawn`, so this is a smaller matter than it is for Boehm.

## 8. Changes to curry's interface

- **`src/gc.h` becomes the only way in.** The 46 direct Boehm calls outside `gc.[ch]` (listed in the earlier note) move to `gc_*` functions: `gc_alloc_uncollectable`, `gc_free`, `gc_realloc`, `gc_finalizer`, `gc_add_root_scanner`, and the VM list's own mutex. This is milestone 1; it changes no behaviour, runs on Boehm, and can be merged by itself.
- **C modules** allocate through `gc_alloc*`, which becomes an exported function call instead of an inline `GC_MALLOC`. Modules built in this tree are rebuilt anyway.
- **Breaking-change candidates** (each to be decided, not chosen here):
  - Out-of-tree C modules that call Boehm (`GC_MALLOC` and friends) directly stop working when Boehm is removed. *For removing Boehm:* one collector to maintain, no Boehm dependency. *Against:* those modules must change to `gc_*` (a rename). Mitigation: keep Boehm as a build option for one release, as `--gc boehm` was kept.
  - `gc.h`'s inline functions become calls: modules must be rebuilt (binary interface). *For:* the collector can change without rebuilding curry's callers again. *Against:* one call per allocation in modules (the core keeps the inline fast path).
  - Removing `Hdr.fwd` stays a separate decision (pairs already shrink to 32 bytes without it, section 5.2; with it removed, a pair is 24 bytes and fits a 24-byte class only if 8-byte alignment is allowed for curry's own objects).

## 9. Milestones

1. **One interface** (`gc.h` only). No behaviour change, on Boehm. Small PR.
2. **The collector**, behind `-DCURRY_GC=own` (Boehm stays the default): segments, size classes, the three kinds, allocation, lazy sweep, large objects, marking, roots, finalizers, stopping threads (S1 or S2), statistics. Exit: the whole test suite passes under both collectors, on macOS and Linux, Debug and Release, and in stress mode.
3. **Measure and tune**: black hole scaling, the large live heap, r7rs-benchmarks, `bench_ci`, peak memory, pauses; `SEG` between 32 and 256 KB; on macOS, Linux arm64 (Docker) and Linux x86 (Scáth's Fedora machine). Exit: goals 1–4 of section 2 met, or a written reason why not.
4. **Switch the default**, Boehm kept as an option for one release, then removed.

After that, each separately: parallel marking; the typed kind (precise heap scanning); the write-barrier audit and concurrent marking (plan stage 3); handshakes (stage 4).

No time estimate yet; milestone 2 is the large one (several thousand lines of C in `gc.c` and new files, plus the safe points for S2).

## 10. Testing

- Both collectors in CI during milestones 2 and 3.
- Stress mode (`CURRY_GC_STRESS`) with the new collector: collect every few allocations, so that a value held where the collector does not look is lost at once.
- A debug mode that fills dead objects with a pattern when their segment is swept, so that a use after free shows as a wrong value at once instead of rarely.
- A heap check after marking (debug): every allocated bit is in range, every marked object is allocated, the segment table and the pools agree.
- Unit tests for the parts that are easy to get wrong: the aligned mapping, the reciprocal for object starts at every size class, bitmap search at segment ends, large objects that span several table entries.

## 11. Existing collectors that could save milestone 2

Two collectors were written for this very situation (a language runtime leaving Boehm, keeping conservative stack scanning). Each could replace most of milestone 2; neither has been tried with curry.

- **Whippet** (Andy Wingo, for Guile, which also used Boehm): an embeddable C library with an Immix-derived mark-region collector, optionally parallel and generational, with conservative stack and heap scanning. Its notice reads like the MIT licence; to be confirmed. Still under active development. Used by copying it into the tree.
- **Memory Pool System** (Ravenbrook): mature, BSD 2-clause since 2020 (compatible with curry's GPL), with lock-free allocation points and support for ambiguous (conservative) roots. Its automatic pools need an object format (methods to skip and scan each object), so every object needs a header that gives its size, which curry's raw C allocations do not have. Emacs's experimental `igc` branch uses it.

**To decide (question 3):** spend a few days trying Whippet behind `-DCURRY_GC=whippet` before writing milestone 2 ourselves? *For:* much less code of our own, a design already tested on a Scheme. *Against:* a dependency still changing, and a collector whose internals curry does not control.

## 12. Questions for Scáth

1. **Option B:** skip it (C replaces it as the next step), as section 1 proposes?
2. **Stopping threads:** S2 (cooperative safe points, the route to handshakes) or S1 (signals and Mach, as Boehm)?
3. **Existing collector:** try Whippet first, or write our own?
4. **Global data:** scan only curry's own images (section 6.3)?
5. **Boehm's future:** keep it as a build option for one release after the switch, then remove it?

## Sources

- bdwgc 8.2.12 source (`os_dep.c`, `mallocx.c`, `pthread_support.c`), read 2026-12-22.
- [Whippet repository](https://github.com/wingo/whippet); [Whippet progress update](https://wingolog.org/archives/2024/09/18/whippet-progress-update-feature-complete); [Nofl: a precise Immix (arXiv 2503.16971)](https://arxiv.org/html/2503.16971v1).
- [Memory Pool System licence](https://memory-pool-system.readthedocs.io/en/latest/copyright.html); [MPS overview](https://memory-pool-system.readthedocs.io/en/latest/guide/overview.html); [Emacs igc notes](https://yhetil.org/emacs/m2pluogiy5.fsf@Pro.fritz.box/2-igc.org).
- Dybvig, Eby and Bruggeman, "Don't Stop the BiBOP" (1994), summarised in `docs/archive/performance-chez-kaappi.md` §3.2.
- Cill spec §2.4 (pluggable GC interface).
