;;; asin, acos, acosh and atanh of a number with a part beyond the range of a
;;; double (#708).
;;;
;;; The parts of a complex number can be bignums or rationals, and num_to_double
;;; of one above about 1e308 is an infinity, so the libm functions gave
;;; (asin (make-rectangular (expt 10 400) 1)) = 1.5708+inf.0i and the real
;;; functions gave +nan.0. For |z| above 1e308 the large-argument forms are
;;; exact to double precision: ln(2|z|) and arg z come from the parts scaled by
;;; a common power of 2. A surreal part raised no error and lost its
;;; infinitesimal; it raises now.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))
(define-syntax raises?
  (syntax-rules () ((_ e) (guard (c (#t 'error)) e))))
(define (close? a b) (< (abs (- a b)) 1e-9))
(define (cclose label got re im)
  (check label (and (not (real? got)) (close? (real-part got) re) (close? (imag-part got) im)) #t))
(define pi 3.141592653589793)
(define pi/2 1.5707963267948966)
(define big (expt 10 400))
(define L400 (+ (log 2.0) (* 400 (log 10.0))))   ; ln(2 * 10^400)

;; the examples of the issue
(cclose "asin 10^400+i" (asin (make-rectangular big 1)) pi/2 L400)
(cclose "acos 10^400+i" (acos (make-rectangular big 1)) 0.0 (- L400))
(cclose "acosh 10^400+i" (acosh (make-rectangular big 1)) L400 0.0)
(cclose "atanh 10^400+i" (atanh (make-rectangular big 1)) 0.0 pi/2)

;; every quadrant: asin (conj z) = conj (asin z), asin (-z) = - asin z
(cclose "asin 10^400-i" (asin (make-rectangular big -1)) pi/2 (- L400))
(cclose "asin -10^400+i" (asin (make-rectangular (- big) 1)) (- pi/2) L400)
(cclose "asin -10^400-i" (asin (make-rectangular (- big) -1)) (- pi/2) (- L400))
(cclose "asin 1+10^400 i" (asin (make-rectangular 1 big)) 0.0 L400)
(cclose "asin 1-10^400 i" (asin (make-rectangular 1 (- big))) 0.0 (- L400))
(cclose "asin -1+10^400 i" (asin (make-rectangular -1 big)) 0.0 L400)
(cclose "acos 10^400-i" (acos (make-rectangular big -1)) 0.0 L400)
(cclose "acos -10^400+i" (acos (make-rectangular (- big) 1)) pi (- L400))
(cclose "acosh -10^400+i" (acosh (make-rectangular (- big) 1)) L400 pi)
(cclose "acosh -10^400-i" (acosh (make-rectangular (- big) -1)) L400 (- pi))
(cclose "acosh 1+10^400 i" (acosh (make-rectangular 1 big)) L400 pi/2)
(cclose "acosh 1-10^400 i" (acosh (make-rectangular 1 (- big))) L400 (- pi/2))
(cclose "atanh 10^400-i" (atanh (make-rectangular big -1)) 0.0 (- pi/2))
(cclose "atanh 1+10^400 i" (atanh (make-rectangular 1 big)) 0.0 pi/2)
(cclose "both parts beyond a double" (asin (make-rectangular big big)) (- pi/2 0.7853981633974483) (+ L400 (* 0.5 (log 2.0))))

;; a real argument beyond a double (it was +nan.0)
(cclose "asin 10^400" (asin big) pi/2 (- L400))
(cclose "asin -10^400" (asin (- big)) (- pi/2) L400)
(cclose "acos 10^400" (acos big) 0.0 L400)
(cclose "acos -10^400" (acos (- big)) pi (- L400))
(check "acosh 10^400 is a real" (list (real? (acosh big)) (close? (acosh big) L400)) '(#t #t))
(cclose "acosh -10^400" (acosh (- big)) L400 pi)
(cclose "atanh 10^400" (atanh big) 0.0 pi/2)
(cclose "atanh -10^400" (atanh (- big)) 0.0 pi/2)
(cclose "asin of a huge rational" (asin (/ big 3)) pi/2 (- (+ L400 (- (log 3.0)))))
(cclose "asin 10^400 with an exact zero imaginary part" (asin (make-rectangular big 0)) pi/2 (- L400))

;; the same value as the real one, from either form
(check "asin of a huge real agrees with asin of x+0i"
       (let ((a (asin big)) (b (asin (make-rectangular big 0))))
         (and (close? (real-part a) (real-part b)) (close? (imag-part a) (imag-part b)))) #t)

;; unchanged
(check "a flonum infinity stays NaN" (nan? (asin +inf.0)) #t)
(cclose "asin 1+2i" (asin 1+2i) 0.42707858639247614 1.5285709194809982)
(cclose "asin 2" (asin 2) pi/2 -1.3169578969248166)
(cclose "asin 2+1e300i" (asin (make-rectangular 2 1e300)) 0.0 691.4686750787736)
(check "an ordinary exact complex" (< (abs (- (real-part (acosh 3+4i)) 2.305509031243477)) 1e-9) #t)

;; review findings: the sign of a part far below the other, an infinite part, an MPFR part
(define tiny (/ 1 (expt 2 5000)))
(cclose "acosh -10^400 - tiny i has the imaginary part -pi" (acosh (make-rectangular (- big) (- tiny))) L400 (- pi))
(cclose "acosh -10^400 + tiny i has the imaginary part +pi" (acosh (make-rectangular (- big) tiny)) L400 pi)
(check "acosh 10^400 - tiny i has a negative zero imaginary part"
       (let ((z (acosh (make-rectangular big (- tiny))))) (list (close? (real-part z) L400) (eqv? (imag-part z) -0.0))) '(#t #t))
(cclose "asin 10^400 + tiny i" (asin (make-rectangular big tiny)) pi/2 L400)
(check "asin with an infinite part and a huge one is infinite"
       (let ((z (asin (make-rectangular (expt 2 100000) +inf.0)))) (list (infinite? (imag-part z)) (close? (real-part z) 0.7853981633974483))) '(#t #t))
(check "acosh with an infinite part and a huge one is infinite"
       (infinite? (real-part (acosh (make-rectangular (- (expt 2 100000)) -inf.0)))) #t)
;; What libm gives for an infinity with a NaN is platform-defined (C99 Annex G: catanh(inf + i NaN)
;; is 0 + i NaN on glibc, NaN + i pi/2 on macOS), so only the absence of an error is checked.
(check "a NaN part and a huge one gives a number, not an error"
       (complex? (atanh (make-rectangular big +nan.0))) #t)
(cclose "asin 10^400 + (mpfr 5) i" (asin (make-rectangular big (mpfr 5))) pi/2 L400)
(cclose "asin 10^400 + (mpfr -5) i" (asin (make-rectangular big (mpfr -5))) pi/2 (- L400))
(cclose "acosh (mpfr 5) + 10^400 i" (acosh (make-rectangular (mpfr 5) big)) L400 pi/2)
(check "an MPFR part agrees with the exact one"
       (let ((a (asin (make-rectangular big (mpfr 5)))) (b (asin (make-rectangular big 5))))
         (and (close? (real-part a) (real-part b)) (close? (imag-part a) (imag-part b)))) #t)

;; a surreal part is not silently reduced to its standard part
(check "asin with a surreal part raises" (raises? (asin (make-rectangular epsilon 1))) 'error)
(check "atanh with a surreal part raises" (raises? (atanh (make-rectangular 1 omega))) 'error)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
