;;; gc_large_cap_tests.scm -- short-lived large objects under a heap cap
;;;
;;; Run with --gc-max-heap 128M (tests/CMakeLists.txt). Each bignum here is
;;; about 9 KB but, under curry's own collector, takes a 64 KB mapping, and
;;; dead mappings are cached for reuse. The allocation count that starts a
;;; collection counts the 9 KB, so without a check on the mapped size the
;;; cap would be reached before any collection ran, and the program would
;;; exit out of memory with almost all of it garbage (src/gc/own_heap.c,
;;; note_mapped and over_max_heap). Under Boehm the same program must run.

(import (scheme base) (scheme write))

(define (fact n) (let loop ((i 1) (a 1)) (if (> i n) a (loop (+ i 1) (* a i)))))
(define base (fact 6200))               ; about 8.7 KB of digits

;; 20000 numbers of 9 KB, each dead at once: 1.2 GB of 64 KB mappings.
(define sum
  (let loop ((k 0) (acc 0))
    (if (= k 20000) acc
        (loop (+ k 1) (+ acc (remainder (+ base k) 1000003))))))
(define expected
  (let ((r (remainder base 1000003)))
    (let loop ((k 0) (acc 0))
      (if (= k 20000) acc (loop (+ k 1) (+ acc (remainder (+ r k) 1000003)))))))
(display "gc_large_cap: ")
(display (if (= sum expected) "1 passed, 0 failed" "0 passed, 1 failed"))
(newline)
(exit (if (= sum expected) 0 1))
