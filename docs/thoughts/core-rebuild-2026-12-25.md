# Rebuilding curry's core for 2.0 (target design, 2026-12-25)

Status: **phase 0 draft for Scáth.** Nothing in the core has changed. Section 9 (the benchmark gate) is built; everything else is a design. Section 11 lists the decisions that are needed before phase 1 starts; D1 and D2 were decided on 2026-12-25 (option B for both).

## 0. What this note is

On 2026-12-25 Scáth decided:
- to rebuild curry's innards (value representation, memory and collector, compiler, VM, control) using what Chez, Kaappi and other runtimes have learned. Nothing is copied from them; Kaappi is in Zig and no Zig comes into curry. The rebuild is in C;
- to keep the numeric tower and every other curry feature, with performance at worst the same, preferably better;
- to end with a clean core, without the historical workarounds, with performance, compliance and security in mind;
- to do this on **a separate long-lived branch, `pre-2.0`**, not on `main`;
- that the other large piece of work before 2.0 is **packages and modules** (`package-management-design.md`).

This note is the target: what the core should look like when 2.0 is released, which parts of it must be in 2.0 and which can follow, what it deletes, how each step is checked, and what Scáth has to decide. It builds on `architecture-direction-2026-12-20.md` (the measurements and weak points W1–W7, still valid) and on the two step 4 drafts of 2026-12-22 (`step4-allocation-across-cores-2026-12-22.md`, `step4-own-collector-design-2026-12-22.md`, which came onto this branch from the unpushed `docs/step4-allocator-design`). It does not repeat them; it puts them into one plan with one end state.

## 1. What 2.0 keeps

Unchanged in behaviour, and checked by the benchmark gate (section 9) at every step:
- **The numeric tower:** fixnums, bignums, rationals, flonums, complex numbers, quaternions, octonions, multivectors (Cl(p,q,r)), spinors, up/down tuples, matrices and tensors, MPFR numbers, intervals, surreal numbers, quantum values, symbolic values and the CAS, `D` and automatic differentiation, sexagesimal and cuneiform notation.
- **The Akkadian and cuneiform names**, and the Standard Babylonian error preambles.
- **The set theory**, the physics libraries (`sicm`, `spacetime`, `gravity`), and every `(curry ...)` library.
- **R7RS-small compliance**, the R6RS and SRFI libraries, and full multi-shot `call/cc` (merged 2026-12-20).
- **Concurrency as programs see it:** actors on OS threads with a shared heap, the work pool, `map/par`, STM, channels.
- **The C modules** (qt6, sqlite, image, and the rest), possibly rebuilt against a new interface (decision D2).

What changes is how these are carried out, and in a few places the C interface (section 8).

**Performance promise.** After each phase, every benchmark in `bench_ci`, `bench_wide`, `bench_numeric` and `bench_tower` is at worst as fast as before the phase, within noise (section 9). The exotic types keep their C code; the new core reaches it through the same slow path of generic arithmetic, with a few more type tests in front (section 6.1). They gain from smaller objects, allocation without a lock, and cheaper calls.

## 2. How the rebuild is done

**Decided 2026-12-25 (Scáth): rebuild in place, layer by layer, towards this written target, on the `pre-2.0` branch.**

The alternatives, for the record:
- *A new core from scratch, features ported afterwards.* This is how Cill was attempted; its design survived and its code did not. Curry has about 73,000 lines of C in `src/`, 24,000 in `modules/` and 43,000 lines of Scheme in `lib/`; the numeric tower, the CAS and the modules would all have to be ported before anything worked again.
- *Continue steps 1–4 of the architecture note as separate projects.* Each step would be designed on its own, and each would leave new special cases (the boxing rule, the barriers around `call/cc`, `compiler_classic.c` beside the IR are examples).

In place means: each phase replaces one layer, the ctest suite (about 330 tests) and the benchmark gate pass at the end of the phase, and the phase deletes what it replaced. At no point is there a curry that does not run.

### 2.1 The branch

- `pre-2.0` starts at `main` 1ed20143 (local, not pushed yet).
- **`main` stays 1.x.** Bug fixes go to `main` first, as now.
- **`main` is merged into `pre-2.0`** after every 1.x release, and before a phase starts. A fix to a layer that `pre-2.0` has already replaced is redone there or dropped, and the merge commit says which.
- Each phase is a series of PRs into `pre-2.0`, never stacked on each other. `pre-2.0` is green on CI (Linux and macOS, Debug) after every merge, as `main` is.
- Each PR runs the gate against the head of `pre-2.0` (section 9). A phase ends with a run against the 1.x release it started from.
- `pre-2.0` becomes `main` when 2.0 is released.

The risk of a long-lived branch is drift: every month that `main` moves on, merges get harder. The defence is to keep the phases short (each ends with the old layer deleted, so there is never a second copy of a layer to keep in step), and to merge `main` in often.

## 3. What must be in 2.0, and what can follow

Semantic versioning allows breaking changes only at 2.0. So: **every change that breaks an interface must be in 2.0. Everything else may follow in 2.x.** This keeps 2.0 as small as it can be.

| Must be in 2.0 (breaks an interface) | Can follow in 2.x (no interface change) |
|---|---|
| Value representation (D1) | Concurrent marking |
| Object layout: no `fwd`, headerless pairs (D1) | |
| The C interface for modules (D2) | |
| The `.scc` format (it changes with every layout change anyway) | Parallel marking |
| The macro expander, if it changes any expansion (D3) | More inlining, register allocation, unboxing |
| Redefinition rule for compilation units (decided 2026-12-22) | Precise scanning of curry's own objects |
| Errors raised where C barriers were (D5) | Moving more C into Scheme |
| Removing Boehm, if 2.0 does (D4) | Native compilation ahead of time for packages |
| The embedding API (`CurryVMState`, GC roots) | Hot reload of libraries |

The second column is most of the speed work. 2.0 needs only the first column, plus enough of the second to meet the performance promise.

**In 2.0 by choice, though it breaks no interface: segmented stacks** (D6, changed 2026-12-25). `call/cc` is curry's worst group (about 110× Chez), and speed is the goal.

## 4. What other runtimes teach

**The rule (Scáth, 2026-12-25): keep whatever is faster.** Each part is chosen by measurement, whether it is curry's existing code or another runtime's design. Where curry is already faster (its stack VM against Kaappi's register VM; GMP bignums), curry's part stays.

Summarised from the conversation of 2026-12-25 and the sources in section 13. Each line says what curry takes and what it leaves.

**Chez Scheme.**
- *BiBOP segments:* memory in segments that each hold one kind of object, so the segment says what the object is. This lets pairs and flonums have no header. **Taken** (section 6.2).
- *Low tag bits in the pointer:* a pair, a flonum, a closure or a symbol is recognised from the value itself, without reading memory. **Taken** (D1, option B).
- *Thread-local allocation areas, no lock on the fast path.* **Taken.**
- *A copying generational collector.* **Not taken:** it needs exact roots and it moves objects; curry's C code relies on neither (the generational backend was removed in October for this reason, `../archive/generational-gc-removal.md`).
- *cp0 inlining, closure optimisation, a compiler that sees a library or program as one unit.* **Taken** (sections 6.3, 6.4).
- *C as a leaf: primitives that take procedures, or save and restore state, are written in Scheme.* **Taken** (section 6.5).
- *Segmented stacks for continuations (Hieb, Dybvig, Bruggeman 1990).* **Taken, in 2.0** (D6).
- *Cooperative safe points: threads meet at known points for a collection.* **Taken** (S2 in the step 4 draft).

**Kaappi** (Zig, 2026; read 2026-12-25 at e911ed7b).
- *Native compiler:* direct calls to known procedures with guaranteed tail calls, inline fast paths for `+ - * < = null?`, whole-program knowledge of which globals are never redefined. On `fib` its native code runs in 6.5 s, against 2.71 s for Chez and about 41 s for curry on the same machine. **Taken** as the shape of the native back end (section 6.4).
- *Bytecode VM:* register-based, 175 s on `fib`, about 4× slower than curry's stack VM. **Not taken:** curry keeps its stack VM.
- *One heap per thread, values deep-copied between threads.* Kaappi's own measurements: 6.5–9× with 8 workers where data splits, 0.2–0.8× (slower than one thread) where every worker reads the same large data, and it is adding shared side heaps back. **Not taken:** curry's simulations share large data.
- *Generations without moving (a generation bit and a survival count), a remembered-set flag per object so that a container is recorded once.* **Taken** for 2.x (section 6.2).
- *A thread state for "in native code" that the collector does not wait for.* **Taken** (section 6.6).
- *Debug tools: freed objects marked so that the marker stops on them, a quarantine of freed slots in stress builds, out-of-memory injection, fuzzing.* **Taken** (section 7).
- *Precise roots, no stack scanning.* **Not taken:** most of Kaappi's GC postmortems are rooting bugs, and curry's C modules hold values in local variables.
- *NaN-boxing (48-bit fixnums, no flonum allocation).* An option for D1, not chosen here.

**GHC, OCaml 5, Go.**
- *GHC's non-moving old generation with concurrent marking and a snapshot-at-the-beginning write barrier (Gamari and Dietz, 2020).* **Taken, in 2.x.** It suits a heap where most objects never change after they are made.
- *OCaml 5 (Sivaramakrishnan et al., 2020):* per-domain pools for each size class; concurrent major heap; it tried a minor heap per thread with a read barrier and went back to a short stop-the-world minor collection because the read barrier broke C code. **Taken:** no read barrier, ever.
- *Go:* concurrent mark-sweep, no moving, a pacer that decides when to start marking, stacks scanned one thread at a time. **Taken, in 2.x** (the pacer). Its per-thread handshakes are not: short pauses are enough for now (decided 2026-12-29).

**Erlang.** Per-process heaps and copied messages: the only design with no global pause at all. **Not taken** as the model (as Kaappi shows, it makes shared data slow); an actor with a private heap may be an option later.

**Cill** (curry's own abandoned rewrite; `cill_spec.pdf`).
- *A precise, moving collector with LLVM statepoints.* **Not taken:** the same reason as Chez's collector. Curry's `src/llvm/gc_strategy.cpp` is a leftover of this plan and is deleted (section 7).
- *Two IR levels: a high one (macros expanded, modules resolved) and a low one (closure-converted, A-normal form, allocation explicit).* **Taken** (section 6.3).
- *Complex numbers, quaternions and octonions held as LLVM vectors (`<2 x double>`, `<4 x double>`) in compiled code.* **Taken, in 2.x**, as the fast path for those types in native code.
- *Reload: new definitions affect only code compiled after them; already compiled code is not changed.* This is the rule Scáth chose on 2026-12-22, and it is what makes library reload and packages fit compilation units (section 6.8).

## 5. Where curry stands today

Measured 2026-12-25, `main` at 1ed20143, Release with `BUILD_LLVM=ON` and `BUILD_FFI=ON`, all 57 r7rs-benchmarks run once from the internal disk, divided by the local Chez 10.4.1 times of the architecture note:

**curry = 11.2× Chez** (geometric mean).

This corrects `flat-closures-2026-12-21.md` section 7.2, which gave 8.37× (corrected there since): that figure was divided by the upstream `results.Chez` file, which was measured on another machine (#941). The saved results of that run give 11.9×.

Kaappi on the same machine and suite: section 10 (about 3× slower than curry overall, up to 7× faster on calls with fixnums).

The kinds of work, from the architecture note, still apply: calls and fixnum arithmetic about 15×, allocation about 14×, floating point about 10×, `call/cc` about 120×, the C-side work (bignums, strings, the reader) near Chez.

## 6. The target, layer by layer

### 6.1 Values

Today: `val_t` is a 64-bit word with a 2-bit tag (`src/value.h`): heap pointer, 62-bit fixnum, character, other immediates. Every heap object, a pair included, starts with a 16-byte `Hdr` (`type`, `flags`, and `fwd`, unused since October). Testing whether a value is a pair or a flonum reads memory.

Target (D1, option B, decided 2026-12-25): **more tag bits, and the commonest types recognised from the value alone.** Objects are 16-byte aligned (the collector's size classes are multiples of 16), so 4 low bits are free. A layout to start from:

| Low bits | Meaning |
|---|---|
| `xxx0` | fixnum, 63 bits (or `xx00` for 62 bits, as today) |
| `0001` | pair (no header; car and cdr) |
| `0011` | flonum (no header; one double) |
| `0101` | closure |
| `0111` | symbol |
| `1001` | other heap object (with a header) |
| `1011` | character |
| `1111` | other immediate (`#t`, `#f`, `'()`, ...) |

The exact layout below is a sketch, to be fixed in phase 1 step 4. A tagged value on a stack points inside its object, which the conservative marker already treats as a pointer to the object (interior pointers, section 5.6 of the step 4 draft), so tagging does not weaken stack scanning. What it buys:
- `pair?`, `flonum?`, `fixnum?` and `procedure?` (for closures) are a mask and a compare, with no memory read. In native code, `car` after a `pair?` test needs no further check.
- Pairs are 16 bytes and flonums 16 bytes (today 48 under Boehm, 32 with the own collector of the step 4 draft).
- Every other type keeps a header, reduced to 8 bytes (`type` and `flags`).

Generic arithmetic becomes: two fixnums, inline with an overflow check; two flonums, inline (unboxed inside compiled loops); anything else, the existing C tower, unchanged. That is how the exotic types stay at least as fast: the code that does their work does not change, and the path to it gains one or two tag tests while it loses a header read and a global lookup.

### 6.2 Objects and memory

The collector is the one in `step4-own-collector-design-2026-12-22.md`, revised for step 3 in `own-collector-design-2026-12-26.md`, with two changes that follow from 6.1:
- **Typed segments.** A segment holds one size class and one kind; for pairs and flonums the kind is the type, so they need no header. The conservative marker learns an object's type from its segment.
- **No `fwd`, no `GC_FORWARDED`, no move/pin classes.** The collector never moves objects, so the `GC:MOVE`/`GC:PIN` comments in `src/object.h`, `CURRY_NEW_PINNED` (44 uses) and the forwarding word all go.

What the draft already settles, and this note keeps: segments of 64 KB to start, allocation per thread with the one global lock taken once per segment, lazy sweep (allocated bits := marked bits), a large-object space, conservative scanning of stacks and registers, finalizers on a queue, `gc.h` as the only way in.

In 2.x, without interface changes: generations by mark bits (a minor collection stops at old objects; a remembered set fed by a write barrier and a scan at promotion, one flag per object so that a container is recorded once); then concurrent marking of the old generation with a snapshot barrier, with short pauses at its start and end. Per-thread handshakes (no moment at which all threads are stopped together) are not planned for 2.x: short pauses at the start and end of marking are enough for now (decided 2026-12-29, Scáth).

The write barrier is needed from the first generational step. It is not an interface change if every store into a heap object already goes through `GC_WB`/`gc_wb_slot` or a primitive. **Phase 1 audits that** (it was plan step 2 in October), so that 2.x needs no new rule for C modules. The rule, with object and scratch memory, is D8.

### 6.3 Front end

Today: the reader, then macro expansion interleaved with compilation, in two compilers (`compiler_classic.c`, 3,119 lines, and the IR path, `ir_lower.c` and `ir_emit.c`), with `compiler_ir_checks.c` comparing them. The macro expander (`syntax_rules.c`, `syntax_case.c`) renames identifiers; its gaps are behind #863, #862, #866, #883, #782 and the CLAUDE.md rule that an exported macro's helpers must also be exported.

Target:
1. **Reader** (unchanged).
2. **Expander**: one expander, hygienic across libraries, that produces fully expanded core forms. `syntax-rules` is defined on top of it. Akkadian and cuneiform names, for special forms *and* procedures, are resolved here, to the binding they name: an Akkadian call to `+` is then the same call as the English one (today it is not, #940).
3. **High IR**: the core forms with every variable resolved to a binding (local, unit-level, imported, or global for the REPL), every library a **compilation unit**. Passes: inlining (cp0-style, within a unit), constant folding, assignment conversion (boxing of assigned captured variables, which exists), closure conversion (flat closures, which exist), and **type recovery** (as Chez's `cptypes`): within a procedure, a type test or a check that an earlier test or operation already proved is removed, for example the second `pair?` on the same value, or the fixnum check after `fixnum?`.
4. **Low IR**: closure-converted, A-normal form, allocation explicit, safe points placed (loop heads and procedure entries).
5. Two back ends from the low IR (6.4).

`compiler_classic.c` is deleted when the IR is the only path; `compiler_ir_checks.c` goes with it. The differential tests that compare execution modes (VM against native) stay.

**Compilation units** (decided 2026-12-22, the Chez rule): inside a library or a program, an imported binding is immutable and a binding the unit never assigns is known to the compiler; calls to it are direct and can be inlined. A redefinition at the REPL, or of an imported name, takes effect in code compiled after it.

### 6.4 Back ends

- **VM** (kept): the stack VM, generated from the low IR instead of from S-expressions. It stays the baseline for the REPL, `eval` and debugging. Kaappi's register VM measured 4× slower than curry's on `fib`, so the architecture note's "no register-VM rewrite" stands.
- **Native**: LLVM, from the low IR, per procedure, not per bytecode chunk. Values in registers; direct calls with guaranteed tail calls (`tailcc`, `musttail`) for known procedures; the inline fast paths of 6.1; flonums unboxed inside a procedure; safe-point checks at loop heads and entries. This replaces `src/llvm/bcjit.cpp` (the bytecode-to-LLVM translator) and `jit.cpp`.
- **When native code is made**: at first, as today, when a procedure becomes hot. In 2.x, also ahead of time for a library (a package can ship it, section 6.8).
- **`.scc` format**: rewritten for the new IR and layout. It keeps the loader's verifier (#518), and records the hashes of every library a unit imports, which ends the stale-cache problem of #859.

### 6.5 Control

Today: C primitives that call back into Scheme start a nested `vm_run` (104 C functions in the audit); continuations captured under one cannot be re-entered (`CTL_REENTRY` records, escape-only fallbacks); there are 23 `setjmp` sites.

Target, **C as a leaf** (W6 of the architecture note): every primitive that takes a procedure, or that saves and restores state, is written in Scheme over small C primitives. The audit (`core-library-and-ffi-audit-2026-12-19.md`) lists 104 such C functions; `map`, `for-each`, `vector-map`, the folds and `dynamic-wind` are already in Scheme (`src/core.scm`). What is left: tier 2 (loops over a procedure), tier 3 (save state, run a thunk, restore: ports, parameters, precision), and tier 4 (`with-exception-handler`, `raise`, the condition system).

What remains a C entry into Scheme, by design, and stays a barrier to re-entering a continuation (D5):
- a new thread's start (actors, the work pool, futures, watchers);
- macro transformers run during compilation;
- the symbolic engine's rule application (`sx_rule_try`);
- `atomically` (decided 2026-12-19);
- FFI callbacks (C code that calls a Scheme procedure).

Continuations move to **segmented stacks** in 2.0 (D6): the stack is a chain of segments, and capturing a continuation splits the chain at the current frame instead of copying frames, so its cost no longer depends on stack depth (Hieb, Dybvig and Bruggeman, 1990). Until phase 4 delivers them, today's VM-frame copying (complete since 2026-12-20) stays.

### 6.6 Threads

- One shared heap, as today.
- Allocation per thread (6.2).
- Collections stop threads **cooperatively** (S2 of the step 4 draft): the VM checks at calls and backward jumps, native code at loop heads and entries, the allocator at every slow path. A thread that blocks, or that runs a long C call (an FFI call, a large GMP multiplication), marks itself as **in native code** first; the collector scans it from the state it saved and does not wait for it.
- The thread-local `vm` pointer (17 thread-local variables in headers today) is passed to compiled code in a register instead of being read through `_tlv_get_addr`.

### 6.7 The C interface

Today about half the C modules use only the public `include/curry.h` (an opaque `curry_val`, constructors, predicates, accessors) and half include internal headers (`object.h`, `vm.h`, `eval.h`, `gc.h`). Every layout change in this note breaks the second half.

Target (D2, option B, decided 2026-12-25): **modules use `curry.h` only.** It grows what the second half needs (allocation of module-owned objects with a type tag and a finalizer, registering a root, parking a thread around a blocking call, raising errors with the Akkadian preamble), and carries an interface version that the loader checks. Internal headers are for `src/` only. This is also what native packages need: a package compiled against `curry.h` 2.0 keeps loading in 2.x. What the modules use today, and what `curry.h` must add: `phase1-module-interface-survey-2026-12-25.md`.

### 6.8 Packages and modules

The package design (`package-management-design.md`) and this rebuild meet in four places:
- **A library is a compilation unit** (6.3), so a package's libraries are compiled once and cached per library, with the imports' hashes in the cache key (6.4).
- **Native packages build against `curry.h` 2.0** (6.7). The interface version is part of the package's lock entry.
- **Reload.** The package design says upgrading a package means restarting curry, because the module registry cannot unload. With the redefinition rule of 6.3, reloading a library is defined: new definitions affect code compiled after the reload. Making it work is 2.x; 2.0 must not rule it out.
- **FFI-first packages** rely on FFI callbacks for some libraries. Under C as a leaf a callback is a C entry into Scheme (6.5), allowed, with a continuation barrier at the entry.

Both pieces of work need the module loader; whichever starts first owns the change, and the other rebases on it.

## 7. What the clean core deletes

Counted on `main` at 1ed20143. Each line names the phase that removes it (section 12).

| What | Where | Why it exists | Phase |
|---|---|---|---|
| `Hdr.fwd`, `GC_FORWARDED`, `vis_forwarded`, `hdr_fwd` | `src/object.h` and 4 uses | the moving generational GC, removed in October | 1 |
| `GC:MOVE`/`GC:PIN` classes, `CURRY_NEW_PINNED` vs `CURRY_NEW` (44 and 59 uses) | `src/object.h`, everywhere | the same | 1 |
| 70 direct Boehm calls outside `gc.[ch]`; Boehm itself | `src/`, `modules/` | Boehm as the collector | 1 |
| `T_CLOSURE` (reserved, unused) | `src/object.h` | the deleted tree-walker | 1 |
| `src/llvm/gc_strategy.cpp`, statepoint options (16 references) | `src/llvm/` | the precise-GC plan of 2026-08 | 3 |
| `compiler_classic.c` (3,119 lines), `compiler_ir_checks.c` | `src/` | the IR was added beside the old compiler | 2 |
| `Chunk.uses_local_macro` (set, saved in `.scc`, never read) | `src/chunk.h`, `scc.c`, `compiler.c` | a guard for the source-level JIT (#114), whose reader went when that JIT was removed | 2 |
| The renaming macro expander and its workarounds; the CLAUDE.md rule on exporting a macro's helpers | `src/syntax_rules.c`, `syntax_case.c` | non-hygienic `syntax-rules` across libraries | 2 |
| Akkadian procedure names as separate global bindings | `src/builtins_curry.c` (`AKK_PR`), `src/modules.c` | aliases added at run time, not compile time (#940) | 2 |
| `src/llvm/bcjit.cpp` (800 lines), `jit.cpp` | `src/llvm/` | native code made from bytecode | 3 |
| Nested `vm_run` from C (the audit's 104 functions, less the D5 entries), `CTL_REENTRY`, escape-only fallbacks, most of the 23 `setjmp` sites | `src/vm.c`, `runtime.c`, primitives | C calling back into Scheme | 4 |
| The thread-local `vm` pointer on the hot path | `src/vm.h` | one VM per thread, found through TLS | 3 |

Not deleted, and named so that nobody deletes them by mistake: the `CurryVMState` embedding API (it changes, section 3), the GC stress mode, the `.scc` verifier, the Akkadian error preambles.

The rebuild also adds Kaappi's debug tools to the stress mode: freed objects marked so that the marker stops on them, a quarantine of freed slots, and out-of-memory injection.

## 8. What breaks

Each is a decision in section 11.
1. **C modules** that include internal headers must move to `curry.h` (D2). Out-of-tree modules that call Boehm directly stop building (D4).
2. **The fixnum range** may change (D1): `greatest-fixnum` and `fixnum?` near the limits. R7RS does not fix the range; curry's own tests may.
3. **`.scc` files** from 1.x are not loaded; they are rebuilt from source (they already miss on every rebuild, since #860).
4. **Macros** that depend on today's renaming (`'k` becoming `k2` inside nested `syntax-rules`, #863) expand differently (D3).
5. **Code that patches a global** from another library stops affecting code already compiled (decided 2026-12-22).
6. **Re-entering a continuation through a remaining C entry** (section 6.5) is an error, as now; through any other primitive it works.
7. **The embedding API** (`CurryVMState`, root registration) changes with the collector.

## 9. The benchmark gate (built)

Built on branch `docs/core-rebuild` (commit 33b30918):
- `tests/bench_tower.scm`: the 21 benchmarks for the values that `bench_numeric.scm` did not reach (octonions, multivectors in Cl(3,0,0) and Cl(4,1,0), spinors, intervals, sexagesimal and cuneiform text, symbolic values, `D` on numbers and on symbols, tuples, matrices, tensors, quantum values, and one loop written with English and with Akkadian names).
- `tools/bench-compare --gate`: builds both versions with the same CMake options, alternates them, and exits with status 1 if any benchmark is slower by the threshold (default 5%) with the two sets of runs not overlapping, or if a benchmark that the base version runs is missing in the new one (it raised, or was removed).

**The rule for every PR into `pre-2.0`:**

```sh
tools/bench-compare pre-2.0 . --gate --rounds 7 \
  -D BUILD_LLVM=ON -D BUILD_FFI=ON -D LLVM_DIR=/opt/homebrew/opt/llvm/lib/cmake/llvm
```

A PR that fails the gate either is fixed, or says in its description which benchmark is slower, by how much, why, and in which later phase it comes back. Scáth accepts or refuses that.

**At the end of each phase**, in addition:
- the whole r7rs-benchmarks suite from `/Users/yvain/bench` (the geometric mean against local Chez must not rise);
- `tests/bench_blackhole.scm` at 1, 2, 4 and 10 threads (scaling must not fall; phase 1 must raise it);
- peak resident memory on `bench_wide` and the black hole benchmark (must not rise by more than 10% without a reason written down);
- the gate on Linux (Docker or the Fedora machine) as well as macOS;
- **a breakdown of the remaining gap to Chez by group** (calls, allocation, floating point, `call/cc`, C-side work), with the sampler's profile of the slowest benchmark of each group, so that the next phase starts from the largest measured cost, not a guess.

**The Chez baseline** is Chez Scheme 10.4.1 on the same machine at its default optimisation level, as the r7rs-benchmarks harness runs it (`results.ChezLocal`, from the architecture note's run of 2026-12-20). Chez's unsafe mode (`optimize-level 3`) is never the comparison: curry checks types and so does the baseline.

The gate already shows one result that 2.0 must change: `alias-akkadian` takes 76 ms where `alias-english` takes 44 ms (#940). After phase 2 the two must be equal.

## 10. Kaappi on the same machine

Measured 2026-12-25: r7rs-benchmarks, one run each, from the internal disk. Kaappi 0.27.1 at e911ed7b, built with Zig 0.16.0 as ReleaseSafe (the build its releases use), native (`kaappi compile`) and VM. Curry `main` 1ed20143, Release, LLVM and FFI on. Divided by local Chez 10.4.1.

**Geometric mean over the 48 benchmarks that all three finished: curry 9.98×, Kaappi native 27.8×, Kaappi VM 36.8× Chez.**

Kaappi native did not finish 8 benchmarks (`compiler`, `dynamic`, `equal`, `mazefun`, `scheme`: compile errors; `fibc`, `maze`, `parsing`: crashes); the VM did not finish 2 (`ack`, `parsing`: crashes). Curry finished all 57.

| Group | Benchmarks (curry / Kaappi native, × Chez) | Reading |
|---|---|---|
| Calls with fixnums, known procedures | `fib` 14.5 / 2.4, `tak` 14.2 / 5.3, `ack` 48.0 / 7.0, `tail` 5.0 / 1.2, `ntakl` 13.1 / 12.5, `ctak` 110 / 81 | Kaappi native wins, by up to 7×: direct calls with guaranteed tail calls and inline fixnum operations. This is W1 and W3 of the architecture note, and phase 3's target. |
| Allocation, lists, vectors | `nqueens` 10.7 / 59.9, `destruc` 11.5 / 88.8, `puzzle` 13.9 / 92.2, `array1` 5.0 / 30.2, `sum` 6.1 / 80.2 | Curry is 4–13× faster. Kaappi's native times are close to its VM times here: its compiler handles only part of these programs. |
| Floating point | `fibfp` 9.3 / 11.0, `sumfp` 8.7 / 18.6, `mbrot` 4.5 / 11.3, `fft` 6.9 / 14.5, `pnpoly` 7.3 / 22.7, `ray` 11.1 / 13.3 | Curry is faster on every one, although Kaappi never allocates a flonum (NaN-boxing). NaN-boxing alone does not win; unboxing in the compiler (D1 = B, phase 3) is the route. D1 stands. |
| Bignums, strings, I/O | `pi` 0.9 / 214, `chudnovsky` 3.1 / 154, `string` 0.4 / 8.3, `read1` 5.1 / 4.1, `cat` 12.6 / 11.6 | GMP keeps curry at or ahead of Chez; Kaappi's own bignums are far behind. |

ReleaseFast instead of ReleaseSafe: `mbrot` on the Kaappi VM 40.3 s instead of 55.9 s (28% faster). The ReleaseFast build had no runtime library for native compiling, so native code was not compared; the conclusions do not change.

**What this means for the plan.** Kaappi is a source of designs, not a speed target: its native call path shows what phase 3 should do for call-heavy code, and its collector's debugging tools are worth copying (section 7). Its overall speed is about 3× behind curry's, and curry's own target remains Chez.

## 11. Decisions for Scáth

**D1. Value representation.**
- *A. Keep the 2-bit tags; shrink the header to 8 bytes.* For: the smallest change; fixnums stay 62 bits. Against: pairs and flonums still need a header and a memory read to test; pairs 24 bytes at best.
- *B. 4 low tag bits, headerless pairs and flonums in typed segments (Chez's approach; section 6.1).* For: the type tests that dominate list and float code need no memory read; pairs and flonums 16 bytes; flonums unboxed in compiled loops by the compiler. Against: every place that tests a type by reading `Hdr.type` for pairs and flonums changes (mostly behind macros already); fixnums become 63 or 62 bits depending on the layout chosen.
- *C. NaN-boxing (Kaappi's approach).* For: no flonum ever allocates, in every tier, with no compiler work. Against: fixnums shrink to 48 bits or so, so exact integer code (the CAS, sexagesimal arithmetic, rationals) promotes to bignums much sooner; a pointer has only 48 bits; tags for pairs must live in the high bits.
- *Assessment: B.* It gives most of C's float gain in compiled code without narrowing fixnums, which the exact-arithmetic side of curry uses heavily. Kaappi's float results (section 10) are the test of this: if Kaappi native is far ahead of curry on `fibfp`, `sumfp`, `nbody`, `mbrot` and `fft` only because of NaN-boxing, the assessment should be revisited before phase 1.
- **Decided 2026-12-25 (Scáth): B.** Section 10 supports it: curry is already faster than Kaappi native on every float benchmark, so nothing there argues for NaN-boxing.

**D2. The C interface for modules.**
- *A. Modules may keep including internal headers.* For: no work now. Against: every layout change breaks them again; packages cannot promise compatibility.
- *B. `curry.h` only, extended, with an interface version (section 6.7).* For: the core can change in 2.x without breaking modules; native packages get a stable target. Against: 13 in-tree modules (counted 2026-12-25: f64vector, future, json, jupyter, lsp, mcp, neo4j, plplot, profiling, qt6, rpi, sync, typedvec) move to `curry.h`; `curry.h` grows.
- *Assessment: B,* done in phase 1, before the layout changes, so that the layout change touches only `src/`.
- **Decided 2026-12-25 (Scáth): B.**

**D3. The macro expander.**
- *A. Keep the renaming expander and fix its bugs one by one.* For: least work. Against: the cross-library hygiene gap stays; Akkadian names stay a run-time matter.
- *B. A new expander with sets of scopes (Flatt, 2016), in C.* For: hygiene across libraries by construction; fast start-up; no bootstrap problem. Against: a large new piece of C.
- *C. The same, written in Scheme, compiled into a shipped image (as Chez and psyntax do).* For: a smaller C core; the expander benefits from the compiler. Against: curry must build itself from a previous build (a bootstrap image in the repository); start-up depends on loading that image.
- *Assessment: B for 2.0;* C is possible later, once native compilation ahead of time exists, without changing the interface.
- **Decided 2026-12-27 (Scáth): B.** It comes before step 1 (`closed-units-2026-12-27.md`, C4). Details in `expander-design-2026-12-27.md`.

**D4. The collector** (the five open questions of the step 4 draft, section 12, still open):
1. skip option B (an allocator under Boehm)? *Recommended: yes.*
2. S2, cooperative safe points? *Recommended: yes* (section 6.6).
3. try Whippet first, or write our own? *Recommended:* write our own, because typed segments (6.2) need control of the segment format; Whippet's design is a reference.
4. scan only curry's own images for global data? *Recommended: yes.*
5. Boehm's future: *recommended:* removed in 2.0. 2.0 is the version where a removal is allowed; keeping it as an option means keeping two collectors and the move/pin distinction.
- **Decided 2026-12-26 (Scáth): all five as recommended,** with the reasons updated in `own-collector-design-2026-12-26.md` section 10: skip option B; S2; our own collector, Whippet as a reference; scan only curry's own images; Boehm removed in 2.0. Decided at the same time, from that note: scratch memory, pairs and flonums in segments of their own from step 3 (C1, C2); no extra byte per object (C3); bump allocation within free runs (C4).

**D5. What stays a C entry into Scheme** (section 6.5): the list there, or fewer? *Recommended: that list.*

**D6. Continuations:** segmented stacks in 2.0 (phase 4), with VM-frame copying until then. **Decided 2026-12-25 (Scáth),** changed from the first draft's "segmented stacks in 2.x": they change no interface, but `call/cc` is the largest gap to Chez and speed is the goal.

**D7. The order of phases** (section 12): as proposed, or the front end first? *Recommended: as proposed.*

**D8. The write-barrier rule** (raised by the phase 1 audit, `write-barrier-audit-2026-12-25.md`). About 580 of the 937 stores through a pointer go into headerless `gc_alloc` memory: compiler and IR state, record specs, algebra scratch arrays.
- *A. A barrier on every store into collected memory.* For: one rule with no exceptions. Against: about 700 edits, mostly in the compiler and the CAS; every new C function must remember it.
- *B. Objects only, plus a scratch kind.* Object memory (`gc_alloc`, `CURRY_NEW*`, and arrays that belong to an object) needs the barrier on every store after the object is filled in. Scratch memory (`gc_alloc_scratch`: short-lived working memory) is never promoted, is scanned by every minor collection while reachable, and needs no barrier. For: about 100 stores to fix; the rule matches how the IR arena already works. Against: minor collections scan live scratch memory; the scratch allocation sites must be found and moved.
- **Decided 2026-12-25 (Scáth): B.** The rule is in `src/gc.h` and `docs/reference/gc.md`; `tools/wb-audit.py` checks it.

## 12. Phases

Each phase: PRs into `pre-2.0`, the gate on every PR, the end-of-phase checks of section 9, and the deletions of section 7.

**Phase 0 (this note).** The target design and the benchmark gate. Exit: Scáth's decisions D1–D7 (D1, D2, D4, D6 and D8 decided; D3, D5 and D7 open).

**Phase 1. Values, objects and memory.**
1. `gc.h` as the only way into the collector (no behaviour change, on Boehm). The write-barrier audit.
2. Modules onto `curry.h` (D2).
3. The own collector behind a build option, passing the whole test suite under both collectors, macOS and Linux, Debug and Release, and stress mode.
4. The value representation and layout (D1), on the own collector only. Boehm removed (D4.5).
Exit: the gate against 1.x, black hole scaling at least 2.1× at 10 threads (what 16 KB Boehm blocks gave on macOS) on macOS and Linux, no slower on one thread.

**Phase 2. Front end** (can run beside phase 1; it touches different files).
1. The new expander (D3), Akkadian names resolved in it.
2. Compilation units and the high IR as the only path; `compiler_classic.c` deleted.
Exit: R7RS and library tests pass; #863, #862, #866, #883, #782 and #940 closed; `alias-akkadian` equal to `alias-english`.

**Phase 3. Back ends.** The low IR; the VM generated from it; native code per procedure with inline fast paths, **inline allocation** (a bump of the thread's segment pointer and a limit check, the collector called only when the segment is full) and **inline safe-point checks** (a load and a branch, no call); `bcjit.cpp` and `gc_strategy.cpp` deleted.
Exit: the call-heavy and float groups of r7rs-benchmarks at least 3× faster than at the start (a target, to be revised with phase 2's numbers); allocation and safe points inline in native code, with no call on the fast path.

**Phase 4. Control.** Tiers 2–4 of the audit into Scheme; nested `vm_run` gone from the normal path; segmented stacks (D6).
Exit: no `CTL_REENTRY`; the remaining barriers are exactly D5's list; `ctak` and `fibc` within 5× of Chez.

**2.0 release.** Then 2.x: generations, concurrent marking, ahead-of-time packages, reload. (Per-thread handshakes were dropped from 2.x on 2026-12-29: short pauses are enough for now.)

No time estimates yet. Phase 1 step 3 and phase 3 are the large ones.

## 13. Risks

- **Scope.** Two large pieces (this and packages) before 2.0, with one person reviewing everything. Section 3 keeps 2.0 to the interface-breaking part; phases end with deletions so that nothing is kept twice.
- **Drift** between `main` and `pre-2.0` (section 2.1).
- **A phase that cannot meet the gate.** The own collector could be slower than Boehm on one thread at first; the gate catches it, and the phase does not end until it is fixed or Scáth accepts a written exception.
- **Linux.** The 16 KB Boehm block experiment worked on macOS and aborted on Linux (4 KB pages). Every phase ends with the gate on Linux.
- **The Cill precedent.** A design that was never tested under real implementation pressure can hide hard parts. This note's answer is that every phase replaces working code and must keep the test suite green; a phase that finds a hard part changes this note first.

## Sources

- R. K. Dybvig, D. Eby, C. Bruggeman, *Don't Stop the BiBOP*, IU TR 400, 1994.
- R. Hieb, R. K. Dybvig, C. Bruggeman, *Representing Control in the Presence of First-Class Continuations*, PLDI 1990.
- O. Waddell, R. K. Dybvig, *Fast and Effective Procedure Inlining*, SAS 1997.
- M. Flatt, *Binding as Sets of Scopes*, POPL 2016.
- B. Gamari, L. Dietz, *Alligator Collector: A Latency-Optimized Garbage Collector for Functional Programming Languages*, ISMM 2020.
- K. C. Sivaramakrishnan et al., *Retrofitting Parallelism onto OCaml*, ICFP 2020.
- Kaappi, https://github.com/kaappi/kaappi at e911ed7b: `docs/dev/memory.md`, `docs/dev/llvm-backend.md`, `docs/dev/thread-value-sharing.md`, `docs/dev/lessons-learned.md`, `benchmarks/gate/results/`.
- Cill, `cill_spec.pdf` (Scáth's abandoned rewrite), sections 2, 3.5, 27 and 28.
- curry: `architecture-direction-2026-12-20.md`, `step4-allocation-across-cores-2026-12-22.md`, `step4-own-collector-design-2026-12-22.md`, `core-library-and-ffi-audit-2026-12-19.md`, `package-management-design.md`, `../archive/generational-gc-removal.md`, `../reference/gc.md`.
