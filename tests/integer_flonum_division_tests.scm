;;; quotient, remainder, modulo, the floor and truncate families, even? and
;;; odd? take an integer flonum such as 7.0 and give a flonum (#680,
;;; R7RS 6.2.6). They used to raise "exact integer required". A non-integer
;;; flonum and a zero divisor still raise.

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
(define (neg-zero? x) (and (zero? x) (eqv? (/ 1.0 x) -inf.0)))
(define (pos-zero? x) (and (zero? x) (eqv? (/ 1.0 x) +inf.0)))
(define (vals->list thunk) (call-with-values thunk list))

;; the examples of the issue
(check "modulo -7.0 2" (modulo -7.0 2) 1.0)
(check "remainder 7.0 2" (remainder 7.0 2) 1.0)
(check "quotient 7.0 2" (quotient 7.0 2) 3.0)
(check "floor-quotient 7.0 2" (floor-quotient 7.0 2) 3.0)
(check "truncate-remainder 7.0 2" (truncate-remainder 7.0 2) 1.0)
(check "even? 4.0" (even? 4.0) #t)
(check "odd? 3.0" (odd? 3.0) #t)

;; signs: all four combinations, for each operation
(check "quotient signs" (list (quotient 7.0 2) (quotient -7.0 2) (quotient 7.0 -2) (quotient -7.0 -2))
       '(3.0 -3.0 -3.0 3.0))
(check "remainder signs" (list (remainder 7.0 2) (remainder -7.0 2) (remainder 7.0 -2) (remainder -7.0 -2))
       '(1.0 -1.0 1.0 -1.0))
(check "modulo signs" (list (modulo 7.0 2) (modulo -7.0 2) (modulo 7.0 -2) (modulo -7.0 -2))
       '(1.0 1.0 -1.0 -1.0))
(check "floor-quotient signs" (list (floor-quotient 7.0 2) (floor-quotient -7.0 2) (floor-quotient 7.0 -2) (floor-quotient -7.0 -2))
       '(3.0 -4.0 -4.0 3.0))
(check "floor-remainder signs" (list (floor-remainder 7.0 2) (floor-remainder -7.0 2) (floor-remainder 7.0 -2) (floor-remainder -7.0 -2))
       '(1.0 1.0 -1.0 -1.0))
(check "truncate-quotient and -remainder" (list (truncate-quotient -7.0 2) (truncate-remainder -7.0 2)) '(-3.0 -1.0))

;; either operand may be the flonum, and the result is a flonum
(check "exact dividend" (modulo 7 2.0) 1.0)
(check "both flonums" (modulo 7.0 2.0) 1.0)
(check "the result is inexact" (map inexact? (list (quotient 6 2.0) (remainder 6.0 4) (modulo 6.0 4.0))) '(#t #t #t))
(check "exact arguments stay exact" (list (quotient 7 2) (remainder 7 2) (modulo -7 2)) '(3 1 1))

;; the two-valued forms
(check "floor/" (vals->list (lambda () (floor/ -7.0 2))) '(-4.0 1.0))
(check "truncate/" (vals->list (lambda () (truncate/ -7.0 2))) '(-3.0 -1.0))
(check "floor/ exact" (vals->list (lambda () (floor/ -7 2))) '(-4 1))

;; the sign of a zero result
(check "remainder -4.0 2 is -0.0" (neg-zero? (remainder -4.0 2)) #t)
(check "remainder 4.0 2 is 0.0" (pos-zero? (remainder 4.0 2)) #t)
(check "modulo -4.0 2 is 0.0" (pos-zero? (modulo -4.0 2)) #t)
(check "quotient -1.0 2 is -0.0" (neg-zero? (quotient -1.0 2)) #t)
(check "quotient 1.0 2 is 0.0" (pos-zero? (quotient 1.0 2)) #t)

;; large values lose nothing on the way
(check "modulo 1e300 7 is exact" (modulo 1e300 7) (exact->inexact (modulo (inexact->exact 1e300) 7)))
(check "remainder 2^60 as a flonum" (remainder 1152921504606846976.0 7) 1.0)
(check "quotient 1e18 1.0" (quotient 1e18 1.0) 1e18)

;; even? and odd?
(check "even?/odd? of flonums" (list (even? 0.0) (even? -2.0) (even? 3.0) (odd? 0.0) (odd? -3.0) (odd? 2.0))
       '(#t #t #f #f #t #f))
(check "even? 1e300" (even? 1e300) #t)
(check "even? -0.0" (even? -0.0) #t)

;; what still raises
(check "non-integer flonum: modulo" (raises? (modulo 7.5 2)) 'error)
(check "non-integer flonum divisor" (raises? (quotient 7 2.5)) 'error)
(check "non-integer: floor-quotient" (raises? (floor-quotient 7.5 2)) 'error)
(check "non-integer: even?" (raises? (even? 4.5)) 'error)
(check "non-integer: odd?" (raises? (odd? 0.5)) 'error)
(check "NaN" (raises? (modulo +nan.0 2)) 'error)
(check "infinity" (raises? (remainder +inf.0 2)) 'error)
(check "even? NaN" (raises? (even? +nan.0)) 'error)
(check "even? infinity" (raises? (even? +inf.0)) 'error)
(check "division by zero" (raises? (modulo 7.0 0)) 'error)
(check "division by 0.0" (raises? (quotient 7 0.0)) 'error)
(check "floor-remainder by 0.0" (raises? (floor-remainder 7.0 0.0)) 'error)
(check "exact rational still raises" (raises? (floor-quotient 7/2 2)) 'error)
(check "exact rational: modulo" (raises? (modulo 7/2 2)) 'error)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
