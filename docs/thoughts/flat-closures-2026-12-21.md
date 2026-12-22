# Flat closures (2026-12-21)

Status: design note, 2026-12-21. **No code has changed.** The questions in section 9 were answered on 2026-12-22 (see there). Facts were checked against `main` at c54b7933.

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

**Sizes on a 64-bit machine** (Boehm rounds small objects up to a multiple of 16 bytes):

| Object | Fields | Bytes | Boehm size |
|---|---|---|---|
| `BcClosure` with n captures | header 16, chunk 8, count 4 + 4 padding, `jit_val` 8, 8n | 40 + 8n | 48 for n = 1, 64 for n = 2 or 3 |
| `Upvalue` | header 16, location 8, closed 8, next 8 | 40 | 48 |

A closure over two locals of the running frame that no other closure has captured yet costs 64 + 2 × 48 = **160 bytes in three objects**. As a flat closure it would cost **64 bytes in one object**. Sibling closures over the same variables share their `Upvalue` objects, so the saving per closure is smaller when many closures capture the same frame. Section 7 says how to measure it.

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

**Before writing the change**, add a temporary counter of bytes allocated as `BcClosure` and as `Upvalue`, and run it over r7rs-benchmarks. If `Upvalue` is a small share, most of the gain has to come from the single load in `OP_LOAD_UP` and from the simplification, and the case for the change is weaker. I expect a large share on `graphs`, `cpstak`, `lattice`, `conform` and `peval`, but I have not measured it.

**After**, run the whole suite and the five benchmarks above, best of several runs, with identical CMake options. Also run `bench_ci`.

## 8. Order of work (separate PRs, each with the matrix)

1. **The cache format number** (6.3). It already exists; this step is only to raise it in the switch PR (step 4), and, if Scáth wants it, to make a forgotten raise impossible.
2. **Close gaps G1 to G4**, still with `Upvalue`. Tests first. Turn the G1 fallback into an abort in Debug builds and run everything. Done 2026-12-22: section 5.1.
3. **Measure** (section 7).
4. **The switch:**
   - flat layout;
   - `OP_CLOSURE` copies values;
   - `OP_FIX_FREE` and the new box reason;
   - remove `Upvalue`, `OP_CLOSE_UP` and the 26 close calls;
   - bytecode JIT, debugger and introspection.

   This is one PR, because the two representations cannot live side by side. It gets an independent code review and security review.
5. **Remove** the snapshot code in `actors.c`, `future.c` and `env.c`, and the comments that describe the old protocol.

## 9. Questions for Scáth

1. In section 5 G1, if the box pass gives up, should that be a compile error that names the form, or should we keep the form uncompiled? An error is simpler and honest. Today the fallback quietly gives the semantics from before #448. **Decided 2026-12-22 (Scáth): a compile error that names the form.**
2. Should step 1 (the cache format number) go ahead now, on its own? **Scáth: yes (2026-12-22).** The number turned out to exist already (correction in 6.3).
