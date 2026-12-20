# Core library and FFI audit (2026-12-19)

Written for the full-continuations work (`../archive/full-continuations-design-2026-12-19.md`, section 10) and for Scáth's wish to move modules that are built against a C library onto the FFI, except where keeping the C module makes sense. This is an audit and a proposal. No code has moved. Nothing here is decided except where it says "decided".

How the lists were made: a script attributed every call into Scheme (`apply`, `apply_arr`, `curry_apply`, `vm_run`, `call_foreign`, and similar names) to its enclosing C function in `src/*.c`, `src/*.cpp` and `modules/*/*`, then looked up the Scheme names those functions are registered under. A callback made through a helper with another name is missed. 104 functions were found. Treat the lists as a floor.

## Part 1. C functions that call back into Scheme

A C function that calls back into Scheme puts a C frame on the stack. A continuation captured inside it cannot be re-entered, so each one is a barrier until it is rewritten. Chez's rule: if a primitive takes a procedure, or saves and restores dynamic state, write it in Scheme.

### Tier 1: required for continuations (decided, see the design note)

| Scheme name | C function | How |
|---|---|---|
| `dynamic-wind` | `prim_dynamic_wind` | Scheme, with the wind list |
| `with-mutex` | `call_with_cleanup` in `modules/sync/sync.c` | Scheme over `dynamic-wind` |
| `map`, `for-each`, `vector-map` | `prim_map`, `prim_for_each`, `prim_vector_map` | Scheme; `map` keeps its pool path (see the design note, section 10) |
| `apply`, `call-with-values` | `prim_apply`, `prim_call_with_values` | small VM opcodes |
| `call/cc` | `prim_call_cc` | the stack copy; the `setjmp` path is deleted when it lands |

### Tier 2: loops over a procedure (same benefit, mechanical)

| Scheme name | C function |
|---|---|
| `filter`, `fold-left`, `fold-right` | `prim_filter`, `prim_fold`, `prim_fold_right` |
| `reduce`, `reduce/seq`, `map/seq` | `prim_reduce`, `prim_reduce_seq`, `prim_map_seq` (the pool versions stay in C: they are the parallel feature) |
| `string-for-each`, `string-map`, `vector-for-each` | `prim_string_for_each`, `prim_string_map`, `prim_vector_for_each` |
| `set-any?`, `set-count`, `set-every?`, `set-filter`, `set-filter!`, `set-find`, `set-fold`, `set-for-each`, `set-map` | nine `prim_set_*` functions |
| `mat-fold`, `mat-map`, `tensor-map` | `src/matrix.c` |
| `f64vector-for-each`, `f64vector-map`, `f64vector-map2` | `modules/f64vector/f64vector.c` |
| `partial` | `partial_fn_call` |
| `sort`, `list-sort`, hash-table update and walk | already Scheme (`lib/curry/modules/srfi/s95`, `s132`, `s69`, `s125`) |

Open: the matrix, tensor and f64vector loops are numeric inner loops. Measure before moving them (the `map` interpreter result shows a loop in Scheme can lose 20-25% without the JIT).

### Tier 3: save state, run a thunk, restore state

Each is a C function with a C cleanup record, so each is a barrier. In Scheme each is `dynamic-wind` around a small C primitive that swaps the state.

| Scheme name | C function | State |
|---|---|---|
| `with-output-to-string` | `prim_with_output_to_string` | current output port |
| `with-output-to-file`, `with-input-from-file` | `prim_with_output_to_file`, `prim_with_input_from_file` | current ports |
| `call-with-output-file`, `call-with-input-file`, `call-with-port` | same-named `prim_` functions | port closed on exit |
| `call-with-precision` | `prim_call_with_precision` | MPFR precision |
| `force`, `make-parameter` (converter), `%parameterize`, `restore_parameters` | `prim_force`, `prim_make_parameter`, `prim_parameterize` | R7RS has subtle rules for iterative forcing and for converter order; careful tests first |
| `%with-assumptions`, `auto-diff`, `D` | `prim_with_assumptions`, `prim_auto_diff`, `prim_D` | symbolic and automatic differentiation; low priority |

### Tier 4: last and largest

`with-exception-handler` (`prim_with_exception_handler`), `condition_handler_bind` and `condition_with_restarts` in `src/condition.c`, and the handler walk in `runtime.c` (`walk_cond_handlers`, `scm_raise_continuable`). They are the exception model. R7RS gives a Scheme model for them; the risk is keeping today's behaviour exactly.

### Stay as barriers or entry points (not candidates)

| What | Why |
|---|---|
| `atomically`, `or-else` (`src/stm.c`) | decided: a new transaction on re-entry has no sensible meaning |
| `sx_rule_try`, `sx_simplify_impl` | the symbolic engine drives Scheme rules from C |
| `sc_apply_transformer`, `compile_time_eval`, `compiler_ir_optimize_check` | macro transformers run during compilation |
| `actor_thread`, `execute_item` (work pool), `call_captured` (futures), `watcher_thread_fn` (rpi) | a new thread's entry into Scheme |
| `closure_trampoline` in `src/ffi.c` | an FFI callback: C calling Scheme by definition |
| `qt6` (33 sites), `mcp` handlers, `jupyter` | event handlers called by a C or C++ framework |
| `bcjit_call`, `call_foreign`, `open_coded_*`, `vm_eval`, `vm_run`, `apply`, `apply_arr`, `curry_main`, `repl`, `eval_port_exprs` | the evaluator's own plumbing, not user-visible primitives |
| `curry-jit-call` | enters native code on purpose |

## Part 2. Modules built against a C library: candidates for the FFI

Precedent: eight libraries already do this in Scheme through `(curry ffi)`: `mariadb.scm` (516 lines), `postgres.scm` (738), `ncurses`, `sdl3`, `zeromq`, `hdf5`, `graphviz`, and the FFI module itself. The house style exists. `BUILD_FFI` defaults to OFF in `CMakeLists.txt`, so moving modules onto it means making libffi a required dependency and turning it on by default (a build-system decision: stated here, not made).

What the FFI covers today (`docs/reference/module-ffi.md`): `define-foreign`, variadic calls with `va`, callbacks (fixed arity, any thread, exceptions cannot cross back into C), structs by value (no nested structs), pointer and string types.

What moving a module to the FFI gains: no CMake option, no `find_package`, no link flags and no header for that module; the library is found at run time and is optional; the C glue (and its `curry_checked_args.h` argument checks) is deleted; the module is Scheme and can be changed without a rebuild.

What it costs, in every case:
- Type checks move from compile time to run time. A wrong signature in a `define-foreign` is a crash, not a compile error. Each moved module needs a test that calls every function.
- The library's file name differs by platform (`libsqlite3.so.0`, `libsqlite3.dylib`, `sqlite3.dll`). Each module needs a list of names to try.
- `errno` is not reliably readable through libffi, so a module that depends on it stays in C.
- A C library that calls back from its own thread, or that raises errors with `longjmp`, is a hazard through the FFI.
- A security question to settle: today `(import (curry sqlite))` exposes only SQLite's functions. A module built on the FFI holds a generic call primitive. If curry has, or will have, a restricted mode that must not allow arbitrary C calls, FFI-based modules need a way to use the FFI privately. I have not checked whether such a mode exists.

### Classification

Line counts are the C and C++ sources of each module. "Move" means a candidate, not a plan.

| Module (lines) | Library | Proposal | Reason |
|---|---|---|---|
| `sqlite` (241) | SQLite3 | **Move** | prepare, step and column calls with out-pointers. Smallest, simplest, best first trial |
| `plplot` (307) | PLplot | **Move** | plain double arrays; f64 bytevectors fit |
| `git` (624) | libgit2 | Move, later | many option structs with a version field and nested pointers; the FFI has no nested structs, so these need hand-built bytevectors |
| `ldap` (284) | OpenLDAP | Move, later | `LDAPMod` arrays and `berval` structs are awkward |
| `piper` (791) | libpiper, ONNX Runtime | Move, later | a build-time dependency that is hard to get (see `CMakeLists.txt` and the tap-local formula rule in `CLAUDE.md`); runtime lookup would help most here |
| `mqtt` (503) | Paho C | Move if polled | the Paho synchronous client has a receive call; its callback mode runs on a Paho thread |
| `http` (325), `graphql` (363) | libcurl | Move | the easy API, `curl_easy_setopt` (variadic, supported) and a write callback on the calling thread |
| `storage` (428) | libcurl, OpenSSL | Move with `http` | same as `http`, plus HMAC signing |
| `crypto` (307) | OpenSSL libcrypto | Move, with care | hash and HMAC calls are simple; keep constant-time comparison and key handling reviewed (security review required) |
| `image` (759) | libpng, libjpeg | **Keep C** | by default libpng reports errors by `longjmp` and libjpeg by exiting, unless the caller installs handlers; the handlers need C `setjmp`, which must not span the FFI (from general knowledge of those libraries; I did not read this module's handlers) |
| `network` (1465), `redis` (980), `neo4j` (924) | sockets, OpenSSL TLS | **Keep C** (for now) | most of their lines are protocol code, not a library binding. `redis` and `neo4j` could later use `(curry network)` instead of OpenSSL directly |
| `rpi` (1342) | libgpiod | **Keep C** | a watcher thread calls Scheme; hardware code is hard to test through the FFI |
| `posix` (1268), `regex` (290), `codesets` (246) | libc | **Keep C** | libc is always linked; `errno`, `regex_t` size and struct layouts vary by platform |
| `qt6` (5653), `vecdb` (178), `jupyter` (732) | Qt6, C++ standard library, xeus | **Bracket: Keep C** | C++ APIs cannot be called through a C FFI; `jupyter` is a separate executable |
| `sync` (572), `future` (365), `f64vector` (534), `typedvec` (363), `math` (36), `profiling` (169) | none, or GMP | **Keep C** | runtime internals: threads, GC, hot numeric loops. `sync` shrinks when `with-mutex` moves |
| `json` (474), `lsp` (585), `mcp` (1943) | none (`mcp` uses OpenSSL) | **Keep C for now** | no library to bind; they are parsers and servers. `json` and `lsp` could be Scheme but that is a rewrite, not an FFI move |

### Bracketed modules (decided: note only)

`qt6`, `vecdb`, `jupyter`, `rpi`, `image`, `posix`, `regex`, `codesets`, `network`, `redis`, `neo4j`, `sync`, `future`, `f64vector`, `typedvec`, `math`, `profiling`, `json`, `lsp` and `mcp` stay C modules. The table gives the reason for each. They are not part of the FFI move and can be reconsidered one at a time.

### Interaction with continuations

An FFI call is a leaf call, so it does not block a continuation. An FFI callback is a C frame calling Scheme (`closure_trampoline`), so a continuation captured inside one is refused. That matches `qsort`-style use and is the right behaviour.

## Suggested order for the module move

1. `sqlite` as the trial: the smallest module, and a test of every function against the C version's results.
2. `plplot`, then `http`/`graphql`/`storage` together.
3. `crypto` after a security review of the key and comparison code.
4. `git`, `ldap`, `piper`, `mqtt` as the FFI gains nested-struct or callback-thread support.

Each step: delete the C module and its CMake option only after the Scheme version passes the same tests, and add the library's platform file names to the module.
