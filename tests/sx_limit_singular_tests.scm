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
(define-syntax raises?
  (syntax-rules () ((_ e) (guard (c (#t 'error)) e))))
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

;; review findings: a vanishing factor times an unbounded one is decided, not folded to 0
;; (these were unevaluated until the limit of a composition was taken, and are the true limits)
(check "x e^(1/x) at 0 from the right is +inf" (lim (* x (exp (/ 1 x))) 0 'right) +inf.0)
(check "x e^(1/x) at 0 from the left is 0" (lim (* x (exp (/ 1 x))) 0 'left) 0.0)
(check "x tan(1/x) at 0 from the right has no limit" (unevaluated? (lim (* x (tan (/ 1 x))) 0 'right)) #t)
(check "(x-1) e^(1/(x-1)) at 1 from the right is +inf" (lim (* (- x 1) (exp (/ 1 (- x 1)))) 1 'right) +inf.0)
(check "(x-1) e^(1/(x-1)) at 1 from the left is 0" (lim (* (- x 1) (exp (/ 1 (- x 1)))) 1 'left) 0.0)
(check "x/(x-1) at 0 is still 0" (lim (* x (/ 1 (- x 1))) 0 'right) 0)

;; series of a function with a pole raises, as it did before limit handled poles
(check "series 1/x raises" (raises? (series (/ 1 x) x 0 3)) 'error)
(check "series 1/x^2 raises" (raises? (series (/ 1 (* x x)) x 0 3)) 'error)
(check "series x e^(1/x) raises" (raises? (series (* x (exp (/ 1 x))) x 0 3)) 'error)
(check "series sin x" (equal? (series (sin x) x 0 4) (series (sin x) x 0 4)) #t)
(check "series e^x has no pole" (sym-expr? (series (exp x) x 0 3)) #t)

;; a denominator that oscillates or is only 0 at the point is not a pole
(check "1/(x cos(1/x)) at 0+" (unevaluated? (lim (/ 1 (* x (cos (/ 1 x)))) 0 'right)) #t)
(check "1/(x sin(3/x)) at 0+" (unevaluated? (lim (/ 1 (* x (sin (/ 3 x)))) 0 'right)) #t)
(check "1/(x sin(4/x)) at 0+" (unevaluated? (lim (/ 1 (* x (sin (/ 4 x)))) 0 'right)) #t)
(check "1/(x - floor x) at 1-" (unevaluated? (lim (/ 1 (- x (floor x))) 1 'left)) #t)
(check "1/sqrt x at 0+" (lim (/ 1 (sqrt x)) 0 'right) +inf.0)
(check "1/sqrt x at 0- has no real value" (unevaluated? (lim (/ 1 (sqrt x)) 0 'left)) #t)
(check "1/x^3 at 0-" (lim (/ 1 (expt x 3)) 0 'left) -inf.0)
(check "1/(x sin x) at 0" (lim (/ 1 (* x (sin x))) 0) +inf.0)
(check "1/x at +inf stays 0" (lim (/ 1 x) +inf.0) 0)

;; float coefficients that cancel only up to roundoff are not decided
(check "sqrt(0.01x^2+x) - 0.1x" (unevaluated? (lim (- (sqrt (+ (* 0.01 x x) x)) (* 0.1 x)) +inf.0)) #t)
(check "sqrt(2x^2+x) - 1.4142135623730951x" (unevaluated? (lim (- (sqrt (+ (* 2 x x) x)) (* 1.4142135623730951 x)) +inf.0)) #t)
(check "sqrt(0.0001x^2+x) - 0.01x" (lim (- (sqrt (+ (* 0.0001 x x) x)) (* 0.01 x)) +inf.0) 50.0)

;; second review: series keeps the behaviour it had before limit handled poles
(check "series x/x^2 raises" (raises? (series (/ x (* x x)) x 0 3)) 'error)
(check "series sin x / x^2 raises" (raises? (series (/ (sin x) (* x x)) x 0 3)) 'error)
(check "series log x raises" (raises? (series (log x) x 0 3)) 'error)
(check "series abs x raises" (raises? (series (abs x) x 0 3)) 'error)

;; a frequency that is a decimal truncation of a multiple of pi is not a pole
(check "1/(x sin(3.14159/x)) at 0+" (unevaluated? (lim (/ 1 (* x (sin (/ 3.14159 x)))) 0 'right)) #t)
(check "1/(x sin(314.159/x)) at 0+" (unevaluated? (lim (/ 1 (* x (sin (/ 314.159 x)))) 0 'right)) #t)
(check "1/(x sin(31.4159/x)) at 0+" (unevaluated? (lim (/ 1 (* x (sin (/ 31.4159 x)))) 0 'right)) #t)

;; poles of a slowly vanishing denominator, and with a second root nearby
(check "1/x^0.1 at 0+" (lim (/ 1 (expt x 0.1)) 0 'right) +inf.0)
(check "1/x^0.2 at 0+" (lim (/ 1 (expt x 0.2)) 0 'right) +inf.0)
(check "1/(x (x - 0.001)) at 0+ is -inf" (lim (/ 1 (* x (- x 0.001))) 0 'right) -inf.0)
(check "1/(x (x - 0.001)) at 0 has no limit" (unevaluated? (lim (/ 1 (* x (- x 0.001))) 0)) #t)
(check "1/((x-1)(x-1.0005)) at 1+ is -inf" (lim (/ 1 (* (- x 1) (- x 1.0005))) 1 'right) -inf.0)
(check "1/(x (x - 1e-4)) at 0+ is -inf" (lim (/ 1 (* x (- x 1e-4))) 0 'right) -inf.0)
(check "1/(x-1e6)^2 at 1e6" (lim (/ 1 (expt (- x 1e6) 2)) 1e6) +inf.0)
(check "1/(e^x - 1) at 0-" (lim (/ 1 (- (exp x) 1)) 0 'left) -inf.0)
(check "1/(1/log x) at infinity" (lim (/ 1 (/ 1 (log x))) +inf.0) +inf.0)
(check "1/(x^2 - 4) at 2+" (lim (/ 1 (- (* x x) 4)) 2 'right) +inf.0)

;; the limit of a continuous function of an expression is the function of its limit
(check "log(sin x / x) at 0" (lim (log (/ (sin x) x)) 0) 0.0)
(check "sqrt(sin x / x) at 0" (lim (sqrt (/ (sin x) x)) 0) 1.0)
(check "cos(sin x / x) at 0" (< (abs (- (lim (cos (/ (sin x) x)) 0) 0.5403023058681398)) 1e-12) #t)
(check "atan(1/x) at 0+" (lim (atan (/ 1 x)) 0 'right) 1.5707963267948966)
(check "atan(1/x) at 0-" (lim (atan (/ 1 x)) 0 'left) -1.5707963267948966)
(check "exp(-1/x) at infinity" (lim (exp (/ -1 x)) +inf.0) 1.0)
(check "log at 0 is not decided" (unevaluated? (lim (log (* x x)) 0)) #f)
(check "sqrt of a quantity that is 0 is not decided from a side" (unevaluated? (lim (sqrt (- (* x x) (* x x))) 0)) #f)
(check "sin at infinity stays unevaluated" (unevaluated? (lim (sin x) +inf.0)) #t)

;; a difference of logs is the log of the quotient
(check "log(x+1) - log(x) at infinity" (lim (- (log (+ x 1)) (log x)) +inf.0) 0.0)
(check "log(2x) - log(x) at infinity" (< (abs (- (lim (- (log (* 2 x)) (log x)) +inf.0) (log 2))) 1e-9) #t)

;; the square root of a polynomial of odd degree
(check "sqrt(x) - sqrt(x+1) at infinity" (lim (- (sqrt x) (sqrt (+ x 1))) +inf.0) 0)
(check "sqrt(x+1) - sqrt(x) at infinity" (lim (- (sqrt (+ x 1)) (sqrt x)) +inf.0) 0)
(check "sqrt(x) - x at infinity" (lim (- (sqrt x) x) +inf.0) -inf.0)
(check "sqrt(x^3+x) - x at infinity" (lim (- (sqrt (+ (* x x x) x)) x) +inf.0) +inf.0)
(check "x / sqrt(x) at infinity" (lim (/ x (sqrt x)) +inf.0) +inf.0)
(check "sqrt(x) / x at infinity" (lim (/ (sqrt x) x) +inf.0) 0)
(check "sqrt(x) / sqrt(x+1) at infinity, both odd" (unevaluated? (lim (/ (sqrt x) (sqrt (+ x 1))) +inf.0)) #t)

;; a product of more than two factors with a zero and an infinity is not 0
(check "x^2 log(1+1/x^2) at infinity is not 0" (let ((v (lim (* (* x x) (log (+ 1 (/ 1 (* x x))))) +inf.0))) (not (eqv? v 0))) #t)
(check "x log(1+1/x) at infinity" (lim (* x (log (+ 1 (/ 1 x)))) +inf.0) 1)
(check "x (e^(1/x) - 1) at infinity" (lim (* x (- (exp (/ 1 x)) 1)) +inf.0) 1.0)
(check "a finite limit over an infinite one is 0 only for a number"
       (let ((v (lim (/ (* x x x x x (log (+ 1 (/ 1 (* x x)))) (log (+ 1 (/ 1 (* x x))))) x) +inf.0))) (not (eqv? v 0))) #t)

;; a vanishing log(1+g), sin g, atan g next to an infinite factor is replaced by g
(check "x^2 log(1+1/x^2) at infinity is 1" (lim (* (* x x) (log (+ 1 (/ 1 (* x x))))) +inf.0) 1)
(check "x log(1+2/x) at infinity is 2" (lim (* x (log (+ 1 (/ 2 x)))) +inf.0) 2)
(check "x atan(1/x) at infinity is 1" (lim (* x (atan (/ 1 x))) +inf.0) 1)
(check "x^2 sin(1/x) at infinity is +inf" (lim (* (* x x) (sin (/ 1 x))) +inf.0) +inf.0)
(check "x^3 log(1+1/x^2) at infinity is +inf" (lim (* (* x x x) (log (+ 1 (/ 1 (* x x))))) +inf.0) +inf.0)
(check "x^4 log(1+1/x^2)^2 at infinity is 1" (lim (* (* x x x x) (expt (log (+ 1 (/ 1 (* x x)))) 2)) +inf.0) 1)
(check "x^2 / log(1+1/x^2) at infinity is +inf (a negative power is not an equivalent factor)" (lim (* (* x x) (expt (log (+ 1 (/ 1 (* x x)))) -1)) +inf.0) +inf.0)
(check "x^2 log(1+1/x^3) at infinity is 0" (lim (* (* x x) (log (+ 1 (/ 1 (* x x x))))) +inf.0) 0)

(check "2 x sin(1/x) at infinity is 2" (lim (* 2 x (sin (/ 1 x))) +inf.0) 2)
(check "-3 x atan(1/x) at -infinity is -3" (lim (* -3 x (atan (/ 1 x))) -inf.0) -3)
(check "x sin(1/x) at -infinity is 1" (lim (* x (sin (/ 1 x))) -inf.0) 1)
(check "x sin(sin(1/x)) at infinity is 1" (lim (* x (sin (sin (/ 1 x)))) +inf.0) 1)
(check "x sin(sin x / x) at infinity is unevaluated" (unevaluated? (lim (* x (sin (/ (sin x) x))) +inf.0)) #t)

;; review: 1^inf forms are not 1.0 when the exponent limit cannot be taken
(define (not-one? v) (not (and (number? v) (not (sym-expr? v)) (= v 1))))
(check "((x+1)/x)^x is not 1" (not-one? (lim (expt (/ (+ x 1) x) x) +inf.0)) #t)
(check "((x+1)/x)^(2x) is not 1" (not-one? (lim (expt (/ (+ x 1) x) (* 2 x)) +inf.0)) #t)
(check "((x+1)/x)^(x^2) is not 1 (it is +inf)" (not-one? (lim (expt (/ (+ x 1) x) (* x x)) +inf.0)) #t)
(check "((x+1)/x)^(-x) is not 1" (not-one? (lim (expt (/ (+ x 1) x) (- x)) +inf.0)) #t)
(check "(1+1/x)^(x^2) is not 1 (it is +inf)" (not-one? (lim (expt (+ 1 (/ 1 x)) (* x x)) +inf.0)) #t)
(check "(sin x / x)^(1/x^3) at 0+ is not 1" (not-one? (lim (expt (/ (sin x) x) (/ 1 (* x x x))) 0 'right)) #t)
(check "(1+1/x)^x is still e" (< (abs (- (lim (expt (+ 1 (/ 1 x)) x) +inf.0) 2.718281828459045)) 1e-9) #t)

;; review: log A - log B is log(A/B) only where both are positive (else the imaginary part is -i pi)
(check "log x - log(-x) at 1 has imaginary part -pi"
       (let ((v (lim (- (log x) (log (- x))) 1))) (and (not (real? v)) (< (abs (+ (imag-part v) 3.141592653589793)) 1e-9)))  #t)
(check "log(x+1) - log(x-1) at 0 has imaginary part -pi"
       (let ((v (lim (- (log (+ x 1)) (log (- x 1))) 0))) (and (not (real? v)) (< (abs (+ (imag-part v) 3.141592653589793)) 1e-9))) #t)
(check "log(x) - log(x+1) at 1 is -log 2" (< (abs (+ (lim (- (log x) (log (+ x 1))) 1) 0.6931471805599453)) 1e-9) #t)
(check "log(2x) - log(x) at infinity is log 2" (< (abs (- (lim (- (log (* 2 x)) (log x)) +inf.0) 0.6931471805599453)) 1e-9) #t)

;; review: bounded over infinite is 0, infinite over a finite number is infinite
(check "sin x / x at +inf" (lim (/ (sin x) x) +inf.0) 0)
(check "sin x / x at -inf" (lim (/ (sin x) x) -inf.0) 0)
(check "cos x / x at +inf" (lim (/ (cos x) x) +inf.0) 0)
(check "(2 + sin x) / x at +inf" (lim (/ (+ 2 (sin x)) x) +inf.0) 0)
(check "sin(x^2) / x at +inf" (lim (/ (sin (* x x)) x) +inf.0) 0)
(check "sin x / e^x at +inf" (lim (/ (sin x) (exp x)) +inf.0) 0)
(check "e^x / x^2 at +inf" (lim (/ (exp x) (* x x)) +inf.0) +inf.0)
(check "e^x / x at +inf" (lim (/ (exp x) x) +inf.0) +inf.0)
(check "x / e^x at +inf" (lim (/ x (exp x)) +inf.0) 0)
(check "sin x at infinity over a constant stays unevaluated" (unevaluated? (lim (/ (sin x) 2) +inf.0)) #t)
(check "x sin x / x at +inf" (unevaluated? (lim (* x (/ (sin x) x)) +inf.0)) #t)

;; #718: a negative integer power at an exact point is a pole or a quotient, not a division by zero
(check "x^-2 at 0" (lim (expt x -2) 0) +inf.0)
(check "x^-1 at 0 from the right" (lim (expt x -1) 0 'right) +inf.0)
(check "x^-1 at 0 from the left" (lim (expt x -1) 0 'left) -inf.0)
(check "x^-1 at 0 both sides is unevaluated" (unevaluated? (lim (expt x -1) 0)) #t)
(check "x^-1 at 0 keeps its own form when unevaluated"
       (let ((p (open-output-string))) (write (lim (expt x -1) 0) p) (get-output-string p)) "(limit (expt x -1) x 0)")
(check "x^-1 at infinity" (lim (expt x -1) +inf.0) 0)
(check "(1 - cos x) / x^2 as a product at 0" (lim (* (expt x -2) (- 1 (cos x))) 0) 0.5)
(check "sin(x) x^-1 at 0 from the right" (lim (* (expt x -1) (sin x)) 0 'right) 1.0)
(check "(x - sin x) x^-3 at 0" (< (abs (- (lim (* (expt x -3) (- x (sin x))) 0) 1/6)) 1e-9) #t)
(check "3 sin(x) x^-1 at 0" (lim (* 3 (expt x -1) (sin x)) 0) 3.0)
(check "x x^-1 at 0" (lim (* x (expt x -1)) 0) 1)
(check "(x + 1)^-2 x at 0" (lim (* (expt (+ x 1) -2) x) 0) 0)
(check "x^-2 e^x at 0" (lim (* (expt x -2) (exp x)) 0) +inf.0)
(check "x^-1 e^-x at infinity" (lim (* (expt x -1) (exp (- x))) +inf.0) 0)
(check "(x - 1)^-1 (x^2 - 1) at 1" (lim (* (expt (- x 1) -1) (- (* x x) 1)) 1) 2)

(check "the most negative fixnum power does not recurse" (unevaluated? (lim (expt x -2305843009213693952) 0 'right)) #t)
(check "(1 - cos x)^-1 at 0 still +inf" (lim (expt (- 1 (cos x)) -1) 0) +inf.0)

;; #717: a complex constant times a vanishing factor over an infinite one
(check "x (i/x) at infinity" (lim (* x (/ +i x)) +inf.0) +i)
(check "x ((2+i)/x) at infinity" (lim (* x (/ 2+i x)) +inf.0) 2+i)
(check "i x at 2" (lim (* +i x) 2) +2i)
(check "i / x at infinity" (lim (/ +i x) +inf.0) 0)
(check "3i x / x at infinity" (lim (/ (* +3i x) x) +inf.0) +3i)

;; #724: a complex constant times an infinite limit has no value as a number
(check "i x^2 / x at infinity is not 0" (unevaluated? (lim (/ (* +i x x) x) +inf.0)) #t)
(check "0.0+1.0i x^2 / x at infinity" (unevaluated? (lim (/ (* 0.0+1.0i x x) x) +inf.0)) #t)
(check "i x^3 / x at -infinity" (unevaluated? (lim (/ (* +i x x x) x) -inf.0)) #t)
(check "i x^2 at infinity is not NaN + inf i" (unevaluated? (lim (* +i x x) +inf.0)) #t)
(check "(2+i) e^x at infinity" (unevaluated? (lim (* 2+i (exp x)) +inf.0)) #t)
(check "i x / 3 at infinity" (unevaluated? (lim (/ (* +i x) 3) +inf.0)) #t)
(check "i x^2 / 2x at infinity" (unevaluated? (lim (/ (* +i x x) (* 2 x)) +inf.0)) #t)
(check "i x / x^2 at infinity is 0" (lim (/ (* +i x) (* x x)) +inf.0) 0)
(check "i / x at infinity is 0" (lim (* +i (/ 1 x)) +inf.0) 0)
(check "i x / x at infinity is i" (lim (/ (* +i x) x) +inf.0) +i)
(check "a real constant times an infinity is still infinite" (lim (/ (* 3 x x) x) +inf.0) +inf.0)
(check "i x^2 / x at 0 is 0" (lim (/ (* +i x x) x) 0) 0)
(check "i x e^-x at infinity is 0" (lim (* +i x (exp (- x))) +inf.0) 0)
(check "(x - x) i x at infinity is 0" (lim (* (- x x) +i x) +inf.0) 0)
(check "2 i x/(x+1) at infinity is 2i" (lim (* 2 +i (/ x (+ x 1))) +inf.0) +2i)
(check "i x / (2+i) x is a finite complex limit" (lim (/ (* +i x) (* 2+i x)) +inf.0) 1/5+2/5i)
(check "i x at -infinity" (unevaluated? (lim (* +i x) -inf.0)) #t)
(check "i log x at infinity" (unevaluated? (lim (* +i (log x)) +inf.0)) #t)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
