# Profiling

Curry has a built-in call profiler.  It instruments named closure calls and
(optionally) primitive calls as they execute, with no changes to your code.
The profiler is always compiled into the binary; the only overhead when it is
off is a single integer compare per call that the branch predictor will
predict not-taken.

---

## Quick start

```scheme
; In the REPL — enable, run something, inspect
(set! **eval-profiler** 1)
(fib 30)
,profile
(set! **eval-profiler** 0)
```

Or via the `(curry profiling)` module for programmatic control:

```scheme
(import (curry profiling))

(profiler-start 2)            ; level 2 = call counts + wall-clock timing
(my-expensive-function)
(profiler-stop)

(profiler-report/top 10)      ; top 10 hottest functions
```

---

## Profiling levels

The profiler has four levels, controlled by `**eval-profiler**` or
`(profiler-start level)`:

| Level | What is counted | Timing? |
|-------|----------------|---------|
| `0` | Off (default) | No |
| `1` | Named closure calls | No |
| `2` | Named closure calls | Yes — wall-clock ns via `clock_gettime` |
| `3` | Named closures + primitives | Yes |

Level 1 is very cheap — a hashtable increment per named call.  Level 2 adds
two `clock_gettime(CLOCK_MONOTONIC)` reads per call.  Level 3 also counts
calls to primitive procedures (builtins such as `map`; operations compiled to
an opcode, such as a two-argument `+` outside tail position, are not calls).

Calls are counted on entry, so the counts are the same at every level.

- A tail call to another procedure counts as a call.
- A procedure that tail-calls itself (a loop) counts once.
- The hidden procedures the compiler makes for `do` and `letrec` are not
  listed, and their time belongs to the procedure they are written in.
  Procedures you bind with `letrec` are listed under their own names.
- Time is wall-clock and includes callees. A tail call to another bytecode
  procedure ends the caller's time. A frame left by `raise` or by a
  continuation is counted, but its time is not recorded.

---

## Scheme API

### `**eval-profiler**`

A special global variable (note the `**` sigils).  Set it with `set!` — the
evaluator intercepts writes and updates the C-level `curry_profiling_level`
immediately:

```scheme
(set! **eval-profiler** 1)   ; enable at level 1
(set! **eval-profiler** 0)   ; disable
```

This is the lowest-friction way to toggle profiling from the REPL.

---

### `(import (curry profiling))`

Imports the programmatic profiling API.  All procedures below require this
import.

---

### `(profiler-start [level])`

Enable the profiler at `level` (default 1).  Equivalent to
`(set! **eval-profiler** level)` but also available outside the REPL.

```scheme
(profiler-start)     ; level 1
(profiler-start 2)   ; level 2 — timing enabled
(profiler-start 3)   ; level 3 — primitives included
```

---

### `(profiler-stop)`

Disable the profiler.  Accumulated data is retained until `(profiler-reset)`.

---

### `(profiler-reset)`

Clear all accumulated call counts and timing data.  Call before a benchmark
run to isolate measurements.

---

### `(profiler-level)`

Return the current profiling level as a fixnum.

```scheme
(profiler-level)   ; ⇒ 0 | 1 | 2 | 3
```

---

### `(profiler-report)`

Return a complete call profile as an alist, sorted by call count descending:

```scheme
(profiler-report)
; ⇒ ((fib     . (1973167 . 842301400))
;     (tak     . (234256  . 0))
;     (my-fn   . (1024    . 12500000))
;     ...)
```

Each entry is `(name . (call-count . total-ns))`.  `total-ns` is 0 for
functions that were only called on TCO paths or when timing was off
(level 1).

---

### `(profiler-report/top n)`

Like `(profiler-report)` but returns only the top `n` entries by call count.
Pass `0` or omit to get all entries.

```scheme
(profiler-report/top 5)   ; five most-called functions
```

---

## Sampling profiler

The call profiler above counts calls and adds time to every call, so it slows
call-heavy code by 75% to 140% and cannot tell self time from inclusive time.
The sampling profiler does not touch the call path. A helper thread wakes
every few milliseconds, signals each thread that has a VM, and the signal
handler, running on that thread, copies the names of its Scheme frames. The
cost is a few percent at the default rate.

```
curry --sample-profile script.scm
curry --sample-profile --sample-collapsed out.txt script.scm
```

Both print the 25 busiest procedures to stderr when the process exits.
`--sample-collapsed FILE` also writes one line per distinct stack
(`thread-0;<toplevel>;main;fib;fib 41`), the input format of `flamegraph.pl`
and speedscope. Each option starts sampling where it appears on the command
line, so put it before `-e`.

From Scheme, after `(import (curry profiling))`:

| Procedure | Result |
|-----------|--------|
| `(sampler-start [interval-ms])` | Start, default 2 ms (1 to 1000). `#f` if already running. |
| `(sampler-stop)` | Stop; the samples are kept. |
| `(sampler-reset)` | Discard the samples. |
| `(sampler-running?)` | `#t` or `#f`. |
| `(sampler-samples)` | Samples taken, one per busy thread per tick. |
| `(sampler-report [n])` | `((name . (self . inclusive)) ...)`, most self samples first. |
| `(sampler-write-collapsed path)` | Write the stacks file; `#f` if it cannot be written. |

Akkadian names, from `leqûm` ("to take", as in `let`) and `manāḫtum`
("toil"), the same word the call profiler uses:

| English | Akkadian | Cuneiform |
|---------|----------|-----------|
| `sampler-start` | `šurrû-leqê-manāḫtim` | `𒋻𒅁𒈠𒉡` |
| `sampler-stop` | `gamār-leqê-manāḫtim` | `𒃲𒅁𒈠𒉡` |
| `sampler-reset` | `turru-leqê-manāḫtim` | `𒄀𒅁𒈠𒉡` |
| `sampler-running?` | `baši-leqê-manāḫtim?` | `𒈷𒅁𒈠𒉡?` |
| `sampler-samples` | `minût-leqê-manāḫtim` | `𒈠𒈾𒅁𒈠𒉡` |
| `sampler-report` | `ṭēm-leqê-manāḫtim` | `𒅆𒅁𒈠𒉡` |
| `sampler-write-collapsed` | `šaṭār-kamrāt-leqê-manāḫtim` | `𒌝𒃲𒅁𒈠𒉡` |

**Self** counts samples where the procedure was the innermost frame.
**Inclusive** counts samples where it was anywhere on the stack, once per
sample, so a recursive procedure is not counted twice (`fib` in a 0.9 s run
reads about 0.9 s here, against 1.8 s from the call profiler).

What a sample can and cannot see:

- Only Scheme frames. Time in a primitive or a C module is charged to the
  Scheme procedure that called it. Code the LLVM JIT has compiled pushes no
  frames, so it is charged to the nearest bytecode caller.
- A tail call replaces its caller's frame, so the caller disappears from the
  stack. A `do` loop is a procedure of its own and is listed as `<do>`.
  Named `let` loops are listed under their own names, so two loops both
  called `loop` share a row.
- A thread with no frames (a pool worker waiting for work) is not sampled.
  An actor blocked inside a Scheme procedure is, so it shows as time in that
  procedure.
- Only the innermost 128 frames of a stack are kept, and names are cut to 63
  bytes, at a character boundary. `;` and spaces in a name become `:` and `_`. A cut stack begins with
  `...` in the stacks file.
- A sample taken in the few instructions where the VM is pushing a frame
  can name the wrong procedure for that one sample: the frame count is raised
  before the closure is stored. The handler checks what it reads, so this
  costs accuracy, not safety.
- After `fork`, the child has no sampler. With `--sample-profile` only the
  parent prints a report.
- Sampling signals interrupt system calls. Most restart by themselves, but
  one such as `nanosleep` can return early with `EINTR`. I did not check
  every blocking call in the runtime and its modules for this.
- `SIGPROF` is used, so a program that sets its own `SIGPROF` handler
  conflicts. At most 100000 distinct procedures and 100000 distinct stacks
  are kept; later new ones are dropped.

## REPL `,profile` command

Inside the REPL, `,profile` prints a formatted table without needing to
import anything:

```
> (set! **eval-profiler** 1)
> (fib 30)
832040
> ,profile
function                                     calls      ns-total
--------                                     -----      --------
fib                                        1973167             0
```

`ns-total` is `0` at level 1 (no timing).  Set level 2 first to see
wall-clock data:

```
> (set! **eval-profiler** 2)
> (fib 30)
832040
> ,profile
function                                     calls      ns-total
--------                                     -----      --------
fib                                        1973167     734201300
```

---

## Typical workflow

### Find where time goes in an unknown program

```scheme
(import (curry profiling))

(profiler-start 2)
(load "my-program.scm")
(profiler-stop)

; Print the ten hottest functions
(for-each
  (lambda (entry)
    (display (car entry)) (display " — ")
    (display (cadr entry)) (display " calls, ")
    (display (quotient (cddr entry) 1000000)) (display " ms")
    (newline))
  (profiler-report/top 10))
```

### Compare two implementations

```scheme
(import (curry profiling))

(define (bench thunk label)
  (profiler-reset)
  (profiler-start 2)
  (thunk)
  (profiler-stop)
  (display label) (newline)
  (for-each (lambda (e) (display e) (newline))
            (profiler-report/top 5)))

(bench (lambda () (fib-recursive 30)) "recursive:")
(bench (lambda () (fib-iterative 30)) "iterative:")
```

### Continuous profiling in a long run (torture test pattern)

```scheme
(import (curry profiling))

(define (run-with-profile thunk label iterations)
  (profiler-reset)
  (profiler-start 2)
  (let loop ((i iterations))
    (when (> i 0) (thunk) (loop (- i 1))))
  (profiler-stop)
  (display (string-append "── " label " ──\n"))
  (for-each
    (lambda (e)
      (let ((calls (cadr e))
            (ns    (cddr e)))
        (display (string-append
          (symbol->string (car e)) "\t"
          (number->string calls) " calls\t"
          (number->string (quotient ns 1000)) " µs\n"))))
    (profiler-report/top 20)))
```

This is the pattern used in `tests/bench_torture.scm`, which publishes the
profile report to Grafana via MQTT after each torture phase.

---

## What is and is not profiled

**Profiled at level 1+:**
- Named closures defined with `define` at any scope
- Named closures created with `let` + `define` (if the name is known at
  compile time)

**Not profiled:**
- Anonymous lambdas `(lambda (x) ...)` with no binding name
- C-level primitives (unless level 3)
- Iterations of a self tail call (see above)

**Notes on ns-total accuracy:**
- Includes time spent in callees (not exclusive time)
- Recursive functions accumulate time for all frames, so `fib`'s ns-total
  covers the entire call tree
- Multithreaded programs accumulate wall-clock time across all threads
  independently (no locking on the profiling counters; minor overcounting
  is possible under heavy contention)
