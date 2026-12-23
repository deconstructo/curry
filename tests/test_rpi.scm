;;; rpi module tests — GPIO, I2C, SPI, PWM.
;;;
;;; Hardware sections skip gracefully when the device node is absent or
;;; access is denied, so the test exits 0 on any machine without Pi hardware.
;;;
;;; Sections tested without hardware (always run):
;;;   - predicate? returns #f for non-handles
;;;   - type errors raise exceptions
;;;
;;; Sections that require a device node (skipped if absent):
;;;   GPIO:  /dev/gpiochip0   — opens line 0 as input, reads it, closes;
;;;                             then watches it for edges and stops. No edge
;;;                             arrives, so the callback itself is not tested
;;;   I2C:   /dev/i2c-1       — opens bus, checks handle predicates, closes
;;;   SPI:   /dev/spidev0.0   — opens bus, checks handle predicates, closes
;;;   PWM:   /sys/class/pwm/pwmchip0  — export ch 0, set period+duty, close

(import (curry rpi))

;;; ---- harness ----

;;; step!: name the hardware operation that comes next. With a crash log
;;; (tests/crash_log.sh) the line is on the disk before step! returns, so it is
;;; still there if the operation crashes the computer.
(define crash-logger (get-environment-variable "CURRY_TEST_CRASH_LOGGER"))
(define (step! text)
  (if crash-logger
      (system (string-append "'" crash-logger "' step '" text "'"))))

(define pass 0)
(define fail 0)
(define skip 0)

(define (check label got expected)
  (if (equal? got expected)
      (begin (display "PASS: ") (display label) (newline)
             (set! pass (+ pass 1)))
      (begin (display "FAIL: ") (display label)
             (display " — got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(define (skip! label)
  (display "SKIP: ") (display label) (newline)
  (set! skip (+ skip 1)))

;;; catch-false: evaluate thunk, return #f on any exception
(define-syntax catch-false
  (syntax-rules ()
    ((catch-false body ...)
     (guard (exn (#t #f))
       body ...))))

;;; ---- predicates on non-handles (no hardware needed) ----

(check "gpio? on fixnum"  (gpio? 42)    #f)
(check "gpio? on string"  (gpio? "x")   #f)
(check "i2c?  on fixnum"  (i2c?  42)    #f)
(check "i2c?  on #f"      (i2c?  #f)    #f)
(check "spi?  on fixnum"  (spi?  42)    #f)
(check "spi?  on list"    (spi?  '())   #f)
(check "pwm?  on fixnum"  (pwm?  42)    #f)
(check "pwm?  on string"  (pwm?  "pwm") #f)

;;; ---- type-error paths (no hardware needed) ----

(check "gpio-open bad chip"
  (catch-false (gpio-open "bad" 0 'input))
  #f)

(check "gpio-open bad direction"
  (catch-false (gpio-open 0 0 'sideways))
  #f)

(check "i2c-open bad bus"
  (catch-false (i2c-open "one"))
  #f)

(check "spi-open bad bus"
  (catch-false (spi-open "zero" 0 1000000 0))
  #f)

(check "pwm-open bad chip"
  (catch-false (pwm-open "zero" 0))
  #f)

;;; ---- GPIO (/dev/gpiochip0) ----

(step! "gpio-open chip 0 line 0 input")
(let ((h (and (file-exists? "/dev/gpiochip0") (catch-false (gpio-open 0 0 'input)))))
  (if h
      (begin
        (check "gpio? on real handle"  (gpio? h) #t)
        (check "i2c?  on gpio handle"  (i2c?  h) #f)
        (check "spi?  on gpio handle"  (spi?  h) #f)
        (check "pwm?  on gpio handle"  (pwm?  h) #f)
        (step! "gpio-read chip 0 line 0")
        (let ((v (catch-false (gpio-read h))))
          (if (exact-integer? v)
              (check "gpio-read returns 0 or 1" (or (= v 0) (= v 1)) #t)
              (skip! "gpio-read (line not exported or inaccessible)")))
        (step! "gpio-close chip 0 line 0")
        (gpio-close h))
      (skip! "GPIO section (/dev/gpiochip0 absent or permission denied)")))

;;; ---- GPIO edges and watcher (/dev/gpiochip0 line 0; no signal is needed) ----

(define (error-text thunk)
  (guard (exn (#t (if (error-object? exn) (error-object-message exn) "?")))
    (thunk) #f))

(step! "gpio-open chip 0 line 0 both edges")
(let ((h (and (file-exists? "/dev/gpiochip0") (catch-false (gpio-open 0 0 'both)))))
  (if h
      (let ((w (begin (step! "gpio-watch chip 0 line 0")
                      (gpio-watch h (lambda (edge ts) #t)))))
        (check "watcher? on real watcher"       (watcher? w) #t)
        ;; Closing it freed a line that the watcher still used (#910).
        (check "gpio-close refused while watched" (string? (error-text (lambda () (gpio-close h)))) #t)
        (check "gpio? after a refused close"    (gpio? h) #t)
        (check "second gpio-watch refused"      (string? (error-text (lambda () (gpio-watch h (lambda (e t) #t))))) #t)
        (check "gpio-wait-edge refused while watched"
               (string? (error-text (lambda () (gpio-wait-edge h 1)))) #t)
        (step! "gpio-unwatch chip 0 line 0")
        (gpio-unwatch w)
        (check "watcher? after gpio-unwatch"    (watcher? w) #f)
        (step! "gpio-close chip 0 line 0 after watching")
        (check "gpio-close after gpio-unwatch"  (error-text (lambda () (gpio-close h))) #f)
        (step! "gpio-open chip 0 line 0 input, watch refused, close")
        (let ((i (gpio-open 0 0 'input)))
          (check "gpio-watch refuses an 'input line"
                 (string? (error-text (lambda () (gpio-watch i (lambda (e t) #t))))) #t)
          (gpio-close i)))
      (skip! "GPIO edge section (/dev/gpiochip0 absent, denied, or line 0 cannot interrupt)")))

;;; ---- I2C (/dev/i2c-1) ----

(step! "i2c-open bus 1")
(let ((h (and (file-exists? "/dev/i2c-1") (catch-false (i2c-open 1)))))
  (if h
      (begin
        (check "i2c? on real handle"  (i2c?  h) #t)
        (check "gpio? on i2c handle"  (gpio? h) #f)
        (check "spi?  on i2c handle"  (spi?  h) #f)
        (check "pwm?  on i2c handle"  (pwm?  h) #f)
        ;; Can't do a real read without a known device on the bus; just close.
        (step! "i2c-close bus 1")
        (i2c-close h))
      (skip! "I2C section (/dev/i2c-1 absent or permission denied)")))

;;; ---- SPI (/dev/spidev0.0) ----

(step! "spi-open 0.0")
(let ((h (and (file-exists? "/dev/spidev0.0") (catch-false (spi-open 0 0 1000000 0)))))
  (if h
      (begin
        (check "spi? on real handle"  (spi?  h) #t)
        (check "gpio? on spi handle"  (gpio? h) #f)
        (check "i2c?  on spi handle"  (i2c?  h) #f)
        (check "pwm?  on spi handle"  (pwm?  h) #f)
        ;; Loopback transfer: 4 bytes out, 4 bytes back.
        ;; Only meaningful if MISO is wired to MOSI; check length either way.
        (step! "spi-transfer 0.0, 4 bytes")
        (let ((rx (catch-false (spi-transfer h (make-bytevector 4 0)))))
          (if rx
              (check "spi-transfer returns same length" (bytevector-length rx) 4)
              (skip! "spi-transfer (ioctl failed)")))
        (step! "spi-close 0.0")
        (spi-close h))
      (skip! "SPI section (/dev/spidev0.0 absent or permission denied)")))

;;; ---- PWM (/sys/class/pwm/pwmchip0) ----

(step! "pwm-open chip 0 channel 0")
(let ((h (and (file-exists? "/sys/class/pwm/pwmchip0") (catch-false (pwm-open 0 0)))))
  (if h
      (begin
        (check "pwm? on real handle"  (pwm?  h) #t)
        (check "gpio? on pwm handle"  (gpio? h) #f)
        (check "i2c?  on pwm handle"  (i2c?  h) #f)
        (check "spi?  on pwm handle"  (spi?  h) #f)
        ;; 50 Hz servo signal: period=20ms duty=1.5ms (servo centre position)
        (step! "pwm-set! chip 0 50 Hz")
        (check "pwm-set! 50 Hz"
          (catch-false (pwm-set! h 20000000 1500000) #t) #t)
        (step! "pwm-enable! chip 0")
        (check "pwm-enable!"
          (catch-false (pwm-enable! h) #t) #t)
        (step! "pwm-disable! chip 0")
        (check "pwm-disable!"
          (catch-false (pwm-disable! h) #t) #t)
        (step! "pwm-close chip 0")
        (pwm-close h))
      (skip! "PWM section (/sys/class/pwm/pwmchip0 absent or permission denied)")))

;;; ---- summary ----

(display "\n--- rpi module test results ---\n")
(display "PASS: ") (display pass) (newline)
(display "FAIL: ") (display fail) (newline)
(display "SKIP: ") (display skip) (newline)

(if (> fail 0)
    (error "rpi tests failed"))
