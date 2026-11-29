;;; What only eval() provides today (phase B2, docs/thoughts/eval-elimination-b2-2026-11-29.md).
;;; Every check here must give the same result after the tree-walker is gone:
;;; `eval` in the global and in other environments, `load` of a file with
;;; macros and internal defines, `import` and `define-library` through `eval`,
;;; a module file loaded from the module path, errors from evaluated code, and
;;; the stack guard for deep non-tail recursion in evaluated code.

(import (scheme base) (scheme eval) (scheme load))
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

;;; eval in the global environment
(check "eval arithmetic" (eval '(+ 1 2 3) (interaction-environment)) 6)
(check "eval define then use" (begin (eval '(define ev-x 41) (interaction-environment)) (eval '(+ ev-x 1) (interaction-environment))) 42)
(check "eval lambda value" ((eval '(lambda (a) (* a a)) (interaction-environment)) 7) 49)
(check "eval let loop" (eval '(let loop ((i 0) (s 0)) (if (= i 100) s (loop (+ i 1) (+ s i)))) (interaction-environment)) 4950)
(check "eval define-syntax then use"
       (begin (eval '(define-syntax ev-inc (syntax-rules () ((_ v) (+ v 1)))) (interaction-environment))
              (eval '(ev-inc 9) (interaction-environment))) 10)
(check "eval define-record-type"
       (begin (eval '(define-record-type ev-pt (make-ev-pt a b) ev-pt? (a ev-a) (b ev-b)) (interaction-environment))
              (eval '(ev-b (make-ev-pt 1 2)) (interaction-environment))) 2)
(check "eval call/cc escape" (eval '(+ 1 (call/cc (lambda (k) (k 10) 99))) (interaction-environment)) 11)
;; The trace is a global: evaluated code cannot see the test's locals.
(define ev-trace '())
(check "eval dynamic-wind order"
       (begin
         (eval '(dynamic-wind (lambda () (set! ev-trace (cons 'in ev-trace)))
                              (lambda () (set! ev-trace (cons 'body ev-trace)))
                              (lambda () (set! ev-trace (cons 'out ev-trace))))
               (interaction-environment))
         (reverse ev-trace))
       '(in body out))
(check "eval guard catches raise" (eval '(guard (e (#t (list 'caught e))) (raise 'boom)) (interaction-environment)) '(caught boom))
(check "eval raises on unbound variable" (raises? (lambda () (eval 'ev-no-such-variable (interaction-environment)))) #t)
(check "eval raises on a syntax error" (raises? (lambda () (eval '(if) (interaction-environment)))) #t)
(check "eval error object message"
       (guard (e ((error-object? e) (error-object-message e))) (eval '(error "oops" 1) (interaction-environment)))
       "oops")

;;; (R7RS `environment` is not defined yet, so eval is only tested with
;;; (interaction-environment); see the issue linked from the B2 note.)

;;; load of a file: macros, internal defines, state
(load "fixtures/eval_contract/loaded.scm")
(check "load defines a value computed with an internal define" loaded-value 11)
(check "load: a macro defined in the file is used by a later form" (loaded-bump!) 2)
(check "load: state survives between calls" (loaded-bump!) 4)

;;; load inside a guard: a raise in the file leaves the loader usable
(check "load of a missing file raises" (raises? (lambda () (load "fixtures/eval_contract/no-such-file.scm"))) #t)
(check "load still works after a failed load" (begin (load "fixtures/eval_contract/loaded.scm") loaded-value) 11)

;;; import and define-library through eval
(check "eval import" (begin (eval '(import (srfi 1)) (interaction-environment)) (eval '(fold + 0 '(1 2 3)) (interaction-environment))) 6)
(check "eval define-library then import it"
       (begin
         (eval '(define-library (ev lib)
                  (import (scheme base))
                  (export ev-twice)
                  (begin (define (ev-twice n) (* 2 n))))
               (interaction-environment))
         (eval '(import (ev lib)) (interaction-environment))
         (eval '(ev-twice 21) (interaction-environment)))
       42)
(check "a library body does not leak its private names"
       (raises? (lambda () (eval '(begin (define-library (ev priv)
                                           (import (scheme base))
                                           (export pub)
                                           (begin (define hidden 1) (define pub 2)))
                                         (import (ev priv))
                                         hidden)
                                 (interaction-environment))))
       #t)
(check "an exported macro works after import"
       (begin
         (eval '(define-library (ev mac)
                  (import (scheme base))
                  (export ev-unless)
                  (begin (define-syntax ev-unless (syntax-rules () ((_ c b) (if c #f b))))))
               (interaction-environment))
         (eval '(import (ev mac)) (interaction-environment))
         (eval '(ev-unless #f 5) (interaction-environment)))
       5)

;;; a library with import filters
(check "import with only/rename"
       (begin (eval '(import (only (srfi 1) filter) (rename (srfi 1) (reduce ev-reduce))) (interaction-environment))
              (eval '(ev-reduce + 0 (filter odd? '(1 2 3 4 5))) (interaction-environment)))
       9)

;;; a module from the module path (Scheme file module)
(check "import of a Scheme module from the module path"
       (begin (eval '(import (curry sexagesimal)) (interaction-environment))
              (eval '(procedure? rational->sexagesimal) (interaction-environment)))
       #t)

;;; stack guard in evaluated code
(check "deep non-tail recursion in eval raises a catchable condition"
       (guard (e (#t 'overflow))
         (eval '(let down ((n 0)) (if (= n 100000000) 0 (+ 1 (down (+ n 1))))) (interaction-environment)))
       'overflow)
(check "interpreter works after the overflow" (eval '(+ 1 1) (interaction-environment)) 2)

;;; evaluated closures called from primitives
(check "evaluated lambda through map, vector-map, apply"
       (let ((f (eval '(lambda (x) (* x 3)) (interaction-environment))))
         (list (map f '(1 2 3)) (vector->list (vector-map f #(1 2))) (apply f '(5))))
       '((3 6 9) (3 6) 15))
(check "evaluated closure in a parallel map (above the threshold)"
       (let ((f (eval '(lambda (x) (+ x 1)) (interaction-environment))))
         (apply + (map f (iota 100))))
       5050)

;;; Compiled eval raises on a malformed form (B2 step 6): the compiler reports a
;;; syntax error as a raised condition, not a message on stderr and a void.
(for-each
  (lambda (form)
    (check (list "malformed form raises:" form)
           (raises? (lambda () (eval form (interaction-environment)))) #t))
  '((when . 1) (let ((x 1)) . 2) (cond (1 . 2)) (case 1 ((1) . 2)) (set! 1 2)
    (do () (#t . 2)) (lambda () . 5) (define-values (a)) (quasiquote) (guard (e 1))
    (if #t (and 1 . 2)) (if #t (let loop ((i 0)) . 5)) (define (5 x) 1) (define ((f a) b) 1)))
(check "the interpreter works after those errors" (eval '(+ 1 1) (interaction-environment)) 2)
(check "eval inside an eval'd form restores nothing it did not set"
       (eval '(+ 1 (eval '(* 2 3) (interaction-environment))) (interaction-environment)) 7)
(check "an else clause with no body is allowed"
       (eval '(guard (e (else)) (raise 1)) (interaction-environment)) (if #f #f))

;;; define-syntax and define-algebra with a name known only at run time, run from
;;; compiled code (they used to go through tree-eval)
(define-syntax ct-twice (syntax-rules () ((_ e) (begin e e))))
(define ct-n 0)
(ct-twice (set! ct-n (+ ct-n 1)))
(check "define-syntax at top level of compiled code, used by the next form" ct-n 2)
(define-syntax ct-proc (lambda (stx) (syntax-case stx () ((_ a) #'(* a 10)))))
(check "define-syntax with a procedural transformer" (ct-proc 4) 40)
(define ct-name (string->symbol "ct-dyn-op"))
(define-algebra ct-name #:commutative? #t)
(check "define-algebra with a name computed at run time binds that name"
       (procedure? (eval 'ct-dyn-op (interaction-environment))) #t)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
