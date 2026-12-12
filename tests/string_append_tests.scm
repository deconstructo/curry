;;; string-append (R7RS 6.7): results, argument checking, and that the cost
;;; grows linearly with the number of arguments (#629). It used to copy the
;;; growing result once per argument.

(import (scheme base) (scheme write) (scheme char) (scheme time))

(define pass-count 0)
(define fail-count 0)
(define (check name expected actual)
  (if (equal? expected actual)
      (set! pass-count (+ pass-count 1))
      (begin (set! fail-count (+ fail-count 1))
             (display "FAIL: ") (display name)
             (display " expected ") (write expected)
             (display " got ") (write actual) (newline))))

(check "no arguments" "" (string-append))
(check "one argument" "abc" (string-append "abc"))
(check "two arguments" "abcd" (string-append "ab" "cd"))
(check "empty strings in the middle" "ab" (string-append "" "a" "" "b" ""))
(check "many arguments" "abcdefgh" (string-append "a" "b" "c" "d" "e" "f" "g" "h"))
(check "multibyte characters" "λ→é☃" (string-append "λ" "→" "é" "☃"))
(check "length counts characters" 4 (string-length (string-append "λ" "→" "é" "☃")))

;; The result is a new string, also for one argument.
(let* ((a (make-string 3 #\x)) (b (string-append a)))
  (string-set! b 0 #\y)
  (check "one argument is copied" "xxx" a))

(check "non-string first" 'caught
       (guard (e (#t 'caught)) (string-append 1 "a")))
(check "non-string last" 'caught
       (guard (e (#t 'caught)) (string-append "a" "b" 'c)))
(check "non-string in the middle" 'caught
       (guard (e (#t 'caught)) (string-append "a" 2 "b")))

;; apply on a long list: 100000 parts must be fast. The quadratic version
;; took seconds for 80000; this takes a few milliseconds. The bound is
;; generous so a loaded machine does not fail it.
(define (repeat n x) (let loop ((i 0) (acc '())) (if (= i n) acc (loop (+ i 1) (cons x acc)))))
(let* ((parts (repeat 100000 "ab"))
       (t0 (current-jiffy))
       (s (apply string-append parts))
       (ms (/ (* 1000.0 (- (current-jiffy) t0)) (jiffies-per-second))))
  (check "long apply: length" 200000 (string-length s))
  (check "long apply: fast" #t (< ms 1000.0)))

(display "string-append tests: ") (display pass-count) (display " passed, ")
(display fail-count) (display " failed") (newline)
(if (> fail-count 0) (begin (display "SOME TESTS FAILED") (newline) (exit 1)) (begin (display "all OK") (newline)))
