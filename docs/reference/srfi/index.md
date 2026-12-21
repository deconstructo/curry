# SRFI Compatibility: `(srfi sN …)`

Curry ships a set of pure-Scheme SRFI compatibility libraries under the `(srfi sN name)` namespace — a naming convention used by several Scheme implementations so that the same `(import …)` line works across them. The libraries delegate to Curry's built-ins wherever the procedure is already present; only missing names are defined in Scheme.

## Bare-number `(srfi N)` shims

The naming convention SRFI 97 itself specifies — and the one Chibi-Scheme and Gauche actually implement — is a bare-number library name with no descriptive component: `(import (srfi 1))`, not `(import (srfi s1 lists))`. For every library below, curry also ships a one-line manifest `lib/curry/modules/srfi/N.sld` that just imports the `(srfi sN name)` library and re-exports everything it exports, so both spellings work. It's a `.sld` (Scheme Library Definition), not `.scm` — a pure re-export declaration with no implementation of its own, distinct from the real `.scm` implementation file it imports; curry's module loader accepts either extension at a given library path, trying `.sld` first:

```scheme
(import (srfi 1))          ; same bindings as...
(import (srfi s1 lists))   ; ...this
```

`(srfi N)` library names use an *exact non-negative integer* as the second component, which R7RS's library-name grammar explicitly permits alongside identifiers. Note for combining multiple `(srfi N)` imports in one program: several of these libraries deliberately share generic names on purpose (`(srfi 69)`/`(srfi 90)` and `(srfi 125)`/`(srfi 126)` both touch hash tables, `(srfi 113)` touches sets) — if two imported libraries export the *same* name with different behavior (e.g. `(srfi 69)`'s and `(srfi 125)`'s both-named `make-hash-table`), only one wins in that flat top-level scope, same as any Scheme's colliding-import behavior. `(srfi 125)`/`(srfi 126)` avoid this with each other (`hash-table-*` vs `hashtable-*`), so they're safe to combine with each other, just not with `(srfi 69)`/`(srfi 90)`.

## `(srfi srfi-N)` shims

[SRFI-261](https://srfi.schemers.org/srfi-261/) (finalized 2025-12-07) specifies `(srfi srfi-N)` as *the* portable library-name form going forward — distinct from both the bare `(srfi N)` shorthand above (which SRFI-261 also documents, as a restricted alternative) and curry's own descriptive `(srfi sN name)` naming, and silent on the latter. Curry ships a `(srfi srfi-N)` shim for every library below, identical in shape to the `(srfi N)` shims (same file, same one-line re-export, just one more library-name segment):

```scheme
(import (srfi srfi-1))     ; same bindings as...
(import (srfi 1))          ; ...this, and...
(import (srfi s1 lists))   ; ...this
```

The same import-collision caveat as `(srfi N)` above applies identically here (it's the same underlying `(srfi sN name)` library either way).

## Available `(srfi sN name)` libraries

| Library | SRFI | Description |
|---------|------|-------------|
| *no import — built into core `cond-expand`* ([`s0.md`](s0.md)) | [SRFI-0](https://srfi.schemers.org/srfi-0/) | Feature-based conditional expansion — implemented directly in the compiler/evaluator, not a library shim (`cond-expand` is a hardcoded special form; see `s0.md`) |
| [`(srfi s1 lists)`](s1.md) | [SRFI-1](https://srfi.schemers.org/srfi-1/) | List library |
| [`(srfi s4 uniform-vectors)`](s4.md) | [SRFI-4](https://srfi.schemers.org/srfi-4/) | Homogeneous numeric vectors — u8/s8/u16/s16/u32/s32/u64/s64vector from `(curry typedvec)` plus f64vector from `(curry f64vector)`; no f32vector (curry's numeric tower has no native single-precision type) |
| [`(srfi s8 receive)`](s8.md) | [SRFI-8](https://srfi.schemers.org/srfi-8/) | `receive` multiple-values binding macro — shadows curry's own actor `receive` special form when imported |
| [`(srfi s9 records)`](s9.md) | [SRFI-9](https://srfi.schemers.org/srfi-9/) | `define-record-type` — thin re-export of curry's own core special form, a strict superset of SRFI-9's grammar |
| [`(srfi s14 char-sets)`](s14.md) | [SRFI-14](https://srfi.schemers.org/srfi-14/) | Character sets — construction, iteration, set algebra, and the standard predefined sets (`char-set:letter`, `char-set:whitespace`, etc), backed by a sorted-range representation over curry's full Unicode codepoint space |
| [`(srfi s18 multithreading)`](s18.md) | [SRFI-18](https://srfi.schemers.org/srfi-18/) | Thread/mutex/condition-variable naming over curry's actor `spawn` and `(curry sync)` |
| [`(srfi s19 time)`](s19.md) | [SRFI-19](https://srfi.schemers.org/srfi-19/) | Time/date objects, Julian Day conversions, `strftime`-style formatting — requires `-DBUILD_MODULE_POSIX=ON` (default) for `current-time` |
| [`(srfi s26 cut)`](s26.md) | [SRFI-26](https://srfi.schemers.org/srfi-26/) | `cut`/`cute` — partial application without writing `lambda` by hand; the reference implementation verbatim (its recursive-macro shape found and drove a real curry `syntax-rules` hygiene fix — see the doc page) |
| [`(srfi s27 random-bits)`](s27.md) | [SRFI-27](https://srfi.schemers.org/srfi-27/) | Random-number sources |
| [`(srfi s28 format)`](s28.md) | [SRFI-28](https://srfi.schemers.org/srfi-28/) | `format` — `~a`/`~s`/`~%`/`~~` directives, plus SRFI-29's `~N@*` positional-reference extension (one shared format engine for both SRFIs) |
| [`(srfi s29 localization)`](s29.md) | [SRFI-29](https://srfi.schemers.org/srfi-29/) | Locale-sensitive message bundles — `current-language`/`current-country`/`current-locale-details`, `declare-bundle!`, `localized-template`, with fallback search |
| [`(srfi s31 rec)`](s31.md) | [SRFI-31](https://srfi.schemers.org/srfi-31/) | `rec` — a special form for self-referential (typically recursive-lambda) expressions without a surrounding `define`/`letrec` |
| [`(srfi s41 streams)`](s41.md) | [SRFI-41](https://srfi.schemers.org/srfi-41/) | Lazy, memoizing streams — a stream is literally a curry promise, built directly on core `delay-force`; `stream?` is therefore looser than the spec (see `s41.md`) |
| [`(srfi s45 lazy)`](s45.md) | [SRFI-45](https://srfi.schemers.org/srfi-45/) | `lazy`/`eager` for iterative lazy algorithms — thin aliases over curry's own core `delay-force`/`make-promise`, which already implement SRFI-45's semantics |
| [`(srfi s54 cat)`](s54.md) | [SRFI-54](https://srfi.schemers.org/srfi-54/) | `cat` — order-independent object-to-string formatting (width, padding, precision, radix, separators, pipes, converters) |
| [`(srfi s59 vicinity)`](s59.md) | [SRFI-59](https://srfi.schemers.org/srfi-59/) | Vicinity (directory-of-a-path) string utilities |
| *no import — built into core `cond`* ([`s61.md`](s61.md)) | [SRFI-61](https://srfi.schemers.org/srfi-61/) | Extended `cond` arrow clause, `(generator guard => receiver)` — implemented directly in the compiler/evaluator, not a library shim (`cond` is a hardcoded special form; see `s61.md`) |
| [`(srfi s64 testing)`](s64.md) | [SRFI-64](https://srfi.schemers.org/srfi-64/) | Unit-testing framework — test cases/groups, skip/expect-fail specifiers, pluggable test runners; curry's own test suites use this |
| [`(srfi s69 hash-tables)`](s69-s90.md) | [SRFI-69](https://srfi.schemers.org/srfi-69/) | Basic hash tables — full API, wrapping curry's built-in hash table with corrected `hash-table-ref` semantics |
| [`(srfi s78 lightweight-testing)`](s78.md) | [SRFI-78](https://srfi.schemers.org/srfi-78/) | `check`/`check-set-mode!`/`check-reset!`/`check-passed?`/`check-report` lightweight inline testing — `'off` mode never evaluates `expr` at all, matching the reference implementation; `check-ec` (the SRFI-42 comprehension variant) not implemented, curry has no SRFI-42 |
| [`(srfi s90 hash-tables)`](s69-s90.md) | [SRFI-90](https://srfi.schemers.org/srfi-90/srfi-90.html) | `make-table`, a keyword-argument hash-table constructor layered on `(srfi s69 hash-tables)` |
| [`(srfi s95 sorting)`](s95.md) | [SRFI-95](https://srfi.schemers.org/srfi-95/) | `sort`/`sort!`/`merge`/`merge!`/`sorted?` — `(sequence less? [key])` argument order, over lists and vectors; a thin shim over `(srfi s132 sorting)`'s real merge-sort logic |
| [`(srfi s98 os-environment-variables)`](s98.md) | [SRFI-98](https://srfi.schemers.org/srfi-98/) | `get-environment-variable(s)` — thin re-export of native builtins |
| [`(srfi s106 sockets)`](s106.md) | [SRFI-106](https://srfi.schemers.org/srfi-106/) | Basic Socket Interface — native primitives in `(curry network)` (`modules/network/srfi106.c`), requires `-DBUILD_MODULE_NETWORK=ON` (default, always-on) |
| [`(srfi s111 boxes)`](s111.md) | [SRFI-111](https://srfi.schemers.org/srfi-111/) | Single-slot mutable box — `box`/`box?`/`unbox`/`set-box!` |
| [`(srfi s112 environment-inquiry)`](s112.md) | [SRFI-112](https://srfi.schemers.org/srfi-112/) | Implementation/OS/machine identity queries — thin re-export of `(curry posix)`, requires `-DBUILD_MODULE_POSIX=ON` (default) |
| [`(srfi s113 sets-and-bags)`](s113.md) | [SRFI-113](https://srfi.schemers.org/srfi-113/) | Sets — comparator-adapter wrapper over curry's native set; bags — pure-Scheme multiset on a comparator-adapted hash table |
| [`(srfi s120 timer)`](s120.md) | [SRFI-120](https://srfi.schemers.org/srfi-120/) | Timer APIs — background-thread task scheduler (one-shot/periodic), built on `(curry sync)`'s mutex/condvar and `current-jiffy`'s monotonic clock |
| [`(srfi s125 hash-tables)`](s125-s126.md) | [SRFI-125](https://srfi.schemers.org/srfi-125/) | Comparator-keyed "intermediate" hash tables, layered on curry's native eq?/eqv?/equal? table |
| [`(srfi s126 hashtables)`](s125-s126.md) | [SRFI-126](https://srfi.schemers.org/srfi-126/) | R6RS-style `hashtable-*` naming, layered on `(srfi s125 hash-tables)` |
| [`(srfi s128 comparators)`](s128.md) | [SRFI-128](https://srfi.schemers.org/srfi-128/) | Comparator type, basic-type comparators, simplified compound pair/list/vector comparators, `default-comparator` |
| [`(srfi s132 sorting)`](s132-s133.md) | [SRFI-132](https://srfi.schemers.org/srfi-132/) | `list-sort`/`vector-sort`(`!`) — every variant is the same stable merge sort |
| [`(srfi s133 vectors)`](s132-s133.md) | [SRFI-133](https://srfi.schemers.org/srfi-133/) | Vector extras layered on curry's native vector ops: fold, index/count/any/every, binary-search, concatenate, unfold |
| [`(srfi s141 division-operators)`](s141.md) | [SRFI-141](https://srfi.schemers.org/srfi-141/) | `ceiling`/`round`/`euclidean`/`balanced` division-operator families — the two R7RS doesn't already standardize (`floor`/`truncate` are core R7RS) |
| [`(srfi s145 assume)`](s145.md) | [SRFI-145](https://srfi.schemers.org/srfi-145/) | `assume` runtime invariant declaration (always checked, never elided) |
| [`(srfi s151 bitwise)`](s151.md) | [SRFI-151](https://srfi.schemers.org/srfi-151/) | Bitwise operations; also `(srfi 151)` and R7RS-large `(scheme bitwise)`. Built on the core bitwise procedures and the R6RS `(rnrs arithmetic bitwise)` names |
| [`(srfi s158 generators-and-accumulators)`](s158.md) | [SRFI-158](https://srfi.schemers.org/srfi-158/) | Generator/accumulator combinators; `make-coroutine-generator` via a real thread |
| [`(srfi s160 uniform-vectors)`](s160.md) | [SRFI-160](https://srfi.schemers.org/srfi-160/) | Extended homogeneous numeric vector ops (map/fold/filter/comparator/generator) for all 9 kinds, layered on `(srfi s4 uniform-vectors)` |
| [`(srfi s170 posix)`](s170.md) | [SRFI-170](https://srfi.schemers.org/srfi-170/) | POSIX API (subset) — thin re-export of `(curry posix)`, requires `-DBUILD_MODULE_POSIX=ON` (default) |
| [`(srfi s174 posix-timespecs)`](s174.md) | [SRFI-174](https://srfi.schemers.org/srfi-174/) | Immutable `(seconds nanoseconds)` time-instant type |
| [`(srfi s176 version-flag)`](s176.md) | [SRFI-176](https://srfi.schemers.org/srfi-176/) | `version-alist` plus a `-V` CLI flag printing the same info in LOSE (Line-Oriented S-Expressions) format |
| [`(srfi s189 maybe-either)`](s189.md) | [SRFI-189](https://srfi.schemers.org/srfi-189/) | Maybe/Either optional-value container types — constructors, accessors, monadic bind/compose, six payload-conversion protocols, `maybe-let*`/`either-guard` and friends, trivalent logic |
| [`(srfi s194 random-data-samples)`](s194.md) | [SRFI-194](https://srfi.schemers.org/srfi-194/) | Random integer/real/boolean/char generators plus distribution samplers |
| [`(srfi s195 multiple-value-boxes)`](s195.md) | [SRFI-195](https://srfi.schemers.org/srfi-195/) | Multiple-value boxes — extends `(srfi s111 boxes)` with `box-arity`/`unbox-value`/`set-box-value!` |
| [`(srfi s208 nan-procedures)`](s208.md) | [SRFI-208](https://srfi.schemers.org/srfi-208/) | Dissect/construct IEEE-754 NaN sign/quiet/payload bits — `make-nan`, `nan-negative?`, `nan-quiet?`, `nan-payload`, `nan=?`; backed by two new core bit-pun primitives, `%flonum-raw-bits`/`%raw-bits->flonum` |
| [`(srfi s209 enums)`](s209.md) | [SRFI-209](https://srfi.schemers.org/srfi-209/) | Enums and enum sets — typed, ordered symbolic constants with a name/ordinal/value, grouped into disjoint enum types; `define-enum`/`define-enumeration` sugar |
| [`(srfi s210 multiple-values)`](s210.md) | [SRFI-210](https://srfi.schemers.org/srfi-210/) | Multiple-values convenience syntax/procedures layered on `call-with-values`: `apply/mv`, `call/mv`, `bind/mv`, `case-receive`, `set!-values`, and more |
| [`(srfi s212 aliases)`](s212.md) | [SRFI-212](https://srfi.schemers.org/srfi-212/) | `define-alias` — works for aliasing an ordinary value/procedure; can't alias a macro or one of curry's hardcoded special forms (same class of limit as SRFI-61, see `s212.md`) |
| [`(srfi s215 log)`](s215.md) | [SRFI-215](https://srfi.schemers.org/srfi-215/) | Central log exchange |
| [`(srfi s224 fxmappings)`](s224.md) | [SRFI-224](https://srfi.schemers.org/srfi-224/) | Integer (fixnum-key) mappings — construction, `fxmapping-alter`/`-update`, set-theoretic combination, sorted-key interval queries; a sorted-alist backing, not the sample implementation's Patricia trie |
| [`(srfi s225 dictionaries)`](s225.md) | [SRFI-225](https://srfi.schemers.org/srfi-225/) | Generic key/value dictionary interface (Dictionary Type Objects) over alists and curry's own hash tables — `dict-ref`, `dict-set!`, `dict-fold`, `make-dto`, etc. |
| [`(srfi s227 optional-arguments)`](s227.md) | [SRFI-227](https://srfi.schemers.org/srfi-227/) | `opt-lambda`, `let-optionals`/`let-optionals*`, `default-object`/`default-object?` — spelled with `#:optional`/`#:rest`, not `#!optional`/`#!rest` |
| [`(srfi 166 ...)`](s166.md) | [SRFI-166](https://srfi.schemers.org/srfi-166/) | Monadic formatting — `show`, `fn`/`with` state variables, numbers, padding/trimming, `columnar`/`wrapped`/`justified`, terminal-aware widths (CJK, emoji, cuneiform), ANSI color; `columnar` and `trimmed/lazy` work without re-entrant continuations |
| [`(srfi 272 ...)`](s272.md) | [SRFI-272](https://srfi.schemers.org/srfi-272/) (Final) | Layered pretty printer — five `pp`-shaped tiers (minimalist/basic/intermediate/advanced/fancy) with style-driven layout, terminal-column widths for Unicode and cuneiform, comment-preserving `pprint-file`, plus independent `colorize`/`measure` libraries; `show` bridge to SRFI-166 |
| [`(srfi s238 codesets)`](s238.md) | [SRFI-238](https://srfi.schemers.org/srfi-238/) | `errno`/`signal`/`http-status` code ⟷ symbol ⟷ message lookup — thin re-export of `(curry codesets)`, requires `-DBUILD_MODULE_CODESETS=ON` (default) |
| [`(srfi s252 property-testing)`](s252.md) | [SRFI-252](https://srfi.schemers.org/srfi-252/) | Property-based testing layered on `(srfi s64 testing)`: `test-property` and friends, plus a fixed suite of type/number generators |
| [`(srfi s253 data-checking)`](s253.md) | [SRFI-253](https://srfi.schemers.org/srfi-253/) | Argument/return-value validation: `check-arg`, `values-checked`, `check-case`, `lambda-checked`, `case-lambda-checked`, `define-checked`, `define-record-type-checked` — works with curry's full extended type system (any predicate is a checker) |
| [`(srfi s263 prototype-objects)`](s263.md) | [SRFI-263](https://srfi.schemers.org/srfi-263/) | Self-inspired prototype/message-passing object system — complements, doesn't replace, `(curry oop)` |
| [`(srfi s273 extensions)`](s273.md) | [SRFI-273](https://srfi.schemers.org/srfi-273/) | Extends `(srfi 253)`: `=> (predicate ...)` return-value checking on `lambda-checked`/`case-lambda-checked`/`define-checked`, `check-impl?`, `define-check`, `declare-checked`, `define-values-checked` |
| [`(srfi s279 inspect)`](s279.md) | [SRFI-279](https://srfi.schemers.org/srfi-279/) (draft) | `inspect-properties`/`inspect-describe` generic introspection protocol — curry-native implementation, not a port of the SRFI's own reference code (which depends on four other SRFIs curry doesn't have) |

## Portability note

Code written against any library above is compatible with Guile, Chicken (via the `srfi-egg`), Chibi-Scheme, and other implementations that follow the same `(srfi sN name)`/`(srfi N)` naming convention. The only two deviations are [`(srfi s27 random-bits)`](s27.md), which uses xoshiro256+ internally rather than the Mersenne Twister typically found in other implementations (statistically equivalent or better, and invisible from the API), and [`(srfi s227 optional-arguments)`](s227.md), which spells its markers `#:optional`/`#:rest` rather than `#!optional`/`#!rest` because curry's reader can't read the latter.
