;;; For tests/cond_expand_tests.scm, section 6 (#918).
(define-library (t918 faulty)
  (import (scheme base)) (export f) (begin (define f (car 1))))
