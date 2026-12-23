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
    board-functions make-soc soc? device-tree group-selected? cells find-board
    compatible-strings gpio-chip-number
    pwm-chip-number path-exists pin-number open-arguments open-by-name rpi-board-info rpi-pin-info
    ṭuppi-lē'im 𒁾𒇲𒉌 ṭēm-sikkatim 𒅆𒆕)
  (begin
    ;; gpio:      signal symbol -> (device line), or #f if it is not a GPIO line.
    ;;            device is the controller's name in /sys/bus/platform/devices.
    ;; functions: signal symbol -> list of (kind bus-or-device role setup-tag on?):
    ;;              (i2c BUS sda|scl TAG ON?)
    ;;              (spi BUS sclk|miso|mosi TAG ON?)  (spi BUS (cs N) TAG ON?)
    ;;              (pwm DEVICE CHANNEL TAG ON?)
    ;;            on? is a thunk: is the function connected to this line now? That the
    ;;            controller works is not enough: it can be connected to other lines.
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

    ;; list of (kind bus-or-device role setup-text on?)
    (define (board-functions b n)
      (let ((s (board-signal b n)))
        (if (symbol? s)
            (let loop ((fs ((soc-functions (board-soc b)) s)) (acc '()))
              (if (null? fs)
                  (reverse acc)
                  (let* ((f (car fs)) (text ((board-setup b) (list-ref f 3))))
                    (loop (cdr fs)
                          (if text
                              (cons (list (car f) (cadr f) (list-ref f 2) text (list-ref f 4)) acc)
                              acc)))))
            '())))

    ;;; ---- detection ----

    ;; The value of a property of the running system's device tree as a bytevector,
    ;; or #f if there is none. A parameter, so that tests can supply another tree.
    (define (read-property path)
      (let ((file (string-append "/proc/device-tree" path)))
        (and (file-exists? file)
             (let* ((port (open-binary-input-file file)) (bytes (read-bytevector 65536 port)))
               (close-input-port port)
               (if (eof-object? bytes) (bytevector) bytes)))))
    (define device-tree (make-parameter read-property))

    ;; A property that holds NUL-terminated strings; () if there is none.
    (define (strings path)
      (let ((bytes (or ((device-tree) path) (bytevector))))
        (let loop ((i 0) (start 0) (acc '()))
          (cond ((= i (bytevector-length bytes))
                 (reverse (if (= i start) acc (cons (utf8->string bytes start i) acc))))
                ((= 0 (bytevector-u8-ref bytes i))
                 (loop (+ i 1) (+ i 1) (cons (utf8->string bytes start i) acc)))
                (else (loop (+ i 1) start acc))))))

    ;; A property that holds 32-bit numbers, high byte first; () if there is none.
    (define (cells path)
      (let ((bytes (or ((device-tree) path) (bytevector))))
        (let loop ((i (* 4 (- (quotient (bytevector-length bytes) 4) 1))) (acc '()))
          (if (< i 0)
              acc
              (loop (- i 4)
                    (cons (+ (* 16777216 (bytevector-u8-ref bytes i))
                             (* 65536 (bytevector-u8-ref bytes (+ i 1)))
                             (* 256 (bytevector-u8-ref bytes (+ i 2)))
                             (bytevector-u8-ref bytes (+ i 3)))
                          acc))))))

    ;; Is the controller enabled, and connected to the lines of this pin group? Both
    ;; are paths in the device tree; controller can also be an alias, such as "i2c2".
    (define (group-selected? controller group)
      (let* ((alias (and (not (char=? (string-ref controller 0) #\/))
                         (strings (string-append "/aliases/" controller))))
             (node (cond ((not alias) controller) ((pair? alias) (car alias)) (else #f)))
             (handle (cells (string-append group "/phandle"))))
        (and node (pair? handle)
             (memv (car handle) (cells (string-append node "/pinctrl-0")))
             (member (strings (string-append node "/status")) '(() ("okay") ("ok")))
             #t)))

    ;; most specific first
    (define (compatible-strings) (strings "/compatible"))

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
             (let ((b (guard (e (#t #f)) (eval 'board env))))
               (if (board? b)
                   b
                   (error "the board file does not define `board`; compare the id in its define-library line with its file name" id))))))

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

    (define path-exists (make-parameter file-exists?))   ; tests supply another one

    (define (numbered-entry dir prefix)
      (let loop ((n 0))
        (cond ((= n 256) #f)
              (((path-exists) (string-append dir prefix (number->string n))) n)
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

    ;; The pin's number and the board, or an error that starts with the caller's name.
    (define (checked-pin who pin)
      (or (pin-number pin)
          (error (string-append who ": expected a pin from 'pin1 to 'pin40") pin)))
    (define (checked-board who)
      (let ((b (this-board)))
        (if b
            (cdr b)
            (error (string-append who ": there is no board file for this board; see \"Boards\" in docs/reference/module-rpi.md")
                   (compatible-strings)))))

    ;; What the open procedure of (curry rpi-core) needs to open a pin:
    ;;   gpio -> (chip line)   i2c -> (bus)   spi -> (bus device)   pwm -> (chip channel)
    ;; Raises if the pin has no such function or the function is not enabled now.
    (define (open-arguments kind pin . maybe-board)
      (define who (string-append (symbol->string kind) "-open"))
      (define n (checked-pin who pin))
      (define b (if (null? maybe-board) (checked-board who) (car maybe-board)))
      (define (fail . parts)
        (error (apply string-append who ": " (symbol->string pin) " " parts)))
      (define (kind-name k) (cdr (assq k '((i2c . "I2C") (spi . "SPI") (pwm . "PWM")))))
      (define (usable? f)       ; only a chip-select pin names an SPI device
        (and (eq? (car f) kind) (or (not (eq? kind 'spi)) (pair? (list-ref f 2)))))
      (define (on? f) ((list-ref f 4)))
      (define (first-on fs)
        (cond ((null? fs) #f) ((on? (car fs)) (car fs)) (else (first-on (cdr fs)))))
      (define functions (board-functions b n))

      (define (gpio)
        (let ((line (board-gpio b n)))
          (unless line (fail "is a power pin (" (board-signal b n) ")"))
          ;; Opening it as GPIO would disconnect the function while it is in use. This
          ;; asks the chip's table, which has functions that the board does not offer.
          (let ((used (first-on ((soc-functions (board-soc b)) (board-signal b n)))))
            (when used
              (fail "is connected to " (kind-name (car used))
                    " now; disable that first, or open the line by its numbers")))
          (let ((chip (gpio-chip-number (car line))))
            (unless chip (fail "belongs to " (car line) ", which this system does not have"))
            (list chip (cadr line)))))

      (define (bus)
        (let* ((mine (let loop ((fs functions) (acc '()))
                       (cond ((null? fs) (reverse acc))
                             ((usable? (car fs)) (loop (cdr fs) (cons (car fs) acc)))
                             (else (loop (cdr fs) acc)))))
               (f (first-on mine)))
          (cond ((null? mine)
                 (if (and (eq? kind 'spi) (assq 'spi functions))
                     (fail "is a clock or data line of SPI; name the chip-select pin")
                     (fail "has no " (kind-name kind) " function on this board"
                           (if (eq? kind 'spi) " that selects a device" ""))))
                ((not f)
                 (fail "has " (kind-name kind) ", but it is not enabled: " (list-ref (car mine) 3)))
                ((eq? kind 'i2c) (list (cadr f)))
                ((eq? kind 'spi) (list (cadr f) (cadr (list-ref f 2))))
                (else
                  (let ((chip (pwm-chip-number (cadr f))))
                    (unless chip
                      (fail "has PWM enabled, but the system shows no PWM chip for " (cadr f)))
                    (list chip (list-ref f 2)))))))

      (if (eq? kind 'gpio) (gpio) (bus)))

    ;; The open procedure for kind: core is the C procedure, which takes numbers. The
    ;; name of a pin can stand in place of the numbers. All else is left to core, so
    ;; that a wrong count or type of arguments gives its message.
    (define (open-by-name kind core)
      (lambda args
        (if (and (pair? args) (symbol? (car args)))
            (apply core (append (open-arguments kind (car args)) (cdr args)))
            (apply core args))))

    ;; (rpi-pin-info 'pin11) -> alist:
    ;;   (signal . "GPIO1_A4")  the board maker's name of the line, or "3.3V", "GND"...
    ;;   (gpio 1 4)             arguments for gpio-open, or (gpio . #f)
    ;;   (functions (pwm CHIP CHANNEL HOW) (i2c BUS sda HOW) (spi BUS miso HOW) ...)
    ;; HOW is the symbol enabled if the function is connected to this pin now, or else
    ;; a string that says how to enable it. CHIP is #f if it is not enabled.
    (define (rpi-pin-info pin)
      (let ((n (checked-pin "rpi-pin-info" pin)) (b (checked-board "rpi-pin-info")))
        (let* ((signal (board-signal b n)) (gpio (board-gpio b n))
               (chip (and gpio (gpio-chip-number (car gpio)))))
          (list (cons 'pin pin)
                (cons 'signal (if (symbol? signal) (symbol->string signal) signal))
                (cons 'gpio (and chip (list chip (cadr gpio))))
                (cons 'functions
                      (map (lambda (f)
                             (let ((on ((list-ref f 4))))
                               (list (car f)
                                     (if (eq? (car f) 'pwm)
                                         (and on (pwm-chip-number (cadr f)))
                                         (cadr f))
                                     (list-ref f 2)
                                     (if on 'enabled (list-ref f 3)))))
                           (board-functions b n)))))))

    ;; lē'u "writing board" as for rpi-model: ṭuppi lē'im, "tablet of the board".
    ;; sikkatu "peg, nail" is a connector pin: ṭēm sikkatim, "report of the peg".
    (define-name-aliases
      (rpi-board-info ṭuppi-lē'im 𒁾𒇲𒉌)
      (rpi-pin-info ṭēm-sikkatim 𒅆𒆕))))
