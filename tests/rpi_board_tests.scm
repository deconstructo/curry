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
  (and (= (length f) 4)
       (case (car f)
         ((i2c) (and (exact-integer? (cadr f)) (memq (list-ref f 2) '(sda scl)) #t))
         ((spi) (and (exact-integer? (cadr f))
                     (or (memq (list-ref f 2) '(sclk miso mosi)) (pair? (list-ref f 2))) #t))
         ((pwm) (and (string? (cadr f)) (exact-integer? (list-ref f 2))))
         (else #f))
       (string? (list-ref f 3))))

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
           (raises? (lambda () (find-board '("test,not-a-board")))) #t)))

(check "pin-number" (map pin-number '(pin1 pin40 pin0 pin41 pin01 11 "pin11")) '(1 40 #f #f #f #f #f))
(check "rpi-pin-info refuses another name" (raises? (lambda () (rpi-pin-info 'gpio11))) #t)
(check "Akkadian names" (list (eq? ṭuppi-lē'im rpi-board-info) (eq? 𒁾𒇲𒉌 rpi-board-info)
                              (eq? ṭēm-sikkatim rpi-pin-info) (eq? 𒅆𒆕 rpi-pin-info))
       '(#t #t #t #t))
(check "a device that is not there" (list (gpio-chip-number "none.gpio") (pwm-chip-number "none.pwm")) '(#f #f))

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (= fail 0) 0 1))
