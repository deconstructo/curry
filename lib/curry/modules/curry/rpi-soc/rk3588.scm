;;; (curry rpi-soc rk3588) -- Rockchip RK3588 and RK3588S.
;;;
;;; Which lines each I2C, PWM and SPI group uses, read from the pinctrl nodes of the
;;; device tree of kernel 6.1.43 (Rockchip's rk3588s-pinctrl.dtsi). "m2" is a group:
;;; a controller has several, and an overlay selects one. Lines are in the order
;;;   (i2c BUS GROUP scl sda)  (pwm N GROUP output)  (spi BUS GROUP sclk miso mosi cs0 [cs1])
;;; The setup tag of a function is i2c2-m0, pwm14-m2 or spi0-m2-cs0; the clock and data
;;; lines of SPI have the tag spi0-m2.

(define-library (curry rpi-soc rk3588)
  (import (scheme base) (curry rpi-board))
  (export soc groups)
  (begin
    (define groups
      '((i2c 0 m0 GPIO0_B3 GPIO0_A6) (i2c 0 m1 GPIO4_C5 GPIO4_C6)
        (i2c 0 m2 GPIO0_D1 GPIO0_D2) (i2c 1 m0 GPIO0_B5 GPIO0_B6)
        (i2c 1 m1 GPIO0_B0 GPIO0_B1) (i2c 1 m2 GPIO0_D4 GPIO0_D5)
        (i2c 1 m3 GPIO2_D4 GPIO2_D5) (i2c 1 m4 GPIO1_D2 GPIO1_D3)
        (i2c 2 m0 GPIO0_B7 GPIO0_C0) (i2c 2 m1 GPIO2_C1 GPIO2_C0)
        (i2c 2 m2 GPIO2_A3 GPIO2_A2) (i2c 2 m3 GPIO1_C5 GPIO1_C4)
        (i2c 2 m4 GPIO1_A1 GPIO1_A0) (i2c 3 m0 GPIO1_C1 GPIO1_C0)
        (i2c 3 m1 GPIO3_B7 GPIO3_C0) (i2c 3 m2 GPIO4_A4 GPIO4_A5)
        (i2c 3 m3 GPIO2_B2 GPIO2_B3) (i2c 3 m4 GPIO4_D0 GPIO4_D1)
        (i2c 4 m0 GPIO3_A6 GPIO3_A5) (i2c 4 m1 GPIO2_B5 GPIO2_B4)
        (i2c 4 m2 GPIO0_C5 GPIO0_C4) (i2c 4 m3 GPIO1_A3 GPIO1_A2)
        (i2c 4 m4 GPIO1_C7 GPIO1_C6) (i2c 5 m0 GPIO3_C7 GPIO3_D0)
        (i2c 5 m1 GPIO4_B6 GPIO4_B7) (i2c 5 m2 GPIO4_A6 GPIO4_A7)
        (i2c 5 m3 GPIO1_B6 GPIO1_B7) (i2c 5 m4 GPIO2_B6 GPIO2_B7)
        (i2c 6 m0 GPIO0_D0 GPIO0_C7) (i2c 6 m1 GPIO1_C3 GPIO1_C2)
        (i2c 6 m2 GPIO2_C3 GPIO2_C2) (i2c 6 m3 GPIO4_B1 GPIO4_B0)
        (i2c 6 m4 GPIO3_A1 GPIO3_A0) (i2c 7 m0 GPIO1_D0 GPIO1_D1)
        (i2c 7 m1 GPIO4_C3 GPIO4_C4) (i2c 7 m2 GPIO3_D2 GPIO3_D3)
        (i2c 7 m3 GPIO4_B2 GPIO4_B3) (i2c 8 m0 GPIO4_D2 GPIO4_D3)
        (i2c 8 m1 GPIO2_B0 GPIO2_B1) (i2c 8 m2 GPIO1_D6 GPIO1_D7)
        (i2c 8 m3 GPIO4_C0 GPIO4_C1) (i2c 8 m4 GPIO3_C2 GPIO3_C3)
        (pwm 0 m0 GPIO0_B7) (pwm 0 m1 GPIO1_D2) (pwm 0 m2 GPIO1_A2)
        (pwm 1 m0 GPIO0_C0) (pwm 1 m1 GPIO1_D3) (pwm 1 m2 GPIO1_A3)
        (pwm 2 m0 GPIO0_C4) (pwm 2 m1 GPIO3_B1) (pwm 2 m2 GPIO4_C2)
        (pwm 3 m0 GPIO0_D4) (pwm 3 m1 GPIO3_B2) (pwm 3 m2 GPIO1_C2)
        (pwm 3 m3 GPIO1_A7) (pwm 4 m0 GPIO0_C5) (pwm 4 m1 GPIO4_C3)
        (pwm 5 m0 GPIO0_B1) (pwm 5 m1 GPIO0_C6) (pwm 5 m2 GPIO4_C4)
        (pwm 6 m0 GPIO0_C7) (pwm 6 m1 GPIO4_C1) (pwm 6 m2 GPIO4_C5)
        (pwm 7 m0 GPIO0_D0) (pwm 7 m1 GPIO4_D4) (pwm 7 m2 GPIO1_C3)
        (pwm 7 m3 GPIO4_C6) (pwm 8 m0 GPIO3_A7) (pwm 8 m1 GPIO4_D0)
        (pwm 8 m2 GPIO3_D0) (pwm 9 m0 GPIO3_B0) (pwm 9 m1 GPIO4_D1)
        (pwm 9 m2 GPIO3_D1) (pwm 10 m0 GPIO3_A0) (pwm 10 m1 GPIO4_D3)
        (pwm 10 m2 GPIO3_D3) (pwm 11 m0 GPIO3_A1) (pwm 11 m1 GPIO4_B4)
        (pwm 11 m2 GPIO1_C4) (pwm 11 m3 GPIO3_D5) (pwm 12 m0 GPIO3_B5)
        (pwm 12 m1 GPIO4_B5) (pwm 13 m0 GPIO3_B6) (pwm 13 m1 GPIO4_B6)
        (pwm 13 m2 GPIO1_B7) (pwm 14 m0 GPIO3_C2) (pwm 14 m1 GPIO4_B2)
        (pwm 14 m2 GPIO1_D6) (pwm 15 m0 GPIO3_C3) (pwm 15 m1 GPIO4_B3)
        (pwm 15 m2 GPIO1_C6) (pwm 15 m3 GPIO1_D7)
        (spi 0 m0 GPIO0_C6 GPIO0_C7 GPIO0_C0 GPIO0_D1 GPIO0_B7)
        (spi 0 m1 GPIO4_A2 GPIO4_A0 GPIO4_A1 GPIO4_B2 GPIO4_B1)
        (spi 0 m2 GPIO1_B3 GPIO1_B1 GPIO1_B2 GPIO1_B4 GPIO1_B5)
        (spi 0 m3 GPIO3_D3 GPIO3_D1 GPIO3_D2 GPIO3_D4 GPIO3_D5)
        (spi 1 m0 GPIO2_C0 GPIO2_C1 GPIO2_C2 GPIO2_C3 GPIO2_C4)
        (spi 1 m1 GPIO3_C1 GPIO3_C0 GPIO3_B7 GPIO3_C2 GPIO3_C3)
        (spi 1 m2 GPIO1_D2 GPIO1_D0 GPIO1_D1 GPIO1_D3 GPIO1_D5)
        (spi 2 m0 GPIO1_A6 GPIO1_A4 GPIO1_A5 GPIO1_A7 GPIO1_B0)
        (spi 2 m1 GPIO4_A6 GPIO4_A4 GPIO4_A5 GPIO4_A7 GPIO4_B0)
        (spi 2 m2 GPIO0_A5 GPIO0_B3 GPIO0_A6 GPIO0_B1 GPIO0_B0)
        (spi 3 m0 GPIO4_C6 GPIO4_C4 GPIO4_C5 GPIO4_C2 GPIO4_C3)
        (spi 3 m1 GPIO4_B7 GPIO4_B5 GPIO4_B6 GPIO4_C0 GPIO4_C1)
        (spi 3 m2 GPIO0_D3 GPIO0_D0 GPIO0_D2 GPIO0_D4 GPIO0_D5)
        (spi 3 m3 GPIO3_D0 GPIO3_C6 GPIO3_C7 GPIO3_C4 GPIO3_C5)
        (spi 4 m0 GPIO1_C2 GPIO1_C0 GPIO1_C1 GPIO1_C3 GPIO1_C4)
        (spi 4 m1 GPIO3_A2 GPIO3_A0 GPIO3_A1 GPIO3_A3 GPIO3_A4)
        (spi 4 m2 GPIO1_A2 GPIO1_A0 GPIO1_A1 GPIO1_A3)))

    (define gpio-devices
      #("fd8a0000.gpio" "fec20000.gpio" "fec30000.gpio" "fec40000.gpio" "fec50000.gpio"))
    ;; four outputs in each block, 16 bytes apart
    (define pwm-blocks #("fd8b00" "febd00" "febe00" "febf00"))
    (define (pwm-device n)
      (string-append (vector-ref pwm-blocks (quotient n 4)) (number->string (remainder n 4)) "0.pwm"))

    ;; GPIO1_A4: controller 1, line 4 of 32 (A, B, C and D have 8 lines each)
    (define (gpio signal)
      (let ((s (symbol->string signal)))
        (and (= (string-length s) 8)
             (string=? (string-copy s 0 4) "GPIO")
             (char<=? #\0 (string-ref s 4) #\4)
             (char<=? #\A (string-ref s 6) #\D)
             (char<=? #\0 (string-ref s 7) #\7)
             (list (vector-ref gpio-devices (digit-value (string-ref s 4)))
                   (+ (* 8 (- (char->integer (string-ref s 6)) (char->integer #\A)))
                      (digit-value (string-ref s 7)))))))

    (define (tag kind n group . more)
      (string->symbol
        (apply string-append (symbol->string kind) (number->string n) "-"
               (symbol->string group) more)))

    ;; the functions of one group on a line: none or one
    (define (group-functions g signal)
      (let ((kind (car g)) (n (cadr g)) (group (list-ref g 2)))
        (let loop ((lines (list-tail g 3))
                   (roles (case kind
                            ((i2c) '(scl sda))
                            ((pwm) '(0))
                            (else '(sclk miso mosi (cs 0) (cs 1))))))
          (cond ((null? lines) '())
                ((not (eq? (car lines) signal)) (loop (cdr lines) (cdr roles)))
                (else
                  (let ((role (car roles)))
                    (list (list kind
                                (if (eq? kind 'pwm) (pwm-device n) n)
                                role
                                (if (pair? role)
                                    (tag kind n group "-cs" (number->string (cadr role)))
                                    (tag kind n group))
                                (lambda () (on? kind n group role))))))))))

    ;; The controller's node names its pin groups, such as /pinctrl/spi0/spi0m2-cs0.
    (define (on? kind n group role)
      (let ((name (string-append (symbol->string kind) (number->string n))))
        (group-selected?
          (if (eq? kind 'pwm)
              (let ((device (pwm-device n)))     ; "fd8b0020.pwm": node /pwm@fd8b0020
                (string-append "/pwm@" (string-copy device 0 8)))
              name)
          (string-append "/pinctrl/" name "/" name (symbol->string group)
                         (cond ((eq? kind 'i2c) "-xfer")
                               ((pair? role) (string-append "-cs" (number->string (cadr role))))
                               (else "-pins"))))))

    (define (functions signal)
      (apply append (map (lambda (g) (group-functions g signal)) groups)))

    (define soc (make-soc gpio functions))))
