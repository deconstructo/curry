;;; gc_defaults_tests.scm -- the collector's start-up settings (#645)
;;;
;;; gc_init gives a fresh process a 32 MB initial heap and one marker thread
;;; (see "Defaults" in docs/reference/gc.md). GC_INITIAL_HEAP_SIZE wins over
;;; the heap size. The suite is registered twice: plain, and with the
;;; variable set to another value.

(import (scheme base) (scheme write) (scheme process-context))

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected)
             (newline)
             (set! fail (+ fail 1)))))

(define MB 1048576)
(define stats (gc-stats))
(define (stat key) (cdr (assq key stats)))

;; GC_INITIAL_HEAP_SIZE is read as a number of bytes with an optional K, M or G.
(define (parse-size s)
  (let* ((n (string-length s))
         (last (string-ref s (- n 1)))
         (mult (case last ((#\K #\k) 1024) ((#\M #\m) MB) ((#\G #\g) (* 1024 MB)) (else 1)))
         (digits (if (= mult 1) s (substring s 0 (- n 1)))))
    (* mult (string->number digits))))

(define env-heap (get-environment-variable "GC_INITIAL_HEAP_SIZE"))

(check "marker threads" (stat 'parallel-markers) 1)
(check "initial heap is at least the requested size"
       (>= (stat 'heap-size) (if env-heap (parse-size env-heap) (* 32 MB)))
       #t)
(check "the heap is not wildly larger than requested"
       (< (stat 'heap-size) (+ (if env-heap (parse-size env-heap) (* 32 MB)) (* 64 MB)))
       #t)

;; the collector works with these settings: allocate well past the initial heap
;; and keep some of it alive
(define keep
  (let lp ((i 0) (acc '()))
    (if (= i 200000) acc (lp (+ i 1) (if (= 0 (remainder i 50)) (cons (list i (* i 1.5)) acc) acc)))))
(define churn
  (let lp ((i 0) (a 0.0)) (if (= i 3000000) a (lp (+ i 1) (+ a (* i 0.5))))))
(check "live data survives the collections" (length keep) 4000)
(check "the loop's result" churn 2249999250000.0)
(check "collections happened" (> (cdr (assq 'stw-count (gc-stats))) 0) #t)

(newline)
(display "gc_defaults: ") (display pass) (display " passed, ")
(display fail) (display " failed") (newline)
(exit (if (= fail 0) 0 1))
