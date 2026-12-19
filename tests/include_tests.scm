;;; include, include-ci and syntax-error outside define-library (R7RS 4.1.7,
;;; 4.3.3; #779). The data files are in include_data/, found from the
;;; directory of this file.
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
(define (raises? thunk) (guard (e (#t #t)) (thunk) #f))
(define (message-of thunk)
  (guard (e ((error-object? e) (error-object-message e)) (#t 'other)) (thunk) 'no-error))

;; ---- include
(include "include_data/defs.scm")
(check "definitions from an included file" (list included-value (included-double 4)) '(44 8))
(check "a macro defined in the file was used by it" included-value 44)

(include "include_data/second.scm" "include_data/expr.scm")
(check "several files" second-value 'second)
(check "the value is that of the last form"
  (let () (define v (begin (include "include_data/expr.scm"))) v) 12)

(include "include_data/nested.scm")
(check "an include in an included file is found from that file's directory" nested-value 11)

(check "include in an expression"
  (let ((r (begin (include "include_data/expr.scm")))) r) 12)
(check "include in a lambda body"
  ((lambda () (include "include_data/expr.scm"))) 12)
(check "a missing file raises" (raises? (lambda () (eval '(include "include_data/nope.scm") (interaction-environment)))) #t)
(check "a file with a read error raises"
  (raises? (lambda () (eval '(include "include_data/bad.scm") (interaction-environment)))) #t)
(check "a name that is not a string"
  (raises? (lambda () (eval '(include 5) (interaction-environment)))) #t)
(check "no file name"
  (raises? (lambda () (eval '(include) (interaction-environment)))) #t)

;; ---- include-ci
(include-ci "include_data/folded.scm")
(check "include-ci folds the case of names" foldedname 7)
(check "include-ci folds symbols" result-of-folded '(abc 7))
(include "include_data/caseful.scm")
(check "include keeps the case" CasefulName 8)

;; ---- syntax-error
(define-syntax only-one
  (syntax-rules ()
    ((_ x) x)
    ((_ . rest) (syntax-error "only-one takes one argument" rest))))
(check "a macro that is used correctly" (only-one 5) 5)
(check "syntax-error in an expansion raises when it is compiled"
  (message-of (lambda () (eval '(only-one 1 2) (interaction-environment))))
  "only-one takes one argument")
(check "syntax-error is raised in a branch that is not taken"
  (message-of (lambda () (eval '(if (zero? 1) (only-one 1 2) 3) (interaction-environment))))
  "only-one takes one argument")
(check "the irritants are the forms"
  (guard (e ((error-object? e) (error-object-irritants e)))
    (eval '(only-one 1 2) (interaction-environment)))
  '((1 2)))
(check "syntax-error needs a string"
  (raises? (lambda () (eval '(syntax-error 5) (interaction-environment)))) #t)
(check "a macro whose rule that does not use syntax-error is unaffected"
  (let-syntax ((m (syntax-rules () ((_) 1)))) (m)) 1)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
