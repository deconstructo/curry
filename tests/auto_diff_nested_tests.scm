;;; auto-diff: nested calls, a symbolic constant, and complex results (#728).

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))
(define (raises? thunk) (guard (e (#t #t)) (thunk) #f))

;; nested calls: each level has its own infinitesimal
(check "d/dt d/ds (s s t) at s = 1, t = 2" (auto-diff (lambda (t) (auto-diff (lambda (s) (* s s t)) 1)) 2) 2)
(check "second derivative of s^3 at 2" (auto-diff (lambda (t) (auto-diff (lambda (s) (* s s s)) t)) 2) 12)
(check "second derivative of s^3 at 0" (auto-diff (lambda (t) (auto-diff (lambda (s) (* s s s)) t)) 0) 0)
(check "the inner function uses the outer variable" (auto-diff (lambda (t) (auto-diff (lambda (s) (* s t t)) 3)) 2) 4)
(check "three levels: r^4 differentiated three times at 1"
       (auto-diff (lambda (t) (auto-diff (lambda (s) (auto-diff (lambda (r) (* r r r r)) s)) t)) 1) 24)
(check "the sum of two levels" (auto-diff (lambda (t) (+ (auto-diff (lambda (s) (* s s)) t) (* t t))) 3) 8)

;; a function lifted to first order cannot be differentiated twice: an error, not 0
(check "d/dt of d/ds sqrt is refused" (raises? (lambda () (auto-diff (lambda (t) (auto-diff sqrt t)) 4))) #t)
(check "d/dt of d/ds 1/s is refused" (raises? (lambda () (auto-diff (lambda (t) (auto-diff (lambda (s) (/ 1 s)) t)) 2))) #t)
(check "d/dt of d/ds sin is refused" (raises? (lambda () (auto-diff (lambda (t) (auto-diff sin t)) 1))) #t)
(check "five levels are refused" (raises? (lambda ()
  (auto-diff (lambda (a) (auto-diff (lambda (b) (auto-diff (lambda (c) (auto-diff (lambda (d) (auto-diff (lambda (e) e) d)) c)) b)) a)) 1))) #t)

;; an error inside gives the level back
(check "an error in the function" (raises? (lambda () (auto-diff (lambda (t) (car 1)) 1))) #t)
(check "after an error auto-diff works at the outer level" (auto-diff (lambda (t) (* t t)) 3) 6)
(check "an error in an inner call" (raises? (lambda () (auto-diff (lambda (t) (auto-diff (lambda (s) (car 1)) t)) 1))) #t)
(check "after it, nesting still works" (auto-diff (lambda (t) (auto-diff (lambda (s) (* s s s)) t)) 2) 12)

;; a symbolic constant
(symbolic y)
(check "t y" (auto-diff (lambda (t) (* t y)) 1) y)
(check "t^2 + y t at 3" (auto-diff (lambda (t) (+ (* t t) (* y t))) 3) (+ 6 y))
(check "sin(y t) at 0" (auto-diff (lambda (t) (sin (* y t))) 0) y)
(check "a constant function" (auto-diff (lambda (t) y) 1) 0)

;; complex results
(check "(make-rectangular 0 t)" (auto-diff (lambda (t) (make-rectangular 0 t)) 1) +i)
(check "(make-rectangular t^2 3t) at 2" (auto-diff (lambda (t) (make-rectangular (* t t) (* 3 t))) 2) 4+3i)
(check "a complex constant" (auto-diff (lambda (t) 2+3i) 1) 0)

;; the ordinary cases are unchanged
(check "t^2 at 3" (auto-diff (lambda (t) (* t t)) 3) 6)
(check "sqrt at 4" (auto-diff sqrt 4) 1/4)
(check "sqrt at 0" (auto-diff sqrt 0) +inf.0)
(check "1/t at 0 raises" (raises? (lambda () (auto-diff (lambda (t) (/ 1 t)) 0))) #t)
(check "1/t at 2" (auto-diff (lambda (t) (/ 1 t)) 2) -1/4)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1) (exit 0))
