;;; (curry rpi-board) -- which board this is, and what each connector pin reaches.
;;;
;;; A board file is a library (curry rpi-boards <id>) that exports `board`, made with
;;; make-board. <id> is a string from /proc/device-tree/compatible, for example
;;; |raspberrypi,4-model-b|, so the board's files need no list: adding a board is
;;; adding rpi-boards/<id>.scm to any module directory.
;;;
;;; What the chip (SoC) can do on each GPIO line is in (curry rpi-soc <chip>), shared
;;; by the boards that use it.
;;;
;;; Programs use the two procedures that (curry rpi) re-exports, rpi-board-info and
;;; rpi-pin-info. The rest is for board files and tests, and can change.

(define-library (curry rpi-board)
  (import (scheme base) (scheme file) (scheme eval) (curry private lang-aliases))
  (export
    make-board board? board-name board-status board-pins board-signal board-gpio
    board-functions make-soc soc? find-board compatible-strings gpio-chip-number
    pwm-chip-number pin-number rpi-board-info rpi-pin-info
    ṭuppi-lē'im 𒁾𒇲𒉌 ṭēm-sikkatim 𒅆𒆕)
  (begin
    ;; gpio:      signal symbol -> (device line), or #f if it is not a GPIO line.
    ;;            device is the controller's name in /sys/bus/platform/devices.
    ;; functions: signal symbol -> list of (kind bus-or-device role setup-tag):
    ;;              (i2c BUS sda|scl TAG)
    ;;              (spi BUS sclk|miso|mosi TAG)  (spi BUS (cs N) TAG)
    ;;              (pwm DEVICE CHANNEL TAG)
    (define-record-type <soc>
      (make-soc gpio functions) soc?
      (gpio soc-gpio) (functions soc-functions))

    ;; name:   string.   status: tested or untested, on the real board.
    ;; pins:   vector of 40 signals, pin 1 first: a symbol that the SoC knows, or a
    ;;         string for a pin that is not a GPIO line ("3.3V", "GND").
    ;; setup:  tag -> string that says how to enable the function, or #f if this
    ;;         board cannot use it. Such functions are not shown.
    (define-record-type <board>
      (%make-board name status soc pins setup) board?
      (name board-name) (status board-status) (soc board-soc) (pins board-pins)
      (setup board-setup))

    (define (make-board name status soc pins setup)
      (unless (and (vector? pins) (= (vector-length pins) 40))
        (error "make-board: a board has 40 pins" name))
      (%make-board name status soc pins setup))

    (define (board-signal b n) (vector-ref (board-pins b) (- n 1)))

    ;; (device line), or #f for a power pin
    (define (board-gpio b n)
      (let ((s (board-signal b n)))
        (and (symbol? s)
             (or ((soc-gpio (board-soc b)) s)
                 (error "the chip has no such GPIO line" s)))))

    ;; list of (kind bus-or-device role setup-text)
    (define (board-functions b n)
      (let ((s (board-signal b n)))
        (if (symbol? s)
            (let loop ((fs ((soc-functions (board-soc b)) s)) (acc '()))
              (if (null? fs)
                  (reverse acc)
                  (let* ((f (car fs)) (text ((board-setup b) (list-ref f 3))))
                    (loop (cdr fs)
                          (if text
                              (cons (list (car f) (cadr f) (list-ref f 2) text) acc)
                              acc)))))
            '())))

    ;;; ---- detection ----

    ;; The NUL-terminated strings of a device tree property, most specific first;
    ;; () if there is no such file.
    (define (read-strings path)
      (if (file-exists? path)
          (let ((port (open-binary-input-file path)))
            (let loop ((bytes '()) (acc '()))
              (let ((c (read-u8 port)))
                (cond ((and (not (eof-object? c)) (not (= c 0))) (loop (cons c bytes) acc))
                      (else
                        (let ((acc (if (null? bytes)
                                       acc
                                       (cons (utf8->string (apply bytevector (reverse bytes))) acc))))
                          (if (eof-object? c)
                              (begin (close-input-port port) (reverse acc))
                              (loop '() acc))))))))
          '()))

    (define (compatible-strings) (read-strings "/proc/device-tree/compatible"))

    ;; The id becomes part of a file name.
    (define (safe-id? id)
      (let loop ((cs (string->list id)))
        (or (null? cs)
            (and (or (char<=? #\a (car cs) #\z) (char<=? #\A (car cs) #\Z)
                     (char<=? #\0 (car cs) #\9) (memv (car cs) '(#\, #\- #\_ #\. #\+)))
                 (loop (cdr cs))))))

    (define (string-ends-with? s end)
      (let ((d (- (string-length s) (string-length end))))
        (and (>= d 0) (string=? (string-copy s d) end))))

    ;; The board of one id, or #f if there is no file for it. An error in the file,
    ;; also a missing import, is raised: the board would otherwise seem unknown.
    (define (load-board id)
      (let ((env (guard (e ((and (error-object? e)
                                 (eq? (error-object-code e) 'module-not-found)
                                 (string-ends-with? (error-object-message e)
                                                    (string-append "curry/rpi-boards/" id)))
                            #f))
                   (environment (list 'curry 'rpi-boards (string->symbol id))))))
        (and env
             (let ((b (eval 'board env)))
               (if (board? b) b (error "the board file does not define a board" id))))))

    ;; (id . board) for the first id that has a board file, or #f
    (define (find-board ids)
      (cond ((null? ids) #f)
            ((and (safe-id? (car ids)) (load-board (car ids)))
             => (lambda (b) (cons (car ids) b)))
            (else (find-board (cdr ids)))))

    (define found 'not-yet)
    (define (this-board)
      (when (eq? found 'not-yet) (set! found (find-board (compatible-strings))))
      found)

    ;;; ---- device numbers ----
    ;;; The kernel can number the chips differently after an update or a restart, so
    ;;; they are looked up by device name each time.

    (define (numbered-entry dir prefix)
      (let loop ((n 0))
        (cond ((= n 256) #f)
              ((file-exists? (string-append dir prefix (number->string n))) n)
              (else (loop (+ n 1))))))

    (define (device-directory device)
      (string-append "/sys/bus/platform/devices/" device "/"))
    ;; N of /dev/gpiochipN; #f if the device is not there
    (define (gpio-chip-number device)
      (numbered-entry (device-directory device) "gpiochip"))
    ;; N of /sys/class/pwm/pwmchipN; #f if the PWM output is not enabled
    (define (pwm-chip-number device)
      (numbered-entry (string-append (device-directory device) "pwm/") "pwmchip"))

    ;;; ---- what programs see ----

    ;; 'pin11 -> 11; #f if it is not the name of a pin of the 40-pin connector
    (define (pin-number x)
      (let loop ((n 1))
        (cond ((or (not (symbol? x)) (> n 40)) #f)
              ((eq? x (pin-name n)) n)
              (else (loop (+ n 1))))))
    (define (pin-name n) (string->symbol (string-append "pin" (number->string n))))

    ;; (rpi-board-info) -> alist, or #f on a board without a board file
    (define (rpi-board-info)
      (let ((b (this-board)))
        (and b
             (list (cons 'name (board-name (cdr b)))
                   (cons 'id (car b))
                   (cons 'status (board-status (cdr b)))))))

    ;; (rpi-pin-info 'pin11) -> alist:
    ;;   (signal . "GPIO1_A4")  the board maker's name of the line, or "3.3V", "GND"...
    ;;   (gpio 1 4)             arguments for gpio-open, or (gpio . #f)
    ;;   (functions (pwm CHIP CHANNEL HOW) (i2c BUS sda HOW) (spi BUS miso HOW) ...)
    ;; HOW says how to enable the function. CHIP is #f while the PWM is not enabled.
    (define (rpi-pin-info pin)
      (let ((n (pin-number pin)) (b (this-board)))
        (unless n (error "rpi-pin-info: expected a pin from 'pin1 to 'pin40" pin))
        (unless b
          (error "rpi-pin-info: there is no board file for this board; see \"Boards\" in docs/reference/module-rpi.md"
                 (compatible-strings)))
        (let* ((b (cdr b)) (signal (board-signal b n)) (gpio (board-gpio b n))
               (chip (and gpio (gpio-chip-number (car gpio)))))
          (list (cons 'pin pin)
                (cons 'signal (if (symbol? signal) (symbol->string signal) signal))
                (cons 'gpio (and chip (list chip (cadr gpio))))
                (cons 'functions
                      (map (lambda (f)
                             (if (eq? (car f) 'pwm)
                                 (cons 'pwm (cons (pwm-chip-number (cadr f)) (cddr f)))
                                 f))
                           (board-functions b n)))))))

    ;; lē'u "writing board" as for rpi-model: ṭuppi lē'im, "tablet of the board".
    ;; sikkatu "peg, nail" is a connector pin: ṭēm sikkatim, "report of the peg".
    (define-name-aliases
      (rpi-board-info ṭuppi-lē'im 𒁾𒇲𒉌)
      (rpi-pin-info ṭēm-sikkatim 𒅆𒆕))))
