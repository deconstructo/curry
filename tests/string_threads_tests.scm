;;; One thread changes the UTF-8 width of a character in a string
;;; (string-set! with a different width replaces the string's buffer and
;;; length) while other threads read the same string with string-append,
;;; string-copy, substring, string->list and string-ref. Every read takes
;;; its pointer and length from one consistent view of the string, so it
;;; sees a whole old buffer or a whole new one and never reads past a
;;; buffer's end (#633). The test checks that the readers get strings back
;;; and nothing crashes; run under AddressSanitizer it catches an
;;; out-of-bounds read.
;;;
;;; It does NOT check that the contents are meaningful. Sharing a mutable
;;; string between threads is undefined (docs/reference/concurrency.md): the
;;; cached character count can be stale after a race, so lengths are not
;;; asserted here.

(import (scheme base) (scheme write) (srfi s18 multithreading))

(define pass-count 0)
(define fail-count 0)
(define (check name expected actual)
  (if (equal? expected actual)
      (set! pass-count (+ pass-count 1))
      (begin (set! fail-count (+ fail-count 1))
             (display "FAIL: ") (display name)
             (display " expected ") (write expected)
             (display " got ") (write actual) (newline))))

(define nchars 40)
(define s (string-copy (make-string nchars #\a)))
(define rounds 20000)
(define bad 0)
(define done #f)
(define finished #f)

(define (writer)
  (dynamic-wind
    (lambda () #f)
    writer-body
    (lambda () (set! done #t))))
(define (writer-body)
  (let loop ((i 0))
    (when (< i rounds)
      ;; widths 1, 3, 4, 2 bytes in turn: every step replaces the buffer
      (string-set! s 0 #\a)
      (string-set! s 0 #\☃)
      (string-set! s 0 #\😀)
      (string-set! s 0 #\é)
      (loop (+ i 1))))
  (set! finished #t))

(define (reader)
  (let loop ()
    (unless done
      (unless (and (string? (string-append s ""))
                   (string? (string-copy s))
                   (string? (string-append "x" s "y"))
                   (list? (string->list s)))
        (set! bad (+ bad 1)))
      ;; substring and string-ref may raise on a string whose cached
      ;; character count is stale; a raised error is fine, a crash is not
      (guard (e (#t #f)) (substring s 0 nchars))
      (guard (e (#t #f)) (string-ref s 0))
      (loop))))

(define threads
  (list (make-thread writer) (make-thread reader) (make-thread reader) (make-thread reader)))
(for-each thread-start! threads)
(for-each thread-join! threads)

(check "readers always got strings back" 0 bad)
(check "writer finished without an error" #t finished)

(display "string thread tests: ") (display pass-count) (display " passed, ")
(display fail-count) (display " failed") (newline)
(if (> fail-count 0) (begin (display "SOME TESTS FAILED") (newline) (exit 1)) (begin (display "all OK") (newline)))
