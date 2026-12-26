;;; gc_cap_peak_tests.scm -- after a peak under a heap cap, no collection storm
;;;
;;; Run with --gc-max-heap 128M (tests/CMakeLists.txt). Under curry's own
;;; collector, small-object segments stay mapped after their objects die.
;;; A collection is also started when the mapped heap nears the cap
;;; (src/gc/own_heap.c, note_mapped), but only when the heap maps new
;;; memory: re-checking after each collection would count the empty
;;; segments of an old peak, find the heap still "near the cap", and
;;; collect on every segment refill for the rest of the run. This file
;;; builds about 90 MB of small live objects, drops them, then makes
;;; 400 MB of short-lived small objects in the segments already mapped, and
;;; checks that the number of collections stays modest. Under Boehm the
;;; same bound holds.

(import (scheme base) (scheme write))

(define (collections) (cdr (assq 'major-count (gc-stats))))

;; The peak: 2.8 million pairs, about 90 MB in the own collector's 32-byte
;; slots, which is near the cap. Boehm's heap needs more room for the same
;; list and would reach the cap, so under Boehm the peak is smaller (the
;; storm being tested is the own collector's).
(define peak-size (if (eq? (gc-mode) 'own) 2800000 1500000))
(define peak (let loop ((i 0) (acc '())) (if (= i peak-size) acc (loop (+ i 1) (cons i acc)))))
(define peak-length (length peak))
(set! peak #f)
(gc)

(define before (collections))
;; 400 MB of garbage: vectors of 30 elements (about 256 bytes each).
(let loop ((i 0))
  (when (< i 1600000)
    (make-vector 30 i)
    (loop (+ i 1))))
(define used (- (collections) before))

(define pass 0)
(define fail 0)
(define (check label ok)
  (if ok (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label) (newline) (set! fail (+ fail 1)))))
(check "the peak was built" (= peak-length peak-size))
;; About 400 MB / 32 MB = 13 collections at the normal trigger; a storm
;; makes thousands (one per 64 KB segment).
(display "collections after the peak: ") (display used) (newline)
(check "collections after the peak stay modest" (< used 200))

(display "gc_cap_peak: ") (display pass) (display " passed, ")
(display fail) (display " failed") (newline)
(exit (if (= fail 0) 0 1))
