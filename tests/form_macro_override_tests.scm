;;; A program's or library's own define-syntax of a form name that a
;;; definition may take over (when, receive, case-lambda, ...: compiler.c,
;;; form_name_overridable) is that macro from there on, as a define of the
;;; name is a variable (#557). The form won and the macro was ignored.
;;; The registry is fed by the compiler, by %define-syntax! for a run from
;;; the .scc cache, by a library's body scan (modules.c), and by the new
;;; expander's bind_top_macro.
;;;
;;; Also: (scheme case-lambda) renamed or prefixed. case-lambda is a core
;;; form (#866); the library exports a macro that expands to it, since an
;;; import can rename only a binding.

(import (scheme base) (scheme write)
        (rename (scheme case-lambda) (case-lambda cl))
        (prefix (scheme case-lambda) p:))

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(check "a renamed case-lambda" ((cl ((x) x) ((x y) y)) 1) 1)
(check "a prefixed case-lambda" ((p:case-lambda ((x) x) ((x y) y)) 1 2) 2)
(check "the core form before a program's own" ((case-lambda ((a) a)) 1) 1)

(define-library (form-override lib)
  (export f)
  (import (scheme base))
  (begin
    (define-syntax case-lambda
      (syntax-rules () ((_ . c) (lambda args (list 'lib args)))))
    (define f (case-lambda ((a) a)))))
(import (form-override lib))
(check "a library's own case-lambda macro" (f 1) '(lib (1)))
(check "the library's macro is its own" ((case-lambda ((a) a)) 1) 1)

(define-syntax case-lambda
  (syntax-rules () ((_ . c) (lambda args (list 'mine args)))))
(check "a program's own case-lambda macro" ((case-lambda ((a) a)) 1) '(mine (1)))
(define-syntax when (syntax-rules () ((_ . x) 'my-when)))
(check "a program's own when macro" (when #t 1) 'my-when)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
