;;; Procedures that count a list and then walk it again (#892): a circular
;;; list hung the count, and the second walk was not bounded by it. Also
;;; list->up and list->down cut a list of more than 256 elements to 256.
(import (scheme base) (scheme write))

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
(define (circular . xs)
  (let ((l (list-copy xs)))
    (set-cdr! (list-tail l (- (length l) 1)) l)
    l))
(define (iota-list n) (let loop ((i (- n 1)) (acc '())) (if (< i 0) acc (loop (- i 1) (cons i acc)))))

(check "superpose of a circular list raises"
  (raises? (lambda () (superpose (circular (cons 1 'a) (cons 1 'b))))) #t)
(check "quantum-uniform of a circular list raises"
  (raises? (lambda () (quantum-uniform (circular 'a 'b)))) #t)
(check "quantum-uniform of an improper list raises"
  (raises? (lambda () (quantum-uniform '(a . b)))) #t)
(check "make-surreal of a circular list raises"
  (raises? (lambda () (make-surreal (circular (cons 0 1))))) #t)
(check "list->up of a circular list raises"
  (raises? (lambda () (list->up (circular 1 2)))) #t)
(check "list->down of an improper list raises"
  (raises? (lambda () (list->down '(1 2 . 3)))) #t)

(define up300 (list->up (iota-list 300)))
(check "list->up keeps all of 300 elements" (length (tuple->list up300)) 300)
(check "list->up: the last element" (ref up300 299) 299)
(check "list->down keeps all of 300 elements"
  (length (tuple->list (list->down (iota-list 300)))) 300)
(check "list->up of a short list" (list->up '(1 2 3)) (up 1 2 3))

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
