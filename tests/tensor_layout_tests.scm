;;; Tensors of odd and even rank: the doubles follow ndim 4-byte dimensions,
;;; so an odd rank needs padding to keep them aligned (#751). Meaningful
;;; mostly in a UBSan build.
(import (scheme base) (scheme write) (scheme process-context))

(define pass 0)
(define fail 0)
(define (check name got want)
  (if (equal? got want)
      (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display name)
             (display " got ") (write got)
             (display " want ") (write want) (newline))))

(for-each
  (lambda (dims)
    (let* ((t (make-tensor dims 2.0))
           (first (map (lambda (d) 0) dims))
           (last (map (lambda (d) (- d 1)) dims))
           (size (apply * dims)))
      (apply tensor-set! t (append last (list 7.0)))
      (check (list "ref" dims)
             (list (apply tensor-ref t last)
                   (if (> size 1) (apply tensor-ref t first) 2.0)
                   (tensor-shape t) (tensor-size t))
             (list 7.0 2.0 dims size))
      (let ((flat (tensor-reshape t (list size))))
        (check (list "reshape" dims) (tensor-ref flat (- size 1)) 7.0))
      (check (list "add" dims) (apply tensor-ref (tensor+ t t) last) 14.0)
      (check (list "outer" dims)
             (let ((o (tensor-outer t (make-tensor '(1) 3.0))))
               (apply tensor-ref o (append last '(0))))
             21.0)))
  '((3) (2 3) (2 3 4) (2 1 2 3) (1 2 1 2 3)))

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
