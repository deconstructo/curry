;;; Variables captured before they have a value: section 4 of
;;; docs/thoughts/flat-closures-2026-12-21.md.
;;;
;;; A body define, a letrec binding and a named let's loop name get a slot
;;; holding a placeholder first, and their value later. A closure made in
;;; between captures the placeholder. With flat closures, which copy what they
;;; capture, such a closure needs its captured value set afterwards:
;;;
;;; - fixable: the closure is itself the value of a variable of the same
;;;   group, and nothing that could call it runs before the store. The
;;;   compiler emits FIX_FREE right after the store.
;;; - otherwise the variable is boxed, and the closure captures the box.
;;;
;;; The result checks hold with shared Upvalues too; the bytecode checks
;;; (has-op?) show which case the compiler chose.

(import (scheme base) (scheme write) (scheme case-lambda))

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(define (has-op? proc name)
  (let ((text (disassemble proc)) (n (string-length name)))
    (let loop ((i 0))
      (cond ((> (+ i n) (string-length text)) #f)
            ((string=? (substring text i (+ i n)) name) #t)
            (else (loop (+ i 1)))))))

;; ── Fixable ──────────────────────────────────────────────────────────

;; 1. Self-recursion through a call in non-tail position.
(define (self-rec n)
  (define (f k) (if (= k 0) 0 (+ 1 (f (- k 1)))))
  (f n))
(check "internal define: self-recursion, non-tail call" (self-rec 10) 10)
(check "internal define: self-recursion is fixed up" (has-op? self-rec "FIX_FREE") #t)
(check "internal define: self-recursion needs no box" (has-op? self-rec "BOX_LOCAL") #f)

;; 2. Mutual recursion: even? is made before odd? has a value.
(define (mutual n)
  (define (ev? n) (if (= n 0) #t (od? (- n 1))))
  (define (od? n) (if (= n 0) #f (ev? (- n 1))))
  (list (ev? n) (od? n)))
(check "internal define: mutual recursion" (mutual 7) '(#f #t))
(check "internal define: mutual recursion is fixed up" (has-op? mutual "FIX_FREE") #t)
(check "internal define: mutual recursion needs no box" (has-op? mutual "BOX_LOCAL") #f)

;; 3. letrec and letrec*.
(define (lr)
  (letrec ((a (lambda (n) (if (= n 0) 'a (b (- n 1)))))
           (b (lambda (n) (if (= n 0) 'b (a (- n 1))))))
    (list (a 3) (b 3))))
(check "letrec: mutual recursion" (lr) '(b a))
(define (lr*)
  (letrec* ((a (lambda () (b)))
            (b (lambda () 'b-value)))
    (a)))
(check "letrec*: a calls b" (lr*) 'b-value)

;; 4. A named let whose loop is called in non-tail position.
(define (nl n)
  (let loop ((i n))
    (if (= i 0) 0 (+ 2 (loop (- i 1))))))
(check "named let: a call in non-tail position" (nl 5) 10)
(check "named let: the loop name is fixed up" (has-op? nl "FIX_FREE") #t)

;; 5. A constant binding in between does not stop the fix-up.
(define (const-between)
  (define (f) (g))
  (define x 5)
  (define (g) x)
  (f))
(check "a constant binding between the capture and the value" (const-between) 5)
(check "a constant binding: fixed up" (has-op? const-between "FIX_FREE") #t)

;; 6. A body that defines a name twice: the second define assigns it.
(define (twice)
  (define (f) 1)
  (define (g) (f))
  (define (f) 2)
  (g))
(check "a name defined twice in one body" (twice) 2)

;; 7. A read before the value, from a closure: the placeholder, as before.
(define (early)
  (letrec ((a (lambda () b)) (b 1))
    (a)))
(check "letrec: a closure reads a later binding after it is set" (early) 1)

;; ── Not fixable: boxed ───────────────────────────────────────────────

;; 8. The capture is inside another expression: the compiler cannot name
;;    the closure object.
(define (inside)
  (define g (let ((k (lambda () (f)))) k))
  (define (f) 1)
  (g))
(check "a capture inside another expression" (inside) 1)
(check "a capture inside another expression: boxed" (has-op? inside "BOX_LOCAL") #t)

;; 9. A closure escapes while a later binding is being initialised: f runs
;;    before g has a value and returns a closure that captures g from f.
(define (escapes)
  (define (f) (lambda () (g)))
  (define h (f))
  (define (g) 'late)
  (h))
(check "a closure escapes during a later binding's initialisation" (escapes) 'late)
(check "a closure escapes: boxed" (has-op? escapes "BOX_LOCAL") #t)

;; 10. A call between the capture and the value: g is boxed.
(define (call-between)
  (define (f) (g))
  (define x (+ 1 2))
  (define (g) x)
  (f))
(check "a call between the capture and the value" (call-between) 3)

;; 11. case-lambda: the clauses are arguments of a call.
(define (cl n)
  (define f
    (case-lambda
      ((k) (f k 0))
      ((k acc) (if (= k 0) acc (f (- k 1) (+ acc k))))))
  (f n))
(check "case-lambda: self-recursion" (cl 4) 10)

;; 12. A closure made in each iteration keeps that iteration's value.
(define (per-iteration)
  (let loop ((i 0) (acc '()))
    (if (= i 3)
        (map (lambda (p) (p)) (reverse acc))
        (loop (+ i 1) (cons (lambda () i) acc)))))
(check "a closure per iteration of a named let" (per-iteration) '(0 1 2))

;; 13. A closure over the loop name escapes and calls the loop later.
(define (loop-escapes)
  (let loop ((i 0))
    (if (< i 2)
        (loop (+ i 1))
        (lambda (k) (if (> k 0) (+ 1 ((loop 2) (- k 1))) 0)))))
(check "a closure over the loop name escapes" ((loop-escapes) 3) 3)

;; ── Fix-ups that must not happen (independent review, 2026-12-22) ────
;; A fix-up writes into whatever closure its target holds when it runs, so
;; it is emitted only when that is surely the closure it was made for.

(define (mk a) (lambda () a))

;; 14. A branch: when c is true, f is k, not the new lambda. A fix-up there
;;     wrote g into k's captured value.
(define k14 (mk 'original))
(define (branch c)
  (define f (if c k14 (lambda () (g))))
  (define (g) 'g)
  f)
(branch #t)
(check "a branch: another closure is not fixed up" (k14) 'original)
(check "a branch: the lambda still sees g" ((branch #f)) 'g)
(define (branch-const c)
  (define f (if c 5 (lambda () (g))))
  (define (g) 'g)
  f)
(check "a branch: a constant in the other branch" (branch-const #t) 5)
(define k14b (mk 'original))
(define (letrec-or c)
  (letrec ((f (or c (lambda () (g)))) (g (lambda () 'g))) f))
(letrec-or k14b)
(check "letrec with or: another closure is not fixed up" (k14b) 'original)

;; 15. The target is assigned before the variable it waits for has a value.
(define k15 (mk 'original))
(define (reassigned k)
  (define f (lambda () (g)))
  (define h (set! f k))
  (define (g) 'g)
  f)
(reassigned k15)
(check "a set! of the target: another closure is not fixed up" (k15) 'original)
(define (reassigned-const)
  (define f (lambda () (g)))
  (define h (set! f 1))
  (define (g) 'g)
  f)
(check "a set! of the target to a constant" (reassigned-const) 1)

(display "flat_closure_letrec: ") (display pass) (display " passed, ")
(display fail) (display " failed") (newline)
(exit (if (= fail 0) 0 1))
