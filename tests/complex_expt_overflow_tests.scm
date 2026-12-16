;;; A complex power whose magnitude overflows: an infinity with the sign of the phase's cosine
;;; and sine, or 0 where it is 0, not inf - inf = NaN; all NaN where the phase is not known (#721).

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))
(define (nan-part? z) (or (nan? (real-part z)) (nan? (imag-part z))))

;; (a + a i)^2 = 2 a^2 i: the real part is 0 exactly
(check "(1e200+1e200i)^2 flonum exponent" (expt 1e200+1e200i 2.0) 0.0+inf.0i)
(check "(1e200+1e200i)^2 exact exponent" (expt 1e200+1e200i 2) 0.0+inf.0i)
(check "(-1e200+1e200i)^2 is -inf i" (expt -1e200+1e200i 2) 0.0-inf.0i)
(check "(1e200+1e200i)^4 = -4 a^4" (expt 1e200+1e200i 4) -inf.0+0.0i)

;; (1+i)^1e10 = 2^(5e9) e^(i 2.5e9 pi): positive real
(check "(1+i)^1e10" (expt 1+i 1e10) +inf.0+0.0i)

;; no NaN where the phase is known
(check "12345+6789i to the 1024th: infinite, no NaN" (nan-part? (expt 12345+6789i 1024.0)) #f)
(check "an infinite magnitude" (< 1e308 (abs (real-part (expt 12345+6789i 1024.0)))) #t)
(check "exp of an overflowing real part" (exp (make-rectangular 1000.0 1.0)) +inf.0+inf.0i)
(check "exp, cosine of the phase negative" (exp (make-rectangular 1000.0 3.0)) -inf.0+inf.0i)

;; a phase beyond 2^52 radians is not known to a double: all NaN
(check "exp with a phase of 1e20" (nan-part? (exp (make-rectangular 1000.0 1e20))) #t)
(check "(1+i)^1e300" (nan-part? (expt 1+i 1e300)) #t)

;; results that do not overflow are unchanged
(check "(1+i)^2" (expt 1+i 2) +2i)
(check "(1+i)^10 exact" (expt 1+i 10) +32i)
(check "(1e100+1e100i)^3" (expt 1e100+1e100i 3.0) -2e300+2e300i)
(check "(1+i)^1000 stays exact" (exact? (real-part (expt 1+i 1000))) #t)
(check "exp(1+i)" (< (magnitude (- (exp 1+i) 1.4686939399158851+2.2873552871788423i)) 1e-12) #t)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1) (exit 0))
