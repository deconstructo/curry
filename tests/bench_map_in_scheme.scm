;; Benchmark: map, for-each and vector-map written in Scheme (smap, sfor-each,
;; svector-map) against the C builtins, in one binary.
;; Question: what does it cost to move them out of C so that a continuation
;; can be captured and re-entered through them? Results and discussion:
;; docs/archive/full-continuations-design-2026-12-19.md, section 10.
;; Run:  curry --clear-cache tests/bench_map_in_scheme.scm
;;       CURRY_JIT=off curry --clear-cache tests/bench_map_in_scheme.scm
;; Not registered in ctest (it measures time, it checks nothing).
;; The Scheme versions build the result with cons and a non-destructive
;; reverse, so a continuation re-entered inside them cannot see a mutated list.
;; C `map` runs on the thread pool for one list of 8 or more elements, so the
;; fair baseline is `map/seq` (the sequential C version); both are shown.
(define (iota n) (let loop ((i (- n 1)) (acc (quote ()))) (if (< i 0) acc (loop (- i 1) (cons i acc)))))
(define (ms t0) (/ (- (current-jiffy) t0) (/ (jiffies-per-second) 1000.0)))
;; one- and two-list fast paths; the general case is the slow path
(define (smap-n f ls)
  (let loop ((ls ls) (acc '()))
    (if (let any-null ((x ls)) (and (pair? x) (or (not (pair? (car x))) (any-null (cdr x)))))
        (reverse acc)
        (loop (let cdrs ((x ls)) (if (null? x) '() (cons (cdr (car x)) (cdrs (cdr x)))))
              (cons (apply f (let cars ((x ls)) (if (null? x) '() (cons (car (car x)) (cars (cdr x)))))) acc)))))
(define (smap f l . ls)
  (cond ((null? ls)
         (let loop ((l l) (acc '()))
           (if (pair? l) (loop (cdr l) (cons (f (car l)) acc)) (reverse acc))))
        ((null? (cdr ls))
         (let loop ((a l) (b (car ls)) (acc '()))
           (if (and (pair? a) (pair? b))
               (loop (cdr a) (cdr b) (cons (f (car a) (car b)) acc))
               (reverse acc))))
        (else (smap-n f (cons l ls)))))
(define (sfor-each f l . ls)
  (cond ((null? ls)
         (let loop ((l l)) (if (pair? l) (begin (f (car l)) (loop (cdr l))))))
        ((null? (cdr ls))
         (let loop ((a l) (b (car ls)))
           (if (and (pair? a) (pair? b)) (begin (f (car a) (car b)) (loop (cdr a) (cdr b))))))
        (else (smap-n f (cons l ls)) (if #f #f))))
(define (svector-map f v)
  (let* ((n (vector-length v)) (r (make-vector n 0)))
    (let loop ((i 0)) (if (< i n) (begin (vector-set! r i (f (vector-ref v i))) (loop (+ i 1))) r))))

(define lst (iota 1000)) (define lst2 (iota 1000)) (define vec (make-vector 1000 1))
(define big (iota 1000000))
(define sink 0)
(define-syntax bench
  (syntax-rules () ((_ name reps expr)
    (let ((t0 (current-jiffy))) (do ((i 0 (+ i 1))) ((= i reps)) expr)
      (display name) (display " ") (display (ms t0)) (display " ms") (newline)))))
(define (inc x) (+ x 1))
;; warm up
(do ((i 0 (+ i 1))) ((= i 300)) (map inc lst) (smap inc lst) (for-each inc lst) (sfor-each inc lst))
(display "-- map 1 list, 1000 elems x 5000, (lambda (x) (+ x 1))") (newline)
(bench "C   map     " 5000 (map inc lst))
(bench "C   map/seq " 5000 (map/seq inc lst))
(bench "Sch smap    " 5000 (smap inc lst))
(display "-- map 1 list with lambda inline") (newline)
(bench "C   map     " 5000 (map (lambda (x) (* x 2)) lst))
(bench "C   map/seq " 5000 (map/seq (lambda (x) (* x 2)) lst))
(bench "Sch smap    " 5000 (smap (lambda (x) (* x 2)) lst))
(display "-- map with a primitive: car-like (abs)") (newline)
(bench "C   map     " 5000 (map abs lst))
(bench "C   map/seq " 5000 (map/seq abs lst))
(bench "Sch smap    " 5000 (smap abs lst))
(display "-- map 2 lists") (newline)
(bench "C   map     " 2000 (map + lst lst2))
(bench "C   map/seq " 2000 (map/seq + lst lst2))
(bench "Sch smap    " 2000 (smap + lst lst2))
(display "-- for-each") (newline)
(bench "C   for-each" 5000 (for-each (lambda (x) (set! sink x)) lst))
(bench "Sch sfor-each" 5000 (sfor-each (lambda (x) (set! sink x)) lst))
(display "-- vector-map") (newline)
(bench "C   v-map   " 5000 (vector-map inc vec))
(bench "Sch svmap   " 5000 (svector-map inc vec))
(display "-- short lists (5 elems) x 500000: call overhead") (newline)
(define short '(1 2 3 4 5))
(bench "C   map     " 500000 (map inc short))
(bench "C   map/seq " 500000 (map/seq inc short))
(bench "Sch smap    " 500000 (smap inc short))
(display "-- 1M element list, once") (newline)
(bench "C   map     " 5 (map inc big))
(bench "C   map/seq " 5 (map/seq inc big))
(bench "Sch smap    " 5 (smap inc big))
