;;; (curry rpi) -- GPIO, I2C, SPI, PWM, camera, UART, 1-Wire and watchdog on Linux
;;; single-board computers. The primitives are the C module (curry rpi-core)
;;; (modules/rpi/rpi.c); this library re-exports them.
;;;
;;; Why there is a Scheme layer: the Linux interfaces are the same on every board,
;;; but which chip, line or bus reaches which connector pin is not. That is data about
;;; a board, and it is in Scheme files that need no compiler: see (curry rpi-board).
;;;
;;; The Akkadian names of the C procedures come from src/akkadian_names.h, by English
;;; name, as for any other library that exports these.

(define-library (curry rpi)
  (import (curry rpi-core) (curry rpi-board))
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
    rpi-board-info rpi-pin-info ṭuppi-lē'im 𒁾𒇲𒉌 ṭēm-sikkatim 𒅆𒆕))
