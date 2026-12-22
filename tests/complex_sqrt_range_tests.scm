;;; sqrt of a complex number or quaternion with parts far from 1, and exp of an infinite real
;;; part with a zero imaginary part (#702, #707). sqrt and log of quaternions and octonions
;;; whose parts are finite but whose norm is over DBL_MAX or whose squares overflow or
;;; underflow (#755). Octonion functions of an infinite part, and complex sin, cos, tan,
;;; sinh, cosh and tanh of a large or infinite part (#877).

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))
(define (rel-close? got want) (< (abs (- got want)) (* 1e-13 (abs want))))
(define (check-rel label got want) (check label (rel-close? got want) #t))

;; large parts: the modulus no longer overflows
(let ((r (sqrt (make-rectangular 1e300 1.7e300))))
  (check-rel "sqrt(1e300 + 1.7e300 i), real" (real-part r) 1.2190792206275199e150)
  (check-rel "sqrt(1e300 + 1.7e300 i), imaginary" (imag-part r) 6.9724755013252e149))
(let ((r (sqrt (make-rectangular -1e300 1e300))))
  (check "its square has the right argument" (> (imag-part r) (real-part r)) #t)
  (check "finite" (< (real-part r) +inf.0) #t))

;; small parts: the modulus no longer underflows
(let ((r (sqrt (make-rectangular 1e-170 1e-170))))
  (check-rel "sqrt(1e-170 + 1e-170 i), real" (real-part r) 1.09868411346781e-85)
  (check-rel "sqrt(1e-170 + 1e-170 i), imaginary" (imag-part r) 4.550898605622273e-86))
(let ((r (sqrt (make-rectangular 1e-300 -1e-300))))
  (check "tiny parts keep the sign" (< (imag-part r) 0) #t)
  (check "tiny parts are not 0" (> (real-part r) 0) #t))

;; near the negative real axis the real part is tiny and exact, not a cosine rounding error
(let ((r (sqrt (make-rectangular -1.0 3e-200))))
  (check-rel "real part near the cut" (real-part r) 1.5e-200)
  (check "imaginary part near the cut" (imag-part r) 1.0))
(let ((r (sqrt (make-rectangular -1.0 -3e-200))))
  (check-rel "lower side real part" (real-part r) 1.5e-200)
  (check "lower side imaginary part" (imag-part r) -1.0))

;; further from 1 on both sides of the cut, and the largest and smallest doubles (#743)
(let ((r (sqrt (make-rectangular -4.0 1e-300))))
  (check-rel "near the cut at -4, real" (real-part r) 2.5e-301)
  (check "near the cut at -4, imaginary" (imag-part r) 2.0))
(let ((r (sqrt (make-rectangular -1e308 1e308))))
  (check-rel "near overflow, real" (real-part r) 4.550898605622274e153)
  (check-rel "near overflow, imaginary" (imag-part r) 1.0986841134678099e154))
(let ((r (sqrt (make-rectangular 0.0 1e-320))))
  (check "subnormal imaginary: equal parts" (= (real-part r) (imag-part r)) #t)
  (check "subnormal imaginary: not 0" (> (real-part r) 0) #t))

;; ordinary values are unchanged
(check "sqrt 3+4i" (sqrt 3+4i) 2.0+1.0i)
(check "sqrt -4.0+0.0i" (sqrt -4.0+0.0i) 0.0+2.0i)
(check "sqrt -4.0-0.0i keeps the side" (sqrt -4.0-0.0i) 0.0-2.0i)
(check-rel "sqrt +i" (real-part (sqrt +i)) 0.7071067811865476)
(check "sqrt 0.0+0.0i" (sqrt 0.0+0.0i) 0.0+0.0i)
(check "sqrt of a complex with an infinite part" (sqrt (make-rectangular +inf.0 1.0)) +inf.0+0.0i)
(check "sqrt of a complex with -inf" (sqrt (make-rectangular -inf.0 1.0)) 0.0+inf.0i)
(check "NaN part" (nan? (real-part (sqrt (make-rectangular +nan.0 1.0)))) #t)
(check "expt 1/2 uses it" (expt 1e300+1e300i 1/2) (sqrt 1e300+1e300i))

;; quaternion
(let ((r (sqrt (make-quaternion 1e-170 1e-170 0 0))))
  (check-rel "quaternion, small, scalar" (quaternion-w r) 1.09868411346781e-85)
  (check-rel "quaternion, small, vector" (quaternion-x r) 4.550898605622273e-86)
  (check "quaternion, small, no NaN" (nan? (quaternion-x r)) #f))
(let ((r (sqrt (make-quaternion 1e300 1e300 1e300 1e300))))
  (check-rel "quaternion, large, scalar" (quaternion-w r) 1.2247448713915891e150)
  (check "quaternion, large, finite" (< (quaternion-x r) +inf.0) #t))
(check "quaternion 4" (sqrt (make-quaternion 4 0 0 0)) (make-quaternion 2 0 0 0))
(check "quaternion -4" (sqrt (make-quaternion -4 0 0 0)) (make-quaternion 0 2 0 0))
(let* ((q (make-quaternion 1 2 3 4)) (r (sqrt q)) (rr (* r r)))
  (check "squares back" (< (magnitude (- rr q)) 1e-12) #t))

;; a subnormal vector part: the direction is kept, with no inf or NaN
(let ((r (sqrt (make-quaternion -4 1e-310 0 0))))
  (check "subnormal vector: scalar is 1e-310 / 4" (< (quaternion-w r) 1e-300) #t)
  (check-rel "subnormal vector: vector" (quaternion-x r) 2.0)
  (check "subnormal vector: no NaN" (nan? (quaternion-y r)) #f))
(let ((r (log (make-quaternion -4.0 1e-310 0 0))))
  (check "log, subnormal vector" (nan? (quaternion-y r)) #f)
  (check-rel "log, subnormal vector: scalar" (quaternion-w r) 1.3862943611198906))
(let ((r (sqrt (make-quaternion 1 +inf.0 0 0))))
  (check "an infinite vector part: no NaN" (nan? (quaternion-y r)) #f)
  (check "an infinite vector part: scalar" (quaternion-w r) +inf.0))

;; exp of an infinite real part and a zero imaginary part
(check "exp +inf+0i" (exp (make-rectangular +inf.0 0.0)) +inf.0+0.0i)
(check "exp +inf-0i" (exp (make-rectangular +inf.0 -0.0)) +inf.0-0.0i)
(check "exp of a quaternion +inf" (exp (make-quaternion +inf.0 0 0 0)) (make-quaternion +inf.0 0 0 0))
(check "an octonion to a negative power of zero has no NaN"
       (let ((o (expt (make-octonion 0. 0. 0. 0. 0. 0. 0. 0.) -1.5)))
         (let loop ((i 0)) (cond ((= i 8) #t) ((nan? (octonion-ref o i)) #f) (else (loop (+ i 1))))))
       #t)
(check "exp(-inf + 1i) is 0" (real-part (exp (make-rectangular -inf.0 1.0))) 0.0)

;; #755: the norm of the vector part is over DBL_MAX; every part of the root is near 1e154
(let ((r (sqrt (make-quaternion 0.0 1.5e308 1.5e308 0.0))))
  (check-rel "quaternion, norm over DBL_MAX, scalar" (quaternion-w r) 1.029883571953558878e154)
  (check-rel "quaternion, norm over DBL_MAX, i" (quaternion-x r) 7.282376575609851304e153)
  (check-rel "quaternion, norm over DBL_MAX, j" (quaternion-y r) 7.282376575609851304e153))
(let ((r (sqrt (make-octonion 0.0 1.5e308 1.5e308 0.0 0.0 0.0 0.0 0.0))))
  (check-rel "octonion, norm over DBL_MAX, e0" (octonion-ref r 0) 1.029883571953558878e154)
  (check-rel "octonion, norm over DBL_MAX, e1" (octonion-ref r 1) 7.282376575609851304e153)
  (check-rel "octonion, norm over DBL_MAX, e2" (octonion-ref r 2) 7.282376575609851304e153))
;; log: the quaternion norm was sqrt(a*a + ...), whose squares overflow above 1e154
;; (the angle came out as pi/2) and underflow below 1e-154 (log was -inf)
(let ((r (log (make-quaternion 1e200 1e200 0.0 0.0))))
  (check-rel "log quaternion 1e200, scalar" (quaternion-w r) 460.8635921890891095)
  (check-rel "log quaternion 1e200, angle pi/4" (quaternion-x r) 0.7853981633974483096))
(let ((r (log (make-quaternion 1e-200 1e-200 0.0 0.0))))
  (check-rel "log quaternion 1e-200, scalar" (quaternion-w r) -460.1704450085291641)
  (check-rel "log quaternion 1e-200, angle pi/4" (quaternion-x r) 0.7853981633974483096))
(let ((r (log (make-quaternion 0.0 1.5e308 1.5e308 0.0))))
  (check-rel "log quaternion, norm over DBL_MAX, scalar" (quaternion-w r) 709.9482473405542077)
  (check-rel "log quaternion, norm over DBL_MAX, i" (quaternion-x r) 1.110720734539591518))
(let ((r (log (make-octonion 0.0 1.5e308 1.5e308 0.0 0.0 0.0 0.0 0.0))))
  (check-rel "log octonion, norm over DBL_MAX, e0" (octonion-ref r 0) 709.9482473405542077)
  (check-rel "log octonion, norm over DBL_MAX, e1" (octonion-ref r 1) 1.110720734539591518))
;; #877: an infinite part of an octonion gave the direction inf / inf, so NaN
(let ((r (log (make-octonion 1.0 +inf.0 0 0 0 0 0 0))))
  (check "log octonion, infinite e1: e0" (octonion-ref r 0) +inf.0)
  (check-rel "log octonion, infinite e1: e1 is pi/2" (octonion-ref r 1) 1.5707963267948966)
  (check "log octonion, infinite e1: e2" (octonion-ref r 2) 0.0))
(let ((r (log (make-octonion 1.0 +inf.0 -inf.0 0 0 0 0 0))))
  (check-rel "log octonion, two infinite parts: e1" (octonion-ref r 1) 1.1107207345395915)
  (check-rel "log octonion, two infinite parts: e2" (octonion-ref r 2) -1.1107207345395915))
(let ((r (sqrt (make-octonion 1.0 +inf.0 0 0 0 0 0 0))))
  (check "sqrt octonion, infinite e1: e1" (octonion-ref r 1) +inf.0))
;; functions of a vector part longer than DBL_MAX: a limit where there is one
(let ((r (sin (make-octonion 0 1.5e308 1.5e308 0 0 0 0 0))))
  (check "sin octonion, length over DBL_MAX: e0 is 0" (octonion-ref r 0) 0.0)
  (check "sin octonion, length over DBL_MAX: e1" (octonion-ref r 1) +inf.0))
(let ((r (tanh (make-octonion 0 1e308 1e308 0 0 0 0 0))))
  (check-rel "tanh octonion, length 1.4e308: e1" (octonion-ref r 1) 0.3243051438488007))
;; complex functions: inf * 0 and inf / inf gave NaN
(check "sin(+inf i): real part 0" (real-part (sin (make-rectangular 0.0 +inf.0))) 0.0)
(check "sin(+inf i): imaginary part" (imag-part (sin (make-rectangular 0.0 +inf.0))) +inf.0)
(check "cos(+inf i)" (real-part (cos (make-rectangular 0.0 +inf.0))) +inf.0)
(check "sinh(+inf + 0i): imaginary part 0" (imag-part (sinh (make-rectangular +inf.0 0.0))) 0.0)
(check "cosh(+inf + 0i): imaginary part 0" (imag-part (cosh (make-rectangular +inf.0 0.0))) 0.0)
(check-rel "tanh(1.4e308 i) is i tan(1.4e308)" (imag-part (tanh (make-rectangular 0.0 1.4e308))) -22.010056007008945)
(check "tanh(800 + 3i): real part" (real-part (tanh (make-rectangular 800.0 3.0))) 1.0)
(check "tanh(800 + 3i): imaginary part -0" (eqv? (imag-part (tanh (make-rectangular 800.0 3.0))) -0.0) #t)
(check "tan(+inf i)" (tan (make-rectangular 0.0 +inf.0)) (make-rectangular 0.0 1.0))
;; tan as -i tanh(iz): sin / cos lost digits to cancellation, and the zero signs
(check-rel "tan(1 + 10i), real part" (real-part (tan (make-rectangular 1.0 10.0))) 3.748403376781957e-09)
(check "tan(-0 + 0.5i): real part -0" (eqv? (real-part (tan (make-rectangular -0.0 0.5))) -0.0) #t)
(check "tan(-3 - 0i): imaginary part -0" (eqv? (imag-part (tan (make-rectangular -3.0 -0.0))) -0.0) #t)
;; the zero signs of the other functions are as before
(check "sin(2 + 0i): imaginary part -0" (eqv? (imag-part (sin (make-rectangular 2.0 0.0))) -0.0) #t)
(check "cos(1 + 0i): imaginary part +0" (eqv? (imag-part (cos (make-rectangular 1.0 0.0))) 0.0) #t)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1) (exit 0))
