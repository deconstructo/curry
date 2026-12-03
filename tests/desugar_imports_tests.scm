;;; Special forms the compiler rewrites into procedure calls work in a
;;; define-library that imports little or nothing (#526), and a user binding
;;; of the plain name does not change what they call. The calls use %-names
;;; (%memv, %cons, %list, %append, %parameterize, %define-syntax!,
;;; %make-record-type, ...), and a load of a %-name the library does not bind
;;; falls back to the core.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

;; 1. A library that imports only a handful of names.
(define-library (desugar small)
  (import (only (scheme base) define raise make-parameter symbol? list))
  (export run-case run-guard run-qq run-param run-macro run-record run-values)
  (begin
    (define p (make-parameter 1))
    (define-syntax twice (syntax-rules () ((_ e) (list e e))))
    (define-record-type pt (mk x) pt? (x px))
    (define (run-case k) (case k ((1) 'one) ((2 3) 'two-three) ((4) => symbol?) (else 'other)))
    (define (run-guard) (guard (e ((symbol? e) e)) (raise 'boom)))
    (define (run-qq x) `(a ,x ,@(list 1 2) (nested ,x) . tail))
    (define (run-param) (list (p) (parameterize ((p 2)) (p)) (p)))
    (define (run-macro) (twice 7))
    (define (run-record) (px (mk 5)))
    (define (run-values) (let-values (((a b) (values 1 2))) (list a b)))))
(import (desugar small))
(check "case" (map run-case '(1 3 4 9)) '(one two-three #f other))
(check "guard" (run-guard) 'boom)
(check "quasiquote" (run-qq 'x) '(a x 1 2 (nested x) . tail))
(check "parameterize" (run-param) '(1 2 1))
(check "define-syntax" (run-macro) '(7 7))
(check "define-record-type" (run-record) 5)
(check "let-values" (run-values) '(1 2))

;; 2. A library that imports nothing at all.
(define-library (desugar none)
  (export none-case none-qq)
  (begin
    (define (none-case k) (case k ((a) 1) (else 2)))
    (define (none-qq x) `(,x ,@'(y)))))
(import (desugar none))
(check "case with no imports" (list (none-case 'a) (none-case 'b)) '(1 2))
(check "quasiquote with no imports" (none-qq 'x) '(x y))
(define-library (desugar sym)
  (import (only (scheme base) define))
  (export sym-probe)
  (begin (define (sym-probe) (symbolic zz) zz)))
(import (desugar sym))
(check "symbolic with only define imported" (sym-var? (sym-probe)) #t)

;; 3. The fallback is for %-names only: a core name still needs an import.
(define-library (desugar strict)
  (export use-car)
  (begin (define (use-car x) (car x))))
(import (desugar strict))
(check "car is not reachable without an import"
       (guard (e ((error-object? e) (error-object-code e))) (use-car '(1)))
       'unbound-variable)

;; 3b. Only the names the desugarings call fall back; other %-internals
;;     (raw memory and FFI, writing the global environment, object ids)
;;     stay out of reach of code that imported nothing.
(define bare (environment '(only (scheme base) +)))
(define (bare-code form)
  (guard (e ((error-object? e) (error-object-code e))) (eval form bare)))
(check "%cons falls back" (bare-code '(%cons 1 2)) '(1 . 2))
(check "%define-global! does not" (bare-code '(%define-global! 'car 1)) 'unbound-variable)
(check "car is unchanged" (car '(1)) 1)
(check "%control-depth does not" (bare-code '%control-depth) 'unbound-variable)
(check "%object-id does not" (bare-code '%object-id) 'unbound-variable)
(check "%ffi-load does not" (bare-code '%ffi-load) 'unbound-variable)
(check "defined? agrees with the fallback"
       (eval '`(,(defined? %cons) ,(defined? %define-global!)) bare) '(#t #f))

;; 4. A local variable named like the procedure a form calls.
(check "quasiquote beside a local cons, list and append"
       (let ((cons 'c) (list 'l) (append 'a)) `(,cons ,@(quote (x)) ,list ,append))
       '(c x l a))
(check "case beside a local memv"
       (let ((memv (lambda args #f))) (case 2 ((2) 'found) (else 'missed)))
       'found)

;; 5. A program's own definition of the plain name.
(define (memv . args) #f)
(check "case after a top-level memv" (case 2 ((2) 'found) (else 'missed)) 'found)
(define (cons a b) 'program-cons)
(check "quasiquote after a top-level cons" `(1 ,(+ 1 1)) '(1 2))

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
