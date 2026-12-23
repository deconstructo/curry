;;; Raspberry Pi 4 Model B. Not tested on the real board yet.

(define-library (curry rpi-boards |raspberrypi,4-model-b|)
  (import (scheme base) (curry rpi-board) (curry rpi-soc bcm283x))
  (export board)
  (begin
    (define board
      (make-board "Raspberry Pi 4 Model B" 'untested (make-bcm-soc "fe200000.gpio" "fe20c000.pwm") connector setup))))
