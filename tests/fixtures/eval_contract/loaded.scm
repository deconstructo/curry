;; Loaded by eval_contract_tests.scm: a macro, a function using it, a
;; top-level value, and an internal define in a body.
(define-syntax twice (syntax-rules () ((_ e) (begin e e))))
(define loaded-counter 0)
(define (loaded-bump!) (twice (set! loaded-counter (+ loaded-counter 1))) loaded-counter)
(define (loaded-body x) (define y (* x 2)) (define (z) (+ y 1)) (z))
(define loaded-value (loaded-body 5))
