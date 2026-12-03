;;; A form with a circular list in it, built at run time and handed to eval
;;; or returned by a macro, raises an error instead of hanging the compiler
;;; (#546): the syntax-case walks over a transformer's result and the
;;; compiler's argument and binding counts stop on a cycle. A circular
;;; constant under quote still works.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(define c (list 1 2))
(set-cdr! (cdr c) c)
(define env (interaction-environment))
(define (outcome form)
  (guard (e ((error-object? e) 'raised) (#t 'raised))
    (let ((r (eval form env))) (if (pair? r) (car r) r))))

;; 1. The issue's case: a procedural macro whose expansion has a circular body.
(define-syntax mk (lambda (form) (list 'lambda '() (cons 'begin c))))
(check "a macro expanding to a lambda with a circular body"
       (outcome '(mk)) 'raised)

;; 2. Through syntax-rules and syntax-case.
(define-syntax sr-begin (syntax-rules () ((_ x) (begin . x))))
(define-syntax sc-begin (lambda (s) (syntax-case s () ((_ x) #'(begin . x)))))
(check "syntax-rules template splicing a circular list" (outcome (list 'sr-begin c)) 'raised)
(check "syntax-case template splicing a circular list" (outcome (list 'sc-begin c)) 'raised)

;; 3. Straight to eval.
(check "a lambda with a circular body" (outcome (list 'lambda '() (cons 'begin c))) 'raised)
(check "a let with a circular body" (outcome (list 'let '() (cons 'begin c))) 'raised)
(check "a call with a circular argument list" (outcome (cons 'list c)) 'raised)
(check "a let with circular bindings"
       (let ((b (list '(x 1)))) (set-cdr! b b) (outcome (list 'let b 'x)))
       'raised)

;; 4. A circular constant is still a constant.
(define-syntax sr-quote (syntax-rules () ((_ x) (quote x))))
(define-syntax sc-quote (lambda (s) (syntax-case s () ((_ x) #'(quote x)))))
(check "quote of a circular list" (outcome (list 'quote c)) 1)
;; A circular list as a macro's argument is refused before the macro runs:
;; most macros walk their arguments, and the check cannot tell one that
;; only quotes it.
(check "a circular list as a syntax-rules argument" (outcome (list 'sr-quote c)) 'raised)
(check "a circular list as a syntax-case argument" (outcome (list 'sc-quote c)) 'raised)
(define-syntax mk-quote (lambda (form) (list 'quote c)))
(check "a procedural macro returning a quoted circular list" (outcome '(mk-quote)) 1)
(define-syntax sc-mk-quote
  (lambda (s) (syntax-case s () ((_) (datum->syntax #'here (list 'quote c))))))
;; datum->syntax has to rebuild its datum, which a cycle makes endless.
(check "datum->syntax of a circular list raises" (outcome '(sc-mk-quote)) 'raised)

;; 4b. Data in case clauses is not checked, and shared structure is walked
;;     once (it used to be walked once per occurrence: exponential).
(define (dag n) (if (= n 0) (list 1) (let ((s (dag (- n 1)))) (list s s))))
(define d30 (dag 30))
(check "case with a shared datum of depth 30"
       (eval (list 'case 1 (list (list d30) 2) '(else 3)) env) 3)
(define-syntax sr-pair? (syntax-rules () ((_ x) (pair? (quote x)))))
(check "a shared structure as a macro argument" (eval (list 'sr-pair? d30) env) #t)
(check "code with shared subforms" (let ((s (list '+ 1 2))) (eval (list 'list s s s) env)) '(3 3 3))
(check "case with a circular datum" (eval (list 'case 5 (list (list c) ''yes) '(else 'no)) env) 'no)
(define deep (let loop ((i 0) (acc 1)) (if (= i 1000000) acc (loop (+ i 1) (list acc)))))
(check "case with a datum a million levels deep" (eval (list 'case 1 (list (list deep) 2) '(else 3)) env) 3)
(define cc (list '(1 one) '(2 two)))
(set-cdr! (cdr cc) cc)
(check "case with a circular clause list" (outcome (cons 'case (cons 1 cc))) 'raised)

;; 4c. A head of quote or case is trusted only in the exact shape of the
;;     form: a case clause body, a do binding or a cond clause that merely
;;     starts with one is still checked as code (#546 re-review).
(define-syntax sr-ell (syntax-rules () ((_ x ...) (list 'x ...))))
(define bad (list (cons 'sr-ell c)))
(check "a case clause body starting with quote" (outcome (list 'case 1 (list '(2) 'quote (car bad)))) 'raised)
(check "a case clause body starting with case" (outcome (list 'case 1 (list '(2) 'case 3 bad))) 'raised)
(check "a do binding named case" (outcome (list 'do (list (list 'case 0 bad)) '(#t 1))) 'raised)
(check "a do binding named quote" (outcome (list 'do (list (list 'quote 0 bad)) '(#t 1))) 'raised)
(check "a cond clause starting with case" (outcome (list 'cond (list 'case 1 bad))) 'raised)
(check "curry-jit-eval of a circular form"
       (guard (e (#t 'raised)) (curry-jit-eval (cons '+ c)))
       'raised)

;; 5. Large but finite forms still compile.
(check "a call with 200 arguments"
       (length (eval (cons 'list (let loop ((i 0) (acc '())) (if (= i 200) acc (loop (+ i 1) (cons i acc)))))
                     env))
       200)
(check "a call with 256 arguments raises cleanly"
       (outcome (cons 'list (let loop ((i 0) (acc '())) (if (= i 256) acc (loop (+ i 1) (cons i acc))))))
       'raised)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
