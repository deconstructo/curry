;;; A flonum power of a surreal has an exact omega-exponent (0.3 is 3/10), so exponents add up
;;; and a quotient of single terms is exact (#729).

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

;; the exponents are exact
(check "epsilon^0.3 has exponent -3/10" (car (car (surreal-terms (expt epsilon 0.3)))) -3/10)
(check "epsilon^-0.7 has exponent 7/10" (car (car (surreal-terms (expt epsilon -0.7)))) 7/10)
(check "omega^2.0 has exponent 2" (car (car (surreal-terms (expt omega 2.0)))) 2)
(check "omega^0.5 has exponent 1/2" (car (car (surreal-terms (expt omega 0.5)))) 1/2)
(check "omega^1.5 has exponent 3/2" (car (car (surreal-terms (expt omega 1.5)))) 3/2)
(check "the coefficient stays inexact" (cdr (car (surreal-terms (expt epsilon 0.3)))) 1.0)

;; the quotient of the issue
(check "epsilon^0.3 / epsilon^-0.7 is one term" (length (surreal-terms (/ (expt epsilon 0.3) (expt epsilon -0.7)))) 1)
(check "its exponent is -1" (car (car (surreal-terms (/ (expt epsilon 0.3) (expt epsilon -0.7))))) -1)
(check "auto-diff of t^0.3 / t^-0.7 at 0" (auto-diff (lambda (t) (/ (expt t 0.3) (expt t -0.7))) 0) 1.0)
(check "auto-diff of t^0.1 * t^0.9 at 0" (auto-diff (lambda (t) (* (expt t 0.1) (expt t 0.9))) 0) 1.0)
(check "auto-diff of (t^0.1)^10 at 0" (auto-diff (lambda (t) (expt (expt t 0.1) 10)) 0) 1.0)
(check "auto-diff of t^0.3 t^0.2 t^0.5 at 0" (auto-diff (lambda (t) (* (expt t 0.3) (expt t 0.2) (expt t 0.5))) 0) 1.0)
(check "auto-diff of t^2.0 at 0" (auto-diff (lambda (t) (expt t 2.0)) 0) 0)
(check "auto-diff of t^0.5 at 0 is infinite" (auto-diff (lambda (t) (expt t 0.5)) 0) +inf.0)

;; a multi-term dividend over a one-term divisor
(check "(omega + 1) / omega" (surreal-terms (/ (+ omega 1) omega)) '((0 . 1) (-1 . 1)))
(check "(3 omega^2 + 2 omega) / (2 omega)" (surreal-terms (/ (+ (* 3 (* omega omega)) (* 2 omega)) (* 2 omega))) '((1 . 3/2) (0 . 1)))
;; a multi-term divisor still uses the long division
(check "(omega^2 + 2 omega + 1) / (omega + 1) is omega + 1" (surreal-terms (/ (+ (* omega omega) (* 2 omega) 1) (+ omega 1))) '((1 . 1) (0 . 1)))
(check "1 / omega is epsilon" (= (/ 1 omega) epsilon) #t)

;; ordinary powers are unchanged
(check "(expt omega 2) is omega^2" (surreal-terms (expt omega 2)) '((2 . 1)))
(check "(sqrt 4.0 + epsilon) keeps its epsilon part" (< (abs (- (auto-diff sqrt 4.0) 0.25)) 1e-12) #t)

;; printing an exponent that is a long rational (found by the security review: a 32-byte buffer was
;; written with snprintf and read back with the length it wanted)
(define (show x) (let ((p (open-output-string))) (write x p) (get-output-string p)))
(check "a long rational exponent prints in full"
       (show (expt (expt epsilon 0.123456789012) 0.98765432101))
       "ω^-10475952065846736/85915902651565415")
(check "a short one" (show (expt epsilon 0.3)) "ω^-3/10")
(check "a flonum exponent that stays inexact prints"
       (show (make-surreal '((0.123456789012345678 . 2)))) "2ω^0.12345678901234568")

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1) (exit 0))
