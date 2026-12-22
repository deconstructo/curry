# The compiler and its IR

How Scheme source becomes bytecode: the passes, the tree IR between them, the
box pass for assigned variables, and the `.scc` cache. For what the bytecode
does when it runs see [`vm.md`](vm.md); for how it becomes machine code see
[`llvm-jit.md`](llvm-jit.md).

The compiler and the VM are the only evaluator. There is no tree-walking
`eval()`: `eval`, `load`, `import`, the REPL and `-e` all go through the
passes below.

## The pipeline

```
 source text
     │  reader.c                         read: text → S-expression (val_t)
     ▼
 S-expression
     │  compile()   compiler_classic.c   dispatch on the head of each form
     │  classify_head()                  special form? macro use? call?
     │     └─ macro use ──► syntax_rules.c / syntax_case.c   expand, then classify again
     ▼
 IR tree (IRNode, in an arena)
     │  ir_lower()  ir_lower.c           S-expression → IR, desugar let/let*/letrec/named let
     │  ir_optimize()  ir_lower.c        fold constant tests, simplify and/or
     │  ir_emit()   ir_emit.c            IR → bytecode; resolves variables; inlines small lambdas
     ▼
 Chunk  (bytecode + constant pool + line table + debug info)
     │  scc.c                            serialise to ~/.cache/curry/….scc
     ▼
 vm_run()  vm.c                          interpret; hot Chunks → native code (llvm-jit.md)
```

The file layout, as compiled today:

| File | Holds |
|------|-------|
| `compiler.c` | Compiler lifecycle (`init_compiler`), the emit/scope/local/upvalue helpers, the public entry points (`compiler_compile`, `compiler_compile_script`), and the box pass (below) |
| `compiler_classic.c` | `compile()`, `classify_head()` and the pre-IR `compile_*` family. It still compiles every form the IR does not lower |
| `ir.h`, `ir.c` | The `IRNode` types and the arena |
| `ir_lower.c` | `ir_lower_*` and `ir_optimize` |
| `ir_emit.c` | `ir_emit` and the local inliner |
| `compiler_ir_checks.c` | The differential self-checks (see "How the IR was introduced") |
| `compiler_internal.h` | The `Compiler` struct and the symbols the files above share |

Each `lambda` gets its own `Compiler`, linked to its parent through
`enclosing`, and its own `Chunk`. A top-level form is one `Chunk`; every
lambda inside it is a `Chunk` stored in the outer chunk's constant pool and
turned into a closure by `OP_CLOSURE`.

## Scope model

A name resolves, at compile time, to one of three things:

1. **Local**: found in `c->locals[]`. A slot of the current frame:
   `OP_LOAD_LOCAL`, `OP_STORE_LOCAL`.
2. **Upvalue**: found in an enclosing `Compiler`. The inner lambda's chunk
   records `[is_local, index]` pairs; `OP_CLOSURE` copies the captured
   values into the closure from them (flat closures). `OP_LOAD_UP`; a
   captured variable that is assigned is boxed, and a `set!` stores into
   the box.
3. **Global**: everything else. `OP_LOAD_GLOBAL`, `OP_STORE_GLOBAL`,
   `OP_CALL_GLOBAL`, looked up by name in the chunk's target environment
   (`Chunk::target_env`; `GLOBAL_ENV` unless the chunk was compiled for a
   `define-library`, which has an environment of its own).

Bodies are scanned for internal `define`s first; each name becomes a local
with a sentinel depth of -1 (not yet initialised), which gives `letrec*`
semantics.

Tail position is a flag (`tail`) that travels down the tree; a call with it
set becomes `OP_TAIL_CALL`, `OP_TAIL_CALL_GLOBAL` or, for a call of the
function itself, `OP_SELF_TAIL_CALL`.

## Macros

A macro use is expanded while the form is classified, not in a separate
pass. `classify_head()` looks at the head of the form: a special form, a
macro (global or local), or an ordinary call. A macro use is expanded by
`syntax_rules.c` or `syntax_case.c` and the result is classified again. A
local macro (`let-syntax`, an internal `define-syntax`) is registered in the
enclosing `Compiler`'s `syntax_locals` when its definition is *emitted*, so
a later form in the same body sees it.

This ordering is why the IR defers so much (next section): lowering a body
before emitting it would classify a later form before an earlier
`define-syntax` had registered.

`syntax-rules` is not hygienic across libraries: a template that names a
variable of its own library must have that variable exported. Inside a
library body the macro's free names are renamed with fresh symbols only where
the expander can tell they are template-introduced binders
(`sr_collect_free_symbols`). A `define-library` body sees only what it
imports.

## The IR

`src/ir.h` defines a small tree IR. It is called "Tier 2.1" in the
performance plan (`docs/archive/performance-chez-kaappi.md`, section 5).

| Node | Meaning |
|------|---------|
| `IR_CONST` | A self-evaluating value, or a quoted datum. `quoted` says which, because they emit differently: `(quote ())` is `OP_CONST`, while a bare `()` is `OP_NIL` |
| `IR_VAR_REF` | A variable reference. Holds only the symbol |
| `IR_FALLBACK` | A subtree not lowered. `ir_emit` calls the classic `compile()` on the raw form |
| `IR_IF`, `IR_AND`, `IR_OR` | Conditionals. `and` passes `tail` to its last item; `or` never does (kept as the classic compiler had it) |
| `IR_SEQ` | `begin`. Holds the raw list of forms (see below) |
| `IR_SET`, `IR_DEFINE` | `set!` and `(define name expr)`. `(define (f ...) ...)` is a lambda, not an `IR_DEFINE` |
| `IR_CALL` | Any call: ordinary, fused-global, or self-tail-call. One kind, because which of the three it is depends on variable resolution |
| `IR_LAMBDA` | A lambda. Holds the raw parameter list and body |
| `IR_NAMED_LET` | A named `let`. Needs the self-tail-call side channel armed at the right moment |

`let`, `let*`, `letrec` and `letrec*` have no kind of their own. `ir_lower`
turns them into an `IR_CALL` of an `IR_LAMBDA`, so everything the lambda
machinery already guarantees applies to them too.

### Why the IR defers resolution and bodies

Two rules explain most of the odd-looking comments in `ir.h`:

- **A variable is resolved at emit time, not lowering time.** Resolving a
  name assigns an upvalue index or a constant-pool index in first-seen order.
  `ir_lower` builds the whole tree before `ir_emit` walks any of it, so
  resolving during lowering would number things in a different order than
  the interleaved classic compile did. That was found by the differential
  check as a real bug: the constant pool and upvalue table came out
  reordered.
- **A lambda body and a `begin` hold raw forms.** A lambda body is compiled
  against a child `Compiler` that does not exist at lowering time, and an
  internal `define-syntax` registers into that child as it is emitted. So
  `ir_emit` walks the forms one at a time, lowering and emitting each before
  it classifies the next. The cost: `ir_optimize` cannot reach inside a
  lambda body or a `begin`.

### Optimisation

`ir_optimize` (Tier 2.2) works on what is already lowered:

- an `if` whose test is a constant keeps only the branch taken;
- in `and` and `or`, a constant item that cannot end the expression is
  dropped (a true item in `and`, a false one in `or`), and a constant item
  that does end it becomes the last item.

The local inliner (Tier 2.3 and 2.4, in `ir_emit.c`) inlines a call of a
small lambda that is bound by `let`, `let*` or an internal `define` and is
closed (captures nothing). `ir_lower_let` decides closedness with a
side-effect-free check before either the wrapper or the candidate exists as
a `Compiler`. A shared effort budget in the arena
(`ir_arena_take_inline_budget`) bounds how much one top-level form may
inline.

Anything else is the job of the JIT, which has the finished bytecode to
work from.

### How the IR was introduced

The IR replaced a classic one-pass compiler without changing its output.
`compiler_ir_checks.c` holds the checks that proved it, and they remain:
`compiler_ir_self_check` compiles a form both ways and requires identical
bytecode; `compiler_ir_optimize_check` compares the results of running both;
`compiler_ir_inline_fired_check` proves the inliner fired where it should.
Each form lowered to `IR_FALLBACK` is, by construction, what the classic
compiler would have produced.

## Boxes for assigned variables

A variable that a closure captures *and* a `set!` assigns lives in a box (a
pair used as a cell), so every closure sees the same location (#448). Whether
a variable is both is known only after the whole top-level form is compiled,
so the form is **compiled twice**:

1. Pass 1 numbers every boxable local in binding order and records, per
   number, whether it was captured and whether it was assigned.
2. If any needs a box, pass 2 compiles the same form again with those locals
   boxed: `OP_BOX_LOCAL` when bound, `OP_UNBOX` to read, `OP_BOX_SET` to
   assign.

Compile-time evaluations (macro transformers run by the compiler) are logged
in pass 1 and replayed in pass 2, so a transformer with a side effect runs
once. If pass 2 binds a different number of locals than pass 1, the compiler
keeps the pass-1 code (unboxed, as before #448) and, in a Debug build, says
so on stderr.

Full continuations add a second reason to box (see
[`core-library-plan.md`](core-library-plan.md)): re-entering a copy of the
stack restores every unboxed slot and would undo a `set!`. The rule planned
for that, and in review as of this writing, is to box an assigned local that
no closure captures when its function contains a non-tail call.

## Chunks and the `.scc` cache

A `Chunk` (`chunk.h`) is: the byte stream, a constant pool, a line table,
arity, the upvalue count and capture list, debug info (local names and
ranges), the target environment, and runtime-only fields (inline caches for
globals, the JIT state, below). Jump targets are 16-bit absolute offsets, so
a chunk is at most 65,535 bytes; a constant index past 255 uses the wide
opcodes with a 2-byte index (#747), at most 65,536 distinct constants per
chunk.

`scc.c` serialises a chunk tree to a `.scc` file (magic `CURRYBC`, a format
version byte, the curry version string, the build ID, the opcode count, a
hash of the source, the chunks, a sentinel). The constant pool is a closed set of types (numbers, strings,
symbols, quoted pairs and vectors, bytevectors, record types, chunks); any
other heap object in a constant pool is a compiler bug and is refused.

| Where | What |
|-------|------|
| `curry script.scm` | Writes and reuses `~/.cache/curry/<absolute path>.scc`, keyed on a content hash of the source, the curry version, the format version, the build ID and the opcode count |
| `curry -c file.scm [-o out]` | Writes the `.scc` where you say; `-x` makes it executable |
| `curry file.scc` | Runs the bytecode with no source |
| `--clear-cache`, `--timings` | Drop the cache for the run; print `cache HIT`/`MISS` and the read/expand/compile/execute split |

Rules the cache keeps:

- A `.scc` beside a source file is never picked up automatically (#518): it
  may have come with the source, and it would be what runs. Only the
  per-user cache directory is read automatically, and files there are
  readable and writable by their owner only.
- Loading checks every count against the file size and runs each chunk
  through `verify_chunk`, which walks the bytecode and checks operand sizes,
  jump targets and stack heights.
- **A binary built from other sources does not load the file.** The build
  ID (`CURRY_SCC_BUILD_ID`) is a hash of every source file under `src/` and
  every `.scm` and `.sld` file under `lib/`, taken at each build by
  `cmake/SccBuildId.cmake`; the opcode count is `OP_COUNT`. A change to the
  compiler or VM therefore makes old caches miss after the rebuild, with no
  number to raise by hand. Two builds of the same sources get the same ID,
  whatever their build type, options or platform, so a `.scc` from `-c` runs
  on any build of the same release.
- Raise `SCC_FMT_VER` only for a change to the file layout.
- **A changed dependency makes the cache miss (#859).** A macro imported
  from a library, or defined by a file that `load` reads, is expanded into
  the script's cached code. So the cache records every Scheme library file
  and every loaded file read while the script ran, each with a hash taken
  when it was opened, and for a library the name it was found under; also
  each library name that was looked for and not found. The cache misses
  when one of those files has changed, when the name now resolves to
  another file (another `CURRY_MODULE_PATH`, or a new file earlier in the
  search path) or to a file where there was none, or when a loaded file's
  path now leads elsewhere (a symbolic link). A script that uses `include`
  is not cached at all. Files that `-c` writes carry no list: they run only
  when named.
- What the cache still does not notice: a C module (`.so`, `.dylib`) that
  changed, and a file whose existence the script tests itself
  (`file-exists?`). Use `--clear-cache` for those. Every file loaded during
  the run counts, so a script that loads a file it writes afresh each run
  always misses.
- Only the top-level script is cached automatically. **A library file
  (`.sld`, `.scm` loaded by `import`) is not**: it is read, expanded and
  compiled again on every run. [`core-library-plan.md`](core-library-plan.md)
  has measurements and options.

## Reading the output

| Tool | Shows |
|------|-------|
| `(disassemble proc)`, `,asm name` in the REPL | The bytecode of a compiled closure |
| `(macroexpand-1 form)`, `,expand` | One macro-expansion step |
| `--timings` | How the time splits between reading, expanding, compiling and running |
| `CURRY_DEBUG_COMPILE_SYM=name` | Every place the compiler binds, drops or loads a variable called `name` |
