;;; For tests/cond_expand_tests.scm, section 6 (#918).
(define-library (t918 good)
  (import (scheme base)) (export g) (begin (define g 1)))
