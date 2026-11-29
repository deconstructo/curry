# One exception and escape model (phase B1): design note

Status: proposal, 2026-11-29. No code has changed. This note is for review before any code is written.

## The problem

Curry has two exception mechanisms that must be kept in step by hand.

1. **C frames.** A C function that needs to catch or clean up puts an `ExnHandler` (with a `jmp_buf`) on its own C stack, links it into the thread-local `current_handler` chain (`SCM_PROTECT`, `eval.h`), and `scm_raise_val` does `longjmp(current_handler->jmp)` (`runtime.c`). There are about 250 uses of `SCM_PROTECT`/`setjmp`, in 31 files (`builtins.c` 51, `main.c` 47, `runtime.c` 37, `vm.c` 19, `stm.c` 19, `compiler.c` 18, and the modules `sync`, `image`, `mcp`, `redis`, `lsp`, `sqlite`, `neo4j`, `srfi106`, `future`).
2. **VM frames.** `OP_PUSH_HANDLER` records a `VmHandlerInfo` (frame count, sp, open upvalues, catch offset) in `vm->handler_stack`, and also installs an `ExnHandler` in a table on the C frame of `vm_run`. So a VM handler is two things: an entry in the VM's table and an entry in the C chain.

Other state is saved and restored beside them: `current_wind` (`WindFrame`, dynamic-wind and native cleanups), `current_cc` (live call/cc frames, #443), `g_jit_call_depth`, `current_cond_handler`, `current_restart_frame`, `current_tx` (STM), and the macro-transformer state.

Each of these is restored by a different piece of code at a different place. Every bug in #377, #407, #421, #425, #426, #428, #429, #431 and #433 was one of these restores missing or in the wrong order, or a handler seen from the wrong side of another. The fixes added special cases: `handler_proc == V_TRUE` marks a "pass-through" frame, `RaiseSplice` patches the chain while a handler runs, `outer_handler` is saved in `WindFrame`.

## What has to hold (the behaviour, not the mechanism)

These already have tests; the new model must pass them unchanged. They are the contract.

- `raise` unwinds to the nearest catching frame, running `dynamic-wind` after thunks innermost first, with the handlers outside that `dynamic-wind` active while the thunk runs (#425).
- `raise-continuable` calls the nearest `with-exception-handler` handler in place, with the handlers outside it installed, and returns its value to the raise point (#377). Frames that only clean up are looked through.
- A handler that returns from a non-continuable `raise` raises a secondary exception (#407).
- `guard` re-raises with `raise-continuable` when there is no matching clause and the raise was continuable (#406); clause bodies run after the after thunks (#431).
- An escape through `call/cc` runs after thunks, restores `current_tx` and macro state (#433), and a continuation invoked after its extent has ended raises `continuation-expired` (#443).
- A C-level `with-...` form (output to string, mutex, load, STM) undoes its own state on every exit (#428).
- `handler-bind` handlers run in place, before unwinding; `with-restarts` works through the same path.
- The C stack is bounded: stack overflow raises a catchable condition (#376).
- All of the above in compiled code, `tree-eval`, a loaded file, `define-library` bodies, actors, the JIT tiers (default, `CURRY_JIT=force`, `off`).

## Design

### One stack of control records

Replace `ExnHandler`, `VmHandlerInfo` and `WindFrame` with one thread-local stack of records, in the order they were entered. A record has a kind:

| kind | made by | on exit (normal or unwinding) |
|---|---|---|
| `CATCH` | `guard`, `with-exception-handler` (with handler proc), `handler-case` | normal: pop. Unwind target: restore, deliver the exception. |
| `WIND` | `dynamic-wind` | unwinding: run `after` with the records below it as the active stack. |
| `CLEANUP` | C `with-...` forms (`wind_push_cleanup` today) | unwinding: call `fn(arg)` once. |
| `ESCAPE` | `call/cc` | unwinding target for a continuation; marks the extent (replaces `current_cc`). |

Every record also stores the state to restore if it is the target: VM frame count, sp, open upvalues, JIT depth, `current_tx`, restart and condition chains. This state is saved in **one place** (record push) and restored in **one place** (the unwinder), instead of per mechanism.

### One unwinder

`unwind_to(record)` walks the stack from the top down to `record`. For each record it pops it first, then runs its action with the stack already equal to what is below it. That one rule replaces `outer_handler`, `RaiseSplice` and the pass-through flag: a handler or after thunk always runs with exactly the records outside it, because those are all that remain.

`raise` = find the nearest `CATCH` (skipping `WIND` and `CLEANUP`), `unwind_to` it, deliver the exception. `raise-continuable` = find the nearest `CATCH` with a handler procedure, run it in place with the stack temporarily cut to that record's parent (and put back afterwards, also if the handler raises), return the value. A continuation call = `unwind_to` its `ESCAPE` record.

### How control actually transfers

This is the real choice, and it is where the work is.

- **Inside the VM** a raise whose target `CATCH` is in the same `vm_run` activation needs no `setjmp` at all: restore the saved registers, jump to the catch offset. `OP_PUSH_HANDLER` becomes a plain record push.
- **Across a C frame** (a primitive such as `map`, `with-mutex`, `apply` that called into Scheme) control cannot just jump: the C frame has locals to release. Today that is `longjmp`, which skips every C frame in between. That stays, as the *only* use of `longjmp`: one `jmp_buf` per `vm_run` activation and per C entry point that needs to catch, placed in the record, and used only when the target record lies in an outer C activation.

So the first version has one stack and one unwinder, and still `longjmp`s across C frames, but there is no more VM-versus-C difference in what is restored. This is the part that makes #377 to #433 impossible to write again.

### Later, separately: status returns for the C frames that matter

Multi-shot continuations (phase E) cannot work through a `longjmp` over a C frame. For the few C primitives that call Scheme and are on every hot path (`apply`, `map`, `for-each`, `vector-map`, `dynamic-wind`, `with-exception-handler`, `call/cc`), the call into Scheme can return a status ("raised, target = record") and the primitive returns it up, so the unwinding is a return, not a jump. Every other primitive keeps the `longjmp`. This is not part of B1. It is listed here so B1's record layout does not rule it out, and so B3 (what a continuation does across a C frame) has a stated starting point: *across a C frame that has not been converted, a continuation may escape but not re-enter.*

## Plan, in order (each step keeps the whole suite passing)

1. **Tests first.** Add `tests/exception_model_tests.scm`: the contract above as combinations (nested `guard`/`dynamic-wind`/`call/cc`/`raise-continuable`/`with-mutex`/`atomically`, in each of compiled, `tree-eval`, loaded file, library, actor), checked with `CURRY_JIT` default, `force`, `off`. Many cases already exist across 12 suites; this collects the interactions in one place, and fails today where the model is wrong.
2. **Records beside the old structures.** Add the unified stack; push and pop records at every site, but still use the old unwinder. Assert the two agree on every raise (debug builds only). This finds sites that forget a push or a pop without changing behaviour.
3. **Switch the unwinder.** `scm_raise_val`, `raise-continuable` and continuation calls use `unwind_to`. Delete `RaiseSplice`, `outer_handler`, the pass-through flag, `current_cc`, `vm_exn_handlers`.
4. **Convert the sites.** `SCM_PROTECT` becomes a macro over the new push/pop with the same shape, so the 250 uses change little; the ones that hand-link `current_handler` with `= &h` (20 sites in `main.c`, `builtins.c`, `eval.c`, `actors.c`, `workpool.c`) are converted by hand.
5. **Remove the old fields.** Delete the unused `ExnHandler` members and the VM `handler_stack`.

Review: independent review agent after steps 2, 3 and 4, plus Debug, Release, `CURRY_JIT=force`, and a Linux CI run each time. The `eval()` second-`setjmp` gcc 15 `-O2` bug (PR #424) shows that Linux optimised builds can differ, so CI must pass before each step is merged.

## Risks

- **`setjmp` and optimisation.** Locals read after `longjmp` need `volatile` or a separate noinline function (see the comments at `eval.c:116` and `builtins.c:2868`). The new macro must keep that rule; one place is better than 250.
- **Modules and C++.** `current_handler` is accessed by C++ modules through `curry_current_handler_ptr` (the TLS wrapper problem described in `eval.h`). The handler chain pointer is gone (step 4); modules reach the records through `ctl_top_handler`/`ctl_handler_below`, and the module ABI changes: `.so` modules built against the old header must be rebuilt. This is a breaking change for third-party C modules and goes in the CHANGELOG.
- **Actors and the work pool.** Each thread has its own stack. A continuation or exception does not cross threads today and must not start to.
- **JIT.** Neither `jit.cpp` nor `bcjit.cpp` touches `current_handler`; they raise through the same C functions, so they need no record code of their own. They do save and restore `g_jit_call_depth`, which moves into the record. `CURRY_JIT=force` must be in every test run.
- **Size.** About 250 sites and about 1.3k lines in `runtime.c`, plus handler parts of `vm.c` and `eval.c`. Step 2 is large but mechanical; step 3 is the small, risky one.

## Not decided here

- Whether the status-return conversion (previous section) is done inside phase B or after B3. The recommendation is after: B1 delivers the single model, and the conversion depends on what B3 decides about continuations across C frames.
- Whether `condition.c` (`handler-bind`, restarts) becomes record kinds too. It runs in place and does not unwind, so it can stay a separate list for now; it should be reconsidered in step 4.
