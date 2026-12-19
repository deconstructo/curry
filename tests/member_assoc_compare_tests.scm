;;; member and assoc take an optional comparison procedure (R7RS 6.4, #760),
;;; called as (compare obj element).
(import (scheme base) (scheme write) (scheme process-context) (scheme char) (scheme inexact))

(define pass 0)
(define fail 0)
(define (check name got want)
  (if (equal? got want)
      (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display name)
             (display " got ") (write got)
             (display " want ") (write want) (newline))))
(define (raises? thunk) (guard (e (#t #t)) (thunk) #f))

(check "member with =" (member 2.0 '(1 2 3) =) '(2 3))
(check "member without a match" (member 5 '(1 2 3) =) #f)
(check "member, two arguments as before" (member "b" '("a" "b" "c")) '("b" "c"))
(check "member, string-ci=?" (member "B" '("a" "b" "c") string-ci=?) '("b" "c"))
(check "member, the order of the arguments"
  (let ((seen '())) (member 1 '(10 20) (lambda (a b) (set! seen (cons (list a b) seen)) #f)) (reverse seen))
  '((1 10) (1 20)))
(check "member on the empty list" (member 1 '() =) #f)
(check "member compare is not a procedure" (raises? (lambda () (member 1 '(1) 'x))) #t)
(check "member compare #f" (raises? (lambda () (member 1 '(1) #f))) #t)
(check "member, a comparison that raises" (raises? (lambda () (member 1 '(1) (lambda (a b) (error "no"))))) #t)

(check "assoc with =" (assoc 2.0 '((1 . a) (2 . b) (3 . c)) =) '(2 . b))
(check "assoc without a match" (assoc 9 '((1 . a)) =) #f)
(check "assoc, two arguments as before" (assoc "b" '(("a" . 1) ("b" . 2))) '("b" . 2))
(check "assoc, string-ci=?" (assoc "B" '(("a" . 1) ("b" . 2)) string-ci=?) '("b" . 2))
(check "assoc, the order of the arguments"
  (let ((seen '())) (assoc 1 '((10 . a) (20 . b)) (lambda (a b) (set! seen (cons (list a b) seen)) #f)) (reverse seen))
  '((1 10) (1 20)))
(check "assoc compare is not a procedure" (raises? (lambda () (assoc 1 '((1 . a)) 5))) #t)
(check "assoc, an element that is not a pair" (raises? (lambda () (assoc 1 '(5) =))) #t)
(check "assoc on the empty list" (assoc 1 '() =) #f)
(check "a closure as the comparison"
  (let ((limit 3)) (member 5 '(1 3 8) (lambda (a b) (< (abs (- a b)) limit)))) '(3 8))

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
