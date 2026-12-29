;;; Which binding a name in operator position refers to when a macro and a
;;; variable share the name: the innermost binding decides.
;;;
;;; #507: a local variable or parameter hides a global macro of the same
;;;       name (the compiler used to look for a macro first and never at
;;;       the local variables), and a library's own definition hides a
;;;       global macro.
;;; #508: a local macro whose template uses a local macro of an enclosing
;;;       let-syntax or body (the name was renamed as if the template had
;;;       introduced it, and compiled as an unbound variable).
;;; #509: a body-local syntax-case macro that expands to a define (the body
;;;       prescan knew only syntax-rules ones, so no slot was reserved).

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
;;; ── #508 ───────────────────────────────────────────────────────────────

;; 9. The issue's example.
(define (o3)
  (let-syntax ((q (syntax-rules () ((_ v) (begin (define tmp v) tmp)))))
    (define-syntax r (syntax-rules () ((_) (q 3))))
    (r)))
(check "body macro uses the enclosing let-syntax's macro" (o3) 3)

;; 10. Across a lambda, between body macros, nested let-syntax.
(define (o4)
  (let-syntax ((q (syntax-rules () ((_ v) (* v 2)))))
    ((lambda ()
       (define-syntax r (syntax-rules () ((_ v) (q v))))
       (r 21)))))
(check "enclosing let-syntax across a lambda" (o4) 42)
(define (o5)
  (define-syntax q (syntax-rules () ((_ v) (+ v 1))))
  (define-syntax r (syntax-rules () ((_ v) (q (q v)))))
  (r 1))
(check "one body macro uses an earlier one" (o5) 3)
(define (o6)
  (define-syntax q (syntax-rules () ((_ v) (list 'q v))))
  (let-syntax ((r (syntax-rules () ((_ v) (q v)))))
    (r 7)))
(check "let-syntax macro uses a body macro" (o6) '(q 7))
(check "let-syntax inside let-syntax"
       (let-syntax ((q (syntax-rules () ((_ v) (- v)))))
         (let-syntax ((r (syntax-rules () ((_ v) (q v)))))
           (r 5)))
       -5)
(define (o7)
  (let-syntax ((q (syntax-rules () ((_ n v) (define n v)))))
    (define-syntax r (syntax-rules () ((_ n) (q n 'from-q))))
    (r got)
    got))
(check "body macro expands to an enclosing macro that defines" (o7) 'from-q)

;; 11. A template-introduced binder is still renamed.
(define (o8)
  (let-syntax ((q (syntax-rules () ((_ e) (let ((tmp 'inner)) e)))))
    (define-syntax r (syntax-rules () ((_ e) (q e))))
    (let ((tmp 'outer)) (r tmp))))
(check "introduced binder still renamed" (o8) 'outer)

;;; ── #509 ───────────────────────────────────────────────────────────────

;; 12. The issue's example and an introduced temporary.
(define (s1)
  (define-syntax d (lambda (s) (syntax-case s () ((_ n) #'(define n 1)))))
  (d ww)
  ww)
(check "body-local syntax-case macro expanding to a define" (s1) 1)
(define (s2)
  (define-syntax d
    (lambda (s)
      (syntax-case s ()
        ((_ n v) #'(begin (define tmp v) (define n (+ tmp 1)))))))
  (d a 5) (d b 10)
  (list a b))
(check "two uses with an introduced temporary" (s2) '(6 11))
(define (s3)
  (define-syntax d (lambda (s) (syntax-case s () ((_ n) #'(define n 'sc)))))
  (define-syntax e (syntax-rules () ((_ n) (d n))))
  (e vv)
  vv)
(check "syntax-rules macro expanding to a body syntax-case macro" (s3) 'sc)
(define s4-count 0)
(define (s4)
  (define-syntax d
    (begin (set! s4-count (+ s4-count 1))
           (lambda (s) (syntax-case s () ((_ n) #'(define n 4))))))
  (d x)
  x)
(check "transformer expression evaluated once per compile"
       (begin (s4) s4-count) 1)
(check "a definition after an expression is still refused"
       (guard (e (#t 'raised))
         (eval '(let ()
                  (define-syntax d (lambda (s) (syntax-case s () ((_ n) #'(define n 1)))))
                  (display "")
                  (d q)
                  q)
               (interaction-environment)))
       'raised)
;; 13. A failing transformer expression nested 20 deep is evaluated once,
;;     not 2^20 times (security review of #509: the prescan's failed
;;     evaluation is kept and raised by the real compile).
(define nest-count 0)
(define (nest-xfm d)
  (if (= d 0)
      '(begin (set! nest-count (+ nest-count 1)) (car '()))
      `(let () (define-syntax ,(string->symbol (string-append "n" (number->string d)))
                 ,(nest-xfm (- d 1)))
            (lambda (x) 1))))
(check "nested failing transformer raises"
       (guard (e (#t 'raised))
         (eval `(lambda () (let () (define-syntax top ,(nest-xfm 20)) 1))
               (interaction-environment)))
       'raised)
(check "nested failing transformer evaluated once" nest-count 1)

;; 14. A body may hold 60 procedural and 60 syntax-rules local macros: the
;;     prescan's registration is not made a second time.
(define (many-macros kind n)
  (let loop ((i 0) (acc '()))
    (if (= i n)
        `(lambda () ,@(reverse acc) (list (m0) (,(string->symbol (string-append "m" (number->string (- n 1)))))))
        (loop (+ i 1)
              (cons `(define-syntax ,(string->symbol (string-append "m" (number->string i)))
                       ,(if (eq? kind 'proc)
                            `(lambda (x) ,i)
                            `(syntax-rules () ((_) ,i))))
                    acc)))))
(check "60 procedural body macros"
       ((eval (many-macros 'proc 60) (interaction-environment))) '(0 59))
(check "60 syntax-rules body macros"
       ((eval (many-macros 'sr 60) (interaction-environment))) '(0 59))

;; 15. A procedural body macro used at body level is applied once.
(define apply-count 0)
(define (s5)
  (define-syntax a
    (lambda (x) (set! apply-count (+ apply-count 1)) 1))
  (a))
(check "procedural body macro applied once" (begin (s5) apply-count) 1)

;; 16. A body macro whose use defines a name no literal define shows, with a
;;     syntax-rules macro referring to it (the prescan's second pass).
(define (s6)
  (define-syntax getv (syntax-rules () ((_) v)))
  (define-syntax mkv (lambda (s) (syntax-case s () ((_ n) #'(define n 'made)))))
  (mkv v)
  (getv))
(check "second prescan pass: macro-made define seen by a syntax-rules macro" (s6) 'made)
;; 17. Code review: a template binder named like an enclosing local macro
;;     is still renamed, so it does not capture the user's use.
(check "template binder named like an enclosing let-syntax macro"
       (let-syntax ((helper (syntax-rules () ((_ x) (list 'h x)))))
         (let-syntax ((m (syntax-rules () ((_ e) (let ((helper 5)) e)))))
           (m (helper 1))))
       '(h 1))
(define (r17)
  (define-syntax helper (syntax-rules () ((_ x) (list 'h x))))
  (define-syntax m (syntax-rules () ((_ e) (let ((helper 5)) e))))
  (m (helper 1)))
(check "template binder named like a body macro" (r17) '(h 1))

;; 18. Code review: a name a macro use defines hides a global macro in the
;;     rest of the body, also after an expression; a record type's names do.
;;     The name comes from the use: one the template wrote itself is seen
;;     only by the template's own code (hygiene, decided 2026-12-27; see
;;     the end of this file).
(define-syntax g-m (syntax-rules () ((_) (define gx 'g))))
(define-syntax def-g-m (syntax-rules () ((_ n) (define (n) 'proc))))
(define (r18) (def-g-m g-m) (display "") (g-m))
(check "macro-made define hides a global macro" (r18) 'proc)
(define-syntax mk (syntax-rules () ((_ . a) (define zz 1))))
(define (r19) (define-record-type p (mk a) p? (a pa)) (display "") (pa (mk 8)))
(check "record constructor hides a global macro" (r19) 8)
;; 19. Re-review: a template binder named like the macro itself or like a
;;     letrec-syntax sibling is renamed too.
(check "template binder named like the macro itself"
       (let () (define-syntax m19 (syntax-rules () ((_ e) (let ((m19 5)) e))))
         (list (m19 (m19 'x))))
       '(x))
(check "template binder named like a letrec-syntax sibling"
       (letrec-syntax ((helper (syntax-rules () ((_ x) (* x 10))))
                       (m (syntax-rules () ((_ e) (let ((helper 5)) e)))))
         (m (helper 1)))
       10)
(check "self-recursive local macro still expands"
       (letrec-syntax ((my-or (syntax-rules ()
                                ((_) #f)
                                ((_ e) e)
                                ((_ e r ...) (let ((t e)) (if t t (my-or r ...)))))))
         (let ((t 5)) (my-or #f t)))
       5)

;; 20. Re-review: a define inside a (begin ...) a macro produced hides a
;;     global macro; an R6RS record type's clause keyword is not a name.
;;     The name comes from the use, as in 18.
(define x20 'global-x)
(define-syntax foo20 (syntax-rules () ((_ n) (define n 'from-macro))))
(define-syntax mkfoo20 (syntax-rules () ((_ n) (begin (define n (lambda (a) a))))))
(define (r20) (mkfoo20 foo20) (foo20 x20))
(check "define inside a macro-made begin hides a global macro" (r20) 'global-x)
(define-syntax fields (syntax-rules () ((_ n v) (define n v))))
(define (r21)
  (define-record-type point (fields x y))
  (fields z 10)
  (list z (point-x (make-point 1 2))))
(check "R6RS record type: fields is not taken as a name" (r21) '(10 1))
;; 21. Last review: R6RS record names hide a global macro in the prescan.
(define-syntax make-q (syntax-rules () ((_ v) (define qq v))))
(define (r22) (define-record-type q (fields v)) (display "") (q-v (make-q 5)))
(check "R6RS record constructor hides a global macro" (r22) 5)
(check "R6RS record: a define after an expression is still refused"
       (guard (e (#t 'raised))
         (eval '(let () (define-record-type q (fields v)) (make-q 5) (define later 3) later)
               (interaction-environment)))
       'raised)


;; 22. Hygiene of definitions in a body (decided 2026-12-27): a name the
;;     template itself writes in a define is seen only by the template's
;;     code. The body's own hid is the global one. The old expander lets the
;;     template's define capture it.
(define hid 'global)
(define-syntax def-hid (syntax-rules () ((_) (begin (define hid 'template) (set! hid-seen hid)))))
(define hid-seen #f)
(define (r22) (def-hid) (list hid hid-seen))
(check "a name a template defines in a body is the template's own" (r22)
       (if (not (equal? (get-environment-variable "CURRY_EXPANDER") "old"))
           '(global template)
           '(template template)))
;; #1017: (define-syntax g h), h a macro, makes g the same macro: at the
;; top level, in a body, in let-syntax, for syntax-rules and procedural
;; transformers. h's name evaluated as an expression is not its transformer
;; (the compiler took it for one), and a local macro has no value at all.
(define-syntax al-h (syntax-rules () ((_ x) (+ x 1))))
(define-syntax al-g al-h)
(check "#1017: a top-level alias of a syntax-rules macro" (al-g 1) 2)
(define-syntax al-p (lambda (stx) 42))
(define-syntax al-q al-p)
(check "#1017: a top-level alias of a procedural macro" (al-q) 42)
(check "#1017: a body alias of a global macro" (let () (define-syntax g2 al-h) (g2 5)) 6)
(check "#1017: a let-syntax alias of a global macro" (let-syntax ((g3 al-h)) (g3 7)) 8)
(check "#1017: a body alias of a local macro"
       (let () (define-syntax h (syntax-rules () ((_ x) (* x 3)))) (define-syntax g h) (g 2)) 6)
(check "#1017: a let-syntax alias of a let-syntax macro"
       (let-syntax ((h (syntax-rules () ((_ x) (- x 1))))) (let-syntax ((g h)) (g 10))) 9)
(check "#1017: a body alias of a local procedural macro"
       (let () (define-syntax h (lambda (stx) ''local-proc)) (define-syntax g h) (g)) 'local-proc);; A let-syntax alias names the macro outside, not a sibling (the old
;; expander added each binding before it made the next transformer).
(define-syntax ls-m (syntax-rules () ((_) 'outer)))
(check "#1017: a let-syntax alias is not a sibling's"
       (let-syntax ((ls-m (syntax-rules () ((_) 'inner))) (ls-z ls-m)) (ls-z)) 'outer)
(check "#1017: a letrec-syntax alias may name an earlier sibling"
       (letrec-syntax ((lr-a (syntax-rules () ((_) 'a))) (lr-b lr-a)) (lr-b)) 'a)
(check "#1017: an alias of a macro a local variable hides raises"
       (guard (e (#t 'raised))
         (eval '(let ((al-h (lambda (a) 'var))) (let-syntax ((s2 al-h)) (s2 1)))
               (interaction-environment)))
       'raised)

;; Aliases of aliases, local and top-level, rules and procedural (piece 5
;; re-review: the new expander gave "unbound variable: foo").
(define-syntax alias-mw (syntax-rules () ((_ c e) (if c (list 'mw e) #f))))
(define-syntax alias-gp (lambda (x) (syntax-case x () ((_ e) #'(list 'gp e)))))
(check "let-syntax alias of a let-syntax alias"
       (let-syntax ((foo alias-mw)) (let-syntax ((g foo)) (g #t 3))) '(mw 3))
(check "letrec-syntax alias of an alias"
       (letrec-syntax ((x alias-mw) (y x)) (y #t 6)) '(mw 6))
(define (alias-body-rules) (define-syntax a alias-mw) (define-syntax b a) (b #t 5))
(check "body alias of an alias (syntax-rules)" (alias-body-rules) '(mw 5))
(check "let-syntax alias of a local procedural macro"
       (let-syntax ((p (lambda (x) (syntax-case x () ((_ e) #'(list 'p e))))))
         (let-syntax ((q p)) (q 1)))
       '(p 1))
(define (alias-body-proc) (define-syntax a alias-gp) (define-syntax b a) (b 3))
(check "body alias of an alias (procedural)" (alias-body-proc) '(gp 3))
;; A procedural macro used by a library under its own name, then aliased
;; by the program through a prefixed and a renamed import.
(define-library (alias-pm)
  (export apm)
  (import (scheme base))
  (begin (define-syntax apm (lambda (x) (syntax-case x () ((_ e) #'(list 'apm e)))))))
(define-library (alias-user)
  (export alias-user-f)
  (import (scheme base) (alias-pm))
  (begin (define (alias-user-f) (apm 'lib))))
(import (alias-user) (prefix (alias-pm) p:) (rename (alias-pm) (apm zz)))
(check "a library's use of the macro" (alias-user-f) '(apm lib))
(check "let-syntax alias through a prefixed import" (let-syntax ((a p:apm)) (a 2)) '(apm 2))
(define (alias-renamed) (define-syntax a zz) (define-syntax b a) (b 3))
(check "body alias of an alias through a renamed import" (alias-renamed) '(apm 3))

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
