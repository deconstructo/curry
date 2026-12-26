# Curry Scheme Language Reference

*v1.2.2 — 2026-06-07*

Curry is an R7RS Scheme interpreter with a numeric tower that extends through the hypercomplex numbers, a built-in computer algebra system, an actor-model concurrency layer, and a modular C extension interface. Error messages are rendered in Standard Babylonian Akkadian, as scribal tradition demands.

## Contents

- [Quick start](#quick-start)
- [What's in Curry](#whats-in-curry)
- [Module tiers](#module-tiers)
- [R7RS deviations](#r7rs-deviations)
- [Values and types](#values-and-types)
- [Special forms](#special-forms)
- [Numeric tower](#numeric-tower)
- [Symbolic CAS](#symbolic-cas)
- [Strings and characters](#strings-and-characters)
- [Lists and pairs](#lists-and-pairs)
- [Vectors and bytevectors](#vectors)
- [Hash tables](#hash-tables)
- [I/O](#input--output)
- [Continuations](#tail-calls-and-continuations)
- [Parallel map, reduce, and for-each](#parallel-map-reduce-and-for-each)
- [Random numbers](#random-numbers-srfi-27)
- [Actor model](#actor-model)
- [Procedure tracing](#procedure-tracing)
- [Module search path](#module-search-path)
- [Three-language syntax](#three-language-syntax)
- [REPL commands](#repl-commands)
- [Environment variables](#environment-variables)

---

## Quick start

```bash
# Linux
cmake -B build && cmake --build build -j$(nproc)
# macOS
cmake -B build && cmake --build build -j$(sysctl -n hw.logicalcpu)

./build/curry                        # REPL
./build/curry script.scm             # run a file
./build/curry -e '(display (+ 1 2))' # evaluate expression
```

Scripts can be made directly executable with a shebang line:

```scheme
#!/usr/bin/env curry
(display "hello")
(newline)
```

```bash
chmod +x hello.scm
./hello.scm
```

`#!` is treated as a line comment by the reader, so the same file runs correctly with `curry hello.scm` too.

Compiled `.scc` bytecode files also support direct execution. `curry -c` prepends the shebang and sets the executable bit automatically:

```bash
curry -c lib.scm              # library artifact: no shebang, not executable
curry -c main.scm -o myapp -x # entry point: shebang prepended, chmod +x
./myapp                       # runs directly (after brew reinstall --HEAD)
curry lib.scc                 # load a library artifact explicitly
```

`-x` is intentionally separate from `-c` so that only the entry point of a multi-file program is made executable; library `.scc` files are plain bytecode artifacts.

See [INSTALL.md](INSTALL.md) for full dependency and build instructions, including optional modules and the Homebrew formula.

---

## What's in Curry

Curry has three layers:

**Core language** — compiled directly into the interpreter. Always present, no import needed. Includes the full R7RS base library plus Curry's extensions: the extended numeric tower (through multivectors and symbolic expressions), the actor system, math constants (`e`, `pi`, `exact-pi`, `exact-e`), CAS procedures (`∂`, `∫`, `symbolic`, `simplify`, `substitute`, `expand`, `collect`, …), and tracing.

**Standard modules** — separate `.so` or `.scm` files that are always installed alongside the interpreter. Import with `(import (curry name))`. These are: `json`, `network`, `redis`, `regex`, `sync`, `sqlite`, `mcp`, `crypto`, `ldap`, `storage`, `graphql`, `image`, `git`, `ode`, `pde`, `pde-symbolic`, `sicm`.

**Optional modules** — built only when the required external library is present at compile time (or when the Homebrew formula is installed with `--with-*`). These are: `qt6` (GUI and 2D graphics), `plplot` (scientific plotting), `neo4j` (graph database), `mqtt` (messaging), `vecdb` (approximate nearest neighbours).

Module documentation lives in separate files; see [the module docs](#module-reference).

---

## Module tiers

| Tier | Members | Import |
|------|---------|--------|
| Core (always in scope) | numeric tower, CAS, actors, I/O, R7RS base | no import needed |
| Standard | `json` `network` `redis` `regex` `sync` `sqlite` `mcp` `crypto` `ldap` `storage` `graphql` `image` `git` `ode` `pde` `pde-symbolic` `sicm` | `(import (curry name))` |
| Optional (build flag / brew option) | `qt6` `plplot` `neo4j` `mqtt` `vecdb` | `(import (curry name))` |

Trying to import a module that was not built raises an error. The Homebrew formula enables all standard modules and accepts `--with-qt6`, `--with-plplot`, `--with-neo4j`, `--with-mqtt` at install time.

---

## R7RS deviations

Curry aims for R7RS compatibility. The following deviations are confirmed and not planned for resolution soon. Programs that rely on these R7RS guarantees need workarounds.

### 1. `call/cc` — full continuations, with limits

`call/cc` captures a continuation that can be entered again after the call has returned, any number of times: generators, coroutines and backtracking (`amb`) work, and `dynamic-wind` runs its `before` and `after` thunks on every entry and exit, as R7RS says. It is also still the early exit it always was, and everything that worked as an escape works unchanged: out of an exception handler, a `guard`, `with-output-to-string`, `with-mutex`, a `with-*-file` form, a C callback.

```scheme
(define k #f)
(define (f) (list (call/cc (lambda (c) (set! k c) 1))))
(define n 0)
(define (run) (let ((r (f))) (set! n (+ n 1)) (if (< n 3) (k n)) r))
(run)                                      ; => (2)  (the continuation was entered twice)
```

How it works, and where it stops:

- A continuation covers the rest of its own top-level form. Calling it from a later form re-runs the rest of the form that captured it and returns from the form that called it (the REPL does the same).
- A `call/cc` that has not returned is an **escape** and works from anywhere, as before. Once it has returned, entering the continuation **re-enters** the copy of the frames it took at the capture, and that has more conditions:
  - It must be entered on the thread that captured it, with no `guard` or `with-exception-handler` active, neither when it was captured nor when it is entered (see `docs/thoughts/handlers-and-continuations-2026-12-20.md`), and without leaving or entering a C cleanup (`with-output-to-file`, `call-with-port`, `atomically`, `with-read-lock`, ...). Otherwise it raises `continuation-expired` and says which condition failed. `dynamic-wind` and `with-mutex` are not such cleanups: their thunks run.
  - A `call/cc` made *inside* a C primitive that calls back into Scheme (`filter`, `call-with-port`, ...; `sort` from `(srfi 95)` is Scheme and is not one of them), or called as a value from C (`call/cc` handed to a C primitive that calls it), has no copy. It is an escape only: calling it after its `call/cc` has returned raises `continuation-expired`. `map`, `for-each`, `vector-map`, `fold-left`, `fold-right`, `apply`, `call-with-values`, `dynamic-wind` and `with-mutex` are not in that list.
  - A continuation captured on a `map/par` worker or a pool thread cannot be entered from another thread.
- State outside the VM is not restored: the current output port, the MPFR precision and other thread-local runtime state are what they are at the time of the call.
- A capture copies the frames and the value stack that have run since the previous capture and shares the rest with it, so it costs about 1 µs at any depth (Release build, one `call/cc` per call). Entering a continuation after its `call/cc` returned copies the whole stack back, so that costs O(depth).
- Every copy stays alive while its continuation does, so a recursion that calls `call/cc` at every level of depth n holds O(n²) memory.
- `call/cc-full` is the same capture without the escape record, kept for the tests. Use `call/cc`.

Delimited continuations (`shift`/`reset`) are on the roadmap but not yet implemented.

### 2. `floor`, `ceiling`, `truncate`, `round` — inexact input yields inexact result

R7RS requires that `(floor 1.5)` returns the exact integer `1`. Curry returns the inexact flonum `1.0`. For all four rounding procedures, when the input is inexact the output is also inexact.

```scheme
(floor   1.7)   ; => 1.0    (R7RS requires 1)
(ceiling 1.2)   ; => 2.0    (R7RS requires 2)
(truncate 1.9)  ; => 1.0    (R7RS requires 1)
(round  2.5)    ; => 2.0    (R7RS requires 2)

(floor 7/2)     ; => 3      (exact input → exact output — correct)
```

Workaround: `(inexact->exact (floor x))` to obtain an exact integer.

### 3. `string-set!` — UTF-8 width constraint

`string-set!` is implemented but only works when the replacement character has the same UTF-8 byte width as the character being replaced (both ASCII, both 2-byte, etc.). Replacing a character with one of a different byte width raises an error, because curry stores strings as flat UTF-8 byte arrays with no room to grow in place. Use `string-append` / `list->string` to build a new string in that case.

```scheme
(let ((s (string-copy "hello")))
  (string-set! s 0 #\H)   ; OK — both ASCII (1 byte)
  s)                       ; => "Hello"

(string-set! s 0 #\λ)     ; ERROR — λ is 2 bytes, h is 1 byte
```

### 4. `error-object-message` — both names accepted

Both `error-object-message` (R7RS) and `error-message` (legacy Curry name) are now available and equivalent.

```scheme
(guard (e (#t (error-object-message e)))    ; R7RS portable
  (error "something went wrong" 42))        ; => "something went wrong"
```

### 5. `with-exception-handler`: the handler runs after the raise has unwound

For `raise`, `error` and errors raised by primitives, R7RS 6.11 says the handler is called in the dynamic environment of the raise, and that a secondary exception is raised if it returns. Curry unwinds to the `with-exception-handler` frame first and then calls the handler, so the raise point is gone when the handler runs. A handler that returns raises a secondary exception (error code `handler-returned`) in the handler's own dynamic environment, as R7RS says (#407). The difference you can see is the dynamic environment: a `dynamic-wind` between the raise and the handler has already run its after thunk when the handler is called.

`raise-continuable` calls the handler at the raise point and returns its value from `raise-continuable` (#377), through compiled code, `dynamic-wind`, `eval`, `guard`, and the C-level forms that only clean up after themselves: `with-output-to-string`, `with-output-to-file`, `with-input-from-file`, `call-with-port`, `call-with-input-file`, `call-with-output-file`, `with-mutex`, `handler-bind`, `load`, `call-with-precision`, `with-assumptions` and the tree-walker's `parameterize` (#429). The handler runs with those forms still active, so inside `with-output-to-string` its output goes to the string. `map`, `for-each/par` and `reduce` run sequentially while a `with-exception-handler` is active on the calling thread, since a pool thread cannot see that handler (a `guard` does not do this). A handler reached through `with-mutex` runs while the mutex is held. Two forms still unwind to the handler on a `raise-continuable`: `with-restarts` and `atomically` (a handler that returns gets `handler-returned`). To handle an error and carry on, use `guard`, or escape from the handler with a continuation:

```scheme
(guard (e (#t 'default)) (risky))
(call/cc (lambda (k) (with-exception-handler (lambda (e) (k 'default)) risky)))
```

---

## Values and types

Every value is a 64-bit word. Booleans, the empty list, `#!void`, and `#!eof` are immediate; all other values are heap pointers managed by curry's collector (conservative, no explicit rooting required).

| Type | Predicate | Literal / Constructor |
|------|-----------|---------|
| Boolean | `boolean?` | `#t` `#f` |
| Fixnum | `exact-integer?` (also true of a bignum) | `42` `-7` |
| Bignum | `integer?` | `123456789012345678901234567890` |
| Rational | `rational?` | `3/4` |
| Flonum | `real?` | `3.14` `1e-9` |
| Complex | `complex?` | `1+2i` |
| Quaternion | `quaternion?` | `1+2i+3j+4k` or `(make-quaternion 1 2 3 4)` |
| Octonion | `octonion?` | `(make-octonion 1 2 3 4 5 6 7 8)` |
| Multivector | `multivector?` | `(make-mv 3 0 0)` |
| Surreal | `surreal?` | `omega`, `epsilon`, `(make-surreal ...)` |
| Symbolic variable | `sym-var?` | `(symbolic x)` then `x` |
| Symbolic expression | `sym-expr?` | `(+ x 1)` when x is symbolic |
| Up-tuple | `up?` | `(up 1 2 3)` |
| Down-tuple | `down?` | `(down 1 2 3)` |
| Quantum value | `quantum?` | `(quantum-uniform '(a b c))` |
| Unspecified | `unspecified?` | result of `define`, `set!`, `display`, … |
| Pair | `pair?` | `(a . b)` |
| List | `list?` | `(1 2 3)` |
| Vector | `vector?` | `#(1 2 3)` |
| Bytevector | `bytevector?` | `#u8(1 2 3)` |
| String | `string?` | `"hello"` |
| Symbol | `symbol?` | `foo` |
| Character | `char?` | `#\a` `#\newline` |
| Procedure | `procedure?` | `(lambda (x) x)` |
| Port | `port?` | — |
| Actor | `actor?` | `(spawn thunk)` |

---

## Special forms

### Binding

```scheme
(define name expr)
(define (name params...) body...)
(define-values (a b c) expr)          ; multiple values

(let ((x 1) (y 2)) body...)
(let* ((x 1) (y (+ x 1))) body...)
(letrec ((f (lambda () (f)))) body...)
(letrec* ...)

(set! name expr)
```

### Lambda

```scheme
(lambda (a b c) body...)              ; fixed arity
(lambda (a b . rest) body...)         ; rest args
(lambda args body...)                 ; all args as list
```

### Conditionals

```scheme
(if test consequent)
(if test consequent alternate)
(cond (test expr...) ... (else expr...))
(cond (test => proc) ...)                      ; proc applied to test's value
(cond (generator guard => receiver) ...)        ; SRFI-61: generator may return
                                                 ; multiple values (call-with-
                                                 ; values semantics); receiver
                                                 ; applied only if (apply guard
                                                 ; values...) is true
(case val ((lit...) expr...) ... (else expr...))
(when test body...)
(unless test body...)
(and expr...)
(or expr...)
```

### Sequencing

```scheme
(begin expr...)
(do ((var init step) ...) (test result...) body...)
```

### Quasiquote

```scheme
`(a ,b ,@c)     ; quasiquote / unquote / unquote-splicing
```

### Macros — `define-syntax` / `syntax-rules`

```scheme
(define-syntax name
  (syntax-rules (literal...)
    (pattern template) ...))

(let-syntax    ((name transformer) ...) body...)
(letrec-syntax ((name transformer) ...) body...)
```

`syntax-rules` is pattern-matching, not procedural. For macros that compute
at expansion time, a transformer can be any procedure of the use-site form,
and `syntax-case` (with `syntax`, `quasisyntax`, `with-syntax`,
`generate-temporaries`, `datum->syntax`, `syntax->datum`, `identifier?`,
`bound-identifier=?`, `free-identifier=?`, `syntax-violation`) is available
without an import. Its hygiene is the same partial hygiene described next.
**Partially, not fully, hygienic**:
full hygiene (identifiers carrying lexical "color" resolved against the
right environment at every reference) would be a rewrite of how
identifiers are represented throughout the interpreter, not a
macro-expander-local fix. What curry actually does (see
`src/syntax_rules.c`'s own "Partial hygiene" header comment for the
full rationale): a template-introduced identifier that ISN'T already a
real reference — a special-form keyword, or something bound in the
macro's own defining environment (an ordinary global procedure, or the
macro's own name for a recursive self-call) — gets a fresh, per-
expansion name, so it can't collide with a sibling or later expansion's
use of the same literal name (this is what makes recursive
bindings-accumulating macros, like SRFI-26's `cut`/`cute`, work
correctly). This does *not* cover the other direction: a template's
free reference to something real still resolves at the macro's
use-site, not its definition-site, so a use-site binding of the same
name as a helper the macro relies on can still shadow it — write macros
defensively (e.g. avoid common names like `tmp` for template-internal
bindings) for that remaining case.

Binders are the exception: when a template itself contains a
binding form (`lambda`, `let`, `let*`, `letrec`, named `let`, `do`,
`let-values`, `receive`, `case-lambda`, `guard`, a `define` with formals,
internal `define`s), the names it binds are renamed, together with the
references inside that binder's scope, even if the same name is also a
global — so `(let ((tmp 1)) ...)` in a template never captures the caller's
`tmp`. A macro defined inside a function (`define-syntax` in a body,
`let-syntax`) can refer to that function's local variables. What is still
not covered: a binder that only becomes one through another macro's
expansion, or after later recursive expansions of the same macro (the
accumulating formals of SRFI-26 `cut`), is renamed only if its name is not
already bound — and a macro defined inside a function never renames a name
that is also a local variable of that function, so such a binder (through
another macro) can capture it; and `syntax-case` templates do not yet get
either improvement.

```scheme
(define-syntax my-or
  (syntax-rules ()
    ((_) #f)
    ((_ e) e)
    ((_ e1 e2 ...)
     (let ((t e1)) (if t t (my-or e2 ...))))))
```

**Ellipsis escape** — `(... template)` copies `template` verbatim,
treating `...` within it as ordinary data rather than the repetition
operator, so a macro can generate code that itself uses `...` (e.g. a
macro that expands into another `define-syntax`):

```scheme
(define-syntax gen-list-macro
  (syntax-rules ()
    ((_ name)
     (define-syntax name
       (syntax-rules () ((_ a (... ...)) (list a (... ...))))))))
```

Nested escapes (`(... (... template))`) are not supported — a single
level of escaping covers the practical cases.

**Custom ellipsis identifier** — `(syntax-rules ellipsis (literal...) rule...)`
uses `ellipsis` as the repetition operator instead of `...`, which
frees `...` itself to appear as ordinary literal data without needing
the escape form above:

```scheme
(define-syntax my-list
  (syntax-rules ::: ()
    ((_ a :::) (list a :::))))

(define-syntax dots-as-data
  (syntax-rules ::: ()
    ((_ x) (list x '...))))          ; "..." is just data here
```

**Vector patterns and templates** match/generate vectors the same way
list patterns do, including ellipsis sub-patterns:

```scheme
(define-syntax vec-swap
  (syntax-rules ()
    ((_ #(a b)) #(b a))))

(define-syntax vec-collect
  (syntax-rules ()
    ((_ a ...) #(a ...))))
```

### Tail calls

All tail positions are optimised — proper tail recursion is guaranteed. Named `let` is idiomatic for loops:

```scheme
(let loop ((i 0) (acc '()))
  (if (= i 10)
      (reverse acc)
      (loop (+ i 1) (cons i acc))))
```

### Multiple values

```scheme
(values 1 2 3)
(call-with-values (lambda () (values 1 2)) +)   ; => 3
(define-values (q r) (floor/ 17 5))
```

### Exception handling (R7RS)

```scheme
(guard (exn
        ((string? (condition/report-string exn)) ...))
  body...)

(with-exception-handler
  (lambda (e) ...)
  thunk)

(error "message" irritant...)
(raise obj)
(raise-continuable obj)        ; the handler's value is returned to this point
                               ; a handler that returns from raise or error is itself an error
```

### Condition system (CL-style) — `(import (curry conditions))`

Curry adds a Common Lisp-style condition and restart system on top of R7RS
exceptions.  The key property: **`signal` does not unwind the stack**.
Handlers run in the dynamic context of the signaller; if a handler calls
`invoke-restart`, execution jumps to the matching `with-restarts` frame.

This makes it possible to recover from a singular matrix in the middle of a
geodesic integrator without discarding the accumulated trajectory.

#### Condition types and hierarchy

```scheme
; Register a custom condition type
(%condition-type-register! 'singular-matrix '(math-error))
(%condition-type-register! 'math-error      '(error))

; Check hierarchy
(condition-is-a? c 'math-error)      ; → #t if c is math-error or subtype
```

Built-in types (all in `(curry conditions)`): `condition`, `error`,
`warning`, `math-error`, `singular-matrix`, `no-elementary-form`,
`gc-pressure`, `type-error`, `arity-error`, `unbound-variable`,
`division-by-zero`, `file-error`, `read-error`.

#### Conditions

```scheme
(make-condition 'singular-matrix
  (list (cons 'matrix M) (cons 'rank r))
  "Matrix is singular")              ; → condition object

(condition?          c)              ; predicate
(condition-type      c)              ; → symbol
(condition-fields    c)              ; → alist
(condition-message   c)              ; → string or #f
(condition-field     c 'rank)        ; → field value
(condition-is-a?     c 'math-error)  ; → bool (walks hierarchy)
(condition-backtrace c)              ; → list (full traces in v2.2)
```

#### Signalling

```scheme
(signal cond)                      ; non-unwinding: walk handlers, return normally
(warn   'gc-pressure '() "heap")   ; signal a warning condition
(condition-error 'math-error       ; signal then raise if unclaimed
  (list (cons 'expr expr)) "bad")
```

#### handler-bind — non-unwinding handlers

Handlers are called with the full call stack intact.  If a handler returns
normally the next handler in the chain is tried.  Handlers should call
`invoke-restart` rather than return to take meaningful action.

```scheme
(handler-bind
  (('singular-matrix (lambda (c)
      (invoke-restart 'use-pseudoinverse)))
   ('math-error      (lambda (c)
      (display "math error: ") (display (condition-message c)) (newline))))
  body ...)
```

#### with-restarts — named recovery points

Establishes named restarts that `invoke-restart` can jump to.  Returns the
result of `body` or the result of the chosen restart's body.

```scheme
(with-restarts
  ((use-pseudoinverse "Use Moore-Penrose pseudoinverse"
     (pseudoinverse M))
   (use-identity "Use identity matrix"
     (matrix-identity (matrix-rows M)))
   (return-zero "Return zero matrix"
     (make-matrix (matrix-rows M) (matrix-cols M))))
  (matrix-inverse M))
```

```scheme
(invoke-restart 'use-pseudoinverse)  ; jumps to matching with-restarts
(find-restart   'use-pseudoinverse)  ; → restart or #f
```

#### handler-case — unwinding handlers

Like `guard` but dispatches on condition type hierarchy.  Unwinds the stack
when a clause matches.

```scheme
(handler-case
  (matrix-inverse M)
  ((singular-matrix c) (pseudoinverse M))
  ((math-error      c) (error "math failed" (condition-message c)))
  ((error           c) (matrix-identity 2)))
```

The most specific matching type wins.  Unmatched exceptions propagate.

#### ignore-errors

```scheme
(define-values (result err)
  (ignore-errors (matrix-inverse M)))
; result = #f and err = condition if an error was raised
; result = value and err = #f on success
```

#### Standard restarts (available everywhere)

| Name | Meaning |
|---|---|
| `'abort` | Return to top level |
| `'continue` | Continue from signal point |
| `'use-value` | Supply a value and continue |

#### Full example — recovery without losing state

```scheme
(import (curry conditions))

(define (integrate-geodesic metric ic n-steps)
  (let loop ((step 0) (state ic))
    (if (= step n-steps)
        state
        (loop (+ step 1)
          (with-restarts
            ((use-last-state "Continue with current state" state)
             (skip-step      "Skip this step"              state))
            (handler-bind
              (('singular-matrix (lambda (c)
                  ; handler runs with full stack — can log, then recover
                  (display "Warning: singular at step ") (display step) (newline)
                  (invoke-restart 'use-last-state)))
               ('math-error (lambda (c)
                  (invoke-restart 'skip-step))))
              (geodesic-step metric state)))))))
```

### dynamic-wind

`dynamic-wind` guarantees cleanup code runs regardless of how control leaves a body — normal return, exception, or escape continuation:

```scheme
(dynamic-wind before thunk after)
```

`before` is called on entry, `after` on any exit. Both are called with no arguments; the return value of `after` is discarded.

```scheme
; Safe resource cleanup pattern
(dynamic-wind
  (lambda () (display "acquiring\n"))
  (lambda () (error "something went wrong"))
  (lambda () (display "always released\n")))
; => prints "acquiring", then "always released", then raises

; Interaction with call/cc: after runs on escape too
(define log '())
(call-with-current-continuation
  (lambda (k)
    (dynamic-wind
      (lambda () (set! log (cons 'in  log)))
      (lambda () (k 'escaped))
      (lambda () (set! log (cons 'out log))))))
log  ; => (out in)
```

`call-with-port` uses this pattern to close a port on any exit:

```scheme
(call-with-port (open-input-file "data.txt")
  (lambda (port)
    (read port)))   ; port is closed whether read succeeds or raises
```

### Modules and imports

```scheme
(import (scheme base))
(import (curry json))
(import (only (curry crypto) sha256-hex hmac-sha256))
(import (except (curry crypto) md5))
(import (rename (curry json) (json-parse parse-json)))
(import (prefix (curry network) net-))
```

### define-library (R7RS)

```scheme
(define-library (mylib util)
  (export helper transform)
  (import (scheme base))
  (begin
    (define (helper x) ...)
    (define (transform x) ...)))
```

### library (R6RS)

R6RS `library` form is also supported. Body forms are inline rather than wrapped in `(begin ...)`:

```scheme
(library (mylib util)
  (export helper transform)
  (import (rnrs))
  (define (helper x) ...)
  (define (transform x) ...))
```

`(rnrs)` and all standard R6RS sub-library names (`(rnrs base)`, `(rnrs lists)`, `(rnrs io simple)`, `(rnrs records syntactic)`, `(rnrs arithmetic bitwise)`, etc.) are aliases for the global environment — R6RS and R7RS procedure names are almost entirely identical.

R6RS `define-record-type` with `(fields ...)` syntax is also supported, with auto-generated names:

```scheme
(define-record-type point
  (fields (mutable x)
          (mutable y)))

; generates: make-point  point?  point-x  point-y  point-x-set!  point-y-set!
(define p (make-point 3 4))
(point-x-set! p 10)
```

The R6RS form also binds the type name itself (`point` above) to the record type, so a later record can name it as its parent. `(parent <name>)` makes a child type:

```scheme
(define-record-type shape (fields x y))
(define-record-type circle (parent shape) (fields radius))

(define c (make-circle 1 2 5))   ; the parent's fields, then its own
(shape? c)                       ; => #t
(shape-x c)                      ; => 1
(circle-radius c)                ; => 5
```

A child may repeat a parent field name. Not supported: the `protocol`, `sealed`, `opaque` and `nongenerative` clauses are accepted and ignored, and the parent must be a type defined by an R6RS `define-record-type` form that is in scope.

R7RS `define-record-type` (with explicit constructor, predicate, and field specs) continues to work unchanged.

---

## Numeric tower

Arithmetic promotes automatically through the tower:

```
fixnum → bignum → rational → flonum → complex
       → quaternion → octonion → multivector
       → surreal → symbolic
```

When any operand is symbolic, the result is a symbolic expression tree instead of an error.

```scheme
(+ 1/3 1/6)              ; => 1/2  (exact rational)
(sqrt 2)                 ; => 1.4142135623730951
(expt 2 100)             ; => 1267650600228229401496703205376 (bignum)
(magnitude 3+4i)         ; => 5.0
```

Math constants are in scope without any import:

| Name | Value |
|------|-------|
| `e` | 2.718281828459045 (flonum) |
| `pi` | 3.141592653589793 (flonum) |
| `exact-pi` | 100-digit rational approximation |
| `exact-e` | 100-digit rational approximation |

### Quaternions

Quaternions represent rotations in 3D. All standard arithmetic works.

Quaternion literals use the same `a+bi+cj+dk` notation as output. Any subset of terms is accepted, in order:

```scheme
1+2i+3j+4k          ; full quaternion
3j+4k               ; pure imaginary part
+k                  ; unit k
-2.5j
(make-quaternion w x y z)   ; constructor form
```

```scheme
(define q (make-quaternion w x y z))
(quaternion-w q)  (quaternion-x q)
(quaternion-y q)  (quaternion-z q)

(quaternion+ q1 q2)
(quaternion* q1 q2)      ; Hamilton product
(quaternion-conjugate q)
(quaternion-norm q)
(quaternion-normalize q)
(quaternion-inverse q)

; Rotate a 3-vector by a quaternion
(quaternion-rotate-vector q #(0 1 0))

; Standard generic procedures also work on quaternions
(conj q)          ; quaternion conjugate — same as quaternion-conjugate
(abs  q)          ; Euclidean norm ‖q‖ = √(w²+x²+y²+z²)
(eqv? q1 q2)      ; #t iff all four components are equal (value comparison)
(equal? q1 q2)    ; same
(real-part q)     ; the scalar part, a flonum: (real-part 1+2i+3j+4k) => 1.0
(imag-part q)     ; the vector part, a quaternion with a zero real part: 0+2i+3j+4k
```

A complex number `x+yi` mixes with a quaternion as the quaternion `x+yi+0j+0k`,
because `i` is the quaternion's own `i`: `(+ 1+2i+3j+4k 2+i)` is `3+3i+3j+4k`.
A quaternion, a complex number or a real mixed with an octonion gives an octonion
(`+`, `-`, `*`). Quaternion and octonion division by an octonion is not defined.
`real-part` and `imag-part` of an octonion work the same way as for a quaternion;
`equal?` compares all eight parts.

### Octonions

Octonions are a non-associative, non-commutative normed division algebra (dimension 8).

```scheme
(define o (make-octonion e0 e1 e2 e3 e4 e5 e6 e7))
(octonion-ref o 3)       ; component e3
(octonion+ o1 o2)
(octonion* o1 o2)        ; Graves/Cayley multiplication table
(octonion-conjugate o)
(octonion-norm o)
(octonion-normalize o)
```

Note: `(octonion* (octonion* a b) c)` ≠ `(octonion* a (octonion* b c))` in general.

### Multivectors (Clifford algebra)

Multivectors are elements of Cl(p,q,r). They unify scalars, vectors, bivectors, spinors, and rotors.

```scheme
(define mv (make-mv 3 0 0))          ; zero element of Cl(3,0,0)
(mv-set! mv 0 1.0)                   ; set scalar part

(define e1  (mv-e 3 0 0 1))          ; unit basis vector e₁
(define e12 (mv-e 3 0 0 1 2))        ; unit bivector e₁∧e₂

(mv+ a b)                            ; addition
(mv* a b)                            ; geometric product
(mv-wedge a b)                       ; outer product a∧b
(mv-lcontract a b)                   ; left contraction a⌋b
(mv-grade mv k)                      ; grade-k projection
(mv-dual mv)
(mv-reverse mv)                      ; grade-reversal ã
(mv-norm mv)
(mv-ref mv blade)                    ; component by blade bitmap
(mv-signature mv)                    ; → (p q r)
```

See [multivec.md](multivec.md) for the full reference.

### Surreal numbers

The surreal type adds ω (the first infinite ordinal) and ε = 1/ω (the first infinitesimal).

```scheme
(+ omega 3)             ; => ω + 3
(< epsilon 1/1000000)   ; => #t
(> omega 1000000000)    ; => #t
(* omega epsilon)       ; => 1
(auto-diff (lambda (x) (* x x)) 5)  ; => 10  (exact derivative via ε)
```

See [surreal.md](surreal.md) for the full reference.

### CAS interaction with the upper numeric tower

The CAS (symbolic layer) treats numbers as constants. **Fixnum, bignum, rational, flonum, complex, quaternion, octonion, and surreal** values are all recognized as constants — arithmetic operations on them alongside symbolic variables produce symbolic expression trees.

**Quaternions**: fully supported as both CAS constants and symbolic variable types. All arithmetic and transcendental functions work on concrete quaternion values. Declare a quaternion-valued symbolic variable with `(sym-var 'q 'quaternion)` — this routes multiplication through the non-commutative `nc*` product node, preserving factor order.

```scheme
; Quaternion constants work in symbolic expressions
(symbolic x)
(+ x (make-quaternion 1 0 0 0))     ; => (+ x 1+0i+0j+0k)

; Transcendentals on concrete quaternion values work directly
(sin (make-quaternion 1.0 0.5 0.0 0.0))   ; => quaternion result
(exp (make-quaternion 0.0 3.14159 0.0 0.0)) ; ≈ −1  (Euler identity on i-axis)

; Quaternion symbolic variables: multiplication is non-commutative
(define q (sym-var 'q 'quaternion))
(define p (sym-var 'p 'quaternion))
(equal? (* q p) (* p q))  ; => #f
(∂ (* q p) q)             ; => p   (ordered product rule)
```

**Surreals**: `+`, `-`, `*` work as CAS constants. `sqrt`, `sin`, `cos`, `tan`, `exp`, `log`, the inverse and hyperbolic functions, and `expt` of a surreal `x0 + d` (`d` infinitesimal) give `f(x0) + f'(x0)·d`; see [Auto-differentiation](symbolic.md#auto-differentiation).

**Multivectors**: not recognized as numeric constants by the CAS. Mixing a multivector with any symbolic expression will raise an error. Multivectors must be kept in their own computational layer, separate from the CAS.

```scheme
; Unsafe: multivector in symbolic expression
(symbolic x)
(+ x (mv-e 3 0 0 1))    ; error — multivectors are opaque to the CAS
```

### Arithmetic procedures

The numeric tower supports the full R7RS arithmetic library:

```scheme
; Predicates
(number? v)   (complex? v)  (real? v)  (rational? v)  (integer? v)
(exact? v)    (inexact? v)
(exact-integer? v)           ; #t iff fixnum or bignum
(zero? n)     (positive? n)  (negative? n)
(odd? n)      (even? n)

; Comparison (n-ary, any real type)
(= a b ...)   (< a b ...)   (> a b ...)  (<= a b ...)  (>= a b ...)

; Basic arithmetic
(+ a b ...)  (- a b ...)  (* a b ...)  (/ a b ...)
(square x)                   ; (* x x)
(abs x)
(max a b ...)  (min a b ...)
(gcd a b ...)  (lcm a b ...)
(numerator x)  (denominator x)
(expt base exp)

; Integer division
(floor/ n d)                 ; → (values q r)  floor quotient and remainder
(floor-quotient  n d)
(floor-remainder n d)
(truncate/ n d)              ; → (values q r)  truncate-toward-zero
(truncate-quotient  n d)     ; same as quotient
(truncate-remainder n d)     ; same as remainder
(quotient  n d)              ; truncation division (C semantics)
(remainder n d)
(modulo    n d)              ; always same sign as d

; Conversion
(exact n)    (inexact n)
(exact->inexact n)           ; alias
(inexact->exact n)           ; alias

; Rounding (inexact input → inexact result — see R7RS deviations)
(floor n)    (ceiling n)  (truncate n)  (round n)

; Flonum math
(sqrt n)  (exp n)  (log n)  (log n base)
(sin n)  (cos n)  (tan n)
(asin n)  (acos n)  (atan n)  (atan y x)
(sinh n)  (cosh n)  (tanh n)
(asinh n)  (acosh n)  (atanh n)
(floor->exact n)   (ceiling->exact n)  (truncate->exact n)  (round->exact n)

; Integer square root
(exact-integer-sqrt n)       ; → (values s r) such that n = s² + r, s ≥ 0, 0 ≤ r ≤ 2s

; Simplest rational within a tolerance (smallest denominator, then smallest |numerator|)
(rationalize x y)            ; (rationalize 3/10 1/10) → 1/3   (rationalize 0.3 1/10) → 0.3333333333333333
                             ; inexact if x or y is inexact; (rationalize +inf.0 3) → +inf.0,
                             ; (rationalize 3 +inf.0) → 0.0, (rationalize +inf.0 +inf.0) → +nan.0

; Bitwise (exact integers only, read as infinite two's-complement bit strings; bit 0 is the lowest)
(arithmetic-shift n count)
(bitwise-and a b ...)  (bitwise-ior a b ...)  (bitwise-xor a b ...)
(bitwise-not n)
(bit-count n)          ; 1 bits of n >= 0, 0 bits of n < 0: (bit-count -13) → 2
(integer-length n)     ; (integer-length 8) → 4, (integer-length -8) → 3

; R6RS (rnrs arithmetic bitwise), in the core
(bitwise-if mask a b)                     ; bits of a where mask is 1, of b where it is 0
(bitwise-bit-count n)                     ; as bit-count, but -1 - count for n < 0: (bitwise-bit-count -13) → -3
(bitwise-length n)                        ; the same procedure as integer-length
(bitwise-first-bit-set n)                 ; lowest 1 bit, -1 for 0
(bitwise-bit-set? n index)
(bitwise-copy-bit n index bit)            ; bit is 0 or 1
(bitwise-bit-field n start end)           ; bits [start, end) shifted down
(bitwise-copy-bit-field to start end from)
(bitwise-rotate-bit-field n start end count)
(bitwise-reverse-bit-field n start end)
(bitwise-arithmetic-shift n count)        ; the same procedure as arithmetic-shift
(bitwise-arithmetic-shift-left n count)  (bitwise-arithmetic-shift-right n count)
```

The rest of SRFI 151 (`bitwise-eqv`, `bit-set?`, `bit-field-rotate`, `bits->list`, `bitwise-fold`, ...) is a library: `(import (scheme bitwise))` or `(import (srfi 151))`; see [SRFI 151](srfi/s151.md). An index, start or end beyond the fixnum range (2^61) raises `index-out-of-range`, except in `bitwise-bit-set?`, and a result over 2^31 bits raises `index-out-of-range` ("result too large") before it is built.

`bitwise-ior` is the name SRFI 151 (R7RS-large `(scheme bitwise)`), R6RS and SRFI 60 use. `bitwise-or`, curry's old name for it, still works but is deprecated and will be removed in the release after next.

---

## Symbolic CAS

Curry includes a built-in computer algebra system. Declare variables with `symbolic`; ordinary arithmetic on them builds expression trees.

```scheme
(symbolic x)
(+ x 1)                           ; => (+ x 1)
(∂ (* 1/2 m (expt v 2)) v)       ; => (* m v)
(substitute (expt x 2) x 3)       ; => 9
(expand (* (+ x 1) (+ x 2)))      ; => (+ (expt x 2) (* 3 x) 2)
(collect (+ (* 2 x) (* 3 x)) x)   ; => (+ (* 5 x))
```

See [symbolic.md](symbolic.md) for the full reference: differentiation, integration, Wirtinger calculus, complex operators, polynomial operations, output formatting, and Wirtinger calculus.

---

## Strings and characters

```scheme
(string-length "hello")          ; 5
(string-ref "hello" 1)           ; #\e
(string-set! str k ch)           ; replace char in-place (same UTF-8 byte width only)
(substring "hello" 1 3)          ; "el"
(string-append "foo" "bar")      ; "foobar"
(string->number "42")            ; 42
(number->string 255 16)          ; "ff"
(string-upcase "hello")          ; "HELLO"
(string-downcase "HELLO")        ; "hello"
(string-contains "foobar" "oba") ; 2, a character index (or #f)
(string->list "abc")             ; (#\a #\b #\c)
(string-copy str)
(string-copy str start end)      ; substring as fresh string
(string-copy! to at from)        ; copy chars from `from` into `to` at position `at`
(string-fill! str ch)
(string-fill! str ch start end)
(string->symbol "foo")
(symbol->string 'foo)

; Comparisons
(string=? "a" "a")    (string<? "a" "b")    (string>? "b" "a")
(string<=? "a" "b")   (string>=? "b" "a")
; Case-insensitive
(string-ci=? "Foo" "foo")   (string-ci<? ...)   (string-ci>? ...)
(string-ci<=? ...)          (string-ci>=? ...)
```

Characters follow Unicode; `char->integer` returns a Unicode codepoint. `string-set!` works when the replacement character has the same UTF-8 byte width as the original — see [R7RS deviations](#r7rs-deviations) for the constraint.

Character comparators now include the full R7RS set:

```scheme
(char=? ch1 ch2)   (char<? ch1 ch2)   (char>? ch1 ch2)
(char<=? ch1 ch2)  (char>=? ch1 ch2)
(char-ci=? ch1 ch2) ...              ; case-insensitive variants
(char-alphabetic? ch)  (char-numeric? ch)  (char-whitespace? ch)
(char-upper-case? ch)  (char-lower-case? ch)
(char-upcase ch)       (char-downcase ch)  (char-foldcase ch)
(digit-value ch)       ; => 0–9 for digit chars, #f otherwise
```

---

## Lists and pairs

```scheme
(cons 1 '(2 3))   ; (1 2 3)
(car '(1 2 3))    ; 1
(cdr '(1 2 3))    ; (2 3)
(cadr '(1 2 3))   ; 2

(list 1 2 3)
(length '(1 2 3))
(append '(1 2) '(3 4))
(reverse '(1 2 3))
(map (lambda (x) (* x x)) '(1 2 3 4))
(filter odd? '(1 2 3 4 5))
(fold-left  + 0 '(1 2 3 4 5))
(fold-right cons '() '(1 2 3))
(fold-left  + 0 '(1 2) '(3 4))          ; several lists: (f acc x y), 10
(fold-right list '() '(1 2) '(3 4))     ; (f x y acc): (1 3 (2 4 ()))
(for-each display '(1 2 3))
(assoc key alist)
(assq  key alist)
(member x lst)
(list-tail lst k)
(list-ref  lst k)
```

---

## Vectors

```scheme
(vector 1 2 3)
(make-vector 5 0)          ; #(0 0 0 0 0)
(vector? v)
(vector-length v)
(vector-ref v 2)
(vector-set! v 2 99)
(vector->list v)
(vector->list v start end)
(list->vector '(1 2 3))
(vector->string v)         ; vector of chars → string
(string->vector "abc")     ; string → vector of chars
(vector-copy v start end)
(vector-copy! to at from)
(vector-fill! v val start end)
(vector-append v1 v2 ...)  ; returns new vector
(vector-map f v)
(vector-for-each f v)
```

Bytevectors (`#u8(...)`) store raw bytes (0–255):

```scheme
(bytevector 1 2 3)
(make-bytevector k 0)
(bytevector? v)
(bytevector-length bv)
(bytevector-u8-ref bv k)
(bytevector-u8-set! bv k byte)
(bytevector-copy bv)
(bytevector-copy bv start end)
(bytevector-copy! to at from)
(bytevector-copy! to at from start end)
(bytevector-append bv1 bv2 ...)
(utf8->string bv)          ; decode UTF-8 bytes to string
(string->utf8 str)         ; encode string to UTF-8 bytevector
```

---

## Hash tables

```scheme
(make-hash-table)               ; equal?-keyed by default
(make-hash-table mode)           ; 0 = eq?, 1 = eqv?, 2 = equal? -- raw integers,
                                 ; no named Scheme-level constant for these;
                                 ; (srfi s125 hash-tables)'s own make-hash-table
                                 ; takes a real SRFI-128 comparator object instead
(hash-table? obj)
(hash-table-set! t key val)
(hash-table-ref t key default) ; see the callout below -- NOT a failure thunk
(hash-table-exists? t key)
(hash-table-delete! t key)
(hash-table-keys t)
(hash-table-values t)
(hash-table->alist t)
(hash-table-size t)
```

**`hash-table-ref`'s third argument is a plain default *value*, not a failure thunk.** This is the one place curry's core API doesn't follow the convention its own name suggests — R7RS-adjacent SRFIs (SRFI-69, SRFI-125) specify `hash-table-ref`'s third argument as a *thunk*, called only on a miss, precisely so a default requiring real work isn't computed on every call. curry's core primitive takes a plain value instead:

```scheme
(hash-table-ref t "missing-key" '())   ; correct: returns '() on a miss
(hash-table-ref t "missing-key" (lambda () '()))
; WRONG (a genuine, easy mistake): returns the closure itself, uncalled,
; not '() -- (curry ros)'s subscription bookkeeping hit exactly this
; while under active development, and passing that closure straight into
; append crashed the whole process rather than raising a clean error
; (see GH issue #84 -- the crash itself is fixed, `append` now raises
; "append: not a list" on a non-pair, non-nil argument instead of
; segfaulting, but the underlying value-vs-thunk mismatch this section
; documents is exactly what makes that mistake so easy to hit).
```

If you want genuine SRFI-69/125 thunk semantics (and the `hash-table-ref/default` name for the plain-value case, matching the convention those specs actually define), `(import (srfi s69 hash-tables))` or `(import (srfi s125 hash-tables))` — both wrap this core primitive with the corrected semantics rather than replacing it, so `(hash-table-ref t key)` (no default) raises on a miss, `(hash-table-ref t key thunk)` calls `thunk` only on a miss, and `(hash-table-ref/default t key value)` is the plain-value form under its own, unambiguous name. See [`docs/reference/srfi/s69-s90.md`](srfi/s69-s90.md) or [`docs/reference/srfi/s125-s126.md`](srfi/s125-s126.md).

---

## Input / output

### Ports

```scheme
; Open / close
(open-input-file "path")             ; raises file-error on failure
(open-output-file "path")            ; raises file-error on failure
(close-port port)
(close-input-port port)
(close-output-port port)
(call-with-port port proc)           ; closes port on any exit (normal or error)
(call-with-input-file "path" proc)   ; opens file, passes port to proc, closes on exit
(call-with-output-file "path" proc)

; Current-port parameters
(current-input-port)
(current-output-port)
(current-error-port)

; Parameterized current ports (dynamic scope)
(with-input-from-file "path" thunk)  ; rebinds current-input-port for thunk's dynamic extent
(with-output-to-file "path" thunk)

; Port predicates
(port? v)
(input-port? v)
(output-port? v)
(input-port-open? port)
(output-port-open? port)

; String ports
(open-input-string "text")
(open-output-string)
(get-output-string port)
```

### Character / text I/O

```scheme
; Reading
(read)                               ; read one datum (from current-input-port or given port)
(read-char)
(read-char port)
(peek-char)
(peek-char port)
(read-line)
(read-line port)
(read-string k)                      ; read up to k chars, return string (or eof)
(read-string k port)
(char-ready?)                        ; #t if a read would not block: a char is
                                     ; available, or the port is at end of file
(char-ready? port)
(eof-object? v)
(eof-object)                         ; the eof singleton

; Writing
(write obj)                          ; machine-readable (strings quoted, #\x syntax for chars)
(write obj port)
(write-simple obj)                   ; like write but never uses datum labels for shared structure
(write-simple obj port)
(display obj)                        ; human-readable (strings unquoted, chars as characters)
(display obj port)
(newline)
(newline port)
(write-char ch)
(write-char ch port)
(write-string str)
(write-string str port)
(write-string str port start end)    ; write substring
(flush-output-port)
(flush-output-port port)
```

### Binary I/O

```scheme
; Reading bytes
(read-u8)
(read-u8 port)
(peek-u8)
(peek-u8 port)
(u8-ready?)
(u8-ready? port)
(read-bytevector k)                  ; read up to k bytes into fresh bytevector
(read-bytevector k port)
(read-bytevector! bv)                ; read bytes into existing bytevector bv
(read-bytevector! bv port)
(read-bytevector! bv port start end) ; read into bv[start..end)

; Writing bytes
(write-u8 byte)
(write-u8 byte port)
(write-bytevector bv)
(write-bytevector bv port)
(write-bytevector bv port start end)
```

### File operations

```scheme
(file-exists? "path")        ; => #t or #f
(delete-file "path")         ; raises file-error if deletion fails
```

### Process context and time

```scheme
; Environment variables
(get-environment-variable "HOME")        ; => string or #f if unset
(get-environment-variables)              ; => alist of ("name" . "value") pairs

; Process exit
(exit)                       ; exit with 0
(exit code)                  ; exit with fixnum code
(emergency-exit)             ; immediate exit, no finalizers/atexit (maps to _Exit)
(emergency-exit code)

; Error classification
(error-object? v)            ; #t for any error raised by error/raise
(error-object-message e)     ; => string  (also: error-message)
(error-object-irritants e)   ; => list of irritant values
(read-error? v)              ; #t if raised by the reader
(file-error? v)              ; #t if raised by file I/O

; Time
(current-second)             ; => flonum, seconds since Unix epoch (POSIX time)
(current-jiffy)              ; => fixnum, nanoseconds (CLOCK_MONOTONIC)
(jiffies-per-second)         ; => 1000000000
```

---

## Tail calls and continuations

Curry guarantees proper tail calls in all R7RS tail positions. Escape continuations work:

```scheme
(call-with-current-continuation
  (lambda (k)
    (k 42)
    (error "never reached")))
```

Continuations interact correctly with `dynamic-wind`: invoking an escape continuation unwinds all `dynamic-wind` frames entered since the continuation was captured, calling each `after` thunk before the jump.

**Upward continuations are not supported** — see [R7RS deviations](#r7rs-deviations). Delimited continuations (`shift`/`reset`) are on the roadmap.

---

## Parallel map, reduce, and for-each

`reduce` automatically parallelises over multiple CPU cores when the list is long enough. `map` does not, unless the program asks for it with `set-map-parallel-threshold!` (it did until 1.42); `map/par` is the explicit parallel `map`, whatever the length. `map`, `map/seq`, `for-each` and `vector-map` are written in Scheme (`src/core.scm`), so a continuation captured by `call/cc-full` inside them can be re-entered. A continuation captured on a pool thread (`map/par`, or `map` after `set-map-parallel-threshold!`) cannot be re-entered from the calling thread. `for-each/par` is an explicit opt-in parallel variant of `for-each` for independent side effects. The multi-list form of `map` and `for-each/par` always runs sequentially; parallelism applies to the single-list form only.

| Procedure | Description |
|-----------|-------------|
| `(map f lst)` | Sequential, unless `(set-map-parallel-threshold! n)` was called: then parallel when `(length lst) ≥ n` |
| `(map f lst1 lst2 ...)` | Always sequential (multi-list form) |
| `(map/seq f lst ...)` | Always sequential; same contract as R7RS `map`; the same procedure as `map` without the pool switch |
| `(map/par f lst)` | Parallel whenever the pool can be used (2 elements or more, whatever the threshold), unless on a worker thread or under `with-exception-handler`; `f` must be safe to call from several threads and must not depend on call order |
| `(map/par f lst1 lst2 ...)` | Multi-list form: always sequential |
| `(reduce f identity lst)` | Parallel reduce when list is long enough |
| `(reduce/seq f identity lst)` | Always sequential |
| `(for-each f lst ...)` | Always sequential; R7RS `for-each` |
| `(for-each/par f lst)` | Parallel — elements processed concurrently, order unspecified |
| `(for-each/par f lst1 lst2 ...)` | Multi-list form: always sequential |
| `(map-parallel-threshold)` | Return the current threshold, used by `reduce`, `for-each/par` and `map` once turned on (default: 8) |
| `(set-map-parallel-threshold! n)` | Set the threshold to positive integer `n` and turn the automatic parallel `map` on at `n` elements |
| `(set-map-parallel-threshold! #f)` | Turn the automatic parallel `map` off again (the default); the threshold for `reduce` and `for-each/par` is kept |
| `(hardware-concurrency)` | Number of logical CPUs (= pool thread count) |

```scheme
; Map over a million elements — parallelises automatically
(map (lambda (x) (* x x)) (iota 1000000))

; Force sequential (ordered side-effects, or per-element cost too small)
(map/seq display (iota 10))

; Sum a million numbers in parallel
(reduce + 0 (iota 1000000))

; Sequential reduce
(reduce/seq + 0 '(1 2 3))

; Parallel for-each — fire off independent work concurrently
; (use a mutex when accessing shared state)
(import (curry sync))
(define mu (make-mutex))
(define results (make-vector 1000 0))
(for-each/par
  (lambda (i)
    (let ((v (expensive-compute i)))   ; parallel: each i computed concurrently
      (mutex-lock! mu)
      (vector-set! results i v)        ; serialised: shared state write
      (mutex-unlock! mu)))
  (iota 1000))

; Raise threshold to avoid parallelism for cheap operations
(set-map-parallel-threshold! 10000)
```

Parallelism is implemented with a **persistent thread pool** (one thread per logical CPU, created once at startup) backed by **Chase-Lev work-stealing deques**. Work is split into 4× more chunks than there are threads; idle workers steal excess chunks from busy workers, eliminating static load imbalance. There is no per-call thread-spawn overhead — the pool is always warm. For `map`, results are assembled in the original order regardless of completion order. For `for-each/par`, side effects may occur in any order — use `(curry sync)` mutexes when accessing shared mutable state. Exceptions in worker threads propagate back to the caller. Use `(hardware-concurrency)` to query the pool thread count (= logical CPUs).

**`reduce` identity contract**: `identity` must satisfy `(f identity x) = x` for all `x` in the list. It is used only for the empty-list case — it is not used as a per-thread seed, so it is applied at most once regardless of thread count. This means `(reduce + 0 '())` returns `0` and `(reduce + 0 '(1 2 3))` returns `6`, as expected.

Use sequential variants (`map/seq`, `reduce/seq`, `for-each`) when:
- The operation has ordered side-effects (`display`, I/O, actor sends)
- Per-element cost is very small (fixnum arithmetic, list access) — thread overhead dominates below ~10 µs/element
- You need predictable single-threaded behaviour in tests

---

## Random numbers (SRFI-27)

Curry provides the SRFI-27 random-number API. The global source is seeded from `/dev/urandom` on first use.

| Procedure | Description |
|-----------|-------------|
| `(random-real)` | Uniform flonum in \[0, 1) |
| `(random-integer n)` | Uniform exact integer in \[0, n) |
| `(random-source-randomize! src)` | Re-seed from `/dev/urandom` |
| `(random-source-pseudo-randomize! src i j)` | Accepted (seeds ignored — same as randomize!) |
| `(make-random-source)` | Returns `default-random-source` |
| `(random-source? v)` | Predicate — true for any symbol |
| `(random-source->random-real src)` | Returns the `random-real` procedure |
| `(random-source->random-integer src)` | Returns the `random-real` procedure |
| `default-random-source` | The global random source (a symbol) |

```scheme
; Roll a d20
(+ 1 (random-integer 20))

; Random flonum
(random-real)   ; => e.g. 0.7341...

; Re-seed the global source
(random-source-randomize! default-random-source)

; Build a shuffler
(define (shuffle lst)
  (let* ((v (list->vector lst))
         (n (vector-length v)))
    (do ((i (- n 1) (- i 1)))
        ((= i 0) (vector->list v))
      (let* ((j (random-integer (+ i 1)))
             (tmp (vector-ref v i)))
        (vector-set! v i (vector-ref v j))
        (vector-set! v j tmp)))))

(shuffle '(1 2 3 4 5))   ; => some permutation
```

The underlying generator is xoshiro256+, a fast, high-quality 256-bit PRNG. It is not cryptographically secure; use `(curry crypto)` for that.

---

## Actor model

Actors are lightweight concurrent processes. Each actor runs in its own thread sharing the GC heap.

```scheme
; Spawn an actor from a thunk
(define a (spawn (lambda ()
  (let loop ()
    (let ((msg (receive)))
      (display msg)
      (newline)
      (loop))))))

; Send a message (non-blocking)
(send! a "hello")
(send! a 42)

; Receive in the current actor (blocks until a message arrives)
(define msg (receive))

; Who am I?
(self)               ; => current actor handle (the main thread is an actor: id 0, name main)

; Check if alive
(actor-alive? a)
```

Actors communicate exclusively through message passing. There are no shared mutable variables (except the GC heap — use actors as the synchronization boundary).

Curry also provides **CSP channels** (`make-channel`, `channel-send!`, `channel-recv!`) for pipeline-style communication, and **Software Transactional Memory** (`atomically`, `tvar-read`, `tvar-write!`, `retry`) for composable atomic updates to shared state. All three models — actors, channels, and STM — share the same GC heap and can be freely combined. See the [concurrency reference](concurrency.md) for the full API and guidance on choosing between them.

The `sync` module provides low-level mutexes, condition variables, and semaphores for C interop or building higher-level primitives.

---

## Procedure tracing

`trace` and `untrace` wrap a named procedure with enter/exit instrumentation. Trace output goes to stderr.

```scheme
(define (fact n) (if (<= n 1) 1 (* n (fact (- n 1)))))

(trace 'fact)
(fact 4)
; [trace] --> (fact 4)
; [trace] --> (fact 3)
; [trace] --> (fact 2)
; [trace] --> (fact 1)
; [trace] <-- fact = 1
; [trace] <-- fact = 2
; [trace] <-- fact = 6
; [trace] <-- fact = 24

(untrace 'fact)
(traced? fact)      ; => #f
```

| Procedure | Description |
|-----------|-------------|
| `(trace 'name)` | Wrap the global binding of `name` with trace instrumentation |
| `(untrace 'name)` | Unwrap, restoring the original procedure |
| `(traced? x)` | `#t` if `x` is a traced-procedure wrapper |

`trace` and `untrace` take **quoted symbols**, not values.

---

## Module search path

Modules are located by mapping a name-list to a file path:

```
(curry json)     →  curry/json.so
(curry crypto)   →  curry/crypto.so
(mylib util)     →  mylib/util.scm
```

Search order:
1. Paths in `CURRY_MODULE_PATH` (colon-separated)
2. `{exe-dir}/mods/` (build tree)
3. `{exe-dir}/../lib/curry/modules/` (installed)
4. `lib/curry/modules/` (relative to working directory)

Each directory is tried for `.so`, `.dylib`, `.sld`, `.scm` in that order.

---

## Module reference

| Module | Tier | Description |
|--------|------|-------------|
| [`(curry json)`](module-json.md) | Standard | JSON parse and serialise |
| [`(curry network)`](module-network.md) | Standard | TCP/UDP sockets |
| [`(curry redis)`](module-redis.md) | Standard | Redis client (RESP2) |
| [`(curry regex)`](module-regex.md) | Standard | POSIX extended regular expressions |
| [`(curry stm)`](concurrency.md) | Standard | STM tvars, `atomically`, `retry`, `or-else`, `select` |
| [`(curry sync)`](module-sync.md) | Standard | Mutex, condvar, semaphore |
| [`(curry sqlite)`](module-sqlite.md) | Standard | SQLite3 |
| [`(curry mcp)`](mcp-clients.md) | Standard | Model Context Protocol server |
| [`(curry crypto)`](module-crypto.md) | Standard | SHA-256, HMAC, base64 |
| [`(curry ldap)`](module-ldap.md) | Standard | LDAP directory access |
| [`(curry storage)`](module-storage.md) | Standard | S3, Azure Blob, Swift |
| [`(curry graphql)`](module-graphql.md) | Standard | GraphQL HTTP client |
| [`(curry image)`](module-image.md) | Standard | PNG/JPEG/GIF image I/O |
| [`(curry git)`](module-git.md) | Standard | Git repository access (libgit2) |
| [`(curry ode)`](module-ode.md) | Standard | ODE solvers (RK45, Euler) |
| [`(curry pde)`](module-pde.md) | Standard | PDE solvers: heat, wave, Poisson, method of lines |
| [`(curry pde-symbolic)`](module-pde-symbolic.md) | Standard | Symbolic PDE analysis: separation of variables, characteristics |
| [`(curry sicm)`](module-sicm.md) | Standard | Classical mechanics (SICM): Lagrangian, Hamiltonian, rigid body, symplectic integration |
| [`(curry qt6)`](module-qt6.md) | Optional | Qt6 windowing, 2D graphics, widgets; GPU rendering and compute via QRhi ([`gpu-*`](module-qt6-gpu.md)) |
| [`(curry plplot)`](module-plplot.md) | Optional | PLplot scientific plotting |
| [`(curry mqtt)`](module-mqtt.md) | Optional | MQTT client with TLS |
| [`(curry neo4j)`](module-neo4j.md) | Optional | Neo4j graph database (Bolt) |
| [`(curry vecdb)`](module-vecdb.md) | Optional | Nearest-neighbour vector database |

---

## Three-language syntax

Curry supports three syntaxes for the same language, interchangeably:

1. **English (R7RS)** — standard Scheme: `define`, `lambda`, `if`, `+`, `-`, `map`, …
2. **Transliterated Akkadian** — Standard Babylonian Akkadian in Latin script: `šakānum`, `epēšum`, `šumma`, …
3. **Cuneiform** — the same words in Unicode cuneiform script: `𒁹`, `𒇽`, `𒋗𒈠`, …

All three resolve to the same internal operations and can be mixed freely within a single program.  Coverage extends beyond R7RS to the full numeric tower: symbolic CAS, surreal numbers, quantum superposition, and Clifford multivectors all have Akkadian names drawn from attested Old Babylonian vocabulary.

### Selected vocabulary

| English | Akkadian | Cuneiform | Notes |
|---------|----------|-----------|-------|
| `define` | `šakānum` | `𒁹` | DIŠ — to place / establish |
| `lambda` | `epēšum` | `𒇽` | LU2 — to do / make; person/agent |
| `if` | `šumma` | `𒋗𒈠` | the actual Akkadian conditional particle |
| `+` | `matāḫum` | `𒋻𒁹` | TAR.DIŠ — attested O.B. math term for addition |
| `-` | `ḫarāṣum` | `𒇲𒌑` | LAL.UD — to cut / reduce |
| `*` | `šutakūlum` | `𒈧𒁹` | MAŠ.DIŠ — attested O.B. term for multiplication |
| `/` | `zâzum` | `𒈧` | MAŠ — attested O.B. term for division |
| `sqrt` | `ibum` | `𒅁𒁹` | IB.DIŠ — "the side"; the Babylonian term for square root |
| `car` | `rēšum` | `𒊕` | SAG — *head* |
| `cdr` | `zibbatum` | `𒆜` | KUN — *tail* |
| `display` | `naṭālum` | `𒅆` | IGI — eye / to look upon |
| `spawn` | `wālādum` | `𒅁𒀀` | IB.A — to beget |
| `send!` | `šapārum` | `𒌝𒂗` | UM.EN — to send a tablet |
| `sym-diff` / `∂` | `māḫirum` | `𒄭𒊕` | "the going rate" — O.B. exchange rate → derivative |
| `integrate` / `∫` | `eqlum` | `𒀭𒆠` | "field/area" — O.B. math term for area |
| `sym-var` | `la-idûm` | `𒉡𒅆` | "the not-known" — the algebraic unknown |
| `simplify` | `šuklulum` | `𒁹𒆠𒁹` | "to make complete/perfect" |
| `omega` (ω) | `dāriš` | `𒀭𒀭` | "forever" — the first infinite surreal |
| `epsilon` (ε) | `ṣiḫrum-ṣīrum` | `𒉡𒉡𒉡` | "supremely tiny" — the first infinitesimal surreal |

The full vocabulary is in [akkadian-reference.md](akkadian-reference.md).

### Example — kinetic energy in three syntaxes

```scheme
; English (R7RS)
(define (kinetic-energy m v)
  (* 1/2 m (* v v)))

; Transliterated Akkadian
(šakānum (kinetic-energy m v)
  (šutakūlum 1/2 m (šutakūlum v v)))

; Cuneiform
(𒁹 (kinetic-energy m v)
  (𒈧𒁹 1/2 m (𒈧𒁹 v v)))
```

### Example — symbolic differentiation in Akkadian

```scheme
; Bind the unknown (la-idûm = "the not-known")
(symbolic x)

; ∂(x³)/∂x — in full Akkadian
(naṭālum (māḫirum (napḫarum x 3) x))
(pirištu)
; => (* 3 (expt x 2))

; ∫ x dx — eqlum = "field"
(naṭālum (eqlum x x))
(pirištu)
; => (/ (expt x 2) 2)
```

### Error messages

All runtime errors carry a Standard Babylonian preamble:

```
𒀭 ḫiṭītu — šumu lā šakin:
  unbound variable: foo
```

The DINGIR sign (𒀭) is the divine determinative. `ḫiṭītu` means *fault* or *error*. The Akkadian phrase identifies the category; the English line gives the specific detail.

See [akkadian-reference.md](akkadian-reference.md) for the complete error phrase catalogue and full vocabulary.

---

## REPL commands

| Command | Effect |
|---------|--------|
| `,quit` or `,exit` | Exit |
| `,help` | Show commands |
| `,gc` | Force a GC cycle |
| `,env` | List all global bindings |

When built with `libreadline`, the REPL provides line editing (arrow keys, Ctrl-A/E, Ctrl-R incremental history search), persistent history in `~/.curry_history` (last 500 entries), and multi-line input (prompt changes to `... ` when an expression spans multiple lines).

Without readline the REPL uses basic `fgets`-based input.

---

## Environment variables

| Variable | Effect |
|----------|--------|
| `CURRY_MODULE_PATH` | Colon-separated extra module search directories |
