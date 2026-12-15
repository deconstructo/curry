;;; Octonion conjugate, magnitude, abs, zero?, =, /, expt and the
;;; transcendental functions (#684).
;;;
;;; Only +, -, * worked; conjugate and magnitude returned the argument without
;;; an error, zero? was #f for the zero octonion, and = / abs exp log sqrt sin
;;; cos expt raised internal errors. The functions of an octonion use the
;;; subalgebra it generates (real part + vector part), as for a quaternion.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))
(define-syntax raises?
  (syntax-rules () ((_ e) (guard (c (#t 'error)) e))))
(define (parts o) (map (lambda (i) (octonion-ref o i)) '(0 1 2 3 4 5 6 7)))
(define (near? a b) (and (octonion? a) (octonion? b)
                         (let loop ((i 0))
                           (or (= i 8)
                               (and (< (abs (- (octonion-ref a i) (octonion-ref b i))) 1e-9)
                                    (loop (+ i 1)))))))

(define x (make-octonion 1.0 2.0 -3.0 0.5 4.0 -1.0 2.5 -2.0))
(define y (make-octonion 0.5 -1.0 2.0 0.0 1.5 0.25 -2.0 1.0))
(define zero (make-octonion 0 0 0 0 0 0 0 0))
(define one (make-octonion 1 0 0 0 0 0 0 0))
(define small (make-octonion 0.3 0.1 0.2 0.0 0.1 0.0 0.0 0.2))
(define norm-x (sqrt (+ 1 4 9 0.25 16 1 6.25 4)))

;; conjugate and magnitude
(check "conjugate negates e1..e7" (parts (conjugate x)) '(1.0 -2.0 3.0 -0.5 -4.0 1.0 -2.5 2.0))
(check "conjugate twice" (parts (conjugate (conjugate x))) (parts x))
(check "magnitude" (< (abs (- (magnitude x) norm-x)) 1e-12) #t)
(check "magnitude is a real" (real? (magnitude x)) #t)
(check "abs is the magnitude" (= (abs x) (magnitude x)) #t)
(check "x * conj(x) = |x|^2" (< (abs (- (octonion-ref (* x (conjugate x)) 0) (* norm-x norm-x))) 1e-9) #t)

;; zero?, =
(check "zero? of the zero octonion" (zero? zero) #t)
(check "zero? of x" (zero? x) #f)
(check "zero? of -0.0 parts" (zero? (make-octonion -0.0 0.0 0.0 0.0 0.0 0.0 0.0 0.0)) #t)
(check "= x x" (= x x) #t)
(check "= x y" (= x y) #f)
(check "= x with one part changed" (= x (make-octonion 1.0 2.0 -3.0 0.5 4.0 -1.0 2.5 -2.5)) #f)
(check "= of a real octonion and a real" (list (= one 1) (= 1 one) (= one 2)) '(#t #t #f))
(check "= of an octonion and a quaternion" (= (make-octonion 1 2 3 4 0 0 0 0) (make-quaternion 1 2 3 4)) #t)
(check "a NaN part is not equal to itself"
       (let ((n (make-octonion +nan.0 0 0 0 0 0 0 0))) (= n n)) #f)
(check "an octonion is not an ordered number" (raises? (< x y)) 'error)

;; division
(check "/ by a real" (parts (/ x 2)) '(0.5 1.0 -1.5 0.25 2.0 -0.5 1.25 -1.0))
(check "/ by a flonum" (parts (/ x 2.0)) '(0.5 1.0 -1.5 0.25 2.0 -0.5 1.25 -1.0))
(check "/ x x is one" (near? (/ x x) one) #t)
(check "(x / y) * y = x" (near? (* (/ x y) y) x) #t)
(check "x * (1 / x) = one" (near? (* x (/ 1 x)) one) #t)
(check "/ a real by an octonion" (near? (/ 2 x) (* 2 (/ 1 x))) #t)
(check "/ by a quaternion" (near? (* (/ x (make-quaternion 1 2 3 4)) (make-quaternion 1 2 3 4)) x) #t)
(check "/ by the zero octonion is not a number, as for a quaternion"
       (list (nan? (octonion-ref (/ x zero) 0)) (nan? (real-part (/ (make-quaternion 1 2 3 4) (make-quaternion 0 0 0 0)))))
       '(#t #t))
(check "the sign of a zero part survives / by a real"
       (let ((r (/ (make-octonion -0.0 0.0 0.0 0.0 0.0 0.0 0.0 0.0) 2))) (eqv? (/ 1.0 (octonion-ref r 0)) -inf.0)) #t)

;; the functions of an octonion
(check "exp of zero" (near? (exp zero) one) #t)
(check "exp of a real octonion" (< (abs (- (octonion-ref (exp (make-octonion 1 0 0 0 0 0 0 0)) 0) (exp 1))) 1e-12) #t)
(check "log (exp small) = small" (near? (log (exp small)) small) #t)
(check "exp (log small) = small" (near? (exp (log small)) small) #t)
(check "sqrt x squared is x" (near? (* (sqrt x) (sqrt x)) x) #t)
(check "sqrt of a negative real octonion"
       (near? (sqrt (make-octonion -4 0 0 0 0 0 0 0)) (make-octonion 0 2 0 0 0 0 0 0)) #t)
(check "sin^2 + cos^2 = 1" (near? (+ (* (sin small) (sin small)) (* (cos small) (cos small))) one) #t)
(check "tan = sin / cos" (near? (tan small) (/ (sin small) (cos small))) #t)
(check "sinh^2 - cosh^2 = -1"
       (near? (- (* (sinh small) (sinh small)) (* (cosh small) (cosh small))) (make-octonion -1 0 0 0 0 0 0 0)) #t)
(check "asin (sin small) = small" (near? (asin (sin small)) small) #t)
(check "acos (cos small) = small" (near? (acos (cos small)) small) #t)
(check "atan (tan small) = small" (near? (atan (tan small)) small) #t)
(check "atanh (tanh small) = small" (near? (atanh (tanh small)) small) #t)
(check "the vector part keeps its direction"
       (let* ((r (exp small)) (k (/ (octonion-ref r 1) (octonion-ref small 1))))
         (and (< (abs (- (octonion-ref r 2) (* k (octonion-ref small 2)))) 1e-12)
              (< (abs (- (octonion-ref r 7) (* k (octonion-ref small 7)))) 1e-12)))
       #t)

;; expt
(check "expt x 2 is x * x" (near? (expt x 2) (* x x)) #t)
(check "expt x 0.5 is sqrt" (near? (expt x 0.5) (sqrt x)) #t)
(check "expt x 2.0 is x * x" (near? (expt x 2.0) (* x x)) #t)
(check "expt x 1/2" (near? (expt x 1/2) (sqrt x)) #t)
(check "expt small -1 is the inverse" (near? (expt small -1) (/ 1 small)) #t)

;; the quaternion results are unchanged
(check "quaternion conjugate" (= (conjugate (make-quaternion 1 2 3 4)) (make-quaternion 1 -2 -3 -4)) #t)
(check "quaternion /" (= (/ (make-quaternion 2 4 6 8) 2) (make-quaternion 1 2 3 4)) #t)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
