;;; #557: a top-level definition named like a form hides the form, as R7RS
;;; says a variable definition does. Local bindings are in keyword_shadowing.
;;;
;;; Rules, also written in docs/reference/architecture.md:
;;;  - only the forms in compiler.c's form_name_overridable can be hidden:
;;;    when, unless, delay, delay-force, values, apply, call-with-values,
;;;    parameterize, guard, receive, with-exception-handler, symbolic,
;;;    with-assumptions, define-rule, define-ruleset, define-algebra, defined?.
;;;    Core syntax (if, define, lambda, let, cond, and, ...) stays a form;
;;;  - in a script, a definition hides the name in the forms compiled after
;;;    it, and in its own body; in a library body, in the whole body;
;;;  - the definition is per environment: another library is not affected.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

;; Forms compiled before the definition keep the form's meaning.
(define (before-define) (unless #f 7))
(check "unless before its definition is the form" (before-define) 7)

;; 1. The issue's examples, as top-level definitions.
(define (when x) (* x 2))
(check "when defined at top level" (when 5) 10)
(define (apply f a b) (f a b))
(check "apply defined at top level" (apply list 1 2) '(1 2))
(define (values x) (* x 3))
(check "values defined at top level" (values 5) 15)

;; 2. Also inside the definition's own body and in nested code.
(define (unless n) (if (= n 0) 'done (unless (- n 1))))
(check "recursive call of a redefined form name" (unless 3) 'done)
(check "inside a lambda" ((lambda (x) (when x)) 4) 8)
(check "the earlier form is unchanged" (before-define) 7)   ; compiled before

;; 3. Through eval in the global environment.
(check "eval after the definition"
       (eval '(when 6) (interaction-environment)) 12)

;; 4. Core syntax stays a form even when a variable of that name is defined.
(define (if a b c) 'variable-if)
(check "if stays a form" (if #t 1 2) 1)
(define (let a) 'variable-let)
(check "let stays a form" (let ((x 1)) x) 1)

;; 5. Libraries: the definition is per library, and the whole body sees it.
(define-library (t shadow-a)
  (export use-values use-when)
  (import (scheme base))
  (begin
    (define (use-values) (values 1))          ; before the definition below
    (define (values x) (list 'mine x))
    (define (use-when) (when 5))
    (define (when x) (* x 10))))
(define-library (t shadow-b)
  (export use-values-b)
  (import (scheme base))
  (begin (define (use-values-b) (call-with-values (lambda () (values 1 2)) list))))
(import (t shadow-a) (t shadow-b))
(check "library: values defined later in the body" (use-values) '(mine 1))
(check "library: when defined later in the body" (use-when) 50)
(check "another library keeps the form" (use-values-b) '(1 2))

;; 6. A define inside a nested begin is also seen before the body runs.
(define-library (t shadow-c)
  (export use-delay)
  (import (scheme base))
  (begin
    (define (use-delay) (delay 3))
    (begin (define (delay x) (list 'mine-delay x)))))
(import (t shadow-c))
(check "library: a define in a nested begin hides the form for the body"
       (use-delay) '(mine-delay 3))

;; 7. A procedure that captures a variable, when the hidden name's operands
;;    are read as a call (the closedness scan agrees with the compiler).
(define (guard e . rest) (list 'g e rest))
(define (capture-through-guard x) (lambda () (guard x 1 2)))
(check "a hidden guard is a call: its first operand is a captured variable"
       ((capture-through-guard 5)) '(g 5 (1 2)))

;; 8. Importing a variable that a library defined under the name of a form
;;    hides the form in the importing environment too.
(define-library (t shadow-d)
  (export receive)
  (import (scheme base))
  (begin (define (receive a b c) (list 'recv a b c))))
(import (t shadow-d))
(check "an imported variable hides the form" (receive 1 2 3) '(recv 1 2 3))

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
