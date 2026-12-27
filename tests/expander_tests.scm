;;; The new expander, piece 2a (docs/thoughts/expander-design-2026-12-27.md):
;;; core forms, bodies and the renaming of locals. Registered twice in
;;; tests/CMakeLists.txt: `expander` (the old expander, the reference) and
;;; `expander_new` (CURRY_EXPANDER=new). Every check must hold under both.

(import (scheme case-lambda))

(define pass 0)
(define fail 0)
(define (check label result expected)
  (if (equal? result expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write result)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

;; ---- locals named like keywords -------------------------------------
(check "a local named if is a variable"
       (let ((if (lambda (a b c) (list a b c)))) (if 1 2 3)) '(1 2 3))
(check "a parameter named quote"
       ((lambda (quote) (quote 5)) (lambda (x) (* x 2))) 10)
(check "a local named lambda"
       (let ((lambda +)) (lambda 1 2)) 3)
(check "the keyword again outside the local"
       (begin (let ((if list)) (if 1 2 3)) (if #f 'no 'yes)) 'yes)

;; ---- shadowing --------------------------------------------------------
(check "inner shadows outer" ((lambda (x) ((lambda (x) x) 2)) 1) 2)
(check "let* rebinding" (let* ((x 1) (x (+ x 1)) (x (* x 10))) x) 20)
(check "named let: a variable named like the loop"
       (let loop ((loop 3)) loop) 3)
(check "letrec sees itself"
       (letrec ((ev? (lambda (n) (if (= n 0) #t (od? (- n 1)))))
                (od? (lambda (n) (if (= n 0) #f (ev? (- n 1))))))
         (ev? 10))
       #t)
(check "do: steps see the variables"
       (do ((i 0 (+ i 1)) (acc '() (cons i acc))) ((= i 3) acc)) '(2 1 0))
(check "let-values" (let-values (((a b) (values 1 2)) ((c) (values 3))) (list a b c)) '(1 2 3))
(check "let*-values sees earlier"
       (let*-values (((a) (values 1)) ((b) (values (+ a 1)))) (list a b)) '(1 2))
(check "receive" (receive (a . rest) (values 1 2 3) (list a rest)) '(1 (2 3)))

;; ---- bodies --------------------------------------------------------------
(define (body-test)
  (define a 1)
  (begin (define b (+ a 1)))
  (define (c) (* b 10))
  (c))
(check "internal defines, one spliced from begin" (body-test) 20)
(define (forward) (define (f) (g)) (define (g) 'g) (f))
(check "a use before its definition in the body" (forward) 'g)
(define (rest-only) (define (f . xs) xs) (f 1 2))
(check "a define with only a rest parameter" (rest-only) '(1 2))
(define (dv) (define-values (p q) (values 1 2)) (+ p q))
(check "define-values in a body" (dv) 3)

;; ---- derived forms passed through --------------------------------------
(check "cond =>" (cond ((assv 2 '((1 . a) (2 . b))) => cdr) (else 'no)) 'b)
(check "case =>" (case 5 ((1) 'one) (else => (lambda (x) (* x 2)))) 10)
;; Hygiene the old expander lacks: there a local else is still the keyword.
(define new-expander? (equal? (get-environment-variable "CURRY_EXPANDER") "new"))
(when new-expander?
  (check "an else bound locally is a variable"
         (let ((else #f)) (cond (else 'taken) (#t 'not-taken))) 'not-taken))
(check "guard binds its variable"
       (guard (e ((symbol? e) (list 'caught e))) (raise 'boom)) '(caught boom))
(define p (make-parameter 1))
(check "parameterize" (parameterize ((p 2)) (p)) 2)
(check "case-lambda" (let ((f (case-lambda ((x) 'one) ((x y) 'two)))) (f 1 2)) 'two)
(check "quasiquote" (let ((x 1) (l '(2 3))) `(a ,x ,@l (b ,(+ x 1)))) '(a 1 2 3 (b 2)))
(check "nested quasiquote" (let ((x 1)) `(a `(b ,(c ,x)))) '(a `(b ,(c 1))))
(check "quoted data keeps its names" (let ((x 1)) '(x y)) '(x y))
(check "defined? of a local" (let ((zz 1)) (defined? zz)) #t)
(check "set! of a local" (let ((x 1)) (set! x 2) x) 2)

;; ---- macros of the old expander, with renamed locals --------------------
(define (sr-param x)
  (define-syntax add-x (syntax-rules () ((_ y) (+ x y))))
  (add-x 10))
(check "a local macro names the enclosing parameter (#361)" (sr-param 1) 11)
(define-syntax my-let1 (syntax-rules () ((_ v e body) (let ((v e)) body))))
(check "a macro binds a use-site name"
       ((lambda (c) (my-let1 c 5 (+ c 1))) 100) 6)
(define-syntax quote-it (syntax-rules () ((_ x) 'x)))
(check "a macro quotes its operand" (let ((k 1)) (list k (quote-it k2))) '(1 k2))
(define (ls-param m) (let-syntax ((m (syntax-rules () ((_) 'local)))) (m)))
(check "let-syntax shadows a parameter" (ls-param 1) 'local)

;; ---- what the program sees of a local's name ------------------------------
(define (two-params alpha beta) (+ alpha beta))
(check "procedure-arglist gives the source names" (procedure-arglist two-params) '(alpha beta))
(check "an error names the variable as written"
       (guard (e (#t (list (error-object-message e) (error-object-irritants e))))
         (let ((x 1)) (no-such-procedure-here x)))
       (guard (e (#t (list (error-object-message e) (error-object-irritants e)))) (no-such-procedure-here 1)))

;; ---- shapes that must end -------------------------------------------------
(define circ (list 1 2))
(set-cdr! (cdr circ) circ)
(check "a circular form raises"
       (guard (e (#t 'raised)) (eval (cons 'list circ) (interaction-environment))) 'raised)
(check "a quoted circular list is data"
       (car (eval (list 'quote circ) (interaction-environment))) 1)
(define (nest n f x) (if (= n 0) x (nest (- n 1) f (f x))))
(check "lambdas nested 3000 deep"
       (procedure? (eval (nest 3000 (lambda (b) (list 'lambda '() b)) 1)
                         (interaction-environment)))
       #t)

;; ---- the first review's findings (piece 2a) -----------------------------
(check "an included circular form raises"
       (guard (e (#t 'raised))
         (eval '(define (inc-circ) (include "include_data/circular.scm")) (interaction-environment))
         'no-error)
       'raised)
(define (long-let* n)
  (let loop ((i 1) (bs '((x 0))))
    (if (= i n) `(let* ,(reverse bs) x) (loop (+ i 1) (cons '(x (+ x 1)) bs)))))
(check "let* with 1000 bindings of one name" (eval (long-let* 1000) (interaction-environment)) 999)
(define (rec6) (define-record-type pt (fields px py)) (pt-py (make-pt 1 2)))
(check "an R6RS record type in a body" (rec6) 2)
(check "do with an include in its test"
       (do ((i 0 (+ i 1))) ((> i (begin (include "include_data/expr.scm"))) i)) 13)
(define circ2 (list 'c 'd))
(set-cdr! (cdr circ2) circ2)
(check "quasiquote around a circular constant (in a vector: eval refuses a circular list)"
       (let ((t (eval (list 'quasiquote (list 'a (list 'unquote 1) (vector circ2))) (interaction-environment))))
         (list (car t) (cadr t) (car (vector-ref (caddr t) 0))))
       '(a 1 c))
(check "nested quasiquote, unquote at the inner level"
       (let ((y 5)) `(a `(b ,(c ,y) ,z))) '(a `(b ,(c 5) ,z)))

;; ---- known gap until piece 2b (decided 2026-12-27) -------------------------
;; An old-expander macro gets its operands with enclosing locals already
;; renamed, so a quote or a datum the macro makes of one holds the renamed
;; symbol. Under the new expander these give the wrong answer until 2b runs
;; syntax-rules itself; 2b must make them pass and drop the condition.
(define-syntax field-of (syntax-rules () ((_ n) (cons 'n n))))
(define-syntax pass-through (syntax-rules () ((_ e) e)))
(define gap-1 (let ((age 3)) (eq? (car (field-of age)) 'age)))
(define gap-2 (let ((a 1)) (pass-through (case 'a ((a) 'yes) (else 'no)))))
(define gap-3 (let ((a 1)) (eq? (car (pass-through `(a ,a))) 'a)))
(if new-expander?
    (check "known gap (2b): all three still wrong" (list gap-1 gap-2 gap-3) '(#f no #f))
    (check "quoted operand, case datum, quasiquote in a macro use"
           (list gap-1 gap-2 gap-3) '(#t yes #t)))

(newline)
(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1))
