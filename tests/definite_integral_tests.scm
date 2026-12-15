;;; definite_integral_tests.scm -- (∫ expr var a b) with a singular integrand (#689)
;;;
;;; The definite integral used to be F(b) - F(a) with no check, which is wrong
;;; when the integrand has a pole in [a, b]: 1/x^2 over [-1, 1] gave -2 where
;;; the integral diverges. The integrand is now scanned for the points where it
;;; is undefined or unbounded; at those points the interval is split and the
;;; one-sided limits of F are used. A divergent integral is +inf.0 or -inf.0
;;; when the integrand keeps its sign, and an error when the two sides cancel
;;; (1/x over [-1, 1]; a principal value is not computed). An integrand with no
;;; closed-form antiderivative raises an error instead of printing a
;;; "∫ 1 d1 - ∫ 1 d-1" that is not an integral.
;;;
;;; Regular integrals are unchanged: the cases below that were right before
;;; (exact results, infinite bounds, complex and symbolic bounds, free symbols)
;;; are here to keep them so.

(symbolic x y)

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected)
             (newline)
             (set! fail (+ fail 1)))))
(define (near? a b) (and (real? a) (< (abs (- a b)) (* 1e-6 (+ 1 (abs b))))))
(define (check-near label got expected)
  (if (near? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected about ") (write expected)
             (newline)
             (set! fail (+ fail 1)))))
(define-syntax errors?
  (syntax-rules () ((_ e) (guard (c (#t #t)) e #f))))
(define (error-text thunk)
  (guard (c (#t (if (error-object? c) (error-object-message c) "")))
    (thunk) ""))
(define (contains? s sub)
  (let ((n (string-length s)) (m (string-length sub)))
    (let loop ((i 0))
      (cond ((> (+ i m) n) #f)
            ((string=? (substring s i (+ i m)) sub) #t)
            (else (loop (+ i 1)))))))
(define pi 3.141592653589793)
(define pi/2 1.5707963267948966)

;; --- a pole inside the interval: the integral diverges
(check "1/x^2 over [-1,1]"          (∫ (/ 1 (* x x)) x -1 1) +inf.0)
(check "1/(x-1)^2 over [0,2]"       (∫ (/ 1 (expt (- x 1) 2)) x 0 2) +inf.0)
(check "1/(x-1/7)^2 over [0,1]"     (∫ (/ 1 (expt (- x 1/7) 2)) x 0 1) +inf.0)
(check "1/(x-0.3)^2 over [0,1]"     (∫ (/ 1 (expt (- x 0.3) 2)) x 0 1) +inf.0)
(check "1/(x-pi)^2 over [0,4]"      (∫ (/ 1 (expt (- x pi) 2)) x 0 4) +inf.0)
(check "1/x^2 reversed"             (∫ (/ 1 (* x x)) x 1 -1) -inf.0)
(check "1/x^2 over [-inf,inf]"      (∫ (/ 1 (* x x)) x -inf.0 +inf.0) +inf.0)

;; --- the two sides cancel: an error, and the message says where
(check "1/x over [-1,1] raises"     (errors? (∫ (/ 1 x) x -1 1)) #t)
(check "1/x^3 over [-1,1] raises"   (errors? (∫ (expt x -3) x -1 1)) #t)
(check "tan over [0,pi] raises"     (errors? (∫ (tan x) x 0 pi)) #t)
(check "1/(x^2-1) over [0,2] raises" (errors? (∫ (/ 1 (- (* x x) 1)) x 0 2)) #t)
(check "1/((x-1)(x-2)) over [0,3] raises" (errors? (∫ (/ 1 (* (- x 1) (- x 2))) x 0 3)) #t)
(check "the message names the point"
       (contains? (error-text (lambda () (∫ (/ 1 x) x -1 1))) "near x = 0") #t)
(check "the message says no principal value"
       (contains? (error-text (lambda () (∫ (/ 1 x) x -1 1))) "principal value") #t)

;; --- a pole at an end of the interval
(check "1/x over [0,1] diverges"    (∫ (/ 1 x) x 0 1) +inf.0)
(check "1/x^2 over [0,1] diverges"  (∫ (/ 1 (* x x)) x 0 1) +inf.0)
(check "x^-1.01 over [0,1] diverges" (∫ (expt x -1.01) x 0 1) +inf.0)
(check "tan up to the double nearest pi/2 diverges" (∫ (tan x) x 0 pi/2) +inf.0)
(check-near "tan up to pi/4 is log 2 / 2" (∫ (tan x) x 0 0.7853981633974483) 0.34657359027997264)

;; --- an integrable singularity at an end: the integral exists
(check-near "log over [0,1]"        (∫ (log x) x 0 1) -1.0)
(check-near "x log x over [0,1]"    (∫ (* x (log x)) x 0 1) -0.25)
(check-near "x^2 log x over [0,1]"  (∫ (* x x (log x)) x 0 1) -1/9)
(check-near "x^-0.5 over [0,1]"     (∫ (expt x -0.5) x 0 1) 2.0)
(check-near "x^-1/2 over [0,1]"     (∫ (expt x -1/2) x 0 1) 2.0)
(check-near "x^-0.99 over [0,1] (slow)" (∫ (expt x -0.99) x 0 1) 100.0)
(check-near "log over [0,e]"        (∫ (log x) x 0 2.718281828459045) 0.0)

;; --- a singular point where F is continuous does not split the interval
(check "(x^2-1)/(x-1) over [0,2] is exact"   (∫ (/ (- (* x x) 1) (- x 1)) x 0 2) 4)
(check "(x^2-1)/(x-1) over [-3,5] is exact"  (∫ (/ (- (* x x) 1) (- x 1)) x -3 5) 16)
(check "(x^3-1)/(x-1) over [0,3] is exact"   (∫ (/ (- (expt x 3) 1) (- x 1)) x 0 3) 33/2)
(check-near "a narrow peak, 1/(1e-12+x^2) over [-1,1]"
            (∫ (/ 1 (+ 1e-12 (* x x))) x -1 1) 3141590.6535897935)
(check "log over [-1,1] has the imaginary part pi"
       (let ((v (∫ (log x) x -1 1))) (list (near? (real-part v) -2.0) (near? (imag-part v) pi)))
       '(#t #t))

;; --- infinite bounds
(check "1/x^2 over [1,inf]"         (∫ (/ 1 (* x x)) x 1 +inf.0) 1.0)
(check "1/x^2 over [-inf,-1]"       (∫ (/ 1 (* x x)) x -inf.0 -1) 1.0)
(check "1/x^2 over [0,inf] diverges" (∫ (/ 1 (* x x)) x 0 +inf.0) +inf.0)
(check "1/x over [1,inf] diverges"  (∫ (/ 1 x) x 1 +inf.0) +inf.0)
(check "exp(-x) over [0,inf]"       (∫ (exp (- x)) x 0 +inf.0) 1.0)
(check-near "1/(1+x^2) over the line" (∫ (/ 1 (+ 1 (* x x))) x -inf.0 +inf.0) pi)

;; --- regular integrals are unchanged, and exact stays exact
(check "x^2 over [0,3]"             (∫ (expt x 2) x 0 3) 9)
(check "x^2 over [0,2]"             (∫ (expt x 2) x 0 2) 8/3)
(check "x^2 reversed"               (∫ (expt x 2) x 3 0) -9)
(check "x over [0,2.5]"             (∫ x x 0 2.5) 3.125)
(check "1/x^2 over [2,5]"           (∫ (/ 1 (* x x)) x 2 5) 3/10)
(check "1/x^2 over [1/2,2]"         (∫ (/ 1 (* x x)) x 1/2 2) 3/2)
(check "1/(x-1)^2 over [2,3]"       (∫ (/ 1 (expt (- x 1) 2)) x 2 3) 1/2)
(check "x^10 over [0,10] (large at the end)" (∫ (expt x 10) x 0 10) 100000000000/11)
(check "x^20 over [0,100]"          (∫ (expt x 20) x 0 100) (/ (expt 100 21) 21))
(check "3x^2+2x+1 over [0,1000]"    (∫ (+ (* 3 (expt x 2)) (* 2 x) 1) x 0 1000) 1001001000)
(check "x^3 over [-10,10]"          (∫ (expt x 3) x -10 10) 0)
(check "x over [0,10^20]"           (∫ x x 0 (expt 10 20)) (/ (expt 10 40) 2))
(check "a constant"                 (∫ 5 x 0 3) 15)
(check-near "sin over [0,pi]"       (∫ (sin x) x 0 pi) 2.0)
(check-near "1/x over [1,e]"        (∫ (/ 1 x) x 1 2.718281828459045) 1.0)
(check-near "exp over [0,50]"       (∫ (exp x) x 0 50) (- (exp 50) 1))
(check-near "x^-2 over [1e-9,1] (huge, not singular)" (∫ (expt x -2) x 1e-9 1) 999999999.0)
(check-near "x^-2 over [0.001,1]"   (∫ (expt x -2) x 0.001 1) 999.0)
(check "1/(1+x^2) over [-1e6,1e6]"  (near? (∫ (/ 1 (+ 1 (* x x))) x -1000000 1000000) 3.1415906535897933) #t)

;; --- an empty interval is 0, whatever the integrand does there
(check "1/x over [0,0]"             (∫ (/ 1 x) x 0 0) 0)
(check "x^2 over [1,1]"             (∫ (expt x 2) x 1 1) 0)
(check "1/x over [0.0,0.0]"         (∫ (/ 1 x) x 0.0 0.0) 0.0)

;; --- bounds that are not real numbers, and free symbols, are as before
(check "complex bounds"             (∫ x x 0 (make-rectangular 0 1)) -1/2)
(check "a symbolic bound"           (sym->string (∫ (* x x) x y 2)) "8/3 - y^3/3")
(check "a free symbol"              (sym->string (∫ (* y x) x 0 1)) "y/2")

;; --- no closed-form antiderivative: an error, not a printed pseudo-integral
(check "abs raises"                 (errors? (∫ (abs x) x -1 1)) #t)
(check "2^x raises"                 (errors? (∫ (expt 2 x) x 0 10)) #t)
(check "1/cos^2 raises"             (errors? (∫ (/ 1 (expt (cos x) 2)) x 0 pi)) #t)
(check "the message points at quad"
       (contains? (error-text (lambda () (∫ (abs x) x -1 1))) "quad") #t)
(check "indefinite ∫ abs still returns the unevaluated integral"
       (sym->string (∫ (abs x) x)) "∫ |x| dx")

(display "definite_integral: ") (display pass) (display " passed, ")
(display fail) (display " failed") (newline)
(exit (if (= fail 0) 0 1))
