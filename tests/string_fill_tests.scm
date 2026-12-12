;;; string-fill! (R7RS 6.7) with a fill character whose UTF-8 width differs
;;; from the characters it replaces. It used to overwrite bytes in place, so
;;; (string-fill! (make-string 3 #\a) #\☃) left a string of one character
;;; (#635).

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

(define (filled n init ch . range)
  (let ((s (string-copy (make-string n init))))
    (apply string-fill! s ch range)
    s))

(check "same width, whole string" "bbb" (filled 3 #\a #\b))
(check "1 byte -> 3 bytes" "☃☃☃" (filled 3 #\a #\☃))
(check "length after widening" 3 (string-length (filled 3 #\a #\☃)))
(check "1 byte -> 2 bytes" "éééé" (filled 4 #\a #\é))
(check "1 byte -> 4 bytes" "😀😀" (filled 2 #\a #\😀))
(check "3 bytes -> 1 byte" "xxx" (filled 3 #\☃ #\x))
(check "4 bytes -> 2 bytes" "éé" (filled 2 #\😀 #\é))
(check "empty string" "" (filled 0 #\a #\☃))

;; a range inside the string
(check "start only" "aa☃☃" (filled 4 #\a #\☃ 2))
(check "start and end" "a☃☃a" (filled 4 #\a #\☃ 1 3))
(check "empty range" "aaaa" (filled 4 #\a #\☃ 2 2))
(check "range of wide characters, narrower fill" "☃xx☃" (filled 4 #\☃ #\x 1 3))

;; a string that already mixes widths
(let ((s (string-copy "aé☃😀z")))
  (string-fill! s #\q 1 4)
  (check "mixed widths, middle filled" "aqqqz" s)
  (check "mixed widths, length" 5 (string-length s)))
(let ((s (string-copy "aé☃😀z")))
  (string-fill! s #\λ)
  (check "mixed widths, whole string" "λλλλλ" s))

;; the string stays usable afterwards
(let ((s (filled 4 #\a #\☃)))
  (check "string-ref after widening" #\☃ (string-ref s 3))
  (string-set! s 0 #\b)
  (check "string-set! after widening" "b☃☃☃" s)
  (check "substring after widening" "☃☃" (substring s 1 3))
  (check "string-append after widening" "b☃☃☃!" (string-append s "!")))

;; errors
(check "start after end" 'caught
       (guard (e (#t 'caught)) (string-fill! (string-copy "abcd") #\x 3 1)))
(check "end past the length" 'caught
       (guard (e (#t 'caught)) (string-fill! (string-copy "abcd") #\x 0 9)))
(check "negative start" 'caught
       (guard (e (#t 'caught)) (string-fill! (string-copy "abcd") #\x -1)))
(check "fill is not a character" 'caught
       (guard (e (#t 'caught)) (string-fill! (string-copy "abcd") "x")))
(let ((s (string-copy "abcd")))
  (guard (e (#t #f)) (string-fill! s #\☃ 3 1))
  (check "a refused fill leaves the string alone" "abcd" s))

(display "string-fill! tests: ") (display pass-count) (display " passed, ")
(display fail-count) (display " failed") (newline)
(if (> fail-count 0) (begin (display "SOME TESTS FAILED") (newline) (exit 1)) (begin (display "all OK") (newline)))
