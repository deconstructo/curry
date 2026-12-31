# Full continuations and the core Scheme library (plan)

**Status: a plan, partly built.** This page says what exists, what is
planned, and what is still undecided. It is a reference for the design. The
reasoning, the measurements and the decision history are in
[`../archive/full-continuations-design-2026-12-19.md`](../archive/full-continuations-design-2026-12-19.md)
and
[`../thoughts/core-library-and-ffi-audit-2026-12-19.md`](../thoughts/core-library-and-ffi-audit-2026-12-19.md).
Plain `call/cc` is the full continuation since step 6 (see
[`language.md`](language.md)); `call/cc-full` is the same capture without the
escape record.

## Why

`call/cc` today is a `setjmp` in a C function. A continuation works only while
the capturing C frame is live: it can leave a computation, never re-enter
one. That rules out generators and coroutines, backtracking (`amb`), and
R7RS conformance for continuations.

The design that follows is the one Chez Scheme uses, from memory of Chez and
not checked against its source: **keep only the capture and re-entry of the
stack in the runtime, and write everything else in Scheme**, compiled by the
same compiler. A Scheme `map` is ordinary bytecode, so it puts no C frame
between a capture and a re-entry.

## What stays in C, what moves to Scheme

| Piece | Where | Why |
|-------|-------|-----|
| Capture and re-enter the VM frames and stack | C (`vm.c`) | It copies VM memory; Scheme cannot |
| Assignment conversion (boxes) | Compiler | A copy of the stack restores every unboxed slot, so an assigned local must be in a box |
| `dynamic-wind`, the wind list, `with-mutex` | Scheme | Re-entry must re-run `before` thunks; `with-mutex` locks again on re-entry |
| `map`, `for-each`, `vector-map` | Scheme | Each calls its argument; in C each is a barrier |
| `apply`, `call-with-values`, `values` | Small VM opcodes | A Scheme `apply` cannot call with a computed argument count |
| `with-exception-handler`, `guard`, `raise` | Scheme, later | R7RS gives the model; the largest and riskiest piece, so last |
| Generators, coroutines, `amb`, engines | A library | No VM work once the above exists |

Any C primitive that calls Scheme and holds state on the C stack (`sort`,
`atomically`, `call-with-port`, the `with-*-file` family, CAS rewrite rules,
the conditions system, ...) stays a C frame and a **barrier**: a continuation
captured under it can escape out through it, but re-entering it raises
`continuation-not-reentrant`, naming the primitive. The audit lists 104 such
functions in tiers; the list is a lower bound.

## The continuation object

Capture (`call/cc-full`, the prototype's name for it):

1. Close every open upvalue (they point into the VM stack). This is safe
   because a variable that is both captured and assigned is boxed.
2. Copy `vm->stack[0 .. sp)` and `vm->frames[0 .. frame_count)` to the heap.
   A frame's `slots` pointer is stored as an offset from the stack base.
3. Remember the VM it was taken on, the handler depth and the control-record
   depth.

Entry:

1. Refuse if it is entered on another thread's VM, or under a different
   handler or control-record depth than it was captured under (the wind
   rules, below, will replace the second refusal).
2. Replace the VM's stack and frames with the copy, push the values passed to
   it at the destination of the pending call of the top frame, and continue
   at the frame's `ip`.

A capture copies only what has run since the previous one and links to the
previous capture for the rest (see "Captures share" in `vm.md`), so it costs
what the top frames cost, not O(depth). Entering a continuation still copies
the whole stack back.

Two properties come out of the design and belong in the user documentation:

- A continuation captured at top level covers its own form: `(define r (+ 100
  (call/cc ...)))` followed by `(k 1)` in a *later* form re-runs the rest of
  the `define` and then returns from the form that called `k`. That matches
  the REPL today; a file loader cannot give "the rest of the program".
- State outside the VM is not captured: the thread-local state of the
  runtime (the MPFR precision, the current output port) is not restored.
  Parameters are (they live in `vm->param_bindings`).

### Frames entered from C and from native code

A frame made by `apply_arr` (a nested `vm_run`) or by native code
(`bcjit_enter`) has a C caller that a copied stack does not contain, and a
different stack layout from one the interpreter made (see
[`vm.md`](vm.md), "Execution state"). After a re-entry the result of such a
frame must go where the *VM caller's pending call* expects it. Two pieces
exist for that:

- `CallFrame::flags` has a `FRAME_FROM_C` bit, set where such frames are made.
- `chunk_pending_call(chunk, ip, &argc, &callee_slot, &global_ci)` walks a
  chunk's code to the instruction that ends at a saved `ip`. It returns 1 for
  `OP_CALL` and `OP_CALL_GLOBAL`, 2 for the tail forms (`OP_TAIL_CALL`,
  `OP_TAIL_CALL_GLOBAL`, `OP_SELF_TAIL_CALL`), 0 for any other instruction
  and -1 when `ip` is not an instruction boundary. It gives the argument
  count, whether the callee was pushed, and the global's constant index
  (`CHUNK_CALLEE_SELF` for a self tail call). A Debug build checks it
  against the real argument count at every sampled call from the
  interpreter and from native code, which also tests that the saved `ip` is
  the offset after the call in both.

C code that merely forwards a call (`bcjit_call`, `apply_arr`, `jit_invoke`)
is **transparent**: a continuation passes through it. Whether a C frame is
transparent is decided when a continuation is captured or entered
(`vm_frames_barrier`), from the caller's pending call: if its callee is a
bytecode closure the frame in between is plumbing; if it is a primitive such
as `map` it is a barrier. This costs nothing on the call path.

Entering a continuation from deeper in the C stack abandons the plumbing
frames with a `longjmp` to a `CTL_REENTRY` record that the outermost `vm_run`
pushes; a new dispatch loop installs the continuation. A restored frame that
was made from C is marked `FRAME_FIXUP`: when it returns, `pop_frame` also
removes its caller's pending operands and, for a tail call, returns from the
caller too. The entry is refused while an exception handler is installed
(the handlers keep their `jmp_buf` in the abandoned loops), when the
outermost `vm_run`'s record is not the newest control record (a primitive
that installed one, such as `call/cc`, is not plumbing), and while the
debugger is active.

### Native code

The bytecode JIT keeps every value in the frame's VM stack slots and pushes a
real `CallFrame`, so a native frame copies like an interpreter frame. After
re-entry it resumes **in the interpreter**: the native function that was
running is gone with the C stack, and the interpreter continues from the
saved `ip`. The first, normal return still goes through the native function.
This keeps behaviour independent of whether a function happened to be
compiled; a generator must not work cold and fail once it is hot.

The earlier source-based JIT pushed no `CallFrame` and could not be copied;
it was removed for that reason among others (see [`llvm-jit.md`](llvm-jit.md)).

### `dynamic-wind`, `with-mutex`, `atomically`

On re-entry the common prefix of the current and the target wind lists is
kept, the `after` thunks of the rest of the current list run (innermost
first), then the `before` thunks of the rest of the target list (outermost
first). That is the R7RS rule.

- `with-mutex` becomes `(dynamic-wind (lambda () (mutex-lock! m)) thunk
  (lambda () (mutex-unlock! m)))` in Scheme, so re-entry locks again. This is
  a decision, taken on 2026-12-19. It costs a closure and a `dynamic-wind`
  per call where there was one C call (`with-mutex` is on hot paths in
  `(curry websocket)` and `(curry ros)`; measure before and after with the
  same CMake options). Locking again blocks if another thread holds the
  mutex, and the data the lock protected may have changed while the
  computation was suspended; both are documented consequences.
- `atomically` stays a barrier. Re-entry would start a new transaction in the
  middle of the old computation, with the earlier reads and writes lost or
  duplicated.
- Every other C primitive that registers a C cleanup record stays a barrier.

## Plan and status

Each step is its own pull request; VM and compiler changes go through review.

| # | Step | Status |
|---|------|--------|
| 0 | Remove the source JIT backend, so there is one native backend | Done (#801 folded into #816) |
| 1 | Regression tests for what works today | Done (`continuation_expired`, `escape_restores`, `guard_reraise`, `after_thunk_unwind`, `exception_model`) |
| 2 | `CallFrame` mark for frames made from C, and `chunk_pending_call`, with a Debug check | Done (#819) |
| 3 | The continuation object; capture and re-entry for VM frames; barriers for everything else; `call/cc-full` as a separate name | Prototype passes 11 checks (re-entry, generator, `amb`, refusals); the PR is next |
| 4 | Native frames under a capture (the transparent-frame rule above) | Done in the step 4 PR |
| 5a | The core library (`src/core.scm`, loaded at start-up): `map`, `for-each`, `vector-map` in Scheme, and `map/par` | Done in the 5a PR |
| 5b | `apply` and `call-with-values` run their function as a VM frame (`OP_APPLY`, `OP_TAIL_APPLY`, `OP_VALUES_TO_LIST`); `map` and `for-each` over four or more lists and `vector-map` over three or more vectors; see "Step 5b" below | Done in the 5b PR |
| 5c-1 | `dynamic-wind` in Scheme and wind-list re-entry (see "Step 5c-1" below) | Done in the 5c-1 PR |
| 5c-2 | `with-mutex` in Scheme over `dynamic-wind`; the C module is `(curry sync-core)` under a Scheme library `(curry sync)` | Done in the 5c-2 PR |
| 6 | Make plain `call/cc` the full one, both at once (see decision 1 below); documentation: `language.md`, `vm.md`, `CHANGELOG.md` | Done in the step 6 PR |

Decisions for step 5 (2026-12-20): the core library is loaded from source at
start-up first, then measured, and then cached per user or built into a
shipped `.scc`; builds without LLVM accept the cost of one Scheme `map`;
`map` was first to stay automatic on the thread pool; later the same day it was
made sequential by default, with an explicit `map/par` and
`set-map-parallel-threshold!` to turn the automatic pool on (see "Isolation"
below).

### The compiler's boxing rule (step 3)

Copying the stack restores every unboxed slot, so a `set!` on an unboxed
local would be undone by each re-entry; a loop counting with such a variable
never ends. Main boxes only a local that a closure captures and a `set!`
assigns. Boxing every assigned local was measured at +52% (JIT) and +43%
(interpreter) on a function that does nothing but assign uncaptured locals,
and nothing on `bench_ci`. The rule chosen is: **box an assigned local when
its function contains a non-tail call.** Only a frame waiting for a call to
return can be restored from a copy, so a function with no call cannot be
captured while it runs and keeps its plain slots. A function that assigns and
calls still pays (+45% JIT, +22% interpreter on a body that is nothing but
`set!`).

### Decisions still open

1. **Plain `call/cc`: decided (Scáth, 2026-12-20): both at once.** A first
   try, `call/cc` as the full capture with an escape-only fallback when a
   barrier is on the stack at capture time, broke 22 tests, all of them
   escapes that work today: the full entry refuses to leave a C cleanup
   (`with-output-to-file`), to enter under other handlers, and to leave a
   `guard` body. So the fallback has to be at entry. Plain `call/cc` keeps
   its `setjmp` and `CTL_ESCAPE` record, and also takes the copy: a live
   continuation escapes exactly as before, and a returned one is entered from
   the copy. The price, before captures shared frames, was that every capture
   cost O(depth) (1.1 µs at depth 0, 88 µs at depth 10000, against 0.8 µs at
   any depth); with sharing it is about 1 µs at any depth. The other choices
   were a full-only `call/cc` whose entry also does everything an escape does
   (cleanups, handlers; faster but a large change in the riskiest code), and
   leaving `call/cc` escape-only.
2. **`map` over a long list.** The C `map` runs on the thread pool for one
   list of 8 or more elements (`map_par_threshold`). A Scheme `map` can keep
   that by calling a C pool primitive for that case, in which case a
   continuation captured in the function it calls is refused (workers have
   their own VMs; this is also true today). Or `map` becomes sequential and
   the parallel one is `map/par`, a breaking change that makes generators work
   through `map` on long lists. The pool is about 40% faster on a million
   elements.
3. **Interpreter-only builds.** With the JIT, a Scheme `map` is 23-38% faster
   than the sequential C `map`; in the interpreter it is level on closures and
   17-25% slower for primitives, two lists and short lists. A build with
   `BUILD_LLVM=OFF` pays that unless a helper is added.
4. **Where the library lives and how it loads** (next section).
5. **Error messages and backtraces from inside `map`.** A Scheme frame
   appears unless it is hidden; the messages for `(map car 5)` and for lists
   of different lengths will change unless they are copied exactly.
6. **A user who redefines `map`** must not break the library's own use of it
   (the cross-library `syntax-rules` rule in `CLAUDE.md`: a macro's expansion
   must only reference what it exports). The library must not look its own
   helpers up in the user's global environment.

## The core library

A library of Scheme source, compiled by the ordinary compiler, that is loaded
before user code and defines the global bindings `dynamic-wind`, `map`,
`for-each`, `vector-map`, `with-mutex` and what follows. Working name
`(curry core)`; not decided.

Constraints that shape it:

- A `define-library` body sees only what it imports, not even the core
  builtins. The library imports the C primitives it needs from a small
  C-defined library (the `%`-prefixed helpers such as `%memv` already exist
  as globals) and names its own helpers privately.
- It replaces builtins. `map` becomes a Scheme closure bound in
  `GLOBAL_ENV`, so the call sites in compiled code, the JIT's inline caches
  and the arithmetic taint rules all see a closure, not a primitive.
  `procedure?`, `disassemble`, `jit-compiled?` and the debugger must keep
  working on it.
- It must load fast. Every script pays for it.

### What 5a measured (2026-12-20)

`src/core.scm` is embedded in the binary (CMake turns it into a C string) and
read and compiled form by form at start-up, before `modules_seal_core()`, so
libraries see it as they see any builtin and a user's `(define (map ...))`
does not reach them. Loading eleven definitions takes **0.7 ms** (start-up
22.6 ms before, 22.8 ms after), far under the 5-15 ms estimated below, so
precompiling (options A and B) is not needed at this size. It is worth doing
again when the library grows (`dynamic-wind`, `with-mutex`).

What it costs at run time, Release, steady state, a procedure of one addition
(so the call overhead shows; a real function body shrinks the difference):

| | interpreter | with the JIT |
|---|---|---|
| `map`, 3 elements | +64% | +29% |
| `map`, 7 elements | +46% | +9% |
| `map`, two lists of 7 | +143% | +46% |
| `for-each`, 7 elements | +44% | +13% |
| `vector-map`, 3 elements | +156% | +114% |

**Isolation.** The definitions are compiled against a private copy of the
builtins (`core_library.c`), as a `define-library` body is, so a script that
redefines `reverse`, `car` or `apply` in the global environment does not change
what `map` does, for the script or for a library (found in review: with the
definitions in the global environment, `(define (reverse l) 'oops)` made `map`
return `oops`).

**`map` is sequential by default (Scáth, 2026-12-20, replacing the earlier
decision to keep it automatic).** A function running on a pool thread cannot
have its continuation re-entered from the calling thread, so an automatic pool
made a generator over `map` work for 4 elements and fail for 20. The pool was
also about 9 times slower than sequential for a cheap function, and hid data
races in functions that write shared state. Now `map` runs on the pool only
after `(set-map-parallel-threshold! n)` (one list of `n` or more elements,
not on a worker, not under a handler), and `map/par` always uses it.
`reduce` and `for-each/par` are unchanged. `map/seq` is the same procedure as
`map`.

This is more than the 17-25% measured before 5a (`bench_map_in_scheme.scm`,
a recursive `map` without the checks). The extra is the `%map-pool` call that
keeps the thread-pool path and the error messages, the `reverse` that keeps a
re-entered `map` from changing its earlier result, and the rest-argument
dispatch. Tried and not faster: recursion with a depth limit, filling a vector
in place and copying it. One thing that did matter: a `TAIL_APPLY` in a
function stops the JIT from compiling it, so the C fallbacks are in helpers.

### What loading costs today

Measured on this machine (Release, LLVM on, Apple Silicon), 2026-12-20:

| Program | Wall time |
|---------|-----------|
| `(display 1)` | 20 ms |
| `(import (scheme base))` | 20 ms |
| `(import (srfi 1))` | 20 ms |
| + `(srfi 19) (srfi 64)` | 30 ms |
| + six more SRFIs (nine in all) | 60 ms |
| the same nine plus `(curry csv) (curry matchable) (curry oop)` | 90 ms |

Cold and warm runs take the same time. The reason: **only the top-level
script is cached** (`~/.cache/curry/….scc`). A library file (`.sld`, or
a `.scm` reached by `import`) is searched for in the module path, **read,
macro-expanded and compiled on every run**; `--timings` shows the expansion
and the execution (which includes loading) and no compile step for a cached
script. The cost is roughly 5-7 ms per library of 100-150 lines. A core
library that `map`, `for-each` and `dynamic-wind` depend on would add that
cost to every program, including `curry -e 1`, unless it is precompiled.
(The size of the core library is not known yet; the estimate is a few
hundred lines, so 5-15 ms.)

### Options for precompiling

The tools exist: `curry -c file.scm -o out.scc` compiles to bytecode without
running, `curry file.scc` runs it, and a `.scc` carries a format version, the
curry version and (optionally) a source hash. What follows is a choice of
where the compiled core library lives and who loads it. Options A and B
work together; C is an addition to B.

**A. Cache libraries in the per-user cache, as scripts are.**
`load_scheme_module` would read and write `~/.cache/curry/<path>.scc` for each
library file, keyed on the source hash like a script. The library file is
evaluated form by form today and `define-library` self-registers while the
file runs, so the cache would hold the chunks of the file and running them
would register the library, as for a script. No build step; helps *every*
library, the core one included, from the second run on.
Costs: the first run after install still pays; a read-only `HOME` or a CI
container gets nothing; the cache is per user, so a system install does not
share it.

**B. Compile the core library at build time and ship the `.scc`.**
A CMake custom command runs the freshly built `curry -c` over
`lib/curry/core.sld` (and optionally every `lib/**/*.sld`) and writes the
result into the build tree; `install` puts the `.scc` files beside the `.sld`
sources. The loader prefers the shipped `.scc` when its version string and
format version match, and falls back to compiling the source otherwise.
Needs: a build ordering (the library depends on the `curry` target; a
cross-compile cannot run the new `curry`, so it falls back); a rule for
trust, because a shipped `.scc` read automatically is a new automatic
location, which #518 deliberately avoided for files beside source. A file in
the install prefix is as trusted as the binary there, but a prefix the user
can write needs the same thought as `HOME`. Validation can use the existing
checks (magic, versions, counts against the file size, `verify_chunk`) and,
for a shipped file, the source hash against the installed `.sld`.
Benefit: no first-run cost, no per-user state, works with a read-only home.

**C. Embed the compiled core library in the binary.**
The build produces the `.scc` bytes (as in B), turns them into a C array
(`xxd -i` or a CMake script) and compiles that into `curry`. At start-up the
runtime deserialises from memory, with no search of the module path and no
file read. This removes the file lookup and the trust question (the bytes are
in the executable) and means the core library cannot be replaced by editing
a file. Needs a two-stage build: a `curry` without the blob compiles the
library, then the final `curry` links it in (or a small separate host tool
does the compile step). Costs a larger binary and a build that is harder to
follow. Benefit over B is small for libraries that are not core; it matters
for the library every program loads.

**D. Load per binding, on first use.**
Register each exported name as a stub that loads and runs its definition when
first called. Cuts start-up cost to near zero for `dynamic-wind` or
`vector-map` in a program that never uses them. Costs: a stub in front of
the binding (a changed `procedure?` and `jit-compiled?` story), and the
first-call latency lands in the middle of the program. Probably not worth it
for four or five small functions.

**E. A heap image: snapshot the initialised environment.**
Chez does this (its boot files are heap images). It gives the fastest start
of all, and would be the right answer if start-up grows to hundreds of
libraries. It is a poor fit for curry's collector: the image holds absolute pointers and
the collector's own state, and ASLR moves them, so it would need a relocatable
object format that curry does not have. **Not recommended now.**

**F. Native code for the core library at build time.**
Translate the core library's bytecode to machine code with the bytecode
translator at build time and link or load the object. That removes the
interpreter-versus-JIT gap noted in open decision 3 for `map` and friends.
The translator has no ahead-of-time output path today (the old `.ll`/`.bc`
writer was removed because nothing called it), and the library would still
need the VM for refused opcodes. A later project, to be considered after B or C.

### Suggested order

1. **A**, because it helps every library, needs no build change, and shows how
   much of the cost is compiling versus loading. Measure again afterwards.
2. **B** for the core library, if start-up still shows. It is the smallest
   step that gives a first run with no compile.
3. **C** only if B's file lookup or trust question turns out to matter.
4. D, E and F are listed so the reasons they are not first are on record.

Whatever is chosen has to keep these properties, which the cache already
has: it is keyed on the version string, the format version and the build
ID (a hash of the compiler's sources), so a curry that compiles differently
does not load it (see [`compiler-ir.md`](compiler-ir.md)); a stale `.scc` must fall back to source
and never run; and a `.scc` that came with a source file must not run unless
it was named.

## See also

- [`vm.md`](vm.md) — the frames and control records this design copies and unwinds
- [`llvm-jit.md`](llvm-jit.md) — why a native frame can be copied
- [`compiler-ir.md`](compiler-ir.md) — the boxing pass and the `.scc` cache
- [`language.md`](language.md) — what `call/cc` guarantees today
- [`concurrency.md`](concurrency.md) — actors and the pool, which continuations never cross

## Step 5b: `apply` and `call-with-values` in the VM

`(apply f a ... list)` compiles to `OP_APPLY` (`OP_TAIL_APPLY` in tail
position). The handler flattens the arguments onto the value stack as an
ordinary call has them, then runs `f` the way `OP_CALL` does: a closure gets a
VM frame (a tail call reuses the frame), `call/cc-full` and full continuations
go through `vm_special_call`, and anything else is a primitive called
directly. Before this, `OP_APPLY` called `call_foreign`, which starts a nested
`vm_run` for a closure: a C frame a continuation cannot be copied through.

`(call-with-values p c)` compiles to `c p SWAP; CALL 0; VALUES_TO_LIST; APPLY 2`
(`TAIL_APPLY 2` in tail position), so the producer runs as an ordinary call
and the consumer through `OP_APPLY`. `OP_VALUES_TO_LIST` turns the producer's
result (a multiple-values object or one value) into a list. `let-values`,
`receive` and `define-values` compile to the same form. The old
`OP_CALL_WITH_VALUES` and `OP_TAIL_CALL_WITH_VALUES` handlers stay in the VM so
a cached `.scc` of an older compiler still runs; the format version is
bumped, so that case should not arise.

`map` and `for-each` over four or more lists, and `vector-map` over three or
more vectors, are Scheme loops over `apply` in `src/core.scm`, helped by the C
primitives `%cars`, `%cdrs` and `%lists-done?`. The C `%map-c` and
`%for-each-c` routes are gone (`map/par` falls back to the C sequential map,
`%vector-map-c` stays for the "not a vector" error).

Limits that remain:

- `apply` and `call-with-values` called as values (`(map apply fs argss)`,
  `(define my-apply apply)`) still go through the C primitive and a nested
  `vm_run`, so they stay barriers. Only a call written as `(apply ...)` or
  `(call-with-values ...)`, with the global name, is an opcode. Making the
  primitives special for `OP_CALL` as well is not done.
- A closure called through `OP_APPLY` is not given to its native code
  (`jit_invoke`): the number of arguments is only known at run time, and
  `chunk_pending_call` cannot classify a native frame under a call it cannot
  decode. It runs in the interpreter and `vm_maybe_jit` still counts the call.
  A tail `apply` never had the fast path. The cost measured with identical
  CMake options is within noise (see the PR).
- The value stack is bounded by an explicit check, because the handler writes
  the flattened arguments directly: a list longer than the stack raises
  `stack-overflow`. The call-depth limit is the VM's frame limit (1048576
  frames) now, so a recursion through `apply` raises `stack-overflow` at that
  depth, where it used to run out of C stack first.

## Step 5c-1: `dynamic-wind` and re-entry across wind frames

`dynamic-wind` is a Scheme procedure in `src/core.scm`:

```scheme
(define (dynamic-wind before thunk after)
  (before)
  (let ((w (%wind-push before after)))
    (let ((v (thunk)))
      (%wind-pop w)
      (after)
      v)))
```

`%wind-push` links a `WindFrame` (the same record the C version made: a control
record and `current_wind`) and returns it as a c-pointer token that the closure
keeps in the stack slot `w`. That slot, and a full continuation's copy of the
stack, are what keep the frame alive: the chain and the control records are
thread-local and not scanned. `v` may be a multiple-values object; it is handed
on as it is, as the C version handled its result. A raise or an escape still
runs `after` from the unwinder (`ctl_pop_to`) through the control record, so
`guard`, `call/cc` and `raise` behave as before. The thunk is a VM frame, so a
continuation captured in it copies.

A full continuation records the wind chain it was captured under
(`FullCont::wind`, `nwind`). The frames are immutable and chained by `prev`, so
the record is a pointer. On entry (`full_cont_enter`):

1. `wind_rewind_check` finds the newest frame the current and the target chain
   share. It refuses (before any thunk runs) when a frame being left or entered
   is a C primitive's cleanup (`with-output-to-string`, `with-mutex`, ...), when
   the frames being left are not the newest control records, or when the
   control-record depth the entry would give differs from the capture's.
2. `wind_rewind` runs the `after` thunks of the frames being left, newest first
   (the unwinder does it, as for an escape), then the `before` thunks of the
   frames being entered, oldest first, each with the frames outside it linked.
   The frames the chains share are not run (R7RS 6.10).
3. The copy replaces the stack as before.

The thunks run on the stack of the call that entered, so one that raises raises
there, with the chain in step at every point. The refusal for a different
exception handler is unchanged and comes before the thunks.

From deeper in the C stack (a nested `vm_run` or native code), the control
records above the outermost `vm_run`'s may now be Scheme wind frames: they belong
to no C frame, so they stay across the `longjmp`
(`ctl_only_scheme_winds_above`). Any other record above it still refuses.

Visible differences from the C `dynamic-wind`: a recursion through `dynamic-wind`
runs out at the VM's frame limit, not the C stack's; an error in a wrong-typed
argument names the procedure that was called (`(dynamic-wind 1 f g)` fails at
`(before)`); `dynamic-wind` is a closure (it prints as `#<procedure dynamic-wind>`).
Cost: measured with identical CMake options it is level with the C version.

Not done: `with-mutex` (5c-2), `atomically` and every C primitive with a cleanup
record stay barriers.

## Step 5c-2: `with-mutex`

A module name maps to one file, so a C module cannot also have a Scheme part.
`modules/sync/sync.c` is built as `(curry sync-core)` (`OUTPUT_NAME` in
`CMakeLists.txt`) and `lib/curry/modules/curry/sync.scm` defines `(curry sync)`:
it re-exports the C names and defines

```scheme
(define (with-mutex mutex thunk)
  (dynamic-wind (lambda () (mutex-lock! mutex)) thunk (lambda () (mutex-unlock! mutex))))
```

Re-entry of a continuation captured inside locks again (decided 2026-12-19).
Cost: two closures and a `dynamic-wind` for each call, about 0.2 microseconds
(300000 calls with a trivial thunk: 43 to 61 ms in C, 107 to 127 ms in Scheme,
identical CMake options). The websocket, ros and SRFI 18 libraries call it; each
call there does I/O or waits, which costs far more.

Differences from the C primitive: a mutex that is not a mutex fails with
`mutex-lock!`'s message; a thunk that is not a procedure fails after the lock is
taken and releases it (the C version checked first); and an unwinding `after`
thunk is skipped when the C stack is used up (#598), where the C cleanup always
ran. `with-read-lock`, `with-write-lock`, `once!`, `atomically` and the other C
primitives that register a cleanup record stay barriers.

An old installation keeps its `sync.so` next to the new `sync.scm`, and the
loader tries `.so` before `.scm`: remove `lib/curry/modules/curry/sync.so` (or
`.dylib`) after upgrading in place.
