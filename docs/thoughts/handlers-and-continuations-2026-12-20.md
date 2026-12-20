# Exception handlers and full continuations (2026-12-20)

Design options for the last gap in full continuations: continuations
captured or entered where an exception handler (`guard`,
`with-exception-handler`) is installed. This note was written for Scáth to
choose from. Nothing here is decided and no code has changed.

Follows `../archive/full-continuations-design-2026-12-19.md` and
`docs/reference/core-library-plan.md` (steps 0–6, done), and #836
(captures share frames).

## 1. What fails today, measured

All four cases use the same list generator (a producer that `yield`s
with `call/cc`, as in `tests/call_cc_share_tests.scm`), in a Release
build of main at b6132952. Each case runs inside an outer `call/cc`, as
most real code does.

| Case | Result |
|---|---|
| generator used inside one `guard` body | `continuation invoked after its call/cc returned ... captured inside a C primitive that calls back` |
| generator used inside one `with-exception-handler` body | `entered from deeper in the C stack (a nested vm_run or native code) while an exception handler is installed` |
| started inside a `with-exception-handler` body, resumed outside it | `entered under a different exception handler or control record than it was captured under` |
| started outside, resumed inside a `with-exception-handler` body | the same |

With no handler installed, all of these work.

There are three separate limits behind them:

- **L1. A `call/cc` inside a `guard` body gets no copy.** `guard` compiles
  to `OP_CALL_CC`, which calls `scm_call_cc` and runs the body in a nested
  `vm_run`. The body's first frame is marked FROM_C, and
  `vm_frames_barrier` cannot classify the instruction its caller is
  waiting on (`chunk_pending_call` does not know `OP_CALL_CC`). So the
  stack counts as having a C frame in it, and the `call/cc` is
  escape-only.
- **L2. A deep entry is refused while any handler is installed.** Each
  `OP_PUSH_HANDLER` calls `setjmp` and keeps its `jmp_buf` in the C frame
  of the dispatch loop that ran it (`vm_exn_handlers[]`). A deep entry,
  one made from inside a nested `vm_run`, `longjmp`s to the outermost
  `vm_run` and abandons those C frames, which would leave the handler
  records pointing at dead `jmp_buf`s. Deep entries are common: the
  receiver of every `call/cc` runs in a nested `vm_run`, so a generator
  resumes itself from deep almost every time.
- **L3. An entry must be made under the very handlers of the capture.**
  `full_cont_enter` compares `handler_count` and each handler record
  (`run_id`, `frame_idx`, `sp`, `catch_offset`). A handler record cannot
  be rebuilt, so a continuation cannot carry its handlers in or out the
  way it carries `dynamic-wind` frames.

A fix that removes only L1 changes nothing for the generator case, because
L2 still refuses the resume.

## 2. How handlers work now

- `with-exception-handler` is compiled inline
  (`compile_with_exception_handler`): it pushes the handler, then
  `OP_PUSH_HANDLER` saves `frame_count`, `sp`, the frame index and a catch
  offset in `vm->handler_stack[]`, calls `setjmp` and pushes a
  `CTL_HANDLER` control record. The thunk is then called with `OP_CALL`,
  so its body runs in the same `vm_run`.
- `raise` (`scm_raise_val`) first offers the exception to the
  `handler-bind` handlers, then `raise_unwind` `longjmp`s to the nearest
  catch record. The catch code restores the saved state and calls the
  handler *after* unwinding. R7RS says the handler is called in the
  dynamic environment of the `raise`; curry runs the `after` thunks
  first, which is a known difference.
- `raise-continuable` calls the handler in place, hiding the handlers
  entered after it with a `CTL_SKIP` record.
- `guard` is `%guard-call/cc` (`OP_CALL_CC`, escape-only) around a
  `with-exception-handler` whose handler picks the clause at the raise
  point and escapes to the guard (#431, #406).
- C code catches errors with `SCM_PROTECT` (104 uses in 20 files) and
  with the condition system (`handler-bind`, `handler-case`,
  `with-restarts`; `current_cond_handler`, a C list). These are
  `ExnHandler` records on the same control stack.

## 3. Options

### Option A: handlers in Scheme (the R7RS model)

The current handler list becomes dynamic state that a continuation
carries, like `current_wind`. `with-exception-handler` extends it for the
extent of the thunk. `raise` calls the first handler in place, with the
rest of the list current, and raises a secondary error if the handler
returns. `raise-continuable` returns what the handler returns. `guard` is
`call/cc` plus `with-exception-handler`, with its handler escaping to the
guard. A raise from C (`scm_raise_code`) calls the Scheme handler in place
from C, and the guard's escape `longjmp`s out through the C frames as an
escape continuation does now.

- **Removes L1, L2 and L3** for handlers written in Scheme: a handler is
  a list entry, so it has no C frame to lose.
- **Fixes the R7RS difference:** a `with-exception-handler` handler runs
  before the `after` thunks and sees the `parameterize` values of the
  raise point.
- **Behaviour change** (to be stated in the changelog): the order of
  `after` thunks and handlers changes for every `raise` caught by
  `with-exception-handler`. Code that relied on unwinding first (for
  example a handler that expects a port already closed by
  `with-output-to-file`) would see the difference.
- **Hard parts:**
  - A raise for a C stack overflow cannot call a handler in place, so it
    must keep unwinding first. That is a documented exception to the
    model.
  - The C catch points stay C records. Where a raise runs into one
    before reaching a Scheme handler, the order between the two has to
    be defined and tested. That means an audit of 104 `SCM_PROTECT`
    uses, the condition system and the REPL's top-level catch.
  - The `guard` re-raise of the R7RS reference implementation (re-enter
    the raise point, then `raise-continuable`) cannot work when the raise
    point is inside a C frame. curry's present answer, picking the clause
    at the raise point (#431), would carry over.
- **Cost:** the largest of the options, and it is in the riskiest code
  (every error path). A `guard` would pay a capture (about 1 µs since
  #836) where it now pays a `setjmp`.

### Option B: handler records that a continuation can rebuild

Keep the present raise semantics and the C machinery, and make handler
records something a continuation copies and rebuilds, like the frames.

- **B1, for L1.** Teach `chunk_pending_call` that `OP_CALL_CC` is a call
  with one argument, with no callee slot and the procedure already popped.
  A guard body then counts as plumbing, like the receiver of any
  `call/cc`, and a `call/cc` in it gets a copy. The guard's own `k` stays
  escape-only (`scm_call_cc` takes no copy), which is all a guard needs.
  This is a small change, but it needs the same care as step 2's decoder
  (`pop_frame_fixup` must remove the right operands for this
  instruction).
- **B2, for L2 and L3.** A capture saves, for each handler above the
  outermost `vm_run`, its `VmHandlerInfo` (already copied as `hsnap`)
  and its `handler_proc`, together with the order of the handler and
  `dynamic-wind` records on the control stack. Entry stops comparing
  handlers. Instead it:
  1. unwinds the current records to the common prefix, running `after`
     thunks and dropping handler records, as `wind_rewind` does for
     winds;
  2. pushes the captured records in their order, running `before`
     thunks;
  3. gives each rebuilt handler record a catch that goes through the
     outermost `vm_run`'s `ReentryRec` instead of its own `jmp_buf`. Its
     C frame is gone, and every frame of a copy runs in the outermost
     `vm_run` after an entry anyway.

  The outermost `vm_run` then does what `OP_PUSH_HANDLER`'s catch does
  now: it restores `frame_count`, `sp` and the frame from the record,
  pushes the exception, jumps to the catch offset and resumes the
  dispatch loop. It already installs copies this way. Deep entries are
  allowed with handlers installed, because the handlers no longer need
  the abandoned C frames.
- **No hot-path cost:** `OP_PUSH_HANDLER` keeps its `setjmp` for
  handlers that were never moved. Only rebuilt handlers use the shared
  landing place.
- **No behaviour change for programs that work today.** `raise` still
  unwinds before calling the handler (the R7RS difference stays).
- **Not covered:**
  - A continuation captured while a `raise-continuable` handler is
    running (a `CTL_SKIP` record above) stays refused.
  - Re-entry across `handler-bind` or `with-restarts` (the condition
    system's C list) stays refused. Entry would check that
    `current_cond_handler` is the same, as it checks the C cleanups now.
  - C cleanup records (`with-output-to-file`, `call-with-port`,
    `atomically`) stay barriers, as now.
- **Cost:** moderate. B2 touches capture, entry and the catch path. The
  control-stack ordering of handler and wind records is the part most
  likely to go wrong, and it needs tests that interleave `guard`,
  `with-exception-handler` and `dynamic-wind` in both directions of an
  entry.

### Option C: only B1

Do B1 alone and stop.

- `call/cc` in a `guard` body gets a copy, so a continuation captured and
  re-entered inside one guard body works, but only when the entry is not
  deep.
- The generator case in section 1 **still fails** (L2), because the
  generator resumes from inside its own `call/cc` receiver. So C does not
  unblock `(srfi 158)` on `call/cc`.
- It is useful only as the first commit of B.

`docs/reference/language.md` (line 123) states only L3, and says entry
works "inside the same `guard` or `with-exception-handler` body". The
measurements in section 1 show that is true only for an entry that is not
deep, and never inside a `guard` body. Whatever is chosen, that line needs
correcting; under D it would list L1 and L2 as well.

### Option D: leave it

Document the limits and keep
`(srfi 158)`'s `make-coroutine-generator` on threads, which works
everywhere.

## 4. Comparison

| | L1 guard body | L2 deep entry | L3 other handlers | R7RS raise order | Behaviour change | Size and risk |
|---|---|---|---|---|---|---|
| A | fixed | fixed | fixed | fixed | yes (handler before `after` thunks) | large, every error path |
| B | fixed | fixed | fixed | not fixed | none | moderate, capture and entry |
| C | fixed | no | no | not fixed | none | small |
| D | no | no | no | not fixed | none | none |

## 5. Recommendation

B, in two pull requests: B1 first, small and testable alone, then B2.
After B2, move `make-coroutine-generator` onto `call/cc` (the attempt is
saved from 2026-12-20) and test it inside `guard` and
`with-exception-handler`, resumed from inside and outside.

A is worth doing only if exact R7RS ordering of handlers and `after`
thunks is wanted for its own sake. It can be done later on top of B,
because B's records would become the Scheme handler list.

## 6. Questions for Scáth

1. A, B, C or D?
2. If B: should re-entry across `handler-bind` and `with-restarts`
   stay refused (as proposed), or should the condition system's list be
   carried by continuations too (more work, the same kind as B2)?
3. If A: is the change in the order of handlers and `after` thunks
   acceptable as a breaking change in the next release?
