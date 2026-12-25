# Step 4: allocation that scales across cores (draft, 2026-12-22)

Status: **draft for Scáth**. Measurements and a source reading are done. Option A was measured further and dropped (section 2.6); step 4 goes on with option C.

Step 4 of `architecture-direction-2026-12-20.md` is "small objects and a collector that scales". On 2026-12-22 Scáth decided that it comes first, before step 1, because the goal is simulations on many cores, and that it starts with an allocator of our own under Boehm. This note measures what stops allocation from scaling today, finds the cause in Boehm's source, and compares ways to remove it.

## 1. The benchmark

`tests/bench_blackhole.scm` (PR #869) is the ray tracer of `examples/blackhole.scm` run on the CPU in Scheme: Kerr metric from the CAS, Hamiltonian RK4 in float64, rays split across cores with `map/par`. Nearly every arithmetic operation makes a boxed flonum, so it allocates all the time, from every thread, which is what a simulation does. The work is fixed (124,782 RK4 steps), and every run must give the same image bit for bit.

All numbers below: 32×32 rays, M1 Max (10 cores), Release with LLVM and FFI, run from the internal disk (`/Users/yvain/bench`), best of 2 or 3 runs.

## 2. Where the time goes

### 2.1 Baseline

| Threads | 1 | 2 | 4 | 10 |
|---|---|---|---|---|
| Time | 17.4 s | 12.1 s | 11.4 s | 11.3 s |
| Speed-up | 1.00× | 1.44× | 1.53× | 1.53× |
| GC pauses | 0.84 s | 0.92 s | 1.23 s | 1.22 s |

Beyond 4 threads there is no gain. The pauses are about 1.2 s of 11.3 s, so even without them the speed-up would stay below 2×.

### 2.2 Profile

macOS `sample`, 8 seconds of each run:

| | Busy samples | Waiting on or releasing a mutex | Other GC work |
|---|---|---|---|
| 10 threads | 17,992 | 14,069 (78%) | 3% |
| 1 thread | 5,566 | 0 | 12% |

Every wait whose stack could be followed is in `GC_generic_malloc_many`, called from `GC_malloc_kind`, mostly for flonums (`num_mul`, `num_make_float`, `num_add`, `num_sub`, `num_div`) and closures. 37% of the waits have stacks that stop at JIT frames; they are very probably the same lock, but that is not shown.

### 2.3 Boehm's run-time settings

| Setting | 1 thread | 10 threads | Speed-up | Collections |
|---|---|---|---|---|
| curry's defaults (1 marker, 32 MB) | 17.4 s | 11.2 s | 1.56× | 860 |
| `GC_MARKERS=4` | 19.0 s | 37.4 s | 0.51× | 1,747 |
| `GC_MARKERS=8` | 17.5 s | 37.0 s | 0.47× | 860 |
| `GC_INITIAL_HEAP_SIZE` 256 MB | 17.1 s | 11.7 s | 1.47× | 95 |
| `GC_INITIAL_HEAP_SIZE` 1 GB | 17.0 s | 12.3 s | 1.38× | 24 |
| `GC_FREE_SPACE_DIVISOR=1` | 21.3 s | 14.5 s | 1.47× | 1,753 |
| 1 GB + 8 markers | 17.1 s | 34.9 s | 0.49× | 24 |

A bigger heap cuts the collections from 860 to 24 and changes nothing in the scaling. More marker threads make 10 threads three times slower, even with 24 collections.

### 2.4 What Boehm does (source of bdw-gc 8.2.12, the version Homebrew ships)

- **A thread allocates from its own free list without a lock** (`GC_FAST_MALLOC_GRANS`, `include/gc_inline.h`). When the list is empty it calls `GC_generic_malloc_many`, which takes the global allocation lock and returns **one heap block's worth** of objects: it stops at `my_bytes_allocd >= HBLKSIZE` (`mallocx.c`). The block is 4 KB by default. A flonum box is 24 bytes, 32 in Boehm's size classes, so a thread takes the global lock every 128 flonums.
- **The lock spins briefly and then sleeps in the kernel** (`GC_lock` and `GC_generic_lock`, `pthread_support.c`): `pthread_mutex_trylock` with doubling pauses, then `pthread_mutex_lock`. On macOS a sleeping waiter is `__psynch_mutexwait`, and with waiters every unlock is `__psynch_mutexdrop`, a system call. Those two are the top of the profile.
- **With one marker** (curry's default) the refill sweeps the block (`GC_reclaim_generic`) or builds its free list (`GC_build_fl`) while holding the lock.
- **With several markers** (`GC_parallel`) the sweep runs outside the allocation lock, but each refill also takes a second global lock, the mark lock, three times, and broadcasts a condition variable (`GC_fl_builder_count`, `GC_notify_all_builder`). The marker threads themselves sleep between collections (`GC_wait_marker`). So the extra cost of markers is in the allocation path, which explains section 2.3.

This is a lock convoy: the critical section is short, but once waiters sleep, every hand-over goes through the kernel, and the rate of hand-overs limits the whole program.

### 2.5 The test: a larger heap block

Two explanations fit 2.4. If the cost is the hand-overs, fewer acquisitions should help even if each holds the lock longer. If the cost is the time spent under the lock (the sweep), larger blocks should change little, since the total sweep is the same. bdw-gc 8.2.12 was built from the release tarball (checksum as in Homebrew's formula) with Homebrew's flags and `-DHBLKSIZE=N`, and loaded with `DYLD_LIBRARY_PATH` (one libgc in the process, checked with `DYLD_PRINT_LIBRARIES`). The 4 KB build is a control for the build itself.

| libgc | 1 thread | 2 | 4 | 10 | Speed-up at 10 |
|---|---|---|---|---|---|
| Homebrew (4 KB) | 17.4 s | 12.0 s | 10.8 s | 11.2 s | 1.56× |
| own build, 4 KB | 17.2 s | 11.9 s | 11.2 s | 11.1 s | 1.54× |
| 8 KB | 16.9 s | 10.3 s | 7.9 s | 7.1 s | 2.38× |
| 16 KB | 16.7 s | 9.8 s | 6.4 s | 5.2 s | 3.21× |

**The number of acquisitions is the cost.** With 16 KB blocks, 10 threads take 5.2 s instead of 11.1 s, and one thread is not slower. 16 KB is the largest value 8.2.12 accepts (`gc_priv.h`), and it is also the page size on Apple Silicon. The scaling still stops well short of 10×: at 3.2× from 10 cores, the lock still limits it.

### 2.6 Linux: blocks larger than a page do not work

Linked into curry, the 16 KB libgc passed all 354 tests on macOS. In Ubuntu 24.04 (arm64, Docker, 4 KB pages), 53 of 292 tests aborted, each with Boehm's `GC_unix_get_mem: Memory returned by mmap is not aligned to HBLKSIZE.`, and which ones failed changed from run to run.

Boehm requires every heap section to start on a heap block boundary (`GET_MEM` "returns HBLKSIZE-aligned chunk", `gcconfig.h`). `mmap` only guarantees page alignment, so with 4 KB pages a 16 KB block is aligned only by chance, and Boehm aborts when it is not (`os_dep.c`, `GC_unix_mmap_get_mem`). Its `sbrk` path also aligns only to a page, with no check. The current development source of bdwgc has the same abort. So bdwgc supports a block size up to the page size: 16 KB on Apple Silicon (always), 4 KB on x86 and on most Linux arm64 kernels. The page size at build time does not settle it for a Linux package, since one arm64 binary can run under a 4 KB or a 16 KB kernel.

**Decision (Scáth, 2026-12-22): do not ship the 16 KB libgc.** It stays an experiment that works on macOS only (branch `feat/bundled-gc-16k`, not merged). Step 4 goes on with option C, which does not depend on the page size. The measurements stay valid as evidence: the cost is the number of lock acquisitions, and an allocator that takes the lock less often scales better.

## 3. What follows

- No setting of Boehm's that curry can change at run time helps. Curry's choice of one marker (#645) was right for this workload.
- Making each acquisition fetch more objects helps in proportion. The end of that road is a thread that takes the lock almost never, which is an allocator per thread.
- Pauses are not yet the limit (about 10% of the time at 10 threads). They will be once the lock is gone, and with a large live heap (2026-12-20: a third of the time with 3 million live pairs).
- Allocating less is the other half: unboxed flonums in compiled code (step 2) would remove most of this benchmark's allocation. The two do not compete; step 4 helps every program that allocates, step 2 only code the new compiler handles.

## 4. Options

### A. Build Boehm with 16 KB heap blocks

**Dropped 2026-12-22:** bdwgc aborts on Linux with 4 KB pages (section 2.6). The text below is kept as it was written.

Ship curry with a libgc built with `-DHBLKSIZE=16384`.

- **For:** measured 2.1× at 10 threads on this benchmark; no change to curry's code; can be done now.
- **Against:**
  - curry can no longer use the system's libgc: on macOS a tap-local formula (as CLAUDE.md says for dependencies, e.g. `Formula/bdw-gc-curry.rb`, installed keg-only so it does not replace Homebrew's `bdw-gc`), and on Linux a build from source in CI and in the install instructions (or bdwgc as a CMake subproject).
  - more memory per size class and thread: each thread holds up to one partly used 16 KB block per size class it allocates. Not yet measured.
  - not yet measured on other workloads (r7rs-benchmarks, `bench_ci`, actors, a large live heap) or on Linux (x86 with 4 KB pages).
  - it reduces the lock traffic by four; it does not remove it.

### B. An allocator of our own on top of Boehm

Each thread takes large chunks from Boehm and hands out objects from them without a lock. Boehm stays the collector.

The difficulty is that Boehm sees a chunk as one object. It cannot free part of a chunk, so one live object keeps the whole chunk alive, and a chunk that may hold pointers is scanned whole, dead objects included, which keeps more alive. Ways around it:
- **B1.** Chunks of one size class, allocated with Boehm's typed or custom-kind interfaces (`GC_new_kind`, a mark procedure that knows the object boundaries) so that only live objects inside a chunk are traced. A chunk is freed only when it is entirely dead. Memory use could grow badly for long-lived mixed data.
- **B2.** Atomic chunks (never scanned) for pointer-free objects only: flonums, bignum digits, strings. This is safe in Boehm's model, because nothing inside them needs tracing, but it does not help pairs or closures, and a chunk stays alive while any flonum in it is alive.

B is cheaper than C but works against Boehm's model; the memory cost is the open question, and it needs a prototype before a decision.

### C. A small-object allocator and collector of our own, Boehm only for large objects

Per-thread segments of one size class (BiBOP: big bag of pages), bump or free-list allocation inside a segment, mark bits per segment, sweeping done by the owning thread without a global lock. This is the "own non-moving collector" of the 2026-10 plan (`docs/reference/gc.md`, `generational-gc-removal.md`), and the way mark-region collectors such as Immix scale. It is also where step 4's second half (generational or concurrent marking, short pauses) can be built.

- **For:** removes the lock from the common path entirely; owns object layout (headers, size classes), so W4 (large objects) can be fixed in the same work; sets up concurrent marking.
- **Against:** the largest piece of work. Curry's own objects must be traced by our marker, which needs root finding: conservative stack scanning is still needed (C code holds `val_t` in locals), so either we scan stacks ourselves or keep Boehm only for that. The interaction with Boehm-managed memory (C modules, `GC_MALLOC_UNCOLLECTABLE` roots, 46 direct Boehm calls outside `src/gc.c`/`src/gc.h`) must be designed.

### D. Allocate less (step 2)

Unboxed flonums in compiled code. Complementary to A, B or C, not a replacement: pairs, closures and records still allocate.

## 5. Layout (W4)

The header (`Hdr`, `src/object.h`) is 16 bytes: a 32-bit type, 32-bit flags, and `fwd`, a forwarding word unused since the generational collector was removed. Curry leaves Boehm's interior-pointer mode on, so Boehm adds one byte to every object: a pair (32 + 1 bytes) lands in the 48-byte size class and a flonum (24 + 1) in the 32-byte class. Removing `fwd` moves a pair to the 32-byte class (24 + 1). A flonum (16 + 1) stays in the 32-byte class under Boehm; it reaches 16 bytes only with an allocator of our own (B or C) that adds no byte. This is a breaking change for C modules that read `Hdr` or object fields directly (they must be rebuilt; any that hard-code offsets must be fixed). It is independent of A, B and C, and smaller objects mean fewer refills per object too.

## 6. Proposed order

**Overtaken by 2026-12-22:** items 1 and 2 were done in part and A was dropped (section 2.6); the next step is item 4, the design of C.

1. **Measure option A further**, with no commitment: memory use (peak RSS) at 4 and 16 KB on this benchmark and on the r7rs suite; the whole r7rs suite and `bench_ci` with 16 KB blocks to check nothing gets slower; a large live heap; Linux in the podman container. About a day.
2. **If A holds up, ship it** as the first, cheap step: a keg-only formula on macOS, a source build on Linux. It gives about 2× on allocating parallel code now, and the numbers become the baseline the later work has to beat.
3. **Prototype B2** (atomic per-thread chunks for flonums only) on this benchmark, to learn the memory cost of chunking under Boehm, since flonums are most of the allocation here.
4. **Write the design for C** (segments, size classes, sweeping by the owning thread, root finding, the boundary with Boehm), with the layout change of section 5 decided first.

## 7. Questions for Scáth

1. **Option A:** is it acceptable that curry no longer uses the system's libgc (a keg-only `Formula/bdw-gc-curry.rb` on macOS, a source build on Linux and in CI)?
2. **Step order inside step 4:** A first (cheap, about 2×), then a prototype of B2, then the design of C, as in section 6? Or go straight to C?
3. **Layout (section 5):** remove `Hdr.fwd` as part of step 4? It breaks the binary interface for C modules.
4. **Memory:** how much more memory is acceptable for speed on many cores (for A, more per thread; for B, chunks kept alive by one object)?

## 8. How to reproduce

- Benchmark directory: `/Users/yvain/bench` (internal disk). `curry/` is a worktree of this repository with a Release build; results in `results/`.
- Baseline and settings: `gc-settings.sh`; block sizes: `hblk.sh` (builds in `bdwgc/hblk-4096`, `-8192`, `-16384`, from `bdwgc/src/gc-8.2.12`).
- Profile: `sample <pid> 8 -file out.txt` while `bench_blackhole.scm --threads 10 --rounds 1` runs; the profiles are in `profiles/`.
