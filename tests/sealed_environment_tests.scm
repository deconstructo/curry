;;; An environment from (environment ...), (null-environment 5) or
;;; (scheme-report-environment 5) is fixed once made (#787): code evaluated in it
;;; could import (scheme repl) and reach the global environment through
;;; interaction-environment, so (environment ...) was not a sandbox.
(import (scheme base) (scheme write) (scheme process-context)
        (scheme eval) (scheme repl) (scheme r5rs))

(define pass 0)
(define fail 0)
(define (check name got want)
  (if (equal? got want)
      (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display name)
             (display " got ") (write got)
             (display " want ") (write want) (newline))))
(define (try expr env) (guard (e (#t 'raised)) (eval expr env)))

(define sandbox (environment '(only (scheme base) + define)))

(check "the escape from the issue"
  (try '(begin (import (scheme repl)) (eval 'car (interaction-environment))) sandbox)
  'raised)
(check "import of another library"
  (try '(import (scheme write)) sandbox) 'raised)
(check "import with the keyword form"
  (try '(import (scheme write) #:only (display)) sandbox) 'raised)
(check "define-library"
  (try '(define-library (evil lib) (import (scheme base)) (export f) (begin (define (f) 1))) sandbox)
  'raised)
(check "nothing was imported by the failed attempts"
  (try 'display sandbox) 'raised)
(check "the same for null-environment"
  (try '(import (scheme base)) (null-environment 5)) 'raised)
(check "the same for scheme-report-environment"
  (try '(import (scheme repl)) (scheme-report-environment 5)) 'raised)

;; What still works.
(check "what it was made with" (try '(+ 1 2) sandbox) 3)
(check "define in it" (begin (eval '(define x 10) sandbox) (try '(+ x 1) sandbox)) 11)
(check "the report environment still has its names" (try '(car '(1 2)) (scheme-report-environment 5)) 1)
(check "the global environment still takes import"
  (try '(begin (import (scheme char)) (char-upcase #\a)) (interaction-environment)) #\A)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
