(define included-value 42)
(define (included-double x) (* 2 x))
(define-syntax included-twice
  (syntax-rules () ((_ e) (begin e e))))
(included-twice (set! included-value (+ included-value 1)))
