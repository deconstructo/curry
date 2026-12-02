;;; Recursion that input can drive arbitrarily deep raises a catchable
;;; stack-overflow instead of crashing the process (#510, #511). Each case
;;; below was a segmentation fault before the audit of the recursive C
;;; functions that had no check_c_stack_depth: the compiler (compile,
;;; ir_lower, ir_optimize, the body prescan), quasiquote expansion,
;;; syntax-rules, define-library and cond-expand clauses, and arithmetic on
;;; complex numbers whose parts are complex numbers nested deeply. Each case
;;; runs on an actor thread (see outcome).

(import (curry sync))   ; semaphores, to wait for the actor that runs each case

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(define env (interaction-environment))
(define depth 200000)
(define (nest n f x) (if (= n 0) x (nest (- n 1) f (f x))))

;; Runs the thunk on an actor thread and returns 'overflow when it raises a
;; stack-overflow condition, else the code of what it raised or its value.
;; An actor's stack has a fixed size, so the result does not depend on the
;; stack limit of the process (ctest raises it to 64 MB, where some of these
;; cases would complete instead of overflowing).
(define (outcome thunk)
  (let ((sem (make-semaphore 0)) (result #f))
    (spawn (lambda ()
             (set! result
                   (guard (e ((and (error-object? e)
                                   (eq? (error-object-code e) 'stack-overflow))
                              'overflow)
                             ((error-object? e) (error-object-code e))
                             (#t 'other))
                     (thunk)))
             (sem-post! sem)))
    (sem-wait! sem)
    result))

(define (deep-eval label build)
  (check label (outcome (lambda () (eval (build) env))) 'overflow))

;; 1. The compiler.
(deep-eval "nested if" (lambda () (nest depth (lambda (b) (list 'if #t b 0)) 1)))
(deep-eval "nested and" (lambda () (nest depth (lambda (b) (list 'and #t b)) 1)))
(deep-eval "nested set!" (lambda () (list 'lambda '(a) (nest depth (lambda (b) (list 'set! 'a b)) 1))))
(deep-eval "nested begin in a lambda body (#511)"
           (lambda () (list 'lambda '() (nest depth (lambda (b) (list 'begin b)) 1))))
(deep-eval "nested let" (lambda () (nest depth (lambda (b) (list 'let '((a 1)) b)) 1)))
(deep-eval "nested cond" (lambda () (nest depth (lambda (b) (list 'cond (list #t b))) 1)))
(deep-eval "nested let-values"
           (lambda () (nest depth (lambda (b) (list 'let-values '(((a) (values 1))) b)) 1)))
(deep-eval "deep quasiquote" (lambda () (list 'quasiquote (nest depth list 1))))
(deep-eval "deep quasiquote with unquote-splicing"
           (lambda () (list 'quasiquote
                            (nest depth (lambda (b) (list 'a (list 'unquote-splicing (list 'list b)))) 1))))
(deep-eval "nested begin in define-library"
           (lambda () (list 'define-library '(stack-audit-lib)
                            (nest depth (lambda (b) (list 'begin b)) '(define z 1)))))

;; 2. A macro that expands to itself (#510): the overflow during expansion
;;    is deferred to run time, like any other expansion error.
(define-syntax self-loop (syntax-rules () ((_ x) (self-loop x))))
(check "a self-recursive macro"
       (outcome (lambda () ((eval '(lambda () (if #t (self-loop 1))) env))))
       'overflow)

;; 3. Complex numbers whose parts are complex, nested deeply.
(define z (let loop ((i 0) (z 1)) (if (= i 300000) z (loop (+ i 1) (make-rectangular z 1)))))
(for-each
 (lambda (op)
   (check (string-append "nested complex: " (car op)) (outcome (cdr op)) 'overflow))
 (list (cons "+" (lambda () (+ z z)))
       (cons "-" (lambda () (- z)))
       (cons "*" (lambda () (* z z)))
       (cons "/" (lambda () (/ z 2)))
       (cons "expt" (lambda () (expt z 2)))
       (cons "square" (lambda () (square z)))
       (cons "asin" (lambda () (asin z)))
       (cons "acos" (lambda () (acos z)))
       (cons "atan" (lambda () (atan z)))
       (cons "zero?" (lambda () (zero? z)))
       (cons "exact?" (lambda () (exact? z)))
       (cons "inexact?" (lambda () (inexact? z)))
       (cons "finite?" (lambda () (finite? z)))
       (cons "eqv?" (lambda () (eqv? z (make-rectangular z 1))))))

;; 3b. Quantum values whose states are quantum values, nested deeply: the
;;     arithmetic recurses through quantum_map_fn's function pointer.
(define q (nest 300000 (lambda (v) (superpose (list (cons 1 v)))) 1))
(check "nested quantum: +" (outcome (lambda () (+ q 1))) 'overflow)
(check "nested quantum: *" (outcome (lambda () (* q 2))) 'overflow)
(check "nested quantum: -" (outcome (lambda () (- q))) 'overflow)

;; 4. append walks its first list in a loop.
(check "append of a long first list"
       (length (append (make-list 2000000 1) '(2)))
       2000001)
(check "append of a circular first list raises"
       (let ((c (list 1 2))) (set-cdr! (cdr c) c)
         (guard (e (#t 'raised)) (append c '(3))))
       'raised)
(check "append of an improper first list raises"
       (guard (e (#t 'raised)) (append '(1 . 2) '(3)))
       'raised)
(check "append still shares its last argument"
       (let* ((tail (list 3 4)) (r (append '(1 2) tail))) (eq? (cddr r) tail))
       #t)

;; 5. The interpreter works afterwards.
(check "still works" (eval '(let loop ((i 0)) (if (= i 10) i (loop (+ i 1)))) env) 10)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
