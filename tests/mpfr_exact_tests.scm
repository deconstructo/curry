;;; MPFR: expt with a non-integer exponent, log of a negative value, and the
;;; comparison with an exact number (#687).
;;;
;;; (expt (mpfr 2) 0.5) fell to libm's pow and returned a flonum; the imaginary
;;; part of (log (mpfr -1)) was a double; and = < > between an MPFR value and an
;;; exact rational rounded the rational to MPFR first, so (= (mpfr 1/3) 1/3) was
;;; #t (as #678 for a flonum).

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
(define sqrt2-200 "1.41421356237309504880168872420969807856967187537694807317668")

;; expt keeps the precision
(check "expt (mpfr 2) 0.5 is MPFR" (p200 (mpfr? (expt (mpfr 2) 0.5))) #t)
(check "expt (mpfr 2) 1/2 is MPFR" (p200 (mpfr? (expt (mpfr 2) 1/2))) #t)
(check "expt (mpfr 2) (mpfr 0.5) is MPFR" (p200 (mpfr? (expt (mpfr 2) (mpfr 0.5)))) #t)
(check "expt 2 (mpfr 0.5) is MPFR" (p200 (mpfr? (expt 2 (mpfr 0.5)))) #t)
(check "expt (mpfr 2) 1/3 is MPFR" (p200 (mpfr? (expt (mpfr 2) 1/3))) #t)
(check "expt (mpfr 2) 0.5 has 200 bits of sqrt 2"
       (p200 (= (expt (mpfr 2) 0.5) (sqrt (mpfr 2)))) #t)
(check "expt (mpfr 2) 0.5 is not the double" (p200 (= (expt (mpfr 2) 0.5) (sqrt 2.0))) #f)
(check "expt (mpfr 2) 1/3 cubed is 2" (p200 (< (abs (- (expt (expt (mpfr 2) 1/3) 3) 2)) (mpfr 1e-55))) #t)
(check "expt (mpfr 2) 100 unchanged" (p200 (= (expt (mpfr 2) 100) (expt 2 100))) #t)
(check "expt (mpfr -2) 3 unchanged" (p200 (= (expt (mpfr -2) 3) -8)) #t)
(check "expt (mpfr -2) (mpfr 3) is -8" (p200 (= (expt (mpfr -2) (mpfr 3)) -8)) #t)
(check "expt (mpfr 0) 0.5 is 0" (p200 (list (mpfr? (expt (mpfr 0) 0.5)) (zero? (expt (mpfr 0) 0.5)))) '(#t #t))

;; a negative base to a non-integer power is complex, in MPFR
(check "expt (mpfr -4) 0.5 is 2i with a zero real part"
       (p200 (let ((z (expt (mpfr -4) 0.5))) (list (real-part z) (mpfr? (imag-part z)) (= (imag-part z) 2)))) '(0.0 #t #t))
(check "expt (mpfr -4) 1/2" (p200 (let ((z (expt (mpfr -4) 1/2))) (list (real-part z) (= (imag-part z) 2)))) '(0.0 #t))
(check "expt (mpfr -4) 3/2 is -8i" (p200 (let ((z (expt (mpfr -4) 3/2))) (list (real-part z) (= (imag-part z) -8)))) '(0.0 #t))
(check "expt (mpfr -8) 1/3 has MPFR parts"
       (p200 (let ((z (expt (mpfr -8) 1/3))) (list (mpfr? (real-part z)) (mpfr? (imag-part z))
                                                    (< (abs (- (real-part z) 1)) (mpfr 1e-55)) (< (abs (- (imag-part z) (sqrt (mpfr 3)))) (mpfr 1e-55)))))
       '(#t #t #t #t))
(check "expt (mpfr -2) 2.5 matches the flonum value"
       (p200 (let ((z (expt (mpfr -2) 2.5)) (w (expt -2.0 2.5))) (and (close? (real-part z) (real-part w)) (close? (imag-part z) (imag-part w))))) #t)
(check "expt (mpfr -2) 1000.5 has a zero real part" (p200 (real-part (expt (mpfr -2) 1000.5))) 0.0)

;; log of a negative MPFR
(check "log (mpfr -1) has an MPFR pi imaginary part"
       (p200 (let ((z (log (mpfr -1)))) (list (mpfr? (imag-part z)) (= (imag-part z) (mpfr-pi))))) '(#t #t))
(check "log (mpfr -2) real part is log 2"
       (p200 (let ((z (log (mpfr -2)))) (list (= (real-part z) (log (mpfr 2))) (= (imag-part z) (mpfr-pi))))) '(#t #t))
(check "the precision follows the context"
       (list (with-precision 100 (mpfr-precision (imag-part (log (mpfr -1)))))
             (with-precision 300 (mpfr-precision (imag-part (log (mpfr -1))))))
       '(100 300))

;; comparison by the exact value
(check "= (mpfr 1/3) 1/3" (p200 (= (mpfr 1/3) 1/3)) #f)
(check "(mpfr 1/3) is above 1/3 at 200 bits" (p200 (list (< (mpfr 1/3) 1/3) (> (mpfr 1/3) 1/3))) '(#f #t))
(check "the other order" (p200 (list (= 1/3 (mpfr 1/3)) (< 1/3 (mpfr 1/3)) (> 1/3 (mpfr 1/3)))) '(#f #t #f))
(check "<= and >=" (p200 (list (<= (mpfr 1/3) 1/3) (>= (mpfr 1/3) 1/3))) '(#f #t))
(check "= (mpfr 0.5) 1/2" (p200 (= (mpfr 0.5) 1/2)) #t)
(check "= (mpfr 0.1) 1/10" (p200 (= (mpfr 0.1) 1/10)) #f)
(check "= (mpfr 1e30) 10^30" (p200 (= (mpfr 1e30) (expt 10 30))) #f)
(check "a bignum is not rounded to a low precision"
       (with-precision 53 (list (= (mpfr (expt 2 100)) (+ (expt 2 100) 1)) (< (mpfr (expt 2 100)) (+ (expt 2 100) 1)) (= (mpfr (expt 2 100)) (expt 2 100))))
       '(#f #t #t))
(check "a fixnum" (p200 (list (= (mpfr 3) 3) (< (mpfr 3) 4) (> (mpfr 3) 4))) '(#t #t #f))
(check "a flonum is compared exactly" (p200 (list (= (mpfr 0.1) 0.1) (= (mpfr 0.5) 0.5) (< (mpfr 0.1) 0.10000000000000002))) '(#t #t #t))
(check "NaN is unordered" (p200 (list (= (mpfr +nan.0) 1/3) (< (mpfr +nan.0) 1) (> 1/3 (mpfr +nan.0)) (= (mpfr +nan.0) (mpfr +nan.0)))) '(#f #f #f #f))
(check "infinity against a huge integer" (p200 (list (< (mpfr +inf.0) (expt 10 400)) (> (mpfr +inf.0) (expt 10 400)) (< (mpfr -inf.0) (- (expt 10 400))))) '(#f #t #t))
(check "min and max" (p200 (list (mpfr? (max (mpfr 1/3) 1/3)) (= (min 1 (mpfr 2)) 1))) '(#t #t))
(check "two MPFR values of different precision"
       (list (= (with-precision 53 (mpfr 0.5)) (with-precision 200 (mpfr 0.5))) (< (with-precision 53 (mpfr 1/3)) (with-precision 200 (mpfr 1/3))))
       '(#t #t))

;; an MPFR value holding an integer, as for a flonum (#680, #681)
(define-syntax raises?
  (syntax-rules () ((_ e) (guard (c (#t 'error)) e))))
(check "even? and odd? of an MPFR integer"
       (p200 (list (even? (mpfr 2)) (even? (mpfr 3)) (even? (mpfr 0)) (even? (mpfr -4)) (odd? (mpfr -3)) (odd? (mpfr 2))))
       '(#t #f #t #t #t #f))
(check "a huge MPFR integer is even" (p200 (even? (mpfr 1e300))) #t)
(check "parity of 2^200+1 at 300 bits" (with-precision 300 (list (even? (mpfr (+ (expt 2 200) 1))) (odd? (mpfr (+ (expt 2 200) 1))))) '(#f #t))
(check "even? of a non-integer, NaN and infinity raises"
       (p200 (list (raises? (even? (mpfr 2.5))) (raises? (odd? (mpfr +nan.0))) (raises? (even? (mpfr +inf.0))))) '(error error error))
(check "quotient, remainder, modulo of an MPFR integer"
       (p200 (list (quotient (mpfr 7) 2) (remainder (mpfr -7) 2) (modulo (mpfr -7) 2) (floor-quotient (mpfr -7) 2) (truncate-quotient (mpfr -7) 2))) 
       (p200 (list (mpfr 3) (mpfr -1) (mpfr 1) (mpfr -4) (mpfr -3))))
(check "the result is MPFR" (p200 (list (mpfr? (quotient (mpfr 7) 2)) (mpfr? (modulo 7 (mpfr 2))) (mpfr? (remainder (mpfr 7) 2.0)))) '(#t #t #t))
(check "floor/ and truncate/" (p200 (list (call-with-values (lambda () (floor/ (mpfr -7) 2)) list) (call-with-values (lambda () (truncate/ (mpfr -7) 2)) list)))
       (p200 (list (list (mpfr -4) (mpfr 1)) (list (mpfr -3) (mpfr -1)))))
(check "a large MPFR integer divides exactly" (p200 (= (quotient (mpfr (expt 2 300)) 3) (mpfr (quotient (expt 2 300) 3)))) #t)
(check "the sign of a zero remainder" (p200 (let ((r (remainder (mpfr -4) 2))) (< (/ 1 r) 0))) #t)
(check "modulo of a non-integer, an infinity, a zero divisor raises"
       (p200 (list (raises? (modulo (mpfr 7.5) 2)) (raises? (quotient (mpfr +inf.0) 2)) (raises? (modulo (mpfr 7) 0)))) '(error error error))
(check "numerator and denominator are MPFR" (p200 (list (mpfr? (numerator (mpfr 0.75))) (mpfr? (denominator (mpfr 0.75))))) '(#t #t))
(check "numerator and denominator of 0.75 and -0.75"
       (p200 (list (= (numerator (mpfr 0.75)) 3) (= (denominator (mpfr 0.75)) 4) (= (numerator (mpfr -0.75)) -3) (= (denominator (mpfr -0.75)) 4))) '(#t #t #t #t))
(check "an integer has denominator 1" (p200 (list (= (numerator (mpfr 6)) 6) (= (denominator (mpfr 6)) 1))) '(#t #t))
(check "numerator / denominator is the value" (p200 (let ((x (mpfr 1/3))) (= (/ (numerator x) (denominator x)) x))) #t)
(check "the numerator of -0 keeps its sign" (p200 (let ((n (numerator (mpfr -0.0)))) (list (zero? n) (< (/ 1 n) 0)))) '(#t #t))
;; the size of the value, not the working precision, decides (review): no guard on a large precision
(check "denominator of an integer at a large precision"
       (with-precision 2000000 (let ((d (denominator (mpfr 3))) (n (numerator (mpfr 3)))) (list (mpfr? d) (= d 1) (= n 3)))) '(#t #t #t))
(check "denominator of 1e-5 at a large precision" (with-precision 2000000 (mpfr? (denominator (mpfr 1e-5)))) #t)
(check "denominator of 2^-100000000 is 2^100000000"
       (with-precision 100 (let ((d (denominator (expt (mpfr 2) -100000000)))) (list (mpfr? d) (= d (expt (mpfr 2) 100000000))))) '(#t #t))
(check "numerator of 2^100000000 is itself"
       (with-precision 100 (let ((n (numerator (expt (mpfr 2) 100000000)))) (list (mpfr? n) (= n (expt (mpfr 2) 100000000))))) '(#t #t))
(check "3/32 at precision 2" (with-precision 2 (list (= (numerator (mpfr 3/32)) 3) (= (denominator (mpfr 3/32)) 32))) '(#t #t))
(check "numerator of infinity and NaN raises" (p200 (list (raises? (numerator (mpfr +inf.0))) (raises? (denominator (mpfr +nan.0))))) '(error error))

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
