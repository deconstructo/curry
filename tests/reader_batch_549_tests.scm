;;; Quaternions with NaN or infinite parts, and every quaternion part, read
;;; back after write (#549); #!fold-case and #!no-fold-case are directives,
;;; and #e/#i followed by white space are not numbers (#550).

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))
(define (read-all s)
  (guard (e (#t 'read-error))
    (let ((p (open-input-string s)))
      (let loop ((acc '()))
        (let ((d (read p))) (if (eof-object? d) (reverse acc) (loop (cons d acc))))))))

;; 1. #549: quaternion round trip.
(define (round-trip q)
  (let ((back (string->number (number->string q))))
    (and back
         (let ((parts (lambda (x) (list (quaternion-w x) (quaternion-x x) (quaternion-y x) (quaternion-z x)))))
           (let loop ((a (parts back)) (b (parts q)))
             (cond ((null? a) #t)
                   ((and (nan? (car a)) (nan? (car b))) (loop (cdr a) (cdr b)))
                   ((= (car a) (car b)) (loop (cdr a) (cdr b)))
                   (else #f)))))))
(check "whole parts" (number->string (make-quaternion 1 2 3 4)) "1+2i+3j+4k")
(check "a NaN part writes as +nan.0" (number->string (make-quaternion +nan.0 1 2 3)) "+nan.0+1i+2j+3k")
(check "infinite parts" (number->string (make-quaternion +inf.0 -inf.0 0 1)) "+inf.0-inf.0i+0j+1k")
(for-each
 (lambda (q) (check (string-append "round trip of " (number->string q)) (round-trip q) #t))
 (list (make-quaternion 1 2 3 4)
       (make-quaternion +nan.0 1 2 3)
       (make-quaternion +inf.0 -inf.0 0 1)
       (make-quaternion 0 +nan.0 +inf.0 -inf.0)
       (make-quaternion 0.1234567 1e-300 -2.5 1e21)
       (make-quaternion 0.1 -0.1 (/ 1. 3) 123456789.123)
       (make-quaternion 1e22 -1e-5 0 -7)))
(check "more than six digits survive" (quaternion-w (string->number (number->string (make-quaternion 0.1234567 0 0 0)))) 0.1234567)
(check "+nan.0 as a part in text" (nan? (quaternion-x (string->number "1+nan.0i+0j+1k"))) #t)
(check "-inf.0 as a part in text" (quaternion-z (string->number "1+2i+3j-inf.0k")) -inf.0)
(check "+inf.0 as the last part" (quaternion-z (string->number "1+2i+3j+inf.0k")) +inf.0)
(check "inf.0 without a sign is not a part" (string->number "inf.0k") #f)
(check "nan.0 needs its sign" (string->number "nan.0+1k") #f)

;; 2. #550: #!fold-case.
(check "the datum after #!fold-case on the same line" (read-all "(#!fold-case X)") '((x)))
(check "identifiers and character names fold"
       (read-all "#!fold-case Hello WORLD #\\NEWLINE #\\A \"KeepMe\"")
       (list 'hello 'world #\newline #\A "KeepMe"))
(check "#!no-fold-case ends it" (read-all "#!fold-case A #!no-fold-case B") (list 'a (string->symbol "B")))
(check "full Unicode folding" (read-all "#!fold-case Straße") '(strasse))
(check "a shebang line is still skipped" (read-all "#!/usr/bin/env curry\n(ok)") '((ok)))
(check "another port is not folded"
       (begin (read-all "#!fold-case X") (read-all "Y"))
       (list (string->symbol "Y")))

;; 2b. Number text and dot tokens under #!fold-case (#550 review).
(check "number text in upper case is a number"
       (map (lambda (x) (if (symbol? x) 'symbol 'number))
            (car (read-all "#!fold-case (1+2I +INF.0 +NaN.0 1+2i+3J+4K 1E3 #X1F)")))
       '(number number number number number number))
(check "+INF.0 under fold-case" (cadr (car (read-all "#!fold-case (1+2I +INF.0)"))) +inf.0)
(check "dot tokens in a list fold" (car (read-all "#!fold-case (A .FOO ...X)")) '(a .foo ...x))
(check "a non-ASCII word after #! is a shebang line"
       (read-all (string-append (string #\# #\! (integer->char #x166)) "old-case ABC\nDEF"))
       (list (string->symbol "DEF")))

;; 3. #550: #e and #i before white space.
(check "#e then a newline" (read-all "(#e\n1.5)") 'read-error)
(check "#e then a space" (read-all "#e 1.5") 'read-error)
(check "#i then a newline" (read-all "#i\n2") 'read-error)
(check "#e at the end" (read-all "#e") 'read-error)
(check "#e then a comment" (read-all "#e;c\n1") 'read-error)
(check "#i then a comment" (read-all "#i;c\n1") 'read-error)
(check "#e before a closing parenthesis" (read-all "(#e)") 'read-error)
(check "prefixes still work" (read-all "#e1.5 #i3/4 #e#x10") (list 3/2 0.75 16))

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
