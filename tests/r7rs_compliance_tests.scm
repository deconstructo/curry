;;; r7rs_compliance_tests.scm — places where curry differed from the
;;; errata-corrected R7RS report, found by checking the report against curry:
;;;
;;;   #1063  write and display put datum labels on shared structure that has
;;;          no cycle (6.13.3: labels "must not be used if there are no cycles")
;;;   #1064  digit-value returned #f for every character but 0-9 (6.6)
;;;   #1065  sqrt of an exact negative perfect square, or of an exact ratio,
;;;          was inexact (6.2.6: (sqrt -1) is +i)
;;;   #1066  (features) lacked ieee-float and exact-complex (Appendix B)

(import (scheme base) (scheme write) (scheme read) (scheme char) (scheme complex)
        (scheme inexact) (scheme process-context))

(define pass 0)
(define fail 0)

(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " — got ") (write got)
             (display "  expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(define (written x)
  (let ((p (open-output-string))) (write x p) (get-output-string p)))
(define (displayed x)
  (let ((p (open-output-string))) (display x p) (get-output-string p)))
(define (shared x)
  (let ((p (open-output-string))) (write-shared x p) (get-output-string p)))
(define (simple x)
  (let ((p (open-output-string))) (write-simple x p) (get-output-string p)))

;;; ---- #1063: labels for cycles only ----------------------------------------

(define a (list 1))
(define b (vector 2))
(check "write: shared pair, no cycle"   (written (list a a)) "((1) (1))")
(check "write: shared vector, no cycle" (written (list b b)) "(#(2) #(2))")
(check "write: shared string"           (written (let ((s "hi")) (list s s))) "(\"hi\" \"hi\")")
(check "display: shared pair, no cycle" (displayed (list a a "x" "x")) "((1) (1) x x)")
(check "write-simple: shared pair"      (simple (list a a)) "((1) (1))")
(check "write-shared still labels"      (shared (list a a)) "(#0=(1) #0#)")
(check "write-shared labels a shared vector" (shared (list b b)) "(#0=#(2) #0#)")

(define c (list 1 2 3))
(set-cdr! (cddr c) c)
(check "write: cdr cycle"     (written c) "#0=(1 2 3 . #0#)")
(check "display: cdr cycle"   (displayed c) "#0=(1 2 3 . #0#)")
(define e (list 1 2))
(set-car! (cdr e) e)
(check "write: car cycle"     (written e) "#0=(1 #0#)")
(define v (vector 1 2))
(vector-set! v 1 v)
(check "write: vector cycle"  (written v) "#0=#(1 #0#)")

;; sharing inside a cyclic structure: only the cycle is labelled
(define f (list 'p 'q))
(define g (list f f))
(set-cdr! (cdr g) g)
(check "write: sharing inside a cycle" (written g) "#0=((p q) (p q) . #0#)")

;; a shared acyclic node after a cycle has finished is not labelled
(define h (list 7))
(check "write: shared node beside a cycle" (written (list h c h)) "((7) #0=(1 2 3 . #0#) (7))")

;; the output of write reads back as the same cyclic structure
(let ((x (read (open-input-string (written c)))))
  (check "write: cycle reads back" (eq? x (cdddr x)) #t))

;; a long list is still written without deep recursion
(define big (let loop ((i 0) (acc '())) (if (= i 200000) acc (loop (+ i 1) (cons i acc)))))
(check "write: long list" (> (string-length (written big)) 1000000) #t)

;;; ---- #1064: digit-value for every decimal digit ---------------------------

(check "digit-value: ASCII"             (map digit-value (string->list "0123456789")) '(0 1 2 3 4 5 6 7 8 9))
(check "digit-value: ARABIC-INDIC FOUR" (digit-value #\x0664) 4)
(check "digit-value: GUJARATI ZERO"     (digit-value #\x0AE6) 0)
(check "digit-value: DOUBLE-STRUCK"     (map digit-value (list #\x1D7D8 #\x1D7E2 #\x1D7EC #\x1D7F6)) '(0 0 0 0))
(check "digit-value: FULLWIDTH FIVE"    (digit-value #\xFF15) 5)
(check "digit-value: not a digit"       (map digit-value (list #\a #\space #\x00B2 #\x0BF0 #\x2160)) '(#f #f #f #f #f))

;; Every character char-numeric? accepts is a decimal digit (curry's table is
;; category Nd), and the values of consecutive ones count 0 to 9 in runs of ten.
;; This is the property digit-value's arithmetic depends on.
(let loop ((cp 0) (prev #f) (bad 0) (count 0))
  (if (< cp #x30000)
      (let* ((ch (if (and (>= cp #xD800) (<= cp #xDFFF)) #f (integer->char cp)))
             (d (and ch (digit-value ch))))
        (cond ((and ch (char-numeric? ch) (not d)) (loop (+ cp 1) #f (+ bad 1) count))
              ((and d (not (char-numeric? ch))) (loop (+ cp 1) #f (+ bad 1) count))
              ((not d) (loop (+ cp 1) #f bad count))
              ((and prev (not (= d (modulo (+ prev 1) 10)))) (loop (+ cp 1) d (+ bad 1) (+ count 1)))
              ((and (not prev) (not (= d 0))) (loop (+ cp 1) d (+ bad 1) (+ count 1)))
              (else (loop (+ cp 1) d bad (+ count 1)))))
      (begin
        (check "digit-value: every char-numeric? character has the right value" bad 0)
        (check "digit-value: there are many decimal digits" (> count 500) #t))))

;;; ---- #1065: exact roots stay exact ---------------------------------------

(check "sqrt -1"      (sqrt -1) (make-rectangular 0 1))
(check "sqrt -1 exact" (exact? (sqrt -1)) #t)
(check "sqrt -4"      (sqrt -4) (make-rectangular 0 2))
(check "sqrt -1/4"    (sqrt -1/4) (make-rectangular 0 1/2))
(check "sqrt -9/4"    (sqrt -9/4) (make-rectangular 0 3/2))
(check "sqrt 1/4"     (sqrt 1/4) 1/2)
(check "sqrt 16/9"    (sqrt 16/9) 4/3)
(check "sqrt 4"       (sqrt 4) 2)
(check "sqrt 0"       (sqrt 0) 0)
(check "sqrt big square"  (sqrt (* 123456789012345678901234567890 123456789012345678901234567890))
       123456789012345678901234567890)
(check "sqrt -big square" (sqrt (- (* 1000000000000000000000 1000000000000000000000)))
       (make-rectangular 0 1000000000000000000000))
;; no exact root: still inexact, as before
(check "sqrt 2 inexact"    (inexact? (sqrt 2)) #t)
(check "sqrt -2"           (sqrt -2) (make-rectangular 0.0 (sqrt 2.0)))
(check "sqrt 1/3 inexact"  (inexact? (sqrt 1/3)) #t)
(check "sqrt -1/3 inexact" (inexact? (sqrt -1/3)) #t)
(check "sqrt 2.25"         (sqrt 2.25) 1.5)
(check "sqrt -4.0"         (sqrt -4.0) (make-rectangular 0.0 2.0))
(check "exact-integer-sqrt unchanged"
       (call-with-values (lambda () (exact-integer-sqrt 17)) list) '(4 1))

;;; ---- #1066: the features the report defines -------------------------------

(define fs (features))
(check "features: r7rs"          (and (memq 'r7rs fs) #t) #t)
(check "features: exact-closed"  (and (memq 'exact-closed fs) #t) #t)
(check "features: exact-complex" (and (memq 'exact-complex fs) #t) #t)
(check "features: ieee-float"    (and (memq 'ieee-float fs) #t) #t)
(check "features: ratios"        (and (memq 'ratios fs) #t) #t)
(check "features: full-unicode"  (and (memq 'full-unicode fs) #t) #t)
(check "cond-expand ieee-float"  (cond-expand (ieee-float 'yes) (else 'no)) 'yes)
(check "cond-expand exact-complex" (cond-expand (exact-complex 'yes) (else 'no)) 'yes)
;; the claims hold
(check "exact complex numbers exist" (exact? (make-rectangular 1 2)) #t)
(check "flonums are binary64"        (= (+ 1.0 (expt 2.0 -52)) 1.0) #f)
(check "flonums are binary64 (2)"    (= (+ 1.0 (expt 2.0 -53)) 1.0) #t)

;;; Summary

(newline)
(display pass) (display " passed, ")
(display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
