;;; spacetime_cpu_tests.scm — the CPU side of (curry spacetime) and (curry
;;; sym-scheme): metric->procedure and the Scheme geodesic integrator.
;;;   - sym-scheme: small expressions, shared subexpressions, sym->procedure
;;;   - metric->procedure against the CAS evaluated by substitution
;;;   - the physics of spacetime_gpu_tests.scm, traced on the CPU in float64:
;;;     Schwarzschild capture limit b = 3√3 M and swept angle against the
;;;     exact integral; Kerr a = 0.9 capture limits for prograde and
;;;     retrograde light; conservation of energy and of the Hamiltonian.
;;; tests/bench_blackhole.scm times the same integrator on a camera image.

(import (scheme base) (scheme inexact) (scheme write) (scheme process-context)
        (curry f64vector) (curry sym-scheme) (curry spacetime))

(define pass 0)
(define fail 0)

(define-syntax check
  (syntax-rules ()
    ((_ label expr expected)
     (let ((got (guard (e (#t (list 'raised (if (error-object? e) (error-object-message e) e)))) expr)))
       (if (equal? got expected)
           (set! pass (+ pass 1))
           (begin
             (set! fail (+ fail 1))
             (display "FAIL: ") (display label) (newline)
             (display "  expected: ") (write expected) (newline)
             (display "  got:      ") (write got) (newline)))))))

(define (raises? thunk) (guard (e (#t #t)) (thunk) #f))

;;; ---- sym-scheme ----

(define (close? a b tol) (<= (abs (- a b)) (* tol (max 1.0 (abs a) (abs b)))))

(define r (sym-var 'r))
(define M (sym-var 'M))

(check "sym->scheme: a quotient" (sym->scheme (/ (* 2 M) r) '((r . r) (M . M))) '(/ (* 2.0 M) r))
(check "sym->scheme: a small integer power is a product" (sym->scheme (expt r 3) '((r . r))) '(* r r r))
(check "sym->scheme: a variable missing from var-map raises" (raises? (lambda () (sym->scheme r '()))) #t)
(check "sym->procedure: r²" ((sym->procedure (list r) (* r r)) 3.0) 9.0)
(check "sym->procedure: sin 2r" ((sym->procedure (list r) (sin (* 2 r))) 0.5) (sin 1.0))
(check "sym-bindings: a shared subexpression becomes one binding"
       (call-with-values (lambda () (sym-bindings (list (expt (+ r M) 3) (sqrt (+ r M))) '((r . r) (M . M))))
         (lambda (b res) (list (length b) (cadr (car b)) res)))
       '(1 (+ r M) ((* %c0 %c0 %c0) (sqrt %c0))))
(define s (sym-var 's))
(define q (sym-var 'q))
(check "sym->procedure: negation, quotient, negative and large powers, sec, cot, sign"
       (let ((f (sym->procedure (list s q)
                                (+ (- s) (/ s q) (expt s -3) (expt q 10) (sec s) (cot q) (sign (- s q)))))
             (x 0.7) (y 1.3))
         (close? (f x y)
                 (+ (- x) (/ x y) (/ 1.0 (* x x x)) (expt y 10) (/ 1.0 (cos x)) (/ 1.0 (tan y)) -1.0)
                 1e-13))
       #t)
(check "sym->procedure: a variable named like a builtin (sqrt) does not shadow it"
       (let ((v (sym-var 'sqrt))) ((sym->procedure (list v) (sqrt (+ v 1))) 3.0))
       2.0)
(check "sym->procedure: a variable named like a temporary (%c0) is not captured"
       (let ((c (sym-var '%c0)))
         ((sym->procedure (list s q c) (+ (* (+ s q) (+ s q) c) (+ s q))) 1.0 2.0 5.0))
       48.0)
(check "sym-bindings: a var-map symbol with the temporaries' prefix raises"
       (raises? (lambda () (sym-bindings (list (* (+ s q) (+ s q))) '((s . s) (q . %c0))))) #t)
(check "metric->procedure: a parameter without a value raises"
       (raises? (lambda () (metric->procedure (kerr-metric) '((M . 1.0))))) #t)

;;; ---- metric->procedure against the CAS ----


(define (cas-at expr point params)
  ;; substitute coordinates and parameters, then a number
  (let loop ((e expr) (subs (append (map cons (spacetime-coordinates) point) params)))
    (cond ((null? subs) (inexact e))
          ((symbolic? e) (loop (substitute e (car (car subs)) (cdr (car subs))) (cdr subs)))
          (else (inexact e)))))

(define kerr (kerr-metric))
(define kerr-params (map (lambda (p) (cons p (if (eq? (sym-var-name p) 'M) 1.0 0.9))) (metric-parameters kerr)))
(define kerr-proc (metric->procedure kerr '((M . 1.0) (a . 0.9))))
(define point '(0.0 3.1 -1.7 0.8))
(define out (kerr-proc (list->f64vector point) (make-f64vector 80 0.0)))
(define derivs (metric-derivatives kerr))

(check "metric->procedure: Kerr g and ∂g match the CAS at a point"
       (let loop ((k 0) (i 0) (j 0) (ok #t))
         (cond ((= k 5) ok)
               ((= i 4) (loop (+ k 1) 0 0 ok))
               ((= j 4) (loop k (+ i 1) 0 ok))
               (else
                (let ((cas (cas-at (if (= k 0)
                                       (metric-component kerr i j)
                                       (vector-ref (vector-ref (vector-ref derivs (- k 1)) i) j))
                                   point kerr-params)))
                  (loop k i (+ j 1)
                        (and ok (close? (f64vector-ref out (+ (* 16 k) (* 4 i) j)) cas 1e-12)))))))
       #t)

;; g · (g^-1 P) = P where g_tt is about 0 (the static limit, r = 2 M on the
;; equator, Cartesian x = sqrt(r² + a²)) and where it is positive (inside the
;; ergosphere): a solve without pivoting divides by g_tt there.
(define (raise-ok? X)
  (let* ((gi (make-geodesic-integrator kerr-proc))
         (P (f64vector -1.0 0.3 -0.2 0.1))
         (u (geodesic-raise gi X P (make-f64vector 4 0.0)))
         (g (geodesic-metric-at gi X)))
    (let loop ((i 0) (ok #t))
      (if (= i 4) ok
          (loop (+ i 1)
                (and ok (close? (let sum ((j 0) (acc 0.0))
                                  (if (= j 4) acc
                                      (sum (+ j 1) (+ acc (* (f64vector-ref g (+ (* 4 i) j)) (f64vector-ref u j))))))
                                (f64vector-ref P i) 1e-9)))))))
(define static-limit (f64vector 0.0 (sqrt (+ 4.0 0.81)) 0.0 0.0))
(check "Kerr: g_tt is about 0 at the static limit" (< (abs (f64vector-ref (kerr-proc static-limit (make-f64vector 80 0.0)) 0)) 1e-12) #t)
(check "geodesic-raise: g · raise(P) = P at the static limit" (raise-ok? static-limit) #t)
(check "geodesic-raise: g · raise(P) = P inside the ergosphere"
       (raise-ok? (f64vector 0.0 (sqrt (+ (* 1.7 1.7) 0.81)) 0.0 0.0)) #t)

;;; ---- rays, as in spacetime_gpu_tests.scm ----

;; A ray from (0, -R, b, 0) moving in +x.  Returns
;; (status swept L/E r-end H-drift E-drift); status 1 escaped, 2 captured.
(define (trace metric-proc b R)
  (let* ((gi (make-geodesic-integrator metric-proc))
         (X (f64vector 0.0 (- R) b 0.0))
         (m (geodesic-metric-at gi X))
         (gtt (f64vector-ref m 0)) (gtx (f64vector-ref m 1)) (gxx (f64vector-ref m 5))
         (T (/ (- (- gtx) (sqrt (- (* gtx gtx) (* gtt gxx)))) gtt))
         ;; P = g · (T, 1, 0, 0)
         (P (let ((p (make-f64vector 4 0.0)))
              (do ((i 0 (+ i 1))) ((= i 4) p)
                (f64vector-set! p i (+ (* (f64vector-ref m (* 4 i)) T) (f64vector-ref m (+ (* 4 i) 1)))))))
         (E (- (f64vector-ref P 0)))
         (L (- (* (f64vector-ref X 1) (f64vector-ref P 2)) (* (f64vector-ref X 2) (f64vector-ref P 1))))
         (H0 (geodesic-hamiltonian gi X P)))
    (define (rad) (sqrt (+ (square (f64vector-ref X 1)) (square (f64vector-ref X 2)) (square (f64vector-ref X 3)))))
    (let loop ((k 0) (phi (atan (f64vector-ref X 2) (f64vector-ref X 1))) (swept 0.0))
      (let* ((r0 (rad)))
        (geodesic-rk4! gi X P (min 2.0 (max 0.002 (* 0.01 r0))))
        (let* ((phi2 (atan (f64vector-ref X 2) (f64vector-ref X 1)))
               (d (- phi2 phi))
               (d (cond ((> d 3.14159265) (- d 6.2831853)) ((< d -3.14159265) (+ d 6.2831853)) (else d)))
               (swept (+ swept d))
               (r2 (rad))
               (status (cond ((< r2 1.2) 2)
                             ((and (> r2 (+ R 1.0))
                                   (> (+ (* (f64vector-ref X 1) (f64vector-ref P 1))
                                         (* (f64vector-ref X 2) (f64vector-ref P 2))
                                         (* (f64vector-ref X 3) (f64vector-ref P 3)))
                                      0.0))
                              1)
                             ((>= k 200000) 3)
                             (else 0))))
          (if (= status 0)
              (loop (+ k 1) phi2 swept)
              (list status (abs swept) (/ L E) r2
                    (- (geodesic-hamiltonian gi X P) H0)
                    (- (- (f64vector-ref P 0)) E))))))))

;; exact swept angle for Schwarzschild, u = 1/r, M = 1 (from spacetime_gpu_tests.scm)
(define (F u b) (+ (/ 1.0 (* b b)) (- (* u u)) (* 2.0 u u u)))
(define (turning-u b)
  (let loop ((lo 0.0) (hi (/ 1.0 3.0)) (k 0))
    (if (= k 200) lo
        (let ((mid (/ (+ lo hi) 2))) (if (> (F mid b) 0) (loop mid hi (+ k 1)) (loop lo mid (+ k 1)))))))
(define (I ua u0 b)
  (let* ((wmax (sqrt (- u0 ua))) (N 4000) (hw (/ wmax N))
         (f (lambda (w) (if (= w 0.0) (/ 2.0 (sqrt (- (* 2.0 u0) (* 6.0 u0 u0))))
                            (/ (* 2.0 w) (sqrt (F (- u0 (* w w)) b)))))))
    (let loop ((k 0) (acc 0.0))
      (if (> k N) (* acc (/ hw 3.0))
          (loop (+ k 1) (+ acc (* (f (* k hw)) (cond ((or (= k 0) (= k N)) 1) ((odd? k) 4) (else 2)))))))))

(define R 400.0)
(define s-proc (metric->procedure (schwarzschild-metric) '((M . 1.0))))
(define s-bs '(5.15 5.25 6.0 8.0 20.0 40.0))
(define s-rays (map (lambda (b) (trace s-proc b R)) s-bs))

(check "Schwarzschild: b = 5.15 M is captured (limit 3√3 M ≈ 5.196 M)" (car (list-ref s-rays 0)) 2)
(check "Schwarzschild: b = 5.25 M escapes" (car (list-ref s-rays 1)) 1)
(check "Schwarzschild: every ray from b = 5.25 M on escapes"
       (map car (cdr s-rays)) '(1 1 1 1 1))
(for-each
 (lambda (b ray)
   (when (= (car ray) 1)
     (let* ((u0 (turning-u (list-ref ray 2)))
            (exact (+ (I (/ 1.0 (sqrt (+ (* R R) (* b b)))) u0 (list-ref ray 2))
                      (I (/ 1.0 (list-ref ray 3)) u0 (list-ref ray 2))))
            (rel (/ (abs (- (list-ref ray 1) exact)) exact)))
       (check (string-append "Schwarzschild: swept angle matches the exact integral, b = " (number->string b))
              (< rel 1e-4) #t))
     (check (string-append "Schwarzschild: Hamiltonian conserved, b = " (number->string b))
            (< (abs (list-ref ray 4)) 1e-6) #t)
     (check (string-append "Schwarzschild: energy conserved, b = " (number->string b))
            (< (abs (list-ref ray 5)) 1e-8) #t)))
 s-bs s-rays)

;; Kerr, a = 0.9 M, spin about +z.  A ray at y = b moving in +x has
;; L/E = -b: b < 0 is prograde (with the spin), b > 0 retrograde.
(define k-bs '(-2.75 -2.95 6.70 6.98))
(define k-rays (map (lambda (b) (trace kerr-proc b R)) k-bs))
(check "Kerr a=0.9: prograde |b| = 2.75 M is captured (limit 2.844 M)" (car (list-ref k-rays 0)) 2)
(check "Kerr a=0.9: prograde |b| = 2.95 M escapes" (car (list-ref k-rays 1)) 1)
(check "Kerr a=0.9: retrograde b = 6.70 M is captured (limit 6.834 M)" (car (list-ref k-rays 2)) 2)
(check "Kerr a=0.9: retrograde b = 6.98 M escapes" (car (list-ref k-rays 3)) 1)
(check "Kerr: energy conserved on escaping rays"
       (and (< (abs (list-ref (list-ref k-rays 1) 5)) 1e-8) (< (abs (list-ref (list-ref k-rays 3) 5)) 1e-8)) #t)
;; Only escaping rays: a captured ray is stopped at r < 1.2 M, near the ring
;; singularity, where the step size does not keep the error small.
(check "Kerr: Hamiltonian conserved on escaping rays"
       (and (< (abs (list-ref (list-ref k-rays 1) 4)) 1e-6) (< (abs (list-ref (list-ref k-rays 3) 4)) 1e-6)) #t)

;;; ---- Summary ----

(newline)
(display "spacetime cpu tests: ")
(display pass) (display " passed, ")
(display fail) (display " failed")
(newline)
(if (> fail 0)
    (begin (display "SOME TESTS FAILED") (newline) (exit 1))
    (begin (display "all OK") (newline)))
