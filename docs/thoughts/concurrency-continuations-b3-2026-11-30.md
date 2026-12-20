# Concurrency and continuations (phase B3): what has to be decided

Status: discussion note, 2026-11-30. **No decisions are made here and no code has changed.** The note lists the questions, the facts that bear on each, the options, and what each option costs. A short section at the end says where I lean, marked as an opinion.

Plan reference: phase B3 of the deficiencies plan; phase E (multi-shot `call/cc`, fibres, green threads) cannot start until these questions have answers. Earlier documents this joins: `fibres-design.md` (thread-backed fibres), `concurrency-uplift-plan.md` (stages and the green-thread blocker), `../archive/performance-chez-kaappi.md` section 4.4 (the continuation strategy chosen in June), `../archive/exception-model-design.md` (B1, now built).

## 1. Why this note exists

Phase E has three goals that look separate and are not:

- **First-class continuations** (`call/cc` that can be entered again after it returned).
- **Fibres** (suspend and resume a computation from deep inside its call stack: generators, coroutines).
- **Green threads** (many lightweight threads of control on a few OS threads, with a scheduler).

All three need the same thing: a computation whose state can be put down and picked up again. Curry keeps that state in two places, and that is the whole difficulty. The VM keeps frames and values in its own explicit stack, which is easy to copy. But whenever a C function calls back into Scheme (`map` calling your lambda, `with-mutex` calling its thunk), part of the computation sits on the **C stack**, which cannot be copied. The plan's open question ("what does a continuation do across a C frame") and the green-thread blocker ("do LLVM coroutines and frame copying compose") are the same question seen from two sides.

## 2. Facts that bear on the decision (checked against `main`, 2026-11-30)

| Fact | Where | Why it matters |
|---|---|---|
| `call/cc` is escape-only. A `Continuation` holds a `jmp_buf`; calling it after its extent ended raises `continuation-expired`. | `object.h` (`Continuation`), `runtime.c` (`cc_push`, `cc_check_live`) | Nothing today can re-enter. |
| Since B1 there is one thread-local stack of control records (`CTL_HANDLER`, `CTL_WIND`, `CTL_ESCAPE`, `CTL_SKIP`) and one unwinder. | `runtime.c` | Control state is now in one place that a context switch could save and restore as a unit. |
| An actor is a detached OS thread with its own `VM`: value stack 2^23 slots and 2^20 frames reserved with `mmap`, plus an 8 MiB C stack. | `vm.h`, `actors.c:341` | The cost of "one OS thread per concurrent task" is these reservations. |
| Calls from C into Scheme go through `apply()`, which starts a nested `vm_run()` on the C stack. 64 call sites of `apply(` in `src/` and `modules/` (30 in `builtins.c`, 7 in `runtime.c`, 7 in `builtins_curry.c`, 3 each in `workpool.c` and `matrix.c`, the rest single). About 250 `SCM_PROTECT` sites. | `runtime.c:546` | Each such site is a place where a computation is partly on the C stack. |
| Native (JIT) code runs on the C stack with its own frames. The default JIT now compiles from bytecode and refuses chunks with `PUSH_HANDLER`, `RAISE`, `VALUES`, `CALL_CC`. | `src/llvm/bcjit.cpp` | A continuation captured inside native code cannot be copied either. The JIT already keeps continuation-related code in the interpreter. |
| About 17 pieces of per-thread runtime state exist: `vm`, the control stack, `current_wind`, `current_tx` (STM), `current_cond_handler`, `current_restart_frame`, `g_jit_call_depth`, the C stack base/limit/extra for the overflow guard, the macro-expansion state (`sr_*`, `sc_*`), `load_dir_stack`, the MPFR precision and rounding mode, `current_actor`, `pool_is_worker`, the spin-lock token. | `grep CURRY_THREAD_LOCAL src/` | Anything that moves a computation between OS threads, or runs several on one thread, must save, restore or replace all of these. Today nothing does. |
| **`parameterize` is global, not per thread.** A parameter is one cell; `parameterize` sets it with `dynamic-wind`. A binding made in the main thread is seen by an actor (verified: the actor reads 2 while the main thread is inside `(parameterize ((p 2)) ...)`). | `compiler_classic.c` (`compile_parameterize`), issue #504 | `fibres-design.md` section 4.1 assumes the opposite. Fixed per OS thread in #504 (a binding list in the `VM` struct; an actor or a parallel-map item starts with a copy of its parent's bindings). Dynamic state is still not tied to a computation: when question 5 is decided, that list moves into the context. |
| The VM has a check at every dispatch. | `vm.c` (interrupt safepoint, near line 1100) | A way to preempt (or to ask a running thread to yield) already exists in the interpreter. Native code has no such check. |
| The GC is Boehm: conservative, stop-the-world, scans the stacks of threads registered with `GC_register_my_thread`. | `gc.c:188` | A stack that is not an OS thread's stack must be registered with the collector by hand. |
| The debugger is main-thread only and cannot step across contexts. | `debug.c` | Any new kind of context needs a stated debugger story. |
| Existing primitives for the small cases are built: rwlock, once, barrier, futures on the work pool, actors, STM, channels. | `modules/sync`, `workpool.c`, `stm.c`, `channel.c` | The gaps that remain are the large ones: re-entrant continuations and lightweight threads. |

## 3. The questions

Each question gives the options, what each one costs, and what it settles for the others. They are in dependency order: 3 and 5 constrain 2 and 4.

### Q1. What is the primary concurrency abstraction?

Today there are five peers: actors (message passing, OS threads), STM, channels, parallel `map`/`reduce`/futures on a pool, and low-level locks. Nothing says which one a new user should reach for, and no one owns lifetime: a task that outlives its parent, a task that fails, a task that must be cancelled.

Options:

- **A. Keep five peers.** Document when to use which. No new design. Cancellation stays ad hoc (`actor-kill` does not exist cleanly).
- **B. Actors as the base; fibres and green threads are how an actor is run.** One model of "a unit that can wait". Channels, STM and futures stay as communication tools.
- **C. Structured concurrency as the base** (a scope that owns its children and cannot return until they finish or are cancelled; Kotlin, Swift, Trio style), with actors built on top. Gives cancellation and error propagation a defined meaning; a larger language change.

This question is mostly independent of the mechanism questions, but it decides what "cancel" means in question 7.

### Q2. Which continuations must be re-enterable?

The three kinds differ a lot in cost:

| Kind | Meaning | Needed for |
|---|---|---|
| Escape (today) | Jump out, never back in | `guard`, early exit, `call/ec` |
| **One-shot** | Resume a captured point at most once | generators, coroutines, fibres, async/await, effect handlers, green-thread switches |
| **Multi-shot** | Resume the same point many times | backtracking (`amb`), search, checkpoint and replay, full R7RS `call/cc` conformance |

One-shot continuations are much cheaper: the captured stack can be *moved* to the heap and left there, not copied, and no `dynamic-wind` re-entry (running the before thunks again) is needed. Multi-shot capture copies the frame stack, is O(depth), and has to define what happens to `dynamic-wind`, `with-mutex` and `atomically` records when the same point is entered twice.

Options:

- **A. Stay escape-only.** Fibres as in `fibres-design.md` (one parked OS thread per fibre). No VM change. R7RS non-conformance stays listed.
- **B. One-shot first, multi-shot later.** Covers every item in the table except backtracking and full conformance, at a fraction of the cost. The record layout from B1 does not rule multi-shot out.
- **C. Multi-shot straight away.** One mechanism for everything, as in the June decision record (`../archive/performance-chez-kaappi.md` section 4.4: copy the VM frame stack, keep `setjmp` for escapes, keep continuation-free code native). Highest cost and risk, and it forces question 3 immediately.

### Q3. What does a continuation do across a C frame?

This is the core question. When a continuation is captured, some frames may be C frames: `map` calling a lambda, `sort` calling a comparator, `with-mutex`, `dynamic-wind`, an FFI callback, a macro transformer, `vm_eval` from `load`. The VM part of that stack can be copied; the C part cannot.

Options:

- **A. Escape across, never re-enter.** A continuation may jump *out* through a C frame (it does today); entering one captured *under* a C frame raises a clear error (`continuation-not-reentrant`). Simple and safe. The limit is visible to users: a generator that yields from inside `(for-each ...)` fails unless `for-each` is not a C frame.
- **B. Remove the C frames that matter.** Rewrite the few high-traffic procedures that call Scheme so they do not use the C stack: either write them in Scheme/bytecode (so `map`, `for-each`, `apply`, `vector-map`, `dynamic-wind`, `with-exception-handler`, `call/cc` run inside the VM loop), or give them a status-return protocol ("the call raised, target X") so unwinding is a return and a suspended computation is a VM state. B1 already named this as the later step. The remaining C frames fall under A.
- **C. Drive in place** (the fallback Kaappi uses, mentioned in `concurrency-uplift-plan.md`): when a continuation is invoked that sits under a C frame, run the C function to completion on a fresh stack and then continue. Keeps more programs working; the semantics are subtle (a C frame can be "finished" while Scheme thinks it is suspended) and have to be written down.
- **D. Switch C stacks too** (each context gets its own C stack, `swapcontext` or assembly). Handles every frame including FFI. Platform-specific assembly (arm64 and x86-64), deprecated APIs on macOS, and Boehm has to be told about every stack. `fibres-design.md` rejected it for the first version.

What question 3 settles: with **A** or **B**, questions 2 and 4 stay inside the VM. With **D**, they do not, and the VM can stay as it is.

Facts to establish before choosing (see section 5): how many of the 64 `apply(` sites sit on paths that user code actually runs inside a captured region; whether `map` and `for-each` are the only two that matter in practice.

### Q4. What is a green thread, mechanically?

The open question in the uplift plan was "LLVM coroutines or frame copying". With the VM now the only evaluator, there is a third option that the plan did not have:

- **A. LLVM coroutine intrinsics** (the Cill sketch). Needs the JIT for everything that can yield; the interpreter would need an equivalent. Two mechanisms.
- **B. A green thread is a VM.** The VM already holds all Scheme state explicitly (value stack, call frames, open upvalues, now the control records). A green thread is a second `VM` struct plus a control stack, and a switch swaps the `vm` pointer and the control stack. No C stack switching. Works exactly as far as question 3 option A or B allows: a green thread cannot yield from inside an unconverted C frame or native code. Native code is only used for continuation-free chunks, which is the JIT's existing rule.
- **C. One OS thread per green thread** (what `fibres-design.md` v1 does). Already possible; costs 8 MiB of C stack plus the VM reservation per task and two thread wake-ups per switch. This is the baseline to beat, and it is a fine v1.
- **D. Switch C stacks** (as in Q3 D).

Option B ties green threads to the same VM work as one-shot continuations (a switch is a one-shot capture and resume), which is why questions 2 and 4 should be answered together.

### Q5. What is the "context", and what dynamic state belongs to it?

Section 2 lists about 17 thread-local items. A fibre or green thread needs a defined answer for each: moves with the computation, stays with the OS thread, or is global. The issue found while writing this note (#504, `parameterize` is global) is one instance: **dynamic state (parameters, the current output port, STM transaction, handler stacks) is not attached to a computation anywhere**.

Options:

- **A. An explicit `ExecContext` struct** holding the state that moves with a computation (VM, control stack, wind chain, STM transaction, parameter bindings, handler chains), created per actor, fibre and green thread, with the thread-local `ctx` pointing at the current one. Switching is one pointer. Costs a refactor of every thread-local access (about 17 variables).
- **B. Leave thread-locals as they are** and save/restore the needed ones inside the switch routine by hand. Faster to start; the same class of bug B1 removed (a restore missing at one site).

Also decided here: parameters become a per-context binding stack (the fix for #504) and how a child inherits its parent's bindings (copy at spawn, as `load_dir_stack` already does for actors).

### Q6. Scheduling, blocking and the pool

- **Cooperative or preemptive?** Cooperative: a thread switches only at `yield`, channel/mailbox operations and blocking calls. Preemptive: switch when a counter at the VM dispatch check fires. The interpreter already has a check at dispatch; native code does not. A thread stuck in a long native loop or a long C call (`sort`, a CAS simplification, FFI) cannot be preempted by the VM check.
- **Blocking operations.** A green thread that calls `read` on a socket, `sleep`, or a C function that blocks stops the whole OS thread with every green thread on it. Options: a "blocking region" call that moves the task to a separate thread pool, non-blocking I/O with a poller, or documented "do not block" (the cooperative-only rule).
- **How many OS threads?** M:N means a pool of workers each running a scheduler. The work pool (Chase-Lev deques, used by parallel `map`) already exists; green threads could run on it, or on a separate pool. A worker running parallel `map` chunks and one running green threads should not be the same thread without a rule.
- **GC.** Boehm stops the world and must know every stack. Many OS threads stress that; green threads on few OS threads reduce it. Replacing Boehm is a separate project (plan item F3) and is not assumed here.

### Q7. Cancellation, timeouts, failure

Depends on Q1. Whatever the base abstraction, the note needs an answer for:

- A task that raises: does the parent see it (as `fibre-resume!` returning `(error . e)` in the fibre draft), does a supervisor, or is it only logged (actors today: written to stderr)?
- Cancelling a task: unwinding it runs its `dynamic-wind` after thunks and cleanup records. B1's `unwind_to` can do that if the target record is in the same context; unwinding *another* context means resuming it with a "unwind now" request at its next switch point.
- Timeouts: a deadline that cancels. Needs a timer in the scheduler.

### Q8. Interaction with `dynamic-wind`, cleanups and STM

With one-shot continuations, re-entry never happens, so before thunks run once. With multi-shot, R7RS says before thunks run again on re-entry, and that is wrong for `with-mutex` (re-acquiring a mutex that may be held), `atomically` (a transaction cannot be re-entered) and C cleanup records. Two rules to pick from for multi-shot:

- **A.** A continuation that contains a non-rewindable record (mutex, transaction, C cleanup) is one-shot: a second entry raises.
- **B.** Such records are re-established by running their entry action again (the R7RS rule), and it is the library's problem.

For one-shot and green threads: can a thread yield while holding a mutex or inside `atomically`? A cooperative scheduler can allow it for a mutex (document it) but should refuse it inside `atomically`.

### Q9. Compatibility and migration

- Fibre API: `make-fibre`, `fibre-resume!`, `fibre-suspend`, `fibre-status` stay valid whichever engine runs them (already the stated rule in the plan).
- Actor API: unchanged; actors could become green threads without a source change if Q4 B or C is chosen.
- `.scc` format: new opcodes (capture, resume) bump the version, as the box opcodes did.
- C modules: the control-record interface changed in B1; a further change should be avoided or batched.
- Debugger and profiler: need a defined behaviour for non-main contexts (at least: refuse to step, show a message).

## 4. How the questions depend on each other

```
Q3 (C frames) ──┬─> Q2 (which continuations)  ─┐
                └─> Q4 (green thread mechanism) ─┼─> Q6 (scheduling, blocking)
Q5 (context and dynamic state) ──────────────────┘        │
Q1 (primary abstraction) ──> Q7 (cancellation) ──────────┘
Q8 (wind/cleanup/STM rules) follows Q2
```

Q3 and Q5 can be answered first; Q1 can be answered at any time; everything else follows from them.

## 5. Short experiments that would turn guesses into facts

Each is a day or less, and none changes behaviour on `main`. I would run these before asking for decisions on Q3 and Q4.

1. **Which C frames users hit.** Instrument `apply()` to count, over the whole test suite and the examples, how often a call from C into Scheme happens and from which primitive. Answers: are `map`, `for-each`, `apply` and `dynamic-wind` almost all of it (then Q3 B is cheap) or is it spread out (then A or C).
2. **One-shot capture in a VM-only program.** A small prototype: capture the VM's frames above a point, move them to the heap, resume once. No C frames, no JIT. Answers: cost, and how much of the B1 record state needs copying.
3. **Cost of a context switch with OS threads.** Measure the thread-backed fibre of `fibres-design.md` (two `pthread_cond` hand-offs) for 10^5 switches. Answers: whether Q4 C is good enough for a first version.
4. **Thread-local audit.** For each of the 17 items, say whether it moves with a computation. Answers Q5 and is needed for any design.
5. **JIT interaction.** Check what the bytecode JIT does with a function that calls `call/cc` today (it refuses it) and whether that refusal rule alone is enough for one-shot capture.

## 6. Where I lean (opinion, not a decision)

- **Q3: A now, B for the few procedures that matter.** Escape across C frames, no re-entry through them, and move `map`, `for-each`, `apply`, `dynamic-wind`, `with-exception-handler` into the VM later. D (C stack switching) buys the most coverage at the highest risk and I would not start there.
- **Q2: one-shot first** (B). It covers generators, coroutines, fibres, green-thread switches and effect-style code, and it avoids the hard `dynamic-wind` re-entry problem. Multi-shot afterwards, if backtracking or R7RS conformance is wanted enough.
- **Q4: a green thread is a VM** (B), with thread-backed fibres (C) as the v1 that ships first. This avoids LLVM coroutines entirely; the open question in the uplift plan then reduces to "native code does not yield", which is already the JIT's rule.
- **Q5: an explicit context struct** (A), with #504 fixed as part of it. It is the largest refactor in the list but the same kind of change as B1: one place instead of many.
- **Q1: actors as the base** (B), structured scopes as a library on top later (C), because actors already exist, are tested, and are the unit the rest of the language uses.
- **Order of work:** experiments 1, 4 and 2, then a decision session on Q3 and Q5, then the spec for question 4 and the VM work.

None of this is fixed. Where a question has no recommendation above (Q6, Q7, Q8) I do not have enough facts yet.
