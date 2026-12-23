;;; (curry rpi) -- GPIO, I2C, SPI, PWM, camera, UART, 1-Wire and watchdog on Linux
;;; single-board computers. The primitives are the C module (curry rpi-core)
;;; (modules/rpi/rpi.c); this library re-exports them, and lets the open procedures
;;; take the name of a connector pin.
;;;
;;; Why there is a Scheme layer: the Linux interfaces are the same on every board,
;;; but which chip, line or bus reaches which connector pin is not. That is data about
;;; a board, and it is in Scheme files that need no compiler: see (curry rpi-board).
;;;
;;; The Akkadian names of the C procedures come from src/akkadian_names.h, by English
;;; name, as for any other library that exports these.

(define-library (curry rpi)
  (import (scheme base) (scheme case-lambda) (curry rpi-board)
          (rename (curry rpi-core)
            (gpio-open core-gpio-open) (i2c-open core-i2c-open)
            (spi-open core-spi-open) (pwm-open core-pwm-open)))
  (export
    gpio-open gpio-read gpio-write gpio-close gpio? gpio-wait-edge gpio-watch
    gpio-unwatch watcher?
    i2c-open i2c-read i2c-write i2c-close i2c?
    spi-open spi-transfer spi-close spi?
    pwm-open pwm-set! pwm-enable! pwm-disable! pwm-close pwm?
    camera-open camera-capture camera-close camera? camera-width camera-height
    camera-format
    uart-open uart-read uart-write uart-read-line uart-available? uart-close
    uart?
    w1-devices w1-temperature w1-raw
    watchdog-open watchdog-kick watchdog-timeout watchdog-close watchdog?
    rpi-model rpi-serial rpi-memory-mb rpi-os-info
    rpi-board-info rpi-pin-info ṭuppi-lē'im 𒁾𒇲𒉌 ṭēm-sikkatim 𒅆𒆕)
  (begin
    ;; Each open procedure takes numbers, which go to the C procedure as they are, or
    ;; the name of a connector pin in their place.
    (define gpio-open
      (case-lambda
        ((pin direction)       (apply core-gpio-open (append (open-arguments 'gpio pin) (list direction))))
        ((chip line direction) (core-gpio-open chip line direction))))
    (define (i2c-open bus)
      (if (symbol? bus) (apply core-i2c-open (open-arguments 'i2c bus)) (core-i2c-open bus)))
    (define spi-open
      (case-lambda
        ((pin speed mode)        (apply core-spi-open (append (open-arguments 'spi pin) (list speed mode))))
        ((bus device speed mode) (core-spi-open bus device speed mode))))
    (define pwm-open
      (case-lambda
        ((pin)          (apply core-pwm-open (open-arguments 'pwm pin)))
        ((chip channel) (core-pwm-open chip channel))))))
