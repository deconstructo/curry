;;; Captured and assigned variables live in a box (#448,
;;; docs/thoughts/assignment-conversion-448-2026-11-29.md). These checks are
;;; about the compiler: every shape that binds a variable, captures it and
;;; assigns it must behave as before, and only those variables pay for a box.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(define (has-op? proc name)
  (let ((text (disassemble proc)) (n (string-length name)))
    (let loop ((i 0))
      (cond ((> (+ i n) (string-length text)) #f)
            ((string=? (substring text i (+ i n)) name) #t)
            (else (loop (+ i 1)))))))

;; 1. A counter.
(define (make-counter)
  (let ((n 0)) (lambda () (set! n (+ n 1)) n)))
(define c1 (make-counter))
(define c2 (make-counter))
(c1) (c1) (c2)
(check "a counter closure" (list (c1) (c2)) '(3 2))
(check "a counter has a box" (has-op? make-counter "BOX_LOCAL") #t)

;; 2. A variable that a closure captures and a set! assigns is boxed. With full
;; continuations a variable that is only assigned is boxed too when its function
;; has a call (a frame waiting for a call to return can be restored from a stack
;; copy, which would undo the set!); with no call it cannot be captured while it
;; runs, and keeps its plain slot. Captured but never assigned: no box.
(define (assigned-only) (let ((n 0)) (set! n (+ n 1)) n))
(define (assigned-with-call) (let ((n 0)) (set! n (+ n 1)) (list-tail '(1 2) 0) n))
(define (captured-only) (let ((n 5)) ((lambda () n))))
(define (neither x) (+ x 1))
(check "assigned, no call in the function: no box" (has-op? assigned-only "BOX_LOCAL") #f)
(check "assigned, the function has a call: boxed" (has-op? assigned-with-call "BOX_LOCAL") #t)
(check "captured but not assigned: no box" (has-op? captured-only "BOX_LOCAL") #f)
(check "neither: no box" (has-op? neither "BOX_LOCAL") #f)
(check "their results" (list (assigned-only) (assigned-with-call) (captured-only) (neither 1)) '(1 1 5 2))

;; 3. A parameter that is assigned and captured.
(define (param-box x)
  (let ((get (lambda () x)) (put (lambda (v) (set! x v))))
    (put (* x 10))
    (get)))
(check "an assigned, captured parameter" (param-box 4) 40)
(define (rest-box . xs)
  (let ((add (lambda (v) (set! xs (cons v xs)))))
    (add 'a) (add 'b) xs))
(check "an assigned, captured rest parameter" (rest-box 1) '(b a 1))

;; 4. Closures in one scope share the variable, in both directions.
(define (pair-of-closures)
  (let ((n 0))
    (let ((inc (lambda () (set! n (+ n 1))))
          (get (lambda () n))
          (reset (lambda () (set! n 100))))
      (inc) (inc)
      (let ((a (get)))
        (reset)
        (inc)
        (list a (get) n)))))
(check "siblings and the owning scope share" (pair-of-closures) '(2 101 101))

;; 5. A grandchild assigns a variable of its grandparent.
(define (grand)
  (let ((n 0))
    (let ((mid (lambda () (lambda () (set! n (+ n 7))))))
      ((mid)) ((mid))
      n)))
(check "an assignment two closures deep" (grand) 14)

;; 6. Loops: a fresh box per iteration of a named let.
(define (loop-closures)
  (let loop ((i 0) (acc '()))
    (if (< i 3)
        (loop (+ i 1) (cons (lambda () (set! i (+ i 100)) i) acc))
        (map (lambda (f) (f)) (reverse acc)))))
(check "closures of a named let each see their own iteration variable"
       (loop-closures) '(100 101 102))
(define (loop-assign)
  (let loop ((i 0) (fs '()))
    (if (< i 4)
        (begin (set! i (+ i 0))
               (loop (+ i 1) (cons (lambda () i) fs)))
        (map (lambda (f) (f)) (reverse fs)))))
(check "a named-let variable that is assigned and captured" (loop-assign) '(0 1 2 3))

;; 7. do loops are not boxed; they behave as before.
(check "do with a closure over the loop variable"
       (let ((fs '()))
         (do ((i 0 (+ i 1))) ((= i 3)) (set! fs (cons (lambda () i) fs)))
         (length fs))
       3)

;; 8. Internal defines.
(define (internal)
  (define n 0)
  (define (inc!) (set! n (+ n 1)))
  (inc!) (inc!)
  n)
(check "an internal define that is assigned from a closure" (internal) 2)
(define (mutual)
  (define (ev? k) (if (= k 0) #t (od? (- k 1))))
  (define (od? k) (if (= k 0) #f (ev? (- k 1))))
  (ev? 10))
(check "mutual recursion between internal defines" (mutual) #t)

;; 9. A top-level let.
(check "a top-level let with a counter"
       (let ((n 0)) (let ((inc (lambda () (set! n (+ n 1))))) (inc) (inc) n))
       2)

;; 10. A macro that expands into a set! of a captured variable.
(define-syntax bump! (syntax-rules () ((_ v) (set! v (+ v 1)))))
(define (macro-counter)
  (let ((n 0)) (let ((f (lambda () (bump! n)))) (f) (f) (f) n)))
(check "set! introduced by a macro" (macro-counter) 3)

;; 11. call/cc, dynamic-wind and guard around boxed variables.
(define (with-escape)
  (let ((n 0))
    (call/cc (lambda (k) (set! n 5) (k 'out) (set! n 6)))
    (let ((f (lambda () (set! n (+ n 1)))))
      (f)
      n)))
(check "an escape and a boxed variable" (with-escape) 6)
(define (guarded)
  (let ((n 0))
    (guard (e (#t (set! n (+ n 10))))
      (set! n 1)
      (raise 'x))
    n))
(check "guard and a variable assigned in its clause and its body" (guarded) 11)
(check "guard in a loop"
       (let loop ((i 0) (s 0)) (if (= i 200) s (loop (+ i 1) (+ s (guard (e (#t 1)) (raise 'x))))))
       200)

;; 12. Many boxed variables in one scope.
(define (many)
  (let ((a 1) (b 2) (c 3) (d 4) (e 5))
    (let ((f (lambda () (set! a (+ a 1)) (set! b (+ b 1)) (set! c (+ c 1)) (set! d (+ d 1)) (set! e (+ e 1)))))
      (f) (f)
      (list a b c d e))))
(check "five boxed variables" (many) '(3 4 5 6 7))

;; 13. eval of a form with a boxed variable.
(check "eval"
       (eval '(let ((n 0)) (let ((f (lambda () (set! n (+ n 1))))) (f) (f) n)) (interaction-environment))
       2)

;; 14. The same variable name in nested scopes: only the shadowing one is assigned.
(define (shadow)
  (let ((x 1))
    (let ((get (lambda () x)))
      (let ((x 10)) (set! x 20) (list (get) x)))))
(check "a shadowed name keeps its own variable" (shadow) '(1 20))

;; 15. Internal defines and letrec (the common "counter in a body" shape).
(define (def-counter)
  (define n 0)
  (define (inc!) (set! n (+ n 1)) n)
  inc!)
(define dc (def-counter))
(dc) (dc)
(check "an internal define captured and assigned is shared" (dc) 3)
(check "that define is boxed" (has-op? def-counter "BOX_LOCAL") #t)
(define (def-redefined)
  (define g (lambda () 1))
  (define h (lambda () (g)))
  (set! g (lambda () 2))
  (h))
(check "a define assigned after a closure captured it" (def-redefined) 2)
(define (def-forward)
  (define a (lambda () b))
  (define b 5)
  (set! b 6)
  (a))
(check "a closure captured a define before its value existed" (def-forward) 6)
(define (def-mutual)
  (define (ev? k) (if (= k 0) #t (od? (- k 1))))
  (define (od? k) (if (= k 0) #f (ev? (- k 1))))
  (ev? 10))
(check "mutual recursion between defines" (def-mutual) #t)
(check "mutual recursion between defines gets no box" (has-op? def-mutual "BOX_LOCAL") #f)
(define (lr-counter)
  (letrec ((c 0) (bump (lambda () (set! c (+ c 1)) c)))
    (bump) (bump)))
(check "letrec variable captured and assigned" (lr-counter) 2)
(define (def-values-box)
  (define-values (p q) (values 1 2))
  (let ((f (lambda () (set! p (+ p q)) p))) (f) (f)))
(check "define-values variable captured and assigned" (def-values-box) 5)

;; 16. do: each iteration binds fresh variables (R7RS), with and without set!.
(define (do-closures)
  (let ((fs '()))
    (do ((i 0 (+ i 1))) ((= i 3))
      (set! fs (cons (lambda () i) fs)))
    (map (lambda (f) (f)) fs)))
(check "do: a closure keeps its iteration's value" (do-closures) '(2 1 0))
(define (do-assigned)
  (let ((fs '()))
    (do ((i 0 (+ i 1))) ((= i 3))
      (set! fs (cons (lambda () (set! i (+ i 10)) i) fs)))
    (map (lambda (f) (f)) fs)))
(check "do: a captured, assigned variable has one box per iteration" (do-assigned) '(12 11 10))
(define (do-two-vars)
  (do ((i 0 (+ i 1)) (acc '() (cons (lambda () (* i 2)) acc))) ((= i 3) (map (lambda (f) (f)) acc))))
(check "do: two variables, one captured" (do-two-vars) '(4 2 0))
;; 15. A form that is compiled twice does its compile-time work once.
(define cte-count 0)
(begin
  (define (mk-twice x) (set! x 1) (lambda () x))
  (define-syntax m-once (begin (set! cte-count (+ cte-count 1)) (syntax-rules () ((_) 'once)))))
(check "a macro transformer expression runs once in a form that needs two passes" cte-count 1)
(check "and the macro works" (m-once) 'once)

;; 17. A name defined twice in one body: the second define assigns (#494).
(define (twice-def) (define x 1) (define x 2) x)
(check "a body defines a name twice" (twice-def) 2)
(define (twice-def-closure)
  (define x 1) (define x 2)
  (define (f) (set! x (+ x 1)) x)
  (f))
(check "a name defined twice, then captured and assigned" (twice-def-closure) 3)
(define (twice-def-fn) (define (g) 1) (define (g) 2) (g))
(check "a procedure defined twice" (twice-def-fn) 2)
(define (twice-def-mixed) (define x 1) (define y 5) (define x 2) (+ x y))
(check "a name defined twice with another define between" (twice-def-mixed) 7)
(define (def-shadows-param x) (define x 7) x)
(check "a body define shadows a parameter" (def-shadows-param 1) 7)

;; 18. do inits are evaluated outside the loop's variables (#495).
(define do-a 99)
(check "a do init does not see the variables before it"
       (do ((do-a 1) (b (lambda () do-a))) (#t (b))) 99)
(check "a do init with a let still works"
       (do ((i 0 (+ i 1)) (acc 0 (+ acc (let ((x 1)) x)))) ((= i 3) acc)) 3)
(check "do inits that bind locals, with steps"
       (do ((i 0 (+ i 1)) (j (let ((k 5)) (* k 2)) (+ j 1))) ((= i 2) (list i j))) '(2 12))

;; 19. A define must start a body (#497); (begin (define ...)) in a body counts (R7RS).
(define (raises-form? form) (guard (e (#t #t)) (eval form (interaction-environment)) #f))
(check "define inside when raises" (raises-form? '(define (d1) (when #t (define x 2)) 1)) #t)
(check "define inside if raises" (raises-form? '(define (d2) (if #t (define y 1)) 5)) #t)
(check "define in a do body raises (it used to hang)"
       (raises-form? '(define (d3) (do ((i 0 (+ i 1))) ((= i 2) 1) (define z 1)))) #t)
(check "the interpreter works after those errors" (eval '(+ 1 1) (interaction-environment)) 2)
(define (begin-defs) (begin (define a 1) (begin (define b 2) (define c 3))) (+ a b c))
(check "begin with defines at the start of a body" (begin-defs) 6)
(define (begin-then-def) (define p 1) (begin (define q 2)) (define r 3) (+ p q r))
(check "defines on both sides of a begin" (begin-then-def) 6)
(define (begin-captured)
  (begin (define n 0) (define (inc!) (set! n (+ n 1)) n))
  (inc!) (inc!))
(check "a define inside begin, captured and assigned" (begin-captured) 2)
(check "a top-level begin with a define still works" (begin (begin (define top-b 4)) top-b) 4)

;; 20. A macro expanding to a define, after a body-local define-syntax (#498).
(define (local-macro-define)
  (define-syntax def (syntax-rules () ((_ n v) (define n v))))
  (def x 1) (def y 2)
  (+ x y))
(check "a local macro that expands to a define" (local-macro-define) 3)
(define (local-macro-twice)
  (define-syntax def (syntax-rules () ((_ n v) (define n v))))
  (def x 1) (def x 2)
  x)
(check "that macro defining one name twice" (local-macro-twice) 2)
(define (local-macro-effect)
  (define-syntax two (syntax-rules () ((_ e) (begin e e))))
  (define n 0)
  (two (set! n (+ n 1)))
  n)
(check "a local macro used in an expression" (local-macro-effect) 2)

;; 21. A let-syntax / letrec-syntax body is a body: its defines get slots (#500).
(check "define in a let-syntax body"
       (let-syntax ((m (syntax-rules () ((_ n) (define n 1))))) (define a 5) a) 5)
(check "a macro defining a name, and a define, in a let-syntax body"
       (let-syntax ((m (syntax-rules () ((_ n) (define n 1))))) (define a 5) (m b) (+ a b)) 6)
(check "that, as a call argument"
       (+ 1 (let-syntax ((m (syntax-rules () ((_ n) (define n 1))))) (define a 5) (m b) (+ a b))) 7)
(define (ls-captured x)
  (let-syntax ((m (syntax-rules () ((_ n v) (define n v)))))
    (define a x) (m b 10)
    (let ((g (lambda () (set! a (+ a b)) a))) (g) (g))))
(check "a let-syntax body define, captured and assigned" (ls-captured 1) 21)
(check "letrec-syntax body define"
       (letrec-syntax ((m (syntax-rules () ((_ e) e)))) (define q 3) (m q)) 3)
(check "a let-syntax body with an expression before a define raises"
       (guard (e (#t 'raised))
         (eval '(let-syntax ((m (syntax-rules () ((_) 1)))) (display "") (define a 5) a) (interaction-environment)))
       'raised)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
