;;; Quaternion expt with a real exponent, log of the zero quaternion, and
;;; division by an exact zero (#686).
;;;
;;; (expt q 0.5) raised "not a number"; (log 0q) had a NaN vector part
;;; (acos of 0/0); (/ q 0) gave NaN parts where (/ 1 0) raises.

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
(define (qparts q) (list (quaternion-w q) (quaternion-x q) (quaternion-y q) (quaternion-z q)))
(define (close? a b) (< (abs (- a b)) 1e-9))
(define (qnear? a b) (and (quaternion? a) (quaternion? b) (every2 close? (qparts a) (qparts b))))
(define (every2 f a b) (or (null? a) (and (f (car a) (car b)) (every2 f (cdr a) (cdr b)))))
(define (oparts o) (map (lambda (i) (octonion-ref o i)) '(0 1 2 3 4 5 6 7)))

(define a (make-quaternion 1 2 3 4))
(define zero (make-quaternion 0 0 0 0))

;; expt with a real exponent
(check "expt a 0.5 is sqrt" (qparts (expt a 0.5)) (qparts (sqrt a)))
(check "expt a 1/2 is sqrt" (qparts (expt a 1/2)) (qparts (sqrt a)))
(check "expt a 0.5 squared is a" (qnear? (* (expt a 0.5) (expt a 0.5)) a) #t)
(check "expt a 2.0 is a * a" (qnear? (expt a 2.0) (* a a)) #t)
(check "expt a 1.5 is a * sqrt a" (qnear? (expt a 1.5) (* a (sqrt a))) #t)
(check "expt a -0.5 is 1 / sqrt a" (qnear? (expt a -0.5) (/ 1 (sqrt a))) #t)
(check "expt a 0.25 to the 4th is a" (qnear? (expt (expt a 0.25) 4) a) #t)
(check "expt a 0.0 is 1" (expt a 0.0) 1.0)
(check "integer exponents are unchanged" (list (qparts (expt a 2)) (qnear? (expt a -1) (/ 1 a))) (list '(-28.0 4.0 6.0 8.0) #t))
(check "expt of a negative real quaternion to 0.5 is exact"
       (qparts (expt (make-quaternion -4 0 0 0) 0.5)) '(0.0 2.0 0.0 0.0))
(check "expt of a negative real quaternion to 1/2" (qparts (expt (make-quaternion -4 0 0 0) 1/2)) '(0.0 2.0 0.0 0.0))
(check "expt of the zero quaternion to a positive power" (list (qparts (expt zero 1.5)) (qparts (expt zero 0.5))) '((0.0 0.0 0.0 0.0) (0.0 0.0 0.0 0.0)))

;; log of the zero quaternion
(check "log of the zero quaternion" (qparts (log zero)) '(-inf.0 0.0 0.0 0.0))
(check "log of the zero quaternion has no NaN part" (map nan? (qparts (log zero))) '(#f #f #f #f))
(check "log of a nonzero quaternion is unchanged" (qnear? (exp (log a)) a) #t)
(check "log of a real quaternion" (qparts (log (make-quaternion 1 0 0 0))) '(0.0 0.0 0.0 0.0))

;; division by an exact zero raises, as (/ 1 0) does
(check "(/ 1 0) raises" (raises? (/ 1 0)) 'error)
(check "quaternion / exact 0 raises" (raises? (/ a 0)) 'error)
(check "octonion / exact 0 raises" (raises? (/ (make-octonion 1 2 3 4 5 6 7 8) 0)) 'error)
(check "quaternion / 0.0 is not an error" (quaternion? (/ a 0.0)) #t)
(check "quaternion / the zero quaternion is NaN, like a complex 0.0+0.0i"
       (list (nan? (quaternion-w (/ 1 zero))) (nan? (real-part (/ 1 0.0+0.0i)))) '(#t #t))
(check "quaternion / 2 is unchanged" (qparts (/ a 2)) '(0.5 1.0 1.5 2.0))
(check "quaternion / a quaternion is unchanged" (qnear? (/ a a) (make-quaternion 1 0 0 0)) #t)

;; the octonion expt to 0.5 is the square root too
(check "octonion expt 0.5 is sqrt" (oparts (expt (make-octonion -4 0 0 0 0 0 0 0) 0.5)) '(0.0 2.0 0.0 0.0 0.0 0.0 0.0 0.0))

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
