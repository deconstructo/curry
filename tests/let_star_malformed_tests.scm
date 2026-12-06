;;; #578: a let* whose binding list is not a list segfaulted the compiler.
;;; Each malformed form must raise an error, and a good one must still work.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(define (raises? form)
  (guard (e (#t #t)) (eval form (interaction-environment)) #f))

(for-each
 (lambda (form) (check (list 'raises form) (raises? form) #t))
 '((let* 1) (let* 1 2) (let* else) (let* ((a 1) . 2) a)
   (let* ((a)) a) (let* ((a 1) 2) a)
   (let* ((a 1) (b)) b)))

(check "well-formed let*"
       (eval '(let* ((a 1) (b (+ a 1))) (* a b)) (interaction-environment)) 2)
(check "let* with no bindings"
       (eval '(let* () 5) (interaction-environment)) 5)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
