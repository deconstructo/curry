;; A call/cc copies the VM frames and stack, and shares with the previous copy what has not
;; run since (vm.c, full_cont_capture: cap_low, FullCont::parent). These tests re-enter old
;; continuations after later captures shared with them, and check that every continuation
;; still sees its own frames: a frame that was shared when it had changed, or a piece taken
;; from the wrong place, shows as a wrong sum.
;;
;; Must pass the same with CURRY_JIT=off, the default and CURRY_JIT=force. A continuation
;; covers the rest of its own top-level form, so each check is one call of a procedure.

(define pass 0) (define fail 0)
(define (check name got want)
  (if (equal? got want) (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display name) (display " got ") (write got)
             (display " expected ") (write want) (newline))))

(define (sum lst) (apply + lst))
(define (iota* a b) (if (> a b) '() (cons a (iota* (+ a 1) b))))

;; ---- 1. outer frames stay, inner frames change between captures
;; prefix: 9 frames that stay in place for the whole run, each with its own local y.
;; descend: 11 frames made afresh for every trial, each adding cfg[n] as it returns;
;; cfg changes at a different level every trial. Every trial captures at the bottom.
;; Then each captured continuation is entered with its own value.
(define (t-share escape?)
  (let ((ks '()) (results '()) (sums '()) (phase 1) (todo '()) (cfg (make-vector 12 0)) (esc #f))
    (define (descend n)
      (let ((x (vector-ref cfg n)))
        (if (= n 0)
            (let ((v (call/cc (lambda (k) (set! ks (cons (list (length ks) (vector->list cfg) k) ks)) 0))))
              ;; leave the 11 inner frames by an escape from here, not by returning through them
              (if (and escape? (= phase 1)) (esc 'escaped) v))
            (+ x (descend (- n 1))))))
    (define (prefix n)
      (let ((y (* n 1000)))
        (if (= n 0) (trials 0) (+ y (prefix (- n 1))))))
    (define (trials t)
      (if (< t 6)
          (begin
            (if (= phase 1) (vector-set! cfg (+ 1 (modulo (* t 5) 11)) (* 10 (+ t 1))))
            ;; an error caught between captures: sharing is off for the next one
            (if (= (modulo t 2) 1) (guard (e (#t #f)) (error "between")))
            (let ((r (call/cc (lambda (out) (set! esc out) (descend 11)))))
              (set! results (cons (list t r) results))
              (if (= phase 1) (trials (+ t 1)) 0)))
          0))
    (let ((p (prefix 9)))
      (set! sums (cons p sums))
      (if (= phase 1) (begin (set! phase 2) (set! todo (reverse ks))))
      (if (pair? todo)
          (let ((e (car todo)))
            (set! todo (cdr todo))
            ((caddr e) (* 100 (+ 1 (car e)))))
          'finished))
    ;; phase 1 results are the cfg sums at each trial; phase 2 add the value given
    (let* ((ordered (reverse ks))
           (snap-sum (lambda (t) (sum (cadr (list-ref ordered t)))))
           (res (map cadr (reverse results))))
      (list (reverse sums)
            (list-head res 6)
            (map snap-sum (iota* 0 5))
            (list-tail res 6)
            (map (lambda (t) (+ (* 100 (+ t 1)) (snap-sum t))) (iota* 0 5))))))
(define (list-head l n) (if (= n 0) '() (cons (car l) (list-head (cdr l) (- n 1)))))
(let ((r (t-share #f)))
  (check "outer frames stay: the sum of the outer locals, every pass" (car r) '(45000 45000 45000 45000 45000 45000 45000))
  (check "inner frames: the first pass sees its own cfg" (cadr r) (caddr r))
  (check "each re-entry sees the frames of its own capture" (cadddr r) (car (cddddr r))))
;; the same, but the inner frames of each trial are left by an escape from the bottom
(let ((r (t-share #t)))
  (check "escaping out of the inner frames: outer locals" (car r) '(45000 45000 45000 45000 45000 45000 45000))
  (check "escaping out of the inner frames: each re-entry sees its own capture" (cadddr r) (car (cddddr r))))

;; ---- 2. a capture at every level, then entering some of them
;; Nested: each level captures inside the receiver of its own call/cc (a C level each, so 60).
(define (t-every-level n picks)
  (let ((ks (make-vector (+ n 1) #f)) (out '()) (todo picks))
    (define (rec i)
      (let ((x (* i i)))
        (if (= i 0) 0
            (+ x (call/cc (lambda (k) (vector-set! ks i k) (rec (- i 1))))))))
    (let ((r (rec n)))
      (set! out (cons r out))
      (if (pair? todo)
          (let ((i (car todo))) (set! todo (cdr todo)) ((vector-ref ks i) 7))
          (reverse out)))))
(define (squares a b) (sum (map (lambda (j) (* j j)) (iota* a b))))
(define (every-expected n picks)
  (cons (squares 1 n) (map (lambda (i) (+ 7 (squares i n))) picks)))
(check "a capture at each of 60 levels, nested"
       (t-every-level 60 '(1 30 60 17)) (every-expected 60 '(1 30 60 17)))

;; Flat: each level captures and goes on, so the stack is as deep as n and every capture shares
;; with the one before. n is past FULL_CONT_CHAIN_MAX (512), so some captures are flattened.
;; Entering the one made at level i with 7*i adds 7*i once; the levels above and below are the
;; same frames, rebuilt from the pieces, so the total is the plain sum plus 7*i.
(define (t-flat n picks)
  (let ((ks (make-vector (+ n 1) #f)) (out '()) (todo picks) (phase 1))
    (define (rec i)
      (let ((x (* i i)))
        (if (= i 0) 0
            (let ((v (if (= phase 1) (call/cc (lambda (k) (vector-set! ks i k) 0)) 0)))
              (+ x v (rec (- i 1)))))))
    (let ((r (rec n)))
      (set! out (cons r out))
      (set! phase 2)
      (if (pair? todo)
          (let ((i (car todo))) (set! todo (cdr todo)) ((vector-ref ks i) (* 7 i)))
          (reverse out)))))
(define (flat-expected n picks)
  (cons (squares 1 n) (map (lambda (i) (+ (* 7 i) (squares 1 n))) picks)))
(check "a capture at each of 3000 levels, flat"
       (t-flat 3000 '(1 513 3000 512 1025 2 1500)) (flat-expected 3000 '(1 513 3000 512 1025 2 1500)))

;; ---- 3. a generator consumed deep in the stack
(define (make-gen lst)
  (define return #f)
  (define (producer)
    (for-each (lambda (x) (call/cc (lambda (resume) (set! producer (lambda () (resume #f))) (return x)))) lst)
    (return 'done))
  (lambda () (call/cc (lambda (r) (set! return r) (producer)))))
(define (at-depth d thunk) (if (= d 0) (thunk) (let ((r (at-depth (- d 1) thunk))) r)))
(define (consume g)
  (let loop ((acc 0))
    (let ((x (g))) (if (eq? x 'done) acc (loop (+ acc x))))))
(check "a generator of 50 values consumed at depth 300"
       (at-depth 300 (lambda () (consume (make-gen (iota* 1 50))))) 1275)
(check "two generators taken turns at depth 200"
       (at-depth 200 (lambda ()
         (let ((a (make-gen (iota* 1 20))) (b (make-gen (iota* 100 119))))
           (let loop ((acc '()))
             (let* ((x (a)) (y (b)))
               (if (eq? x 'done) (reverse acc) (loop (cons (+ x y) acc))))))))
       (map (lambda (i) (+ (+ 1 i) (+ 100 i))) (iota* 0 19)))

;; ---- 4. escapes at depth, and an escape that ends an error
(define (esc-loop n)
  (let loop ((i 0) (acc 0))
    (if (= i n) acc (loop (+ i 1) (+ acc (call/cc (lambda (k) (+ 1000 (k i)))))))))
(check "2000 escapes at depth 3000" (at-depth 3000 (lambda () (esc-loop 2000))) (sum (iota* 0 1999)))
(define (err-between n)
  (let loop ((i 0) (acc 0))
    (if (= i n) acc
        (loop (+ i 1)
              (+ acc (guard (e (#t 0)) (call/cc (lambda (k) (if (odd? i) (raise 'x) (k i))))))))))
(check "an error caught between captures, at depth" (at-depth 400 (lambda () (err-between 100))) (sum (filter even? (iota* 0 99))))

;; ---- 5. a capture made in the clause of a guard, where the guard body's frames were
;; A call/cc inside a guard body has no copy (the guard is a barrier), so no captured frame can
;; be above a handler that later unwinds: the reset at the handler's catch is defensive, and
;; this checks only that a capture taken after the unwind is right.
(define (t-guard-unwind)
  (let ((k2 #f) (phase 1) (cfg 1) (out '()))
    (define (leaf)
      (let ((v (call/cc (lambda (k) (if (= cfg 2) (set! k2 k)) 0))))
        (if (= cfg 1) (raise 'boom) v)))
    (define (descend n)
      (let ((x (* cfg n))) (if (= n 0) (leaf) (+ x (descend (- n 1))))))
    (define (run) (guard (e (#t (set! cfg 2) (descend 15))) (descend 15)))
    (let ((r (run)))
      (set! out (cons r out))
      (if (= phase 1) (begin (set! phase 2) (k2 1000)) (reverse out)))))
(check "a continuation made after a guard dropped frames of an earlier capture"
       (t-guard-unwind) (list (* 2 120) (+ 1000 (* 2 120))))

(newline)
(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1))
