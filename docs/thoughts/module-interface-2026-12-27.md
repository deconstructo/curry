# The 2.0 C module interface

Status: **decided 2026-12-27** (section 7: M1–M4 all A). Nothing in the code has changed. Two decisions from 2026-12-27 shape this note:
- **Q3 = no** (`phase1-module-interface-survey-2026-12-25.md`). C modules built for 1.x do not load in 2.0. 2.0 gets a new interface, and the in-tree modules are ported to it.
- **The numeric tower is core.** Every number type (fixnums, bignums, rationals, flonums, complex numbers, quaternions, octonions, multivectors, surreals, intervals, MPFR numbers, dual numbers), the symbolic values that arithmetic hands to the CAS, matrices, tensors and numeric vectors live in `src/`. A module cannot add a number type. So `modules/math` is deleted and matrices are registered from `src/`, which answers the matrix half of Q2.

Counts are from `pre-2.0` at e43f263b.

## 1. Summary

- A value handed to C (`curry_val`) stays one machine word, so calls stay cheap. It is **valid for the duration of the call**. A C local holding one is safe, because C stacks are scanned.
- To keep a value after the call returns, a module takes a **reference** (`curry_keep`) and gives it back (`curry_release`). Nothing else may hold a value across calls: no `static curry_val`, no value in `malloc`'d or C++ memory.
- **Calling Scheme from C** goes through one function, `curry_call`. It returns a status and never unwinds through the caller. A continuation captured inside it cannot escape past it.
- **Errors** keep today's shape (`curry_error`, which does not return), but they unwind only the module's own frames, up to a wrapper the loader puts around every module function. C++ modules get a version that throws a C++ exception, so destructors run.
- A module **declares** its procedures in a table (name, function, arity, flags), with the interface version. It no longer defines them one by one from an init function, so the loader can check them and the compiler can see them.
- Internal headers, `curry_vm_state_save`, `curry_vm_env` and the collector's own calls (`gc_register_root`, `gc_alloc`) leave the module interface. Programs that **embed** curry (`main.c`, Jupyter) get their own header.
- Some modules become **FFI bindings** written in Scheme (section 5), as decided on 2026-12-19.

## 2. What modules do today

31 modules; `include/curry.h` is 328 lines with about 100 functions; `typedef uintptr_t curry_val` is the raw tagged word.

| What | Where | Why it matters |
|---|---|---|
| Include internal headers from `src/` | 12 modules (f64vector, future, json, jupyter, lsp, mcp, neo4j, plplot, profiling, qt6, rpi, typedvec: survey section 2) | the layout and internals cannot change without breaking them |
| Keep values in struct fields | qt6 16, mcp 3, common 2, json, neo4j, redis, regex, rpi, sqlite 1 each | safe only if the struct is in scanned memory |
| Keep values alive by hand | qt6 `keep_alive`: a list in the module's data plus `gc_register_root` on a `new`'d slot; never freed | leaks every callback, and uses a collector call that is not in `curry.h` |
| `gc_register_root` / `gc_register_thread` / park | 31 / 11 / 26 calls | collector internals in module code |
| Call Scheme (`curry_apply`) | qt6 33, f64vector 3, mcp 3, future, rpi, sync 1 each | each starts a nested interpreter (D5); an error or continuation can unwind through the module |
| Raise errors (`curry_error`) | 748 calls | unwinds with `longjmp` through module frames; in C++ (qt6, jupyter, vecdb) that skips destructors |
| Own threads | mcp, piper, qt6, rpi, sync | must register with the collector and park around blocking calls |
| Foreign pointers | `curry_handle_*` in 14 modules (#165, #828) | good as it is: a table of live pointers per tag, checked on every use |

## 3. The design

### 3.1 Values

- `curry_val` stays an opaque word. A module never looks at its bits: every test and access goes through `curry.h`, as the survey already requires.
- **Valid for the call.** Arguments, results of `curry_*` constructors and values read from structures may be used until the module function returns. They may sit in C locals and in C++ locals, and may be passed to other `curry_*` calls.
- **References** for anything kept longer:
  ```c
  curry_ref  curry_keep(curry_val v);      /* the value stays alive until released */
  curry_val  curry_ref_get(curry_ref r);
  void       curry_ref_set(curry_ref r, curry_val v);
  void       curry_release(curry_ref r);
  ```
  - A reference is an index into a table of roots that the collector scans. It is not a pointer into the heap.
  - Releasing an index twice, or using it after release, is caught: each slot carries a generation number, as the handle table does.
  - qt6's `keep_alive` becomes `curry_keep`, with a release when the widget is destroyed, so it no longer leaks.
- **Module statics** that hold a value become references too. Today they are safe only because the collector scans module images (D4.4). With references, scanning module images is no longer needed.

### 3.2 Calling Scheme

```c
typedef enum { CURRY_OK, CURRY_RAISED } CurryStatus;
CurryStatus curry_call(curry_val proc, int argc, const curry_val *argv, curry_val *result);
```

- On `CURRY_RAISED`, `*result` is the condition. The module may inspect it, then return it with `return curry_reraise(*result)` or handle it.
- **Nothing unwinds through the caller.** An escape by a continuation captured inside the call stops at it, with the error that the continuation cannot be re-entered from C. This is the one C entry into Scheme that D5 needs to list for modules.
- A thread the module started calls `curry_thread_enter()` before its first `curry_*` call and `curry_thread_leave()` at the end. Around a blocking call it uses `curry_blocking_begin()`/`curry_blocking_end()` (today's park and unpark, renamed for what they mean).

### 3.3 Errors

- `curry_error(fmt, ...)` and `curry_raise(condition)` do not return, as now. That keeps the 748 call sites unchanged in shape.
- **Where they unwind to:** the loader wraps each module function. An error unwinds the module's own C frames to that wrapper and no further C frames; the VM then raises it as a Scheme condition.
- **C++ modules** include `curry.hpp`. There `curry_error` throws a `curry::error` C++ exception, which the wrapper (compiled as C++ for that module) catches and turns into the condition. Destructors run, and locks held by RAII objects are released.
- **C modules** must not hold a lock or a `malloc`'d buffer across a call that can raise, or must use `curry_defer(fn, arg)`, which runs `fn(arg)` when the module function ends, normally or by an error.

### 3.4 Declaring a module

```c
static const CurryProc procs[] = {
    { "sqlite-open",  sq_open,  1, 2, 0 },
    { "sqlite-exec",  sq_exec,  2, 3, 0 },
    ...
};
CURRY_MODULE("sqlite", procs, init_fn /* may be NULL */);
```

- `CURRY_MODULE` records `CURRY_API_VERSION`. The loader refuses any other version with an Akkadian-prefaced message naming the version it needs.
- The loader checks arity before the call, so modules stop checking `argc` themselves (`curry_checked_args.h` goes).
- Flags: `CURRY_PURE` (no side effects; the compiler may fold a call with constant arguments) and `CURRY_BLOCKS` (the wrapper does `curry_blocking_begin`/`end` around the whole call).
- Akkadian names for a module's procedures are declared in the same table (a fifth column). The expander then binds them to the same binding (expander note, section 3.8).

### 3.5 What else the interface gives

- **Constructors and accessors for every core type a module needs**, numbers included: integers of any size, rationals, complex numbers, quaternions, octonions, multivectors, f64vectors and matrices. A module reads and builds them; it does not define new ones.
- **Strings and bytevectors**, as now, with views that are valid for the call.
- **Records**: a module can define a record type with opaque fields (`curry_define_record`), for values that are neither numbers nor foreign pointers.
- **Foreign pointers**: the `curry_handle_*` table as it is, plus an optional finaliser per tag that runs when a handle is collected without having been closed.
- **Ports**: as now.

### 3.6 What leaves the module interface

- `curry_vm_env`, `curry_vm_state_save/restore`, `curry_vm_sp`, `curry_apply` (replaced by `curry_call`), `gc_register_root`, `gc_register_thread`, `gc_alloc*`, and every header in `src/`. A CI check fails any file under `modules/` that includes one.
- **Embedding** (Jupyter, the LSP server, `main.c`, a program that links curry) moves to `curry_embed.h`: `curry_init`, `curry_eval_string`, `curry_interrupt`, `curry_reset`, and the tooling calls of `editor_assist.h`. These are programs that run curry, not modules that curry loads.

## 4. Porting

Each in-tree module is ported to the new interface, one PR per group, with its tests passing before and after.

1. **The interface itself**, with a test module in `tests/` that uses every call: references, `curry_call` with an error and with an escaping continuation, a thread, a C++ error.
2. **Data-in, data-out modules** (no kept values, no callbacks): codesets, crypto, graphql, http, image, json, ldap, network, posix, redis, regex, sqlite, storage, vecdb, piper, git, mqtt. These are mostly mechanical: the declaration table and the error wrapper.
3. **Modules with kept values or callbacks**: mcp, neo4j, future, sync, rpi, plplot.
4. **qt6**: the largest (5,569 lines, 33 calls into Scheme, 16 kept values).
5. **Into `src/`**: f64vector, typedvec (Q1), profiling (Q2), and matrices and tensors from `modules/math` (the numeric tower is core).
6. **Embedding**: Jupyter and the LSP onto `curry_embed.h`.

## 5. Which modules could become FFI bindings

The 2026-12-19 direction is to move a module that wraps a C library to `(curry ffi)` where that is sensible. A binding in Scheme needs no C build and no porting at the next interface change. These are candidates, and each one is decided when its port comes up, with a measurement:

| Candidates for Scheme over `(curry ffi)` | Stay in C | Why they stay |
|---|---|---|
| sqlite, regex, crypto (OpenSSL), ldap, codesets, image (libpng, libjpeg), git (libgit2), vecdb | posix, network, sync, future, rpi, qt6, plplot, json, mcp | system calls and threads; callbacks from C libraries' own threads; a GUI event loop; parsing speed (json) |
| redis, graphql, http, storage, mqtt: protocols over sockets, which could be Scheme over `(curry network)` | | |

The test for each: the same tests pass, and its benchmark (where one exists) is not slower.

## 6. Risks

- **Size.** Every module is touched. Most changes are mechanical (the declaration table and the includes), but qt6 alone is a large port.
- **References that are never released** leak, as `keep_alive` does today. The test module checks the count, and a debug build reports references still held at exit.
- **The FFI candidates** depend on `(curry ffi)` handling callbacks and structs well enough. That is measured per module, not assumed.
- **Out-of-tree modules** stop loading (Q3). I know of none, but there may be some. The loader's message says which version they need, and the porting guide (`writing-a-module.md`, rewritten) shows the changes.

## 7. Decisions

**M1. Kept values.**
- *A. References (`curry_keep`/`curry_release`), and no other way to keep a value (recommended).* For: one rule; the collector need not scan module memory; leaks are counted. Against: every kept value must be released, and qt6's callbacks need a release path.
- *B. Keep scanning module images and allow `static curry_val`; references only for `malloc`'d memory.* For: fewer changes. Against: two rules, and scanning images stays (D4.4).

**Decided 2026-12-27 (Scáth): A.**

**M2. Errors.**
- *A. `curry_error` does not return, unwinding to a per-function wrapper; C++ gets an exception (recommended).* For: the 748 call sites keep their shape; destructors run in C++. Against: a C module that holds a resource across a raising call must use `curry_defer`.
- *B. Errors as return values (`return curry_raise(...)` everywhere, a status from every helper).* For: nothing unwinds at all. Against: 748 sites, plus every helper function's signature, change; it is easy to forget to check a status.

**Decided 2026-12-27 (Scáth): A.**

**M3. Declaring procedures.**
- *A. A declaration table with arity and flags (recommended).* For: arity checked once by the loader; the compiler can fold `CURRY_PURE` calls; Akkadian names in one place. Against: an init function that computes its procedure list at run time needs to build the table first.
- *B. Keep `curry_define_fn` calls from an init function.* For: no change. Against: the loader and compiler learn nothing about the module.

**Decided 2026-12-27 (Scáth): A.**

**M4. FFI moves.**
- *A. Decide each candidate when its port comes up, with its tests and a benchmark (recommended).* For: no module gets slower or loses a feature by default. Against: the final list is not known now.
- *B. Move all the candidates in section 5.* For: fewer C modules sooner. Against: some may be slower, or need FFI features that do not exist yet.

**Decided 2026-12-27 (Scáth): A.**
