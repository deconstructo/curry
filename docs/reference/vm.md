# Curry Bytecode VM

Curry's evaluation path is a **stack-based bytecode virtual machine** that
compiles Scheme ASTs to `Chunk` bytecode objects and executes them in a tight
dispatch loop.  It replaced the original tree-walking interpreter, which was deleted in
phase B2; all code entered at the REPL, loaded from files, passed via `-e`
or given to `eval` is compiled and run here.

When built with `-DBUILD_LLVM=ON`, the VM gains a **tiered JIT layer**: hot
`BcClosure` objects are compiled to native code by the LLVM ORC v2 backend
and called directly on subsequent invocations.  See [`llvm-jit.md`](llvm-jit.md)
for how that works and [`compiler-ir.md`](compiler-ir.md) for how the bytecode
is made.

---

## Architecture overview

```
Reader  →  S-expression (val_t cons tree)
              │
        compiler_compile()      classify, expand macros, lower to the tree IR,
              │                 optimise, emit        (compiler-ir.md)
              │
         Chunk (bytecode + constant pool)  ◄──►  .scc cache (~/.cache/curry)
              │
          vm_run()              interpret; a hot Chunk is translated to native
              │                 code and later calls run that   (llvm-jit.md)
           result (val_t)
```

**Three key structures** carry the runtime state:

| Structure   | Role |
|-------------|------|
| `Chunk`     | Compiled unit: byte stream, constant pool, line table, arity |
| `BcClosure` | Runtime closure: `Chunk*` + captured `Upvalue*[]` array |
| `CallFrame` | Activation record: `BcClosure*`, instruction pointer `ip`, `slots` pointer into the value stack, slot count |

The per-thread `VM *vm` holds the flat value stack (`vm->stack`,
`VM_STACK_MAX` slots), the frame stack (`vm->frames`, `VM_FRAMES_MAX`
frames), and a linked list of open upvalues.

Limits: 8,388,608 stack slots and 1,048,576 call frames (non-tail
recursion depth). Both are anonymous `mmap` reservations made by
`vm_init`, so they cost address space only; the OS gives a page real
memory the first time it is touched, and nothing ever moves. The collector
does not scan mmap memory, so a push-other-roots callback (`vm_push_roots`)
pushes the used part of every live VM's stack and frames at each
collection. Before issue #292 these were arrays inside the VM struct:
4,096 slots and 256 frames.

---

## Value stack

The VM uses a single flat array of `val_t`.  `vm->sp` points one past the
top.  Each `CallFrame` records a `slots` pointer into this array; all local
variable accesses (`OP_LOAD_LOCAL A`, `OP_STORE_LOCAL A`) are relative to
`frame->slots`.

```
stack: [ ... | callee | arg0 | arg1 | local2 | local3 | ... ]
                        ^
                   frame->slots
```

The callee sits at `slots[-1]`.  On `OP_RETURN` the callee and all args/locals
are discarded and the return value is pushed in their place.

---

## Calling convention

Before `OP_CALL N` or `OP_TAIL_CALL N`:

```
stack top →  argN-1
             ...
             arg0
             callee        ← slots[-1] of the new frame
             ...
```

For **`BcClosure` callees** (`OP_CALL`), a new `CallFrame` is pushed.
`frame->slots` is set to `sp - argc`, so the args are already in the right
place as locals 0…N-1.

For **non-BcClosure callees** (primitives, continuations)
the VM calls `apply_arr()` from `runtime.c`, pushes the result, and continues.

---

## Tail-call optimisation

`OP_TAIL_CALL N` reuses the *current* frame instead of pushing a new one:

1. The N arguments are `memmove`'d over `frame->slots[0..N-1]`.
2. `frame->closure` and `frame->ip` are updated to the new closure and its
   code start; `sp` is reset to `slots + N`.
3. Execution continues in the same `CallFrame`.

Nothing points into the old slots: closures hold copies (below).

For non-BcClosure callees, `apply_arr()` is invoked and the frame is
immediately popped (making it equivalent to a non-tail call followed by
`OP_RETURN`).

---

## Captured variables (flat closures)

Closures are flat (`docs/thoughts/flat-closures-2026-12-21.md`, done
2026-12-22): `OP_CLOSURE` copies the value of each captured variable into
the new closure's `free_vals[]`, and `OP_LOAD_UP A` reads `free_vals[A]`.
Until then curry used Lua 5's open and closed `Upvalue` objects.

Copying is correct because of two compiler rules:

- A variable that is captured and assigned lives in a box (#448). The
  closure copies the box pointer, and `set!` writes into the box.
- A variable captured before it has a value (a body `define`, a `letrec`
  binding, a named let's loop name) is either fixed up or boxed. If the
  closure is itself the value of a variable of the same group and nothing
  can call it before the store, `OP_FIX_FREE A B C` right after the store
  sets the closure's `free_vals[B]` (the closure is in `slots[A]`, or in the
  box there) to `slots[C]`. Otherwise the variable gets a box.

Nothing points into the stack, so a scope exit is just `OP_SLIDE N`, which
drops the N locals and keeps the scope's result on top, and no return,
unwind or continuation has to close anything.

---

## The compiler

### Entry points

```c
val_t compiler_compile(val_t expr);          // single expression → BcClosure
val_t compiler_compile_script(val_t forms);  // list of top-level forms → BcClosure
```

Both return a zero-argument `BcClosure`.  `vm_run(as_bcclosure(cl), 0)`
executes it.

### Compiler struct

Each lambda (or synthetic wrapper) gets its own `Compiler` on the C stack,
linked to its enclosing `Compiler` via `->enclosing`.

```c
typedef struct Compiler {
    struct Compiler *enclosing;
    Chunk     *chunk;        // bytecode being built
    Local      locals[256];  // name, depth, captured flag
    int        local_count;
    int        scope_depth;
    UpvalDesc  upvals[256];  // is_local flag + index in enclosing
    int        upval_count;
} Compiler;
```

### Variable resolution

At compile time, every name reference is resolved through three levels:

1. **Local** — linear scan of `c->locals[]` from innermost outward.
   Emits `OP_LOAD_LOCAL A` / `OP_STORE_LOCAL A`.
2. **Upvalue** — recursive walk up the `->enclosing` chain.  The
   first enclosing level where the name is a local contributes
   `is_local=1`; each further level re-captures with `is_local=0`.
   Emits `OP_LOAD_UP A`; a `set!` loads the box (`OP_LOAD_UP A`) and
   stores into it (`OP_BOX_SET`).
3. **Global** — falls through to `GLOBAL_ENV` (the same environment
   every compiled chunk uses, keeping one shared namespace).
   Emits `OP_LOAD_GLOBAL A` / `OP_STORE_GLOBAL A` where `A` indexes a
   symbol in the constant pool.

### Internal defines

Lambda bodies are pre-scanned for internal `(define …)` forms before
compilation begins.  Each name is pre-declared as a local with a sentinel
depth of `-1` (uninitialised).  This gives **letrec\*** semantics: later
definitions can reference earlier ones, but use before initialisation raises
an error.

### Lambda compilation

`compile_lambda(parent, params, body, name, line)`:

1. Creates a child `Compiler` linked to `parent`.
2. Calls `compile_params` to declare each parameter as a local (slot 0,
   1, …).  Variadic `(lambda (a b . rest) …)` sets `arity = -(N+1)`;
   the VM collects excess args into a list at `slots[N]`.
3. Scans for internal defines (pre-declares them).
4. Calls `compile_seq(body, tail=true)` — the body's last expression is
   in tail position.
5. `end_compiler` emits `OP_RETURN` and records `upval_count`.
6. Back in the parent: emits `OP_CLOSURE A` (A = constant-pool index of
   the child `Chunk*`) followed by `2 × upval_count` bytes of capture
   descriptors `[is_local, index]`.

### Special forms

| Form | Compilation strategy |
|------|----------------------|
| `quote` | `emit_const` of the literal value |
| `quasiquote` | `expand_qq()` in `eval.c` expands the template to list-construction code; result is compiled normally |
| `if` | compile test → `JUMP_FALSE` → then → `JUMP` → else |
| `begin` | `compile_seq` (sequence, last in tail position) |
| `define` | compile value → `DEF_GLOBAL` (top level) or `STORE_LOCAL` (internal) → push void |
| `set!` | compile value → `STORE_LOCAL/UP/GLOBAL` → push void |
| `lambda` | `compile_lambda` |
| `and` | short-circuit via `JUMP_FALSE`; all-true path falls through with last value |
| `or` | `DUP` + `JUMP_TRUE` to skip rest; false path pops and continues |
| `let` | `((lambda (params…) body) inits…)` — isolated frame, parallel binding |
| `let*` | nested single-binding lambdas: `((lambda (x) (let* rest body)) v)` |
| `letrec` / `letrec*` | zero-arg lambda wrapper; void placeholders then STORE |
| `named let` | zero-arg outer wrapper; slot 0 = loop closure; inner lambda captures it |
| `cond` | per-clause `JUMP_FALSE`; `=>` uses `DUP`+`JUMP_FALSE`+`SWAP`+call |
| `when` | `JUMP_FALSE` → body / void |
| `unless` | `JUMP_TRUE` → body / void |
| `do` | zero-arg lambda wrapper; step values computed before assignment; `JUMP_TRUE` exits |
| `values` | `OP_VALUES N` — bundles N values into a `T_VALUES` object |
| `apply` | `OP_APPLY N` |
| `parameterize` | `compile_parameterize()` desugars at compile time to `let + dynamic-wind` so body locals are captured as upvalues, not looked up in `GLOBAL_ENV` |

Akkadian/cuneiform synonyms are translated via `akk_translate()` before
dispatch, so Akkadian source compiles identically to its English equivalent.

### Scope-isolation pattern

All scope-forming constructs (`let`, `let*`, `letrec`, `do`, named `let`)
are compiled as **lambda calls** rather than inlined scopes.  This is
necessary because when any of these forms appears as an argument to another
call, the callee for that outer call is already pushed at a low stack slot
before the inner form runs.  If the inner form declared locals starting at
slot 0 in the *parent* frame, slot indices would collide.

Wrapping in a lambda guarantees a fresh `CallFrame` where slot 0 always
corresponds to the first local of the form.

### Jump patching

Jumps use **absolute byte offsets** within the `Chunk`.  `emit_jump` emits
the opcode and a `0xFFFF` placeholder, returning the placeholder's offset.
`patch_jump(c, placeholder)` fills in the current code position.
`OP_JUMP` (unconditional) is used for end-of-branch skips; both `JUMP_FALSE`
and `JUMP_TRUE` **always pop** their condition regardless of whether the
branch is taken.

---

## Opcode reference

Operand notation: **A** = 1-byte immediate, **B** = 2-byte little-endian
immediate (absolute offset or wide index).

### Constants and literals

| Opcode | Operand | Stack effect | Notes |
|--------|---------|--------------|-------|
| `OP_CONST` | A | → v | push `constants[A]` |
| `OP_CONST_W` | B | → v | push `constants[B]` (wide, > 255 constants) |
| `OP_TRUE` | – | → #t | |
| `OP_FALSE` | – | → #f | |
| `OP_NIL` | – | → '() | |
| `OP_VOID` | – | → void | |

### Local variables

| Opcode | Operand | Stack effect | Notes |
|--------|---------|--------------|-------|
| `OP_LOAD_LOCAL` | A | → v | push `frame->slots[A]` |
| `OP_STORE_LOCAL` | A | v → | `slots[A] = pop()`; no push |

`define` and `set!` follow `STORE_LOCAL` with `OP_VOID` to leave void on
the stack as their result.

### Global variables

| Opcode | Operand | Stack effect | Notes |
|--------|---------|--------------|-------|
| `OP_LOAD_GLOBAL` | A | → v | `constants[A]` is a symbol; looks up `GLOBAL_ENV` |
| `OP_STORE_GLOBAL` | A | v → | `set!` on existing binding; error if unbound |
| `OP_DEF_GLOBAL` | A | v → | `define`; creates binding |

### Captured values

| Opcode | Operand | Stack effect | Notes |
|--------|---------|--------------|-------|
| `OP_LOAD_UP` | A | → v | push `closure->free_vals[A]` |
| `OP_FIX_FREE` | A B C | — | the closure in `slots[A]` (or in its box) gets `free_vals[B] = slots[C]` |

### Stack manipulation

| Opcode | Operand | Stack effect | Notes |
|--------|---------|--------------|-------|
| `OP_POP` | – | v → | discard TOS |
| `OP_DUP` | – | v → v v | duplicate TOS |
| `OP_SWAP` | – | a b → b a | exchange top two |
| `OP_SLIDE` | A | … v → v | move TOS past A items below it (scope cleanup) |
| `OP_NOP` | – | – | no-op |

`OP_SLIDE N` is used by `end_scope`: after closing captured locals, it drops
N local slots while preserving the scope's result value.

### Arithmetic

All arithmetic goes through the full numeric tower (`num_add`, `num_sub`,
etc.) and promotes automatically: fixnum → bignum → rational → flonum →
complex → quaternion → … → symbolic.

| Opcode | Stack effect |
|--------|--------------|
| `OP_ADD` | a b → (+ a b) |
| `OP_SUB` | a b → (- a b) |
| `OP_MUL` | a b → (* a b) |
| `OP_DIV` | a b → (/ a b) |
| `OP_NEG` | a → (- a) |
| `OP_ABS` | a → (abs a) |
| `OP_EXPT` | a b → (expt a b) |

### Comparison

| Opcode | Result |
|--------|--------|
| `OP_EQ` / `OP_NUMEQ` | `(= a b)` — numeric equality |
| `OP_LT` | `(< a b)` |
| `OP_LE` | `(<= a b)` |
| `OP_GT` | `(> a b)` |
| `OP_GE` | `(>= a b)` |
| `OP_EQV` | `(eqv? a b)` |
| `OP_EQUAL` | `(equal? a b)` — structural |
| `OP_NOT` | `(not a)` |

### Pairs and lists

| Opcode | Operation |
|--------|-----------|
| `OP_CONS` | `(cons a b)` |
| `OP_CAR` | `(car pair)` |
| `OP_CDR` | `(cdr pair)` |
| `OP_SETCAR` | `(set-car! pair val)` → void |
| `OP_SETCDR` | `(set-cdr! pair val)` → void |
| `OP_NULLP` | `(null? v)` |
| `OP_PAIRP` | `(pair? v)` |

### Strings and characters

| Opcode | Operation |
|--------|-----------|
| `OP_STRINGLEN` | `(string-length s)` |
| `OP_STRINGREF` | `(string-ref s i)` — UTF-8 aware |
| `OP_CHARTOFIX` | `(char->integer c)` |
| `OP_FIXTOCHAR` | `(integer->char n)` |

### Type predicates

`OP_NUMBERP`, `OP_STRINGP`, `OP_SYMBOLP`, `OP_CHARP`, `OP_BOOLP`,
`OP_PROCP`, `OP_VECTORP` — each pops TOS and pushes `#t` or `#f`.
`OP_PROCP` returns `#t` for any procedure.

### Vectors

| Opcode | Operand | Operation |
|--------|---------|-----------|
| `OP_MAKEVEC` | A | `(make-vector len [fill])`; A = 1 or 2 |
| `OP_VECREF` | – | `(vector-ref vec idx)` |
| `OP_VECSET` | – | `(vector-set! vec idx val)` → void |
| `OP_VECLEN` | – | `(vector-length vec)` |

### Control flow

| Opcode | Operand | Notes |
|--------|---------|-------|
| `OP_JUMP` | B | unconditional absolute jump |
| `OP_JUMP_FALSE` | B | pop TOS; jump if `#f` |
| `OP_JUMP_TRUE` | B | pop TOS; jump if not `#f` |

**Important**: both conditional jump opcodes **always pop** their condition
regardless of whether the branch is taken.  Compiler code that emits a
conditional jump must not emit a separate `OP_POP` for the test value.

### Calls and returns

| Opcode | Operand | Notes |
|--------|---------|-------|
| `OP_CALL` | A | call with A args; push new `CallFrame` for `BcClosure` |
| `OP_TAIL_CALL` | A | tail call; reuses current frame for `BcClosure` |
| `OP_RETURN` | – | pop frame; result replaces callee+args window |

### Closures

| Opcode | Operand | Notes |
|--------|---------|-------|
| `OP_CLOSURE` | A | create `BcClosure` from `constants[A]` (a `Chunk*`); followed by `2 × upval_count` capture bytes |

`OP_CLOSURE` capture bytes: pairs of `[is_local : u8, index : u8]`.
`is_local=1` copies `frame->slots[index]` of the current frame.
`is_local=0` copies `closure->free_vals[index]` of the current closure.

### Apply and multiple values

| Opcode | Operand | Notes |
|--------|---------|-------|
| `OP_APPLY`, `OP_TAIL_APPLY` | A | `(apply fn arg… list)`; A = total stack items including fn; flattens last list, then runs fn as an ordinary call (a closure gets a VM frame, no C frame) |
| `OP_VALUES` | A | bundle A values; no-op if A = 1 |
| `OP_VALUES_TO_LIST` | – | replace the top of the stack (a multiple-values object, or one value) with a list; `(call-with-values p c)` is `c p SWAP; CALL 0; VALUES_TO_LIST; APPLY 2` |
| `OP_CALL_WITH_VALUES`, `OP_TAIL_CALL_WITH_VALUES` | – | no longer emitted (kept so the VM still runs old bytecode) |

### Exception handling

| Opcode | Operand | Notes |
|--------|---------|-------|
| `OP_PUSH_HANDLER` | B | push handler frame; B = fallback offset (reserved) |
| `OP_POP_HANDLER` | – | pop handler frame |
| `OP_RAISE` | – | raise TOS as exception via `scm_raise` |
| `OP_HANDLER_RETURNED` | – | a `with-exception-handler` handler returned from a non-continuable raise: pop its value and raise a `handler-returned` error (#407) |

### I/O

| Opcode | Operation |
|--------|-----------|
| `OP_DISPLAY` | `(display v)` → void |
| `OP_WRITE` | `(write v)` → void |
| `OP_NEWLINE` | emit newline → void |

---

## Execution state

The per-thread `VM` struct (`vm.h`) holds everything a running program needs
that is not in the heap:

| Field | Meaning |
|-------|---------|
| `stack`, `sp`, `stack_max` | The value stack and its top |
| `frames`, `frame_count`, `frames_max` | The `CallFrame` stack |
| `handler_stack`, `handler_count` | One `VmHandlerInfo` per active `OP_PUSH_HANDLER`: the frame count and `sp` to restore, and the catch offset |
| `param_bindings` | The bindings `parameterize` has made on this thread, innermost first |
| `sr_local_macros`, `sr_local_vars` | What the syntax-rules expander reads while a transformer runs |
| `overflowed`, `relaxed`, ... | Stack-overflow bookkeeping (below) |

Anything the collector must see is in this struct or in the stack, not in a
thread-local variable: the collector scans the `VM` struct and, through
`vm_push_roots`, the used part of every live VM's stack and frames, but it
does not scan thread-local storage.

Limits: 8,388,608 value slots and 1,048,576 frames. A stack overflow raises a
catchable error; while the handler runs the limits are relaxed
(`VM_RELAX_FRAMES`, `VM_RELAX_SLOTS`) so the handler has room, and the
relaxation ends when the handler's action finishes or control lands below the
frame count it started at (`vm_relax_end`).

### `CallFrame`

```c
typedef struct {
    BcClosure *closure;     // the function running
    uint8_t   *ip;          // the next instruction to run in it
    val_t     *slots;       // base of its window in vm->stack
    int        slot_count;
    ...                     // profiler fields
    uint8_t    flags;       // FRAME_CALLEE_SLOT | FRAME_FROM_C
} CallFrame;
```

- `ip` is the interpreter's own program counter, saved in the frame, so
  nothing about a suspended frame lives in a C local. For a frame that is
  waiting for a call to return, `ip` is the offset after the call
  instruction.
- `FRAME_CALLEE_SLOT`: the callee was pushed just below `slots`
  (`OP_CALL`'s convention: callee, then arguments). `OP_CALL_GLOBAL` looks
  the callee up and never pushes it. `pop_frame` needs the bit to know how
  many slots to remove on return. A tail call reuses the frame and leaves it.
- `FRAME_FROM_C`: the frame was made from C, not by a call opcode (a nested
  `vm_run` from `apply_arr`, or `bcjit_enter` for native code). Such a frame
  has a C caller that is not on the VM stack. Nothing reads the bit yet: the
  continuations work does (see below).

Where each kind of frame comes from:

| Frame | Made by | `FRAME_CALLEE_SLOT` | Stack below `slots` |
|-------|---------|---|---|
| Interpreter call | `OP_CALL` | set | the callee |
| Interpreter call | `OP_CALL_GLOBAL` | clear | the caller's operands |
| Nested `vm_run` | `apply_arr` (C code calling Scheme) | set | the procedure `apply_arr` pushed, below it the caller's operands |
| Native function | `bcjit_enter` | clear | the caller's operands; the arguments were *copied* on top |

The last two rows are why a frame that C or native code enters has a
different layout from one the interpreter enters.

## The dispatch loop

`vm_run` (`vm.c`) is one function. With a GNU-compatible compiler it dispatches
through a table of label addresses (`CASE(OP_X)` and `NEXT` are computed
`goto`s); otherwise the same code is a `switch`. There is no per-instruction C
call. Before each instruction the loop tests two flags, both false in the
normal case: the debugger hook, and a pending interrupt (Ctrl-C, a thread
interrupt), which raises `interrupted`.

The call opcodes read their operands and examine the callee. Then:

1. a **`BcClosure`**: a new `CallFrame` is pushed in the same loop (for a tail
   call the current frame is reused), unless it has native code, in which case
   `jit_invoke` runs that and the result is pushed;
2. **anything else** (a primitive, a parameter, a record constructor, a
   continuation, an applicable object): `apply_arr()`, which calls the
   primitive's C function or handles the object, and raises `not a procedure`
   for something that cannot be called.

Global variables are bound in cells (`Cell`, `object.h`): one object per name,
never replaced and never moved. A chunk's inline cache (`glob_cache`) holds, for
each name constant, the address of that cell's value once the name has been
used, with no version to check. Arithmetic and `car`/`cdr`
opcodes check that the global still holds the primitive they were compiled
for, and fall back to a real call if the program redefined it.

## Calls between C and Scheme

C code calls Scheme through `apply()` and `apply_arr()` (`runtime.c`). For a
bytecode closure that is a **nested `vm_run`**: a new C frame whose handler
table is several kilobytes, running a new dispatch loop above the frames
already on `vm->frames`. That is why a function that recurses through
`apply` or `map` runs out of C stack long before it runs out of VM stack;
`check_c_stack_depth` turns it into a catchable `stack-overflow` instead of a
crash. `map`, `for-each`, `vector-map`, `sort`, `with-mutex`, the conditions
system and every module callback all call Scheme this way. A C frame like
that is a barrier for continuations (below).

Native code calls through `bcjit_call`, which calls the callee's native
function directly if it has one and otherwise `apply_arr`.

## Control records and exceptions

`eval.h` defines one thread-local **control stack** of records, in the order
the program entered them:

| Kind | Pushed by | Meaning |
|------|-----------|---------|
| `CTL_HANDLER` | `with-exception-handler`, `guard`, `SCM_PROTECT` in C | A place a raise can jump to |
| `CTL_WIND` | `dynamic-wind`, and C primitives that need cleanup (`with-mutex`, `with-output-to-string`, the `with-*-file` family, `call-with-port`, `atomically`, ...) | An `after` action that must run when the extent is left |
| `CTL_ESCAPE` | `call/cc` | The continuation can be escaped to while its record is on the stack; after that it can be entered from its copy, if it has one |
| `CTL_SKIP` | the unwinder | A stretch of the stack that was jumped over |

A raise finds the newest handler, **unwinds** the control stack to it (running
the `after` thunk of every wind record it passes, newest first) and
`longjmp`s. A handler record saves the frame count, `sp` and open upvalues,
so the `longjmp` leaves the VM consistent even when it skips nested
`vm_run` C frames. `raise-continuable` calls the handler without unwinding.
A Debug build checks after every unwind that the wind list and the control
stack agree (`ctl_check`).

`guard` compiles to `OP_CALL_CC` plus a handler, which is why the JIT refuses
a function that contains one.

## Continuations

**`call/cc` is both an escape and a full continuation.** The interpreter (and
native code, in `bcjit_call`) copies the VM's frames and value stack
(`full_cont_capture`) when it sees a call of `prim_call_cc` and no C frame that
cannot be re-entered lies on the stack (`vm_frames_barrier`). `prim_call_cc`
takes that copy (`vm->pend_cc`, checked against `sp` and the frame count) and
adds what it always had: a `setjmp` and a `CTL_ESCAPE` record. Entering the
continuation:

- while the record is live is the escape it always was (`longjmp`, unwinding
  the control stack), so every escape that worked still does;
- after the `call/cc` has returned (no record) enters the copy
  (`full_cont_enter`): the wind list is rewound, the frames and stack are
  replaced, and the value is delivered. From deeper in the C stack (a nested
  `vm_run`, native code) it first abandons those C frames with a `longjmp` to
  the outermost `vm_run`; the `call/cc` records they leave are dropped
  (`ctl_drop_escapes_above`), because those frames will never run again.

A `call/cc` with no copy (under a barrier such as `filter`, called by a C
primitive, or from `OP_CALL_CC` for `guard`) is escape-only, as before.
`call/cc-full` is the same capture without the escape record
(`prim_call_cc_full`), kept for the tests.

**Captures share.** A frame changes only while it is the running one, and every
return goes through `pop_frame` or `bcjit_leave`. `vm->cap_low` is the lowest
`frame_count` since the last capture (the return paths keep it; a capture sets
it to the current count), so the frames below `cap_low - 2` have not run since
then. A capture copies frames and slots from there up, and its `FullCont` points
at the node of the previous capture's chain that holds the last shared frame
(`parent`, with `sf` and `ss`, the first frame and slot held here). Nodes that
hold only frames above the shared ones are left out, so a generator that yields
a million times keeps a chain no longer than the stack is deep, and a chain
longer than `FULL_CONT_CHAIN_MAX` is copied whole by the next capture.
`vm_frames_barrier` starts its scan at the same place: those frames passed it at
the last capture. Anything that sets `frame_count` other than a return sets
`cap_low` to 0 (no sharing for the next capture) or, for an escape, lowers it as
a return does (`vm_frames_set_note`); entering a continuation also forgets the
last capture. A capture costs about 1 µs at any depth; entering one copies the
whole stack back. `tests/call_cc_share_tests.scm` re-enters old continuations
after later captures shared with them. See
[`core-library-plan.md`](core-library-plan.md) for the design and the steps.

---

## Interoperability with C code

- **VM → C**: any non-`BcClosure` callable (primitive, continuation) is
  dispatched via `apply_arr()` from `runtime.c`. The VM pushes the result
  and continues.
- **C → VM**: `apply()` and `apply_arr()` detect `BcClosure` callees and
  dispatch to `vm_run()`, so primitives such as `map` can call compiled
  closures.
- **`eval`, `load`, `import`, module loading**: all compile (`vm_eval`) and
  run on the VM. A compile error in a special form raises a Scheme error.
  There is no tree-walking interpreter (it and the `tree-eval` primitive
  were removed in phase B2).
- **Thread-local VM**: `vm` is `_Thread_local`; each thread (including actor
  threads) must call `vm_init()` before invoking `vm_run()`.  This ensures
  actors don't race on a shared VM state.
- **Exception safety**: `prim_call_cc` and `prim_with_exception_handler` save
  and restore `vm->frame_count` and `vm->sp` around
  `setjmp`/`longjmp` so that a `longjmp` that skips nested `vm_run` frames
  leaves the VM in a consistent state.

---

## Known limitations

- **`call/cc`**: full re-entrant continuations, except one captured inside a
  `guard` body or under a C primitive that calls back into Scheme, which is an
  escape only, and one entered while a handler is active (see "Continuations today" above and `language.md`).
- **Jump range**: jump targets are 16-bit absolute offsets, limiting chunk
  size to 65535 bytes.  Extremely large generated functions may hit this
  limit.
- **Upvalue count**: capped at 256 per closure by `MAX_UPVALS`.
- **Local count**: capped at 256 per frame by `MAX_LOCALS`.
- **`parameterize` gensym cap**: `compile_parameterize` handles at most 32
  bindings per form (a compile-time constant `MAX_PARAMS`).  Pathological
  uses beyond that are silently truncated.
