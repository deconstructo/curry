;;; sx_solve_tests.scm — equations, isolate and eliminate (#10)
;;;
;;; An equation is a symbolic node (= lhs rhs) made with (equation lhs rhs).
;;; isolate peels operators off the side that holds the variable and returns a
;;; list of equations (= var value); eliminate substitutes the isolated value
;;; into the other equations. Design: docs/thoughts/solve-and-variable-isolation-design.md.

(define passed 0)
(define failed 0)

(define-syntax assert-equal
  (syntax-rules ()
    [(assert-equal label a b)
     (let ([va a] [vb b])
       (if (equal? va vb)
           (set! passed (+ passed 1))
           (begin (set! failed (+ failed 1))
                  (display "FAIL: ") (display label) (newline)
                  (display "  expected: ") (write vb) (newline)
                  (display "  got:      ") (write va) (newline))))]))

(define-syntax assert-true
  (syntax-rules ()
    [(assert-true label expr)
     (if expr
         (set! passed (+ passed 1))
         (begin (set! failed (+ failed 1))
                (display "FAIL: ") (display label) (newline)))]))

(define x (sym-var 'x))
(define y (sym-var 'y))
(define a (sym-var 'a))
(define b (sym-var 'b))

;; The message of a raised error, or #f when nothing is raised.
(define (message-of thunk)
  (guard (e (#t (if (error-object? e) (error-object-message e) e)))
    (thunk)
    #f))
(define (string-has? str part)
  (let ((n (string-length str)) (m (string-length part)))
    (let loop ((i 0))
      (cond ((> (+ i m) n) #f)
            ((string=? (substring str i (+ i m)) part) #t)
            (else (loop (+ i 1)))))))
(define (raises-with? thunk part)
  (let ((m (message-of thunk)))
    (and (string? m) (string-has? m part))))

;; The values v of the equations (= var v) in a list.
(define (values-of eqs) (map equation-rhs eqs))
(define (same-set? got want)
  (and (= (length got) (length want))
       (let loop ((w want))
         (or (null? w) (and (member (car w) got) (loop (cdr w)))))))

;;; ---- equations ----

(define e1 (equation (+ (* 2 x) 3) 7))
(assert-true "equation? on an equation" (equation? e1))
(assert-true "equation? on an expression" (not (equation? (+ x 1))))
(assert-true "equation? on a number" (not (equation? 7)))
(assert-true "an equation is symbolic" (sym-expr? e1))
(assert-equal "equation-rhs" (equation-rhs e1) 7)
(assert-true "equation-lhs keeps the left side" (= (equation-lhs e1) (+ (* 2 x) 3)))
(assert-equal "equation prints with an equals sign" (sym->infix (equation x y)) "x = y")
(assert-true "substitute works inside an equation"
  (= (substitute (equation (+ x 1) y) x 2) (equation 3 y)))
(assert-true "an equation made twice from the same sides is equal"
  (= (equation x y) (equation x y)))
(assert-true "equation-lhs of a non-equation raises"
  (raises-with? (lambda () (equation-lhs x)) "not an equation"))

;;; ---- isolate: one value ----

(assert-equal "2x + 3 = 7" (values-of (isolate e1 x)) '(2))
(assert-equal "the result is an equation for x"
  (map equation-lhs (isolate e1 x)) (list x))
(assert-equal "the variable may be on the right" (values-of (isolate (equation 7 (+ (* 2 x) 3)) x)) '(2))
(assert-true "10 - x = y" (= (car (values-of (isolate (equation (- 10 x) y) x))) (- 10 y)))
(assert-true "6 / x = y" (= (car (values-of (isolate (equation (/ 6 x) y) x))) (/ 6 y)))
(assert-true "x / a = b" (= (car (values-of (isolate (equation (/ x a) b) x))) (* a b)))
(assert-true "a x = b" (= (car (values-of (isolate (equation (* a x) b) x))) (/ b a)))
(assert-true "-x = y" (= (car (values-of (isolate (equation (- x) y) x))) (- y)))
(assert-equal "x^3 = 8" (values-of (isolate (equation (expt x 3) 8) x)) '(2))
(assert-equal "x^3 = -8" (values-of (isolate (equation (expt x 3) -8) x)) '(-2))
(assert-equal "x^2 = 0 has one root" (values-of (isolate (equation (expt x 2) 0) x)) '(0))
(assert-equal "2^x = 8" (values-of (isolate (equation (expt 2 x) 8) x)) '(3))
(assert-true "sqrt(x) = y" (= (car (values-of (isolate (equation (sqrt x) y) x))) (expt y 2)))
(assert-true "exp(2x) = y" (= (car (values-of (isolate (equation (exp (* 2 x)) y) x))) (/ (log y) 2)))
(assert-true "log(x) = y" (= (car (values-of (isolate (equation (log x) y) x))) (exp y)))
(assert-true "asin(x) = y" (= (car (values-of (isolate (equation (asin x) y) x))) (sin y)))
(assert-equal "a nested path: 2 (x + 1)^2 + 3 = 11"
  (values-of (isolate (equation (+ (* 2 (expt (+ x 1) 2)) 3) 11) x)) '(1 -3))

;;; ---- isolate: two values and sign assumptions ----

(assert-true "x^2 = 4 has both roots"
  (same-set? (values-of (isolate (equation (expt x 2) 4) x)) '(2 -2)))
(define xp (sym-var 'x 'positive))
(define xn (sym-var 'x 'negative))
(assert-equal "a positive x keeps the positive root" (values-of (isolate (equation (expt xp 2) 4) xp)) '(2))
(assert-equal "a negative x keeps the negative root" (values-of (isolate (equation (expt xn 2) 4) xn)) '(-2))
(assert-equal "a positive x with x = -1 has no value" (isolate (equation xp -1) xp) '())

;;; ---- isolate: limits ----

;; A huge exponent must not be a loop count: x^1000000000 = 1 answers at once.
(assert-true "x^1000000000 = 1 has the roots 1 and -1"
  (same-set? (values-of (isolate (equation (expt x 1000000000) 1) x)) '(1 -1)))
;; Each nested even power doubles the values. 12 levels gives 4096, past the cap.
(define (nest-squares n e) (if (= n 0) e (nest-squares (- n 1) (expt e 2))))
(assert-true "a deep nest of even powers is refused"
  (raises-with? (lambda () (isolate (equation (nest-squares 12 x) y) x)) "too many cases"))
(assert-equal "a shallow nest still gives every root"
  (length (isolate (equation (nest-squares 3 x) y) x)) 8)

;; Review findings: a huge exponent with a right side above 1 must not loop.
(assert-equal "x^1000000000000 = 5 has no exact root and answers at once"
  (length (isolate (equation (expt x 1000000000000) 5) x)) 2)
;; No real value: no NaN or infinity as an answer.
(assert-true "x^2 = -4 is refused, not NaN"
  (raises-with? (lambda () (isolate (equation (expt x 2) -4) x)) "no finite real value"))
(assert-true "exp(x) = 0 is refused, not -inf"
  (raises-with? (lambda () (isolate (equation (exp x) 0) x)) "no finite real value"))
;; A negative number to a non-integer power is complex now, not NaN (#679);
;; it is still refused. Log of a negative number was complex before and is
;; still accepted.
(assert-true "x^3 = -9 is refused"
  (raises-with? (lambda () (isolate (equation (expt x 3) -9) x)) "no finite real value"))
(assert-true "x^(3/2) = -4 is refused"
  (raises-with? (lambda () (isolate (equation (expt x 3/2) -4) x)) "no finite real value"))
(assert-equal "exp(x) = -1 still gives the principal log"
  (length (isolate (equation (exp x) -1) x)) 1)
;; Outside the range of the function being undone there is no value.
(assert-equal "sqrt(x) = -2 has no value" (isolate (equation (sqrt x) -2) x) '())
(assert-equal "asin(x) = 5 has no value" (isolate (equation (asin x) 5) x) '())
(assert-equal "acos(x) = -1 has no value" (isolate (equation (acos x) -1) x) '())
(assert-equal "sqrt(x) = 2 still gives 4" (values-of (isolate (equation (sqrt x) 2) x)) '(4))

;;; ---- isolate: refusals ----

(assert-true "sin has no single inverse"
  (raises-with? (lambda () (isolate (equation (sin x) y) x)) "no inverse"))
(assert-true "x twice points to solve"
  (raises-with? (lambda () (isolate (equation (+ (* a x) (* b x)) y) x)) "use solve"))
(assert-true "x absent"
  (raises-with? (lambda () (isolate (equation y 1) x)) "does not appear"))
(assert-true "not an equation"
  (raises-with? (lambda () (isolate (+ x 1) x)) "must be an equation"))
(assert-true "the variable argument must be a variable"
  (raises-with? (lambda () (isolate e1 2)) "symbolic variable"))
(assert-true "a / x = 0 has no finite x"
  (raises-with? (lambda () (isolate (equation (/ 6 x) 0) x)) "infinite"))

;;; ---- eliminate ----

;; x = y + 1 and 2x = 10 - y. Eliminating x leaves one equation in y, and the
;; solution y = 8/3 satisfies it.
(define sys1 (list (equation x (+ y 1)) (equation (* 2 x) (- 10 y))))
(define el1 (eliminate sys1 x))
(assert-equal "eliminate leaves one equation" (length el1) 1)
(assert-true "the remaining equation no longer mentions x"
  (let ((r (car el1)))
    (and (= (substitute r x 99) r))))
(let ((at (substitute (car el1) y 8/3)))
  (assert-equal "y = 8/3 satisfies the remaining equation"
    (equation-lhs at) (equation-rhs at)))

;; x + y = 10 and x - y = 2 gives 10 - 2y = 2, so y = 4.
(define el2 (eliminate (list (equation (+ x y) 10) (equation (- x y) 2)) x))
(let ((at (substitute (car el2) y 4)))
  (assert-equal "y = 4 satisfies x + y = 10, x - y = 2 after eliminating x"
    (equation-lhs at) (equation-rhs at)))
(assert-true "like terms collect: 10 - 2y = 2"
  (= (car el2) (equation (+ 10 (* -2 y)) 2)))

(assert-equal "an equation without x is kept as it is"
  (eliminate (list (equation (+ x 1) 5) (equation y 3)) x)
  (list (equation y 3)))
(assert-equal "one equation eliminated alone leaves nothing"
  (eliminate (list (equation (+ x y) 1)) y) '())
(assert-true "eliminate raises when x gives two values"
  (raises-with? (lambda () (eliminate (list (equation (expt x 2) y)) x)) "2 values"))
(assert-true "eliminate raises when x is never alone"
  (raises-with? (lambda () (eliminate (list (equation (+ (* x x) x) y)) x)) "exactly once"))
(assert-true "eliminate wants equations"
  (raises-with? (lambda () (eliminate (list (+ x 1)) x)) "not an equation"))
(assert-true "eliminate wants a non-empty list"
  (raises-with? (lambda () (eliminate '() x)) "non-empty"))

;; eliminate skips an equation whose operator cannot be undone.
(assert-equal "eliminate uses the isolatable equation"
  (length (eliminate (list (equation (sin x) y) (equation (+ x 1) 5)) x)) 1)

;;; ---- Akkadian and cuneiform names ----

(let ((q (šitqultum (* 2 x) 8)))
  (assert-true "šitqultum and its sign name make and recognise an equation"
    (and (šitqultum? q) (𒄑𒇲? q) (not (šitqultum? x))))
  (assert-equal "šumēl-šitqultim is the left side" (šumēl-šitqultim q) (* 2 x))
  (assert-equal "imitti-šitqultim is the right side" (imitti-šitqultim q) 8)
  (assert-equal "the sign names give the same sides" (list (𒄑𒇲𒆠 q) (𒄑𒇲𒌋 q)) (list (* 2 x) 8))
  (assert-equal "nasāqum isolates" (values-of (nasāqum q x)) '(4)))
;;; ---- solve-system: symbolic coefficients and equations ----

(define c (sym-var 'c))
(define d (sym-var 'd))
(define e (sym-var 'e))
(define f (sym-var 'f))
(define z (sym-var 'z))

;; The parameters get these exact numbers, then the solution is put into an
;; expression. The result is 0 when the solution holds. (Expanding symbolically
;; does not combine fractions that share a denominator, so this checks numerically.)
(define params (list (cons a 2) (cons b 3) (cons c 5) (cons d 7) (cons e 11) (cons f 13)))
(define (with-params ex)
  (let loop ((p params) (ex ex))
    (if (null? p) ex (loop (cdr p) (substitute ex (caar p) (cdar p))))))
(define (residual expr sol)
  (let loop ((s sol) (ex (with-params expr)))
    (if (null? s) (simplify (expand ex))
        (loop (cdr s) (substitute ex (caar s) (with-params (cdar s)))))))

(assert-equal "solve-system takes equations"
  (solve-system (list (equation (+ x y) 10) (equation (- x y) 2)) (list x y))
  (list (cons x 6) (cons y 4)))
(assert-equal "solve-system: one equation, symbolic coefficient"
  (cdar (solve-system (list (equation (* a x) b)) (list x))) (/ b a))

(let ((sol (solve-system (list (equation (+ (* a x) (* b y)) e)
                               (equation (+ (* c x) (* d y)) f)) (list x y))))
  (assert-true "2x2 with symbolic coefficients solves" (and sol (= (length sol) 2)))
  (assert-equal "2x2: first equation holds"
    (residual (- (+ (* a x) (* b y)) e) sol) 0)
  (assert-equal "2x2: second equation holds"
    (residual (- (+ (* c x) (* d y)) f) sol) 0))

(let ((sol (solve-system (list (equation (+ x y z) a)
                               (equation (- x y) b)
                               (equation (+ x (* 2 z)) c)) (list x y z))))
  (assert-true "3x3 with symbolic right sides solves" (and sol (= (length sol) 3)))
  (assert-equal "3x3: equation 1 holds" (residual (- (+ x y z) a) sol) 0)
  (assert-equal "3x3: equation 2 holds" (residual (- (- x y) b) sol) 0)
  (assert-equal "3x3: equation 3 holds" (residual (- (+ x (* 2 z)) c) sol) 0))

(assert-equal "a symbolic right side with numeric coefficients"
  (cdr (assoc x (solve-system (list (equation (+ x y) a) (equation (- x y) 0)) (list x y))))
  (* 1/2 a))
(assert-equal "not linear gives #f"
  (solve-system (list (equation (* x y) 1)) (list x y)) #f)
(assert-equal "a coefficient that contains an unknown gives #f"
  (solve-system (list (equation (* x x) a)) (list x)) #f)
(assert-equal "a singular system gives #f"
  (solve-system (list (equation (+ x y) a) (equation (+ x y) a)) (list x y)) #f)
(assert-equal "an inconsistent numeric system gives #f"
  (solve-system (list (equation (+ x y) 1) (equation (+ x y) 2)) (list x y)) #f)
(assert-equal "a non-square symbolic system gives #f"
  (solve-system (list (equation (* a x) b) (equation (* c x) d)) (list x)) #f)

(assert-equal "an underdetermined numeric system gives #f"
  (solve-system (list (equation (+ x y) 2)) (list x y)) #f)
(assert-equal "a redundant numeric system gives #f"
  (solve-system (list (equation (+ x y) 2) (equation (* 2 (+ x y)) 4)) (list x y)) #f)
(assert-equal "a repeated unknown gives #f"
  (solve-system (list (equation x 1)) (list x x)) #f)
(assert-equal "an unknown that is not a symbolic variable gives #f"
  (solve-system (list (equation x 1)) (list 3)) #f)
(assert-equal "a numeric system with a symbolic right side and more equations than unknowns"
  (cdr (assoc x (solve-system (list (equation x a) (equation (* 2 x) (* 2 a))) (list x))))
  a)
(assert-true "a system with float coefficients solves"
  (let ((sol (solve-system (list (equation (+ (* 0.5 x) y) 3.0) (equation (- x y) 0.0)) (list x y))))
    (and sol (< (abs (- (cdr (assoc x sol)) 2.0)) 1e-9))))

;;; ---- report ----

(display "sx_solve tests: ")
(display passed) (display " passed, ")
(display failed) (display " failed")
(newline)
(if (> failed 0)
    (error "sx_solve test failures" failed)
    (display "OK\n"))
