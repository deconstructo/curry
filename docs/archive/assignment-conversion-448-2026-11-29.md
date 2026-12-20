# Captured and assigned variables live in a box (#448): design note

Status: proposal, 2026-11-29. Decision taken (option B, 2026-11-29); no code has changed. This note is for review before the compiler is touched.

## The problem

```scheme
(define (via-let)
  (let ((r 'unset) (done (make-semaphore 0)))
    (spawn (lambda () (set! r 'set-by-actor) (sem-post! done)))
    (sem-wait! done)
    r))                       ; => unset   (expected set-by-actor)
```

A local variable lives in a stack slot of the VM that created it. A closure that captures it holds an *open upvalue*: a pointer to that slot. `spawn` therefore copies the closure it is given (`vm_snapshot_closure_for_escape`, vm.c) so that the actor thread never reads or writes the parent's stack slot; this fixed a real race (2000 actors spawned in a loop saw wrong values). The copy is shallow: only the closure passed straight to `spawn` is copied. Found while writing the tests for the decision:

| How the closure reaches the actor | What happens |
|---|---|
| `(spawn (lambda () (set! r 1)))` | Actor gets a snapshot. The parent never sees `r = 1`. |
| `(define (run thunk) (spawn (lambda () (thunk))))` and `(run (lambda () (set! r 1)))` | `thunk` is shared, not copied. The parent does see `r = 1`, and the actor thread reads and writes the parent's stack slot: the race that the copy was written to remove is still there. |

So the behaviour depends on how the closure was passed, and the unsafe case is the indirect one.

## The change

**A variable that is captured by a closure and assigned with `set!` is allocated in a heap box when it is bound.** Every closure, on any thread, however it got there, holds the same box. A variable that is never assigned, or never captured, is untouched: no box, no cost.

- A *box* is a one-field heap cell. It reuses the pair representation (`car` = value), so there is no new object type and no new GC, printer or serializer case.
- Three new opcodes: `OP_BOX_LOCAL n` (replace the value in local slot n with a box holding it), `OP_UNBOX` (replace the box on top with its contents), `OP_BOX_SET` (pop the value and the box, store). A read of a boxed variable is `LOAD_LOCAL/LOAD_UP` then `UNBOX`; an assignment is the box, then the value, then `BOX_SET`.
- The slot of a boxed variable is never assigned after the box is made, so an upvalue of it can be copied by value. That makes the snapshot at `spawn` correct for boxed variables (the copy holds the same box) and makes the cross-thread slot race impossible for them.
- The snapshot at `spawn` stays: it still protects the variables that are not boxed (never assigned) from slot reuse by the parent's loop.

## How the compiler knows (two passes)

Whether a local is captured is known only after its scope's inner lambdas are compiled, and whether it is assigned only after its whole scope is compiled. Macros make an analysis of the source form unreliable (a macro can expand into a `set!` or a `lambda`). So:

1. Compile the function as today, and record for each local (by the order in which `add_local` was called in this function) two flags: *captured* (already tracked: `resolve_upvalue` sets `locals[i].captured`) and *assigned* (new: set by `emit_store` of a user `set!`, directly or through `OP_STORE_UP` by walking up to the owning local).
2. When the function is finished, if some local is both, compile it again from the start with a *box plan* (a set of local sequence numbers). In the second pass, after `mark_initialised` of a planned local (the common point: parameters, `let` and `do` variables, internal defines), emit `OP_BOX_LOCAL`; `emit_load` and `emit_store` of a planned local, and of an upvalue that resolves to one, add `UNBOX` / `BOX_SET`.
3. The second pass cannot find new boxed locals that the first did not (the plan only adds boxing, which does not change capture or assignment), so it runs at most twice per function. Functions without a captured assigned local (nearly all) are compiled once, as now.

`let` is compiled as `((lambda (x ...) body) v ...)`, so a `let` variable is a parameter of that small lambda and the plan applies to it at function entry. Named-let and self-tail-call loops jump back to the start of the function, which runs the entry box code again: a fresh box per iteration, as R7RS says.

## What must not change

- **Internal `define`s** (letrec\* semantics): a closure may capture a variable before its `define` has run (mutual recursion), and the define stores into the slot. The store made by `define` itself is not a user assignment and does not count. A variable that is also assigned by a user `set!` *and* captured before its define ran is the one awkward case; it is boxed at declaration with an unassigned marker and the define becomes a `BOX_SET`. If that proves too invasive for the first version, such variables stay unboxed and are listed as a known gap.
- **`do` loops** rebind their variables with `STORE_LOCAL`. That is a compiler-made store, not a user `set!`, and does not count; a `do` variable that the body assigns and a closure captures is boxed like any other.
- **The source JIT** refuses every closure that captures variables, so it is unaffected. **The bytecode JIT** needs the three opcodes (helper calls first, inline pair access later; `UNBOX` is exactly `car`).
- **Serialization (`.scc`)**: new opcodes mean a format version bump, and old caches are rejected as stale (the existing mechanism).
- **The debugger** shows `locals` by name: a boxed variable must print its contents. `disassemble` gets the three names.
- **`vm_snapshot_closure_for_escape`** needs no change.

## Risks

- **Recompiling twice has side effects at compile time**: `define-syntax` inside the function registers its macro twice, a macro with a counter expands differently the second time. Same names, same order is required for the plan to line up; a gensym counter that changes names is fine, one that changes the *number* of locals is not. If the second pass finds a different local count it keeps the first result (the function stays correct but unboxed) and a Debug build reports it.
- **The IR path (Tier 2.1)** lowers `let` and friends itself. Both paths go through `add_local`, `mark_initialised`, `emit_load` and `emit_store`, so the hooks go there, but the IR emitter has its own local handling that has to be checked (`ir_emit.c`).
- **Cost**: a captured assigned variable now costs an allocation at bind time and an extra load per access. Counters kept in a closure (`(let ((n 0)) (lambda () (set! n (+ n 1)) n))`) are the common case; one small allocation per closure creation.
- **Semantics for threads**: captured, assigned locals become shared mutable state across threads with no lock, exactly like globals. This should go in `docs/reference/concurrency.md`: use a mutex, a tvar, or a message when two threads write one.

## Plan

1. **Tests first**: `tests/actor_closure_tests.scm` (written, with the direct and indirect cases, siblings, loops, vectors, tvars), plus compiler-level cases that do not need actors (counter closures, a loop variable captured and assigned, `do`, named let, internal define with `set!`, mutual recursion, `call/cc` re-entry into a boxed scope). Registered only when the change lands.
2. **Opcodes and runtime**: the three opcodes in `opcode.h`, `chunk.c` (names, operand sizes), `vm.c` (interpreter), `bcjit.cpp` (helper calls), the `.scc` version, `disassemble`. Not emitted yet.
3. **Compiler**: the assigned flag, the plan, the second pass, in classic compile and `ir_emit`.
4. **Debugger, docs, the actor note in `concurrency.md`**, close #448.

Review by an independent agent after steps 2 and 3, Debug and Release, `CURRY_JIT=force` in both backends, Linux CI.
