;;; jit_warm_type_errors_tests.scm -- inline arithmetic in compiled code must
;;; raise for operands that are not both fixnums (#799)
;;;
;;; The bytecode JIT writes fixnum +, -, =, <, <=, > and >= as machine code
;;; with a check that both operands are fixnums. That check once accepted a
;;; fixnum paired with any immediate value ('(), #t, #f, void, eof), and the
;;; operation then ran on the bit pattern. Every function here is called
;;; twice before the checked call, and runs under CURRY_JIT=force, so the
;;; checked call is made by compiled code. The operation sits before the
;;; last expression, not in tail position: a tail position compiles to a call
;;; and never reached the inline code.

(import (scheme base) (scheme write) (scheme process-context))

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected)
             (newline)
             (set! fail (+ fail 1)))))

(define-syntax errors?
  (syntax-rules () ((_ e) (guard (c (#t #t)) e #f))))

;; (name op) -> a two-argument function that applies op in non-tail position
(define-syntax def2
  (syntax-rules ()
    ((_ name op) (define (name x y) (op x y) 'done))))

(def2 add2 +)
(def2 sub2 -)
(def2 eq2  =)
(def2 lt2  <)
(def2 le2  <=)
(def2 gt2  >)
(def2 ge2  >=)

(define bad-values (list '() #t #f (if #f #f) (eof-object) 'a "s" #\c))

(define (warm f) (f 1 2) (f 3 4) (f 5 6))

(define (try-op label f)
  (warm f)
  (for-each
   (lambda (v)
     (check (list label 'left v)  (errors? (f v 1)) #t)
     (check (list label 'right v) (errors? (f 1 v)) #t)
     (check (list label 'both v)  (errors? (f v v)) #t))
   bad-values)
  ;; and the same function still works on numbers
  (check (list label 'fixnums) (errors? (f 1 2)) #f))

(try-op '+  add2)
(try-op '-  sub2)
(try-op '=  eq2)
(try-op '<  lt2)
(try-op '<= le2)
(try-op '>  gt2)
(try-op '>= ge2)

;; car and cdr on a non-pair, in non-tail position
(define (car1 x) (car x) 'done)
(define (cdr1 x) (cdr x) 'done)
(car1 '(1)) (car1 '(2)) (cdr1 '(1)) (cdr1 '(2))
(for-each
 (lambda (v)
   (check (list 'car v) (errors? (car1 v)) #t)
   (check (list 'cdr v) (errors? (cdr1 v)) #t))
 (list '() #t #f 5 'a "s" #\c (vector 1)))

(display "jit_warm_type_errors: ")
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(exit (if (= fail 0) 0 1))
