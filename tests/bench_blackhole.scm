;; Benchmark: the ray tracer of examples/blackhole.scm on the CPU, in Scheme,
;; with the rays split across cores.
;;
;; Question: how does a simulation-shaped workload (float arithmetic in tight
;; loops, every intermediate flonum a heap object, independent work items)
;; scale across cores? This is the benchmark for step 4 of
;; docs/thoughts/architecture-direction-2026-12-20.md (an allocator of our
;; own under Boehm, allocation per thread); see section 5 there.
;;
;; The physics is the GPU tracer's, ported line for line: a static camera at
;; 30 M, 25 degrees above a thin disk, Kerr a = 0.9 in ingoing Kerr-Schild
;; coordinates, past-directed null rays, steps sized by spatial distance,
;; the same capture, disk and escape tests, at most 1200 steps per ray. The
;; colour is reduced to one brightness value per pixel. The metric and its
;; derivatives come from the CAS through metric->procedure, the integrator
;; from (curry spacetime); tests/spacetime_cpu_tests.scm checks both.
;;
;; Run:  curry --clear-cache tests/bench_blackhole.scm [--size N] [--threads 1,2,4,8]
;;                                                     [--rounds R] [--out FILE]
;;   --size     image width and height in pixels (default 32)
;;   --threads  numbers of chunks to trace at once with map/par (default
;;              1,2,4 and the pool size); 1 runs on the calling thread
;;   --rounds   runs per thread count; the fastest is reported (default 3)
;;   --out      also write the results as JSON (customSmallerIsBetter, as
;;              tests/bench_ci.scm does)
;;   --image    also write the image as a greyscale PGM (to check it by eye)
;; Every run must give the same image, bit for bit, as the first: the rays
;; are independent and each is traced by one thread, so the order of the
;; floating-point operations is the same whatever the split.
;; Run it from the internal disk (/Users/yvain/bench on the author's
;; machine). Not registered in ctest (it measures time).

(import (scheme base) (scheme inexact) (scheme write) (scheme time)
        (scheme process-context) (scheme file)
        (curry f64vector) (curry spacetime))

;;; ---- options ----

(define args (command-line))
(define (option name default convert)
  (let loop ((a args))
    (cond ((or (null? a) (null? (cdr a))) default)
          ((string=? (car a) name) (convert (cadr a)))
          (else (loop (cdr a))))))

(define (split-commas s)
  (let loop ((cs (string->list s)) (cur '()) (acc '()))
    (cond ((null? cs) (reverse (if (null? cur) acc (cons (list->string (reverse cur)) acc))))
          ((char=? (car cs) #\,) (loop (cdr cs) '() (cons (list->string (reverse cur)) acc)))
          (else (loop (cdr cs) (cons (car cs) cur) acc)))))

(define (positive-integer s what)
  (let ((n (string->number s)))
    (unless (and (exact-integer? n) (> n 0)) (error "bench_blackhole: not a positive integer" what s))
    n))

(define size (option "--size" 32 (lambda (s) (positive-integer s "--size"))))
(define pool (hardware-concurrency))
(define thread-counts
  (option "--threads"
          (let loop ((l (list 1 2 4 pool)) (acc '()))   ; 1, 2, 4, pool: no repeats
            (cond ((null? l) (reverse acc))
                  ((or (> (car l) pool) (memv (car l) acc)) (loop (cdr l) acc))
                  (else (loop (cdr l) (cons (car l) acc)))))
          (lambda (s) (map (lambda (x) (positive-integer x "--threads")) (split-commas s)))))
(define rounds (option "--rounds" 3 (lambda (s) (positive-integer s "--rounds"))))
(define out-file (option "--out" #f (lambda (s) s)))
(define image-file (option "--image" #f (lambda (s) s)))

;;; ---- scene ----

(define mass 1.0)
(define spin 0.9)
(define start-r 30.0)
(define elevation (* 25.0 (/ 3.14159265 180)))
(define fov (* 70.0 (/ 3.14159265 180)))
(define tan-half-fov (tan (/ fov 2)))
(define disk-out 22.0)

(define (disk-inner a)
  ;; prograde innermost stable circular orbit (Bardeen, Press, Teukolsky 1972)
  (let* ((z1 (+ 1 (* (expt (- 1 (* a a)) 1/3) (+ (expt (+ 1 a) 1/3) (expt (- 1 a) 1/3)))))
         (z2 (sqrt (+ (* 3 a a) (* z1 z1)))))
    (- (+ 3 z2) (sqrt (* (- 3 z1) (+ 3 z1 (* 2 z2)))))))
(define disk-in (disk-inner spin))
(define rplus (+ mass (sqrt (max (- (* mass mass) (* spin spin)) 0.0))))

(define t-setup0 (current-jiffy))
(define kerr-proc (metric->procedure (kerr-metric) (list (cons 'M mass) (cons 'a spin))))
(define setup-ms (/ (* 1000.0 (- (current-jiffy) t-setup0)) (jiffies-per-second)))

;;; ---- small vector helpers (Cartesian 3-vectors as f64vectors) ----

(define (v3 x y z) (f64vector x y z))
(define (v3x v) (f64vector-ref v 0))
(define (v3y v) (f64vector-ref v 1))
(define (v3z v) (f64vector-ref v 2))
(define (dot3 a b) (+ (* (v3x a) (v3x b)) (* (v3y a) (v3y b)) (* (v3z a) (v3z b))))
(define (scale3 s a) (v3 (* s (v3x a)) (* s (v3y a)) (* s (v3z a))))
(define (normalize3 a) (scale3 (/ 1.0 (sqrt (dot3 a a))) a))
(define (cross3 a b)
  (v3 (- (* (v3y a) (v3z b)) (* (v3z a) (v3y b)))
      (- (* (v3z a) (v3x b)) (* (v3x a) (v3z b)))
      (- (* (v3x a) (v3y b)) (* (v3y a) (v3x b)))))

;; Kerr-Schild radial coordinate of the Cartesian point (x y z)
(define (r-ks x y z)
  (let ((w (* 0.5 (- (+ (* x x) (* y y) (* z z)) (* spin spin)))))
    (sqrt (+ w (sqrt (+ (* w w) (* spin spin z z)))))))

;; g is the 80-vector of metric->procedure; g_ij at 4i + j.
(define (mdot g a b)
  (let loop ((i 0) (s 0.0))
    (if (= i 4) s
        (loop (+ i 1)
              (let inner ((j 0) (s s))
                (if (= j 4) s
                    (inner (+ j 1) (+ s (* (f64vector-ref a i) (f64vector-ref g (+ (* 4 i) j))
                                           (f64vector-ref b j))))))))))

(define (lower g v)   ; g_ab v^b
  (let ((out (make-f64vector 4 0.0)))
    (do ((i 0 (+ i 1))) ((= i 4) out)
      (f64vector-set! out i (let loop ((j 0) (s 0.0))
                              (if (= j 4) s
                                  (loop (+ j 1) (+ s (* (f64vector-ref g (+ (* 4 i) j)) (f64vector-ref v j))))))))))

(define (dot4 a b)
  (+ (* (f64vector-ref a 0) (f64vector-ref b 0)) (* (f64vector-ref a 1) (f64vector-ref b 1))
     (* (f64vector-ref a 2) (f64vector-ref b 2)) (* (f64vector-ref a 3) (f64vector-ref b 3))))

(define (axpy4 s x y)   ; s x + y
  (let ((out (make-f64vector 4 0.0)))
    (do ((i 0 (+ i 1))) ((= i 4) out)
      (f64vector-set! out i (+ (* s (f64vector-ref x i)) (f64vector-ref y i))))))

;; remove the components along u (timelike, u.u = -1) and unit spacelike a, b
(define (orthonormal g u v a b)
  (let* ((v (axpy4 (mdot g v u) u v))
         (v (axpy4 (- (mdot g v a)) a v))
         (v (axpy4 (- (mdot g v b)) b v)))
    (axpy4 (/ 1.0 (sqrt (max (mdot g v v) 1e-20))) v (make-f64vector 4 0.0))))

;;; ---- camera: a static observer and its orthonormal frame ----

(define camera
  (let* ((gi (make-geodesic-integrator kerr-proc))
         (X (f64vector 0.0 (* start-r (cos elevation)) 0.0 (* start-r (sin elevation))))
         (g (f64vector-copy (geodesic-metric-at gi X)))
         (u (f64vector (/ 1.0 (sqrt (- (f64vector-ref g 0)))) 0.0 0.0 0.0))
         (to-hole (normalize3 (v3 (- (f64vector-ref X 1)) (- (f64vector-ref X 2)) (- (f64vector-ref X 3)))))
         (up0 (if (> (abs (v3z to-hole)) 0.95) (v3 0.0 1.0 0.0) (v3 0.0 0.0 1.0)))
         (right3 (normalize3 (cross3 to-hole up0)))
         (up3 (cross3 right3 to-hole))
         (f3 to-hole)                                   ; yaw = pitch = 0
         (r3 (normalize3 (cross3 f3 up3)))
         (u3 (cross3 r3 f3))
         (zero (make-f64vector 4 0.0))
         (spatial (lambda (v) (f64vector 0.0 (v3x v) (v3y v) (v3z v))))
         (ef (orthonormal g u (spatial f3) zero zero))
         (er (orthonormal g u (spatial r3) ef zero))
         (eu (orthonormal g u (spatial u3) ef er)))
    (list X g u ef er eu)))

;;; ---- one ray: brightness of pixel (px, py) ----

(define (smoothstep e0 e1 x)
  (let ((t (min 1.0 (max 0.0 (/ (- x e0) (- e1 e0))))))
    (* t t (- 3.0 (* 2.0 t)))))

(define (clamp x lo hi) (min hi (max lo x)))

;; Returns (values brightness steps).
(define (trace-pixel gi px py)
  (let* ((X0 (list-ref camera 0)) (g0 (list-ref camera 1)) (u-obs (list-ref camera 2))
         (ef (list-ref camera 3)) (er (list-ref camera 4)) (eu (list-ref camera 5))
         (ndcx (- (* 2.0 (/ (+ px 0.5) size)) 1.0))
         (ndcy (- (* 2.0 (/ (+ py 0.5) size)) 1.0))
         (d (normalize3 (v3 1.0 (* ndcx tan-half-fov) (* ndcy tan-half-fov))))   ; aspect 1
         ;; past-directed null vector: -u plus a unit spatial direction
         (K (axpy4 (v3x d) ef (axpy4 (v3y d) er (axpy4 (v3z d) eu (axpy4 -1.0 u-obs (make-f64vector 4 0.0))))))
         (P (lower g0 K))
         (X (f64vector-copy X0))
         (E-obs (dot4 P u-obs))
         (far (max 60.0 (* 2.0 (sqrt (dot3 (v3 (f64vector-ref X0 1) (f64vector-ref X0 2) (f64vector-ref X0 3))
                                             (v3 (f64vector-ref X0 1) (f64vector-ref X0 2) (f64vector-ref X0 3)))))))
         (dX (make-f64vector 4 0.0)))
    (let loop ((i 0) (col 0.0) (trans 1.0))
      (if (>= i 1200)
          (values col i)
          (let* ((x0 (f64vector-ref X 1)) (y0 (f64vector-ref X 2)) (z0 (f64vector-ref X 3))
                 (r (r-ks x0 y0 z0)))
            (if (< r 0.05)
                (values col i)                                          ; singularity
                (let* ((dX (geodesic-raise gi X P dX))
                       (speed (sqrt (+ (square (f64vector-ref dX 1)) (square (f64vector-ref dX 2))
                                       (square (f64vector-ref dX 3))))))
                  (if (not (< speed (* 1e7 E-obs)))
                      (values col i)                                    ; blew up: captured
                      (let ((h (/ (clamp (* 0.035 r (min 1.0 r)) 0.002 3.0) (max speed 1e-6))))
                        (geodesic-rk4! gi X P h)
                        (let* ((x1 (f64vector-ref X 1)) (y1 (f64vector-ref X 2)) (z1 (f64vector-ref X 3))
                               (r1 (r-ks x1 y1 z1)))
                          (if (and (< r1 r) (< r1 (* 1.01 rplus)))
                              (values col i)                            ; came from the hole
                              (let-values
                                  (((col trans)
                                    ;; thin disk in the plane z = 0
                                    (if (< (* z0 z1) 0.0)
                                        (let* ((s (/ z0 (- z0 z1)))
                                               (hx (+ x0 (* s (- x1 x0)))) (hy (+ y0 (* s (- y1 y0))))
                                               (rh (r-ks hx hy 0.0)))
                                          (if (and (> rh disk-in) (< rh disk-out))
                                              ;; circular orbit, prograde: dphi/dt = Omega
                                              (let* ((Om (/ (sqrt mass) (+ (expt rh 1.5) (* spin (sqrt mass)))))
                                                     (g (geodesic-metric-at gi (f64vector (f64vector-ref X 0) hx hy 0.0)))
                                                     (v (f64vector 1.0 (- (* Om hy)) (* Om hx) 0.0))
                                                     (n (- (mdot g v v))))
                                                (if (> n 0.0)
                                                    (let* ((u-em (axpy4 (/ 1.0 (sqrt n)) v (make-f64vector 4 0.0)))
                                                           (gshift (/ E-obs (dot4 P u-em)))
                                                           (xr (/ disk-in rh))
                                                           (flux (/ (* xr xr xr (max (- 1.0 (sqrt xr)) 0.0)) 0.05665))
                                                           (alpha (* 0.92 (smoothstep disk-out (* 0.6 disk-out) rh))))
                                                      (values (+ col (* trans alpha (+ 0.04 (* 1.7 flux))
                                                                        (clamp (square (square gshift)) 0.0 30.0)))
                                                              (* trans (- 1.0 alpha))))
                                                    (values col trans)))
                                              (values col trans)))
                                        (values col trans))))
                                (let ((rho (sqrt (+ (* x1 x1) (* y1 y1) (* z1 z1)))))
                                  (cond
                                   ((and (> rho far)
                                         (> (+ (* x1 (- x1 x0)) (* y1 (- y1 y0)) (* z1 (- z1 z0))) 0.0))
                                    ;; the sky, seen with shift gs (P_t: energy at infinity)
                                    (let ((gs (/ E-obs (f64vector-ref P 0))))
                                      (values (+ col (* trans 0.05 (clamp (* gs gs gs) 0.0 30.0))) (+ i 1))))
                                   ((< trans 0.01) (values col (+ i 1)))
                                   (else (loop (+ i 1) col trans))))))))))))))))

;;; ---- the image, split into chunks ----

;; Chunk c of k holds the pixels i with i mod k = c, so slow rays (near the
;; hole) spread evenly over the chunks. Returns (pixel-indices values steps).
(define (trace-chunk c k)
  (let ((gi (make-geodesic-integrator kerr-proc)))   ; one per thread: scratch vectors
    (let loop ((i c) (idx '()) (vals '()) (steps 0))
      (if (>= i (* size size))
          (list (reverse idx) (reverse vals) steps)
          (let-values (((v n) (trace-pixel gi (modulo i size) (quotient i size))))
            (loop (+ i k) (cons i idx) (cons v vals) (+ steps n)))))))

(define (iota-list n) (let loop ((i (- n 1)) (acc '())) (if (< i 0) acc (loop (- i 1) (cons i acc)))))

;; Returns (image total-steps).
(define (render k)
  (let ((chunks (if (= k 1)
                    (list (trace-chunk 0 1))
                    (map/par (lambda (c) (trace-chunk c k)) (iota-list k))))
        (image (make-f64vector (* size size) 0.0)))
    (let loop ((cs chunks) (steps 0))
      (if (null? cs)
          (list image steps)
          (begin
            (for-each (lambda (i v) (f64vector-set! image i v)) (car (car cs)) (cadr (car cs)))
            (loop (cdr cs) (+ steps (caddr (car cs)))))))))

(define (stat key) (cdr (assq key (gc-stats))))

;; Fastest of `rounds` runs: (ms gc-ms gc-count image steps)
(define (measure k)
  (let loop ((r 0) (best #f))
    (if (= r rounds)
        best
        (let* ((stw0 (stat 'stw-total-ns)) (n0 (stat 'stw-count)) (t0 (current-jiffy))
               (res (render k))
               (ms (/ (* 1000.0 (- (current-jiffy) t0)) (jiffies-per-second)))
               (gc-ms (/ (- (stat 'stw-total-ns) stw0) 1e6))
               (gcn (- (stat 'stw-count) n0)))
          (loop (+ r 1)
                (if (or (not best) (< ms (car best)))
                    (list ms gc-ms gcn (car res) (cadr res))
                    best))))))

;;; ---- run ----

(define (fmt x digits)
  (let* ((m (expt 10 digits)) (v (/ (round (* x m)) m)))
    (number->string (if (= digits 0) (exact v) v))))

(define (pad s n) (if (>= (string-length s) n) s (pad (string-append " " s) n)))

(display "bench_blackhole: ") (display size) (display "x") (display size)
(display " rays, Kerr a = ") (display spin) (display ", pool ") (display pool)
(display " threads, best of ") (display rounds) (newline)
(display "metric->procedure (CAS derivation + compile): ") (display (fmt setup-ms 0)) (display " ms") (newline)
(display "threads      ms   speed-up  efficiency   GC pauses ms (count)   steps") (newline)

(define reference #f)
(define base-ms #f)
(define results '())

(for-each
 (lambda (k)
   (let* ((m (measure k)) (ms (list-ref m 0)) (image (list-ref m 3)))
     (if reference
         (unless (equal? image reference)
           (display "bench_blackhole: the image differs from the first run's, at ")
           (display k) (display " threads") (newline)
           (exit 1))
         (set! reference image))
     (unless base-ms (set! base-ms ms))   ; speed-up is against the first thread count
     (let ((speedup (/ base-ms ms)))
       (display (pad (number->string k) 7))
       (display (pad (fmt ms 0) 9))
       (display (pad (fmt speedup 2) 10))
       (display (pad (string-append (fmt (* 100 (/ speedup (/ k (car thread-counts)))) 0) "%") 11))
       (display (pad (string-append (fmt (list-ref m 1) 1) " (" (number->string (list-ref m 2)) ")") 23))
       (display (pad (number->string (list-ref m 4)) 9))
       (newline)
       (set! results (cons (list k ms) results)))))
 thread-counts)

(let loop ((i 0) (s 0.0))
  (if (= i (* size size))
      (begin (display "image checksum: ") (display s) (newline))
      (loop (+ i 1) (+ s (f64vector-ref reference i)))))

(when image-file
  ;; brightness to 0..255 with a square-root curve; row 0 of the image is the bottom
  (let ((peak (let loop ((i 0) (m 1e-9))
                (if (= i (* size size)) m (loop (+ i 1) (max m (f64vector-ref reference i)))))))
    (call-with-output-file image-file
      (lambda (p)
        (display "P2\n" p) (display size p) (display " " p) (display size p) (display "\n255\n" p)
        (do ((row (- size 1) (- row 1))) ((< row 0))
          (do ((col 0 (+ col 1))) ((= col size))
            (display (exact (round (* 255 (sqrt (/ (f64vector-ref reference (+ (* row size) col)) peak))))) p)
            (display " " p))
          (newline p))))))

(when out-file
  (call-with-output-file out-file
    (lambda (p)
      (display "[" p)
      (let loop ((rs (reverse results)) (first #t))
        (unless (null? rs)
          (unless first (display ",\n " p))
          (display "{\"name\": \"blackhole-" p) (display size p) (display "/threads-" p)
          (display (car (car rs)) p) (display "\", \"unit\": \"ms\", \"value\": " p)
          (display (fmt (cadr (car rs)) 1) p) (display "}" p)
          (loop (cdr rs) #f)))
      (display "]\n" p))))
