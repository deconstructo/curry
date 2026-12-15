;;; add_mul_first_arg_tests.scm -- `+` and `*` with two or more arguments start
;;; from the first argument, not from 0 or 1 (#643)
;;;
;;; prim_add and prim_mul used to fold from the identity, so (+ a b) did
;;; 0 + a first, which copies a for every type but a fixnum. They now start from
;;; the first argument when there are two or more. These tests pin the results
;;; that must not change (every numeric type, mixed types, three or more
;;; arguments, the errors for a non-number in any position, one and no
;;; arguments) and the results that do change: (+ -0.0 -0.0) is -0.0, as IEEE
;;; says, where 0 + -0.0 had made it 0.0, and so are the one-argument (+ -0.0)
;;; and (+ -0.0 0): an exact 0 is the additive identity (#650). (- 0.0) is -0.0
;;; as well: (- x) negates a flonum directly, it is not 0 - x (#672).

(import (scheme base) (scheme write) (scheme inexact) (scheme complex) (scheme process-context))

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
  (syntax-rules () ((_ e) (guard (x (#t #t)) e #f))))
(define (neg-zero? x) (and (flonum? x) (zero? x) (eqv? x -0.0)))
(define (flonum? x) (and (real? x) (inexact? x)))

;; no argument and one argument
(check "(+)" (+) 0)
(check "(*)" (*) 1)
(check "(+ 5)" (+ 5) 5)
(check "(* 5)" (* 5) 5)
(check "(+ 1/2)" (+ 1/2) 1/2)
(check "(* 2.5)" (* 2.5) 2.5)
(check "(+ 'a) is an error" (errors? (+ 'a)) #t)
(check "(* \"x\") is an error" (errors? (* "x")) #t)

;; a non-number in any position raises
(check "(+ 'a 1)" (errors? (+ 'a 1)) #t)
(check "(+ 1 'a)" (errors? (+ 1 'a)) #t)
(check "(+ 1 2 'a)" (errors? (+ 1 2 'a)) #t)
(check "(+ 'a 1 2)" (errors? (+ 'a 1 2)) #t)
(check "(+ 1 'a 2)" (errors? (+ 1 'a 2)) #t)
(check "(* 'a 2)" (errors? (* 'a 2)) #t)
(check "(* 2 'a)" (errors? (* 2 'a)) #t)
(check "(* 1 2 \"z\")" (errors? (* 1 2 "z")) #t)
(check "(+ #t #f)" (errors? (+ #t #f)) #t)
(check "(+ '() 1)" (errors? (+ '() 1)) #t)

;; each numeric type, two and three arguments
(check "fixnum" (list (+ 1 2) (* 3 4) (+ 1 2 3 4 5) (* 1 2 3 4 5)) '(3 12 15 120))
(check "fixnum overflow to bignum" (+ 4611686018427387903 4611686018427387903) 9223372036854775806)
(check "flonum" (list (+ 1.5 2.5) (* 1.5 2) (+ 1.5 2 3.5) (* 2 0.5)) '(4.0 3.0 7.0 1.0))
(check "rational" (list (+ 1/2 1/3) (* 2/3 3/4) (+ 1/2 1/3 1/6)) '(5/6 1/2 1))
(check "bignum" (list (+ (expt 10 30) (expt 10 30)) (* (expt 10 20) (expt 10 20)) (+ (expt 10 30) 1 -1))
       (list (* 2 (expt 10 30)) (expt 10 40) (expt 10 30)))
(check "complex" (list (+ 1+2i 3) (* 1+2i 3-4i) (+ 1+i 1-i) (* +i +i)) '(4+2i 11+2i 2 -1))
(check "mixed exact and inexact" (list (+ 1.5 1/2) (* 0 1.5) (* 1.5 0) (+ #e1.5 #e2.5)) '(2.0 0.0 0.0 4))
(check "result of an exact sum that cancels" (+ 5 -5) 0)
(check "an argument is not changed by being added to"
       (let* ((a (expt 10 30)) (b (+ a 1)) (c (+ a 2))) (list a b c))
       (list (expt 10 30) (+ (expt 10 30) 1) (+ (expt 10 30) 2)))
(check "flonum arguments keep their value"
       (let* ((a 0.1) (b (+ a 0.2)) (c (* a 3.0))) (list a b c))
       (list 0.1 (+ 0.1 0.2) (* 0.1 3.0)))

;; special floating-point values
(define nan (/ 0.0 0.0))
(define inf (/ 1.0 0.0))
(check "nan" (list (nan? (+ nan 1)) (nan? (+ 1 nan)) (nan? (* nan 1)) (nan? (* 0 nan))) '(#t #t #t #t))
(check "inf" (list (+ inf 1) (* inf 2) (+ 1e308 1e308)) (list inf inf inf))
(check "inf * 0 is nan" (nan? (* inf 0)) #t)

;; signed zero: IEEE addition of two negative zeros is negative zero (#643)
(check "(+ -0.0 -0.0)" (neg-zero? (+ -0.0 -0.0)) #t)
(check "(+ -0.0 -0.0 -0.0)" (neg-zero? (+ -0.0 -0.0 -0.0)) #t)
(check "(+ -0.0 0.0) is +0.0" (neg-zero? (+ -0.0 0.0)) #f)
(check "(* -0.0 1)" (neg-zero? (* -0.0 1)) #t)
(check "(* 1 -0.0)" (neg-zero? (* 1 -0.0)) #t)
(check "(* -0.0 -1) is +0.0" (neg-zero? (* -0.0 -1)) #f)
(check "(+ -0.0 1) and (+ 1 -0.0)" (list (+ -0.0 1) (+ 1 -0.0)) '(1.0 1.0))

;; one argument: a number is returned as it is, so a negative zero keeps its sign (#650)
(check "(+ -0.0)" (neg-zero? (+ -0.0)) #t)
(check "(* -0.0)" (neg-zero? (* -0.0)) #t)
(check "(+ 0.0) is +0.0" (neg-zero? (+ 0.0)) #f)
(check "(+ 1.5) (+ 1+2i)" (list (+ 1.5) (+ 1+2i) (+ 1/2) (+ (expt 10 30))) (list 1.5 1+2i 1/2 (expt 10 30)))
(check "(+ nan)" (nan? (+ nan)) #t)
(check "(+ inf)" (+ inf) inf)
(check "(+ -0.0+1.0i) keeps the sign of its real part"
       (let ((z (+ (make-rectangular -0.0 1.0)))) (list (neg-zero? (real-part z)) (imag-part z)))
       '(#t 1.0))
(check "(+ 'a) and (+ \"x\") still raise" (list (errors? (+ 'a)) (errors? (+ "x"))) '(#t #t))
;; negation: (- x) negates an inexact value directly, it is not 0 - x (#672)
(check "(- 0.0)" (neg-zero? (- 0.0)) #t)
(check "(- -0.0) is +0.0" (neg-zero? (- -0.0)) #f)
(check "(- 1.5) (- -1.5)" (list (- 1.5) (- -1.5)) '(-1.5 1.5))
(check "(- 0) is exact 0" (eqv? (- 0) 0) #t)
(check "(- 5) (- 1/2)" (list (- 5) (- 1/2)) '(-5 -1/2))
(check "(- 0.0+1.0i) keeps the sign of its zero real part"
       (let ((z (- (make-rectangular 0.0 1.0)))) (list (neg-zero? (real-part z)) (imag-part z)))
       '(#t -1.0))
(check "(- 1.0+0.0i) negates the zero imaginary part"
       (let ((z (- (make-rectangular 1.0 0.0)))) (list (real-part z) (neg-zero? (imag-part z))))
       '(-1.0 #t))
(check "(- 'a) still raises" (errors? (- 'a)) #t)

;; an exact 0 is the additive identity, on either side (#650)
(define (both-parts z) (list (neg-zero? (real-part z)) (neg-zero? (imag-part z))))
(check "(+ -0.0 0)" (neg-zero? (+ -0.0 0)) #t)
(check "(+ 0 -0.0)" (neg-zero? (+ 0 -0.0)) #t)
(check "(+ 0 -0.0 0)" (neg-zero? (+ 0 -0.0 0)) #t)
(check "(+ 1 -1 -0.0): the exact 0 of an exact sum" (neg-zero? (+ 1 -1 -0.0)) #t)
(check "(+ -0.0 0.0) is still +0.0" (neg-zero? (+ -0.0 0.0)) #f)
(check "complex + 0" (both-parts (+ (make-rectangular -0.0 -0.0) 0)) '(#t #t))
(check "0 + complex" (both-parts (+ 0 (make-rectangular -0.0 -0.0))) '(#t #t))
(check "a real added to a complex keeps the sign of the imaginary zero"
       (both-parts (+ (make-rectangular 1.0 -0.0) 2.0)) '(#f #t))
(check "mpfr + 0" (let ((m (+ (mpfr -0.0) 0))) (list (eqv? m (mpfr -0.0)) (eqv? m (mpfr 0.0)))) '(#t #f))
(check "0 + mpfr keeps the precision"
       (mpfr-precision (+ 0 (mpfr 1.5 200))) 200)

;; the same through a procedure the compiler cannot open-code
(define (add2 a b) (+ a b))
(define (mul2 a b) (* a b))
(define (add3 a b c) (+ a b c))
(check "add2 over many types"
       (list (add2 1 2) (add2 1.5 2) (add2 1/2 1/2) (add2 (expt 2 70) 1) (add2 1+i 1))
       (list 3 3.5 1 (+ (expt 2 70) 1) 2+i))
(check "mul2 over many types"
       (list (mul2 3 4) (mul2 1.5 2) (mul2 1/2 4) (mul2 (expt 2 40) (expt 2 40)) (mul2 +i +i))
       (list 12 3.0 2 (expt 2 80) -1))
(check "add3" (add3 1 2.5 1/2) 4.0)
(check "loop of sums (the JIT takes it over)"
       (let loop ((i 0) (acc 0.0)) (if (= i 1000) acc (loop (+ i 1) (+ acc 0.5)))) 500.0)

(newline)
(display "add_mul_first_arg: ") (display pass) (display " passed, ")
(display fail) (display " failed") (newline)
(exit (if (= fail 0) 0 1))
