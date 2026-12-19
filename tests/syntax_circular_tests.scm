;;; A syntax-rules or syntax-case template with a cycle in it is an error when
;;; the macro is defined, not an endless loop when it is used (#776).
(import (scheme base) (scheme write) (scheme eval) (scheme process-context))

(define pass 0)
(define fail 0)
(define (check name got want)
  (if (equal? got want)
      (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display name)
             (display " got ") (write got)
             (display " want ") (write want) (newline))))
(define (message-of thunk)
  (guard (e ((error-object? e) (error-object-message e)) (#t 'other)) (thunk) 'no-error))
(define (mentions? text sub)
  (and (string? text)
       (let ((n (string-length sub)))
         (let loop ((i 0))
           (cond ((> (+ i n) (string-length text)) #f)
                 ((string=? (substring text i (+ i n)) sub) #t)
                 (else (loop (+ i 1))))))))
(define (rejected-as-circular? thunk) (mentions? (message-of thunk) "circular"))
(define env (interaction-environment))

;; ---- syntax-rules
(check "the example from the issue: a circular quoted list in a template"
  (rejected-as-circular?
    (lambda () (eval '(define-syntax c1 (syntax-rules () ((_) '#0=(a . #0#)))) env)))
  #t)
(check "a template that is a cycle through a car"
  (rejected-as-circular?
    (lambda () (eval '(define-syntax c2 (syntax-rules () ((_) '#0=(#0# b)))) env))) #t)
(check "a circular vector in a template"
  (rejected-as-circular?
    (lambda () (eval '(define-syntax c3 (syntax-rules () ((_) '#0=#(1 #0#)))) env))) #t)
(check "a circular list made by set-cdr!"
  (let ((l (list 'a 'b)))
    (set-cdr! (cdr l) l)
    (rejected-as-circular?
      (lambda () (eval (list 'define-syntax 'c4 (list 'syntax-rules '() (list '(_) (list 'quote l)))) env))))
  #t)
(check "a circular pattern"
  (let ((l (list 'x 'y)))
    (set-cdr! (cdr l) l)
    (rejected-as-circular?
      (lambda () (eval (list 'define-syntax 'c5 (list 'syntax-rules '() (list l 1))) env))))
  #t)
(check "the error is raised at definition, so a use is never reached"
  (let ((used #f))
    (guard (e (#t #f))
      (eval '(define-syntax c6 (syntax-rules () ((_) '#0=(a . #0#)))) env)
      (set! used #t))
    used)
  #f)

;; ---- what still works
(define-syntax swap!
  (syntax-rules () ((_ a b) (let ((tmp a)) (set! a b) (set! b tmp)))))
(check "an ordinary macro" (let ((x 1) (y 2)) (swap! x y) (list x y)) '(2 1))
(define-syntax quoted-pair (syntax-rules () ((_ x) '(x . x))))
(check "a quoted template with a variable" (quoted-pair 5) '(5 . 5))
(define-syntax vec (syntax-rules () ((_ a ...) #(a ... 9))))
(check "a vector template" (vec 1 2) (vector 1 2 9))
(define-syntax shared-const
  (syntax-rules () ((_) '(1 2 3))))
(check "a shared (not circular) quoted list" (shared-const) '(1 2 3))
(check "a datum label that is not circular"
  (let ((l '(#0=(x y) #0#))) (eq? (car l) (cadr l))) #t)
(check "a shared substructure in a template is not circular"
  (let ((x (list 'a 'b)))
    (eval (list 'define-syntax 'shared-tmpl (list 'syntax-rules '() (list '(_) (list 'quote (list x x))))) env)
    (eval '(shared-tmpl) env))
  '((a b) (a b)))

;; ---- syntax-case, syntax, quasisyntax, with-syntax
;; A transformer's lambda is compiled when the macro is first used, so the
;; error comes at the use, before any expansion.
(check "syntax-case: #'' with a circular quoted list (from the issue)"
  (rejected-as-circular?
    (lambda () (eval '(define-syntax s1 (lambda (x) (syntax-case x () ((_) #''#0=(a . #0#))))) env) (eval '(s1) env)))
  #t)
(check "syntax-case: a circular list in a clause body"
  (rejected-as-circular?
    (lambda () (eval '(define-syntax s2 (lambda (x) (syntax-case x () ((_) (quote #0=(a . #0#)))))) env) (eval '(s2) env)))
  #t)
(check "syntax: a circular template"
  (rejected-as-circular?
    (lambda () (eval '(define-syntax s3 (lambda (x) #'(quote #0=(a . #0#)))) env) (eval '(s3) env))) #t)
(check "quasisyntax: a circular template"
  (rejected-as-circular?
    (lambda () (eval '(define-syntax s4 (lambda (x) #`(quote #0=(a . #0#)))) env) (eval '(s4) env))) #t)
(check "with-syntax: a circular template"
  (rejected-as-circular?
    (lambda () (eval '(define-syntax s5 (lambda (x) (with-syntax ((y 1)) #'(quote #0=(y . #0#))))) env) (eval '(s5) env))) #t)
(define-syntax sc-pair (lambda (x) (syntax-case x () ((_ a b) #'(cons a b)))))
(check "an ordinary syntax-case macro" (sc-pair 1 2) '(1 . 2))
(define-syntax sc-quoted (lambda (x) (syntax-case x () ((_ a) #'(quote (a a))))))
(check "syntax-case with a quoted template" (sc-quoted z) '(z z))
(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
