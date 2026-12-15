;;; quad: an infinite bound is mapped to a finite interval, and an integral that does
;;; not converge is an error and not a number (#691).

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))
(define (close? got want eps) (< (abs (- got want)) eps))
(define (check-close label got want eps) (check label (close? got want eps) #t))
(define (raises? thunk) (guard (e (#t #t)) (thunk) #f))
(define pi 3.141592653589793)

;; the values of the issue
(check-close "gaussian over the line" (quad (lambda (t) (exp (- (* t t)))) -inf.0 +inf.0) (sqrt pi) 1e-7)
(check-close "exp(-t) over [0, inf)" (quad (lambda (t) (exp (- t))) 0 +inf.0) 1.0 1e-7)
(check-close "1/(1+t^2) over the line" (quad (lambda (t) (/ 1 (+ 1 (* t t)))) -inf.0 +inf.0) pi 1e-7)
(check "1/t to infinity diverges" (raises? (lambda () (quad (lambda (t) (/ 1 t)) 1 +inf.0))) #t)
(check "1/t across the pole is refused" (raises? (lambda () (quad (lambda (t) (/ 1 t)) -1 1))) #t)

;; the other directions and shapes
(check-close "(-inf, 0]" (quad (lambda (t) (exp t)) -inf.0 0) 1.0 1e-7)
(check-close "(-inf, 2]" (quad (lambda (t) (exp t)) -inf.0 2) (exp 2) 1e-6)
(check-close "[3, inf) of t e^-t" (quad (lambda (t) (* t (exp (- t)))) 3 +inf.0) (* 4 (exp -3)) 1e-7)
(check-close "reversed infinite limits" (quad (lambda (t) (exp (- t))) +inf.0 0) -1.0 1e-7)
(check-close "reversed over the line" (quad (lambda (t) (exp (- (* t t)))) +inf.0 -inf.0) (- (sqrt pi)) 1e-7)
(check-close "1/t^2 to infinity" (quad (lambda (t) (/ 1 (* t t))) 1 +inf.0) 1.0 1e-7)
(check-close "1/t^1.5 to infinity" (quad (lambda (t) (expt t -1.5)) 1 +inf.0) 2.0 1e-6)
(check-close "e^-t / sqrt t from 0" (quad (lambda (t) (/ (exp (- t)) (sqrt t))) 0 +inf.0) (sqrt pi) 1e-6)
(check-close "sech over the line" (quad (lambda (t) (/ 1 (cosh t))) -inf.0 +inf.0) pi 1e-7)
(check-close "a tighter tolerance" (quad (lambda (t) (exp (- (* t t)))) -inf.0 +inf.0 1e-12) (sqrt pi) 1e-12)
(check "equal infinite bounds" (quad (lambda (t) t) +inf.0 +inf.0) 0.0)

;; divergence
(check "constant over [0, inf)" (raises? (lambda () (quad (lambda (t) 1) 0 +inf.0))) #t)
(check "1/sqrt(t) to infinity" (raises? (lambda () (quad (lambda (t) (/ 1 (sqrt t))) 1 +inf.0))) #t)
(check "1/t^2 across 0" (raises? (lambda () (quad (lambda (t) (/ 1 (* t t))) -1 1))) #t)
(check "1/t from 0" (raises? (lambda () (quad (lambda (t) (/ 1 t)) 0 1))) #t)

;; the rule cannot reach the tolerance: an error, and a larger tolerance accepts the answer
(check "sin(t)/t to infinity is refused" (raises? (lambda () (quad (lambda (t) (/ (sin t) t)) 1 +inf.0))) #t)
(check "1/sqrt|t| across 0 is refused at the default tolerance" (raises? (lambda () (quad (lambda (t) (/ 1 (sqrt (abs t)))) -1 1))) #t)
(check-close "1/sqrt|t| across 0 with tolerance 1e-4" (quad (lambda (t) (/ 1 (sqrt (abs t)))) -1 1 1e-4) 4.0 0.1)

;; the tolerance must be positive and finite
(check "tolerance 0" (raises? (lambda () (quad (lambda (t) (* t t)) 0 1 0))) #t)
(check "negative tolerance" (raises? (lambda () (quad (lambda (t) (* t t)) 0 1 -1e-8))) #t)
(check "NaN tolerance" (raises? (lambda () (quad (lambda (t) (* t t)) 0 1 +nan.0))) #t)
(check "infinite tolerance" (raises? (lambda () (quad (lambda (t) (* t t)) 0 1 +inf.0))) #t)

;; finite intervals are unchanged
(check-close "x^2 over [0, 3]" (quad (lambda (t) (* t t)) 0 3) 9.0 1e-12)   ; 9.0 or 9.000000000000002 by platform
(check-close "sin over [0, pi]" (quad sin 0 pi) 2.0 1e-12)
(check-close "reversed finite limits" (quad (lambda (t) (* t t)) 3 0) -9.0 1e-12)
(check-close "integrable endpoint singularity" (quad (lambda (t) (/ 1 (sqrt t))) 0 1) 2.0 1e-6)
(check-close "log over [0, 1]" (quad (lambda (t) (log t)) 0 1) -1.0 1e-6)
(check "equal finite bounds" (quad (lambda (t) t) 2 2) 0.0)
(check "a NaN integrand stays NaN" (nan? (quad (lambda (t) +nan.0) 0 1)) #t)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1) (exit 0))
