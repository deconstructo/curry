;;; For tests/cond_expand_tests.scm, section 6 (#918).
(define-library (t918 indirect)
  (import (scheme base) (t918 missing-import)) (export i) (begin (define i 1)))
