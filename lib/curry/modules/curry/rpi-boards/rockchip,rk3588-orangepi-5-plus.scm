;;; Orange Pi 5 Plus.
;;; Connector: physToGpio_5PLUS and physNames_5PLUS in the maker's wiringOP
;;; (branch next). Overlays: /boot/dtb/rockchip/overlay of Orange Pi's Linux
;;; 6.1.43, those whose lines are all on the connector.

(define-library (curry rpi-boards |rockchip,rk3588-orangepi-5-plus|)
  (import (scheme base) (curry rpi-board) (curry rpi-soc rk3588))
  (export board overlays)
  (begin
    ;; Left out, because the board itself uses the controller with other lines:
    ;; pwm3-m3 (pin 13; the fan output), pwm15-m3 (pin 29; the infrared receiver) and
    ;; i2c6-m4 (pins 12 and 31; the clock chip and the USB-C controller).
    (define overlays
      '(i2c2-m0 i2c2-m4 i2c4-m3 i2c5-m3 i2c8-m2
        pwm0-m0 pwm0-m2 pwm1-m0 pwm1-m2 pwm10-m0 pwm11-m0 pwm12-m0 pwm13-m0 pwm13-m2 pwm14-m0
        pwm14-m2
        spi0-m2-cs0 spi0-m2-cs1 spi4-m1-cs0 spi4-m1-cs1 spi4-m2-cs0))

    (define (use-overlay name)
      (string-append "add " name " to the overlays= line of /boot/orangepiEnv.txt and restart"))

    (define (setup tag)
      (let ((s (symbol->string tag)))
        (cond ((memq tag '(spi0-m2 spi4-m1 spi4-m2))   ; clock and data: with any CS
               (use-overlay (string-append s "-cs0-spidev")))
              ((not (memq tag overlays)) #f)
              ((string=? (string-copy s 0 3) "spi") (use-overlay (string-append s "-spidev")))
              (else (use-overlay s)))))

    (define board
      (make-board "Orange Pi 5 Plus" 'tested soc
        #("3.3V"    "5V"
          GPIO0_C0  "5V"
          GPIO0_B7  "GND"
          GPIO1_D6  GPIO1_A1
          "GND"     GPIO1_A0
          GPIO1_A4  GPIO3_A1
          GPIO1_A7  "GND"
          GPIO1_B0  GPIO3_B5
          "3.3V"    GPIO3_B6
          GPIO1_B2  "GND"
          GPIO1_B1  GPIO1_A2
          GPIO1_B3  GPIO1_B4
          "GND"     GPIO1_B5
          GPIO1_B7  GPIO1_B6
          GPIO1_D7  "GND"
          GPIO3_A0  GPIO1_A3
          GPIO3_C2  "GND"
          GPIO3_A2  GPIO3_A5
          GPIO3_C1  GPIO3_A4
          "GND"     GPIO3_A3)
        setup))))
