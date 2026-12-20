# Archive

Design notes and plans that are finished, superseded or kept only as history. They are not maintained. Each entry says why it is here and where the current information is. The files were moved with `git mv`, so `git log --follow` shows their history.

| File | Archived | Why | Current information |
|---|---|---|---|
| `gc-moving-design.md` | 2026-12-19 | The design for the moving and generational collector. It marks itself historical: the generational backend was removed in v1.27.0 | `docs/reference/gc.md`; the reasons for removal are in `generational-gc-removal.md` here |
| `generational-gc-removal.md` | 2026-12-19 | Why the generational collector was removed. Its plan is done (v1.27.0). Kept because it records the reasoning, which `gc.md` and `docs/roadmap.md` link to | `docs/reference/gc.md` |
| `eval-elimination-migration-plan-2026-08-19.md` | 2026-12-19 | The August plan to remove the tree-walking evaluator. The evaluator is gone, and the November note replaced its status table | `docs/archive/eval-elimination-b2-2026-11-29.md`, `docs/reference/architecture.md` |
| `tier2-6-llvm-ir-retargeting-plan-2026-08-25.md` | 2026-12-19 | A plan to point the source JIT (`src/llvm/codegen.cpp`) at the compiler's IR. The bytecode JIT replaced that approach | `docs/archive/jit-bytecode-translator-plan-2026-11-15.md`, `docs/reference/llvm-jit.md` |
| `curry-parallelism-design.md` | 2026-12-19 | Early (June 2026) notes on parallelism through actors. The shipped design is the work-stealing pool | `docs/reference/concurrency.md`, `docs/reference/architecture.md` |
| `performance-chez-kaappi.md` | 2026-12-20 | The July performance plan from Chez and Kaappi (tiers 0-4) and the record of its tier 1 and 2 work. Replaced as the plan by the architecture direction note, which starts from measurements against Chez, Gambit, Racket and Chicken | `docs/thoughts/architecture-direction-2026-12-20.md`, `docs/reference/compiler-ir.md` |
| `performance-profile-2026-12.md` | 2026-12-20 | The December profile of the VM and its experiments. The architecture direction note has newer measurements | `docs/thoughts/architecture-direction-2026-12-20.md` |
| `performance-profile-2026-12-experiments.patch` | 2026-12-20 | The experiments that go with `performance-profile-2026-12.md` | `docs/thoughts/architecture-direction-2026-12-20.md` |
| `architecture-review-2026-07-23.md` | 2026-12-20 | The July architecture review. The architecture direction note is the current review | `docs/thoughts/architecture-direction-2026-12-20.md` |
| `full-continuations-design-2026-12-19.md` | 2026-12-20 | The full-continuations design. Steps 0-6 are done (#813 to #836); the open gap (exception handlers) has its own note | `docs/reference/core-library-plan.md`, `docs/thoughts/handlers-and-continuations-2026-12-20.md` |
| `jit-bytecode-translator-plan-2026-11-15.md` | 2026-12-20 | The plan for the bytecode-to-LLVM JIT. Done: it is the only JIT. The architecture direction note proposes compiling from the IR instead | `docs/reference/llvm-jit.md`, `docs/thoughts/architecture-direction-2026-12-20.md` |
| `b2b-jit-default-2026-11-29.md` | 2026-12-20 | Making the bytecode JIT the default. Done | `docs/reference/llvm-jit.md` |
| `eval-elimination-b2-2026-11-29.md` | 2026-12-20 | Removing the tree-walking evaluator. Done: the compiler and VM are the only evaluator | `docs/reference/architecture.md` |
| `assignment-conversion-448-2026-11-29.md` | 2026-12-20 | Boxing assigned locals (#448). Done | `docs/reference/compiler-ir.md` |
| `exception-model-design.md` | 2026-12-20 | The exception and escape contract (phase B1). Its tests are `tests/exception_model_tests.scm`; how handlers change next is open | `docs/thoughts/handlers-and-continuations-2026-12-20.md`, `docs/thoughts/architecture-direction-2026-12-20.md` |

## Reviewed and kept in place

These were considered for the archive and kept: `docs/roadmap.md` and `docs/thoughts/maturity-roadmap.md` (still the planning documents, and `.claude/commands/release.md` links to the roadmap), `docs/thoughts/core-library-and-ffi-audit-2026-12-19.md` (the list of C functions that call back into Scheme, which step 3 of the architecture direction works through), `docs/thoughts/concurrency-continuations-b3-2026-11-30.md` and `docs/thoughts/module-systems.md` (open questions that the architecture direction depends on), and every plan and design note for work that has not been done (packages, profiling, introspection, concurrency, set theory, theorem prover, objects, fibres).
