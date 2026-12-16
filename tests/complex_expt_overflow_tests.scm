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

;; exp: the phase is an exact double, so its cosine and sine are exact; no NaN, and no zero
;; where the true part overflows (a tiny phase, the double nearest pi)
(check "exp, tiny phase: both parts overflow" (exp (make-rectangular 1000.0 1e-20)) +inf.0+inf.0i)
(check "exp, the double nearest pi: sin is 1.2e-16 > 0" (exp (make-rectangular 1000.0 3.141592653589793)) -inf.0+inf.0i)
(check "exp, a phase of 2^52 is not 0+0i" (nan-part? (exp (make-rectangular 1000.0 4503599627370496.0))) #f)
(check "exp, a phase of 1e20 is an infinity, not NaN" (nan-part? (exp (make-rectangular 1000.0 1e20))) #f)

;; a power: the phase is e times an argument, rounded: NaN where it is known to under 0.01 radian
(check "(1+i)^1e300: phase unknown" (nan-part? (expt 1+i 1e300)) #t)
(check "1.5+0.5i to 4503599627370497: phase unknown" (nan-part? (expt 1.5+0.5i 4503599627370497)) #t)
(check "1.5+0.5i to a huge exponent: phase unknown" (nan-part? (expt 1.5+0.5i 1152921504606846975)) #t)
(check "a flonum and an exact exponent agree on a tiny imaginary part"
       (equal? (expt 1.1+1e-19i 8000.0) (expt 1.1+1e-19i 8000)) #t)
(check "1.1+1e-19i to 8000: both parts overflow" (expt 1.1+1e-19i 8000) +inf.0+inf.0i)

;; a part that does not overflow although the magnitude does
(let ((z (expt -4.285171143377745e156-4.2851711433734606e156i 2)))
  (check "the real part is finite (3.67e301)" (< 3.6e301 (real-part z) 3.7e301) #t)
  (check "the imaginary part overflows" (imag-part z) +inf.0))

;; negative exponents: 1 / an infinity is 0, 1 / a tiny number is huge
(check "(1e200+1e200i)^-2 is 0 (a signed zero)" (let ((z (expt 1e200+1e200i -2))) (list (real-part z) (imag-part z))) '(0.0 -0.0))
(check "(1e-200+1e-200i)^-2 is -inf i" (expt 1e-200+1e-200i -2) 0.0-inf.0i)
(check "no NaN for (1e300+1e300i)^-3" (nan-part? (expt 1e300+1e300i -3)) #f)
(check "(1+i)^-2 stays exact" (expt 1+i -2) -1/2i)
(check "(2+i)^-3 stays exact" (expt 2+i -3) 2/125-11/125i)

;; results that do not overflow are unchanged
(check "(1+i)^2" (expt 1+i 2) +2i)
(check "(1+i)^10 exact" (expt 1+i 10) +32i)
(check "(1e100+1e100i)^3" (expt 1e100+1e100i 3.0) -2e300+2e300i)
(check "(1+i)^1000 stays exact" (exact? (real-part (expt 1+i 1000))) #t)
(check "exp(1+i)" (< (magnitude (- (exp 1+i) 1.4686939399158851+2.2873552871788423i)) 1e-12) #t)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1) (exit 0))
