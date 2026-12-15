;;; atan with two arguments, at least one complex: -i log((x + i y) / sqrt(x^2 + y^2)), the
;;; angle whose tangent is y/x (#730). Real arguments are unchanged.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))
(define (close? got want eps) (< (magnitude (- got want)) eps))
(define (check-close label got want) (check label (close? got want 1e-12) #t))
(define (raises? thunk) (guard (e (#t #t)) (thunk) #f))
(define pi 3.141592653589793)

;; the issue's examples
(check-close "(atan 1+i 1)" (atan 1+i 1) 1.0172219678978514+0.4023594781085251i)
(check-close "(atan 1 1+i)" (atan 1 1+i) 0.5535743588970453-0.4023594781085249i)
(check-close "(atan +i 2)" (atan +i 2) 0+0.5493061443340547i)
(check-close "(atan 1+i 1+i) is pi/4" (atan 1+i 1+i) (/ pi 4))

;; the defining property: tan of the angle is y/x
(define (tan-check y x)
  (let ((a (atan y x))) (magnitude (- (/ (sin a) (cos a)) (/ y x)))))
(check "tan(atan(1+i, 2)) = (1+i)/2" (< (tan-check 1+i 2) 1e-12) #t)
(check "tan(atan(0.5-2i, -1+0.3i))" (< (tan-check 0.5-2i -1+0.3i) 1e-12) #t)
(check "tan(atan(3+i, 2-i))" (< (tan-check 3+i 2-i) 1e-12) #t)
(check "tan(atan(2, 1+3i))" (< (tan-check 2 1+3i) 1e-12) #t)

;; undefined where x^2 + y^2 = 0 and one is complex and nonzero
(check "(atan 1 +i) is refused" (raises? (lambda () (atan 1 +i))) #t)
(check "(atan +i 1) is refused" (raises? (lambda () (atan +i 1))) #t)
(check "(atan 0 0+0.0i) is the real (0, 0)" (atan 0 0+0.0i) 0.0)

;; large and tiny arguments: the squares neither overflow nor underflow
(check "1e100+0.0i, 1" (atan (make-rectangular 1e100 0.0) 1) (atan 1e100 1))
(check "1e154+0.0i, 1" (atan (make-rectangular 1e154 0.0) 1) (atan 1e154 1))
(check "1e100+1e100i, 1 is finite" (nan? (real-part (atan 1e100+1e100i 1))) #f)
(check-close "1e200+1e200i, 1e200+1e200i is pi/4" (atan 1e200+1e200i 1e200+1e200i) (/ pi 4))
(check "tiny: 1e-200+1e-200i, 1e-200 does not raise" (nan? (real-part (atan 1e-200+1e-200i 1e-200))) #f)
(check-close "tiny: (1e-200+1e-200i, 1e-200+1e-200i) is pi/4" (atan 1e-200+1e-200i 1e-200+1e-200i) (/ pi 4))
(check-close "scale invariant" (atan 3e100+4e100i 2e100) (atan 3+4i 2))

;; no imaginary part on either side: the real angle, and a real result
(check "(atan -1.0+0.0i -1.0) is real" (atan -1.0+0.0i -1.0) -2.356194490192345)
(check "(atan 1.0+0.0i 1.0) is real" (atan 1.0+0.0i 1.0) 0.7853981633974483)
(check "(atan 0.0+0.0i 1) is real" (atan 0.0+0.0i 1) 0.0)
(check "(atan -0.0 -1.0+0.0i) keeps the sign of zero" (atan -0.0 -1.0+0.0i) (atan -0.0 -1.0))
(check "(atan -0.0+0.0i -1.0) keeps the sign of zero" (atan -0.0+0.0i -1.0) (atan -0.0 -1.0))

;; real arguments are unchanged
(check "(atan 1 1)" (atan 1 1) 0.7853981633974483)
(check "(atan 2 -3)" (atan 2 -3) 2.5535900500422257)
(check "(atan -1 -1)" (atan -1 -1) -2.356194490192345)
(check "(atan 0 -1)" (atan 0 -1) pi)
(check "(atan 1 0)" (atan 1 0) 1.5707963267948966)
(check "(atan 0 0)" (atan 0 0) 0.0)
(check "a complex number with a zero imaginary part is real" (atan 1+0i 1) 0.7853981633974483)

;; symbolic: substituting a complex value into an atan2 node reaches the same code
(symbolic x)
(check-close "substitute x = i" (substitute (atan x 2) x +i) 0+0.5493061443340547i)
(check-close "substitute x = 1+i" (substitute (atan x 1) x 1+i) 1.0172219678978514+0.4023594781085251i)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1) (exit 0))
