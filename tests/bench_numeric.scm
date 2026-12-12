;;; tests/bench_numeric.scm -- numeric tower and core-execution benchmarks.
;;;
;;; Usage:
;;;   ./build/curry tests/bench_numeric.scm                # JSON to stdout
;;;   ./build/curry tests/bench_numeric.scm --out FILE     # JSON to FILE
;;;   ./build/curry tests/bench_numeric.scm --only fl-     # names containing "fl-"
;;;   ./build/curry tests/bench_numeric.scm --only fx-gcd --runs 60   # long run, to profile
;;;
;;; Same output format and timing method as bench_ci.scm and bench_wide.scm
;;; (median of timed runs after one warmup), so tools/bench-compare reads it.
;;; Where bench_ci covers one fixnum loop and one flonum loop, this file covers
;;; the rest of the numeric tower, one operation per benchmark so a profile of
;;; a single benchmark points at a single code path: fixnum and flonum
;;; arithmetic, the fixnum-to-bignum boundary, bignum and rational arithmetic,
;;; conversions to and from text and between exact and inexact, f64vector,
;;; complex, quaternion, MPFR and surreal numbers, and a few kernels. The last
;;; group (core-*) is core execution that bench_ci does not reach: non-tail
;;; recursion, closure creation, captured variables, globals and `do` loops.
;;;
;;; A benchmark that raises (a feature the build or an older version does not
;;; have) is left out of the output rather than failing the run. Sizes aim at
;;; 10 to 150 ms each on an Apple M-series machine; the numbers are only
;;; comparable between runs of the same build on the same machine.

(import (scheme base) (scheme write) (scheme time) (scheme inexact)
        (scheme process-context) (scheme file) (scheme char)
        (scheme complex) (curry f64vector))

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

;; --runs N changes the number of timed runs (default 7); a high N with --only
;; keeps one benchmark running long enough to attach a profiler to.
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

;; ── Fixnum ──────────────────────────────────────────────────────────────────

(define (fx-add-loop n)
  (let lp ((i 0) (a 0)) (if (< i n) (lp (+ i 1) (+ a i)) a)))

(define (fx-mul-mod n)
  (let lp ((i 0) (a 1)) (if (< i n) (lp (+ i 1) (modulo (* a 31) 1000003)) a)))

(define (fx-quotient-remainder n)
  (let lp ((i 1) (a 0))
    (if (< i n) (lp (+ i 1) (+ a (quotient 1000000007 i) (remainder 1000000007 i))) a)))

(define (fx-gcd n)
  (let lp ((i 1) (a 0)) (if (< i n) (lp (+ i 1) (+ a (gcd i 360360))) a)))

;; (3e9 + i)^2 is above the fixnum limit (about 4.6e18), so every product
;; leaves the fixnum range and is built as a bignum.
(define (fx-overflow n)
  (let lp ((i 0) (a 0))
    (if (< i n)
        (let ((x (+ 3000000000 i))) (lp (+ i 1) (+ a (quotient (* x x) 1000000007))))
        a)))

(define (fx-isqrt n)
  (let lp ((i 0) (a 0))
    (if (< i n)
        (lp (+ i 1) (+ a (call-with-values (lambda () (exact-integer-sqrt (* i 7))) (lambda (s r) (+ s r)))))
        a)))

;; ── Flonum ──────────────────────────────────────────────────────────────────

(define (fl-add-mul n)
  (let lp ((i 0) (a 0.0)) (if (< i n) (lp (+ i 1) (+ (* a 0.999) 1.5)) a)))

(define (fl-compare n)
  (let lp ((i 0) (x 0.5) (c 0))
    (if (< i n) (lp (+ i 1) (+ x 0.25) (if (< x 100000.0) (+ c 1) c)) c)))

(define (fl-sqrt n)
  (let lp ((i 0) (a 0.0)) (if (< i n) (lp (+ i 1) (+ a (sqrt (exact->inexact i)))) a)))

(define (fl-trig n)
  (let lp ((i 0) (a 0.0) (x 0.001))
    (if (< i n) (lp (+ i 1) (+ a (sin x) (cos x)) (+ x 0.001)) a)))

(define (fl-exp-log n)
  (let lp ((i 1) (a 0.0))
    (if (< i n) (lp (+ i 1) (+ a (log (exact->inexact i)) (exp (/ (exact->inexact i) 1000000.0)))) a)))

(define (fl-expt-int n)
  (let lp ((i 0) (a 0.0)) (if (< i n) (lp (+ i 1) (+ a (expt 1.0001 (modulo i 40)))) a)))

(define (fl-expt-fl n)
  (let lp ((i 0) (a 0.0)) (if (< i n) (lp (+ i 1) (+ a (expt 1.5 (* i 0.00001)))) a)))

(define (fl-floor-round n)
  (let lp ((i 0) (x 0.3) (a 0.0))
    (if (< i n) (lp (+ i 1) (+ x 1.7) (+ a (floor x) (round x))) a)))

;; exact and inexact in one expression: each operation converts first
(define (fl-mixed n)
  (let lp ((i 0) (a 0.0)) (if (< i n) (lp (+ i 1) (+ (* 2 a) 1 0.5)) a)))

;; ── Numeric kernels ─────────────────────────────────────────────────────────

(define (kernel-horner n)
  (let lp ((i 0) (x 0.001) (a 0.0))
    (if (< i n)
        (lp (+ i 1) (+ x 0.0001)
            (+ a (+ 1.0 (* x (+ 2.0 (* x (+ 3.0 (* x (+ 4.0 (* x 5.0))))))))))
        a)))

(define (kernel-dot-vector reps)
  (let ((v (make-vector 1000 1.25)) (w (make-vector 1000 0.75)))
    (let outer ((r 0) (total 0.0))
      (if (< r reps)
          (outer (+ r 1)
                 (+ total (let lp ((i 0) (s 0.0))
                            (if (< i 1000)
                                (lp (+ i 1) (+ s (* (vector-ref v i) (vector-ref w i))))
                                s))))
          total))))

(define (kernel-mandelbrot size)
  (let row ((y 0) (count 0))
    (if (< y size)
        (row (+ y 1)
             (let col ((x 0) (count count))
               (if (< x size)
                   (let ((cr (- (* 3.0 (/ x size)) 2.0)) (ci (- (* 2.0 (/ y size)) 1.0)))
                     (col (+ x 1)
                          (let it ((k 0) (zr 0.0) (zi 0.0))
                            (cond ((= k 50) (+ count 1))
                                  ((> (+ (* zr zr) (* zi zi)) 4.0) count)
                                  (else (it (+ k 1)
                                            (+ (- (* zr zr) (* zi zi)) cr)
                                            (+ (* 2.0 zr zi) ci)))))))
                   count)))
        count)))

;; ── Bignum and rational ─────────────────────────────────────────────────────

(define big-a (expt 3 6000))
(define big-b (expt 7 3000))

(define (bignum-mul reps)
  (let lp ((i 0) (a 0)) (if (< i reps) (lp (+ i 1) (+ a (quotient (* big-a big-b) big-a))) a)))

(define (bignum-divide reps)
  (let lp ((i 0) (a 0)) (if (< i reps) (lp (+ i 1) (+ a (quotient big-a big-b))) a)))

(define (bignum-gcd reps)
  (let lp ((i 0) (a 0)) (if (< i reps) (lp (+ i 1) (+ a (gcd big-a big-b))) a)))

(define (bignum-add-small n)
  (let lp ((i 0) (a big-a)) (if (< i n) (lp (+ i 1) (+ a i)) a)))

(define (rational-mul n)
  (let lp ((i 1) (a 1)) (if (< i n) (lp (+ i 1) (* a (/ (+ i 1) (+ i 2)))) a)))

(define (rational-compare n)
  (let lp ((i 1) (c 0))
    (if (< i n) (lp (+ i 1) (if (< (/ i (+ i 1)) (/ (+ i 1) (+ i 2))) (+ c 1) c)) c)))

;; ── Conversions ─────────────────────────────────────────────────────────────

(define (conv-exact->inexact-fix n)
  (let lp ((i 0) (a 0.0)) (if (< i n) (lp (+ i 1) (+ a (exact->inexact i))) a)))

(define (conv-exact->inexact-big n)
  (let ((b (expt 3 100)))
    (let lp ((i 0) (a 0.0)) (if (< i n) (lp (+ i 1) (+ a (exact->inexact (+ b i)))) a))))

(define (conv-exact->inexact-rat n)
  (let lp ((i 1) (a 0.0)) (if (< i n) (lp (+ i 1) (+ a (exact->inexact (/ i (+ i 1))))) a)))

(define (conv-inexact->exact n)
  (let lp ((i 0) (x 0.1) (a 0))
    (if (< i n) (lp (+ i 1) (+ x 0.37) (+ a (numerator (inexact->exact x)))) a)))

(define (conv-number->string-fix n)
  (let lp ((i 0) (a 0)) (if (< i n) (lp (+ i 1) (+ a (string-length (number->string (* i 7))))) a)))

(define (conv-number->string-fl n)
  (let lp ((i 0) (x 0.1) (a 0))
    (if (< i n) (lp (+ i 1) (+ x 1.37) (+ a (string-length (number->string x)))) a)))

(define (conv-number->string-rat n)
  (let lp ((i 1) (a 0))
    (if (< i n) (lp (+ i 1) (+ a (string-length (number->string (/ i (+ i 1)))))) a)))

(define (conv-number->string-big reps)
  (let lp ((i 0) (a 0)) (if (< i reps) (lp (+ i 1) (+ a (string-length (number->string big-a)))) a)))

(define (make-strings n f) (let lp ((i 0) (acc '())) (if (= i n) acc (lp (+ i 1) (cons (f i) acc)))))
(define fix-strings (make-strings 30000 (lambda (i) (number->string (* i 7)))))
(define fl-strings  (make-strings 30000 (lambda (i) (number->string (+ 0.5 (* i 1.37))))))
(define big-string  (number->string big-a))

(define (conv-string->number-fix)
  (let outer ((r 0) (t 0))
    (if (< r 10)
        (outer (+ r 1) (let lp ((l fix-strings) (a t)) (if (null? l) a (lp (cdr l) (+ a (string->number (car l)))))))
        t)))

(define (conv-string->number-fl)
  (let outer ((r 0) (t 0.0))
    (if (< r 10)
        (outer (+ r 1) (let lp ((l fl-strings) (a t)) (if (null? l) a (lp (cdr l) (+ a (string->number (car l)))))))
        t)))

(define (conv-string->number-big reps)
  (let lp ((i 0) (a 0)) (if (< i reps) (lp (+ i 1) (+ a (quotient (string->number big-string) big-a))) a)))

;; ── f64vector ───────────────────────────────────────────────────────────────

(define (f64-ref-set n)
  (let ((v (make-f64vector 1000 1.5)))
    (let outer ((r 0))
      (when (< r n)
        (let lp ((i 0))
          (when (< i 1000)
            (f64vector-set! v i (+ (f64vector-ref v i) 0.5))
            (lp (+ i 1))))
        (outer (+ r 1))))
    (f64vector-ref v 0)))

(define (f64-reduce reps)
  (let ((v (f64vector-iota 100000)))
    (let lp ((i 0) (a 0.0))
      (if (< i reps) (lp (+ i 1) (+ a (f64vector-sum v) (f64vector-norm v))) a))))

(define (f64-map reps)
  (let ((v (f64vector-iota 20000)))
    (let lp ((i 0) (a 0.0))
      (if (< i reps)
          (lp (+ i 1) (+ a (f64vector-ref (f64vector-map (lambda (x) (* x 1.0001)) v) 0)))
          a))))

;; ── Complex, quaternion, MPFR, surreal ──────────────────────────────────────

(define (cx-add-mul n)
  (let ((c (make-rectangular 0.5 0.25)))
    (let lp ((i 0) (z (make-rectangular 0.0 0.0)))
      (if (< i n) (lp (+ i 1) (+ (* z 0.5) c)) z))))

(define (cx-complex-mul n)
  (let ((c (make-rectangular 0.999 0.01)))
    (let lp ((i 0) (z (make-rectangular 1.0 0.0)))
      (if (< i n) (lp (+ i 1) (* z c)) z))))

(define (cx-magnitude n)
  (let lp ((i 0) (a 0.0))
    (if (< i n) (lp (+ i 1) (+ a (magnitude (make-rectangular (exact->inexact i) 1.0)))) a)))

(define (quat-mul n)
  (let ((q (make-quaternion 0.9 0.1 0.2 0.3)))
    (let lp ((i 0) (r (make-quaternion 1.0 0.0 0.0 0.0)))
      (if (< i n) (lp (+ i 1) (quaternion-normalize (quaternion* r q))) r))))

(define (mpfr-arith bits n)
  (let ((x (mpfr 1.0001 bits)) (y (mpfr 0.9999 bits)))
    (let lp ((i 0) (a (mpfr 1.0 bits)))
      (if (< i n) (lp (+ i 1) (+ (* a y) x)) a))))

(define (mpfr-sqrt-loop bits n)
  (let lp ((i 1) (a (mpfr 0.0 bits)))
    (if (< i n) (lp (+ i 1) (+ a (sqrt (mpfr i bits)))) a)))

(define (surreal-arith n)
  (let ((s (make-surreal 3)) (t (make-surreal 5)))
    (let lp ((i 0) (a (make-surreal 0)))
      (if (< i n) (lp (+ i 1) (+ (* a (make-surreal 1)) s t)) a))))

;; ── Core execution (not numeric) ────────────────────────────────────────────

(define (count-up-rec n) (if (= n 0) 0 (+ 1 (count-up-rec (- n 1)))))
(define (core-nontail-recursion reps)
  (let lp ((i 0) (a 0)) (if (< i reps) (lp (+ i 1) (+ a (count-up-rec 5000))) a)))

(define (core-closure-create n)
  (let lp ((i 0) (a 0))
    (if (< i n)
        (begin ((lambda (x) (lambda (y) (+ x y))) i) (lp (+ i 1) (+ a 1)))
        a)))

(define (core-closure-call n)
  (let ((add (lambda (x) (lambda (y) (+ x y)))))
    (let lp ((i 0) (a 0)) (if (< i n) (lp (+ i 1) (+ a ((add i) 1))) a))))

(define (core-captured-counter n)
  (let ((count 0))
    (let ((inc! (lambda () (set! count (+ count 1)))))
      (let lp ((i 0)) (when (< i n) (inc!) (lp (+ i 1))))
      count)))

(define global-counter 0)
(define (core-global-set n)
  (let lp ((i 0)) (when (< i n) (set! global-counter (+ global-counter 1)) (lp (+ i 1))))
  global-counter)

(define (core-do-loop n)
  (do ((i 0 (+ i 1)) (a 0 (+ a i))) ((= i n) a)))

(define (core-apply n)
  (let lp ((i 0) (a 0)) (if (< i n) (lp (+ i 1) (+ a (apply + i '(1 2)))) a)))

(define (core-vector-fill-ref n)
  (let ((v (make-vector 1000 1)))
    (let outer ((r 0) (a 0))
      (if (< r n)
          (outer (+ r 1) (+ a (let lp ((i 0) (s 0)) (if (< i 1000) (lp (+ i 1) (+ s (vector-ref v i))) s))))
          a))))

;; ── Suite ───────────────────────────────────────────────────────────────────

(define benchmarks
  (list
    (list "fx-add-loop(3M)"            (lambda () (fx-add-loop 3000000)))
    (list "fx-mul-mod(1M)"             (lambda () (fx-mul-mod 1000000)))
    (list "fx-quotient-remainder(1M)"  (lambda () (fx-quotient-remainder 1000000)))
    (list "fx-gcd(300k)"               (lambda () (fx-gcd 300000)))
    (list "fx-overflow(200k)"          (lambda () (fx-overflow 200000)))
    (list "fx-isqrt(200k)"             (lambda () (fx-isqrt 200000)))
    (list "fl-add-mul(1M)"             (lambda () (fl-add-mul 1000000)))
    (list "fl-compare(1M)"             (lambda () (fl-compare 1000000)))
    (list "fl-sqrt(500k)"              (lambda () (fl-sqrt 500000)))
    (list "fl-trig(500k)"              (lambda () (fl-trig 500000)))
    (list "fl-exp-log(500k)"           (lambda () (fl-exp-log 500000)))
    (list "fl-expt-int(300k)"          (lambda () (fl-expt-int 300000)))
    (list "fl-expt-fl(300k)"           (lambda () (fl-expt-fl 300000)))
    (list "fl-floor-round(500k)"       (lambda () (fl-floor-round 500000)))
    (list "fl-mixed(1M)"               (lambda () (fl-mixed 1000000)))
    (list "kernel-horner(250k)"        (lambda () (kernel-horner 250000)))
    (list "kernel-dot-vector(500)"     (lambda () (kernel-dot-vector 500)))
    (list "kernel-mandelbrot(80)"      (lambda () (kernel-mandelbrot 80)))
    (list "bignum-mul(6k)"             (lambda () (bignum-mul 6000)))
    (list "bignum-divide(20k)"         (lambda () (bignum-divide 20000)))
    (list "bignum-gcd(2k)"             (lambda () (bignum-gcd 2000)))
    (list "bignum-add-small(100k)"     (lambda () (bignum-add-small 100000)))
    (list "rational-mul(20k)"         (lambda () (rational-mul 20000)))
    (list "rational-compare(100k)"     (lambda () (rational-compare 100000)))
    (list "conv-exact->inexact-fix(1M)" (lambda () (conv-exact->inexact-fix 1000000)))
    (list "conv-exact->inexact-big(100k)" (lambda () (conv-exact->inexact-big 100000)))
    (list "conv-exact->inexact-rat(100k)" (lambda () (conv-exact->inexact-rat 100000)))
    (list "conv-inexact->exact(100k)"  (lambda () (conv-inexact->exact 100000)))
    (list "conv-number->string-fix(200k)" (lambda () (conv-number->string-fix 200000)))
    (list "conv-number->string-fl(40k)"   (lambda () (conv-number->string-fl 40000)))
    (list "conv-number->string-rat(100k)" (lambda () (conv-number->string-rat 100000)))
    (list "conv-number->string-big(4k)"  (lambda () (conv-number->string-big 4000)))
    (list "conv-string->number-fix(300k)"  (lambda () (conv-string->number-fix)))
    (list "conv-string->number-fl(300k)"   (lambda () (conv-string->number-fl)))
    (list "conv-string->number-big(4k)"  (lambda () (conv-string->number-big 4000)))
    (list "f64-ref-set(300)"           (lambda () (f64-ref-set 300)))
    (list "f64-reduce(200)"            (lambda () (f64-reduce 200)))
    (list "f64-map(20)"                (lambda () (f64-map 20)))
    (list "cx-add-mul(300k)"           (lambda () (cx-add-mul 300000)))
    (list "cx-complex-mul(300k)"       (lambda () (cx-complex-mul 300000)))
    (list "cx-magnitude(300k)"         (lambda () (cx-magnitude 300000)))
    (list "quat-mul(500k)"             (lambda () (quat-mul 500000)))
    (list "mpfr-arith-100(100k)"       (lambda () (mpfr-arith 100 100000)))
    (list "mpfr-arith-1000(100k)"      (lambda () (mpfr-arith 1000 100000)))
    (list "mpfr-sqrt-256(50k)"         (lambda () (mpfr-sqrt-loop 256 50000)))
    (list "surreal-arith(500k)"        (lambda () (surreal-arith 500000)))
    (list "core-nontail-recursion(200)" (lambda () (core-nontail-recursion 200)))
    (list "core-closure-create(1M)"    (lambda () (core-closure-create 1000000)))
    (list "core-closure-call(1M)"      (lambda () (core-closure-call 1000000)))
    (list "core-captured-counter(1M)"  (lambda () (core-captured-counter 1000000)))
    (list "core-global-set(1M)"        (lambda () (core-global-set 1000000)))
    (list "core-do-loop(2M)"           (lambda () (core-do-loop 2000000)))
    (list "core-apply(500k)"           (lambda () (core-apply 500000)))
    (list "core-vector-ref(1000x500)"  (lambda () (core-vector-fill-ref 500)))))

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
