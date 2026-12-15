;;; quotient of the smallest fixnum by -1 is +2^61, not -2^61 (#697).
;;;
;;; The two-fixnum fast path was (vfix (/ ia ib)); FIXNUM_MIN / -1 is one past
;;; FIXNUM_MAX, so vfix wrapped it back to the wrong sign.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))
(define (vals->list thunk) (call-with-values thunk list))

(define m (- (expt 2 61)))      ; the smallest fixnum
(define p (expt 2 61))          ; one past the largest

(check "quotient m -1" (quotient m -1) p)
(check "truncate-quotient m -1" (truncate-quotient m -1) p)
(check "floor-quotient m -1" (floor-quotient m -1) p)
(check "truncate/ m -1" (vals->list (lambda () (truncate/ m -1))) (list p 0))
(check "floor/ m -1" (vals->list (lambda () (floor/ m -1))) (list p 0))
(check "remainder m -1" (remainder m -1) 0)
(check "modulo m -1" (modulo m -1) 0)
(check "the result is positive and exact" (list (positive? (quotient m -1)) (exact? (quotient m -1))) '(#t #t))
(check "agrees with negation" (= (quotient m -1) (- m)) #t)

;; the neighbours stay as they were
(check "quotient m 1" (quotient m 1) m)
(check "quotient m 2" (quotient m 2) (- (expt 2 60)))
(check "quotient m+1 -1" (quotient (+ m 1) -1) (- (+ m 1)))
(check "quotient (2^61-1) -1" (quotient (- p 1) -1) (- 1 p))
(check "quotient -1 -1" (quotient -1 -1) 1)
(check "quotient 7 -1" (quotient 7 -1) -7)
(check "quotient m m" (quotient m m) 1)
(check "quotient 0 -1" (quotient 0 -1) 0)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
