;;; A function application such as (sin x) as the unknown (#764), and Groebner
;;; bases with known answers (#785: x - 2 gave an empty basis). solve of an
;;; equation, and of an expression in which the unknown does not occur (#795).
(import (scheme base) (scheme write) (scheme process-context))

(define pass 0)
(define fail 0)
(define (text v) (let ((p (open-output-string))) (write v p) (get-output-string p)))
(define (check name got want)
  (if (string=? (text got) (text want))
      (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display name)
             (display " got ") (write got)
             (display " want ") (write want) (newline))))
(define-syntax raises
  (syntax-rules ()
    ((_ expr) (guard (e (#t 'raised)) expr 'returned))))

(symbolic x y z a)
(define s (sin x))

(check "solve" (solve (- s 1) s) '(1))
(check "solve quadratic" (solve (- (* s s) 4) s) '(2 -2))
(check "solve with x elsewhere" (solve (- s x) s) (list x))
(check "solve-system" (solve-system (list (- (+ s y) 3) (- (- s y) 1)) (list s y))
       (list (cons s 2) (cons y 1)))
(check "poly-gcd" (poly-gcd (- (* s s) 1) (- s 1) s) (+ -1 s))
(check "poly-resultant" (poly-resultant (- (* s s) 1) (- s 2) s) 3)
(check "poly-factor" (length (poly-factor (- (* s s) 1) s)) 2)
(check "poly-squarefree" (cdr (car (poly-squarefree (* (- s 1) (- s 1)) s))) 2)
(define w (sin (* 2 (+ x 1))))
(check "unknown that changes when expanded" (solve (- w 1) w) '(1))
(check "the same in a system" (solve-system (list (- (+ w y) 3) (- (- w y) 1)) (list w y))
       (list (cons w 2) (cons y 1)))
(check "the same in groebner" (length (groebner (list (+ w y) (- w 1)) (list w y))) 2)
(check "the same in poly-gcd" (raises (poly-gcd (- (* w w) 1) (- w 1) w)) 'returned)
(check "arithmetic unknowns are refused"
  (list (raises (solve (- (* x x) 4) (+ x 1))) (raises (solve (- (expt x 2) 4) (expt x 2)))
        (raises (solve (- (* 2 x y) 6) (* x y))) (raises (groebner (list x) (list (+ x y)))))
  '(raised raised raised raised))

(check "groebner of (sin x)" (groebner (list (+ s y) (- s 1)) (list s y)) (list (+ -1 s) (+ 1 y)))
(check "one linear polynomial" (groebner (list (- x 2)) (list x)) (list (+ -2 x)))
(check "two variables" (groebner (list (- x 2) (- y 3)) (list x y)) (list (+ -2 x) (+ -3 y)))
(check "nothing is lost" (groebner (list (+ x y) (- x 1)) (list x y)) (list (+ -1 x) (+ 1 y)))
(check "duplicates" (groebner (list x x) (list x)) (list x))
(check "back substitution" (groebner (list (- x y) (- y z) (- z 2)) (list x y z))
       (list (+ -2 x) (+ -2 y) (+ -2 z)))
(check "circle and line" (groebner (list (+ (* x x) (* y y) -1) (- x y)) (list x y))
       (list (+ x (- y)) (+ -1/2 (expt y 2))))
(check "cyclic-3" (groebner (list (+ x y z) (+ (* x y) (* y z) (* z x)) (- (* x y z) 1)) (list x y z))
       (list (+ x y z) (+ (expt y 2) (* y z) (expt z 2)) (+ -1 (expt z 3))))
(check "inconsistent" (groebner (list (- x 1) (- x 2)) (list x)) '(1))
(check "nothing to do" (groebner (list 0) (list x)) '())
(check "monic" (groebner (list (- (* 2 x) 4)) (list x)) (list (+ -2 x)))
(check "not polynomials"
  (list (raises (groebner (list (- (* a x) 1)) (list x))) (raises (groebner (list (- y s)) (list y)))
        (raises (groebner (list (expt x -1)) (list x))) (raises (groebner (list x) '()))
        (raises (groebner (list x) (list 1))))
  '(raised raised raised raised raised))
(define ring (list 0))
(set-cdr! ring ring)
(check "circular lists"
  (list (raises (groebner ring (list x))) (raises (groebner (list x) ring))
        (raises (solve-system ring (list s))))
  '(raised raised raised))
(check "too large" (raises (groebner (list (expt (+ x y z 1) 200)) (list x y z))) 'raised)

(check "too slow is too large"
  (raises (groebner (list (- (expt 3 100000) (* x (expt 7 100000))) (- (* (expt x 300) 5) 1)) (list x)))
  'raised)
(check "long remainder" (length (groebner (list (expt (+ x 1) 300)) (list x))) 1)

;; random systems: input order does not matter, and a basis added to its own
;; system changes nothing
(define seed 5)
(define (random n)
  (set! seed (modulo (+ (* seed 1103515245) 12345) 2147483648))
  (modulo (quotient seed 65536) n))
(define (random-term)
  (* (- (random 7) 3) (expt x (random 2)) (expt y (random 3)) (expt z (random 2))))
(define (random-poly) (+ (random-term) (random-term) (- (random 3) 1)))
(check "random systems"
  (let loop ((i 0) (bad '()))
    (if (= i 40)
        bad
        (let* ((f (random-poly)) (g (random-poly)) (vars (list x y z))
               (basis (groebner (list f g) vars)))
          (loop (+ i 1)
                (if (and (string=? (text basis) (text (groebner (list g f) vars)))
                         (string=? (text basis) (text (groebner (append basis (list f g)) vars))))
                    bad
                    (cons (list f g) bad))))))
  '())

;; #795: an equation, as solve-system takes, gave #f
(check "solve an equation" (solve (equation (* 2 x) 4) x) '(2))
(check "solve a quadratic equation" (solve (equation (* x x) 9) x) '(3 -3))
(check "solve an equation in (sin x)" (solve (equation (* 2 s) 1) s) '(1/2))
;; #795: the unknown does not occur. A nonzero number has no roots; anything
;; else (0, a symbolic constant) is not solved: #f. Both gave ().
(check "solve 5: no roots" (solve 5 x) '())
(check "solve 0: every x, not solved" (solve 0 x) #f)
(check "solve a - 1 for x: not solved" (solve (- a 1) x) #f)
(check "solve exp(2x) - 1 for (exp x): exp(2x) is independent, not solved"
       (solve (- (exp (* 2 x)) 1) (exp x)) #f)
(check "solve exp(x)^2 - 1 for (exp x) still works"
       (solve (- (* (exp x) (exp x)) 1) (exp x)) '(1 -1))
(check "solve (sin x) - x for (sin x) is still (x)" (solve (- s x) s) (list x))

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
