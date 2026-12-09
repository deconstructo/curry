;;; A collection in the middle of a compile must not change the program (#570).
;;; The compiler's tree holds lists that nothing else refers to; they were in
;;; memory the collector did not scan, so a `let` further on could end up with
;;; another variable's name ("unbound variable: existing" in toml, about one
;;; CI run in many). `churn` collects, then allocates lists shaped like the
;;; ones lost, while the branch after it is lowered but not yet compiled.

(import (scheme base) (scheme write) (scheme process-context))

(define-syntax churn
  (lambda (stx)
    (do ((i 0 (+ i 1))) ((= i 10))
      (gc)
      (do ((j 0 (+ j 1))) ((= j 20000)) (list 'wrong)))
    (syntax 0)))

(define failures 0)
(define (check name got expected)
  (unless (equal? got expected)
    (set! failures (+ failures 1))
    (display "FAIL: ") (display name)
    (display " got ") (write got)
    (display " expected ") (write expected) (newline)))

(define (in-let x)
  (if x (churn) (let ((existing 5)) (let ((unused 2)) existing))))
(define (in-let* x)
  (if x (churn) (let* ((a 1) (b (+ a 1))) (list a b))))
(define (in-letrec x)
  (if x (churn) (letrec ((e? (lambda (n) (if (= n 0) 'yes (e? (- n 1)))))) (e? 4))))
(define (in-named-let x)
  (if x (churn) (let loop ((i 0) (acc '())) (if (= i 3) acc (loop (+ i 1) (cons i acc))))))
(define (in-nested x)
  (if x
      (churn)
      (let ((key 'k) (rest '(r)))
        (let ((existing (list key rest)))
          (cond ((not existing) #f) (else existing))))))

(check "let" (in-let #f) 5)
(check "let*" (in-let* #f) '(1 2))
(check "letrec" (in-letrec #f) 'yes)
(check "named let" (in-named-let #f) '(2 1 0))
(check "nested lets" (in-nested #f) '(k (r)))

;;; #600: while a body-local macro's transformer expression runs, the compiler
;;; keeps the names of the enclosing locals and local macros in lists that only
;;; thread-local storage referred to. A collection there freed them, so a
;;; template's reference to an enclosing local was renamed and came out unbound.
(define (local-macro-sees-local y)
  (define-syntax addy
    (begin (churn) (syntax-rules () ((_ a) (+ a y)))))
  (addy 1))
(define (local-macro-sees-macro y)
  (define-syntax twice
    (begin (churn) (syntax-rules () ((_ e) (begin e e)))))
  (define-syntax add-twice
    (begin (churn) (syntax-rules () ((_ a) (twice (+ a y))))))
  (add-twice 1))
(define (let-syntax-sees-local y)
  (let-syntax ((addy (begin (churn) (syntax-rules () ((_ a) (+ a y))))))
    (addy 1)))
(check "local macro refers to an enclosing local" (local-macro-sees-local 5) 6)
(check "local macro refers to another local macro" (local-macro-sees-macro 5) 6)
(check "let-syntax refers to an enclosing local" (let-syntax-sees-local 5) 6)

(if (= failures 0)
    (begin (display "compiler gc tests passed") (newline))
    (exit 1))
