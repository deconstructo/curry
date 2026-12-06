;;; #566: the LLVM JIT (curry-jit-eval) honours a local that hides a special
;;; form, or stays on bytecode when its walkers could not. LLVM builds only.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

;; #566: the LLVM source JIT (curry-jit-eval) honours a local that hides a form.
(check "curry-jit-eval: local if"
       ((curry-jit-eval '(lambda (if) (if 1 2 3))) list) '(1 2 3))
(check "curry-jit-eval: local when"
       ((curry-jit-eval '(lambda (when) (when 5))) (lambda (x) (* x 2))) 10)
(check "curry-jit-eval: real if still works"
       ((curry-jit-eval '(lambda (x) (if x 2 3))) #t) 2)
(check "curry-jit-eval: local let, inner closure captures it"
       (((curry-jit-eval '(lambda (let y) (lambda () (let y y)))) list 5))
       '(5 5))
(check "curry-jit-eval: local and in a named let"
       (curry-jit-eval '(let loop ((n 3) (and (lambda (a b) (+ a b))))
                          (if (= n 0) 0 (and 1 (loop (- n 1) and)))))
       3)
;; #557: a top-level definition that hides a form also keeps curry-jit-eval on
;; bytecode, where the definition is honoured. This one goes last, since it
;; changes the meaning of `unless` for the forms compiled after it.
(define (unless x) (list 'mine x))
(check "curry-jit-eval: the procedure calls the definition"
       ((curry-jit-eval '(lambda (a) (unless a))) 5) '(mine 5))

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
