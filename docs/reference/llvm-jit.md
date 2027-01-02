# LLVM JIT backend

When built with `-DBUILD_LLVM=ON`, Curry adds a tiered native-compilation
layer on top of the bytecode VM. A procedure that is called often is
translated from its bytecode to machine code, and later calls run that code.
The VM stays the reference: everything runs correctly on bytecode alone, and
`BUILD_LLVM` is off by default.

This page describes how the JIT works. For the bytecode it starts from see
[`vm.md`](vm.md); for how that bytecode is made see
[`compiler-ir.md`](compiler-ir.md).

| Procedure | Description |
|-----------|-------------|
| `(curry-llvm-available?)` | `#t` if the JIT backend is compiled in |
| `(jit-compile! proc)` | Compile a bytecode closure to native code now |
| `(jit-compiled? proc)` | `#t` if `proc` has native code (while the debugger or the profiler is active, calls still use bytecode) |
| `(jit-refusal-reason proc)` | A string saying why `proc` is not and will not be compiled; `#f` if it is compiled or has not been tried yet |
| `(jit-backend)` | Always `bytecode` (there used to be a second backend) |
| `(curry-jit-call proc)` | Compile a bytecode closure now, then call it with no arguments; any other procedure is just called |
| `(curry-jit-eval form)` | Compile `form` to bytecode and run it, as `eval` does; the JIT then compiles what it accepts as for any code |
| `(curry-llvm-dump-last)` | Print the LLVM IR of the last module compiled, when the process was started with `CURRY_JIT_KEEP_IR=1` |

## The idea

The JIT translates **bytecode, not Scheme source**. By the time a closure is
hot, the compiler has expanded every macro, resolved every variable to a
local slot, an upvalue or a global, and marked every tail call. The
translator has no view of its own on what a Scheme form means, so it cannot
disagree with the compiler, and it covers closures that capture variables,
code inside `define-library`, and everything macros produce.

**One chunk becomes one native function**

```c
val_t fn(int32_t argc, val_t *args, BcClosure *self)
```

that does what `vm_run` does for one `CallFrame` of that chunk.

**The native function keeps its state where the interpreter keeps it.**
Stack position `k` of the frame is `slots[k]` on the VM stack, not an LLVM
register. This costs some speed and buys a lot: the collector, an exception
unwind, a backtrace, the debugger and a nested call all find the frame the
way the interpreter would have left it. It also means a native frame is an
ordinary `CallFrame`, which is what lets a copied stack hold it (see
[`core-library-plan.md`](core-library-plan.md)).

## From a call to native code

```
OP_CALL / OP_CALL_GLOBAL / apply_arr   (vm.c, runtime.c)
   │  callee is a BcClosure
   ▼
closure has native code?  (cl->jit_val is a T_JITCLOSURE)
   │ yes, and depth < 512, and no debugger/profiler
   ▼
jit_invoke(cl, argc, args)  ───────────────►  native function
   │ no
   ▼
maybe_jit_bcc(cl)   count the call; at the threshold compile the chunk
   ▼
run on bytecode (a new CallFrame in vm_run)
```

### Where the state lives

| Field | Meaning |
|-------|---------|
| `Chunk::jit_calls` | Calls seen for this chunk. The threshold is **50** (1 with `CURRY_JIT=force`) |
| `Chunk::jit_shared` | The chunk's native code once compiled (a `T_JITCLOSURE`), or `#f` while it is being compiled or after it was refused |
| `Chunk::jit_refusal` | The reason, set once, first reason wins |
| `BcClosure::jit_val` | This closure's own pointer to the code: `#<void>` not tried, `#f` refused, a `T_JITCLOSURE` compiled |

A native function takes its closure as an argument, so **one compiled
function serves every closure of the chunk**. A closure made after its chunk
was compiled adopts the shared code at once (`jit_adopt_shared`) instead of
starting at zero calls: a closure created in a loop is often called once.

Only one thread compiles a chunk. The others stay on bytecode until the
result is stored; nobody retries a chunk that failed.

### When a call still uses bytecode

- `CURRY_JIT=off`;
- the call depth is at `JIT_CALL_DEPTH_LIMIT` (512): see "Calls and the C
  stack" below;
- the debugger or the profiler is active (they read bytecode frames);
- the chunk was refused.

## The translator

`src/llvm/bcjit.cpp`. Three passes over one chunk, then LLVM.

**Pass 1: decode.** Every instruction is decoded with its operands, the wide
opcodes folded into their narrow form. An opcode the translator does not
handle makes the chunk refuse with `JIT: opcode NAME is not supported yet`.
Operand and constant indexes are checked against the chunk.

**Pass 2: stack height.** The stack height before every reachable instruction
is computed from each instruction's pops and pushes, following jumps. It must
be the same on every path that reaches an instruction; a chunk where it is
not is refused. The compiler emits code with a fixed height at every point,
so this does not refuse compiler output. It does refuse a malformed chunk, so
the translator is safe on bytecode it did not see being made. Pass 2 also
gives `max_height`, the number of stack slots the function can use, checked
once at entry instead of at each push.

**Pass 3: emit.** One LLVM basic block per jump target. Each instruction
becomes a load, a store or a branch, or a call of a helper.

- **Loads, stores, branches** are inline: `LOAD_LOCAL`, `STORE_LOCAL`,
  `CONST`, `DUP`, `SWAP`, `POP`, `SLIDE`, `JUMP*`.
- **Everything else** is a call to a helper defined at the end of `vm.c`
  and declared in `bcjit_rt.h`. The helpers run the interpreter's own code
  (`load_global_cached`, `vm_bind_args`, ...), not a copy of it, so the
  two cannot drift.
- `vm->sp` is written before every helper call, so what the collector, an
  unwind or a nested call sees is what the interpreter would have left. It
  may lag the true height by at most 8 slots, because the collector scans the
  VM stack up to `sp` plus 16 slots of slack while native code pushes inline.
- The offset of the next instruction is stored in `frame->ip` before every
  instruction that is not pure, so a backtrace shows the right line. (The
  continuations work depends on this being exact: see step 2 in
  [`core-library-plan.md`](core-library-plan.md).)

After emission LLVM's verifier runs; a module that fails verification makes
the chunk refuse with the verifier's message.

### What is translated

| Opcodes translated | |
|---|---|
| Constants, literals | `CONST`, `CONST_W`, `TRUE`, `FALSE`, `NIL`, `VOID` |
| Variables | `LOAD_LOCAL`, `STORE_LOCAL`, `LOAD_UP`, `LOAD_GLOBAL`, `STORE_GLOBAL`, `DEF_GLOBAL`, `FIX_FREE` |
| Boxes (#448) | `BOX_LOCAL`, `UNBOX`, `BOX_SET` |
| Stack | `POP`, `DUP`, `SWAP`, `SLIDE`, `NOP` |
| Arithmetic and compare | `ADD`, `SUB`, `MUL`, `NUMEQ`, `LT`, `LE`, `GT`, `GE` |
| Pairs | `CONS`, `CAR`, `CDR`, `NULLP`, `PAIRP` |
| Control | `JUMP`, `JUMP_FALSE`, `JUMP_TRUE`, `CALL`, `CALL_GLOBAL`, `TAIL_CALL`, `TAIL_CALL_GLOBAL`, `SELF_TAIL_CALL`, `RETURN`, `CLOSURE` |

A chunk is **refused** if it uses any other opcode. What that means for
Scheme code, checked on the current build with `(jit-refusal-reason f)`:

| Compiles | Refused (stays on bytecode) |
|---|---|
| closures that capture variables, `set!` on captured variables, named `let` including non-tail self calls, `cond`, `case`, `do`, `call/cc` as an ordinary call, `not`, `eq?`, `eqv?`, `/`, `abs`, `vector-ref`, `string-length`, `display` (they compile as global calls) | `apply` (`APPLY`, `TAIL_APPLY`), `values` (`VALUES`), `call-with-values` (`APPLY`, `TAIL_APPLY`, `VALUES_TO_LIST`), and `guard` / `with-exception-handler` / `raise` (`PUSH_HANDLER`, `CALL_CC`, `RAISE`) |

The refused set is the biggest gap and the next thing to widen. The
exception opcodes need a `setjmp` in the compiled frame or a nested
`vm_run`; the plan is in the translator plan,
[`../archive/jit-bytecode-translator-plan-2026-11-15.md`](../archive/jit-bytecode-translator-plan-2026-11-15.md).

### Open-coded arithmetic

`+ - * = < <= > >=` and `car cdr null? pair?` are emitted as inline machine
code with the interpreter's helper as the slow path:

- the fixnum case tests both operands' tag bits (testing `a & b` alone is
  wrong: a fixnum and an immediate such as `'()` pass it);
- `+` and `-` use LLVM's overflow-checked intrinsics and fall to the helper
  (a bignum) on overflow;
- `car` and `cdr` test for a pair and read the field directly; anything else
  goes to the helper, which raises the error.

Nothing is checked when the code runs. The compiler emits these opcodes for a
call only when its head is bound to the core's own cell of the primitive
(`ir_emit.c`, "open-coding by binding"), and the core's cells never change
after startup (`set!` of a core or imported name is an error, and a `define`
of one makes a new cell that only code compiled after it sees). So a user's own
`+`, or a library's, is a different cell and its calls are ordinary calls; code
compiled before the definition keeps the built-in. There is no run-time guard,
no process-wide flag, and no difference between programs and libraries: every
chunk gets the inline code, and a call in tail position too. (Before this, the
opcodes checked the global on each execution, a one-way "arithmetic taint" (#118)
stopped native calls once a watched name was redefined, and only top-level
chunks got inline code.)

A library body that defines a core name itself gets its own: the body is scanned
for definitions first, and uses of that name, before the definition too, are
ordinary calls. A definition a macro makes is not seen by the scan; if an earlier
form open-coded the core's, the definition is refused (the earlier form was
already compiled to the built-in), as it is in an `environment` frame.
`(import (except (scheme base) car))` makes the name the library's own.

### Calls and the C stack

A call from native code goes through `bcjit_call`. If the callee already has
native code it is called directly; otherwise it goes to `apply_arr`, which
runs a nested `vm_run` on the C stack. A **tail call to the function itself
is a jump** to its first instruction. **Any other tail call is an ordinary
call followed by a return**, which uses C stack; `JIT_CALL_DEPTH_LIMIT`
(512, counted at two per native-to-native call) sends deep chains back to
bytecode, where `OP_TAIL_CALL` reuses its frame in constant C stack. Without
the limit, mutual tail recursion in native code would overflow the C stack.

A backward jump calls `bcjit_poll`, the interpreter's between-instructions
check, so Ctrl-C and thread interrupts work in a native loop.

### Exceptions

A raise is a `longjmp` to the handler in an enclosing `vm_run`. The handler
record restores `vm->frame_count` and `vm->sp`, both of which are in the
`VM` struct, so a native frame needs no cleanup code of its
own: it is already a `CallFrame` and its slots are on the VM stack. This is
the reason state lives in memory.

## The LLJIT session

`src/llvm/jit.cpp` owns one ORC v2 `LLJIT` instance for the process. A lock
serialises adding a module and looking up its symbol; threads building IR do
so outside the lock, and `curry_llvm_stop` waits for them at exit (#547:
LLVM's own global objects are destroyed by `exit()`, so a thread still
compiling then would crash).

- **Runtime symbols.** The helpers of `bcjit_rt.h` (and a few from
  `eval.h`) are registered with the session as absolute symbols, so
  generated code calls them by name.
- **Optimisation.** Each module is run through LLVM's default per-module
  pipeline at `-O1` before it is compiled. The module is small (one
  function), so this is cheap.
- **GC.** Values are in VM stack slots, which the collector scans (`vm_push_roots`
  pushes the used part of every live VM's stack and frames), so generated
  code needs no stack maps: `bcjit.cpp` emits no statepoints. The collector
  is conservative and never moves objects. `jit.cpp` still registers the `curry-statepoint` strategy
  and the stack-map reader (`gc_strategy.cpp`) when the session starts; they
  are left from the earlier source-based backend and nothing the translator
  emits uses them.
- **Profilers.** With `CURRY_JIT_PERF_MAP=1` each compiled function is named
  `scheme:name (file:line)` in `/tmp/perf-<pid>.map`.

## What is not compiled

`(jit-refusal-reason proc)` gives the reason. Three kinds:

- the chunk uses an opcode the translator does not handle (the table above);
- the chunk is malformed (stack height differs between paths, a jump into the
  middle of an instruction, a slot out of range, LLVM verification failed);
- `CURRY_JIT=off`.

A procedure is only tried after 50 calls, so a long loop inside a procedure
that is called once is not compiled. (`CURRY_JIT=force` compiles on the first
call; it exists for testing.)

## Environment variables

| Variable | Effect |
|----------|--------|
| `CURRY_JIT=on` | Default: compile a closure after 50 calls |
| `CURRY_JIT=off` | Never compile; `jit-compile!` does nothing |
| `CURRY_JIT=force` | Compile on the first call. For testing: everything the JIT accepts runs as native code from the start |
| `CURRY_JIT_LOG=1` | At exit, print to stderr how many chunks were compiled and how many were refused, by reason |
| `CURRY_JIT_LOG=2` | Also print one line for each chunk when it is compiled or refused |
| `CURRY_JIT_KEEP_IR=1` | Keep the LLVM IR of the last module so `(curry-llvm-dump-last)` can print it (it costs a print per compile) |
| `CURRY_JIT_PERF_MAP=1` | Write `/tmp/perf-<pid>.map` so Linux `perf` can name compiled procedures (see below) |
| `CURRY_JIT_BACKEND=…` | Ignored; a value other than `bytecode` prints a one-line warning |
| `CURRY_DEBUG_UNBOUND=1` | Not JIT-specific. When a global lookup fails, print the symbol, the chunk and its environment, and the chunk's bytecode before raising the error (#570) |
| `CURRY_DEBUG_COMPILE_SYM=name` | Not JIT-specific. The compiler logs each place it binds, drops or loads a variable called `name` (#570) |

To check a program for JIT bugs, run it with `CURRY_JIT=off` and with
`CURRY_JIT=force` and compare the output. `ctest` does this for a set of
core suites (`jit_force_*`); `CURRY_JIT=force ctest --test-dir build` does it
for all of them. Build both `BUILD_LLVM=ON` and `OFF`: the default is OFF,
and the code under `#ifdef BUILD_LLVM` is not compiled in a default build.

## Profiling native code with perf

The built-in profiler runs procedures as bytecode, so it does not measure
native code. On Linux, use `perf`:

```bash
CURRY_JIT_PERF_MAP=1 perf record -g ./build/curry program.scm
perf report
```

Compiled procedures appear as `scheme:name (file:line) [symbol]`. The setting
also keeps frame pointers in compiled code, which `-g` needs. The C runtime
needs them too: a Release build with GCC drops them, so configure it with
`-DCMAKE_C_FLAGS=-fno-omit-frame-pointer -DCMAKE_CXX_FLAGS=-fno-omit-frame-pointer`. The map file
stays in `/tmp` after the program ends, because `perf report` reads it then.
A child made by `fork` writes no map. macOS has no `perf`, and
Instruments does not read this file.

## History

There used to be a second backend that compiled hot closures from their
saved *source* form (`src/llvm/codegen.cpp`). The bytecode translator became
the default, was equal or faster on every benchmark, and compiled more code
(closures that capture variables, `define-library` bodies, macro uses). The
source backend, its selector `CURRY_JIT_BACKEND=source`, and the ahead-of-time
`.ll` / `.bc` writer (which nothing called) were removed. The plan and the
phases that made the translator fast are in
[`../archive/jit-bytecode-translator-plan-2026-11-15.md`](../archive/jit-bytecode-translator-plan-2026-11-15.md)
and [`../archive/b2b-jit-default-2026-11-29.md`](../archive/b2b-jit-default-2026-11-29.md).

## Speed

Typical speedups (Apple M-series, recursive and loop-heavy code):

| Benchmark | Bytecode | JIT | Speedup |
|-----------|----------|-----|---------|
| `(fib 25)` recursive | 54 ms | 9.2 ms | **5.9×** |
| `named-let` tight loop (10 000 iters) | 2.3 ms | 0.16 ms | **14×** |
| flonum arithmetic loop | 3.9 ms | 3.4 ms | 1.1× |

See [`../../examples/bench_jit.scm`](../../examples/bench_jit.scm) to run the comparison on your machine.

Build with JIT + Qt6 + all optional modules:

```bash
cmake -B build-release -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_LLVM=ON \
  -DBUILD_MODULE_QT6=ON \
  -DCMAKE_PREFIX_PATH="$(brew --prefix llvm);$(brew --prefix qt@6)"
cmake --build build-release -j$(sysctl -n hw.logicalcpu)
```

(`qt@6`'s prefix lacks `Qt6Config.cmake`; CMake falls back to `qtbase` automatically — see [`module-qt6.md`](module-qt6.md).)

## See also

- [`vm.md`](vm.md) — the VM the JIT sits beside
- [`compiler-ir.md`](compiler-ir.md) — how the bytecode is made
- [`core-library-plan.md`](core-library-plan.md) — continuations and the native frames
- [`benchmarking.md`](benchmarking.md) — full benchmark suites and real-time Grafana monitoring
- [`gc.md`](gc.md) — the GC the JIT runs alongside
