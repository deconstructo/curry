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
(check "cos(+inf i): real part" (real-part (cos (make-rectangular 0.0 +inf.0))) +inf.0)
(check "cos(+inf i): imaginary part 0" (imag-part (cos (make-rectangular 0.0 +inf.0))) 0.0)
(check "cos(3 + 5e-324i): imaginary part +0" (eqv? (imag-part (cos (make-rectangular 3.0 5e-324))) 0.0) #t)
(check "sin(-0 + nan i): real part -0" (eqv? (real-part (sin (make-rectangular -0.0 +nan.0))) -0.0) #t)
(check "sinh(0 + nan i): real part 0" (real-part (sinh (make-rectangular 0.0 +nan.0))) 0.0)
(check "cosh(0 + nan i): imaginary part 0" (imag-part (cosh (make-rectangular 0.0 +nan.0))) 0.0)
(check "sin(nan + 0i): imaginary part 0" (imag-part (sin (make-rectangular +nan.0 0.0))) 0.0)
(check "tanh(inf + nan i): imaginary part +0" (eqv? (imag-part (tanh (make-rectangular +inf.0 (- +nan.0)))) 0.0) #t)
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

;; #896: quaternion sin, cos, tan, sinh, cosh and tanh go through the complex
;; function of a + |v| i, as asin, acos, atan and acosh do: they squared the
;; vector part, and tan was sin / cos.
(define (q-parts q) (list (quaternion-w q) (quaternion-x q) (quaternion-y q) (quaternion-z q)))
(define (no-nan? q) (not (memv #t (map nan? (q-parts q)))))
(let ((r (tan (make-quaternion 0.0 800.0 0 0))))
  (check "#896: tan(800 i) has no NaN" (no-nan? r) #t)
  (check "#896: tan(800 i), vector" (quaternion-x r) 1.0))
(let ((r (tan (make-quaternion 1.0 10.0 0 0))) (c (tan (make-rectangular 1.0 10.0))))
  (check-rel "#896: tan(1 + 10 i), scalar, as the complex one" (quaternion-w r) (real-part c))
  (check-rel "#896: tan(1 + 10 i), vector" (quaternion-x r) (imag-part c)))
(let ((r (sin (make-quaternion 0.0 +inf.0 0 0))))
  (check "#896: sin(inf i), scalar" (quaternion-w r) 0.0)
  (check "#896: sin(inf i), vector" (quaternion-x r) +inf.0))
(check "#896: sin with a vector part of 1e200 has no NaN" (no-nan? (sin (make-quaternion 0.5 0 1e200 0))) #t)
(check "#896: cos with a vector part of 1e200 has no NaN" (no-nan? (cos (make-quaternion 0.5 0 0 1e200))) #t)
(check "#896: tanh with a vector part of 1e200 has no NaN" (no-nan? (tanh (make-quaternion 0.5 1e200 0 0))) #t)
(let ((r (tanh (make-quaternion 800.0 1.0 0 0))))
  (check "#896: tanh(800 + i), scalar" (quaternion-w r) 1.0))
;; ordinary values are unchanged, and the direction of the vector part is kept
(let ((r (sin (make-quaternion 1.0 2.0 3.0 4.0))) (n (sqrt 29)))
  (let ((c (sin (make-rectangular 1.0 n))))
    (check-rel "#896: sin(1+2i+3j+4k), scalar" (quaternion-w r) (real-part c))
    (check-rel "#896: sin(1+2i+3j+4k), j" (quaternion-y r) (* 3 (/ (imag-part c) n)))))
(let* ((q (make-quaternion 0.3 0.1 -0.2 0.4)) (t (tan q)) (sc (/ (sin q) (cos q))))
  (check "#896: tan is sin / cos for small parts"
         (< (magnitude (- (quaternion-w t) (quaternion-w sc))) 1e-15) #t))

;; #895: complex atan and asinh of large parts. The formulas through ln
;; overflowed (NaN), and atan of an exact zero real part took the cut's
;; other side: R7RS defines atan z = (ln(1+iz) - ln(1-iz)) / 2i, which
;; gives sign(y) pi/2 for an exact 0+yi, |y| > 1, and with signed zeros the
;; side of the zero's sign, as C99 does.
(define pi/2 (/ 3.141592653589793 2))
(define (sgn x) (if (eqv? x -0.0) -1 (if (eqv? x 0.0) 1 (if (< x 0) -1 1))))
(check-rel "#895: (atan 0+2i), real" (real-part (atan (make-rectangular 0 2))) pi/2)
(check-rel "#895: (atan 0-2i), real" (real-part (atan (make-rectangular 0 -2))) (- pi/2))
(check-rel "#895: (atan 0+2i), imaginary" (imag-part (atan (make-rectangular 0 2))) 0.5493061443340549)
(check-rel "#895: (atan 0+10^400 i), real" (real-part (atan (make-rectangular 0 (expt 10 400)))) pi/2)
(check-rel "#895: (atan 0-10^400 i), real" (real-part (atan (make-rectangular 0 (- (expt 10 400))))) (- pi/2))
(check-rel "#895: (atan 0+2.0i), real" (real-part (atan (make-rectangular 0 2.0))) pi/2)
(check-rel "#895: (atan 0-2.0i), real" (real-part (atan (make-rectangular 0 -2.0))) (- pi/2))
(check-rel "#895: (atan 0.0+2.0i) follows +0.0" (real-part (atan (make-rectangular 0.0 2.0))) pi/2)
(check-rel "#895: (atan -0.0+2.0i) follows -0.0" (real-part (atan (make-rectangular -0.0 2.0))) (- pi/2))
(check-rel "#895: (atan 0.0-2.0i) follows +0.0" (real-part (atan (make-rectangular 0.0 -2.0))) pi/2)
(check-rel "#895: (atan 0+1e160i)" (real-part (atan (make-rectangular 0 1e160))) pi/2)
(check-rel "#895: (atan 0.0+1e160i)" (real-part (atan (make-rectangular 0.0 1e160))) pi/2)
(check-rel "#895: (atan 0+inf.0i)" (real-part (atan (make-rectangular 0 +inf.0))) pi/2)
(let ((r (atan (make-rectangular 1e200 1e200))))
  (check-rel "#895: (atan 1e200+1e200i), real" (real-part r) pi/2)
  (check-rel "#895: (atan 1e200+1e200i), imaginary" (imag-part r) 5e-201))
(check "#895: (atan 10^400 - 1i): the imaginary zero has the sign of y"
       (sgn (imag-part (atan (make-rectangular (expt 10 400) -1)))) -1)
;; review: a signed zero real part with a part beyond a double keeps its side
(define B (expt 10 400))
(check-rel "#895: (atan -0.0+10^400 i) follows -0.0" (real-part (atan (make-rectangular -0.0 B))) (- pi/2))
(check-rel "#895: (atan -0.0-10^400 i)" (real-part (atan (make-rectangular -0.0 (- B)))) (- pi/2))
(check-rel "#895: (atan 0.0-10^400 i) follows +0.0" (real-part (atan (make-rectangular 0.0 (- B)))) pi/2)
(check-rel "#895: (asinh -0.0+10^400 i)" (real-part (asinh (make-rectangular -0.0 B))) -921.7271843781781)
(check-rel "#895: (asinh 0.0-10^400 i)" (real-part (asinh (make-rectangular 0.0 (- B)))) 921.7271843781781)
(check-rel "#895: (asinh 0.0-10^400 i), imaginary" (imag-part (asinh (make-rectangular 0.0 (- B)))) (- pi/2))
(check "#895: (atan 10^400-0.0i): a -0.0 imaginary part keeps its sign"
       (sgn (imag-part (atan (make-rectangular B -0.0)))) -1)
(check "#895: (asinh 10^400-0.0i)" (sgn (imag-part (asinh (make-rectangular B -0.0)))) -1)
(check "#895: (asinh -10^400+0.0i)" (sgn (imag-part (asinh (make-rectangular (- B) 0.0)))) 1)
(check "#895: exact +i is still an error"
       (guard (e (#t (error-object-code e))) (atan (make-rectangular 0 1))) 'division-by-zero)
(check "#895: inexact +i is the pole" (imag-part (atan (make-rectangular 0.0 1.0))) +inf.0)
(let ((r (asinh (make-rectangular 1e160 1))))
  (check-rel "#895: (asinh 1e160+1i), real" (real-part r) 369.10676205960726)
  (check-rel "#895: (asinh 1e160+1i), imaginary" (imag-part r) 1e-160))
(let ((r (asinh (make-rectangular +inf.0 1.0))))
  (check "#895: (asinh +inf.0+1.0i)" (list (real-part r) (imag-part r)) '(+inf.0 0.0)))
(let ((r (asinh (make-rectangular 0 (expt 10 400)))))
  (check-rel "#895: (asinh 0+10^400 i), real" (real-part r) 921.7271843781781)
  (check-rel "#895: (asinh 0+10^400 i), imaginary" (imag-part r) pi/2))
(check-rel "#895: (asinh 0-2i): the cut, exact zero, y < 0" (real-part (asinh (make-rectangular 0 -2))) -1.3169578969248166)
(check "#895: (asinh 0+1/2i) has a zero real part" (real-part (asinh (make-rectangular 0 1/2))) 0.0)
(let ((q (atan (make-quaternion 0 1e200 0 0))))
  (check-rel "#895: quaternion atan of a large vector part" (quaternion-w q) pi/2))
(check "#895: quaternion asinh of a large part has no NaN"
       (no-nan? (asinh (make-quaternion 1e160 1 0 0))) #t)
(check-rel "#895: ordinary values: (atan 1+2i)" (real-part (atan (make-rectangular 1 2))) 1.3389725222944935)
(check-rel "#895: ordinary values: (asinh 1+2i)" (imag-part (asinh (make-rectangular 1 2))) 1.0634400235777521)

;; #1030: log of an exact number beyond a double gave an infinity: it is
;; e ln 2 + ln|m| from x = m 2^e. Complex numbers with such a part too.
(define L400 (* 400 (log 10)))
(check-rel "#1030: (log 10^400)" (log (expt 10 400)) L400)
(check-rel "#1030: (log 10^-400)" (log (/ 1 (expt 10 400))) (- L400))
(check-rel "#1030: (log 3/10^400)" (log (/ 3 (expt 10 400))) (- (log 3) L400))
(check-rel "#1030: (log 10^400 10)" (log (expt 10 400) 10) 400.0)
(let ((r (log (- (expt 10 400)))))
  (check-rel "#1030: (log -10^400), real" (real-part r) L400)
  (check-rel "#1030: (log -10^400), imaginary" (imag-part r) 3.141592653589793))
(let ((r (log (make-rectangular (expt 10 400) (expt 10 400)))))
  (check-rel "#1030: (log 10^400+10^400i), real" (real-part r) (+ L400 (/ (log 2) 2)))
  (check-rel "#1030: (log 10^400+10^400i), imaginary" (imag-part r) (/ 3.141592653589793 4)))
(let ((r (log (make-rectangular (/ 1 (expt 10 400)) (/ 1 (expt 10 400))))))
  (check-rel "#1030: (log tiny+tiny i), real" (real-part r) (- (/ (log 2) 2) L400)))
(check-rel "#1030: (log -10^400-0.0i) is on the lower side"
           (imag-part (log (make-rectangular (- (expt 10 400)) -0.0))) -3.141592653589793)
(check "#1030: ordinary exact logs are unchanged" (list (log 1) (log 100)) (list 0.0 (log 100.0)))
;; magnitude and angle: hypot, not the squares; exact parts beyond a double scaled
(check-rel "#1030: (magnitude 1e200+1e200i)" (magnitude (make-rectangular 1e200 1e200)) 1.414213562373095e200)
(check-rel "#1030: magnitude of 10^300+10^300i"
           (magnitude (make-rectangular (expt 10 300) (expt 10 300))) 1.4142135623730952e300)
(check-rel "#1030: quaternion-norm of large parts" (quaternion-norm (make-quaternion 1e200 1e200 0 0)) 1.414213562373095e200)
(check-rel "#1030: (angle 10^400+inf.0i)" (angle (make-rectangular (expt 10 400) +inf.0)) (/ 3.141592653589793 2))
(check-rel "#1030: (angle -10^400+10^-400 i)" (angle (make-rectangular (- (expt 10 400)) (/ 1 (expt 10 400))))
           3.141592653589793)
(check "#1030: magnitude of tiny exact parts"
       (magnitude (make-rectangular (/ 1 (expt 10 400)) (/ 1 (expt 10 400)))) 0.0)
(check-rel "#1030: log of a huge part and an infinite one, angle"
           (imag-part (log (make-rectangular (expt 10 400) +inf.0))) (/ 3.141592653589793 2))
(check "#1030: log of an infinite part and a huge one, angle"
       (imag-part (log (make-rectangular +inf.0 (expt 10 400)))) 0.0)
;; exact parts that round onto the pole of atan go through the exact formula
(let ((r (atan (make-rectangular 0 (/ (+ (expt 10 400) 1) (expt 10 400))))))
  (check-rel "#1030: atan near the pole, real" (real-part r) (/ 3.141592653589793 2))
  (check-rel "#1030: atan near the pole, imaginary" (imag-part r) (/ (+ L400 (log 2)) 2)))
(check "#1030: atan inside the pole, exact zero real part is +0.0"
       (real-part (atan (make-rectangular 0 (/ (- (expt 10 400) 1) (expt 10 400))))) 0.0)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1) (exit 0))
