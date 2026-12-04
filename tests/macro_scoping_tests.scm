;;; Which binding a name in operator position refers to when a macro and a
;;; variable share the name: the innermost binding decides.
;;;
;;; #507: a local variable or parameter hides a global macro of the same
;;;       name (the compiler used to look for a macro first and never at
;;;       the local variables), and a library's own definition hides a
;;;       global macro.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(define-syntax m (syntax-rules () ((_) 'global)))
(define-syntax m-case (lambda (s) (syntax-case s () ((_) #''global-case))))
(define-syntax def-zz (syntax-rules () ((_) (define zz 1))))

;;; ── #507 ───────────────────────────────────────────────────────────────

;; 1. The issue's examples: an internal define and a parameter.
(define (h) (define (m) 'proc) (m))
(define (k m) (m))
(check "internal define hides a global macro" (h) 'proc)
(check "parameter hides a global macro" (k (lambda () 'param)) 'param)
(check "parameter hides a global syntax-case macro"
       ((lambda (m-case) (m-case)) (lambda () 'param)) 'param)

;; 2. let, let*, letrec, named let, do, lambda rest parameter.
(check "let" (let ((m (lambda () 'let))) (m)) 'let)
(check "let*" (let* ((x 1) (m (lambda () x))) (m)) 1)
(check "letrec" (letrec ((m (lambda () 'letrec))) (m)) 'letrec)
(check "named let" (let m ((i 0)) (if (= i 3) i (m (+ i 1)))) 3)
(check "do variable"
       (do ((m (lambda () 'do)) (i 0 (+ i 1))) ((= i 1) (m))) 'do)
(check "rest parameter" ((lambda m (length m)) 1 2 3) 3)
(check "define-values" (let () (define-values (m n) (values (lambda () 'dv) 2)) (m)) 'dv)

;; 3. A variable of an enclosing procedure, reached as an upvalue.
(define (outer m) (lambda () (m)))
(check "captured parameter" ((outer (lambda () 'up))) 'up)
(define (outer2) (define (m) 'up2) (lambda () (lambda () (m))))
(check "captured internal define, two levels" (((outer2))) 'up2)

;; 4. Local macros and local variables: the inner one wins either way.
(check "let-syntax inside a parameter's scope"
       ((lambda (m) (let-syntax ((m (syntax-rules () ((_) 'local)))) (m))) 1)
       'local)
(check "let inside let-syntax"
       (let-syntax ((m (syntax-rules () ((_) 'local))))
         (let ((m (lambda () 'inner))) (m)))
       'inner)
(check "let-syntax, let, let-syntax"
       (let-syntax ((m (syntax-rules () ((_) 'local1))))
         (let ((m (lambda () 'var)))
           (let-syntax ((m (syntax-rules () ((_) 'local2))))
             (m))))
       'local2)
(check "local macro, then a lambda with that parameter"
       (let-syntax ((m (syntax-rules () ((_) 'local))))
         ((lambda (m) (m)) (lambda () 'param)))
       'param)
(check "local variable hides an enclosing body's define-syntax"
       (let ()
         (define-syntax m2 (syntax-rules () ((_) 'local)))
         ((lambda (m2) (m2)) (lambda () 'param)))
       'param)
(check "the global macro outside the local scope still works"
       (list (m) (let ((m (lambda () 'x))) (m)) (m))
       '(global x global))

;; 5. A body variable named like a global macro that expands to a define:
;;    the body prescan must not expand the use (it would reserve zz, or
;;    report a definition after an expression).
(define (j6 def-zz) (display "") (def-zz))
(check "parameter named like a define-producing macro"
       (j6 (lambda () 'called)) 'called)
(define (j7) (define (def-zz) 'called) (display "") (def-zz))
(check "internal define named like a define-producing macro" (j7) 'called)
(define (j8) (begin (define (def-zz) 'in-begin)) (display "") (def-zz))
(check "define inside a body-level begin" (j8) 'in-begin)

;; 6. Through eval.
(check "eval: parameter hides a global macro"
       ((eval '(lambda (m) (m)) (interaction-environment)) (lambda () 'ev))
       'ev)

;; 7. A library's own definition hides a global macro of the same name.
(define-syntax lib-m (syntax-rules () ((_) 'global)))
(eval '(define-library (macro-scoping-507)
         (import (scheme base))
         (export call-lib-m)
         (begin
           (define (lib-m) 'library)
           (define (call-lib-m) (lib-m))))
      (interaction-environment))
(eval '(import (macro-scoping-507)) (interaction-environment))
(check "library definition hides a global macro"
       (eval '(call-lib-m) (interaction-environment)) 'library)

;; 8. Quoted and data uses are unaffected.
(check "quote" (let ((m 1)) '(m)) '(m))
(check "global macro at top level" (m) 'global)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
