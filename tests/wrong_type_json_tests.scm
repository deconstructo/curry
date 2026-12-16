;;; Module procedures given a non-string raise (#745).

(import (scheme base) (scheme write) (scheme process-context) (curry json))

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline))))

(define-syntax refused
  (syntax-rules ()
    ((_ label expr)
     (check label (guard (e (#t 'refused)) expr) 'refused))))

(refused "json-parse" (json-parse 0))
(refused "json-load-file" (json-load-file 0))
(refused "json-dump-file" (json-dump-file 1 2))
(check "json-parse" (json-parse "1") 1)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
