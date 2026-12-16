;;; The typed-vector half of index_range_tests.scm (#744); needs (curry f64vector) and typedvec.

(import (scheme base) (scheme write) (scheme process-context)
        (curry f64vector) (srfi 4))

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline))))

(define-syntax refused
  (syntax-rules ()
    ((_ label expr)
     (check label (guard (e (#t 'refused)) expr) 'refused))))

(define big 4294967296)        ; 2^32: truncates to 0
(define big1 4294967297)       ; 2^32 + 1: truncates to 1
(define huge (expt 2 70))      ; a bignum

(define big 4294967296)        ; 2^32
(define big1 4294967297)       ; 2^32 + 1

;; typed vectors
(define f (make-f64vector 3 1.0))
(refused "f64vector-ref" (f64vector-ref f big))
(refused "f64vector-set!" (f64vector-set! f big 2.0))
(refused "f64vector-copy start" (f64vector-copy f big))
(refused "f64vector-copy end" (f64vector-copy f 0 big1))
(refused "make-f64vector" (make-f64vector big1))
(refused "f64vector-iota" (f64vector-iota big1))
(refused "f64vector-linspace" (f64vector-linspace 0 1 big1))
(define u (u8vector 1 2 3))
(refused "u8vector-ref" (u8vector-ref u big))

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
