;;; Wrong-typed arguments raise catchable errors and do not crash (#745). Each of these read a
;;; value as a pointer to a type it was not.

(import (scheme base) (scheme write) (scheme process-context) (scheme inexact))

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

;; association lists with an element that is not a pair
(refused "assoc number element" (assoc 1 '(1 2)))
(refused "assq number element" (assq 'a '(1 2)))
(refused "assv empty-list element" (assv 1 '(())))
(refused "assq string element" (assq 'a '("ab")))
(check "assoc finds before the bad element" (assoc 'a '((a . 1) 2)) '(a . 1))
(check "assq" (assq 'b '((a . 1) (b . 2))) '(b . 2))
(check "assv" (assv 3 '((1 . 1))) #f)
(check "assoc on empty" (assoc 1 '()) #f)

;; convergents
(refused "convergents of a number" (convergents 0))
(refused "convergents of -1" (convergents -1))
(refused "convergents of an improper list" (convergents '(1 . 2)))
(refused "convergents of a symbol term" (convergents '(1 a)))
(check "convergents" (convergents '(3 7)) '(3 22/7))
(check "convergents of nothing" (convergents '()) '())

;; continued fractions of flonums
(refused "continued-fraction nan" (continued-fraction +nan.0))
(refused "continued-fraction inf" (continued-fraction +inf.0))
(refused "best-rational-approx nan" (best-rational-approx +nan.0 10))
(check "continued-fraction past a machine word"
       (continued-fraction 1e300) (list (exact 1e300)))
(check "continued-fraction flonum" (continued-fraction 2.5) '(2 2))
(check "best-rational-approx" (best-rational-approx 3.14159 7) 22/7)

(refused "quantum-n of a number" (quantum-n 0))
(refused "quantum-n of -1" (quantum-n -1))
(check "quantum-n" (quantum-n (quantum-uniform '(a b c))) 3)

;; vec3-project-batch: any real number, nothing else
(define id (vector 1 0 0 0 1 0 0 0 1))
(check "vec3 exact arguments"
       (vec3-project-batch (vector 1) (vector 2) (vector 0) id 0 0 1 1)
       (vector (vector 1.0) (vector -2.0)))
(refused "vec3 element" (vec3-project-batch (vector 'a) (vector 2) (vector 0) id 0 0 1 1))
(refused "vec3 matrix element"
         (vec3-project-batch (vector 1) (vector 2) (vector 0) (make-vector 9 "x") 0 0 1 1))
(refused "vec3 scalar" (vec3-project-batch (vector) (vector) (vector) id #t 0 1 1))

;; flushing a string port does nothing; it used to fflush the port's buffer
(let ((o (open-output-string)))
  (flush-output-port o)
  (write-string "abc" o)
  (flush-output-port o)
  (check "flush output string port" (get-output-string o) "abc"))
(let ((o (open-output-bytevector)))
  (write-u8 7 o)
  (flush-output-port o)
  (check "flush output bytevector port" (get-output-bytevector o) (bytevector 7)))
(flush-output-port (open-input-string "a"))

;; the variable of a symbolic operation that is not one
(define x (sym-var 'x))
(refused "solve for a number" (solve x 0))
(refused "poly-gcd in a number" (poly-gcd (vector 1) x 1))
(refused "substitute for a port" (substitute x 0 (current-output-port)))
(check "substitute" (substitute x x 3) 3)

;; a compound expression is a legitimate unknown
(check "solve for (sin x)" (solve (- (expt (sin x) 2) 1) (sin x)) '(1 -1))
(check "poly-resultant in (sin x)"
       (poly-resultant (- (expt (sin x) 2) 1) (- (expt (sin x) 2) 4) (sin x)) 9)
(refused "vec3 complex" (vec3-project-batch (vector 1) (vector 1) (vector 1) id 1+2i 0 1 1))

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
