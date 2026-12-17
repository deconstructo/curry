;;; symbol=?, list-set! and (scheme r5rs) (#750).
(import (scheme base) (scheme write) (scheme process-context)
        (scheme eval) (scheme r5rs))

(define pass 0)
(define fail 0)
(define (check name got want)
  (if (equal? got want)
      (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display name)
             (display " got ") (write got)
             (display " want ") (write want) (newline))))
(define-syntax raises
  (syntax-rules ()
    ((_ expr) (guard (e (#t 'raised)) expr 'returned))))

(check "symbol=?" (list (symbol=? 'a 'a) (symbol=? 'a 'b) (symbol=? 'a 'a 'a) (symbol=? 'a 'a 'b))
       '(#t #f #t #f))
(check "symbol=? wants symbols" (list (raises (symbol=? 'a "a")) (raises (symbol=? 'a 'b 1)) (raises (symbol=? 'a)))
       '(raised raised raised))

(let ((l (list 0 1 2)))
  (list-set! l 0 'x)
  (list-set! l 2 'z)
  (check "list-set!" l '(x 1 z))
  (check "list-set! errors"
         (list (raises (list-set! l 3 0)) (raises (list-set! l -1 0)) (raises (list-set! l 1.0 0))
               (raises (list-set! '() 0 0)) (raises (list-set! 5 0 0))
               (raises (list-set! l (expt 2 100) 0)))
         (make-list 6 'raised))
  (check "a failed list-set! changes nothing" l '(x 1 z)))
(let ((c (list 1 2)))
  (set-cdr! (cdr c) c)
  (list-set! c 1000001 'y)
  (check "circular list" (list (car c) (cadr c)) '(1 y)))

;; R5RS
(check "exact/inexact names" (list (exact->inexact 1) (inexact->exact 2.0)) '(1.0 2))
(check "report environment" (eval '(exact->inexact 3) (scheme-report-environment 5)) 3.0)
(define null (null-environment 5))
(check "report environment has syntax and procedures"
       (eval '(let* ((x 1) (f (lambda (y) (if (= 1 1) 0 0) y)))
                (f (quote q)))
             (scheme-report-environment 5))
       'q)
(check "syntax alone"
       (map (lambda (form) (eval form null))
            '((if #t 1 2)
              ((lambda (x) x) 2)
              (let loop ((i #f)) (if i 3 (loop #t)))
              (letrec ((a (lambda () 4))) (a))
              (cond (#f 0) (else 5))
              (case 1 ((1) 6) (else 0))
              (and #t 7)
              (or #f 8)
              (begin (define n 9) n)))
       '(1 2 3 4 5 6 7 8 9))
(check "no procedures there" (raises (eval '(car (quote (1))) null)) 'raised)
(check "version" (list (raises (null-environment 4)) (raises (scheme-report-environment 7))
                       (raises (null-environment "5")))
       '(raised raised raised))

;; Akkadian and cuneiform names
(check "aliases"
       (list (mitḫārum-šumim? 'a 'a)
             (let ((l (list 1))) (šakān-nindabîm l 0 2) l)
             (let ((l (list 1))) (𒁹𒄿𒌝 l 0 (𒌋𒊕? 'a 'a)) l))
       '(#t (2) (#t)))

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
