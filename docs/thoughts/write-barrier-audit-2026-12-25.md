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

## Part 3 (in progress, 2026-12-26)

**Bulk copies.** A `memcpy`, `memmove` or `memset` into object memory that holds references now needs the barrier: `gc_wb_memmove(dst, src, n)`, one call because a snapshot barrier must see the old values before they go. The tool checks every such call (also in the `__builtin___*_chk` forms that macOS's headers produce) whose destination type can hold a reference, with the same exception for filling in memory just allocated, through a local or a member path such as `fc->stack`. 81 such copies; `vector-copy!` was the one into an existing object. `frame_grow` copied into its first new array after allocating the second (reordered), and `read_chunk` cleared memory `gc_alloc` had already zeroed (removed). New atom `atomic`: `gc_alloc_atomic` memory and an object's fields that hold no references (string characters, bytevector data).

**Pointers other than `val_t`.** Decided with Scáth on 2026-12-26: a pointer store into object memory needs the barrier only if the field can hold a pointer into the collected heap, judged from everything assigned to the field anywhere. The alternative, a barrier on every pointer store into an object, meant about 250 more edits for fields that only hold a `FILE *`, Qt objects or libffi types. Cost of the choice: a field that starts to hold a heap pointer makes all its stores need the barrier, and the checker reports them.

New in `gc.h`: `GC_WB_PTR(obj, field, p)`, `GC_WB_PTR_AT(lvalue, p)` (a `sizeof` that checks the types without running anything, then a `memcpy` store, which is safe under C's aliasing rules), and `gc_wb_ptr_slot_atomic_relaxed` for `env.c`'s atomic frame arrays. 87 stores now use them: owned arrays set on an object (`c->constants = gc_realloc(...)`, record type accessors), links between structures (`fc->parent`, `e->next`, actor mailboxes), and port buffers, whose union shares storage with the `FILE *`.

To classify them the tool learnt more ways a pointer travels: loads through a pointer-to-pointer parameter or local (`*frame_ptr`, a linked-list walk through `HandleEntry **pp`), the elements of an array that a field or a global points to (`n->as.call.args[i]`, `handle_tab[h]`), functions that call a function they are given (`gc_with_alloc_lock`, `pthread_create`, `wind_push_cleanup`), out-parameters a function never writes, C++ `new` and library functions (outside the heap), and the barrier calls themselves as assignments. 1342 stores of `val_t` or other pointers: none unknown, none into object memory without the barrier; 251 into fields that never hold a heap pointer.

**Struct copies.** An assignment that copies a whole struct holding references (`fc->frames[i] = vm->frames[i]`) is checked like a bulk copy, by the memory it writes. 23 of them; one was wrong: `full_cont_capture` filled the continuation's frame array after allocating its stack copy. Each array is now filled straight after its own allocation. Indexed stores into an array a member path was just set to (`fc->frames[i]` after `fc->frames = gc_alloc(...)`) count as filling in new memory, as bulk copies already did.

**The JIT.** `src/llvm/bcjit.cpp` is the only code that builds IR at run time, and it emits three kinds of store: VM stack slots, `vm->sp` and the current frame's `ip`. None is object memory. Every change to an object goes through a C helper (`bcjit_cons`, `bcjit_store_global`, ...), which the tool checks. A comment by those stores says so, for later changes. (`src/llvm/curry_llvm.cpp` lets Scheme programs build their own IR; that is outside this rule.)

**Modules not built on macOS.** Checked by hand. `modules/vecdb/vecdb.cpp` keeps its data in a C++ `std::map` of `std::vector<float>`: no Scheme values, not the collected heap. `modules/rpi/rpi.c`: the camera's fields are filled straight after allocation and hold only uncollectable or `mmap` pointers; a GPIO watcher keeps its Scheme callback in `malloc` memory registered with `gc_add_roots`, so it is a root. No change needed.

Part 3 is done. Every store the C code makes into object memory goes through the barrier, or fills in memory just allocated, and `tools/wb-audit.py` checks it. The barrier functions are still plain stores: the collector that gives them work is the next step (D8's purpose, and step 3 of phase 1).
