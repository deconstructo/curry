;;; expt, asin, acos, acosh and atanh of a real argument outside the real
;;; domain return the complex value instead of +nan.0 (#679, R7RS 6.2.6).
;;;
;;; libm answers NaN there. The values are the principal values of the R7RS
;;; formulas: asin x = -i ln(ix + sqrt(1-x^2)), acos x = pi/2 - asin x,
;;; atanh x = (1/2) ln((1+x)/(1-x)), expt b e = exp(e log b). So (asin 2) is
;;; pi/2 - 1.3169...i, below the real axis, as the formula gives it.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))
(define (close? a b) (< (abs (- a b)) 1e-12))
(define (cclose label got re im)
  (check label (and (not (real? got)) (close? (real-part got) re) (close? (imag-part got) im)) #t))
(define pi 3.141592653589793)
(define pi/2 1.5707963267948966)
(define acosh2 1.3169578969248166)       ; ln(2 + sqrt 3)

;; the examples of the issue
(cclose "expt -1 0.5" (expt -1 0.5) 0.0 1.0)
(cclose "expt -4 1/2" (expt -4 1/2) 0.0 2.0)
(cclose "expt -8.0 1/3" (expt -8.0 1/3) 1.0 1.7320508075688772)
(cclose "expt -27 1/3" (expt -27 1/3) 1.5 2.598076211353316)
(cclose "asin 2" (asin 2) pi/2 (- acosh2))
(cclose "asin -2" (asin -2) (- pi/2) acosh2)
(cclose "acos 2" (acos 2) 0.0 acosh2)
(cclose "acos -2" (acos -2) pi (- acosh2))
(cclose "acosh 0.5" (acosh 0.5) 0.0 1.0471975511965976)
(cclose "acosh -2" (acosh -2) acosh2 pi)
(cclose "atanh 2" (atanh 2) 0.5493061443340548 pi/2)
(cclose "atanh -2" (atanh -2) -0.5493061443340548 pi/2)

;; exact zero parts, and the square root keeps its exact form
(check "acos 2 has real part 0.0" (real-part (acos 2)) 0.0)
(check "acosh 0.5 has real part 0.0" (real-part (acosh 0.5)) 0.0)
(check "expt -4 1/2 is sqrt" (expt -4 1/2) (sqrt -4))
(check "acosh -1 is pi i" (acosh -1) (make-rectangular 0.0 pi))
(cclose "acosh -0.5" (acosh -0.5) 0.0 2.0943951023931957)

;; a half-integer exponent has an exactly zero real part, however large
(check "expt -4 0.5" (expt -4 0.5) (make-rectangular 0.0 2.0))
(check "expt -9 3/2" (expt -9 3/2) (make-rectangular 0.0 -27.0))
(check "expt -4.0 1.5" (expt -4.0 1.5) (make-rectangular 0.0 -8.0))
(check "expt -1 0.5" (expt -1 0.5) (make-rectangular 0.0 1.0))
(check "expt -2 1000.5 has no real part" (real-part (expt -2 1000.5)) 0.0)
(check "expt -2 1000.5 is 2^1000.5 i" (< (abs (- (/ (imag-part (expt -2 1000.5)) (expt 2.0 1000.5)) 1.0)) 1e-12) #t)

;; the negative base: |b|^e (cos pi e + i sin pi e)
(cclose "expt -2.5 2.5" (expt -2.5 2.5) 0.0 9.882117688026186)
(cclose "expt -1 1.5" (expt -1 1.5) 0.0 -1.0)
(cclose "expt -2 -0.5" (expt -2 -0.5) 0.0 -0.7071067811865476)

;; unchanged: real results inside the real domain, integer powers, NaN, infinity
(check "asin 0.5" (< (abs (- (asin 0.5) 0.5235987755982988)) 1e-15) #t)
(check "asin 1" (asin 1) pi/2)
(check "acos 1" (acos 1) 0.0)
(check "acosh 1" (acosh 1) 0.0)
(check "acosh 2" (< (abs (- (acosh 2) acosh2)) 1e-15) #t)
(check "atanh 0.5" (real? (atanh 0.5)) #t)
(check "atanh 1" (atanh 1.0) +inf.0)
(check "expt -2.0 2.0" (expt -2.0 2.0) 4.0)
(check "expt -2 2.0" (expt -2 2.0) 4.0)
(check "expt -2 3" (expt -2 3) -8)
(check "expt 2 0.5" (expt 2 0.5) 1.4142135623730951)
(check "expt 4 1/2" (expt 4 1/2) 2.0)
(check "expt 0 0.5" (expt 0 0.5) 0.0)
(check "NaN stays NaN" (list (nan? (asin +nan.0)) (nan? (acosh +nan.0)) (nan? (expt +nan.0 0.5))) '(#t #t #t))
(check "an infinite argument stays NaN" (nan? (asin +inf.0)) #t)
(check "a negative base to an infinite power" (expt -2.0 +inf.0) +inf.0)

;; large arguments do not overflow
(check "acosh 1e300" (< (abs (- (acosh 1e300) 691.4686750787736)) 1e-9) #t)
(cclose "asin 1e300" (asin 1e300) pi/2 -691.4686750787736)

;; the results are consistent with each other
(check "asin 2 + acos 2 = pi/2" (let ((s (+ (asin 2) (acos 2)))) (and (close? (real-part s) pi/2) (close? (imag-part s) 0.0))) #t)
(check "sin (asin 2) = 2" (let ((z (sin (asin 2)))) (and (close? (real-part z) 2.0) (close? (imag-part z) 0.0))) #t)
(check "cosh (acosh -2) = -2" (let ((z (cosh (acosh -2)))) (and (close? (real-part z) -2.0) (close? (imag-part z) 0.0))) #t)
(check "tanh (atanh 2) = 2" (let ((z (tanh (atanh 2)))) (and (close? (real-part z) 2.0) (close? (imag-part z) 0.0))) #t)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
