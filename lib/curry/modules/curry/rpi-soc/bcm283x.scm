;;; (curry rpi-soc bcm283x) -- the Broadcom chips of the Raspberry Pi 1 to 4 and Zero,
;;; with the 40-pin connector, which is the same on all of them.
;;;
;;; Sources: the device tree files and overlays of the Raspberry Pi kernel, branch
;;; rpi-6.12.y. Not here: the extra I2C and SPI buses of the Pi 4 (i2c3 to i2c6, spi3
;;; to spi6), and I2C0 on pins 27 and 28, which is for the memory chip of an add-on
;;; board. The Raspberry Pi 5 has another GPIO chip.

(define-library (curry rpi-soc bcm283x)
  (import (scheme base) (curry rpi-board))
  (export make-bcm-soc connector setup)
  (begin
    (define connector
      #("3.3V"  "5V"
        GPIO2   "5V"
        GPIO3   "GND"
        GPIO4   GPIO14
        "GND"   GPIO15
        GPIO17  GPIO18
        GPIO27  "GND"
        GPIO22  GPIO23
        "3.3V"  GPIO24
        GPIO10  "GND"
        GPIO9   GPIO25
        GPIO11  GPIO8
        "GND"   GPIO7
        GPIO0   GPIO1     ; ID_SD, ID_SC: the memory chip of an add-on board
        GPIO5   "GND"
        GPIO6   GPIO12
        GPIO13  "GND"
        GPIO19  GPIO16
        GPIO26  GPIO20
        "GND"   GPIO21))

    ;; (line kind bus-or-channel role tag)
    (define table
      '((2 i2c 1 sda i2c1)         (3 i2c 1 scl i2c1)
        (7 spi 0 (cs 1) spi0)      (8 spi 0 (cs 0) spi0)
        (9 spi 0 miso spi0)        (10 spi 0 mosi spi0)      (11 spi 0 sclk spi0)
        (12 pwm 0 pwm-12)          (13 pwm 1 pwm-13)
        (18 pwm 0 pwm-18)          (19 pwm 1 pwm-19)
        (16 spi 1 (cs 2) spi1-3cs) (17 spi 1 (cs 1) spi1-2cs) (18 spi 1 (cs 0) spi1-1cs)
        (19 spi 1 miso spi1-1cs)   (20 spi 1 mosi spi1-1cs)   (21 spi 1 sclk spi1-1cs)))

    (define (setup tag)
      (let ((line
              (case tag
                ((i2c1) "dtparam=i2c_arm=on")
                ((spi0) "dtparam=spi=on")
                ((spi1-1cs) "dtoverlay=spi1-1cs")
                ((spi1-2cs) "dtoverlay=spi1-2cs")
                ((spi1-3cs) "dtoverlay=spi1-3cs")
                ((pwm-12) "dtoverlay=pwm,pin=12,func=4")
                ((pwm-13) "dtoverlay=pwm,pin=13,func=4")
                ((pwm-18) "dtoverlay=pwm,pin=18,func=2")
                ((pwm-19) "dtoverlay=pwm,pin=19,func=2")
                (else #f))))
        (and line (string-append "add " line " to config.txt and restart"))))

    ;; GPIO17 -> 17; #f for another name or a line that is not on the connector
    (define (line-number signal)
      (let ((s (symbol->string signal)))
        (and (> (string-length s) 4)
             (string=? (string-copy s 0 4) "GPIO")
             (let ((n (string->number (string-copy s 4))))
               (and (exact-integer? n) (<= 0 n 27) n)))))

    ;; A controller's node and the pin groups that it can have. The groups are in the
    ;; node of the GPIO controller. The PWM overlay has one group for either channel,
    ;; so the group's own list of lines is read too. With other names, as in the
    ;; kernel's own files, the function is reported as not enabled.
    (define (on? kind bus line)
      (define (any-group controller . groups)
        (let loop ((gs groups))
          (and (pair? gs)
               (let ((group (string-append "/soc/gpio@7e200000/" (car gs))))
                 (or (and (group-selected? controller group)
                          (memv line (cells (string-append group "/brcm,pins")))
                          #t)
                     (loop (cdr gs)))))))
      (cond ((eq? kind 'i2c) (any-group "/soc/i2c@7e804000" "i2c1"))
            ((eq? kind 'pwm) (any-group "/soc/pwm@7e20c000" "pwm_pins"))
            ((= bus 0) (any-group "/soc/spi@7e204000" "spi0_pins" "spi0_cs_pins"))
            (else (any-group "/soc/spi@7e215080" "spi1_pins" "spi1_cs_pins"))))

    ;; The chips differ in the address of their devices.
    (define (make-bcm-soc gpio-device pwm-device)
      (make-soc
        (lambda (signal)
          (let ((n (line-number signal))) (and n (list gpio-device n))))
        (lambda (signal)
          (let ((n (line-number signal)))
            (let loop ((t table) (acc '()))
              (cond ((null? t) (reverse acc))
                    ((not (eqv? (caar t) n)) (loop (cdr t) acc))
                    (else
                      (let* ((f (if (eq? (cadar t) 'pwm)
                                    (cons 'pwm (cons pwm-device (cddar t)))
                                    (cdar t)))
                             (on (lambda () (on? (car f) (cadr f) n))))
                        (loop (cdr t) (cons (append f (list on)) acc))))))))))))
