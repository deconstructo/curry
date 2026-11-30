;;; R7RS 6.12 (environment import-set ...), #473.
(import (scheme base) (scheme eval) (scheme write))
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

(define base-env (environment '(scheme base)))
(check "eval + in (scheme base)" (eval '(+ 1 2) base-env) 3)
(check "define in the new environment" (begin (eval '(define x 5) base-env) (eval '(* x x) base-env)) 25)
(check "a define there is not visible globally"
       (raises? (lambda () (eval 'x (interaction-environment)))) #t)
(check "two environments are separate"
       (let ((e1 (environment '(scheme base))) (e2 (environment '(scheme base))))
         (eval '(define y 1) e1)
         (raises? (lambda () (eval 'y e2))))
       #t)
(check "a name from a library not imported is unbound"
       (raises? (lambda () (eval '(fold + 0 '(1 2)) base-env))) #t)
(check "several import sets"
       (eval '(fold + 0 '(1 2 3)) (environment '(scheme base) '(srfi 1))) 6)
(check "only"
       (eval '(fold + 0 '(1 2 3)) (environment '(scheme base) '(only (srfi 1) fold))) 6)
(check "only leaves the others out"
       (raises? (lambda () (eval '(unfold null? car cdr '(1)) (environment '(scheme base) '(only (srfi 1) fold))))) #t)
(check "rename"
       (eval '(my-fold + 0 '(4 5)) (environment '(scheme base) '(rename (srfi 1) (fold my-fold)))) 9)
(check "prefix"
       (eval '(l:fold + 0 '(4 5)) (environment '(scheme base) '(prefix (srfi 1) l:))) 9)
(check "no import sets: an empty environment"
       (raises? (lambda () (eval '(+ 1 2) (environment)))) #t)
(check "special forms work in it" (eval '(let loop ((i 0)) (if (< i 5) (loop (+ i 1)) i)) base-env) 5)
(check "lambda and define-syntax in it"
       (eval '(begin (define-syntax twice (syntax-rules () ((_ e) (begin e e))))
                     (define n 0) (twice (set! n (+ n 1))) n) base-env) 2)
(check "a library that does not exist raises" (raises? (lambda () (environment '(no such library)))) #t)
(check "an import set that is not a list raises" (raises? (lambda () (environment 'base))) #t)
(check "interaction-environment still works" (eval '(+ 1 1) (interaction-environment)) 2)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
