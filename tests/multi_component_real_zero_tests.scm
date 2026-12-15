;;; A quaternion or octonion times a real keeps the sign of a zero part (#685).
;;;
;;; The product treated the real as (r, 0, 0, 0), and the terms with those
;;; made-up zeros changed the sign of a zero part (the same bug as #675 for a
;;; complex number): (* -1 (make-quaternion 0.0 0.0 0.0 0.0)) had parts
;;; -0.0 0.0 0.0 0.0.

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
(define (qparts q) (list (quaternion-w q) (quaternion-x q) (quaternion-y q) (quaternion-z q)))
(define (oparts o) (map (lambda (i) (octonion-ref o i)) '(0 1 2 3 4 5 6 7)))
(define (all-neg-zero? l) (let loop ((l l)) (or (null? l) (and (neg-zero? (car l)) (loop (cdr l))))))
(define (all-pos-zero? l) (let loop ((l l)) (or (null? l) (and (pos-zero? (car l)) (loop (cdr l))))))

(define qz (make-quaternion 0.0 0.0 0.0 0.0))
(define qnz (make-quaternion -0.0 -0.0 -0.0 -0.0))
(define oz (make-octonion 0.0 0.0 0.0 0.0 0.0 0.0 0.0 0.0))
(define onz (make-octonion -0.0 -0.0 -0.0 -0.0 -0.0 -0.0 -0.0 -0.0))

;; the examples of the issue
(check "* -1 qz" (all-neg-zero? (qparts (* -1 qz))) #t)
(check "* 2.0 qnz" (all-neg-zero? (qparts (* 2.0 qnz))) #t)
(check "* -1 oz" (all-neg-zero? (oparts (* -1 oz))) #t)
(check "* 2.0 onz" (all-neg-zero? (oparts (* 2.0 onz))) #t)

;; the real on either side, every sign
(check "* qz -1" (all-neg-zero? (qparts (* qz -1))) #t)
(check "* qz 2" (all-pos-zero? (qparts (* qz 2))) #t)
(check "* qnz 2" (all-neg-zero? (qparts (* qnz 2))) #t)
(check "* qnz -2.5" (all-pos-zero? (qparts (* qnz -2.5))) #t)
(check "* -2.5 qnz" (all-pos-zero? (qparts (* -2.5 qnz))) #t)
(check "* oz -1" (all-neg-zero? (oparts (* oz -1))) #t)
(check "* onz -1.5" (all-pos-zero? (oparts (* onz -1.5))) #t)
(check "* 1/2 onz" (all-neg-zero? (oparts (* 1/2 onz))) #t)
(check "* bignum oz" (all-pos-zero? (oparts (* (expt 10 30) oz))) #t)
(check "* qz 0 keeps the sign of each zero" (all-pos-zero? (qparts (* qz 0))) #t)
(check "* qnz 0.0" (all-neg-zero? (qparts (* qnz 0.0))) #t)

;; a part that is not zero scales as before
(check "* 2 quaternion" (qparts (* 2 (make-quaternion 1 2 3 4))) '(2.0 4.0 6.0 8.0))
(check "* quaternion -0.5" (qparts (* (make-quaternion 1 2 3 4) -0.5)) '(-0.5 -1.0 -1.5 -2.0))
(check "* 3 octonion" (oparts (* 3 (make-octonion 1 2 3 4 5 6 7 8))) '(3.0 6.0 9.0 12.0 15.0 18.0 21.0 24.0))
(check "* octonion 1/2" (oparts (* (make-octonion 1 2 3 4 5 6 7 8) 1/2)) '(0.5 1.0 1.5 2.0 2.5 3.0 3.5 4.0))
(check "a mixed-sign quaternion with a zero part"
       (let ((r (* -1 (make-quaternion 1.0 0.0 -0.0 2.0)))) (list (quaternion-w r) (neg-zero? (quaternion-x r)) (pos-zero? (quaternion-y r)) (quaternion-z r)))
       '(-1.0 #t #t -2.0))

;; infinity and NaN scale the usual way
(check "* 2 infinite part" (quaternion-w (* 2 (make-quaternion +inf.0 0 0 0))) +inf.0)
(check "* 0 infinite part is NaN" (nan? (quaternion-w (* 0 (make-quaternion +inf.0 0 0 0)))) #t)

;; unchanged: a quaternion times a quaternion, a complex number, an octonion
(check "i * j = k" (qparts (* (make-quaternion 0 1 0 0) (make-quaternion 0 0 1 0))) '(0.0 0.0 0.0 1.0))
(check "j * i = -k" (qparts (* (make-quaternion 0 0 1 0) (make-quaternion 0 1 0 0))) '(0.0 0.0 0.0 -1.0))
(check "quaternion * complex" (qparts (* (make-quaternion 1 2 3 4) 0+1i)) '(-2.0 1.0 4.0 -3.0))
(check "complex * quaternion" (qparts (* 0+1i (make-quaternion 1 2 3 4))) '(-2.0 1.0 -4.0 3.0))
(check "e1 * e2 = e3" (oparts (* (make-octonion 0 1 0 0 0 0 0 0) (make-octonion 0 0 1 0 0 0 0 0))) '(0.0 0.0 0.0 1.0 0.0 0.0 0.0 0.0))
(check "octonion * quaternion" (oparts (* (make-octonion 0 1 0 0 0 0 0 0) (make-quaternion 0 0 1 0))) '(0.0 0.0 0.0 1.0 0.0 0.0 0.0 0.0))

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
