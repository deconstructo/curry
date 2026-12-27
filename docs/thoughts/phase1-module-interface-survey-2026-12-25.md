# Phase 1, step 2: what the modules take from curry's internals (survey, 2026-12-25)

Status: **survey for D2** of `core-rebuild-2026-12-25.md` (decided 2026-12-25: C modules use `include/curry.h` only). Nothing has changed. Counted on `pre-2.0` at ba81b7bf.

## 1. Method

For every file under `modules/` that includes a header from `src/`, a script listed the names it uses that those headers declare and `curry.h` does not (comments and strings removed first). Then each group of names was read in context. A second search looked for code that tests tag bits or relies on object sizes and offsets.

## 2. The headline

- **17 files in 15 modules** include internal headers. Two of the 15 (`posix`, `math`) need one name each.
- **No module tests a value's tag bits or computes an object's offsets.** The only `sizeof` of a core object is in `typedvec` (its own object type). So D1's layout change will touch no module once these uses are replaced; that was the point of doing D2 first, and it holds.
- What the modules need falls into **ten groups** (section 3). Most are small additions to `curry.h`. Two are real design questions (section 4): calling Scheme safely from C, and module-defined object types.
- Three "modules" are not modules in the sense of D2 (section 5): the Jupyter kernel embeds curry, the profiler is core introspection, and `math` registers code that lives in `src/`.

## 3. What `curry.h` must offer

Counts are uses in the modules, without the Jupyter kernel.

| # | Need | Internal names used today | Uses | Modules | Proposed in `curry.h` |
|---|---|---|---|---|---|
| 1 | Call Scheme, or C that may raise, and catch an error | `SCM_PROTECT`, `ExnHandler` | 26 | future, lsp, mcp, neo4j, qt6, rpi | `bool curry_call_protected(proc, argc, argv, curry_val *result_or_condition)`; `bool curry_protect(void (*fn)(void *), void *arg, curry_val *condition)` |
| 2 | Look inside the caught condition | `vis_error`, `as_err`, `vis_condition`, `as_condition` | 16 | lsp, mcp, rpi | `curry_condition_message`, `curry_condition_irritants`, `curry_condition_kind` (`curry_is_error` exists) |
| 3 | Raise a Scheme value (not just a formatted message) | `scm_raise_val`, `scm_raise` | 14 | future, qt6 | `curry_raise(curry_val)` (`curry_error` exists) |
| 4 | Run a cleanup on every exit, escapes included | `wind_push_cleanup`, `wind_pop_cleanup`, `WindFrame`; qt6 builds `WindFrame`s by hand | 5 + qt6 | future, neo4j, sync, qt6 | `curry_unwind_protect(void (*body)(void *), void (*cleanup)(void *), void *arg)` |
| 5 | A thread of the module's own that runs Scheme | `vm_init`, `vm_free`, `gc_register_thread`, `gc_unregister_thread` | 12 | lsp, mcp, rpi | `curry_thread_enter()`, `curry_thread_leave()` (GC registration and a VM together) |
| 6 | Memory from the collector | `gc_alloc`, `gc_alloc_atomic`, `GC_MALLOC`, `CURRY_NEW_FLEX_ATOM`, `CURRY_NEW_PINNED`, `gc_alloc_raw_pinned` | 16 | f64vector, typedvec, neo4j, plplot, qt6, rpi | `curry_alloc(size)` (may hold values), `curry_alloc_data(size)` (holds no values) |
| 7 | Keep a value alive from C memory | `gc_register_root`, `gc_unregister_root` | 36 | mcp, qt6 | `curry_root_add(curry_val *slot)`, `curry_root_remove(slot)` |
| 8 | Numbers | `num_make_float`, `num_make_bignum_str`, `num_make_bignum_i`, `num_make_u64`, `num_is_real`, `num_flonum_to_shortest_cstr`, `parse_number` | 50 | f64vector, json, mcp, plplot, rpi, typedvec | `curry_make_integer_from_string`, `curry_is_real`, `curry_number_to_string`, `curry_string_to_number`, `curry_integer_to_int64` (`curry_make_float`, `curry_make_int64`, `curry_make_uint64` exist) |
| 9 | Read and print | `scm_read`, `port_open_input_string`, `scm_display_shared`, `scm_write_shared`, `PORT_STDERR` | 8 | lsp, rpi | `curry_read(port)`, `curry_open_input_string`, `curry_write(v, port)`, `curry_display(v, port)`, `curry_current_error_port()` |
| 10 | Small things | `c_stack_exhausted` (json), `scm_list_length`, `scm_cons` (f64vector, profiling, typedvec), `CURRY_VERSION` (posix), `pool_submit_task` (future), `Primitive` built by hand (qt6) | 9 | json, f64vector, typedvec, profiling, posix, future, qt6 | `curry_stack_check()`; the existing `curry_list_length` and `curry_make_pair`; `curry_version()`; a work-pool submit; `curry_make_procedure(name, fn, min, max, data)` |

Groups 6–10 are mechanical: a function in `api.c` over what exists, and a rename in the module.

## 4. The two design questions

### 4.1 Calling Scheme from C (groups 1–5)

Every one of the 26 `SCM_PROTECT` uses wraps either `curry_apply` of a Scheme procedure (qt6 draw callbacks, rpi GPIO watchers, mcp tool handlers, a future's thunk on a pool thread, the LSP reading a buffer) or a C function that may raise (neo4j's `bolt_reset`). `SCM_PROTECT` is a macro that expands into curry's control stack, `setjmp`, and the VM's saved state, so today every one of these modules is compiled against the VM's internals.

These are exactly the **C entries into Scheme** that the design keeps (section 6.5 of the core-rebuild note, decision D5): thread starts, event callbacks from C libraries. So `curry_call_protected` is the one sanctioned way for a module to enter Scheme. Behind it the core can change how it enters (a fresh VM run today; a registered entry point with a continuation barrier after phase 4) without any module changing.

`curry_unwind_protect` replaces qt6's hand-made `WindFrame`s (`modules/qt6/gpu.cpp`, around line 1900). Their comment still says curry's `call/cc` is escape-only; it is not since 2026-12-20, but a continuation captured inside a frame procedure cannot be re-entered through the nested VM run anyway, so the code is safe. The comment is out of date and goes with the code.

`curry_thread_enter`/`curry_thread_leave` replace the CLAUDE.md rule "call `gc_register_thread()` at the start of every new pthread" for modules: one call that registers the thread with the collector and gives it a VM, which under the own collector also gives it its allocation segments.

### 4.2 Module-defined object types (group 6)

`f64vector` and `typedvec` allocate objects of types that the core defines (`T_F64VEC`, `T_TYPEDVEC` in `src/object.h`): the printer (`port.c`), `equal?` and sets (`set.c`) and `builtins_curry.c` know them, and qt6 reads `F64Vec` directly (68 uses between f64vector and qt6, the largest single group). Two options:

- **A. Move both into `src/` as core types.** Both are ON by default; the core already prints and compares them; SRFI 4 vectors are standard. `curry.h` then offers `curry_f64vector_data(v, &len)` and the like for qt6 and plplot. *For:* least new interface; the types stay fast. *Against:* the core grows by two modules' code (about 900 lines).
- **B. A type registry in `curry.h`:** `curry_type_register(name, print, equal, finalize)`, `curry_object_make(type, size)`, `curry_object_data(v)`. *For:* any module, and any native package, can define a real type rather than a handle. *Against:* `equal?`, the printer and the sets must dispatch on registered types; more interface to keep stable.

*Assessment: A for these two now, and B later if packages need it.* `curry_handle_make` already covers most module types (a tagged pointer to C memory); B is only needed for types that must print, compare and be scanned by the collector, and so far only these two are.

**Decided 2026-12-25 (Scáth): A.** f64vector and typedvec move into the core; a type registry can follow later if packages need one.

## 5. Not modules in D2's sense

- **`modules/jupyter/interpreter.cpp`** uses 66 internal names from 16 of the 18 internal headers it includes: it compiles and runs cells, resets the VM after an error, interrupts, writes LaTeX for symbolic values, and asks the editor-assist code for completions. It is a program that **embeds** curry, like `main.c`. It should move to the embedding interface (section 3 of the core-rebuild note lists it as a 2.0 change): `curry_eval_string`, `curry_interrupt`, `curry_reset`, and a small tooling interface shared with the LSP (`editor_assist.h`: completions, descriptions, token ranges). Its type tests (`vis_quat`, `vis_mv`, `vis_surreal`, ...) are for choosing a display format, and become `curry_type_name(v)` or a `curry_display_mime(v)` hook.
- **`modules/profiling`** drives the sampler and the profile counters in `src/` and defines globals through `env_set(GLOBAL_ENV, ...)`. It is core introspection; *proposed:* move it into `src/` as a built-in library, as the debugger is.
- **`modules/math`** only calls `mat_register_matrix_builtins` and `mat_register_tensor_builtins`; the code is in `src/matrix.c`. *Proposed:* register them from `src/` and delete the module, or move `matrix.c` into the module behind `curry.h`. The first is less work; matrices are used by the tower benchmarks and `sicm`.
- **`lsp`** is between the two: a module, but its editor-assist use is the same tooling interface as Jupyter's.

## 6. Order of work

1. Groups 6–10 (mechanical) and `posix`, `math`: one PR, many small changes.
2. Groups 1–5 (`curry_call_protected`, `curry_unwind_protect`, `curry_thread_enter`): one PR adding the interface with tests in `tests/` through a test module, then one PR per module moving onto it (future, sync, neo4j, rpi, mcp, qt6, lsp).
3. f64vector and typedvec into `src/` (section 4.2, decided A).
4. Jupyter and LSP onto the embedding and tooling interfaces.
5. The interface version: `CURRY_API_VERSION` in `curry.h`, checked by the module loader; a module built without it is refused with an Akkadian-prefaced message naming the version it needs.
6. A CI check that no file under `modules/` includes a header from `src/`.

Each step is behaviour-preserving and goes through the gate. After step 6, D1's layout change can start without touching `modules/`.

## 7. Questions for Scáth

- **Q1.** Section 4.2: f64vector and typedvec into the core (A), or a type registry (B)? **Decided: A.**
- **Q2.** Section 5: profiling into `src/`; matrices registered from `src/` and `modules/math` deleted? **Matrices: decided 2026-12-27 (Scáth), yes:** the numeric tower is core, so `modules/math` goes. Profiling still open.
- **Q3.** Should out-of-tree modules built against 1.x `curry.h` (no internal headers) keep loading in 2.0? They can, if every 1.x function keeps its meaning; the version check would accept 1.x modules that use only `curry.h`. **Decided 2026-12-27 (Scáth): no.** 2.0 gets a new interface (`module-interface-2026-12-27.md`), and the in-tree modules are ported.
