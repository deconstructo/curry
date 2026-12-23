;;; For tests/rpi_board_tests.scm.
(define-library (curry rpi-boards |test,missing-import|)
  (import (scheme base) (no such library)) (export board) (begin (define board 1)))
