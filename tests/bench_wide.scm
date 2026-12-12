;;; tests/bench_wide.scm -- the benchmarks bench_ci.scm does not cover.
;;;
;;; Usage:
;;;   ./build/curry tests/bench_wide.scm                # JSON to stdout
;;;   ./build/curry tests/bench_wide.scm --out FILE     # JSON to FILE
;;;
;;; Same output format and timing method as bench_ci.scm (median of RUNS timed
;;; runs after one warmup), so tools/bench-compare reads both. bench_ci.scm is
;;; the small suite CI runs; this one covers what a VM-only suite cannot see:
;;; strings, hash tables, sorting, vectors, bignums, GC pressure with live
;;; data, higher-order procedures, message passing and the symbolic algebra.
;;;
;;; A benchmark that raises (a feature the build or an older version does not
;;; have) is left out of the output rather than failing the run, so the same
;;; file can be run against old versions. Sizes aim at 10 to 150 ms each.

;; sort comes from (srfi 95), which curry has had since v1.23.4: older
;; versions cannot run this file at all (tools/bench-compare reports the
;; suite as failed for them).
(import (srfi 95))

;; ── Command line ────────────────────────────────────────────────────────────

(define argv (guard (e (#t '())) command-line-args))

(define (flag-value flag args)
  (let lp ((a args))
    (cond ((null? a) #f)
          ((null? (cdr a)) #f)
          ((equal? (car a) flag) (cadr a))
          (else (lp (cdr a))))))

(define out-path (flag-value "--out" argv))
;; --only TEXT runs just the benchmarks whose name contains TEXT
(define only (flag-value "--only" argv))
(define (string-contains? s sub)
  (let ((n (string-length s)) (m (string-length sub)))
    (let lp ((i 0))
      (cond ((> (+ i m) n) #f)
            ((string=? (substring s i (+ i m)) sub) #t)
            (else (lp (+ i 1)))))))

;; ── Timing ──────────────────────────────────────────────────────────────────

(define RUNS 7)
(define jps (jiffies-per-second))

(define (time-once thunk)
  (let ((t0 (current-jiffy)))
    (thunk)
    (/ (* (- (current-jiffy) t0) 1000.0) jps)))

(define (median-ms thunk)
  (thunk)
  (let ((samples (make-vector RUNS 0.0)))
    (let lp ((i 0))
      (when (< i RUNS)
        (vector-set! samples i (time-once thunk))
        (lp (+ i 1))))
    (let ((n (vector-length samples)))
      (let outer ((i 1))
        (when (< i n)
          (let ((key (vector-ref samples i)))
            (let inner ((j (- i 1)))
              (if (and (>= j 0) (< key (vector-ref samples j)))
                  (begin (vector-set! samples (+ j 1) (vector-ref samples j))
                         (inner (- j 1)))
                  (vector-set! samples (+ j 1) key))))
          (outer (+ i 1))))
      (vector-ref samples (quotient n 2)))))

;; ── Workloads ───────────────────────────────────────────────────────────────

(define (iota* n) (let lp ((i (- n 1)) (acc '())) (if (< i 0) acc (lp (- i 1) (cons i acc)))))

;; pseudo-random fixnums without a library: a linear congruential step
(define (lcg x) (modulo (+ (* x 1103515245) 12345) 2147483648))
(define (random-list n)
  (let lp ((i 0) (x 42) (acc '()))
    (if (= i n) acc (lp (+ i 1) (lcg x) (cons x acc)))))

;; strings: many small strings, joined, then walked
(define (string-build n)
  (let ((parts (map number->string (iota* n))))
    (string-length (apply string-append parts))))

(define (string-walk n)
  (let ((s (make-string n #\a)))
    (let lp ((i 0) (count 0))
      (if (= i n) count
          (lp (+ i 1) (if (char=? (string-ref s i) #\a) (+ count 1) count))))))

(define (string-split-join n)
  (let* ((s (let lp ((i 0) (acc '()))
              (if (= i n) (apply string-append acc)
                  (lp (+ i 1) (cons "word " acc)))))
         (cs (string->list s)))
    (length (let lp ((l cs) (cur '()) (words '()))
              (cond ((null? l) (if (null? cur) words (cons cur words)))
                    ((char=? (car l) #\space) (lp (cdr l) '() (cons cur words)))
                    (else (lp (cdr l) (cons (car l) cur) words)))))))

(define (symbol-intern n)
  (let lp ((i 0) (acc 0))
    (if (= i n) acc
        (lp (+ i 1) (+ acc (if (eq? (string->symbol (number->string (modulo i 500))) 'x) 1 0))))))

;; hash tables
(define (hash-fixnum n)
  (let ((h (make-hash-table)))
    (do ((i 0 (+ i 1))) ((= i n)) (hash-table-set! h i (* i 2)))
    (let lp ((i 0) (s 0))
      (if (= i n) s (lp (+ i 1) (+ s (hash-table-ref h i 0)))))))

(define (hash-string n)
  (let ((h (make-hash-table equal?))
        (keys (map number->string (iota* n))))
    (for-each (lambda (k) (hash-table-set! h k 1)) keys)
    (let lp ((l keys) (s 0))
      (if (null? l) s (lp (cdr l) (+ s (hash-table-ref h (car l) 0)))))))

;; sorting and lists
(define (sort-list n) (length (sort (random-list n) <)))

(define (assoc-lookup n)
  (let ((al (map (lambda (i) (cons i i)) (iota* 300))))
    (let lp ((i 0) (s 0))
      (if (= i n) s (lp (+ i 1) (+ s (cdr (assv (modulo i 300) al))))))))

(define (list-ops n)
  (let ((l (iota* n)))
    (length (reverse (append (filter even? l) (map (lambda (x) (* x x)) l))))))

;; vectors
(define (vector-fill-sum n)
  (let ((v (make-vector n 0)))
    (do ((i 0 (+ i 1))) ((= i n)) (vector-set! v i i))
    (let lp ((i 0) (s 0)) (if (= i n) s (lp (+ i 1) (+ s (vector-ref v i)))))))

(define (vector-map-for n)
  (let ((v (make-vector n 1)))
    (vector-length (vector-map (lambda (x) (+ x 1)) v))))

;; bignums
(define (bignum-expt) (string-length (number->string (expt 7 400000))))

(define (bignum-factorial n)
  (let lp ((i 2) (acc 1)) (if (> i n) (string-length (number->string acc)) (lp (+ i 1) (* acc i)))))

(define (bignum-fib n)
  (let lp ((i 0) (a 0) (b 1)) (if (= i n) a (lp (+ i 1) b (+ a b)))))

;; exact rational arithmetic
(define (rational-sum n)
  (let lp ((i 1) (acc 0)) (if (> i n) acc (lp (+ i 1) (+ acc (/ 1 i))))))

;; GC with live data: binary trees, kept and walked
(define (make-tree d) (if (= d 0) '() (cons (make-tree (- d 1)) (make-tree (- d 1)))))
(define (count-tree t) (if (null? t) 1 (+ (count-tree (car t)) (count-tree (cdr t)))))
(define (tree-churn depth reps)
  (let lp ((i 0) (n 0)) (if (= i reps) n (lp (+ i 1) (+ n (count-tree (make-tree depth)))))))

;; higher-order procedures, closures and apply
(define (map-closure n)
  (let ((k 3)) (length (map (lambda (x) (+ x k)) (iota* n)))))

(define (for-each-closure n)
  (let ((s 0)) (for-each (lambda (x) (set! s (+ s x))) (iota* n)) s))

(define (fold-sum n) (fold-left + 0 (iota* n)))

(define (apply-many n)
  (let lp ((i 0) (s 0)) (if (= i n) s (lp (+ i 1) (+ s (apply + i 1 2 '(3 4)))))))

(define (closure-calls n)
  (let ((add (lambda (a) (lambda (b) (+ a b)))))
    (let lp ((i 0) (s 0)) (if (= i n) s (lp (+ i 1) (+ s ((add i) 1)))))))

;; records, call-with-values, dynamic-wind, exceptions
(define-record-type point (make-point x y) point? (x point-x) (y point-y set-point-y!))
(define (record-ops n)
  (let lp ((i 0) (s 0))
    (if (= i n) s
        (let ((p (make-point i 1))) (set-point-y! p 2) (lp (+ i 1) (+ s (point-x p) (point-y p)))))))

(define (values-ops n)
  (let lp ((i 0) (s 0))
    (if (= i n) s (lp (+ i 1) (call-with-values (lambda () (values i 1)) (lambda (a b) (+ s a b)))))))

(define (guard-raise n)
  (let lp ((i 0) (s 0))
    (if (= i n) s (lp (+ i 1) (+ s (guard (e (#t 1)) (raise 'x)))))))

(define (dynamic-wind-ops n)
  (let lp ((i 0) (s 0))
    (if (= i n) s (lp (+ i 1) (+ s (dynamic-wind (lambda () #f) (lambda () 1) (lambda () #f)))))))

(define (parameterize-ops n)
  (let ((p (make-parameter 1)))
    (let lp ((i 0) (s 0))
      (if (= i n) s (lp (+ i 1) (+ s (parameterize ((p i)) (p))))))))

;; message passing between actors
(define (actor-pingpong n)
  (let ((req (make-channel)) (rep (make-channel)))
    (spawn (lambda ()
             (let lp ((i 0))
               (when (< i n) (channel-send! rep (+ 1 (channel-recv! req))) (lp (+ i 1))))))
    (let lp ((i 0) (s 0))
      (if (= i n) s (begin (channel-send! req i) (lp (+ i 1) (+ s (channel-recv! rep))))))))

;; symbolic algebra. The simplifier and the integrator cache their results, so
;; every call here uses numbers that no earlier call used: a counter that only
;; goes up, mixed into the expression.
(define sx (guard (e (#t #f)) (sym-var 'x)))
(define salt 1000)
(define (next-salt!) (set! salt (+ salt 1)) salt)
(define (sym-expand)
  (let lp ((i 0) (r #f))
    (if (= i 600) r
        (lp (+ i 1) (expand (* (+ sx 1) (+ sx 2) (+ sx 3) (+ sx 4) (+ sx (next-salt!))))))))
(define (sym-simplify)
  (let lp ((i 0) (r #f))
    (if (= i 2000) r
        (lp (+ i 1) (simplify (+ (* 2 sx) (* 3 sx) (* sx sx) (- (* sx sx)) (next-salt!)))))))
(define (sym-integrate)
  (let lp ((i 0) (r #f))
    (if (= i 3000) r
        (lp (+ i 1) (integrate (* sx (exp (* (next-salt!) sx))) sx)))))
(define (sym-solve)
  (let lp ((i 0) (r #f))
    (if (= i 4000) r (lp (+ i 1) (solve (- (* sx sx) (next-salt!)) sx)))))

;; ── Suite ───────────────────────────────────────────────────────────────────

(define benchmarks
  (list
    (list "string-build(10k)"      (lambda () (string-build 10000)))   ; quadratic before #629 was fixed (#632)
    (list "string-walk(1M)"        (lambda () (string-walk 1000000)))
    (list "string-split(8k)"       (lambda () (string-split-join 8000)))
    (list "symbol-intern(200k)"    (lambda () (symbol-intern 200000)))
    (list "hash-fixnum(200k)"      (lambda () (hash-fixnum 200000)))
    (list "hash-string(60k)"       (lambda () (hash-string 60000)))
    (list "sort(100k)"             (lambda () (sort-list 100000)))
    (list "assv(300k)"             (lambda () (assoc-lookup 300000)))
    (list "list-ops(200k)"         (lambda () (list-ops 200000)))
    (list "vector-fill-sum(1M)"    (lambda () (vector-fill-sum 1000000)))
    (list "vector-map(500k)"       (lambda () (vector-map-for 500000)))
    (list "bignum-expt"            (lambda () (bignum-expt)))
    (list "bignum-factorial(15k)"  (lambda () (bignum-factorial 15000)))
    (list "bignum-fib(20k)"        (lambda () (bignum-fib 20000)))
    (list "rational-sum(1500)"     (lambda () (rational-sum 1500)))
    (list "tree-churn(16x20)"      (lambda () (tree-churn 16 20)))
    (list "map-closure(300k)"      (lambda () (map-closure 300000)))
    (list "for-each-closure(300k)" (lambda () (for-each-closure 300000)))
    (list "fold-sum(300k)"         (lambda () (fold-sum 300000)))
    (list "apply-many(300k)"       (lambda () (apply-many 300000)))
    (list "closure-calls(500k)"    (lambda () (closure-calls 500000)))
    (list "record-ops(500k)"       (lambda () (record-ops 500000)))
    (list "values-ops(300k)"       (lambda () (values-ops 300000)))
    (list "guard-raise(50k)"       (lambda () (guard-raise 50000)))
    (list "dynamic-wind(200k)"     (lambda () (dynamic-wind-ops 200000)))
    (list "parameterize(200k)"     (lambda () (parameterize-ops 200000)))
    (list "actor-pingpong(5k)"     (lambda () (actor-pingpong 5000)))
    (list "sym-expand(600)"        (lambda () (sym-expand)))
    (list "sym-simplify(2000)"     (lambda () (sym-simplify)))
    (list "sym-integrate(3000)"    (lambda () (sym-integrate)))
    (list "sym-solve(4000)"        (lambda () (sym-solve)))))

;; ── JSON output ─────────────────────────────────────────────────────────────

(define (ms->json-number ms)
  (let* ((thousandths (inexact->exact (round (* ms 1000.0))))
         (whole (quotient thousandths 1000))
         (frac  (remainder thousandths 1000))
         (frac-str (number->string frac)))
    (string-append
      (number->string whole) "."
      (make-string (- 3 (string-length frac-str)) #\0)
      frac-str)))

;; The median, or #f when the benchmark cannot run here.
(define (try-median thunk)
  (guard (e (#t #f)) (median-ms thunk)))

(define (emit port)
  (display "[" port)
  (let lp ((bs benchmarks) (first #t))
    (if (null? bs)
        (display "\n]\n" port)
        (let* ((b (car bs)) (name (car b))
               (ms (and (or (not only) (string-contains? name only))
                        (try-median (cadr b)))))
          (cond
            (ms
             (display (string-append name ": " (ms->json-number ms) " ms\n")
                      (current-error-port))
             (unless first (display "," port))
             (display (string-append
                        "\n  {\"name\": \"" name
                        "\", \"unit\": \"ms\", \"value\": " (ms->json-number ms) "}")
                      port)
             (lp (cdr bs) #f))
            (else
             (when (or (not only) (string-contains? name only))
               (display (string-append name ": skipped\n") (current-error-port)))
             (lp (cdr bs) first)))))))

(if out-path
    (call-with-output-file out-path emit)
    (emit (current-output-port)))
