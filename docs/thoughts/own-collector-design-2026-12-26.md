# The own collector: design for phase 1, step 3 (2026-12-26)

Status: **decided 2026-12-26.** Scáth accepted every recommendation of section 10 (D4.1–D4.5 and C1–C4). Nothing is built yet; section 8 is the plan.

## 0. What this note is

`step4-own-collector-design-2026-12-22.md` (called "the draft" below) is the first design of a collector of our own. It was written before the core-rebuild decisions of 2026-12-25 and before the write-barrier audit. This note revises it for phase 1, step 3 of `core-rebuild-2026-12-25.md`:

- Where this note says nothing, the draft stands: segments, the segment table, the aligned `mmap`, lazy sweep, interior pointers, the large-object space, finalizers on a queue, the roots, the testing plan.
- Where the two differ, this note wins. The draft stays unchanged, as the record of the first design.

Section 1 lists what has changed since the draft. Section 2 gives new measurements. Sections 3–7 are the design changes. Section 8 is the build plan, section 9 what changes for C code, and section 10 the decisions.

## 1. What has changed since the draft

| Then (2026-12-22) | Now |
|---|---|
| Milestone 1: make `gc.h` the only way into the collector | **Done.** The `gc_boundary` test enforces it. No direct Boehm call remains outside `src/gc.[ch]`. |
| Write barrier: plan stage 3, later | **Done (#950, #953, #955).** Every store into object memory goes through `GC_WB`, `GC_WB_PTR` or `gc_wb_memmove`, or fills in memory just allocated. `tools/wb-audit.py` checks this. |
| Kinds: scanned, atomic, uncollectable | A fourth kind exists in the interface: **scratch** (D8). It is short-lived working memory, and object memory never points to it. |
| Pairs keep their header; size classes only | **D1 = B:** pairs and flonums become headerless, in typed segments, with 4 low tag bits. That is phase 1, step 4, on this collector only. |
| Boehm kept as an option for one release | The core-rebuild plan recommends removing Boehm in 2.0 (D4.5, open). |
| S1 or S2 for stopping threads | The core-rebuild plan assumes S2 (section 6.6 there). The hooks exist: 37 `gc_thread_park` calls, a flag that the VM checks at every instruction, and `bcjit_poll` at JIT loop heads. |

The five questions of the draft (section 12 there) are still open as **D4.1–D4.5**. Section 10 restates them with updated recommendations, plus four new ones.

## 2. What curry allocates (measured 2026-12-26)

These numbers come from a temporary build that counted every `gc_alloc*` call by kind and size, on `pre-2.0` at 9e9547a2 (Release, LLVM, FFI). The build was removed afterwards. Here "atomic" means `gc_alloc_atomic`, and "object" means `gc_alloc` and `CURRY_NEW`.

| Workload | Allocations | Largest groups (share of count) | ≤ 32 bytes | ≤ 128 bytes | Objects > 8 KB |
|---|---|---|---|---|---|
| `bench_ci.scm` | 56.8 M | atomic 24 B **56.3%**, object 32 B **26.8%** | 83.1% | 97.2% | 28 |
| `bench_numeric.scm` | 330 M | atomic 24 B **77.8%**, atomic 48 B 6.3%, object 48 B 5.3% | 84.1% | 100% | 220 |
| `bench_blackhole.scm` | 8,929 M | atomic 24 B **96.1%** | 96.4% | 100% | 145 |
| `r7rs_tests.scm` | 16.9 M | object 32 B **83.8%**, atomic 64 B 6.0% | 84.0% | 99.9% | 119, but **36% of bytes** |

What follows from them:

1. **Flonums (atomic, 24 bytes: a 16-byte header and a double) and pairs (object, 32 bytes) are 83–96% of all allocations** in every workload. The collector's fast path is in practice two size classes. This supports D1 (headerless pairs and flonums in typed segments) and decision C2 below (their own segments from step 3).
2. **Large objects are rare by count:** at most a few hundred per run. They can be large in bytes, though: in `r7rs_tests`, 36% of bytes, mostly scratch memory over 64 KB (IR and compiler arenas, 40 blocks, 318 MB). A mapping per large object, under the global lock, is fine. The large-object space needs kinds too (scratch, atomic).
3. **Uncollectable allocations are negligible in number.** Keeping them in ordinary segments costs nothing.

Size, today with Boehm and in this design:

| | Boehm today | Step 3 (this collector, current layout) | Step 4 (D1 layout) |
|---|---|---|---|
| pair | 48 bytes (32 + Boehm's extra byte) | **32** | 16 |
| flonum | 32 bytes (24 + 1) | 32 (24 rounded up to 16-byte alignment) | 16 |

So step 3 by itself makes pairs a third smaller. Flonums only shrink in step 4, when they lose their header.

## 3. Allocation: bump pointer within free runs

**What changes from the draft.** The draft's fast path searched the segment's allocated bitmap for the next clear bit (`ctz`) and set that bit for every object. Phase 3 of the core-rebuild plan asks for something else: allocation inline in native code as "a bump of the thread's segment pointer and a limit check". The two do not fit together: a bitmap search per object cannot be written as a bump and a compare. This note changes the fast path so that phase 3 can inline it without changing the collector again.

**The design.**

- A **free run** is a sequence of free slots that lie next to each other in a segment (allocated bits clear). One size class per segment means a run is simply a stretch of clear bits.
- For each (kind, size class), the thread's allocation context holds `cursor` and `limit`, the bounds of its current run.
- **Fast path:** `p = cursor; if (p + size <= limit) { cursor = p + size; return p; }`. That is one load, one add, one compare, one store. No bit is written per object.
- **Slow path:** find the next run in the same segment (scan the bitmap for the next clear stretch). If there is none, retire the segment and take another under the global lock (unchanged from the draft).
- **Allocated bits** for the part of a run already used, `[run_start, cursor)`, are set in bulk:
  - when the thread leaves the run (slow path), and
  - when a collection stops the thread.

  So while threads are stopped, the bitmaps are exact, and the conservative pointer check of the draft's section 5.6 works unchanged.
- **Zeroing:** `gc_alloc` promises zeroed memory, and C code relies on it (#955 removed two redundant `memset`s because of it). A run of a scanned kind is cleared with one `memset` when the thread takes it, not object by object. Atomic runs are not cleared, as today.

**Why this suits curry:** most objects die young (section 2), so after a collection most segments are almost empty and runs are long. A thread then spends nearly all its time in the five-instruction fast path.

**At the end of a collection** every thread's current runs are dropped, and each thread takes new ones on its next slow path. That costs one slow path per size class in use, per thread, per collection. It means no thread holds a run whose bitmap the sweep has changed under it. It also bounds the memory that idle threads keep: curry runs **one pthread per actor**, and an actor that waits in `receive` holds nothing after the next collection.

## 4. Kinds and typed segments

A segment holds one size class and one **segment kind**. Segment kinds for step 3:

| Segment kind | Comes from | Scanned | Zeroed |
|---|---|---|---|
| `object` | `gc_alloc`, `CURRY_NEW*` | yes, conservatively | yes |
| `atomic` | `gc_alloc_atomic`, `CURRY_NEW*_ATOM` | no | no |
| `scratch` | `gc_alloc_scratch`, `CURRY_NEW_SCRATCH` | yes, conservatively | yes |
| `uncollectable` | `gc_alloc_uncollectable` | yes, as a root | yes |
| `pair` | the pair constructor (new internal `gc_alloc_pair`) | yes | yes |
| `flonum` | the flonum constructor (new internal `gc_alloc_flonum`) | no | no |

**Scratch in its own segments (decision C1).** In step 3 nothing distinguishes scratch from object memory: both are scanned and both are freed by collection. The difference matters only in 2.x, when a minor collection must scan live scratch memory but not old objects.
- *For own segments now:* the 2.x generational step then needs no new allocation path, and the scratch/object split shows in the statistics from the start. A scratch pointer stored into an object (forbidden by D8) can be detected in a debug mode: after marking, check that no object holds a pointer into a scratch segment.
- *Against:* one more set of current runs per thread, so a little more memory held in partly used segments.
- *Recommended: own segments.*

**Pairs and flonums in their own segments from step 3 (decision C2).** In step 3 pairs and flonums still have their header. Giving them their own segment kinds now means two internal allocation functions, used only by the constructors in `src/`. Modules never allocate pairs or flonums directly; they call `curry_cons` and similar.
- *For:* step 4 then changes only the layout, not the allocator. The marker already knows the type from the segment, which is how step 4 finds headerless objects. Step 3 also measures the gain from separate segments by itself, before the layout change mixes in.
- *Against:* a little more code in step 3, which step 4 needs anyway.
- *Recommended: yes.*

**`Hdr.fwd` and the 16-byte header.** Removing `fwd` belongs to the layout change in step 4, where the core-rebuild plan already puts it (section 6.2 there). Step 3 keeps the current object layout, so that a test failure in step 3 is the collector's fault and not the layout's.

**Alignment.** All objects are 16-byte aligned. D1's 4 tag bits need it, and C structs allocated with `gc_alloc` expect `malloc`'s alignment. Size classes: multiples of 16 up to 128 bytes, then steps of at most 12.5% up to 8 KB, as in the draft.

## 5. Stopping threads (S2), with what exists today

S2 from the draft: cooperative safe points, and threads in blocking calls or long C calls parked. This section turns it into concrete changes.

**The request flag.** `vm_interrupt_flag` (`src/interrupt.c`) is a global atomic that the VM reads at every instruction dispatch (`L_DISPATCH` and the switch-dispatch equivalent) and that `bcjit_poll` reads at JIT loop heads. It becomes a word of bits: bit 0 is the existing interrupt (the Jupyter kernel's control channel), and bit 1 is "stop for a collection". The hot check (load, test for non-zero, branch) is unchanged, so **S2 adds nothing to the VM's hot path**. Only the rare branch looks at which bit is set.

*Aside:* `vm_interrupt_pending()` is a function in `interrupt.c`, and curry builds without LTO, so that check is a real call at every instruction today. Making it an inline relaxed load in `interrupt.h` is part of this work. It should be measured as a separate commit, because it may speed up the VM by itself.

**Thread states**, in each thread's context: `RUNNING`, `PARKED`, `STOPPED`.
- The collecting thread sets bit 1, then waits until no registered thread is `RUNNING`.
- A running thread that sees bit 1 saves its registers and stack top (`setjmp` into its context, the address of a local) and sets `STOPPED`. It waits until the collection ends.
- `gc_thread_park()` saves registers and stack top the same way and sets `PARKED`. The collector scans a parked thread from that saved state and does not wait for it.
- `gc_thread_unpark()` sets `RUNNING` only when no collection is in progress, and otherwise waits for it to end. A parked thread therefore never touches the heap during a collection.
- Both functions are empty today and are called at 37 places: mailbox receive, channel waits, socket I/O, `sync` primitives, work-pool waits, STM.

**Safe points:**
1. VM instruction dispatch (exists).
2. JIT backward jumps, `bcjit_poll` (exists). The JIT does not poll at procedure entries today. Recursion without loops in native code reaches the VM's dispatch only through calls that leave native code. Milestone 2 must check that every native call path returns to a poll within bounded time, with a test: one thread recursing deeply in JIT code without allocating, while another forces collections. Phase 3's direct native calls need a poll at entry, as the core-rebuild plan already says.
3. The allocation slow path.
4. `gc_thread_unpark`.

**Native code that runs long without the heap is parked:**
- FFI calls, automatically, in `curry_ffi`'s call path.
- GMP and MPFR operations on large operands. Curry installs no GMP memory hooks, so GMP's temporaries and MPFR's caches are `malloc` memory. A number's own digits are inside its object in the collected heap (since 2026-12-26, branch `gc/gmp-heap-limbs`: no finalizers), so a GMP call reads collected memory, which is safe while parked because objects do not move and the number objects are on the parked thread's stack, which is scanned. A parked GMP call must not write into a number object, which nothing does: results go to temporaries and are copied into new objects afterwards. A size threshold decides, so small arithmetic does not pay for parking.
- Other known long C calls (sort with a C comparison, regex matching on large strings), found with the debug report below.

**What a collection may wait for:** a thread that runs a long C function which is not parked and does not allocate. A debug option (`CURRY_GC_STOP_REPORT=ms`) prints the C backtrace of every thread that takes longer than the given time to stop. That is how the remaining cases are found.

**What disappears:** Boehm stops threads with signals on Linux. Those signals interrupt `sleep` and blocking calls with `EINTR`, which has already cost curry a bug (the MCP SSE keepalive had to change to `nanosleep` with a retry). S2 sends no signals.

**Revised 2026-12-26: the hybrid (D4.2).** Counting the blocking calls showed too many to park by hand before step 3 works (about 150 mutex locks, 70 reads and waits, 30 line readers, plus calls into libcurl and SQLite). So a thread that neither stops nor is parked within about 1 ms is **suspended** by the collector and scanned from where it is: `thread_suspend` and `thread_get_state` on macOS; on Linux a signal whose handler waits in `sigsuspend` until a second signal resumes it. The rules that make that safe:
- A suspended thread may hold any lock, `malloc`'s included. So once threads are stopped the collector calls neither `malloc` nor `free` nor stdio (its mark stack and segment list are `mmap` memory), and dead large objects are unmapped after the threads run again.
- A thread may be suspended inside the inline allocation fast path, between reading its cursor and storing the new one. Threads therefore **keep their runs across a collection**: the free part of a run has no allocated bits and its segment keeps its owner, so the sweep does not hand it out, and the allocation completes when the thread resumes. Only a thread that is parked (in a blocking call) gives its runs back at a collection.
- The allocation slow path changes bitmaps without a lock, so the collector does not suspend a thread inside it: it lets it go and tries again. The slow path is a safe point at both ends.
- `pthread_create` in a file that includes `gc.h` keeps the start argument alive until the new thread registers (Boehm's `gc.h` does the same). The new thread is not registered by this, so a thread that never touches the heap costs collections nothing.

Parking stays the better path, because a parked thread costs no wait at all; the parking audit goes on gradually, with the stop report.

**Threads that are registered but never run Scheme** (the finalizer thread, C worker threads) stay parked except while they touch the heap.

## 6. Marking, sweeping, roots

As in the draft (sections 5.4, 5.6 and 6 there), plus:
- **One marker thread**, the one that started the collection. The mark stack is explicit, and when it overflows, the marker rescans the heap for marked objects whose children are not yet marked (as Boehm does). Parallel marking comes later.
- **Scanning by segment kind:** `object`, `scratch`, `uncollectable` and `pair` segments are scanned word by word, conservatively. `atomic` and `flonum` segments are not scanned. Precise scanning of objects with a curry header (`Hdr.type` tells which words hold values) is left for later. It keeps less dead data alive but changes no interface.
- **Roots:**
  - stacks and saved registers of all registered threads;
  - the data and BSS of curry's own images (D4.4);
  - `uncollectable` segments;
  - ranges from `gc_add_roots` and slots from `gc_register_root`;
  - the root pushers (`vm.c`'s VM stacks and frames);
  - each thread's allocation context.

  Thread-local storage is still not scanned, as with Boehm. The existing rule in `gc.h` stays.
- **Large objects** are marked like others. They are freed at the end of a collection if not marked. (Since 2026-12-26, branch `gc/large-region`: segments and large objects are spans carved from 64 MB chunks of reserved address space; a freed span joins its free neighbours and is reused, and free memory is given back with `madvise` after 4 collections unused, or when more is free than the next cycles are likely to need. Before that, each large object had a mapping of its own, and dead mappings were kept in a cache for reuse at the same size.) Boehm's large-object path is where the intermittent hang #798 happens. That code is not used under this collector, but #798's cause is not known, so this note claims no fix until `bench_wide` has run cleanly many times.
- **The write barrier stays a plain store** in step 3. There is no generation and no concurrent marking yet. The audit's work starts to matter in 2.x.

## 7. Statistics, settings, debug modes

- `(gc-stats)` keeps its keys. `stw-total-ns` and the pause ring (`gc_get_stw_ring`) are filled by the new collector. `incremental` is `#f`, and `parallel-markers` is 1 (one marking thread).
- `(gc-mode)` returns `own` or `boehm` instead of always `boehm`, and the `--gc` command-line option accepts the collector the build was made with.
- `GC_INITIAL_HEAP_SIZE`, `GC_FREE_SPACE_DIVISOR` and `gc-set-max-heap!` keep their meaning (draft section 5.7). `GC_MARKERS` and `gc-enable-incremental!` do nothing under this collector.
- `CURRY_GC_STRESS` (exists): collect every N allocations, also in the fast path's debug build.
- New debug modes:
  - fill dead objects with a pattern when their segment is swept;
  - a heap check after every collection;
  - the scratch check of section 4;
  - the stop report of section 5.

## 8. How it is built

Every PR targets `pre-2.0` and passes the gate. The new collector is selected with `-DCURRY_GC=own`. Boehm stays the default until milestone 4 of the draft.

1. **Backend split.** `gc.c` becomes `gc_boehm.c` behind an internal interface, plus the `CURRY_GC` option and a CI job that builds with `CURRY_GC=own` once there is something to build. No behaviour change. The inline interrupt check (section 5) is its own commit, with its own gate.
2. **Segments.** The segment table, the aligned mapping, size classes, descriptors and bitmaps, with unit tests (draft section 10). Nothing uses them yet.
3. **The collector.** Allocation (section 3), kinds (section 4), large objects, stopping threads (section 5), marking, roots, lazy sweep, finalizers, statistics. This is the large PR. It does not divide well, because nothing works until allocation, roots and marking all exist. Exit: the whole test suite passes with `CURRY_GC=own`, Debug and Release, on macOS and on Linux (arm64 in an Apple `container`, and x86-64 on Scáth's Fedora machine), and in stress mode.
4. **Debug modes and the heap check** (section 7), if they did not fit in 3.
5. **Measure and tune:** black hole scaling (today 11.1 s at 10 threads, 1.53×; the target is at least 2.1×, on Linux as well), `bench_ci`, r7rs-benchmarks, peak memory, pauses, segment size from 32 to 256 KB.

Then step 4 (the D1 layout) is built on this collector only, and Boehm is removed (D4.5).

Size: milestone 3 is several thousand lines of C in new files under `src/gc/`. No time estimate.

## 9. What changes for C code

Every item below is either part of this step or explicitly left for later.

1. **A pointer exactly one past the end of an object no longer keeps the object alive (decision C3).** Boehm adds a byte to every object so that it does, which is why pairs take 48 bytes. This collector drops that byte.
   - *For:* pairs 32 bytes in step 3, and 16-byte objects possible in step 4. Without dropping it, a 16-byte pair would take 32.
   - *Against:* C code that, while it allocates, keeps only an end pointer to an object (a loop with `p < end` where the start pointer is dead) could lose the object.
   - *Mitigation:* a search for such loops in `src/` and `modules/` before milestone 3, plus the stress mode. Interior pointers (anywhere inside the object) still count.
   - *Recommended: drop the byte.* Chez and the draft do the same.
2. **Global variables of system libraries are not scanned (D4.4).** A Scheme value kept only in a global of a library that curry links, not curry's or a module's own, would be lost. `gc.md` already says that memory curry did not allocate is not scanned. *Recommended: yes.*
3. **A long C call that does not park delays every collection** (section 5). It stays correct, but it is slower for other threads. Out-of-tree modules should park around long work. `curry.h` gets `curry_park` / `curry_unpark` wrappers, documented in `writing-a-module.md`.
4. **Settings:** `GC_MARKERS`, `GC_PRINT_STATS` and Boehm's other environment variables do nothing under this collector (section 7).
5. **Out-of-tree modules that call Boehm directly** stop working when Boehm is removed in step 4. No in-tree module does. Their fix is to use the `gc_*` interface, which under D2 is `curry.h`.
6. **The binary interface of `gc_alloc` for modules** becomes an exported call instead of an inline Boehm call. D2's interface version covers this; in-tree modules are rebuilt anyway.
7. **Unchanged:** objects never move; C code may keep values in local variables; `gc_alloc` returns zeroed memory; finalizers run on their own thread, in no order; the rules for thread-local storage and `malloc` memory.

## 10. Decisions for Scáth

**Decided 2026-12-26 (Scáth): every recommendation below,** D4.1–D4.5 and C1–C4.

From the draft, as D4 in the core-rebuild plan:

- **D4.1 Skip option B** (an allocator under Boehm)? *Recommended: yes.* Option C is chosen, and B would be thrown away.
- **D4.2 S2, cooperative safe points?** *Recommended: yes.* The flag check exists already at every instruction (section 5), so the cost on the hot path is nothing new. S2 is also the mechanism that 2.x handshakes need. Its cost is the parking discipline for long C calls, which is mostly in place (37 calls). *Revised 2026-12-26 (Scáth chose the hybrid): S2 plus suspension of a thread that does not stop within about 1 ms (section 5).*
- **D4.3 Write our own, or try Whippet first?** *Recommended: our own.* Typed segments (section 4) and the run allocator that phase 3 will inline (section 3) need control of the segment format. Whippet is a reference, not a dependency.
- **D4.4 Scan only curry's own images for global data?** *Recommended: yes* (section 9, item 2).
- **D4.5 Remove Boehm in 2.0** (in step 4, once the layout depends on the new collector)? *Recommended: yes.* Keeping it means two collectors and the old layout kept alive beside the new one.

New in this note:

- **C1. Scratch memory in its own segments from step 3?** *Recommended: yes* (section 4).
- **C2. Pairs and flonums in their own segments from step 3** (with headers until step 4)? *Recommended: yes* (section 4).
- **C3. Drop Boehm's extra byte**, so that a pointer one past the end of an object does not keep it alive? *Recommended: yes* (section 9, item 1).
- **C4. Bump allocation within free runs instead of a bitmap search per object?** *Recommended: yes* (section 3). It is what phase 3 inlines.

Tuning that needs no decision: the segment size (start at 64 KB, then measure), the size-class steps, the threshold for parking GMP calls.

## 11. Risks

- **Milestone 3 is one large PR.** It cannot be divided usefully. The answer is the testing in the draft's section 10: unit tests for the segment layer first (milestone 2), stress mode and the heap check from the first day, and both collectors in CI.
- **A thread that never reaches a safe point** hangs every collection. The stop report (section 5) and a test with a JIT loop without allocation look for that from the start.
- **Memory held by many threads.** One pthread per actor, and up to about 40 size classes times 6 kinds of current run per thread. Threads keep their runs across collections (section 5, the hybrid), except parked threads, which give them back; measured in milestone 5 with an actor benchmark of many threads.
- **Slower on one thread than Boehm at first.** Boehm's thread-local free lists are fast. The gate decides, and the phase does not end until it passes or Scáth accepts a written exception (core-rebuild section 13).
- **Conservative scanning keeps dead data alive by chance,** as with Boehm today. Pages with no live objects go back to the system (draft section 5.4). Precise scanning of headed objects is the later fix.

## Sources

- `step4-own-collector-design-2026-12-22.md` (the draft), `step4-allocation-across-cores-2026-12-22.md`, `core-rebuild-2026-12-25.md` sections 6.2, 6.6, 11 and 12, `write-barrier-audit-2026-12-25.md`.
- `src/gc.h`, `src/gc.c`, `src/interrupt.[ch]`, `src/vm.c` (`L_DISPATCH`), `src/llvm/bcjit.cpp` (`bcjit_poll`), read on `pre-2.0` at 9e9547a2.
- The allocation counts in section 2: a temporary build with a counter in each `gc_alloc*` function, removed after the measurement.
- Blackburn and McKinley, "Immix: a mark-region garbage collector" (PLDI 2008), for allocation by bump pointer within free lines. Here the line is the slot of a size class.
- Dybvig, Eby and Bruggeman, "Don't Stop the BiBOP" (1994), for typed segments.
