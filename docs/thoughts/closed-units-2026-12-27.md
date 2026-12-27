# Step 1: closed compilation units, in detail

Status: **decided 2026-12-27** (section 7: C1 = A, C2 = A, C3 = A, C4 = B). Nothing in the code has changed. Step 1 waits for the new expander (D3). This is step 1 of `architecture-direction-2026-12-20.md` (weak point W1), and phase 2, item 2 of `core-rebuild-2026-12-25.md`. The redefinition rule was decided on 2026-12-22 (the Chez rule: a redefinition is allowed and takes effect only in code compiled after it). This note fixes the rest before any code is written.

Measurements are from `pre-2.0` at 1edbb36e (after #973), Release with LLVM and FFI, own collector, on the internal disk.

## 1. Summary

- Each global binding becomes a **cell**: a small object holding one value. Compiled code holds the cell itself, so reading a global is one load. The per-chunk cache, the version check and the cache lock all go.
- An import binds the importer's name to the **exporter's cell**, not to a copy of its value. That is what R7RS says, and it fixes a departure: today an importer does not see a later `set!` by the library it imported from.
- The core's procedures (`car`, `+`, `<` …) sit in **immutable cells**. When a name resolves to one at compile time, the compiler knows exactly which procedure it is, with no check when the code runs. Then `+` can be open-coded everywhere, in tail position and inside libraries, and the global "arithmetic was redefined" flag goes.
- A **library** and an **R7RS program** (a file that starts with `import`) become compilation units: the whole unit is expanded before any of it is compiled. A binding that the unit defines once and never assigns is **known**, and a call to it can go straight to its code.
- The REPL, `eval`, and scripts without an `import` stay form by form, as now. They still get cells and the open-coded core.

## 2. What the code does today

### 2.1 Globals

- A library has its own root frame (`EnvFrame`: arrays of symbols and values). Top-level code uses `GLOBAL_ENV`, which also holds the core's procedures, in the same frame as the program's own definitions.
- A global reference compiles to the symbol, stored in the chunk's constants. At run time `load_global_cached` (`src/vm.c`) checks the chunk's `glob_cache` entry against the root frame's `version`, which changes when a name is added or the frame grows. On a miss it searches the frame and refills the entry under a spinlock.
- `define` of a name that exists overwrites the value in place, so every piece of code sees it at once (late binding).
- An import copies each value into the importer's frame (`define_import` in `src/modules.c`). A library that imports `(scheme base)` gets a copy of about 800 core bindings.

### 2.2 Open-coded primitives

- `ir_emit.c` open-codes 14 names (`car`, `cdr`, `pair?`, `null?`, `cons`, `+`, `-`, `*`, `=`, `<`, `<=`, `>`, `>=`, `%cons`) when the name is not shadowed by a local variable. It decides this by the symbol's name.
- Because the name can be redefined at any time, the VM checks at every use that the binding still holds the original primitive (`open_coded_unary1`/`open_coded_binary2`), after a full `load_global_cached`.
- A call in **tail position** is never open-coded. If `+` has been redefined as a Scheme procedure, the open-coded fallback cannot reuse the frame, which would break proper tail calls for a redefined `+`.
- The JIT inlines a fixnum fast path for these opcodes (`fast_binary` in `bcjit.cpp`) only when `inline_ok()`: the chunk is top-level code (not a library) and no top-level `set!` or `define` has ever replaced one of the arithmetic names (`jit_arith_tainted`, a process-wide flag). Every native call also tests that flag (`bcjit_call`).

### 2.3 What this costs

`fib 39` as a top-level script (`(+ (fib (- n 1)) (fib (- n 2)))` in tail position):

| Variant | Time | Note |
|---|---|---|
| As written | 4.00 s | `+` in tail position: a generic call to `prim_add` |
| `+` moved out of tail position (`(let ((a (+ …))) a)`) | 3.08 s | `+` open-coded, JIT fixnum path |
| The second variant inside a `define-library` | 7.32 s | no JIT fast path in libraries |
| Chez 10.4.1, r7rs-benchmarks `fib` (fib 40, five times) | 2.71 s | for scale: curry takes 32.2 s, 11.9× |

Where the time goes (main thread, `sample`, share of samples):

| | As written | Out of tail position | In a library |
|---|---|---|---|
| Generated code | 27% | 32% | 14% |
| Call protocol (`bcjit_call`, `bcjit_enter`, `vm_bind_args`, `memmove`, `bcjit_leave`) | 49% | 59% | 22% |
| `load_global_cached` | 11% | 7% | 14% |
| Generic arithmetic (`prim_add`, `num_add`, `num_lt`, `num_cmp`, `bcjit_binary` …) | 8% | 0 | 50% |
| `jit_arith_tainted` | 2% | 2% | 0 |

So three things cost time, and step 1 can remove two of them:
1. **Global lookups** and the guards around them: 7–14%. Cells remove them.
2. **Arithmetic that is not open-coded**: in tail position (23% of fib's time) and in every library (more than half). Immutable core cells make open-coding always valid.
3. **The call protocol**: about half the time. Each Scheme call from native code goes native → C (`bcjit_call`) → native, then pushes a VM frame and copies the arguments (`bcjit_enter`). Known procedures (section 3.4) let native code skip the first part. The rest needs step 2, which compiles whole procedures with arguments in registers.

`tak`, `ack` and `cpstak` have the same shape (calls of globals with fixnum arguments); they are 12×, 45× and 34× Chez's time.

### 2.4 Code that depends on late binding

I searched `lib/`, `tests/` and `examples/` for `define` or `set!` of one of the 810 core procedure names:

- 39 top-level `define`s and 71 `set!`s. Nearly all are a test's own helper that happens to be called `log`, `trace`, `filter`, `square` or `self`, defined first and used after. They work the same under the new rules.
- `tests/core_library_tests.scm` redefines `car`, `map` and others and checks that the core and libraries **do not** see it. That holds, more simply, under the new rules.
- **Two checks rely on late binding** of a core name. `tests/jit_bytecode_tests.scm` lines 165–171 and 314–321 do `(set! car …)` and `(set! + …)` and expect code compiled earlier to call the replacement. Under the decided rule that changes, and these two checks change with it (decision C3).
- No library in `lib/` assigns a core procedure name. (I did not check assignments of names imported from other libraries; piece 1 will report any as a compile-time error under C3 = A.)

## 3. The design

### 3.1 Cells

A cell is a headed object, `{Hdr; val_t value; uint32_t flags}`, 16 or 24 bytes, never moved (the collector does not move objects). Flags: *immutable* (core procedures, and every binding seen from an importer), *known* (section 3.4), *unbound*.

A root frame maps symbols to cells. The map changes only when a new name is bound; compiled code never consults it at run time. It keeps today's lock-free seqlock for the compiler's lookups.

The compiler resolves every global reference to a cell when it compiles the reference, and puts the cell in the chunk's constants:
- `OP_LOAD_GLOBAL`: load `cell->value`; if it is the unbound marker, raise "unbound variable". The test is left out when the compiler knows the cell is bound.
- `OP_STORE_GLOBAL`: store into `cell->value` (atomic, relaxed, plus the write barrier). The compiler refuses an immutable cell (section 3.3).
- A reference to a name that is not bound yet creates an unbound cell in the frame, which a later `define` fills. This keeps forward references working, at the REPL and in form-by-form scripts.

`glob_cache`, `glob_cache_lock`, `GlobCacheEntry`, the frame version checks in the VM, and `jit_arith_tainted` all go.

### 3.2 Imports share cells

`(import (lib))` binds each imported name in the importer's frame to the library's own cell, seen through an immutable reference, so the importer cannot assign it. `(scheme base)` and the other core aliases bind names to the core's cells: no 800-value copy per library.

- A library that `set!`s its own exported variable is now seen by its importers, as R7RS requires.
- An Akkadian or cuneiform alias can be a second name for the same cell. An Akkadian call to `+` then compiles to exactly the English one, which removes part of #940.

### 3.3 Definition and assignment

At the top level of a REPL, an import-less script or `eval`:
- `define` of a name whose cell belongs to this environment assigns that cell. Redefining your own procedure at the REPL keeps working everywhere, as today.
- `define` of a name currently bound to an **imported or core** cell makes a new cell for this environment and binds the name to it. Code compiled before keeps the old cell (the decided Chez rule).
- `set!` of a name bound to an imported or core cell: decision C3.

Inside a library or a program, R7RS already says that assigning or redefining an import is an error; decision C3 covers whether curry reports it.

### 3.4 Units and known bindings

A unit is expanded as a whole before any of it is compiled. Then the compiler knows, for each binding the unit defines, whether anything in the unit assigns it or defines it a second time. A binding defined once by `(define (f …) …)` or `(define f (lambda …))` and never assigned is **known**:
- Its cell is marked known (and immutable from outside, as every import is).
- A call to it from the same unit compiles to `OP_CALL_KNOWN cell`. The VM skips the type test of the callee. The JIT, when the cell already holds a closure with native code, calls that code directly, with no stop in `bcjit_call`.
- Within a unit, the IR inliner (`ir_emit_inline_call`) may inline small known procedures. Today it inlines only local procedures.

Calls into another unit go through the cell, one load, and a generic call. Step 1 bakes no fact about another unit into compiled code, except about the core, which is part of the build ID. So the stale-cache problem of #859 gets no worse, and nothing cross-unit has to be invalidated.

### 3.5 Open-coding by binding

The compiler open-codes a call when its head resolves to the core's immutable cell for that primitive, not when the symbol has the right name. Then:
- the run-time guard goes (there is nothing to check);
- tail position is open-coded too (the redefined-`+` case cannot reach this code: a redefined `+` is a different cell, and its call compiles as an ordinary call);
- the JIT's fast paths apply in libraries and after any redefinition, because they are no longer guarded by a process-wide flag;
- type recovery later (step 2) can rely on `pair?` meaning `pair?`.

### 3.6 Threads and actors

Actors share `GLOBAL_ENV`. A cell's value is one word: a load or store is one relaxed atomic access, as `gslot_load`/`gslot_store` are today. The per-chunk cache and its spinlock, which exist only because the cache is shared between threads (#162), go. A new name still takes the frame's seqlock, but only the compiler reads the map.

### 3.7 `.scc`

A cell cannot be written into a file. A global reference is written as (environment, name). The loader resolves it to a cell when it loads the file, in the same way as the compiler does. The known flag and open-coding decisions are recorded in the bytecode itself (`OP_CALL_KNOWN`, `OP_ADD`), and they depend only on the unit and the core, both covered by the cache key. The format version goes up (allowed on `pre-2.0`).

### 3.8 What this removes, and what it adds

Removed: the per-chunk global cache and its lock; the version checks on global access; the run-time guard on each open-coded primitive; the rule that a tail call is never open-coded; the rule that library code gets no fast paths; the process-wide "arithmetic was redefined" flag, and its test on every native call; the copy of about 800 core values into each library; the Akkadian aliases as separate bindings. About 140 lines in `src/` touch these today (`vm.c`, `env.c`, `chunk.c`, `stm.c`, `runtime.c`, `bcjit.cpp`), and each has its own comments about races and stale entries.

Added: one object kind (the cell), one opcode (`OP_CALL_KNOWN`), a link step when loading `.scc`, and one distinction a coder can see: a library or program is compiled as a whole; the REPL is not. Chez, Racket and R6RS make the same distinction.

## 4. What changes for a coder

| Code | Today | After |
|---|---|---|
| Redefine your own procedure at the REPL | seen everywhere | same |
| `(define car …)` at the REPL or in a script | seen by everything, including code compiled earlier | seen by code compiled after it (decided 2026-12-22) |
| `(set! car …)` at the top level | as `define` | decision C3 |
| A library `set!`s its exported variable | importers keep the old value | importers see the new value (R7RS) |
| A library or program `set!`s an imported name | changes its own copy | decision C3 |
| A procedural macro in a library or program calls a procedure defined earlier in the same unit, at expansion time | works | decision C2 |
| `eval`, `environment`, `interaction-environment` | dynamic | same |

## 5. Pieces of work (each its own PR, each with the gate)

1. **Cells.** Frames map symbols to cells; global references compile to cells; imports share cells; caches and versions removed; `.scc` writes references and links them at load. Expected: the 7–14% of `load_global_cached` goes. Behaviour change: C1 and C3.
2. **Open-coding by binding.** Immutable core cells; open-coding decided by the cell; guards, the tail-position exception, `inline_ok()`'s library test and `jit_arith_tainted` removed. Expected: fib as written about 4.0 → 3.1 s; fib in a library about 7.3 → 3.1 s.
3. **Units.** Whole-unit expansion for libraries and programs (C2); the assignment analysis; known cells; `OP_CALL_KNOWN` in the VM and a direct native call in the JIT; the inliner allowed on known procedures. Expected: part of the call protocol's share (the `bcjit_call` part, about a fifth of fib's time); I will measure it, not promise it.
4. Then step 2 (procedures compiled from the IR, arguments in registers), which removes the rest of the call protocol.

Piece 1 and piece 2 do not depend on the new expander (D3), and nor does piece 3: it uses today's expander over a whole unit. So step 1 could come before D3, but it comes after it (C4 = B).

## 6. Risks

- **Whole-unit expansion changes when macros run** in libraries and programs (C2). A macro that calls, at expansion time, a procedure defined earlier in the same unit stops working. I found none in `lib/` or `tests/` (the `syntax_case_tests.scm` helpers are defined inside the transformer), but code outside this repository may do it.
- **Two compilers.** Both `compiler_classic.c` and the IR path emit global references, so piece 1 changes both. `compiler_ir_checks.c` compares them and will catch a difference.
- **Forward references at the REPL**: a name used before it is imported has an unbound cell, and a later `import` must fill that cell, not bind a new one. Otherwise earlier code would raise "unbound variable" for a name that is now bound.
- **The JIT's direct call assumes the callee's native code stays valid.** It does today: native code is never freed while a closure refers to it.

## 7. Decisions

**C1. Global bindings as cells, imports sharing the exporter's cell.**
- *A. Cells (recommended).* For: one load per global, no cache, no lock, no version; R7RS semantics for imported variables; the base for open-coding and known calls. Against: every global reference site in both compilers and the VM changes; `.scc` needs a link step.
- *B. Keep value copies and the version-checked cache; add flags beside them.* For: smaller change. Against: keeps the check on every access and the copy semantics that R7RS does not allow; open-coding still needs a guard.

**Decided 2026-12-27 (Scáth): A, cells.**

**C2. What is a unit.**
- *A. Libraries and R7RS programs (a file that starts with `import`) are units; the REPL, `eval` and import-less scripts stay form by form (recommended).* For: matches R7RS, where a program and a library body are each one body; the r7rs-benchmarks are programs; a plain script keeps working exactly as now. Against: a script gets known calls only if it starts with `import`; a procedural macro in a unit cannot call a procedure defined in that same unit at expansion time (R6RS has the same rule; put the helper in a library).
- *B. Every file is a unit.* For: known calls everywhere. Against: also changes the macro timing for plain scripts, which are the most common curry files and the place where people experiment.
- *C. No units: guess and invalidate.* Treat a binding as known while it has been assigned only once, and throw away native code that relied on it when it changes (as JVMs do). For: no change to when macros run. Against: invalidation in a multi-threaded runtime is hard to get right; it gives no compile-time knowledge to the IR inliner and to type recovery, which step 2 needs; it is the opposite of the decided Chez direction.

**Decided 2026-12-27 (Scáth): A, libraries and R7RS programs.**

**C3. Assigning an imported or core binding.**
- *A. A compile-time error everywhere, including the REPL, with a message that says to use `define` to make your own (recommended).* For: R7RS says it is an error; one rule everywhere; it can never silently do something different from what it seems to. Against: `(set! car …)` at the REPL stops working; the two `jit_bytecode_tests.scm` checks change to test the new rule.
- *B. An error in units; at the REPL and in import-less scripts, `set!` acts as `define` (new cell, later code only).* For: the REPL stays forgiving. Against: `set!` would sometimes create a binding, and whether it does depends on where the name came from.
- *C. A warning, then as B.* For: softer for existing code. Against: the rule is still split, and warnings get ignored.

**Decided 2026-12-27 (Scáth): A, an error everywhere.**

**C4. Order relative to the new expander (D3).**
- *A. Step 1 now, on the current front end (recommended).* For: none of the pieces needs the new expander; the gains (fib −23%, libraries 2.4×) come early; the new expander will produce core forms that the same cells and units consume. Against: the global-reference code in `compiler_classic.c` changes, and is later deleted anyway.
- *B. D3 first.* For: work in `compiler_classic.c` is not wasted. Against: D3 is still open and large; the speed-ups wait for it.

**Decided 2026-12-27 (Scáth): B, D3 first.** Step 1 is built on the new expander, so the global-reference code is written once, in the path that stays. Pieces 1 to 3 of section 5 keep their order.

## 8. How to reproduce

Builds and scripts as in `value-layout-2026-12-27.md`. The fib variants:

```scheme
;; as written
(define (fib n) (if (< n 2) n (+ (fib (- n 1)) (fib (- n 2)))))
;; + out of tail position
(define (fib n) (if (< n 2) n (let ((a (+ (fib (- n 1)) (fib (- n 2))))) a)))
;; the second inside (define-library (fibl) (import (scheme base)) (export fib) (begin ...))
(display (fib 39)) (newline)
```

Profiles: `sample PID 2 -mayDie`, "Sort by top of stack", main thread only. The bytecode: `,asm fib` at the REPL. The survey of section 2.4 matched `(define NAME`, `(define (NAME` and `(set! NAME` against the procedure names in `src/editor_symbols_gen.h`.
