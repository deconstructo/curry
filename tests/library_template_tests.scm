;;; Macros a library's template writes, used in the program (#1043, #1044,
;;; #1050). Each library is defined inline: its body and its templates are
;;; compiled in its own environment, as a file's would be.

(define-library (lt cl)
  ;; #1043: the template aliases case-lambda, which the library imports from
  ;; (scheme case-lambda); the program does not import it
  (export defcl)
  (import (scheme base) (scheme case-lambda))
  (begin (define-syntax defcl (syntax-rules () ((_ n) (define-syntax n case-lambda))))))

(define-library (lt alias)
  ;; #1044: the template aliases the library's own procedural macro
  (export mk-alias)
  (import (scheme base))
  (begin (define-syntax lt-hid (lambda (x) (syntax-case x () ((_ e) #'(list 'lib-hid e)))))
         (define-syntax mk-alias (syntax-rules () ((_ n) (define-syntax n lt-hid))))))

(define-library (lt top)
  ;; #1050: the template defines a top-level macro, and uses it
  (export defonly defuse defproc)
  (import (scheme base))
  (begin
    (define-syntax defonly (syntax-rules () ((_) (define-syntax lt-helper (syntax-rules () ((_) 1))))))
    (define-syntax defuse
      (syntax-rules () ((_) (begin (define-syntax lt-helper3 (syntax-rules () ((_) 'from-helper3)))
                                   (define (lt-use-helper3) (lt-helper3))))))
    (define-syntax defproc (syntax-rules () ((_) (define-syntax lt-helper4 (lambda (x) ''from-helper4)))))))

(define-library (lt sees)
  ;; a library's own body still sees none of the program's macros (#1038)
  (export lt-sees)
  (import (scheme base))
  (begin (define (lt-sees) (guard (e (#t 'not-seen)) (lt-program-mac)))))

(import (scheme base) (scheme write) (scheme eval) (scheme repl) (scheme process-context)
        (lt cl) (lt alias) (lt top) (lt sees))

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(defcl lt-n)
(check "#1043: an alias of the library's case-lambda" ((lt-n ((a) (list 'one a)) ((a b) 'two)) 1) '(one 1))
(check "#1043: both clauses" ((lt-n ((a) 'one) ((a b) (list 'two a b))) 1 2) '(two 1 2))

;; the program's own macro of the same name does not capture the alias
(define-syntax lt-hid (syntax-rules () ((_ e) (list 'program-hid e))))
(mk-alias lt-hh)
(check "#1044: the library's own procedural macro" (lt-hh 9) '(lib-hid 9))
(check "#1044: through eval" (eval '(lt-hh 10) (interaction-environment)) '(lib-hid 10))
(check "#1044: the program's macro is still its own" (lt-hid 11) '(program-hid 11))

(defonly)
(check "#1050: a top-level macro a template defines" (lt-helper) 1)
(defuse)
(check "#1050: used by the template's own definition" (lt-use-helper3) 'from-helper3)
(check "#1050: and by the program, by its name" (lt-helper3) 'from-helper3)
(defproc)
(check "#1050: a procedural one" (lt-helper4) 'from-helper4)

(define-syntax lt-program-mac (syntax-rules () ((_) 'seen)))
(check "#1038 still: a library body does not see the program's macro" (lt-sees) 'not-seen)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (= fail 0) 0 1))
