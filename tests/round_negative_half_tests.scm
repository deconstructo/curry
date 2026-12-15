;;; (round x) keeps the sign of a zero result (#682).
;;;
;;; num_round took round(d), which goes half away from zero, then pulled a
;;; tie back to the even neighbour with `rounded -= ...`. For -0.5 that is
;;; -1.0 - -1.0 = +0.0, so the sign was lost.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))
(define (neg-zero? x) (and (zero? x) (eqv? (/ 1.0 x) -inf.0)))
(define (pos-zero? x) (and (zero? x) (eqv? (/ 1.0 x) +inf.0)))

(check "round -0.5 is -0.0" (neg-zero? (round -0.5)) #t)
(check "round -0.25 is -0.0" (neg-zero? (round -0.25)) #t)
(check "round -0.0 is -0.0" (neg-zero? (round -0.0)) #t)
(check "round 0.5 is +0.0" (pos-zero? (round 0.5)) #t)
(check "round 0.25 is +0.0" (pos-zero? (round 0.25)) #t)
(check "round 0.0 is +0.0" (pos-zero? (round 0.0)) #t)
(check "round -1.5" (round -1.5) -2.0)
(check "round -2.5" (round -2.5) -2.0)
(check "round -0.75" (round -0.75) -1.0)
(check "round 1.5" (round 1.5) 2.0)
(check "round 2.5" (round 2.5) 2.0)
(check "round 3.5" (round 3.5) 4.0)
(check "round -3.5" (round -3.5) -4.0)
(check "round 2.7" (round 2.7) 3.0)
(check "round of infinities" (list (round +inf.0) (round -inf.0)) '(+inf.0 -inf.0))
(check "round of NaN" (nan? (round +nan.0)) #t)
(check "ceiling -0.5 is -0.0" (neg-zero? (ceiling -0.5)) #t)
(check "truncate -0.5 is -0.0" (neg-zero? (truncate -0.5)) #t)
(check "exact round unchanged" (list (round -1/2) (round 1/2) (round 3/2) (round -3/2)) '(0 0 2 -2))

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
