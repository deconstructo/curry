;;; Raspberry Pi 3 Model B+. Not tested on the real board yet.

(define-library (curry rpi-boards |raspberrypi,3-model-b-plus|)
  (import (scheme base) (curry rpi-board) (curry rpi-soc bcm283x))
  (export board)
  (begin
    (define board
      (make-board "Raspberry Pi 3 Model B+" 'untested (make-bcm-soc "3f200000.gpio" "3f20c000.pwm") connector setup))))
