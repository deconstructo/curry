;;; bitwise_tests.scm — the bit operations: bitwise-and, bitwise-ior,
;;; bitwise-xor, bitwise-not, arithmetic-shift (SRFI 151, R7RS-large
;;; (scheme bitwise); src/builtins_r7rs.c).
;;;
;;; bitwise-ior is the standard name (SRFI 151, R6RS, SRFI 60). bitwise-or
;;; is curry's old name for it, kept as a deprecated alias for one release.
;;;
;;; Run with:  curry --clear-cache tests/bitwise_tests.scm

(define pass 0)
(define fail 0)

(define (check label got expected)
  (if (equal? got expected)
      (begin (display "PASS: ") (display label) (newline)
             (set! pass (+ pass 1)))
      (begin (display "FAIL: ") (display label) (newline)
             (display "  expected: ") (write expected) (newline)
             (display "  got:      ") (write got) (newline)
             (set! fail (+ fail 1)))))

(define (raises? thunk)
  (guard (e (#t #t)) (thunk) #f))

(define big (expt 2 100))

;;; bitwise-ior
(check "ior: no arguments is 0" (bitwise-ior) 0)
(check "ior: one argument" (bitwise-ior 5) 5)
(check "ior: two" (bitwise-ior 5 3) 7)
(check "ior: three" (bitwise-ior 1 2 4) 7)
(check "ior: negative" (bitwise-ior -8 3) -5)
(check "ior: two negatives" (bitwise-ior -8 -3) -3)
(check "ior: bignum" (bitwise-ior big 1) (+ big 1))
(check "ior: bignum with negative" (bitwise-ior (- big) 1) (+ (- big) 1))
(check "ior: not an integer raises" (raises? (lambda () (bitwise-ior 1.5 2))) #t)

;;; the deprecated alias is the same procedure
(check "bitwise-or is bitwise-ior" (eq? bitwise-or bitwise-ior) #t)
(check "bitwise-or still works" (bitwise-or 5 3) 7)

;;; the Akkadian aliases follow bitwise-ior
(check "ištēn-ṣibtim is bitwise-ior" (eq? ištēn-ṣibtim bitwise-ior) #t)
(check "𒀸𒁹𒁹𒁹 is bitwise-ior" (eq? 𒀸𒁹𒁹𒁹 bitwise-ior) #t)

;;; the others, with negatives and bignums
(check "and: no arguments is -1" (bitwise-and) -1)
(check "and" (bitwise-and 12 10) 8)
(check "and: negative" (bitwise-and -8 13) 8)
(check "and: bignum" (bitwise-and (+ big 5) 7) 5)
(check "xor: no arguments is 0" (bitwise-xor) 0)
(check "xor" (bitwise-xor 12 10) 6)
(check "xor: negative" (bitwise-xor -1 5) -6)
(check "not" (bitwise-not 0) -1)
(check "not: bignum" (bitwise-not big) (- -1 big))
(check "shift left" (arithmetic-shift 1 10) 1024)
(check "shift right, negative" (arithmetic-shift -8 -1) -4)
(check "shift: bignum" (arithmetic-shift 1 100) big)

;;; inside a library that imports only (scheme base)
(define-library (bitwise-test lib)
  (export ior-in-library)
  (import (scheme base))
  (begin (define (ior-in-library a b) (bitwise-ior a b))))
(import (bitwise-test lib))
(check "ior inside a define-library" (ior-in-library 8 1) 9)

(newline)
(display "Passed: ") (display pass) (newline)
(display "Failed: ") (display fail) (newline)
(if (> fail 0) (exit 1))
