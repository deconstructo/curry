;;; bignum_arith_tests.scm -- exact integer +, - and * on bignums
;;;
;;; Bignum addition, subtraction and multiplication write their result
;;; straight into the new number object with GMP's mpn functions, and read
;;; their operands in place (src/numeric.c, add_big, sub_big, mul_big). This
;;; file checks every sign combination, carries into a new limb, borrows,
;;; results that cancel to zero, results that come back into the fixnum
;;; range (they must be fixnums: eq? to the literal), the fixnum boundary,
;;; and 3000 pseudo-random pairs read from digit strings, against
;;; independent paths: expt, quotient and remainder, and fixed decimal
;;; strings.

(import (scheme base) (scheme write))

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(define fixmax 2305843009213693951)      ; 2^61 - 1, the largest fixnum
(define fixmin -2305843009213693952)     ; -2^61
(define p64 (expt 2 64))
(define p128 (expt 2 128))

;; Known values
(check "2^100 * 2^100" (* (expt 2 100) (expt 2 100)) (expt 2 200))
(check "2^64 - 1" (number->string (- p64 1)) "18446744073709551615")
(check "2^128 - 1 (borrow through limbs)" (number->string (- p128 1))
       "340282366920938463463374607431768211455")
(check "(2^128 - 1) + 1 (carry into a new limb)" (+ (- p128 1) 1) p128)
(check "-(2^64) - 2^64" (- (- p64) p64) (- (expt 2 65)))
(check "fixmax + 1" (number->string (+ fixmax 1)) "2305843009213693952")
(check "fixmin - 1" (number->string (- fixmin 1)) "-2305843009213693953")
(check "fixmin * -1" (* fixmin -1) (expt 2 61))
(check "fixmax * fixmax" (number->string (* fixmax fixmax))
       "5316911983139663487003542222693990401")
(check "3037000500^2" (* 3037000500 3037000500) 9223372037000250000)
(check "2^64 * -1" (* p64 -1) (- p64))
(check "2^64 * 0" (eq? (* p64 0) 0) #t)
(check "0 * -(2^64)" (eq? (* 0 (- p64)) 0) #t)

;; Results back in the fixnum range are fixnums
(check "(2^64 + 5) - 2^64" (eq? (- (+ p64 5) p64) 5) #t)
(check "2^64 - 2^64" (eq? (- p64 p64) 0) #t)
(check "2^64 + -(2^64)" (eq? (+ p64 (- p64)) 0) #t)
(check "-(2^64) + (2^64 - 7)" (eq? (+ (- p64) (- p64 7)) -7) #t)
(check "(fixmax + 1) - 1" (eq? (- (+ fixmax 1) 1) fixmax) #t)
(check "(fixmin - 1) + 1" (eq? (+ (- fixmin 1) 1) fixmin) #t)
(check "2^61 * -1 is fixmin" (eq? (* (expt 2 61) -1) fixmin) #t)

;; Every sign combination, a bignum with a fixnum and with a bignum
(define a (+ (* 7 p128) 12345))
(define b (+ (* 3 p64) 999))
(define (signs x) (list x (- x)))
(for-each
 (lambda (x)
   (for-each
    (lambda (y)
      (check "sum commutes" (+ x y) (+ y x))
      (check "difference undoes sum" (- (+ x y) y) x)
      (check "difference is negated sum" (- x y) (+ x (- y)))
      (check "product commutes" (* x y) (* y x))
      (check "product divides back" (quotient (* x y) y) x)
      (check "product by negation" (* x (- y)) (- (* x y))))
    (append (signs b) (signs a) (signs 3) (signs fixmax) (list fixmin))))
 (append (signs a) (signs b) (signs (+ fixmax 1))))

;; The same object on both sides, long carry and borrow chains, and the
;; smallest fixnum on the left of a bignum.
(define p256 (expt 2 256))
(check "a + a" (+ a a) (* 2 a))
(check "a - a" (eq? (- a a) 0) #t)
(check "(2^256 - 1) + 1 (carry through four limbs)" (+ (- p256 1) 1) p256)
(check "1 + (2^256 - 1) (fixnum on the left)" (+ 1 (- p256 1)) p256)
(check "2^256 - (2^192 - 1) (multi-limb borrow)" (number->string (- p256 (- (expt 2 192) 1)))
       "115792089237316195417293883273301227089434195242432897623355228563449095127041")
(check "fixmin + -(2^64)" (+ fixmin (- p64)) (- (+ (expt 2 61) p64)))
(check "fixmin - 2^64" (- fixmin p64) (- (+ (expt 2 61) p64)))
(check "fixmin * 2^64" (* fixmin p64) (- (expt 2 125)))

;; Squares (the same object as both operands)
(check "a * a" (* a a) (expt a 2))
(check "-a * -a" (let ((m (- a))) (* m m)) (expt a 2))

;; Pseudo-random pairs from digit strings (the reader builds them, not the
;; arithmetic under test).
(define seed 20261226)
(define (next!) (set! seed (modulo (+ (* seed 1103515245) 12345) 2147483648)) seed)
(define (random-digits n)
  (let loop ((i 0) (acc '()))
    (if (= i n) (list->string acc)
        (loop (+ i 1) (cons (integer->char (+ 48 (modulo (next!) 10))) acc)))))
(define (random-int)
  (let* ((n (+ 1 (modulo (next!) 160)))
         (x (string->number (random-digits n))))
    (if (odd? (next!)) (- x) x)))
(define bad 0)
(let loop ((k 0))
  (when (< k 3000)
    (let ((x (random-int)) (y (random-int)))
      (unless (and (= (- (+ x y) y) x)
                   (= (+ x y) (+ y x))
                   (= (- x y) (- (- y x)))
                   (= (* x y) (* y x))
                   (or (= y 0)
                       (and (= (quotient (* x y) y) x) (= (remainder (* x y) y) 0)))
                   (= (* x (+ y 1)) (+ (* x y) x)))
        (set! bad (+ bad 1))
        (when (< bad 4) (display "  pair: ") (write x) (display " ") (write y) (newline))))
    (loop (+ k 1))))
(check "3000 pseudo-random pairs" bad 0)

(newline)
(display "bignum_arith: ") (display pass) (display " passed, ")
(display fail) (display " failed") (newline)
(exit (if (= fail 0) 0 1))
