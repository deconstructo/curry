;;; The list reader (#771, #777): a long flat literal does not overflow the C
;;; stack, and a dot is read as a dotted tail only in a list, never in a
;;; vector, a bytevector or #oct(...).
(import (scheme base) (scheme write) (scheme read) (scheme process-context))

(define pass 0)
(define fail 0)
(define (check name got want)
  (if (equal? got want)
      (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display name)
             (display " got ") (write got)
             (display " want ") (write want) (newline))))
(define (rd s) (read (open-input-string s)))
(define (rd-error? s) (guard (e (#t #t)) (rd s) #f))

;; ---- #777: no dotted tail in a vector or bytevector
(check "#(1 . 2)" (rd-error? "#(1 . 2)") #t)
(check "#(1 . (2))" (rd-error? "#(1 . (2))") #t)
(check "#u8(1 . 2)" (rd-error? "#u8(1 . 2)") #t)
(check "#u8(1 . (2))" (rd-error? "#u8(1 . (2))") #t)
(check "#(. 1)" (rd-error? "#(. 1)") #t)
(check "a vector still reads" (rd "#(1 2 3)") (vector 1 2 3))
(check "a symbol with a dot in a vector" (rd "#(a ... b)") (vector 'a '... 'b))
(check "a decimal in a vector" (rd "#(.5 1.5)") (vector 0.5 1.5))
(check "an empty vector" (rd "#()") (vector))
(check "a bytevector still reads" (rd "#u8(1 2 255)") (bytevector 1 2 255))
(check "a comment before the close of a vector" (rd "#(1 #;2)") (vector 1))

;; ---- lists keep their dotted tail
(check "(1 . 2)" (rd "(1 . 2)") '(1 . 2))
(check "(1 2 . 3)" (rd "(1 2 . 3)") '(1 2 . 3))
(check "(1 . (2))" (rd "(1 . (2))") '(1 2))
(check "(a . ...)" (rd "(a . ...)") '(a . ...))
(check "(a ... . b)" (rd "(a ... . b)") '(a ... . b))
(check "(... a)" (rd "(... a)") '(... a))
(check "(.5 .25)" (rd "(.5 .25)") '(0.5 0.25))
(check "(. 1) is an error" (rd-error? "(. 1)") #t)
(check "(#;a . b) is an error" (rd-error? "(#;a . b)") #t)
(check "(a #;b . c)" (rd "(a #;b . c)") '(a . c))
(check "(a . b #;c)" (rd "(a . b #;c)") '(a . b))
(check "(a #;b)" (rd "(a #;b)") '(a))
(check "(a . b c) is an error" (rd-error? "(a . b c)") #t)
(check "(a . ) is an error" (rd-error? "(a . )") #t)
(check "an unterminated list" (rd-error? "(a b") #t)
(check "[a b . c]" (rd "[a b . c]") '(a b . c))
(check "nested" (rd "((a . b) (c) ())") '((a . b) (c) ()))
(check "a quoted list" (rd "'(1 2 . 3)") ''(1 2 . 3))

;; ---- #771: a long flat list
(define (repeat-string piece n)
  (let ((out (open-output-string)))
    (write-string "(" out)
    (do ((i 0 (+ i 1))) ((= i n))
      (write-string piece out) (write-string " " out))
    (write-string ")" out)
    (get-output-string out)))
(check "200000 numbers" (length (rd (repeat-string "1" 200000))) 200000)
(check "200000 strings" (length (rd (repeat-string "\"abc\"" 200000))) 200000)
(check "200000 short sub-lists" (length (rd (repeat-string "(1)" 200000))) 200000)
(check "200000 symbols" (length (rd (repeat-string "foo" 200000))) 200000)
(check "200000 dotted-prefix symbols" (length (rd (repeat-string "..." 200000))) 200000)
(check "the elements keep their order"
  (let ((l (rd "(1 2 3 4 5 6 7 8 9 10)"))) (list (car l) (list-ref l 9)))
  '(1 10))
(check "a vector of 200000" (vector-length (rd (string-append "#" (repeat-string "1" 200000)))) 200000)
(check "a bytevector of 200000" (bytevector-length (rd (string-append "#u8" (repeat-string "1" 200000)))) 200000)
(check "a long list with a dotted tail"
  (let ((l (rd (string-append "(" (apply string-append (make-list 100000 "1 ")) ". 2)"))))
    (let loop ((l l) (n 0)) (if (pair? l) (loop (cdr l) (+ n 1)) (list n l))))
  '(100000 2))

;; ---- nesting is still limited
(check "100000 levels of nesting raise instead of crashing"
  (guard (e (#t 'raised)) (rd (make-string 100000 #\()) 'read)
  'raised)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
