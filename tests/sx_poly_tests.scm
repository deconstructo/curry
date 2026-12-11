;;; Tests for Phase 4c (polynomial machinery) and 4d (equation solving)

(define passed 0)
(define failed 0)

(define-syntax assert-equal
  (syntax-rules ()
    [(assert-equal label a b)
     (let ([va a] [vb b])
       (if (equal? va vb)
           (set! passed (+ passed 1))
           (begin (set! failed (+ failed 1))
                  (display "FAIL: ") (display label) (newline)
                  (display "  expected: ") (display vb) (newline)
                  (display "  got:      ") (display va) (newline))))]))

(define-syntax assert-true
  (syntax-rules ()
    [(assert-true label expr)
     (if expr
         (set! passed (+ passed 1))
         (begin (set! failed (+ failed 1))
                (display "FAIL: ") (display label) (newline)))]))

(define x (sym-var 'x))
(define y (sym-var 'y))
(define z (sym-var 'z))

;;; Helper: check polynomial equality by evaluating at a test point
(define (poly-equal? p q)
  (let ([pts '(2 3 5 7)])
    (for-all (lambda (v)
      (let ([pv (simplify (substitute p x v))]
            [qv (simplify (substitute q x v))])
        (and (number? pv) (number? qv)
             (= pv qv))))
      pts)))

(define (for-all pred lst)
  (if (null? lst) #t
      (and (pred (car lst)) (for-all pred (cdr lst)))))

;;; ============================================================
;;; 1. poly-gcd
;;; ============================================================

;;; gcd(x^2-1, x-1) = x-1
(let ([g (poly-gcd (- (expt x 2) 1) (- x 1) x)])
  (assert-true "gcd(x^2-1, x-1) = x-1"
    (poly-equal? g (- x 1))))

;;; gcd(x^2-4, x^2-x-2) = x-2
;;; x^2-4 = (x-2)(x+2),  x^2-x-2 = (x-2)(x+1)
(let ([g (poly-gcd (- (expt x 2) 4)
                   (+ (- (expt x 2) x) -2)
                   x)])
  (assert-true "gcd(x^2-4, x^2-x-2) = x-2"
    (poly-equal? g (- x 2))))

;;; gcd(p, p) = p (up to scalar)
(let ([p (+ (expt x 3) (- x 1))])
  (let ([g (poly-gcd p p x)])
    (assert-true "gcd(p,p) ~ p" (poly-equal? g p))))

;;; gcd(p, 1) = 1
(assert-equal "gcd(x^2+1, 1) = 1"
  (simplify (poly-gcd (+ (expt x 2) 1) 1 x))
  1)

;;; ============================================================
;;; 2. poly-resultant
;;; ============================================================

;;; resultant(x-3, x-5, x) = -2  (Sylvester det: (1)(-5) - (-3)(1) = -2)
(let ([r (poly-resultant (- x 3) (- x 5) x)])
  (assert-equal "resultant(x-3, x-5, x) = -2"
    (simplify r) -2))

;;; resultant(x^2+1, x-1, x) = 2  (since 1^2+1=2)
(let ([r (poly-resultant (+ (expt x 2) 1) (- x 1) x)])
  (assert-equal "resultant(x^2+1, x-1) = 2"
    (simplify r) 2))

;;; #461: non-monic polynomials. The resultant is checked against the Sylvester
;;; determinant, computed here with exact arithmetic, for degrees in either
;;; order, a constant, a common root, rational and negative coefficients.
(define (coef->expr coefs)             ; descending coefficients -> expression in x
  (let loop ((cs coefs) (deg (- (length coefs) 1)) (acc 0))
    (if (null? cs) acc (loop (cdr cs) (- deg 1) (+ acc (* (car cs) (expt x deg)))))))
(define (sylvester p q)                ; descending coefficient lists -> matrix as list of rows
  (let* ((m (- (length p) 1)) (n (- (length q) 1)) (size (+ m n)))
    (define (row coefs shift)
      (let ((pad-right (- size (length coefs) shift)))
        (append (make-list shift 0) coefs (make-list pad-right 0))))
    (append (let loop ((i 0)) (if (= i n) '() (cons (row p i) (loop (+ i 1)))))
            (let loop ((i 0)) (if (= i m) '() (cons (row q i) (loop (+ i 1))))))))
(define (row-minus row pivot f)        ; row - f * pivot
  (map (lambda (r pv) (- r (* f pv))) row pivot))
(define (det rows)                     ; exact Gaussian elimination, determinant by pivots
  (cond ((null? rows) 1)
        (else
         (let* ((pivot-pos (let find ((rs rows) (i 0))
                             (cond ((null? rs) #f)
                                   ((zero? (car (car rs))) (find (cdr rs) (+ i 1)))
                                   (else i)))))
           (if (not pivot-pos)
               0
               (let* ((pivot (list-ref rows pivot-pos))
                      (others (append (list-head rows pivot-pos) (list-tail rows (+ pivot-pos 1))))
                      (sign (if (even? pivot-pos) 1 -1))
                      (reduced (map (lambda (r) (cdr (row-minus r pivot (/ (car r) (car pivot))))) others)))
                 (* sign (car pivot) (det reduced))))))))
(for-each
  (lambda (case)
    (let ((p (car case)) (q (cadr case)))
      (assert-equal (list "resultant against the Sylvester determinant" p q)
        (simplify (poly-resultant (coef->expr p) (coef->expr q) x))
        (det (sylvester p q)))))
  '(((2 0 -2) (3 -6))            ; the issue: 54
    ((3 0 1) (2 5 -1))
    ((1 0 0 -2) (5 3))
    ((4 -1 7) (2 0 3 1))         ; the first has the lower degree
    ((6 5 1) (3 1))              ; a common root: 0
    ((5) (2 3 1))                ; a constant
    ((2 3 1) (5))
    ((7 0 0 0 1) (3 2 1))
    ((-2 3 0 4) (-5 1))
    ((1/2 1/3 1) (2/3 5))
    ((3 2 1) (3 2 1))            ; equal polynomials: 0
    ((9 0 -1) (3 -1))))          ; 9x^2-1 = (3x-1)(3x+1), q = 3x-1: 0

;;; ============================================================
;;; 3. poly-squarefree
;;; ============================================================

;;; x^3 - x^2 - x + 1 = (x-1)^2 * (x+1)
(let ([sf (poly-squarefree (* (- x 1) (- x 1) (+ x 1)) x)])
  (assert-true "squarefree: two distinct factors found"
    (and (list? sf) (= (length sf) 2))))

;;; x^2 - 2x + 1 = (x-1)^2 — one factor, mult 2
(let ([sf (poly-squarefree (* (- x 1) (- x 1)) x)])
  (assert-true "squarefree: (x-1)^2 has multiplicity 2"
    (and (list? sf) (= (length sf) 1)
         (= (cdr (car sf)) 2))))

;;; ============================================================
;;; 4. poly-factor
;;; ============================================================

;;; x^2 - 1 = (x-1)(x+1)
(let ([f (poly-factor (- (expt x 2) 1) x)])
  (assert-true "poly-factor: x^2-1 factors into two linear parts"
    (and (list? f) (>= (length f) 2))))

;;; x^2 + 1 is irreducible over Q
(let ([f (poly-factor (+ (expt x 2) 1) x)])
  (assert-true "poly-factor: x^2+1 is irreducible (one factor)"
    (and (list? f) (= (length f) 1))))

;;; ============================================================
;;; 5. partial-fractions
;;; ============================================================

;;; 1/(x^2-1) = 1/2 * 1/(x-1) - 1/2 * 1/(x+1)
(let ([pf (partial-fractions 1 (- (expt x 2) 1) x)])
  ;;; verify: evaluate at x=2: 1/3, pf at x=2 should also be 1/3
  (let ([at2 (simplify (substitute pf x 2))])
    (assert-equal "partial-fractions: 1/(x^2-1) at x=2 = 1/3"
      at2 1/3)))

;;; ============================================================
;;; 6. solve — linear
;;; ============================================================

(assert-equal "solve: 2x - 6 = 0 → x = 3"
  (solve (- (* 2 x) 6) x)
  '(3))

(assert-equal "solve: x + 5 = 0 → x = -5"
  (solve (+ x 5) x)
  '(-5))

;;; ============================================================
;;; 7. solve — quadratic
;;; ============================================================

;;; x^2 - 5x + 6 = 0 → x = 2, x = 3
(let ([sols (solve (+ (- (expt x 2) (* 5 x)) 6) x)])
  (assert-true "solve quadratic: two solutions"
    (and (list? sols) (= (length sols) 2)))
  (let ([s (map (lambda (v) (simplify v)) sols)])
    (assert-true "solve quadratic: solutions are 2 and 3"
      (or (and (member 2 s) (member 3 s))
          (and (member 2.0 s) (member 3.0 s))))))

;;; x^2 + 1 = 0 → complex solutions (should still return 2 solutions)
(let ([sols (solve (+ (expt x 2) 1) x)])
  (assert-true "solve x^2+1=0: two solutions (complex)"
    (and (list? sols) (= (length sols) 2))))

;;; ============================================================
;;; 8. solve-system — linear systems
;;; ============================================================

;;; x + y = 5, x - y = 1 → x=3, y=2
(let ([sol (solve-system (list (- (+ x y) 5)
                               (- (- x y) 1))
                          (list x y))])
  (assert-true "solve-system: 2×2 returns alist"
    (and sol (list? sol) (= (length sol) 2)))
  (let ([xv (cdr (assoc x sol))]
        [yv (cdr (assoc y sol))])
    (assert-equal "solve-system: x = 3" (simplify xv) 3)
    (assert-equal "solve-system: y = 2" (simplify yv) 2)))

;;; 3×3 system
(let ([sol (solve-system
             (list (+ (+ x y) z)           ; x+y+z = 0 implicitly
                   (+ (* 2 x) (- y))       ; 2x-y = 0
                   (+ x (+ (* 2 y) z)))    ; x+2y+z = 0
             (list x y z))])
  (assert-true "solve-system: 3×3 returns alist or #f"
    (or (eq? sol #f) (list? sol))))

;;; ============================================================
;;; 9. groebner
;;; ============================================================

;;; Simple 1-variable case: groebner({x^2 - 1}) = {x-1, x+1} or similar
(let ([g (groebner (list (- (expt x 2) 1)) (list x))])
  (assert-true "groebner: 1-variable returns a list"
    (list? g)))

;;; 2-variable ideal: x^2 + y^2 - 1, x - y
(let ([g (groebner (list (+ (- (+ (expt x 2) (expt y 2)) 1))
                          (- x y))
                    (list x y))])
  (assert-true "groebner: 2-variable system returns a list"
    (and (list? g) (> (length g) 0))))

;;; ============================================================
;;; solve: irreducible polynomials and symbolic coefficients (#615)
;;; ============================================================

;; An irreducible polynomial of degree 3 or more has no closed form. solve used
;; to call itself on the same polynomial until the C stack guard stopped it.
;; Same elements, in any order.
(define (same-set? got want)
  (and (= (length got) (length want))
       (let loop ((w want))
         (or (null? w) (and (member (car w) got) (loop (cdr w)))))))
;; True only for the clean "no closed form" error, not for the old stack overflow.
(define (string-has? str part)
  (let ((n (string-length str)) (m (string-length part)))
    (let loop ((i 0))
      (cond ((> (+ i m) n) #f)
            ((string=? (substring str i (+ i m)) part) #t)
            (else (loop (+ i 1)))))))
(define (solve-raises? expr)
  (guard (e (#t (and (error-object? e)
                     (string-has? (error-object-message e) "no closed form"))))
    (solve expr x) #f))
(assert-true "solve: x^3 + x - 1 raises instead of overflowing the stack"
  (solve-raises? (- (+ (expt x 3) x) 1)))
(assert-true "solve: x^5 - x - 1 raises"
  (solve-raises? (- (- (expt x 5) x) 1)))
(assert-true "solve: a reducible polynomial with an irreducible cubic factor raises"
  (solve-raises? (* (+ x 1) (- (+ (expt x 3) x) 1))))
;; Reducible polynomials of degree 3 still solve.
(assert-true "solve: x^3 - 6x^2 + 11x - 6"
  (same-set? (solve (+ (- (expt x 3) (* 6 (expt x 2))) (* 11 x) -6) x) '(1 2 3)))

;; Linear and quadratic with symbolic coefficients use the formula.
(define a (sym-var 'a))
(define b (sym-var 'b))
(define c (sym-var 'c))
(define (value-at expr vals)          ; vals: list of (var . number)
  (let loop ((e expr) (vs vals))
    (if (null? vs) e (loop (substitute e (caar vs) (cdar vs)) (cdr vs)))))
(let ([sols (solve (- (* a x) b) x)])
  (assert-equal "solve: a*x - b = 0 has one root" (length sols) 1)
  (assert-equal "solve: a*x - b = 0 gives b/a at a=2, b=6"
    (value-at (car sols) (list (cons a 2) (cons b 6))) 3))
(let ([sols (solve (- (+ (* a (expt x 2)) (* b x)) c) x)])
  (assert-equal "solve: a*x^2 + b*x - c = 0 has two roots" (length sols) 2)
  ;; x^2 + 2x - 3 = 0 (a=1, b=2, c=3) has roots 1 and -3
  (assert-true "solve: a*x^2 + b*x - c = 0 at a=1, b=2, c=3"
    (same-set? (map (lambda (r) (value-at r (list (cons a 1) (cons b 2) (cons c 3)))) sols)
               '(-3 1))))
;; Not a polynomial in x, or above degree 2 with symbolic coefficients: unchanged.
(assert-equal "solve: a*sin(x) is not a polynomial" (solve (* a (sin x)) x) #f)
(assert-equal "solve: a*x^3 + b with symbolic coefficients is unchanged" (solve (+ (* a (expt x 3)) b) x) #f)

;;; ============================================================
;;; Report
;;; ============================================================
(display "sx_poly tests: ")
(display passed) (display " passed, ")
(display failed) (display " failed")
(newline)
(if (> failed 0)
    (error "sx_poly test failures" failed)
    (display "OK\n"))
