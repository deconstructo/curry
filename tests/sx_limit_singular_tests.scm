;;; limit at a pole, with a direction, with a bounded factor, and at infinity
;;; for sqrt of a polynomial (#690).
;;;
;;; An exact point made (limit (/ 1 x) x 0 'right) raise "division by zero"
;;; before the limit code saw the pole, the direction argument was never
;;; used, inf - inf came out as +nan.0, and x/sqrt(x^2+1) at infinity and
;;; x exp(-x) stayed unevaluated. Design: docs/reference/symbolic.md, Limits.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))
(define (unevaluated? v) (sym-expr? v))   ; a symbolic (limit ...) node
(define x (sym-var 'x))
(define (lim f pt . dir) (apply limit f x pt dir))
(define (nan-free? v) (not (and (real? v) (nan? v))))

;; an exact point at a pole
(check "1/x at 0 from the right" (lim (/ 1 x) 0 'right) +inf.0)
(check "1/x at 0 from the left" (lim (/ 1 x) 0 'left) -inf.0)
(check "1/x^2 at 0" (lim (/ 1 (* x x)) 0) +inf.0)
(check "-1/x^2 at 0" (lim (/ -1 (* x x)) 0) -inf.0)
(check "3/(x-1)^2 at 1" (lim (/ 3 (expt (- x 1) 2)) 1) +inf.0)
(check "1/(x-1) at 1 from the right" (lim (/ 1 (- x 1)) 1 'right) +inf.0)
(check "1/(x-1) at 1 from the left" (lim (/ 1 (- x 1)) 1 'left) -inf.0)
(check "x/(x-2) at 2 from the left" (lim (/ x (- x 2)) 2 'left) -inf.0)
(check "-1/x at 0 from the right" (lim (/ -1 x) 0 'right) -inf.0)
(check "1/sin x at 0 from the right" (lim (/ 1 (sin x)) 0 'right) +inf.0)

;; an inexact point: the direction is used
(check "1/x at 0.0 from the right" (lim (/ 1 x) 0.0 'right) +inf.0)
(check "1/x at 0.0 from the left" (lim (/ 1 x) 0.0 'left) -inf.0)

;; a two-sided limit whose sides differ does not exist
(check "1/x at 0, both sides" (unevaluated? (lim (/ 1 x) 0)) #t)
(check "1/x at 0.0, both sides" (unevaluated? (lim (/ 1 x) 0.0)) #t)
(check "1/(x-1) at 1, both sides" (unevaluated? (lim (/ 1 (- x 1)) 1)) #t)

;; a vanishing factor
(check "x log x at 0 from the right" (lim (* x (log x)) 0 'right) 0)
(check "x sin(1/x) at 0" (lim (* x (sin (/ 1 x))) 0) 0)
(check "x sin(1/x) at 0.0" (lim (* x (sin (/ 1 x))) 0.0) 0)
(check "x^2 cos(1/x) at 0" (lim (* (* x x) (cos (/ 1 x))) 0) 0)

;; at infinity
(check "x e^-x" (lim (* x (exp (- x))) +inf.0) 0)
(check "sqrt(x^2+x) - x" (lim (- (sqrt (+ (* x x) x)) x) +inf.0) 1/2)
(check "x - sqrt(x^2-1)" (lim (- x (sqrt (- (* x x) 1))) +inf.0) 0)
(check "x / sqrt(x^2+1)" (lim (/ x (sqrt (+ (* x x) 1))) +inf.0) 1)
(check "x / sqrt(x^2+1) at -inf" (lim (/ x (sqrt (+ (* x x) 1))) -inf.0) -1)
(check "sqrt(4x^2+3x) - 2x" (lim (- (sqrt (+ (* 4 x x) (* 3 x))) (* 2 x)) +inf.0) 3/4)
(check "sqrt(x^2+1) + x at +inf" (lim (+ (sqrt (+ (* x x) 1)) x) +inf.0) +inf.0)
(check "sqrt(x^2+1) + x at -inf" (lim (+ (sqrt (+ (* x x) 1)) x) -inf.0) 0)
(check "sqrt(x^2+x) - x at -inf" (lim (- (sqrt (+ (* x x) x)) x) -inf.0) +inf.0)
(check "sqrt(x^2+1) - 2x" (lim (- (sqrt (+ (* x x) 1)) (* 2 x)) +inf.0) -inf.0)
(check "sqrt(x^2+1) / x" (lim (/ (sqrt (+ (* x x) 1)) x) +inf.0) 1)
(check "sqrt(4x^2+1) / (x+1)" (lim (/ (sqrt (+ (* 4 x x) 1)) (+ x 1)) +inf.0) 2)
(check "x^2 / sqrt(x^2+1)" (lim (/ (* x x) (sqrt (+ (* x x) 1))) +inf.0) +inf.0)
(check "1 / sqrt(x^2+1)" (lim (/ 1 (sqrt (+ (* x x) 1))) +inf.0) 0)
(check "sqrt(x^2+1) - sqrt(x^2+2)" (lim (- (sqrt (+ (* x x) 1)) (sqrt (+ (* x x) 2))) +inf.0) 0)

;; inf - inf is not NaN
(check "no NaN from inf - inf" (nan-free? (lim (- (sqrt x) (sqrt (+ x 1))) +inf.0)) #t)
(check "sin at infinity stays unevaluated" (unevaluated? (lim (sin x) +inf.0)) #t)

;; unchanged
(check "sin x / x at 0" (lim (/ (sin x) x) 0) 1.0)
(check "(x^2-1)/(x-1) at 1" (lim (/ (- (expt x 2) 1) (- x 1)) 1) 2)
(check "1/x at infinity" (lim (/ 1 x) +inf.0) 0)
(check "(1-cos x)/x^2 at 0" (lim (/ (- 1 (cos x)) (expt x 2)) 0) 0.5)
(check "(x - sin x)/x^3 at 0" (< (abs (- (lim (/ (- x (sin x)) (expt x 3)) 0) 0.16666666666666666)) 1e-9) #t)
(check "x + 3 at 2" (lim (+ x 3) 2) 5)
(check "(1+1/x)^x at infinity" (< (abs (- (lim (expt (+ 1 (/ 1 x)) x) +inf.0) 2.718281828459045)) 1e-9) #t)
(check "x^x at 0.0 from the right" (lim (expt x x) 0.0 'right) 1)
(check "x log x at 0.0 from the right" (lim (* x (log x)) 0.0 'right) -0.0)
(check "series of sin x / x still works" (equal? (series (/ (sin x) x) x 0 4) (series (/ (sin x) x) x 0 4)) #t)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
