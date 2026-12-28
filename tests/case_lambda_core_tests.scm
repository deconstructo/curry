;;; case-lambda as a core form (#866): it works without an import, as
;;; guard and parameterize do. Without one, (case-lambda (() (h)) ...) was
;;; compiled as a call, whose "argument" (() (h)) ran (h) at once. Both
;;; expanders lower it the same way (expand/derived.c, case_lambda): a
;;; lambda that picks the clause by the number of arguments with
;;; %case-lambda-pick and applies the clause's own lambda.
;;; tests/case_lambda_tests.scm covers the form through its import.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

;; The issue's example: h is called only when f is.
(define (t)
  (define g 3)
  (define f (case-lambda (() (h)) ((a) a)))
  (define (h) g)
  (f))
(check "#866: a clause calls a later internal define" (t) 3)

(check "internal defines in a clause body"
       ((case-lambda ((x) (define y 2) (* x y))) 4) 8)

(define area
  (case-lambda
    ((r) (* 3 r r))
    ((w h) (* w h))
    ((a b . more) (list a b more))))
(check "exact arities" (list (area 2) (area 3 4)) '(12 12))
(check "a rest clause" (area 1 2 3 4) '(1 2 (3 4)))
(check "clauses are tried in order"
       ((case-lambda ((a . r) 'rest) ((a b) 'two)) 1 2) 'rest)
(check "formals that are one symbol"
       ((case-lambda (all all)) 1 2 3) '(1 2 3))
(check "no clause takes the arguments"
       (guard (e ((error-object? e) (error-object-irritants e))) (area))
       '(0))

;; A call of a clause is a tail call.
(define count
  (case-lambda ((n) (count n 0))
               ((n acc) (if (= n 0) acc (count (- n 1) (+ acc 1))))))
(check "tail calls through the dispatch" (count 100000) 100000)

;; Hygiene: the lowering's own names are not the user's.
(define (own-names args clause) ((case-lambda ((a) (list a args clause))) 1))
(check "the user's args and clause are their own" (own-names 'x 'y) '(1 x y))
(check "two clauses, the user's names"
       (let ((args 'mine) (clause 'also))
         ((case-lambda ((a) (list a args clause)) ((a b) b)) 1))
       '(1 mine also))

;; The Akkadian names.
(check "epēšum-minûtim" ((epēšum-minûtim ((a) a) ((a b) b)) 1 2) 2)
(check "𒇽𒀀𒈾" ((𒇽𒀀𒈾 ((a) a) ((a b) b)) 5) 5)

(check "a malformed clause raises"
       (guard (e (#t 'raised)) (eval '(case-lambda (x)) (interaction-environment)))
       'raised)

(check "no clauses: a procedure no call fits"
       (guard (e ((error-object? e) (error-object-irritants e))) ((case-lambda) 1 2))
       '(2))
(define circ (list 1))
(set-cdr! circ circ)
(check "the helper refuses a circular list"
       (guard (e (#t 'raised)) (%case-lambda-pick circ '#(0)))
       'raised)

;; A program's own case-lambda takes the name over, as for receive.
(define (case-lambda . xs) (cons 'mine xs))
(check "a program's own definition of the name" (case-lambda 1 2) '(mine 1 2))

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
