;;; #576: the LLVM JIT used to crash (segfault) on a malformed special form.
;;; Each form below must now make curry-jit-eval raise or return, not crash.
;;; LLVM builds only.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(define (survives? form)
  (guard (e (#t #t)) (curry-jit-eval form) #t))

(for-each
 (lambda (form) (check (list 'survives form) (survives? form) #t))
 '((define) (define x) (lambda () (define)) (lambda () (define x))
   (set! 1 2) (set! x) (if) (if 1) (lambda) (let) (let 1 2) (let ((x)) x)
   (let loop) (let* ((1 2)) 3) (letrec (x) 1) (do () 1) (do ((x)) (#t))
   (case) (case 1 x) (case 1 ((1))) (cond 1) (cond (())) (cond x 1) (cond (x =>)) (cond (1 => ))
   (when) (unless) (quote)))

;; Well-formed forms still compile and run.
(check "well-formed let" (curry-jit-eval '(let ((x 1) (y 2)) (+ x y))) 3)
(check "well-formed do"
       (curry-jit-eval '(do ((i 0 (+ i 1)) (s 0 (+ s i))) ((= i 4) s))) 6)
(check "well-formed case"
       (curry-jit-eval '(case 2 ((1) 'a) ((2 3) 'b) (else 'c))) 'b)
(check "well-formed cond =>"
       (curry-jit-eval '(cond ((assv 2 '((1 . a) (2 . b))) => cdr) (else 0))) 'b)
(check "well-formed cond"
       (curry-jit-eval '(cond (#f 1) ((= 1 1) 2) (else 3))) 2)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
