# Architecture and internals

## CLI flags

```
./build/curry [options] [script.scm|script.scc] [args...]
  -e EXPR    Evaluate expression and print result
  -l FILE    Load file before entering REPL
  -i         Force interactive REPL after loading scripts
  -c FILE    Compile FILE to .scc bytecode without executing it
  -o OUT     Output path for -c (default: FILE with .scc extension)
  -x         Make -c output executable (prepends shebang, sets +x)
  -b SPEC    Set a debugger breakpoint before running (function name
             or file:line; repeatable)
  -v         Print version
  --timings  Print a read/expand/compile/execute pipeline timing report
             to stderr on exit (plus a cache HIT/MISS line for script runs)
  --gc own              Accepted for compatibility; own is the only collector
  --gc-max-heap N       Limit GC heap (suffixes K/M/G; 0 = unlimited)
  --list-globals        Print every global name after start-up as
                        "name<TAB>kind" (procedure, syntax or value) and exit;
                        tools/gen-editor-syntax.py reads it
```

Passing a `.scc` file as the positional argument runs it directly from bytecode without needing the original `.scm` source.

Scripts support shebang lines — `#!` is treated as a line comment, so `#!/usr/bin/env curry` works correctly. Make the file executable with `chmod +x script.scm` and invoke it directly.

Compiled `.scc` files also support direct execution: `curry -c script.scm` produces `script.scc` with a shebang prepended and the executable bit set, so `./script.scc` works immediately.

### Transparent `.scc` cache

Running `curry script.scm` directly (no `-c` needed) auto-compiles and writes a `.scc` cache under `~/.cache/curry/`, mirroring the source's absolute path, then reuses it on the next run. A `.scc` beside a source file is never picked up automatically: it may have arrived with the source, and it, not the source, would be what runs (#518). It runs only when named (`curry x.scc`). With `HOME` unset or relative nothing is cached. Cache validity is keyed on a content hash (FNV-1a 64 over the full source, `src_hash()` in `src/scc.c`) rather than mtime/size, so it can't be fooled by `git checkout`/`cp -p`/editors that touch mtime without changing content. Non-regular-file sources (e.g. bash process substitution, `curry <(...)`) are never cached — hashing would consume a one-shot stream before the real compile pass could read it, so `src_hash()` refuses anything that isn't `S_ISREG` via a `stat()` check up front. The cache also records each Scheme library file the script imported and each file it loaded, with their hashes, and misses when one of them has changed, a library name now resolves to another file or to one that was missing, or a loaded file's path leads elsewhere (#859): a macro from such a file is expanded into the cached code. Run with `--timings` to see `cache: HIT`/`MISS` for a given script run, and how many libraries were loaded from their caches and how many compiled.

Each Scheme library file has a cache of its own too (`<path>.lscc`, `load_scheme_module` in `src/modules.c`, expander piece 4). A file loaded from source records what its load did: each library it defines, the library's `export` and `import` declarations, the names its body defines (#557), and each unit compiled for it. The next load replays that record without reading, expanding or compiling the file. Under the new expander a unit's `syntax-case` output is written too (`src/expand/persist.c`): syntax objects, their scopes with each scope's bindings, and patterns and templates as the syntax they were compiled from, compiled again at their first use. A unit the cache cannot hold (one whose code holds a scope of another library's environment, or a local macro whose transformer is a procedure) is kept as its source and compiled at load; a program with such a unit is not cached. The cache records the files the library depended on, including every library loaded while it compiled and, for a library that was already loaded, the files that library depended on: an imported macro is expanded into the library's code. Files read by `include` are dependencies too, of a library's cache and of a program's. It misses when one of them changes, and it is not used when a library it imports is already loaded from somewhere other than the file its name finds (a program defined one under that name, for example). Not cached: a file that uses the `include` declaration of `define-library`; and a file whose library imports one defined by a program or `eval`. A library that `cond-expand`'s `(library X)` loaded while the file compiled is loaded again when the cache is replayed. The cache folder is taken from `HOME` at start-up, so a program that changes `HOME` does not move it. `--clear-cache` also compiles the libraries the program imports again; `CURRY_LIB_CACHE=off` turns library caches off. A cache file is read whole and parsed in memory, and a file's hash is taken once per process.

Script arguments are available as `(command-line)` (R7RS thunk returning a list of strings) and as `command-line-args` (legacy variable, same list).

## REPL commands

Inside the REPL, comma-prefixed commands are available: `,quit`, `,help`, `,gc` (force GC), `,env` (list all global bindings), `,vm` (VM/heap stats), `,profile`, `,asm <name>` (disassemble a compiled procedure's bytecode), `,expand <expr>` (one macro-expansion step, unevaluated), `,actors` (list live/just-exited actors with mailbox depth and message counts), and the debugger commands `,break <fn|file:line>`, `,unbreak <n>`, `,breaks`, `,debug <expr>`. Readline history is saved to `~/.curry_history` (last 500 entries) when readline is present.

Introspection builtins (no import required, always in `GLOBAL_ENV`): `(disassemble proc)` → bytecode listing as a string (compiled closures only — a primitive raises), `(macro? sym)`, `(macroexpand-1 form)`, `(macroexpand form)` (macro expansion sees `GLOBAL_ENV` only, not a `let-syntax`-local macro — a builtin has no access to a caller's lexical environment), `(type-of x)` → a symbol naming `x`'s runtime type, `(list-actors)` → actors currently live or just-exited (backed by a fixed 4096-slot registry — above that many simultaneously-registered actors, further spawns silently stop appearing in `list-actors` while still running normally).

## Interactive debugger

gdb-style debugger for VM-compiled code: breakpoints by function name or file:line (`,break` in the REPL, `-b SPEC` on the CLI, `(breakpoint)` in source), step/next/finish/continue, `bt`, `locals` (named, including captured upvalues), `p <expr>`. One flag check per dispatch when idle; JIT tier bypassed while armed; there is no tree-walker any more (phase B2); main thread only. `.scc` v3 persists all debug metadata so cached script runs debug identically. See `docs/reference/debugger.md`.

## Architecture

### Value representation (`src/value.h`)

Every Scheme value is a 64-bit `val_t` (`uintptr_t`) with a 2-bit tag in the low bits:
- `00` = heap pointer (GC-managed object, always 8-byte aligned)
- `01` = fixnum (62-bit signed integer, `vunfix(v)` / `vfix(n)`)
- `10` = character (Unicode codepoint in bits 8–31)
- `11` = immediate (`V_FALSE`, `V_TRUE`, `V_NIL`, `V_VOID`, `V_EOF`)

All heap objects begin with `Hdr { uint32_t type; uint32_t flags; }`. The type tag is an `ObjType` enum defined in `src/object.h`. Access via `as_pair(v)`, `as_str(v)`, etc.

### Memory management (`src/gc.h`)

curry's own collector (conservative, non-moving, thread-safe; `src/gc/`, see `docs/reference/gc.md`). Allocation macros: `CURRY_NEW(T)`, `CURRY_NEW_ATOM(T)`, `CURRY_NEW_FLEX(T, n)`, `CURRY_NEW_FLEX_ATOM(T, n)`. No explicit rooting needed on the stack. Call `gc_register_thread()` at the start of every new pthread.

### Numeric tower (`src/numeric.h`, `src/numeric.c`)

```
fixnum → bignum (GMP mpz) → rational (GMP mpq) → flonum (double)
       → complex → quaternion (4×double) → octonion (8×double)
       → multivector (Clifford Cl(p,q,r)) → surreal (Hahn series)
       → symbolic (CAS expression tree)
```

Overflow promotes automatically. When any operand is symbolic the result is a symbolic expression tree. See `docs/reference/symbolic.md` for the full CAS API.

### Sexagesimal / Babylonian base-60 (`src/numeric.c`, `src/reader.c`)

`#s1;30` → `3/2`; `#s1,0,0` → `3600`. Cuneiform Unicode tokens (`𒁹𒌋𒑊`) are also valid reader tokens. `number->string`/`string->number` accept `'neugebauer` and `'cuneiform` as a second argument; `'cuneiform` covers the whole numeric tower (rational/flonum fractions via a `·` radix separator, complex via a 𒄿 imaginary-unit marker, quaternion/octonion/multivector via a 𒂊 basis-blade marker, surreal/symbolic writer-only) — see `sex_parse_cuneiform_extended` in `src/numeric.c`. `current-number-notation` sets REPL display mode. The `(curry sexagesimal)` module (`lib/curry/modules/curry/sexagesimal.scm`) provides `rational->sexagesimal`, `hms->seconds`, `dms->degrees`, and notation-conversion helpers. See `docs/reference/module-sexagesimal.md`. `(curry babylonian-astronomy)` (`lib/curry/modules/curry/babylonian-astronomy.scm`) builds on this for actual Babylonian mathematical-astronomy techniques (zigzag function, synodic-month/Saros eclipse cycle, civil calendar) — see `docs/reference/module-babylonian-astronomy.md`.

### Symbolic CAS (`src/symbolic.h`, `src/symbolic.c`)

`T_SYMVAR` / `T_SYMEXPR` extend the numeric tower. Key entry points: `sym-var`, `symbolic`, `substitute`, `simplify`, `∂`, `∫`, `limit`, `expand`, `collect`, `grad`, `divergence`, `curl`, `laplacian`, `wirtinger-d`, `wirtinger-dbar`. Assumptions (`'positive`, `'real`, `'quaternion`, etc.) are stored in `SymVar.hdr.flags` and guide simplification. See `docs/reference/symbolic.md`.

### Surreal numbers (`src/surreal.h`, `src/surreal.c`)

Hahn-series representation: sorted `(exponent, coefficient)` pairs. `SUR_OMEGA` (ω) and `SUR_EPSILON` (ε = 1/ω) available after `surreal_init()`. Forward-mode auto-diff: `f(x + ε)` gives `f(x) + f′(x)·ε`.

### Multivectors / Clifford algebra (`src/multivec.h`, `src/multivec.c`)

`T_MULTIVEC` elements of Cl(p,q,r) with up to 8 basis vectors (256 components). Blade indices are bitmaps. Operations: geometric product, wedge, left contraction, reverse, grade projection, dual.

### Quantum superposition (`src/quantum.h`, `src/quantum.c`)

`T_QUANTUM` represents `|ψ⟩ = Σ αᵢ|xᵢ⟩` with complex amplitudes. `(observe q)` collapses probabilistically; arithmetic maps over branches.

### Symbols (`src/symbol.h`, `src/symbol.c`)

All symbols are interned — pointer equality is identity. Pre-interned special-form symbols declared via `symbol_list.h`; available as globals (`S_DEFINE`, `S_LAMBDA`, …) after `sym_init()`.

### Evaluator (`src/runtime.c`, `src/eval.h`, `src/vm.c`)

The bytecode compiler (`src/compiler*.c`) and the VM (`src/vm.c`) are the only evaluator: `eval`, `load`, module loading and `import`/`define-library` all compile and run (`vm_eval`); the tree-walking interpreter (`eval()`, `tree-eval`) was removed in phase B2 (`docs/archive/eval-elimination-b2-2026-11-29.md`). A compile error in a special form raises a Scheme error. Exception handling: one thread-local stack of control records (`src/runtime.c`, `CTL_*`: handlers, wind frames, live call/cc); `SCM_PROTECT` pushes a handler record around a `setjmp`, and raise unwinds through the records. `call/cc` gives upward-only escape continuations (full first-class continuations are deferred).

CL-style condition system (`src/condition.h`): `handler-bind` installs non-unwinding handlers; `with-restarts` / `invoke-restart` provide restarts. `with-restarts` snapshots VM state before the body and restores it before running a restart thunk.

C FFI (`src/ffi.c`, `BUILD_FFI=ON`): libffi-backed. Types `T_CPTR`, `T_FOREIGN_LIB`, `T_FOREIGN_FN`. `curry_ffi.h` (renamed from `ffi.h` to avoid collision with libffi's `<ffi.h>`).

Macro expansion (`src/expand/`) runs before the compiler, on sets of scopes (`docs/thoughts/expander-design-2026-12-27.md`): every macro use, `syntax-rules` and `syntax-case` alike, is expanded there, and the compiler gets core forms with renamed locals. The compiler expands no macro. `src/syntax_case.c` holds only the procedures on syntax objects (`syntax->datum`, `datum->syntax`, `identifier?`, `bound-identifier=?`, `free-identifier=?`, `generate-temporaries`, `syntax-violation`).

A name that is bound as a variable hides the special form of that name (R7RS). Local bindings always do (`keyword_shadowed`, `src/compiler.c`). A top-level `define` does for a fixed set of forms only: `when`, `unless`, `delay`, `delay-force`, `values`, `apply`, `call-with-values`, `parameterize`, `guard`, `receive`, `with-exception-handler`, `symbolic`, `with-assumptions`, `define-rule`, `define-ruleset`, `define-algebra`, `defined?` (`form_name_overridable`). Core syntax (`if`, `define`, `lambda`, `let`, `cond`, `and`, ...) stays a form whatever is defined. In a script the definition hides the name in the forms compiled after it (and, for a script run from its `.scc` cache, in the code that runs after the define: `def_global_cached` registers it too); in a `define-library` body, in the whole body, also inside a nested `begin` (`modules.c` notes the definitions before running it; one inside `cond-expand` only counts once it runs); an import of such a variable hides the form in the importing environment. It is per environment. A form compiled before the definition keeps the form's meaning, and a cached script is not recompiled when the registry changes. Tests: `keyword_shadowing_tests.scm`, `global_form_shadowing_tests.scm`, `test_global_shadowing_cache.sh`.

The compiler gets expanded code only. The expander lowers the derived forms (`cond`, `case`, `let*`, `let-values`, `do`, `guard`, `parameterize`, `case-lambda` and the rest, `src/expand/derived.c`) to core forms and raises their syntax errors; the compiler knows only the core forms. The expander reads an Akkadian or cuneiform form name (`AKK_SF`) as the form and always writes the form's English name, so the compiler never translates a name. `lang_translate`/`lang_pr_lookup` (`src/lang_registry.h`) are the language-agnostic entry points into a pluggable registry of "language packs" (`src/akkadian_lang.c` is Akkadian's own pack, built from `src/akkadian_names.h`); adding another language means writing a new names header + pack file and registering it in `lang_registry_init()`, not touching the expander, `compiler.c`, `builtins.c` or `modules.c`.

### Environments (`src/env.h`, `src/env.c`)

Linked list of `EnvFrame` structs (flat symbol/value arrays). `env_lookup()` raises on unbound variables. Global environment is `GLOBAL_ENV`.

### Module system (`src/modules.h`, `src/modules.c`)

Two kinds: C extension `.so` (exports `curry_module_init`) and Scheme `.sld`/`.scm`. Every module is behind its own `-DBUILD_MODULE_X=ON/OFF` `option()` in `CMakeLists.txt` — none is unconditionally compiled in, so `-DBUILD_MODULE_X=OFF` always works to exclude one. Default ON (built by a plain `cmake -B build` with no extra flags): `json`, `network`, `redis`, `regex`, `sync`, `sqlite`, `crypto`, `storage`, `http`, `graphql`, `neo4j`, `mqtt`, `image`, `git`, `plplot`, `posix` (SRFI-170 filesystem/process bindings + SRFI-112 environment inquiry), `codesets` (SRFI-238 errno/signal/http-status lookup), `mcp`, `lsp`, `profiling`, `f64vector`, `typedvec`. Default OFF (confirmed empirically: absent from a plain default build's `mods/curry/` -- must be explicitly enabled): `ldap`, `qt6`, `vecdb`, `piper` (see `docs/reference/module-piper.md` for its extra external-build step). Search order: `CURRY_MODULE_PATH`, then `lib/curry/modules/`.

Every pure-Scheme `(curry X)` module should be wrapped in `(define-library (curry X) (import ...) (export ...) (begin ...))`, matching the SRFI libraries' existing convention. A `define-library` body runs in a fresh environment with **no parent** (`env_new_root()` in `src/env.c`) — nothing is visible except what's explicitly imported, not even core builtins, though `(scheme base)`/`(scheme write)`/`(scheme inexact)`/etc. all export the same flat set of core bindings, so importing `(scheme base)` alone normally reaches the whole core builtin surface. That set is a copy of `GLOBAL_ENV` taken at the end of startup (`modules_seal_core`, #533), so a program's own top-level `define`/`set!`/`import` never changes what a library gets from `(scheme base)`. A module without an export list (a C module, a plain `.scm` file) exports only its own definitions, not the global environment above it, so a library that uses `define-syntax` or other core names must import `(scheme base)` itself (a built-in library never replaces a name the importing environment already binds, so an SRFI's own definitions win whatever the order of the imports, and a top-level `(import (scheme base))` keeps the program's definitions). `case-lambda` is a core form (#866), so it works without an import, although R7RS puts it in a library of its own. `(scheme case-lambda)` is a real library (`lib/curry/modules/scheme/case-lambda.sld`), not an alias, because an import can rename or prefix only a binding, and a core form has none: it exports a macro that expands to the core form. The one non-obvious gotcha with a real library (a `.sld` file): an **exported macro's expansion** sees the library's own macros, exported or not, but not its variables, so if it references a helper procedure or value not itself exported, importers get an `unbound-variable` error the first time they *use* the macro (not at import time) — trace every `define-syntax`'s expansion and export every variable it reaches. See [`docs/reference/writing-a-module.md`](writing-a-module.md) for the full pattern and worked examples.

### Actor system (`src/actors.h`, `src/actors.c`)

Each actor (`T_ACTOR`) runs in a detached POSIX thread communicating via per-actor `Mailbox` (mutex + condvar + ring buffer). Primitives: `spawn`, `send!`, `receive`, `self`, `actor-alive?`.

### Sets and hash tables (`src/set.h`, `src/set.c`)

Open-addressing hash tables, 75% max load, tombstone deletion. Comparator modes: `SET_CMP_EQ`, `SET_CMP_EQV`, `SET_CMP_EQUAL`.

### Initialization order

`gc_init() → sym_init() → num_init() → port_init() → env_init() → eval_init() → actors_init() → modules_init()`

### Graphics / UI (`modules/qt6/qt6.cpp`)

Three layers: `qt-*` (raw queries), `gfx-*` (2D GPU via QPainter/QOpenGLWidget), and Layer 3 (full UI: windows, canvas, menus, widgets, timers, dialogs). GLSL shader API: `make-gl-shader`, `gl-shader-draw!`, `make-gl-texture`, `make-gl-buffer`, `make-gl-framebuffer`. Separately, `modules/qt6/gpu.cpp` adds a `gpu-*` layer on QRhi (Metal/Vulkan/D3D/GL; headless devices + `QRhiWidget` canvas, compute, depth/instancing/index buffers, `gpu-std140` packing; Qt ≥ 6.7 + Shader Tools, `BUILD_QT6_GPU`) — see `docs/reference/module-qt6-gpu.md`; shared helpers live in `modules/qt6/qt6_common.h`. Key/mouse events, mouse capture (`canvas-grab-mouse!`), HiDPI, cross-platform (Linux/macOS/Windows). See `docs/reference/module-qt6.md`.

macOS: modules build as `.so` bundles with `-undefined dynamic_lookup`; main binary uses `ENABLE_EXPORTS ON`.

## Public embedding API (`include/curry.h`, `src/api.c`)

`curry_define_fn`, `curry_define_val`, `curry_make_fixnum`, `curry_make_string`, `curry_make_pair`, `curry_call`, `curry_error`. Live in `curry_core`, resolve via `--export-dynamic`.

## Parallel map, reduce, and for-each (`src/builtins_curry.c`, `src/workpool.c`)

`map` and `reduce` go parallel above `map_par_threshold` (default 8); `for-each/par` is the explicit parallel variant. Backed by a persistent Chase-Lev work-stealing thread pool (`hw_concurrency()` workers). Sequential variants: `map/seq`, `reduce/seq`. `(hardware-concurrency)` returns the pool size. `reduce` identity is applied once total, not per-chunk.

## Adding a new built-in procedure

Write `val_t fn(int argc, val_t *argv, void *ud)` and register it with `DEF("name", fn, min_args, max_args)` in the register function of the file for the standard it comes from:

| File | Holds | Register function |
|---|---|---|
| `src/builtins.c` | R7RS-small, including `(scheme r5rs)` | `builtins_register()` |
| `src/builtins_r7rs.c` | R7RS-large (the SRFIs its editions adopted), not in R7RS-small | `builtins_r7rs_register()` |
| `src/builtins_r6rs.c` | R6RS, not in R7RS | `builtins_r6rs_register()` |
| `src/builtins_srfi.c` | SRFIs that R7RS-large has not adopted | `builtins_srfi_register()` |
| `src/builtins_curry.c` | curry's own | `builtins_curry_register()` |

A name in both R6RS and R7RS-large counts as R7RS. A builtin that has a standard's name but curry's own behaviour (the global `reduce`, `hash-table-ref`, the set procedures) goes in `builtins_curry.c`, with a comment naming the standard it differs from. A `%` helper stays with the code that uses it. What the files share (`DEF`, `PRED1`, a few helpers) is in `src/builtins_internal.h`. The Akkadian aliases are in `src/akkadian_names.h` whichever file the name is in.

## Adding a new C module

1. Create `modules/<name>/<name>.c` (or `.cpp`).
2. Implement `void curry_module_init(CurryVM *vm)`.
3. Add `curry_c_module(<name>)` in `CMakeLists.txt` under the appropriate `option` guard.
4. Load with `(import (curry <name>))`.

**Handles to C objects.** A module that hands a connection, a statement, a directory stream or a file descriptor to Scheme makes the handle with `curry_handle_make(tag, ptr)`, gets the pointer back with `curry_handle_get(v, tag, ctx)`, and gives it up in its close procedure with `curry_handle_release(v, tag, ctx)` (call `curry_handle_restore(ptr, tag)` before raising if the close cannot go on). Do not pack a pointer into a bytevector by hand: a handle is an ordinary pair, so Scheme code can build one with any bytes in it, and a pointer is trusted only if the core's table says a module made a handle of it (see `include/curry.h`; #165, #828). `curry_handle_is` is the predicate, `curry_handle_alias` and `curry_handle_get_via` are for a second tag on the same object (a transaction on a connection), and `curry_handle_forget` is for an object that goes away without a close.

## MCP server module (`modules/mcp/mcp.c`)

Curry scripts serve as [Model Context Protocol](https://modelcontextprotocol.io/) servers. Two transports: **stdio** (one client, JSON-RPC over stdin/stdout) and **SSE** (HTTP + Server-Sent Events, up to 32 concurrent clients). Auth modes: `none`, `self-contained`, `introspect` (RFC 7662), `jwt` (RFC 7519). Entry points: `mcp-tool`, `mcp-resource`, `mcp-serve`, `mcp-serve-sse`. Examples in `examples/mcp_*.scm`. See `docs/reference/module-mcp.md`.

## Neo4j module (`modules/neo4j/neo4j.c`)

Raw Bolt 4.x/5.x protocol with PackStream encoding — no `libneo4j-client` dependency. Bolt version negotiated at connect time; Bolt 5.1+ uses split HELLO/LOGON. Enable with `-DBUILD_MODULE_NEO4J=ON`. `neo4j-connect-tls` wraps the socket in TLS (OpenSSL, auto-detected at configure time) before the handshake, for encrypted connections; plain `neo4j-connect` sends credentials in cleartext. See `docs/reference/module-neo4j.md`.

## R6RS compatibility

Supported: `library` form, `(rnrs)` sub-library aliases, R6RS `define-record-type` (`fields (mutable/immutable …)`), import filters (`only`, `except`, `rename`, `prefix`), `(for lib phase)` (phase stripped), SRFI-27 random numbers. Also supported: `syntax-case` with `syntax`/`quasisyntax`/`with-syntax`/`datum->syntax` and friends (sets of scopes, `src/expand/`; see `docs/thoughts/expander-design-2026-12-27.md`). Not supported: `identifier-syntax`, R6RS condition hierarchy, `.sps` phase semantics.

## R7RS compliance gaps

Not yet implemented:
- Delimited continuations (`shift`/`reset`). `call/cc` itself is a full continuation since step 6 of the plan in [`core-library-plan.md`](core-library-plan.md); see `language.md` for what it cannot do.

## Akkadian error messages

All runtime errors carry a Standard Babylonian Akkadian preamble (𒀭 ḫiṭītu — *great fault*) from `src/akkadian.h`. Special-form names have Akkadian/cuneiform synonyms in `src/akkadian_names.h`; the compiler translates them transparently — Akkadian code is valid Curry Scheme.

Two mechanisms distribute foreign-language procedure aliases, chosen by where the name is defined:
- **Names bound in `GLOBAL_ENV` at `builtins_register()` time** (R7RS/R6RS core, and C `.so` modules like `crypto`/`json`/`mcp`/`posix`/`codesets`) get their aliases from `src/akkadian_names.h`'s `AKK_PR`/`AKK_SF` entries, compiled into the `src/lang_registry.c` pack and applied by `builtins.c`'s startup loop (core) or `modules.c`'s `import_binding()` at import time (C modules — those aliases only come to exist once the module is imported, since the module's own env doesn't exist before then).
- **Names defined inside a pure-Scheme library** (every SRFI, every `(curry oop)`/`(curry sets)`/etc.) get their aliases declared in that same `.scm` file via `lib/curry/modules/curry/private/lang-aliases.scm`'s `define-name-aliases`/`define-syntax-aliases` macros — see that file's header comment for the pattern. (Older files interleave each cuneiform form with its transliteration in `export` clauses because the reader used to merge adjacent space-separated cuneiform tokens into one symbol; since #354 it only does so for a top-level numeral, never inside a list, so that layout is no longer required.)

A C header entry never covers a pure-Scheme library's own procedures, and a Scheme alias declaration never applies to a C-module or core binding — pick the one matching where the name is actually defined.
