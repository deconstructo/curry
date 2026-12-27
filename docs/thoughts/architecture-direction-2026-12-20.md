# Architecture direction (2026-12-20)

**2026-12-25:** on the `pre-2.0` branch, the steps below become phases of the 2.0 core rebuild, `core-rebuild-2026-12-25.md`, which is now the plan. The measurements (section 2) and the weak points (section 3) still hold; the whole-suite figure measured again on 2026-12-25 is 11.2× Chez.

Status: proposal, 2026-12-20. **No code has changed.** Two of the questions in section 5 were decided on 2026-12-22 (see there); the order of the steps and the benchmark programs are still open. This note:
- measures curry against Chez, Gambit, Racket and Chicken;
- names the weak points of the architecture;
- proposes an order for fixing them.

It replaces `../archive/performance-chez-kaappi.md` as the performance plan. Its tier 2 work (the IR, the local inliner and the open-coded primitives) is what step 2 below builds on.

The goals come from Scáth (2026-12-20): performance, compliance and simplicity, with no special cases. The aim is to use every core for simulations, and to make Chez look slow, without compromising the language.

## 1. What does not change

These stay, and nothing below needs them changed:
- the numeric tower: fixnums, bignums, rationals, flonums, complex numbers, sexagesimal numbers and symbolic values;
- the Akkadian and cuneiform names;
- the set theory;
- R7RS compliance.

The Akkadian names are aliases, resolved when the program is compiled, so they cost nothing while it runs. The tower and the set theory are libraries on top of the core, and they become faster when the core does. Where the tower is the work (`pi`, `chudnovsky`, and `bignum` in my own set), curry is already level with Chez or faster.

## 2. Measurements

### Setup

- Suite: [r7rs-benchmarks](https://github.com/ecraven/r7rs-benchmarks), commit 85f6acd, all 57 benchmarks. Each result is the time for the whole run, in seconds.
- Machine: Apple M1 Max (10 cores), 32 GB, macOS.
- Systems:
  - Chez Scheme 10.4.1, optimize level 2 (safe);
  - Gambit 4.9.8 (`gsc`, safe);
  - Racket CS 9.3 with the `r7rs` package;
  - Chicken 6.1.0 (`-O3`);
  - curry at main b6132952 plus the `.scc` cache fix (#838), in a Release build with LLVM and the default JIT.
- No system was run in an unsafe mode. That follows the suite's own rule.
- Every system gave the expected result on every benchmark, except Chicken on `equal`, which crashed.

Local changes made to the suite to run it here:
- a `curry` entry in `bench`, with a one-line prelude that defines `this-scheme-implementation-name`;
- Chez runs through the suite's R6RS prelude (the one written for Petite Chez), with a nanosecond clock, because upstream used a private R7RS library directory;
- Chicken 6 has R7RS built in, so the `-R r7rs` flags were removed;
- temporary files go to a scratch directory.

### Summary

Geometric mean of the time, as a multiple of Chez's time, over all 57 benchmarks:

| System | × Chez |
|---|---|
| Chez | 1.00 |
| Gambit | 1.15 |
| Racket | 1.71 |
| Chicken | 4.54 (56 benchmarks) |
| curry | 12.1 |

curry by kind of work, as a multiple of Chez's time (geometric mean, then range):

| Kind of work | Benchmarks | × Chez | Range |
|---|---|---|---|
| `call/cc` | ctak, fibc | 119 | 117–122 |
| Calls and fixnum arithmetic | fib, tak, takl, ntakl, ack, cpstak, divrec, diviter, sum, primes, nqueens, triangl, puzzle | 16.7 | 6.5–48 |
| Allocation and lists | deriv, destruc, browse, conform, lattice, nboyer, sboyer, gcbench, mperm, earley, peval, graphs, matrix, maze, mazefun, quicksort, equal, compiler, scheme, parsing, paraffins, dynamic, array1, slatex | 14.4 | 1.8–83 |
| Floating point | fibfp, sumfp, fft, mbrot, mbrotZ, nucleic, pnpoly, ray, simplex | 9.8 | 4.9–18 |
| I/O and strings | string, sum1, read1, cat, tail, wc, bv2string | 4.6 | 0.4–17 |
| Bignums | pi, chudnovsky | 1.4 | 0.6–3.2 |

What this says:
- **The things curry does in C are fast.** That covers the numeric tower, strings and the reader: `pi`, `string`, `sum1`, `read1` and `slatex` are close to Chez or ahead of it.
- **What curry compiles is slow.** That covers calls, local loops, arithmetic on small numbers, and allocation.
- **`call/cc` is two orders of magnitude slower.**

### All results

| Benchmark | Chez | Gambit | Racket | Chicken | curry | curry ÷ Chez |
|---|---|---|---|---|---|---|
| browse | 0.89 | 0.98 | 1.91 | 7.74 | 14.55 | 16.4x |
| deriv | 0.87 | 1.22 | 1.01 | 3.83 | 27.33 | 31.6x |
| destruc | 1.22 | 1.72 | 1.99 | 7.09 | 14.88 | 12.2x |
| diviter | 1.07 | 1.77 | 1.45 | 2.45 | 12.90 | 12.1x |
| divrec | 1.40 | 1.93 | 1.78 | 5.74 | 28.94 | 20.6x |
| puzzle | 1.76 | 2.11 | 2.16 | 13.53 | 26.93 | 15.3x |
| triangl | 1.83 | 1.50 | 1.75 | 12.00 | 17.93 | 9.8x |
| tak | 1.37 | 1.44 | 1.59 | 10.59 | 20.39 | 14.9x |
| takl | 2.00 | 1.71 | 3.22 | 6.63 | 58.77 | 29.4x |
| ntakl | 1.99 | 1.70 | 3.20 | 5.62 | 27.80 | 13.9x |
| cpstak | 1.89 | 3.39 | 2.43 | 10.96 | 89.19 | 47.1x |
| ctak | 0.49 | 1.82 | 1.45 | 2.55 | 57.04 | 116.6x |
| fib | 2.71 | 2.18 | 2.88 | 25.92 | 41.04 | 15.1x |
| fibc | 0.36 | 1.19 | 1.03 | 2.27 | 43.26 | 121.8x |
| fibfp | 1.63 | 1.00 | 1.76 | 5.60 | 16.15 | 9.9x |
| sum | 2.37 | 1.82 | 2.61 | 16.71 | 15.55 | 6.5x |
| sumfp | 2.34 | 2.57 | 2.54 | 6.01 | 22.00 | 9.4x |
| fft | 1.55 | 1.94 | 1.60 | 3.72 | 12.19 | 7.9x |
| mbrot | 4.71 | 3.30 | 4.52 | 6.40 | 22.87 | 4.9x |
| mbrotZ | 3.49 | 6.15 | 3.57 | 15.65 | 37.68 | 10.8x |
| nucleic | 1.37 | 1.02 | 1.44 | 3.03 | 18.11 | 13.2x |
| pi | 0.37 | 0.51 | 0.57 | 0.45 | 0.23 | 0.6x |
| pnpoly | 3.38 | 2.11 | 3.66 | 12.10 | 26.38 | 7.8x |
| ray | 1.72 | 1.04 | 3.44 | 3.52 | 20.32 | 11.8x |
| simplex | 1.57 | 1.09 | 1.76 | 6.47 | 28.24 | 18.0x |
| ack | 1.79 | 2.01 | 2.90 | 25.97 | 86.17 | 48.0x |
| array1 | 3.66 | 1.36 | 3.75 | 9.97 | 19.36 | 5.3x |
| string | 0.89 | 0.48 | 1.13 | 0.42 | 0.35 | 0.4x |
| sum1 | 0.63 | 0.44 | 11.54 | 10.88 | 1.36 | 2.2x |
| cat | 1.97 | 1.99 | 4.78 | 21.49 | 26.03 | 13.2x |
| tail | 2.00 | 2.06 | 2.31 | 2.47 | 10.20 | 5.1x |
| wc | 1.08 | 1.24 | 2.90 | 9.73 | 18.83 | 17.4x |
| read1 | 0.61 | 0.91 | 16.17 | 22.56 | 3.28 | 5.4x |
| compiler | 1.21 | 2.55 | 1.75 | 3.65 | 20.61 | 17.1x |
| conform | 1.40 | 2.14 | 3.53 | 8.76 | 46.04 | 32.9x |
| dynamic | 1.26 | 2.85 | 11.42 | 15.83 | 13.90 | 11.1x |
| earley | 2.29 | 2.93 | 7.05 | 10.15 | 45.39 | 19.8x |
| graphs | 1.50 | 6.68 | 2.02 | 8.08 | 124.83 | 83.1x |
| lattice | 2.38 | 3.50 | 2.95 | 13.96 | 66.65 | 28.0x |
| matrix | 0.83 | 1.22 | 1.03 | 5.30 | 21.14 | 25.5x |
| maze | 0.64 | 0.40 | 0.72 | 3.64 | 12.57 | 19.8x |
| mazefun | 1.42 | 1.65 | 1.99 | 9.62 | 17.36 | 12.2x |
| nqueens | 3.93 | 4.62 | 4.30 | 20.46 | 43.62 | 11.1x |
| paraffins | 3.79 | 1.91 | 6.98 | 7.07 | 7.98 | 2.1x |
| parsing | 1.86 | 1.51 | 1.65 | 7.97 | 18.70 | 10.0x |
| peval | 1.33 | 1.50 | 1.73 | 6.94 | 33.78 | 25.4x |
| primes | 0.64 | 0.60 | 0.73 | 3.48 | 8.72 | 13.7x |
| quicksort | 2.84 | 2.99 | 7.58 | 12.18 | 34.69 | 12.2x |
| scheme | 1.65 | 2.97 | 2.67 | 10.30 | 33.73 | 20.4x |
| slatex | 7.46 | 10.05 | 15.77 | 11.53 | 13.46 | 1.8x |
| chudnovsky | 0.16 | 0.20 | 0.19 | 0.23 | 0.50 | 3.2x |
| nboyer | 1.31 | 2.35 | 3.49 | 9.00 | 14.14 | 10.8x |
| sboyer | 0.61 | 0.76 | 0.96 | 4.58 | 14.46 | 23.9x |
| gcbench | 0.52 | 5.90 | 1.10 | 3.76 | 7.82 | 15.2x |
| mperm | 6.39 | 2.90 | 20.22 | 19.38 | 36.21 | 5.7x |
| equal | 0.46 | 0.20 | 1.83 | CRASHED | 9.64 | 20.7x |
| bv2string | 0.61 | 0.94 | 0.89 | 3.30 | 5.13 | 8.4x |

## 3. Weak points

They are listed in the order of how much I think each one costs. Where a profile backs a claim, the note says so. The profiles were taken on my own 18 small benchmarks, which are not part of this suite. The rest is my judgement from the code.

### W1. Everything is bound late, so the compiler cannot optimise across procedures

Globals live in one flat namespace. Any of them can be redefined at any time, and the namespace is shared by all threads. So:
- every call to a global procedure checks a version cache when it runs, to see whether the name was redefined (`load_global_cached` is hot in every profile);
- every open-coded `car` or `+` makes the same check.

The old plan's own records show where this blocked work:
- inlining a global procedure was declared out of scope;
- unchecked `car` after `pair?` was built and then reverted, because another thread could redefine `pair?` between the test and the use.

R7RS does not require this. A binding imported from a library is immutable, and it is an error to assign it. Chez compiles a library or a top-level program as one closed unit, and calls inside the unit become direct calls that can be inlined.

**This limits every other optimisation, which is why I put it first.**

### W2. The JIT translates bytecode; it does not compile procedures

The native code keeps the stack VM's model:
- values pass through `vm->stack` in memory, not through registers;
- calls go through C helpers;
- `+` is a C call into the generic tower.

The results:
- the call-heavy group (`fib`, `tak`, `ack` and the others) is 15–48× slower than Chez;
- in my own set, `mandelbrot` takes the same time with the JIT on or off. Its nested named `let` loops are not compiled.

### W3. Arithmetic has no inline fast path, and every flonum is boxed

Every `(* x y)` is a function call, and every flonum result is a new heap object. Profile of `mandelbrot`:
- `num_mul` and `num_add` are called for every operation;
- `GC_malloc_kind` (boxing);
- `pthread_getspecific`.

The fix keeps the whole tower:
- two fixnums: do the operation inline, with an overflow check;
- two flonums: do it in registers, without boxing inside a loop;
- anything else: call the full tower (bignums, rationals, sexagesimal and symbolic values).

This is how Chez does it. The `pi` result shows the slow path is already good. What is missing is the fast path.

### W4. Objects are large

Every heap object starts with a 16-byte header (`Hdr` in `src/object.h`). Half of it is a forwarding word that has been unused since the generational GC was removed.

The consequences:
- a pair falls in Boehm's 48-byte size class, where a Chez pair is 16 bytes;
- a value has only 2 tag bits, so testing whether it is a pair, a flonum or a vector means reading memory.

The cost is memory bandwidth, cache misses, and GC marking time in proportion to the size. The allocation group (14× overall, with `deriv`, `conform`, `lattice` and `sboyer` at 24–33×) is where this shows.

### W5. The garbage collector

Measured on 2026-12-20:
- allocating work does not scale across cores. `map/par` gains 6.8× on pure computation and 1.0–1.45× when it allocates, because threads wait on Boehm's global allocation lock in `GC_generic_malloc_many`;
- with a large live heap, every collection marks all of it. With 3 million live pairs, a third of the run time is spent in GC;
- the collector is not generational. `gcbench` is 15× Chez.

For simulations on many cores this is the limit.

### W6. C calls back into Scheme by starting a nested interpreter

Some C code calls back into Scheme: `filter`, the folds, exception handlers, and `call/cc` receivers. Each starts a nested `vm_run` on the C stack. This one design choice is the cause of most of the special cases:
- continuation barriers;
- escape-only continuations under a C frame;
- handlers that cannot be re-entered (`handlers-and-continuations-2026-12-20.md`);
- a `setjmp` for every `call/cc`.

The `setjmp` alone is expensive on macOS, because it saves the signal mask with a system call. The `call/cc` profile is `sigprocmask`, `__sigaltstack` and `__sigreturn`, and `ctak` and `fibc` are 120× Chez.

In Chez, C is only ever a leaf. Everything that calls back into Scheme is written in Scheme. `core-library-and-ffi-audit-2026-12-19.md` lists 104 C functions that call back.

### W7. Smaller costs

- The thread-local `vm` pointer is read through a function call on macOS (`_tlv_get_addr` is hot in every profile). It could be passed in a register instead.
- There are still two front ends, `compiler_classic.c` and the IR path. A change to the language has to be made in both.
- curry has about 60,000 lines of C. Chez keeps most of its library in Scheme, where its compiler can optimise it.

## 4. Proposed order

Each step is a long piece of core work. Each would get its own design note and PRs, with benchmarks before and after.

### Step 1. Closed compilation units (fixes W1)

Libraries and top-level programs become compilation units. A binding imported into a unit is immutable, as R7RS already says. A binding defined in a unit that the unit never assigns is known to the compiler. Calls to such bindings become direct calls, and they can be inlined. Unchecked `car` after `pair?` becomes sound, because no other thread can change what `pair?` means inside the unit. The REPL stays as dynamic as it is now.

**Breaking-change candidate.** In a library or program, redefining or `set!`-ing an imported name (for example redefining `car` to patch it) would become an error, or would no longer change what code in other units sees.
- For: it is what R7RS says, and it is what makes the later steps possible.
- Against: code that relies on patching a global from outside its unit stops working. I have not yet looked for such code in `lib/` or the tests.

A softer version is possible: such a redefinition is allowed, but only takes effect in code compiled after it, as in Chez. Its cost is that the same name can mean two things during one run.

**Decided 2026-12-22 (Scáth): follow Chez.** A redefinition is allowed and takes effect only in code compiled after it. The details are in `closed-units-2026-12-27.md`.

### Step 2. Compile procedures from the IR to native code (fixes W2, W3)

Compile from the IR that `ir_lower.c` already builds, not from bytecode:
- values in registers;
- direct calls inside a unit;
- inline fast paths for fixnums, flonums and pairs, with the tower as the slow path;
- unboxed flonums inside loops.

The bytecode VM stays, for the REPL, for `eval` and for debugging. The current bytecode JIT is replaced.

This is not a breaking change. Results must be the same in every mode, and the differential tests already compare the modes.

### Step 3. C as a leaf (fixes W6)

Move into Scheme everything in C that calls back into Scheme: `filter`, the folds, `dynamic-wind`, exception handlers (option A in the handlers note), and the `call/cc` receiver call. Then:
- no nested `vm_run` is left on the normal path;
- the continuation barriers and the escape-only cases go away;
- `call/cc` can use a segmented stack, as in Chez, at the cost of a few stores.

This only pays off after step 2. When `map` was written in Scheme on today's VM, it was slower than the C version (`../archive/full-continuations-design-2026-12-19.md`, section 10).

Behaviour stays the same, except that error messages from these procedures may change.

### Step 4. Small objects and a collector that scales (fixes W4, W5)

This means:
- removing the unused header word;
- more tag bits in the pointer, so that pairs and flonums can be recognised without reading memory;
- allocation per thread with no global lock;
- then generational or concurrent marking.

This is either an allocator of our own under Boehm or a collector of our own.

**Decided 2026-12-22 (Scáth): start with an allocator of our own under Boehm.** Boehm stays the collector (`docs/reference/gc.md`). A collector of our own is not ruled out for later.

**Breaking-change candidate.** Changing the object layout breaks the binary interface for C modules that read `Hdr` or object fields directly. Every C module would have to be rebuilt, and any that hard-code offsets would have to be fixed. Code that uses the FFI through `curry_ffi.h` should not be affected. I have not checked this yet.

### Where the gains are

- Steps 1 and 2 are where the factors of ten are. They address the 15–17× groups (calls and allocation) and the 10× floating-point group.
- Step 3 is where the language becomes simple. It also addresses the 120× `call/cc` group.
- Step 4 is where using many cores becomes possible.

The estimates are my judgement. After each step, this suite is run again to check them.

## 5. Questions for Scáth

1. Step 1: should a redefinition of an imported name be an error, or take effect only for code compiled afterwards (the Chez way)? **Decided 2026-12-22: the Chez way.**
2. Step 4: an allocator of our own under Boehm first, or straight to a collector of our own? **Decided 2026-12-22: an allocator under Boehm first.**
3. Is the order 1, 2, 3, 4 right, or should step 4 come earlier because simulations on many cores are the goal? **Decided 2026-12-22 (Scáth): step 4 comes first**, before step 1, because simulations on many cores are the goal. The order is now 4, 1, 2, 3.
4. Which programs count as "the simulations"? Two or three real ones would be better benchmarks for the later steps than this suite. **Proposed 2026-12-22 (Scáth): the black hole simulation (`examples/blackhole.scm`).** As written it traces its rays on the GPU, and its CPU part (the CAS deriving the Kerr metric) takes 226 ms once; a CPU version of the same ray tracer would be needed to measure curry. **Decided 2026-12-22 (Scáth): build it** (a Scheme back end for the CAS beside the GLSL one, and the tracer in Scheme with the rays split across cores).

## 6. How to reproduce

1. Clone the suite at commit 85f6acd. Make the local changes listed in section 2. The Chez prelude is `src/Petite-Chez-prelude.scm`, copied to `src/Chez-prelude.scm`. The postlude gets a nanosecond `current-jiffy`, and `chez_exec` loses its `--libdirs`.
2. Run:

   ```sh
   CURRY=/path/to/release/curry CHICKEN_CSC=csc ./bench "chez gambitc racket chicken curry" all
   ```

3. Results are written to `results.<System>` as `+!CSVLINE!+` lines. A full run takes about an hour, and curry takes half of that.
