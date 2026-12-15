;;; complex_real_zero_sign_tests.scm -- the sign of a zero part when a real and a
;;; complex number meet in + * / (#675)
;;;
;;; num_add, num_mul and num_div treated a real operand as r+0i (exact 0
;;; imaginary part) and ran the full complex formula, so the terms with that
;;; made-up 0 turned a -0.0 into 0.0. A real times a complex now scales each
;;; part, a complex divided by a real divides each part, and a real addend leaves
;;; the imaginary part alone. A real divided by a complex skips the terms with
;;; the made-up 0. Complex with complex arithmetic and exact values are
;;; unchanged, and the tests below pin that too.

(import (scheme base) (scheme write) (scheme complex) (scheme process-context))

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
(define (z r i) (make-rectangular r i))
;; the real and imaginary part, so that eqv? tells 0.0 from -0.0
(define (parts v) (list (real-part v) (imag-part v)))

;; multiplication
(check "(* -1 0.0+0.0i)"     (parts (* -1 (z 0.0 0.0)))     '(-0.0 -0.0))
(check "(* -1.0 0.0+0.0i)"   (parts (* -1.0 (z 0.0 0.0)))   '(-0.0 -0.0))
(check "(* 2.0 -0.0-0.0i)"   (parts (* 2.0 (z -0.0 -0.0)))  '(-0.0 -0.0))
(check "(* 2 -0.0-0.0i)"     (parts (* 2 (z -0.0 -0.0)))    '(-0.0 -0.0))
(check "(* -0.0-0.0i 2.0)"   (parts (* (z -0.0 -0.0) 2.0))  '(-0.0 -0.0))
(check "(* -2 -0.0-0.0i)"    (parts (* -2 (z -0.0 -0.0)))   '(0.0 0.0))
(check "(* 2 -0.0+1.0i)"     (parts (* 2 (z -0.0 1.0)))     '(-0.0 2.0))
(check "(* 1/2 -0.0+1.0i)"   (parts (* 1/2 (z -0.0 1.0)))   '(-0.0 0.5))
(check "(* -1 -0.0-0.0i 1)"  (parts (* -1 (z -0.0 -0.0) 1)) '(0.0 0.0))

;; division
(check "(/ -0.0+1.0i 2)"     (parts (/ (z -0.0 1.0) 2))     '(-0.0 0.5))
(check "(/ -0.0+1.0i 2.0)"   (parts (/ (z -0.0 1.0) 2.0))   '(-0.0 0.5))
(check "(/ 0.0+0.0i -2.0)"   (parts (/ (z 0.0 0.0) -2.0))   '(-0.0 -0.0))
(check "(/ -0.0-0.0i -2)"    (parts (/ (z -0.0 -0.0) -2))   '(0.0 0.0))
(check "(/ -1 0.0+1.0i)"     (parts (/ -1 (z 0.0 1.0)))     '(-0.0 1.0))
(check "(/ 1 0.0+1.0i)"      (parts (/ 1 (z 0.0 1.0)))      '(0.0 -1.0))
(check "(/ 1.0 1.0+1.0i)"    (parts (/ 1.0 (z 1.0 1.0)))    '(0.5 -0.5))

;; addition: a real addend leaves the imaginary part as it is
(check "(+ -0.0-0.0i 0.0)"   (parts (+ (z -0.0 -0.0) 0.0))  '(0.0 -0.0))
(check "(+ 0.0 -0.0-0.0i)"   (parts (+ 0.0 (z -0.0 -0.0)))  '(0.0 -0.0))
(check "(+ -0.0-0.0i -0.0)"  (parts (+ (z -0.0 -0.0) -0.0)) '(-0.0 -0.0))
(check "(+ 1+2i 0.5)"        (parts (+ 1+2i 0.5))           '(1.5 2))
(check "(+ 0.5 1+2i)"        (parts (+ 0.5 1+2i))           '(1.5 2))

;; unchanged: exact values, mixed exactness, complex with complex
(check "exact complex * real" (list (* 2 1+2i) (* 1+2i 1/2) (* 3 +i)) '(2+4i 1/2+i +3i))
(check "exact complex / real" (list (/ 2+4i 2) (/ 1+2i 1/2) (/ +3i 3)) '(1+2i 2+4i +i))
(check "exact real / complex" (list (/ 1 +i) (/ 5 1+2i) (/ 2 1-i)) '(-i 1-2i 1+i))
(check "exact complex + real" (list (+ 1+2i 3) (+ 3 1+2i) (+ 1+2i -1)) '(4+2i 4+2i +2i))
(check "(* 1.5 1+2i)"        (parts (* 1.5 1+2i))           '(1.5 3.0))
(check "(/ 3+6i 3)"          (parts (/ 3+6i 3))             '(1 2))
(check "complex * complex"   (list (* 1+2i 3-4i) (/ 1+2i 3-4i) (+ 1+i 1-i) (* +i +i)) '(11+2i -1/5+2/5i 2 -1))
(check "float complex * complex" (parts (* (z 1.0 1.0) (z 1.0 1.0))) '(0.0 2.0))
(check "(* 0 1.5+2.5i)"      (parts (* 0 (z 1.5 2.5)))      '(0.0 0.0))

;; errors still raise
(check "(/ 1+2i 0) raises" (guard (e (#t 'error)) (/ 1+2i 0)) 'error)
(check "(/ 1 0+0.0i) is not an error for a float zero" (guard (e (#t 'error)) (/ 1 (z 0 0.0)) 'ok) 'ok)
(check "(* 'a 1+i) raises" (guard (e (#t 'error)) (* 'a 1+i)) 'error)
(check "(+ 1+i 'a) raises"  (guard (e (#t 'error)) (+ 1+i 'a)) 'error)

(display "complex_real_zero_sign: ") (display pass) (display " passed, ")
(display fail) (display " failed") (newline)
(exit (if (= fail 0) 0 1))
