;;; For tests/rpi_board_tests.scm.
(define-library (curry rpi-boards |test,not-a-board|)
  (import (scheme base)) (export board) (begin (define board 1)))
