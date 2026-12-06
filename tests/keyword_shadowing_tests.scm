;;; A special form's name bound as a local variable or local macro is that
;;; binding inside its scope, not the special form (#557, R7RS 7.1). The
;;; forms the compiler builds itself (for case, guard, do, quasiquote, ...)
;;; keep their meaning whatever the user's locals are called.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

;; 1. The issue's examples.
(define (f1 apply) (apply 1 2))
(check "apply" (f1 list) '(1 2))
(define (f2 when) (when 5))
(check "when" (f2 (lambda (x) (* x 2))) 10)
(define (f3 values) (values 5))
(check "values" (f3 (lambda (x) (* x 3))) 15)
(define (f4 u) (u #f 2))
(check "Akkadian u (and)" (f4 list) '(#f 2))
(define (f5) (define (receive a b) (+ a b)) (receive 1 2))
(check "internal define named receive" (f5) 3)

;; 2. Other keywords and binders.
(define (f6 if) (if 1 2 3))
(check "if" (f6 list) '(1 2 3))
(check "let, lambda, quote as parameters"
       ((lambda (let lambda quote) (let (lambda (quote 1)))) list list list)
       '(((1))))
(check "set!, define, begin as parameters"
       ((lambda (set! define begin) (begin (set! 1) (define 2))) list list list)
       '((1) (2)))
(check "let-bound and" (let ((and list)) (and 1 #f)) '(1 #f))
(check "named let called do" (let do ((i 0)) (if (< i 3) (do (+ i 1)) i)) 3)
(check "captured by a closure" (((lambda (when) (lambda () (when 1))) list)) '(1))
(check "local macro named when"
       (let-syntax ((when (syntax-rules () ((_ x) (list 'macro x))))) (when 1))
       '(macro 1))
(define (f7) (define-syntax unless (syntax-rules () ((_ x) (list 'body x)))) (unless 2))
(check "body macro named unless" (f7) '(body 2))
(define (f8 x) (define (symbolic a) (list 'proc a)) (symbolic x))
(check "internal define named symbolic" (f8 9) '(proc 9))

;; 3. Outside the scope the special form is back.
(define (f9) (list (let ((when list)) (when 1)) (when #t 'special)))
(check "special form outside the scope" (f9) '((1) special))

;; 4. Forms the compiler builds keep working under hostile local names.
(check "case" ((lambda (let cond if quote) (case 3 ((3) 30) (else 0))) 1 2 3 4) 30)
(check "case with =>" ((lambda (let if) (case 3 ((3) => -) (else 0))) 1 2) -3)
(check "do" ((lambda (lambda if set!) (do ((i 0 (+ i 1))) ((= i 3) i))) 1 2 3) 3)
(check "guard" ((lambda (lambda let if set! quote)
                  (guard (e ((number? e) e)) (raise 7))) 1 2 3 4 5) 7)
(check "guard re-raise"
       (guard (o (#t (list 'outer o)))
         ((lambda (lambda if) (guard (e ((string? e) e)) (raise 'deep))) 1 2))
       '(outer deep))
(check "let-values" ((lambda (lambda call-with-values)
                       (let-values (((a b) (values 1 2))) (+ a b))) 1 2) 3)
(check "define-values" ((lambda (lambda set! define)
                          (let () (define-values (a b) (values 1 2)) (+ a b))) 1 2 3) 3)
(check "receive" ((lambda (lambda call-with-values)
                    (receive (a . r) (values 1 2 3) (list a r))) 1 2) '(1 (2 3)))
(check "parameterize" (let ((p (make-parameter 1)))
                        ((lambda (lambda) (parameterize ((p 2)) (p))) 0)) 2)
(check "delay" ((lambda (lambda) (force (delay (+ 1 2)))) 0) 3)
(check "quasiquote" ((lambda (quote) `(a ,quote)) 5) '(a 5))
(check "record type" ((lambda (lambda quote)
                        (let () (define-record-type p (mk a) p? (a pa)) (pa (mk 4)))) 1 2) 4)
(define-syntax sc-or2
  (lambda (s) (syntax-case s () ((_ a b) #'(let ((t a)) (if t t b))))))
(check "syntax-case macro" ((lambda (unrelated) (sc-or2 #f unrelated)) 6) 6)

;; 5. eval.
(check "eval" ((eval '(lambda (when) (when 3)) (interaction-environment)) -) -3)
;; 6. Review: generated cond and let*, with-syntax, the inliner, the prescan.
(check "guard variable named cond" (guard (cond (#t (list 'caught cond))) (raise 1)) '(caught 1))
(check "local cond around guard" ((lambda (cond) (guard (e (#t e)) (raise 1))) 2) 1)
(define (r1) (let* ((let* 1) (x 2)) (+ let* x)))
(check "let* binding named let*" (r1) 3)
(define (r3 let) (with-syntax ((a 1)) #'a))
(check "with-syntax under a local let" (syntax->datum (r3 0)) 1)
(define x6 'global)
(define (r4) (let ((h (lambda (quote) (quote x6)))) (let ((x6 'local)) (h (lambda (v) v)))))
(check "inliner: parameter named quote" (r4) 'global)
(define (r5)
  (let ((h (lambda () (let loop ((quote (lambda (v) v))) (quote x6)))))
    (let ((x6 'local)) (h))))
(check "inliner: named-let binding named quote" (r5) 'global)
(define (r6) (let ((h (lambda () (define (quote v) v) (quote x6)))) (let ((x6 'local)) (h))))
(check "inliner: internal define named quote" (r6) 'global)
(define (r7)
  (define-syntax define-values (syntax-rules () ((_ . r) (define dummy 0))))
  (define-values (begin) 1)
  (begin (define z 2))
  z)
(check "prescan: a local macro named define-values" (r7) 2)
;; 7. Second review: a bound define, define-values or symbolic in a lambda
;;    the inliner considers is a call, not a definition.
(define x7 10)
(define (s1) (let ((h (lambda (define) (define x7) x7))) (let ((x7 2)) (h (lambda (a) a)))))
(check "inliner: parameter named define" (s1) 10)
(define (s2) (let ((h (lambda (symbolic) (symbolic x7) x7))) (let ((x7 2)) (h (lambda a 0)))))
(check "inliner: parameter named symbolic" (s2) 10)
(define (s3) (let ((h (lambda (define) (let () (define x7 1) x7)))) (let ((x7 2)) (h (lambda a 0)))))
(check "inliner: define parameter, inner body" (s3) 10)
(define (s4)
  (let ((h (lambda () (define-values (define) (values list)) (define x7 3) x7)))
    (let ((x7 2)) (h))))
(check "inliner: body binds define" (s4) 10)
(define (s5) (let ((h (lambda (define) (define)))) (h (lambda () 7))))
(check "call of a parameter named define with no arguments" (s5) 7)
(check "(define) with no operand raises (#segfault)"
       (guard (e (#t 'raised))
         (eval '(let ((h (lambda () (define)))) 1) (interaction-environment)))
       'raised)

;; #566: the LLVM source JIT (curry-jit-eval) honours a local that hides a form.
(check "curry-jit-eval: local if"
       ((curry-jit-eval '(lambda (if) (if 1 2 3))) list) '(1 2 3))
(check "curry-jit-eval: local when"
       ((curry-jit-eval '(lambda (when) (when 5))) (lambda (x) (* x 2))) 10)
(check "curry-jit-eval: real if still works"
       ((curry-jit-eval '(lambda (x) (if x 2 3))) #t) 2)
(check "curry-jit-eval: local let, inner closure captures it"
       (((curry-jit-eval '(lambda (let y) (lambda () (let y y)))) list 5))
       '(5 5))
(check "curry-jit-eval: local and in a named let"
       (curry-jit-eval '(let loop ((n 3) (and (lambda (a b) (+ a b))))
                          (if (= n 0) 0 (and 1 (loop (- n 1) and)))))
       3)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
