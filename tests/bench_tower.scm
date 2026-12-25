;;; tests/bench_tower.scm -- benchmarks for the parts of the numeric tower and
;;; the curry-specific values that bench_numeric.scm does not reach.
;;;
;;; Usage:
;;;   ./build/curry tests/bench_tower.scm                # JSON to stdout
;;;   ./build/curry tests/bench_tower.scm --out FILE     # JSON to FILE
;;;   ./build/curry tests/bench_tower.scm --only mv-     # names containing "mv-"
;;;   ./build/curry tests/bench_tower.scm --only sym- --runs 60   # long run, to profile
;;;
;;; Why this file exists: the pre-2.0 core rebuild
;;; (docs/thoughts/core-rebuild-2026-12-25.md) promises that every value type
;;; curry has today is at worst as fast after each phase as before it. This
;;; file is the half of that check that bench_numeric.scm did not already
;;; cover: octonions, multivectors, spinors, intervals, sexagesimal and
;;; cuneiform notation, symbolic values and differentiation, up/down tuples,
;;; matrices and tensors, quantum values, and calls made through Akkadian
;;; names (which must cost nothing extra, because the names are resolved at
;;; compile time).
;;;
;;; Same output format and timing method as bench_ci.scm, bench_wide.scm and
;;; bench_numeric.scm (median of timed runs after one warmup), so
;;; tools/bench-compare reads it. A benchmark that raises (a feature the build
;;; or an older version does not have) is left out of the output rather than
;;; failing the run; tools/bench-compare --gate treats a benchmark that one
;;; version has and the other lacks as a failure. Sizes aim at 10 to 150 ms
;;; each on an Apple M-series machine; numbers are only comparable between
;;; runs of the same build on the same machine.
;;;
;;; Each benchmark returns a value computed from every iteration, so that no
;;; future optimiser can drop the loop body as dead code.

(import (scheme base) (scheme write) (scheme time) (scheme inexact)
        (scheme process-context) (scheme file))

;; ── Command line ────────────────────────────────────────────────────────────

(define argv (guard (e (#t '())) command-line-args))

(define (flag-value flag args)
  (let lp ((a args))
    (cond ((null? a) #f)
          ((null? (cdr a)) #f)
          ((equal? (car a) flag) (cadr a))
          (else (lp (cdr a))))))

(define out-path (flag-value "--out" argv))
(define only (flag-value "--only" argv))
(define (string-contains? s sub)
  (let ((n (string-length s)) (m (string-length sub)))
    (let lp ((i 0))
      (cond ((> (+ i m) n) #f)
            ((string=? (substring s i (+ i m)) sub) #t)
            (else (lp (+ i 1)))))))

;; ── Timing ──────────────────────────────────────────────────────────────────

(define RUNS (let ((r (flag-value "--runs" argv))) (or (and r (string->number r)) 7)))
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

;; ── Octonions ───────────────────────────────────────────────────────────────

(define (oct-mul n)
  (let ((b (make-octonion 0.5 0.1 -0.2 0.3 0.0 0.1 0.2 -0.1)))
    (let lp ((i 0) (a (make-octonion 1. 0. 0. 0. 0. 0. 0. 0.)))
      ;; renormalise now and then so the values stay finite
      (if (< i n)
          (lp (+ i 1) (let ((p (* a b))) (if (= 0 (modulo i 64)) (/ p (magnitude p)) p)))
          (magnitude a)))))

(define (oct-add n)
  (let ((b (make-octonion 0.5 0.1 -0.2 0.3 0.0 0.1 0.2 -0.1)))
    (let lp ((i 0) (a (make-octonion 0. 0. 0. 0. 0. 0. 0. 0.)))
      (if (< i n) (lp (+ i 1) (+ a b)) (magnitude a)))))

;; ── Multivectors (Clifford algebra) ─────────────────────────────────────────

;; Rotating a vector with a rotor, R v ~R, in Cl(3,0,0): the core operation of
;; geometric-algebra code.
(define (mv-rotor-sandwich n)
  (let* ((e1 (mv-e 3 0 0 1)) (e2 (mv-e 3 0 0 2)) (e3 (mv-e 3 0 0 3))
         (R (mv-normalize (mv+ (mv-scale (mv* e1 e1) 0.9) (mv-scale (mv* e1 e2) 0.1))))
         (Rr (mv-reverse R)))
    (let lp ((i 0) (v (mv+ e1 (mv+ e2 e3))))
      (if (< i n) (lp (+ i 1) (mv* (mv* R v) Rr)) (mv-norm v)))))

;; Products in a larger algebra, Cl(4,1,0) (conformal geometric algebra,
;; 32 basis blades), where the product's cost is in the blade loop.
(define (mv-cga-product n)
  (let* ((e1 (mv-e 4 1 0 1)) (e2 (mv-e 4 1 0 2)) (e4 (mv-e 4 1 0 4)) (e5 (mv-e 4 1 0 5))
         (a (mv+ (mv+ e1 (mv-scale e2 0.5)) (mv+ (mv-scale e4 0.25) (mv-scale e5 0.125))))
         (b (mv+ (mv* e1 e2) (mv* e4 e5))))
    (let lp ((i 0) (s 0.0))
      (if (< i n) (lp (+ i 1) (+ s (mv-scalar (mv* (mv* a b) a)))) s))))

(define (mv-wedge-loop n)
  (let ((e1 (mv-e 3 0 0 1)) (e2 (mv-e 3 0 0 2)) (e3 (mv-e 3 0 0 3)))
    (let lp ((i 0) (s 0.0))
      (if (< i n)
          (lp (+ i 1) (+ s (mv-norm (mv-wedge (mv+ e1 (mv-scale e2 (exact->inexact i))) (mv+ e2 e3)))))
          s))))

;; ── Spinors ─────────────────────────────────────────────────────────────────

(define (spinor-arith n)
  (let ((a (make-spinor 'dirac 1.0 0.5 -0.25 0.125))
        (b (make-spinor 'dirac 0.1 0.2 0.3 0.4)))
    (let lp ((i 0) (s a) (acc 0.0))
      (if (< i n)
          (let ((t (spinor+ (spinor-scale s 0.5) b)))
            (lp (+ i 1) t (+ acc (real-part (spinor-inner t b)))))
          acc))))

;; ── Intervals (MPFR endpoints, directed rounding) ───────────────────────────

(define (interval-make-width n)
  (let lp ((i 1) (s 0.0))
    (if (< i n)
        (lp (+ i 1) (+ s (inexact (interval-width (make-interval (/ 1 i) (/ 2 i))))))
        s)))

;; ── Sexagesimal and cuneiform notation ──────────────────────────────────────

(define (sexa-print-rational n)
  (let lp ((i 1) (len 0))
    (if (< i n)
        (lp (+ i 1) (+ len (string-length (number->string (/ (* i 3600) 7) 'neugebauer))))
        len)))

(define sexa-texts
  (let lp ((i 0) (acc '()))
    (if (= i 200)
        (list->vector acc)
        (lp (+ i 1) (cons (number->string (+ 3600 (/ i 8)) 'neugebauer) acc)))))

(define (sexa-parse n)
  (let ((m (vector-length sexa-texts)))
    (let lp ((i 0) (s 0))
      (if (< i n)
          (lp (+ i 1) (+ s (string->number (vector-ref sexa-texts (modulo i m)) 'neugebauer)))
          s))))

(define (cuneiform-print n)
  (let lp ((i 1) (len 0))
    (if (< i n)
        (lp (+ i 1) (+ len (string-length (number->string (* i 61) 'cuneiform))))
        len)))

;; ── Symbolic values ─────────────────────────────────────────────────────────

(define x (guard (e (#t #f)) (sym-var 'x)))
(define y (guard (e (#t #f)) (sym-var 'y)))

(define (sym-build-simplify n)
  (let lp ((i 0) (acc 0))
    (if (< i n)
        (lp (+ i 1) (+ acc (if (symbolic? (simplify (+ (* i x) (* 3 x) (* y x) (* -1 y x)))) 1 0)))
        acc)))

(define (sym-diff-poly n)
  (let ((p (+ (* x x x x) (* 3 x x y) (* -2 y) 7)))
    (let lp ((i 0) (acc 0))
      (if (< i n) (lp (+ i 1) (+ acc (if (symbolic? (sym-diff p x)) 1 0))) acc))))

(define (sym-expand-power n)
  (let lp ((i 0) (acc 0))
    (if (< i n)
        (lp (+ i 1) (+ acc (if (symbolic? (expand (expt (+ x y 1) 4))) 1 0)))
        acc)))

;; (D f) applied to numbers: the numeric differentiation path.
(define (D-numeric n)
  (let ((df (D (lambda (v) (+ (* v v v) (sin v))))))
    (let lp ((i 0) (s 0.0))
      (if (< i n) (lp (+ i 1) (+ s (df (* 0.001 i)))) s))))

;; (D f) applied to a symbolic value: the symbolic path.
(define (D-symbolic n)
  (let ((df (D (lambda (v) (* (exp (* 2 v)) (cos v))))))
    (let lp ((i 0) (acc 0))
      (if (< i n) (lp (+ i 1) (+ acc (if (symbolic? (df x)) 1 0))) acc))))

;; ── Up and down tuples (structured values, as in SICM) ──────────────────────

(define (tuple-arith n)
  (let ((v (up 1.0 2.0 3.0)) (w (up 0.5 -0.5 0.25)))
    (let lp ((i 0) (a (up 0.0 0.0 0.0)))
      (if (< i n) (lp (+ i 1) (+ (* 0.999 a) v w)) (ref a 0)))))

;; ── Matrices and tensors ────────────────────────────────────────────────────

(define (iota-list n f)
  (let lp ((i (- n 1)) (acc '()))
    (if (< i 0) acc (lp (- i 1) (cons (f i) acc)))))

(define (mat-mul-20 n)
  (let* ((a (matrix 20 20 (iota-list 400 (lambda (i) (* 0.001 (modulo (* i 7) 13))))))
         (b (matrix 20 20 (iota-list 400 (lambda (i) (* 0.002 (modulo (* i 5) 11)))))))
    (let lp ((i 0) (s 0.0))
      (if (< i n) (lp (+ i 1) (+ s (mat-trace (mat* a b)))) s))))

(define (tensor-contract-loop n)
  (let ((t (tensor-reshape (matrix->tensor
                             (matrix 8 8 (iota-list 64 (lambda (i) (* 0.01 i)))))
                           '(8 8))))
    (let lp ((i 0) (s 0.0))
      (if (< i n)
          (lp (+ i 1) (+ s (mat-trace (tensor->matrix (tensor-contract (tensor-outer t t) 1 2)))))
          s))))

;; ── Quantum values ──────────────────────────────────────────────────────────

(define (quantum-superpose n)
  (let lp ((i 0) (acc 0))
    (if (< i n)
        (lp (+ i 1) (+ acc (quantum-n (superpose (list (cons 1 i) (cons 2 (+ i 1)) (cons 1 (+ i 2)))))))
        acc)))

;; ── Akkadian names ──────────────────────────────────────────────────────────

;; The same loop written with the English and the Akkadian names. The two
;; numbers must stay equal: the aliases are resolved at compile time.
(define (alias-english n)
  (let lp ((i 0) (a 0) (l '()))
    (if (< i n)
        (lp (+ i 1) (+ a (* i 3)) (if (< (length l) 8) (cons i l) (cons (car l) '())))
        (+ a (length l)))))

(define (alias-akkadian n)
  (let lp ((i 0) (a 0) (l '()))
    (if (< i n)
        (lp (matāḫum i 1) (matāḫum a (šutakūlum i 3)) (if (< (length l) 8) (rakāsum i l) (rakāsum (rēšum l) '())))
        (matāḫum a (length l)))))

;; ── Suite ───────────────────────────────────────────────────────────────────

(define benchmarks
  (list
    (list "oct-mul(300k)"              (lambda () (oct-mul 300000)))
    (list "oct-add(1M)"                (lambda () (oct-add 1000000)))
    (list "mv-rotor-sandwich(300k)"    (lambda () (mv-rotor-sandwich 300000)))
    (list "mv-cga-product(100k)"       (lambda () (mv-cga-product 100000)))
    (list "mv-wedge(100k)"             (lambda () (mv-wedge-loop 100000)))
    (list "spinor-arith(300k)"         (lambda () (spinor-arith 300000)))
    (list "interval-make-width(50k)"   (lambda () (interval-make-width 50000)))
    (list "sexa-print-rational(30k)"   (lambda () (sexa-print-rational 30000)))
    (list "sexa-parse(60k)"            (lambda () (sexa-parse 60000)))
    (list "cuneiform-print(200k)"      (lambda () (cuneiform-print 200000)))
    (list "sym-build-simplify(10k)"    (lambda () (sym-build-simplify 10000)))
    (list "sym-diff-poly(10k)"         (lambda () (sym-diff-poly 10000)))
    (list "sym-expand-power(500)"      (lambda () (sym-expand-power 500)))
    (list "D-numeric(100k)"            (lambda () (D-numeric 100000)))
    (list "D-symbolic(10k)"            (lambda () (D-symbolic 10000)))
    (list "tuple-arith(200k)"          (lambda () (tuple-arith 200000)))
    (list "mat-mul-20(10k)"            (lambda () (mat-mul-20 10000)))
    (list "tensor-contract(2k)"        (lambda () (tensor-contract-loop 2000)))
    (list "quantum-superpose(200k)"    (lambda () (quantum-superpose 200000)))
    (list "alias-english(1M)"          (lambda () (alias-english 1000000)))
    (list "alias-akkadian(1M)"         (lambda () (alias-akkadian 1000000)))))

;; ── JSON output ─────────────────────────────────────────────────────────────

(define (ms->json-number ms)
  (let* ((thousandths (exact (round (* ms 1000.0))))
         (whole (quotient thousandths 1000))
         (frac  (remainder thousandths 1000))
         (frac-str (number->string frac)))
    (string-append
      (number->string whole) "."
      (make-string (- 3 (string-length frac-str)) #\0)
      frac-str)))

;; The median, or #f when the benchmark cannot run here. The reason goes to
;; stderr, so that a benchmark that stops working is visible, not just absent.
(define (try-median name thunk)
  (guard (e (#t (display (string-append name ": skipped ("
                                        (if (error-object? e) (error-object-message e) "raised")
                                        ")\n")
                         (current-error-port))
                #f))
    (median-ms thunk)))

(define (emit port)
  (display "[" port)
  (let lp ((bs benchmarks) (first #t))
    (if (null? bs)
        (display "\n]\n" port)
        (let* ((b (car bs)) (name (car b))
               (ms (and (or (not only) (string-contains? name only))
                        (try-median name (cadr b)))))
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
            (else (lp (cdr bs) first)))))))

(if out-path
    (call-with-output-file out-path emit)
    (emit (current-output-port)))
