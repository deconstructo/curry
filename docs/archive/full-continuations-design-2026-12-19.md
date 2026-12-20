# Full continuations: design

Status: design note, 2026-12-19. **No code has changed.** It records the decisions taken on 2026-12-19, the facts checked against `main` (052a907b), the design that follows, and what is still unverified. It answers questions Q2, Q3 and Q8 of `../thoughts/concurrency-continuations-b3-2026-11-30.md`. Questions Q1, Q4, Q5, Q6 and Q7 of that note (green threads, an `ExecContext`, scheduling, cancellation) are **not** decided here and are not started.

## 1. Decisions (Scáth, 2026-12-19)

1. **Multi-shot `call/cc`**, by copying VM frames (not one-shot first).
2. **Move `map`, `for-each`, `apply`, `vector-map` and `dynamic-wind` into the VM** (likely also `with-exception-handler`), so a continuation can be captured and re-entered from inside them. Other C primitives that call Scheme stay C frames and are barriers (section 5).
3. **`dynamic-wind` entry actions run again on re-entry**, as R7RS says.
4. **(Scáth, 2026-12-19, after the section 6 discussion.) `with-mutex` is converted and locks again on re-entry; `atomically` stays a barrier.** Option 2 of the three in section 6. Every other C primitive that puts a cleanup record on the wind list stays a barrier.

## 2. What exists today

- `call/cc` is `setjmp` in `prim_call_cc` (`src/builtins.c`). A `Continuation` holds a `jmp_buf`. Calling it ends in `longjmp` (`runtime.c`, `apply`). It works only while the capturing C frame is live; afterwards it raises `continuation-expired`.
- `guard` uses its own opcode, `OP_CALL_CC` (`vm.c`), which calls `scm_call_cc`.
- The VM keeps its state in memory it owns: `vm->stack`, `vm->frames` (`CallFrame`: closure, ip, slots, slot_count, has_callee_slot), `open_upvalues`, `handler_stack`. Control records (`CTL_HANDLER`, `CTL_WIND`, `CTL_ESCAPE`, `CTL_SKIP`) are in one thread-local stack since phase B1.
- C code calls Scheme through `apply()` / `apply_arr()`, which start a nested `vm_run()` on the C stack.

## 3. Facts checked

### 3.1 Captured variables

A variable that is both captured and assigned is boxed when it is bound (#448; `emit_load` and `emit_store` in `src/compiler.c`; opcodes `OP_BOX_LOCAL`, `OP_UNBOX`, `OP_BOX_SET` in the VM and in `bcjit.cpp`). So a captured slot is either never assigned or holds a box. Capture can close the open upvalues (they point into `vm->stack`) and then copy the stack by value.

**Not yet tested:** the case the #448 note lists as awkward, a variable captured before its internal `define` has run that is also assigned with `set!`. Closing its upvalue at capture would copy the unset value. The prototype must test this.

### 3.2 Calls from C into Scheme (measured)

A temporary counter in `apply_arr` (not committed; a scratch worktree, Debug build, LLVM on) ran over the 353 ctest tests. 17 tests failed or timed out because the counter slows every call; the table is therefore a lower bound on coverage and an upper bound on counts.

| Caller of `apply_arr` | Calls |
|---|---|
| `bcjit_call` (native code calling any procedure) | 31.4 M |
| `call_foreign` from `vm_run` (interpreter, non-bytecode callee) | 7.7 M |
| `prim_call_cc` | 0.8 M |
| `curry_jit_apply_arr` (source JIT) | 150 k |
| `stm_atomically` | 8.8 k |
| `sx_rule_try` (CAS rewrite rules) | 6.6 k |
| `walk_cond_handlers` | 3.5 k |
| `prim_for_each` | 3.0 k |
| `prim_map_seq` | 0.8 k |
| `condition_handler_bind`, `condition_with_restarts`, `stm_or_else`, `prim_call_with_precision`, `execute_item`, `actor_thread`, `prim_vector_map`, `prim_apply`, `prim_call_with_values`, `partial_fn_call`, `prim_D` | each under 600 |

Reading it:

- The counter counts every `apply_arr`, including calls to primitives that run no Scheme. The first two rows are mostly plumbing between the interpreter and native code.
- The suite barely reaches `map` and `for-each` through this path. Do not conclude from the counts that those two are the most important C frames.
- Procedures that never appeared (`sort`, `vector-for-each`, `string-for-each`, `assoc` with a comparison, hash-table walks) were not exercised by the suite or do not use `apply_arr`. They need a search of the source, listed in section 8.

### 3.3 Native code (LLVM builds)

There are two native backends.

- **Bytecode JIT** (`src/llvm/bcjit.cpp`, the default). One chunk becomes one function. It keeps each stack position k of the frame in `slots[k]` on the VM stack, pushes a real `CallFrame` (`bcjit_enter`), writes `vm->sp` before helper calls, and stores the offset of the next instruction in `frame->ip` (`mark_ip`) before every opcode that is not in `pure()`; the call opcodes are not. It refuses chunks with `PUSH_HANDLER`, `RAISE`, `VALUES`, `CALL_CC` and a few more.
- **Source JIT** (`src/llvm/codegen.cpp`, the older backend, selected only with `CURRY_JIT_BACKEND=source`; the bytecode backend has been the default since before this note, checked with `(jit-backend)`). It compiles from the saved source form, pushes no `CallFrame`, and refuses closures that capture variables.

Checked for the bytecode JIT:

- For `OP_CALL`, native code does `set_sp(h)`, so the callee and arguments are on the VM stack during the call, then writes the result into the callee's slot. For `OP_CALL_GLOBAL` there is no callee slot. Both match what `pop_frame` expects (`has_callee_slot`).
- **A frame that C or native code enters has a different layout from one the interpreter enters.** `bcjit_enter` copies the arguments on top of the stack, sets `has_callee_slot = false` ("never read: `bcjit_leave` pops this frame"), and leaves the caller's callee and arguments on the stack below. A nested `vm_run` from `apply_arr` has the same shape (it pushes the procedure and arguments again; `apply_arr` restores `sp` afterwards). If such a frame is resumed in the interpreter and returns, `pop_frame` leaves the caller's operands on the stack and pushes the result above them: the stack is `argc + 1` slots too high (`argc` for `OP_CALL_GLOBAL`).

**Not verified:** that the interpreter's own `frame->ip` at a call is the offset after the call instruction (the same value `mark_ip` stores); that LLVM never removes a store to `slots` that is live across a call (expected, because `slots` escapes into the `CallFrame`, but untested).

## 4. Design

### 4.1 Capture

`call/cc` becomes an operation of the VM, not of a C function. On capture:

1. Close all open upvalues from the bottom of the VM stack to `sp` (safe by 3.1, subject to its untested case).
2. Copy `vm->stack[0 .. sp)` and `vm->frames[0 .. frame_count)` to the heap (a new object type `T_CONTINUATION` with the frame array, the value array, `sp`, `frame_count`, and the control state below). A copy of every frame's `slots` pointer is stored as an offset from the stack base, not as a pointer.
3. Copy the control records that belong to the captured region: at least `CTL_WIND` and `CTL_HANDLER` records, and the `handler_stack` entries.
4. Capture is O(depth). A segmented, shared stack (as Chez does) is a later optimisation if a benchmark shows it matters; the contiguous reservation suits the copy first.

A frame that was entered from C or from native code (sections 3.3 and 4.3) is copied as it is, together with its mark.

### 4.2 Re-entry

Calling a continuation object:

1. Run the `dynamic-wind` unwinding and rewinding (section 6): `after` thunks of the winds the current computation leaves, then `before` thunks of the winds the target is in.
2. Replace the VM stack and frames with the copy. Re-create open upvalues only where the interpreter needs them (none: all were closed at capture, and the compiler's boxing makes sharing safe).
3. Set `g_jit_call_depth` to 0. After re-entry every frame runs in the interpreter, so no native frame exists.
4. Push the values passed to the continuation at the destination of the pending call of the top frame, and continue at its `ip`.

An escape (the target is below the current stack and the capture is still live) can keep using the cheap path of today (`CTL_ESCAPE` and `longjmp`) when the captured region is a single C-frame-compatible one. Whether to keep two mechanisms or use the copy for both is open (section 8).

### 4.3 Frames entered from C or native code

Add a field to `CallFrame` that says the frame was entered from C and records where its result has to land (the destination slot of the caller's call, or "return to C" for the outermost frame of a `vm_run`). `pop_frame` uses it:

- If the caller is a VM frame (the case after re-entry, where C frames are gone): remove the caller's pending operands and push the result at the destination.
- If the caller is C (the normal first execution): return from `vm_run` or the native function as today.

At capture, each such frame keeps its mark. The destination of a pending call is found from the call instruction at the caller's `ip` (`OP_CALL`: argc is operand a; `OP_CALL_GLOBAL`: operand b), the same decoding the verifier in `scc.c` already does for stack effects.

### 4.4 Native code

- **Bytecode JIT: transparent.** Its frames are ordinary `CallFrame`s whose state is in memory, so a continuation copies them like interpreter frames and re-entry resumes them in the interpreter (rules 4.2 and 4.3). The first, normal return still goes through the native function. This keeps the behaviour the same whether or not the function was compiled; a generator must not work cold and fail once it is hot.
- **Source JIT: barrier.** It has no `CallFrame`. A continuation captured while a source-JIT frame is live can be escaped to but not re-entered; re-entry raises `continuation-not-reentrant` and names the frame. The source backend is used only by `curry-jit-eval`, `curry-jit-call`, AOT output and an explicit `CURRY_JIT_BACKEND=source`. Automatic compilation never produces source-backend frames, so the barrier affects only those explicit uses, and behaviour of ordinary code does not depend on call count.
- The existing refusal of `CALL_CC` in the bytecode JIT stays (a chunk that captures runs in the interpreter), but it is not sufficient on its own: a JIT-compiled caller of that chunk is a native frame under the capture. That is why the transparency rule above is needed.

### 4.5 C frames that are not converted

Today's mechanism stays for any C primitive that calls Scheme and is not converted: a continuation may escape out through it, but **re-entering a continuation captured under it raises `continuation-not-reentrant`**, naming the primitive. Transparent C frames (call plumbing that holds no Scheme state) are `bcjit_call`, `apply_arr`, `jit_invoke`, `call_foreign` and a nested `vm_run`. A barrier is any other frame with `apply`/`apply_arr` in its own body.

Each C frame must be classified by hand. `SCM_PROTECT` (about 250 sites) and `apply(` (64 sites in the March count of the B3 note) are the starting points.

### 4.6 Converting the higher-order procedures

`map`, `for-each`, `vector-map`, `apply` and `dynamic-wind` become code that runs inside the VM loop, either bytecode from a prelude written in Scheme or new opcodes. The choice is open (section 8). They must keep today's behaviour: argument checking and error messages, `map` over several lists, proper tail calls for `apply`, the parallel `map` path (which runs on pool threads and is not affected by continuations), and the way `with-exception-handler` makes `map` run sequentially. `with-exception-handler` is added if the handler record can be a VM record (`CTL_HANDLER`) without a C frame.

## 5. Barriers: C entry points seen in the test run

`stm_atomically`, `stm_or_else`, `sx_rule_try` (CAS simplifier), `walk_cond_handlers`, `condition_handler_bind`, `condition_with_restarts`, `prim_call_with_precision`, `execute_item` and `actor_thread` (the pool and actors; separate OS threads, never re-entered), `prim_call_with_values`, `partial_fn_call`, `prim_D`. The ones a user might reasonably yield out of (`with-mutex`, `call-with-output-string`, `with-output-to-string`, `call-with-port`, the `with-*-file` family, `sort`) need a source search; they did not all appear in the run.

## 6. `dynamic-wind`, `with-mutex`, `atomically`

Rule taken: on re-entry, the common prefix of the current and target wind lists is kept, the `after` thunks of the rest of the current list run innermost first, then the `before` thunks of the rest of the target list run outermost first (the R7RS rule).

**Decision (Scáth, 2026-12-19): option 2.** `with-mutex` is converted and locks again on re-entry. `atomically` stays a barrier. The other options were: both stay barriers (my recommendation), or both converted.

### How `with-mutex` is built today (checked 2026-12-19)

`modules/sync/sync.c`, `fn_with_mutex`: lock a mutex made with `pthread_mutex_init(m, NULL)` (a default, non-recursive mutex), then `call_with_cleanup`, which calls `wind_push_cleanup(unlock_mutex_cleanup, m)`, applies the thunk with `curry_apply` (a nested `vm_run` on the C stack) and pops the record. That is a C frame and a C cleanup record, so today it is a barrier on both counts.

### What converting means

- `with-mutex` becomes ordinary VM code over the converted `dynamic-wind`: `(dynamic-wind (lambda () (mutex-lock! m)) thunk (lambda () (mutex-unlock! m)))`, defined in Scheme (a library that re-exports `(curry sync)` with this definition, or the prelude; which one is open, and a `define-library` body sees only what it imports). Re-entry then locks again by the wind rule, with no special code.
- An exception or an escape still unlocks, as today. `raise-continuable` still runs its handler with the mutex held (`docs/reference/language.md`).
- It costs a closure and a `dynamic-wind` per call where there was one C call. `with-mutex` is on a hot path in `(curry websocket)` and `(curry ros)`; measure with identical CMake options before and after.
- `mutex-lock!` on a default mutex that this thread already holds is undefined behaviour in `pthread`. Re-entry from outside the extent locks a mutex the thread has released, so this does not arise from the wind rule alone. A program that re-enters while holding the same mutex through another route would deadlock; say so in the documentation.
- Locking again blocks if another thread holds the mutex. The data the lock protected can have changed while the computation was suspended. Both are inherent in the decision and belong in the documentation of `with-mutex`.

### What stays a barrier

- `atomically`: re-entry would start a new transaction in the middle of the old computation, with the earlier reads and writes lost or duplicated. It raises `continuation-not-reentrant`.
- Every other C primitive that calls `wind_push_cleanup` (the rest of `(curry sync)`: `with-read-lock`, `with-write-lock`, `once!`; `with-output-to-string` and the `with-*-file` family; `call-with-port`, and so on). The full list still needs the source search of section 8.
- A CTL record that cannot be re-entered (a C cleanup record) always makes the continuation escape-only, as before.

## 7. Other state

Per-thread state that is not in the VM or the control stack (the thread-local list in B3 section 2: `current_tx`, `current_cond_handler`, `current_restart_frame`, the C stack limits, the macro state, `load_dir_stack`, the MPFR precision, `current_actor`) is **not** captured. The first version states this in the documentation: a continuation restores the VM, the wind list and the handler records, not the MPFR precision or the current output port (R7RS parameters are covered by `vm->param_bindings` in the VM struct, which is copied, to be confirmed). A continuation captured on one thread cannot be invoked on another thread (raise an error naming both). Actors and pool workers stay as they are.

## 8. Open questions and unverified items

Before code:

1. Test the internal-`define` plus `set!` plus capture case (3.1).
2. Read the interpreter's `OP_CALL` for how `frame->ip` is saved at a call; compare with `mark_ip` (3.3).
3. Write a VM-only prototype: capture, copy, re-enter once and twice, with a native frame (`CURRY_JIT=force`, bytecode backend) under the capture; test the C-entered marker (4.3) with an `apply` from a primitive.
4. Search the source for the C primitives that call Scheme and classify each as transparent, converted or barrier (4.5). The `apply(` count of 64 is from the 2026-11-30 note and has not been repeated.

Decisions still needed:

A. **Source JIT frames.** Barrier (as in 4.4). Whether to delete `codegen.cpp` altogether (B2b step 5, options B and C of that note) is a separate decision; deleting it would remove this case.
B. **Wind conversions**: decided (section 6, option 2). Open detail: where the Scheme definition of `with-mutex` lives.
C. **One mechanism or two** for escapes (4.2).
D. **How the converted procedures are written** (4.6): Scheme prelude compiled at startup, or opcodes.
E. **The `.scc` format.** New opcodes need a version bump (v11 now; see `scc.c`).

## 9. Plan

Each step is its own pull request, as VM and compiler work goes through reviews.

1. Tests first: a `tests/continuations_*.scm` file with the cases that must work (generators, re-entry twice, `amb`, `dynamic-wind` order, re-entry from a native frame, the barrier errors). Register it in `tests/CMakeLists.txt` only when the change lands. Write the cases that must keep working today (escape, `guard`) as a regression set.
2. The `CallFrame` mark for C-entered frames and its use in `pop_frame` and `bcjit_enter`, with no change in behaviour (a refactor, benchmarked with identical CMake options).
3. The continuation object, capture and re-entry for VM-only frames, with barriers for everything else.
4. Native frames (bytecode JIT) under capture.
5. `dynamic-wind`, `map`, `for-each`, `vector-map`, `apply` in the VM. **Changed by section 10:** `dynamic-wind`, `with-mutex`, `map`, `for-each` and `vector-map` go to a Scheme core library; only `apply` and `call-with-values` need VM opcodes.
6. Documentation: `docs/reference/language.md` ("escape continuations only" and the R7RS deviations list), `docs/reference/vm.md`, `CHANGELOG.md`.

After each step: Debug and Release, LLVM on and off, `CURRY_JIT=force` in both backends, Linux CI, and an independent review (`/code-review`, `/security-review`). The copy is a place for off-by-one errors between `sp`, `frame_count` and the slot offsets.

## 9. Prototype results (2026-12-19)

Built on `feat/full-continuations`: `call/cc-full` (a separate name, so `call/cc` is untouched), `FullCont` in `src/vm.c`, `Continuation::full` in `src/object.h`, and `tests/full_continuations_tests.scm`.

**What works:** capture and re-entry any number of times, from a non-tail and a tail position, below several frames, with internal `define` and `set!`. A call through `map`, `for-each`, `apply` or `call-with-values` raises `continuation-expired` and names the limit. Plain Debug ctest passes (360/360).

**Finding 1: an assigned local needs a box when its function can be captured while it runs.** Copying the stack restores every unboxed slot, so `(set! n (+ n 1))` on an uncaptured local was undone by each re-entry. A loop that counts with such a variable then never ends. The prototype boxed every assigned local (the standard assignment conversion; Chez and Guile do the same). Measured on a function that does nothing but assign uncaptured locals, with identical Release+LLVM options: +52% with the JIT and +43% in the interpreter; `bench_ci` unchanged. **Decided 2026-12-20 (Scáth): box an assigned local when its function contains a call** (`chunk_has_call` in `chunk.c`, used by the box pass in `compiler.c`). Only a frame that is waiting for a call to return can be restored from a copy, so a function without a call keeps plain slots. Measured after the change: functions without a call are back to the old speed (227 ms JIT, about +2-3% in the interpreter); a function that assigns and calls still pays, +45% with the JIT and +22% in the interpreter on a body that is only `set!`. That cost is required for correct re-entry. `tests/box_conversion_tests.scm` checks both sides of the rule; `tests/bench_assigned_locals.scm` is the benchmark.

**Finding 2: a top-level continuation covers its own form only.** `(define r (+ 100 (call/cc-full ...)))` followed by `(k 1)` in a later form re-runs the rest of the `define` form and then returns from the form that called `k`. That matches how the REPL treats `call/cc` today. It is not R7RS's "the rest of the program", which a file loader cannot give. Say so in the user documentation.

**Not done yet** (each is a step of the plan in section 8): the C-entered frame mark; native (JIT) frames (the test skips itself under `CURRY_JIT=force`); wind lists and `dynamic-wind`; exception handlers (a different `handler_count` at the call is refused); moving `map`, `for-each`, `apply`, `vector-map` and `call-with-values` into the VM; making plain `call/cc` the full one.

## 10. A Scheme core library, as Chez does it (2026-12-19)

From memory of Chez, not checked against its source this session: Chez keeps only the capture and re-entry of the stack in its runtime, and writes the rest of the machinery in Scheme, compiled by its own compiler: `dynamic-wind` and the wind list, `map`, `for-each`, `vector-map`, the exception system, and generators and engines. A Scheme `map` is ordinary bytecode, so it puts no C frame between a capture and a re-entry. That makes "move `map` into the VM" a matter of writing `map` in Scheme, with no new opcodes.

| Piece | In Scheme? |
|---|---|
| Capture and re-enter frames | No: a small C primitive (`call/cc-full`), as now |
| Assignment conversion | No: the compiler (section 9, finding 1) |
| `dynamic-wind`, wind list, `with-mutex` | Yes |
| `map`, `for-each`, `vector-map` | Yes (measured below) |
| `apply`, `call-with-values`, `values` | Small VM opcodes |
| `with-exception-handler`, `guard`, `raise` | Possible (R7RS gives the model); the largest and riskiest piece; last |
| Generators, coroutines, `amb`, engines | Yes, as a library, with no VM work |

Curry has no Scheme boot layer today (no prelude or boot file found); `map`, `apply` and `dynamic-wind` are C primitives registered with `DEF`. The first step is a core library that loads before user code, is precompiled into the `.scc` cache, and is subject to the rule that a `define-library` body sees only what it imports.

### Measured cost of `map`, `for-each` and `vector-map` in Scheme

`tests/bench_map_in_scheme.scm`, Release build with LLVM, one binary, C builtin against a global Scheme definition (which compiles to the same bytecode as a library would). Times in ms; each row is repeated work (1000-element lists, 5000 repetitions unless stated). Each figure repeated within about 2% in two runs. Lower is better.

| Case | C, JIT | Scheme, JIT | C, interpreter | Scheme, interpreter |
|---|---|---|---|---|
| `map`, 1 list, `inc` closure | 700 | 420 | 700 | 562 |
| `map`, 1 list, lambda | 693 | 440 | 715 | 564 |
| `map`, 1 list, primitive (`abs`) | 626 | 313 | 620 | 494 |
| `map`, 2 lists (2000 reps) | 217 | 138 | 214 | 253 |
| `for-each`, 1 list | 357 | 213 | 350 | 309 |
| `vector-map` | 318 | 265 | 323 | 497 |
| `map` of 5 elements, 500k reps | 310 | 297 | 319 | 388 |
| `map` of 1M elements, 5 reps | 356 | 423 | 383 | 601 |

What this says:
- **With the JIT (the default), Scheme is faster or equal in 7 of 8 rows**, up to 2x for one list with a primitive. The C versions call each element through `apply_arr`, a nested `vm_run` per element; the Scheme loop is a direct call, which the JIT makes cheap.
- **In the interpreter, Scheme is 20–25% faster for `map` and `for-each` on one list, but slower for two lists (+18%), `vector-map` (+54%), short lists (+22%) and very long lists (+57%).** A build with LLVM off pays that. The `vector-map` loss is a candidate for a `vector-fill`-style opcode or a C helper that the Scheme code calls.
- **Very long lists lose in both modes (+19% with the JIT).** The Scheme version conses the result backwards and then reverses it, so it allocates twice. A version with a non-tail call (`(cons (f (car l)) (loop (cdr l)))`) allocates once but is bounded by the stack limit, and re-entry is the same either way. I did not try it.
- **The general case (3 or more lists, or `apply` per step) is much slower**: a first version with only the general path was 6–9x slower than C on two lists. Fast paths for one and two lists are required, and the three-list case should go through a helper.
- Not measured: a real library (a precompiled `.scc` load, a symbol lookup through a library import, rebinding checks), error paths, the cost of the extra frame in backtraces, and memory use.

### Impact on the plan

- Section 9 step 5 shrinks as noted there. `dynamic-wind` and `with-mutex` become Scheme definitions; the VM needs only the `apply` and `call-with-values` opcodes.
- Candidate behaviour changes to state to Scáth before any of this lands, not decide silently: error messages and backtraces from inside `map` (a Scheme frame appears unless hidden); the exact messages for `(map car 5)` and unequal list lengths; start-up time of the core library; and a user who redefines `map` must not break the library's own use of it (the cross-library `syntax-rules` rule in `CLAUDE.md`).
- Open: where the core library lives and how it is loaded and cached; whether the interpreter-only losses above are acceptable or need a helper for `vector-map`.

### Correction to the measurements above (same day)

C `map` and `reduce` run on the work pool for a single list of 8 or more elements (`map_par_threshold`, documented in `docs/reference/architecture.md`). The "C" columns above therefore mixed pool overhead and parallelism into a comparison with sequential Scheme, and the 2x figure was too high. Against the sequential `map/seq` (one run of `tests/bench_map_in_scheme.scm`, the earlier runs repeated within 2%):

| Case | C `map/seq`, JIT | Scheme, JIT | C `map/seq`, interp. | Scheme, interp. |
|---|---|---|---|---|
| 1 list, `inc` closure | 578 | 424 (-27%) | 580 | 562 (-3%) |
| 1 list, lambda | 587 | 451 (-23%) | 581 | 591 (+2%) |
| 1 list, primitive `abs` | 408 | 315 (-23%) | 389 | 485 (+25%) |
| 2 lists (C is sequential here too) | 221 | 137 (-38%) | 212 | 248 (+17%) |
| 5 elements | 303 | 298 (-2%) | 330 | 399 (+21%) |
| 1M elements | 525 | 521 (-1%) | 534 | 541 (+1%) |
| 1M elements, C `map` on the pool | 374 | | 387 | |

Conclusions that change: with the JIT, Scheme is 23-38% faster than sequential C, not 2x. In the interpreter it is level on closures and 17-25% slower on primitives, two lists and short lists. **The parallel `map` is a language feature a Scheme `map` would lose:** the pool is 40% faster on 1M elements, and more when the function is expensive. A Scheme `map` can keep it by calling a C pool primitive for a single list of 8 or more elements, as the C `map` does now. Then a continuation captured in a function called by that path is refused (workers have their own VMs), which is also true today.

**Candidate decision for Scáth (not taken):** (a) keep the pool path, so `map` over 8 or more elements stays parallel and re-entry through it is refused; (b) make `map` sequential and leave the parallel one to `map/par`, a breaking change that makes generators work through `map` on long lists. Option (a) keeps behaviour; (b) matches R7RS better and simplifies the library.
