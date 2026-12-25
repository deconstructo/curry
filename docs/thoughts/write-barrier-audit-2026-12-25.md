# Write-barrier audit (2026-12-25)

Part of phase 1, step 1 of the core rebuild (`core-rebuild-2026-12-25.md`, sections 6.2 and 12). A generational or concurrent collector (2.x) needs a barrier on stores into heap memory. Adding one is not an interface change only if every such store already goes through `GC_WB` / `gc_wb_slot`. This note records what the audit found, the rule that was decided (D8), and what is still to do.

## Method

`tools/wb-audit.py` reads the compile commands of a build and walks every function with libclang. It looks at each assignment whose target has type `val_t` and is reached through a pointer (`p->f`, `*p`, `p[i]` with `p` a pointer). Stores into locals, local arrays and static data are not listed; they need no barrier. Each listed store is sorted by what the pointer points to:

- **H**: a heap object (a struct whose first field is `Hdr hdr`, or an array field of one).
- **C**: another struct (compiler, IR, VM, actor state).
- **P**: a bare `val_t *`.

A store counts as *filling in* an object when the pointer comes from a local variable last assigned from `gc_alloc*` in the same function, and no call that can allocate lies between that assignment and the end of the store (the right-hand side included; inside a loop that does not contain the allocation, any call in the loop counts). A call cannot allocate if it is a known libc function, or an inline function in a header that calls only such functions.

Coverage: every C and C++ file of a build with the main build's options (LLVM, FFI, Jupyter and all modules, qt6 included), 106 translation units. `modules/rpi/rpi.c` (Linux only) and `modules/vecdb/vecdb.cpp` (off in that build) were not seen.

## Findings (before the fix)

937 stores of a `val_t` through a pointer, beyond about 50 that already used the barrier.

| Kind | Stores | |
|---|---|---|
| H, filling in a new object | 162 | no barrier needed |
| **H, into an object that may already exist** | **103** | **fixed in this change** |
| C | 204 | almost all into `gc_alloc` memory: compiler state, record specs, the IR arena (`GC_MALLOC` blocks), actors, work items; `VM` is uncollectable |
| P | 468 | 83 VM stack pushes (outside the heap); about 60 out-parameters; the rest mostly scratch arrays of the algebra code (`coeffs`, `exps`, `terms`, ...) |

The 103 object stores fell into three groups:

- **Mutation primitives without the barrier**: `list-set!`, `vector-fill!`, the record field setter (`%record-set`), the setters `prim_rtd_set_*`, `hash_set` and `hash_delete`, `set_add_mut` and `set_delete_mut`, and `curry_vector_set` / `curry_vector_set_unchecked` in `api.c`. These are the stores a generational collector would get wrong first.
- **Constructors that allocate between creating an object and filling it in**: `make_error` (allocates the message string), `prim_make_record_type` and `record_type_build_spec` (allocate the field arrays), `ffi_make_fn` and others. A minor collection in that gap could promote the object, so the later stores need the barrier. Some can instead be reordered so that the parts are allocated first and the object last, which removes the barrier and is slightly faster; that is left for when the barrier has a cost.
- **List building with a tail pointer** (`as_pair(tail)->cdr = cell`) in the reader, `syntax-case`, `append`, the compiler and the algebra code.

All 103 now use `GC_WB` (a field) or `gc_wb_slot` (an array element). Today both are plain stores, so the generated code is unchanged. `tools/wb-audit.py` now finds no store into an object without the barrier, and fails if one is added.

`modules/profiling/profiling.c` needed `#include "gc.h"` for its one store: `curry.h` has no pair setter. Profiling is the open question Q2 of the module survey (move it into `src/`).

## The rule (D8, decided 2026-12-25: objects only, plus a scratch kind)

- **Object memory** (`gc_alloc`, `gc_alloc_atomic`, `CURRY_NEW*`, and arrays that belong to an object): every store goes through `GC_WB` / `gc_wb_slot`, whatever the value (an immediate too: a snapshot barrier logs the value overwritten), except while filling in an object just allocated with nothing that can allocate in between.
- **Scratch memory** (`gc_alloc_scratch`, new, the same as `gc_alloc` today): short-lived working memory. Never promoted; a minor collection scans it if reachable; stores need no barrier.

The alternative, a barrier on every store into collected memory, meant about 700 edits in the compiler and the CAS, for memory that is short-lived anyway.

A correction made in part 2: scratch memory may be pointed to only from roots (the stack, C locals and globals, the VM struct) and from other scratch memory, never from object memory. The reason is not the cost of scanning it. A minor collection does not trace through old objects, so scratch memory reachable only from an old object would not be scanned, and the young objects it holds could be freed. Memory that an object, a continuation or a long-lived structure points to is therefore object memory, even if no `Hdr` heads it.

## Part 2 (done, 2026-12-25)

**Allocation sites.** Of the 526 calls into the `gc_alloc` family, 277 allocate memory that is neither a heap object nor atomic. Each was judged by where its block goes afterwards (`scratchpad` script, not kept: the tool below now checks the result):

- 192 are scratch and now use `gc_alloc_scratch` or the new `CURRY_NEW_SCRATCH`: the algebra code's term arrays (the constructors they are handed to, `sur_make`, `num_make_tuple`, `make_quantum`, `sx_make_expr`, copy them), compiler state (`Compiler`, its locals, upvalue and syntax arrays, the IR arena), reader and parser buffers, `equal?`'s frame stack, STM transaction logs, syntax-rules match temporaries, `write`'s shared-structure map, and parameterize's array of new values.
- 84 stay object memory: arrays stored in an object's field (chunk constants, record type accessors), and memory that an object, a continuation or a long-lived structure points to. The structs among them have no `Hdr`; the tool lists them in `OBJECT_STRUCTS` and checks stores into them like stores into objects: `EnvFrame`, `Actor`, `Mailbox`, `WindFrame`, `SavedBindings`, `FullCont`, `VmHandlerInfo`, `SyntaxRulesData`, `PartialFn`, `DCapture`, `SxRule`, `ModuleEntry`, `CurryVM`, `WorkItem`, `WorkPool`, `WSDeque`, `GlobCacheEntry`, `LocalDebugEntry`, `ActorStart`. That found 21 more raw stores.

**Where a pointer points.** `tools/wb-audit.py` now follows each pointer's values to their source: through locals, arguments (every call of a function, in every file), return values, pointer fields, struct initialisers, globals, the elements of a local array of pointers, and out-parameters (`vm_exn_state_save(&fc, &sp)`). Values that depend on another file stay symbolic until every file is read, then resolve together. All 769 stores of a `val_t` through a pointer are classified; an unknown store now fails the check.

It found 38 stores into object memory through a pointer (40 reported; 2 were parameterize's array of new values, which became scratch instead). The largest group is lists built through a tail pointer, `*tail = scm_cons(x, V_NIL); tail = &as_pair(*tail)->cdr;`: the store into a pair's `cdr` comes after the next allocation. Others: `scc.c` reads each constant through an out-parameter that points into a chunk's constant vector; reader label patching; `env.c`'s frame value store; the hash table and set rehash loops; the parallel map's element arrays.

Because a tail pointer starts at a C local and then moves into pairs, `gc_wb_slot` must accept a slot outside the heap and do nothing wrong there. That is now part of the rule in `gc.h`: a requirement on the collector that will give the barrier its work (a card-marking barrier checks the address range; a snapshot barrier may log a stack slot's old value at no harm).

**A bug found on the way.** `map/par` over several lists and `for-each/par` advanced the lists in place in their argument array `av`. Through `apply_arr` that array can belong to another object: with `call-with-values` passed as a procedure, it is the values object's own array, so a values object kept in a variable was emptied. They now advance a copy (test in `core_library_tests.scm`). The bug is on `main` too.

## Still to do (part 3)

1. Stores the tool does not see:
   - the JIT: stores in LLVM IR emitted by `src/llvm/bcjit.cpp` and `jit.cpp` into objects;
   - `memcpy` / `memmove` into objects (`vector-copy!`, `vector-grow`, closure and frame copies): these need a bulk barrier, `gc_wb_range`;
   - stores of pointers other than `val_t` into objects (`rtd->accessors = gc_alloc(...)`, `Chunk *` fields): the same rule, a barrier on a `void *` slot;
   - struct assignment that copies `val_t` fields into collected memory.
2. `modules/rpi/rpi.c` and `modules/vecdb/vecdb.cpp`, checked by hand or in a build that compiles them.
