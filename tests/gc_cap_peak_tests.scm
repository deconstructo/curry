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
;;; checks that the number of collections stays modest; then makes
;;; short-lived large objects and one 40 MB vector, which need the peak's
;;; empty segments counted as free and given back under the cap. Under
;;; Boehm the same bounds hold.

(import (scheme base) (scheme write) (curry sync))

(define (collections) (cdr (assq 'major-count (gc-stats))))
(define pass 0)
(define fail 0)
(define (check label ok)
  (if ok (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label) (newline) (set! fail (+ fail 1)))))

;; The peak: 2.8 million pairs, about 90 MB in the own collector's 32-byte
;; slots, which is near the cap. Boehm's heap needs more room for the same
;; list and would reach the cap, so under Boehm the peak is smaller (the
;; storm being tested is the own collector's).
(define peak-size (if (eq? (gc-mode) 'own) 2800000 1500000))
;; Built on an actor's thread, which then ends: a conservative collector
;; keeps an object alive while any stack word points at it, and in an
;; unoptimised build a stale local in the VM's C frame can hold the list's
;; head. A finished thread's stack is not scanned.
(define peak-length #f)
(define peak-done (make-semaphore 0))
(define peak-actor
  (spawn (lambda ()
           (set! peak-length
                 (length (let loop ((i 0) (acc '()))
                           (if (= i peak-size) acc (loop (+ i 1) (cons i acc))))))
           (sem-post! peak-done))))
(sem-wait! peak-done)
(let wait () (when (actor-alive? peak-actor) (wait)))
(gc)

(define before (collections))
;; 400 MB of garbage: vectors of 30 elements (about 256 bytes each).
(let loop ((i 0))
  (when (< i 1600000)
    (make-vector 30 i)
    (loop (+ i 1))))
(define used (- (collections) before))

(check "the peak was built" (= peak-length peak-size))
;; About 400 MB / 32 MB = 13 collections at the normal trigger; a storm
;; makes thousands (one per 64 KB segment).
(display "collections after the peak: ") (display used) (newline)
(check "collections after the peak stay modest" (< used 200))

;; The next two parts run under the own collector only: Boehm, with its
;; heap already grown to the cap by the loop above, cannot place 9 KB
;; blocks under it either, which is Boehm's limit, not what is tested here.
(define (fact n) (let loop ((i 1) (a 1)) (if (> i n) a (loop (+ i 1) (* a i)))))

;; Large objects after the peak: 20000 short-lived bignums of about 9 KB,
;; each a 64 KB mapping under the own collector. The empty segments of the
;; peak are space the heap can get back; counting them as used made the
;; heap exit out of memory, or collect at every new mapping.
(define (large-objects-after-peak)
  (let* ((base (fact 6200))
         (before (collections))
         (sum (let loop ((k 0) (acc 0))
                (if (= k 20000) acc (loop (+ k 1) (+ acc (remainder (+ base k) 7))))))
         (used (- (collections) before))
         (r (remainder base 7))
         (expected (let loop ((k 0) (acc 0))
                     (if (= k 20000) acc (loop (+ k 1) (+ acc (remainder (+ r k) 7)))))))
    (display "collections for the large objects: ") (display used) (newline)
    (check "large objects after the peak: right result" (= sum expected))
    (check "large objects after the peak: collections stay modest" (< used 60))))

;; One 40 MB vector after the peak: with the peak's empty segments still
;; mapped, 90 + 40 MB is over the cap, but almost nothing is live. The heap
;; must give the empty segments back rather than exit out of memory.
(define (big-vector-after-peak)
  (let ((v (make-vector 5000000 7)))
    (check "a 40 MB vector after the peak"
           (and (= (vector-length v) 5000000) (= (vector-ref v 4999999) 7)))))

(when (eq? (gc-mode) 'own)
  (large-objects-after-peak)
  (big-vector-after-peak))

(display "gc_cap_peak: ") (display pass) (display " passed, ")
(display fail) (display " failed") (newline)
(exit (if (= fail 0) 0 1))
