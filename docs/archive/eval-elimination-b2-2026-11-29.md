# Phase B2: finish eval elimination (design note)

Status: decided 2026-11-29 (decisions 1A, 2A, 3A below, taken from the recommendations). No code has changed. Replaces the status table in `../archive/eval-elimination-migration-plan-2026-08-19.md`, which is out of date; that note stays as the background. Facts below come from an audit of `main` after B1 (file and line numbers are from that audit).

## What is left

`eval()` (src/eval.c, about 1300 lines of dispatch) is still called from these places:

| Caller | What it is | Needs |
|---|---|---|
| `scm_load` (runtime.c:1416) | `(load)` and `-l`, per form | compile and run each form |
| `load_scheme_module` (modules.c:234) | loads `.scm` module files into `env_extend(GLOBAL_ENV)` | compile against that env (`vm_eval` with a target env already exists) |
| `prim_eval` (builtins.c:2822) | the R7RS `eval` procedure, any environment | compile and run on the fly |
| `tree-eval`, `%tree-eval-in-env` (builtins_curry.c:1133, 1151) | the tree-walker as a language feature; 14 test files use it | decision (below) |
| `OP_TREE_EVAL_CACHED` (vm.c:1707) | how compiled code runs `import`, `define-library`, `library` | a C path for those three forms |
| compiler emitters (compiler_classic.c:712, 2231) | `define-syntax` with a runtime-rebuilt transformer, `define-algebra` with a dynamic operator | route through the same C path or `vm_eval` |
| `eval_body` (runtime.c:1232), reached from `apply`/`apply_arr` | runs closures that have no bytecode chunk | none, once no tree-walked closure can be made |
| with-precision bootstrap (builtins.c:4505) | one macro defined at startup | `vm_eval` or direct C |

Already done: `define-library` bodies run on the VM (modules.c:644-650, `vm_eval` with `target_env`); every special form except `import`/`define-library`/`library` has compiler code; the JIT compile-failure fallback uses `vm_eval`.

What must stay from `eval.c`: `guard_in_place` and the guard helpers, `make_values_*`, the parameterize and assumptions helpers, `eval_call_cc` goes with `eval()`. Moving them to `runtime.c` is a file move, not a rewrite. (To confirm per function that no non-eval caller is missed.)

## Decisions for you

### 1. What happens to `tree-eval` (the tests' second evaluator)

Today 14 test files run one program as compiled code, through `tree-eval` and through `eval`, and require the same result (`exception_model`, `guard_reraise`, and others). That is how the exception model was kept honest.

- **A. Delete `tree-eval`; keep `eval`, which now compiles.** The differential tests compare compiled code with `eval` (compile-on-the-fly, same compiler, so a weaker check) and with fixed expected values. Smallest final system. Loses an independent second implementation as a test oracle.
- **B. Keep a small reference evaluator in the test suite only** (a Scheme-level or small C evaluator for the core forms, not in the shipped binary's hot path). Keeps the oracle. Costs a new component to maintain.
- **C. Keep `tree-eval` as a documented debug primitive** (the tree-walker stays as a second engine, `eval()` is not deleted). This ends B2 early: the goal "one execution path" is not reached.

Recommendation: A, with the differential tests rewritten to compare the three compiled modes (default, `CURRY_JIT=force`, bytecode JIT) plus fixed expected values. The exception model already has fixed expected values in every scenario, so it loses little.

### 2. How `import`, `define-library` and `library` run without `eval()`

`modules_import` and `modules_define_library` are the real implementations; `eval()` only calls them.
- **A. A new opcode `OP_IMPORT`/`OP_DEFINE_LIBRARY` that calls them with the quoted form** (replaces `OP_TREE_EVAL_CACHED`). Small, local.
- **B. The compiler calls them at compile time** (an `import` takes effect while the file is compiled, as in R6RS expand-time import). More correct for macros imported from a library, but changes when imports happen for code compiled before it runs.

Recommendation: A first. It keeps today's run-time behaviour; B can follow if a macro-import bug needs it.

### 3. Order against the JIT work

The source JIT (`src/llvm/codegen.cpp`, 2055 lines) is a second special-form dispatcher; the bytecode backend (`bcjit.cpp`) exists behind `CURRY_JIT_BACKEND=bytecode` (phases 0 and 1 landed; inline fast paths, register promotion and the default switch not done; `OP_PUSH_HANDLER` unsupported, so chunks with a guard are refused). Deleting `codegen.cpp` needs the bytecode backend to be the default and not slower.
- **A. Two parts.** B2a deletes the tree-walker (`eval()`, `eval_body`, `eval_call_cc`, `tree-eval`); B2b makes the bytecode JIT the default and deletes `codegen.cpp`.
- **B. One part.** Both at once.

Recommendation: A. B2a is correctness work with a test oracle; B2b is performance work with benchmarks. Mixing them hides which one broke a test.

## Decided

1. Delete `tree-eval`; `eval` compiles. 2. A new opcode calls `modules_import`/`modules_define_library`. 3. Two parts: B2a (this note) then B2b (bytecode JIT default, delete `codegen.cpp`, own note).

## Steps for B2a (each keeps the suite passing; Release and Debug; `CURRY_JIT=force`; review agent; CI)

1. **Tests first.** Collect what only `eval()` provides today: `eval` with a non-global environment, `(load)` of files with `define-syntax`, `import` inside `eval`, `define-library` from `eval`, module loading with `load_scheme_module`, the `define_library_stack_guard` test's real path. Record the results before any change.
2. **`scm_load` and `-l` on the VM.** Compile and run each top-level form (macro definitions must take effect for the next form, so one form at a time).
3. **`load_scheme_module` on `vm_eval` with the module's target env.** Check the `r6rs_tests` and `r7rs_tests` library cases.
4. **`import`/`define-library`/`library` through a C path** (decision 2), removing `OP_TREE_EVAL_CACHED`, the two compiler `tree-eval` emitters, and the with-precision bootstrap.
5. **Compiler syntax errors raise** (see "Found while doing the steps"), then **`prim_eval` compiles** and the compiled `define-syntax` runtime definition replaces the `%tree-eval-in-env` call. An environment argument other than the global one uses `vm_eval` with that env as target env. Measure the cost of repeated small `eval` calls (compile time per call) before and after.
6. **Remove the last tree-walked closures** (`eval_body` in `apply`/`apply_arr`): confirm nothing makes a tree-walked closure any more.
7. **Delete** `eval()`, `eval_call_cc`, the `tree-eval` primitives (decision 1), and move the surviving helpers to `runtime.c`. Update `CLAUDE.md` (the Evaluator section, test table rows).

## Found while doing the steps (2026-11-29)

- **Compiled `eval` must raise on a malformed form.** Switching `prim_eval` to `vm_eval` made 24 `r7rs_tests` fail: the compiler reports a syntax error with `fprintf(stderr, ...)` and emits `#<void>`, where the tree-walker raised (`(eval '(cond (else . 2)) ...)`, `(let ((x)) ...)`, `(when . 1)`, ...). The compiler's syntax errors must become raised conditions first. This is a new step, before `prim_eval` and the runtime `define-syntax` definition move to compiled code.
- **A bytecode syntax-case transformer used by tree-walked code expands wrongly** (`syntax_case_tests` "tree-walked use": `(swap! tmp y)` gave `(1 2)`). The compiled `define-syntax` runtime definition therefore stays on the tree-walker until `eval` itself is compiled; both go in the same step.
- Done instead in step 5: a `define-algebra` with a computed operator name no longer uses `tree-eval` (it works now when the name comes from a local variable too).

**Step 6 done (compiler syntax errors raise, `prim_eval` compiles).** The compiler now raises on a malformed special form: operands of any special form must be a proper list (one check in `compile()`), cond/case clauses, `do` result clause, `set!` name, `define-values` without expression, `quasiquote` without operand, lambda body (also in `ir_lower`); the eight places that printed `compiler: ...` to stderr and carried on now raise. `eval` calls `vm_eval`; the whole suite passes with it, including `syntax_case`'s tree-walked-use check. The compiled `define-syntax` runtime definition (replacing `%tree-eval-in-env`) is the next change.

## Risks

- **Environment semantics.** `eval` with an arbitrary env, internal defines in `load`ed files, and `define-syntax` inside bodies behave through env topology in the tree-walker; the VM uses `target_env` for libraries only. Step 1's tests are the guard; any difference is reported as a decision, not fixed silently.
- **Compile cost.** The tree-walker starts instantly; compiling each `eval` call costs more. A program that calls `eval` in a hot loop gets slower. Measure in step 5.
- **Error locations and messages.** Tree-walker errors carry no bytecode line information; compiled errors do. Tests that match error text must be checked.
- **Stack depth.** The tree-walker's own depth guard (`define_library_stack_guard`) disappears with it; the VM guard must cover the same cases.

## Not decided here

- B2b (bytecode JIT default, `codegen.cpp` deletion) gets its own note after B2a, with benchmark numbers.
- Whether the status-return work for C frames (B1 leftover) is needed before continuations; belongs to B3.
