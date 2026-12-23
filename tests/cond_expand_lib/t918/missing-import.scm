;;; For tests/cond_expand_tests.scm, section 6 (#918).
(define-library (t918 missing-import)
  (import (scheme base) (t918 absent)) (export m) (begin (define m 1)))
