;; #781: an import set can be another import set under only, except, rename
;; or prefix, to any depth (R7RS 5.2). These used to raise "invalid library
;; name component". The inner set is applied first, then the outer one.

(import (scheme base) (scheme write) (scheme eval) (scheme char))

(define pass 0) (define fail 0)
(define (check name got want)
  (if (equal? got want) (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1)) (display "FAIL: ") (display name)
             (display " got ") (write got) (display " expected ") (write want) (newline))))
(define (try thunk) (call/cc (lambda (k) (with-exception-handler (lambda (e) (k 'error)) thunk))))
(define (ev form env) (eval form env))

;; fresh environments, so a name bound by one case cannot satisfy another
(define (env-of . specs) (apply environment specs))

;; the two forms from the issue
(check "rename of only"
       (let ((e (env-of '(rename (only (scheme base) car cdr) (car kar)))))
         (ev '(kar '(1 2)) e))
       1)
(check "only of rename"
       (let ((e (env-of '(only (rename (scheme base) (cons kons)) kons))))
         (ev '(kons 1 2) e))
       '(1 . 2))

;; the inner set decides what exists
(check "rename of only: a name only leaves out is not there"
       (let ((e (env-of '(rename (only (scheme base) car cdr) (car kar)))))
         (try (lambda () (ev '(cons 1 2) e))))
       'error)
(check "rename of only: the old name is gone"
       (let ((e (env-of '(rename (only (scheme base) car cdr) (car kar)))))
         (try (lambda () (ev '(car '(1)) e))))
       'error)
(check "rename of only: the other name stays"
       (let ((e (env-of '(rename (only (scheme base) car cdr) (car kar)))))
         (ev '(cdr '(1 2)) e))
       '(2))
(check "only of rename: the old name is gone"
       (let ((e (env-of '(only (rename (scheme base) (cons kons)) cons))))
         (try (lambda () (ev '(cons 1 2) e))))
       'error)
(check "only of rename: a name not listed is not there"
       (let ((e (env-of '(only (rename (scheme base) (cons kons)) kons))))
         (try (lambda () (ev '(car '(1)) e))))
       'error)

;; other combinations and three layers
(check "prefix of only"
       (let ((e (env-of '(prefix (only (scheme base) car) p:))))
         (ev '(p:car '(7)) e))
       7)
(check "except of prefix"
       (let ((e (env-of '(except (prefix (scheme char) c:) c:char-upcase))))
         (list (ev '(c:char-downcase #\A) e)
               (try (lambda () (ev '(c:char-upcase #\a) e)))))
       '(#\a error))
(check "rename of prefix of only"
       (let ((e (env-of '(rename (prefix (only (scheme base) car) p:) (p:car first)))))
         (ev '(first '(9)) e))
       9)
(check "single layers still work"
       (let ((e (env-of '(only (scheme base) car)) ))
         (ev '(car '(5)) e))
       5)

;; a library with an export list
(define-library (test import-sets)
  (import (scheme base))
  (export alpha beta)
  (begin (define alpha 1) (define beta 2)))
(check "rename of only, user library"
       (let ((e (env-of '(rename (only (test import-sets) alpha) (alpha a)))))
         (list (ev 'a e) (try (lambda () (ev 'beta e)))))
       '(1 error))

;; an import in a library body
(define-library (test import-sets-user)
  (import (rename (only (scheme base) car define-record-type) (car kar)))
  (export first-of)
  (begin (define (first-of l) (kar l))))
(import (test import-sets-user))
(check "nested set in a define-library import" (first-of '(4 5)) 4)

;; bad sets still raise
(check "no base library" (try (lambda () (env-of '(only)))) 'error)
(check "unknown base library" (try (lambda () (env-of '(only (no such library) x)))) 'error)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1))
