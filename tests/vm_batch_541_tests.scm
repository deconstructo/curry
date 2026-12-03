;;; set! of an unbound global raises (#541); guard keeps every clause, not
;;; only the first 64 (#543); record accessors and mutators check the record
;;; type (#544).

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))
(define (code-of thunk)
  (guard (e ((error-object? e) (error-object-code e)) (#t 'other)) (thunk) 'no-error))

;; 1. #541: set! of an unbound global.
(check "set! of an unbound global raises"
       (code-of (lambda () (set! batch541-no-such-var 1))) 'unbound-variable)
(check "set! through eval raises"
       (code-of (lambda () (eval '(set! batch541-other 1) (interaction-environment))))
       'unbound-variable)
(define-library (batch541 lib)
  (import (scheme base))
  (export try-set)
  (begin (define (try-set) (set! batch541-lib-unbound 2))))
(import (batch541 lib))
(check "set! of an unbound name in a library raises" (code-of try-set) 'unbound-variable)
(define batch541-bound 1)
(set! batch541-bound 2)
(check "set! of a bound global still works" batch541-bound 2)
(define (bump!) (set! batch541-bound (+ batch541-bound 1)))
(bump!) (bump!)
(check "set! from a procedure, cached slot" batch541-bound 4)

;; 1b. set! of an unbound global from a procedure called more than once
;;     (under CURRY_JIT=force the procedure is native code after the first
;;     call; the source backend used to define the name instead).
(define (set-unbound! x) (set! batch541-jit-unbound x) x)
(check "first call raises" (code-of (lambda () (set-unbound! 1))) 'unbound-variable)
(check "second call raises" (code-of (lambda () (set-unbound! 2))) 'unbound-variable)
(check "and the name stays unbound"
       (code-of (lambda () batch541-jit-unbound)) 'unbound-variable)

;; 2. #543: guard with more than 64 clauses.
(define (many-clauses n)
  (let loop ((i (- n 1)) (acc '()))
    (if (< i 0) acc (loop (- i 1) (cons `((eqv? e ,i) (list 'clause ,i)) acc)))))
(define (guard-with n raised)
  (eval `(guard (outer (#t (list 'outer outer)))
           (guard (e ,@(many-clauses n)) (raise ,raised)))
        (interaction-environment)))
(check "clause 70 of 100 is reached" (guard-with 100 70) '(clause 70))
(check "the last of 100 clauses" (guard-with 100 99) '(clause 99))
(check "the first of 100 clauses" (guard-with 100 0) '(clause 0))
(check "no match in 100 clauses re-raises" (guard-with 100 500) '(outer 500))
(check "clause 219 of 220" (guard-with 220 219) '(clause 219))
(check "no match in exactly 64 clauses re-raises" (guard-with 64 500) '(outer 500))
(check "clause 63 of 64" (guard-with 64 63) '(clause 63))
(check "with an else clause after 80 others"
       (eval `(guard (e ,@(many-clauses 80) (else 'else-clause)) (raise 1000))
             (interaction-environment))
       'else-clause)

;; 3. #544: record accessors and mutators check the type.
(check "%make-record-type refuses a name that is not a symbol"
       (code-of (lambda () (%make-record-type 42 '(a)))) 'wrong-type-argument)
(define-record-type s (make-s a) s? (a s-a set-s-a!))
(define-record-type t (make-t b) t? (b t-b set-t-b!))
(define rs (make-s 1))
(define rt (make-t 5))
(check "accessor on its own type" (s-a rs) 1)
(check "accessor on another record type raises"
       (code-of (lambda () (s-a rt))) 'wrong-type-argument)
(check "accessor on a non-record raises"
       (code-of (lambda () (s-a 5))) 'wrong-type-argument)
(check "mutator on another record type raises"
       (code-of (lambda () (set-s-a! rt 9))) 'wrong-type-argument)
(check "and leaves that record unchanged" (t-b rt) 5)
(set-s-a! rs 7)
(check "mutator on its own type" (s-a rs) 7)
(define-record-type r6 (fields x (mutable y)))
(define-record-type r6b (fields x))
(define v6 (make-r6 1 2))
(check "R6RS accessor" (list (r6-x v6) (r6-y v6)) '(1 2))
(check "R6RS accessor on another type raises"
       (code-of (lambda () (r6-x (make-r6b 3)))) 'wrong-type-argument)
(r6-y-set! v6 20)
(check "R6RS mutator" (r6-y v6) 20)
(check "R6RS mutator on another type raises"
       (code-of (lambda () (r6-y-set! (make-r6b 3) 1))) 'wrong-type-argument)
(define-library (batch541 records)
  (import (scheme base))
  (export make-lr lr-v)
  (begin (define-record-type lr (make-lr v) lr? (v lr-v))))
(import (batch541 records))
(check "library accessor" (lr-v (make-lr 'x)) 'x)
(check "library accessor on another type raises"
       (code-of (lambda () (lr-v rs))) 'wrong-type-argument)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
