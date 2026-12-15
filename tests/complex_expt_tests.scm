;;; expt with a complex base or a complex exponent is exp(e log b), the principal value (#706).

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))
(define (near? a b)
  (let ((d (magnitude (- a b)))) (< d (* 1e-12 (max 1 (magnitude b))))))
(define (check-near label got expected) (check label (near? got expected) #t))
(define (raises? thunk) (guard (e (#t #t)) (thunk) #f))

;; the values of the issue (its (expt 2i 1/3) value is that of (expt +i 1/3))
(check-near "(expt +i 1/3)" (expt +i 1/3) 0.8660254037844386+0.5i)
(check-near "(expt 2i 1/3)" (expt 2i 1/3) (* (expt 2 1/3) 0.8660254037844386+0.5i))
(check-near "(expt 1+i 0.5)" (expt 1+i 0.5) 1.09868411346781+0.45508986056222733i)
(check-near "(expt 2 +i)" (expt 2 +i) 0.7692389013639721+0.6389612763136348i)
(check "fixnum exponent unchanged" (expt 1+i 2) +2i)
(check "negative fixnum exponent unchanged" (expt 1+i -2) -1/2i)

;; complex exponent
(check-near "(expt 1+i 1+i)" (expt 1+i 1+i) 0.2739572538301211+0.5837007587586147i)
(check-near "(expt +i +i) is exp(-pi/2)" (expt +i +i) 0.20787957635076193)
(check-near "(expt -1 +i) is exp(-pi)" (expt -1 +i) 0.04321391826377226)
(check-near "(expt 2.5 2+i)" (expt 2.5 2+i) 3.804794262320625+4.95843126617805i)
(check-near "a real base to a complex exponent with a zero imaginary part" (expt 2 1+0.0i) 2.0)

;; special exponents
(check "1/2 is the square root, exactly" (expt 3+4i 1/2) (sqrt 3+4i))
(check-near "(expt 1+i 2.0) has no rounding noise" (expt 1+i 2.0) 0.0+2.0i)
(check "an integer flonum exponent keeps the exact parts" (real-part (expt 1+i 2.0)) 0.0)
(check-near "(expt 1+i -3.0)" (expt 1+i -3.0) -0.25-0.25i)
(check-near "a zero flonum exponent" (expt 1+i 0.0) 1.0)

;; a zero base
(check "0^(1+i) is 0" (expt 0 1+i) 0)
(check "0.0^(1+i) is 0.0" (expt 0.0 1+i) 0.0)
(check "exact 0 to a power with real part <= 0 is refused" (raises? (lambda () (expt 0 +i))) #t)
(check "0.0 to a power with real part < 0 is nan" (nan? (real-part (expt 0.0 -1+i))) #t)

;; zero exponent, and exponents a + 0.0i
(check "0.0+0.0i ^ 0.0 is 1.0" (expt 0.0+0.0i 0.0) 1.0)
(check "0 ^ (0+0.0i) is 1.0" (expt 0 0+0.0i) 1.0)
(check-near "(expt 1+i 2+0.0i) is the real exponent" (expt 1+i 2+0.0i) 0.0+2.0i)
(check "its real part is exactly 0.0" (real-part (expt 1+i 2+0.0i)) 0.0)
(check "(expt 1+i 1+0.0i)" (expt 1+i 1+0.0i) 1.0+1.0i)
(check-near "(expt 1e300+1e300i 1/2) does not overflow" (expt 1e300+1e300i 1/2) 1.0986841134678098e150+4.550898605622261e149i)

;; parts above 1e154 do not overflow in the log (hypot)
(check-near "log of 1e200+1e200i" (log 1.0e200+1.0e200i) 460.8635921890891+0.7853981633974483i)
(check-near "(expt 1e200+1e200i 0.5)" (expt 1.0e200+1.0e200i 0.5) 1.098684113467807e+100+4.550898605622261e+99i)

;; the solver takes the root with expt
(symbolic x)
(check-near "x^3 = 2i has the principal cube root"
            (equation-rhs (car (isolate (equation (expt x 3) (make-rectangular 0 2)) x)))
            (expt 2i 1/3))

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1) (exit 0))
