# Flat closures (2026-12-21)

Status: design note, 2026-12-21. **Done 2026-12-22: closures are flat (steps 4 and 5, section 10).** The questions in section 9 were answered on 2026-12-22 (see there), and step 3 of section 8, the measurement, is done (section 7.1). Facts were checked against `main` at c54b7933.

This is a first piece of weak points W4 and W5 in `architecture-direction-2026-12-20.md`: large objects and too much allocation. It can be done before the big steps in that note, and it does not depend on them.

## 1. Summary

Today a closure does not hold the values it captures. It holds a pointer to a separate heap object, an `Upvalue`, for each captured variable. That is the Lua 5 design. It was needed while a captured variable could be assigned, because all closures had to see the same location.

Since #448, every captured variable that is assigned lives in a box. So an `Upvalue` is no longer needed to share a variable.

The proposal is to copy the captured values into the closure itself (a flat closure, as Chez and most native Scheme compilers do), and to remove `Upvalue` and the open-upvalue machinery.

One problem has to be solved: variables bound by `letrec`, named `let` and internal `define` are captured before they get their value. Section 4 deals with that. The solution is Chez's ("Fixing letrec", Waddell, Sarkar and Dybvig, 2005), and it fits the box planner curry already has.

## 2. What happens today

The relevant code:
- `src/vm.h`: `Upvalue` and `BcClosure`;
- `src/vm.c`: `open_upvalue`, `vm_close_upvalues`, `make_closure_capturing` and `vm_snapshot_closure_for_escape`.

**Capture.** `OP_CLOSURE` makes a `BcClosure` and fills `upvals[i]` for each captured variable:
- a variable from the enclosing closure: the enclosing closure's `Upvalue` pointer is copied;
- a local of the running frame: `open_upvalue(&slots[idx])` walks the VM's list of open upvalues, which is sorted by stack address. If no `Upvalue` for that slot exists, it allocates one (`CURRY_NEW_PINNED`) that points into the stack.

**Access.** `OP_LOAD_UP i` reads `*closure->upvals[i]->location`. That is two dependent loads after the closure pointer. The bytecode JIT does the same.

**Closing.** When a frame or scope ends, `vm_close_upvalues` copies the slot's value into the `Upvalue` and points `location` at that copy. This has to happen on **every** path that lowers `vm->sp`: normal returns, `OP_CLOSE_UP`, exception unwinds, `call/cc`, `with-restarts`, the debugger, STM, the embedding API, and freeing a VM. There are 26 call sites in `src/` and `modules/`. A missed one leaves a closure pointing at a dead stack slot; #292 and its reviews were that kind of bug.

**Threads.** A closure given to another thread (`spawn`, futures) may still have open upvalues into its creator's stack, which the creator goes on reusing. `actors.c` and `modules/future/future.c` therefore copy the closure with closed snapshots (`vm_snapshot_closure_for_escape`), and `env.c` describes the same problem.

**Sizes on a 64-bit machine.** Boehm adds one byte to each object (so that a pointer just past its end still points into it) and rounds up to a multiple of 16 bytes. Corrected 2026-12-22 from `GC_size`; the first version of this table left out the extra byte.

| Object | Fields | Bytes | Boehm size |
|---|---|---|---|
| `BcClosure` with n captures | header 16, chunk 8, count 4 + 4 padding, `jit_val` 8, 8n | 40 + 8n | 48 for n = 0, 64 for n = 1 or 2, 80 for n = 3 |
| `Upvalue` | header 16, location 8, closed 8, next 8 | 40 | 48 |

A closure over two locals of the running frame that no other closure has captured yet costs 64 + 2 × 48 = **160 bytes in three objects**. A closure over one such local costs 64 + 48 = 112 bytes in two objects, against 64 as a flat closure. As a flat closure it would cost **64 bytes in one object**. Sibling closures over the same variables share their `Upvalue` objects, so the saving per closure is smaller when many closures capture the same frame. Section 7.1 has the measurement: on r7rs-benchmarks, sharing is rare.

**What `graphs` showed** (profile of 2026-12-20, r7rs-benchmarks, 83× Chez):
- closure creation (`bcjit_closure`) was 45% of the main thread's samples, nearly all of it in allocation and the collections it caused;
- the profile cannot say how that allocation splits between `BcClosure` and `Upvalue`, because `open_upvalue` is inlined.

## 3. The proposal

### 3.1 Layout and opcodes

`BcClosure` keeps its header, `chunk`, count and `jit_val`. `upvals[]` becomes `val_t free[]`: the captured values themselves.

| Opcode | Today | Proposed |
|---|---|---|
| `OP_CLOSURE` | fills `upvals[i]` with `Upvalue` pointers | copies the value: `free[i] = slots[idx]` for a local, `free[i] = encl->free[idx]` for an enclosing capture |
| `OP_LOAD_UP i` | two dependent loads | reads `closure->free[i]`, one load |
| `OP_STORE_UP` | writes through the `Upvalue` | is no longer emitted (3.2) |
| `OP_CLOSE_UP` | closes upvalues | removed |

The `(is_local, idx)` operand bytes stay the same.

Removed entirely:
- `Upvalue`, `T_UPVALUE` and the open list `vm->open_upvalues`;
- `vm_close_upvalues` and its 26 call sites;
- `vm_snapshot_closure_for_escape`.

### 3.2 Assigned variables

An assigned variable that a closure captures is already boxed (#448). The closure captures the box pointer, and `set!` writes into the box. So `OP_STORE_UP` is only reached when the box pass has given up (section 5, gap G1). With flat closures that case must not exist.

### 3.3 Threads

A flat closure cannot change after it is made: it holds values, and boxes are shared on purpose (decision B in #448). So a closure can go to another thread as it is. The snapshot copies in `actors.c` and `future.c` are removed. What another thread sees does not change: today the snapshot copies box pointers too.

### 3.4 Continuations

The capture of a full continuation no longer needs to close open upvalues first (`vm.c`, the copy in `prim_call_cc`). A copied stack holds no slot that a closure points into, because no closure points into the stack. This removes one more thing that every unwind and re-entry path has to get right.

### 3.5 What reads upvalues and has to change

| Place | Change |
|---|---|
| `src/llvm/bcjit.cpp` | `OP_LOAD_UP` and `OP_CLOSURE` translations (`bcjit_closure`); `OP_CLOSE_UP` goes |
| `src/debug.c` | shows `free[i]` instead of `*upvals[i]->location` |
| `src/builtins.c`, procedure environment (around line 4140) | reads `free[i]` |
| `src/stm.c`, `src/api.c`, `src/ffi.c`, `src/condition.c`, `src/builtins.c` (`with-restarts`) | lose their saving and restoring of `open_upvalues` and their `vm_close_upvalues` calls |
| `src/scc.c` | the chunk format is the same, but the meaning of the opcodes changes; see 6.3 |
| `src/compiler*.c`, `src/ir_emit.c` | stop emitting `OP_CLOSE_UP`; add the fix-up of section 4 |

## 4. The one hard part: variables captured before they have a value

`letrec`, `letrec*`, named `let` and internal `define` all reserve a slot first and store the value later. A closure created in between captures the slot while it holds `#<void>` (or the "uninitialised" marker of #752). Today that works because the closure shares an open `Upvalue` with the slot and sees the later store.

The common case is ordinary self-recursion:

```scheme
(define (outer n)
  (define (f k) (if (= k 0) 0 (+ 1 (f (- k 1)))))   ; f's closure captures f
  (f n))
```

These variables are not boxed: their initialising store is not counted as an assignment, and that is correct, since boxing every recursive internal procedure would be slow. A flat closure would copy the placeholder, and `(f (- k 1))` would call `#<void>`.

The proposal follows Chez. Each variable of such a group falls into one of two cases, decided at compile time.

**Fixable: the closure is the variable's own value, or the value of another variable in the same group.** The compiler knows exactly which closure objects captured the slot before its store. After the store it emits one fix-up per such capture (a new opcode, `OP_FIX_FREE closure-slot free-index value-slot`). The fix-up writes the value into the closure's `free[]` entry. This runs before any code that could call the closure. Mutual recursion works the same way: `(define (even? n) ... (odd? ...))` and `(define (odd? n) ... (even? ...))` patch each other.

**Not fixable: the capture happens inside some other expression, so the compiler cannot name the closure object.** For example:

```scheme
(define (outer)
  (define g (let ((k (lambda () (f)))) k))   ; k captures f before f is set
  (define (f) 1)
  (g))
```

Here `f` is boxed. The box planner of #448 already numbers every boxable local and compiles a form twice when needed. It gets one more reason to box: "captured by a closure that is not fixable while uninitialised". This case is rare in real code. It costs one box per binding entry and one extra load per reference.

**A variable defined twice in one body.** The two `define`s share one reservation, and the second one compiles as an assignment (#494, `emit_define_store_novoid`), so the variable is already boxed.

The named `let` self-slot (`loop_name` in `compiler_classic.c` and `ir_emit.c`) is the fixable case. A self-call in tail position compiles to `OP_SELF_TAIL_CALL` and never reads the slot. A call in any other position reads the fixed-up value.

## 5. Gaps that must be closed first

These are places where code today relies on shared upvalues without saying so. Each would silently give wrong results with flat closures, so each must become correct or a compile error before the switch.

- **G1. The box pass can give up.** `compile_boxed` keeps the unboxed pass-1 code when pass 2 binds a different number of locals, or when pass 2 raises. In a Debug build it prints a line on stderr. With flat closures that fallback breaks `set!` on a captured variable. Before the switch:
  1. find out whether it ever fires: run the whole test suite and `lib/` with the Debug message turned into an abort;
  2. then make it an internal error, or fix its cause.
- **G2. `no_box` compilers.** The outer wrapper of a named `let` sets `no_box` so that it can forward its parameters unchanged. Its own slots are the fixable self-slot and parameters that it never assigns. This has to be confirmed by a test that assigns a named-let variable from a closure.
- **G3. Locals bound without `box_bind`.** `add_local` has 11 call sites and `box_bind` only 5. The others reserve the `define-record-type` slot, the named-let self-slot and the `letrec` placeholders. Each needs one of three outcomes:
  - a `box_bind`;
  - membership of a fixable group;
  - a proof that it is never captured before it is set.
- **G4. Compiles with no box session.** `box_bind` does nothing when `g_box_session` is NULL. The two public entry points (`compiler_compile` and `compiler_compile_script`) open a session. Compile-time evaluation, `eval`, library bodies and the REPL all have to be checked to go through them.

### 5.1 Status (2026-12-22): all four closed

Tests: `tests/test_box_pass_mismatch.sh` (G1) and `tests/flat_closure_gaps_tests.scm` (G2 to G4).

- **G1.** With the fallback turned into an abort, it fired 0 times: in the 290 tests, and in 718 files compiled with `-c` (every `.scm` and `.sld` file in the repository, `lib/` included, and the 57 r7rs-benchmarks).
  - An independent review then found programs where pass 2 compiles a different program from pass 1: a `define-syntax` that pass 1 registers is visible to pass 2, also at uses before it in the same top-level `begin` (#862). With the same number of boxable locals, the old check passed, and pass 1's plan boxed the wrong local. So counting locals is not enough, and comparing their names does not work either, because macros make fresh names in each pass (`%guard-sel.1`, `%guard-sel.2`).
  - The rule is now the property flat closures need: a pass's code is kept only if every local that the pass itself finds captured and assigned got a box from the plan (an extra box is slower but never wrong). If not, the form is compiled again with that pass's own plan. Pass 3 compiles the same program as pass 2, so it agrees; at most 4 passes.
  - A second review found that later passes replayed pass 1's compile-time evaluations (macro transformers) by position, so a pass that compiles a different program could give a macro another macro's transformer (#864, there since #448). A result is now replayed only to the same expression object: the log is read in order, each entry at most once, and an expression not found ahead in it is evaluated for real. A transformer expression that a macro expansion makes is a new object in each pass, so it is evaluated again in later passes; one written in the source still runs once.
  - A form for which no pass agrees is a compile error that names the form (Scáth's decision); none is known. A raise in a later pass is raised as it is. A Debug build has a hook, `CURRY_DEBUG_BOX_MISMATCH`, so the test can reach the error.
  - The 718-file survey, repeated with this rule: no errors, the same results as before.
  - Which meaning #862's programs should have is that issue's question.
- **G2 and G3, the named-let loop name.** It was not boxable in either way a named `let` compiles, spliced or in the wrapper. A body that `set!`s the loop name was therefore relying on a shared `Upvalue`. It now gets `box_bind`, with box-aware store and load (`emit_slot_store`, `emit_slot_load`); the wrapper's `no_box` now covers only its parameters. An ordinary loop gets no box and the same bytecode. It was not a bug before the switch: a full-continuation capture closes open `Upvalue`s first (3.4), so re-entry did not undo the `set!`.
- **G3, the other sites.**
  - The `define-record-type` slot: its value is stored before any accessor captures it.
  - The `letrec` placeholders without `box_bind` are in `compiler_classic.c`, which only the IR self-checks run. `letrec` on the IR path lowers to internal defines, which call `box_bind`.
  - The other `add_local` calls all have their `box_bind`.
- **G4.** All bytecode is compiled through `compiler_compile` or `compiler_compile_script`. Their callers: `compile_time_eval` (macro transformers), `vm_eval` (`eval`, library bodies), `main.c` (scripts, `-e`, the REPL) and the Jupyter kernel. `compiler_ir_lower_for_jit` and `compiler_ir_session_new_root` make root compilers outside a session, but they have no callers outside `tests/test_core.c` (they are left over from the source JIT removed in #816) and emit no bytecode.

## 6. Behaviour, compatibility and the cache

### 6.1 Intended behaviour change

None. Every program must give the same results. The existing suites (`box_conversion_tests.scm`, `actor_closure_tests.scm`, the full-continuations suites, `exception_model_tests.scm`) cover the cases that `Upvalue` exists for. New tests go with section 4:
- self-recursion and mutual recursion in internal defines, `letrec` and named `let`;
- a call in non-tail position;
- the non-fixable example above;
- a body that defines a name twice;
- a closure that escapes during the initialisation of a later binding.

### 6.2 Breaking-change candidates

- **Embedding API and C modules.** `T_UPVALUE` and its name `upvalue` in the type-name table disappear. A program could only meet such an object through internals. The `open_upvalues` field disappears from the saved VM state in `api.c`. I have found no C module outside `src/` that reads `Upvalue`. `modules/future/future.c` only calls the snapshot function, which is removed with it.
  - For: one representation fewer.
  - Against: an out-of-tree C module that touched `upvals[]` would no longer compile. I know of none.
- **The debugger.** No change: it only reads captured variables (`src/debug.c`), and it reads them from `free[]` instead.

### 6.3 The `.scc` cache

The chunk format does not change, but the code means something different: there is no `OP_CLOSE_UP`, there is `OP_FIX_FREE`, and the box plan is different. The cache is keyed on the source and on `CURRY_VERSION`, so a development build would load stale chunks and give false passes (the trap in `CLAUDE.md`), unless the format number is raised.

**Correction 2026-12-22.** The `.scc` header already has a format number, `SCC_FMT_VER` in `src/scc.c` (v16 at the time of writing), and the reader already refuses a file with a different number. I missed it when I wrote this note. The change only has to raise that number. What is missing is that the number is raised by hand: a change that forgets it gives stale caches and false passes.

## 7. Measuring before and after

### 7.1 Before: the allocation split (measured 2026-12-22)

**Result: `Upvalue` objects are the largest single share of allocation on the benchmarks this change is for.** On all 57 benchmarks together, closures are 19.7% of the bytes allocated and `Upvalue` objects 24.1%. On the five benchmarks named before the measurement (`graphs`, `cpstak`, `lattice`, `conform`, `peval`), `Upvalue` objects are 35–62% of all allocation. They are 20% or more in 15 benchmarks and 10% or more in 21. A flat closure is the same size as today's closure (`free[]` holds 8-byte values where `upvals[]` holds 8-byte pointers), so the `Upvalue` bytes are what the change removes.

The case for the change is therefore strong. It does not reach every slow benchmark:
- `fib`, `tak`, `ack`, `takl` and `divrec` allocate almost nothing; they are slow for the reasons W1–W3 in `architecture-direction-2026-12-20.md` give.
- `deriv`, `sboyer`, `nboyer` and `gcbench` allocate mostly pairs and vectors (W4).
- `ctak` and `fibc` are slow in `call/cc` (W6).

**How it was measured.**
- Counters in `src/vm.c` (`docs/archive/closure-alloc-counters-2026-12-22.patch`, applied to `main` at b4243cc8 and not committed): each `BcClosure` and `Upvalue` is counted with its real Boehm size (`GC_size`), and each capture is classified as a new `Upvalue`, an `Upvalue` already open for the same slot (reused), or one copied from the enclosing closure (no allocation). The total is `GC_get_total_bytes()` at exit, start-up included. Set `CURRY_ALLOC_STATS=1` to print the counts.
- Release build with `-DBUILD_LLVM=ON -DBUILD_FFI=ON`, default JIT, Apple M1 Max.
- r7rs-benchmarks at 8568a69 in its normal setup: each benchmark is the Curry prelude, the benchmark, `common.scm` and the postlude, run once with its `.input` file. All 57 gave the expected result.
- The counts do not depend on timing, so the benchmarks ran six at a time.

**What the columns mean.**
- *× Chez*: curry's time as a multiple of Chez's, from `architecture-direction-2026-12-20.md`.
- *Allocated*: all bytes Boehm handed out. For a benchmark that allocates about 2 MB the percentages are mostly start-up.
- *Closures %*, *Upvalues %*: their share of those bytes; *Both %* is the sum.
- *Reused %*: captures that found an open `Upvalue` for the same slot and shared it. It is near 0 almost everywhere, so sharing between sibling closures (section 2) does not reduce the saving on this suite; `quicksort` (47%) is the exception.
- *From enclosing %*: captures copied from the enclosing closure. They allocate nothing today; with flat closures each one becomes a copy of the value inside a closure that is allocated anyway.

| Benchmark | × Chez | Allocated (MB) | Closures % | Upvalues % | Both % | Closures made | Captures per closure | Reused % | From enclosing % |
|---|---|---|---|---|---|---|---|---|---|
| graphs | 83.1 | 88,206 | 32.8 | **61.7** | 94.5 | 344,697,427 | 4.52 | 9.0 | 14.6 |
| lattice | 28.0 | 38,201 | 43.9 | **53.0** | 96.8 | 226,970,319 | 2.85 | 0.9 | 30.8 |
| cpstak | 47.1 | 108,833 | 48.6 | **51.4** | 100.0 | 611,343,077 | 5.00 | 0.0 | 60.0 |
| earley | 19.8 | 18,731 | 28.2 | **46.9** | 75.2 | 43,525,582 | 6.05 | 0.0 | 53.6 |
| puzzle | 15.3 | 6,327 | 29.3 | **46.4** | 75.7 | 25,481,084 | 2.69 | 0.0 | 6.2 |
| quicksort | 12.2 | 13,195 | 34.8 | **46.4** | 81.1 | 50,120,079 | 5.00 | 46.7 | 0.0 |
| conform | 32.9 | 18,562 | 34.7 | **45.2** | 79.9 | 106,338,692 | 1.84 | 0.1 | 6.4 |
| maze | 19.8 | 4,559 | 29.7 | **41.7** | 71.4 | 21,760,181 | 2.06 | 0.6 | 6.9 |
| matrix | 25.5 | 27,815 | 36.6 | **39.6** | 76.2 | 121,095,110 | 4.50 | 4.0 | 51.9 |
| compiler | 17.1 | 8,562 | 27.7 | **37.5** | 65.2 | 33,884,171 | 2.68 | 8.1 | 15.4 |
| peval | 25.4 | 19,061 | 28.6 | **35.1** | 63.7 | 88,178,137 | 2.02 | 0.5 | 17.6 |
| sum | 6.5 | 112 | 41.0 | **24.6** | 65.6 | 800,054 | 0.75 | 0.0 | 0.0 |
| pnpoly | 7.8 | 12,468 | 11.5 | **23.5** | 35.0 | 18,000,057 | 3.56 | 0.0 | 0.0 |
| parsing | 10.0 | 2,249 | 37.2 | **22.3** | 59.5 | 10,950,068 | 4.00 | 1.2 | 73.7 |
| scheme | 20.4 | 7,419 | 25.1 | **21.6** | 46.7 | 28,500,424 | 1.99 | 0.0 | 38.4 |
| simplex | 18.0 | 16,283 | 29.3 | **19.1** | 48.4 | 51,000,067 | 5.02 | 14.5 | 60.9 |
| slatex | 1.8 | 2,377 | 12.2 | **17.1** | 29.3 | 4,539,380 | 2.05 | 0.3 | 4.3 |
| mazefun | 12.2 | 9,322 | 10.5 | **15.2** | 25.6 | 15,910,101 | 1.95 | 0.0 | 0.4 |
| browse | 16.4 | 14,561 | 8.9 | **13.1** | 22.0 | 21,214,583 | 1.96 | 0.0 | 0.0 |
| mperm | 5.7 | 19,820 | 21.9 | **12.6** | 34.5 | 58,365,527 | 2.81 | 0.0 | 66.7 |
| deriv | 31.6 | 39,827 | 13.8 | **11.5** | 25.3 | 100,000,054 | 1.00 | 0.0 | 0.0 |
| fft | 7.9 | 9,903 | 6.6 | **9.1** | 15.7 | 6,555,557 | 5.50 | 0.0 | 53.8 |
| dynamic | 11.1 | 6,138 | 6.6 | **8.6** | 15.3 | 6,689,020 | 1.84 | 2.2 | 3.6 |
| equal | 20.7 | 78 | 10.9 | **8.2** | 19.0 | 138,700 | 1.00 | 0.0 | 0.0 |
| fibc | 121.8 | 22,061 | 7.4 | **5.6** | 13.0 | 26,925,490 | 1.00 | 0.0 | 0.0 |
| destruc | 12.2 | 11,270 | 24.9 | **5.0** | 29.9 | 45,980,056 | 1.07 | 0.0 | 74.9 |
| ctak | 116.6 | 41,147 | 9.4 | **4.2** | 13.6 | 50,510,586 | 3.00 | 0.0 | 75.0 |
| bv2string | 8.4 | 247 | 3.1 | **3.7** | 6.9 | 101,558 | 2.98 | 0.1 | 33.1 |
| pi | 0.6 | 49 | 7.1 | **3.7** | 10.7 | 63,964 | 0.62 | 0.0 | 0.0 |
| mbrot | 4.9 | 43,911 | 1.2 | **2.9** | 4.1 | 5,705,058 | 5.02 | 0.0 | 1.3 |
| mbrotZ | 10.8 | 75,009 | 0.6 | **1.4** | 2.0 | 5,705,058 | 4.02 | 0.0 | 1.3 |
| nucleic | 13.2 | 12,196 | 0.6 | **1.0** | 1.6 | 954,699 | 2.98 | 0.0 | 1.7 |
| primes | 13.7 | 7,491 | 1.4 | **1.0** | 2.4 | 1,720,058 | 0.99 | 0.0 | 0.0 |
| cat | 13.2 | 2 | 1.4 | **0.8** | 2.1 | 456 | 0.68 | 0.0 | 0.0 |
| wc | 17.4 | 2 | 0.8 | **0.5** | 1.3 | 256 | 0.82 | 0.0 | 0.0 |
| ray | 11.8 | 15,559 | 0.2 | **0.4** | 0.7 | 505,806 | 3.01 | 0.0 | 1.0 |
| chudnovsky | 3.2 | 202 | 0.8 | **0.4** | 1.1 | 29,065 | 0.55 | 0.0 | 0.0 |
| paraffins | 2.1 | 7,039 | 0.2 | **0.3** | 0.5 | 224,940 | 4.08 | 0.0 | 50.6 |
| fib | 15.1 | 2 | 0.2 | **0.1** | 0.3 | 69 | 0.30 | 0.0 | 0.0 |
| ack | 48.0 | 2 | 0.2 | **0.1** | 0.2 | 66 | 0.30 | 0.0 | 0.0 |
| tak | 14.9 | 2 | 0.2 | **0.1** | 0.2 | 63 | 0.30 | 0.0 | 0.0 |
| takl | 29.4 | 2 | 0.2 | **0.1** | 0.2 | 70 | 0.27 | 0.0 | 0.0 |
| ntakl | 13.9 | 2 | 0.2 | **0.1** | 0.2 | 70 | 0.27 | 0.0 | 0.0 |
| read1 | 5.4 | 739 | 0.1 | **0.0** | 0.1 | 12,554 | 0.60 | 0.0 | 0.0 |
| triangl | 9.8 | 399 | 92.9 | **0.0** | 92.9 | 8,097,162 | 0.00 | 0.0 | 0.0 |
| string | 0.4 | 3,006 | 0.0 | **0.0** | 0.0 | 1,459 | 0.90 | 0.0 | 0.0 |
| tail | 5.1 | 1,171 | 0.0 | **0.0** | 0.0 | 558 | 0.83 | 0.0 | 0.0 |
| array1 | 5.3 | 7,631 | 0.0 | **0.0** | 0.0 | 1,067 | 1.89 | 0.0 | 0.0 |
| sum1 | 2.2 | 345 | 0.0 | **0.0** | 0.0 | 133 | 0.46 | 0.0 | 0.0 |
| sboyer | 23.9 | 826 | 0.0 | **0.0** | 0.0 | 100 | 0.90 | 41.8 | 0.0 |
| sumfp | 9.4 | 30,520 | 0.0 | **0.0** | 0.0 | 2,054 | 0.74 | 0.0 | 0.0 |
| gcbench | 15.2 | 4,338 | 0.0 | **0.0** | 0.0 | 114 | 1.50 | 19.5 | 52.9 |
| nboyer | 10.8 | 5,410 | 0.0 | **0.0** | 0.0 | 99 | 0.89 | 41.6 | 0.0 |
| nqueens | 11.1 | 13,163 | 0.0 | **0.0** | 0.0 | 125 | 0.57 | 13.9 | 0.0 |
| fibfp | 9.9 | 13,671 | 0.0 | **0.0** | 0.0 | 84 | 0.37 | 0.0 | 0.0 |
| divrec | 20.6 | 22,890 | 0.0 | **0.0** | 0.0 | 60 | 0.20 | 0.0 | 0.0 |
| diviter | 12.1 | 22,936 | 0.2 | **0.0** | 0.2 | 1,000,060 | 0.00 | 0.0 | 0.0 |

Closures with no captures are 0.5% of all allocation; only `triangl` (93%, 8 million closures) and `sum` (8%) make many. Such a closure could be made once and shared, which is a separate, small change.

### 7.2 After

Run the whole suite and the five benchmarks above, best of several runs, with identical CMake options. Also run `bench_ci`, and the counters of 7.1 again: the `Upvalue` column should be 0 and the closure column unchanged.

**Measured 2026-12-22**, the five benchmarks and `tak` as a control. `main` (dfa48daa) against the branch, both Release with `BUILD_LLVM=ON` and `BUILD_FFI=ON`, best of 3 runs of the r7rs-benchmarks harness (`/usr/bin/time` real time), one run at a time on an otherwise idle M1 Max. Both binaries gave the expected result on every run.

| Benchmark | `main` | flat closures | Change | `Upvalue` share of bytes (7.1) |
|---|---|---|---|---|
| graphs | 132.22 s | 73.15 s | −45% (1.81×) | 61.7% |
| cpstak | 87.86 s | 71.25 s | −19% (1.23×) | 51.4% |
| lattice | 69.04 s | 60.87 s | −12% (1.13×) | 53.0% |
| conform | 46.83 s | 42.34 s | −10% (1.11×) | 45.2% |
| peval | 34.91 s | 31.83 s | −9% (1.10×) | 35.1% |
| tak (control) | 20.02 s | 19.76 s | −1% (noise) | 0.1% |

The gain follows the share of allocation that was `Upvalue`; `graphs` gains most because it also spent 45% of its time making closures. Against Chez (section 2 of the architecture note), `graphs` goes from 83× to 49× slower, `cpstak` from 47× to 38×; the others move by a few points. The remaining gap is calls and global lookups (architecture note, steps 1 and 2).

**`bench_ci`, measured 2026-12-22.** `main` before the merge (dfa48daa) against `main` after it (918f7d00), both Release with the same CMake options (the two `CMakeCache.txt` files have the same `BUILD_*`, `CURRY_*` and build type). Seven rounds; each round ran the old build and then the new one, each in a fresh process with `--clear-cache`, on the same `tests/bench_ci.scm` (the file is the same at both commits). Each value is already the median of the file's own runs; the table gives the median of the seven, in ms.

The r7rs-benchmarks suite was running on another core at the same time, so the absolute times may be a little high. Both builds ran under the same load, one after the other, so the comparison between them holds.

| Benchmark | Before | After | Change | Ranges of the seven runs |
|---|---|---|---|---|
| fib(25) | 5.93 | 5.91 | −0.3% | overlap |
| tak(18,12,6) | 1.61 | 1.56 | −2.7% | 1.595–1.611 against 1.517–1.576: no overlap |
| count-down(3M) | 19.23 | 18.31 | −4.8% | 19.22–19.45 against 18.26–18.68: no overlap |
| flonum-loop(1M) | 59.41 | 58.65 | −1.3% | overlap |
| cont-capture(200k) | 162.31 | 161.77 | −0.3% | overlap |
| alloc-churn(1M) | 16.90 | 16.47 | −2.6% | 16.77–17.46 against 15.98–16.53: no overlap |
| list-build-walk(500k) | 18.57 | 16.58 | −10.7% | 14.2–20.9 on both sides: too noisy to say |

Nothing is slower. `count-down`, `tak` and `alloc-churn` are faster beyond the noise (no run of the new build was as slow as the fastest run of the old), although `count-down` and `tak` make no closures; a likely reason is that the `OP_CLOSE_UP` instructions and the open-upvalue list are gone from every frame, but that was not measured separately. `bench_ci` has no benchmark that makes closures over captured variables, so it cannot show the gain this change is for (`graphs` above).

**Allocation counters, measured 2026-12-22.** The counters of 7.1 rewritten for flat closures (`BcClosure` with its `GC_size`, captures from the frame and from the enclosing closure, and each `OP_FIX_FREE` run), applied to 918f7d00 in a separate build with the same CMake options and not committed. Same setup as 7.1: each benchmark run once as the harness builds it, with its `.input` file; all 57 gave the expected result. The 7.1 table's "MB" are MiB (2²⁰ bytes): the benchmarks that make no closures (`sboyer`, `nboyer`, `gcbench`) come out the same to 0.1% only in that unit.

**Result: allocation fell by exactly the `Upvalue` share.** All 57 together allocate 24.1% less, the `Upvalue` share in 7.1. For each benchmark that allocates 100 MiB or more, the fall equals its own `Upvalue` share to within 0.4 points (`graphs` −61.7%, `lattice` −53.0%, `cpstak` −51.4%). The ones that allocate about 2 MiB, nearly all of it start-up (`fib`, `tak`, `ack`, `cat`, `wc` and others), fall 10–16%: start-up allocates less too, since the core library's own closures no longer make `Upvalue` objects. The number of closures made is the same in every benchmark, give or take one or two at start-up. Below, the 21 benchmarks where `Upvalue` was 10% or more, then controls:

| Benchmark | Allocated before (MiB) | After (MiB) | Change | Closures % after | Captures per closure | `OP_FIX_FREE` run |
|---|---|---|---|---|---|---|
| graphs | 88,206 | 33,757 | −61.7% | 85.7 | 4.52 | 134,493,103 |
| lattice | 38,201 | 17,958 | −53.0% | 93.3 | 2.85 | 202,463,402 |
| cpstak | 108,833 | 52,862 | −51.4% | 100.0 | 5.00 | 2 |
| earley | 18,731 | 9,944 | −46.9% | 53.2 | 9.51 | 43,525,454 |
| puzzle | 6,327 | 3,389 | −46.4% | 54.6 | 2.69 | 2 |
| quicksort | 13,195 | 7,076 | −46.4% | 64.8 | 5.00 | 50,120,001 |
| conform | 18,562 | 10,167 | −45.2% | 63.3 | 1.84 | 81,149,001 |
| maze | 4,559 | 2,658 | −41.7% | 50.9 | 2.06 | 19,040,001 |
| matrix | 27,815 | 16,803 | −39.6% | 60.6 | 4.51 | 73,912,501 |
| compiler | 8,562 | 5,340 | −37.6% | 44.5 | 2.70 | 27,053,009 |
| peval | 19,061 | 12,374 | −35.1% | 44.1 | 2.02 | 58,984,001 |
| sum | 112 | 84 | −24.9% | 54.4 | 0.75 | 200,001 |
| pnpoly | 12,468 | 9,538 | −23.5% | 15.0 | 3.56 | 12,000,001 |
| parsing | 2,249 | 1,747 | −22.3% | 47.9 | 4.00 | 11,262,502 |
| scheme | 7,419 | 5,814 | −21.6% | 32.0 | 1.99 | 18,800,001 |
| simplex | 16,283 | 13,170 | −19.1% | 36.3 | 5.41 | 4,000,001 |
| slatex | 2,377 | 1,968 | −17.2% | 14.7 | 2.05 | 3,912,060 |
| mazefun | 9,322 | 7,908 | −15.2% | 12.3 | 1.95 | 8,030,001 |
| browse | 14,561 | 12,656 | −13.1% | 10.2 | 1.96 | 1,206,101 |
| mperm | 19,820 | 17,315 | −12.6% | 25.1 | 2.81 | 149 |
| deriv | 39,827 | 35,250 | −11.5% | 15.6 | 1.00 | 40,000,001 |
| fib | 2 | 2 | −16.0% | 0.2 | 0.32 | 1 |
| tak | 2 | 2 | −15.4% | 0.2 | 0.32 | 1 |
| gcbench | 4,338 | 4,337 | −0.0% | 0.0 | 1.53 | 3 |
| sboyer | 826 | 825 | −0.1% | 0.0 | 0.92 | 46 |
| triangl | 399 | 399 | −0.0% | 92.9 | 0.00 | 1 |

`OP_FIX_FREE` is common at run time: hundreds of millions in `lattice` and `graphs`, one per closure in `earley` and `quicksort`. Not explained: `earley`'s captures per closure went from 6.05 (7.1) to 9.51 while its closure bytes stayed the same; the old and new counters may count captures differently, but that was not checked.

**The whole suite, measured 2026-12-22.** 918f7d00, Release with `BUILD_LLVM=ON` and `BUILD_FFI=ON`, the harness's normal single run of each of the 57 benchmarks, divided by the Chez times of the architecture note (section 2). All gave the expected result. The geometric mean is **11.9× Chez**, against 12.1× in the architecture note. Run again from the internal disk on 2026-12-25, at main 1ed20143, it is **11.2×** (#941).

*Corrected 2026-12-29 (#941).* This paragraph first gave 8.37×, and the next one explained a fall from 12.1× to 8.37× by other merges. That fall did not happen: 8.37× is what the same results give divided by the `results.Chez` file that ships with r7rs-benchmarks, which was measured with Chez 10.3.0 on another (Linux) machine. That file must not be used for ratios on this machine. The `slatex` ratio and the 3.3 s Chez time below came from the same file, and are corrected too. The five-benchmark table above is not affected.

The whole suite moved little between 2026-12-20 and 2026-12-22. Against the curry column of the architecture note (b6132952), `fib`, `tak` and `ack`, which make almost no closures, are 1–4% faster. The gain from flat closures alone is the five-benchmark table above.

Three benchmarks look slower, and the cause is the disk, not curry: `slatex` (1.8× → 6.2×), `tail` and `cat` write files under the suite's directory, which here is on a USB disk. The same `slatex` binary took 55.8 s writing there and 14.5 s writing to the internal disk, with the same CPU time. The suite should be run from the internal disk. Even there `slatex` spends 8 s in the kernel, where Chez takes 7.46 s for the whole run; unbuffered file output would explain it, but that was not checked.

While the suite ran, `bench_ci` and the allocation counters ran on other cores; the timings above may be a little high for that reason.

## 8. Order of work (separate PRs, each with the matrix)

1. **The cache format number** (6.3). It already exists; this step is only to raise it in the switch PR (step 4), and, if Scáth wants it, to make a forgotten raise impossible.
2. **Close gaps G1 to G4**, still with `Upvalue`. Tests first. Turn the G1 fallback into an abort in Debug builds and run everything.
3. **Measure** (section 7). Done 2026-12-22: section 7.1.
4. **The switch:**
   - flat layout;
   - `OP_CLOSURE` copies values;
   - `OP_FIX_FREE` and the new box reason;
   - remove `Upvalue`, `OP_CLOSE_UP` and the 26 close calls;
   - bytecode JIT, debugger and introspection.

   This is one PR, because the two representations cannot live side by side. It gets an independent code review and security review. **Done 2026-12-22 (section 10).**
5. **Remove** the snapshot code in `actors.c`, `future.c` and `env.c`, and the comments that describe the old protocol. **Done in the same PR**: once closures were flat, the snapshot function only returned its argument.

## 9. Questions for Scáth

1. In section 5 G1, if the box pass gives up, should that be a compile error that names the form, or should we keep the form uncompiled? An error is simpler and honest. Today the fallback quietly gives the semantics from before #448. **Decided 2026-12-22 (Scáth): a compile error that names the form.**
2. Should step 1 (the cache format number) go ahead now, on its own? **Scáth: yes (2026-12-22).** The number turned out to exist already (correction in 6.3).
3. Section 6.2's breaking-change candidates. **Decided 2026-12-22 (Scáth): remove both.** They are removed in the same PR, with a changelog entry marked breaking.
   - `CurryVMState.open_upvalues` in `include/curry.h`: still there, now always NULL. Removing it changes the struct an embedding program allocates. For: one dead field fewer. Against: a program built against the old header must be recompiled.
   - `T_UPVALUE` (54) in `src/object.h` and its type name `upvalue`: still defined, never made. For removing: one type fewer. Against: none known; an out-of-tree C module that names it would no longer compile.

## 10. What was done (2026-12-22)

**Step 4, the switch.** `BcClosure.free_vals[]` holds the captured values; `OP_CLOSURE` copies them and `OP_LOAD_UP` is one load. Removed: `Upvalue`, the open-upvalue list, `vm_close_upvalues` and its call sites, `OP_STORE_UP`, `OP_CLOSE_UP` (opcodes renumbered, `.scc` v18), the `.scc` verifier's tracking of open upvalues, and the open-upvalue field of the saved exception state. The JIT reads `free_vals` directly.

**Section 4, as built.** Body defines, `letrec` bindings and a named let's loop name hold a placeholder until their store (`Local::pending_init`). Every `OP_CLOSURE` goes through `emit_closure`, which records each capture of such a local (`FreeFix`), and every first store through `emit_init_store`. There, `OP_FIX_FREE target index slot` is emitted when the closure was stored into a local of the group right after it was made, and the target surely still holds it, not yet run: no jump or handler lands between the `OP_CLOSURE` and the fixed local's store, and after the target's store only inert instructions run (stores, closures, boxes, constants; no call, no jump) and none touches the target slot. Otherwise the local gets a box (`BOX_UNINIT`, a new reason in the box plan).

The first version allowed two cases that the independent review found: an `if` whose other branch left a different closure in the target, and a `set!` of the target before the fix-up. Both wrote into an unrelated closure; both are now tests. The second review found the checks quadratic per store (n⁴ compile time for n mutually recursive defines); they are now incremental (`Chunk.max_label`, `fix_scan`). A third review found nothing.

Across the 718 files of the G1 survey: 17,960 fix-ups and no box for the new reason. In real code, a closure that captures a placeholder is always one that can be fixed up.

**Other changes.** The IR self-checks compile through the box pass (`compiler_compile_boxed`), as every compile now must. A `set!` of a captured variable without its box can only occur in a pass whose code is thrown away; for a local that cannot have a box it is a compile error.

**Tests.** `tests/flat_closure_letrec_tests.scm` (28 checks: the cases of section 6.1 and the review's programs), also with `CURRY_JIT=force`.

**Found on the way.** #866: a `case-lambda` clause that calls a later body define raises "variable used before its definition" (on `main` too).
