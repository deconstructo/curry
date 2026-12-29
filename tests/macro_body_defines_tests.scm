;;; A macro used in a body whose template introduces the name it defines
;;; (#501). The body prescan expands the use to reserve slots for the names
;;; it defines; the real compile now compiles that same expansion instead
;;; of expanding again, because every expansion renames a template-introduced
;;; name afresh (tmp1, then tmp2), and the slot was reserved for the first.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(define-syntax def-plus-one
  (syntax-rules ()
    ((_ n v) (begin (define tmp v) (define n (+ tmp 1))))))

(define-syntax def-double
  (lambda (x)
    (syntax-case x ()
      ((_ n v) #'(begin (define tmp v) (define n (* tmp 2)))))))

;; 1. The issue's example, syntax-rules and syntax-case.
(define (f1) (def-plus-one a 5) a)
(check "syntax-rules: introduced define in a body" (f1) 6)
(define (f2) (def-double b 5) b)
(check "syntax-case: introduced define in a body" (f2) 10)

;; 2. Two uses in one body get separate temporaries.
(define (f3) (def-plus-one a 1) (def-plus-one b 10) (list a b))
(check "two uses in one body" (f3) '(2 11))

;; 3. The introduced name does not capture or replace the user's own tmp.
(define (f4) (define tmp 100) (def-plus-one a 5) (list tmp a))
(check "the user's tmp is a different variable" (f4) '(100 6))

;; 4. A macro that defines only introduced helpers and one user name.
(define-syntax def-counter
  (syntax-rules ()
    ((_ name)
     (begin (define count 0)
            (define (name) (set! count (+ count 1)) count)))))
(define (f5) (def-counter tick) (tick) (tick) (tick))
(check "an introduced variable captured and assigned" (f5) 3)
(define (f6) (def-counter t1) (def-counter t2) (t1) (t1) (list (t1) (t2)))
(check "two counters do not share their variable" (f6) '(3 1))

;; 5. Through a chain of macros.
(define-syntax via-1 (syntax-rules () ((_ n v) (def-plus-one n v))))
(define-syntax via-2 (syntax-rules () ((_ n v) (via-1 n v))))
(define (f7) (via-2 a 41) a)
(check "a chain of macros" (f7) 42)

;; 6. In a let, let*, letrec, named let, let-syntax and a body-local macro.
(check "let body" (let ((x 1)) (def-plus-one a x) a) 2)
(check "let* body" (let* ((x 1) (y x)) (def-plus-one a y) a) 2)
(check "letrec body" (letrec ((x 1)) (def-plus-one a x) a) 2)
(check "named let body"
       (let loop ((i 0) (acc '()))
         (def-plus-one a i)
         (if (= i 3) (reverse acc) (loop (+ i 1) (cons a acc))))
       '(1 2 3))
(check "let-syntax body"
       (let-syntax ((m (syntax-rules () ((_ n) (begin (define t 7) (define n t))))))
         (m z) z)
       7)
(define (f8)
  (define-syntax local (syntax-rules () ((_ n) (begin (define t 3) (define n (* t t))))))
  (local q)
  q)
(check "a body-local macro" (f8) 9)

;; 7. Later defines and expressions after the macro use.
(define (f9) (def-plus-one a 1) (define b (* a 10)) (+ a b))
(check "a define after the use" (f9) 22)

;; 8. A template that uses one subform twice still runs it twice.
(define-syntax twice (syntax-rules () ((_ e) (begin e e))))
(define-syntax bump! (syntax-rules () ((_ v) (set! v (+ v 1)))))
(define (f10) (define n 0) (twice (bump! n)) n)
(check "a subform used twice runs twice" (f10) 2)

;; 9. An expression macro in tail position stays a tail call.
(define-syntax my-if (syntax-rules () ((_ c a b) (cond (c a) (else b)))))
(define (count-down n) (def-plus-one m n) (my-if (= n 0) 'done (count-down (- n 1))))
(check "tail position through a body macro" (count-down 200000) 'done)

;; 10. A macro that expands to an expression before a define still raises.
(check "an expression before a define raises"
       (guard (e (#t 'raised))
         (eval '(let () (def-plus-one a 1) (display "") (define b 2) b)
               (interaction-environment)))
       'raised)

;; 11. eval of a lambda with such a body.
(check "eval" ((eval '(lambda () (def-plus-one a 2) a) (interaction-environment))) 3)

;; 12. A syntax-case transformer is run once per use (the prescan's
;;     expansion is the one compiled).
(define runs 0)
(define-syntax counted
  (lambda (x)
    (set! runs (+ runs 1))
    (syntax-case x () ((_ n) #'(begin (define tmp 1) (define n tmp))))))
(define (f12) (counted k) k)
(check "counted use works" (f12) 1)
(check "transformer run once" runs 1)

;; 13. Body-local macros are built as the real compile builds them: their
;;     own name and the body's variables are not renamed in a template.
(define (g1) (define x 5) (define-syntax getx (syntax-rules () ((_) x))) (getx))
(check "a body-local macro refers to an earlier body define" (g1) 5)
(define (g2) (define-syntax gety (syntax-rules () ((_) y))) (define y 6) (gety))
(check "a body-local macro refers to a later body define" (g2) 6)
(define (g3 p) (define-syntax getp (syntax-rules () ((_) p))) (getp))
(check "a body-local macro refers to a parameter" (g3 7) 7)
(define (g4)
  (define-syntax my-and
    (syntax-rules () ((_) #t) ((_ e) e) ((_ e1 e2 ...) (if e1 (my-and e2 ...) #f))))
  (my-and 1 2 3))
(check "a self-recursive body-local macro" (g4) 3)
(define (g5)
  (define base 10)
  (define-syntax def-from-base
    (syntax-rules () ((_ n) (begin (define t (+ base 1)) (define n (* t 2))))))
  (def-from-base r)
  r)
(check "a body-local macro defines an introduced name from a body variable" (g5) 22)
(define (g6)
  (define-syntax def-via
    (syntax-rules () ((_ n) (def-plus-one n 1))))
  (def-via w)
  w)
(check "a body-local macro that uses a global one" (g6) 2)
(define (g7)
  (define-syntax m (syntax-rules () ((_ n) (begin (define k 1) (define n k)))))
  (define (inner) (m v) v)
  (inner))
(check "a body-local macro used in an inner lambda" (g7) 1)

;; 14. The prescan's expansion is used only when the real compile resolves
;;     the same macro (found by review of the first #501 fix).
(define-syntax shadowed (syntax-rules () ((_) 'global)))
(define (h1) (define-syntax shadowed (lambda (stx) (syntax-case stx () ((_) #''local)))) (shadowed))
(check "a body-local procedural macro shadows a global one" (h1) 'local)
(define (h2) (define-syntax shadowed (let () (syntax-rules () ((_) 'local2)))) (shadowed))
(check "a body-local computed syntax-rules shadows a global one" (h2) 'local2)
(define-syntax def-alias
  (syntax-rules () ((_ n v) (define-syntax n (syntax-rules () ((_) v))))))
(define (h3) (def-alias getx x) (define x 5) (getx))
(check "a define-syntax produced by a macro sees the body's variables" (h3) 5)
(define-syntax dup
  (syntax-rules ()
    ((_ r e) (begin (define r (let-syntax ((shadowed (syntax-rules () ((_ a) 'local)))) e))
                    (set! dup-out r) e))))
(define dup-out #f)
(define (h4) (dup r1 (shadowed)))
;; The old expander lets the template's let-syntax capture the operand's
;; shadowed (no rule then matches); the new one is hygienic: the operand's
;; shadowed is the global macro, both times (Racket gives the same).
(check "a cell reached again inside a let-syntax is expanded there"
       (guard (x (#t 'raised)) (list (h4) dup-out))
       (if (not (equal? (get-environment-variable "CURRY_EXPANDER") "old")) '(global global) 'raised))

;; #1018: a body's definitions see each other (letrec*), so a macro's
;; template may use a macro the body defines after it. The old syntax-rules
;; engine renamed the later macro's name (g0: unbound) when the body prescan
;; built the earlier transformer; (begin (syntax-rules ...)) takes that
;; engine under either expander.
(check "#1018: a template uses a later body macro"
       (let ()
         (define-syntax f (syntax-rules () ((_ x) (g x))))
         (define-syntax g (syntax-rules () ((_ x) (* x 2))))
         (f 3))
       6)
(check "#1018: the same, through the old engine"
       (let ()
         (define-syntax f (begin (syntax-rules () ((_ x) (g x)))))
         (define-syntax g (syntax-rules () ((_ x) (* x 2))))
         (f 3))
       6)
(check "#1018: a template's own binder named like a later macro is still renamed"
       (let ()
         (define-syntax f (begin (syntax-rules () ((_ x) (let ((g 10)) (+ g x))))))
         (define-syntax g (syntax-rules () ((_ x) (* x 2))))
         (list (f 1) (let ((g 100)) (f g))))
       '(11 110))
(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
