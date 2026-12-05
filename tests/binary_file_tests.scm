;;; #573: open-binary-input-file and open-binary-output-file, R7RS (scheme file).

(import (scheme base) (scheme write) (scheme file) (scheme process-context))

(define pass 0)
(define fail 0)

(define (check label got expected)
  (if (equal? got expected)
      (begin (display "PASS: ") (display label) (newline)
             (set! pass (+ pass 1)))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

;; A random name, so parallel copies do not share the file.
(define path
  (string-append "/tmp/curry-binary-file-test-"
                 (number->string (random-integer 1000000000000)) ".bin"))

;; Every byte value, so NUL, newline, CR and bytes that are not UTF-8 are in.
(define all-bytes
  (let ((bv (make-bytevector 256)))
    (do ((i 0 (+ i 1))) ((= i 256) bv)
      (bytevector-u8-set! bv i i))))

(define out (open-binary-output-file path))
(check "output port is binary" (binary-port? out) #t)
(check "output port is not textual" (textual-port? out) #f)
(check "output port is an output port" (output-port? out) #t)
(write-bytevector all-bytes out)
(write-u8 255 out)
(close-port out)

(define in (open-binary-input-file path))
(check "input port is binary" (binary-port? in) #t)
(check "input port is not textual" (textual-port? in) #f)
(check "input port is an input port" (input-port? in) #t)
(check "peek-u8" (peek-u8 in) 0)
(check "all bytes round-trip" (read-bytevector 256 in) all-bytes)
(check "read-u8" (read-u8 in) 255)
(check "end of file" (eof-object? (read-u8 in)) #t)
(close-port in)

(check "call-with-port"
  (call-with-port (open-binary-input-file path)
    (lambda (p) (read-bytevector 3 p)))
  (bytevector 0 1 2))

(delete-file path)

(check "missing file raises a file error"
  (guard (e ((file-error? e) 'file-error))
    (open-binary-input-file path))
  'file-error)
(check "uncreatable file raises a file error"
  (guard (e ((file-error? e) 'file-error))
    (open-binary-output-file (string-append path "/no-such-directory/x")))
  'file-error)
(check "input name must be a string"
  (guard (e (#t 'raised)) (open-binary-input-file 5))
  'raised)
(check "output name must be a string"
  (guard (e (#t 'raised)) (open-binary-output-file 'x))
  'raised)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(when (> fail 0) (exit 1))
