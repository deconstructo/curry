;;; limit at infinity of expressions with complex constants (#733).

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))
(symbolic x y)
(define (str v) (let ((p (open-output-string))) (write v p) (get-output-string p)))
(define (unevaluated? v) (and (sym-expr? v) (let ((s (str v))) (and (>= (string-length s) 6) (string=? (substring s 0 6) "(limit")))))

;; an oscillating exponential has no limit: unevaluated, not complex NaN
(check "exp(i x) at infinity" (unevaluated? (limit (exp (* +i x)) x +inf.0)) #t)
(check "exp((2+i) x) at infinity" (unevaluated? (limit (exp (* 2+i x)) x +inf.0)) #t)
(check "exp(i x) keeps the question asked" (str (limit (exp (* +i x)) x +inf.0)) "(limit (exp (* 0+1i x)) x +inf.0)")
(check "exp(i x) at 0 is 1" (limit (exp (* +i x)) x 0) 1.0)

;; bounded times vanishing
(check "exp(i x) exp(-x) at infinity" (limit (* (exp (* +i x)) (exp (- x))) x +inf.0) 0)
(check "exp(i x) / x at infinity" (limit (* (exp (* +i x)) (/ 1 x)) x +inf.0) 0)
(check "exp(3 i x) exp(-x)" (limit (* (exp (* 3 +i x)) (exp (- x))) x +inf.0) 0)
(check "exp((2+i) x) exp(-x) is not bounded" (unevaluated? (limit (* (exp (* 2+i x)) (exp (- x))) x +inf.0)) #t)

;; a constant in a power: (c f)^n = c^n f^n
(check "(i x)^2" (limit (expt (* +i x) 2) x +inf.0) -inf.0)
(check "(2 x)^2" (limit (expt (* 2 x) 2) x +inf.0) +inf.0)
(check "(-3 x)^2" (limit (expt (* -3 x) 2) x +inf.0) +inf.0)
(check "(-x)^3 at infinity" (limit (expt (* -1 x) 3) x +inf.0) -inf.0)
(check "(i x)^3 has no limit" (unevaluated? (limit (expt (* +i x) 3) x +inf.0)) #t)
(check "(i x)^2 at 3 is -9" (limit (expt (* +i x) 2) x 3) -9)

;; a tiny constant: c^n underflows, the power is still infinite
(check "(1e-200 x)^2 at infinity" (limit (expt (* 1e-200 x) 2) x +inf.0) +inf.0)
(check "(1e-100 x)^4 at infinity" (limit (expt (* 1e-100 x) 4) x +inf.0) +inf.0)
(check "(1e-200 x)^64 at -infinity" (limit (expt (* 1e-200 x) 64) x -inf.0) +inf.0)
(check "(1/1000000 x)^64 at infinity" (limit (expt (* 1/1000000 x) 64) x +inf.0) +inf.0)

;; exp(i y) is bounded only when y is known to be real
(check "exp(i x y) / x with a symbolic y: not known bounded" (unevaluated? (limit (/ (exp (* +i x y)) x) x +inf.0)) #t)
(check "exp(i x y) exp(-x) with a symbolic y" (unevaluated? (limit (* (exp (* +i x y)) (exp (- x))) x +inf.0)) #t)
(check "exp(i x sin(y))/x" (unevaluated? (limit (/ (exp (* +i x (sin y))) x) x +inf.0)) #t)
(check "exp(i x^2) exp(-x) is bounded times vanishing" (limit (* (exp (* +i x x)) (exp (- x))) x +inf.0) 0)
(check "exp(i sin x) / x" (limit (* (exp (* +i (sin x))) (/ 1 x)) x +inf.0) 0)
(check "exp(2 i x + i) exp(-x)" (limit (* (exp (+ (* 2 +i x) +i)) (exp (- x))) x +inf.0) 0)

;; no complex NaN or infinity as a result
(check "sqrt(i x) at infinity" (unevaluated? (limit (sqrt (* +i x)) x +inf.0)) #t)
(check "(1+i) x at infinity" (unevaluated? (limit (* 1+i x) x +inf.0)) #t)

;; 1 / (1 / x^2) is x^2
(check "(/ 1 (/ 1 (expt x 2)))" (str (simplify (/ 1 (/ 1 (expt x 2))))) "(expt x 2)")
(check "i x / (1/(1/x^2)) at infinity" (limit (/ (* +i x) (/ 1 (/ 1 (* x x)))) x +inf.0) 0)
(check "a / (b / c)" (str (simplify (/ x (/ 2 y)))) "(/ (* x y) 2)")
(check "a / (b / 0) is not reduced to 0" (str (simplify (/ 1 (/ x 0)))) "(/ 1 (/ x 0))")

;; unchanged
(check "sin(x) e^-x" (limit (* (sin x) (exp (- x))) x +inf.0) 0)
(check "cos x has no limit" (unevaluated? (limit (cos x) x +inf.0)) #t)
(check "(x^2 + 1) / (2 x^2 - 3)" (limit (/ (+ (* x x) 1) (- (* 2 x x) 3)) x +inf.0) 1/2)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1) (exit 0))
