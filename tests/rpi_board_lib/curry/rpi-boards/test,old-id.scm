;;; For tests/rpi_board_tests.scm.
(define-library (curry rpi-boards |test,another-id|)
  (import (scheme base)) (export board) (begin (define board 1)))
