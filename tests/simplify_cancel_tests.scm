;;; simplify cancels a common factor of a quotient or of a product with a quotient factor (#723).

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))
(define (str v) (let ((p (open-output-string))) (write v p) (get-output-string p)))

(symbolic x y z)

;; the cases of the issue
(check "(2x)/x" (str (simplify (/ (* 2 x) x))) "2")
(check "2 x (1/x)" (str (simplify (* 2 x (/ 1 x)))) "2")
(check "x (2/x)" (str (simplify (* x (/ 2 x)))) "2")
(check "x x (1/x)" (str (simplify (* x x (/ 1 x)))) "x")
(check "x (1/x) still 1" (str (simplify (* x (/ 1 x)))) "1")

;; powers cancel by their exponents
(check "x^2 / x" (str (simplify (/ (expt x 2) x))) "x")
(check "x / x^3" (str (simplify (/ x (expt x 3)))) "(/ 1 (expt x 2))")
(check "x x / (x x x)" (str (simplify (/ (* x x) (* x x x)))) "(/ 1 x)")
(check "x^3 / x^3" (str (simplify (/ (expt x 3) (expt x 3)))) "1")

;; several factors, numeric coefficients
(check "(x y) / (x z)" (str (simplify (/ (* x y) (* x z)))) "(/ y z)")
(check "(6 x y) / (3 x)" (str (simplify (/ (* 6 x y) (* 3 x)))) "(* 2 y)")
(check "3 (y/x) x" (str (simplify (* 3 (/ y x) x))) "(* 3 y)")
(check "(2/x) (x/3)" (str (simplify (* (/ 2 x) (/ x 3)))) "2/3")
(check "(x/y) (y/x)" (str (simplify (* (/ x y) (/ y x)))) "1")

;; a compound factor cancels as a unit
(check "((x+1) y) / (x+1)" (str (simplify (/ (* (+ x 1) y) (+ x 1)))) "y")
(check "(2 sin x) / sin x" (str (simplify (/ (* 2 (sin x)) (sin x)))) "2")

;; a negation does not hide a base
(check "(- x) / x" (str (simplify (/ (- x) x))) "-1")
(check "(- (* 2 x)) / x" (str (simplify (/ (- (* 2 x)) x))) "-2")
(check "x / (- x)" (str (simplify (/ x (- x)))) "-1")
(check "(* (- x) (/ 1 x))" (str (simplify (* (- x) (/ 1 x)))) "-1")
(check "(- (x y)) / (x z)" (str (simplify (/ (- (* x y)) (* x z)))) "(/ (- y) z)")

;; nothing in common: unchanged
(check "x / y" (str (simplify (/ x y))) "(/ x y)")
(check "y (1/x)" (str (simplify (* y (/ 1 x)))) "(/ y x)")
(check "2 y (1/x) is left alone" (str (simplify (* 2 y (/ 1 x)))) "(* 2 y (/ 1 x))")
(check "(x+1)/(x+2)" (str (simplify (/ (+ x 1) (+ x 2)))) "(/ (+ 1 x) (+ 2 x))")

;; derivatives and limits use it
(check "the derivative of x^3 / x" (str (simplify (∂ (/ (expt x 3) x) x))) "(* 2 x)")
(check "limit of (2 x)(1/x) at infinity" (limit (* 2 x (/ 1 x)) x +inf.0) 2)
(check "limit of (i x)(1/x^2) at infinity" (limit (* +i x (/ 1 (* x x))) x +inf.0) 0)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1) (exit 0))
