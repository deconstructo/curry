;;; rpi_board_tests.scm -- the board files of (curry rpi) and how they are found.
;;; Needs neither the C module nor hardware. CTest passes the ids of all files in
;;; lib/curry/modules/curry/rpi-boards in CURRY_RPI_BOARDS, separated by ":".

(import (scheme base) (scheme write) (scheme process-context) (curry rpi-board)
        (only (curry rpi-boards |rockchip,rk3588-orangepi-5-plus|) overlays))

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label) (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))
(define (raises? thunk) (guard (e (#t #t)) (thunk) #f))

(define (split s)
  (let loop ((cs (string->list s)) (word '()) (acc '()))
    (cond ((null? cs) (reverse (if (null? word) acc (cons (list->string (reverse word)) acc))))
          ((char=? (car cs) #\:) (loop (cdr cs) '() (cons (list->string (reverse word)) acc)))
          (else (loop (cdr cs) (cons (car cs) word) acc)))))
(define ids (split (or (get-environment-variable "CURRY_RPI_BOARDS")
                       "rockchip,rk3588-orangepi-5-plus:raspberrypi,4-model-b")))
(define (get id) (cdr (find-board (list id))))
(define all-pins (let loop ((n 40) (acc '())) (if (= n 0) acc (loop (- n 1) (cons n acc)))))

;;; every board file

;; the power pins are the same on every 40-pin connector
(define power
  '((1 . "3.3V") (17 . "3.3V") (2 . "5V") (4 . "5V") (6 . "GND") (9 . "GND") (14 . "GND")
    (20 . "GND") (25 . "GND") (30 . "GND") (34 . "GND") (39 . "GND")))

(define (function-ok? f)
  (and (= (length f) 5)
       (case (car f)
         ((i2c) (and (exact-integer? (cadr f)) (memq (list-ref f 2) '(sda scl)) #t))
         ((spi) (and (exact-integer? (cadr f))
                     (or (memq (list-ref f 2) '(sclk miso mosi)) (pair? (list-ref f 2))) #t))
         ((pwm) (and (string? (cadr f)) (exact-integer? (list-ref f 2))))
         (else #f))
       (string? (list-ref f 3))
       (procedure? (list-ref f 4))))

(define (check-board id)
  (define b (get id))
  (define (label text n) (string-append id " pin" (number->string n) ": " text))
  (check (string-append id ": status") (and (memq (board-status b) '(tested untested)) #t) #t)
  (check (string-append id ": name") (string? (board-name b)) #t)
  (for-each
    (lambda (n)
      (let ((s (board-signal b n)) (p (assv n power)))
        (if p
            (check (label "power pin" n) s (cdr p))
            (let ((gpio (board-gpio b n)))
              (check (label "GPIO line" n)
                     (and (pair? gpio) (string? (car gpio)) (exact-integer? (cadr gpio))) #t)
              (check (label "line used once" n)
                     (let loop ((m 1) (same '()))
                       (if (> m 40) same
                           (loop (+ m 1) (if (equal? (board-gpio b m) gpio) (cons m same) same))))
                     (list n))))
        (check (label "functions" n)
               (let loop ((fs (board-functions b n)))
                 (or (null? fs) (and (function-ok? (car fs)) (loop (cdr fs)))))
               #t)))
    all-pins))

(check "there are board files" (>= (length ids) 2) #t)
(for-each check-board ids)

;;; facts from the makers' documents

(define (functions id n) (map (lambda (f) (list (car f) (cadr f) (list-ref f 2)))
                              (board-functions (get id) n)))
(define opi "rockchip,rk3588-orangepi-5-plus")
(check "OPi 5 Plus pin11" (board-gpio (get opi) 11) '("fec20000.gpio" 4))
(check "OPi 5 Plus pin33" (board-gpio (get opi) 33) '("fec40000.gpio" 18))
(check "OPi 5 Plus pin3" (functions opi 3) '((i2c 2 sda) (pwm "fd8b0010.pwm" 0)))
(check "OPi 5 Plus pin24" (functions opi 24) '((spi 0 (cs 0))))
(check "OPi 5 Plus pin33 PWM14" (functions opi 33) '((pwm "febf0020.pwm" 0)))
(check "OPi 5 Plus pin13: not the fan's PWM3" (functions opi 13) '())

(define (contains? s part)
  (let ((n (string-length part)))
    (let loop ((i 0))
      (cond ((> (+ i n) (string-length s)) #f)
            ((string=? (string-copy s i (+ i n)) part) #t)
            (else (loop (+ i 1)))))))
(for-each   ; a misspelt overlay would be on no pin
  (lambda (o)
    (check (string-append "overlay is on a pin: " (symbol->string o))
           (let loop ((n 1))
             (and (<= n 40)
                  (or (let try ((fs (board-functions (get opi) n)))
                        (and (pair? fs)
                             (or (contains? (list-ref (car fs) 3) (string-append "add " (symbol->string o)))
                                 (try (cdr fs)))))
                      (loop (+ n 1)))))
           #t))
  overlays)

(for-each
  (lambda (id gpio pwm)
    (define (check-pi text got expected) (check (string-append id " " text) got expected))
    (check-pi "pin11" (board-gpio (get id) 11) (list gpio 17))
    (check-pi "pin40" (board-gpio (get id) 40) (list gpio 21))
    (check-pi "pin3" (functions id 3) '((i2c 1 sda)))
    (check-pi "pin5" (functions id 5) '((i2c 1 scl)))
    (check-pi "pin24" (functions id 24) '((spi 0 (cs 0))))
    (check-pi "pin12" (functions id 12) (list (list 'pwm pwm 0) '(spi 1 (cs 0))))
    (check-pi "pin33" (functions id 33) (list (list 'pwm pwm 1))))
  '("raspberrypi,4-model-b" "raspberrypi,3-model-b" "raspberrypi,3-model-b-plus")
  '("fe200000.gpio" "3f200000.gpio" "3f200000.gpio")
  '("fe20c000.pwm" "3f20c000.pwm" "3f20c000.pwm"))

;;; which functions are connected now, with device trees made up here

(define (tree . entries)   ; path, then a string or a list of numbers below 256
  (lambda (path)
    (let ((e (assoc path entries)))
      (and e (if (string? (cadr e))
                 (bytevector-append (string->utf8 (cadr e)) (bytevector 0))
                 (apply bytevector-append (map (lambda (n) (bytevector 0 0 0 n)) (cadr e))))))))
(define (pins-on id kind tree)   ; (pin role) of each connected function of a kind
  (parameterize ((device-tree tree))
    (apply append
      (map (lambda (n)
             (apply append
               (map (lambda (f) (if (and (eq? (car f) kind) ((list-ref f 4)))
                                    (list (list n (cadr f) (list-ref f 2))) '()))
                    (board-functions (get id) n))))
           all-pins))))

(define opi-tree
  (tree '("/pwm@fd8b0000/pinctrl-0" (9)) '("/pwm@fd8b0000/status" "okay")
        '("/pinctrl/pwm0/pwm0m0-pins/phandle" (8)) '("/pinctrl/pwm0/pwm0m2-pins/phandle" (9))
        '("/aliases/spi0" "/spi@feb00000") '("/spi@feb00000/pinctrl-0" (5 6))
        '("/pinctrl/spi0/spi0m2-pins/phandle" (6)) '("/pinctrl/spi0/spi0m2-cs0/phandle" (5))
        '("/pinctrl/spi0/spi0m2-cs1/phandle" (7))
        '("/aliases/i2c2" "/i2c@feaa0000") '("/i2c@feaa0000/pinctrl-0" (3))
        '("/i2c@feaa0000/status" "disabled") '("/pinctrl/i2c2/i2c2m0-xfer/phandle" (3))))
(check "PWM0 is on pin 22, not on pin 5" (pins-on opi 'pwm opi-tree) '((22 "fd8b0000.pwm" 0)))
(check "SPI0 with one CS" (pins-on opi 'spi opi-tree)
       '((19 0 mosi) (21 0 miso) (23 0 sclk) (24 0 (cs 0))))
(check "a disabled bus" (pins-on opi 'i2c opi-tree) '())
(check "no device tree: nothing is connected" (pins-on opi 'pwm (tree)) '())
(check "OPi 5 Plus pin29: not the infrared receiver's PWM15" (functions opi 29) '((i2c 8 sda)))

(define pi4 "raspberrypi,4-model-b")
(define pi-gpio "/soc/gpio@7e200000/")
(define (pi-tree pwm-lines)
  (tree '("/soc/pwm@7e20c000/pinctrl-0" (4)) '("/soc/pwm@7e20c000/status" "okay")
        (list (string-append pi-gpio "pwm_pins/phandle") '(4))
        (list (string-append pi-gpio "pwm_pins/brcm,pins") pwm-lines)
        '("/soc/spi@7e204000/pinctrl-0" (1 2)) '("/soc/spi@7e204000/status" "okay")
        (list (string-append pi-gpio "spi0_pins/phandle") '(1))
        (list (string-append pi-gpio "spi0_pins/brcm,pins") '(9 10 11))
        (list (string-append pi-gpio "spi0_cs_pins/phandle") '(2))
        (list (string-append pi-gpio "spi0_cs_pins/brcm,pins") '(8 7))))
(check "Pi: PWM on GPIO12 is pin 32 only" (pins-on pi4 'pwm (pi-tree '(12))) '((32 "fe20c000.pwm" 0)))
(check "Pi: both PWM channels" (pins-on pi4 'pwm (pi-tree '(18 19)))
       '((12 "fe20c000.pwm" 0) (35 "fe20c000.pwm" 1)))
(check "Pi: SPI0" (pins-on pi4 'spi (pi-tree '(18)))
       '((19 0 mosi) (21 0 miso) (23 0 sclk) (24 0 (cs 0)) (26 0 (cs 1))))
(check "Pi: pins 27 and 28 are for an add-on board" (append (functions pi4 27) (functions pi4 28)) '())
(check "compatible strings"
       (parameterize ((device-tree (lambda (p) (and (equal? p "/compatible") (string->utf8 "a,b\x0;c,d\x0;")))))
         (compatible-strings))
       '("a,b" "c,d"))
(check "malformed properties: a string without its NUL, an incomplete number"
       (parameterize ((device-tree (lambda (p) (if (equal? p "/compatible")
                                                   (string->utf8 "a,b\x0;c,d")
                                                   (bytevector 0 0 0 1 0 0)))))
         (list (compatible-strings) (cells "/x")))
       '(("a,b" "c,d") (1)))

;;; opening a pin by name: the numbers for the C procedures, or an error

(define (opens id tree kind pin)   ; list of numbers, or the text of the error
  (parameterize ((device-tree tree)
                 (path-exists (lambda (p) (member p '("/sys/bus/platform/devices/fec20000.gpio/gpiochip7"
                                                      "/sys/bus/platform/devices/fe200000.gpio/gpiochip0"
                                                      "/sys/bus/platform/devices/fd8b0000.pwm/pwm/pwmchip3")))))
    (guard (e (#t (error-object-message e))) (open-arguments kind pin (get id)))))
(define (refused label id tree kind pin part)
  (check label (let ((r (opens id tree kind pin))) (if (and (string? r) (contains? r part)) #t r)) #t))

(check "gpio by name, chips renumbered" (opens opi opi-tree 'gpio 'pin11) '(7 4))
(check "spi by its chip-select pin" (opens opi opi-tree 'spi 'pin24) '(0 0))
(check "pwm by name" (opens opi opi-tree 'pwm 'pin22) '(3 0))
(check "i2c by either pin"
       (let ((t (tree '("/aliases/i2c2" "/i2c@feaa0000") '("/i2c@feaa0000/pinctrl-0" (3))
                      '("/pinctrl/i2c2/i2c2m0-xfer/phandle" (3)))))
         (list (opens opi t 'i2c 'pin3) (opens opi t 'i2c 'pin5)))
       '((2) (2)))
(check "the same names on a Pi 4"
       (list (opens pi4 (pi-tree '(18)) 'gpio 'pin11) (opens pi4 (pi-tree '(18)) 'spi 'pin26))
       '((0 17) (0 1)))
(refused "a power pin" opi opi-tree 'gpio 'pin1 "3.3V")
(refused "gpio on a pin in use" opi opi-tree 'gpio 'pin24 "connected to SPI")
(refused "gpio on a pin whose function the board file leaves out (the fan's PWM3)" opi
         (tree '("/pwm@fd8b0030/pinctrl-0" (4)) '("/pinctrl/pwm3/pwm3m3-pins/phandle" (4)))
         'gpio 'pin13 "connected to PWM")
(refused "gpio on a chip that is not there" opi opi-tree 'gpio 'pin12 "fec40000.gpio")
(refused "PWM0 is enabled on another pin" opi opi-tree 'pwm 'pin5 "add pwm0-m0")
(refused "a disabled bus, with how to enable it" opi opi-tree 'i2c 'pin3 "add i2c2-m0")
(refused "SPI on a data line" opi opi-tree 'spi 'pin19 "chip-select")
(refused "a pin without the function" opi opi-tree 'pwm 'pin13 "no PWM")
(refused "a power pin has no bus" opi opi-tree 'i2c 'pin1 "no I2C")
(refused "PWM enabled, but no driver" pi4 (pi-tree '(18)) 'pwm 'pin12 "no PWM chip")
(refused "not a pin name" opi opi-tree 'gpio 'pin99 "pin1 to 'pin40")
(refused "a number is not a pin name" opi opi-tree 'pwm 11 "pin1 to 'pin40")

;;; what the open procedures of (curry rpi) pass on; list stands for the C procedure

(define this-is-opi
  (let ((opi-id (string-append opi "\x0;")))
    (lambda (path) (if (equal? path "/compatible") (string->utf8 opi-id) (opi-tree path)))))
(define (by-name kind . args)
  (parameterize ((device-tree this-is-opi) (path-exists (lambda (p) #t)))
    (guard (e (#t (error-object-message e))) (apply (open-by-name kind list) args))))
(check "a name becomes the numbers, the rest follows"
       (list (cdr (by-name 'gpio 'pin11 'output)) (by-name 'spi 'pin24 1000000 0) (cdr (by-name 'pwm 'pin22)))
       '((4 output) (0 0 1000000 0) (0)))
(check "numbers are passed on" (list (by-name 'gpio 0 17 'input) (by-name 'i2c 5)) '((0 17 input) (5)))
(check "so is a wrong number of arguments" (list (by-name 'gpio) (by-name 'gpio 0 'input) (by-name 'pwm 1 2 3))
       '(() (0 input) (1 2 3)))
(check "a wrong name" (contains? (by-name 'i2c 'sda) "pin1 to 'pin40") #t)

;;; finding the board

(check "the first id with a file is used"
       (car (find-board '("nobody,unknown" "raspberrypi,4-model-b" "brcm,bcm2711")))
       "raspberrypi,4-model-b")
(check "an unknown board" (find-board '("nobody,unknown" "nobody,chip")) #f)
(check "no device tree" (find-board '()) #f)
(check "an id is not a path" (find-board '("../rpi-boards/raspberrypi,4-model-b" "/etc/passwd" "")) #f)
(check "a board has 40 pins" (raises? (lambda () (make-board "x" 'untested #f #(1 2) #f))) #t)
(let ((dir (get-environment-variable "CURRY_RPI_TEST_BOARDS")))   ; tests/rpi_board_lib
  (when dir
    (check "a board file with a missing import is an error, not an unknown board"
           (raises? (lambda () (find-board '("test,missing-import")))) #t)
    (check "a file that defines no board is an error"
           (raises? (lambda () (find-board '("test,not-a-board")))) #t)
    (check "a copied file with the old id in it is explained"
           (guard (e (#t (contains? (error-object-message e) "define-library")))
             (find-board '("test,old-id")))
           #t)))

(check "pin-number" (map pin-number '(pin1 pin40 pin0 pin41 pin01 11 "pin11")) '(1 40 #f #f #f #f #f))
(check "rpi-pin-info refuses another name" (raises? (lambda () (rpi-pin-info 'gpio11))) #t)
(check "Akkadian names" (list (eq? ṭuppi-lē'im rpi-board-info) (eq? 𒁾𒇲𒉌 rpi-board-info)
                              (eq? ṭēm-sikkatim rpi-pin-info) (eq? 𒅆𒆕 rpi-pin-info))
       '(#t #t #t #t))
(check "a device that is not there" (list (gpio-chip-number "none.gpio") (pwm-chip-number "none.pwm")) '(#f #f))

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (= fail 0) 0 1))
