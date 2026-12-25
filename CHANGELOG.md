# Changelog

### Unreleased

**Fixed: `map/par` over several lists and `for-each/par` emptied a values object passed to them through `apply` (#951).** With `call-with-values` called as a procedure, the consumer's arguments are the values object's own array, and these two advanced the lists in that array, so a values object kept in a variable lost its lists. They now work on a copy.

**Changed: `record-type-field-names` returns a vector of the type's own fields, as R6RS says (#846).** It returned a list, and for a type with a `(parent ...)` clause it also listed the parent's fields. Code that treats the result as a list needs `vector->list`. **Added:** `record-type-parent`, also from `(rnrs records inspection)`, returns a record type's parent or `#f`. The `rtd-field-names` property of `(srfi 279)` is unchanged: a list of all fields, the parent's first.

**Fixed: a curry installed with `cmake --install` could fail to start or not find its libraries (#917, #919).** The install step removed the library path that the build had set, so if, for example, the garbage collector's library is in `/usr/local/lib`, the installed curry could load an older one. It now keeps the path; a packager who does not want it sets `-DCMAKE_INSTALL_RPATH_USE_LINK_PATH=OFF`. The Scheme libraries are always installed in `lib/curry/modules`, where curry looks; on systems that use `lib64` they went there.
**Fixed: 64-bit integers outside the fixnum range (-2^61 to 2^61-1) came back as other numbers (#924).** SQLite returned 9223372036854775807 as -1. `(curry sqlite)`, `(curry neo4j)`, `(curry redis)`, `(curry git)`, `(curry posix)` and `(curry ffi)` now return them as they are, and SQLite, Neo4j, `redis-incrby!` and the 64-bit FFI types accept them; an integer over 64 bits raises an error. In the FFI such an argument was passed as 0 without an error. **Changed:** a `uint` or `uint32` result of a foreign function is never negative now: 4294967295 was returned as -1. For C modules, `curry.h` has the new functions `curry_make_int64`, `curry_make_uint64`, `curry_get_int64` and `curry_get_uint64`. **Fixed:** `random-integer` misread a bound that was not a fixnum, and now accepts any exact integer (#928); a whole-number coefficient of `series`, or a limit, from 2^61 on became another number (#929).

**Fixed: after a refused argument, `(curry redis)` damaged the next command (#930).** The start of the command had already been sent. A command is now sent only when it is complete.

**Fixed: faults in `(curry neo4j)` with bad replies, large parameters and failed transactions (#898, #902).** A reply that was nested very deeply overflowed the stack, a message without end used all memory, and after an error in the middle of a reply the next query was given the rest of the old one. Replies are now limited to 1000 levels and 256 MB for each message, and after an error the module resets the connection, or refuses to use it if the position in the stream is lost. Parameters over 256 MB in encoded form are refused; before, a value whose parts are shared could grow without limit. A server that has closed the connection gives an error; before, it could end the process (SIGPIPE), and with TLS on Linux it still can. **Changed:** in a transaction that an error has ended, `neo4j-run` and `neo4j-commit` raise an error, and `neo4j-rollback` does nothing. Before, a query with such a transaction handle, or with one already committed, was run and committed on its own. A second `neo4j-begin-tx` on a connection raises while a transaction is open. `neo4j-connect` closes its socket when the login fails. Each query is also about 80 ms faster when TCP held back the last part of a message (measured with a stand-in server on the same computer).
**Fixed: four faults in `(curry ffi)`.** The type and name lists given to `%ffi-make-fn`, `%ffi-make-fn-variadic`, `%ffi-make-callback` and `%ffi-make-struct-type` are copied, so a program that changes such a list later no longer crashes or corrupts a call (#897). A call that raises while its arguments are converted, and a declaration that raises, no longer leak memory (#905), and running out of memory there ends with curry's message, not a crash (#906). Threads that make foreign calls at the same time no longer convert values as the wrong type (#923).
**Added: `(curry rpi)` opens connector pins by name.** `(gpio-open 'pin11 'output)`, `(i2c-open 'pin3)`, `(spi-open 'pin24 1000000 0)` and `(pwm-open 'pin32)` mean the same place on the connector of every supported board. A pin without the function, a function that is not enabled, and GPIO on a pin that a bus is using raise an error that says what to do. The calls with numbers are unchanged.

**Added: `(curry rpi)` knows the 40-pin connector of a board.** `(rpi-board-info)` names the board, and `(rpi-pin-info 'pin11)` gives a pin's GPIO chip and line, its I2C, SPI and PWM functions, and how to enable them. There are files for the Orange Pi 5 Plus, and, not yet tested on the real boards, for the Raspberry Pi 4 Model B, 3 Model B and 3 Model B+. Another board needs one Scheme file and no C code: see "Adding a board" in `docs/reference/module-rpi.md`.

**Fixed: `(cond-expand ((library (foo)) ...) (else ...))` raised when `(foo)` exists but a library it imports does not (#918).** It now chooses the next clause. This happens with a Scheme library over an optional C module that was not built, such as `(curry sync)`. Any other error in the library is still raised. "module not found" errors have the new code `module-not-found`, so an uncaught one now prints as `Error [module-not-found]: ...`.

**Added: `(curry rpi)` builds with libgpiod 2.x as well as 1.x.** libgpiod 2 replaced the interface that the module used. The procedures are the same with both. Some `gpio-open` messages change: they now name the line and the chip.

**Changed: `(curry rpi)` is a Scheme library over the C module `(curry rpi-core)`.** The exported names and what they do are unchanged. This prepares for board descriptions written in Scheme. **Upgrading in place:** delete the old `lib/curry/modules/curry/rpi.so`, which the loader would still pick before the new `rpi.scm`.

**Fixed: `gpio-watch` with a Scheme procedure crashed at the first edge (#909).** The watcher's thread had no VM. An error in the callback is now printed and the watcher goes on. **Fixed: `gpio-close` freed a line that a watcher was using (#910).** While a line is watched, or another thread is in `gpio-wait-edge` on it, `gpio-close`, `gpio-wait-edge` and `gpio-watch` now raise an error, and so does `gpio-unwatch` called from a `gpio-watch` callback, which could wait for itself for ever. The example in `docs/reference/module-rpi.md` opened the line as `'input` and gave a callback of one argument; neither works. The timestamp is the kernel's monotonic clock, not the time since 1970.

**Fixed: PWM works without root when a udev rule grants access (#914).** The kernel creates the files of an exported channel writable by root only, and udev changes them a moment later; `pwm-open` returned before that, so `pwm-set!` failed with "Permission denied". `pwm-open` now waits up to a second for the files to be writable, and raises an error if they are not. The udev rule in `docs/guides/RPI.md` never reached those files and is corrected. New guide: `docs/guides/orange-pi-5-plus.md`.

**Fixed: size, range and lifetime faults in `(curry rpi)` (#891).** An integer argument outside its range now raises an error; before, it was shortened, so `(i2c-open 4294967301)` opened bus 5. This is a small breaking change: I2C addresses are 0-127 and register numbers 0-255, a negative `uart-read-line` timeout is refused, and the speed and mode of `spi-open` and the timeouts of `gpio-wait-edge`, `uart-read-line` and `watchdog-open` must be exact integers (another value, such as `1e6`, was silently replaced by the default). `watchdog-open` checks its timeout before it opens the device, which starts the timer. A camera driver that supplies more than four buffers no longer overflows the camera record, a closed camera handle is refused, and the garbage collector can no longer free the record while the camera is open. A garbage collection no longer ends a `gpio-watch` thread. `uart-write` writes all its data or raises an error.

**Fixed: `pwm-open` says why a channel cannot be exported (#908)**, for example "Permission denied" or that a kernel driver uses the channel, where it said that the sysfs node "did not appear".

**Changed: closures are flat.** A closure now holds copies of the values it captures, so making one no longer allocates an `Upvalue` per captured variable (24% of all bytes allocated across the r7rs benchmarks, 35-62% on `graphs`, `cpstak`, `lattice`, `conform` and `peval`), and reading a captured variable is one load. A captured variable that is assigned already lived in a box (#448), so behaviour does not change; a closure that captures a body define or `letrec` binding before it has its value is completed by the new instruction `OP_FIX_FREE` once the value is stored, or the variable gets a box. `spawn` and futures hand the closure itself to the new thread instead of a private copy; what the thread sees is the same. Measured on a Release build with LLVM, best of 3: `graphs` 132 to 73 s (1.8× faster), `cpstak` 88 to 71 s, `lattice` 69 to 61 s, `conform` 47 to 42 s, `peval` 35 to 32 s; `tak`, which makes no closures, unchanged. Opcodes are renumbered (`.scc` format v18; old cache files are recompiled). See `docs/thoughts/flat-closures-2026-12-21.md`.

**Breaking (embedding and C modules): `CurryVMState` has no `open_upvalues` field, and `T_UPVALUE` is gone.** `curry_vm_state_save` never needs it now. A program that embeds curry and allocates `CurryVMState` must be recompiled against the new `include/curry.h`; one that set or read the field must stop doing so. A C module that named `T_UPVALUE` no longer compiles; no such object has been made since closures became flat. The type number 54 is free.

**Fixed: the editor grammars and the LSP table missed every builtin not registered with `DEF` (#850).** `tools/gen-editor-syntax.py` found builtins by searching `src/*.c` for `DEF(...)`, so `map`, `for-each`, `vector-map`, `dynamic-wind` (Scheme, in `src/core.scm`), `current-output-port` and the other port parameters, aliases such as `bitwise-length`, the matrix, multivector, spinor and tensor procedures, and macros such as `syntax-case` were not highlighted and had no hover text, while 42 internal `%` helpers were listed. The generator now asks a built curry: the new option `curry --list-globals` prints every global name after start-up with its kind (procedure, syntax or value). Regenerating needs a curry built with `-DBUILD_LLVM=ON -DBUILD_FFI=ON`, because only such a build has the JIT and FFI procedures; the generator refuses another build. A new test, `editor_syntax_current`, fails in such a build when the checked-in files are out of date.
**Fixed: `fold-left` and `fold-right` take several lists (#852).** R6RS `(rnrs lists)` and SRFI 1 / `(scheme list)` allow `(fold-left f acc list1 list2 ...)`, calling `(f acc x1 x2 ...)`, and `(fold-right f acc list1 list2 ...)`, calling `(f x1 x2 ... acc)`; curry accepted one list and refused more with "too many arguments". With several lists the fold stops at the end of the shortest, as `map` does (R6RS asks for lists of one length). Both are now Scheme, in `src/core.scm`, as `map` and `for-each` are, so a continuation captured inside `f` can be re-entered; before, that raised `continuation-expired`. Measured on a Release build with LLVM over a list of a million elements: `fold-left` about a third faster, `fold-right` 5-25% faster; with the JIT off, the same or a little faster. One message changes: `(fold-left + 0 5)` says "not a list" where it said "not a proper list", as `map` does.

**Added: SRFI 151 / `(scheme bitwise)` and the R6RS `(rnrs arithmetic bitwise)` procedures.** `(import (scheme bitwise))` or `(import (srfi 151))` gives all of SRFI 151 (`bitwise-eqv`, `bit-set?`, `copy-bit`, `bit-field`, `bit-field-rotate`, `bits->list`, `bitwise-fold`, `make-bitwise-generator`, ...). New in the core, with no import: `bit-count` and `integer-length` (SRFI 151), and the thirteen R6RS names `(rnrs arithmetic bitwise)` lacked: `bitwise-if`, `bitwise-bit-count`, `bitwise-length`, `bitwise-first-bit-set`, `bitwise-bit-set?`, `bitwise-copy-bit`, `bitwise-bit-field`, `bitwise-copy-bit-field`, `bitwise-rotate-bit-field`, `bitwise-reverse-bit-field`, `bitwise-arithmetic-shift`, `-left` and `-right`. `(import (rnrs))` and `(import (rnrs arithmetic bitwise))` see them. They work on bignums through GMP; a result over 2^31 bits is refused with `index-out-of-range` before it is built. Where the two standards give one operation different argument orders (`bit-set?` and `bitwise-bit-set?`, ...) both are provided as the standards define them; `docs/reference/srfi/s151.md` lists the differences. Every new name has Akkadian names (*minût-ṣibtim* and 𒇲𒄿𒈷𒁹𒁹 for `bit-count`, ...). A program that defines one of the new core names itself is not affected: its definition replaces the builtin.

**Added: `bitwise-ior`; `bitwise-or` is deprecated.** `bitwise-ior` is the name SRFI 151 (R7RS-large `(scheme bitwise)`), R6RS and SRFI 60 use for inclusive or; curry called it `bitwise-or`, which no standard defines. `bitwise-or` is now the same procedure under its old name, so existing code keeps working, and it will be removed in the release after next: change `bitwise-or` to `bitwise-ior`. The Akkadian names *ištēn-ṣibtim* and 𒀸𒁹𒁹𒁹 now name `bitwise-ior`. One visible difference: `(procedure-name bitwise-or)` is now `bitwise-ior`. Every use in curry's libraries, tests, examples and documentation is changed. `docs/reference/language.md` no longer lists `bit-and`, `bit-or`, `bit-xor` and `bit-not`, which never existed (#849).

**Fixed: re-entering a continuation captured inside `guard` blamed "a C primitive that calls back (filter, ...)" (#843).** A `call/cc` inside a `guard` body is an escape only (`docs/reference/language.md`). The error for entering it later now says it was captured inside a guard body; one captured under a C primitive that calls back into Scheme names that primitive (`vector-for-each`, `with-read-lock`, ...). The words "(prototype limit)" are gone from the continuation errors.

### 1.42.0 - 2026-12-21

**Documentation: a continuation cannot be re-entered while `guard` or `with-exception-handler` is active.** `docs/reference/language.md` said re-entry worked inside the same `guard` body. It does not, in either direction: a `call/cc` made inside such a body is an escape only, and entering a continuation from inside one raises `continuation-expired`. The error message for the first case names the wrong cause (#843).

**Fixed: a program run from the `.scc` cache was 14-27% slower than the same program compiled fresh (#838).** A chunk read from the cache had no global cache and no module-form cache, so every global load, global call and open-coded primitive in it did a full lookup by name, every time. The loader now gives it both, as the compiler does. Measured on a Release build with LLVM, cached run before and after: `fib` 83 to 66 ms, `nbody` 2880 to 2263 ms, `mandelbrot` 4672 to 4017 ms. A cached run is now as fast as a fresh compile.

**Fixed: `sqlite-close` left the connection open when a statement made from it was still unfinalized (#834).** `sqlite3_close` refuses such a close with `SQLITE_BUSY`; the module ignored the result and freed its wrapper, so the connection (and a file database's locks) stayed open until the process exited. It now uses `sqlite3_close_v2`, which closes the connection when its last statement is finalized; until then those statements keep working, as they did. The unused database pointer in a statement handle is gone.

**Changed: a `call/cc` capture shares the frames that have not run since the previous capture, so it no longer costs O(depth).** Step 6 made every `call/cc` copy the VM frames and stack: 88 µs at depth 10000 against 0.8 µs for the old escape-only `call/cc`, and a recursion that captured at each level used O(n²) memory. A capture now copies only the frames above the lowest one that returned since the last capture (about 1 µs at any depth; 2000 captures at depth 10000 went from 176 ms to 1.9 ms) and links to the previous capture for the rest; a recursion that captures at each level is O(n). Entering a continuation after its `call/cc` returned still copies the whole stack back. `vm_frames_barrier` skips the same unchanged frames. No behaviour changes. One extra compare on the return path (`pop_frame`, `bcjit_leave`) is within noise on `fib`, `tak` and the loops. See `docs/reference/vm.md`, "Captures share".

**Fixed: a forged handle reached the C library of nearly every C module with a pointer of the program's choosing (#165's second half, the same bug as #828).** #165 checked that a handle's pointer bytes had the right type and length, but not where the pointer came from, so `(redis-close! (cons 'redis-conn (bytevector 1 2 3 4 5 6 7 8)))` still called `close` and `free` on address `0x0807060504030201`, and a handle used after its close was a use after free or a double free. The core now keeps a table of every pointer a module made a handle of, with its tag (`curry_handle_make`, `curry_handle_get`, `curry_handle_release` in `include/curry.h`); `(curry regex)`, `redis`, `git`, `sqlite`, `graphql`, `mqtt`, `neo4j`, `storage`, `posix` (directory streams), `ldap`, `piper`, `vecdb`, `qt6` and `rpi` accept a handle only if its pointer is in the table under its tag. A forged handle, a handle of another kind and a closed handle raise `not a live <tag> handle`; the predicates (`regex?`, `gpio?`, ...) answer `#f` for them; a second close raises. `neo4j-disconnect` no longer accepts a transaction handle (it used to free the connection under it). `(curry sync)` has its own table from #830 and is unchanged; `(curry network)` has its own checks from #158. The `ldap`, `piper`, `qt6`, `rpi` and `vecdb` changes were not compiled where this was written (no libraries for them); CI builds them.

**Changed: `call/cc` is a full continuation (step 6 of full continuations).** A continuation can be entered again after its `call/cc` has returned, any number of times, so generators, coroutines and `amb` work, and `dynamic-wind` runs its thunks on every entry and exit. A `call/cc` that has not returned is still an escape with the behaviour it had, so early exits through handlers, `guard`, `with-output-to-string`, `with-mutex`, `with-*-file` and C callbacks are unchanged. Behaviour changes to know about: (1) calling a continuation after its `call/cc` returned used to raise `continuation-expired`; it now re-enters, unless the `call/cc` was made under a C primitive that calls back into Scheme (`filter`, `fold-left`, ...), where it still raises, with a clearer message; (2) re-entering raises `continuation-expired` under another handler, across a C cleanup (`with-output-to-file`, `call-with-port`, `atomically`, ...) or on another thread, and names which; (3) a capture copies the VM frames and stack, so it costs O(depth): in a Release build one `call/cc` that escapes went from 0.8 µs at any depth to 1.1 µs at depth 0, 8 µs at depth 100, 27 µs at depth 1000 and 88 µs at depth 10000. `call/cc-full` is kept as the same capture without the escape record. See `docs/reference/language.md`.

**Fixed: a loop that left through `call/cc-full` on every pass grew the frame stack once the loop was native code (#831).** A frame resumed from a continuation copy that made a tail call into JIT code stayed on the frame stack for the length of the native call, so each escape added a frame and each capture copied a longer stack: 200000 passes took six minutes with the JIT on and 43 ms with it off. Such a frame now makes its tail calls in the interpreter. Only a frame resumed from a copy is affected, so code that never re-enters a full continuation runs as before.

**Fixed: a forged or destroyed `(curry sync)` handle reached `pthread_*` and `free` on an arbitrary address (#828).** A handle is a pair with a pointer in a bytevector, and only its tag and length were checked: `(mutex-lock! (cons 'mutex (bytevector ...)))` locked, unlocked or freed any address, and a handle used after `mutex-destroy!` (or any `*-destroy!`) was a use after free or a double free. Each pointer a `make-*` procedure returns is now recorded with its kind, and every operation and predicate accepts only a recorded pointer under its own tag. Mutexes are error-checking, so unlocking one the thread does not hold, locking one it already holds (this used to deadlock) and destroying a locked one raise an error instead of being undefined behaviour; `cond-wait!` and `cond-wait-timeout!` raise when the mutex is not held. The other modules named in #165 have the same handle shape and are not changed here.

**Changed: `with-mutex` is a Scheme procedure, so a continuation can be captured inside it (step 5c of full continuations).** `(curry sync)` is now a Scheme library over the C module `(curry sync-core)`; every name is still exported from `(curry sync)`. `with-mutex` is a `dynamic-wind` over `mutex-lock!` and `mutex-unlock!`: entering a `call/cc-full` continuation captured inside it locks the mutex again, and leaving unlocks. It costs about 0.2 microseconds more per call. Differences: a thunk that is not a procedure fails with the mutex held and releases it; with the C stack used up the unlock is skipped, as for any `dynamic-wind`; `with-read-lock`, `with-write-lock` and `once!` are unchanged. **Upgrading in place:** delete the old `lib/curry/modules/curry/sync.so` (or `.dylib`), which the loader would still pick before the new `sync.scm`. A program that imported the C module by loading `sync.so` directly must import `(curry sync-core)`.

**Changed: `dynamic-wind` is a Scheme procedure, and a full continuation can be entered across wind frames (step 5c of full continuations).** `call/cc-full` can now capture inside the thunk of a `dynamic-wind`. Entering a continuation from another wind chain runs the `after` thunks of the frames being left, newest first, then the `before` thunks of the frames being entered, oldest first, and not those of frames the chains share (R7RS 6.10). Entry is refused, before any thunk runs, when a C primitive's cleanup (`with-output-to-string`, `with-mutex`, ...) is on either side. Behaviour of `raise`, `guard`, `call/cc` and escapes through a `dynamic-wind` does not change. A recursion through `dynamic-wind` raises `stack-overflow` at the VM's frame limit, where it used to hit the C stack first. `with-mutex` is still a C primitive (a later step).

**Changed: `apply` and `call-with-values` run the called procedure as an ordinary VM frame (step 5b of full continuations).** `(apply f ... list)`, `let-values`, `receive`, `define-values` and `(call-with-values p c)` no longer start a nested interpreter, so a continuation captured with `call/cc-full` inside them can be re-entered, and `(apply k args)` works for a full continuation and for `call/cc-full`. `map` and `for-each` over four or more lists and `vector-map` over three or more vectors are Scheme now, with the same results and errors. Visible differences: a recursion through `apply` raises `stack-overflow` at the VM's frame limit instead of at the C stack limit; the `.scc` cache format is version 16 (old caches are rebuilt); `apply` and `call-with-values` used as values still run through C. A procedure called through `apply` runs in the interpreter and is not handed to its compiled code; measured, this is within noise.

**Changed: `map`, `map/seq`, `for-each` and `vector-map` are Scheme procedures (step 5a of full continuations).** They are defined in `src/core.scm`, which is embedded in the binary and loaded at start-up before the core environment is sealed, so a continuation captured with `call/cc-full` inside them can be re-entered, and a generator can yield from inside a `map`. Differences a user can see: `(display map)` prints `#<procedure map>` where it printed `#<primitive map>`; short lists are slower (a `map` of three elements costs about 30% more with the JIT and 65% more in the interpreter, `vector-map` about twice); `map` over four or more lists and `vector-map` over three or more vectors still call the C version, which continuations cannot pass through until `apply` is in the VM. A library sees the core `map`, not one a script defines, and the core procedures call the builtins, not a script's redefinition of `reverse` or `car`. Error messages are unchanged apart from the arity wording (`need at least 2`). 

**Breaking: `map` no longer runs on the thread pool by itself.** It ran one list of 8 or more elements on the pool, which made a generator over `map` work for 4 elements and fail for 20 (a continuation captured on a pool thread cannot be entered from the calling thread), was about 9 times slower than sequential for a cheap function, and ran `f` on several threads without the caller asking. Now `map` is sequential. `(set-map-parallel-threshold! n)` turns the old behaviour back on at `n` elements and `(set-map-parallel-threshold! #f)` turns it off; `(map/par f lst)` always uses the pool. `reduce` and `for-each/par` are unchanged, and `map-parallel-threshold` still returns 8 until set.

**New: `map/par`.** `(map/par f lst)` maps on the thread pool whenever it can be used (2 elements or more, whatever `map-parallel-threshold` is); on a worker thread, under `with-exception-handler`, or with several lists it is sequential.

**Fixed: a procedure written in Scheme printed as `#<object 41>`.** `display` and `write` now print `#<procedure name>` (or `#<procedure>`).

**Removed: the source JIT backend.** The JIT compiled hot closures from their saved source form with `src/llvm/codegen.cpp` until the bytecode translator became the default; the automatic path and `CURRY_JIT_BACKEND=source` went first, and the code generator now goes with them (about 2,200 lines). `curry-jit-eval` now compiles its form to bytecode and runs it, as `eval` does; `curry-jit-call` compiles a bytecode closure and calls it, and just calls any other procedure; `curry-llvm-dump-last` prints the last module the bytecode translator compiled (it printed only source-path modules before, so nothing in a default run). The ahead-of-time `.ll` / `.bc` writer `curry_emit_llvm` had no caller and is removed. Differences a user can see: the 23 `jit_src_force_*` test suites are gone (the same suites run as `jit_force_*`), and a form given to `curry-jit-eval` is no longer compiled to machine code as a whole expression. This is the first step of the full-continuations work: with one native backend, a continuation has no frames without a `CallFrame` to copy.

### 1.41.0 - 2026-12-19

**Fixed: reads and writes outside an object from truncated indexes and unchecked sizes (#744, #753, #757).** Indexes and lengths were cut to 32 bits after a 64-bit value had passed the bounds check, or instead of it: `(vector-set! v 4294967296 x)` wrote to another element. `tensor-outer` could make a tensor of more than 32 dimensions, which overflowed stack arrays in `tensor-ref` and others; `tensor-reshape` did not check its size product; input ports computed `len + 1` in 32 bits; `spinor` and `image` indexes addressed another element; and `arithmetic-shift` was wrong for large counts and for negative bignums. Out-of-range values now raise. Tensors are limited to 32 dimensions and matrices to fewer than 2^31 elements. `(arithmetic-shift -n -k)` for a negative bignum rounds down, as it does for fixnums.

**Fixed: wrong-typed arguments that crashed now raise (#745, #761).** `assoc`, `assq` and `assv` with an element that is not a pair, `convergents`, `quantum-n`, `vec3-project-batch` (which also crashed on exact integers and now accepts them), and `solve`, `substitute`, `poly-gcd` and other symbolic operations given a non-variable. Each segfaulted and now raises a catchable error.

**Fixed: results too large to hold are refused, not a crash (#746, #766, #768).** GMP and MPFR abort or raise SIGFPE on a result they cannot hold. The size is now predicted before computing, against a limit of 2^31 bits per number (`NUM_MAX_BITS` in `src/numeric.h`), and past it a catchable `index-out-of-range` error such as `expt: result too large` is raised. This covers `expt`, `*` and exact ratio arithmetic, `lcm`, `arithmetic-shift`, `gamma`, `fibonacci`, `lucas`, `binomial`, `multinomial`, `catalan`, `stirling1`, `stirling2`, `bell`, `partition-count` and MPFR precision. Also fixed: `(mod-expt 2 -1 4)` died with SIGFPE, `expt` with the most negative fixnum exponent segfaulted, `(mpfr-set-precision x -5)` aborted, and `multinomial` with a negative `n` aborted. Operands over about 2^30 bits can be refused where the result would reduce and fit, for example `(* 1/h h)`. `bell` and the Stirling numbers are limited to n of about 34,000, and `partition-count` to about 2.3 million. The limit bounds one number, not total memory. Not fixed: `make-list` has no size limit (#767).

**Fixed: more than 256 constants in a procedure or top-level form (#747).** A chunk now holds 65536 distinct constants. References past index 255 use new wide opcodes with a 2-byte index, appended to the enum and emitted only when needed, so narrow bytecode is unchanged and cached `.scc` files stay valid. Compile time grows quadratically with the number of constants: about 0.15 s at 10,000 and 6 s at 64,000 in a Release build. The limits of 255 arguments per call and 256 locals are unchanged.

**Fixed: `string-set!`, `string-copy!` and `string-fill!` made the next call rescan the string (#748, #773).** They discarded the cached character count, so a loop of `string-set!` was quadratic, for ASCII strings as well. The cache is now updated and the cursor can step backwards.

**Fixed: `write` output reads back as the same datum (#749, #775).** `write` puts bars around a symbol whenever the bare name would read back as something else: delimiters, spaces, names that look like numbers (including `i+k`), and cuneiform names that read as numerals. `display` is unchanged. The reader accepts `|...|` symbols and the datum labels `#n=` and `#n#`. **A change in meaning:** a token starting with `|` used to be a symbol with the bars in its name, so `|d|` was not `d`; it is now `d`, as R7RS requires. SRFI 141 depended on the old reading and its variable is renamed. A file that uses datum labels is not cached and `curry -c` refuses it, because `.scc` does not keep shared structure. `SEX_IS_CUNEIFORM` is now a function; as a macro it consumed two code points, so one-sign operator glyphs were ignored and division printed as `/(x,y)` in cuneiform notation.

**New: `symbol=?`, `list-set!` and `(scheme r5rs)` (#750).** Also `null-environment` and `scheme-report-environment`, which R5RS requires. A check of every R7RS-small and R5RS procedure name found no other gaps. The Akkadian and cuneiform aliases for the four new procedures are newly coined from roots in `akkadian_names.h`. `(scheme-report-environment 5)` is not a sandbox: like the other `(scheme ...)` libraries, `(scheme r5rs)` is the global namespace.

**Changed: `eval` with an argument that is not an environment raises (#780).** `(eval expr x)` evaluated in the global environment when `x` was not an environment. `environment` is still not a sandbox: `import` inside `eval` escapes it (#787).

**Fixed: tensor data is aligned when the rank is odd (#751).** Tensor data is padded to a `double` boundary, and the layout helpers are in `object.h` for `matrix.c` and `ffi.c` alike. The misaligned access showed in the `fits` and `netcdf` tests under UBSan.

**Fixed: `json` nesting, long arrays and broken containers (#763, #784).** Broken containers such as `[x`, `[1,@]`, `{x:1}` and `{"a":1 2}` raise, where they returned garbage. Nesting beyond 10000 levels raises, for parsing and writing. Arrays longer than 1024 elements are kept whole. `continued-fraction` raises above 100000 terms.

**Fixed: function applications as unknowns, and the `groebner` core (#764, #785).** `(sin x)` or `(f x)` works as the unknown of `solve`, `solve-system`, `groebner` and the `poly-` functions. `groebner` gave wrong bases even for plain variables (`x - 2` gave an empty basis), so its core now uses exact arithmetic on term lists. Sums, products and powers are refused as unknowns; they gave wrong answers. `groebner` returns the reduced basis in lex order with leading coefficients 1, raises for symbolic coefficients (it dropped them) and for an empty variable list, and raises when a computation grows too large (about 10 s for a heavy one), so some systems that would finish in minutes are refused. A comparison with a separate Python implementation on random systems found no mismatches.

**Fixed: the bytecode JIT's inline fixnum check accepted an immediate (#799).** The test was `((a & b) & 3) == 1`, which is also true for a fixnum (tag `01`) and an immediate such as `'()`, `#t` or `#f` (tag `11`), so compiled code took the fixnum path on the immediate's bit pattern and a non-tail `(+ '() 1)` did not raise. Each operand is now tested.

**Faster: calls between compiled closures (#800).** Calls are counted per chunk, not per closure, and a new closure of an already compiled chunk adopts the native code before its first call. A closure made in a loop used to be called once, never reached the threshold, and every call of it from compiled code started a nested `vm_run`. A direct native path now serves calls between compiled closures. On a Release build, 500,000 closure calls went from 53 ms to 41-47 ms, and a 5,000,000-iteration case from 512 ms to 420 ms.

**Fixed: `sqrt` of a complex number on macOS 26, and a test that assumed an 8 MB stack (#743).** `csqrt(-1 + 3e-200i)` returns a real part of 0 there instead of 1.5e-200, so `num_sqrt` now computes finite complex roots itself; zero imaginary parts, infinities and NaNs still go to libm. Over 6000 random points the worst relative error against high-precision values was 2.4e-16. The `surreal_equal` check accepts a stack-overflow condition or completion, since ctest raises the stack limit to about 64 MB.

**Docs: finished and superseded design notes moved to `docs/archive/`.** Five notes, with an index that says why each is there and where the current information is.

### 1.40.0 - 2026-12-16

**Fixed: `limit` of expressions with a complex constant at infinity (#733).** `(limit (exp (* +i x)) x +inf.0)` was complex NaN: it oscillates and has no limit, and a result with a NaN or infinite complex part is now left unevaluated (also `(1+i) x`, `sqrt(i x)`). `exp(i y)` has modulus 1 for a real `y` (an argument made of the limit variable at a real point, real numbers, sums, products, integer powers and exp/sin/cos/atan/tanh/sinh/cosh of such; a symbolic constant or `sqrt`/`acos` may be complex and does not count), so it is a bounded factor: `(limit (* (exp (* +i x)) (exp (- x))) x +inf.0)` is `0` (it was NaN). A complex constant in the base of a positive integer power comes out, `(c f)^n = c^n f^n`: `(limit (expt (* +i x) 2) x +inf.0)` is `-inf.0`. A NaN left inside a symbolic result of a substitution, or as the limit of a factor, is unknown, not 0 (`NaN * 0` was folded to 0). The simplifier reduces `a / (b / c)` to `(a c) / b` (not when `c` is an exact 0), so `1/(1/x²)` is `x²` and `(limit (/ (* +i x) (/ 1 (/ 1 (* x x)))) x +inf.0)` is `0`. An unevaluated `limit` reports the expression that was asked for, not a rewritten one.
**Fixed: `auto-diff` with nested calls, a symbolic constant, and a complex result (#728).** Every call used the same infinitesimal, so `(auto-diff (lambda (t) (auto-diff (lambda (s) (* s s t)) 1)) 2)` was `0` (it is `2`). Each nesting level now has its own: ω^-1, then ω^-1000, then ω^-1000000 (at most four levels, counted per thread and given back on an error); the derivative of a level is the terms with exactly one factor of its infinitesimal, shifted down. A function lifted to first order (`sqrt`, `sin`, `exp`, non-integer `expt`, and a division by a number with an infinitesimal) drops the product of two infinitesimals, which is the second derivative, so it raises "the derivative of this function inside another auto-diff is not supported" where it gave `0`: `(auto-diff (lambda (t) (auto-diff sqrt t)) 4)` is an error (the true value is `-1/32`). A symbolic constant was ignored (`(auto-diff (lambda (t) (* t y)) 1)` was `0`): when the function returns a symbolic value it is applied to a fresh variable and differentiated as an expression, so the answer is `y`. A complex result is differentiated part by part (`(make-rectangular 0 t)` gives `+i`, it was `0`). The nesting level is a count of the calls running on the thread, given back by a wind-stack cleanup, so an error, a `call/cc` escape and `raise-continuable` leave it right. A symbolic value inside a nested call raises. Nested derivatives of polynomials are exact below degree 1000 in an outer variable (above that an outer term is mistaken for the inner infinitesimal). An integer power of a surreal with several terms was computed by a loop capped at 64 factors, so `(auto-diff (lambda (t) (expt t 100)) 1)` was `64`: it is now by squaring and is `100`.

**Fixed: `simplify` cancels a common factor of a quotient, or of a product with a quotient factor (#723).** `(simplify (/ (* 2 x) x))` and `(simplify (* 2 x (/ 1 x)))` were unchanged and `(* x x (/ 1 x))` came out as `(/ (expt x 2) x)`; only `x (1/x)` with no coefficient reached 1. A quotient now cancels the bases its numerator and denominator have in common, by their integer exponents (`x²/x` is `x`, `x/x³` is `1/x²`, `(x y)/(x z)` is `y/z`, `((x+1) y)/(x+1)` is `y`), and a product that has quotient factors is made one quotient when a denominator shares a base with the rest (`2 x (1/x)` is `2`, `(2/x)(x/3)` is `2/3`). A product that shares nothing is left as it was (`2 y (1/x)`). The cancellation of `f/f` to 1 already assumed `f` is not 0.

**Fixed: a flonum power of a surreal had an inexact ω-exponent, so exponents did not add up (#729).** `(auto-diff (lambda (t) (/ (expt t 0.3) (expt t -0.7))) 0)` was `64.0` (the true value is 1): `ε^0.3` has the ω-exponent `-0.3` and `ε^-0.7` has `0.7`, the long division left a rounding residue that never vanished, and 64 equal terms were added up. A flonum exponent is now replaced by the simplest rational within two ulps for the ω-exponent (`0.3` is `3/10`, `2.0` is `2`, `1.5` is `3/2`), so `ω^(-3/10) · ω^(7/10)` is exactly `ω^(2/5)`, and a surreal divided by a one-term surreal divides each term exactly instead of by long division. The coefficient stays inexact. `(auto-diff (lambda (t) (sqrt (- 1 (* t t)))) 1)` still raises: its derivative at the edge of the domain is infinite and complex (`1 - t²` is `-2ε`), which is not a number.

**Fixed: a complex power or `exp` whose magnitude overflows (#721).** `(expt 1e200+1e200i 2)` was `+nan.0+inf.0i` (the repeated multiplication computed `inf - inf`), `(expt 1e200+1e200i -2)` and `(expt 1e-200+1e-200i -2)` were NaN. A complex flonum base to an integer power whose result overflows (or underflows, for a negative exponent) now takes the polar form `exp(lr)(cos ph + i sin ph)` with `lr` the logarithm of the magnitude: a part is finite where the magnitude overflows by less than the cosine or sine shrinks it (`(expt -4.285e156-4.285e156i 2)` has real part `3.67e301`), else an infinity with the sign of the cosine or sine, or `0.0` where that is zero within the phase's own error (`(expt 1e200+1e200i 2)` is `0.0+inf.0i`, the true value `2e400 i`; `(expt 1+i 1e10)` is `+inf.0+0.0i`, the phase being 2.5e9 pi; `(expt 1e200+1e200i -2)` is `0.0-0.0i`). The phase of a power is an exponent times a rounded argument, so it is known only to `|ph| 2^-52`: where that is above 0.01 radian the result is all NaN. `exp` of an overflowing real part and a finite imaginary part has an exact phase: an infinity with the sign of `cos` and `sin` of the double, or 0.0 only where one is exactly 0 (it was NaN: `inf * 0`).

**Changed: the main thread is an actor (#613).** `(self)` on the main thread was `#f` and `(receive)` raised, so `(send! a (self))` from top-level code had nowhere for the reply to go. The main thread now gets an actor identity the first time it calls `(self)` or `(receive)`: `id` 0, the name `main`, a mailbox of its own, always alive, listed by `list-actors`. `(receive)` and `(receive ms)` work there (the timed one returns `#f` on timeout), and a message sent to `(self)` is received in order. A blocked `(receive)` on the main thread wakes every 100 ms to look for an interrupt requested through `vm_interrupt_request` (the Jupyter kernel), which raises `interrupted`; the plain REPL has no SIGINT handler, and an actor's `receive` is unchanged. The identity belongs to the thread that initialised the runtime. A thread that is neither an actor nor the main thread (a work-pool worker) still has `(self)` = `#f` and `(receive)` raising. `(exit! reason)` on the main thread raises without marking it dead. Behaviour that changes: code that relied on `(receive)` raising on the main thread, or on `(self)` being `#f` there, now blocks or gets an actor; `tests/actors_tests.scm` checked the former and now checks `(receive 10)` is `#f`.

**Fixed: `asin`, `acos`, `acosh` and `atanh` of a complex number with an MPFR part are computed at the working precision (#708).** The parts were converted to doubles and libm's `casin` and the others were called, so `(asin (make-rectangular (mpfr 3/2 200) (mpfr 1/4 200)))` had double digits. They are now computed in MPFR: with `A = (|z + 1| + |z - 1|) / 2` and `w = sqrt((A - |x|)(A + |x|))`, `asin z = atan2(x, w) + i sign(y) acosh A`, `acos z = atan2(w, x) - i sign(y) acosh A`, `acosh z = acosh A + i sign(y) atan2(w, x)`, and `atanh z = (1/4) log(((1+x)² + y²) / ((1-x)² + y²)) + (i/2) atan2(2y, 1 - x² - y²)` (with `log1p` near 1). The subtractions that lose bits near the cuts (a tiny `y`, a point near 1 or -1, near the unit circle) are measured, and the computation is repeated at a precision raised by the bits lost, so a `y` of 1e-300 is right. The result parts have the precision of the MPFR parts (or the context precision if higher). A zero imaginary part is the MPFR function of the real part; infinite and NaN parts keep libm. 792 cases agree with an independent computation at 4000 bits to the output precision. The precision needed grows with the closeness of `y` to 0 (about `-2 log2 y` bits): beyond 4194304 bits (a `y` below about 1e-600000, or a part with an exponent of a million digits) an error is raised, where a result of 0 would be wrong; an exact rational real part near 1 is rounded when loaded and its distance from 1 is measured too. The bignum and surreal cases of #708 were fixed in #712.

**Fixed: `atan` with two arguments when one is complex (#730).** The parts were converted to doubles and the imaginary ones dropped: `(atan 1+i 1)` was `0.785398` (the angle of the real part) and is `1.0172219678978514+0.4023594781085251i`, the angle whose tangent is `y/x`: `-i log((x + i y) / sqrt(x² + y²))`. Where `x² + y² = 0` with a complex nonzero argument (`(atan 1 +i)`) there is no such angle and it raises an error; `(atan 0 0+0.0i)` is the real `(0, 0)` and gives `0.0`. Real arguments are unchanged. A symbolic `atan2` node given a complex value (`substitute`) reaches the same code.

**Fixed: `limit` of a complex constant times an infinity (#724).** `(limit (/ (* +i x x) x) x +inf.0)` was `0` (the quotient rules did not see `i x²` as infinite and the substitution folded it), and `(limit (* +i x x) x +inf.0)` was `+nan.0+inf.0i`. No number is the limit of `i x` as x grows: both are now left unevaluated, as are `(2+i) e^x` and `i x / 3`. A real constant times an infinity is unchanged, and `i x / x^2` is still `0`.
**Fixed: complex and quaternion `sqrt` with parts far from 1, and `exp` of an infinite real part and a zero imaginary part (#702, #707).** The modulus was `sqrt(a² + b²)`, which overflows above 1e154 and underflows below 1e-154: `(sqrt (make-rectangular 1e300 1.7e300))` was `+inf.0+inf.0i` and `(sqrt (make-rectangular 1e-170 1e-170))` was `0.0+0.0i`; a quaternion's vector part was NaN. The real part came from the cosine of half the argument, which for a number near the negative real axis is a rounding error (`(sqrt -1+3e-200i)` was `6.1e-17+1.0i`, now `1.5e-200+1.0i`). Complex `sqrt` is now `csqrt` (so a signed zero imaginary part keeps its side: `(sqrt -4.0-0.0i)` is `0.0-2.0i`), and a quaternion's is the complex root of `a + |v| i`. `(exp (make-rectangular +inf.0 0.0))` was `+inf.0+nan.0i` and is `+inf.0+0.0i` (and an octonion or quaternion with an infinite scalar part and a zero vector part no longer has a NaN part). `(expt z 1/2)` uses `sqrt` for any size.

**Fixed: `auto-diff` at a point where the derivative is not a number, and `atan` with two arguments of which one is symbolic (#692).** `(auto-diff sqrt 0)` was `0` (the slope is infinite) and `(auto-diff (lambda (t) (/ 1 t)) 0)` was `0` (1/t is not defined at 0): the result is a Hahn series in 1/e, and a term above exponent 0 (an infinite value) now raises "auto-diff: the function is not finite at this point", while a term between -1 and 0 (an infinitesimal larger than e) gives `+inf.0` or `-inf.0` by the sign of its coefficient. `(atan x 2)`, `(atan 2 x)` and `(atan x y)` with a symbolic value raised "not a number"; they give an `atan2` node, with derivative `(x dy - y dx)/(x² + y²)`, that folds to a number when both arguments are known and prints as `atan2(x, y)` and `\\operatorname{atan2}`.

**Fixed: `quad` with an infinite bound, and with an integral that does not exist (#691).** `(quad (lambda (t) (exp (- (* t t)))) -inf.0 +inf.0)` was `+nan.0`; an infinite bound is now mapped to a finite interval (`x = a + t/(1-t)`, `x = b - t/(1-t)`, `x = t/(1-t²)`), and the result is `1.7724538509055137`. A divergent integral (`1/t` on `[1, +inf)`) or a pole inside the interval (`1/t` on `[-1, 1]`, which gave `13.86`) raises "quad: no convergence to the tolerance" with the error estimate and the value so far, where it gave a finite number; a larger tolerance argument accepts the answer. The same error is now raised for an integral the rule cannot bring to the tolerance in 150000 evaluations (`sin(t)/t` to infinity, `|sin 1000t|`), which returned a number before. The tolerance must be a positive finite number (0 and NaN were accepted). A NaN integrand still gives NaN.

**Fixed: `limit` of a negative integer power at an exact point, and of a complex constant times a vanishing factor over an infinite one (#717, #718).** `(limit (* (expt x -2) (- 1 (cos x))) x 0)` and `(limit (* (expt x -1) (sin x)) x 0 'right)` raised "division by zero" (`num_expt` of 0 and a negative power); `(limit (expt x -2) x 0)` raised too. A negative integer power is now the quotient `1 / b^n`, and a product with one is a quotient of the other factors by it, so the pole and L'Hôpital rules decide: `1/2`, `1.0`, `+inf.0`. `(limit (* x (/ +i x)) x +inf.0)` was `0` and is `+i` (and `2+i` for `(2+i)/x`): a constant factor of a numerator now comes out of the quotient, because a complex constant times an infinity is not a number that L'Hôpital can read as infinite. Not changed: the simplifier does not cancel `x` in `2·x·(1/x)` or `(2x)/x`.

**Fixed: `limit` of a product of a vanishing `log(1+g)`, `sin g`, `atan g` or `tanh g` and an infinite factor (#690).** `x²·log(1+1/x²)` at infinity was unevaluated and is now `1`; `x·atan(1/x)` is `1`, `x·log(1+2/x)` is `2`, `x⁴·log(1+1/x²)²` is `1`. The vanishing factor is replaced by its argument, which has the same limit in a product. Every case listed in #690 now gives the right answer.
**Fixed: `eqv?`, `equal?`, `member`, `assoc` and hash tables compare surreals by their terms (#688).** Two surreals with the same terms were different keys: `(equal? w (make-surreal '((1 . 1))))` was `#f`, as were `(equal? epsilon (/ 1 w))` and `member`/`assoc` on them. Surreals are now `eqv?` when their exponents and coefficients are (exactness included), and hash alike. A surreal with no term, or only an exponent-0 term, is the number it holds: `(eqv? (- w w) 0)` and `(eqv? (- (+ w 1) w) 1)` are `#t`.
**Fixed: `asin`, `acos`, `acosh` and `atanh` of an MPFR value outside the real domain (#715).** They returned `+nan.0`, where the flonum versions (#679) return a complex number. `(asin (mpfr 2))` is `π/2 - 1.3169…i`, `(acosh (mpfr 0.5))` is `0.0+1.0471…i`, `(atanh (mpfr 2))` is `0.5493…+π/2 i`, with MPFR parts at the working precision and an exactly zero real part where there is one; the cut convention is the same as for the flonums. Inside the domain, and for a NaN or an infinity, nothing changes.
**Fixed: `expt` with a complex base or a complex exponent (#706).** The real parts were taken and the imaginary ones dropped: `(expt 1+i 0.5)` was `1.0` and `(expt 2 +i)` was `1.0`. They now give the principal value `exp(e·log b)`: `1.0986841134678098+0.45508986056222733i` and `0.7692389013639721+0.6389612763136348i`. An exponent of 1/2 is the square root, an integer flonum exponent uses repeated multiplication (`(expt 1+i 2.0)` is `0.0+2.0i`), `(expt 0 z)` is 0 when the real part of `z` is positive and raises otherwise (`0.0` gives `0.0` or NaN). The equation solver takes the principal root of `x^3 = 2i` through it (it was `0.0`); it gives that root only, not the other two. The complex `log` no longer overflows for a part above 1e154 (`(log 1e200+1e200i)` was `+inf.0+0.785i`). Not fixed: complex `sqrt` for such parts (#707).

**Fixed: more `limit` forms, and three wrong answers (#690).** `log`, `sqrt`, `exp`, `sin`, `cos`, `atan` and `tanh` of an expression whose limit exists is the function of that limit (`log(sin x / x)` at 0 is `0`; it was `(log (/ 0.0 0))`), and `log(A) - log(B)` is `log(A/B)` (`log(x+1) - log(x)` at infinity is `0`). The square root of a polynomial of odd degree is handled at infinity: `sqrt(x) - sqrt(x+1)` is `0`, `sqrt(x) - x` is `-inf.0`, `x/sqrt(x)` is `+inf.0`. `x·e^(1/x)` at `0+` is `+inf.0` and at `0-` is `0` (it was unevaluated). Wrong answers fixed: a quotient whose numerator or denominator limit was an unevaluated `(limit ...)` treated it as a finite number, so "finite over infinity" gave `0` (`x²·log(1+1/x²)` at infinity, whose true value is 1, was `0` and is now unevaluated); a product of more than two factors with a zero limit and an infinite one was folded to `0`; and a quotient that no rule could decide was answered by substituting the point, which folds `inf · 0.0` to `0`. `series` still uses the old limit code, so it is unchanged.

**Fixed: MPFR `expt`, `log` of a negative value, and comparison with an exact number (#687).** `(expt (mpfr 2) 0.5)`, `(expt (mpfr 2) 1/2)` and `(expt 2 (mpfr 0.5))` returned a flonum; they are MPFR values at the working precision. A negative MPFR base to a non-integer power is a complex number with MPFR parts, with an exactly zero real part for a half-integer power (`(expt (mpfr -4) 3/2)` is `0.0-8i`). The imaginary part of `(log (mpfr -1))` is π at the precision of the real part, not a double. `=`, `<` and `>` between an MPFR value and an exact integer, rational or flonum compare the exact values: `(= (mpfr 1/3) 1/3)` was `#t`, and an integer above 2^53 was rounded to a low working precision before the comparison. `even?`, `odd?`, `quotient`, `remainder`, `modulo`, the floor and truncate families, `numerator` and `denominator` accept an MPFR value holding an integer, as they do for a flonum (#680, #681); the results are MPFR values.

**Fixed: `asin`, `acos`, `acosh` and `atanh` of a number beyond the range of a double (#708).** An exact integer or rational above about 1e308 became an infinity when converted, so `(asin (make-rectangular (expt 10 400) 1))` was `1.5708+inf.0i` and `(asin (expt 10 400))` was `+nan.0`. They are now computed from the exact value, with the large-argument forms (`ln(2|z|)` and `arg z` from the parts scaled by a power of 2), which are exact to double precision at that size: `(asin (make-rectangular (expt 10 400) 1))` is `1.5708+921.727i`, `(acosh (expt 10 400))` is `921.727`. A complex number with a surreal part raised no error and silently lost its infinitesimal part; it raises an error. MPFR parts are still converted to doubles (there is no MPFR complex type); `docs/reference/symbolic.md` says so.
**Fixed: `limit` at a singular point, with a direction, and at infinity (#690).** `(limit (/ 1 x) x 0 'right)` raised "division by zero" because the exact point was substituted before the limit code saw the pole; `(limit (* x (log x)) x 0 'right)` and `(limit (* x (sin (/ 1 x))) x 0)` raised too. The direction argument was never used: `(limit (/ 1 x) x 0.0 'left)` was `+inf.0`, and the two-sided limit of `1/x` at 0 was `+inf.0` where it does not exist. A pole now gives `+inf.0` or `-inf.0` by the sign of the denominator on the side asked for, and a two-sided limit whose sides differ stays unevaluated. A bounded factor (`sin`, `cos`, `atan`, `tanh`) times a factor that tends to 0 is 0. `(limit (* x (exp (- x))) x +inf.0)` is 0. At ±∞ the limit of `sqrt(P) ± B`, `sqrt(P1) - sqrt(P2)`, `B/sqrt(P)` and `sqrt(P)/B` for polynomials is read from the degrees: `sqrt(x² + x) - x` is `1/2`, `x - sqrt(x² - 1)` is `0`, `x/sqrt(x² + 1)` is `1` (and `-1` at -∞). `inf - inf` is no longer returned as `+nan.0`; it is left unevaluated. Not done: other `inf - inf` forms, such as the square root of a polynomial of odd degree (`sqrt(x) - sqrt(x + 1)`) and `log(x + 1) - log(x)`; they stay unevaluated.

**Changed: the number-theory function `omega` is `little-omega` (#683).** `omega` was defined twice: as the surreal constant ω (`src/builtins_curry.c`) and as ω(n), the number of distinct prime factors (`src/numtheory.c`). The second definition won, so `omega` was a procedure and every example in `docs/reference/surreal.md` failed: `(surreal? omega)` was `#f` and `(+ omega 3)` raised. `omega` is the surreal constant again. The function is `little-omega`, which pairs with `big-omega` (Ω(n), with multiplicity); `(omega n)` no longer works, because the two cannot share a name. The Akkadian and cuneiform names of the function (`mīnu-zitti-ēdûtim`, `𒈠𒁀𒋻𒌋𒉡`) are unchanged.

**Fixed: definite integrals with a singular integrand (#689).** `(∫ f x a b)` was `F(b) − F(a)` with no check, so a pole in `[a, b]` gave a wrong finite number: `1/x²` over `[-1, 1]` was `-2`, `1/x` over `[-1, 1]` was `0`, `tan` over `[0, π]` was `0`, and `log` over `[0, 1]` was `+nan.0`. The integrand is now scanned for the points where it is undefined or unbounded and the interval is split there. A divergent integral is `+inf.0` or `-inf.0` when the integrand keeps its sign and an error when the two sides cancel (a principal value is not computed); an integrable singularity at an end (`log`, `x log x`, `x^-0.5`) gives its value. `(∫ f x a b)` with no closed-form antiderivative raises an error that points at `quad` instead of returning `∫ 1 d1 - ∫ 1 d-1`. Regular integrals are unchanged and stay exact. See "Definite integrals when the integrand is singular" in `docs/reference/symbolic.md`.

**Changed: an exact `0` is the additive identity (#650).** `(+ -0.0 0)` and `(+ 0 -0.0)` are `-0.0`; they were `0.0`. The same holds for the zeros inside complex, MPFR, quaternion and octonion numbers, and for the imaginary part when a real is added to a complex number: `(+ 1.0-0.0i 2.0)` is `3.0-0.0i`.

### 1.39.0 - 2026-12-13

**New: `(curry sdl3)` (#648).** Windows, 2D rendering (colours, blending, rectangles, lines, points, debug text), events, keyboard and mouse state, and timing through SDL3, written in Scheme on top of `(curry ffi)`. SDL3 3.2 or later is loaded when you import the module, so the only build flag is `BUILD_FFI=ON`. Textures, surfaces, audio, gamepads and joysticks, the clipboard, dialogs, and SDL3_image and SDL3_ttf are not ported yet; SDL's GPU API is left out on purpose, because `(curry qt6)` already has the `gpu-*` layer. See `docs/reference/module-sdl3.md` and `examples/sdl3-demo.scm`. Tested on macOS, including the demo in a real window (keyboard and mouse input were not exercised there). The test suite runs on SDL's dummy video driver and skips when SDL3 is not installed, so CI does not run it.

**Changed: the collector starts with a 32 MB heap and one marker thread (#645).** A fresh process had a heap of about 1.7 MB and one marker thread per core. A loop that allocates 30 MB ran about 150 collections, and every collection woke all the marker threads and waited for the slowest. The heap is reserved but not touched, so start-up time and resident memory are unchanged. `GC_INITIAL_HEAP_SIZE` and `GC_MARKERS` still override both values, and `(gc-stats)` shows what is in effect. A `--gc-max-heap` below 32 MB does not shrink the initial heap. On an Apple M1 Max a parallel `map` takes 0.35 and six allocating actors 0.40 of the old time, a flonum loop 0.68, and a 6M-pair live set (about 800 MB) 0.67 with a longest pause of 325 ms instead of 586 ms. Two or four markers did not help the threaded workloads; only one did. These numbers are from macOS only: on Linux CI the benchmarks showed no slowdown, but that machine is too noisy to show a gain, and a machine with many performance cores and a very large live set may do better with `GC_MARKERS=N`. See "Defaults" in `docs/reference/gc.md`.

**Changed: one-argument `gcd` and `lcm` check their argument (#655).** `(gcd 'a)`, `(gcd "x")`, `(gcd 1/2)`, `(gcd 4.5)` and `(gcd 1+2i)` returned their argument. They now raise, as two or more arguments already did. An inexact integer is still accepted: `(gcd 4.0)` is `4.0`. `(gcd x)` with a symbolic `x` used to return `(abs x)` and now raises.

**Changed: signed zero in sums (#643, #658).** `(+ -0.0 -0.0)`, `(+ -0.0)` and `(+ -0.0+1.0i)` keep the sign of the zero, as IEEE says. They gave `0.0` before, because the sum started from an exact `0`. `(+ -0.0 0)` is still `0.0` (#650).

**Changed: `do` is a closure that calls itself (#644).** The call profiler counts one call of `<do>` for each iteration instead of one in total. A `do` with more than 255 variables raises "too many arguments".

**Faster.**
- `do` loops reach the JIT (#644). A `do` was a closure called once that looped with a back jump, and the JIT counts calls, so it never compiled one. A 2M-iteration loop went from 109 ms to about 24 ms, and a nested pair from 130 ms to 34 ms. With the JIT off the speed is the same as before.
- `(+ a b)` and `(* a b)` start from the first argument instead of from 0 and 1 (#643). The first step copied `a` for every type but a fixnum. MPFR arithmetic takes 0.37 of the old time, bignum addition 0.51, complex arithmetic 0.55, and flonum addition and multiplication 0.60.
- `gcd` and `lcm` of two fixnums, `modulo` of two fixnums, and an addition that leaves the fixnum range avoid GMP (#646). `gcd` takes 0.64 of the old time, `lcm` 0.53, `modulo` about 0.8, and an overflowing addition 0.76. A result beyond the fixnum range (the magnitude of the smallest fixnum, 2^61) still takes the GMP path and is correct.

**Fixed.**
- `equal?` no longer recurses on the C stack, so deeply nested data is compared instead of raising `stack-overflow`. In a GCC 16 Release build the limit had been under 100,000 levels (#652).
- Built with GNU readline, the REPL no longer writes prompts and echoes to stdout when input is piped (#653).

**New: for developers.** Test suites `do_loop` (#644), `add_mul_first_arg` (#643, #650), `fixnum_gcd_add` (#646, #655) and `gc_defaults` (#645), each also run with `CURRY_JIT=force`. `docs/archive/performance-profile-2026-12.md` records what was done for each item of the profile.

**Known limits.** `(+ -0.0 0)` is `0.0` where treating the exact `0` as an identity would give `-0.0`; undecided (#650). `(gcd 4.0 6)` and `(lcm 32.0 -36)` raise where R7RS gives `2.0` and `288.0` (#661). The `sampler` test failed once on a loaded Linux runner with `CURRY_JIT=force` (#660), and the `mcp` test waits fixed times for its server and fails on a heavily loaded machine (#656).

### 1.38.0 - 2026-12-13

**New: a sampling profiler (#639).** `curry --sample-profile` and the `sampler-*` procedures in `(curry profiling)` sample the Scheme stack of every thread that has a VM every few milliseconds. It gives a flat table (self and inclusive samples, recursion counted once) and a table of whole stacks for `flamegraph.pl` or speedscope. Overhead is a few percent, against 75-140% for the call profiler, and it sees actors and pool workers. The procedures have Akkadian and cuneiform names (#642).

**Fixed.** The sampler no longer holds the thread registry lock while it waits for samples, which could stall a thread starting or ending during a sample (#640). Function names are cut at a character boundary, keeping 63 bytes, and the stack key is built with a bounds-checked append.

**New: for developers.** `tests/bench_numeric.scm` benchmarks the numeric tower and core calls, and `docs/archive/performance-profile-2026-12.md` records the profile of the core and numeric tower with the experiments tried (#647).

### 1.37.0 - 2026-12-12

**Changed: `parameterize` binds per thread (#504).** A binding made with `parameterize` on one thread used to be seen by every other thread while the body ran. It is now private to the thread that made it. A new actor, and each work item of a parallel `map`, `reduce` or `for-each`, starts with a copy of its creator's bindings, and a later change on either side stays on that side. A program that relied on one thread's `parameterize` showing up in another no longer works; pass the value in a message instead.

**Changed: `string-append` with one argument** returns a new string, as R7RS 6.7 requires; it used to return its argument (#629). A total length over 4 GiB raises an error where it used to wrap.

**Faster.**
- `string-append` takes time linear in the number of arguments. `(apply string-append parts)` with 80,000 parts went from about 3 s to under 1 ms (#629).
- With profiling off, calls and returns no longer store or load profiling fields. `fib(25)` was about 11% slower and `tak` about 5% since 1.36.0 (#623).

**Fixed.**
- `string-fill!` with a fill character of a different UTF-8 width gave a string of the wrong length, for example `(string-length (let ((s (make-string 3 #\a))) (string-fill! s #\☃) s))` was 1 (#635).
- A string whose byte length changed (`string-set!` or `string-copy!` with a character of another width) could be read by another thread with the new buffer and the old length, and `string-copy` or `string->list` on it could crash. A string's pointer and length are now read together, and the width-change buffer is kept alive for the collector (#633).
- Starting under an address-space limit (`ulimit -v`) could crash, about 1 start in 700 under load. A VM now reserves at most 1/32 of the limit, and running out of memory ends the process with a message (#626).
- A `.scc` that pops a captured local without closing it is refused, and a `catch` voids the stack slots it exposes (#518).
- Tests: the `srfi_120` period-0 test no longer races a firing in flight (#630), and the `ros` and websocket mock servers wait 30 s to accept instead of 10 s (#604).

**New: for developers.** `tools/bench-compare REF_A REF_B` builds two versions with identical CMake options and compares them (`docs/reference/benchmarking.md`), with 31 more benchmarks in `tests/bench_wide.scm` (#637). `docs/reference/concurrency.md` states that a mutable string, vector, bytevector or pair has one owning thread at a time (#634). Editor syntax files and the LSP symbol table are regenerated (#621).

**For C module authors.** `String.len` is renamed `ilen`, and a string's external buffer is `StrExt`. Read a string with `str_view(s, &len)`, `str_len` or `str_data` (#633).

**Known limits.** The `ros` test can still time out on an overloaded Linux runner; the connect stall behind it is not explained (#604). The main thread has no actor identity or mailbox (#613). The interactive isolation notebook is #619.

### 1.36.0 - 2026-12-12

**New: equations as values, `isolate`, `eliminate` (#10).** `(equation lhs rhs)` makes a symbolic `lhs = rhs`, with `equation?`, `equation-lhs` and `equation-rhs`. `(isolate eq x)` returns the equations `x = value` for an equation where `x` appears once, undoing `+ - * /`, negation, `expt`, `sqrt`, `exp`, `log`, `asin`, `acos` and `atan`; an even power gives both roots, and a `positive` or `negative` assumption on `x` drops values it rules out. `(eliminate eqs x)` isolates `x` in one equation and substitutes it into the others. They have the Akkadian names `šitqultum` (equation), `nasāqum` (isolate) and `pasāsum` (eliminate), and cuneiform names. See "Solving equations" in `docs/reference/symbolic.md`.

**Changed: `solve-system`.** It takes equations as well as expressions, and its coefficients may be symbolic when they hold none of the unknowns (a square system of up to 6 unknowns, by Cramer's rule). It now returns `#f` for a system with no unique solution; `x + y = 2` with unknowns `(x y)` used to return `x = 2, y = 2` (#618).

**Changed: `solve`.** It solves a quadratic with symbolic coefficients, and raises "no closed form for an irreducible polynomial of degree N" where it used to overflow the stack (#615).

**Breaking changes.**
- A top-level or library `define` of `when`, `unless`, `delay`, `delay-force`, `values`, `apply`, `call-with-values`, `parameterize`, `guard`, `receive`, `with-exception-handler`, `symbolic`, `with-assumptions`, `define-rule`, `define-ruleset`, `define-algebra` or `defined?` now hides the special form of that name in code compiled after it (#557, #586). Core syntax such as `if`, `define`, `lambda` and `let` stays a form.
- Running `curry x.scm` reads and writes its cache only under `~/.cache/curry/`. A `.scc` beside the source is no longer picked up (#518, #588). Cache files are mode 0600; a cache owned by another user or writable by others is not loaded.
- `send!` to something that is not an actor, and `receive` outside an actor, raise. They used to drop the message and return `#f` (#552). The main thread still has no mailbox (#613).
- The module search path no longer includes `lib/curry/modules` relative to the current directory (#591).
- A `.scc` file is checked when loaded: lengths, immediates, bytecode, slots, stack depth and handler pairing (#518, #583, #587). A malformed file is refused.

**Fixed.**
- A dead actor says why it died, and the `ros` and websocket tests fail at once with that message (#604, diagnosis only; the connect stall that kills the mock server under heavy load is not fixed).
- A continuation call or `atomically` retry that skips an after thunk because the stack is used up raises `stack-overflow` instead of carrying on (#597, #598).
- `-c` does not write through a symlink, `-o` exits nonzero when the write fails, and the cache key is taken before the script runs (#589, #590).
- R6RS `define-record-type` with `(parent ...)` inherits (#542).
- `let*` with a malformed binding list raises an error (#578), and the LLVM JIT refuses a malformed special form instead of crashing (#576) and honours a local that hides a special form (#566).
- The profiler no longer lists the procedures made for `do` and `letrec`, and its call counts no longer depend on level or exit path (#594, #595).
- The collector sees the Scheme values in the compiler's tree and the local macro and variable name lists (#570, #600).

**Faster.** Nested lambdas compile in linear time (#514), and a chain of symbolic products builds in linear time (#515).

**New: for developers.** `CURRY_GC_STRESS` build that collects every few allocations, with an audit that fails on an unexplained thread-local Scheme value (#601); `CURRY_JIT_PERF_MAP` names compiled code for Linux `perf`; an opt-in dump of the chunk when a global lookup fails (#570).

**Known limits.** The `ros` test can still time out on an overloaded Linux runner (#604). The main thread has no actor identity or mailbox (#613). The interactive isolation notebook is #619.

### 1.35.2 - 2026-12-05

**New: `open-binary-input-file` and `open-binary-output-file`** from R7RS `(scheme file)`, which were missing (#573).

**Tests.** Each suite now uses its own temporary files, so copies run in parallel no longer interfere (#572).

**Known limits.** The `toml` test fails now and then on Ubuntu CI with the LLVM build; the cause is unknown (#570).

### 1.35.1 - 2026-12-05

**Breaking change.** A parameter, local variable or local macro named like a special form (`when`, `apply`, `values`, `if`, `quote`, `define`, Akkadian `u`, …) is now that binding inside its scope, as R7RS says (#557, local bindings only). Code that binds such a name and also uses the special form in the same scope now calls the variable. A global macro whose template uses such a form, used where the caller bound the name, also calls the caller's variable.

**Fixed: scoping.**
- A local variable hides a macro of the same name (#507).
- A local macro sees the enclosing local macros (#508).
- A procedural (`syntax-case`) macro in a body can produce definitions (#509).
- Inlining no longer lets a local at the call site capture a global used by the inlined procedure (#558).
- A local named `%memv`, `%cons`, `%parameterize` or another internal name no longer takes over `case`, quasiquote, `parameterize` and the other forms built on it (#560).

**Behaviour changes from these fixes.** A local variable can now capture a macro name that a macro template introduced. A macro that defines its own name, used in a body, is now an error; 1.35.0 returned a value.

**Fixed: crash.** `(define)` with no operand inside a `lambda` crashed the process (#567).

**Tests.** Two test suites no longer depend on chance or on the process stack size (#562, #564).

**Known limits.** Top-level and library definitions named like a special form are still compiled as the special form (#557), and so are local ones in the non-default LLVM source JIT backend and `curry-jit-eval` (#566). The `toml` test fails now and then on Ubuntu CI with the LLVM build; the cause is unknown (#570).

### 1.35.0 - 2026-12-03

**Breaking changes.**
- The parts of a complex number must be real (#513). `make-rectangular` and `make-polar` raise on a complex or non-numeric part, and text such as `"1+2i+3i"` is not a number, so a complex number can no longer nest.
- SRFI libraries export their own definitions, and libraries keep the core ones (#533). `(import (srfi 1))` now gives SRFI 1's `member`, `assoc` and `reduce`, and `(srfi 69)`, `(srfi 125)` and `(srfi 113)` give their own `make-hash-table`, `hash-table-ref` and `set-*`. Built-in libraries such as `(scheme base)` export a copy of the core taken at startup, so a program's top-level `define`, `set!` or `import` no longer changes what a library sees, and a program's own names no longer reach a library through `(scheme base)`. A whole built-in library import keeps names the importer already has; a name listed in `only` or `rename` is bound over them.
- `set!` of an unbound global raises `unbound-variable` (#541). It used to print a message and carry on.
- Record accessors and mutators raise on a record of another type (#544).
- `#e` on something that is not a number is a read error (#554): `#e(1 2)` used to give `(1 2)`.
- A circular list as a macro argument is refused before the macro runs (#546).
- `(exit #t)` exits with 0 and `(exit #f)` with 1, as R7RS says; they were the other way round.

**Fixed: crashes and hangs.**
- Input that recursed deeply in C (deeply nested code, quasiquote, macros, quantum values) gave a segmentation fault; it raises a catchable `stack-overflow` after an audit of every recursive C function (#510, #511). `handler-bind` around a stack overflow and raising after thunks no longer crash (#517, #523).
- A macro or `eval` with a circular list in a form hung the compiler (#546).
- A script that ended while an actor was still compiling under `CURRY_JIT=force` crashed in about half the runs (#547).
- `equal?` on circular lists, and `equal?`-keyed hash tables with circular or very long keys, never returned (#519, #529).
- `` `(a unquote) `` crashed the process.

**Fixed: macros and libraries.**
- A macro used in a body whose template defines a name now works (#501).
- `case`, `guard`, quasiquote, `parameterize`, `define-syntax`, `define-record-type`, `delay`, `syntax-case` and `symbolic` work in a library that imports little or nothing (#526). They call internal `%`-names, so a local variable named `cons` or `memv` no longer changes them.
- `make-hash-table` takes an equivalence procedure or an SRFI 128 comparator (#530).
- `guard` keeps all its clauses, not only the first 64 (#543).

**Fixed: the reader and writer.**
- `#\x` characters and `\x...;` string escapes take only valid Unicode scalar values (#538).
- Quaternion text is checked strictly (#534, #531), and quaternions and octonions read back after `write`, NaN and infinite parts included (#549, #554).
- Quasiquote expands inside vectors (#539), and a nested `,@` is kept as R7RS says.
- `#!fold-case` and `#!no-fold-case` are directives (#550), and case no longer matters in number text, `#t`/`#f` or `#u8(` (#554).
- A comment just before a closing parenthesis works: `(a #;b)` is `(a)` (#554).
- Control characters write as `#\null`, `#\alarm` and so on, and read back (#554).
- `make-parameter` passes its initial value through the converter (#525). Hex complex literals with an `e` digit (#521) and polar notation (#522) read.

**Fixed: the command line.** `curry -e` reports a read error and exits with 1 (#535); `-l` and piped REPL input print the error message instead of `#<error>` (#540).

**Changed: compiled `.scc` files are version 14.** Old caches are recompiled; nothing to do.

**Known limits.** `parameterize` is visible in every thread (#504). Open: macro scoping (#507, #508, #509), quadratic compile time (#514, #515), untrusted `.scc` files (#518), R6RS record inheritance (#542), the main thread is not an actor (#552).

### 1.34.0 - 2026-11-30

**Removed: the tree-walking evaluator.** `eval`, `load`, module loading, `import` and `define-library` now compile their code and run it on the VM, as compiled code always did. `src/eval.c` (1,700 lines) is gone, and so are the `tree-eval` procedure and its Akkadian alias `epēš-iṣim`. **Breaking:** code that called `tree-eval` must call `eval`. The practical gain is one evaluator: an `eval`'d form and a compiled form can no longer behave differently.

**Changed: a syntax error in a special form raises a Scheme condition.** A malformed `let`, `cond`, `case`, `do`, `lambda`, `set!`, `define-values`, `guard` or `quasiquote` used to print a message on stderr and give void. It now raises an error that `guard` can catch, in compiled code, in `eval` and in `load`. `(guard (e (else)) ...)` with an empty `else` clause no longer crashes.

**Changed: one exception and escape model.** `raise`, `raise-continuable`, `guard`, `dynamic-wind`, `call/cc` and the C-level cleanup forms (`with-mutex`, `with-output-to-string`, `atomically`, `load`) now use one thread-local stack of control records and one unwinder, in place of separate handler, wind and `call/cc` chains. Behaviour that was already specified does not change, and the whole contract has a test (`exception_model_tests.scm`, 196 assertions, each run as compiled code and through `eval`). One case was corrected on the way: an after thunk run by an STM retry can no longer enter a continuation that the jump left. **Breaking for C modules:** the old `current_handler` chain, `ExnHandler.prev`, `WindFrame.outer_handler` and `current_cc` no longer exist. A `.so` module built against the old headers must be rebuilt, and one that touched those fields directly must use `ctl_top_handler` / `ctl_handler_below`.

**Changed: the bytecode JIT is the default.** Compiled functions are translated from bytecode to machine code (`src/llvm/bcjit.cpp`) instead of from source. It compiles more code than the source backend (354 of 721 chunks in the R7RS suite against 313, because it also handles closures with captured variables and code inside `define-library`), and fixnum `+ - = < <= > >=` and `car cdr null? pair?` are now inline machine code with the interpreter as the slow path. On `bench_ci.scm`: a 3-million-step loop 120 ms to 19 ms, list build and walk 57 ms to 17 ms, allocation churn 78 ms to 35 ms (old default to new default, Release, Apple Silicon); `fib(25)` is within 10% of the old backend. `CURRY_JIT_BACKEND=source` still selects the old backend, and `codegen.cpp` stays for `curry-jit-eval`, `curry-jit-call` and `curry_emit_llvm`. Known limit: a native frame that is already running keeps the built-in `+`, `car` and the other inlined names if one of them is redefined while that frame is live; code entered afterwards sees the redefinition.

**Changed: compiled `.scc` files are version 0b.** Old caches are rejected as stale and recompiled; nothing to do. Run with `--clear-cache` if a test seems to use old code.

**Fixed: a captured, assigned local variable is shared between threads (#448).** A closure that captured a local and `set!` it kept its variable in a stack slot of the thread that made it, so `spawn` copied the closure to keep the actor off that slot, and the parent never saw what the actor assigned. `(let ((r 'unset)) (spawn (lambda () (set! r 'set-by-actor))) ...)` left `r` unset, and a closure passed to `spawn` through a helper shared the slot and raced. Such a variable is now allocated in a heap box when it is bound, and every closure on every thread holds the same box. It applies to parameters, rest parameters, `let` variables, internal `define`s (so `letrec` and `define-values`) and `do` variables; a variable that is only assigned or only captured gets no box and no cost. The debugger shows a boxed variable's value. Three opcodes (`BOX_LOCAL`, `UNBOX`, `BOX_SET`) were added for it. Concurrent writes to one such variable are not locked, as for a global: use a mutex, a tvar or a message. Cost: one small allocation when the variable is bound, and one extra load per access.

**Fixed: `do` binds fresh variables on every iteration (#491), and its init expressions do not see the loop variables (#495).** `(do ((i 0 (+ i 1))) ((= i 3)) (set! fs (cons (lambda () i) fs)))` gave closures that all returned 3; they now return 2, 1, 0 as R7RS says. `(define a 99) (do ((a 1) (b (lambda () a))) (#t (b)))` returned 1 and now returns 99.

**Fixed: bodies with internal definitions (#494, #498, #500).** A body that defines one name twice (`(define x 1) (define x 2)`) raised `exact integer required`; the second define now assigns. `(begin (define a 1) (define b 2))` at the start of a body now defines `a` and `b` (R7RS), and a body-local `syntax-rules` macro whose use expands to a `define` is seen. The body of `let-syntax` and `letrec-syntax` is now a body, so a `define` in it works.

**Changed: a `define` that is not at the start of a body raises (#497).** `(define (f) (when #t (define x 2)) x)`, a `define` in an `if` branch, or in a `do` body compiled to wrong code, and one in a `do` body hung. It is now a compile error, "a definition must be at the start of a body". **Breaking** for code that relied on the wrong code happening to work. `define-algebra` with a quoted name in such a position binds the operator globally.

**Fixed: a `dynamic-wind` after thunk runs when the VM stack is full (#466).** A stack overflow raised inside `dynamic-wind` left the after thunk unable to run because there was no room to call it. Unwind actions now get reserved room, so the thunk runs, nested thunks run innermost first, and a second overflow afterwards is caught as before.

**Fixed: `poly-resultant` for non-monic polynomials (#461).** It divided with a pseudo-remainder and corrected with a factor that is right only for a monic divisor, so `(poly-resultant ...)` of the issue's example gave 162 for 54. It now uses the true remainder, checked against a Sylvester determinant on 12 pairs (either degree order, a constant on either side, a common root, negative and rational coefficients).

**New: `(environment import-set ...)` for `(scheme eval)` (#473).** Returns a fresh environment holding exactly what the import sets provide (`only`, `except`, `rename`, `prefix` and the module path work as in `import`). `(eval '(+ 1 2) (environment '(scheme base)))` is 3, a name from a library that was not imported is unbound, and a `define` there does not appear globally. `scheme-report-environment` and `null-environment` are not provided.

**Known limits.**
- `parameterize` is global: a binding made in one thread is seen by all threads while its body runs (#504). It is the same on 1.33.0; the fix is part of the concurrency design (`docs/thoughts/concurrency-continuations-b3-2026-11-30.md`).
- A macro whose template introduces the name of a `define` raises "a definition must be at the start of a body" inside a body (#501): the compiler expands the macro twice and renames the template's names differently each time. Names that come from the macro's user work.
- A `guard` now allocates three small boxes each time it runs; the cost is not measured yet.
- Remaining open: R6RS multivectors (#369) and sets of equations (#10).

**Documentation.** Design notes for the exception model (B1), the end of the tree-walker (B2), the bytecode JIT default (B2b), boxing (#448) and the concurrency questions (B3) are in `docs/thoughts/`.

### 1.33.0 - 2026-11-28

**Fixed: symbolic integration of rational functions with a scaled denominator (#447).** `(∫ (/ (expt x 2) (* 2 x)) x)` returned x²/2 instead of x²/4, `x³/(4x²)` returned x²/2 instead of x²/8, and `x/(3x²+3)` returned ½·ln(1+x²) instead of ⅙·ln(1+x²). Two causes: polynomial division scaled its remainder by the divisor's leading coefficient and left the quotient unscaled, and partial fractions dropped a constant factor of the denominator. The antiderivatives of `x·ln x` and `x²·ln x` went through the same code and were wrong too. `symbolic_tests.scm` (160 assertions) is now registered in ctest.

**Fixed: symbolic integration of rational functions, non-monic and repeated factors (#457).** `(∫ (/ (+ (expt x 3) 1) (* 5 (expt x 2) (+ x 1))) x)` was wrong (the log term was missing). `poly-factor` and `poly-squarefree` raised `exact integer required, got rational` on `(2x+1)²(x+1)` and `(2x+1)³`, and did not split `6x²+5x+1` or `(2x+1)(3x+1)(x+4)`, so integrals such as `∫1/(2x+1)²`, `∫1/((2x+1)(x+2))` and `∫1/(4x²-1)` raised or came back unevaluated. The Lagrange basis in the factoriser was built wrongly, the content of a polynomial with rational coefficients was not defined, and `partial-fractions` is now an exact decomposition over the rationals (it printed `#<object 0>` for `(x⁴+1)/((x+1)(x²+1))`). Float coefficients (`x/(2.5x²+1)`) are converted to exact numbers and the integral comes back exact. Still unevaluated: repeated irreducible quadratic factors (`1/(x²+1)²`) and quadratics with irrational roots (`1/(x²-2)`).

**Fixed: arithmetic between an MPFR number and a complex, quaternion, octonion, symbolic or surreal number (#440).** These raised `mpfr: operand must be real`, because every pair with an MPFR operand went to code for real scalars. Such pairs now go to the other operand's own arithmetic: `(+ (mpfr 1/3) 1+2i)` is a complex number, `(+ x (mpfr 1/3))` an expression. Quaternion and octonion convert the MPFR value to a double, because their parts are doubles. Matrices and multivectors still raise.

**Changed: symbolic values in comparisons, equality, rounding and the number predicates (#437).** A symbolic value is now a number to the language, and the standard operators have one defined behaviour for it.
- `(< x 1)`, `<=`, `>`, `>=` **raise** when the comparison cannot be decided. They used to return a relation, which is truthy, so `(if (< x 1) 'a 'b)` always took the first branch. They still return `#t`/`#f` for two numbers, identical expressions and a `'positive`/`'negative` variable against a number. **Breaking:** code that used `<` to build a relation must use the new `sym<`, `sym<=`, `sym>`, `sym>=`.
- `(= x x)` is `#t` and `(= x 1)` is `#f` (structural); both used to raise.
- `(number? x)` and `(complex? x)` are `#t`; `real?`, `rational?` and `integer?` are `#t` only with the matching assumption. **Breaking:** code that used `(number? e)` to mean "nothing left to substitute" must use `(not (symbolic? e))`; `(curry spacetime)` and its tests did.
- `max`, `min`, `floor`, `ceiling`, `round`, `truncate` of a symbolic value return an expression that evaluates after `substitute` (`floor` returned its argument, `max` raised). `(exact->inexact e)` and `(inexact->exact e)` convert the numbers inside `e`.
- `positive?` and `negative?` of a symbolic variable are `#t` when it is declared `'positive`/`'negative` and `#f` otherwise (rewrite-rule guards depend on the `#f`). `(curry sql)`, `(curry toml)` and `(curry yaml)` raise on a symbolic value instead of writing its text as a number literal (the SQL one would have spliced a variable's name into the statement). The LLVM JIT comparison wrappers follow the same rule as the primitive.
- `(+ x "a")` and the other arithmetic operators raise `not a number` for a string, character, symbol, boolean, list or vector operand.

### 1.32.0 - 2026-11-28

**Fixed: `bernoulli` and `euler-number` from several threads (#454).** Both fill a shared cache on demand without a lock, so a parallel `map` over them returned wrong values (B10 came out as 17993126/33), died on a division by zero, or hung. One mutex now covers computing and copying an entry.

**Fixed: shared hash tables, sets and string ports (#452, #453).** `map` runs on the work pool above 8 elements, so a lambda that wrote one hash table ran on several threads: a rehash under a probing thread made the program never finish (20000 elements, 3 of 3 runs). A string port written from several threads lost output and could crash, because its capacity grew before its buffer. Each table and each string port now has a lock held for one operation. An update that reads and then writes (`ref` then `set!`) is still two operations: use a mutex from `(curry sync)`. Not fixed here: the Bernoulli and Euler caches (#454).

**New — futures: `(curry future)`**

- `(pool-submit thunk)` runs a thunk on a worker of the pool that `map` and
  `for-each/par` use and returns a future; `future-get` waits for the value or
  raises what the thunk raised (as often as asked); `future-wait` is the timed
  wait; `future-done?`; `future-then` runs a procedure on the value when the
  future is done (and passes a failure on); `future?`.
- A future that waits for another one does not starve the pool: `future-get` on
  a future nobody has started runs it in the calling thread, and on a
  `future-then` future first works on the future it waits for. A thunk that
  leaves by a continuation does not leave its future stuck as running.
- A chain of a million `future-then` links works, with a failing head too; a
  future that waits for itself raises an error instead of hanging.
- The pool gets a generic entry for this, `pool_submit_task`. New CMake option
  `BUILD_MODULE_FUTURE` (default ON). See `docs/reference/module-future.md`.

**New — read-write locks, once and barriers in `(curry sync)`**

- `make-rwlock`, `rwlock-read-lock!`, `rwlock-write-lock!`, the `try` variants,
  `rwlock-unlock!`, `with-read-lock` and `with-write-lock` (released on a
  return, a raise and a continuation escape), `rwlock?`, `rwlock-destroy!`.
- `make-once` and `once!`: run an initialisation once across threads; callers
  that arrive while it runs wait for it; a thunk that raises or escapes does
  not use the once up. `once-done?`, `once?`, `once-destroy!`.
- `make-barrier`, `barrier-wait!` (reusable; one caller per round gets `#t`),
  `barrier-parties`, `barrier?`, `barrier-destroy!`. Built on a mutex and a
  condition variable, since macOS has no `pthread_barrier_t`.
- `with-mutex` shares its cleanup code with the new `with-...` forms; its
  behaviour is unchanged.

**Fixed — a continuation escape out of `atomically` or a macro transformer (#433)**

- A `call/cc` escape out of `atomically` left the aborted transaction as the
  thread's current one. Its writes were then visible outside any transaction,
  and the next `atomically` on the thread ran inside the stale transaction and
  never committed. The escape now puts the transaction state back, as a return
  or a raise already did. A `retry` inside a `with-...` form, or inside an
  `or-else` alternative, also runs the cleanups of the forms it leaves.
- The same for the macro-transformer state the tree-walker and `syntax-case`
  keep (`sr_set_current_env`, `sc_cur_mark`, `sc_cur_def_env`); an escape out of
  a transformer is unusual, so this has no visible effect yet.
- An escape cannot cross an actor's entry frame: a continuation invoked from
  another thread raises `continuation-expired` (#443).

**Changed — a `guard` clause body runs after the `dynamic-wind` after thunks (#431)**

- With `raise-continuable`, a `guard` clause ran before the after thunks of the
  `dynamic-wind` frames between the raise and the guard: the log of the
  example in #431 was `(in clause out)`. R7RS 6.11 runs the clause after
  leaving them, `(in out clause)`, which is what a plain `raise` already did.
  The clause's *test* is still tried where the guard sees the raise (at the
  raise point for `raise-continuable`), because with no matching clause the
  raise goes on to the outer handlers and their value must return there (#406);
  only the body, and the receiver of a `=>` clause, moved. A clause test that
  has side effects, or reads a parameter, therefore still runs before the after
  thunks.
- An after thunk that raises during the escape reaches the same `guard`; its
  clause now runs once, for that exception (it ran twice, `(in clause out
  clause)`, and now is `(in out clause)`), as R7RS has it.
- A compiled `guard` is expanded differently (the handler records which clause
  applies and escapes; the body runs after the escape). Compiled `.scc` files
  made by an earlier build keep the old order until recompiled.

**Fixed — quaternion, complex and octonion operands; MPFR `eqv?`, `max` and printing (#436, #439, #441)**

- `(real-part q)` of a quaternion returns its scalar part, not the whole
  quaternion; `(imag-part q)` returns the vector part. Octonions likewise.
- A quaternion mixed with a complex number now treats the complex `x+yi` as the
  quaternion `x+yi`, in `+`, `-`, `*` and `/`: `(+ 1+2i+3j+4k 2+i)` is
  `3+3i+3j+4k`, where it printed `3+2i+3j+4k+1i`, and `*` and `/` ignored the
  imaginary part. `+`, `-` and `*` of a quaternion (or a complex number) with an
  octonion give an octonion instead of raising `not a number`.
- `equal?` and `eqv?` on octonions compare their eight parts (they compared
  pointers), and hash tables keyed on octonions work.
- `eqv?` and `equal?` on MPFR values are `#t` for the same precision and value
  (they compared pointers), so `member`, `assoc` and hash tables work on them.
- `max` and `min` return an inexact result when any argument is inexact:
  `(max 3 2.0)` is `3.0`, and `(max (mpfr 1/3) 1/2)` is an MPFR value. Both
  returned the exact argument.
- An MPFR value prints with the digits its precision supports (38 at the
  default 128 bits) instead of two more that were rounding noise, and zero
  prints with the exponent `e0`.

**Fixed — `auto-diff` through transcendental functions, and `∂` of a procedure (#438)**

- `(auto-diff f x)` returned 0 with no error when `f` used `sin`, `cos`, `exp`,
  `log` or any other transcendental function, because they converted the
  surreal `x + ε` to its standard part. They now carry the ε part: a surreal
  `x0 + d` goes to `f(x0) + f'(x0)·d`. `(auto-diff (lambda (t) (sin t)) 3)` is
  `-0.98999…`. Covered: `sin cos tan asin acos atan` (also two-argument `atan`),
  `sinh cosh tanh asinh acosh atanh`, `exp`, `log`, `sqrt`, and `expt` with the
  variable as base (a non-integer power) or as power. `floor`, `ceiling`,
  `truncate` and `round` of a surreal return a real (derivative 0), and
  `exact->inexact` keeps the ε part.
- Where the function or its derivative is not real (`log` of a negative number,
  `asin` of 2) or the surreal has an infinite part, an error is raised instead
  of a wrong number.
- `(∂ f x)` with a procedure `f` raises an error instead of returning 0.

**Fixed — invoking a continuation after its `call/cc` returned (#443)**

- A continuation invoked after its `call/cc` had returned (normally, by a
  raise, or by another continuation) jumped into a C stack frame that no longer
  existed, and the process died with a segmentation fault. It now raises an
  error with the code `continuation-expired`, which `guard` can catch. A
  continuation invoked from an actor raises the same error. From a worker of a
  parallel `map` the error reaches the caller wrapped as "map: error in
  parallel worker", with no code.
- Escapes are unchanged. Each thread keeps a list of its running `call/cc`
  frames; a `call/cc` adds its continuation and removes it when it returns, and
  every non-local exit (a raise, a continuation escape, a `guard` clause run in
  place, an STM retry) drops the frames it jumps past.

**Changed — MPFR is a required dependency**

- `libmpfr` is now required, like GMP. The `BUILD_MPFR` option and the
  `#ifdef BUILD_MPFR` blocks in `numeric.c`, `builtins.c`, `object.h`, `port.c`
  and `mpfr_num.*` are gone, so every build has the same numeric tower: `mpfr`,
  the interval type and the `mpfr` test suite are always built. CI, the `.deb`
  and `.rpm` dependency lists, the Homebrew formula (`depends_on "mpfr"`, the
  `--with-mpfr` option is removed) and the install docs name it. Install it with
  `apt install libmpfr-dev`, `dnf install mpfr-devel` or `brew install mpfr`.

**Fixed — a continuation escape runs the cleanup of the C-level `with-...` forms (#428)**

- A `call/cc` escape out of `with-output-to-string`, `with-input-from-file`,
  `with-output-to-file`, `call-with-port`, `call-with-input-file`,
  `call-with-output-file`, `with-mutex`, `with-assumptions`, `load`,
  `handler-bind`, `with-restarts` or `call-with-precision` skipped that form's
  cleanup: stdout stayed redirected, a mutex stayed locked (the next
  `with-mutex` deadlocked), ports stayed open, the load directory stayed
  pushed. The cleanup now runs on a normal exit, an exception and an escape.
  `call-with-input-file` and `call-with-output-file` also close the port when
  the procedure raises. Still exception-only: `atomically` and the macro
  transformer environment saves (#433).

**Fixed — `raise-continuable` through the C-level `with-...` forms (#429)**

- `raise-continuable` inside the forms above (except `with-restarts`), and
  inside the tree-walker's `parameterize`, now returns the handler's value to
  the raise point, as `dynamic-wind`, `eval` and `guard` already did. Since
  #407 a returning handler there had been an error (`handler-returned`).
- `map`, `for-each/par` and `reduce` run sequentially while the calling thread
  has a `with-exception-handler` active, so a `raise-continuable` in the
  function returns to its raise point too (the speed-up is lost there; a
  `guard` does not turn it off). They are unchanged otherwise.
- The handler now runs with those forms still active, as R7RS says: a handler
  reached through `with-mutex` runs while the mutex is held, so one that locks
  the same mutex deadlocks.
- A handler that leaves by a continuation captured between the raise and its
  `with-exception-handler` no longer makes a later raise skip that handler.
- `with-restarts` and `atomically` still unwind to the handler.

### 1.31.0 - 2026-11-25

**Fixed — an after thunk that raises during an escape ran twice (#425)**

- When `guard` or a continuation escaped through a `dynamic-wind` and the after
  thunk raised, the `dynamic-wind`'s own cleanup frame was still installed, so
  it caught the exception and ran the after thunk a second time. The thunk now
  runs once, with the handlers that were installed when the `dynamic-wind` was
  entered (`WindFrame.outer_handler`). A `guard` outside the `dynamic-wind`
  therefore handles the thunk's raise too (R7RS 6.10: the thunk runs in the
  `dynamic-wind`'s own dynamic environment); its clause can run a second time.
- Remaining difference from R7RS: `guard` evaluates a clause before unwinding
  for `raise-continuable`, where the standard evaluates it after. So the log of
  the issue's example is `(in clause out clause)`, the standard's is
  `(in out clause)` (#431).

**Changed (breaking) — a handler that returns from a non-continuable raise (#407)**

- R7RS 6.11: if the handler of `with-exception-handler` returns from a `raise`,
  an `error`, or an error raised by a primitive such as `(car 5)`, a secondary
  exception is raised in the handler's dynamic environment, so the handlers
  outside it (a `guard`, an outer `with-exception-handler`) see it. It has the
  error code `handler-returned`. Before, the handler's value became the value
  of the whole `with-exception-handler` call: a handler that only logged
  swallowed the error and the rest of the thunk was skipped.
- Code that used a handler as "catch and return a default" must escape
  instead, for example `(call/cc (lambda (k) (with-exception-handler
  (lambda (e) (k default)) thunk)))`, or use `guard`.
- `raise-continuable` is unchanged: the handler's value is returned to the
  raise point. Known limit (#429): inside `with-output-to-string`,
  `with-output-to-file`, `with-input-from-file`, `call-with-port`, `with-mutex`,
  `handler-bind`, `load`, the tree-walker's `parameterize` and
  `with-assumptions`, and inside the function of a parallel `map`,
  `for-each/par` or `reduce`, a handler cannot return to the raise point: the
  raise unwinds to the handler, and a handler that returns gets the
  `handler-returned` error. Before, the handler's value ended the whole
  `with-exception-handler` call. `dynamic-wind`, `eval`, `guard` and
  sequential `map` work. In a parallel `map` use `map/seq`.
- The `.scc` format version is now 10; older caches are rebuilt.

**Fixed — comparisons with NaN (#367)**

- `=`, `<=` and `>=` returned `#t` when either operand was NaN, so
  `(= +nan.0 +nan.0)` and `(<= +nan.0 1)` were `#t`. Every comparison with a
  NaN operand is now `#f`, as IEEE 754 and R6RS specify. Comparing a NaN with
  a non-number still raises.
- A sign-flagged sym-var no longer compares as greater or less than NaN.
- `max` and `min` return NaN when an argument is NaN; before, the result
  depended on argument order.
- `exact` (and `inexact->exact`) of NaN or an infinity raises an error
  instead of killing the process with SIGFPE. Code that clamps before
  converting, like `(exact (round (max 0 (min 255 x))))`, used to lose a NaN
  in `max`/`min` and now reaches `exact`.
- `ode-rk45` and `ode-rk45/steps` stop and return the NaN solution when the
  derivative turns NaN. With NaN compared correctly, they used to reject
  every step and never finish.

### 1.30.1 - 2026-11-07

**Fixed — `tools/make-macos-app.sh` apps (#365)**

- Libraries written in Scheme, such as `(curry spacetime)` and `(curry gpu-math)`, are
  now copied into the app. Before, an app that imported one failed on a machine
  without curry installed.
- Qt apps set `QT_QPA_PLATFORM_PLUGIN_PATH` to the bundle's own plugins. Before,
  `qt6.so` added the Homebrew plugin directory, which loaded a second QtCore next
  to the bundled one and the window failed to start.
- Only the modules the script needs are bundled, found by reading the `(curry X)`,
  `(srfi N)` and `(scheme X)` names it and its libraries mention. Qt is bundled
  only when `(curry qt6)` is needed. `--module NAME` adds a library loaded under a
  computed name; `--all-modules` bundles everything as before.

### 1.30.0 - 2026-11-07

**New — `syntax-case` and syntax objects (#362)**

- `syntax-case` with literals, fenders, and nested, tail, vector and dotted
  patterns; `syntax`, `quasisyntax`, `with-syntax`, `generate-temporaries`,
  `syntax->datum`, `datum->syntax`, `identifier?`, `bound-identifier=?`,
  `free-identifier=?` and `syntax-violation`. The reader accepts `#'`, `` #` ``,
  `#,` and `#,@`.
- Hygiene is partial, the same as `syntax-rules`: an introduced binder does
  not capture a use-site local, but a binder named like a global is not
  renamed, and `free-identifier=?` compares names only (#361). The plan is in
  `docs/thoughts/syntax-case-hygiene-plan.md`.

**New — `maze4d` runs on the `gpu-*` layer, and a viewer for falling through a Kerr horizon (#352, #364)**

- `examples/maze4d.scm` is ported to the `gpu-*` layer (Metal or Vulkan);
  the Qt OpenGL version is kept as `examples/maze4d-gl.scm`. New canvas
  procedures for mouse look: `gpu-canvas-grab-mouse!`,
  `gpu-canvas-release-mouse!`, `gpu-canvas-mouse-grabbed?`,
  `gpu-canvas-on-grab-move!` and `gpu-canvas-focus!`.
- Fixed in both maze versions (#351): walls were drawn one cell too close,
  the floor grid was bent, and the floor moved at half the wall speed.
- `examples/spacetime-horizon/`: three panes (controls, a `gpu-*` picture,
  live equations) showing light cones and a free-falling observer crossing
  the horizons of a Kerr black hole (spin 0 is Schwarzschild), with the
  singularity, static limit, frame-dragging lines, crossing markers and
  slower playback near the horizons. The cones come from the same
  `(curry spacetime)` metric GLSL. New ctest `spacetime_horizon`.

**Fixed — string case conversion is full Unicode (#355)**

- `string-upcase`, `string-downcase` and `string-foldcase` use the full
  mappings of SpecialCasing.txt and CaseFolding.txt: `ß` upcases to `SS`,
  ligatures such as `ﬁ` to `FI`, and capital sigma downcases to final sigma
  at the end of a word. Before, they only handled ASCII.
- `string-ci=?` and the other `string-ci` comparisons compare foldcased
  strings, so `(string-ci=? "Straße" "STRASSE")` is true. `char-ci=?` and
  the other `char-ci` comparisons fold non-ASCII characters too.
- The final-sigma rule skips case-ignorable characters (`Α.Σ` gives `α.ς`).
  String comparisons keep embedded NULs, and string literals that differ only
  after a NUL are no longer merged into one constant (#359).
- `tools/gen-unicode-tables.py` also reads SpecialCasing.txt and emits three
  full-mapping tables.

**Changed — cuneiform numerals inside lists (#354) — breaking for multi-place literals in code**

- The space between the place groups of a cuneiform numeral (`𒁹 𒌋𒁹` is 71)
  now joins them only at the top level of a read. Inside `( )`, `[ ]`, `#( )`
  and `#u8( )` a space ends the token, so `(𒁹 𒌋)` is a list of two elements,
  not `(70)`, and `(f 𒁹 𒌋𒁹)` has two arguments. Write a multi-place number
  inside a form with `#s`: `(f #s1,11)`.
- `write` and `display` follow the same rule: with `current-number-notation`
  set to `'cuneiform`, an exact number inside a list or vector whose cuneiform
  text has a space, or is also an Akkadian keyword (`𒁹` is 1 and `define`),
  prints as `#s…` (negative numbers too), so printed data reads back equal.
  Inexact numbers print in decimal there.
- `#s` accepts a leading `+` or `-` (`#s-1,10` is -70).
- A top-level literal with three or more place groups (`𒁹 𒁹 𒁹`, 3661) is read
  whole; it used to stop after two.
- Listing adjacent cuneiform names in an `export` clause no longer merges them.
- Cached `.scc` files are keyed on source text, so run once with `--clear-cache`
  if a script wrote a multi-place cuneiform literal inside a call.
**New — SRFI 166 (Monadic Formatting) and `(srfi 272 show)`**

- `(srfi 166)` and its `base`, `pretty`, `columnar`, `unicode` and `color`
  libraries (and the `(srfi srfi-166 ...)` names): `show`, formatters, state
  variables with `fn`/`with`/`with!`, `numeric` and its comma/SI/fitted forms,
  padding, trimming and fitting, `columnar`/`tabular`, `wrapped`/`justified`,
  terminal-aware widths, and ANSI color.
- `columnar` and `trimmed/lazy` work without re-entrant continuations (curry's
  `call/cc` only escapes): columns run to completion, and infinite columns stop
  by escaping once they have enough lines.
- Widths follow UAX #11 (Unicode 16.0), so CJK, emoji, combining marks,
  cuneiform signs and Akkadian transliteration pad and trim correctly.
- `(srfi 272 show)`: `pprinted` and `pprinted*`, the pretty printer as a
  SRFI 166 formatter. This completes SRFI 272.

**SRFI 272 (Pretty Printing) brought up to the final spec**

- The layout engine is rewritten around the SRFI's style grammar: `define`,
  `let`, `cond`, `case`, `do` and the other R7RS forms break the way Scheme
  programmers expect, `pp-styles` and `pretty-style` change that, and read
  macros print as `'x`, `` `x ``, `,x`, `,@x`. `pp-code` is now true by default.
- Widths are terminal columns, from UAX #11 tables generated from Unicode 16.0:
  CJK and emoji take 2, combining marks 0, cuneiform signs and Akkadian
  transliteration 1. ZWJ sequences and flags count as one glyph.
- A form headed by an Akkadian or cuneiform special-form name uses the style
  of its English name (new builtin `lang-translate`).
- `pprint-file` (fancy) keeps comments, including comments inside forms,
  reads the `-*- ... -*-` header and `;; * pp-styles:` comments, and keeps the
  source text of atoms, so cuneiform text round-trips exactly.
  `pprint-file/html` escapes text and marks colors with `pp-CATEGORY` spans.
- `pp-color` sends color sequences through `pp-tint`; the default mapper
  follows the spec's category table and emits nothing when color is off.

**Fixed**

- Hash tables and sets could loop forever after many deletions, and
  `hash-table-set!` could store a key twice (#353).

### 1.29.0 - 2026-11-04

**New — GPU rendering and compute on Metal, Vulkan and Direct3D: the `gpu-*` layer of `(curry qt6)` (#347)**

- Built on QRhi, Qt's Rendering Hardware Interface, so GPU work is no longer
  tied to OpenGL: Metal on macOS, Vulkan on Linux, D3D11/12 on Windows,
  OpenGL as a fallback. The existing `gl-*` procedures are unchanged.
- Headless devices (`make-gpu-device`, `gpu-run!`) and a window canvas
  (`make-gpu-canvas`); buffers, 2D/3D textures, samplers, bindings, graphics
  pipelines with explicit depth/cull/blend state, compute pipelines, indexed
  and instanced draws, readback.
- Shaders are GLSL strings compiled when created; a compile error is a Scheme
  error with the compiler's message. `gpu-std140`/`gpu-std430` lay out
  uniform and storage blocks the way GLSL does.
- Every input is checked before it reaches the GPU, including against the
  shaders' own declarations, because Metal ends the process on a mismatch
  instead of reporting it (#346). What is not checked is documented.
- Needs Qt 6.7 or newer and Qt Shader Tools; without them the rest of
  `(curry qt6)` builds as before. The Homebrew formula's `--with-qt6` now
  depends on `qtshadertools`.
- `(curry gpu-math)`: 3-vectors and column-major 4x4 matrices.
- Docs: `docs/reference/module-qt6-gpu.md`, including a short introduction
  to shaders and GLSL.

**New — symbolic spacetimes compiled to GPU code: `(curry glsl)` and `(curry spacetime)` (#347)**

- `(curry glsl)` turns CAS expressions into GLSL, computing shared
  sub-expressions once.
- `(curry spacetime)` defines Schwarzschild, Reissner–Nordström, Kerr and
  Kerr–Newman black holes (horizon-penetrating Kerr–Schild coordinates) or
  any metric; the CAS derives every partial derivative, and the result is a
  GPU function plus a geodesic integrator. Traced light rays match the exact
  Schwarzschild bending to about 1e-7 and reproduce the Kerr capture limits.
- `examples/blackhole.scm` and `examples/blackhole-anaglyph.scm`: fall
  through the event horizon of a Kerr black hole, ray-traced per pixel, in
  normal view or red/cyan 3D. Guide: `docs/guides/blackhole.md`.

**Fixed — `(scheme cxr)` had no four-level accessors (#345)**

- `cadddr`, `cddddr` and the other 14 four-level `c[ad]r` procedures were
  missing, so `(import (scheme cxr))` succeeded but `(cadddr x)` was an
  unbound variable. All 16 now exist, and raise an error, not a crash, on a
  list that is too short.

**Fixed — the `actors` test hung intermittently (#312)**

- The cause was in the test, not the runtime: it used a condition variable
  without a flag, so a signal sent before the wait was lost. The test now
  uses the correct pattern and checks that order explicitly.

### 1.28.0 - 2026-11-02

**Changed — `write` and `display` print flonums in readable R7RS form (#308)**

- A flonum with a whole value now prints with a decimal point, so it reads
  back as a flonum: `(display 1000.0)` writes `1000.0` (it wrote `1000`), and
  the non-finite values write as `+inf.0`, `-inf.0` and `+nan.0`. Complex and
  multivector components follow the same rule, including the sign of an
  infinite imaginary part. Code that compared printed output with `1000` for a
  float needs `1000.0`.
- `string->number` accepts `+inf.0`, `-inf.0`, `+nan.0` and `-nan.0`.
- TOML output of floats with an exponent is correct (the extra `.0` is gone).

**Fixed — `.3` is a number inside lists (#307)**

- `'(1 .5)` and other lists read an element that starts with `.` followed by a
  digit as the symbol `.5`. It is now the number `0.5`. A token such as `.α`
  keeps its full UTF-8 spelling, and a NUL byte no longer cuts the token short.
- A `#;` datum comment is no longer treated as a line comment by the REPL and
  Jupyter nesting tracker (#314).

**Fixed — bignums and ratios convert to the nearest double (#310)**

- Converting an exact integer or ratio beyond the range of a fixnum to a
  double truncated toward zero. It now rounds to nearest, ties to even, and
  handles subnormal results, as R7RS `inexact` requires.

**New — LaTeX output for complex, quaternion, octonion, multivector, surreal and quantum values (#334)**

- `sym->latex` writes these as typeset math instead of raw display text:
  `1 + 2\mathbf{i} + 3\mathbf{j} + 4\mathbf{k}`, `e_{12}`, `\omega + 5 - 2\varepsilon`,
  `|\mathrm{a}\rangle`. A float with an exponent is written `1.5\times 10^{-7}`.
  Such a value inside a product or sum gets parentheses.
- The Jupyter kernel now publishes `text/latex` for these results as well.
**Changed — the bytecode compiler's per-scope tables grow on demand (#335)**

- A `Compiler` was about 20 KB because of fixed `locals[256]`, `known[256]`,
  `upvals[256]` and `syntax_locals[64]` arrays, and one is created per nested
  lambda, letrec, `do` and named let. The tables now start empty and grow as
  needed; the 256/256/64 limits are unchanged. On a Debug build compiling a
  5000-define script: user time 0.76 s to 0.34 s, peak memory 115 MB to 83 MB.
**Changed — `json-stringify` writes integers beyond the fixnum range exactly (#337)**

- `(json-stringify (vector (expt 10 30)))` was `[1e+30]` (and `[null]` past the
  range of a double). It now writes every digit, so the value round-trips
  through `json-parse`. JSON itself has no size limit, but some consumers
  (for example JavaScript's `JSON.parse`) read a long integer as a double.
  The `(curry mcp)` and `(curry graphql)` writers are not changed.

**Fixed — `real?`, `rational?`, `finite?`, `infinite?`, `nan?` on complex numbers (#328)**

- `real?` was true for every number, including `1+2i` and quaternions. It is
  now false for complex, quaternion and octonion values (`complex?` is still
  true for all numbers).
- `rational?` was true only for exact numbers. It is now also true for finite
  flonums (`(rational? 1.5)` is `#t`; `+inf.0` and `+nan.0` stay `#f`).
- `finite?`, `infinite?` and `nan?` now look at every component of a complex,
  quaternion or octonion value: `(finite? (make-rectangular 1.0 +inf.0))` is
  `#f`, `(infinite? ...)` of it is `#t`.
**Fixed — `#:keyword` reader keeps non-ASCII codepoints (#317)**

- The `#:name` reader cut each codepoint to one byte, so `#:α` and `#:±`
  read as the same symbol. It now keeps the full UTF-8 encoding. The
  dot-prefixed list-element case from #317 was already fixed by #316.

**Fixed — Debug build overflowed the C stack compiling nested `let*` (#304)**

- Compiling a `let*` with about 200 bindings failed with `compile: call stack
  overflow` on an unoptimised build with the default 8 MB stack. A `Compiler`
  is about 20 KB, and `compile_lambda`, the named-let wrapper, `letrec`, `do`
  and `ir_emit` (twice) each held one in their C frame, which compilation
  recurses through once per nested binding. They are now allocated on the GC
  heap, so a frame is a few hundred bytes: 800 bindings compile on a 1 MB
  stack. Release builds were not affected, because the optimiser merged the
  frames.
**Fixed — `json-parse` reads integers beyond the fixnum range (#331)**

- `(json-parse "[12345678901234567890]")` returned `#(-1)`, and an integer past
  62 bits wrapped to a wrong fixnum. It now returns the exact integer
  (a bignum when needed). The writer is unchanged: `json-stringify` still
  writes a bignum as a double.

**New — Jupyter kernel typesets symbolic results (#284)**

- A cell whose result is a symbolic expression now publishes `text/latex`
  (from `sym->latex`, wrapped in `$$`) alongside `text/plain`, so a notebook
  renders `(/ x 2)` as a fraction. Other results are unchanged. New test:
  `jupyter_display`; the kernel tests share `tests/jupyter_test_support.py`.
- `sym->latex` now escapes characters that are special to LaTeX or HTML in a
  variable name, function name, string or other non-numeric leaf (`$`, `\`,
  `{`, `}`, `&`, `%`, `#`, `^`, `~`, `<`, `>`, whitespace), so its output is
  safe inside `$$ ... $$`; ordinary names, Greek names and `x_1` are
  unchanged. `+inf.0`, `-inf.0` and `+nan.0` print as `\infty`, `-\infty` and
  `\mathrm{NaN}`.

**New — Jupyter kernel completion and inspect (#283)**

- Tab completion and Shift-Tab inspect now work in the Jupyter kernel instead
  of returning empty results. Completion covers builtins, special forms,
  names in the cell and names defined in earlier cells. The logic moved from
  `modules/lsp/lsp.c` into `src/editor_assist.c` (in `curry_core`) and is
  shared with the language server; `symbols_gen.h` moved to
  `src/editor_symbols_gen.h`. New test: `jupyter_completion`, which drives the
  real kernel and runs when the kernel and a Python with `jupyter_client` are
  available.
**Fixed — JSON number output (#326, #327)**

- `(curry json)` and the MCP server wrote floats with `%g`, keeping only 6
  significant digits, so `1234567.0` came back from a round trip as
  `1234570.0`. They now write the shortest text that reads back as the same
  double (`1234567.0`, `0.1`, `0.3333333333333333` for `1/3`). MCP progress
  percentages still use 6 digits.
- The JSON encoder in `(curry llm)`, used for request bodies and tool results,
  wrote `+inf.0`, `+nan.0` and exact ratios like `1/3`, none of which is valid
  JSON. Non-finite and complex numbers are now `null`, and a ratio is written
  as a float.
- `json-parse` no longer overflows a stack buffer on a number token longer
  than 63 characters (#330); it aborted the process. An integer outside the
  fixnum range is still parsed wrongly (#331).

**Fixed — JSON output for non-finite numbers (#320)**

- `json-stringify` / `json-write`, the MCP server and the GraphQL client wrote
  `inf`, `-inf` and `nan` for `+inf.0`, `-inf.0` and `+nan.0`, which is not
  valid JSON. They now write `null`, as `JSON.stringify` does. A bignum too
  large for a double also becomes `null` in `(curry json)` instead of `inf`.
  Redis `ZADD` scores are unchanged: Redis accepts `inf` there.

**Fixed — `eqv?` tells `0.0` and `-0.0` apart (#319)**

- `(eqv? 0.0 -0.0)` and `(equal? 0.0 -0.0)` were `#t`; R7RS 6.1 requires `#f`.
  `scm_eqv` now compares flonum bits (and quaternion components), so `memv`,
  `assv`, `case`, `equal?`-keyed hash tables and complex numbers with a
  signed-zero part follow the same rule. This also fixed the compiler merging
  the two literals: `(list 0.0 -0.0)` printed `(0.0 0.0)`. `(= 0.0 -0.0)` is
  still `#t`. A NaN is now `eqv?` to a NaN with the same bits.

**Fixed — LLVM JIT miscompiled chained comparisons (#309)**

- `(<= lo 0 hi)` and the other multi-argument comparisons failed with a
  wrong-type error once the function was JIT-compiled, because the JIT
  folded them left to right like `+`. They now chain pairwise as in the
  interpreter. A comparison with fewer than two arguments, and `(-)` / `(/)`
  with none, now raise the same arity error as the interpreter instead of
  returning a bogus value.
- `(+ x)` and `(* x)` in a JIT-compiled function now type-check `x` like the
  interpreter (#321); they returned `x` unchecked.

**Fixed — multi-line strings and comments in REPL and Jupyter input (#282)**

- The REPL's continuation prompt and the Jupyter kernel's
  `is_complete_request` now track string, `|symbol|`, `#| |#` block comment,
  `;` comment and `#\(` character-literal state across the whole input. A
  paren inside any of these, on a later line, is no longer counted as nesting.

**New — SRFI 176 build and C properties**

- `(version-alist)` and `curry -V` now report build and C properties:
  `build.date`, `build.platform`, `build.configure`, `build.git.commit`,
  `build.git.branch`, `build.git.tag`, `build.git.modified`, `scheme.path`,
  `c.version`, `c.compile`, `c.link` and `c.type-bits`. A property that is
  unknown (for example the git ones in a tarball build) is left out.
- `curry -V` prints the full `(version-alist)` in LOSE format. Before it
  printed five properties. It now starts the runtime first, as running a
  script does.
- Build-machine paths are not recorded by default: `scheme.path` and
  `build.git.modified` are absent, `c.compile`/`c.link` show the compiler's
  file name and libraries by name, and `build.configure` leaves out the
  install prefix and prefix path. `-DCURRY_BUILD_INFO_PATHS=ON` records them.
- `(curry-version-alist)` is a new builtin; `version-alist` calls it.
  Both `-V` and `version-alist` are built by one C function
  (`src/version_info.c`), so they cannot differ.

**Fixes**

- R7RS `rationalize` was not defined (#306). It now returns the simplest
  rational within `y` of `x`, with the R7RS results for infinities and NaN.
- `scheme.srfi` was missing SRFI 28, 29, 189, 208, 224 and 272. A test now
  compares it with `lib/curry/modules/srfi/`.
- The `actors` test runs through `tests/run_with_hang_dump.sh`, which prints the
  stack of every thread if the test runs longer than 90 s. It records an
  intermittent hang seen in CI on Ubuntu (#312, still open).

### 1.27.0 - 2026-10-16

**Removed — the experimental generational GC (`--gc generational`)**

Boehm (conservative, non-moving) is now the only garbage collector. The
generational collector moved objects that other threads could still see,
so programs using actors (and every program has work-pool threads) could
read freed memory (#226). Its correctness also depended on rules every C
function had to follow (#285, #286 and fourteen earlier issues), and it
was not faster than Boehm in our benchmarks. The full reasons, the
measurements and the plan for a collector without global pauses are in
`docs/archive/generational-gc-removal.md`.

- `--gc generational` and `--gc-nursery-size` now exit with an error that
  says the backend was removed. `--gc boehm` still works.
- `(gc-mode)` always returns `boehm`.
- `(gc-stats)` no longer has `minor-count`, `minor-total-us`,
  `minor-max-us`, `pause-ring-us`, `nursery-used`.
- Benchmark telemetry fields `gc_minor_*` and `gc_nursery_used` are
  replaced by `gc_stw_count`, `gc_stw_total_us`, `gc_stw_max_us`
  (telegraf config and Grafana dashboard updated).
- For C modules: objects never move, so Scheme values may be kept in C
  local variables without registration. `GC_AUTOFRAME`,
  `gc_inhibit_minor`/`gc_resume_minor` and `gc_register_ext_scanner` are
  gone; the write barrier (`GC_WB`, `gc_wb_slot`) and
  `gc_thread_park`/`unpark` stay for a future concurrent collector.
- Before the removal, #285 (a fixed-size write-barrier record that
  dropped entries when full) was fixed in #287.

**New**

- `(gc-stats)` reports Boehm's stop-the-world pauses: `stw-count`,
  `stw-total-ns`, `stw-max-ns`, `stw-ring-ns` (last 1024 pauses), and
  `major-total-ns`, `major-max-ns`, `incremental`, `parallel-markers`.
  `docs/reference/gc.md` has pause measurements for Boehm's settings
  (`GC_MARKERS`, `GC_ENABLE_INCREMENTAL`, `GC_PAUSE_TIME_TARGET`).
- Deep non-tail recursion (#292): the bytecode VM's call stack held only
  256 frames, so recursion deeper than 256 calls raised stack-overflow
  (e.g. a recursive length over a 300-element list). The value stack and
  call frames are now large reserved regions (about 1,048,576 frames),
  backtraces of deep errors are shortened, and memory used by a deep
  recursion is returned after a caught stack-overflow.

**Fixes — compiler and VM**

- Past its one-byte limits the compiler produced wrong code without an
  error (#297): a call with more than 255 arguments had its count wrap
  (`(+ 1 1 ...)` with 300 ones printed 44, and the same for `values` and
  `apply`), and more than 256 locals or captured variables reused slot 0.
  These are now compile errors; `apply` with a list has no such limit.
- A closure that escaped frames abandoned by an exception, `call/cc` or a
  restart could later see a wrong value, because unwinding never closed
  its captured variables (#299).
- A variadic call with no rest arguments at the stack limit wrote one
  slot past the value stack (#300).
- An error inside a parallel `map`/`reduce`/`for-each/par` chunk left the
  worker thread's VM deeper each time, until every parallel `map` failed
  (#302).
- Threads that ran foreign (FFI) callbacks are now unregistered from the
  GC when they exit.

**Fixes — LLVM JIT (`-DBUILD_LLVM=ON` builds only)**

- A lambda created in JIT-compiled code failed with "apply: not a
  procedure" when passed to `map`, `for-each` or `apply` -- in ordinary
  code once it was compiled automatically (#289). JIT functions also did
  not check their argument count; they now raise
  `wrong-number-of-arguments`.
- Closures whose captured variables are changed with `set!` returned
  wrong values once JIT-compiled (a counter returned 50 instead of 1001)
  (#291). Such code now stays on the bytecode VM.
- A hot function containing `case` data or a quasiquote template shaped
  like a special form (e.g. `((lambda) ...)`, `` `(let ,b ,@body) ``)
  crashed the process (#293).
- `let*` inside a nested lambda read the global instead of the outer
  binding (#294).
- `jit-compile!` compiled `define-library` procedures and `let-syntax`
  closures that it must refuse ("unbound variable") (#295).
- Each new closure instance was compiled again, so memory grew with every
  call (722 MB in the #288 repro); compiled code is now shared per chunk
  (46 MB).
- The JIT no longer registers every captured-variable cell as a permanent
  GC root (a memory leak).

### 1.26.0 - 2026-10-05

**New — SRFI libraries**

- SRFI 28 (Basic Format Strings) and SRFI 29 (Localization)
- SRFI 120 (Timer APIs)
- SRFI 176 (Version flag): `curry -V` and `(version-alist)`
- SRFI 189 (Maybe and Either)
- SRFI 208 (NaN procedures)
- SRFI 224 (Integer Mappings)
- SRFI 225 (Dictionaries)
- SRFI 272 (Pretty Printing), all tiers except `show`
- SRFI 273 (Extensions to Data (Type-)Checking)
- SRFI 0 documented as already satisfied by core `cond-expand`

**New — FFI**

- Variadic C functions (`#:variadic`); `(curry ncurses)` now binds
  `wprintw`/`mvwprintw` with it
- Callbacks: a Scheme procedure can be passed to C as a function pointer
- Struct-by-value arguments and return values

**Fixes**

- `call/cc` dropped all but the first value when a continuation was
  invoked with multiple values (#274)
- `cadr`/`cddr`/`caddr`/... composed accessors segfaulted on short lists
- Compiler: internal defines produced by macro expansion now bind
  correctly (#253)
- Compiler: `define-syntax` at library top level leaked into
  `GLOBAL_ENV` (#257)
- Reader: `nan(<digits>)` bypassed the strtod digit guard (#266)
- Review-found bugs fixed in the new SRFI 29, 120, 189, 224, 225, 272
  and 273 implementations (#258, #264, #269, #272, #275)
- CI benchmark job no longer fails PRs on runner-variance noise (#251)

### 1.25.2 - 2026-09-26

**New — In-place image updates for Jupyter notebook animation**

`(jupyter-display-file path [display-id])` now takes an optional
display-id (string or symbol). The first call for a given id publishes
an ordinary `display_data` message; every later call with the same id
publishes `update_display_data` instead, so the frontend replaces that
output in place rather than stacking a new image underneath it each
time. This is the same two-message mechanism IPython's
`display(x, display_id=...)`/`update_display(...)` use to back
matplotlib's notebook animation support — curry gets the same
capability, driven by real per-frame computation in the kernel (e.g. a
`(curry plplot)`-rendered physics simulation looping inside a cell)
rather than client-side replay of precomputed frames. See
`examples/jupyter-orbit-animation.scm` for a complete worked example
(orbiting planets with fading trails) and
`docs/reference/jupyter-kernel.md` for the full description. The new
`seen_display_ids` tracking set is mutex-guarded, since curry's actor
system can call this binding from a spawned pthread as well as the
main cell thread.

**Docs — JupyterLab blank-UI troubleshooting (Method A)**

Documented an upstream Tornado/`jupyter_server` version-skew bug that
breaks Homebrew's `jupyterlab` formula: Tornado 6.5.9 added a required
`allowed_symlink_directory` attribute to `StaticFileHandler` that
`jupyter_server`'s `FileFindHandler` never sets, so every static asset
request 500s and the JupyterLab UI loads blank. Not a curry bug — fixed
upstream in Tornado 6.5.10
([jupyter_server#1702](https://github.com/jupyter-server/jupyter_server/issues/1702),
[tornado#3724](https://github.com/tornadoweb/tornado/issues/3724)).
Added a troubleshooting entry with the in-place `pip install
--ignore-installed` workaround to `docs/reference/jupyter-kernel.md`.

### 1.25.1 - 2026-09-23

**New — Jupyter kernel installable via Homebrew alone**

`deconstructo/curry`'s tap now ships `Formula/xeus.rb` and
`Formula/xeus-zmq.rb` (tap-local, building from source — neither is in
homebrew-core), plus a new `--with-jupyter` option on `Formula/curry.rb`.
`brew install deconstructo/curry/curry --with-jupyter` together with
`brew install jupyterlab` now gets the whole Jupyter workflow running
with no micromamba/conda-forge involved at all — verified end to end,
including with the micromamba environment simulated as entirely absent.
The existing micromamba path is unchanged and still works for Linux /
conda-forge users. See `docs/reference/jupyter-kernel.md`'s Method A vs
Method B.

**Fix — cuneiform inter-group space merged adjacent symbol tokens**

The reader's inter-group-space rule (valid inside sexagesimal number
literals like 𒁹 𒌋𒁹) didn't check that every glyph accumulated so far
was actually a sexagesimal digit glyph before treating a following
space as part of the same token. Two adjacent Akkadian symbol tokens
separated by a space (e.g. `𒈷𒅆 𒆠𒉡𒆠`, meant to read as two distinct
symbols) were incorrectly merged into one unreadable token. Fixed in
`src/reader.c` by requiring every glyph in the run so far to be
CP_ASH/CP_U/CP_SHAR2 before the space is treated as inter-group.

**Fix — Jupyter kernel error display**

JupyterLab renders only a raised condition's traceback list, not its
`evalue` separately, so the error message itself was easy to miss.
`render_error` (`modules/jupyter/interpreter.cpp`) now prepends the
error message as the first traceback line, matching the convention
IPython and other kernels use.

### 1.25.0 - 2026-09-22

**New — Jupyter kernel (`curry_jupyter`)**

A standalone Jupyter kernel built on xeus/xeus-zmq, gated behind
`-DBUILD_JUPYTER_KERNEL=ON`. Each cell's top-level forms run through
the same `compiler_compile()`/`vm_run()` path the REPL uses, not the
tree-walker; one persistent `GLOBAL_ENV`/VM lives for the whole kernel
process so definitions persist across cells. Includes inline image
display (`(jupyter-display-file path)` — PNG/JPEG/SVG as a Jupyter
`display_data` message) and real VM-level interrupt support (busy
cells can be interrupted via the control channel, not just killed —
`src/interrupt.c`, checked at `vm.c`'s dispatch loop). See
`docs/reference/jupyter-kernel.md`.

**Fix — race-free socket accept/ready timeouts (#237–#241)**

`tcp-accept`/`socket-accept`/`socket-ready?`/`ws-accept` gained a
proper, race-free timeout at the C level: rewritten around `poll()`
instead of `select()`/`FD_SET` (avoiding an `FD_SETSIZE` out-of-bounds
stack write), with a TOCTOU-free accept-with-timeout, correct behavior
on a zero timeout (previously never actually polled once), and EINTR
retries correctly gated on the deadline rather than looping unbounded.

**Fix — data race and hang in the parallel work-stealing pool (#243)**

The persistent thread pool backing `map`/`reduce`/`for-each/par` had a
genuine data race in its Chase-Lev work-stealing deque
(`src/workpool.c`): `pool_submit()` runs on whichever thread dispatches
work — the main thread or any actor thread — and pushes directly into
a worker thread's own deque, while that worker concurrently pops from
the same deque. Classic Chase-Lev assumes a single owner thread does
every push and pop; this pool didn't honor that, so a torn/lost push
could mean a chunk's completion signal never fired, hanging the
dispatcher forever with every worker idle. This was the real cause of
a recurring, hard-to-reproduce `websocket`/`websocket_server`/`ros`
test flake — unrelated to sockets or actors, reproducible any time a
parallel dispatch happened from an actor thread under scheduling
pressure. Found via `lldb` backtraces of a live hang plus a
ThreadSanitizer build looped under synthetic CPU load; fixed with a
per-deque mutex serializing push/pop/steal.

**Fix — Jupyter kernel crash on rendering a deep result or error (#246)**

Rendering a very deep (but non-circular) result or raised value in the
Jupyter kernel could hit `scm_write_shared`'s stack-overflow guard with
no `ExnHandler` installed, `abort()`-ing the entire kernel process
instead of raising a catchable condition. Fixed by wrapping both
render call sites in their own `SCM_PROTECT`, degrading to a clean
error message instead.

**Cleanup — deduplicated the accept/ready-timeout retry logic (#244)**

`socket-ready?` and `net_accept_with_timeout` each had their own
independent copy of the same absolute-deadline retry logic, which had
to be fixed by hand in both places during #241. Extracted into shared
`net_deadline_from_ms`/`net_remaining_poll_ms` helpers in
`network_internal.h`.

### 1.24.0 - 2026-09-13

**New — SRFI 61 (`cond`'s extended arrow clause)**

`cond` now accepts the extended `(generator guard => receiver)` clause
shape from SRFI 61: `generator` may return multiple values (via
`call-with-values` semantics, not just a single truthy/falsy test),
`guard` decides whether the clause fires, and `receiver` is applied to
the same values. Previously unimplementable as a library shim (#81):
`cond` is a hardcoded special form dispatched by symbol identity in
both the compiler and the tree-walker, not resolved through macro or
environment lookup, so a user- or library-level `define-syntax cond`
was silently ignored. Taught directly to `compile_cond`
(`src/compiler_classic.c`, desugaring to `call-with-values` + `apply`
+ a nested `cond` for the remaining clauses) and to the `S_COND` case
in `eval()` (`src/eval.c`, the tree-walked `define-library`-body path).

**Fix — `compile_cond` had no compile-time C-stack-depth guard**

Found via independent security review of the SRFI 61 work above (#229).
`SF_COND` is dispatched straight to `compile_cond`, bypassing `ir_emit`'s
own `check_c_stack_depth("compile")` call (added for #125) entirely, so
its recursion through nested `cond`/`if`/lambda forms had no depth
guard at all — and SRFI 61's desugaring made that recursion far cheaper
to trigger (one C-stack frame per clause in a single flat clause list,
no nested parens required). A `cond` with enough clauses could
previously exhaust the real C stack and crash the process instead of
raising a catchable condition. Fixed by adding the same guard
`ir_emit` and `eval()` already share.

### 1.23.8 - 2026-09-11

**Generational GC backend — corruption and deadlock fixes**

All of the following affect only the experimental, opt-in `--gc
generational` backend (never used by the default Boehm backend) and were
found via a sustained investigation into a cluster of related heap-
corruption and hang reports (#144, #215, #217, #220, #222, #223):

- `gc_nursery_refill()`'s fallback path (used whenever a minor collection
  isn't safe to run — e.g. the reader/compiler under `gc_inhibit_minor()`,
  or the tree-walker) allocated straight from Boehm without ever
  registering the object for future GC scanning, so a nursery pointer
  written into one of its fields afterward could silently dangle once
  that nursery region was reused (#217).
- Loading a precompiled `.scc` file's constant pool ran unprotected
  against a concurrent minor collection (#144), and separately allocated
  a `Chunk`'s bytecode buffer from nursery-eligible memory even though
  nothing scans/updates that field during evacuation — an actor could be
  executing bytecode straight out of a buffer the collector had already
  reset out from under it (#222).
- The write barrier recording a tenured-object-field write only
  recognized the *main* thread's nursery bounds, and, more fundamentally,
  object evacuation during a minor collection only recognized the
  *collecting* thread's own nursery — so a value written or received by
  one actor and still resident in *that actor's* nursery could be missed
  entirely by another thread's collection, corrupting fields like
  `TVar.value` under concurrent `tvar-write!` load (#215, #220). Fixed by
  having evacuation recognize any live thread's nursery, safe under the
  stop-the-world protocol already introduced in 1.23.7.
- An actor receiving a mailbox message could end up parked mid-safepoint
  while still holding its own mailbox's mutex, deadlocking against any
  other thread concurrently sending to it (#223).

**Fixed**

- `modules_define_library`/`modules_define_r6rs_library` held raw locals
  across GC-triggering calls (`vm_eval`, `scm_cons`) without protecting
  them from a moving collection — a real, independent hardening in the
  same area as the corruption fixes above, closed as part of the same
  investigation.

### 1.23.7 - 2026-09-09

**Security — unchecked-cast sweep**

A wrong-type argument to dozens of builtins and C-module primitives
across the codebase (`crypto`, `git`, `graphql`, `http`, `image`, `ldap`,
`mcp`, `mqtt`, `neo4j`, `network`/`srfi106`/`tls`, `piper`, `plplot`,
`posix`, `redis`, `regex`, `rpi`, `sqlite`, `storage`, `sync`, `vecdb`,
`qt6`, plus core `builtins.c`/`port.c`/`set.c`) previously wild-cast
instead of raising a Scheme error — reproducible SIGSEGVs via calls like
`(sqlite-open 42)`, `(redis-connect 42 6379)`, `(bytevector-length "x")`,
or `(string-contains 42 "x")`. Closed with a shared `checked_string`/
`checked_float`/`checked_fixnum`/`checked_symbol` wrapper set
(`include/curry_checked_args.h`) applied at every unchecked call site
found, plus targeted fixes: a forged image vector causing a real
out-of-bounds heap read/write (image module), and raw socket handles —
`(socket . bytevector-packed-fd)` — accepted with no shape or provenance
check at all. The socket-handle fix went further than shape-checking:
`network`/`srfi106` primitives now cross-check a process-wide fd registry
so a forged handle naming a real but foreign fd (stdin/stdout/stderr,
another module's fd, a recycled fd number) is rejected even when its
shape is well-formed.

**Concurrency — actor-shared state hardening**

curry actors are real OS threads with no global interpreter lock;
several long-standing shared structures turned out to be read or written
across actors with no synchronization at all, found via a systematic
review pass rather than a single incident:

- `GLOBAL_ENV`'s seqlock: lock-free readers could race the mutex-
  protected writer path at the level of individual plain-field reads
  (not just the version counter), a genuine data race by the letter of
  C11 even though the counter's own ordering was already sound. Also
  closed a matching gap where the moving-GC backend's own evacuation of
  a root environment's fields raced the same seqlock.
- The rule/algebra tables (`define-rule`, `define-algebra`), the module
  registry (`import`), the VM's per-`Chunk` global-lookup cache, and
  `curl_global_init` (shared across every actor using `http`/`graphql`/
  `storage`) all gained proper locking against concurrent actor access.
- The experimental, opt-in `--gc generational` backend's own object
  evacuation (never used by the default Boehm backend) had several of
  the same class of gap against actor-shared objects — closed for
  `EnvFrame`/`Module`, plus a throughput fix so the rule/algebra tables'
  GC scan no longer re-walks the entire accumulated table on every
  single minor collection from every actor (confirmed ~6x faster on a
  concurrent workload). Remaining generational-backend gaps for other
  object types are tracked separately and don't affect the default
  backend.

**Fixed**

- `websocket`/`websocket_server`/`ros` test suites bound a fixed port
  instead of an OS-assigned ephemeral one, causing CI port-contention
  flakiness (#110).
- A freshly-loaded C module could be registered twice if two actors
  raced to first-import it concurrently.

### 1.23.6 - 2026-09-03

**Fixed**

- `sx_simplify` (the core CAS simplification function, `src/symbolic.c`)
  had no memoization: every call re-walked and re-simplified its entire
  argument tree from scratch, even subexpressions a prior call had already
  fully simplified. Building an expression by repeatedly wrapping an
  existing value one level at a time (e.g. `(sin e)` called N times in a
  loop) cost O(depth²) instead of O(depth) — a genuine CPU-exhaustion risk
  for any service simplifying untrusted or incrementally-built symbolic
  expressions. Fixed with a generation-tagged cache on each expression
  node, invalidated whenever `define-rule`/`define-algebra`/`clear-rules!`
  or an `assume!`/`with-assumptions` change could alter what simplifying
  an operator or variable actually does.
- Curry's rule (`define-rule`/`define-ruleset`), algebra
  (`define-algebra`), and module (`import`) registries — all reachable
  concurrently from any actor, since actors are real OS threads with no
  global interpreter lock — were read and written with zero
  synchronization. Concurrent registrations could silently lose one
  another (a classic unsynchronized linked-list-prepend lost update), and
  a reader could observe a torn, partially-updated struct mid-write.
  All three now use a `pthread_rwlock_t` (single-writer/many-reader);
  hot-path readers snapshot what they need before invoking any
  user-supplied Scheme callback, since re-entering the locked code from
  inside such a callback (e.g. a rule's own action registering another
  rule) would otherwise self-deadlock. See
  [concurrency.md](docs/reference/concurrency.md#shared-global-state-and-actors)
  for what's now safe to do across actors and the current caveats
  (global, not per-operator, cache invalidation; the experimental
  `--gc generational` backend has separately-tracked correctness gaps
  unrelated to this fix).

### 1.23.5 - 2026-09-01

**New — `(scheme case-lambda)`**

R7RS `case-lambda` is now a real library (`lib/curry/modules/scheme/case-lambda.sld`,
the portable syntax-rules reference implementation), not the phantom
`GLOBAL_ENV` alias it used to be — `(import (scheme case-lambda))` previously
succeeded silently while providing nothing at all, since `case-lambda` was
mistakenly listed in `modules.c`'s "alias `GLOBAL_ENV`" table alongside the
real `(scheme base)`/`(scheme write)`/etc. libraries even though no such
binding ever existed. Building it surfaced and fixed two independent,
previously-undiscovered engine bugs rather than just working around them:

- `syntax-rules` mis-bound pattern variables under nested ellipsis
  (`(a b ...) ...`) — a lookup only checked the outer scope's bindings, never
  falling back to the per-iteration scope a nested ellipsis actually needs.
  Fixed in both the match and expand sides of `src/syntax_rules.c`; hardened
  post-review against malformed macro uses that could otherwise SIGSEGV the
  compiler instead of just producing wrong output.
- `syntax-rules` never renamed template-introduced identifiers on collision
  with a user identifier of the same name (a distinct hygiene gap from the
  above, also found during this work) — worked around in `case-lambda.sld`
  with deliberately-unusual internal names (`%cl-args`/`%cl-len`) rather than
  fixed at the engine level, since a full hygienic-renaming pass is a much
  larger undertaking than this module needed.

**New — `apply` is genuinely tail-called (`OP_TAIL_APPLY`)**

`(apply f args)` in tail position previously always grew the C/VM call stack
regardless of source-level tail position, since `compiler_classic.c` only
ever emitted the non-tail `OP_APPLY`. A new `OP_TAIL_APPLY` opcode gives
`apply` the same frame-reuse tail-call treatment every other tail call
already gets — the canonical self-recursive accumulator idiom (including
`case-lambda`'s own dispatch, which is itself apply-based) now loops
indefinitely instead of stack-overflowing. Independent review found two
critical SIGSEGVs in the first cut — `(apply f)` with no trailing list
argument produced a negative arg count fed straight into `memmove`, and an
unbounded applied list had no stack-bounds check before being copied into
the frame — both fixed with the same `vm_check_arity`/stack-bounds guards
`OP_TAIL_CALL` already had, before any memory is touched.

**Fixed**

- `_Thread_local` (a C11 keyword, not C++) broke the LLVM backend build
  under GCC's C++ frontend — reproduced building for Raspberry Pi with
  `-DBUILD_LLVM=ON`. A new `CURRY_THREAD_LOCAL` macro (`src/value.h`)
  resolves to `thread_local` under `__cplusplus`, `_Thread_local`
  otherwise; applied across all 47 affected files.
- LLVM codegen (`src/llvm/codegen.cpp`) called `getTerminator()` — which
  *asserts* the block is already terminated rather than querying it — to
  ask whether a basic block needed a terminator, crashing the JIT compiler
  on newer LLVM. Uses the actual assertion-free `hasTerminator()` query now.
- `scc.c`'s bytecode-chunk deserializer trusted a `.scc` file's own
  `upval_count` field unbounded, an unvalidated size feeding directly into
  later allocation/copy logic. Now rejected outside `[0, 256]` before use.
- The reader's `read_list` accepted a bare `.` as a list's first element
  (`(. x)`) instead of rejecting it as R7RS requires — dot-awareness had
  previously only been implemented in the sibling `read_list_tail` function,
  never in `read_list`'s own head-element read.

**CI**

`websocket`/`websocket_server`/`ros` bounded to a 60s ctest timeout after a
genuine (twice-reproduced) ~28-minute silent hang under `macos-latest,
Release` parallel load, most likely port contention among these tests'
fixed listen ports. Root cause tracked as a separate open issue rather than
further investigated here.

### 1.23.4 - 2026-08-31

**New — introspection tools: `disassemble`/`,asm`, `macroexpand`/`,expand`, `type-of`, `list-actors`/`,actors`**

`(disassemble proc)`/`,asm <name>` exposes `chunk.c`'s pre-existing
internal bytecode disassembler (previously stderr-only, used by an
internal codegen-comparison tool) as a Scheme builtin and REPL
command. `(macro? sym)`/`(macroexpand-1 form)`/`(macroexpand
form)`/`,expand <expr>` give GLOBAL_ENV-scoped macro introspection —
motivated directly by this project's own recurring debugging pain
tracing `syntax-rules` expansions by hand across SRFI shim files.
`(type-of x)` maps a value's runtime type to a symbol. `(list-actors)`/
`,actors` lists live-or-just-exited actors via a new fixed-capacity
global registry.

Found and fixed four real bugs along the way, three of them by two
rounds of independent review: `chunk.c`'s disassembler never skipped
`OP_CLOSURE`'s variable-length upvalue-table bytes, desyncing every
later instruction in the chunk for any closure with at least one
upvalue; `actor_registry_add` ran *after* `pthread_create` returned,
letting a fast-exiting actor's own deregistration race ahead of its
own registration and permanently strand a dead entry (confirmed
368/500 short-lived actors leaked under the old ordering, 0 after the
fix); `macroexpand` hung forever on a self-referential macro, since
each expansion step conses a fresh list and its fixpoint check could
never detect the loop (fixed with a 1000-step cap that raises
instead); and `,expand`/`,asm` (plus the pre-existing `,break`/
`,unbreak`/`,debug`, which had the same inherited gap) had no
exception handler around reading their own argument, so a malformed
s-expression could kill the whole REPL process. A related, genuinely
pre-existing gap — `scc.c`'s chunk deserializer doesn't validate
`upval_count` before the VM and disassembler both trust it — was
filed as its own issue rather than folded into this work, since it's a
different area of the codebase (`.scc` deserialization) with its own
scope.

**New — `(curry websocket)` gains a server role; `(curry ros)` rosbridge client**

`ws-listen`/`ws-accept` alongside the existing `ws-connect` client,
tested against independent hand-rolled peer implementations in both
directions rather than only against curry's own encoder/decoder.
Independent review found and fixed two real security gaps: an
unbounded header-line/count growth vector that could drive `ws-accept`
into unbounded memory growth on a malicious or broken client (fixed
with an 8KB-per-line, 100-line cap), and a missing enforcement of RFC
6455 §5.1's masking-direction rule (a client frame MUST be masked, a
server frame MUST NOT be — previously tolerated either way instead of
rejected). `(curry ros)` is a rosbridge v2.0 JSON-protocol client for
ROS integration; two bugs fixed post-review: a spurious-wakeup bug in
`ros-call-service`'s wait loop that could silently drop a real response
arriving moments after a single non-done wakeup, and no wakeup at all
for blocked callers when the underlying connection drops.

**New — SRFI 41 (Streams)**

Full R7RS-style lazy streams (~43 bindings) built on curry's native
`delay-force`/`make-promise`, including the genuine iterative (non-
stack-growing) chain flattening `delay-force` already provided —
verified with a dedicated 100,000-element stream-traversal stack-safety
test.

**New — SRFI 141 (Integer Division Operators)**

`ceiling/`, `round/`, `euclidean/`, and `balanced/` division-operator
families. Testing surfaced a real tie-direction bug in
`balanced-quotient` for negative divisors, fixed and covered by an
all-sign-combination regression test.

**New — SRFI 9, 31, 45, 95, 78, 212**

Six smaller SRFIs landed as thin shims over existing primitives:
records (9), the `rec` recursive-binding macro (31), `lazy`/`eager`
over core `delay-force` (45), sorting/merging (95, over SRFI 132),
lightweight testing's `check` macro (78), and `define-alias` (212).

**Refactor — SRFI shim files renamed `.scm` → `.sld`**

All 89 loose bare-numbered/dashed SRFI shim files renamed to the `.sld`
(Scheme Library Definition) extension — the standard R7RS-ecosystem
convention for a pure re-export manifest, distinct from an
implementation file. `modules.c`'s resolver already tried `.sld`
before `.scm` with zero code changes needed; the Homebrew formula's
install rule needed a matching `PATTERN "*.sld"` addition, a real
packaging gap this rename surfaced.

**Fix — `floor-quotient`/`floor-remainder`/`floor/` silently accepted non-integer arguments**

Unlike `quotient`/`remainder`/`truncate-quotient`/`truncate-remainder`
(which correctly validate their arguments), the floor family had no
type check at all, silently returning wrong-but-plausible results for
rationals or flonums instead of raising. Fixed with the same exact-
integer validation the other families already use, with correct
per-procedure error naming even where `floor-remainder`/`floor/`
delegate internally to `floor-quotient`.

**Docs — core hash tables documented, including a real ref-thunk gotcha**

`docs/reference/language.md` gained a full "Hash tables" section: core
`hash-table-ref`'s plain-value (not thunk) third-argument semantics —
easy to get wrong coming from SRFI-69/125's own `hash-table-ref`, which
does take a thunk — plus a corrected description of `make-hash-table`'s
optional argument (a raw mode integer, not a comparator object, unlike
SRFI-125's version of the same name).

### 1.23.3 - 2026-08-28

**New — `(curry gillespie)`: stochastic simulation of cell biochemistry**

The Gillespie stochastic simulation algorithm (SSA): a set of chemical
species undergoing reactions modeled as a continuous-time Markov
chain, rather than a system of smooth ODEs — the point being that real
gene expression is noisy at low molecule counts (a handful of mRNA
copies, not a continuous concentration), and this simulates the
individual random reaction events directly instead of averaging them
away. Environment sensitivity (temperature, pH, nutrients) is never a
special feature of the engine itself — a reaction's propensity is
just an ordinary procedure of `(species environment)`, so composable
rate-law combinators (`mass-action`, `arrhenius`, `michaelis-menten`,
`hill`, glued together with `rate*`) are the entire mechanism.
Multi-cell simulation isn't a separate API either: spawn one curry
actor per cell, each running its own `gillespie-step!` loop. Two
rounds of independent review plus direct manual runtime testing found
five real bugs before this landed, including one that drove a species
count to -970 instead of stopping at zero and another that could
silently freeze an otherwise-live cell with a NaN propensity. See
docs/reference/module-gillespie.md and docs/guides/gillespie-cells.md.

**Fix — SRFI-27's `random-source-pseudo-randomize!` never actually did anything deterministic; plus a real cross-thread data race in the shared RNG state**

`random-source-pseudo-randomize!` (SRFI-27's deterministic reseed,
taking two integer seed arguments) was bound to the exact same
primitive as `random-source-randomize!` (reseed unpredictably from
`/dev/urandom`) — it silently ignored its seed arguments, so every
value it claimed to make reproducible was actually still random.
Separately, `random-source->random-integer` was bound to the same
primitive as `random-source->random-real`, returning a zero-argument
real-number generator instead of a one-argument integer generator.
Both found while adding deterministic-seed test coverage for the
Gillespie module above. While in there: the RNG state (`rng_s`) was a
bare global with zero synchronization despite curry having real
OS-thread actors that can call `random-real`/`random-integer`
concurrently — a genuine data race, not hypothetical, given Gillespie's
own multi-cell design is exactly "each cell is an actor drawing its
own random waiting times." Every access now goes through a mutex.

**New — SRFI-27 `random-source-state-ref`/`random-source-state-set!`**

Captures and restores the RNG's raw internal state as a 4-element list
of exact integers (one per xoshiro256+ state word), letting a caller
snapshot the generator and replay an identical draw sequence later.

**New — closed 20 silent gaps across six SRFI compatibility libraries**

A full audit comparing all 39 implemented SRFIs against their official
specifications (rather than against curry's own documentation, which
can go stale) found real, previously undocumented gaps. Closed:
SRFI-170 (`owner/unchanged`, `group/unchanged`, `user-info:parsed-full-name`),
SRFI-125/126 (`hash-table-mutable?`, `hash-table=?`, `hash-table-find`,
`hash-table-pop!`, `hash-table-xor!`), SRFI-128 (`make-eq-comparator`/
`make-eqv-comparator`/`make-equal-comparator`, the standalone hash
procedures, `hash-bound`, `hash-salt`, `comparator-if<=>`), SRFI-227
(`opt*-lambda`, `define-optionals`, `define-optionals*`), SRFI-1
(`car+cdr`, `pair-fold`, `pair-fold-right`, `map-in-order`, `filter!`,
`remove!`, `partition!`, `length+`, `except-last-pair`,
`except-last-pair!`, `lset-diff+intersection`,
`lset-diff+intersection!`), and SRFI-133 (`vector-reverse-copy`,
`vector-append-subvectors`, `vector-map!`, `vector-cumulate`,
`vector-skip`, `vector-skip-right`, `vector-partition`,
`reverse-vector->list`, `reverse-list->vector`, `vector-unfold!`,
`vector-unfold-right!`). Also found and fixed along the way: every one
of these fixes had initially only been applied to each SRFI's
numeric-named shim (e.g. `170.scm`), not its legacy dashed-name
sibling (`srfi-170.scm`) — the two are separate `define-library` forms
with independent export lists, so `(import (srfi srfi-170))` raised
unbound-variable on a call that worked fine via `(import (srfi 170))`.
All four affected dashed-name shims are fixed, with dedicated
regression coverage. The remaining gaps found by the same audit
(SRFI-113 sets/bags, SRFI-132/158/160/194, and SRFI-18's threading
introspection surface) are tracked for a future release.

**Docs — README.md split into README.md + FEATURES.md**

The feature-tour material (extended numeric tower, CAS, parallel
map/reduce, modules, SRFI compatibility, LLM/AI integration, the LLVM
JIT backend, C FFI, the garbage collector, Akkadian error messages)
moved to a new, more expansive FEATURES.md; README.md keeps the
project overview, the AI-assisted-development disclosure, installation/
building, and the changelog pointer.

### 1.23.2 - 2026-08-27

**Fix — the `espeak-ng` TTS backend's `#:voice` never actually worked, for any voice, on any language**

`espeak-tts-voices` built its `(name . locale)` pairs as `(VoiceName .
Language)` — e.g. `("English_(America)" . "en-us")` — and `name` is
what `(curry tts)`'s own contract requires as a valid `#:voice` value,
passed straight through to `espeak-ng -v`. Real `espeak-ng` only
accepts the Language column there; passing the VoiceName column fails
with "the specified espeak-ng voice does not exist." This meant
`#:voice` had never actually worked for any value taken from the
backend's own `tts-voices` output, for any language, since the file
was written — only ever manually verified with `#:voice` left unset.
Found while checking whether Irish (Gaeilge) TTS is possible through
curry (it is: `espeak-ng` genuinely bundles an Irish voice); fixed by
using the Language column for both fields of the pair.

**Fix — an uncaught `(curry conditions)` object printed as a bare `#<object 46>` at the top level**

`print_scheme_error`'s top-level error reporter only special-cased
R7RS `ErrorObj` (`T_ERROR`), not the separate CL-style `Condition`
record (`T_CONDITION`) `condition-error` raises — and the generic
value writer had no print case for `T_CONDITION` either, so the
fallback rendered the bare object-tag number with no indication of
what actually failed. Found via real end-to-end TTS/Piper testing:
`(current-tts-backend 'piper) (tts-speak "...")` with no voice
directory configured raises exactly this kind of condition. Both the
error reporter and the generic writer now handle `T_CONDITION`
properly.

**New — `libpiper` packaged as a real Homebrew formula**

Replaces the previous `--with-piper` workaround (v1.23.1, staging
files out of `/usr/local` at build time) with a proper dependency:
`Formula/libpiper.rb` builds libpiper1-gpl's `libpiper` subdirectory
(which needs network access during install — it clones `espeak-ng`
and downloads a prebuilt `onnxruntime` release itself) and fixes up
both dylibs' install names afterward. Both `libpiper.dylib` and
onnxruntime's dylib ship with an `@rpath`-relative `LC_ID_DYLIB`,
unlike every other Homebrew-packaged dependency curry links against —
without fixing this, `dlopen()`-ing `piper.so` failed at runtime with
"no LC_RPATH's found," confirmed by hitting exactly that failure twice
during development (once for libpiper's own id, again for its internal
reference to onnxruntime). `curry.rb` now just `depends_on "libpiper"
if build.with? "piper"`.

**Fix — the `libpiper` espeak-ng-data autodetection didn't check the new formula's own install location**

`piper-create`'s espeak-data-path autodetection predates
`Formula/libpiper.rb`; on a machine with only that formula installed
(no separate `espeak-ng`), the lookup fell through to `#f` and
`piper-create` fell back to a stale build-tmp path baked into
`libpiper.dylib` at its own build time. Found by testing piper support
manually end to end rather than just checking `piper-version`.

### 1.23.1 - 2026-08-26

**New — Homebrew `--with-piper` formula option**

Since `libpiper` had no Homebrew formula of its own yet (see v1.23.2
above, which replaced this), the option searched `/usr/local` for a
manually-built `libpiper`/`onnxruntime` install and staged the files
into a build-local directory to work around Homebrew's build sandbox
stripping `-I`/`-L` flags under `/usr/local` on this machine's
non-`/usr/local` Homebrew prefix.

### 1.23.0 - 2026-08-26

**New — compiler Tiers 2.3 through 2.6: a local inliner, wrapper elision, wider open-coding, and an interleaved-lowering session API**

A local (cp0-style) inliner for known, non-escaping lambdas, extended
to `let`/`let*`-bound call sites; compiler-synthesized wrapper closures
elided at their call sites once no longer needed; open-coding (direct
bytecode instead of a generic call) widened to `car`/`cdr`/`cons`/
`pair?`/`null?` and the arithmetic/comparison operators; and a new
interleaved-lowering session API for Tier 2.6's IR pipeline work.
Landed as a sequence of small, independently reviewed steps rather
than one large change; several rounds of independent review found and
fixed real miscompilation bugs along the way, including a parameter-
shadowing bug in the inliner, a let/let*-bound sibling-name
miscompilation, a dotted-tail gap in the closedness check, and more
than one pending-slot/`MAX_LOCALS` bookkeeping gap (`with-exception-
handler`, `apply`/`values`/`call-with-values`, named-let splicing).

**Refactor — `compiler.c` split into five files along IR pipeline boundaries**

`compiler.c`, `ir_lower.c`, `ir_emit.c`, `compiler_ir_checks.c`, and
`compiler_classic.c` — a pure reorganization along the compile →
lower → emit pipeline stages the Tier 2.x work above established, no
behavior change.

**Fix — `call/cc` leaked the GC shadow stack, `gc_inhibit_count`, and JIT call depth**

An escape continuation invoked more than once, or invoked after its
dynamic extent had already unwound, could leave curry's GC shadow
stack, its GC-inhibit reference count, and the JIT's own call-depth
counter permanently offset from reality — each a slow, cumulative
corruption rather than an immediate crash.

**New — SRFI 106 (Basic Socket Interface)**

A thin compatibility layer over curry's existing, richer networking
API (`tcp-connect`/`tcp-listen`/`udp-socket`/TLS/non-blocking mode,
already a strict superset of SRFI 106's blocking-only, TCP/UDP-only,
no-TLS scope), for portable code written against the standard
interface. The shutdown-method flag category needed real design
attention: real POSIX `SHUT_RD`/`SHUT_WR`/`SHUT_RDWR` are `0`/`1`/`2`
on every platform checked — not independent bits — so combining them
the way the address-info/message-type flags combine their own
genuinely-independent bits would have silently produced the wrong
value; fixed with a clean, always-combinable `1`/`2`/`3` encoding
translated to the real platform constant inside `socket-shutdown`'s
own implementation. Independent review found and fixed three real
bugs: a leaked `dup()`'d file descriptor when `fdopen` failed inside
`socket-input-port`/`socket-output-port` (the same pre-existing gap
also found and patched in `tcp-connect`/`tcp-accept` for consistency),
a 16-byte port-number buffer sized for a 32-bit range instead of
curry's actual ~61-bit fixnum range, and a missing Windows include.

**Test — real behavioral coverage for `(srfi s215 log)`**

SRFI 215 (Central Log Exchange) was implemented but only smoke-tested
("`send-log` is bound"). New coverage: message shape, severity
constants, `current-log-fields` merging, value-conversion rules, error
paths, and the pre-install buffering/replay mechanism. Independent
review found one test-quality bug (an order-claiming check using
order-independent `assq` lookups) — fixed and verified it now actually
catches an ordering regression by temporarily breaking the
implementation, confirming the test fails, then restoring it.

**New — Piper neural TTS backend**

`(curry piper)`, a real C module wrapping `libpiper`'s streaming
synthesis API directly (rather than forcing the "deep struct
traversal" case through the generic FFI layer), registered into
`(curry tts)` as the `'piper` backend. Unlike the other two backends
(plain `say`/`espeak-ng` subprocess spawning), this does native
direct-to-speaker audio output — CoreAudio's `AudioQueue` on macOS,
ALSA on Linux — streaming synthesized chunks as they're produced, no
temp file, no external player process. Found and fixed via the
project's first real runtime test of the module (as opposed to just
compiling it): a data-loss bug, an exit-time crash, and a
use-after-free. Not compiled in by default (`-DBUILD_MODULE_PIPER=ON`,
`libpiper` has no system package yet); see v1.23.1/v1.23.2 above for
how the build story evolved, and docs/guides/tts-piper.md for the full
walkthrough.

### 1.22.1 - 2026-08-22

**Fix — `--with-qt6` silently failed to find Qt6 on Apple Silicon Homebrew**

`brew --prefix qt@6` resolves to Homebrew's umbrella `qt` formula,
whose `lib/cmake/Qt6/` doesn't actually contain `Qt6Config.cmake` —
only its `qtbase` dependency ships it — so `find_package(Qt6 ...)`
silently missed and the module was skipped with just a `WARNING`, easy
to not notice. `CMakeLists.txt` now falls back to `brew --prefix
qtbase` on macOS when the initial lookup misses; `Formula/curry.rb`
had the identical bug in Ruby form (`--with-qt6` failed to configure
at all) and needed the same fix, plus getting the prefix ordering
right (`qtbase` must precede `qt@6` on `CMAKE_PREFIX_PATH`, or CMake
resolves the `Qt6CoreTools` sub-config from the broken umbrella tree
instead). Once found, the qt6 module also now bakes in Homebrew's Qt
plugin directory on macOS, so `(import (curry qt6))` no longer aborts
with "Could not find the Qt platform plugin cocoa."

### 1.22.0 - 2026-08-21

**New — compiler now has a real IR pipeline, live in production for the first time**

`compile()` previously translated Scheme source straight to bytecode in
one pass, form by form, with no intermediate representation to optimize
over. It now lowers `if`/`begin`/`set!`/`and`/`or`/`define`/`lambda`/
`let`/`let*`/`letrec`/`letrec*`/named-`let`/ordinary calls to a small
tree IR first (`ir_lower`), runs a cheap optimization pass over it
(`ir_optimize`), then emits bytecode from the (possibly rewritten) tree
(`ir_emit`) — for every Scheme program curry compiles, not just as an
internal experiment. Two optimizations ship with this: dead-branch
elimination (`(if <literal> then else)` compiles to just the taken
branch, discarding the other branch's bytecode entirely) and boolean
short-circuit simplification (`and`/`or` drop provably-dead or
provably-inert literal operands). Everything else still compiles
byte-for-byte identically to before — verified by a differential
self-check comparing the IR path against the original direct-compile
path on every routed form, run continuously through this and the six
preceding preparatory landings.

**Fix — `force` didn't fully flatten `delay-force` chains 3+ levels deep**

A chain of `delay-force` indirections (`p1` resolving to `p2` resolving
to `p3` resolving to a value) only had its first link unwrapped; `force`
returned `p3` itself — an unforced promise object — instead of chasing
through to the final value. This is the pattern R7RS's own recursive
stream-filter idiom depends on chaining arbitrarily deep. `force` now
loops until it reaches a real value or an already-forced promise,
correctly handling chains that mix `delay` and `delay-force`, and
self-referential promises that memoize themselves mid-force.

### 1.21.0 - 2026-08-15

**Fix — `write`/`display` no longer hang forever on circular structure**

`write`/`display` used a naive recursive writer with zero cycle
tracking; a self-referential pair or vector hung the process forever.
curry already had a correct two-pass cycle-safe algorithm backing
`write-shared` (`ws_count_refs`/`ws_write` in `src/port.c`) — `write`/
`display` now route through the same machinery instead of a new
implementation. `write-simple` keeps the original naive path, matching
its R7RS license to loop on cycles. Also fixed: the internal call
sites that still called the raw writer directly (REPL result echo,
uncaught-exception printers, `(error ...)` with a non-string message,
actor-crash reporting, the trace facility) could hang even without an
explicit `write`/`display` call.

**Fix — `(string->number "")` returned `0`, not `#f`; `utf8->string` never validated its input**

`parse_number`'s fixnum fast path couldn't distinguish "parsed the
digit 0" from "parsed nothing at all" (`strtol("")` returns 0 without
touching `errno`) — an empty string, or an empty numerator/denominator/
real/imaginary component reached via the parser's own recursive calls,
silently became `0` instead of `#f`. `utf8->string` did a raw byte
copy with zero validation; it now rejects truncated sequences, stray
continuation bytes, overlong encodings, encoded UTF-16 surrogate
halves, and out-of-range lead bytes, raising instead of producing a
String with garbled content.

**New — R7RS `string->vector`/`vector->string`**

Neither existed at all; `(srfi 279)`'s own `inspect.scm` had a local
`list->vector`/`list->string`-composed workaround noting the gap.

**New — R7RS `delay`/`delay-force` now work in compiled code, not just the tree-walker**

Found while auditing compiler/tree-walker parity: `eval.c` has always
special-cased `delay`/`delay-force`, but `compiler.c` never learned to
— `(define x (delay ...))` at the top level (which compiles, unlike
`define-library` bodies) has apparently always raised
`unbound-variable`. New compiler codegen builds the same `Promise`
shape the tree-walker already does.

**Fix — non-tail recursion inside a `define-library` body could crash the whole process**

`define-library` bodies are tree-walked (`modules.c` calls `eval()`
directly, not the compiled VM path top-level script/REPL code uses),
and the tree-walker had no stack-depth guard at all — unlike the
bytecode VM's own catchable, explicit frame-count guard. Deep non-tail
recursion just exhausted the real OS stack and segfaulted. `eval()`
now carries its own guard, raising a catchable `stack-overflow`
condition instead. The first version used a fixed byte budget assuming
an ~8MB thread stack everywhere; independent security review found
curry's own parallel `map`/`reduce`/`for-each/par` worker pool spawned
threads with the platform default stack size (512KB on macOS) — the
fixed threshold never fired there and the process still crashed. Fixed
by querying each thread's real stack size instead of assuming one, and
by giving worker-pool threads an explicit 8MB stack matching the
existing actor-thread convention.

**Perf — `(srfi 279)` `inspect-properties` up to ~10x faster on large sequences**

The dominant cost turned out to be an interpreted Scheme loop building
the `(index element)` alist for every pair/string/vector/bytevector/
typed-vector property set — measured at over 90% of total time on a
2M-element vector, consistent with this codebase's own documented
"`define-library` hot loops run slower than top-level code"
characteristic. Moved to a small C primitive (`%indexed-pairs`) doing
the same walk natively. A 2M-element vector's `inspect-properties`
call dropped from ~4.8s to ~0.44s; the doc's original 50M-element,
45x-slower measurement is now roughly 5x. (Also found and fixed by the
same review pass: the new primitive's own length-counting loop had no
cycle detection and could hang forever on a circular list, reachable
directly from ordinary Scheme via `set-cdr!` — fixed with the same
tortoise-and-hare pattern `length` already uses.)

**New — SRFI-253 (Data Type-Checking)**

`check-arg`, `values-checked`, `check-case`, `lambda-checked`,
`case-lambda-checked`, `define-checked`, `define-record-type-checked`
— any of curry's extended numeric-tower/object predicates work as
checkers with no special support needed. `bignum?`/`multivector?` were
genuinely missing from curry's core before this and were added
alongside it. A follow-up review found the original
`case-lambda-checked` macro expansion was exponential in clause count
(an 8-clause form took over 2 minutes to compile) — fixed by
thunk-wrapping the "try next clause" continuation instead of splicing
the whole recursive dispatch tree at every branch.

**New — SRFI-1 (List Library) completed; a real `fold` argument-order bug fixed**

Closed the remaining gap in curry's list-library coverage, plus a
genuine pre-existing bug in `fold`'s argument order to the combining
procedure. A follow-up found `cons*`/`take`/`take-while`/`unfold`'s
naive non-tail recursion could SIGSEGV inside a `define-library` body
(the same tree-walker stack-guard gap fixed above, worked around
locally at the time) and that `list*` had been dropped from the
export list.

**New — SRFI-4 (Homogeneous Numeric Vectors) and extended SRFI-160 uniform-vector operations**

Core typed vectors (`u8vector` through `s64vector`) plus a `(srfi 4)`
wrapper, and `map`/`fold`/`filter`/comparator/generator support across
all 9 typed-vector kinds.

**Extended — `(srfi 279)` In(tro)spection Protocol**

Closed several gaps since 1.20.0: char-sets, universal `id`/`size`/
`type` properties, `symbol-value`, `char-name`, hash-table
equivalence-/hash-function/weak?/mutable? properties; port
introspection (`port-open?`/`-direction`/`-type`/`-line`/`-position`/
`-file-descriptor`, backed by new primitives); procedure introspection
(`procedure-name`/`-arity`/`-arglist`/`-file`/`-line`/`-lambda`/
`-closure`); numeric-vector properties; and the four "record-related
procedures" the SRFI itself wants (`rtd-accessors`/`-mutators`/
`-predicate`/`-constructor` — the actual closures `define-record-type`
generates, not just their names), which needed extending `RecordType`
and both `define-record-type` codegen paths. Two independent review
rounds along the way found and fixed a real type-dispatch ordering bug
(SRFI-113 bags are hash tables under the hood, so `bag?` must be
checked before the generic `hash-table?` branch) and a doc/code
mismatch.

**Fix — intermittent `lsp` test failures on CI**

Root cause was `test_lsp.sh`'s own assertion helper forking a
`printf | grep` pipeline for every check; under process/fork pressure
(a loaded CI runner) that pipeline could fail to spawn or return a
misleading exit status unrelated to the actual content being checked
— confirmed by reproducing it locally under artificial load and
finding the "missing" content was actually present when the same log
was grepped directly afterward. Replaced with bash's builtin substring
test, which needs no process creation at all.

**Fix — Akkadian reference documented the wrong glyph for `map`**

The cuneiform glyph documented for `map` was actually bound to
`number->string`; following the docs for `map` silently ran the wrong
procedure. Corrected, and the missing `number->string` row added so
the collision would have been visible in the doc's own tables.

### 1.20.0 - 2026-08-14

**New — `(curry tts)`: cross-backend text-to-speech**

`tts-speak`/`tts-save`/`tts-speak-async` over two backends: `'macos-say`
(the system `say` command) and `'espeak-ng` (Linux, `espeak-ng` or
`espeak`) — both plain command-line tools run through `(curry
posix)`'s `posix_spawn`-backed `process-run`/`process-start`, so text,
voice names, and paths pass through as literal argv data with no
shell-injection surface. `current-tts-backend`/`-voice`/`-rate`/
`-language` are real parameter objects (the same idiom as
`current-number-notation`); `current-tts-language` resolves to a
concrete voice by locale prefix against the active backend's own
`tts-voices` listing, since neither backend takes a locale directly.
`tts-backend-available?` fixed to return `#f` for an unrecognized
backend symbol instead of raising. See docs/reference/module-tts.md.

**New — R7RS `cond-expand` and `(features)`**

`cond-expand` was a pre-interned symbol that was never actually
dispatched — a real R7RS 4.2.9 gap. Now a genuine special form
(feature identifiers, `and`/`or`/`not`, `(library <name>)`, `else`),
resolved at three call sites: the tree-walker, the VM compiler
(resolved once at compile time), and `define-library` declaration
position — the motivating case, since SRFI-279's own reference
implementation dispatches chibi/kawa/guile/else exactly this way.
`(features)` is the new matching R7RS 6.13.3 builtin.

**New — SRFI-279 (In(tro)spection Protocol)**

`inspect-properties`/`inspect-describe`, written directly against
curry's own primitives rather than porting the SRFI's reference
implementation (which depends on SRFI 14/26/160/253, none of which
curry had at the time). Covers objects, numbers, booleans, pairs,
symbols, characters, strings, vectors, bytevectors, error-objects,
hash-tables, boxes, sets/bags, and records — plus four new primitives
(`record?`/`record-type?`/`record-rtd`/`record-type-name`/
`record-type-field-names`) giving curry generic record introspection
for the first time, not just the type-specific accessors
`define-record-type` hands out. Two independent review rounds found
and fixed a real type-dispatch ordering bug (SRFI-113 bags are hash
tables under the hood, so `bag?` must be checked before the generic
`hash-table?` branch) and a doc/code mismatch (`utf8->string` was
documented as validating its input; it doesn't). See
docs/reference/srfi/s279.md.

**New — `(load ...)`/`(include ...)` resolve relative paths against the loading file's own directory, not the process's cwd**

Found while porting SRFI-279 upstream: a library whose own directory
wasn't the process's cwd could never portably `(include "sibling.scm")`.
A new directory-context stack is pushed/released around every path
that reads Scheme source from a file. Three rounds of review found and
fixed real bugs along the way: an exception mid-load left stale stack
state that corrupted a later, unrelated load (fixed via a mark/release
scheme instead of push/pop pairing); the stack being a plain static
was a genuine cross-thread data race confirmed via ThreadSanitizer (a
real use-after-free, not just a lost update) — fixed by making it
`_Thread_local`, which then meant a freshly-spawned actor started with
an empty stack instead of inheriting its spawning thread's directory
context (fixed with an explicit snapshot/adopt handoff in `actor_spawn`/
`actor_thread`).

**New — Partial hygiene for `syntax-rules`; `(srfi 26)` (`cut`/`cute`)**

curry's `syntax-rules` was fully unhygienic — a template-introduced
identifier was always emitted unchanged, resolved at the macro's use
site. This broke porting SRFI-26's reference `cut`/`cute` (a recursive
macro that accumulates a fresh identifier across expansions): every
recursive step's introduced identifier collapsed into the same literal
symbol. Now, after a pattern match, every template-introduced symbol
that isn't already a real reference gets one fresh gensym for that
expansion. Two independent review rounds found real concurrency bugs
along the way: `let`/`letrec-syntax` self-recursion broke in compiled
code (those macro names live only in the compiler's own per-call
table, a second thread-local was needed), and the gensym counter
itself was an unsynchronized plain `static long`, a genuine cross-thread
race under curry's real-OS-thread actors (fixed with `_Atomic long`).
`lib/curry/modules/srfi/s26/cut.scm` is the reference implementation
verbatim.

**New — SRFI-14 (Character-Set Library)** — construction, iteration, set
algebra, comparisons, and the standard predefined sets, backed by a
sorted-range representation over curry's full Unicode codepoint space.

**New — Symbolic inequalities** (`<`, `<=`, `>`, `>=`) in the CAS.

**Fix — NaN formatting normalized to a literal `"nan"` everywhere.**
`%g`-based formatting faithfully printed a NaN's own sign bit, but
IEEE 754 doesn't specify what sign a computation like `0.0/0.0`
produces, so the same source expression could print `"nan"` on one
platform and `"-nan"` on another — confirmed via a CI-only failure on
Linux for a value neither platform's C code actually chooses the sign
of. curry's display convention doesn't distinguish signed NaNs (unlike
`+inf`/`-inf`, where the sign is IEEE-754-unambiguous and meaningful).

**Fix — `src/features.h` renamed to `src/curry_features.h`.** It
shadowed glibc's own `<features.h>` (transitively included by nearly
everything, including Boehm GC's headers), breaking the Ubuntu build
via a header-search-order collision never surfaced on macOS/BSD libc,
which has no header by this name.

**Docs** — CONTRIBUTING.md and issue templates added; an unresolved
git-merge conflict marker left in LICENSE fixed.

### 1.19.0 - 2026-08-11

**New — `(curry mariadb)`/`(curry postgres)`: type coercion, structured errors, streaming, TLS, LISTEN/NOTIFY, COPY**

Column values now coerce to native Scheme types automatically (mariadb:
fixed a real BLOB-corruption bug found while doing this; postgres:
coerced by OID) instead of every column coming back as a string. Both
backends now raise structured `mariadb-error`/`postgres-error`
conditions carrying SQLSTATE/errno instead of a bare error string.
`sql-query-stream`/`sql-with-stream` (plus each backend's own native
streaming mechanism — postgres also gets a native async
single-row-mode variant) let a caller process large result sets
without materializing them all in memory first. `(curry mariadb)`
gains TLS config keys, now defaulting to verifying the server
certificate (fixed after initially defaulting to skip verification);
`(curry postgres)` gains LISTEN/NOTIFY pub-sub and COPY bulk
load/unload, and `pg-cursor-close` is now guarded against being called
twice.

Docs (module-mariadb.md/module-postgres.md/module-sql.md) and tests
extended to match; `sql_tests.scm` adds sqlite-backed
`sql-query-stream`/`sql-with-stream` coverage (sqlite streams natively
via true prepared statements, needing no live server). Full ctest
suite passes.

### 1.18.0 - 2026-08-10

**New — `(curry sql)`: a Scheme-native cross-database layer, with sqlite/mariadb/postgres backends**

`sql-connect`/`sql-exec`/`sql-query`/`sql-query-one`,
`sql-begin!`/`sql-commit!`/`sql-rollback!`/`sql-with-transaction`,
`sql-last-insert-id`, over three backends: `(curry sqlite)` (true
prepared statements), and the two new `(curry mariadb)`/`(curry
postgres)` FFI client modules (escape-and-splice, via each database's
own connection-aware escaping function — neither builds a native
parameter-array struct). One `?` placeholder style regardless of
backend, rows always as alists keyed by column-name symbol (matching
`(curry sqlite)`'s own existing convention — this module makes no
changes to `(curry sqlite)`/`(curry mariadb)`/`(curry postgres)`
themselves), and `sql-with-transaction` follows `(curry dot-locking)`'s
own `with-dot-lock*` pattern (`dynamic-wind`-based, commits on a normal
return, rolls back and re-raises on any escape). `sql-last-insert-id`
takes an optional sequence-name argument — accepted-but-ignored on
sqlite/mariadb (both have a genuine connection-scoped answer without
one), genuinely used on postgres (`currval(sequence-name)` vs.
`lastval()`), since PostgreSQL has no connection-independent concept of
"the row I just inserted." A `'sql-row-error` condition type is
reserved for recoverable per-row problems, openly extensible by any
future driver or any caller via `(curry conditions)`'s own global type
registry.

Designed as an explicit critique of and alternative to PHP's PDO —
see `docs/thoughts/sql-abstraction-design.md` for the full rationale:
what PDO gets right (one interface, several drivers), what's
PHP-idiomatic rather than actually necessary (the DSN string, the
`ATTR_*`/`FETCH_*` integer-flag bags, one overloaded `lastInsertId`
argument meaning different things per driver), and where curry's own
condition/restart system does something PDO's language has no way to
offer at all.

`(curry mariadb)`'s `my-exec` reads `MYSQL_FIELD`/`MYSQL_ROW` column
data via raw C-struct pointer arithmetic rather than a struct FFI
binding (MariaDB's own C API has no safer accessor for this); `(curry
postgres)`'s `pg-exec`/`pg-escape-literal`/`pg-escape-bytea` need no
such thing — `PQfname`/`PQgetvalue`/`PQescapeLiteral` are ordinary
string-returning functions. Both were exercised live against real
local servers (a SELECT round-trip on each; both escape functions on
postgres) during an independent review, which caught and fixed two
real bugs: a wrong FFI argument-type declaration on
`PQescapeLiteral`'s call site (a Scheme string tag where a raw pinned
pointer is actually passed, silently marshaling to `NULL` rather than
raising) that made every `pg-escape-literal` call crash the process
outright, and a missing `make-cptr` wrap on `my-exec`'s column-name
read that made every mariadb query with at least one column raise
`"not a c-ptr"`. Both are fixed and reverified live.

27 assertions in tests/sql_tests.scm, plus new
tests/mariadb_tests.scm/tests/postgres_tests.scm (both limited, by
design, to what's reachable without a live server present at
test-run time — see their own headers); full 88/88 ctest suite passes.
See docs/reference/module-sql.md, docs/reference/module-mariadb.md,
docs/reference/module-postgres.md.

**Fix — `(curry sqlite)`: two silent-corruption bugs found while building the layer above it**

Independent review of `(curry sql)` traced its money-adjacent
`sql-with-transaction` guarantee down to two pre-existing bugs in
`(curry sqlite)` itself, both fixed here (no change to that module's
own public API):

- `sqlite-exec`'s step loop distinguished only `SQLITE_ROW` from
  "anything else," silently treating a genuine step-time error (e.g.
  running `ROLLBACK` with no active transaction) exactly like a normal
  end-of-results — returning an empty row list instead of raising.
  Concretely, this meant a nested `sql-with-transaction` call could
  silently corrupt data rather than fail loudly: the inner call's
  `COMMIT` would commit the one shared sqlite transaction early, and
  the outer call's later `ROLLBACK` (issued once its own thunk raised)
  would then fail against a connection with no active transaction —
  and that failure went unreported. Fixed by checking the final step's
  return code and raising if it isn't `SQLITE_DONE`, matching
  `sqlite-step`'s own existing (correct) convention.
- `sqlite-bind` had no catch-all case: a boolean `#t`, a symbol, a
  pair, a vector, or a bytevector all fell through every type check
  silently, leaving that parameter position bound to `NULL` rather
  than raising — a caller's type mistake (a symbol where a string was
  meant, say) would silently corrupt the bound row with no error at
  all. Now raises clearly instead.

3 new assertions in tests/sqlite_tests.scm.

### 1.17.11 - 2026-08-09

**New — `(curry zeromq)`: ZeroMQ messaging sockets**

Context/socket lifecycle, `zmq-bind!`/`zmq-connect!`, `zmq-send!`/
`zmq-recv` (blocking and non-blocking via `'dontwait`), the common
socket options (`SUBSCRIBE`/`UNSUBSCRIBE`/`LINGER`/`RCVTIMEO`/
`SNDTIMEO`/`IDENTITY`), and multipart messages (`'sndmore`/
`zmq-more?`), via `libzmq` dlopen'd lazily at runtime — the same
pattern `(curry hdf5)`/`(curry ncurses)`/`(curry graphviz)` already use.
Messages are plain bytevectors at the primitive level;
`zmq-send-string!`/`zmq-recv-string` are thin `string->utf8`/
`utf8->string` convenience wrappers. `zmq_poll` (socket multiplexing,
needing struct-array FFI marshaling) and the CURVE/PLAIN security
mechanisms are out of scope for this pass.

Independent review found two real bugs before this shipped, both in
`zmq-recv`: a blocking call (no `'dontwait`) on a socket with
`RCVTIMEO` set raised once the deadline elapsed instead of returning
`#f` — `EAGAIN` is the exact same errno for that case and for a
`'dontwait` call finding nothing queued, and the old check only
special-cased the latter, defeating the normal "block with a give-up
deadline" idiom `RCVTIMEO` exists for. Separately, `zmq_msg_close` was
skipped on any recv failure that wasn't `EAGAIN` (e.g. calling `recv`
on a `push`/`pub` socket, which libzmq itself rejects) — not an
observed leak, but a violation of the `zmq_msg_init`/`zmq_msg_close`
pairing contract. Both fixed: `EAGAIN` is now detected by matching
`zmq_strerror`'s text (there's no portable numeric errno across
platforms) regardless of which flag the caller passed, and
`zmq_msg_close` runs on every path out of `zmq-recv`, success or
failure. 17 new assertions in tests/zeromq_tests.scm, all exercised
against real `inproc://` socket pairs (PUSH/PULL, REQ/REP, PUB/SUB with
a subscription filter, multipart); see docs/reference/module-zeromq.md.

### 1.17.10 - 2026-08-09

**New — `(curry dot-locking)`: NFS-safe advisory file locking**

`obtain-dot-lock`/`release-dot-lock`/`break-dot-lock`/`with-dot-lock*`/
`with-dot-lock`, reimplemented against curry's own `(curry posix)`
primitives from the API documented by CHICKEN Scheme's `dot-locking`
egg (algorithm originally by Olin Shivers, CHICKEN port by felix
winkelmann). Obtaining a lock for `file` uses the classic unique-temp-
file-then-`link(2)` technique — atomic even over NFS, unlike a plain
`O_EXCL` create historically was — leaving only `file.lock` behind
while held. Supports bounded or infinite retry with a configurable
sleep interval (via SRFI 18's `thread-sleep!`, already implemented in
curry — no new core primitive needed), and optional stale-lock
breaking by the lock file's own mtime.

Independent review found one real bug before this shipped: curry
actors are real OS threads sharing one address space, so
`obtain-dot-lock` can genuinely be called concurrently from multiple
actors within a single process — but the internal unique-temp-filename
counter was an unsynchronized `(set! ...)`, letting two actors compute
the identical temp name and race each other's file operations against
it, producing spurious errors unrelated to the lock actually being
held. Fixed with a mutex around the counter; verified by racing 40
actors against the same lock repeatedly (exactly one ever succeeds,
zero spurious errors, every time).

20 new assertions in tests/dot_locking_tests.scm; see
docs/reference/module-dot-locking.md.

### 1.17.9 - 2026-08-09

**New — `(curry xml)`, `(curry rss)`, `(curry atom)`: feed reading/writing**

`(curry xml)`: a minimal pure-Scheme XML reader/writer scoped to what
well-formed feed documents need (elements, attributes, CDATA, comments,
the XML declaration and DOCTYPE, predefined + numeric character
entities) — not a general XML 1.0 processor, and deliberately doesn't
resolve namespaces (a tag like `content:encoded` is kept as one literal
symbol). The shared foundation `(curry rss)`/`(curry atom)` are built
on, the same way `(curry http)` underlies `(curry naips)`/`(curry
airports)`/`(curry llm)`.

`(curry rss)`: RSS 2.0 `rss-parse`/`rss-read`/`rss-load-file` and
`rss-stringify`/`rss-write`/`rss-dump-file`. An `<rss-feed>` record
(channel metadata + a list of `<rss-item>`) models the common elements
by name; anything else present in the source is preserved in an
`extras` alist and written back out, not silently dropped. Dates
(`pubDate`, `lastBuildDate`) are kept as raw RFC 822 text, not parsed.

`(curry atom)`: Atom 1.0 (RFC 4287) `atom-parse`/`atom-read`/
`atom-load-file` and `atom-stringify`/`atom-write`/`atom-dump-file`,
mirroring `(curry rss)`'s own API shape deliberately. An `<atom-feed>`
record (feed metadata + a list of `<atom-entry>`), with `<atom-person>`
(author name/email/uri) and `<atom-link>` (href/rel/type) sub-records
for RFC 4287's own Person/Link constructs.

Independent review of `(curry xml)`'s parser (the security-sensitive
part, since it processes untrusted network feed data) before this
shipped found two crash bugs, both fixed: `%parse-element!`/
`%parse-content!` had no nesting-depth limit, so a deeply nested
document — trivially constructible, ~15KB for 5000 levels — overflowed
the C stack and segfaulted the whole process instead of raising a
catchable error (now capped at 500 levels); and an Atom `<category>`
missing its (RFC-4287-required, but real-world-omittable) `term`
attribute produced `#f` in the parsed categories list, which then
segfaulted on `atom-stringify` when written back out as an attribute
value (now filtered out on read, matching the "tolerate malformed
input rather than reject it" stance the rest of this module already
takes).

36/35/44 new assertions in tests/{xml,rss,atom}_tests.scm respectively
(115 total); see docs/reference/module-{xml,rss,atom}.md.

### 1.17.8 - 2026-08-09

**New — `(curry graphviz)`: DOT graph builder, writer, and renderer**

`make-graph`/`graph-add-node!`/`graph-add-edge!`/`graph-add-subgraph!`
build a mutable graph object without hand-formatting DOT syntax;
`graph->dot-string`/`graph-write-dot` need nothing beyond this module.
`graph-render!` renders straight to PNG/SVG/PDF/etc. via Graphviz's own
`libgvc`/`libcgraph`, dlopen'd lazily at runtime on first use (the same
pattern `(curry hdf5)`/`(curry ncurses)` use) — not a shell-out to the
`dot` CLI. 27 new assertions in `tests/graphviz_tests.scm`; see
`docs/reference/module-graphviz.md`.

### 1.17.7 - 2026-08-09

**New — `(curry schematic)`: source reindenter, doc extractor, Markdown/svnwiki generators**

Five sub-libraries — `(curry schematic read/extract/format/markdown/wiki)`
— ported from Evan Hanson's BSD-licensed `schematic`
(https://git.foldling.org/schematic/): `format-scheme` reindents Scheme
source (not a pretty-printer — never changes line breaks or intraline
spacing, only indentation); `extract-definitions` recognizes commented
`define`/`define-syntax`/`define-record-type`/etc. forms and emits
s-expressive specifications; `scheme->markdown`/`scheme->wiki` build on
those to generate Markdown prose+code blocks and CHICKEN-wiki svnwiki
tags respectively. Runnable CLI wrappers in `examples/schematic/`, using
the existing `(curry getopt)` module rather than porting upstream's own
separate `optimism` CLI-argument library. curry has no `case-lambda`, so
every upstream `case-lambda` procedure is rewritten to take its optional
arguments via a `. rest` list instead. See
`docs/reference/module-schematic.md`; 21 new assertions in
`tests/schematic_tests.scm`.

**Fix — `read-line` on a real port could drop a character and loop forever**

`port_read_line` (`src/port.c`) called `read_utf8_codepoint` directly,
bypassing the one-codepoint lookahead `peek-char` uses. Any code using
the ordinary "peek-char to check for eof?, then read-line" idiom (which
is exactly what `(curry schematic format)`'s own line-by-line loop does,
among others) would silently drop whatever character a preceding
`peek-char` had already buffered, *and* leave that lookahead stale
forever afterward — nothing else ever clears it for a file port — so a
later `peek-char` kept reporting that same stale character indefinitely,
never reaching `eof-object?` even long after the real stream was
exhausted. This only reproduced on a real (file-descriptor-backed) port;
string ports restore their position immediately on `peek-char` rather
than caching a persistent lookahead, so they never hit it. Found while
testing the new `schematic-format` CLI script against piped stdin (it
hung, then crashed once the unbounded loop exhausted memory). Two new
regression tests in `tests/r7rs_tests.scm`.

**Perf — O(1) `string-ref` for ASCII strings, amortized O(1) cursor cache otherwise**

curry stores strings as raw UTF-8 byte buffers with a byte length, not a
codepoint count, so `string-ref` had to rescan from byte 0 on every call
to find the Nth codepoint — O(n) per call, O(n²) for any loop of
increasing `string-ref` calls (exactly what the cursor-based parsers in
`(curry csv)`/`(curry toml)`/`(curry yaml)` do). A 100k-character
sequential scan took 22.29s. Adds a small per-`String` cache (`src/
object.h`): a pure-ASCII string now indexes directly (byte offset ==
char index) for true O(1); a non-ASCII string remembers the last
(char-index, byte-offset) pair looked up and resumes from there for a
non-decreasing access pattern, amortized O(1) instead of O(n) per call.
Both are computed lazily and invalidated by `string-set!`/`string-fill!`/
`string-copy!`, the only three primitives that mutate a string's bytes
in place. Same 100k-character scan: 22.29s → 0.04s. Independently
reviewed for cache-invalidation completeness and off-by-one correctness.

### 1.17.6 - 2026-08-08

**New — `(curry csv)`: RFC 4180 CSV reader and writer**

`csv-parse`/`csv-read`/`csv-load-file`, `csv-stringify`/`csv-write`/
`csv-dump-file`, following the same pure-Scheme, no-build-step,
association-list/list-of-lists shape as `(curry toml)` and
`(curry yaml)`. RFC 4180 quoting (doubled-`"` escaping, embedded
commas/newlines/CRLF inside quoted fields), a configurable
single-character delimiter (`#\tab` for TSV, etc.), both LF and CRLF
row separators on read, and an optional `header?` mode that returns
each data row as an association list keyed by the first row's column
names. Every field stays a string — no type inference, since CSV has
no type system of its own to infer from. 34 new assertions in
`tests/csv_tests.scm`; see `docs/reference/module-csv.md`.

### 1.17.5 - 2026-08-08

**New — `(curry matchable)`: pattern matching**

`match`/`match-lambda`/`match-lambda*`/`match-let`/`match-let*`, ported
from Alex Shinn's public-domain `match.scm` (the same portable
implementation behind CHICKEN's `matchable` egg, Chibi's
`(chibi match)`, and Guile's `(ice-9 match)`). Literals, quoted
literals, `_`, non-linear variables, list/dotted-pair/fixed-vector
patterns, `(p ...)` ellipsis, `and`/`or`/`not`, `(? pred ...)`,
`(= proc p)`, and an R7RS-native `(record pred? (accessor p) ...)`
replacing upstream's CHICKEN-specific `$`/`@` (which lean on generic
record introspection R7RS doesn't have). Trailing patterns after `...`
and vector-level ellipsis are intentionally not supported — see the
module's own header comment.

Three real, general-purpose bugs in curry's core were found and fixed
while porting this (none specific to this module):

- `syntax-rules` template expansion never substituted a pattern
  variable captured through a *dotted-tail* ellipsis position
  (`(pat . rest) ...`) — the tail variable came out as the literal,
  unexpanded name instead of its captured value.
- `syntax-rules` treated `_` as a universal wildcard even when a macro
  explicitly declared `_` as one of its own literals, so such a macro's
  `_`-clause silently swallowed every invocation regardless of what was
  actually passed there.
- The reader misparsed a dotted-pair tail immediately following the
  ellipsis identifier — `(a ... . tail)` read as `(a ... (. tail))`
  instead of `(a ... . tail)` — because reading `...` itself goes
  through the "symbol starting with `.`" fallback path, which
  unconditionally recursed into reading a fresh list element next
  rather than re-checking for a dotted-pair marker first.

All three are covered by new regression tests in
`tests/syntax_rules_tests.scm`; the module itself also required
scoping every internal helper to avoid a fourth, subtler issue —
curry's macro expansion doesn't rename template-introduced identifiers
across nested/recursive uses of the *same* macro clause, so a named
intermediate binding (e.g. `(let ((w (car v))) ...)`) could shadow an
outer one of the same name whose continuation was still pending,
silently binding a later pattern variable to the wrong value on
patterns nested three or more levels deep. See
`docs/reference/module-matchable.md` for the full writeup.

### 1.17.4 - 2026-08-08

**New — `(curry ncurses)`: terminal UI via ncurses**

Pure Scheme + `(curry ffi)`, no build step — dlopens the system ncurses at
import time following `(curry hdf5)`'s pattern. One idiomatic layer rather
than a raw 1:1 transliteration of the C API (unlike CHICKEN's `ncurses`
egg): windows are records, attributes apply via `with-attributes` instead
of manual `attron`/`attroff` pairing, and `ncurses-getch` translates known
key codes to symbols (`'up`, `'enter`, ...) while still returning a raw
integer for anything unrecognized. Every raw C symbol it binds was
verified against a real system `libncurses.dylib` via a live `dlsym`
probe (including confirming `getmaxx`/`getmaxy`, which are macros in
`curses.h`, still export real backing symbols for FFI use); attribute bit
values were computed from `NCURSES_ATTR_SHIFT=8` against a real system
`curses.h` rather than guessed. `has_colors()` and the variadic `printw`
family are deliberately not bound — the former returns ncurses' narrow
`bool` C type, which `(curry ffi)` has no exact-width return marshaling
for, and the latter needs variadic-call support `(curry ffi)` doesn't
have. See `docs/reference/module-ncurses.md` and
`examples/ncurses_demo.scm`.

### 1.17.3 - 2026-08-08

**New — `(curry okf)`: frontmatter validation**

`okf-validate-concept`/`okf-validate-bundle` check a concept's raw
frontmatter against the shapes OKF v0.2 actually promises (`type`
required, `status` enum, `stale_after` ISO-8601-shaped, `tags`/`sources`
list shapes, `generated`/`verified` map shapes with a non-empty `by`),
returning human-readable issue strings rather than raising — advisory
only, never enforced at load time, matching OKF's own "unknown keys are
fully conformant" tolerance. Reads raw frontmatter directly rather than
through the tolerant accessors, since surfacing exactly what those
accessors paper over (e.g. a malformed `verified: true` silently
normalizing to `'()`) is the point. See `docs/reference/module-okf.md`.

### 1.17.2 - 2026-08-07

**New — `(curry http)`: `http-request/headers`**

A variant of `http-request` that returns `(status headers-alist body)`
instead of `(status . body)`, exposing response headers (names
lowercased, since HTTP header names are case-insensitive) so callers can
do conditional-GET caching — send `If-None-Match`/`If-Modified-Since` via
the existing `headers` request parameter, then read back `ETag`/
`Last-Modified` from the response. Only the final response's headers are
kept; headers from intermediate redirect hops are discarded.
`http-request` itself is unchanged. Captured header count is capped and
all allocations are checked, so a malicious/misbehaving server can't
exhaust memory or crash the process via an unbounded or malformed
response header block. See `docs/reference/module-http.md`.

### 1.17.0 - 2026-08-06

**New — `(curry okf)`: Open Knowledge Format v0.2 bundle reader/query/writer**

Loads, queries, links, and writes OKF bundles — directories of markdown
files with YAML frontmatter carrying provenance, trust, and lifecycle
metadata. Frontmatter parsing/serialization is delegated entirely to
`(curry yaml)`; this module covers what's OKF-specific: trust-tier and
staleness derivation, the concept link graph, Attested Computation
helpers (both the fenced and 4-space-indented inline-computation forms),
and atomic bundle-relative writing with path-traversal guards on the
write/index/log entry points. Validated against a real bundle vendored
from the OKF reference implementation
(`tests/fixtures/okf-real/acme_retail`), not only synthetic fixtures.
See `docs/reference/module-okf.md`.

**New — three `(curry okf)` examples**

`examples/okf_bundle_report.scm` (plain-text bundle health report),
`examples/mcp_okf.scm` (the design doc's MCP knowledge server, made
runnable), and `examples/okf_bootstrap_bundle.scm` (the producer side —
mint, write, index, log, reload).

**Fix — `write-string`/`write` corrupted multi-byte UTF-8 on string ports**

Both wrote a string's raw bytes one at a time through `port_write_char`,
which treats its argument as a full Unicode codepoint and re-encodes it
— double-encoding any non-ASCII character into mojibake whenever written
via `write-string`, or via `write`'s string-quoting path, to an
`open-output-string` port. File/stdout ports and `display` were
unaffected. Found via `(curry yaml)`'s plain-scalar folder, which uses
`write-string` internally and so silently corrupted any unquoted
YAML/OKF scalar containing non-ASCII text.

### 1.16.0 - 2026-08-05

**New — `(curry naips)`: Airservices Australia NAIPS briefing-service client**

Pure-Scheme SOAP client for NAIPS's public `briefing-service` endpoint,
covering the `loc-brief`/`area-brief`/`met-brief`/`notam-brief` operation
family (`naips-loc-briefing`, `naips-area-briefing`, `naips-met-briefing`,
`naips-notam-briefing`). Rather than a general XML parser, the response
schema (pulled from the service's own WSDL/XSD) is handled with a
namespace-prefix-stripping pass plus a handful of small, anchored
`(curry regex)` patterns — the same one-tiny-pattern-per-field approach
`(curry aviation-weather)` already uses — since every product comes back
as base64 inside a flat, one-level-deep `<product>` list. Decoded `TEXT`
products are classified and handed straight to `(curry aviation-weather)`'s
`metar-parse`/`taf-parse`/`atis-parse`. See `docs/reference/module-naips.md`.

**New — `examples/mcp_naips.scm`: NAIPS briefings as MCP tools**

Exposes the four briefing operations as MCP tools (`loc_briefing`,
`area_briefing`, `met_briefing`, `notam_briefing`) for Claude Code or any
other MCP client. Credentials are read once from `NAIPS_REQUESTOR`/
`NAIPS_PASSWORD` at server startup rather than taken as a tool argument,
so a password never flows through a tool call, an MCP client's call log,
or an LLM's context window.

### 1.15.0 - 2026-08-04

**New — `(curry posix)`: argv-based process execution, no shell**

`process-run`/`process-start`, built on `posix_spawn` rather than
`fork()`+`exec()` (fork() in a process that runs curry's own POSIX-thread
actors is fragile) or a shell (unlike `system`, so there's no
shell-metacharacter injection surface at all). `process-run program
arg-list` runs to completion and returns `(values exit-code stdout
stderr)`, draining both streams concurrently to avoid the classic
pipe-full deadlock; `process-start` returns a process handle with
`process-stdin`/`process-stdout`/`process-stderr` as ordinary ports for
incremental I/O. Both take optional `#:cwd`/`#:env` overrides scoped to
that one call (rather than curry's existing process-wide
`set-current-directory!`/`set-environment-variable!`, unsafe to mutate
from one actor thread while others run); `process-run` also takes an
optional `#:timeout`. `process-wait` (blocking or timeout-bounded),
`process-alive?`, and `process-kill` (accepts a handle or a raw pid, and
a signal number or a `'sigterm`/`'sigkill`/`'sigint`/`'sighup` symbol)
round out the handle API. See `docs/reference/module-posix.md`.

**Fix — `system` returned a raw wait-status instead of a decoded exit code**

`(system "exit 1")` was returning `256`, not `1` — `system(3)`'s return
value is a packed wait-status, not a plain exit code. Now decoded via
`WIFEXITED`/`WEXITSTATUS`; a signal-killed command returns the *negative*
signal number (e.g. `-15` for `SIGTERM`), the same convention the new
`process-run`/`process-wait` use.

**Core — every pure-Scheme `(curry X)` module now uses `define-library`**

Brings the remaining `(curry X)` modules (previously bare top-level
scripts) in line with the SRFI compatibility libraries' existing
`define-library` convention, so each one now has a real, enforced export
list instead of exposing every top-level binding — including internal
`%`-prefixed helpers — to anything that imported it. No documented public
procedure lost its export; see `docs/reference/writing-a-module.md` for
the conversion pattern and its main gotcha (curry's `syntax-rules` isn't
hygienic across `define-library` boundaries, so an exported macro's
expansion can depend on other exports it doesn't look like it needs).

**New — `(curry toml)`: TOML 1.0 reader/writer, pure Scheme**

Mirrors `(curry yaml)`'s shape deliberately: tables become association
lists (string keys), arrays become lists, and -- since TOML datetimes
are unquoted literals distinct from strings -- datetimes get the same
"distinguished sentinel" treatment `yaml-null` uses for YAML's null: a
`toml-datetime` record (tested with `toml-datetime?`, unwrapped with
`toml-datetime->string`), rather than collapsing them into plain
strings and losing the distinction on write.

Covers key/value pairs (bare/quoted/dotted keys), standard tables and
dotted-path tables, arrays of tables (`[[table]]`, including reopening
a dotted sub-path on the array's last element), inline tables, arrays
(multi-line, heterogeneous, trailing commas), all four TOML string
forms (basic, literal, and their multi-line variants, with basic
multi-line's line-continuation backslash), integers (decimal/hex/
octal/binary, underscores), floats (exponents, signed inf/nan,
underscores), booleans, and all four datetime forms. `toml-parse`/
`toml-load-file` for reading, `toml-stringify`/`toml-dump-file` for
writing. See `docs/reference/module-toml.md`.

### 1.14.2 - 2026-08-03

**Fix — flonum `number->string`/`display`/`write` no longer lose precision**

`num_to_string`'s flonum branch (numeric.c), `scm_write`'s own direct
flonum case (port.c), and the matrix/tensor/multivector/f64vector
element printers all used a bare `"%g"` -- 6 significant digits by
default, nowhere near enough for a double, which can need up to 17.
`(display 3.14159265358979)` printed `"3.14159"`; `(number->string
129.985001)` printed `"129.985"`, which read back as a different
number entirely. Fixed with a shared helper
(`num_flonum_to_shortest_cstr`) that finds the shortest decimal string
that round-trips back to the exact same double via `strtod`, with a
safety check before trying to avoid needless scientific notation for
"round" values (`100.0` -> `"100"`, not `"1e+02"`) that verifies the
extra digits revealed really are trailing zeros and not genuine
precision noise from a value that isn't exactly decimal-clean in
binary (`1e300` stays the clean `"1e+300"`, not 17 digits of
binary-conversion noise).

**Fix — `call-with-values`/`receive`/`let-values`/`let*-values` in tail position now get genuine TCO**

`prim_call_with_values` (builtins.c) invokes its consumer via a real
nested C call, which is fine for a one-shot call but meant any of these
forms sitting in the tail position of a self-recursive loop
accumulated one such nested call PER ITERATION, hitting curry's
call-stack limit instead of looping forever. Fixed with a new
`OP_TAIL_CALL_WITH_VALUES` bytecode op -- emitted only when the
compiler sees a literal 2-argument `(call-with-values producer
consumer)` (the same unconditional syntactic special-casing convention
already used for `apply`/`values`) in tail position -- that reuses the
current call frame for a `BcClosure` consumer exactly the way plain
`OP_TAIL_CALL` does, instead of going through `prim_call_with_values`
at all. Non-tail usage (as an ordinary subexpression) is unaffected,
still going through the existing primitive.

Since `OP_TAIL_CALL_WITH_VALUES` was inserted into the middle of the
opcode enum, every opcode after it shifted its numeric value -- bumped
`.scc` cache format version (v4 -> v5) so any cache compiled by an
older binary is rejected and recompiled rather than silently
misinterpreted under the new numbering. (Building this fix initially
surfaced as a wave of unrelated-looking test failures across the suite
-- all traced to exactly this: stale `.scc` caches from before the
opcode reordering.)

**Fix — `call-with-values` with a zero-value producer**

`(call-with-values (lambda () (values)) (lambda () ...))` failed with
"too many arguments (got 1, need 0)". `vm.c`'s `OP_VALUES` bytecode
(what the compiler emits for a literal `(values ...)` call) special-cased
zero arguments by pushing `V_VOID` instead of building a genuine
zero-count `Values` object — unlike `eval.c`'s tree-walker equivalent,
which already built a real empty `Values` object for this case. Since
`call-with-values`'s consumer decides how many arguments to apply by
checking whether the producer's result is a `Values` object, `V_VOID`
(indistinguishable from any other void-returning single value) was
applied as one argument instead of zero. Fixed by letting the `n == 0`
case fall through to the same path `n >= 2` already used. This also
unblocks `coarity`/`bind/mv`/etc. from [`(srfi s210)`](docs/reference/srfi/s210.md)
being used with a zero-value producer, previously documented there as a
known limitation.

**New — `(srfi s54 cat)`: SRFI-54 Formatting**

`cat`, an order-independent object-to-string formatter: every optional
argument is recognized by its own shape (a symbol, a list starting with
a procedure, a pair of two procedures, and so on), not by position.
Covers every non-number argument fully (writer/pipe/take/width/char/
port/string/converter) and every number argument for real numbers in
decimal radix fully (exactness/radix/sign/precision/separator); a
non-decimal radix is supported for exact integers only. Precision
rounds using a flonum's own printed decimal digits rather than its raw
binary value, matching the spec's own worked example (`129.985` rounds
to `129.98`, not `129.99`, since the true double value sits a hair
above the halfway point but the digits as written don't). `(srfi
54)`/`(srfi srfi-54)` shims included. See `docs/reference/srfi/s54.md`
for the handful of exotic combinations (non-decimal radix with an
inexact number, precision applied to a complex number) intentionally
left out of scope, and the documented dependency on curry's own
`number->string` round-tripping (a separate, pre-existing gap: see
below).

Found in the process (pre-existing, out of scope, tracked separately):
curry's flonum `number->string` doesn't currently round-trip every
double faithfully -- `(number->string 129.985001)` prints `"129.985"`,
which reads back as a different value.

Code review (independent subagent) found two bugs, both fixed:
`precision` of exactly `0` dropped the decimal point entirely
(`(cat 129 0.)` gave `"#e129"` instead of `"#e129."`), which broke one
of the spec's own worked examples that relies on the point being there
to `take` off; and a malformed take-spec with a non-integer second
element (e.g. `(cat "x" '(3 "y"))`) was accepted by the argument
classifier and only failed later with a confusing low-level type error,
rather than the clean "unrecognized optional argument" every other
malformed shape gets.

**New — `(srfi s210 multiple-values)`: SRFI-210 Multiple Values**

Convenience syntax/procedures for multiple-value programming, layered
entirely on `call-with-values`: `apply/mv`, `call/mv`, `list/mv`,
`vector/mv`, `box/mv`, `value/mv`, `coarity`, `set!-values`,
`with-values`, `case-receive`, `bind/mv`, plus the chaining/composition
helpers `compose-left`/`compose-right`/`map-values`/`bind/list`/
`bind/box`/`bind` and small utilities `list-values`/`vector-values`/
`box-values`/`value`/`identity`. `(srfi 210)`/`(srfi srfi-210)` shims
included. See `docs/reference/srfi/s210.md`.

`call/mv`'s first implementation attempt was a recursive macro building
nested `(lambda vals ...)` consumer lambdas, one per producer -- wrong,
and caught by a test with three producers: curry's macro expansion
doesn't hygienically rename a template-introduced binding per recursive
expansion (the same gap `(srfi s209 enums)`'s registry design found), so
reusing the literal name `vals` at every nesting level meant each deeper
`(lambda vals ...)` silently shadowed the outer one, and every reference
ultimately resolved to the last producer's values only
(`(call/mv list (values 1) (values 2 3) (values 4))` returned `(4 4 4)`
instead of `(1 2 3 4)`). Fixed by not introducing any named binding per
producer at all -- each producer becomes a zero-argument thunk, and the
actual value collection happens in ordinary runtime code over a plain
list of thunks.

Also surfaces, but doesn't fix (both pre-existing, both tracked
separately): the same call-with-values TCO gap noted in the
`let-values`/`let*-values` fix above, and a producer yielding exactly
zero values fails outright.

**Fix — `let-values`/`let*-values` unbound in compiled/`-e` execution and `.scc` scripts**

`src/compiler.c` had zero handling for these two R7RS special forms — only
the tree-walker (`src/eval.c`) supported them, so any real script run
through the normal compiled path (`curry script.scm`, `curry -e`, or a
cached `.scc`) hit an unbound-special-form failure using either. Fixed by
desugaring both to nested `call-with-values`/`lambda` forms at compile
time. `let-values` uses fresh temp names in each producer's consumer
lambda so a later producer can never observe an earlier binding (correct
*parallel* semantics); `let*-values` nests directly with the real formal
names (correct *sequential* semantics), mirroring the existing
`compile_let_star`'s recursive self-embedding style.

Found in the process (not introduced by this fix, and out of scope for
it — tracked separately): `call-with-values`'s own runtime primitive
invokes its consumer via a real nested C call rather than a genuine
bytecode-level tail call, so `let-values`/`let*-values` (and the
pre-existing `receive`, confirmed to have the identical issue) sitting in
tail position of a self-recursive loop doesn't get proper TCO — deep
recursion through one eventually hits curry's call-stack limit instead of
looping forever. Also found (and equally out of scope, equally
pre-existing): `(call-with-values (lambda () (values)) (lambda () ...))`
with zero values fails outright.

**New — `(srfi s209 enums)`: SRFI-209 Enums and Enum Sets**

Typed, ordered symbolic constants (name/ordinal/value) grouped into disjoint
enum types, plus enum sets with the usual set algebra (union/intersection/
difference/xor, each with a functional and a linear-update `!` form),
`make-enum-comparator` (an SRFI-128 comparator ordering by ordinal), the
full R6RS-compatibility layer (`make-enumeration`, `enum-set-universe`,
etc.), and the `define-enum`/`define-enumeration` macro sugar. `(srfi
209)`/`(srfi srfi-209)` shims included. See `docs/reference/srfi/s209.md`.

`define-enum`/`define-enumeration` bind `type-name` and `constructor-name`
as macros that both need to agree on the exact same underlying enum-type
object -- but curry's `define-syntax` doesn't hygienically rename
identifiers a macro template introduces (confirmed: two separate
expansions of a helper macro that each write their own top-level `(define
%tmp ...)` collide on the same `%tmp` rather than getting distinct
bindings), so a shared hidden temporary written directly in the macro
body isn't safe across more than one `define-enum` use in the same scope.
Solved with a small private registry keyed by `(type-name . ctor-name)`
instead of a synthesized identifier -- sidesteps the hygiene gap for the
common case, since distinct user-chosen type/constructor name pairs are
already guaranteed distinct within one program.

(found by an independent code-review subagent) The registry was
initially keyed on `'type-name` alone, which turned out to collide
across two *separately authored libraries* that each independently chose
the same type-name for an unrelated `define-enum` -- and unlike an
ordinary top-level name collision, an R7RS renaming import
(`(rename (liba) (size liba-size))`) doesn't rescue it, since the
registry lookup embeds the original unrenamed name at macro-definition
time. Narrowed (not fully closed -- curry has no gensym/datum->syntax
available to a plain `syntax-rules` template) by folding `ctor-name`
into the key too; verified against the exact renamed-import scenario
that exposed it. Documented as a residual limitation in
`docs/reference/srfi/s209.md` for programs combining `define-enum` types
from multiple independently-authored libraries.

**New — `(srfi s252 property-testing)`: SRFI-252 Property Testing**

Property-based testing layered on `(srfi s64 testing)`: `test-property`,
`test-property-expect-fail`, `test-property-skip`, `test-property-error`,
`test-property-error-type`, a `property-test-runner` with failure-input
reporting, and the SRFI's full fixed generator suite (booleans, chars,
strings, symbols, bytevectors, the numeric tower, and `list-generator-of`/
`vector-generator-of`/`pair-generator-of`/`procedure-generator-of`). Built
entirely on s64's *exported* public API (`%run-assert`, `test-skip`,
`test-expect-fail`) rather than its private pass/fail-count internals, so
bookkeeping is exactly s64's own already-tested logic, not a second copy of
it. `exact-complex-generator`/`exact-integer-complex-generator` raise (curry
has no exact complex representation — `(exact? (make-rectangular 1/2 1/3))`
is `#f`), and `complex-generator` aliases the inexact form accordingly, both
per the SRFI's own allowance for that situation. `(srfi 252)`/`(srfi
srfi-252)` shims included. See `docs/reference/srfi/s252.md`.

Also closes a documentation gap noticed while writing this: `(srfi s64
testing)` (already fully implemented, and in use by curry's own test suites)
had no doc page, no index.md entry, and no `(srfi srfi-64)` shim — only the
bare-number `(srfi 64)` form existed. Added all three; see
`docs/reference/srfi/s64.md`.

Code review (independent subagent) found two real bugs, both fixed:

1. The richer failure detail attached via `test-result-set!` (which inputs
   triggered a failure, the underlying error) was being set *after*
   `%run-assert` returned — but `%run-assert`'s own `%do-case` already fires
   the runner's `on-test-end` callback (where `property-test-runner`'s
   reporting hook reads those properties) before returning, so the extra
   detail was silently dropped every time. Fixed by temporarily wrapping
   the runner's `on-test-end` callback to attach the extra properties
   first, then chain to the original callback, restoring it immediately
   after.
2. `%run-property-trials`/`%run-error-trials` recursed to the next trial
   from *inside* their own `guard` form rather than after it returned —
   `guard` isn't tail-call transparent, so each trial cost an unreclaimed
   stack frame, and `(test-property ... 200000)` segfaulted. Fixed by
   moving the recursive call outside `guard`'s dynamic extent.

**New — `(srfi s111 boxes)` and `(srfi s195 multiple-value-boxes)`: box types**

SRFI-111's single-value mutable box (`box`/`box?`/`unbox`/`set-box!`) and
SRFI-195's extension to zero-or-more-value boxes (`box-arity`/`unbox-value`/
`set-box-value!`). Implemented as one shared representation: `(srfi s111
boxes)` stores a vector of 0+ values from the start, so `(srfi s195
multiple-value-boxes)` re-exports its box/box?/unbox/set-box! unchanged
rather than reimplementing them, trivially satisfying SRFI-195's requirement
that "the bindings that are exported by both SRFIs have to be the same" when
a program imports both. `(srfi 111)`/`(srfi srfi-111)` and `(srfi
195)`/`(srfi srfi-195)` shims included. See `docs/reference/srfi/s111.md`
and `docs/reference/srfi/s195.md`.

(found by an independent code-review subagent) `unbox-value`/
`set-box-value!` passed a caller-supplied index straight into curry's core
`list-ref`, which has no bounds check of its own and segfaults on an
out-of-range index rather than raising -- and silently returned the wrong
element for a negative index instead of erroring. Fixed by validating the
index against `box-arity` before it reaches `list-ref`.

**New — `(srfi s263 prototype-objects)`: SRFI-263 Prototype Object System**

A "Self"-inspired prototype/message-passing object system (`*the-root-object*`,
`derive`/`copy`/`mirror` messages, value/method/parent slots,
`define-method`/`define-object`/`derive-object`/`copy-object` sugar) --
complements, and is unrelated to, `(curry oop)` (the existing CLOS-style
class/generic-function system): different paradigms, not competing
implementations of the same thing. `(srfi 263)` and `(srfi srfi-263)`
shims included. See `docs/reference/srfi/s263.md`.

Found and fixed two real bugs, both in the parent-chain search algorithm:

1. Diamond-inheritance ambiguity detection didn't dedupe hits by slot
   identity, so an object with more than one parent sending any
   unhandled/genuinely-ambiguous message (which itself resolves via
   `ambiguous-message-send`, converging on the same handler through
   every parent branch) recursed forever instead of raising once. Fixed
   by deduping search results by slot eq? identity before counting them
   as distinct.
2. (found by an independent code-review subagent) `set-parent-slot!` is
   ordinary public API with no cycle check, so a buggy or adversarial
   call (most simply an object re-parenting itself) could create a
   cycle in the parent graph, and every parent-walking search (dispatch,
   `resend`, and the mirror's `has-ancestor`/`full-ancestor-list`/
   `full-slot-list`) had no guard against revisiting an object already
   on the search path -- a native stack-overflow segfault. Fixed with a
   visited-set threaded through all of them; a cycle that additionally
   severs every path back to `*the-root-object*` (so even the
   `message-not-understood`/`ambiguous-message-send` fallback handlers
   become unreachable) now raises a plain Scheme error instead of
   attempting a fallback that would itself loop.

**New — `(srfi srfi-N)` shims (SRFI-261)**

[SRFI-261](https://srfi.schemers.org/srfi-261/) (finalized 2025-12-07)
specifies `(srfi srfi-N)` as the primary portable library-name form for
referring to SRFI N, distinct from both the bare `(srfi N)` form curry
already shipped and curry's own descriptive `(srfi sN name)` naming.
Added a `(srfi srfi-N)` shim for all 24 existing numbered SRFIs
(`lib/curry/modules/srfi/srfi-N.scm`), identical in shape to the existing
`(srfi N)` shims. See `docs/reference/srfi/index.md`.

### 1.14.1 - 2026-08-01

**Core — `number->string` printed `#<number>` for rationals/complex/quaternion/etc.**

`num_to_string()` (`src/numeric.c`) only special-cased fixnum/bignum/flonum/
mpfr and fell back to the literal string `"#<number>"` for everything
else, including plain rationals — `display`/`write` were unaffected since
they go through the separate, already-correct `scm_write()` path. Fixed
by delegating the fallback to that same writer via a string port, with a
dedicated `vis_rational` branch kept separate to avoid a real
infinite-recursion crash this initially introduced (see below).

**Core — cuneiform notation now covers the whole numeric tower**

`(number->string _ 'cuneiform)`/`(string->number _ 'cuneiform)` previously
only handled integers, and even there the writer's fractional `·`
separator wasn't understood by the reader (`(string->number (number->string
3/2 'cuneiform) 'cuneiform)` returned `#f`). Both are fixed, and the
notation is extended to complex numbers (new 𒄿 imaginary-unit marker),
quaternion/octonion/Clifford-multivector (new 𒂊 basis-blade marker,
`𒂊<digit>` per index, matching `mv-write`'s ASCII `e13` convention), and
surreal/symbolic expressions (writer-only, reusing existing Akkadian
operator aliases for `+`/`-`/`*`/`/`/`sin`/etc. via `lang_pr_lookup`). A
general multivector's metric signature isn't recoverable from the
notation and is reconstructed as Euclidean on read-back (documented
limitation).

An 8-angle code review plus a dedicated security-review pass on this work
found and fixed two real crashes — a stack-overflow via infinite
recursion between `num_to_string`/`scm_write`/`write_number_notation`/
`sex_to_cuneiform` for a rational overflowing the base-60 digit cap under
`current-number-notation`, and a UTF-8-corruption segfault in
`src/reader.c`'s cuneiform-token trailing-glyph loop (it truncated a
multi-byte codepoint to a single raw byte) — plus three fail-open
validation gaps in the new extended-notation parser (a term-count cap too
small for large multivectors, a duplicate-blade term silently overwriting
instead of being rejected, and an unrejected double-signed magnitude).

**New module — `(curry babylonian-astronomy)`**

Pure-Scheme Babylonian mathematical-astronomy toolkit: the System-A
"zigzag" ramp-and-reflect function, the System B mean synodic-month
constant (`29;31,50,8,20` days, entered as an actual Neugebauer literal)
with a Saros-period (223 synodic months) eclipse-window predictor, and
the twelve Babylonian civil calendar month names — not a full MUL.APIN
star-almanac implementation. Three procedures get Akkadian aliases
(transliterated + cuneiform) via `(curry private lang-aliases)`. See
`docs/reference/module-babylonian-astronomy.md` and
`examples/mul-apin-akkadian.scm`.

### 1.14.0 - 2026-07-31

**Core — intermittent crash/hang in actor + STM code (`tests/actors_tests.scm`)**

`make test` was failing ~25-40% of the time in the STM section (4 actors
hammering one shared `tvar` via `atomically`), either segfaulting or
hanging on a semaphore that never got posted because the actor died first.
Root cause: `stm_atomically`'s retry loop (`src/stm.c`) longjmps to its own
`retry_jmp` whenever `stm_retry()` fires (very frequent under real
contention — every conflicting read triggers one), completely bypassing
the VM-state save/restore that `SCM_PROTECT` provides for the exception
path. Every retry left `vm->sp`/`vm->frame_count` wherever the retrying
`tvar-read` happened deep inside `vm_run()`, and the next retry's
`apply_arr` call captured that already-drifted `vm->sp` as its new
baseline — silently leaking VM stack/frame slots on every single retry
until the VM's stack was corrupted enough that a later `OP_CALL` read a
stale slot as the callee, invoking an unrelated live closure with a bogus
argc (surfacing as "too many arguments" on some unrelated procedure) or
segfaulting outright. Fixed by saving/restoring the same state
(shadow stack, GC-inhibit count, JIT call depth, VM frame/stack pointers)
around `stm_atomically`'s and `stm_or_else`'s retry longjmp points that
`SCM_PROTECT` already does for exceptions. Confirmed via gdb and an
LD_PRELOAD `SIGSEGV` trap; 0 failures across 500+ stress runs after the
fix, versus a consistent ~25-40% failure rate before.

While chasing the above, also found and fixed a real (if narrower) latent
race in `GLOBAL_ENV`: `frame_grow`/`frame_hash_rehash` (`src/env.c`)
reallocate the frame's `syms`/`vals`/`hidx` arrays with zero
synchronization against concurrent readers — actors are the only thing
that ever shares one `EnvFrame` across threads (every other frame is
owned by exactly the C call stack that created it), so a `(define ...)`
racing another actor's global lookup could read a hash bucket computed
against one generation of the table applied to a different one, indexing
out of bounds. Wasn't the trigger for the crash above (that repro never
grows `GLOBAL_ENV` while the actors run), but is real and independently
fixed: `EnvFrame.version` now doubles as a seqlock (odd = writer in
progress) with a mutex serializing writers; lock-free readers retry on a
version mismatch. Local (non-global, single-thread-owned) frames take an
unchanged, zero-overhead path.

**Core — `qt6.so` failed to load; MPFR/interval values displayed as `#<object N>`**

`vm_exn_state_save`/`vm_exn_state_restore` (`src/eval.h`) lacked `extern
"C"` linkage, so `qt6.cpp` (compiled as C++) name-mangled the
declarations while `vm.c` (compiled as C) exported them unmangled —
`qt6.so` failed to `dlopen` with an undefined symbol error at runtime.
Fixed by wrapping the whole header in one outer `extern "C"` block rather
than patching declarations one at a time, so a future C++ module can't
reintroduce the same bug by including `eval.h` unwrapped. Separately,
`scm_write`/`scm_display` (`src/port.c`) had no case for MPFR or Interval
values, so displaying one fell through to the generic `#<object N>`
placeholder instead of its numeric value.

### 1.13.0 — 2026-07-30

**Breaking: `(surfage sN name)` renamed to `(srfi sN name)`**

Every existing SRFI compatibility library (`s1`, `s19`, `s27`, `s64`, `s69`, `s90`, `s112`, `s170`, `s174`, `s215`, `s238`) moved from `lib/curry/modules/surfage/` to `lib/curry/modules/srfi/`, and every `(surfage sN name)` import must become `(srfi sN name)` — there is no compatibility shim for the old name. `surfage` shipped in every release from 1.1.1 through 1.12.0, so this breaks existing code that imports it; there was no reasonable way to keep both names live indefinitely without permanently carrying two identical copies of every library. All future SRFI ports go under `srfi`.

**14 new SRFI compatibility libraries, plus bare-number `(srfi N)` shims for all of them**

`(srfi s8 receive)`, `(srfi s145 assume)`, `(srfi s227 optional-arguments)` (spelled `#:optional`/`#:rest`, not `#!optional`/`#!rest` — curry's reader treats `#!` as a shebang-style line comment anywhere in the source, not just at file start, so the SRFI's own syntax can't be read at all here), `(srfi s128 comparators)`, `(srfi s125 hash-tables)` / `(srfi s126 hashtables)` (comparator-keyed and R6RS-style hash tables, both layered on curry's native eq?/eqv?/equal? table), `(srfi s132 sorting)` / `(srfi s133 vectors)`, `(srfi s113 sets-and-bags)` (sets wrap curry's native set; bags are a pure-Scheme multiset on a comparator-adapted hash table), `(srfi s158 generators-and-accumulators)`, `(srfi s18 multithreading)`, `(srfi s98 os-environment-variables)`, `(srfi s59 vicinity)`, `(srfi s194 random-data-samples)`. SRFI-112 was already fully covered by the existing `(curry posix)`-backed library; no new work needed there.

`(srfi s158)`'s `make-coroutine-generator` and `(srfi s18)`'s threads are the one place genuinely new capability was needed rather than a wrapper: turning an arbitrary producer procedure into a generator needs real suspend/resume, which curry's escape-only `setjmp`/`longjmp` continuations can't provide, so both are built on a real OS thread (curry's actor `spawn`) handed off through a `(curry sync)` mutex/condvar rendezvous.

Independent review found 5 real bugs across this batch, all fixed: `let-optionals*`/`opt-lambda` (s227) had no matching clause for a dotted tail-var after the option specs (`(x 0) (y 0) . rest`) — a plain syntax-rules match failure; a coroutine producer or thread thunk that raised (s158/s18) skipped the "mark done and wake the other side" step, deadlocking every later generator call or `thread-join!` forever; `set-fold` (s113) re-exported curry's native `set-fold` as-is, but the native primitive calls `(proc acc elem)` while SRFI-113/SRFI-1 `fold` convention is `(proc elem acc)` — a silently-wrong reduction order, not a crash; and `hashtable-hash-function` (s126) returned a hash procedure even for eq?/eqv? hashtables, where R6RS specifies `#f`.

Every implemented SRFI also gets a bare-number `(srfi N)` shim — `(import (srfi 1))` alongside `(import (srfi s1 lists))` — matching the naming convention SRFI 97 itself specifies (and what Chibi-Scheme/Gauche actually implement), rather than only curry's own `sN name` convention. Combining two numbered imports that export the same generic name (`(srfi 69)`+`(srfi 125)` both touch `make-hash-table`, for instance) has the usual colliding-import ambiguity any Scheme has; `(srfi 125)`+`(srfi 126)` avoid this with each other and are safe to combine.

**Core — crash on a non-symbol R7RS library-name component, e.g. `(import (srfi 1))`**

Adding the `(srfi N)` shims above surfaced a real segfault: `name_to_path()` (`src/modules.c`, turns a library name into a module-search filesystem path) called `sym_cstr()`/`as_sym()` unconditionally on every name component, assuming a symbol object. R7RS library names may also contain exact non-negative integers (that's exactly what `(srfi 1)` is), and a bare fixnum component crashed immediately. Fixed by rendering a fixnum component as its decimal digits; independent review then found the fix was incomplete for the same bug class — any *other* non-symbol component (a bignum, a string, ...) still hit the same unchecked cast — so anything that isn't a symbol or a fixnum now raises a clear Scheme error instead of crashing.

**5 GitHub CodeQL "security-and-quality" alerts fixed**

Two (`cpp/wrong-type-format-argument`) and one (`cpp/wrong-number-format-arguments`) turned out to share a real root cause once actually investigated: several error messages for curry's own `%`-prefixed internal primitive names (`%record-ref`, `%define-algebra!`, and — found by sweeping for the same pattern, though not itself flagged — 8 occurrences of `%ffi-*` in `src/ffi.c`) were passed straight into `scm_raise`/`scm_raise_code` as printf-style format strings, with the literal `%` parsed as a bogus conversion specifier. Confirmed by adding `__attribute__((format(printf, 2, 3)))` to both functions' declarations (previously undetected, since they're custom vararg functions rather than a compiler-recognized `printf` family member) and rebuilding: real `-Wformat` warnings pointed at the exact broken strings. Fixed by escaping to `%%` at every site; zero format warnings anywhere in the codebase after a full clean rebuild.

A fourth (`cpp/toctou-race-condition`) was genuine: `src/scc.c`'s `src_hash()` (keys the `.scc` bytecode cache) did `stat()` then a separate `fopen()` on the source path, leaving a window where the file could be swapped between the check and the read. Switched to `open()` then `fstat()` on the resulting descriptor — the exact same file is checked and read, no window — with `O_NONBLOCK` on open (cleared via `fcntl` once `S_ISREG` is confirmed) to preserve the original code's behavior of never blocking if the path names an empty FIFO.

The fifth (`cpp/cleartext-transmission`) was real and the most consequential: `(curry neo4j)` had no encryption option at all — `neo4j-connect` sent Bolt HELLO/LOGON credentials over a plain TCP socket. Added `neo4j-connect-tls`, modeled closely on the existing `(curry redis)` TLS pattern, which wraps the socket in a TLS session before a single Bolt byte (including credentials) goes out, auto-detected at configure time via OpenSSL the same way redis's `HAVE_REDIS_TLS` is.

**Security fix to already-shipped code: `redis-connect-tls` didn't verify the server hostname**

Building the neo4j TLS support above surfaced a real gap in the redis TLS code it was modeled on, present in every release that has shipped `redis-connect-tls`: `SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL)` alone confirms the peer's certificate chains to a trusted CA, but never checks that the certificate was actually issued for the host being connected to — a MITM holding *any* valid certificate for *any* domain would still pass. An automated post-commit review of the new neo4j code caught the same gap there before it shipped at all. Fixed in both modules with `SSL_set1_host(ssl, host)` before `SSL_connect`, so the handshake itself now fails on a hostname mismatch.

### 1.12.0 — 2026-07-28

**`(curry aviation-weather)` — METAR / TAF / ATIS aviation weather report parsing**

New pure-Scheme module using `(curry regex)` (POSIX extended regex, already always built in) — no new C dependency. Tokenizes a report on whitespace, then classifies each token independently against a small anchored regex per field (wind, visibility, RVR, weather phenomena, cloud layers, temp/dewpoint, altimeter), shared across all three formats; only the message envelope (station, time, report-type keywords) differs per format. Produces plain immutable records with `->alist` converters, not a baked-in serialization method — hand the alist to `(curry json)`/`(curry yaml)` for a string. Both North American (statute-mile visibility, inHg altimeter) and ICAO international (metre visibility, hPa/QNH altimeter) conventions are recognized in the same report if mixed.

Independent review found two more real bugs in the same class as two found during development (a `P`/`M`-prefixed visibility qualifier, and a TAF group-boundary guard, both already fixed by the time review started): `CAVOK` ("ceiling and visibility OK") and `NSW` ("no significant weather") — both very common in real international traffic, `CAVOK` especially — weren't recognized by any classifier, so hitting one silently dropped every field after it (temperature/dewpoint/altimeter for METAR/ATIS; every subsequent forecast group for TAF). Fixed by recognizing both as boolean flags (`metar-cavok?`/`taf-group-cavok?`/`atis-cavok?` and the `nsw?` equivalents) rather than fabricating a visibility/cloud/weather value the report never actually gave.

**Core — `(curry json)`'s `json-stringify` silently converted bignums and exact rationals to `null`**

Any value `json_write_value` didn't explicitly recognize — including bignums and exact rationals, both ordinary numeric-tower values — fell through to the generic "unrecognized value" `null` case, indistinguishable from a genuinely absent field. Found while building the module above: an altimeter field (`2993/100`, an exact rational) silently became `null` in JSON output. Fixed by adding two new public embedding API functions — `curry_is_number` (true for any numeric-tower value) and `curry_number_to_double` (converts via the existing internal `num_to_double`, itself unchanged, just newly exposed) — and using them in `json_write_value` as a fallback after the existing exact fixnum/`%g` float paths, which still take priority. `curry_number_to_double` returns `NAN` rather than raising on a non-number, matching every other accessor in `include/curry.h` (`curry_fixnum`, `curry_car`, etc., all of which assume the caller already checked the type) — an earlier version of this fix raised via the normal exception path, which independent review flagged as inconsistent with the rest of the header and, worse, would `abort()` the whole process if called from embedder C with no exception handler installed, rather than just corrupting Scheme-level state.

**Compiler — `compile_guard` silently truncated multi-expression `guard` clause bodies to their first expression**

`(guard (e (#t (display "a") (display "b") (display "c"))) ...)` in *compiled* code (the common case — anything not forced through the tree-walker) ran only `(display "a")`; `(display "b")`/`(display "c")` were never even compiled in, not merely skipped at runtime. Found via independent review while auditing an unrelated fix. Also fixed a body-less `(test)` clause returning `V_VOID` instead of the test's own value (now uses `cond`'s `=>` arrow form internally). Independent review stress-tested 20k iterations, nested guards, and non-matching fallthrough/re-raise with no issues found.

**`(curry posix)` — SRFI-170 filesystem/process bindings, plus SRFI-112 environment inquiry**

New C module (pure libc, no extra dependency, `-DBUILD_MODULE_POSIX=ON` by default): `file-info`/`stat`/`lstat` with type predicates, directory create/list/remove/open/read/close, symlinks/hardlinks/rename/realpath, file mode/owner/times/truncate, process state (cwd/umask/pid/nice/uid/gid), user/group database lookups, wall-clock/monotonic time, environment-variable mutation, `terminal?`, and (SRFI-112) `implementation-name`/`-version`/`os-name`/`-version`/`cpu-architecture`/`machine-name` via `uname(2)`/`gethostname(2)`. Portable re-exports as `(surfage s170 posix)` and `(surfage s112 environment-inquiry)`.

Independent review caught two real bugs before release: a directory-stream double-close handed a stale `DIR*` back to libc (confirmed reproducible segfault from pure Scheme, no C needed) — fixed by zeroing the packed pointer on close and checking for it; and nearly every numeric argument (mode, uid, gid, length, time values) went through `curry_fixnum()` unchecked, which silently returns garbage for a non-fixnum (e.g. a bignum) instead of erroring — confirmed a bignum mode argument silently created a directory with garbage permission bits. Fixed with a `req_fixnum()` helper that raises a clean Scheme error instead. Also hardened `read-symlink` to grow-and-retry rather than trust a fixed buffer size.

**`(curry yaml)` — YAML reader and writer, pure Scheme**

Hand-written recursive-descent parser and writer: block/flow mappings and sequences, all scalar styles (plain, quoted, literal `|`/folded `>` block scalars), comments, `---` document markers and multi-document streams, implicit scalar typing, the core explicit tags (`!!str` etc.), anchors/aliases, and merge keys (including multi-source `<<: [*a, *b]` with first-source-wins dedup). Unlike `(curry json)`, `null` is a distinguished sentinel (`yaml-null`/`yaml-null?`) rather than collapsed into `#f` — matching SRFI-180's approach for JSON, and the right call here since config files often rely on null-vs-false being distinguishable.

Independent review found five real bugs, all fixed: the writer misidentified any plain list of mappings as one giant mapping (crash or silent corruption on a sequence-of-mappings — exactly what `yaml-parse` itself produces for `"- name: a\n- name: b"`); a block scalar (`|`/`>`) as a sequence item used the wrong indent baseline, confirmed against a realistic Kubernetes manifest to fragment 2 documents into 7 (several garbage) when a `command: - |` shell-script block was present; multi-source merge keys didn't flatten; a sequence item with a nested mapping/sequence value got jammed onto the same output line, dropping content on reparse; and root-level multi-line plain scalars were truncated and fabricated bogus extra documents.

**Core — `val_hash()` didn't structurally hash pairs, vectors, bignums, and other compound types**

`equal?`/`eqv?`-mode hash tables and sets (`(curry sets)`, any hash table using the default `equal?` comparator) fell back to pointer-address hashing for every type except fixnums/flonums/strings/symbols, while `scm_equal()` correctly implements structural equality for all of them — breaking the fundamental invariant that equal objects must hash equal. A list or vector key almost never landed in the same bucket as an `equal?` key inserted via a different allocation, so lookups silently missed (confirmed: 2/200 hits for list keys, 0/200 for vector keys, before the fix). Found via independent review of `(surfage s69 hash-tables)`, which defaults to `equal?`-mode tables. Fixed with proper recursive structural hashing for pairs/vectors/bytevectors/tuples/f64vectors (`SET_CMP_EQUAL`) and bignums/rationals/complex/quaternions (`SET_CMP_EQUAL` and `SET_CMP_EQV`, since `scm_equal` delegates to `scm_eqv` for these regardless of comparator mode). Symbolic (CAS) expression trees remain a known, documented gap (not currently exercised by any use of `val_hash` in the codebase).

**`(surfage s69 hash-tables)` / `(surfage s90 hash-tables)` — SRFI-69 basic hash tables + SRFI-90 `make-table`**

Full SRFI-69 API, pure Scheme, wrapping curry's built-in hash table. Reimplements `hash-table-ref` with correct SRFI-69 thunk/error-on-miss semantics (curry's own builtin treats the 3rd argument as a plain default value instead — available here as `hash-table-ref/default`), and restricts `make-hash-table`'s equivalence predicate to `eq?`/`eqv?`/`equal?` (curry's underlying table only supports those three comparator modes), raising a clear error for anything else. `(surfage s90 hash-tables)` adds `make-table`, a Gambit-style keyword-argument constructor (markers need quoting — curry has no self-evaluating colon-keyword reader syntax).

Independent review found `(surfage s90 hash-tables)` imported both `(surfage s69 hash-tables)` and `(scheme base)`, both exporting `make-hash-table` — curry's import merge doesn't error on the collision, and which one won depended on unrelated import-order details, silently bypassing s69's comparator validation under the wrong order. Fixed by excluding `make-hash-table` from the `(scheme base)` import. (The `val_hash` core bug above was also found during this review.)

**`(surfage s174 posix-timespecs)` — SRFI-174 POSIX timespecs**

Small immutable `(seconds nanoseconds)` time-instant record type, pure Scheme, no dependency on `(curry posix)` or anything else.

**`(surfage s19 time)` — SRFI-19 time/date objects and calendar conversions**

Time objects, date objects, Julian Day / Modified Julian Day conversion via the standard Fliegel & Van Flandern algorithm, arithmetic with nanosecond carry/borrow, and `date->string`/`string->date` with `strftime`-style format directives. `time-tai` raises rather than faking leap-second math (no maintained leap-second table); `time-monotonic` is numerically identical to `time-utc`; `current-date` has no local-timezone auto-detection (no `localtime()` binding exists yet).

Independent review — warranted here more than most, since calendar math is a notorious bug magnet — found three real bugs, all fixed and verified against Python's `datetime`/`calendar` as ground truth: `~U`/`~W` week-number directives were silently off by one for ~98% of the year (missing the standard partial-first-week adjustment); `~V` claimed to be the ISO 8601 week number but was just an alias for `~W`'s plain count, missing the actual "week containing the first Thursday" rule and its year-boundary spillover; and `string->date`'s `~z` directive couldn't parse the `+` sign that `date->string`'s `~z` always emits for a zero/positive offset, so the module's own default (UTC, which prints as `"+0000"`) crashed on round-trip.

**`(curry codesets)` — SRFI-238 codeset lookup (errno/signal/http-status)**

Unified numeric-code ⟷ symbol ⟷ human-message lookup: `codeset?`, `codeset-symbols`, `codeset-symbol`, `codeset-number`, `codeset-message`. `errno`/`signal` symbol names and numeric values come straight from this platform's own `<errno.h>`/`<signal.h>` macros; `http-status` is a static RFC-sourced table. Plus `(surfage s238 codesets)`. Independent review found no bugs — verified the platform-aliasing guards (`EOPNOTSUPP`/`ENOTSUP`, `EWOULDBLOCK`/`EAGAIN`) against the actual macOS headers rather than by inspection, and spot-checked the full HTTP status table against the relevant RFCs.

### 1.11.1 — Fix VM stack corruption across guard/longjmp; add SRFI-64 and SRFI-215 surfage libraries

**Exception handling — `guard`/`with-exception-handler`/`handler-bind` could corrupt the VM's operand stack**

`ExnHandler` (the setjmp/longjmp-based frame installed by the `SCM_PROTECT` macro and by `guard`'s hand-rolled equivalent in `eval.c`) saved and restored `g_jit_call_depth`, the GC shadow stack, and the GC inhibit counter across a catch, but not the VM's operand stack pointer, frame count, or open-upvalues list. `apply()`/`apply_arr()`'s bytecode-closure call path (`src/runtime.c`) only restores `vm->sp` on a *normal* return from `vm_run()`; a longjmp past that point — which is exactly what happens when a tree-walker-evaluated closure (anything defined via `load`, or inside a `define-library` body, both of which are always tree-walked, never compiled) uses `guard` to catch an exception raised from a nested call into VM-compiled bytecode — skips that restore entirely. The corrupted `vm->sp` then made the *next* VM opcode read garbage stack slots as if they were arguments, surfacing as nonsensical "too few arguments" or type errors in unrelated code running after the catch.

Found while implementing `(surfage s64 testing)` below: `test-error`/`test-assert` need exactly this pattern (catching an exception from an arbitrary, usually VM-compiled, test expression from inside a tree-walked library function), so the bug made the module unusable for its core purpose until fixed. Fixed by adding `saved_vm_frame_count`/`saved_vm_sp`/`saved_vm_open_upvalues` to `ExnHandler` and two new functions, `vm_exn_state_save`/`vm_exn_state_restore` (declared with opaque `void *` parameters in `eval.h` so translation units without `vm.h` can still use `SCM_PROTECT`; defined in `vm.c`), that mirror the VM's own already-correct `VmHandlerInfo` save/restore used by the native `OP_PUSH_HANDLER`/`OP_POP_HANDLER` opcodes. `SCM_PROTECT` and `guard`'s hand-rolled setjmp block (which was *also* separately missing the GC shadow-stack/inhibit-counter save/restore that `SCM_PROTECT` already had) both call these now. All 43 ctest suites pass; independent review per this project's mandate is in progress as of this writing.

**`(surfage s64 testing)` — SRFI-64 test-suite API**

New pure-Scheme library following the existing `(surfage sN name)` convention (see `s1 lists`, `s27 random-bits`): `test-begin`/`test-end`/`test-group`/`test-group-with-cleanup`, `test-assert`/`test-equal`/`test-eqv`/`test-eq`/`test-approximate`/`test-error`, `test-skip`/`test-expect-fail` with `test-match-name`/`-nth`/`-any`/`-all` specifiers, full test-runner objects (`test-runner-null`/`-simple`/`-create`/`-current`/`-factory`, all `test-runner-on-*` callbacks, `test-result-ref`/`-set!`/`-remove`/`-clear`/`-alist`), `test-apply`, `test-with-runner`, `test-read-eval-string`. The default ("simple") runner's final summary prints `N passed, M failed[, ...]` and exits nonzero on failure, matching the `(if (> fail 0) (exit 1) (exit 0))` convention every file in `tests/*.scm` already hand-rolls — so migrating an existing test file to it is a drop-in replacement for ctest purposes, not a new convention. Motivated by 37 of the 53 files in `tests/*.scm` each independently defining their own copy-pasted pass/fail-counting `check` helper.

While implementing this, discovered that curry's `syntax-rules` macros are not hygienic for free identifiers when a macro defined inside a `define-library` body is used from outside that library: a macro template resolves helper-procedure names in the *use-site* environment, not the definition-site environment. Worked around by exporting the handful of otherwise-private helpers (`%run-assert`, `%run-compare`, `%run-approx`, `%run-error`, `%run-error-2`, `%run-group`) that public macro templates expand to directly — documented inline as internal, not part of the SRFI-64 API. This is a real limitation of curry's macro system worth fixing properly at some point; not attempted here.

**`(surfage s215 log)` — SRFI-215 central log exchange**

New pure-Scheme library: `send-log`, severity constants (`EMERGENCY` through `DEBUG`), `current-log-fields` and `current-log-callback` parameters. The default callback buffers up to 100 messages and replays them once the application installs its own callback, so log calls made before logging is configured aren't lost. Fills a real gap — curry had no logging facility at all before this.

### 1.11.0 — Add `(curry oop)`: Slim CLOS Layer 1 — classes, generics, multiple dispatch

New pure-Scheme library, `lib/curry/modules/curry/oop.scm`, no C changes: Layer 1 of the object-system design in `docs/thoughts/oop.md`.

- **`define-class`** with single or multiple inheritance and per-slot `#:init`/`#:accessor`/`#:mutable`/`#:type` options. Slots are **immutable by default** — the one deliberate departure from standard CLOS, chosen because an object whose state can be accidentally mutated is a worse fit for curry's physics/CAS domain than one that can't be, and immutable objects share freely across actors with no synchronization.
- **`define-generic`/`define-method`** with real multiple dispatch: method applicability and specificity ordering both go through a proper C3 linearization of the class hierarchy (the same algorithm Python, Dylan, and Raku use for multiple inheritance), not just a first-argument check. `call-next-method` walks the linearized method chain.
- **`make`/`slot-ref`/`slot-set!`**, plus introspection: `is-a?`, `class-of`, `subclass?`, `class-name`, `class-slots`, `class-precedence-list`.
- A **built-in type hierarchy** so generic functions dispatch on plain numbers, strings, symbols, etc. without any wrapper — adapted pragmatically to what's actually distinguishable via predicates that exist in this codebase today (there's no Scheme-visible `fixnum?`/`bignum?`/`flonum?` split, only at the C `val_t` tag level, so those collapse into `<integer>`/`<inexact-real>` here rather than literally reproducing the design doc's more granular aspirational tree).
- **Extending an existing procedure** (e.g. the primitive `+`) with methods for a user-defined type, while its original behavior is preserved as the fallback for every case no user method matches — verified specifically that plain `(+ 1 2 3)` keeps working after `+` has been extended for a user-defined `<poly>` type.

Verified against all six of the design doc's own suggested acceptance tests, plus a 31-assertion test file (`tests/oop_tests.scm`). Independent review (per this project's mandate for non-trivial Scheme code) found four real correctness bugs before this was called done, all fixed and covered by regression tests:

- Redefining a method appended a duplicate instead of replacing it, so re-evaluating a `define-method` — the ordinary REPL/script-reload workflow — left the *old* definition as the one dispatch actually picked, with the new one reachable (if at all) only via `call-next-method`. Fixed by comparing specializer lists via `eq?` identity (not `equal?` — classes are singletons, and structural comparison of two *different* class records could spuriously call them "equal") and replacing on a match.
- `#:init` expressions were evaluated once at class-definition time and shared `eq?` across every instance of the class — a mutable default like `#:init (make-hash-table)` would be the *same* table for every instance. Fixed by wrapping `#:init` in a thunk, re-evaluated fresh on every `make` call, matching how CLOS re-evaluates `:initform` per instance.
- The internal unbound-slot sentinel was directly importable (the module has no export list) and `slot-set!`-able, which would make `slot-ref` wrongly report an explicitly-set slot as still unbound. Fixed with an explicit rejection in `slot-set!`.
- `define-method`/`define-generic` on a name already bound to a non-procedure value (e.g. a plain number) silently clobbered it with a fresh generic function instead of raising a clear error.

Layers 2 (a VM-level polymorphic inline cache for hot dispatch paths) and 3 (wiring the numeric tower's existing C-level type dispatch through this same generic-function machinery) remain future work, not attempted here. `ctest` 45/45 (new `oop` test), `test_cli.sh` 67/67.

### 1.10.4 — Full-codebase security/correctness audit: memory safety, concurrency, numeric-tower bugs

A systematic bug-hunting audit (9 parallel independent reviews, each required to build and reproduce findings rather than just pattern-match) turned up 23 findings. This release fixes all of them, working through the list in priority order across many iterations, with every non-trivial fix reviewed independently at least once (several caught a flawed first attempt and required a second iteration — noted inline below where that happened) per this project's own review policy.

**`(curry mcp)` JWT auth — check-after-write stack buffer overflow in base64url decoding**

`b64url_decode()` (`modules/mcp/mcp_auth.c`, used by JWT bearer-token authentication for the MCP server's stdio/SSE transports) called `EVP_DecodeBlock()`, which writes exactly `(input_len)/4*3` bytes into the caller's destination buffer regardless of that buffer's real size, and only checked the result against the caller's capacity *after* the write had already happened. Every caller passes a small fixed-size stack buffer (e.g. a 256-byte signature buffer), and the decoded segment's length is fully attacker-controlled (it's a raw substring of the incoming, not-yet-authenticated bearer token) — a long enough token overflows the stack buffer before the size check ever runs. Confirmed with a standalone AddressSanitizer harness reproducing the old function's exact logic: a 4000-character token against a 256-byte destination SEGVs under the old code, and is cleanly rejected with the destination untouched under the fix.

Found in the same full-codebase audit as the other fixes in this file (flagged there as "not currently reachable given how it's called, but fragile — one buffer-size change away from exploitable"). Independent review confirmed that characterization precisely: the one live call path into this function (`mcp_auth_validate` ← the incoming `Authorization` header) already truncates to 255 bytes upstream in `mcp.c` before ever reaching `b64url_decode`, well under the 256-byte buffer's decode capacity — so this is not currently remotely exploitable through the live server, but is a real bug in a general-purpose auth-path helper that becomes exploitable the moment that upstream truncation length changes, moves, or a new call site is added without knowing to preserve the same invariant.

Fixed by computing the exact output size `EVP_DecodeBlock` will use and rejecting up front, before it's ever called, rather than after. Also tightened the scratch `malloc` to its exact required size (was a slightly-loose-but-always-sufficient `slen + 4`), added a missing `malloc` failure check, and a defensive underflow guard on the final length computation. Applied the same missing-`malloc`-check fix to a sibling code path in the same function (`jwt_validate`'s header/payload copies) that the review noted for consistency. ctest 44/44 (`mcp` 22/22, unaffected — the existing suite doesn't exercise JWT auth mode specifically, a coverage gap acknowledged rather than closed here), test_cli.sh 67/67.

**STM — missing post-read version re-check could let a transaction body observe a torn value**

`stm_tvar_read()` (`src/stm.c`, TL2-algorithm software transactional memory backing `atomically`/`tvar-read`/`tvar-write!`) checked a tvar's version before reading its value, but never re-checked it afterward — the standard TL2 read protocol is version-read, value-read, version-*re-read-and-compare*, and the third step was missing. `tx_commit()` applies a committing write by setting a tvar's value, then its version, while holding that tvar's lock — but readers never take the lock, so a commit landing in the exact window between a reader's version-load and value-load was invisible to it: the reader would see the pre-commit version paired with the post-commit value. Read-set validation at the reading transaction's own eventual commit would still catch that the tvar changed and force a retry — but only after the transaction body had already executed on the torn snapshot, which is exactly what per-read validation exists to prevent. Fixed by re-reading the version immediately after the value and retrying right away on any mismatch, closing the window (confirmed: version numbers for a given tvar are strictly increasing — serialized by that tvar's own lock, sourced from a monotonic global counter — so a mismatch can only mean an intervening commit, never a same-value coincidence short of 2⁶⁴ commits).

Found in the same full-codebase audit as the other fixes in this file. Reviewed independently, which confirmed the fix's correctness by close reading but also — honestly reported and preserved in the added test's comment rather than glossed over — found that the accompanying stress test (a shared `tvar` incremented by several actors, checking the final total) doesn't actually distinguish pre-fix from post-fix behavior: a transaction that's a single read-modify-write can only ever have a torn read discard itself via commit-time validation, never corrupt the final total. A test that truly isolates this specific window would need either a transaction body whose control flow diverges on torn data before ever reaching commit validation, or direct instrumentation of `stm_tvar_read` — both judged out of proportion for this fix. Kept as a concurrent-load correctness smoke test regardless. `actors` ctest 14/14 (new case added), full suite 44/44, test_cli.sh 67/67.

**Concurrency — work-stealing pool started worker threads before all deques were initialized**

`pool_init()` (`src/workpool.c`, the persistent Chase-Lev work-stealing thread pool backing parallel `map`/`reduce`/`for-each/par`) initialized each deque and started its worker thread in the same loop iteration — but every worker's steal loop scans *all* deques looking for work, not just its own, so a thread already running could race a steal attempt against `deque_init()` for a not-yet-reached index. TSan-confirmed real per C11's non-atomic `atomic_init` semantics, though not currently exploitable: the deque array is zeroed on allocation before any `deque_init` runs, and `deque_steal` checks `top >= bottom` before ever dereferencing the (`NULL` until initialized) backing buffer, so a steal reaching an uninitialized deque sees "empty" rather than corrupting anything — fragile, since that safety net depends on an implementation detail of the allocator rather than a documented contract, but not presently reachable as a wild read. Fixed by splitting into two sequential loops: initialize every deque first, only then start any thread — `pthread_create`'s happens-before guarantee (a universal pthreads/C11 requirement, the same one every program relies on to safely pass a thread's argument struct) means every worker thread sees every deque fully initialized by transitivity. Reviewed independently; confirmed no other order-dependent assumption in `pool_init`/`worker_loop` needed the same fix. TSan-clean across repeated parallel-`map` runs on a 200k-element list; ctest 44/44, test_cli.sh 67/67.

**Vectors/bytevectors/misc — the same missing-bounds-check bug class found in strings, chased down across three review rounds**

The independent reviews of the string bounds-checking fix (above) kept turning up the identical unguarded-index-cast pattern in sibling primitives, each round finding the next one. Rather than stop at "strings are fixed," followed it to ground:

- **Vectors/bytevectors** (live SIGSEGVs reproduced): `vector-copy`, `vector->list` (an information-disclosure read, not a crash — returned garbage heap contents as list elements instead of erroring), `vector-fill!`, `vector-copy!`, `bytevector-copy`, `bytevector-copy!`, `read-bytevector!`, `write-bytevector` all cast a possibly-negative or possibly-huge fixnum index straight to `uint32_t` with no check. Fixed via a new shared `validate_index_range()` helper (the non-UTF-8 sibling of the string fix's `string_range_to_bytes`) plus, for the two `-copy!` primitives' destination index, a parallel direct check — same technique throughout: compare the *widened* index against the length rather than the length narrowed to match a cast index, so an oversized fixnum can't wrap past the check.
- **Constructors** (live SIGSEGVs reproduced): `make-string`, `make-bytevector`, and `read-bytevector` had no size validation at all — `(make-string -1)` and `(make-bytevector -1)` both segfaulted; `make-vector` already had the right guard, these were missed. Fixed with the same negative/`> UINT32_MAX` rejection.
- **`integer->char`** (not memory-unsafe on its own, but produced an invalid Unicode value that could corrupt UTF-8 output wherever later encoded): now rejects negative, beyond-`0x10FFFF`, and surrogate-range (`0xD800`-`0xDFFF`) code points instead of silently accepting them.
- **`octonion-ref`** (live SIGSEGV reproduced, plus a bignum-index information leak): had no type check on its argument and no bounds check on its index, directly indexing a fixed 8-element array. Now type- and bounds-checked like the rest of the numeric-ref family.

One item flagged at low confidence and deliberately left alone: `src/vm.c`'s `OP_FIXTOCHAR` bytecode opcode has the same unguarded cast `prim_int_to_char` was just fixed for, but no compiler emission site for it was found anywhere in the tree — appears to be a dead/reserved opcode, not currently reachable from Scheme source.

Reviewed independently three times in sequence per CLAUDE.md's callout on array-bounds/off-by-one specifically — each round is what surfaced the next primitive family still exposed, until a final pass came back with only the one low-confidence dead-code item. Added regression coverage to `tests/r7rs_tests.scm` and `tests/numeric_ext_tests.scm` for every primitive fixed across all rounds. `scheme_r7rs` ctest 235/235 (was 208 before this whole investigation started), `numeric_ext` 363/363, full suite 44/44, test_cli.sh 67/67.

**Strings — missing bounds checks; one live SIGSEGV, one silent corruption bug**

`string-ref`/`string-set!` (`src/builtins.c`) had no index bounds checking at all, found in the same full-codebase audit as the other fixes in this file. `string-ref` could read past the end of a string's byte buffer (a leftover dead loop plus a second loop that could land its pointer exactly at the buffer end before unconditionally dereferencing it to decode a codepoint there); `string-set!` cast a negative index straight to `uint32_t` with no check first, wrapping it to a huge offset that `utf8_char_offset` — a helper that clamps its own internal walk safely, but doesn't tell its caller anything went out of range — then silently clamped to the buffer end, splicing the new character in at the wrong place instead of raising.

An independent review of the initial fix (scoped to just those two primitives) found the identical unguarded pattern in six sibling primitives, and reproduced a live crash: `(string-copy "abc" 1000 2)` segfaulted (an out-of-range start clamped to the buffer end while a smaller explicit end didn't, underflowing a length computation to ~4GB and driving a massive OOB `memcpy`), and `(string-copy! s -1 f)` produced silent data corruption (a negative index wrapped past a `uint32_t`-only overflow check). Fixed `string-copy`, `string->list`, `string-fill!`, `write-string`, `string->utf8`, `substring`, and `string-copy!` the same way, via a new shared `string_range_to_bytes()` helper that validates a `[start,end)` character range against the string's real character count — comparing the end index *widened* against the count rather than the count *narrowed* to match the index, specifically so an index larger than `UINT32_MAX` can't wrap to something small and slip past the check. `utf8->string` (byte-indexed, not character-indexed, so it doesn't go through the shared helper) and `string-copy!`'s destination index got the equivalent direct fix.

A second independent review of the widened fix confirmed it correct end to end, but flagged that the identical bug class is still live, untouched, in the vector and bytevector primitives (`vector-copy`, `vector->list`, `vector-copy!`, `vector-fill!`, `bytevector-copy`, and likely `bytevector-copy!`/`read-bytevector!`/`write-bytevector`) — reproduced further live SIGSEGVs and an information-disclosure read there. That family is fixed separately, see below.

Added regression coverage to `tests/r7rs_tests.scm` for every primitive touched (negative/out-of-range/multibyte cases, plus confirming the original string is left uncorrupted after a rejected `string-set!`). Reviewed independently twice per CLAUDE.md's callout on array-bounds/off-by-one specifically — round two is what caught the sibling-primitive gap round one left open. ctest 220/220 (`scheme_r7rs`, was 208), full suite 44/44, test_cli.sh 67/67.

**Surreal numbers — non-canonical construction and silent multiplication truncation**

Two bugs in `src/surreal.c` from the same full-codebase audit, both violating the canonical-form invariant (sorted descending by exponent, no duplicate exponents, no zero coefficients) the rest of the arithmetic — `sur_add`'s merge in particular — assumes every live `Surreal` object already has:

- `make-surreal` (and every other constructor) funneled through `from_arrays()`, which only filtered zero coefficients — it never sorted or merged duplicates. `(make-surreal (list (cons 0 1) (cons 2 3) (cons 0 4) (cons 1 5)))`, built directly from user-controlled Scheme data, produced a non-canonical object that would silently corrupt any later `sur_add` involving it. Fixed by having `from_arrays` always sort + merge before allocating, so every `Surreal` that exists is canonical by construction, not by caller discipline.
- `sur_mul` allocated a fixed `MAX_TERMS*MAX_TERMS` (4096)-sized scratch buffer and silently stopped writing cross-terms past that cap — multiplying two 70-term surreals (4900 cross-terms) returned a mathematically wrong, silently truncated product with no error. An initial fix removing the cap entirely was caught by independent review as introducing two new problems: a 32-bit `int` overflow in the `na*nb` size computation that decoupled the allocation size from the actual write count (a heap-buffer-overflow risk for large operands), and an O(n⁴) hang risk from unleashing the file's O(n²) insertion sort on an uncapped result with nothing else bounding term counts. Landed fix instead computes the product size widened to 64 bits and raises a clear error if it would exceed the cap, rather than either silently truncating (the original bug) or growing unbounded (the review-caught regression).

One narrower, out-of-scope gap independent review also flagged: `num_cmp` has no real total order for quaternion/octonion values (documented in its own code as "no total order — only equality is meaningful"), so a surreal built with quaternion-typed exponents could have duplicate exponents survive `sort_terms`'s insertion sort non-adjacent and go unmerged. This is a pre-existing `num_cmp` limitation affecting anything that sorts by number generally, not something this fix introduced; not addressed here.

Added regression coverage to `tests/numeric_ext_tests.scm`: canonicalization of out-of-order/duplicate input, zero-coefficient dropping after merge, a correct in-cap multiplication, and confirmation that an over-cap multiplication now raises instead of silently truncating. Reviewed independently twice (the term-cap removal was itself caught and revised by the second review) per CLAUDE.md's callout on numeric code specifically. `numeric_ext` ctest 359/359 (was 355), full suite 44/44, test_cli.sh 67/67.

**Sexagesimal — undefined behavior converting large-magnitude flonums**

`sex_get_digits()` (`src/numeric.c`, backs `number->string`'s `'neugebauer`/`'cuneiform` notation and the `(curry sexagesimal)` module) cast a flonum's integer part — still a `double` at that point — directly to `long` before handing it to GMP. A flonum whose magnitude exceeds `LONG_MAX`/`LONG_MIN` (e.g. `1e19`) makes that cast undefined behavior per the C standard. Found in the same full-codebase audit as the other fixes in this file. Fixed by using GMP's `mpz_init_set_d` directly on the double instead, which is documented to accept any finite magnitude with no intermediate fixed-width-integer cast. NaN/Inf are already rejected earlier in the function and the value is already forced non-negative before this point, so there's no NaN/Inf/`-0.0` edge case reaching the fix, and no behavior change for values that were already in-range. Reviewed independently per CLAUDE.md. Added regression cases to `tests/sexagesimal_tests.scm` spanning just past `LONG_MAX`, right at its boundary, and the pre-existing (unrelated, unaffected) 64-digit overflow fallback for extreme values like `1e300`. ctest 82/82 (sexagesimal), 44/44 (full suite).

**Security/correctness — public C module API silently truncated strings at embedded NUL bytes**

Curry strings are length-prefixed, not NUL-terminated at the language level — `(string #\a (integer->char 0) #\b)` is a legitimate 3-byte string. The public embedding API (`include/curry.h`, used by every loadable module) only exposed a strlen-based `curry_make_string(const char*)` and a bare-pointer `curry_string()` with no length accessor, so any module round-tripping binary or attacker/user-controlled data silently dropped everything after the first embedded NUL instead of erroring — a correctness bug in the ordinary case, and a data-integrity/security bug for any module treating the truncation point as significant. Found in the same full-codebase audit as the other fixes in this file. Added `curry_string_length()` and `curry_make_string_n(const char*, uint32_t len)` to the public API; `curry_make_string()` is now defined in terms of the latter. Fixed every call site across the tree that read or wrote data of a known byte length through the old strlen-based functions instead:

- **`(curry redis)`** — every RESP command argument built from a Scheme value (write side) and the bulk-string reply parser (read side) now carry the real length end to end. Verified against a live `redis-server`: a `redis-set!`/`redis-get` round trip of a string with an embedded NUL now round-trips exactly instead of truncating.
- **`(curry sqlite)`** — `TEXT` column reads now use `sqlite3_column_bytes` instead of strlen, and `sqlite-bind` now passes the real string length to `sqlite3_bind_text` instead of `-1` (strlen). Verified with an in-memory DB round trip.
- **`(curry ldap)`** — attribute values were already read via the length-aware `ldap_get_values_len`/`berval` (specifically because LDAP values, e.g. binary ones like `jpegPhoto`, aren't NUL-terminated), but the `bv_len` was then discarded by a strlen-based string construction. Now uses the real length.
- **`(curry mqtt)`** — a received message payload's tracked length (`paylen`, already captured at enqueue time) was discarded by a strlen-based string construction; MQTT payloads are explicitly allowed to be arbitrary binary. Now uses the real length.
- **`(curry http)`** — an HTTP response body's tracked length was discarded the same way; response bodies are frequently binary content types. Now uses the real length.

Reviewed independently per CLAUDE.md, given the change touches public API surface shared by every module. Added a regression test to `tests/redis_tests.scm` (live-server round trip) and a new `tests/sqlite_tests.scm` (registered in `tests/CMakeLists.txt`); ctest 44/44, test_cli.sh 67/67.

**Concurrency — `spawn` could silently hand an actor a wrong/stale captured value**

A correctness bug from the same full-codebase audit as the security fixes below, now fixed: a closure passed to `spawn` could still have an upvalue open into the *spawning* thread's live stack at the moment the new actor thread started running it. If the spawning thread was a tail-recursive loop reusing that exact stack slot for its next iteration (which TCO does by design), the actor could read the wrong value — no crash, no error, just silently wrong data. Confirmed on a plain release build with no sanitizer: 2000 actors spawned from a loop capturing the loop variable produced several actors reading a duplicated/skipped value across repeated runs.

Fixed in two iterations, the first of which review caught as itself wrong: closing the shared `Upvalue` object in place (the first attempt) froze the value for *every* closure sharing that same variable from the same still-live scope, not just the one being spawned — breaking ordinary same-thread code (e.g. a sibling closure over the same loop variable) that should still observe a later `set!`. The landed fix instead builds the actor a private, independent snapshot closure (`vm_snapshot_closure_for_escape`), leaving the original closure and anything else sharing its upvalues completely untouched. TSan-confirmed clean on both the original race and the sibling-closure regression; regression tests added to `tests/actors_tests.scm`.

One related, pre-existing, deliberately out-of-scope gap noted during review: a closure with open upvalues sent to another actor via a mailbox message *before* being spawned would have its upvalues force-read by the *receiving* thread, not the thread that opened them — this fix's synchronous-snapshot-in-the-spawning-thread approach assumes `spawn`'s caller is that owning thread, which mailbox-relayed closures violate. Not currently known to be reachable in practice; would need broader design work on what value kinds a mailbox should accept.

**Security — six memory-safety bugs from a full-codebase audit**

A systematic bug-hunting audit (9 parallel independent reviews, each required to build and reproduce findings rather than just pattern-match) turned up 23 findings ranging from confirmed crashes to minor UB. This release fixes the six most severe: memory-unsafe bugs reachable from ordinary Scheme code with no special build flags, several confirmed with ASan/a live crafted-input reproduction. The rest of the audit's findings (a real correctness bug in `spawn`+closures, GC/STM/workpool issues in experimental backends, `surreal.c`/sexagesimal/`string-ref` correctness bugs, and more) remain open — see the audit for the full list.

- **`bytevector-u8-ref`/`bytevector-u8-set!`** (`src/builtins.c`) had no index bounds check at all — `(bytevector-u8-ref (make-bytevector 4 0) 1000000)` segfaulted instantly. Now bounds-checked like `vector-ref`/`vector-set!`, raising `index-out-of-range`.
- **`%record-ref`/`%record-set!`/`%record-ctor`** (`src/builtins.c`) — the primitives `define-record-type`'s generated accessors compile down to — had no type check on the record/RTD argument and no field-index bounds check; both `(%record-ref 5 0)` and `(%record-ctor 5 1 2 3)` segfaulted. Now type- and bounds-checked. (Field immutability is still not enforced at this layer — see the code comment for why that's a separate, deliberately out-of-scope gap.)
- **`(curry vecdb)`** `vecdb-add`/`vecdb-search` never validated that a vector's length matched the database's declared dimensionality before reading exactly that many floats from it — an ASan-confirmed heap-buffer-overflow read. Both now raise a clear error on a dimension mismatch.
- **`(curry image)`**'s GIF LZW decoder used a fixed 256-byte-per-row dictionary buffer, but a chained dictionary entry's length is unbounded up to the table size (4096) — an ordinary large flat-color GIF (not just a crafted one) could overflow it. ASan-confirmed on a 4000×4000 solid-color GIF. Rows widened to the safe bound, plus an explicit clamp as defense in depth.
- **`(curry neo4j)`**'s PackStream decoder allocated (and immediately `memset`-committed) a bytevector/list sized from an attacker-controlled length header *before* validating it against the actual remaining message buffer — unlike the adjacent string-decode path, which already validated first. Crashed against a fake malicious Bolt server during the **unauthenticated** HELLO handshake; fixed to validate first, matching the existing string path.
- **`(curry mcp)`**'s JSON parser had no recursion-depth limit — unbounded stack recursion on deeply nested input, crashable via `mcp-serve`'s stdio transport (and pre-authentication over HTTP on some SSE-enabled deployments). The sibling `(curry lsp)` module was specifically hardened against exactly this; `mcp.c` now has the same `JSON_MAX_DEPTH` guard.

**Two audit items deliberately left open**

- **The interactive debugger's `next`/`finish` behavior around tail calls** (`src/debug.c`/`src/vm.c`) was investigated and a fix was built (tagging each `CallFrame` with a monotonic call-sequence number, bumped on every `OP_TAIL_CALL` frame reuse as well as every `OP_CALL` push, so `next` could distinguish "still the same activation" from "a tail call just replaced it"). Testing it against the existing named-let-loop debugger test, though, showed it broke correct, already-tested behavior: `next` stepping through a self-recursive loop (`count` → `lp` → `lp` → …) relies on exactly the same tail-call-frame-reuse mechanism as an ordinary cross-function tail call, and no rule was found that cleanly separates "should stop" (loop iteration) from "should skip" (a plain tail call elsewhere) without more clarity on the intended semantics than the audit finding provided. Reverted rather than ship a regression in working, tested behavior. Left as an open, documented question rather than a fix.
- **The generational GC backend's (`--gc generational`, experimental, non-default) write barrier not tracking actor-thread nurseries** was not attempted this release — lower priority since it's an opt-in backend, not the one any user gets without explicitly asking for it.

### 1.10.3 — Fix `.scc` cache never being written for GUI/`(exit)`-ending scripts

**`.scc` cache — GUI/`(exit)`-ending scripts now actually get cached**
- Same root cause as the `--timings` fix below, for the transparent
  `.scc` cache itself: the positional-script-file cache-miss loop only
  called `scc_write()` once, AFTER its read/compile/run loop returned —
  but a form whose `vm_run()` never returns to that loop (a `(curry qt6)`
  GUI script's `run-event-loop`, or any script ending in a plain `(exit)`)
  meant that line was never reached. Every GUI script, and every script
  ending in `(exit)`, was a full cache MISS on **every single run**,
  forever — exactly the class of program (slow GUI/script startup) the
  transparent cache exists to speed up.
- Fixed with the same `atexit()` pattern as the `--timings` fix: the loop
  now arms a pending-write fallback with everything compiled so far
  (including the in-flight chunk) right before that chunk's `vm_run()`
  call, so it's correct even if that call never returns. Explicitly
  disarmed after the loop's own normal-completion write (no double-write)
  and in the error handler for this block (so a genuine compile/runtime
  error never leaves behind a partial cache that a later
  unchanged-content run would wrongly treat as a complete, valid HIT).
- Regression coverage added to `tests/test_cli.sh`: a script ending in
  `(exit)` gets a working `.scc` written and hits on the next run, and a
  script that errors mid-execution leaves no `.scc` behind at all.

### 1.10.2 — Fix `--timings` never reporting for `(curry qt6)` apps

**CLI**
- `run-event-loop` (`modules/qt6/qt6.cpp`) calls C's `exit(3)` directly
  once the Qt event loop returns, deep inside `vm_run()` while a script is
  still executing — bypassing `main()`'s normal return path entirely.
  `--timings` on a GUI script (e.g. `examples/mandelbrot/mandelbrot.scm`)
  silently never printed its report, regardless of how the window was
  closed, since the report was only ever triggered explicitly at the end
  of `main()` and in the REPL's `,quit` handler.
- Fixed by registering `curry_timings_report` via `atexit()` once, early
  in `main()`, instead of calling it explicitly at each known exit point.
  `exit(3)` (unlike `_exit(2)`) always runs `atexit` handlers, so this
  catches every exit path uniformly — including ones inside C extension
  modules `main.c` has no visibility into — without needing to track down
  each one individually. Verified against `mandelbrot.scm`: closing the
  window now correctly prints the read/expand/compile/execute report.

### 1.10.1 — Transparent `.scc` cache: content-hash keyed, with HIT/MISS visibility

**`.scc` cache — content-hash keyed, with HIT/MISS visibility**
- The `.scc` bytecode cache (transparent — no `-c` needed, just
  `curry script.scm`) now validates against a content hash (FNV-1a 64 over
  the full source) instead of mtime + size. mtime survives things that
  don't change content (`git checkout`, `cp -p`, some editors'
  save-in-place), which could either falsely invalidate a good cache or,
  worse, look "unchanged" after a real edit — a content hash can't be
  fooled either way. On-disk format bumped to v4; an old-format `.scc` is
  cleanly treated as a miss and recompiled, not misread.
- HIT/MISS is now visible: `--timings` prints an extra `cache: HIT`/`MISS`
  line whenever a script run actually made a cache decision (not shown for
  `-e`/REPL, which don't use this cache at all) — addresses the exact
  failure mode Kaappi's postmortem flagged ("an invisible bytecode cache
  cost them real debugging hours").
- A real regression was found and fixed before landing: hashing requires
  reading the whole file, which drains a non-seekable, one-shot source
  like bash process substitution (`curry <(...)`, used by
  `tests/test_mcp.sh`) before the real compile pass gets to read it. Fixed
  by refusing to hash (and therefore never caching) anything that isn't a
  regular file, checked via `stat()` up front — which doesn't touch
  content — rather than via a doomed `fopen`+`fread`.
- Regression coverage added to `tests/test_cli.sh`: content-hash-not-mtime,
  changed-content invalidation, HIT/MISS line presence/absence, the
  process-substitution non-regression, and a hand-crafted stale/wrong-
  version `.scc` rejection case.

### 1.10.0 — Eval-elimination phase 3 complete, `--timings`, benchmark CI

**CLI — `--timings` pipeline report**
- New `--timings` flag prints a read/expand/compile/execute breakdown (ms)
  to stderr on exit, covering the REPL, `-e`, `-c`, and positional
  script-file (`.scc` cache-hit, cache-miss, and direct-run) paths.
  "expand" (macro-transformer application, timed at its `apply()` call
  site inside `compile()`'s dispatch) is a subset of "compile" time, not
  additional to it, so the report subtracts it out before printing —
  the four lines sum to the real total instead of double-counting nested
  work. Zero overhead when disabled (single branch per call site, same
  discipline as the existing closure profiler). See `tests/test_cli.sh`.
- A review finding was fixed before landing: the `-c` (compile-only) path
  was missing read/compile instrumentation entirely — only "expand" was
  wired up there, so `--timings -c` on a file using a macro silently
  showed `read`/`compile`/`execute` all at `0.000` while `expand` reported
  real nonzero time, misleadingly implying no compiler work happened.

**CI — benchmark suite with per-commit trends and a PR regression gate**
- `tests/bench_ci.scm` (previously written but never wired up) now runs in
  a new `.github/workflows/benchmark.yml` job on every push to `main` and
  every PR, via `benchmark-action/github-action-benchmark`. Pushes to
  `main` publish a new baseline point to the `gh-pages` branch; PRs compare
  against the stored baseline and fail (with a PR comment) if any
  benchmark regresses past 130% of baseline.

**Compiler — eval-elimination phase 3 complete**
- `with-assumptions` now compiles to native bytecode instead of punting to
  `(tree-eval '<form>)`. `(with-assumptions ((var assumption...) ...)
  body...)` desugars to a `let`/`dynamic-wind` nest mirroring the
  pre-existing `parameterize` codegen (same capture-old/set-new/restore
  shape), backed by three new primitives — `%assumption-flags`,
  `%assumption-set!`, `%assumption-restore!` — that read/OR-in/overwrite a
  `SymVar`'s assumption bits directly. Each clause's assumption keywords
  are resolved to a flag bitmask at compile time, so there's no runtime
  keyword-lookup cost.
  - One deliberate, documented behavioral improvement over the tree-walker
    found during review: if the same `SymVar` appears in two clauses of one
    `with-assumptions` form, the tree-walker's interleaved snapshot-then-set
    left a residual flag set after the form exited; the native codegen
    snapshots all clauses' original flags upfront, so a repeated variable
    is restored to its true original state. Locked in by a regression test.
- `define-rule`, `define-ruleset`, and `define-algebra` also now compile
  natively, completing eval-elimination phase 3 (`import`, `define-library`,
  and `library` remain permanently tree-walked by design — those bodies are
  load-time-only and never compiled). This closes two real, demonstrated
  bugs, not just a performance gap:
  - `define-algebra`'s auto-bound operator procedure always leaked into the
    global environment even when used inside a function body (e.g.
    `(define (f) (define-algebra 'myop ...) ...)` left `myop` callable at
    top level after calling `f` once), because `tree-eval` always evaluates
    against `GLOBAL_ENV`. When the operator name is a compile-time literal
    — `(define-algebra 'sym ...)`, the form used everywhere in practice —
    it now gets a real lexical binding, correctly local when used inside a
    function. A genuinely runtime-computed operator name has no way to get
    a real lexical binding in a slot-based compiled VM (the same
    fundamental limit as any `(define <computed-name> ...)`), so that rare
    case intentionally stays on the pre-existing `tree-eval` path.
  - `define-rule`/`define-ruleset` guard and template expressions
    referencing an enclosing lexical variable raised spurious
    `unbound-variable` errors, for the same `GLOBAL_ENV`-always reason.
  - A third, independent latent bug was found and fixed along the way in
    `compile_lambda`'s internal-define prescan: all three forms previously
    fell through to a generic fallback that blindly treated the form's
    second element as a bound variable name — the *pattern* for
    `define-rule`, the ruleset *name* for `define-ruleset`, the *operator
    expression* for `define-algebra` — reserving a bogus, permanently-
    uninitialised local slot (confirmed: for a quoted operator like `'sym`,
    this reserved a slot literally named `quote`, so a later bare
    reference to the special form `quote` inside the same body silently
    read back void instead of raising `unbound-variable`).
  - Review also caught that the compile-time-literal detection must compare
    via `akk_translate`, not a raw symbol check, so the Akkadian spelling
    of `quote` (`kīma`) takes the same fast path as `'`/`(quote ...)`
    instead of silently falling back to the always-global `tree-eval` path.
- Regression coverage added to `tests/sx_algebra_tests.scm` (49 assertions,
  up from 26): lambda-body/tail-position usage for all four forms
  (`with-assumptions`, `define-rule`, `define-ruleset`, `define-algebra`),
  independent and duplicate-clause restore, malformed-clause skipping in
  `define-ruleset`, the `quote`-slot corruption case, the Akkadian-`quote`
  case, and confirmation that the dynamic-operator-name fallback path is
  unchanged (not regressed) for both global- and local-referencing cases.

### 1.9.1 — Fix a 1.9.0 regression: segfault calling the actor-mailbox `receive` primitive

**Compiler**
- `(receive ...)` is ambiguous: it names both the R7RS special form
  (`(receive formals producer-expr body...)`) and — pre-existing in this
  codebase — the actor-mailbox primitive `receive` (arity 0–1, optional
  timeout). 1.9.0's native `receive` codegen (see 1.9.0 below) unconditionally
  compiled every `(receive ...)` call as the special form, so
  `compile_receive`'s unchecked `vcar(args)`/`vcar(vcdr(args))` segfaulted on
  `(receive)` and `(receive timeout)` — real code, e.g.
  `examples/solar-system-qt6.scm`'s actor loops.
- The two are fully disambiguated by argument count alone (the special form
  needs at least 2 forms after the keyword; the primitive takes 0–1), so the
  compiler now only takes the special-form path when at least two argument
  forms are present, falling through to an ordinary call — resolving
  `receive` to the primitive — otherwise.
- Regression coverage added to `tests/actors_tests.scm` for both the
  zero-arg and one-arg mailbox forms.

### 1.9.0 — Eval-elimination phase 3: native codegen for receive, define-record-type, define-syntax, and symbolic

**Compiler — retiring the tree-walker punt, one special form at a time**
- `receive`, `define-record-type`, `define-syntax`/`let-syntax`/`letrec-syntax`, and
  `symbolic` now compile to native bytecode instead of desugaring to
  `(tree-eval '<form>)` at runtime. Each of these punts had a real correctness
  bug behind it, not just a performance cost:
  - `receive` used inside compiled code resolved to the unrelated
    actor-mailbox `receive` primitive instead of its own special form, since
    the tree-walker had no `S_RECEIVE` case — well-formed R7RS `receive` was
    silently wrong or raised unbound-variable errors.
  - internal `define-record-type` always leaked its
    constructor/predicate/accessor/mutator bindings into the global
    environment instead of staying lexically local, because `tree-eval`
    always evaluates against `GLOBAL_ENV`.
  - `define-syntax` inside a compiled unit could fail with "apply: not a
    procedure" (macro not yet registered when the use site compiled) or leak
    into the global environment when used internally.
  - `symbolic` had the same internal-define leak as `define-record-type`.
- Fixing `define-syntax` surfaced a chain of deeper bugs along the way:
  reentrant-VM stack corruption in compile-time macro evaluation (reachable
  from the debugger's `,debug`/`p`), a `gc_inhibit_count` leak on a bad
  transformer expression, and `.scc` cache-hit replay silently losing
  top-level macros — now fixed by reconstructing `syntax-rules` transformers
  from serializable pattern/template data at runtime instead of re-evaluating
  source.
- Also fixed a real `.scc` identity bug surfaced while native-compiling
  `symbolic`: `define-record-type`'s record type descriptor (RTD) was
  serialized independently at each of its four use sites, so a `.scc`
  cache-hit reload produced four non-`eq?` RTDs and broke `%record-pred?`.
  `scc.c` gained explicit `T_RECORD_TYPE` (de)serialization, and the compiler
  now shares one RTD binding across all four generated closures.
- `eval.c` was split into `runtime.c` (exception/condition system,
  `dynamic-wind`, the JIT call-depth guard, and the `apply`/`apply_arr`
  trampoline shared by the VM/FFI/stdlib) and a slim tree-walker retained
  only for `library`/`define-library` bodies, which are never compiled.
- New internal primitives `%make-record-type` and `%rebuild-syntax-rules` are
  ordinary discoverable globals and now validate their arguments rather than
  crashing on misuse.
- Extensive regression coverage added across `tests/r7rs_tests.scm`,
  `tests/syntax_rules_tests.scm`, `tests/numeric_ext_tests.scm`,
  `tests/test_cli.sh`, and `tests/test_debugger.sh`.

**Qt6**
- Fixed a macOS regression where mouse press/release (drag-pan, double-click
  zoom) stopped responding while scroll-wheel events kept working:
  `QScrollArea`'s native `NSScrollView` doesn't get backed by a real native
  view until the window is actually shown, so a one-time `raise()` at
  window-creation time couldn't reliably fix the canvas's native z-order.
  The canvas is now re-raised on every `showEvent`.

### 1.8.4 — Language Server Protocol module, SRFI 149 macro extensions, module export enforcement

**Language Server Protocol** — new `(curry lsp)` module
- **`(lsp-serve)`** drives a Content-Length-framed JSON-RPC stdio
  server — the transport every LSP editor client speaks (VS Code,
  Neovim, Vim, Kate, Emacs). First milestone: real-time diagnostics
  (runs the actual reader over the buffer on `didOpen`/`didChange`),
  hover (special forms, builtins, Akkadian synonyms, from a table
  generated by `tools/gen-editor-syntax.py`), and completion (the same
  table plus local bindings found by structurally walking the reader's
  parsed output — not text scanning, so a comment or string can never
  produce a phantom binding).
- Hardened against a hostile or merely broken client: bounded
  `Content-Length` with a checked allocation, bounds-checked `\u`
  escape parsing (including UTF-16 surrogate pairs for astral
  cuneiform codepoints), a JSON-RPC nesting depth cap, and a guard
  against the reader's unbounded per-paren recursion — itself careful
  to recognize `#\"` / `#\;` character literals so they can't desync
  the guard's scan into skipping real nesting uncounted.
- `tests/test_lsp.sh` (27 assertions, wired into `ctest`) drives the
  module over its real stdio transport the same way `test_mcp.sh`
  already does for `(curry mcp)`. See `docs/reference/module-lsp.md`.

**Macros — SRFI 149 template extensions**
- **`(... template)` ellipsis escape** — lets a macro emit literal
  `...` (e.g. a macro that expands into another `define-syntax`).
- **Custom ellipsis identifiers** —
  `(syntax-rules ellipsis (literal ...) rule ...)`, freeing `...`
  itself to appear as ordinary literal data.
- **Vector patterns and templates** — `#(a b)`, `#(a ...)` match and
  generate vectors the same way list patterns already do, including
  ellipsis sub-patterns.
- 13 new assertions in `tests/syntax_rules_tests.scm` (42/42 passing).
  Documented in `docs/reference/language.md` under Special forms,
  alongside a note that `syntax-rules` remains intentionally
  unhygienic — this SRFI doesn't change that.

**Modules — real export enforcement**
- `define-library`/`library` export clauses were parsed and then discarded,
  so every binding in a library environment was importable regardless of
  what it declared exported — there was effectively no module
  encapsulation. `modules_import` now filters against the declared export
  list when one exists, falling back to export-everything for C modules and
  plain `.scm` files with no `define-library`/`library` wrapper, matching
  prior behavior there.

### 1.8.3 — Editor syntax highlighting, full Akkadian coverage, three bug fixes

**Editor support**
- **Syntax highlighting for Vim/Neovim, Kate (and every
  KSyntaxHighlighting consumer: KWrite, KDevelop, Qt Creator), and VS
  Code.** Generated from the actual runtime tables
  (`src/symbol_list.h`, `src/akkadian_names.h`,
  `DEF`/`cond_def`/`curry_define_fn` registrations across `src/*.c` and
  `modules/*/*.c`) by `tools/gen-editor-syntax.py`, so it stays in sync
  as builtins are added. Covers special forms, all builtins, Akkadian
  transliterated + cuneiform synonyms, Neugebauer sexagesimal literals,
  and cuneiform numerals — matching the reader's own priority rule that
  a lone cuneiform glyph resolves as a synonym while a
  single-space-joined multi-glyph run is a number. See `editors/README.md`.

**Complete Akkadian/cuneiform coverage**
- **Every C-level procedure and special form now has a working
  Akkadian and cuneiform synonym** — all 970 names across every
  `src/*.c` core file and every `modules/*/*.c` C extension (previously
  only ~25%, concentrated in the original R7RS core). New import-time
  aliasing mechanism (`akk_pr_lookup()` called from `modules_import()`)
  makes this possible for the first time: names that only exist inside
  a lazily-loaded module's own environment (every optional C module,
  and every Scheme `(curry ...)` library) get their synonyms installed
  at the point of import instead of never, since the previous
  mechanism only ever saw names already bound at global-startup time.
- Fixed a registration-order bug that silently dropped aliases for any
  core file registered late in `builtins_register()` (numtheory,
  condition, and any future addition), and 8 pre-existing cuneiform
  collisions where two unrelated procedures shared one cuneiform
  spelling, silently shadowing one of them.
- New `tools/check-akkadian-table.py` validates the whole table after
  every change (no duplicate translit/cuneiform strings, no embedded
  whitespace, all cuneiform codepoints in-block); 1011 rows, zero
  collisions.

**Bug fixes** (found incidentally while writing coverage tests, fixed on request)
- `json-stringify` segfaulted on a plain list (it treated any Scheme
  pair as a `(key . val)` alist entry unconditionally); now correctly
  distinguishes genuine alists (string/symbol-keyed) from plain and
  nested lists, rendering the latter as JSON arrays.
- `image-format` (plus `image-load`/`image-save`) segfaulted when
  passed the wrong argument type (e.g. an image object where a path
  string was expected) via an unchecked `curry_string()` call; all
  three now raise a clean, catchable error instead.
- `(eof-object)` returned void instead of the actual EOF value, so
  `(eof-object? (eof-object))` was `#f` even by its own English name;
  the constructor was still wired to a copy-paste placeholder.

### 1.40.0 - 2026-12-16

**Interactive debugger**
- **gdb-style debugger for VM-compiled code.** Breakpoints by function
  name (fire at frame entry) or `file:line`; set via `,break` /
  `,unbreak` / `,breaks` in the REPL, a repeatable `-b SPEC` CLI flag
  for scripts, or the new `(breakpoint)` procedure from source. At a
  stop: `step` / `next` / `finish` / `continue`, `bt`, `locals` (by
  name, including captured upvalues), `p <expr>` (live locals by name,
  anything else evaluated globally with full VM-state protection), and
  `q` to abort. `,debug <expr>` single-steps an expression. Costs one
  predicted-not-taken branch per dispatch when idle — same pattern as
  the minor-GC safepoint. The JIT tier is bypassed while armed so
  breakpoints always fire. Tree-walker code (`load`, `tree-eval`
  passthrough) is invisible to it; main thread only. See
  `docs/reference/debugger.md`.
- **Per-statement source lines.** 1.7.0's known limitation ("a bug on
  line 5 of a 10-line function reports the `define`'s line") is fixed:
  the reader stamps each cons cell with the line its datum starts on
  and the compiler consumes it, so error backtraces and the debugger
  both resolve to the exact sub-form. Plain-`let`/`let*` frames are now
  named after their enclosing function instead of `<anonymous>`.
- **`.scc` format v3.** Compiled bytecode now persists local-variable
  scope tables and upvalue names, so scripts running from the
  transparent cache debug identically to fresh compiles. Old caches are
  invalidated automatically (format version bump).
- **Fixed a nested-`vm_eval` stack corruption.** `vm_eval` never pushed
  its closure as the callee, so `pop_frame`'s `sp = slots - 1` return
  path consumed one slot of the caller's stack. Invisible at top level
  (the `frame_count == 0` path resets `sp`), corrupting when nested
  inside a running VM — which the debugger's `p` command is the first
  caller to do.

### 1.7.0 — Machine-legible errors, real backtraces, and a VM arity/JIT correctness pass

The headline of this release is diagnostics: errors finally carry a file,
line, call stack, and a stable machine-readable code instead of a bare
prose string. That work led straight into two serious correctness bugs —
one that could corrupt data silently on every wrong-arity or variadic
call through the bytecode VM, and one that crashed the process outright
on `(/ x 0)` — both fixed here, along with a five-commit chain closing a
JIT-only counter leak that review kept turning up one more instance of.
Also new: a `(curry logic)` module with six pluggable non-classical
logics, a `(curry sets)` module (multisets + logic-parameterized set
theories), Mandelbrot v6.0 with double-double navigation, and CI that
actually builds and tests the project on every push.

**Diagnostics**
- **Source location and real call-stack backtraces.** Errors previously
  printed a bare message with no file, line, or call stack —
  `condition-backtrace` was a literal stub returning `'()`. Errors now
  report `Error: ... \n  at <proc> (file:line)` chains, and
  `(condition-backtrace e)` returns the real frame list. Covers scripts,
  the REPL, `-e`, `-c`, and compiled `.scc` files (including nested
  lambda chunks). Known limitation: line accuracy is per-top-level-form,
  not per-statement — a bug on line 5 of a 10-line function reports the
  `define`'s line, not line 5.
- **Stable machine-legible error codes.** `(error-object-code e)` /
  `(condition-code e)` return a stable symbol (`'wrong-type-argument`,
  `'unbound-variable`, `'wrong-number-of-arguments`, `'not-a-procedure`,
  `'division-by-zero`, `'index-out-of-range`, `'stack-overflow`) at the
  ~30 call sites hit most often in practice, so tooling (an LSP, the MCP
  server, an LLM client) can match on a code instead of scraping prose.
  See `docs/reference/error-codes.md` for the registry and how to extend
  it — most of curry's ~540 raise sites remain uncoded by design.
- **Fixed a `SIGFPE` crash.** While wiring up `'division-by-zero`, found
  that `(/ 1 0)`, `(quotient 5 0)`, `(remainder 5 0)`, and `(modulo 5 0)`
  didn't raise a Scheme condition at all — they crashed the whole
  process. Raw C `/`/`%` on the fixnum path and GMP's `mpq_div` on the
  exact-rational path are both undefined behavior on a zero divisor.
  All four now raise cleanly.
- **Fixed `list?`/`length` hanging forever on circular lists.** Both now
  use Floyd's tortoise-and-hare; `list?` returns `#f` and `length` raises
  on a cycle, per R7RS, instead of spinning.

**VM correctness (the scary one)**
- **The bytecode VM never checked argument count.** `OP_CALL`,
  `OP_TAIL_CALL`, and `vm_run` set up a closure's local-variable window
  from however many arguments happened to be pushed, with no check
  against the closure's declared arity. A fixed-arity closure called
  with too few arguments silently read uninitialized stack memory for
  the missing parameters; called with too many, the extras were just
  abandoned. Worse: a variadic closure's rest parameter — `(lambda (a .
  rest) ...)` — ended up holding the raw last-pushed argument instead of
  a list. `(f 1 2 3 4)` bound `rest` to `2`, not `(2 3 4)`. Neither bug
  crashed or errored; both silently produced wrong values, which is why
  the full test suite kept passing. Fixed with one shared validation
  helper wired into all three call sites; wrong arity now raises
  `wrong-number-of-arguments` and rest-arg collection is correct.
- **The same bug, and the same fix, in the LLVM JIT fast path.** Once
  hot-swapped to native code (`-DBUILD_LLVM=ON`), a closure had no arity
  check either — `(g 1)` on a two-argument `g` returned a garbage value
  (a leftover stack slot) instead of raising. Fixed the same way, at all
  three JIT call sites.
- **That fix leaked a counter across caught exceptions.** Raising from
  inside a JIT-to-JIT call is now reachable (previous bullet), but
  nothing restored the JIT call-depth counter on `longjmp`, so a caught
  exception from nested JIT calls permanently inflated it — eventually
  pinning it at the depth limit and silently disabling the JIT fast path
  for the rest of the thread's lifetime. No crash, no wrong value, just
  a severe silent performance cliff. Fixed with the same save/restore
  pattern already used for the GC inhibit counter and shadow stack,
  wired into every place curry installs an exception handler — which,
  after three successive review passes each finding another hand-rolled
  site (`with-exception-handler`, `dynamic-wind`, `call-with-port`,
  `parameterize`, `with-assumptions`, the actor thread entry point, the
  parallel work-pool, `with-mutex`), turned out to be nineteen call
  sites, not the four the first pass assumed.

**New modules**
- **`(curry logic)`** — six first-class non-classical logics (classical,
  Belnap FOUR, fuzzy, intuitionistic, probabilistic, defeasible) behind
  one shared knowledge-base API (`kb-assert!`, `kb-close!`,
  `kb-consistent?`, forward-chaining rules).
- **`(curry sets)`** — multisets (hash-backed element→count bags) and
  set theories parameterized by any `(curry logic)` logic, so swapping
  the underlying logic changes what "membership" means.
- **`(curry random)`** — continuous probability distributions.

**R7RS compliance fixes**
- `string-copy!` no longer corrupts strings when source/destination
  character ranges have different UTF-8 byte widths.
- `substring` now uses Unicode character indices, not byte offsets.
- `(command-line)` is a thunk per R7RS §6.14, not a raise.
- Bytevector ports, `write-shared`, and `string-set!` width-change
  support added.

**Infrastructure**
- **CI.** `.github/workflows/ci.yml` builds and runs the full `ctest`
  suite on every push/PR, Ubuntu + macOS × Debug + Release. Previously
  the only workflow was CodeQL scanning — nothing actually built curry
  or ran its tests before merge.
- LDAP module is now opt-in (`BUILD_MODULE_LDAP` defaults `OFF`,
  Homebrew formula gained `--with-ldap`), matching how other heavyweight
  optional modules already behaved.
- Several generational-GC + JIT interaction fixes: JIT no longer bakes
  nursery pointers as IR constants under `--gc generational`, root
  registration is now lock-protected against concurrent minor GC, and
  `JitClosure` allocation is correctly pinned rather than nursery-placed.

**Mandelbrot v6.0**
- Double-double precision navigation (drag/zoom accumulate via two-sum),
  faithful to ~10²⁸ zoom depth; auto-perturbation, Julia set mode,
  adaptive iteration; several pan/zoom sign-convention fixes.

### 1.6.3 — Fix GC crash when calling (gc) after (import (curry qt6))

Patch release fixing a `SIGSEGV` at address `0x8` in Boehm's `GC_mark_from`
that occurred whenever `(gc)` was called after importing the Qt6 module.

**Bug fix**
- **`gc_register_root` bad `GC_add_roots` for pointee header** (`src/gc.c`):
  A second `GC_add_roots` call registered the first 8 bytes of the
  pointed-to heap object as a Boehm root.  Those 8 bytes are the `Hdr
  {type, flags}` field — a small integer on little-endian ARM64 (e.g.
  `T_COMPLEX = 8`).  The check `cur & ~3u` also incorrectly passed for
  fixnums (fixnum 2 encodes as `9`, and `9 & ~3 = 8`), registering
  near-null addresses as root ranges.  When Boehm scanned those "roots" it
  read from address `0x8` and crashed.  The slot registration at line 286
  (`GC_add_roots(slot, slot+8)`) is sufficient on its own — removed the
  broken second call.
- **`JitClosure.fn` hidden from Boehm** (`src/llvm/jit.cpp`, `src/eval.c`,
  `src/vm.c`, `src/object.h`): the JIT function pointer is now stored as
  `GC_HIDE_POINTER(fn)` and revealed at all four call sites with
  `GC_REVEAL_POINTER`, preventing Boehm's conservative scanner from
  mistaking JIT code addresses for heap pointers.

---

### 1.6.2 — Generational GC + LLVM JIT correctness fix

Patch release fixing a use-after-free when running `--gc generational` with
the LLVM JIT backend (`--llvm` / `-DBUILD_LLVM=ON`).

**Bug fixes**
- **JIT statepoints inhibit minor GC** (`src/llvm/codegen.cpp`): every
  allocating call emitted as an `llvm.experimental.gc.statepoint` now
  brackets itself with `curry_gc_inhibit_minor_jit` / `curry_gc_resume_minor_jit`.
  Previously minor GC could fire mid-statepoint while live nursery pointers
  sat in JIT alloca slots invisible to the collector, producing stale
  references and potential use-after-free.
- **`ExnHandler` saves inhibit counter** (`src/eval.h`): the `SCM_PROTECT`
  macro now saves `gc_inhibit_count` at `setjmp` time and restores it on the
  `longjmp` path.  Without this, a Scheme exception propagating through a JIT
  frame would skip the resume call, permanently elevating the inhibit counter
  and preventing future minor collections.
- **C-linkage inhibit wrappers** (`src/gc.c`, `src/gc.h`):
  `gc_inhibit_minor_fn`, `gc_resume_minor_fn`, `gc_inhibit_save`, and
  `gc_inhibit_restore` are new plain-C functions exposing the
  `_Thread_local gc_inhibit_count` counter to C++ and JIT callers.
  The existing `gc_inhibit_minor()` / `gc_resume_minor()` inlines are
  guarded by `#ifndef __cplusplus` and were no-ops in C++ translation units.

---

### 1.6.1 — GC header C++ compatibility fix

Patch release fixing a build regression for users building the Qt6 module.

**Bug fixes**
- `src/gc.h`: wrap `#include <stdatomic.h>` and the `_Atomic` extern declarations
  in `#ifndef __cplusplus` so Qt6's C++ translation units no longer see conflicting
  `_Atomic` qualifiers from both `<stdatomic.h>` and `<atomic>` (20 compiler errors
  on Homebrew Qt6).
- MQTT retain test: switched to QoS 1 so the broker acknowledgement is awaited
  before the subscriber connects; previously QoS 0 fire-and-forget caused a race
  between publisher and subscriber.
- Pre-push hook: `|| true` guard prevents `set -euo pipefail` from killing the
  script when the formula SHA256 is a placeholder (grep finds no hex string);
  also extended check to catch any non-64-char value, not just the zero sentinel.

---

### 1.6.0 — GC performance instrumentation and real-time benchmarking

**GC statistics**
- New atomic counters in `src/gc.c`: `gc_stat_minor_count`, `gc_stat_major_count`,
  `gc_stat_minor_total_us`, `gc_stat_minor_max_us`.
- Pause ring buffer in `src/gc_gen.c`: last 256 minor GC pause times (µs) for
  computing p50/p95/p99 without sorting full history.
- Boehm major GC counted via `GC_set_on_collection_event` callback.
- New builtins `(gc-stats)` and `(gc-stats-reset!)` expose all counters and the
  pause ring as a Scheme alist.

**`(gc-stats)` alist**

```
((minor-count . N) (major-count . N) (minor-total-us . N) (minor-max-us . N)
 (pause-ring . #(u64 ...))   ; last 256 minor pause times in µs
 (heap-size-bytes . N) (free-bytes . N) (nursery-used . N))
```

**GC robustness (gc-perf work)**
- Lock-free `pinned_add`: atomic fast path; mutex only on resize.  Eliminates
  contention on the pinned slot list under concurrent minor GC + parallel map.
- Minor GC safepoint at VM `L_DISPATCH`: deferred minor GC fires between bytecode
  instructions rather than mid-instruction, preventing corruption of live C locals.
- Pinned slot nulling: after each scan the full `[0, pinned_count)` range is
  zeroed so Boehm can reclaim dead pinned objects between major collections.

**Real-time benchmarking stack**

`tools/bench-stack/` — one-command Docker Compose observability pipeline:
```
bench.scm → MQTT (mosquitto) → Telegraf → InfluxDB → Grafana (live dashboard)
```
Watch benchmark runs live at `http://localhost:3000` while `bench.scm` publishes
results.  Dashboard panels: mean time by benchmark, p99 over time, minor GC
count per run, max pause gauge, comparison table (boehm vs generational).

Three benchmark suites:
- `tests/bench.scm` — core throughput + GC-specific workloads (short-lived alloc,
  medium-lived promotion, large-object bypass, write-barrier mutation, mixed)
- `tests/bench_heavy.scm` — longer warm-up, actor ring, larger allocation budgets
- `tests/bench_torture.scm` — stress suite (1M alloc loop, deep recursion, etc.)

**New documentation**
- [`docs/reference/benchmarking.md`](docs/reference/benchmarking.md) — benchmark
  suite reference: build prereqs, quick start, all suites and panels, MQTT event
  schema, writing custom benchmarks
- [`docs/reference/profiling.md`](docs/reference/profiling.md) — profiler
  reference: `**eval-profiler**` levels, `(curry profiling)` API, `,profile` REPL
  command, timing workflows and limitations

---

### 1.5.0 — Generational GC

Two-generation Cheney garbage collector available as `--gc generational`.

**Architecture**
- Gen0 (nursery): shared 2 MB `mmap` region with mutex-protected bump pointer.
  All non-pinned objects are born here.
- Gen1 (tenured): 128 MB `mmap` region. Live nursery objects are promoted
  here via Cheney copy during minor collection.
- Minor collection: stop-the-world Cheney copy of the nursery into tenured
  space. Includes dirty-card scan (remembered set), tenured walk for
  `T_ENV`/`T_SET`/`T_HASHTABLE` (whose value arrays live in Boehm memory
  outside the card-table range), pinned-object scan, and ext-scanner pass.
- Major collection: full Cheney copy of both nursery and tenured space into
  a fresh tenured region, triggered when tenured exceeds 85% fill.
- Write barrier: `GC_WRITE_BARRIER(obj, field, val)` macro marks 512-byte
  cards dirty; under Boehm and semispace compiles to a single store.
  Instrumented at all mutable sites: `set-car!`, `set-cdr!`, `vector-set!`,
  `force`, `parameterize`, parameter-object calls, upvalue closing in the VM.
- Safepoints: polling (`gc_stop_world` flag). Threads yield at nursery
  exhaustion, actor receive/send!, and between work items in the parallel pool.
- Thread cooperation: `gc_gen_thread_park`/`unpark` let workers and the
  parallel-map dispatch thread opt out of STW while blocked on condvars.
- Parallel map/reduce: `par_scan_roots` ext-scanner covers `elems[]`,
  `results[]`, and per-chunk `WorkItem` val_t fields during dispatch.
- `WorkPool` and `WorkItem` pinned via Boehm so raw C pointers in the
  work-stealing deque stay valid across nursery resets.
- Symbolic CAS nodes (`SymVar`, `SymFn`, `SymExpr`) pinned; their val_t
  fields scanned during minor collection.
- Dynamic VM registry: no longer capped at 64; grows on demand, so programs
  spawning more than ~47 actors on a 16-core machine no longer silently drop
  VM roots (was a use-after-free).

**New CLI flags**
- `--gc generational` — select the two-generation backend
- `--gc-nursery-size N` — set nursery size (default `2M`; supports `K`/`M`/`G`)
- `--gc-tenured-size N` — set tenured region capacity (default `128M`)

**`(gc-stats)` generational alist**

Returns `((minor-collections . N) (major-collections . N) (nursery-bytes . N)
(nursery-used . N) (tenured-used . N) (tenured-capacity . N) (pinned-count . N))`.

**Known limitation**

The tree-walking eval/apply interpreter keeps intermediate `val_t` values as C
locals not tracked by any GC root. A minor GC firing during a deep numeric
computation corrupts those locals. Workaround: `--gc-nursery-size 16M`. A
precise or stack-mapping approach is the planned fix.

**SICM**: 167/167 pass under Boehm (default); 93/167 under `--gc generational`
with the default 2 MB nursery, 93/167 with `--gc-nursery-size 16M` (the C-stack
limitation affects the remaining 74 tests regardless of nursery size).

---

### 1.4.1 — Mandelbrot polish + Tetrabrot explorer

**New example: `examples/tetrabrot.scm`** — Bicomplex (ℂ²) Tetrabrot explorer

The bicomplex number system ℂ(i₁,i₂) extends ℂ to four real dimensions by
adding a second imaginary unit i₂ that commutes with i₁.  The Mandelbrot
iteration w → w² + c in this algebra lives in ℝ⁴ and is called the Tetrabrot.

The explorer lets you navigate any 2D cross-section of the four-dimensional
parameter space interactively:

- **Axis-pair dropdown** — six choices (x₀×x₁ … x₂×x₃); the (x₀,x₁) slice
  is the ordinary Mandelbrot set
- **Fixed-axis sliders** — sweep the two non-displayed ℝ⁴ components through
  the range −2 … 2 to move the slice through the solid
- Full pan, zoom-to-cursor, palette, iteration count, bookmarks, and PNG export
  (same feature set as the Mandelbrot explorer)
- GPU-accelerated bicomplex squaring shader — runs at full resolution even at
  high iteration counts

**Qt6 module — three new dropdown procedures**

`dropdown-add-item! dd label` — append a new item to an existing dropdown
without rebuilding it.  Used by the bookmark system to grow the list as the
user saves views.

`dropdown-clear! dd` — remove all items.

`dropdown-count dd` — return the number of items currently in the dropdown.

**Qt6 module — `canvas-save-png!` bug fixes**

Two HiDPI rendering bugs fixed in `canvas-save-png!` on Retina/HiDPI displays
(device pixel ratio ≥ 2):

- *Quarter-image bug* — the off-screen FBO was rendered into only the
  upper-right quadrant of the saved PNG.  Root cause: `gl-shader-draw!`
  computed the physical pixel size as `device->width() × dpr`, which is correct
  for a `QWidget` (logical width) but double-scales for `QOpenGLPaintDevice`
  (already physical width).  Fix: read the viewport Qt set in
  `beginNativePainting()` via `glGetIntegerv(GL_VIEWPORT)` instead.

- *Blurry HUD text* — QPainter-rendered text (coordinates, zoom level) was
  blurry in the saved PNG because the glyph cache rasterised at 1× density.
  Root cause: `setDevicePixelRatio(dpr)` moves the DPR scale into the
  projection matrix, leaving `state->matrix` as identity, so
  `pixelToDeviceTransformDensity()` returns 1 and glyphs are upscaled 2×.
  Fix: use `setWindow(0, 0, lw, lh)` / `setViewport(0, 0, pw, ph)` instead,
  which puts the DPR scale into `state->matrix` directly.  `gl-shader-draw!`
  and `gl-shader-draw-arrays!` now derive `u_dpr` from the larger of the
  device DPR and the painter world-transform scale so both the on-screen
  (`QWidget`) and off-screen (`QOpenGLPaintDevice`) paths give the same result.

**Bug fixes**

- `examples/mandelbrot.scm`: `cadddr` replaced with `list-ref` (Curry does not
  export `cadddr`)

---

### 1.4.0 — Extensible CAS

**User-extensible rewrite engine (Phase 4a)**
- `define-rule` / `define-ruleset` / `apply-rules` — pattern-matching rewrite rules with optional guards
- `list-rules`, `clear-rules` — inspect and reset rule sets

**Algebra declarations and assumptions (Phase 4b)**
- `define-algebra` — declare operator commutativity, associativity, identity, inverse
- `with-assumptions` — temporarily attach domain flags (`positive`, `real`, `integer`, `nonzero`, `quaternion`) to sym-vars
- `assume!` / `retract!` / `can-assume?` — permanent mutable assumptions

**Polynomial machinery (Phase 4c)**
- `poly-gcd`, `poly-resultant`, `poly-pseudo-remainder`, `poly-factor` (Yun squarefree + Kronecker)
- `poly-roots` (companion-matrix eigenvalues for degree ≤ 8)

**Equation solving (Phase 4d)**
- `solve` — univariate polynomial and simple transcendental equations
- `solve-system` — linear systems via Gaussian elimination

**Risch integration (Phase 4e)**
- Rational function integration (partial fractions over ℚ)
- Log-polynomial extension: integrates `f(x)·log(g(x))` forms

**Special functions (Phase 4f)**
- Orthogonal polynomials: `legendre`, `assoc-legendre`, `hermite`, `hermite-prob`, `chebyshev-t`, `chebyshev-u`, `laguerre`, `assoc-laguerre`
- `spherical-harmonic` — Y_l^m(θ,φ)
- Gamma family: `gamma` (exact integers/half-integers, symbolic), `log-gamma`, `digamma`, `beta`
- Bessel: `bessel-j`, `bessel-y`, `bessel-i`, `bessel-k` (Maclaurin series for small x)
- Elliptic integrals: `elliptic-k`, `elliptic-e`, `elliptic-f`, `elliptic-pi`

**Extended series (Phase 4g)**
- `laurent` — Laurent series around poles; pole order detected via guarded substitution
- `puiseux` — Puiseux (fractional-power) series via t-substitution

**Bug fixes**
- `sx_simplify`: exact `n/0` now raises; exact `0/0` returns unevaluated node; float `a/0.0` returns IEEE ±∞
- `sx_series`: guarded against unhandled exceptions when coefficient evaluation encounters poles
- `bessel-k`: replaced asymptotic-only seeds (up to 20% error at x=1) with Maclaurin series for x≤8

### 1.3.1 — Housekeeping

**Packaging**
- RPM CPack generator added alongside DEB; `cpack` now produces both
  `curry-scheme_*.deb` and `curry-scheme-*.rpm` from the same build.
- CMake project and CPack version now derived from `src/version.h` (single
  source of truth).

**CLI**
- `--gc BACKEND` was missing from `--help`; now listed alongside `--gc-max-heap`.

**Bug fixes**
- Mandelbrot explorer: left-drag pan and zoom-to-cursor y-axis were inverted;
  drag event name typo caused pan to not register.

**Housekeeping**
- `scripts/` directory merged into `tools/`; all references updated.
- LLVM "Enabled" banner text cleaned up.
- `docs/guides/INSTALL.md` documents both `.deb` and `.rpm` packaging with
  dependency tables for each format.

---

### 1.3.0 — Cheney Semispace GC

First moving garbage collector.  The Boehm conservative GC remains the default;
pass `--gc semispace` at startup to activate the Cheney backend.

**New GC backend: `--gc semispace`**

- Two 32 MB semispaces with bump-pointer allocation.  On exhaustion, a
  stop-the-world Cheney copy evacuates all live objects to to-space and swaps
  the spaces.
- Precise root set: VM value stack, `GLOBAL_ENV`, per-object pinned list
  (Actor/TVar/Channel/Mailbox/Continuation), module-registry external scanner.
- Type-specific scanners for all 54 `ObjType` values including raw C pointer
  fields (`Closure::env`, `BcClosure::chunk/upvals`, `EnvFrame::parent`,
  `Module::env`, `Record::rtd`, `Upvalue::next`).
- **Pinned types** (allocated in Boehm, never moved): `Symbol`, `Bignum`,
  `Rational`, `Mpfr`, `Port`, `Actor`, `Mailbox`, `TVar`, `Channel`,
  `Continuation`, `Primitive`.

**New Scheme procedures**

- **`(gc-collect!)`** — trigger an immediate collection cycle.
- **`(gc-stats)`** — return a GC statistics alist: `collections`,
  `bytes-allocated`, `bytes-survived`, `from-used`, `space-size`,
  `pinned-count` (semispace); `heap-size`, `free-bytes` (Boehm).
- **`(gc-on-collection proc)`** — register a zero-argument post-collection hook.

**C API additions**

- `gc_alloc_pinned` / `gc_alloc_raw_pinned` vtable entries and corresponding
  `CURRY_NEW_PINNED` macros — allocate typed or untyped objects in Boehm,
  bypassing the semispace nursery.
- `gc_ss_register_ext_scanner` — register an external root-scanner callback
  for C modules that hold `val_t` in non-GC-managed structs.
- `T_CHUNK` (53) and `T_UPVALUE` (54) added to `ObjType`; `Hdr` header
  prepended to `Chunk` and `Upvalue` structs.

**Documentation**

- `docs/reference/gc.md` — full GC reference: backends, Scheme API, C API,
  performance notes.

**Test results**

All 27 ctest suites pass.  Core language suites (r7rs, r6rs, numeric_ext,
actors, dynamic_wind, syntax_rules, akkadian, sexagesimal) all pass under
`--gc semispace`.  SICM ODE-integration tests: 93/167 under semispace — a
known stale-pointer residual deferred to Phase 6 (generational GC).

---

### 1.2.6 — Security patch

- **Fix stack buffer overflow in `number->string` with `'neugebauer`/`'cuneiform`**:
  `SexDigs.int_digs` and `SexDigs.frac_digs` were declared with 32 entries but
  `mpz_to_base60_digits` could write up to 64, corrupting the stack for integers
  ≥ 60³² (~2.68×10⁵⁷). Arrays expanded to 64 entries. (Reported by internal
  security review of v1.2.5.)

### 1.2.5 — Babylonian/Sexagesimal Number System

**Sexagesimal (base-60) I/O** — first-class Babylonian arithmetic, faithful to
Otto Neugebauer's 1935 transcription conventions.

- **`#s` reader prefix** — Neugebauer literal notation in source code.
  Commas separate integer sexagesimal places; semicolons mark the radix point.
  `#s1;30` → exact `3/2`, `#s1,0,0` → `3600`, `#s1;24,51,10` → `30547/21600`
  (the YBC 7289 approximation of √2, accurate to six decimal digits, c. 1800 BCE).
  The semicolon is **not** treated as a delimiter inside `#s` literals.

- **Cuneiform Unicode reader** — Babylonian cuneiform numerals are valid tokens:
  - 𒁹 (U+12079 ASH) = 1–9 repeated strokes
  - 𒌋 (U+1230B U) = tens
  - 𒑊 (U+1244A) = zero placeholder (SHAR2 tenu)
  - Adjacent glyphs within a sexagesimal group are written contiguously;
    groups are separated by spaces. `𒁹 𒌋𒁹` → `71`.

- **`(number->string n 'neugebauer)`** — format any exact or inexact number
  in Neugebauer notation. `(number->string 3600 'neugebauer)` → `"1,0,0"`.
  Optional `#:places k` keyword argument limits fractional sexagesimal digits
  for flonums: `(number->string (sqrt 2) 'neugebauer #:places 3)` → `"1;24,51,10"`.

- **`(number->string n 'cuneiform)`** — format as cuneiform glyph string.

- **`(string->number s 'neugebauer)`** / **`(string->number s 'cuneiform)`** —
  parse Neugebauer or cuneiform strings to exact Scheme numbers.

- **`(current-number-notation)`** / **`(current-number-notation sym)`** —
  global notation parameter (default `#f` = decimal). Setting to `'neugebauer`
  or `'cuneiform` makes `display` and `write` emit numbers in that notation.

- **`(curry sexagesimal)` module** — pure Scheme convenience library:
  `rational->sexagesimal`, `sexagesimal->rational`, `hms->seconds`,
  `seconds->hms`, `dms->degrees`, `degrees->dms`, `cuneiform->neugebauer`,
  `neugebauer->cuneiform`, `sex:ybc7289`.

- **`#:keyword` symbols are now self-evaluating** — fixed in both the
  tree-walking evaluator (`eval.c`) and the bytecode compiler (`compiler.c`).
  `#:foo` no longer triggers "unbound variable".

- **Full UTF-8 lookahead for file ports** — `port_peek_char` now returns a
  complete Unicode codepoint (not just the first byte) enabling multi-byte
  cuneiform glyph dispatch in the reader.

- **Test suite** — 76 assertions in `tests/sexagesimal_tests.scm` covering
  reader literals, cuneiform parsing, `number->string`, `string->number`,
  round-trips, `current-number-notation`, and the `(curry sexagesimal)` module.

### 1.2.2 — Qt6 GPU extensions; 4D cave explorer; release tooling

**Qt6 module — 13 new bindings**

- **Key-up events** (`window-on-key-up!`, `canvas-on-key!`, `canvas-on-key-up!`):
  fire on physical key release only; Qt auto-repeat fake releases are filtered.
  Enables held-key state tables for smooth WASD movement.
- **Mouse capture** (`canvas-grab-mouse!`, `canvas-release-mouse!`,
  `canvas-on-grab-move!`, `canvas-mouse-grabbed?`): cursor-lock + relative-delta
  mode for first-person camera. Cursor hidden and warped back to canvas centre
  after each event; `canvas-on-mouse!` move events suppressed while grabbed.
- **Mouse move semantics**: move events now emit `'drag` when a button is held,
  `'move` on hover — previously always `'move`.
- **Resize callback** (`canvas-on-resize!`): `(lambda (w h) …)` fires from
  `resizeEvent`; use to resize FBOs or rebuild projection matrices.
- **Timer with delta-t** (`make-timer/dt`, `timer/dt-start!`, `timer/dt-stop!`):
  callback receives elapsed ms since last tick via `QElapsedTimer` for
  frame-rate-independent physics.
- **Clipboard** (`clipboard-text`, `clipboard-set-text!`).
- **GPU vertex buffers** (`make-gl-buffer`, `gl-buffer-update!`,
  `gl-shader-draw-arrays!`): upload `f64vector` or Scheme vector to GPU; draw
  with per-vertex attribute VBOs. Primitives: `'points`, `'lines`,
  `'line-strip`, `'triangles`, `'triangle-strip`, `'triangle-fan`. 16-element
  Scheme vector maps to `mat4` uniform.
- **Framebuffer objects** (`make-gl-framebuffer`, `gl-framebuffer-texture`,
  `gl-framebuffer-resize!`, `gl-shader-to!`): offscreen render-to-texture for
  post-processing passes; `gl-shader-to!` restores Qt's default FBO after drawing.

**naturalmaze — `examples/naturalmaze/`**

Multi-file 4D cave explorer (`make run` from the directory). Each `.scm` can
be independently compiled to bytecode with `make`.

- 16×16×4 maze: DFS spanning tree + 28 % extra passages for open-world feel,
  2×2 clearing rooms, ~22 % W-passage density between dimension layers.
- GLSL 330 DDA raycaster with pitch (look up/down), procedural cave textures:
  rock fbm, moss by wall height, hanging vines, per-cell fungi spots with
  per-biome glow colour and sin-pulse animation.
- Floor: earthy dirt, scattered mushrooms (5 hash candidates per cell), puddle
  reflections, W-rift mandala runes (pulsing ring + 6-spoke pattern) on cells
  with 4th-dimension passages.
- Ceiling: stalactite noise, slowly breathing bioluminescent patches.
- Four biomes by W-slice: amber / cyan / violet / crimson fungi glow.
- Dimensional ripple overlay during W-transitions (chromatic tint toward
  destination biome proportional to visual-W fractional part).
- Mouse-grab look, smooth WASD with wall-sliding collision, Q/E step through
  the 4th dimension, scroll-wheel W-step, minimap HUD with W-rift indicators.

**Release tooling**

- `.claude/commands/release.md`: `/release <version>` slash command — 5-checkpoint
  end-to-end pipeline (preflight → bump commit → tag + SHA256 → formula → brew verify).
- `.claude/hooks/pre-push` (symlinked to `.git/hooks/pre-push`): blocks push if
  `src/version.h`, Formula URL tag, Formula `version` field, or most recent git
  tag disagree, or if the sha256 is still the zero placeholder.
- `tools/release-verify.sh`: post-release brew verification (uninstall, tap
  update, reinstall, `curry --version` assert, smoke test).

**Bug fixes**

- Formula/curry.rb `version` field was `"1.2.0"` while the URL and
  `src/version.h` both said `1.2.1`; corrected. The pre-push hook now catches
  this class of drift automatically.
- Curry VM: 3-argument `(< a b c)` inside a top-level recursive function called
  repeatedly from a named-let loop silently receives a non-numeric value after
  enough iterations (`to_mpz` error). Worked around in `naturalmaze/world.scm`
  by splitting into two 2-argument comparisons; VM bug documented for future fix.
- `(load "file.scc")` parses bytecode as Scheme source text and errors on the
  magic header; `naturalmaze/main.scm` updated to always load `.scm` source.

---

### 1.2.1 — Pollard rho bug fixes; expanded test coverage

**Bug fixes**

- **Pollard rho infinite loop** (`src/numtheory.c`): two bugs caused `factor`
  to loop forever on semiprimes whose prime factors exceed the trial-division
  limit (100 000): (1) `factor_into` modifies its `mpz_t n` argument (reduces
  to 1 when done), so the recursive call `factor_into(f, ...)` was destroying
  `f` before `mpz_divexact(n, n, f)` could use it — dividing by 1 instead of
  the actual factor; fixed by saving a copy before recursing. (2) The batch
  product accumulator `q` was never initialised to 1 — `mpz_inits` zeroes
  everything, so every batch GCD returned n; fixed by explicit `mpz_set_ui(q,
  1)` at init and on each batch boundary.

**Tests**

- `tests/numtheory_tests.scm` (111 → 120 assertions): large-semiprime factoring
  (`(* 100003 100019)`, `(* 999983 999979)`), `factor` of 2²⁰, flonum
  `continued-fraction` input, three additional `best-rational-approx` cases.
- `tests/mpfr_tests.scm` (34 → 65 assertions): standard arithmetic dispatch to
  MPFR, `inexact` promotion inside `with-precision`, `number->string` on MPFR,
  binary radix fix (`(number->string 255 2)` → `"11111111"`),
  `floor`/`ceiling`/`truncate` MPFR dispatch, `mpfr-erfc`/`mpfr-hypot`/
  `mpfr-fma`, precision propagation in binary ops.

---

### 1.2.0 — arbitrary-precision floats (MPFR) and number theory

**New features**

- **MPFR arbitrary-precision floats** (`-DBUILD_MPFR=ON`, `src/mpfr_num.c`).
  Adds `T_MPFR` to the numeric tower with `(mpfr x [prec])`, constants
  `(mpfr-pi)`, `(mpfr-e)`, `(mpfr-phi)`, `(mpfr-log2)`, `(mpfr-euler)`,
  `(mpfr-catalan)`, `(mpfr-apery)`, and MPFR-specific transcendentals
  (`mpfr-gamma`, `mpfr-zeta`, `mpfr-erf`, `mpfr-erfc`, `mpfr-j0`, `mpfr-j1`,
  `mpfr-hypot`, `mpfr-fma`, …).  Dynamic precision via `(with-precision N body
  ...)` / `(call-with-precision N thunk)` / `(current-precision)`.  Selectable
  rounding mode via `(mpfr-rounding-mode 'rndn|'rndz|'rndu|'rndd|'rnda)`.
  Standard tower transcendentals (`sin`, `cos`, `exp`, `log`, `sqrt`, …)
  dispatch to MPFR when given an MPFR operand.

- **Interval arithmetic** (with MPFR): `make-interval`, `interval`,
  `interval-lo`, `interval-hi`, `interval-midpoint`, `interval-width`,
  `interval-contains?`.  Endpoints use directed-rounded MPFR for certified
  bounds.

- **Number theory library** (`src/numtheory.c`, always built — GMP only).
  Primality and factoring (`prime?`, `next-prime`, `factor`, `prime-factors`),
  arithmetic functions (`totient`, `carmichael`, `mobius`, `divisors`,
  `divisor-count`, `divisor-sum`, `perfect?`/`abundant?`/`deficient?`, `omega`,
  `big-omega`), modular arithmetic (`mod-expt`, `mod-inverse`, `jacobi-symbol`,
  `kronecker-symbol`, `legendre-symbol`, `extended-gcd`, `chinese-remainder`),
  combinatorial sequences (`fibonacci`, `lucas`, `binomial`, `multinomial`,
  `catalan`, `bernoulli`, `euler-number`, `stirling1`, `stirling2`, `bell`,
  `partition-count`), continued fractions (`continued-fraction`, `convergents`,
  `best-rational-approx`), and number predicates (`squarefree?`,
  `perfect-power?`, `smooth?`).

**Bug fixes**

- `number->string` for radix 2 (and any radix other than 8, 10, 16) on
  fixnum inputs incorrectly emitted decimal digits using `%ld`; now routes
  through `mpz_get_str` so every radix is honoured.

See `docs/reference/numeric-precision.md`.

---

### 1.1.1 — SRFI compatibility layer (surfage)

**New features**

- **`(surfage s1 lists)`** — SRFI-1 list library: `iota`, `any`, `every`, `remove`, `delete`, `fold`, `append-map`, `filter-map`, `flat-map`, `take`, `drop`, `take-while`, `drop-while`, `count`, `partition`, `last-pair`, `first`–`fifth`, plus re-exports of all list procedures already in the global environment.
- **`(surfage s27 random-bits)`** — SRFI-27 random-number source API: re-exports Curry's built-in xoshiro256+ implementation (`default-random-source`, `make-random-source`, `random-source-randomize!`, `random-source-pseudo-randomize!`, `random-source->random-integer`, `random-source->random-real`, `random-integer`, `random-real`) under the portable `(surfage s27 random-bits)` name.

Code using `(import (surfage s1 lists))` or `(import (surfage s27 random-bits))` is now portable across Curry, Guile, Chicken, Chibi-Scheme, and other implementations that follow the surfage naming convention.

---

### 1.1.0 — CL condition system · C FFI · STM · channels · spinors · tensor ops

**New features**

- **CL-style condition system** (`src/condition.c`, `(import (curry conditions))`): Common
  Lisp-style non-unwinding error handling. `handler-bind` installs handlers that run with
  the full call stack intact; `with-restarts` establishes named recovery points;
  `invoke-restart` jumps to a recovery option without unwinding; `handler-case` is the
  unwinding fallback. A condition type hierarchy (BFS over parent lists) lets handlers match
  by type family. `signal` returns normally if no handler claims the condition; `condition-error`
  signals then raises. `ignore-errors` returns `(values result-or-#f condition-or-#f)`.
  Built-in types: `error`, `warning`, `math-error`, `singular-matrix`, `no-elementary-form`,
  `gc-pressure`, and others. See `docs/reference/language.md` and `examples/conditions_demo.scm`.

- **General C FFI** (`-DBUILD_FFI=ON`, `src/ffi.c`, `(import (curry ffi))`): Call any C
  function from Scheme via libffi. `define-foreign-library` loads a shared library;
  `define-foreign` declares a typed function binding; `with-pinned-matrix` / `with-pinned-tensor`
  pass matrix/tensor data pointers to C with zero copying (no marshal overhead for BLAS etc.).
  Type system handles `int`, `uint`, `long`, `size_t` (and Scheme-style `size-t`), `double`,
  `float`, `c-ptr`, `string`, `bool`, and `void`. Requires `libffi-dev` on Linux,
  automatically found via Homebrew on macOS.

- **STM + CSP channels** (ported from cill): TL2 software transactional memory
  (`atomically`, `make-tvar`, `tvar-read`, `tvar-write!`, `retry`, `or-else`, `select`);
  CSP buffered channels with synchronous rendezvous (`make-channel`, `channel-send!`,
  `channel-recv!`, `channel-close!`, non-blocking `%channel-try-*`). All primitives in
  global env; `(curry stm)` adds `or-else` and `select` macros. See
  `docs/reference/concurrency.md`.

- **Spinor type** (`T_SPINOR=45`, ported from cill): Weyl (left/right-handed), Dirac, and
  Majorana spinors with correct SL(2,C)/Lorentz transform law. `make-spinor`, `spinor-ref/set!`,
  `spinor+/-`, `spinor-scale`, `spinor-transform`, `spinor-conjugate`, `spinor-adjoint`
  (Dirac γ⁰), `spinor-inner` (Hermitian), `spinor->list`.

- **Tensor index-structure operations** (ported from cill): `tensor-transpose` (axis
  permutation), `tensor-contract` (generalised trace over two axes), `tensor-einsum`
  (Einstein summation notation — `"ij,jk->ik"` for matrix multiply, up to 8 tensors).

**Build changes**

- `BUILD_FFI=ON` CMake option; requires `libffi-dev` / Homebrew libffi.
- Banner and `-v` output now show `(LLVM Enabled)` and `(FFI)` capability tags.
- `src/curry_ffi.h` replaces `src/ffi.h` (renamed to avoid collision with `<ffi.h>`).

---

### 1.0.1 — macOS arm64 LLVM release-build fix; CMake cleanup

**Bug fixes**

- **macOS arm64 TLS ABI mismatch** (Release build with `BUILD_LLVM=ON`): C++ translation units (`jit.cpp`) referenced `extern thread_local gc_nursery` and `g_jit_call_depth`, causing the linker to look for C++ TLS wrapper symbols (`_ZTW10gc_nursery`, `_ZTW16g_jit_call_depth`) that the C compiler never emits — only `$tlv$init`-style symbols. Fixed by routing C++ callers through plain `extern "C"` functions: `gc_alloc_impl()` in `gc.c` and `jit_depth_push()`/`jit_depth_pop()` in `eval.c`. TLS variables and their inline accessors are now hidden from C++ via `#ifndef __cplusplus`. Linux is unaffected (ELF TLS is C/C++ ABI-compatible).

- **Deprecated CMake SQLite target**: `SQLite::SQLite3` → `SQLite3::SQLite3` (new canonical name in CMake's FindSQLite3 module).

- **CMake syntax warning**: missing whitespace between the crypto option description string and `ON` in `CMakeLists.txt`.

---

### 1.0.0 — LLVM ORC v2 JIT backend; work-stealing thread pool; Qt6 confirmed

**New features**

- **LLVM ORC v2 JIT backend** (`-DBUILD_LLVM=ON`): hot `BcClosure` objects are automatically compiled to native ARM64 / x86-64 after 50 calls. The compiled version replaces the bytecode interpreter transparently. `(jit-compile! proc)` force-compiles immediately; `(jit-compiled? proc)` and `(curry-llvm-available?)` let Scheme code detect and drive JIT compilation. Typical speedups: ~6× for recursive functions, ~14× for tight named-let loops.

- **Persistent work-stealing thread pool** (Chase-Lev deques): `map` and `reduce` now dispatch through a pool of `hw_concurrency` worker threads that are created once at startup and parked on a condvar between jobs. Eliminates the ~1 ms per-call thread-spawn overhead of the previous approach. `for-each/par` is an explicit opt-in for parallel side-effects; `for-each` remains always sequential.

- **Qt6 6.x confirmed** alongside LLVM JIT in the same binary (`build-release`). The build script (`/Users/yvain/src/b`) now passes both `$(brew --prefix llvm)` and `$(brew --prefix qt@6)` in `CMAKE_PREFIX_PATH`.

**Bug fixes**

- **Nested parallel-map deadlock**: worker threads calling `map` on lists longer than the parallel threshold would submit nested work items and then block on the pool condvar — with no remaining workers to service those items. Fixed by adding a `_Thread_local bool pool_is_worker` flag; `prim_map`, `prim_reduce`, and `prim_for_each_par` fall back to sequential execution when called from inside a worker thread.

- **Park-broadcast race condition** in `pool_submit`: `n_parked` was read without holding `park_mutex`, so a worker could increment the counter and call `cond_wait` between the load and the broadcast, missing the wake-up permanently. Fixed by acquiring `park_mutex` before checking `n_parked`.

- **`jit-compile!` upvalue crash**: force-compiling a closure with captured upvalues via `jit-compile!` produced "unbound variable" errors because `prim_jit_compile` did not call `jit_wrap_upvals`, unlike the auto-JIT path in `maybe_jit_bcc`. Fixed; `jit_wrap_upvals` is now non-static so `builtins_curry.c` can reach it.

- **Stale bytecode cache** after binary rebuilds: `SCC_FMT_VER` bumped from `0x01` to `0x02` to force recompilation of all cached `.scc` files when the binary changes.

- **PLplot batch-mode hang**: `plinit()` in the plplot module defaulted to `plspause(1)`, causing every `plot-end` call to wait indefinitely for user input even with the `svg` headless device. Fixed with `plspause(0)` before each `plinit()`.

- **Qt6 font warnings on macOS**: test harness used generic font names (`"Sans"`, `"Monospace"`) that do not exist on macOS. Replaced with `"Helvetica"` and `"Menlo"`.

---

### 0.8.18 — Release-build call/cc and MCP SSE fixes

**Bug fixes**

- **`call/cc` — clang ARM64 dead-store elimination**: `cont->result = value` before `longjmp()` was silently eliminated by clang (ARM64 `-O2`) because `longjmp` is declared `[[noreturn]]` and the store appeared dead. Added `__asm__ volatile("" ::: "memory")` barriers in both `eval()`'s TCO loop and `apply()` before each `longjmp` on continuation invocation. Both tree-walker (`eval_call_cc`) and bytecode VM (`prim_call_cc`) paths also now use `*(volatile val_t *)&cont->result` to force a memory reload after `longjmp`, since clang constant-folded the non-volatile read to `V_VOID` at setjmp time. These issues only manifested in release builds; debug builds (`-O0`) were unaffected.

- **`call/cc` — tree-walker optimizer frame instability**: `eval_call_cc()` was split from `eval()`'s giant goto-loop into a dedicated `__attribute__((noinline))` helper so the setjmp frame is stable and all variables accessed in the longjmp path land in callee-saved registers.

- **`guard` / R7RS exception tests**: `guard`'s expansion via `call/cc` depended on working continuation capture; the fixes above unblock `guard`, `with-exception-handler`, `raise`, `raise-continuable`, and `error-object?` tests in `r7rs_tests.scm`.

- **MCP SSE keepalive — Boehm GC signal interruption**: `sleep(15)` in `handle_sse_get`'s keepalive loop was cut short by Boehm GC's stop-the-world signal (EINTR), causing a premature keepalive to be sent — which the SSE isolation test detected as session-1 data leaking to session-2. Replaced with `nanosleep()` + EINTR retry so the full 15-second interval is always observed.

---

### 0.8.17 — Clang/Linux build fixes

**Build fixes**

- Release builds with upstream LLVM Clang on Linux now pass `-fno-omit-frame-pointer`. Clang at `-O2` omits frame pointers for register pressure, which prevents Boehm GC's conservative stack scanner from walking frames correctly and causes use-after-free segfaults. Apple Clang is unaffected (it always preserves frame pointers for Instruments compatibility).
- `prim_call_cc` (`call/cc`): the local `ret` variable is now `volatile` and the function is marked `__attribute__((noinline))`. Without these, Clang's optimizer cached `ret` in a caller-save register across the `setjmp`/`longjmp` boundary, returning garbage on continuation invocation. Again, Apple Clang's AArch64 calling convention masked this on macOS.

---

### 0.8.16 — Phase 11: multi-DOF Lagrangian + Hamiltonian mechanics

**Core C fixes**

- `dot-product` now accepts up/down tuples (previously only handled linked lists and silently returned 0 for tuples).
- `(partial i)`: tuple-valued slots in the local tuple (coordinate, velocity) are now replaced with nested sym-var tuples so that Lagrangians can call `dot-product`/`ref` on them symbolically. For an up-tuple slot, returns a down-tuple of partial derivatives (the covariant gradient).
- `sx_simplify` SX_DIV: common numeric coefficients in `(c1·A)/(c2·B)` are now cancelled — e.g. `(2·px)/(2·m) → px/m`. This fixes Hamiltonian output and Hamilton equation simplification.
- `num_mul`/`num_add`/`num_sub` and `sx_neg`/`sx_add`/`sx_sub`/`sx_mul`: tuple check now fires before symbolic check, enabling scalar×tuple distribution throughout the CAS layer.

**`(curry sicm)` additions**

- `L-free-particle-nd`, `L-harmonic-nd`: n-DOF isotropic Lagrangians using `dot-product`.
- `L-central-rectangular`: central force in 2D Cartesian coordinates.
- `L-Kepler-polar`: Kepler problem in polar coordinates `(up r θ)`.
- `momentum`: selector for slot 2 of a Hamiltonian state `(up t q p)`.
- `Lagrangian->Hamiltonian`: Legendre transform for diagonal mass matrices. Computes mass coefficients from `∂(∂L/∂qdot)/∂qdot`, then builds `H = Σ pᵢ²/(2mᵢ) + V(q)`.
- `Hamilton-equations`: returns `(up dH/dp, −dH/dq)` at a Hamiltonian state.
- `make-Hamiltonian`: direct `T*(p) + V(q)` Hamiltonian constructor.
- `Poisson-bracket`: `{f,g} = Σ (∂f/∂qᵢ · ∂g/∂pᵢ − ∂f/∂pᵢ · ∂g/∂qᵢ)`.
- `commutator`: `[A,B]f = A(Bf) − B(Af)`.

**Tests:** `sicm_tests.scm` expanded from 35 to 55 assertions (added §§16–21: 2D harmonic oscillator EOM, Kepler EOM, 1D/2D Hamiltonians, Hamilton equations, Poisson bracket identities including `{q,p}=1`).

**Internal simplifications**

- `numeric.c`: `tuple_binop` / `tuple_unop` helpers replace copy-pasted element-wise loops in `num_add`, `num_sub`, `num_neg`. `UNPACK_QUAT` macro replaces a 4-line quaternion-or-scalar extraction at five sites.
- `symbolic.c`: 18 transcendental one-liners (`sx_sqrt` … `sx_csc`) replaced by `SX_UNARY` / `SX_UNARY_NUM` macro table — adding a new transcendental now takes one line.

---

### 0.8.15 — SICM module fixes and test coverage

**`(curry sicm)` bug fixes**

- `Lagrangian->V` was listed in the module header as a supported procedure
  but was never implemented. It now correctly extracts the potential energy
  from a Lagrangian by evaluating L at zero velocity (`V = −L(t,q,0)`),
  which works because kinetic energy vanishes when nothing is moving.
- `Lagrangian->T` previously required the potential function V to be passed
  explicitly as a second argument. It now derives V from the Lagrangian
  itself (`T = L + V`) and takes only L.
- `literal-function*` used `iota`, which is not implemented in Curry.
  Replaced with an explicit loop.

**Test coverage**

- `tests/sicm_tests.scm` expanded from 21 to 35 assertions, covering the
  previously untested procedures: `literal-function*`, `Lagrangian->V`,
  `Lagrangian->T`, `make-Lagrangian`, `square` on `down` tuples,
  `Euler-Lagrange-operator` with free particle and gravity Lagrangians, and
  numeric `Lagrange-equations` verified against an exact analytic solution.

**Refactoring**

- `src/scc.c`: extracted shared `load_chunks_from_file` helper from the
  near-duplicate `read_scc` and `scc_load_direct` functions.

**Documentation**

- `docs/pkg-design.md` — design evaluation and recommendation for the
  `curry pkg` package manager (registry model, lock files, environments,
  C extension handling, versioning, package identity, manifest format,
  security).

---

### 0.8.14 — Akkadian/CLI test suites; SCC cache GC bug fix

**Test suites**

- `tests/akkadian_tests.scm` — 205 assertions covering every entry in
  `akkadian_names.h` in both transliterated Akkadian (e.g. `šakānum`) and
  cuneiform (e.g. `𒁹`) forms, for all AKK_SF special-form synonyms and
  AKK_PR procedure aliases.
- `tests/test_cli.sh` — 30 shell-level assertions for CLI features:
  shebang handling in `.scm` files, `-c` compile-to-`.scc`, `-c -o`
  custom output path, `-c -x` executable flag (shebang prepend + chmod),
  combined getopt flags (`-xc FILE`), magic-byte detection for
  extension-less `.scc` files, `-l` load-before-eval, script argument
  passing via `command-line-args`.
- Both suites are registered in `tests/CMakeLists.txt` and run via
  `ctest`.

**SCC cache GC bug fix**

- `read_scc` and `scc_load_direct` allocated the `Chunk**` pointer array
  with plain `malloc`.  Boehm GC does not scan non-GC heap memory for
  interior pointers, so the `Chunk` objects could be collected while the
  run loop was still executing them.  This manifested as a non-deterministic
  `unbound variable: <garbled>` error on the second run of any script that
  triggered a GC collection mid-loop (reproducibly hit by the 274-chunk
  akkadian test suite).  Fixed by using `GC_MALLOC` for both arrays.

**Documentation**

- `docs/vm.md` — new Bytecode Cache section: `.scc` format, constant-pool
  tags, cache validation, and the `GC_MALLOC` requirement.
- `docs/akkadian-reference.md` — bumped to v0.8.14; added test-coverage
  section.
- `CLAUDE.md` — expanded test suite table.

---

### 0.8.13 — `.scc` bytecode cache; Qt6 scroll/click fixes

**Bytecode cache (`.scc` files)**

- Compiled `Chunk` arrays are now cached alongside their source as
  `<script>.scc`, skipping recompilation on subsequent runs when the
  source file's mtime and size are unchanged.
- Two-tier lookup: source-adjacent `.scc` first; falls back to
  `~/.cache/curry/<mirrored-abs-path>.scc` when the source directory is
  not writable (system-installed scripts, read-only mounts, etc.).
- Cache is invalidated automatically on any content change or Curry
  version bump.  One chunk per top-level form preserves
  macro-expansion semantics across the file.
- `src/version.h` extracted so the version string is shared between
  `main.c` and `scc.c` without repetition.

**Qt6 / mandelbrot fixes**

- `setAttribute(WA_AcceptTouchEvents, false)` prevents macOS from
  swallowing trackpad scroll events as native gestures before they reach
  `wheelEvent`.
- `canvas->raise()` fixes click hit-testing on macOS where the native
  `NSScrollView` sits above `QOpenGLWidget` in the z-order.
- `timer-start!` is now idempotent — calling it on an already-running
  timer is a no-op, preventing duplicate ticks.
- `request-render!` no longer spawns actors directly; it sets a
  `*view-dirty*` flag and lets the 16 ms render timer gate actual spawns,
  preventing an O(n) thread explosion on rapid mouse-move events.

---

### 0.8.12 — `case` compiled natively by the bytecode compiler

**`case` special form in the bytecode compiler**

- `case` was handled by the tree-walking evaluator but not by the bytecode
  compiler.  Any script using `case` inside a compiled lambda would fail with
  `unbound variable: case`.
- Fixed by adding `compile_case` to `compiler.c`, which desugars `(case key
  clause...)` into `(let ((%%case-key%% key)) (cond ...))` at compile time and
  recurses into the existing `compile_let` / `compile_cond` paths.  This gives
  correct tail-call semantics for free: a `case` in tail position compiles its
  matching body in tail position.
- All three clause forms are supported:
  - `((datum...) expr...)` — eqv? match via `memv`, body compiled in sequence
  - `(else expr...)` — unconditional fallthrough
  - `((datum...) => proc)` — calls `(proc key)` on a match

---

### 0.8.11 — REPL ,vm command: GC heap stats and VM introspection

**New REPL command: `,vm`**

- Prints a snapshot of the Boehm GC heap and VM execution state:
  - `heap:` — bytes currently in use vs total heap committed to the process
  - `alloc:` — total lifetime bytes allocated (monotonically increasing)
  - `gc:` — number of GC collection cycles completed since startup
  - `stack:` — current VM value-stack depth vs the 4096-slot ceiling
  - `frames:` — current call-frame depth vs the 256-frame ceiling
- Useful for spotting memory growth, GC pressure, or unexpectedly deep
  recursion without reaching for an external profiler.
- Implemented via `GC_get_heap_size`, `GC_get_free_bytes`,
  `GC_get_total_bytes`, and `GC_gc_no` from the Boehm GC public API.
- `,help` updated to list `,vm` alongside the existing commands.

---

### 0.8.10 — GC root fix for VM struct; vm_push overflow check; Qt6 exception safety

**Critical: VM struct protected from Boehm GC collection**

- `_Thread_local VM *vm` is not scanned by Boehm GC's conservative collector
  (TLS is not in the stack, globals, or register set that GC scans).  When any
  allocation inside a primitive (e.g. `vector`) triggered a collection cycle,
  Boehm GC could determine the VM struct was unreachable, collect it, and reuse
  the memory — overwriting `vm->sp` with zero.  The subsequent `vm->sp -= argc + 1`
  wrapped to `0xffffffffffffffxx`, causing a SIGSEGV on the next stack write.
  Fixed by allocating the VM struct with `GC_MALLOC_UNCOLLECTABLE` so GC scans
  its interior for live `val_t` references but never frees it.  `vm_free` now
  calls `GC_FREE` explicitly.

**`vm_push` overflow check**

- The inline `vm_push` in `vm.h` (used by `apply_arr` and `apply` in `eval.c`)
  had no bounds check, unlike the `PUSH` macro inside `vm_run`.  Added a call to
  a new `vm_stack_overflow()` function (noreturn, raises a Scheme error) when
  `vm->sp` reaches the stack ceiling.

**Public API: `curry_is_error` / `curry_error_message`**

- Two new functions added to `include/curry.h` and implemented in `src/api.c`:
  - `curry_is_error(v)` — returns true if `v` is a Scheme error object (`T_ERROR`)
  - `curry_error_message(v)` — extracts the string message from an error object,
    or `NULL` if the message is not a string

**Qt6: VM state save/restore and exception reporting**

- When a Scheme exception fires inside `curry_apply()` from a Qt callback,
  `longjmp` bypasses the VM's normal `vm->sp` restoration, leaving the stack
  pointer corrupted for all subsequent callbacks.  `SCHEME_CALL` now saves
  `vm->sp`, `frame_count`, and `open_upvalues` via `curry_vm_state_save` before
  each callback and restores them in the exception handler.  The same save/restore
  is applied directly in `paintEvent`.
- New `qt6_print_exn(where, exn)` helper prints a human-readable error message
  (using the new `curry_error_message` API) to stderr whenever a Scheme exception
  is caught at a Qt boundary.

---

### 0.8.9 — VM bug-fixes: exactness, guard, macro expansion, profiling, MCP SSE

**Constant pool exactness preserved**

- `chunk_add_const` used `num_eq` to deduplicate constants, which ignores
  exactness — `num_eq(2, 2.0)` returns true, causing flonum `2.0` literals to be
  silently replaced by fixnum `2` in the constant pool.  Replaced with `scm_eqv`,
  which respects type: `(eqv? 2 2.0) = #f`.  Fixes the Redis test suite where
  `zscore` expected a flonum but received a fixnum.

**`T_BCCLOSURE` in the `ObjType` enum**

- `T_BCCLOSURE` was only a `#define` in `vm.h`, not a member of the `ObjType`
  enum in `object.h`.  The `vis_proc` macro did not include it, so C extensions
  (e.g. the MCP module) could not recognise VM-compiled closures as procedures.
  `T_BCCLOSURE = 41` is now in the enum and `vis_proc` checks for it.

**`guard` compiled natively**

- `guard` was delegated to the tree-walking evaluator, so bindings introduced by
  `let`/`define` in the surrounding VM frame were invisible to the guard body
  (looked up in `GLOBAL_ENV` and raised "unbound variable").  `guard` is now
  desugared at compile time into `call/cc + with-exception-handler + cond`,
  allowing it to capture local upvalues correctly.

**Macro expansion at compile time**

- The compiler now consults `GLOBAL_ENV` for syntax transformers before
  attempting to compile a call.  If the operator is a `syntax-rules` macro,
  the transformer is applied at compile time and the result compiled.  Expansion
  errors are wrapped in a `(raise ...)` form so they surface at runtime with
  full context.  Fixes `syntax_rules` test cases that called macros from
  compiled (VM) code.

**BcClosure profiling**

- Profiling hooks (level 1 call-count, level 2 timed) are now wired into
  `OP_CALL`, `OP_TAIL_CALL`, and `OP_RETURN` in `vm.c`, and into the
  `vis_bcclosure` branch of `apply()`/`apply_arr()` in `eval.c`.  `CallFrame`
  carries a `prof_start_ns` field for level-2 timing.

**MCP SSE threads: `vm_init()` on entry**

- Each SSE connection spawns a `conn_thread` (pthread).  `gc_register_thread()`
  was called but `vm_init()` was not, leaving the thread-local `vm == NULL`.
  Any `tools/call` request that invoked a BcClosure dereferenced `vm->sp` →
  SIGSEGV.  `vm_init()` is now called immediately after `gc_register_thread()`
  in `conn_thread`.

---

### 0.8.8 — VM as primary engine; call/cc, parameterize, quasiquote in compiler

**VM is now the primary script execution engine**

- `main.c` now loads scripts through `compiler_compile + vm_run` per top-level
  form instead of `scm_load` (the tree-walker).  REPL, `-e`, and file execution
  all route through the bytecode VM.

**Thread-local VM state**

- `VM *vm` changed from a process-global to `_Thread_local`; each thread must
  call `vm_init()` before using `vm_run`.  Actor threads now call `vm_init()`
  at startup, fixing a data-race SEGFAULT when actors used compiled closures.

**`call/cc` as a first-class builtin**

- `call-with-current-continuation` and `call/cc` are now registered C
  primitives (`prim_call_cc`) rather than tree-walker special forms.  They
  work correctly when called from compiled (VM) code.
- `prim_call_cc` saves and restores `vm->frame_count`, `vm->sp`, and
  `vm->open_upvalues` around `setjmp`/`longjmp` so that a longjmp escaping
  nested `vm_run` frames leaves the VM in a consistent state.  The same
  save/restore was added to `prim_with_exception_handler`.

**`parameterize` compiled natively**

- `parameterize` is removed from the eval-delegate list and compiled by a new
  `compile_parameterize()` function that desugars it at compile time to
  `let + dynamic-wind`.  Local variables referenced in the body (e.g. a
  continuation `k`) are now captured as upvalues rather than looked up in
  `GLOBAL_ENV`, fixing "unbound variable" errors when `parameterize` enclosed
  a `call/cc`-bound variable.

**`quasiquote` in the compiler**

- The compiler now handles `` ` `` / `quasiquote` directly: it calls `expand_qq()`
  from `eval.c` to expand the template into ordinary list-construction code
  and compiles the result.  `expand_qq` is now a public symbol declared in
  `eval.h`.

**Multiple-values fixes**

- `OP_VALUES N` now produces a proper `T_VALUES` object instead of a plain
  list, so `call-with-values` can distinguish a single-list return from
  multiple values.
- `OP_CALL_WITH_VALUES` and the new `prim_call_with_values` builtin both
  unpack `T_VALUES` objects and spread the values as separate arguments to
  the consumer.

**`OP_TAIL_CALL` entry-depth guard**

- The non-`BcClosure` path of `OP_TAIL_CALL` was missing the `entry_depth`
  check that detects when a nested `vm_run` call has completed.  This caused
  a SEGFAULT (executing garbage as opcodes) whenever a primitive was in tail
  position inside a nested call.  The check is now present on all return paths.

**New test suite**

- `tests/dynamic_wind_tests.scm` (16 tests) covering `make-parameter`,
  `parameterize` (normal and escape-via-`call/cc`), nested `parameterize`,
  converter callbacks, and `dynamic-wind` ordering.

---

### 0.8.7 — VM robustness and BcClosure interop

**VM safety**

- Value stack overflow (`PUSH` with > 4096 entries) now raises a proper Scheme
  error instead of silently writing past the stack array.
- Call-frame overflow (> 256 nested calls) now raises a Scheme error at both the
  `vm_run` entry point and the `OP_CALL` dispatch site; previously the check
  printed to stderr and returned `void` without unwinding.

**BcClosure interoperability**

- `procedure?` now returns `#t` for compiled (`BcClosure`) procedures.  Previously
  only tree-walker closures, primitives, continuations, and traced values were
  recognised.
- `apply_arr` (the cross-engine dispatch used by `apply`, `map`, `for-each`, etc.)
  now correctly handles `BcClosure` callees by pushing arguments onto the VM stack
  and delegating to `vm_run`.  Previously a compiled lambda passed to `map` would
  raise "not a procedure".

### 0.8.6 — Bytecode compiler and VM

Curry now executes via a **stack-based bytecode VM** instead of the
tree-walking interpreter.  All top-level evaluation — REPL, `-e`, file
load — goes through the new pipeline.

**Compiler** (`src/compiler.c`)

- Single-pass AST → `Chunk` bytecode compiler; each `lambda` produces one
  `Chunk` object with a constant pool, byte stream, and line table.
- Variable resolution at compile time: local → upvalue → global.  Upvalue
  capture marks enclosing locals and emits `[is_local, index]` capture
  descriptors after `OP_CLOSURE`.
- Lambda bodies pre-scanned for internal `(define …)` forms; pre-declared
  with a sentinel depth of `-1` giving **letrec\*** semantics.
- All scope-forming constructs (`let`, `let*`, `letrec`, `do`, named `let`)
  compiled as **lambda calls** rather than inlined scopes, preventing
  slot-index collisions when they appear as call arguments.
- Full special-form coverage: `quote`, `if`, `begin`, `define`, `set!`,
  `lambda`, `let`, `let*`, `letrec`, `letrec*`, named `let`, `and`, `or`,
  `cond` (including `=>`), `when`, `unless`, `do`, `values`, `apply`.
- Akkadian/cuneiform synonyms translated via `akk_translate()` before
  dispatch — Akkadian source compiles identically to its English equivalent.

**VM** (`src/vm.c`, `src/vm.h`)

- Flat value stack of `val_t` (`VM_STACK_MAX` = 4096); call stack of
  `CallFrame` (`VM_FRAMES_MAX` = 256).
- Calling convention: callee at `slots[-1]`, args at `slots[0..N-1]`.
  `OP_RETURN` replaces the callee+args window with the result.
- **Tail-call optimisation**: `OP_TAIL_CALL` reuses the current `CallFrame`
  for `BcClosure` callees — `memmove` args over slots, reset `ip`.
  Non-`BcClosure` callables tail-call via `apply_arr()`.
- **Upvalue protocol** (same as Lua 5): open upvalues point into the live
  stack; `vm_close_upvalues` copies them to `Upvalue.closed` on scope exit.
- `OP_CLOSE_UP A` closes the upvalue for `frame->slots[A]` without popping.
  `OP_SLIDE N` drops N locals below TOS in one step (scope-exit cleanup).
- `vm_reset()` sanitises stack state after a caught exception.
- Interoperability: primitives and tree-walker closures are dispatched
  via `apply_arr()`; both engines share `GLOBAL_ENV`.

**Opcode set** (`src/opcode.h`, `src/chunk.c`)

70 opcodes covering constants, locals, globals, upvalues, stack
manipulation, full numeric tower arithmetic, comparison, pairs/lists,
strings/chars, type predicates, vectors, control flow, calls, closures,
apply/values, exception handling, and I/O.  New opcodes: `OP_SLIDE`
(scope cleanup) and a corrected `OP_CLOSE_UP` (slot-addressed, non-popping).

**Bug fixes during development**

- `end_compiler` was emitting `OP_VOID` before `OP_RETURN`, causing all
  lambdas to return void.
- `OP_JUMP_FALSE` / `OP_JUMP_TRUE` always pop their condition; spurious
  `OP_POP` instructions after them in `compile_cond`, `compile_when`, and
  `compile_unless` were removed.
- `cond =>` clause now `DUP`s the test before `JUMP_FALSE` so the test
  value survives the pop for the `(proc test)` call.

**Documentation**

`docs/vm.md` — full architecture reference: calling convention, TCO,
upvalue open/closed protocol, compiler scope model, special-form
compilation strategies, complete opcode table, known limitations.

### 0.8.5 — Quaternion trig, non-commutative CAS, Akkadian expansion

**Quaternion numeric tower — transcendental functions**

All nine transcendental functions now handle quaternion arguments. Every `q = a + v̂·‖v‖` is embedded in the complex plane spanned by `{1, v̂}`, the complex formula is applied, and the result is reconstructed:

- `sin`, `cos`, `sinh`, `cosh`: direct closed-form in the {1, v̂} plane
- `tan`, `tanh`: routed through sin/cos
- `asin`, `acos`, `atan`: complex embedding via `z = a + ‖v‖·i`, apply formula, reconstruct
- `asinh`, `acosh`, `atanh`: extended condition covers quaternion alongside complex
- `exp`, `log`, `sqrt`: new quaternion branches using `quat_assemble()` helper
- `abs(quaternion)` now returns the Euclidean norm `√(a²+b²+c²+d²)` (previously returned the quaternion unchanged)
- `num_sub` and `num_div` (Hamilton right-division `a·conj(b)/‖b‖²`) were missing quaternion branches — added

Euler's identity `exp(πv̂) = −1` holds for any unit pure-imaginary quaternion `v̂`. The Pythagorean identity `sin²(q)+cos²(q) = 1` holds for all quaternions.

**Symbolic CAS — non-commutative products**

- `SYM_ASSUME_QUATERNION` flag on `sym-var`: `(sym-var 'q 'quaternion)` declares a quaternion-valued variable
- `SX_NCMUL` operator: an ordered, non-commutative product node. `sx_mul()` routes to `SX_NCMUL` whenever any operand is a concrete quaternion/octonion or a quaternion-flagged sym-var
- Real scalars (fixnum/flonum/bignum/rational) commute out as a leading coefficient; all other factors maintain left-to-right order
- Differentiation: ordered product rule — `∂(f₁·f₂·…·fₙ)/∂x = Σᵢ f₁·…·(∂fᵢ/∂x)·…·fₙ`
- `expand`: `expand_ncmul2()` recursively distributes NC products over sums, so `(q+p)²` yields four terms (`q²+qp+pq+p²`) rather than the commutative three
- Integer exponent expansion (`expt q n`) uses NC multiplication when the base is quaternion-flagged
- `num_is_zero`, `num_is_one`, `num_cmp` extended for quaternions so simplification rules fire correctly on quaternion coefficients

**Akkadian / cuneiform**

- `sym-assumption?` → `ṣimdat-la-idûm?` / `𒋻𒉡𒅆?` ("decree of the unknown?")
- Assumption keywords accepted in both English and Akkadian in `sym-var` and `sym-assumption?`: `ṣīrum`/real, `damqum`/positive, `lemnûm`/negative, `nikkassum`/integer, `la-ṣifrum`/nonzero, `rebûm`/quaternion

**Quaternion builtins — previously unregistered procedures now exposed**

- `quaternion-w`, `quaternion-x`, `quaternion-y`, `quaternion-z` — component accessors
- `quaternion-norm` — Euclidean norm `√(w²+x²+y²+z²)`
- `quaternion-conjugate` — `a−bi−cj−dk`
- `quaternion-normalize` — unit quaternion
- `quaternion-inverse` — `conj(q)/‖q‖²`
- `quaternion+` — variadic addition
- `quaternion*` — variadic Hamilton product
- `quaternion-rotate-vector` — rotate a 3-vector by a quaternion via `q·v·q⁻¹`
- `conj` generic now delegates to quaternion conjugate (previously fell through to no-op)
- `eqv?` and `equal?` now compare quaternions by component value, not pointer identity

**Symbolic CAS — additional simplifications**

- Like-term collection in sums: `(+ q q)` → `(nc* 2 q)`, `(+ (* 3 q) (* -3 q))` → `0`; works for commutative (`*`) and non-commutative (`nc*`) products alike
- NC product scalar folding: real-embedded quaternion `a+0i+0j+0k` folds into its real scalar part within `nc*`; a scalar of −1 folds into negation: `(* -1 q)` → `(- q)`
- NC integration factoring: leading and trailing constant quaternion factors are extracted around the integral of the variable-dependent middle block, preserving left-to-right order

**Tests**

300 assertions in `tests/numeric_ext_tests.scm`; new sections cover quaternion builtins (accessors, norm, conjugate, normalize, inverse, +, *, rotate-vector), corrected `conj`/`eqv?`/`equal?` behavior, and CAS simplifications (like-term collection, −1 folding, NC integration factoring).

### 0.8.4 — GPIO interrupts and Akkadian completeness

**GPIO interrupt support** (`(curry rpi)` module):

- `gpio-open` now accepts `'rising`, `'falling`, and `'both` as direction modes, configuring a line for libgpiod edge-event monitoring instead of plain input/output.
- **`(gpio-wait-edge handle [timeout-ms])`** — blocking wait for a GPIO edge using `poll()` on the libgpiod event fd. Returns `'rising`, `'falling`, or `#f` on timeout. Pass `-1` (default) to wait indefinitely. Designed to be wrapped in `spawn` for async use.
- **`(gpio-watch handle proc)`** — spawns a background C thread that calls `(proc edge timestamp-ns)` on each interrupt. The Scheme callback is kept alive as a Boehm GC root for the lifetime of the watcher. Returns a watcher handle.
- **`(gpio-unwatch watcher)`** — signals the watcher thread via a stop-pipe, joins it, removes the GC root, and frees the struct.
- **`(watcher? v)`** — predicate.

**Akkadian/cuneiform completeness** — ~69 new transliterated and cuneiform aliases added to cover all R7RS procedures introduced in v0.8.3 (plus several from v0.7.7 that were missing):

- Arithmetic: `square` (*mitḫartum*), `exact-integer?`, `truncate/`, `truncate-quotient`, `truncate-remainder`, `exact-integer-sqrt` (*ibum-kinattu*)
- I/O: binary port procedures (`read-u8`, `write-u8`, `peek-u8`, `u8-ready?`), `read-string`, `read-bytevector`, `write-bytevector`, file operations (`file-exists?`, `delete-file`, `call-with-input-file`, `call-with-output-file`, `with-input-from-file`, `with-output-to-file`)
- Strings: all ordering comparators (`string<=?` through `string-ci>=?`), `string-set!`, `string-copy!`, `string-for-each`, `string-fill!`, `string-foldcase`, `string->utf8`, `utf8->string`
- Bytevectors: complete suite (`make-bytevector`, `bytevector`, `bytevector-length`, `bytevector-u8-ref`, `bytevector-u8-set!`, `bytevector-copy`, `bytevector-copy!`, `bytevector-append`)
- Characters: all comparators (`char=?` through `char>=?`), all case-insensitive variants, `digit-value`, `char-foldcase`
- Vectors: `vector-append`, `vector-copy!`
- Process context: `get-environment-variable`, `get-environment-variables`, `emergency-exit`
- Time: `current-second`, `current-jiffy`, `jiffies-per-second`
- Error objects: `error-object-message`, `read-error?`, `file-error?`
- Lists: `make-list`

**Internal**: `src/builtins.c` split into `src/builtins.c` (R7RS standard procedures) and `src/builtins_curry.c` (CAS, vector calculus, quantum, surreal, quadrature extensions). `defprim()` made non-static for cross-file use.

---

### 0.8.3 — R7RS compliance gap-fill and RPi test suite

**R7RS compliance** — ~50 new procedures filling the remaining gaps in `(scheme base)`, `(scheme char)`, `(scheme file)`, `(scheme process-context)`, `(scheme time)`, and `(scheme write)`:

- **Arithmetic**: `square`, `exact-integer?`, `truncate/`, `truncate-quotient`, `truncate-remainder`, `exact-integer-sqrt`
- **Characters**: `char<=?`, `char>?`, `char>=?`, `char-ci=?`, `char-ci<?`, `char-ci>?`, `char-ci<=?`, `char-ci>=?`, `digit-value`
- **Strings**: `string<=?`, `string>?`, `string>=?`, `string-ci=?`, `string-ci<?`, `string-ci>?`, `string-ci<=?`, `string-ci>=?`, `string-upcase`, `string-downcase`, `string-set!`, `string-copy!`
- **Bytevectors**: `bytevector`, `bytevector-copy`, `bytevector-copy!`, `bytevector-append`
- **Vectors**: `vector-append`
- **I/O**: `flush-output-port`, `char-ready?`, `u8-ready?`, `read-u8`, `peek-u8`, `read-string`, `read-bytevector`, `read-bytevector!`, `write-u8`, `write-bytevector`, `write-simple`, `delete-file`, `call-with-input-file`, `call-with-output-file`, `with-input-from-file`, `with-output-to-file`, `file-exists?`
- **Process context**: `get-environment-variable`, `get-environment-variables`, `emergency-exit`
- **Time**: `current-second`, `current-jiffy`, `jiffies-per-second`
- **Error handling**: `error-object-message` alias (both names accepted), `read-error?`, `file-error?`; `scm_raise` now tags read/file errors correctly; `open-input-file` / `open-output-file` raise `file-error` instead of returning `#f`

**RPi test suite** (`tests/test_rpi.scm`): predicate and type-error tests always run; hardware sections (`gpio-open`, `i2c-open`, `spi-open`, `pwm-open`) skip gracefully when device nodes are absent — passes on CI and on Pi hardware alike.

---

### 0.8.2 — CAS Phase 7: assumptions + exotic limits

**Assumption flags on symbolic variables:**

`(sym-var 'x 'positive)` (and `'negative`, `'real`, `'integer`, `'nonzero`) stores a domain assumption in the variable's flag word. Assumptions unlock targeted simplification rules:

- **`(sym-var 'x 'positive)`** — `|x| → x`, `√(x²) → x`, `log(xⁿ) → n·log(x)`, `sign(x) → 1`
- **`(sym-var 'x 'negative)`** — `|x| → −x`, `sign(x) → −1`

```scheme
(define xp (sym-var 'x 'positive))
(abs xp)                          ; => xp
(simplify (sqrt (expt xp 2)))     ; => xp
(simplify (log (expt xp 3)))      ; => (* 3 (log x))
(sym-assumption? xp 'nonzero)     ; => #t  (implied by positive)
```

**`(sign x)`** — new sign function; evaluates numerically on constants and simplifies to `1`/`-1` with assumption flags. Output renders in both `sym->infix` and `sym->latex`.

**Exotic indeterminate limits:**

All four classical indeterminate forms now resolve:

```scheme
(symbolic x)
(limit (* x (log x)) x 0.0 'right)          ; => 0    (0·∞)
(limit (expt x x)       x 0.0 'right)       ; => 1    (0⁰)
(limit (expt x (/ 1 x)) x +inf.0)           ; => 1    (∞⁰)
(limit (expt (+ 1 (/ 1 x)) x) x +inf.0)    ; => e    (1^∞)
```

Algorithm: `0·∞` rewrites as a ratio and applies L'Hôpital; power forms rewrite `f^g` as `exp(g·log(f))`, take the limit of the exponent, then exponentiate. A new internal `sx_ratio_simplify` function cancels the L'Hôpital derivative quotient without interfering with the simplifier.

---

### 0.8.1 — CAS Phase 5: Taylor series

- **`(series f x a n)`** — truncated Taylor/Maclaurin series of `f` around point `a` to order `n`.  
  Computed by iterating `sx_diff` / `sx_substitute`; zero-coefficient terms are dropped.  
  Integer-valued flonum derivatives (e.g. `exp(0) = 1.0`) are coerced to fixnums before dividing by `k!`, so expansions around exact points yield **exact rational coefficients**: `1/2`, `1/6`, `1/24` …  
  Output is a plain symbolic ADD expression — composable with `simplify`, `substitute`, `∂`, `sym->infix`, `sym->latex`.

```scheme
(symbolic x)
(series (exp x) x 0 4)   ; (+ 1 x (* 1/2 x²) (* 1/6 x³) (* 1/24 x⁴))
(series (sin x) x 0 5)   ; (+ x (* -1/6 x³) (* 1/120 x⁵))
(sym->latex (series (cos x) x 0 4))
; 1 - \frac{1}{2} x^{2} + \frac{1}{24} x^{4}
```

---

### 0.8.0 — Maxwell's equations: four interactive workbooks

Four interactive Qt6 demos — one per Maxwell equation — each paired with a
student guide that derives the physics, walks through the simulation, and
includes guided exercises.  All four use the built-in symbolic CAS to verify
the relevant identity live in the sidebar.

- **Faraday's Law** (`examples/faraday-explorer.scm`, `docs/faraday-explorer.md`)  
  Animated solenoid with time-varying B; induced E_φ computed from ∇×E = −∂B/∂t.
  Exact two-region solution (linear / 1/r), EMF saturation, Lenz's-law phase demo.
  CAS: verifies ∇×E + ∂B/∂t = 0 for a plane wave symbolically.

- **Ampère's Law** (`examples/ampere-explorer.scm`, `docs/ampere-explorer.md`)  
  Two modes toggled live: conduction current (wire) vs. displacement current
  (capacitor charging).  Demonstrates the 90° phase contrast between the two.
  CAS: verifies ∇×B − μ₀ε₀∂E/∂t = 0 for a plane wave.

- **Gauss's Law for E** (`examples/gauss-e-explorer.scm`, `docs/gauss-e-explorer.md`)  
  Uniformly-charged sphere; Gaussian surface draggable from centre to exterior.
  Shows flux saturation at r = R and the r³ / r² field profile.  Sign toggle.
  CAS: ∇·(r̂/3) = 1 = ρ/ε₀ (normalised units).

- **Gauss's Law for B** (`examples/gauss-b-explorer.scm`, `docs/gauss-b-explorer.md`)  
  2D magnetic dipole; positionable Gaussian surface demonstrates ∮B·n̂dl = 0
  when both poles are enclosed, and what a monopole *would* look like.
  CAS: proves ∇·(∇×A) = 0 identically for a concrete A = (0, xy, xyz).

---

### 0.7.9 — CAS Phase 4: limits, IBP integration, vector calculus; Raspberry Pi module

**Symbolic integration — new patterns:**
- **Integration by parts** for polynomial × trig/exp products: `∫x·sin(x)`, `∫x·cos(x)`, `∫x·exp(x)`, and iterated IBP for `∫x²·sin(x)` etc.
- **Polynomial × logarithm** (LIATE rule): `∫x^n·ln(x) = x^(n+1)·ln(x)/(n+1) − x^(n+1)/(n+1)²`
- **Trig power reductions** via half-angle: `∫sin²(f) = x/2 − sin(2f)/(4f′)`, `∫cos²(f) = x/2 + sin(2f)/(4f′)`
- **Quadratic denominator**: `∫c/(ax²+bx+d) = 2c/√Δ · atan((2ax+b)/√Δ)` when Δ=4ad−b²>0; handles completing-the-square automatically

**New `limit` procedure:**
- `(limit f x a)` — two-sided limit; `(limit f x a 'left/'right)` for one-sided
- Direct substitution, L'Hôpital for 0/0 and ∞/∞ (up to 5 applications), `finite/∞ = 0`
- Three-deep L'Hôpital works: `(limit (/ (- x (sin x)) (expt x 3)) x 0)` → `1/6`

**Vector calculus (Cartesian, N-dimensional):**
- `(grad f vars)` / `(gradient f vars)` — gradient of a scalar field
- `(divergence F vars)` — divergence of a vector field
- `(curl F vars)` — curl (3D)
- `(laplacian f vars)` / `(vec-laplacian F vars)` — scalar and vector Laplacian
- `(dot-product A B)` / `(cross-product A B)` — symbolic dot and cross products
- Identities verified symbolically: `div(curl F) = 0`, `curl(grad f) = (0 0 0)`
- Maxwell's equations verified for a plane wave in vacuum (see `docs/symbolic.md`)

**Simplifier improvements:**
- `a − a = 0` for any structurally-equal symbolic expressions
- `a + (−a) = 0` cancellation in the ADD simplifier

**New module `(curry rpi)`** — GPIO, I2C, SPI, and PWM for Raspberry Pi and
compatible Linux embedded boards (Orange Pi, Radxa, Armbian, etc.).  Linux
only; not supported on macOS.  Enable with `-DBUILD_MODULE_RPI=ON`.

- **GPIO** via `libgpiod` — the modern kernel character-device interface
  (`/dev/gpiochipN`).  Replaces the deprecated sysfs approach.
  `gpio-open`, `gpio-read`, `gpio-write`, `gpio-close`
- **I2C** via direct `ioctl` on `/dev/i2c-N` — no extra library beyond
  `libgpiod-dev`.  `i2c-open`, `i2c-read`, `i2c-write`, `i2c-close`
- **SPI** via direct `ioctl` on `/dev/spidevN.M` — full-duplex transfers as
  bytevectors.  `spi-open`, `spi-transfer`, `spi-close`
- **PWM** via sysfs `/sys/class/pwm` — nanosecond precision, works with
  `dtoverlay=pwm`.  `pwm-open`, `pwm-set!`, `pwm-enable!`, `pwm-disable!`, `pwm-close`
- All handles are opaque tagged pairs; predicate procedures (`gpio?`, `i2c?`,
  `spi?`, `pwm?`) provided for each type
- Setup guide with hardware examples at [docs/RPI.md](docs/RPI.md)
- Full API reference at [docs/module-rpi.md](docs/module-rpi.md)

---

### 0.7.8 — Profiling level-2 overhaul, raw builtins, solar system HUD

**Profiling level 2 — accurate wall-clock timing**:
- Level 2 now intercepts named closures *before* the `goto tail` optimisation so that a real return address exists and wall-clock time can be measured per call, not just counted. Previously, timing only covered the `apply()` path; now it covers every call to a named closure except self-tail-recursive ones
- Self-tail-recursive calls (where a closure calls itself as its own tail position) are exempted from the intercept — they fall through to the normal TCO path — to prevent unbounded stack growth in hot loops. They are still counted. Mutually recursive functions are fully timed
- The level-2 description in `docs/module-profiling.md` updated to document the trade-off

**Raw built-in procedures** (no import needed):
- `(profiling-report)` — equivalent to the module's `(profiler-report)`; returns the sorted `((name . (calls . ns)) ...)` alist
- `(profiling-reset)` — equivalent to `(profiler-reset)`; clears accumulated data
- Together with `(set! **eval-profiler** 2)`, these let scripts enable and query the profiler without importing `(curry profiling)`

**Solar system demo — live profiling HUD** (`examples/solar-system-qt6.scm`):
- New overlay displaying the top 12 hottest named closures by accumulated wall-clock time, heat-mapped from yellow (hottest) to grey, updated every animation frame
- Toggle with the **Profile HUD \[p\]** sidebar checkbox or by pressing **`p`**
- **Reset Profiler** button clears counters without restarting the simulation
- Demo enables level 2 at startup via `(set! **eval-profiler** 2)`

---

### 0.7.7 — R7RS compliance, fold fixes, extended Akkadian vocabulary, runtime profiler

**R7RS base-library completeness** — all missing procedures and special forms added:

- `let-values` / `let*-values` — destructuring bind over multiple return values
- `case =>` clause — apply a procedure to the matched key value
- `make-list k [fill]`
- `string-copy`, `string->list`, `vector->list` — optional `start`/`end` indices
- `string-for-each proc string [string ...]`
- `string-fill! string char [start [end]]`
- `string-foldcase` / `char-foldcase`
- `write-string string [port [start [end]]]`
- `string->utf8` / `utf8->string` with optional `start`/`end`
- `vector-copy! to at from [start [end]]`
- `vector-map proc vec [vec ...]`
- `vector-for-each proc vec [vec ...]`

All 12 test suites continue to pass (100%).

**`fold-left` / `fold-right` correctness fix**:
- `fold-left` argument order corrected from SRFI-1 `(proc element acc)` to R6RS `(proc acc element)`. The two conventions agree for commutative operations like `+` but differ for `cons`, `string-append`, and any order-sensitive reduction. `(fold-left string-append "0" '("1" "2" "3"))` now yields `"0123"` (was `"3210"`)
- `fold-right` added: `fold-right` was present in the Akkadian name table (`lapātum-imittam` / 𒇲𒌋) but was never registered as a builtin — calling it silently did nothing. Now registered and working: `(fold-right cons '() '(1 2 3))` → `(1 2 3)`

**Akkadian / cuneiform vocabulary extended**:
- Full numeric tower operations — quaternion, octonion, multivector, surreal, and CAS procedures all have Standard Babylonian Akkadian synonyms and cuneiform aliases
- Language reference and Akkadian reference updated to cover the complete vocabulary

**Profiling module** (`(curry profiling)`):
- `(profiler-start [level])` — enable profiling at level 1 (call counts), 2 (+ wall-clock timing via `apply()`), or 3 (+ primitive call counts). Updates the `**eval-profiler**` Scheme binding
- `(profiler-stop)` — set level to 0; accumulated data is preserved
- `(profiler-reset)` — clear all accumulated data
- `(profiler-level)` — return current level as a fixnum
- `(profiler-report)` — return an alist `((name . (calls . ns)) ...)` sorted by call count, descending
- TCO tail-calls are counted at all levels but not timed (no exit point on the `goto tail` path); apply-path calls are timed at level ≥ 2
- Instrumentation is always compiled into the core binary; when profiling is off, the hot-path check is a single integer compare with branch predictor predicting not-taken — effectively zero overhead
- `examples/profiling_mcp.scm` — MCP server wrapping the profiler as Claude Code tools

**Examples**:
- `examples/quantum_scenarios.scm` — three practical applications of the quantum superposition type: epistemic uncertainty modelled as a quantum value, arithmetic lifted over branches without collapsing, `(observe)` / `(quantum-states)` used for decision-making and distribution analysis

---

### 0.7.6 — Qt6 interactivity, Mandelbrot fixes, Neo4j documentation

**Qt6 module — new input events**:
- `(canvas-on-scroll! canvas proc)` — scroll wheel and trackpad two-finger scroll; callback receives `(dx dy x y mods)`. `dy > 0` = scroll up / zoom in. Pixel delta is used when available (trackpad), angle delta (wheel mouse) otherwise
- Mouse double-click now delivered as `'double-press` event type through the existing `canvas-on-mouse!` callback
- `(run-event-loop)` now calls `::exit(0)` after the Qt event loop returns, preventing a hang during Metal/OpenGL surface teardown on macOS

**Mandelbrot example — five correctness fixes**:
- **Concurrent read/write race**: introduced `*display-buf*` double-buffer; workers write to `*frame-buf*`, the coordinator atomically swaps to `*display-buf*` on completion — the paint thread never reads a buffer that's being written
- **Stale coordinator race**: each render captures its `*render-tag*` at spawn time; the coordinator only swaps the display buffer and clears `*rendering*` if the tag is still current, preventing a superseded render from clobbering in-progress state
- **Dead resize detection**: moved the canvas-resize check from `draw-frame` (where `*W*`/`*H*` were already updated) into the draw callback, using a `resized?` flag captured before the update
- **`timer-stop!` nil-guard**: `render-tick!` now guards `(when *render-timer* ...)` consistently
- **Scroll wheel and double-click zoom**: both now use the new Qt6 module events; zoom is cursor-centred

**Neo4j module**:
- `(curry neo4j)` is now documented: full reference at `docs/module-neo4j.md`, entry added to the module table
- The module was already fully implemented (Bolt 4.x/5.x, PackStream, transactions); this release makes it discoverable

### 0.7.5 — CAS expansion: transcendentals and polynomial operations

**Phase 1 — 12 new transcendental functions** (symbolic diff, integrate, Wirtinger, infix/LaTeX output, numeric evaluation):
- Hyperbolic: `sinh`, `cosh`, `tanh`, `asinh`, `acosh`, `atanh`
- Inverse trig: `asin`, `acos`, `atan`
- Reciprocal trig: `cot`, `sec`, `csc`
- All carry full chain-rule differentiation, linear-argument integration (IBP for inverse trig), and holomorphic Wirtinger rules
- Complex numeric evaluation via logarithmic identities: `asin(z) = -i·ln(iz+√(1-z²))`, etc.

**Phase 2 — 4 new polynomial/structural operations**:
- `(expand expr)` — distribute `*` over `+`; expand integer powers 2..16
- `(degree expr var)` — polynomial degree in a variable (exact fixnum)
- `(leading-coeff expr var)` — coefficient of the highest-degree term
- `(collect expr var)` — combine like-degree terms; canonical descending form

**Bug fixes**:
- `num_sub` was missing the complex-number branch (pre-existing); mixed real/complex subtraction now works correctly
- `asin`/`acos`/`atan` were generated via a macro that omitted the symbolic dispatch check; applying them to symbolic variables no longer crashes

**Documentation**:
- Build and installation instructions extracted from `README.md` into `docs/INSTALL.md`

### 0.7.3.1 — ODE solver module

- Added `(curry ode)`: pure Scheme ODE solvers for initial-value problems `dy/dt = f(t, y)`
- **Euler** — first-order, fixed step
- **RK4** — classical fourth-order Runge-Kutta, fixed step; exact for polynomials of degree ≤ 4
- **RK45** — Dormand-Prince adaptive step (the algorithm behind MATLAB's `ode45` and SciPy's `RK45`); step size controlled automatically to meet a tolerance
- **Verlet** — velocity-Verlet symplectic integrator for Hamiltonian systems; conserves energy over long integrations where RK methods drift
- All methods accept scalar `y` (single ODE) or list `y` (system of ODEs)
- Works with the full numeric tower: exact rationals, complex numbers, and symbolic expressions
- All methods have `/steps` variants returning `((t . y) ...)` snapshots at every accepted step
- 30 tests covering all four methods against closed-form solutions

### 0.7.3 — MQTT client module

- Added `(curry mqtt)` module: full MQTT client using the Eclipse Paho C synchronous API (`libpaho-mqtt3cs`)
- Plain TCP and TLS connections: `mqtt-connect`, `mqtt-connect-tls`
- Publish (`mqtt-publish`) with QoS 0/1/2 and optional retain flag
- Subscribe / unsubscribe with per-topic QoS: `mqtt-subscribe`, `mqtt-unsubscribe`
- Blocking receive with timeout: `mqtt-receive` returns `(topic . payload)` or `#f`
- Incoming messages delivered via a native ring-buffer queue (mutex + condvar) — Paho callback thread never touches the Scheme/GC heap
- Test harness (`tests/test_mqtt.sh`) spins up an ephemeral Mosquitto broker (plain + TLS with a fresh self-signed cert); 14 tests cover pub/sub ordering, QoS 1, wildcard subscriptions, timeout, and TLS
- Redis TLS (`redis-connect-tls`) and Redis tests (40 tests via `tests/test_redis.sh`) added in this cycle

### 0.7.2 — MCP server module and packaging

- **Homebrew formula** (`Formula/curry.rb`) — install on macOS via `brew tap deconstructo/curry && brew install curry`; pre-builds sqlite, crypto, ldap, storage, image, and git modules automatically
- **Debian package** — `cpack -G DEB` produces `curry-scheme_0.7.2_<arch>.deb`; installs to standard system paths with correct `Depends` / `Recommends`
- Added `(curry mcp)` module: expose Curry procedures as [Model Context Protocol](https://modelcontextprotocol.io/) tools callable from Claude Code and other AI clients
- **stdio transport** — JSON-RPC 2.0 over stdin/stdout; one client per process, spawned by the MCP client (`mcp-serve`)
- **SSE transport** — persistent HTTP + Server-Sent Events server; multiple concurrent clients on one port (`mcp-serve-sse`)
- Progress notifications (`mcp-notify-progress`) for long-running tool calls
- Example servers: `mcp_server.scm` (eval, factorial, stateful define, progress demo), `mcp_math.scm` (CAS: differentiation, simplification, auto-diff, Taylor series), `mcp_nbody.scm` (N-body gravity in D dimensions)

### 0.1.7 — Matrix, tensor, and gravity simulator

- First-class `Matrix` and `Tensor` types with arithmetic, map, fold, and slicing
- `(curry math matrix)` and `(curry math tensor)` loadable Scheme modules
- `(curry gravity)` — continuous-dimension physics simulator: gravity and electromagnetism in non-integer spatial dimension D
- `syntax-rules` macro expander implemented; `parameterize` / `dynamic-wind` interaction fixed
- Qt6 module hardened against Scheme exceptions escaping across C++ stack frames

### 0.1.5 — Dynamic-wind, macOS support, new modules

- `dynamic-wind` implemented; `with-mutex` deadlock fixed; port finalizer added
- Full macOS build support (Apple Silicon and x86_64); `sem_init` portability fix
- `plplot`, `regex`, and `sync` modules added
- `trace` / `untrace` for tracing calls to global procedures
- Memory safety: use-after-free bugs, leaks, and symbol table data race fixed
- `tesseract.scm` demo with anaglyph stereoscopic 3D support

### 0.1.0 — Initial release

- R7RS Scheme interpreter with tree-walking evaluator and proper tail-call optimisation via `goto tail`
- Numeric tower: fixnum → bignum (GMP) → rational → flonum → complex → quaternion → octonion → multivector (Clifford Cl(p,q,r)) → surreal (Hahn series) → symbolic CAS
- Actor-model concurrency via pthreads: `spawn`, `send!`, `receive`
- Standard Babylonian Akkadian error messages with cuneiform preambles (𒀭 ḫiṭītu)
- Akkadian/cuneiform synonym evaluation — Curry source code can be written in Standard Babylonian Akkadian
- Modules: `json`, `network`, `redis`, `sqlite`, `crypto`, `ldap`, `storage`, `graphql`, `image`, `git`, `qt6`, `vecdb`
