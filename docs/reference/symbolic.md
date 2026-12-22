# Symbolic Expressions — Computer Algebra in Curry

*v1.2.2 — 2026-06-07*

Curry's numeric tower includes a built-in computer algebra system (CAS). Any operation that would normally fail with "wrong type" when applied to an unbound symbol instead builds a symbolic expression tree. The evaluator becomes a CAS by default.

## Quick reference

| Procedure | Description |
|-----------|-------------|
| `(symbolic x y ...)` | Declare symbolic variables in scope |
| `(sym-var 'x)` | Create a symbolic variable object directly |
| `(sym-var? v)` / `(sym-expr? v)` / `(symbolic? v)` | Predicates |
| `(sym-var-name v)` | Variable name as string |
| `(∂ expr var)` | Symbolic differentiation (alias: `sym-diff`) |
| `(∫ expr var)` | Indefinite integration (alias: `integrate`) |
| `(∫ expr var a b)` | Definite integral from a to b |
| `(simplify expr)` | Algebraic simplification |
| `(substitute expr var val)` | Substitute and evaluate |
| `(conj expr)` / `(real-part expr)` / `(imag-part expr)` | Complex operators — symbolic-aware |
| `(wirtinger-d expr z)` | Wirtinger ∂/∂z (treats z and z̄ as independent) |
| `(wirtinger-dbar expr z)` | Wirtinger ∂/∂z̄ — zero iff expr is holomorphic |
| `(auto-diff f x)` | Numeric derivative at a point via dual-number ε |
| `(frac-diff expr α var)` | Caputo symbolic fractional derivative D^α |
| `(frac-int expr α var)` | Riemann-Liouville symbolic fractional integral I^α |
| `(quad-frac-diff f α x)` | Grünwald-Letnikov numerical D^α (for non-symbolic f) |
| `(quad-frac-int f α x)` | Numerical RL fractional integral |
| `(quad f a b)` | Gauss-Kronrod G7K15 adaptive numerical quadrature |
| `(< a b)` / `(<= a b)` / `(> a b)` / `(>= a b)` | Ordering: decided (`#t`/`#f`) or an error for a symbolic operand (see "Symbolic values in comparisons" below) |
| `(sym< a b)` / `(sym<= a b)` / `(sym> a b)` / `(sym>= a b)` | The comparison as an expression, when it cannot be decided |
| `(equation lhs rhs)` / `(equation? e)` / `(equation-lhs e)` / `(equation-rhs e)` | An equation as a value (see "Solving equations") |
| `(solve expr x)` / `(solve-system eqs vars)` | Roots of `expr = 0` in `x`; a linear system |
| `(isolate eq x)` | The equations `x = value` that follow from `eq`, when `x` appears once |
| `(eliminate eqs x)` | The other equations with `x` substituted out |
| `(sym->string expr)` / `(sym->infix expr)` | Infix string: `x^2 + 2*x + 1` |
| `(sym->latex expr)` | LaTeX string: `x^{2} + 2 x + 1` |
| `(sym->markdown expr)` / `(sym->markdown expr 'display)` | Markdown math: `$x^2$` inline, `` $$x^2$$ `` display |

`∂` and `∫` are Unicode (U+2202, U+222B); ASCII aliases `sym-diff` and `integrate` are equivalent. All standard numeric operators lift automatically over symbolic values.

## Declaring symbolic variables

```scheme
(symbolic x)           ; x is now a symbolic variable
(symbolic x y z)       ; declare several at once
```

After this, `x` is not an error — it evaluates to a symbolic variable object rather than raising "unbound variable".

```scheme
(symbolic x)
x                      ; => x           (a symbolic variable)
(+ x 1)               ; => (+ x 1)     (a symbolic expression)
(* x x)               ; => (* x x)
(expt x 3)            ; => (expt x 3)
```

Predicates:

```scheme
(sym-var?   x)         ; #t — is it a bare variable?
(sym-expr?  e)         ; #t — is it a composite expression?
(symbolic?  v)         ; #t — either a variable or an expression
(sym-var-name x)       ; "x"  — the variable name as a string
```

### Assumption flags (static)

`sym-var` accepts an optional second argument declaring a domain assumption. Assumptions unlock additional algebraic simplification rules.

```scheme
(define xp (sym-var 'x 'positive))   ; x > 0  (implies real, nonzero)
(define xn (sym-var 'x 'negative))   ; x < 0  (implies real)
(define xr (sym-var 'x 'real))       ; x ∈ ℝ
(define xi (sym-var 'x 'integer))    ; x ∈ ℤ  (implies real)
(define xz (sym-var 'x 'nonzero))    ; x ≠ 0
(define q  (sym-var 'q 'quaternion)) ; q ∈ ℍ  (non-commutative)

(sym-assumption? xp 'positive)       ; => #t
(sym-assumption? xp 'real)           ; => #t  (implied)
(sym-assumption? xp 'nonzero)        ; => #t  (implied)
(sym-assumption? q  'quaternion)     ; => #t
```

**Simplification rules enabled by assumptions:**

| Expression | With assumption | Result |
|-----------|----------------|--------|
| `(abs xp)` | `positive` | `xp` |
| `(abs xn)` | `negative` | `(- xn)` |
| `(sqrt (expt xp 2))` | `positive` | `xp` |
| `(log (expt xp n))` | `positive` | `(* n (log xp))` |
| `(sign xp)` | `positive` | `1` |
| `(sign xn)` | `negative` | `-1` |
| `(* q p)` | `quaternion` | `(nc* q p)` (non-commutative — order preserved) |

```scheme
(define xp (sym-var 'x 'positive))

(abs xp)                          ; => xp            (not |x|)
(simplify (sqrt (expt xp 2)))     ; => xp            (not (sqrt (expt x 2)))
(simplify (log (expt xp 3)))      ; => (* 3 (log x))
(sign xp)                         ; => 1
(sign (sym-var 'y 'negative))     ; => -1
```

### Dynamic assumptions — `with-assumptions`

*Added in v1.4.0 (Phase 4b).*

`with-assumptions` temporarily adds assumption flags to sym-vars for the duration of a body expression, then restores the original flags — even if an exception is raised.

```scheme
(define x (sym-var 'x))          ; no assumptions

; Without assumption: stays symbolic
(simplify (sqrt (expt x 2)))     ; => (sqrt (expt x 2))

; With assumption: simplifies
(with-assumptions ((x positive))
  (simplify (sqrt (expt x 2))))  ; => x

; Multiple vars and assumptions
(with-assumptions ((x positive real)
                   (y integer))
  (simplify (log (expt x 3))))   ; => (* 3 (log x))

; Assumption is gone after the form
(can-assume? x 'positive)        ; => #f
```

Syntax: each clause is `(VAR ASSUMPTION ...)` where `VAR` evaluates to a sym-var and each `ASSUMPTION` is one of `positive`, `negative`, `real`, `integer`, `nonzero`, `quaternion`.

### Mutable assumptions

*Added in v1.4.0 (Phase 4b).*

Assumptions can also be added and removed permanently:

```scheme
(define x (sym-var 'x))

(assume! x 'positive)            ; set flag
(can-assume? x 'positive)        ; => #t
(can-assume? x 'real)            ; => #f  (not implied; set separately if needed)

(assume! x 'real)
(drop-assumption! x 'positive)   ; remove one flag
(can-assume? x 'positive)        ; => #f
(can-assume? x 'real)            ; => #t
```

## Symbolic arithmetic

All numeric operations propagate through symbolic values automatically. You do not need to call anything special — just use `+`, `*`, `expt`, `sin`, etc. normally.

```scheme
(symbolic m v t)

(+ m v)                ; => (+ m v)
(* 2 x)               ; => (* 2 x)
(* m (expt v 2))      ; => (* m (expt v 2))
(/ 1 (+ x 1))         ; => (/ 1 (+ x 1))
(sin (* 2 x))         ; => (sin (* 2 x))
(exp x)               ; => (exp x)
(log x)               ; => (log x)
(sqrt x)              ; => (sqrt x)
(abs x)               ; => (abs x)

; Hyperbolic functions
(sinh x)              ; => (sinh x)
(cosh x)              ; => (cosh x)
(tanh x)              ; => (tanh x)

; Inverse trig — evaluates numerically for real and complex; symbolic for higher tower
(asin x)              ; => (asin x)
(acos x)              ; => (acos x)
(atan x)              ; => (atan x)
(atan y x)            ; => (atan2 y x)   two arguments: the angle of (x, y), folds when both are numbers
(asinh x)             ; => (asinh x)
(acosh x)             ; => (acosh x)
(atanh x)             ; => (atanh x)

; Reciprocal trig
(cot x)               ; => (cot x)
(sec x)               ; => (sec x)
(csc x)               ; => (csc x)

; Sign function — simplifies to 1 / -1 with assumption flags
(sign x)              ; => (sign x)
(sign 5)              ; => 1
(sign -3)             ; => -1
```

Nested expressions are built automatically:

```scheme
(symbolic m v)
(define ke (* 1/2 m (expt v 2)))   ; kinetic energy
ke   ; => (* 1/2 m (expt v 2))
```

### Numeric evaluation domains

| Function group | Real | Complex | Quaternion+ |
|----------------|------|---------|-------------|
| `sin`, `cos`, `exp`, `log`, `sqrt`, `sinh`, `cosh`, `tanh` | ✓ | ✓ | symbolic |
| `tan`, `cot`, `sec`, `csc` | ✓ | ✓ (via sin/cos) | symbolic |
| `asin`, `acos`, `atan`, `asinh`, `acosh`, `atanh` | ✓ | ✓ | symbolic |

The inverse trig and inverse hyperbolic functions evaluate over complex numbers and give the principal value. `atan` and `asinh` use the logarithmic identities:

```
atan(z)  = (i/2) · ln((1−iz)/(1+iz))
asinh(z) = ln(z + √(z²+1))
```

`asin`, `acos`, `acosh` and `atanh` of a complex number with a nonzero imaginary part use the C library's `casin`, `cacos`, `cacosh` and `catanh` (the logarithmic forms lose accuracy near the real axis, and `acosh` of a negative real part gave the other root). A zero imaginary part, `+0.0` or `-0.0`, is on a branch cut and takes the value of the real argument: `(asin 2)` and `(asin 2+0.i)` are both `1.5708-1.3170i`, `(acosh -2)` is `1.3170+3.1416i`, and `(atanh 2)` is `0.5493+1.5708i`. The cut is closed on the side Kahan's counter-clockwise continuity gives, which is the R7RS formula and not the C99 signed-zero rule (`casin(2+0.0i)` is `1.5708+1.3170i`); the sign of a zero imaginary part is ignored. Acosh has a non-negative real part. A part beyond the range of a double (an exact integer or rational above about 1e308) is handled from its exact value: `(asin (make-rectangular (expt 10 400) 1))` is `1.5708+921.727i`, and `(asin (expt 10 400))` is `1.5708-921.727i`, where the C library would see an infinity. A complex number with an MPFR part is computed at the MPFR working precision, with the parts of the result as MPFR values (`(asin (make-rectangular (mpfr 3/2 200) (mpfr 1/4 200)))` has 200-bit parts): with `A = (|z + 1| + |z - 1|) / 2` and `w = sqrt((A - |x|)(A + |x|))`, `asin z = atan2(x, w) + i sign(y) acosh A`, and the others likewise, at a precision raised by the bits that the subtractions near the cuts lose (a tiny imaginary part, or a point near 1 or -1). A zero imaginary part is the MPFR function of the real part. Parts that are infinite or NaN go to libm in doubles. Other parts are converted to doubles, and a surreal part raises an error, since it would lose its infinitesimal part.

```scheme
(asin (make-rectangular 0 1))    ; ≈ 0+0.8814i
(acos (make-rectangular 0 1))    ; ≈ 1.5708-0.8814i
(atan (make-rectangular 0 0.5))  ; ≈ 0+0.5493i
(asinh (make-rectangular 0 1))   ; ≈ 0+1.5708i   [= iπ/2]
(acosh (make-rectangular 0 1))   ; ≈ 0.8814+1.5708i
(atanh (make-rectangular 0 2))   ; ≈ 0+1.1071i
```

Quaternion trig is handled numerically using the complex-plane projection formula — see the next section.

## Quaternion symbolic variables and non-commutative products

The `'quaternion` assumption on a sym-var changes how `*` works: the product becomes an ordered, non-commutative node (`nc*`) rather than the flat commutative bag used for real-valued expressions.

```scheme
(define q (sym-var 'q 'quaternion))
(define p (sym-var 'p 'quaternion))

(* q p)                 ; => (nc* q p)
(* p q)                 ; => (nc* p q)
(equal? (* q p) (* p q)) ; => #f  — order is preserved

; Real scalars always commute out to a leading coefficient
(equal? (* 2 q) (* q 2)) ; => #t  — both give (nc* 2 q)
(* 3 q p)               ; => (nc* 3 q p)
(* q 3 p)               ; => (nc* 3 q p)  — same thing
```

**Differentiation** applies the ordered product rule — the derivative of each factor is inserted in place, with all other factors maintaining their left-to-right order:

```scheme
(∂ (* q p) q)    ; => p          — (∂q/∂q)·p = 1·p = p
(∂ (* p q) q)    ; => p          — p·(∂q/∂q) = p·1 = p
(∂ (* q p) p)    ; => q          — q·(∂p/∂p) = q·1 = q
(∂ (* q q) q)    ; => (+ q q)   — two terms; each position contributes once
(∂ (* q p q) q)  ; => (+ (nc* p q) (nc* q p))   — positions 0 and 2 contribute
(∂ (* q p q) p)  ; => (nc* q q)                  — only position 1 contributes
```

**`expand`** distributes over sums preserving order, so `(q+p)²` yields four terms rather than three:

```scheme
(expand (* (+ q p) (+ q p)))
; => (+ (nc* q q) (nc* q p) (nc* p q) (nc* p p))
; q*p and p*q are distinct — they do NOT cancel or combine
```

**Concrete quaternion values** fold correctly within NC products: if `qi = 0+1i+0j+0k` and `qj = 0+0i+1j+0k`, then `(* qi qj)` evaluates to `qk = 0+0i+0j+1k` (the Hamilton product), while `(* qj qi)` gives `-qk`.

**`substitute`** maintains factor order:

```scheme
(define qi (make-quaternion 0 1 0 0))
(substitute (* q p) q qi)   ; => (nc* 0+1i+0j+0k p)  — qi in left position
(substitute (* p q) q qi)   ; => (nc* p 0+1i+0j+0k)  — qi in right position
```

**Numeric quaternion transcendentals** work directly on concrete quaternion values — these are not symbolic operations but numeric computations. Every quaternion `q = a + v̂·‖v‖` is embedded in the complex plane spanned by `{1, v̂}`:

```scheme
(define q (make-quaternion 1.0 2.0 3.0 4.0))
(sin  q)    ; => quaternion: sin(a)·cosh(‖v‖) + v̂·cos(a)·sinh(‖v‖)
(cos  q)    ; => quaternion: cos(a)·cosh(‖v‖) − v̂·sin(a)·sinh(‖v‖)
(exp  q)    ; => quaternion: eᵃ·(cos‖v‖ + v̂·sin‖v‖)
(log  q)    ; => quaternion: ln‖q‖ + v̂·arccos(a/‖q‖)
(sqrt q)    ; => quaternion: √((‖q‖+a)/2) + v̂·√((‖q‖−a)/2)

; Euler identity holds on every pure-imaginary axis:
(define pi 3.141592653589793)
(exp (make-quaternion 0.0 pi 0.0 0.0))   ; ≈ −1  (i-axis)
(exp (make-quaternion 0.0 0.0 pi 0.0))   ; ≈ −1  (j-axis)
(exp (make-quaternion 0.0 0.0 0.0 pi))   ; ≈ −1  (k-axis)

; Pythagorean identity:
(abs (- (+ (* (sin q) (sin q)) (* (cos q) (cos q)))
        (make-quaternion 1.0 0.0 0.0 0.0)))  ; < 1e-10
```

`abs` of a quaternion returns its Euclidean norm `√(a²+b²+c²+d²)`.

## Simplification

`(simplify expr)` applies algebraic identities to produce a simpler equivalent expression. It performs:

- **Constant folding** — evaluates any all-numeric subexpression
- **Flattening** — `(+ (+ a b) c)` → `(+ a b c)`, same for `*`
- **Numeric coefficient collection** — `(* 2 3 x)` → `(* 6 x)`
- **Additive identity** — removes `0` from sums
- **Multiplicative identity** — removes `1` from products
- **Multiplicative zero** — `(* 0 anything)` → `0`
- **Negation** — `(- (- x))` → `x`

```scheme
(simplify '(+ 0 x))           ; => x
(simplify '(* 1 x))           ; => x
(simplify '(* 0 x))           ; => 0
(simplify '(+ 1 2 x))         ; => (+ 3 x)
(simplify '(* 2 3 x))         ; => (* 6 x)
(simplify '(+ (+ a b) c))     ; => (+ a b c)
(simplify '(* (* a b) c))     ; => (* a b c)
```

Additional rules for **like-term collection** in sums: terms with the same symbolic base are combined into a coefficient–base product, including cancellation:

```scheme
(symbolic x y)
(simplify (+ x x))             ; => (* 2 x)
(simplify (+ x x x))           ; => (* 3 x)
(simplify (+ x (- x)))         ; => 0      — cancel
(simplify (+ (* 3 x) (* 2 x))) ; => (* 5 x)
```

For quaternion symbolic variables, the same pass applies to `nc*` products:

```scheme
(define q (sym-var 'q 'quaternion))
(+ q q)                        ; => (nc* 2 q)
(+ (* 3 q) (* -3 q))           ; => 0
```

**NC product simplifications**: a real scalar of −1 in a non-commutative product folds into negation, and a quaternion whose imaginary parts are all zero folds into its real part:

```scheme
(* -1 q)                       ; => (- q)
(* (make-quaternion 2.0 0 0 0) q)  ; => (nc* 2.0 q)
```

`simplify` is called automatically by `∂`, `∫`, and `substitute` on their results.

### User-defined rewrite rules — `define-rule`, `define-ruleset`

*Added in v1.4.0 (Phase 4a).*

User rules fire **before** built-in simplification, so custom algebras can override the default behaviour for any operator.

```scheme
; Single rule — no guard
(define-rule (* 0 ?x) → 0)

; Rule with #:when guard
(define-rule (sqrt (expt ?x 2)) → ?x
  #:when (positive? ?x))

; Rule with multiple pattern variables in the template
(define-rule (log (expt ?base ?n)) → (* ?n (log ?base))
  #:when (positive? ?base))

; Named ruleset (all-or-nothing clear)
(define-ruleset trig-ids
  [(+ (expt (sin ?u) 2) (expt (cos ?u) 2)) → 1]
  [(sin (* 2 ?u)) → (* 2 (sin ?u) (cos ?u))])
```

**Pattern language:**

| Pattern element | Meaning |
|----------------|---------|
| `?x` | Matches any sub-expression; binds name `?x` |
| `_`  | Matches any sub-expression; discards (no binding) |
| `0`, `1`, … | Matches that exact number |
| `'sym` | Matches the symbol `sym` literally |
| `(op p1 p2 …)` | Matches a SymExpr with operator `op` and matching args |

Pattern variables bound in the pattern are available in the template and in `#:when`. The template is ordinary Scheme code — `(* ?n (log ?base))` evaluates `*` and `log` normally with `?n` and `?base` substituted.

**Inspection and cleanup:**

```scheme
(list-rules)          ; list all registered rules as ((pattern ruleset) ...)
(list-rules '+)       ; filter to rules for operator +
(clear-rules!)        ; remove all rules
(clear-rules! 'trig-ids)  ; remove rules belonging to named ruleset only
```

### User-defined operator algebras — `define-algebra`

*Added in v1.4.0 (Phase 4b).*

`define-algebra` declares the algebraic properties of an operator **and** automatically creates a Scheme procedure for that operator in the current environment.

```scheme
(define-algebra 'wedge
  #:associative? #t
  #:identity     1
  #:absorbing    0)

; 'wedge is now a procedure:
(simplify (wedge x (wedge y z)))   ; → (wedge x y z)  [associative flattening]
(simplify (wedge x 1))             ; → x               [identity elimination]
(simplify (wedge x 0))             ; → 0               [absorbing element]
```

**Keyword arguments:**

| Keyword | Type | Effect |
|---------|------|--------|
| `#:commutative? #t` | bool | (reserved; planned: canonical reordering) |
| `#:associative? #t` | bool | Flatten nested applications |
| `#:identity VAL` | val | Eliminate identity elements from argument lists |
| `#:absorbing VAL` | bool | Return absorbing element if any argument equals it |
| `#:relations FN` | callable | `(fn expr)` → replacement or `(void)` |

**Custom rewriting via `#:relations`:**

```scheme
(define (meet-rules expr)
  ; Idempotent: (meet x x) → x
  (if (equal? (sym-expr-arg expr 0) (sym-expr-arg expr 1))
      (sym-expr-arg expr 0)
      (void)))   ; void = no match, fall through

(define-algebra 'meet #:commutative? #t #:associative? #t
                       #:relations meet-rules)

(simplify (meet x x))   ; → x
(simplify (meet x y))   ; → (meet x y)  [unchanged]
```

**Low-level SymExpr access** (useful in `#:relations` functions):

```scheme
(sym-expr?       e)      ; #t if e is a composite expression
(sym-expr-op     e)      ; operator symbol
(sym-expr-nargs  e)      ; number of arguments
(sym-expr-arg    e i)    ; i-th argument (0-based)
(sym-expr 'op a b …)     ; construct and simplify a SymExpr directly
```

### `trigsimp`

`(trigsimp expr)` applies trigonometric identities on top of `simplify`. It recognises the Pythagorean identity sin²(f) + cos²(f) = 1 and its variants, and rewrites double-angle forms:

```scheme
(symbolic x)

(trigsimp (+ (expt (sin x) 2) (expt (cos x) 2)))   ; => 1
(trigsimp (- 1 (expt (sin x) 2)))                   ; => (expt (cos x) 2)
(trigsimp (- (expt (cos x) 2) (expt (sin x) 2)))    ; => (cos (* 2 x))
```

`trigsimp` calls `simplify` internally, so it subsumes algebraic simplification. Use it when an expression involves trigonometric terms that `simplify` leaves unevaluated.

## Symbolic values in comparisons, equality and rounding

A symbolic value is a number to the language: `(number? x)` is `#t`, and `real?`, `rational?` and `integer?` are `#t` only where an assumption on the variable says so (`'real`, `'positive`, `'negative`, `'integer`). The standard operators then have one defined behaviour for a symbolic operand (#437).

### Ordering: `<`, `<=`, `>`, `>=`

Applied to a symbolic operand they **decide** the comparison, or **raise**. They never return a relation, because a relation is a symbolic object and so truthy: `(if (< x 1) 'a 'b)` would take the first branch whatever `x` is.

```scheme
(symbolic x)
(< 3 5)               ; => #t       -- ordinary numbers, unchanged
(< x x)               ; => #f       -- reflexive: identical operands
(<= x x)              ; => #t
(< x 5)               ; raises: cannot decide a comparison with a symbolic value

(define xp (sym-var 'x 'positive))
(> xp 0)               ; => #t   -- decided from the 'positive assumption
(< xp 0)               ; => #f
(> xp -5)              ; => #t   -- positive var vs. any non-positive number
```

A comparison is decided in exactly three cases:

1. **Both operands are plain numbers.**
2. **The two operands are structurally identical expressions** — the reflexive case: `<`/`>` are `#f`, `<=`/`>=` are `#t`.
3. **One operand is a sign-flagged `sym-var`** (`'positive` or `'negative`) **and the other is a plain number** — decided from the sign.

Anything else raises. Three or more arguments with a symbolic operand also raise.

To get the relation as an expression, use `sym<`, `sym<=`, `sym>`, `sym>=`. They decide in the same three cases and otherwise build a node that prints, substitutes and simplifies like any other expression:

```scheme
(symbolic y)
(sym< x y)                      ; => x < y
(substitute (sym< x y) x 3)    ; => 3 < y     -- still undecidable
(substitute (sym< x y) y 2)    ; => x < 2
(substitute (sym< x y) y 9)    ; => x < 9
(substitute (sym< 1 x) x 5)    ; => #t        -- decided once both sides are numbers
```

Out of scope: no general sign inference (`(> (+ (expt x 2) 1) 0)` raises although it is always true), and no bound assumptions beyond sign. `∂`/`∫` of a relation stays unevaluated.

### Equality: `=`

`=` on a symbolic value is **structural**: `(= x x)` is `#t`, `(= x 1)` and `(= x (+ x 1))` are `#f`, `(= (+ x 1) (+ 1 x))` is `#t` (the same expression after simplification). It does not ask whether the two could be equal for some value of `x`; for that, solve `(- a b)` for zero.

### `max`, `min`, `floor`, `ceiling`, `round`, `truncate`

On a symbolic value they return an unevaluated expression that evaluates once the value is known:

```scheme
(max x 1)                         ; => max(x, 1)
(substitute (max x 1) x 5)        ; => 5
(floor (+ x 1/2))                 ; => floor(1/2 + x)
(substitute (floor (+ x 1/2)) x 2) ; => 2
(floor n)                         ; => n    when n has the 'integer assumption
(∂ (floor x) x)                   ; => 0
```

### `exact->inexact`, `inexact->exact`

They convert every number inside the expression: `(exact->inexact (+ x 1))` is `1.0 + x`.

### Arithmetic with a non-number

`(+ x "a")` and the like raise `not a number`. They used to build an expression with a string in it.

### Code that asks `(number? e)` to mean "already evaluated"

`number?` is now `#t` for a symbolic value, so such a test no longer says whether anything is left to substitute. Use `(symbolic? e)` for that: `(if (symbolic? e) (substitute e v x) e)`.

## Solving equations

An equation is a value made with `(equation lhs rhs)`. It is a symbolic node with the operator `=`, the way the comparison nodes are, so `substitute`, `simplify` and `sym->infix` work on it. Plain `=` on symbolic values stays structural (see "Equality" above): `(= e1 e2)` asks whether two equations are the same expression.

```scheme
(define x (sym-var 'x))
(define y (sym-var 'y))
(define e (equation (+ (* 2 x) 3) y))
(sym->infix e)           ; "3 + 2 * x = y"
(equation-rhs e)         ; y
(substitute e x 2)       ; (= 7 y)
```

### `solve`

`(solve expr x)` returns the list of roots of `expr = 0` in `x`. `expr` may also be an equation made with `equation`.

```scheme
(solve (- (* x x) 4) x)                    ; (2 -2)
(solve (equation (* 2 x) 4) x)             ; (2)
(solve (- (+ (* a (expt x 2)) (* b x)) c) x)  ; the quadratic formula, as two expressions
```

A polynomial of degree 1 or 2 uses the formula, including symbolic coefficients such as `a`, `b` and `c`; the leading coefficient is taken to be nonzero. A polynomial of degree 3 or more is factored over the rationals and each factor solved. A factor of degree 3 or more that does not factor further has no closed form, and `solve` raises an error. An expression that is not a polynomial in `x`, such as `(sin x)`, returns `#f`. So does one in which `x` does not occur, unless it is a nonzero number: `(solve 5 x)` is `()`, but `(solve 0 x)` and `(solve (- a 1) x)` are `#f`, since whether they have roots depends on the value.

### `solve-system`

`(solve-system eqs vars)` solves a linear system. Each item of `eqs` is an equation made with `equation`, or an expression meaning `expr = 0`. It returns an association list of `(variable . value)`, or `#f` when the system is not linear in `vars`, has no solution, or has more than one. A system with fewer independent equations than unknowns has more than one.

```scheme
(solve-system (list (equation (+ x y) 10) (equation (- x y) 2)) (list x y))
; ((x . 6) (y . 4))
(solve-system (list (equation (+ (* a x) (* b y)) e)
                    (equation (+ (* c x) (* d y)) f)) (list x y))
; x = (d e - b f) / (a d - b c), y = (a f - c e) / (a d - b c), as an alist
```

Coefficients may be symbolic, as long as they do not contain a variable in `vars`. With symbolic coefficients the system must be square and have at most 6 unknowns. It is solved by Cramer's rule, and a determinant that is not exactly zero is taken to be nonzero, as `solve` does for a leading coefficient. If the coefficients are all numbers, the right sides may be symbolic and the system is reduced by rows, with up to 64 unknowns.

### A function application as the unknown

`solve`, `solve-system`, `groebner` and the `poly-` functions accept an application such as `(sin x)` or `(f x)` where they expect a variable. It is treated as independent of everything else: `(solve (- (sin x) x) (sin x))` gives `(x)`. Other applications are not rewritten in terms of it, so `(solve (- (exp (* 2 x)) 1) (exp x))` sees no `(exp x)` and returns `#f`; write `(* (exp x) (exp x))` to get `(1 -1)`. A sum, product or power is refused as an unknown.

### `groebner`

`(groebner polys vars)` returns the reduced basis in lex order, the first variable highest, each element with leading coefficient 1. An inconsistent system gives `(1)`.

Coefficients must be numbers, so list every other symbol and function application in `vars`. Flonums are converted to their exact values and the result back to flonums, which means that rounding error can make a system inconsistent. A computation that grows too large raises; the limits include 16 variables and 256 basis elements.

### `isolate`

`(isolate eq x)` takes an equation where `x` appears exactly once and returns a list of equations `(= x value)`, one for each value of `x` that satisfies it. It works from the operator at the root of the side holding `x`, applying the inverse to the other side until `x` stands alone.

```scheme
(isolate (equation (+ (* 2 x) 3) 7) x)      ; ((= x 2))
(isolate (equation (/ x a) b) x)            ; ((= x (* a b)))
(isolate (equation (expt x 2) 4) x)         ; ((= x 2) (= x -2))
(isolate (equation (expt 2 x) 8) x)         ; ((= x 3))
```

The inverses it knows: `+`, `-`, unary `-`, `*`, `/`, `expt` (variable in the base or in the exponent), `sqrt`, `exp`, `log`, `asin`, `acos`, `atan`. Notes on what it returns:

- The result is always a list. An even integer power gives two values, the positive and the negative root.
- If `x` carries a `'positive` or `'negative` assumption, a numeric value that the assumption rules out is dropped. With `(sym-var 'x 'positive)`, `x² = 4` gives `((= x 2))`, and `x = -1` gives `()`.
- A symbolic factor or divisor is taken to be nonzero, as `solve` does for a leading coefficient. A divisor that is exactly zero raises an error.
- When the other side is a number outside the range of `sqrt`, `asin`, `acos` or `atan`, there is no value and the result is `()`. A symbolic other side is not checked, so `sqrt` undone by squaring can still add a value that does not satisfy the original equation. A logarithm uses the principal value.
- A result that is not a finite real number (`x² = -4`, `exp(x) = 0`) raises an error, never NaN or infinity. If several equations are given to `eliminate`, it uses the first one where `x` appears once under operators that can be undone.
- Operators with no single inverse (`sin`, `cos`, `tan`, `abs` and the like) raise an error, as does an equation where `x` appears more than once or not at all. For a polynomial in `x`, use `solve`.

### `eliminate`

`(eliminate eqs x)` takes a list of equations. It isolates `x` in the first equation where `x` appears once, and substitutes that value into the others. It returns the remaining equations, with like terms collected.

```scheme
(eliminate (list (equation (+ x y) 10) (equation (- x y) 2)) x)
; ((= (+ 10 (* -2 y)) 2))
```

An equation that does not contain `x` is kept as it is. Eliminating from a single equation returns `()`. It raises an error if `x` appears once in none of the equations, if isolating it gives more than one value (isolate it yourself and choose one), or if an assumption rules out every value. It does not solve a system: it removes one variable.

## Symbolic differentiation

`(∂ expr var)` differentiates `expr` with respect to `var`. The result is automatically simplified.

The `∂` character is U+2202 PARTIAL DIFFERENTIAL (entered directly or via an editor shortcut). The ASCII alias is `sym-diff`:

```scheme
(∂ expr var)
(sym-diff expr var)     ; same thing
```

### Rules implemented

| Pattern | Result |
|---------|--------|
| `∂(c)/∂x` where c is constant | `0` |
| `∂(x)/∂x` | `1` |
| `∂(y)/∂x` where y ≠ x | `0` |
| `∂(u + v + ...)/∂x` | `∂u/∂x + ∂v/∂x + ...` |
| `∂(u - v)/∂x` | `∂u/∂x - ∂v/∂x` |
| `∂(-u)/∂x` | `-(∂u/∂x)` |
| `∂(u·v·...)/∂x` | Product rule (generalized to n factors) |
| `∂(u/v)/∂x` | `(v·∂u - u·∂v) / v²` (quotient rule) |
| `∂(uⁿ)/∂x` where n is constant | `n · u^(n-1) · ∂u/∂x` |
| `∂(uᵛ)/∂x` where v depends on x | `uᵛ · (v' ln u + v u'/u)` |
| `∂(sin u)/∂x` | `cos(u) · ∂u/∂x` |
| `∂(cos u)/∂x` | `-(sin(u)) · ∂u/∂x` |
| `∂(tan u)/∂x` | `∂u/∂x / cos²(u)` |
| `∂(exp u)/∂x` | `exp(u) · ∂u/∂x` |
| `∂(log u)/∂x` | `∂u/∂x / u` |
| `∂(sqrt u)/∂x` | `∂u/∂x / (2 sqrt(u))` |
| `∂(abs u)/∂x` | `sgn(u) · ∂u/∂x` |
| `∂(sinh u)/∂x` | `cosh(u) · ∂u/∂x` |
| `∂(cosh u)/∂x` | `sinh(u) · ∂u/∂x` |
| `∂(tanh u)/∂x` | `∂u/∂x / cosh²(u)` |
| `∂(asin u)/∂x` | `∂u/∂x / √(1−u²)` |
| `∂(acos u)/∂x` | `−∂u/∂x / √(1−u²)` |
| `∂(atan u)/∂x` | `∂u/∂x / (1+u²)` |
| `∂(asinh u)/∂x` | `∂u/∂x / √(u²+1)` |
| `∂(acosh u)/∂x` | `∂u/∂x / √(u²−1)` |
| `∂(atanh u)/∂x` | `∂u/∂x / (1−u²)` |
| `∂(cot u)/∂x` | `−∂u/∂x / sin²(u)` |
| `∂(sec u)/∂x` | `sec(u)·tan(u)·∂u/∂x` |
| `∂(csc u)/∂x` | `−csc(u)·cot(u)·∂u/∂x` |
| `∂(conj f)/∂x` | `conj(∂f/∂x)` (x real) |
| `∂(Re f)/∂x` | `Re(∂f/∂x)` (x real) |
| `∂(Im f)/∂x` | `Im(∂f/∂x)` (x real) |

For operators not in the table, `∂` returns the unevaluated form `(∂ expr var)`.

### Examples

```scheme
(symbolic x)

; Polynomial
(∂ (expt x 3) x)          ; => (* 3 (expt x 2))

; Product rule
(∂ (* x x) x)             ; => (* 2 x)

; Kinetic energy — derivative with respect to velocity
(symbolic m v)
(∂ (* 1/2 m (expt v 2)) v)   ; => (* m v)   (= momentum)

; Chain rule
(∂ (sin (* 2 x)) x)       ; => (* 2 (cos (* 2 x)))

; Exponential
(∂ (exp x) x)             ; => (exp x)

; Natural log
(∂ (log x) x)             ; => (/ 1 x)

; Composed
(∂ (expt (sin x) 2) x)    ; => (* 2 (sin x) (cos x))

; Quotient rule
(∂ (/ 1 x) x)             ; => (/ -1 (expt x 2))

; No-dependency
(symbolic y)
(∂ (expt y 2) x)           ; => 0
```

### Electromagnetism example

Coulomb potential energy U = k·q₁·q₂/r, force F = −∂U/∂r:

```scheme
(symbolic k q1 q2 r)
(define U (/ (* k q1 q2) r))
(define F (- (∂ U r)))
F   ; => (/ (* k q1 q2) (expt r 2))   (Coulomb's law)
```

## Symbolic integration

`(∫ expr var)` returns the antiderivative of `expr` with respect to `var`, without a constant of integration. The `∫` character is U+222B INTEGRAL. The ASCII alias is `integrate`:

```scheme
(∫ expr var)
(integrate expr var)    ; same thing
```

Definite integrals take two extra arguments for the bounds:

```scheme
(∫ expr var a b)        ; evaluates F(b) − F(a) where F = antiderivative
```

The bounds `a` and `b` may be any numeric type: fixnum, bignum, rational, flonum, or complex.

### Definite integrals when the integrand is singular

`F(b) − F(a)` is the integral only if the integrand is continuous on the interval, so
for real bounds (finite or infinite) `∫` first looks for the points of `[a, b]` where the
integrand is undefined or unbounded (a pole, `log` at 0). It samples the integrand at 2049
points, zooms in on the largest peaks and on every point where evaluating raises an error
or gives a non-finite value. This costs about 3 ms. If there are none the answer is
`F(b) − F(a)` as before, exact where it was exact. Otherwise the interval is split at those
points and each piece uses the one-sided limits of `F`:

```scheme
(∫ (/ 1 (* x x)) x -1 1)       ; => +inf.0   (it was -2: -1/x gives -1/1 - (-1/-1))
(∫ (/ 1 (expt (- x 1) 2)) x 0 2)  ; => +inf.0
(∫ (log x) x 0 1)              ; => -1.0     (F = x log x - x has the limit 0 at 0)
(∫ (/ (- (* x x) 1) (- x 1)) x 0 2)   ; => 4  (a removable singularity changes nothing)
(∫ (/ 1 x) x -1 1)             ; error: the integral diverges ... near x = 0
(∫ (tan x) x 0 3.141592653589793)    ; error: diverges near x = 1.5708
```

- A divergent integral is `+inf.0` or `-inf.0` when the integrand keeps its sign near the
  singular point (`1/x²`, or a pole at an end like `1/x` on `[0, 1]`).
- When the two sides of a pole diverge in opposite directions (`1/x` on `[-1, 1]`, `tan`
  across π/2) there is no value, and `∫` raises an error. The principal value is not
  computed; before this check the answer was a finite number, for example `0` for `1/x`
  on `[-1, 1]`.
- `(∫ f x a b)` with an integrand that has no closed-form antiderivative raises an error
  that points at `quad`. It used to return a pseudo-integral such as `∫ 1 d1 - ∫ 1 d-1`.
- An empty interval (`a = b`) is `0`.
- Only real bounds are analysed. Complex or symbolic bounds, and an integrand that holds a
  free symbol or an unknown function, are `F(b) − F(a)` as before.
- How `F` behaves at a singular point is decided numerically (its value at `p ± 5·10⁻²ᵏ`,
  `k = 1…6`). A pole is found when the integrand near it is at least 8 times its typical
  size at one of the sample points, so a pole with a tiny coefficient next to terms of size
  1 (`1e-12/(x-p)`) can be missed and the result is then `F(b) − F(a)` as before. A
  convergent `F` whose steps shrink by less than 1% each time (`x^-0.9999`) is taken to
  diverge.

### Rules implemented

| Pattern | Antiderivative |
|---------|---------------|
| constant `c` | `c·x` |
| `x` | `x²/2` |
| `(expt x n)` n ≠ −1 | `x^(n+1)/(n+1)` |
| `(expt x -1)` or `(/ 1 x)` | `ln\|x\|` |
| `(expt (+ (* a x) b) n)` n ≠ −1 | `(ax+b)^(n+1) / (a(n+1))` |
| `(expt (+ (* a x) b) -1)` | `ln\|ax+b\| / a` |
| `(sin x)` | `-(cos x)` |
| `(cos x)` | `sin x` |
| `(tan x)` | `-(log(cos x))` |
| `(exp x)` | `exp x` |
| `(log x)` | `x·log(x) − x` |
| `(sqrt x)` | `(2/3)·x^(3/2)` |
| `(sinh (ax+b))` | `cosh(ax+b)/a` |
| `(cosh (ax+b))` | `sinh(ax+b)/a` |
| `(tanh (ax+b))` | `log(cosh(ax+b))/a` |
| `(cot (ax+b))` | `log\|sin(ax+b)\|/a` |
| `(sec (ax+b))` | `log\|sec(ax+b)+tan(ax+b)\|/a` |
| `(csc (ax+b))` | `−log\|csc(ax+b)+cot(ax+b)\|/a` |
| `(expt (sec (ax+b)) 2)` | `tan(ax+b)/a` |
| `(expt (csc (ax+b)) 2)` | `−cot(ax+b)/a` |
| `(asin (ax+b))` | `((ax+b)·asin(ax+b) + √(1−(ax+b)²))/a` (IBP) |
| `(acos (ax+b))` | `((ax+b)·acos(ax+b) − √(1−(ax+b)²))/a` (IBP) |
| `(atan (ax+b))` | `((ax+b)·atan(ax+b) − log(1+(ax+b)²)/2)/a` (IBP) |
| `(asinh (ax+b))` | `((ax+b)·asinh(ax+b) − √((ax+b)²+1))/a` |
| `(acosh (ax+b))` | `((ax+b)·acosh(ax+b) − √((ax+b)²−1))/a` |
| `(atanh (ax+b))` | `((ax+b)·atanh(ax+b) + log(1−(ax+b)²)/2)/a` |
| `(expt (sin (ax+b)) 2)` | `x/2 − sin(2(ax+b))/(4a)` (half-angle) |
| `(expt (cos (ax+b)) 2)` | `x/2 + sin(2(ax+b))/(4a)` (half-angle) |
| `(* (expt x n) (sin (ax+b)))` | IBP: `x^n·(−cos/a) − ∫n·x^(n−1)·(−cos/a) dx` |
| `(* (expt x n) (cos (ax+b)))` | IBP: `x^n·(sin/a) − ∫n·x^(n−1)·(sin/a) dx` |
| `(* (expt x n) (exp (ax+b)))` | IBP: `x^n·(exp/a) − ∫n·x^(n−1)·(exp/a) dx` |
| `(* (expt x n) (log (ax+b)))` | `x^(n+1)·ln(ax+b)/(n+1) − ∫x^(n+1)·a/((n+1)(ax+b)) dx` |
| `(/ c (+ (* a (expt x 2)) (* b x) d))` | `2c/√Δ · atan((2ax+b)/√Δ)` where Δ=4ad−b² (Δ>0) |
| `k·f(x)` | `k·∫f(x)dx` |
| `f(x) + g(x) + ...` | `∫f + ∫g + ...` |
| `conj(f(x))` | `conj(∫f(x)dx)` |
| `Re(f(x))` | `Re(∫f(x)dx)` |
| `Im(f(x))` | `Im(∫f(x)dx)` |

Unknown forms leave an unevaluated `(∫ expr var)` node.

### Examples

```scheme
(symbolic x)

(∫ (expt x 2) x)          ; => (/ (expt x 3) 3)
(∫ (sin x) x)             ; => (- (cos x))
(∫ (exp x) x)             ; => (exp x)
(∫ (/ 1 x) x)             ; => (log x)
(∫ (cos (* 3 x)) x)       ; => (/ (sin (* 3 x)) 3)

; Definite integral — numeric result
(∫ (expt x 2) x 0 1)      ; => 1/3
(∫ (sin x) x 0 3.14159)   ; => ~2.0

; Works with complex bounds
(∫ (* 2 x) x 0 1+i)       ; => (+ -1 (* 2 i))  [= (1+i)² - 0²]

; Roundtrip: ∂(∫f)/∂x = f
(symbolic x)
(define f (* 3 (expt x 2)))
(define F (∫ f x))         ; F = x³
(∂ F x)                    ; => (* 3 (expt x 2))   ✓

; Integration by parts: polynomial × trig/exp
(∫ (* x (sin x)) x)        ; => x·(−cos(x)) − (−sin(x))   i.e. −x·cos(x) + sin(x)
(∫ (* x (cos x)) x)        ; => x·sin(x) − (−cos(x))       i.e. x·sin(x) + cos(x)
(∫ (* x (exp x)) x)        ; => x·exp(x) − exp(x)

; IBP: polynomial × logarithm (LIATE rule — differentiate log)
(∫ (* x (log x)) x)        ; => x²·log(x)/2 − x²/4
(∫ (* (expt x 2) (log x)) x) ; => x³·log(x)/3 − x³/9

; Half-angle trig power reductions
(∫ (expt (sin x) 2) x)     ; => x/2 − sin(2x)/4
(∫ (expt (cos x) 2) x)     ; => x/2 + sin(2x)/4

; Quadratic denominator (positive discriminant → atan form)
(∫ (/ 1 (+ (expt x 2) 1)) x)   ; => atan(x)
(∫ (/ 1 (+ (expt x 2) 4)) x)   ; => (1/2)·atan(x/2)
(∫ (/ 1 (+ (expt x 2) (* 2 x) 2)) x)  ; => atan(x+1)  [completes the square]
```

### NC product integration

For non-commutative products (`nc*`) where some factors depend on the integration variable and others do not, the integrator factors out leading and trailing constant blocks:

```scheme
(define q (sym-var 'q 'quaternion))
(define p (sym-var 'p 'quaternion))
(symbolic t)

; Pure constant NC product — treated as constant multiple, t factored in
(∫ (* q p) t)          ; => (nc* q p t)

; Leading/trailing quaternion constants flank the integrated variable block
(∫ (* q t p) t)        ; => (nc* q (/ (expt t 2) 2) p)
(∫ (* q t) t)          ; => (nc* q (/ (expt t 2) 2))
(∫ (* t q) t)          ; => (nc* (/ (expt t 2) 2) q)
```

The rule: scan the NC factor list left-to-right for the smallest contiguous block containing the integration variable; integrate just that block; reassemble with leading and trailing constant quaternion factors flanking the result, preserving left-to-right order.

## Limits

`(limit f x a)` computes the two-sided limit of `f` as `x → a`.
`(limit f x a 'left)` and `(limit f x a 'right)` compute one-sided limits.

```scheme
(symbolic x)

; Direct substitution
(limit (+ x 3) x 2)           ; => 5
(limit (sin x) x 0)            ; => 0.0

; L'Hôpital: 0/0 form
(limit (/ (sin x) x) x 0)     ; => 1
(limit (/ (- (exp x) 1) x) x 0)  ; => 1
(limit (/ (- 1 (cos x)) (expt x 2)) x 0)  ; => 0.5  (1/2)

; L'Hôpital applied three times
(limit (/ (- x (sin x)) (expt x 3)) x 0)  ; => 0.166667  (1/6)

; Factoring at removable discontinuity
(limit (/ (- (expt x 2) 1) (- x 1)) x 1)  ; => 2

; Infinity
(limit (/ 1 x) x +inf.0)      ; => 0

; One-sided limits, at an exact or an inexact point
(limit (/ 1 x) x 0 'right)    ; => +inf.0
(limit (/ 1 x) x 0 'left)     ; => -inf.0
(limit (/ 1 x) x 0)           ; => (limit (/ 1 x) x 0)   the two sides differ: no limit
(limit (/ 1 (* x x)) x 0)     ; => +inf.0
(limit (/ 1 (- x 1)) x 1 'left)  ; => -inf.0
(limit (/ 1 x) x 0.0 'right)  ; => +inf.0

; A bounded factor times a vanishing one
(limit (* x (sin (/ 1 x))) x 0)   ; => 0

; a continuous function of a limit, and a difference of logs
(limit (log (/ (sin x) x)) x 0)               ; => 0.0
(limit (- (log (+ x 1)) (log x)) x +inf.0)    ; => 0.0
(limit (* x (exp (/ 1 x))) x 0 'right)        ; => +inf.0
(limit (- (sqrt x) (sqrt (+ x 1))) x +inf.0)  ; => 0

; sqrt of a polynomial at infinity: the limit comes from the degrees
(limit (- (sqrt (+ (* x x) x)) x) x +inf.0)   ; => 1/2
(limit (- x (sqrt (- (* x x) 1))) x +inf.0)   ; => 0
(limit (/ x (sqrt (+ (* x x) 1))) x +inf.0)   ; => 1
(limit (/ x (sqrt (+ (* x x) 1))) x -inf.0)   ; => -1
(limit (* x (exp (- x))) x +inf.0)            ; => 0
```

; Exotic indeterminate forms
(symbolic x)

; 0·∞ — rewritten as a ratio, then L'Hôpital
(limit (* x (log x)) x 0.0 'right)          ; => 0

; 0^0, ∞^0, 1^∞ — rewritten as exp(g·log(f))
(limit (expt x x) x 0.0 'right)             ; => 1   (0^0)
(limit (expt x (/ 1 x)) x +inf.0)           ; => 1   (∞^0)
(limit (expt (+ 1 (/ 1 x)) x) x +inf.0)    ; => e   (1^∞)
```

### Algorithm

1. **Direct substitution** — substitutes `a` into `f` and simplifies. Returns if numeric and not NaN.
2. **L'Hôpital** — when `f = p/q` and both `p(a) = 0` and `q(a) = 0` (or both ±∞), differentiates numerator and denominator, simplifies the ratio, and retries. Iterates up to 5 times.
3. **0·∞** — for a product `f·g` where one factor → 0 and the other → ∞, rewrites as `f/(1/g)` or `g/(1/f)` and applies L'Hôpital.
4. **Indeterminate powers** — `1^∞`, `0^0`, `∞^0` forms rewrite `f^g` as `exp(g·log(f))`, take the limit of the exponent, then return `exp(lim_exp)`.
5. **Infinity** — handles `finite/∞ = 0` directly.
6. **Poles** — when `f = p/q`, `q(a) = 0` and `p(a)` is not 0, the limit is `+inf.0` or `-inf.0`: the sign comes from `p(a)` and from the sign of `q` just beside `a` on the side asked for (sampled at two distances, which must agree). A two-sided limit whose sides differ stays unevaluated. An exact point is handled like an inexact one: a quotient that raises "division by zero" when `a` is substituted is treated through its own limit.
7. **A bounded factor** — a product of `sin`, `cos`, `atan` or `tanh` of anything with factors that all have a finite limit, one of them 0, is 0, even when the limit of the bounded factor does not exist (`x·sin(1/x)` at 0).
8. **A continuous function of a limit** — `log`, `sqrt`, `exp`, `sin`, `cos`, `atan` and `tanh` of an expression whose limit exists is the function of that limit, where the function is continuous there: `log(sin x / x)` at 0 is `0`, `atan(1/x)` at `0+` is `π/2`. `log` and `sqrt` need a positive limit; `log(A) - log(B)` is taken as `log(A/B)`, so `log(x+1) - log(x)` at infinity is `0`.
9. **sqrt of a polynomial at ±∞** — for `sqrt(P) ± B`, `sqrt(P1) - sqrt(P2)`, `B/sqrt(P)` and `sqrt(P)/B` with polynomials of real coefficients and `P` of even degree with a positive leading coefficient, the limit follows from the degrees and leading coefficients (through the conjugate when the leading terms cancel). This runs only when the rules above give no answer.
10. **An equivalent factor** — in a product with an infinite factor, a factor `log(1+g)`, `sin g`, `atan g` or `tanh g` (or such a factor to a positive integer power) with `g → 0` is replaced by `g` (`x²·log(1+1/x²)` at ∞ is 1, `x·atan(1/x)` is 1). Replacing a factor by one asymptotically equal to it does not change the limit of a product.
11. **Fallback** — returns an unevaluated `(limit f x a)` node. A result of NaN, which is what `∞ - ∞` gives, is not a limit and is also returned unevaluated.

## Taylor series

`(series f x a n)` expands `f` around the point `a` to order `n`, returning the truncated Taylor series as a symbolic sum:

```
Σ_{k=0}^{n} f^(k)(a)/k! · (x − a)^k
```

Zero-coefficient terms are dropped.  When `a` is an exact integer (e.g. `0`) and `f^(k)(a)` evaluates to an integer, the coefficients are **exact rationals** (`1/2`, `1/6`, `1/24`, …).

```scheme
(symbolic x)

(series (exp x) x 0 4)
; => (+ 1 x (* 1/2 (expt x 2)) (* 1/6 (expt x 3)) (* 1/24 (expt x 4)))

(series (sin x) x 0 5)
; => (+ x (* -1/6 (expt x 3)) (* 1/120 (expt x 5)))

(series (cos x) x 0 4)
; => (+ 1 (* -1/2 (expt x 2)) (* 1/24 (expt x 4)))

(series (log (+ 1 x)) x 0 4)
; => (+ x (* -1/2 (expt x 2)) (* 1/3 (expt x 3)) (* -1/4 (expt x 4)))

; Expansion around a non-zero point
(series (exp x) x 1 3)
; => e + e·(x−1) + e/2·(x−1)² + e/6·(x−1)³   (flonum coefficients)
```

The result is a plain symbolic expression — you can feed it directly to `simplify`, `substitute`, `∂`, `sym->infix`, or `sym->latex`:

```scheme
(sym->latex (series (sin x) x 0 5))
; => x - \frac{1}{6} x^{3} + \frac{1}{120} x^{5}

; Numerically evaluate at a point
(substitute (series (exp x) x 0 6) x 1)
; => 163/60   (= 1+1+1/2+1/6+1/24+1/120+1/720, exact)

; Differentiate the series — recovers the series of the derivative
(simplify (∂ (series (sin x) x 0 5) x))
; => (+ 1 (* -1/2 (expt x 2)) (* 1/24 (expt x 4)))  — matches (series (cos x) x 0 4)
```

### Signature

| Argument | Type | Description |
|---|---|---|
| `f` | any symbolic or numeric expression | Function to expand |
| `x` | sym-var | Expansion variable |
| `a` | number or symbolic | Expansion point |
| `n` | exact non-negative integer | Maximum order |

## Vector calculus (Cartesian)

The vector calculus operators work on **Scheme lists of symbolic expressions** representing components of a scalar or vector field. Variables are passed as a list of symbolic variables in order `(x y z ...)`.

```scheme
(symbolic x y z)
(define vars (list x y z))
```

### `grad` / `gradient`

`(grad f vars)` — gradient of a scalar field `f`. Returns a list `(∂f/∂x₁ ∂f/∂x₂ ...)`.

```scheme
(grad (+ (expt x 2) (expt y 2) (expt z 2)) vars)
; => ((* 2 x)  (* 2 y)  (* 2 z))
```

### `divergence`

`(divergence F vars)` — divergence `∑ ∂Fᵢ/∂xᵢ` of a vector field `F` (list of components). Returns a scalar expression.

```scheme
(divergence (list (expt x 2) (expt y 2) (expt z 2)) vars)
; => (+ (* 2 x) (* 2 y) (* 2 z))
```

### `curl`

`(curl F vars)` — curl of a **3-D** vector field. Returns a list of 3 components:
`(∂Fz/∂y − ∂Fy/∂z,  ∂Fx/∂z − ∂Fz/∂x,  ∂Fy/∂x − ∂Fx/∂y)`.

```scheme
; Conservative field — curl is zero
(curl (list (* y z) (* x z) (* x y)) vars)  ; => (0 0 0)

; Uniform rotation about z-axis
(curl (list (- y) x 0) vars)   ; => (0 0 2)
```

### `laplacian`

`(laplacian f vars)` — scalar Laplacian `∑ ∂²f/∂xᵢ²`. N-dimensional (works for any number of variables).

```scheme
(laplacian (+ (expt x 2) (expt y 2) (expt z 2)) vars)  ; => 6
```

### `vec-laplacian`

`(vec-laplacian F vars)` — vector Laplacian: apply `laplacian` component-wise to a vector field.

### `dot-product` / `cross-product`

```scheme
(dot-product (list x y z) (list x y z))   ; => x²+y²+z²

(cross-product '(1 0 0) '(0 1 0))         ; => (0 0 1)
```

### Vector calculus identities

The following identities hold symbolically:

```scheme
; div(curl(F)) = 0 for any F
(divergence (curl F vars) vars)   ; => 0

; curl(grad(f)) = (0 0 0) for any f
(curl (grad f vars) vars)         ; => (0 0 0)
```

### Verifying Maxwell's equations

A plane wave `E = (0, sin(kx−ωt), 0)`, `B = (0, 0, sin(kx−ωt))` satisfies all four Maxwell equations in vacuum (c=1 units):

```scheme
(symbolic x y z t)
(define xyz (list x y z))
(define arg (- x t))           ; kx − ωt with k=ω=1
(define E (list 0 (sin arg) 0))
(define B (list 0 0 (sin arg)))

; Gauss: div(E) = 0
(divergence E xyz)             ; => 0

; No monopoles: div(B) = 0
(divergence B xyz)             ; => 0

; Faraday: curl(E) + ∂B/∂t = 0
(map + (curl E xyz) (map (lambda (b) (∂ b t)) B))   ; => (0 0 0)

; Ampere-Maxwell: curl(B) − ∂E/∂t = 0  (c=1, μ₀ε₀=1)
(map - (curl B xyz) (map (lambda (e) (∂ e t)) E))   ; => (0 0 0)
```

## Substitution and numeric evaluation

`(substitute expr var val)` replaces all occurrences of `var` in `expr` with `val`, then simplifies. `val` may be a number or another symbolic expression.

```scheme
(symbolic x)

(substitute (expt x 2) x 3)         ; => 9
(substitute (sin x) x 0)             ; => 0.0
(substitute (+ x 1) x 10)            ; => 11

; Substitute a symbolic value for another
(symbolic y)
(substitute (* x x) x (+ y 1))      ; => (* (+ y 1) (+ y 1))
```

To evaluate a symbolic expression at a numeric point, convert it to a procedure:

```scheme
(symbolic x)
(define expr (+ (expt x 3) (* -2 x) 1))
(define (eval-at v) (substitute expr x v))

(eval-at 0)      ; => 1
(eval-at 2)      ; => 5
(eval-at -1)     ; => 4
```

## Polynomial / structural operations

Four procedures treat symbolic expressions as polynomials in a single variable.

### `expand`

Distributes `*` over `+` and expands integer powers (2..16):

```scheme
(symbolic x y)

(expand (* (+ x 1) (+ x 2)))     ; => (+ (* x x) (* 3 x) 2)   — x²+3x+2
(expand (expt (+ x 1) 2))        ; => (+ (* x x) (* 2 x) 1)   — x²+2x+1
(expand (expt (+ x 1) 3))        ; => (+ (* x x x) (* 3 (* x x)) (* 3 x) 1)
(expand (* (+ x y) (- x y)))     ; => (+ (* x x) (neg (* y y))) — x²-y²
(expand (- (+ x y)))             ; => (+ (neg x) (neg y))
```

Exponents outside the range 2..16, or symbolic exponents, are left as-is; nested multiplications are always distributed.

### `degree`

Returns the polynomial degree of an expression in a given variable (as an exact fixnum):

```scheme
(symbolic x y)

(degree 5 x)                          ; => 0
(degree x x)                          ; => 1
(degree y x)                          ; => 0
(degree (expt x 3) x)                 ; => 3
(degree (+ (expt x 2) (* 3 x) 1) x)  ; => 2
(degree (* (+ x 1) (+ x 2)) x)       ; => 2   — degree of the product
```

For a product, degree is the sum of degrees of factors; for a sum, it is the maximum. Transcendental functions of `x` contribute degree 0.

### `leading-coeff`

Returns the coefficient of the highest-degree term (internally expands first):

```scheme
(symbolic x)

(leading-coeff x x)                          ; => 1
(leading-coeff (* 3 x) x)                    ; => 3
(leading-coeff (+ (expt x 2) (* 5 x) 7) x)  ; => 1
(leading-coeff (+ (* 2 (expt x 3)) x) x)    ; => 2
(leading-coeff (* (+ x 1) (+ x 2)) x)       ; => 1
```

### `collect`

Groups like-degree terms together after expanding, combining their coefficients. Produces a canonical sum sorted by descending degree:

```scheme
(symbolic x)

(collect (+ (* 2 x) (* 3 x)) x)
; => (* 5 x)

(collect (+ (expt x 2) (* 2 x) (expt x 2) x) x)
; => (+ (* 2 (expt x 2)) (* 3 x))   — 2x²+3x

(collect (expand (expt (+ x 1) 2)) x)
; => (+ (expt x 2) (* 2 x) 1)       — x²+2x+1, with explicit expt
```

Terms that cannot be identified as monomials in the given variable are left at the end of the sum unchanged.

### Typical polynomial workflow

```scheme
(symbolic x)

; Start with a factored form
(define p (* (+ x 1) (+ x 2) (- x 3)))

; Expand to sum-of-monomials
(define expanded (expand p))           ; x³-7x+6  (with repeated-factor notation)

; Inspect polynomial properties
(degree expanded x)                    ; => 3
(leading-coeff expanded x)             ; => 1

; Collect into canonical form
(define canonical (collect expanded x)) ; (+ (expt x 3) (* -7 x) 6)

; Evaluate
(substitute canonical x 2)             ; => -4   (2³-14+6)

; Differentiate the collected polynomial
(simplify (∂ canonical x))             ; 3x²-7
```

## Complex operators

The symbolic system understands complex conjugates and real/imaginary part extraction as first-class operators. When the argument is a concrete number the result is numeric; when symbolic, a symbolic expression tree is returned.

```scheme
(conj expr)           ; complex conjugate — also (conjugate expr)
(real-part expr)      ; Re(expr)
(imag-part expr)      ; Im(expr)
```

When `expr` is symbolic, these build expression nodes:

```scheme
(symbolic z)
(conj z)              ; => (conj z)
(real-part z)         ; => (real-part z)
(imag-part z)         ; => (imag-part z)
(conj (+ z 1))        ; => (conj (+ z 1))
(real-part (* 2 z))   ; => (real-part (* 2 z))
```

### Simplification identities

The simplifier automatically applies these:

| Input | Simplified |
|-------|-----------|
| `(conj (conj f))` | `f` |
| `(conj (real-part f))` | `(real-part f)` |
| `(conj (imag-part f))` | `(imag-part f)` |
| `(real-part (conj f))` | `(real-part f)` |
| `(real-part (real-part f))` | `(real-part f)` |
| `(real-part (imag-part f))` | `(imag-part f)` |
| `(imag-part (conj f))` | `(- (imag-part f))` |
| `(imag-part (real-part f))` | `0` |
| `(imag-part (imag-part f))` | `0` |

### Differentiation of complex operators

When the variable of differentiation is a real variable `x`:

```scheme
(symbolic x)
(define f (sin x))

(∂ (conj f) x)        ; => (conj (cos x))        — conj passes through ∂
(∂ (real-part f) x)   ; => (real-part (cos x))
(∂ (imag-part f) x)   ; => (imag-part (cos x))
```

Integration obeys the same rule — `conj`, `real-part`, and `imag-part` pass through `∫`.

## Wirtinger calculus

Standard calculus treats only real variables. For complex analysis you need the **Wirtinger derivatives** ∂/∂z and ∂/∂z̄, which treat `z` and `conj(z)` as independent:

```scheme
(wirtinger-d    expr z)   ; ∂/∂z
(wirtinger-dbar expr z)   ; ∂/∂z̄
```

### Key rules

| Rule | Result |
|------|--------|
| `∂z/∂z` | `1` |
| `∂conj(z)/∂z` | `0` |
| `∂z/∂z̄` | `0` |
| `∂conj(z)/∂z̄` | `1` |
| `∂conj(f)/∂z` | `conj(∂f/∂z̄)` — the cross rule |
| `∂Re(f)/∂z` | `½(∂f/∂z + conj(∂f/∂z̄))` |
| `∂Im(f)/∂z` | `(∂f/∂z − conj(∂f/∂z̄))/(2i)` |

All standard arithmetic and holomorphic transcendentals follow the chain rule. A function is holomorphic iff `(wirtinger-dbar f z)` simplifies to `0`.

### Holomorphicity test

```scheme
(symbolic z)

; z² is holomorphic
(wirtinger-dbar (expt z 2) z)   ; => 0   ✓

; conj(z) is anti-holomorphic
(wirtinger-dbar (conj z) z)     ; => 0   — ∂conj(z)/∂z̄ = 1 ≠ 0 means ∂/∂z̄ ≠ 0
(wirtinger-d    (conj z) z)     ; => 0   — holomorphic part is 0

; |z|² = z·conj(z) is not holomorphic
(wirtinger-dbar (* z (conj z)) z)   ; => z   (non-zero ⟹ not holomorphic)

; exp(z) is holomorphic
(wirtinger-dbar (exp z) z)      ; => 0   ✓

; Holomorphic derivative equals ordinary derivative for holomorphic functions
(wirtinger-d (expt z 3) z)      ; => (* 3 (expt z 2))
```

### Cauchy-Riemann equations

For a function f(z) = u(x,y) + i·v(x,y) written in terms of real part `u` and imaginary part `v`, the Wirtinger approach gives:

```scheme
(symbolic z)
(define f (expt z 2))   ; f(z) = z² = (x²-y²) + 2xyi

; ∂f/∂z̄ = 0 ⟺ Cauchy-Riemann conditions hold
(wirtinger-dbar f z)    ; => 0   — z² is holomorphic ✓
```

## Auto-differentiation

`(auto-diff f x)` evaluates `f(x + ε)` using dual-number surreals and extracts the ε coefficient, which equals f′(x) exactly (no finite-difference approximation error). It works for any algebraic lambda:

```scheme
(auto-diff (lambda (x) (* x x)) 3)            ; => 6    [2x at x=3]
(auto-diff (lambda (x) (expt x 3)) 4)         ; => 48   [3x² at x=4]
(auto-diff (lambda (t) (+ (* t t) t)) 2)      ; => 5    [2t+1 at t=2]
(auto-diff (lambda (x) (/ 1 x)) 2)            ; => -1/4 [−1/x² at x=2]
```

`auto-diff` calls can be nested, to four levels (`(auto-diff (lambda (t) (auto-diff (lambda (s) (* s s t)) 1)) 2)` is `2`); each level has its own infinitesimal (ω^-1, ω^-1000, ω^-1000000), exact for polynomials and for products of them. A function lifted to first order (`sqrt`, `sin`, `exp`, `log`, a non-integer power, a division by a number with an infinitesimal) raises inside a second `auto-diff`, because the second derivative needs the product of the two infinitesimals it drops. A function that returns a symbolic value (`(* t y)` with a symbolic `y`) is differentiated as an expression: the answer is `y`. A complex result is differentiated part by part.

Where the derivative is not a number the result says so: an infinite slope (`sqrt` at 0, `t^(1/3)` at 0) is `+inf.0` or `-inf.0` by sign, and a function whose value is infinite at the point (`1/t` at 0) raises "the function is not finite at this point". A removable singularity (`sin(t)/t` at 0) gives its derivative, 0.

The transcendental functions carry the ε part too: a surreal `x0 + d`, with `d` infinitesimal, goes to `f(x0) + f'(x0)·d`. Only the first-order (ε) part of the result is correct; the ε² and higher coefficients of a lifted function are not:

```scheme
(auto-diff (lambda (t) (sin t)) 3)                 ; => -0.98999...  [cos 3]
(auto-diff (lambda (t) (log t)) 4)                 ; => 1/4
(auto-diff (lambda (t) (exp (sin t))) 1)           ; => 1.2533...    [chain rule]
(auto-diff (lambda (t) (expt 2 t)) 3)              ; => 5.545...     [8 ln 2]
```

This covers `sin cos tan asin acos atan` (also with two arguments) `sinh cosh tanh asinh acosh atanh exp log sqrt` and `expt` with the variable as base or power. `floor`, `ceiling`, `truncate` and `round` give a real result, so their derivative is 0. `exact->inexact` keeps the ε part. A point where the function or its derivative is not real (`log` of a negative number, `asin` of 2, a negative base to a fractional power) raises an error, as does a surreal with an infinite part. Earlier versions returned the standard part's value for these functions, so `auto-diff` returned 0 with no error.

`(∂ f x)` with a procedure `f` raises an error; it used to return 0. Use `(auto-diff f x)` for a number, or apply the procedure to a symbolic variable and differentiate the result: `(∂ (f x) x)`.

### Combining auto-diff and symbolic CAS

You can use symbolic differentiation to produce a derivative expression, then compile it to a fast numeric lambda:

```scheme
(symbolic x)
(define f-expr (+ (expt x 4) (* -3 (expt x 2)) 1))
(define df-expr (∂ f-expr x))   ; => (+ (* 4 (expt x 3)) (* -6 x))

; Compile to a lambda for fast numeric evaluation
(define (f  xv) (substitute f-expr  x xv))
(define (df xv) (substitute df-expr x xv))

(f  2)    ; => 5
(df 2)    ; => 20   [4x³ − 6x at x=2]
```

## Symbolic functions

A **symbolic function** is an opaque named callable that can appear inside symbolic expressions without being evaluated. This lets the CAS represent unknown functions and apply differentiation rules through them.

```scheme
(sym-fn 'f)              ; unnamed function f (no declared parameters)
(sym-fn 'u x t)          ; function u of sym-vars x and t
(sym-fn? v)              ; predicate
(sym-fn-name f)          ; returns the name symbol
```

Applying a symbolic function to arguments builds an `SX_APPLY` node:

```scheme
(symbolic x t)
(define u (sym-fn 'u x t))

(fn-apply u x t)                     ; => (u x t)
(∂ (fn-apply u x t) x)              ; => (∂ (u x t) / ∂x)  — chain rule applied
```

`fn-apply` is the explicit application form; the same node is produced when the SICM layer or the PDE module builds derivative relationships. The result is a full symbolic expression: you can differentiate it, substitute into it, or pass it to `sym->latex`.

`sym-fn` objects are used heavily by `literal-function` in the SICM module and by the Laplace/Fourier transforms to represent transformed functions (e.g. `L_u`, `F_u`).

## Integral transforms

### Laplace transform

`(laplace expr t s)` computes the **symbolic Laplace transform** ℒ{expr(t)} in the frequency variable `s`. Both `t` and `s` must be sym-vars.

Supported rules: linearity, `t^n → n!/sⁿ⁺¹`, `e^(at) → 1/(s−a)`, `sin(ωt) → ω/(s²+ω²)`, `cos(ωt) → s/(s²+ω²)`, derivative property `ℒ{u_t} = s·L_u − u(0)`, sym-fn application. Unknown forms return an unevaluated `(laplace …)` node.

```scheme
(symbolic t s)

(laplace (exp (* -2 t)) t s)          ; => (/ 1 (+ s 2))
(laplace t t s)                       ; => (/ 1 (expt s 2))
(laplace (sin (* 3 t)) t s)           ; => (/ 3 (+ (expt s 2) 9))
(laplace (cos t) t s)                 ; => (/ s (+ (expt s 2) 1))
```

`(ilaplace expr s t)` is the **inverse Laplace transform** ℒ⁻¹{expr(s)}. It recognises simple rational forms and their multiples; unknown forms are left unevaluated.

```scheme
(ilaplace (/ 1 (+ s 2)) s t)         ; => (exp (* -2 t))
(ilaplace (/ 1 (expt s 2)) s t)      ; => t
(ilaplace (/ 3 (+ (expt s 2) 9)) s t); => (sin (* 3 t))
```

### Fourier transform

`(fourier expr t ω)` computes the **symbolic Fourier transform** ℱ{expr(t)} in the frequency variable `ω`. Uses the convention ∫ f(t) e^{−iωt} dt.

Supported rules: linearity, exponential `e^(iωt)`, `sin`/`cos`, derivative property `ℱ{u_t} = iω · F_u`, sym-fn application. Constants (no Dirac delta support) leave an unevaluated node.

```scheme
(symbolic t omega)

(fourier (exp (* +1i t)) t omega)    ; => (fourier ...)  — needs delta support
; Derivative property:
(define u (sym-fn 'u t))
(define ut (sym-fn 'u_t t))         ; manually declare derivative
(fourier (fn-apply ut t) t omega)   ; => (* (+ 0 (* +1i omega)) (F_u omega))
```

`(ifourier expr ω t)` is the inverse Fourier transform; it applies linearity and leaves other forms unevaluated.

## Fractional calculus

Curry extends the symbolic CAS with **fractional derivatives and integrals**, generalising the standard differential operators to non-integer order α. This is useful in viscoelasticity, anomalous diffusion, signal processing, and control theory.

### Symbolic fractional operators

`(frac-diff expr α var)` returns a symbolic expression for the **Caputo fractional derivative** D^α of `expr` with respect to `var`. `(frac-int expr α var)` returns a symbolic expression for the **Riemann-Liouville fractional integral** I^α.

The results are expression trees: they can be further differentiated, integrated, simplified, or have variables substituted:

```scheme
(symbolic x)

(frac-diff (expt x 2) 1/2 x)    ; => (frac-diff (expt x 2) 1/2 x)
(frac-int  (expt x 2) 1/2 x)    ; => (frac-int  (expt x 2) 1/2 x)

; Compose symbolic operations
(∂ (frac-int (expt x 3) 1/2 x) x)   ; differentiates the I^(1/2) node
(simplify (frac-diff x 1 x))         ; D^1 of x = 1
```

### Numerical fractional operators

For concrete functions, numerical approximations are available:

`(quad-frac-diff f α x)` computes the **Grünwald-Letnikov** fractional derivative of the callable `f` at point `x` for order `α` (may be non-integer), using a finite-difference sum with adaptive step size.

`(quad-frac-int f α x)` computes the **Riemann-Liouville** fractional integral of `f` at `x` numerically.

```scheme
; D^(1/2) of x² at x=1 ≈ 2/√π ≈ 1.128
(quad-frac-diff (lambda (x) (* x x)) 1/2 1.0)    ; ≈ 1.128

; I^(1/2) of 1 at x=1 ≈ 2/√π ≈ 1.128
(quad-frac-int  (lambda (x) 1.0)     1/2 1.0)    ; ≈ 1.128

; Non-integer order
(quad-frac-diff (lambda (x) (exp x)) 0.7 1.0)
```

### General numerical quadrature

`(quad f a b)` computes the definite integral of `f` from `a` to `b` using **Gauss-Kronrod G7K15** adaptive quadrature. It is more accurate than Simpson's rule for smooth functions and handles mild endpoint singularities:

```scheme
(quad (lambda (x) (* x x)) 0 1)               ; => 1/3  (exact to double precision)
(quad (lambda (x) (sin x)) 0 3.14159)         ; ≈ 2.0
(quad (lambda (x) (exp (- (* x x)))) 0 10)   ; ≈ 0.8862...  (half of √π)
```

A bound may be infinite. The interval is then mapped to a finite one (`x = a + t/(1-t)` for `[a, +inf)`, `x = b - t/(1-t)` for `(-inf, b]`, `x = t/(1-t²)` for the whole line) and integrated there:

```scheme
(quad (lambda (t) (exp (- (* t t)))) -inf.0 +inf.0)   ; => 1.7724538509055... (√π)
(quad (lambda (t) (exp (- t))) 0 +inf.0)              ; => 1.0
```

`quad` raises an error when pieces of the interval are still above the tolerance after the evaluation budget (150000 evaluations) is spent. The integral may not exist (`1/t` on `[1, +inf)`, a constant on `[0, +inf)`, `1/t` on `[-1, 1]` across the pole), or the rule may be unable to reach the tolerance (`sin(t)/t` on `[1, +inf)`, which converges only conditionally, or a very rough integrand such as `|sin 1000t|`). The message gives the error estimate and the value so far; a larger fourth argument accepts the answer (`(quad (lambda (t) (/ 1 (sqrt (abs t)))) -1 1 1e-4)` is 3.95; the true value is 4). The tolerance must be a positive finite number. An integrable endpoint singularity such as `1/sqrt(t)` on `[0, 1]` converges slowly and is accepted (about 8 digits). A narrow peak far from the origin on an infinite interval can be missed, as with any fixed rule, and a very slowly convergent integral (`1/(t ln² t)` on `[2, +inf)`) is accepted with an error of a few percent. Swapping the bounds negates the result, and equal bounds give 0.0.

`quad` works for any callable `f`; it does not require symbolic expressions. Use it when a closed-form antiderivative does not exist or when the integrand is only available as data.

## Output formatting

By default, symbolic expressions display in **Scheme prefix notation** — the same form used internally. Two additional renderers convert to human-readable forms.

### Infix notation — `sym->string` / `sym->infix`

Both names are aliases for the same function. Returns a string with standard algebraic infix notation, with operator precedence handled automatically:

```scheme
(symbolic x)

(sym->string (+ x 1))                     ; => "x + 1"
(sym->string (* 3 (expt x 2)))            ; => "3 * x^2"
(sym->string (+ (expt x 2) (* -2 x) 1))  ; => "x^2 - 2 * x + 1"
(sym->string (/ 1 (+ x 1)))              ; => "1 / (x + 1)"
(sym->string (sin (* 2 x)))              ; => "sin(2 * x)"
(sym->string (∂ (expt x 2) x))           ; => "2 * x"
```

Subexpressions are parenthesised only when needed. Subtraction of negative terms is shown with `−` rather than `+ (−...)`.

### LaTeX notation — `sym->latex`

Returns a LaTeX string suitable for embedding in `$...$` or `$$...$$` math mode:

```scheme
(symbolic x)

(sym->latex (expt x 2))                   ; => "x^{2}"
(sym->latex (+ (expt x 2) (* -2 x) 1))   ; => "x^{2} - 2 x + 1"
(sym->latex (/ 1 (+ x 1)))               ; => "\\frac{1}{x + 1}"
(sym->latex (sqrt x))                     ; => "\\sqrt{x}"
(sym->latex (sin x))                      ; => "\\sin\\!\\left(x\\right)"
(sym->latex (exp (* 2 x)))               ; => "e^{2 x}"
(sym->latex (log x))                      ; => "\\ln\\!\\left(x\\right)"
```

Rational numbers render as `\frac{p}{q}`. The other numeric-tower values are written as a sum of terms:

```scheme
(sym->latex (make-rectangular 1 2))        ; => "1 + 2i"
(sym->latex (make-quaternion 1 2 3 4))     ; => "1 + 2\\mathbf{i} + 3\\mathbf{j} + 4\\mathbf{k}"
(sym->latex (mv-e 3 0 0 1 2))              ; => "e_{12}"            ; Clifford blade
(sym->latex surreal-with-omega-and-epsilon); => "\\omega + 5 - 2\\varepsilon"
(sym->latex (superpose '((1 . a))))        ; => "|\\mathrm{a}\\rangle"
```

Octonion units are `e_{1}` to `e_{7}`. A float with an exponent is written `1.5\\times 10^{-7}`. Such a value inside a product or sum is parenthesized. Variable names that match Greek letters render as LaTeX commands:

```scheme
(symbolic alpha beta gamma omega)

(sym->latex (+ alpha beta))               ; => "\\alpha + \\beta"
(sym->latex (* gamma (expt omega 2)))     ; => "\\gamma \\omega^{2}"
```

Complex operators use standard mathematical notation:

```scheme
(symbolic z)

(sym->latex (conj z))                     ; => "\\overline{z}"
(sym->latex (real-part z))               ; => "\\operatorname{Re}\\!\\left(z\\right)"
(sym->latex (imag-part z))               ; => "\\operatorname{Im}\\!\\left(z\\right)"
```

### Markdown notation — `sym->markdown`

Wraps `sym->latex`'s output in the `$...$` / `$$...$$` math-delimiter convention nearly every Markdown renderer that supports math agrees on — GitHub-flavored Markdown, Jupyter, Pandoc, Obsidian. Inline by default; pass `'display` as a second argument for a block/display equation:

```scheme
(symbolic x)

(sym->markdown (+ (expt x 2) 1))              ; => "$x^{2} + 1$"
(sym->markdown (+ (expt x 2) 1) 'display)     ; => "$$x^{2} + 1$$"
```

This exists so a derivation can be dropped straight into a `.md` file or a chat/notebook cell that renders math, without the user hand-wrapping `sym->latex`'s output themselves — see point #17 ("publication-quality output... should not even be particularly hard") of the [Johansson post](https://fredrikj.net/blog/2022/04/things-i-would-like-to-see-in-a-computer-algebra-system/) referenced above.

### Workflow: symbolic derivation to LaTeX

```scheme
(symbolic x)
(define f   (+ (expt x 4) (* -3 (expt x 2)) 1))
(define df  (∂ f x))
(define ddf (∂ df x))

(display (sym->latex f))    ; x^{4} - 3 x^{2} + 1
(display (sym->latex df))   ; 4 x^{3} - 6 x
(display (sym->latex ddf))  ; 12 x^{2} - 6
```

## Printing symbolic values

Symbolic expressions display in standard Scheme prefix notation:

```scheme
(symbolic x)
(display (∂ (* x x) x))     ; prints: (* 2 x)
(display (∂ (sin x) x))     ; prints: (cos x)
(display (∂ (/ 1 x) x))     ; prints: (/ -1 (expt x 2))
(display (∫ (expt x 2) x))  ; prints: (/ (expt x 3) 3)
```

`write` and `display` both use prefix notation. Negation is shown as `(- x)` rather than `(neg x)`.

## Quick-reference table

| Procedure | Description |
|-----------|-------------|
| `(symbolic v ...)` | Declare symbolic variables |
| `(sym-var? v)` | Is v a symbolic variable? |
| `(sym-expr? v)` | Is v a symbolic expression? |
| `(symbolic? v)` | Is v symbolic (var or expr)? |
| `(sym-var-name v)` | Variable name as string |
| `(sym-assumption? v flag)` | Does sym-var `v` carry assumption `flag`? Flags: `real`, `positive`, `negative`, `integer`, `nonzero`, `quaternion` |
| `(∂ expr var)` | Differentiate expr w.r.t. var |
| `(sym-diff expr var)` | ASCII alias for ∂ |
| `(∫ expr var)` | Indefinite integral of expr w.r.t. var |
| `(∫ expr var a b)` | Definite integral from a to b |
| `(integrate expr var)` | ASCII alias for ∫ |
| `(simplify expr)` | Algebraic simplification |
| `(trigsimp expr)` | Trigonometric simplification (subsumes `simplify`) |
| `(substitute expr var val)` | Replace var with val |
| `(conj expr)` / `(conjugate expr)` | Complex conjugate |
| `(real-part expr)` | Real part (symbolic-aware) |
| `(imag-part expr)` | Imaginary part (symbolic-aware) |
| `(wirtinger-d expr z)` | Wirtinger ∂/∂z |
| `(wirtinger-dbar expr z)` | Wirtinger ∂/∂z̄ |
| `(auto-diff f x)` | Automatic differentiation at point x |
| `(frac-diff expr α var)` | Caputo symbolic fractional derivative D^α |
| `(frac-int expr α var)` | Riemann-Liouville symbolic fractional integral I^α |
| `(quad-frac-diff f α x)` | Grünwald-Letnikov numerical D^α (for concrete f) |
| `(quad-frac-int f α x)` | Numerical Riemann-Liouville fractional integral |
| `(quad f a b)` | Gauss-Kronrod G7K15 adaptive numerical quadrature |
| `(expand expr)` | Distribute `*` over `+`; expand integer powers |
| `(degree expr var)` | Polynomial degree in var (exact fixnum) |
| `(leading-coeff expr var)` | Coefficient of highest-degree term |
| `(collect expr var)` | Group like-degree terms; canonical descending form |
| `(limit f x a)` | Two-sided limit of `f` as `x → a` |
| `(limit f x a 'left)` | One-sided limit x→a⁻ |
| `(limit f x a 'right)` | One-sided limit x→a⁺ |
| `(series f x a n)` | Truncated Taylor series of `f` around `a` to order `n` |
| `(grad f vars)` / `(gradient f vars)` | Gradient of scalar field — list of ∂f/∂xᵢ |
| `(divergence F vars)` | Divergence of vector field — scalar |
| `(curl F vars)` | Curl of 3-D vector field — 3-component list |
| `(laplacian f vars)` | Scalar Laplacian ∑ ∂²f/∂xᵢ² |
| `(vec-laplacian F vars)` | Vector Laplacian (component-wise) |
| `(dot-product A B)` | Symbolic dot product |
| `(cross-product A B)` | Symbolic 3-D cross product |
| `(sym-fn 'name var ...)` | Create a symbolic function object |
| `(sym-fn? v)` | Is v a symbolic function? |
| `(sym-fn-name f)` | Name symbol of a sym-fn |
| `(fn-apply f arg ...)` | Apply sym-fn to args; builds `SX_APPLY` node |
| `(laplace expr t s)` | Symbolic Laplace transform ℒ{expr} |
| `(ilaplace expr s t)` | Inverse Laplace transform ℒ⁻¹{expr} |
| `(fourier expr t ω)` | Symbolic Fourier transform ℱ{expr} |
| `(ifourier expr ω t)` | Inverse Fourier transform ℱ⁻¹{expr} |
| `(sym->string expr)` / `(sym->infix expr)` | Infix string: `x^2 - 2*x + 1` |
| `(sym->latex expr)` | LaTeX string: `x^{2} - 2 x + 1` |

All standard numeric operators lift automatically over symbolic values: `+` `-` `*` `/` `expt` `sqrt` `abs` `exp` `log` `sin` `cos` `tan` `sinh` `cosh` `tanh` `asin` `acos` `atan` `asinh` `acosh` `atanh` `cot` `sec` `csc`.

## Physics in non-integer dimensions

The symbolic system combines naturally with the fractional-calculus and dimensional machinery. The Laplacian of a scalar field in D spatial dimensions involves `(∂/∂r)(rᴰ⁻¹ ∂f/∂r)`, computable symbolically:

```scheme
(symbolic f r D)
(define laplacian-1d
  (* (expt r (- 1 D))
     (∂ (* (expt r (- D 1)) (∂ f r)) r)))
(simplify laplacian-1d)
; => symbolic expression for the radial Laplacian in D dimensions
```

## Graphing with Qt6

The symbolic CAS pairs naturally with the Qt6 module for interactive visualization. The pattern is:

1. Declare a symbolic variable and build expressions for f, f′, and ∫f.
2. Compile each expression to a numeric lambda using `substitute`.
3. In the `canvas-on-draw!` callback, sample the lambda across the visible x range and connect the samples with `gfx-draw-line!`.
4. Use sidebar sliders to adjust the view range and let `canvas-redraw!` trigger a repaint.

See `examples/symbolic-grapher.scm` for a complete runnable example.

```bash
./build/curry examples/symbolic-grapher.scm
```

The grapher displays:
- The selected function f(x) in white
- Its symbolic derivative f′(x) in cyan
- Its symbolic antiderivative F(x) in orange
- The symbolic expressions for f′ and F in sidebar labels
- Sliders for the x range and y scale
- A dropdown to switch between preset functions
