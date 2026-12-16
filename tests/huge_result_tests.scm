;;; Results too large to hold raise a catchable error instead of letting GMP or
;;; MPFR kill the process (#746). The limit is 2^31 bits.

(import (scheme base) (scheme write) (scheme process-context))

(define pass 0)
(define fail 0)
(define (check name got want)
  (if (equal? got want)
      (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display name)
             (display " got ") (write got)
             (display " want ") (write want) (newline))))
(define (ends-with? s end)
  (let ((n (string-length s)) (m (string-length end)))
    (and (>= n m) (string=? (substring s (- n m) n) end))))
;; the message without the condition's heading, or the whole of another one
(define (message thunk want)
  (guard (e (#t (let ((m (if (error-object? e) (error-object-message e) "raised")))
                  (if (ends-with? m want) want m))))
    (thunk)
    "no error"))
(define-syntax refused
  (syntax-rules ()
    ((_ name expr want) (check name (message (lambda () expr) want) want))))

(define big (expt 2 64))

(refused "expt" (expt 4294967296 4294967296) "expt: result too large")
(refused "expt bignum" (expt big 100000000) "expt: result too large")
(refused "expt ratio" (expt 1/3 10000000000) "expt: result too large")
(refused "expt negative" (expt 2 -10000000000) "expt: result too large")
(refused "shift" (arithmetic-shift 1 100000000000) "arithmetic-shift: result too large")
(refused "shift int" (arithmetic-shift big 2147483647) "arithmetic-shift: result too large")

;; one 1100000000-bit number (140 MB), shared: the product with itself is past the limit
(define half (arithmetic-shift 1 1100000000))
(refused "multiply" (* half half) "*: result too large")
(refused "lcm" (lcm half half) "lcm: result too large")
(define ratio (/ 1 half))
(refused "ratio multiply" (* ratio ratio) "*: result too large")
(refused "ratio add" (+ ratio ratio) "+: result too large")
(refused "ratio subtract" (- ratio ratio) "-: result too large")
(refused "ratio divide" (/ ratio half) "/: result too large")
(set! half 0)
(set! ratio 0)

(refused "fibonacci" (fibonacci 100000000000) "fibonacci: result too large")
(refused "lucas" (lucas 100000000000) "lucas: result too large")
(refused "binomial" (binomial 100000000000 50000000000) "binomial: result too large")
(refused "binomial negative" (binomial -100000000000 50000000000) "binomial: result too large")
(refused "binomial bignum" (binomial (expt 10 400) 100000000) "binomial: result too large")
(refused "binomial past a double" (binomial (expt 2 100000) 1000000) "binomial: result too large")
(refused "binomial negative past a double"
         (binomial (- (expt 2 100000)) 1000000) "binomial: result too large")
(check "binomial small k, n past a double"
       (= (binomial (- (expt 2 3000)) 2) (/ (* (expt 2 3000) (+ (expt 2 3000) 1)) 2)) #t)
(refused "catalan" (catalan 100000000000) "catalan: result too large")
(refused "multinomial" (multinomial 100000000000 '(100000000000)) "multinomial: result too large")
(refused "multinomial negative" (multinomial -1 -1) "multinomial: negative n")
(refused "multinomial past n" (multinomial 5 '(100000000000)) "multinomial: ks must sum to n")
(refused "stirling1" (stirling1 100000000000 2) "stirling1: result too large")
(refused "stirling2" (stirling2 100000000000 2) "stirling2: result too large")
(refused "bell" (bell 100000000000) "bell: result too large")
(refused "partition-count" (partition-count 100000000000) "partition-count: result too large")

(refused "mpfr constant" (mpfr-apery 4294967296) "mpfr: precision out of range")
(refused "mpfr-set-precision negative" (mpfr-set-precision (mpfr 1) -5) "mpfr: precision out of range")
(refused "mpfr-set-precision huge" (mpfr-set-precision (mpfr 1) 4294967296000) "mpfr: precision out of range")
(refused "with-precision" (with-precision 4294967296 (lambda () (mpfr 1)))
         "call-with-precision: precision out of range")

(refused "gamma" (gamma 1000000000) "gamma: result too large")
(refused "gamma half" (gamma 2000000001/2) "gamma: result too large")
(check "gamma small" (gamma 5) 24)

;; mpz_powm divided by zero for a negative exponent without an inverse
(refused "mod-expt not invertible" (mod-expt 2 -1 4) "mod-expt: base is not invertible")
(check "mod-expt inverse" (mod-expt 3 -1 7) 5)
(check "mod-expt modulo 1" (mod-expt 2 -1 1) 0)

(define least (- (expt 2 61)))
(refused "expt least exponent" (expt 2 least) "expt: result too large")
(check "1^least" (expt 1 least) 1)
(check "(-1)^least" (expt -1 least) 1)
(check "2.0^least" (expt 2.0 least) 0.)
(check "0^least raises" (guard (e (#t 'raised)) (expt 0 least)) 'raised)
(check "mod-expt negative modulus" (mod-expt 3 -1 -7) 5)

;; small results from large arguments still work
(check "1^n" (expt 1 100000000000) 1)
(check "(-1)^n" (expt -1 100000000001) -1)
(check "0^n" (expt 0 100000000000) 0)
(check "shift zero" (arithmetic-shift 0 100000000) 0)
(check "shift right" (arithmetic-shift 5 -100000000000) 0)
(check "binomial k near n" (binomial 100000000000 99999999999) 100000000000)
(check "binomial k past n" (binomial 5 100000000000) 0)
(check "binomial k=1" (binomial big 1) big)
;; and ordinary large ones
(check "expt" (exact-integer? (expt 2 1000000)) #t)
(check "multiply" (= (* (expt 2 100000) (expt 2 100000)) (expt 2 200000)) #t)
(check "fibonacci" (> (fibonacci 100000) 0) #t)
(check "multinomial" (multinomial 4 '(2 1 1)) 12)
(check "bell" (bell 10) 115975)
(check "stirling2" (stirling2 10 3) 9330)
(check "partition-count" (partition-count 100) 190569292)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
