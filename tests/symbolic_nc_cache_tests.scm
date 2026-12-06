;;; #515: (* 2 (sin ...)) built level by level took quadratic time, because every
;;; product walked its whole operand to see whether it holds a quaternion. Each
;;; expression now remembers the answer, and any change of a variable's
;;; assumptions makes the remembered answers stale.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(define (nest n f x) (if (= n 0) x (nest (- n 1) f (f x))))

;; Depth 30000 took about 18 s before the fix and 0.03 s after.
(define x (sym-var 'x))
(define t0 (current-jiffy))
(define e (nest 30000 (lambda (b) (* 2 (sin b))) x))
(check "a 30000-level product chain is built in under 2 s"
       (< (/ (- (current-jiffy) t0) (jiffies-per-second) 1.0) 2.0) #t)
(check "the chain is a product" (sym-expr-op e) '*)

;; The remembered answer must follow the variable's assumptions.
(define a (sym-var 'a))
(define b (sym-var 'b))
(define s (sin a))
(check "commutative before the assumption" (sym-expr-op (* s b)) '*)
(assume! a 'quaternion)
(check "non-commutative once a is a quaternion" (sym-expr-op (* s b)) 'nc*)
(drop-assumption! a 'quaternion)
(check "commutative again after the assumption is dropped" (sym-expr-op (* s b)) '*)
(assume! a 'quaternion)
(check "and again non-commutative" (sym-expr-op (* s b)) 'nc*)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
