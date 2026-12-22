;;; Writing to an input port is an error (R7RS 6.13.3). write-string and
;;; write-u8 took any port, and on an input string port appended the bytes
;;; to its own text (#890); write-char already refused.
(import (scheme base) (scheme write))

(define pass 0)
(define fail 0)
(define (check name got want)
  (if (equal? got want)
      (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display name)
             (display " got ") (write got)
             (display " want ") (write want) (newline))))
(define (raises? thunk) (guard (e (#t #t)) (thunk) #f))

(define in (open-input-string "abc"))
(check "write-string to an input string port raises"
  (raises? (lambda () (write-string "XYZ" in))) #t)
(check "the input port's text is unchanged" (read-line in) "abc")
(check "write-char to an input string port raises"
  (raises? (lambda () (write-char #\x (open-input-string "a")))) #t)
(define bin (open-input-bytevector (bytevector 1 2)))
(check "write-u8 to an input bytevector port raises"
  (raises? (lambda () (write-u8 9 bin))) #t)
(check "the input bytevector port's bytes are unchanged"
  (list (read-u8 bin) (read-u8 bin) (eof-object? (read-u8 bin))) '(1 2 #t))

(define out (open-output-string))
(write-string "ok" out)
(check "write-string to an output string port" (get-output-string out) "ok")
(define bout (open-output-bytevector))
(write-u8 7 bout)
(check "write-u8 to an output bytevector port" (get-output-bytevector bout) (bytevector 7))

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
