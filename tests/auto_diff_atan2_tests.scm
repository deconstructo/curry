;;; auto-diff at a point where the derivative is not a number, and a symbolic two-argument
;;; atan (#692).

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))
(define (close? got want eps) (< (abs (- got want)) eps))
(define (check-close label got want eps) (check label (close? got want eps) #t))
(define (raises? thunk) (guard (e (#t #t)) (thunk) #f))

;; infinite slope: the sign of the coefficient
(check "sqrt at 0" (auto-diff sqrt 0) +inf.0)
(check "sqrt at 0.0" (auto-diff sqrt 0.0) +inf.0)
(check "t^0.5 at 0" (auto-diff (lambda (t) (expt t 0.5)) 0) +inf.0)
(check "t^(1/3) at 0" (auto-diff (lambda (t) (expt t 1/3)) 0) +inf.0)
(check "-sqrt(t) at 0" (auto-diff (lambda (t) (- (sqrt t))) 0) -inf.0)
(check "2 sqrt(t) at 0" (auto-diff (lambda (t) (* 2 (sqrt t))) 0) +inf.0)

(check "complex coefficient of an infinite slope" (raises? (lambda () (auto-diff (lambda (t) (* +i (sqrt t))) 0))) #t)
(check "NaN coefficient of an infinite slope" (nan? (auto-diff (lambda (t) (* +nan.0 (sqrt t))) 0)) #t)

;; an infinite value: no derivative
(check "1/t at 0" (raises? (lambda () (auto-diff (lambda (t) (/ 1 t)) 0))) #t)
(check "t^-1 at 0" (raises? (lambda () (auto-diff (lambda (t) (expt t -1)) 0))) #t)
(check "1/t^2 at 0" (raises? (lambda () (auto-diff (lambda (t) (/ 1 (* t t))) 0))) #t)
(check "log at 0 still raises" (raises? (lambda () (auto-diff log 0))) #t)
(check "acos at 1 still raises" (raises? (lambda () (auto-diff acos 1))) #t)

;; ordinary points and removable singularities are unchanged
(check "sqrt at 4" (auto-diff sqrt 4) 1/4)
(check "t^2 at 3" (auto-diff (lambda (t) (* t t)) 3) 6)
(check "1/t at 2" (auto-diff (lambda (t) (/ 1 t)) 2) -1/4)
(check "atan at 0" (auto-diff atan 0) 1)
(check "sin(t)/t at 0 (removable)" (auto-diff (lambda (t) (/ (sin t) t)) 0) 0)
(check "t^1.5 at 0" (auto-diff (lambda (t) (* t (sqrt t))) 0) 0)

;; two-argument atan of a symbolic value
(symbolic x y)
(check "(atan x 2)" (atan x 2) (atan x 2))
(check "(atan x 2) is symbolic" (sym-expr? (atan x 2)) #t)
(check "(atan 2 x) is symbolic" (sym-expr? (atan 2 x)) #t)
(check "(atan x x) is symbolic" (sym-expr? (atan x x)) #t)
(check "(atan x y) is symbolic" (sym-expr? (atan x y)) #t)
(check-close "substituting both" (substitute (substitute (atan y x) x -1) y 1) (atan 1 -1) 1e-12)
(check-close "substituting x" (substitute (atan x 2) x 3) (atan 3 2) 1e-12)
(check "numbers still fold" (atan 1 1) (atan 1 1))
(check-close "(atan 1 1)" (atan 1 1) (/ 3.141592653589793 4) 1e-12)
(check "derivative in the first argument" (substitute (∂ (atan x 2) x) x 1) 2/5)
(check "derivative in the second argument" (substitute (∂ (atan 2 x) x) x 1) -2/5)
(check "derivative of atan(y, x) in x at (1, 1)" (substitute (substitute (∂ (atan y x) x) x 1) y 1) -1/2)
(check "derivative of atan(y, x) in y at (1, 1)" (substitute (substitute (∂ (atan y x) y) x 1) y 1) 1/2)
(check "chain rule" (substitute (∂ (atan (* 2 x) (+ x 1)) x) x 1) 1/4)
(check "the limit at infinity" (limit (atan x 1) x +inf.0) (/ 3.141592653589793 2))
(check-close "auto-diff through it" (auto-diff (lambda (t) (atan t 2)) 1) 0.4 1e-12)
(check "prints as atan2" (let ((p (open-output-string))) (write (atan x 2) p) (get-output-string p)) "(atan2 x 2)")
(check "infix" (sym->infix (atan x y)) "atan2(x, y)")

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1) (exit 0))
