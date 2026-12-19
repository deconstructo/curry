# Archive

Design notes and plans that are finished, superseded or kept only as history. They are not maintained. Each entry says why it is here and where the current information is. The files were moved with `git mv`, so `git log --follow` shows their history.

| File | Archived | Why | Current information |
|---|---|---|---|
| `gc-moving-design.md` | 2026-12-19 | The design for the moving and generational collector. It marks itself historical: the generational backend was removed in v1.27.0 | `docs/reference/gc.md`; the reasons for removal are in `generational-gc-removal.md` here |
| `generational-gc-removal.md` | 2026-12-19 | Why the generational collector was removed. Its plan is done (v1.27.0). Kept because it records the reasoning, which `gc.md` and `docs/roadmap.md` link to | `docs/reference/gc.md` |
| `eval-elimination-migration-plan-2026-08-19.md` | 2026-12-19 | The August plan to remove the tree-walking evaluator. The evaluator is gone, and the November note replaced its status table | `docs/thoughts/eval-elimination-b2-2026-11-29.md`, `docs/reference/architecture.md` |
| `tier2-6-llvm-ir-retargeting-plan-2026-08-25.md` | 2026-12-19 | A plan to point the source JIT (`src/llvm/codegen.cpp`) at the compiler's IR. The bytecode JIT replaced that approach | `docs/thoughts/jit-bytecode-translator-plan-2026-11-15.md`, `docs/reference/llvm-jit.md` |
| `curry-parallelism-design.md` | 2026-12-19 | Early (June 2026) notes on parallelism through actors. The shipped design is the work-stealing pool | `docs/reference/concurrency.md`, `docs/reference/architecture.md` |

## Reviewed and kept in place

These were considered for the archive and kept: `docs/roadmap.md` and `docs/thoughts/maturity-roadmap.md` (still the planning documents, and `.claude/commands/release.md` links to the roadmap), `docs/thoughts/architecture-review-2026-07-23.md` (its point about two `call/cc` implementations is part of the full-continuations work), the bytecode-JIT notes (`jit-bytecode-translator-plan-2026-11-15.md`, `b2b-jit-default-2026-11-29.md`, `eval-elimination-b2-2026-11-29.md`: source comments and reference pages link to them), and every plan and design note for work that has not been done (packages, profiling, introspection, concurrency, set theory, theorem prover, objects, fibres).
