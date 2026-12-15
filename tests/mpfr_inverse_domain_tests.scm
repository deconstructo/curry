;;; asin, acos, acosh and atanh of an MPFR value outside the real domain (#715).
;;;
;;; MPFR answers NaN there; R7RS 6.2.6 defines a complex value. They are the
;;; principal values of #679/#701 (the same cut convention), with MPFR parts at the
;;; working precision and an exactly zero real part where there is one.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))
(define-syntax p200 (syntax-rules () ((_ e ...) (with-precision 200 e ...))))
(define (close? a b) (< (abs (- a b)) 1e-12))
(define (same-as-flonum? z w) (and (close? (real-part z) (real-part w)) (close? (imag-part z) (imag-part w))))
(define tiny (mpfr 1e-55))
(define (near-mpfr? a b) (< (abs (- a b)) tiny))

;; the examples of the issue, equal to the flonum values
(check "asin 2" (p200 (same-as-flonum? (asin (mpfr 2)) (asin 2.0))) #t)
(check "asin -2" (p200 (same-as-flonum? (asin (mpfr -2)) (asin -2.0))) #t)
(check "acos 2" (p200 (same-as-flonum? (acos (mpfr 2)) (acos 2.0))) #t)
(check "acos -2" (p200 (same-as-flonum? (acos (mpfr -2)) (acos -2.0))) #t)
(check "acosh 0.5" (p200 (same-as-flonum? (acosh (mpfr 0.5)) (acosh 0.5))) #t)
(check "acosh -2" (p200 (same-as-flonum? (acosh (mpfr -2)) (acosh -2.0))) #t)
(check "acosh -0.5" (p200 (same-as-flonum? (acosh (mpfr -0.5)) (acosh -0.5))) #t)
(check "atanh 2" (p200 (same-as-flonum? (atanh (mpfr 2)) (atanh 2.0))) #t)
(check "atanh -2" (p200 (same-as-flonum? (atanh (mpfr -2)) (atanh -2.0))) #t)

;; the parts are MPFR values at the working precision
(check "asin 2 has MPFR parts" (p200 (let ((z (asin (mpfr 2)))) (list (mpfr? (real-part z)) (mpfr? (imag-part z))))) '(#t #t))
(check "the real part of asin 2 is pi/2 to 200 bits" (p200 (= (real-part (asin (mpfr 2))) (/ (mpfr-pi) 2))) #t)
(check "the imaginary part of asin 2 is -acosh 2 to 200 bits" (p200 (= (imag-part (asin (mpfr 2))) (- (acosh (mpfr 2))))) #t)
(check "the real part of acos -2 is pi" (p200 (= (real-part (acos (mpfr -2))) (mpfr-pi))) #t)
(check "the imaginary part of acosh -2 is pi" (p200 (= (imag-part (acosh (mpfr -2))) (mpfr-pi))) #t)
(check "atanh 2 imaginary part is pi/2" (p200 (= (imag-part (atanh (mpfr 2))) (/ (mpfr-pi) 2))) #t)
(check "atanh 2 real part is (log 3)/2" (p200 (= (real-part (atanh (mpfr 2))) (/ (log (mpfr 3)) 2))) #t)
(check "the precision follows the context"
       (list (with-precision 100 (mpfr-precision (imag-part (asin (mpfr 2)))))
             (with-precision 300 (mpfr-precision (imag-part (asin (mpfr 2))))))
       '(100 300))

;; exactly zero parts
(check "acos 2 has real part exactly 0.0" (p200 (real-part (acos (mpfr 2)))) 0.0)
(check "acosh 0.5 has real part exactly 0.0" (p200 (real-part (acosh (mpfr 0.5)))) 0.0)
(check "acosh -0.5 has real part exactly 0.0" (p200 (real-part (acosh (mpfr -0.5)))) 0.0)

;; the edges of the domain
(check "acosh -1 is i pi" (p200 (let ((z (acosh (mpfr -1)))) (list (real-part z) (= (imag-part z) (mpfr-pi))))) '(0.0 #t))
(check "acosh 1 is 0" (p200 (zero? (acosh (mpfr 1)))) #t)
(check "asin 1 is pi/2, real" (p200 (list (real? (asin (mpfr 1))) (= (asin (mpfr 1)) (/ (mpfr-pi) 2)))) '(#t #t))
(check "atanh 1 and -1 are infinite" (p200 (list (infinite? (atanh (mpfr 1))) (infinite? (atanh (mpfr -1))))) '(#t #t))

;; inside the domain: unchanged, real
(check "asin 0.5 is real" (p200 (list (real? (asin (mpfr 0.5))) (mpfr? (asin (mpfr 0.5))))) '(#t #t))
(check "acos 0.5 is real" (p200 (real? (acos (mpfr 0.5)))) #t)
(check "acosh 2 is real" (p200 (real? (acosh (mpfr 2)))) #t)
(check "atanh 0.5 is real" (p200 (real? (atanh (mpfr 0.5)))) #t)

;; NaN and infinity stay as they were
(check "NaN" (p200 (list (nan? (asin (mpfr +nan.0))) (nan? (acosh (mpfr +nan.0))))) '(#t #t))
(check "an infinity is not turned into a complex number" (p200 (real? (acosh (mpfr +inf.0)))) #t)

;; huge MPFR arguments: no overflow
(check "asin of a huge MPFR value" (p200 (let ((z (asin (mpfr 1e300)))) (list (= (real-part z) (/ (mpfr-pi) 2)) (> (- (imag-part z)) 690))))  '(#t #t))

;; round trips, to double precision (complex sin, cos, cosh, tanh are in doubles)
(define (near? z w) (and (< (abs (- (real-part z) w)) 1e-12) (< (abs (imag-part z)) 1e-12)))
(check "sin (asin 2)" (p200 (near? (sin (asin (mpfr 2))) 2)) #t)
(check "sin (asin -3)" (p200 (near? (sin (asin (mpfr -3))) -3)) #t)
(check "cos (acos 2)" (p200 (near? (cos (acos (mpfr 2))) 2)) #t)
(check "cosh (acosh -2)" (p200 (near? (cosh (acosh (mpfr -2))) -2)) #t)
(check "cosh (acosh 0.5)" (p200 (near? (cosh (acosh (mpfr 0.5))) 0.5)) #t)
(check "tanh (atanh 2)" (p200 (near? (tanh (atanh (mpfr 2))) 2)) #t)
(check "asin 2 + acos 2 = pi/2" (p200 (near? (+ (asin (mpfr 2)) (acos (mpfr 2))) 1.5707963267948966)) #t)

;; review: the real part of atanh x for a large |x| is atanh(1/x), with no cancellation
(define (rel a b) (/ (abs (- a b)) (abs b)))
(check "atanh 1e30 real part is 1/x to 200 bits" (p200 (< (rel (real-part (atanh (mpfr 1e30))) (/ (mpfr 1) (mpfr 1e30))) (mpfr 1e-50))) #t)
(check "atanh 1e60 real part" (p200 (< (rel (real-part (atanh (mpfr 1e60))) (mpfr 1e-60)) (mpfr 1e-12))) #t)
(check "atanh 1e300 real part is not 0" (p200 (let ((r (real-part (atanh (mpfr 1e300))))) (list (zero? r) (< (rel r (mpfr 1e-300)) (mpfr 1e-12))))) '(#f #t))
(check "atanh -1e300 real part" (p200 (let ((r (real-part (atanh (mpfr -1e300))))) (list (< r 0) (< (rel (- r) (mpfr 1e-300)) (mpfr 1e-12))))) '(#t #t))
(check "atanh is odd in its real part" (p200 (= (real-part (atanh (mpfr 1e10))) (- (real-part (atanh (mpfr -1e10)))))) #t)
(check "the flonum atanh 1e10 real part is 1e-10" (real-part (atanh 1e10)) 1e-10)
(check "the flonum atanh -1e10 real part is -1e-10" (real-part (atanh -1e10)) -1e-10)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
