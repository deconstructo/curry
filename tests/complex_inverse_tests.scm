;;; asin, acos, acosh and atanh of a complex argument (#700).
;;;
;;; The formulas with the log and square root of a complex number lost
;;; accuracy near the real axis ((acos 2+0.i) had a 4e-16 real part) and gave
;;; the wrong root for acosh with a negative real part ((acosh -2+0.i) had a
;;; negative real part). A nonzero imaginary part now goes to libm's casin,
;;; cacos, cacosh and catanh; a zero imaginary part takes the value of the real
;;; argument (#679), so (atanh 2) and (atanh 2+0.i) agree.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))
(define (close? a b) (< (abs (- a b)) 1e-12))
(define (cclose label got re im)
  (check label (and (not (real? got)) (close? (real-part got) re) (close? (imag-part got) im)) #t))
(define (every pred lst) (or (null? lst) (and (pred (car lst)) (every pred (cdr lst)))))
(define (same? a b) (and (close? (real-part a) (real-part b)) (close? (imag-part a) (imag-part b))))
(define (imag-part-i q) (quaternion-x q))
(define (imag-part-j q) (quaternion-y q))
(define (imag-part-k q) (quaternion-z q))
(define pi 3.141592653589793)
(define pi/2 1.5707963267948966)
(define acosh2 1.3169578969248166)

;; the examples of the issue
(cclose "acosh -2+0.i has a positive real part" (acosh -2+0.i) acosh2 pi)
(check "acos 2+0.i has real part exactly 0.0" (real-part (acos 2+0.i)) 0.0)
(cclose "acos 2+0.i" (acos 2+0.i) 0.0 acosh2)
(check "asin -2+0.i has real part exactly -pi/2" (real-part (asin -2+0.i)) (- pi/2))
(cclose "asin -2+0.i" (asin -2+0.i) (- pi/2) acosh2)
(cclose "atanh 2+0.i" (atanh 2+0.i) 0.5493061443340548 pi/2)

;; a complex argument with a zero imaginary part agrees with the real argument
(check "atanh 2 = atanh 2+0.i" (list (real-part (atanh 2)) (imag-part (atanh 2))) (list (real-part (atanh 2+0.i)) (imag-part (atanh 2+0.i))))
(check "asin 2 = asin 2+0.i" (same? (asin 2) (asin 2+0.i)) #t)
(check "acos -2 = acos -2+0.i" (same? (acos -2) (acos -2+0.i)) #t)
(check "acosh -2 = acosh -2+0.i" (same? (acosh -2) (acosh -2+0.i)) #t)
(check "acosh 0.5 = acosh 0.5+0.i" (same? (acosh 0.5) (acosh 0.5+0.i)) #t)
(check "inside the real domain the result is complex with a zero imaginary part"
       (list (asin 0.5+0.i) (acosh 2+0.i) (atanh 0.5+0.i))
       (list (make-rectangular (asin 0.5) 0.0) (make-rectangular (acosh 2) 0.0) (make-rectangular (atanh 0.5) 0.0)))

;; acosh has a non-negative real part, also next to the cut
(check "acosh next to the cut, negative real part" (>= (real-part (acosh (make-rectangular -2.0 1e-300))) 0.0) #t)
(check "acosh of -3+2i has Re >= 0" (>= (real-part (acosh -3+2i)) 0.0) #t)
(check "acosh of -3-2i has Re >= 0" (>= (real-part (acosh -3-2i)) 0.0) #t)

;; off the axis the functions are inverses of sin, cos, cosh, tanh
(define zs '(1+2i -1+2i 1-2i -1-2i 0.3+0.1i 2.5-0.7i -4+0.5i 0+3i))
(check "sin (asin z) = z" (every (lambda (z) (same? (sin (asin z)) z)) zs) #t)
(check "cos (acos z) = z" (every (lambda (z) (same? (cos (acos z)) z)) zs) #t)
(check "cosh (acosh z) = z" (every (lambda (z) (same? (cosh (acosh z)) z)) zs) #t)
(check "tanh (atanh z) = z" (every (lambda (z) (same? (tanh (atanh z)) z)) zs) #t)
(check "asin z + acos z = pi/2" (every (lambda (z) (same? (+ (asin z) (acos z)) pi/2)) zs) #t)

;; known values
(cclose "asin 1+2i" (asin 1+2i) 0.42707858639247614 1.5285709194809982)
(cclose "acos 1+2i" (acos 1+2i) 1.1437177404024204 -1.5285709194809982)
(cclose "acosh 1+2i" (acosh 1+2i) 1.5285709194809982 1.1437177404024204)
(cclose "atanh 1+2i" (atanh 1+2i) 0.17328679513998632 1.1780972450961724)

;; quaternions go through the complex function and keep the direction of the vector part
(check "asin of a quaternion"
       (let* ((q (make-quaternion 1 2 3 4)) (r (asin q)))
         (and (quaternion? r)
              (close? (/ (imag-part-j r) (imag-part-i r)) 1.5)
              (close? (/ (imag-part-k r) (imag-part-i r)) 2.0)))
       #t)

;; review findings: quaternion acosh, an infinite real part, exactness of the cut
(check "acosh of a quaternion has Re >= 0"
       (let ((r (acosh (make-quaternion -2.0 0 1 0))))
         (and (close? (quaternion-w r) 1.4693517443681852) (close? (quaternion-y r) 2.6342363503726487)
              (close? (quaternion-x r) 0.0) (close? (quaternion-z r) 0.0)))
       #t)
(check "acosh of a negative real quaternion"
       (let ((r (acosh (make-quaternion -2.0 0 0 0)))) (and (close? (quaternion-w r) acosh2) (close? (quaternion-x r) pi)))
       #t)
(check "acosh of a quaternion agrees with the complex acosh"
       (let ((r (acosh (make-quaternion -2.0 0 1 0))) (c (acosh (make-rectangular -2.0 1))))
         (and (close? (quaternion-w r) (real-part c)) (close? (quaternion-y r) (imag-part c))))
       #t)
(check "cosh (acosh q) = q"
       (let* ((q (make-quaternion 2.0 1 2 3)) (r (cosh (acosh q))))
         (and (close? (quaternion-w r) 2.0) (close? (quaternion-x r) 1.0) (close? (quaternion-y r) 2.0) (close? (quaternion-z r) 3.0)))
       #t)
(check "acos +inf.0+0.0i" (list (real-part (acos +inf.0+0.0i)) (imag-part (acos +inf.0+0.0i))) (list 0.0 -inf.0))
(check "asin +inf.0+0.0i" (list (real-part (asin +inf.0+0.0i)) (imag-part (asin +inf.0+0.0i))) (list pi/2 +inf.0))
(check "acosh -inf.0+0.0i" (list (real-part (acosh -inf.0+0.0i)) (imag-part (acosh -inf.0+0.0i))) (list +inf.0 pi))
(check "atanh +inf.0+0.0i" (list (real-part (atanh +inf.0+0.0i)) (imag-part (atanh +inf.0+0.0i))) (list 0.0 pi/2))
(check "the sign of a zero imaginary part is ignored"
       (same? (asin (make-rectangular 2.0 -0.0)) (asin (make-rectangular 2.0 0.0))) #t)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
