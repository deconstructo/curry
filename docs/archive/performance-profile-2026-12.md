# Where curry is slow: core and numeric tower, December 2026

Measured on 2026-12-13 at commit `b030b31a` (v1.37.0 plus the sampler). This document says where the time goes in
the interpreter, the bytecode JIT, the garbage collector and the numeric tower, which suspected causes were
confirmed, and which changes to make first. It changes no VM or numeric code. The trial patches that produced the
"after" numbers are in `performance-profile-2026-12-experiments.patch` and are not production code (see
"How far to trust the experiments").

Earlier plans: `performance-chez-kaappi.md` (priorities from Chez and Kaappi) and `../thoughts/profiling-uplift-plan.md`
(profiling tools). This document does not repeat them. It adds measurements.

## Summary

Seven findings, ordered by gain per unit of work. "Suite" means the 54 benchmarks of `tests/bench_numeric.scm`
with the default configuration (Release, LLVM on, JIT on). Sum of medians: 3772 ms.

| # | Finding | Evidence | Gain measured by a trial patch | Size of the real change | Issue |
|---|---------|----------|-------------------------------|-------------------------|-------|
| 1 | `(+ a b)` and `(* a b)` start from 0 and 1, so the first operand is copied before the real addition. Every non-fixnum type pays. | `prim_add` in `src/builtins.c`; MPFR loop 218 ms to 80 ms | **-24% of the suite**, MPFR -63%, bignum add -50%, complex -47%, flonum loops -42% | one line each in two functions | #643 |
| 2 | The collector starts with a 1.7 MB heap and 10 parallel markers. A flonum loop spends 39% of its time collecting. | `(gc-stats)`: 153 collections per 1M flonum additions | a further **-10% of the suite** (flonum kernels -20% to -40%, `alloc-churn` -44%) | a few lines in `gc_init`, then tuning | #645 |
| 3 | Every bignum, rational and MPFR value has its own finalizer. | Profile: 57% to 85% of an MPFR loop is collection and finalization | MPFR loop 77 ms to 12 ms, rational compare 125 ms to 57 ms (upper bound: the trial leaks memory) | medium: move GMP/MPFR memory under the collector | (none yet) |
| 4 | The interpreter has no fixnum fast path for `+ - * = < <= > >=`, and tests the interrupt flag through a function call on every instruction. | Profile of a fixnum loop: 34% in the arithmetic call chain, 8.5% in `vm_interrupt_pending`, 8.5% in `load_global_cached` | interpreter fixnum code **-36% to -41%** | small, but needs a correct redefinition guard (see below) | (none yet) |
| 5 | A `do` loop is never compiled by the JIT. | 111 ms as `do`, 21 ms as a named `let` | up to 5x on `do` loops | small to medium | #644 |
| 6 | `number->string` on a flonum takes 3.4 microseconds. | `flonum_shortest_body` calls `snprintf` and `strtod` up to 17 times | not tried; the algorithm is known (Ryu, Grisu, Dragonbox) | small, self-contained | (none yet) |
| 7 | A procedure call costs 28 to 56 ns even in JIT code, and 15% of busy samples in closure-heavy code are thread-local lookups. | `fib` 28 ns per call with the JIT; non-tail recursion 48 to 56 ns per call; `_tlv_get_addr` 15% | not tried | large | (none yet) |

Findings 1 and 2, together with the small `gcd` and `modulo` shortcuts of H8 below, take the suite from
3772 ms to 2583 ms (-31.5%) in the configuration users run, and `flonum-loop` in `bench_ci.scm` from 169 ms to 57 ms.
(The interpreter fast path and the inline interrupt test, finding 4, do not change the JIT-on numbers much; they are
measured separately with the JIT off.) Finding 3 is larger than any of them for programs that use
bignums, rationals or MPFR, but costs more to fix.

## Machine and method

- Apple M1 Max, 10 cores, macOS 27.3, on AC power. Nothing else was running during a timing.
- Two Release builds with `-g -fno-omit-frame-pointer`, same compiler and flags: `LLVM off` (interpreter only, the
  configuration CI benchmarks) and `LLVM on` (bytecode JIT, the default for users). Configuration lines:
  `cmake -B DIR -DCMAKE_BUILD_TYPE=Release -DBUILD_LLVM=ON -DLLVM_DIR=/opt/homebrew/opt/llvm/lib/cmake/llvm -DCMAKE_C_FLAGS="-g -fno-omit-frame-pointer" -DCMAKE_CXX_FLAGS="-g -fno-omit-frame-pointer"`
  and the same with `-DBUILD_LLVM=OFF`. MPFR is a required dependency, so it is always present.
- `tests/bench_numeric.scm` (new, 54 benchmarks) and `tests/bench_ci.scm` (7). Each benchmark is the median of 7 timed
  runs after one warm-up; each configuration was run in 3 passes and the table shows the median of the 3 passes. The
  last column is the largest relative difference between passes. Benchmarks marked with a spread over 10% (complex,
  quaternion, closure creation, `f64vector-map`) vary with when a collection happens; read their absolute numbers with
  care, but the changes of 30% to 60% reported below are well outside that spread.
- Where the time goes: macOS `sample` (4 seconds of one benchmark running for several seconds), idle pool threads
  removed, percentages of the remaining ("busy") samples. `(gc-stats)` for collection counts. `CURRY_JIT=off|on` and
  `CURRY_JIT_LOG=1` for the JIT.
- Trial patches: a scratch `git worktree` at `/tmp/cprof/wt`, built with the same flags as the baseline and compared
  with the same benchmark file, alternating runs of the two binaries.

## Baseline

Times in ms; lower is better. Columns: the interpreter alone (LLVM off), the interpreter in the LLVM build with the
JIT turned off, the default configuration (JIT on), the default configuration with the trial patches of this
document, and with the patches and the two GC settings (`GC_INITIAL_HEAP_SIZE=64M`, `GC_MARKERS=4`, set through
the environment).

### `tests/bench_numeric.scm`

| benchmark | interpreter only (LLVM off) | interpreter (LLVM on, JIT off) | JIT on | JIT on, with patches | patches + GC settings | spread |
|---|---:|---:|---:|---:|---:|---:|
| `fx-add-loop(3M)` | 168.2 | 164.8 | 23.1 | 23.2 | 23.3 | 2% |
| `fx-mul-mod(1M)` | 71.3 | 68.9 | 27.7 | 21.6 | 21.5 | 2% |
| `fx-quotient-remainder(1M)` | 85.8 | 83.6 | 38.0 | 38.8 | 38.5 | 3% |
| `fx-gcd(300k)` | 44.6 | 43.5 | 29.2 | 19.1 | 19.1 | 2% |
| `fx-overflow(200k)` | 114.1 | 111.7 | 99.8 | 99.1 | 89.7 | 7% |
| `fx-isqrt(200k)` | 50.6 | 46.2 | 47.9 | 40.9 | 35.6 | 4% |
| `fl-add-mul(1M)` | 134.2 | 113.0 | 71.3 | 41.5 | 32.4 | 3% |
| `fl-compare(1M)` | 122.6 | 113.1 | 50.2 | 35.5 | 31.0 | 3% |
| `fl-sqrt(500k)` | 70.0 | 60.5 | 41.9 | 34.2 | 27.3 | 3% |
| `fl-trig(500k)` | 106.0 | 90.2 | 69.1 | 62.3 | 48.7 | 2% |
| `fl-exp-log(500k)` | 123.1 | 103.8 | 87.0 | 86.2 | 68.3 | 2% |
| `fl-expt-int(300k)` | 71.7 | 61.0 | 47.1 | 41.2 | 31.9 | 2% |
| `fl-expt-fl(300k)` | 47.1 | 41.1 | 28.4 | 22.8 | 19.5 | 3% |
| `fl-floor-round(500k)` | 101.9 | 86.1 | 63.0 | 54.9 | 42.1 | 5% |
| `fl-mixed(1M)` | 140.5 | 118.8 | 75.3 | 69.9 | 52.6 | 2% |
| `kernel-horner(250k)` | 122.9 | 100.1 | 81.5 | 46.1 | 34.7 | 2% |
| `kernel-dot-vector(500)` | 76.7 | 67.2 | 42.4 | 28.1 | 24.1 | 2% |
| `kernel-mandelbrot(80)` | 64.2 | 53.8 | 44.8 | 32.0 | 28.4 | 2% |
| `bignum-mul(6k)` | 116.9 | 115.2 | 127.0 | 118.5 | 116.0 | 1% |
| `bignum-divide(20k)` | 34.8 | 33.9 | 33.9 | 24.6 | 22.8 | 8% |
| `bignum-gcd(2k)` | 95.5 | 96.5 | 96.2 | 96.5 | 95.8 | 2% |
| `bignum-add-small(100k)` | 131.4 | 126.6 | 126.5 | 62.9 | 58.6 | 5% |
| `rational-mul(20k)` | 36.6 | 36.1 | 36.0 | 24.0 | 22.0 | 7% |
| `rational-compare(100k)` | 140.2 | 135.5 | 126.9 | 126.9 | 119.4 | 5% |
| `conv-exact->inexact-fix(1M)` | 113.2 | 97.3 | 60.6 | 45.0 | 36.9 | 2% |
| `conv-exact->inexact-big(100k)` | 103.3 | 99.5 | 98.7 | 52.0 | 49.4 | 3% |
| `conv-exact->inexact-rat(100k)` | 86.3 | 84.3 | 81.2 | 80.4 | 76.7 | 3% |
| `conv-inexact->exact(100k)` | 146.2 | 141.5 | 143.0 | 96.0 | 87.8 | 8% |
| `conv-number->string-fix(200k)` | 33.8 | 31.8 | 22.0 | 20.8 | 20.0 | 3% |
| `conv-number->string-fl(40k)` | 137.6 | 137.3 | 134.8 | 133.4 | 132.7 | 2% |
| `conv-number->string-rat(100k)` | 77.0 | 76.5 | 72.3 | 71.8 | 67.8 | 6% |
| `conv-number->string-big(4k)` | 58.9 | 59.4 | 59.8 | 60.6 | 57.0 | 3% |
| `conv-string->number-fix(300k)` | 24.5 | 24.3 | 14.1 | 14.1 | 14.0 | 1% |
| `conv-string->number-fl(300k)` | 44.0 | 44.7 | 36.2 | 31.8 | 29.3 | 2% |
| `conv-string->number-big(4k)` | 47.4 | 47.6 | 47.3 | 47.1 | 46.9 | 2% |
| `f64-ref-set(300)` | 34.1 | 34.1 | 19.1 | 14.8 | 11.8 | 2% |
| `f64-reduce(200)` | 39.0 | 38.7 | 38.9 | 38.7 | 38.5 | 4% |
| `f64-map(20)` | 43.6 | 35.7 | 36.1 | 31.5 | 25.6 | 28% |
| `cx-add-mul(300k)` | 145.7 | 115.8 | 105.1 | 55.5 | 41.5 | 31% |
| `cx-complex-mul(300k)` | 100.2 | 80.6 | 69.2 | 37.8 | 27.3 | 30% |
| `cx-magnitude(300k)` | 53.0 | 44.0 | 31.6 | 28.6 | 23.1 | 21% |
| `quat-mul(500k)` | 78.4 | 64.4 | 45.7 | 48.2 | 34.9 | 26% |
| `mpfr-arith-100(100k)` | 243.0 | 228.3 | 218.2 | 80.2 | 71.1 | 10% |
| `mpfr-arith-1000(100k)` | 279.2 | 268.4 | 273.8 | 98.7 | 89.9 | 9% |
| `mpfr-sqrt-256(50k)` | 110.1 | 106.1 | 108.6 | 69.3 | 62.6 | 9% |
| `surreal-arith(500k)` | 83.1 | 79.7 | 58.9 | 39.6 | 39.8 | 6% |
| `core-nontail-recursion(200)` | 55.0 | 55.4 | 55.4 | 45.7 | 45.5 | 2% |
| `core-closure-create(1M)` | 149.5 | 128.0 | 100.0 | 102.5 | 81.1 | 24% |
| `core-closure-call(1M)` | 149.6 | 135.5 | 119.4 | 118.8 | 105.9 | 18% |
| `core-captured-counter(1M)` | 78.8 | 79.8 | 27.0 | 28.0 | 28.3 | 1% |
| `core-global-set(1M)` | 64.2 | 72.9 | 19.9 | 19.9 | 19.9 | 1% |
| `core-do-loop(2M)` | 111.0 | 112.1 | 112.7 | 78.1 | 76.4 | 1% |
| `core-apply(500k)` | 39.6 | 39.7 | 41.5 | 31.2 | 31.0 | 1% |
| `core-vector-ref(1000x500)` | 33.0 | 33.0 | 7.0 | 7.0 | 7.1 | 3% |
| **sum of medians** | 5033 | 4667 | 3772 | 2878 | 2583 | |

### `tests/bench_ci.scm`

| benchmark | interpreter only (LLVM off) | interpreter (LLVM on, JIT off) | JIT on | JIT on, with patches | patches + GC settings | spread |
|---|---:|---:|---:|---:|---:|---:|
| `fib(25)/vm` | 13.2 | 13.6 | 6.9 | 6.4 | 6.4 | 2% |
| `tak(18,12,6)/vm` | 3.6 | 3.5 | 1.7 | 1.7 | 1.7 | 4% |
| `count-down(3M)/vm` | 111.4 | 110.9 | 19.3 | 19.3 | 19.3 | 1% |
| `flonum-loop(1M)` | 253.5 | 225.9 | 169.2 | 93.7 | 57.4 | 5% |
| `cont-capture(200k)` | 197.9 | 190.6 | 183.5 | 182.6 | 160.1 | 6% |
| `alloc-churn(1M)` | 73.1 | 67.5 | 30.7 | 30.6 | 17.1 | 2% |
| `list-build-walk(500k)` | 52.0 | 51.4 | 15.8 | 13.8 | 12.9 | 6% |
| **sum of medians** | 705 | 663 | 427 | 348 | 275 | |

What the table shows before any profile:

- The JIT helps fixnum loops a great deal (`fx-add-loop` 165 ms to 23 ms, `core-vector-ref` 33 ms to 7 ms) and
  everything that spends its time in C very little or not at all (bignum, rational, MPFR, conversions, `f64vector`
  reductions: ratio 1.0).
- Flonum code gains only 1.2x to 2x from the JIT, because the JIT inlines only fixnum arithmetic (see H4 below).
- `core-do-loop`, `core-apply` and `core-nontail-recursion` get no help from the JIT.

## Findings

Each hypothesis from the plan, in order, with what was measured. "Confirmed" means a profile or a trial patch shows
the cost; "not isolated" means the profile shows the symptom but no trial patch was made.

### H1: no inline fixnum arithmetic in the interpreter, and `prim_add` starts from 0. Confirmed, two separate problems.

*The call chain.* In the interpreter `OP_ADD` does a cached global lookup (to check that `+` was not redefined),
builds a two-element array, and calls `prim_add` through a pointer (`open_coded_binary2`, `src/vm.c`). `prim_add`
then calls `num_add` once per argument. Profile of `fx-add-loop` with the JIT off: `vm_run` 43%, `add_fix` 12.6%,
`load_global_cached` 8.6%, `vm_interrupt_pending` 7.6%, `num_add` 7.5%, `num_cmp` 6.0%, `prim_add` 3.6%, `vm_bind_args`
2.5%. About 34% is the arithmetic chain, which an inline test of "both fixnum" removes.

*Trial patch (interpreter).* Before the global lookup, if both operands are fixnums and no arithmetic name has been
redefined, add with `__builtin_add_overflow` and push the result. Same for `- *` and the five comparisons. JIT off,
LLVM on, 3 passes: `fx-add-loop` 164 ms to 97 ms (-41%), `fx-mul-mod` 69 to 41 (-40%), `core-do-loop` 111 to 74
(-34%), `core-global-set` 72 to 48 (-34%), `core-vector-ref` 32 to 21 (-37%), `core-nontail-recursion` 56 to 43
(-22%). This matters for the interpreter-only build, for code the JIT refuses or has not yet compiled, for `do`
loops until #644 is fixed, and for the first 50 calls of every procedure.

*The redefinition guard needs design.* The trial used `jit_arith_tainted()`, which is set when a program redefines
`+`, `-`, `*`, `=`, `<` and so on, and only exists in the LLVM build (it returns false without it). A real change
must track the redefinition in every build, and must keep working for library code that has its own environment
(`chunk->target_env`), for names rebound in a local scope, and for programs that `set!` the global from another
thread.

*The `prim_add` start value.* `prim_add` begins with `r = vfix(0)` and `prim_mul` with `vfix(1)`. So `(+ a b)` is
`num_add(num_add(0, a), b)`. For a flonum the first call boxes a second flonum; for a bignum or rational it copies
the value through temporary GMP numbers and registers a new finalizer; for an MPFR it re-rounds into a new value;
for a complex it walks the dispatch chain. This is on the path of every arithmetic expression in both tiers: the
JIT also reaches `prim_add` through `bcjit_binary`. Trial patch: `if (ac == 2) return num_add(av[0], av[1]);` in both
functions. With the JIT on: `mpfr-arith-100` 218 to 80 ms (-63%), `cx-add-mul` 105 to 56 (-47%),
`bignum-add-small` 127 to 63 (-50%), `conv-exact->inexact-big` 99 to 52 (-47%), `fl-add-mul` 71 to 42 (-42%),
`kernel-horner` 82 to 46 (-44%), `flonum-loop(1M)` 169 to 94 (-45%). Fixnum code is unchanged. Sum of the suite
3772 ms to 2878 ms (-24%). The fix is filed as #643.

### H2: the interrupt flag is tested through a function call on every instruction. Confirmed.

`vm_interrupt_pending()` is in `src/interrupt.c`, a different file, and there is no link-time optimization, so every
dispatched instruction makes a real call. Profile: 7.6% to 9.3% of busy samples in fixnum loops. The VM has three
call sites (the computed-goto dispatch, the `switch` dispatch used without computed goto, and `bcjit_poll`); the
trial patch first changed only the `switch` one, which is not the one in use, so the "patches" columns in the tables
do not include the inline interrupt test. After inlining the flag test at all
sites, `fx-add-loop` went from 105 ms to 97 ms (-8%) and `fx-mul-mod` from 47 ms to 41 ms (-14%), on top of the
fixnum fast path. Declare the flag in a header (`extern _Atomic bool`) and test it inline; or test it only on calls
and backward jumps, as the JIT does.

### H3: thread-local reads on the call and return paths. Partly confirmed, not isolated.

`_tlv_get_addr` is 15.1% to 16.3% of busy samples in `core-closure-call` and 12.8% in `core-closure-create` with the
JIT on. `pthread_getspecific` is 3.5% to 8.1% in flonum loops; this comes from the collector's allocator, which means
libgc is probably built without compiler thread-local storage (not checked). Hoisting `VM *v = vm` to one local at the
start of `vm_run` and passing it to `pop_frame`, `vm_close_upvalues` and the `bcjit_*` helpers would remove most of the
first. No trial patch was made because the change touches many functions.

### H4: flonums are heap boxes, and the JIT inlines only fixnum arithmetic. Confirmed as a cost, fix not tried.

With the JIT on, flonum loops spend 35% of busy samples in `GC_mark_from` alone (`fl-add-mul`), and the JIT speeds
flonum code up only 1.2x to 2.2x against 5x to 7x for fixnums. The JIT calls `bcjit_binary` for every flonum
operation, which does a global lookup, calls `prim_add` or `prim_mul`, allocates a 32-byte box and (before finding
1) another. Unboxing flonums inside a compiled procedure is the planned Tier 4 item in `performance-chez-kaappi.md`.
Findings 1 and 2 reduce the cost of the boxes (fewer boxes, cheaper collections) without removing them.

### H5: the collector's settings. Confirmed.

A fresh process has a heap of 1.7 MB (`(gc-stats)`), and Boehm reports 10 parallel markers on that heap. A loop of 1M
flonum additions makes 153 collections with `stw-total-ns` 63 ms out of 164 ms (39%). Each collection marks the whole
live set (about 1 MB) to free about 200 KB.

Boehm reads `GC_INITIAL_HEAP_SIZE` and `GC_MARKERS` from the environment, so this needed no code change. Median ms,
LLVM-off build, 5 runs:

| config | `fl-add-mul` | `kernel-horner` | `cx-add-mul` | `core-closure-create` | `mpfr-arith-100` | `bignum-add-small` |
|---|---:|---:|---:|---:|---:|---:|
| default | 131.5 | 126.9 | 151.0 | 148.2 | 215.9 | 122.3 |
| initial heap 64 MB | 99.9 | 80.7 | 95.0 | 110.6 | 240.3 | 129.9 |
| 4 markers | 127.3 | 114.3 | 138.2 | 142.0 | 206.6 | 118.1 |
| 64 MB and 4 markers | 102.0 | 84.3 | 92.5 | 109.7 | 216.2 | 120.4 |

Allocation-heavy flonum and closure code gains 20% to 40%. The GMP and MPFR benchmarks do not gain, because their
cost is the finalizers (H6). With the patches of finding 1, the 64 MB / 4 marker setting takes the suite from 2878
to 2583 ms (-10%) and `alloc-churn(1M)` from 30.7 to 17.1 ms (-44%). The best heap size and marker count need
measuring on Linux and on a machine with few cores before choosing defaults; a 64 MB reservation also has to coexist
with the address-space limit handling of #626. Issue #645.

### H6: finalizers on every bignum, rational and MPFR. Confirmed, the largest single cost for those types.

Every `Bignum`, `Rational` and `Mpfr` object registers a finalizer (`GC_register_finalizer_no_order`,
`src/numeric.c` lines 44, 58, 92 and `src/mpfr_num.c` line 56), and `mp_set_memory_functions` is never called, so GMP
allocates limbs with the C library's `malloc` where the collector cannot see them. Profile: `GC_mark_from` is 48% to
57% of busy samples in `bignum-add-small`, `conv-exact->inexact-big`, `mpfr-arith-100`, `rational-compare`.

Trial: skip the finalizer registration (an environment switch in the scratch build; it leaks the GMP and MPFR
memory, so this is an upper bound for what removing the cost can give, not a fix). Median of 7 runs, same binary,
JIT on:

| benchmark | with finalizers | without |
|---|---:|---:|
| `mpfr-arith-100(100k)` | 77.2 ms | 11.6 ms |
| `conv-inexact->exact(100k)` | 92.6 ms | 25.3 ms |
| `conv-exact->inexact-big(100k)` | 52.8 ms | 20.0 ms |
| `rational-compare(100k)` | 125.3 ms | 56.7 ms |
| `bignum-add-small(100k)` | 61.3 ms | 33.6 ms |

Ways to remove the cost, to be chosen by a separate design: allocate the limbs from the collector through
`mp_set_memory_functions` (pointer-free "atomic" memory) and allocate the number objects with the pointer scanned, so
no finalizer is needed; or keep small values inline (a rational with fixnum numerator and denominator, an MPFR of low
precision) and use a finalizer only for large ones; or free explicitly where the VM knows a temporary dies. The first
option is what several other collected Scheme systems do, but it needs care: GMP also uses its allocator for
temporaries, and a pointer to the limbs must stay visible to the collector while the number is live. This finding has
no issue yet because the fix is a design decision.

### H7: the order of type tests in `num_add`, `num_sub`, `num_mul`, `num_cmp`. Partly seen, not isolated.

In fixnum profiles `num_add` is 7.5% and `num_cmp` 6.0% of busy samples even though the operands are fixnums, because
`num_cmp` tests for complex, quaternion and octonion operands before the fixnum case, and `num_unordered` calls
`num_is_nan` on both operands of every non-fixnum comparison. Finding 4's inline path hides this for fixnums. For
flonum comparison (`fl-compare`, 1M iterations) `num_cmp` is 6.3% of busy samples. A fixnum-then-flonum test at the top
of each function would remove it; the gain is small next to findings 1 to 3 and was not measured separately.

### H8: gcd, modulo, overflow, expt. Partly confirmed.

- `gcd` allocates three GMP numbers per call even for fixnums: 150 ns per call, with `malloc` and `free` about 20% of
  busy samples. Trial patch (Euclid on machine words, falling back when the result does not fit a fixnum):
  `fx-gcd(300k)` 29.2 to 19.1 ms (-35%) with the JIT on. `modulo` has no fixnum shortcut either; a trial gave a
  small gain in `fx-quotient-remainder` only with the JIT off.
- `add_fix` computes the sum twice on overflow (a dead first pass), but `fx-overflow` is 43% to 50% collection, so the
  dead pass is a minor part of that benchmark.
- `expt` of a flonum to a fixnum power multiplies through `num_mul`, boxing each step; in `fl-expt-int` `num_expt` and
  `num_mul` are 7% and 6% of busy samples and collection is 30%. Not worth a separate change.
- Filed together as #646.

### H9: conversions. Mixed.

- `number->string` on a flonum: 40,000 conversions take 137 ms, 3.4 microseconds each. `flonum_shortest_body`
  (`src/numeric.c` near line 1704) tries precision 1, 2, ... 17, calling `snprintf` and `strtod` each time until the text
  reads back to the same double, so a typical double costs about 16 pairs of libc calls. Profile: `__dtoa` 33%,
  `__vfprintf` 12%, `__quorem_D2A` 7%. A shortest-round-trip algorithm (Ryu, Grisu with fallback, or Dragonbox) does
  one pass. Expected gain 10x to 30x; not tried. Output must stay the same: the file has a long comment on how `%g`
  chooses between positional and scientific notation, and the tests in `tests/r7rs_tests.scm` and `tests/akkadian_tests.scm`
  cover the result.
- `exact->inexact` and `inexact->exact` on bignums and rationals: the rounding code (`mpz_to_double_nearest`) is not
  the cost; collection and finalizers are (51% `GC_mark_from` in `conv-exact->inexact-big`). Finding 1 halves
  `conv-exact->inexact-big`; finding 3 would take most of the rest.
- `string->number`: 80 to 150 ns for fixnums and flonums. Fast enough. Bignum parsing is GMP's `mpz_set_str`.
- `number->string` on fixnums: about 170 ns, 8% in `vfprintf`. Fine.

### H10: the cost of a call. Confirmed as a cost, not isolated.

Non-tail recursion costs about 55 ns per call in the interpreter and 48 to 56 ns per call with the JIT on (2M calls at
depths 100 to 5000, no cliff at the JIT's depth limit of 512: the measured times are flat). `fib(25)` costs 28 ns per
call with the JIT against 55 ns without. The JIT therefore gives about 1.1x on non-tail recursion. The call path in both tiers does
a JIT-ready test of five conditions, an arity check, a profiling field write, `vm_close_upvalues` on every return, and
(in JIT code) `bcjit_enter` and `bcjit_leave`, which push and pop a `CallFrame` and read the thread-local `vm` several
times. A profile of non-tail recursion shows `load_global_cached` at 13.4% and `vm_interrupt_pending` at 6% to 8%.
Reducing this needs a real design (see proposal 8).

### H11: smaller items, not measured.

The 16-byte object header with the unused `fwd` field (pairs and flonums are 32 bytes), no fusion of a comparison
with the following jump, the atomic increment of the call counter before tier-up, and the permanent global disable of
the JIT once an arithmetic name is redefined. None showed up in a profile as a top item. Keep them on the list; do
not start with them.

### Two JIT findings not on the list

- **`do` loops are never compiled** (#644). A `do` becomes a zero-argument closure `<do>` that loops with a backward
  jump. Tier-up counts calls, and a named `let` gets one count per iteration through `OP_SELF_TAIL_CALL`, but a `do`
  closure is called once. 111 ms as `do`, 21 ms as the same loop in a named `let`. `CURRY_JIT_LOG=1` shows no refusal.
  The same applies to a loop at the top level of a script.
  **Fixed** by compiling `do` as a closure over its variables that tail-calls itself, as a named `let` does: the
  2M-iteration loop went from 109 ms to 24 ms (Release, LLVM on), a nested pair from 130 ms to 34 ms. With the JIT off
  the loop takes the same 110 ms as before.
- **The JIT does not help procedures called through `apply`**: `core-apply` 41.5 ms with the JIT against 39.6 ms
  without. Not investigated further.

## Proposals, ranked

Gain figures are from the trial patches on this machine. Each proposal would be its own PR through the usual review,
with Debug and Linux checks before pushing, and `tools/bench-compare` showing the change with identical CMake
options on both sides.

1. **Fix the `prim_add` and `prim_mul` start value** (#643). One line in each function. Suite -24%; MPFR, bignum,
   complex and flonum loops -40% to -65%. Check that `(+ 'a)`, `(+ "x" 1)` and `(*)` keep their results and errors. Risk:
   very low. Do this first.
   **Done.** Two or more arguments start from the first one; one argument keeps the identity so `(+ 'a)` still raises.
   Measured over 5 rounds, 54 benchmarks, none slower: MPFR 0.37x, bignum add 0.51x, complex 0.55x, flonum add/mul
   0.60x. The one visible change is `(+ -0.0 -0.0)`, which is now `-0.0` as IEEE says; it was `0.0` through `0 + -0.0`.
2. **Set the collector's initial heap and marker count** (#645). Suite another -10%; flonum kernels -20% to -40%,
   `alloc-churn` -44%. Needs measurement on Linux and on a machine with few cores to choose the numbers, and a check
   against the address-space handling of #626. Risk: low; memory use at start-up rises by the initial heap if it is
   committed (use a reservation that is not touched until used).
   **Done, with different numbers from the trial.** 32 MB initial heap (64 MB and 128 MB gave no more) and 1 marker, not
   4: with 2 or 4 markers the thread-heavy workloads (`map` on the work pool, actors) did not improve, and with 1 they
   took 0.35x and 0.40x of the old time; at 6M live pairs (800 MB) 1 marker was also the fastest, with the shortest
   pause. Reserving the heap leaves resident memory and start-up time unchanged. Not measured: Linux, and a machine
   without efficiency cores. Numbers in "Defaults" in `docs/reference/gc.md`.
3. **Interpreter fixnum fast path with a correct redefinition guard, and the inline interrupt test.** Interpreter
   fixnum code -35% to -41% (and a further -8% to -14% from the inline interrupt test). This is the largest change
   for the LLVM-off build and for the first 50 calls of every procedure in the default build. Needs a design for the
   guard that works in every build (the trial relied on the LLVM build's taint flag). Risk: medium, because
   redefinition and per-library environments are the places this goes wrong; the existing redefinition tests in
   `tests/` must pass, and new ones are needed for each of `+ - * = < <= > >=`.
4. **Make `do` loops reach the JIT** (#644). Up to 5x on `do` loops; the smaller change is to compile `do` as a
   named-let style loop so it uses the existing tier-up. Risk: low to medium.
5. **Remove the per-value finalizers** (H6). 2x to 7x on code that churns MPFR, rational and bignum values. Needs a
   design first (collector-managed GMP memory, inline small values, or explicit frees). Risk: medium to high; memory
   safety of every numeric type is involved, and `CURRY_GC_STRESS` runs are required.
6. **Fixnum shortcuts for `gcd`, `lcm`, `modulo` and the overflow path** (#646). `gcd` -35%. Risk: very low.
   **Done.** Measured over 5 rounds on the same Release build: `fx-gcd(300k)` 29.5 to 19.0 ms, `lcm` 32 to 17 ms,
   `modulo` 20-23 to 17 ms, an addition that overflows 316 to 239 ms (the bignum allocation still dominates). The
   overflow path now builds the bignum from the machine-word sum with `num_make_bignum_i`, with no temporary `mpz`
   values. `fx-overflow` does not change: its overflow comes from `*`, whose overflow path is a separate case.
7. **Shortest-round-trip flonum printing.** `number->string` on a flonum 10x to 30x faster. Risk: low if the existing
   output is kept byte for byte; the tests cover many values, and a comparison against the current code on a million
   random doubles would settle it.
8. **Reduce the call path in both tiers.** Hoist `vm`, merge the JIT-ready conditions into one flag, skip
   `vm_close_upvalues` when nothing was captured, avoid the `CallFrame` push for leaf procedures in JIT code. Expected
   gain not measured; the 28 to 56 ns per call suggests a factor of 2 is possible. Risk: high; this is the heart of
   the VM. Needs its own plan and the benchmarks of this document.
9. **Flonum unboxing and inline flonum arithmetic in the bytecode JIT** (Tier 4 of `performance-chez-kaappi.md`). After
   findings 1, 2 and 5, flonum loops still allocate a box per operation. This is the way to a large further gain for
   numeric kernels, and also the largest piece of work.
10. **Tier attribution in the sampling profiler** (phase 3 of `../thoughts/profiling-uplift-plan.md`), so JIT time is no longer
    charged to the bytecode caller. It does not make curry faster; it makes the next round of measurements easier.

### Not recommended now

- Shrinking the object header or changing the pair layout: no profile points at it, and it changes every allocation
  site and the collector's size classes.
- Replacing Boehm: the data show a tuning and finalizer problem, not a collector limit.
- A register VM or NaN-boxing (already rejected in `performance-chez-kaappi.md`; the numbers here do not change that).
- Hand-optimising `expt` of a flonum and similar single functions before findings 1 to 3 are done; they are under 10% of
  their benchmarks.

## How far to trust the experiments

- The patches are throwaway. The interpreter fast path uses a taint flag that exists only in the LLVM build. The
  finalizer trial leaks memory. The GC trial uses environment variables, not code in `gc_init`.
- They were measured on one machine with the build flags above. Linux and a machine with few cores may differ,
  especially for the collector.
- The patches were applied together, so the "patches" column is the sum of finding 1, the interpreter fast path
  (which does not change JIT-on numbers except through `prim_add`), the `gcd` and `modulo` shortcuts, and the direct
  two-argument `+` and `*`. The separate figures quoted in the text come from runs where a single change was added.
- A first run of the interrupt-flag patch changed the wrong site and was discarded; the numbers quoted for finding H2
  come from the rebuilt tree.
- Benchmarks with spread above 10% (complex, quaternion, `f64-map`, `core-closure-*`) depend on when a collection
  happens. Their changes of 30% or more are real; changes under 15% on those rows are not.

## Reproducing this

```
# builds (short path; a long path breaks some native builds)
cmake -S . -B /tmp/cprof/llvm-on  -DCMAKE_BUILD_TYPE=Release -DBUILD_LLVM=ON  -DLLVM_DIR=/opt/homebrew/opt/llvm/lib/cmake/llvm \
      -DCMAKE_C_FLAGS="-g -fno-omit-frame-pointer" -DCMAKE_CXX_FLAGS="-g -fno-omit-frame-pointer"
cmake -S . -B /tmp/cprof/llvm-off -DCMAKE_BUILD_TYPE=Release -DBUILD_LLVM=OFF \
      -DCMAKE_C_FLAGS="-g -fno-omit-frame-pointer" -DCMAKE_CXX_FLAGS="-g -fno-omit-frame-pointer"

# the baseline, three times per configuration
CURRY_MODULE_PATH=/tmp/cprof/llvm-on /tmp/cprof/llvm-on/curry --clear-cache tests/bench_numeric.scm --out base.json
CURRY_JIT=off ...                       # the interpreter in the LLVM build

# one benchmark, long enough to profile
curry tests/bench_numeric.scm --only fx-add-loop --runs 400 &  sample $! 4 -file out.txt

# compare two versions with identical options
tools/bench-compare REF_A REF_B --suite numeric -D BUILD_LLVM=ON -D LLVM_DIR=/opt/homebrew/opt/llvm/lib/cmake/llvm
```

GC settings used in the trials: `GC_INITIAL_HEAP_SIZE=67108864 GC_MARKERS=4` in the environment. Finalizer trial:
`CURRY_NOFIN=1` with the scratch build from `performance-profile-2026-12-experiments.patch`.
