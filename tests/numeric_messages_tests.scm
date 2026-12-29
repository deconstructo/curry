;;; What arithmetic says about a value that is not a number it takes (#938),
;;; and how a spinor prints (#939).
;;;
;;; #938: (+ 'a 1) and the like said "exact integer required, got
;;; non-numeric value" (or "not a number: #<non-numeric>"), from coercions
;;; that assumed a number. +, -, * and / now name themselves and the type
;;; they got, and point multivectors and intervals at what does take them.
;;; #939: spinors printed as #<object 45>; spinor_write existed but the
;;; printer never called it.

(import (scheme base) (scheme write))

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline))))

(define (strip-preamble m)   ; the Akkadian preamble line, then "  " and the message
  (let loop ((i 0))
    (cond ((>= i (string-length m)) m)
          ((char=? (string-ref m i) #\newline) (substring m (+ i 3) (string-length m)))
          (else (loop (+ i 1))))))
(define (message thunk)
  (guard (e ((error-object? e) (strip-preamble (error-object-message e))) (#t 'not-an-error-object))
    (thunk)
    'no-error))

(define (starts-with? s prefix)
  (and (string? s) (>= (string-length s) (string-length prefix))
       (string=? (substring s 0 (string-length prefix)) prefix)))

(check "#938: + names itself and the type"
       (message (lambda () (+ 'a 1))) "+: not a number: a value of type symbol")
(check "#938: -" (message (lambda () (- 'a 1))) "-: not a number: a value of type symbol")
(check "#938: unary -" (message (lambda () (- 'a))) "-: not a number: a value of type symbol")
(check "#938: *" (message (lambda () (* "s" 2))) "*: not a number: a value of type string")
(check "#938: /" (message (lambda () (/ 'a 2))) "/: not a number: a value of type symbol")
(check "#938: / of an inexact by a symbol"
       (message (lambda () (/ 2.0 'a))) "/: not a number: a value of type symbol")
(check "#938: + of an inexact and a symbol"
       (message (lambda () (+ 1.0 'a))) "+: not a number: a value of type symbol")
(check "#938: + of a rational and a char"
       (message (lambda () (+ 1/2 #\a))) "+: not a number: a value of type char")
(check "#938: + of a complex and a symbol"
       (message (lambda () (+ 1+2i 'a))) "+: not a number: a value of type symbol")
(check "#938: multivectors are pointed at mv+"
       (message (lambda () (+ (mv-e 3 0 0 1) (mv-e 3 0 0 2))))
       "+: not a number: a value of type multivector (mv+, mv- and mv* work on multivectors)")
(check "#938: intervals are pointed at their endpoints"
       (starts-with? (message (lambda () (+ (make-interval 1 2) 1)))
                     "+: not a number: a value of type interval")
       #t)
(check "#938: a quaternion and a symbol"
       (message (lambda () (+ (make-quaternion 1 2 3 4) 'a)))
       "not a number: a value of type symbol")
(check "#938: a quaternion where a real number is required"
       (message (lambda () (expt 2 (make-quaternion 1 2 3 4))))
       "a real number is required, got a value of type quaternion")
(check "#938: an exact integer operation" (message (lambda () (gcd 'a 2)))
       "exact integer required, got a value of type symbol")
;; the message keeps the preamble of its kind (src/akkadian.h: "not a number")
(check "#938: the preamble is lā nikkassum"
       (guard (e ((error-object? e)
                  (let ((m (error-object-message e)) (k "lā nikkassum"))
                    (let loop ((i 0))
                      (cond ((> (+ i (string-length k)) (string-length m)) #f)
                            ((string=? (substring m i (+ i (string-length k))) k) #t)
                            (else (loop (+ i 1))))))))
         (+ 'a 1))
       #t)
(check "#938: the error is a wrong-type error"
       (guard (e (#t (error-object-code e))) (+ 'a 1))
       'wrong-type-argument)
(check "#938: arithmetic on numbers is unchanged" (list (+ 1 2 3.5 1/2) (* (expt 2 70) 2) (/ 6 4) (- 5))
       (list 7.0 (expt 2 71) 3/2 -5))

;; #1031: abs gave back what it did not know: (abs 'a) was a, (abs 3+4i) 3+4i.
(check "#1031: abs of a symbol" (message (lambda () (abs 'a))) "abs: not a number: a value of type symbol")
(check "#1031: abs of a string" (message (lambda () (abs "s"))) "abs: not a number: a value of type string")
(check "#1031: abs of a complex number raises, as in R7RS, Chez and Racket"
       (message (lambda () (abs 3+4i))) "abs: not a real number: a complex number (magnitude gives |z|)")
(check "#1031: magnitude of a complex number, and abs of a quaternion (its norm), are unchanged"
       (list (magnitude 3+4i) (abs (make-quaternion 1 2 2 0))) '(5.0 3.0))
(check "#1031: abs of real numbers is unchanged" (list (abs -5) (abs -1/2) (abs -2.5)) '(5 1/2 2.5))
(check "#1031: gcd still says what it needs" (message (lambda () (gcd 1+2i 3)))
       "exact integer required, got a complex number")
(check "#1031: gcd of negative integers" (list (gcd -12 18) (lcm -4 6)) '(6 12))
;; #1032: comparisons, =, max, min, zero?, positive? and negative? of a
;; value that is no number name themselves; they said "exact integer
;; required" or answered #f.
(check "#1032: <" (message (lambda () (< 'a 1))) "<: not a number: a value of type symbol")
(check "#1032: <=, three arguments" (message (lambda () (<= 1 2 "s"))) "<=: not a number: a value of type string")
(check "#1032: =" (message (lambda () (= 'a 1))) "=: not a number: a value of type symbol")
(check "#1032: = compiled in a procedure" (message (lambda () ((lambda (x) (= x 1)) 'a)))
       "=: not a number: a value of type symbol")
(check "#1032: < compiled in a procedure" (message (lambda () ((lambda (x) (< x 1)) 'a)))
       "<: not a number: a value of type symbol")
(check "#1032: max" (message (lambda () (max 'a 1))) "max: not a number: a value of type symbol")
(check "#1032: min" (message (lambda () (min 1 "s"))) "min: not a number: a value of type string")
(check "#1032: zero?" (message (lambda () (zero? 'a))) "zero?: not a number: a value of type symbol")
(check "#1032: positive?" (message (lambda () (positive? 'a))) "positive?: not a number: a value of type symbol")
(check "#1032: negative?" (message (lambda () (negative? "s"))) "negative?: not a number: a value of type string")
(check "#1032: max of a complex number names max"
       (message (lambda () (max 1+2i 3))) "max: no ordering on complex, quaternion or octonion numbers")
(check "#1032: max of one argument" (message (lambda () (max 'a))) "max: not a number: a value of type symbol")
(check "#1032: min of one argument" (message (lambda () (min "s"))) "min: not a number: a value of type string")
(check "#1032: max of one number" (max 5) 5)
(check "#1031: magnitude names itself" (message (lambda () (magnitude 'a)))
       "magnitude: not a number: a value of type symbol")
(check "#1032: comparisons of numbers are unchanged"
       (list (< 1 2.5 3) (= 1 1.0) (max 1 2.0) (min 1/2 0.25) (zero? 0.0) (positive? (expt 2 100)))
       '(#t #t 2.0 0.25 #t #t))

(define (written x) (let ((p (open-output-string))) (write x p) (get-output-string p)))
(check "#939: a Dirac spinor" (written (make-spinor 'dirac 1 2 3 4)) "#<spinor dirac 1.0 2.0 3.0 4.0>")
(check "#939: a sum of Weyl spinors, in full"
       (let ((sp (make-spinor 'weyl-l 1/3 2))) (written (spinor+ sp sp)))
       "#<spinor weyl-l 0.6666666666666666 4.0>")
(check "#939: complex components" (written (make-spinor 'weyl-r 1+2i 0.1)) "#<spinor weyl-r 1.0+2.0i 0.1>")
(check "#939: display too"
       (let ((p (open-output-string))) (display (make-spinor 'weyl-l 1 2) p) (get-output-string p))
       "#<spinor weyl-l 1.0 2.0>")

(newline)
(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
