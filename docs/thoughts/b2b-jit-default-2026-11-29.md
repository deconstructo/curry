# Phase B2b: the bytecode JIT as the default (measurements and plan)

Status: measurements done 2026-11-29; plan proposed, one decision open. No code has changed.

**Update 2026-12-19: the default switch (step 4) is already in the code.** `g_jit_bytecode = true` in `src/runtime.c`, and `(jit-backend)` returns `bytecode` with no environment variable set. The text below that calls the source backend "the default" describes the situation when it was written. Still open: step 5 (what to do with `codegen.cpp`) and the call-path cost described in `full-continuations-design-2026-12-19.md`.

Companion to `jit-bytecode-translator-plan-2026-11-15.md` (phases 0 and 1 are on `main`; phases 2 to 4 are not) and `eval-elimination-b2-2026-11-29.md` (B2a, finished: the tree-walker is gone).

**Update 2026-12-19, step 5 decided: option C.** The automatic source path (`CURRY_JIT_BACKEND=source`, source tiering, `JR_NO_SOURCE`, `JR_UPVALUES`, `JR_LIBRARY_ENV`, `JR_LOCAL_MACRO`) is removed. `codegen.cpp` stays for `curry-jit-eval` and `curry_emit_llvm`.

**Update 2026-12-20: step 5 went further than option C.** `codegen.cpp` is deleted too (PR #816). `curry-jit-eval` runs through the bytecode compiler, `curry-jit-call` compiles a bytecode closure and calls it, and `curry_emit_llvm` had no caller and is gone.

## What the earlier notes assumed

The B2 note said B2b would "make the bytecode JIT the default and delete `src/llvm/codegen.cpp`". That conflicts with decision 1 of the translator plan (2026-11-15): **`codegen.cpp` is kept**, because `curry-jit-eval`, `curry-jit-call` and `curry_emit_llvm` (ahead-of-time `.ll`/`.bc` output) use it, and the source backend stays selectable with `CURRY_JIT_BACKEND=source`. So switching the default and deleting `codegen.cpp` are two different things. Only the first is planned.

## Measurements (Release, Apple Silicon, best of 3, `tests/bench_ci.scm`, ms)

| Benchmark | JIT off | source (default) | bytecode | bytecode vs source |
|---|---|---|---|---|
| fib(25) | 13.1 | **6.3** | 10.9 | 1.7x slower |
| tak(18,12,6) | 3.4 | **2.2** | 2.6 | 1.2x slower |
| count-down(3M) | 114.3 | 114.1 | **63.8** | 1.8x faster |
| flonum-loop(1M) | 244.8 | 243.1 | **202.4** | 1.2x faster |
| alloc-churn(1M) | 73.3 | 73.9 | **49.8** | 1.5x faster |
| list-build-walk(500k) | 53.5 | 52.8 | **34.3** | 1.5x faster |
| cont-capture(200k) | 193.4 | 193.3 | 190.2 | same |

Reading: the source backend only helps the two recursive benchmarks (it has direct self-calls); it does nothing for loops, allocation or lists, because those closures capture variables or run in library code, which it refuses. The bytecode backend helps everything except deep recursion, where it still calls through the generic call helper (phase 2 and 3 of the plan: inline fast paths, direct self-calls, register promotion).

## Coverage (`CURRY_JIT=force`, `r7rs_tests.scm`, 721 chunks)

| Backend | Compiled | Refused | Why |
|---|---|---|---|
| source | 313 | 408 | 360 capture variables (#291), 20 inside `define-library`, 8 no saved source, 20 generator refused |
| bytecode | 354 | 367 | all 367: an opcode the translator does not support yet: `PUSH_HANDLER` 165, `RAISE` 154, `VALUES` 31, `TAIL_CALL_WITH_VALUES` 12, `CALL_CC` 4 |

The bytecode backend already compiles more than the source backend, so switching the default does not lose coverage. Everything it refuses is exception, multiple-value or `call/cc` code, which the interpreter keeps running correctly.

## Phase 2 first result (inline fast paths, same day)

Fixnum `+ - = < <= > >=` and `car cdr null? pair?` are now machine code in the translator, with the interpreter's helper as the slow path (non-fixnum operand, overflow, non-pair). Guard: the existing one-way taint flag (a redefined watched name stops all compiled code from being entered); chunks with their own target environment get no inline code. `car cdr null? pair? cons` were added to the watched names. Same benchmarks, ms:

| Benchmark | source | bytecode before | bytecode now |
|---|---|---|---|
| fib(25) | 6.3 | 10.9 | 6.8 |
| tak(18,12,6) | 2.3 | 2.6 | **1.7** |
| count-down(3M) | 120 | 63.8 | **19.1** |
| flonum-loop(1M) | 250 | 202 | **182** |
| alloc-churn(1M) | 78 | 49.8 | **35.0** |
| list-build-walk(500k) | 57 | 34.3 | **16.7** |
| cont-capture(200k) | 198 | 190 | 186 |

**Known limit (from the review):** taint stops compiled code from being *entered* again, but a native frame already running keeps using the built-in `+`/`car`/... if one of them is redefined while that frame is live (a self-tail loop, or a function that calls `g` and then does `(+ 1 2)`, where `g` redefines `+`). The source backend has the same limit; the old helper path re-read the global on every operation. A redefinition of a core primitive from inside running compiled code is not expected in practice.

`fib` is within the 10% gate; every other row is faster than the source backend. Step 1 of the plan is met without a direct self-call.

## Plan

1. **Phase 2: inline fast paths** (fixnum arithmetic and comparison, pair and vector access, direct global slot loads) and a **direct self-call** for a closure calling itself by its global name. Gate: `fib` and `tak` within 10% of the source backend. Measured with `bench_ci.scm`, best of 5.
2. **Phase 3: register promotion**, only if step 1 does not reach the gate.
3. **Opcodes, each optional and separate:** `VALUES` and `TAIL_CALL_WITH_VALUES` (helper calls, small), `RAISE` (a helper that calls `scm_raise_val`, small), `PUSH_HANDLER` and `CALL_CC` (these need a `setjmp` in the compiled frame or a nested `vm_run`; larger; B1's control records make the handler side simpler). Until done these chunks stay interpreted.
4. **Phase 4: switch the default** to bytecode. `CURRY_JIT_BACKEND=source` stays. Run the whole suite in default, `CURRY_JIT=force` and both backends (already registered as `jit_force_*` and `jit_bc_force_*`), Debug and Release, Linux CI.
5. **Decision 1 revisited (open question below):** whether to delete `codegen.cpp` and the entry points that need it.

## Decision for you

What to do about `codegen.cpp` (2055 lines) and its users `curry-jit-eval`, `curry-jit-call`, `curry_emit_llvm`:

- **A. Keep it (decision 1 stands).** The default switches; `codegen.cpp` stays for those entry points and for `CURRY_JIT_BACKEND=source`. Bugs in it still need fixing (nine disagreements with the compiler are listed in the translator plan).
- **B. Move the entry points onto the translator, then delete `codegen.cpp`.** `curry-jit-eval`/`curry-jit-call` would compile through the bytecode compiler and translator; `curry_emit_llvm` (AOT `.ll`/`.bc`) would emit from bytecode. One execution path, 2055 fewer lines, but a breaking change for `curry_emit_llvm` output and for `curry-jit-*` semantics (they take source forms today), and AOT output from bytecode has no design yet.
- **C. Delete only the automatic source JIT; keep `codegen.cpp` for the explicit entry points.** Removes the second default path and `CURRY_JIT_BACKEND=source` but not the file.

Recommendation: A now (steps 1 to 4 do not depend on the answer), decide B or C after step 4 with a week of the new default behind it.
