;;; A string whose UTF-8 byte length was changed by string-set! keeps its
;;; bytes in a separate buffer. Strings are allocated pointer-free, so the
;;; collector cannot see that buffer; it is kept alive by a finalizer
;;; registration (str_publish in src/builtins.c). Without it a collection
;;; frees the buffer while the string still uses it, and the string reads
;;; back as garbage (#633). A CURRY_GC_STRESS build (-DCURRY_GC_STRESS=ON)
;;; collects every few allocations and shows the failure reliably; in a
;;; normal build this is a smoke test.

(import (scheme base) (scheme write))

(define pass-count 0)
(define fail-count 0)
(define (check name expected actual)
  (if (equal? expected actual)
      (set! pass-count (+ pass-count 1))
      (begin (set! fail-count (+ fail-count 1))
             (display "FAIL: ") (display name)
             (display " expected ") (write expected)
             (display " got ") (write actual) (newline))))

(define (churn n)
  (do ((i 0 (+ i 1))) ((= i n))
    (let ((x (make-string 40 #\z)))
      (string-set! x 0 #\y)
      (string-set! x 1 #\λ))))

(define s (string-copy (make-string 30 #\a)))
(string-set! s 3 #\λ)      ; 1 byte -> 2 bytes: the string moves to a new buffer
(string-set! s 5 #\☃)      ; 1 byte -> 3 bytes
(define expected (string-append "aaaλa☃" (make-string 24 #\a)))

(churn 3000)
(check "contents survive allocation" expected s)
(churn 3000)
(check "length in characters" 30 (string-length s))
(string-set! s 0 #\😀)     ; 1 byte -> 4 bytes, replaces the buffer again
(churn 3000)
(check "contents survive a second width change"
       (string-append "😀aaλa☃" (make-string 24 #\a)) s)

(display "string ext gc tests: ") (display pass-count) (display " passed, ")
(display fail-count) (display " failed") (newline)
(if (> fail-count 0) (begin (display "SOME TESTS FAILED") (newline) (exit 1)) (begin (display "all OK") (newline)))
