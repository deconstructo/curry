;; Plain call/cc is a full continuation (step 6 of docs/reference/core-library-plan.md).
;;
;; It is both at once. A call/cc that has not returned keeps the escape record it
;; always had, so an escape behaves exactly as before: out of a handler, a guard,
;; a with-output-to-string, a sort comparator, a with-mutex. The VM is also copied at
;; the call, so once the call/cc has returned the continuation can be entered
;; again (generators, amb, coroutines). A call/cc made under a C frame that cannot be
;; escape-only, as before; calling it after its call/cc returned is an error.
;;
;; This file must pass the same with CURRY_JIT=off, the default and CURRY_JIT=force.
;; A continuation covers the rest of its own top-level form, so every check that
;; re-enters is one call of a procedure.


(define pass 0) (define fail 0)
(define (check name got want)
  (if (equal? got want) (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display name) (display " got ") (write got)
             (display " expected ") (write want) (newline))))
(define (error-text thunk)
  (guard (e (#t (if (error-object? e) (error-object-message e) e))) (thunk) 'no-error))
(define (contains? str sub)
  (let ((n (string-length str)) (m (string-length sub)))
    (let loop ((i 0)) (cond ((> (+ i m) n) #f) ((string=? (substring str i (+ i m)) sub) #t) (else (loop (+ i 1)))))))

;; ---- re-entry after the call/cc has returned
(define (t-reenter)
  (let ((k #f) (n 0) (log '()))
    (set! log (cons (+ 100 (call/cc (lambda (c) (set! k c) 1))) log))
    (set! n (+ n 1))
    (if (< n 3) (k n))
    (reverse log)))
(check "re-enter twice" (t-reenter) '(101 101 102))

;; a generator over a list: each (next) re-enters the producer
(define (make-gen lst)
  (define return #f)
  (define (producer)
    (for-each (lambda (x) (call/cc (lambda (resume) (set! producer (lambda () (resume #f))) (return x)))) lst)
    (return 'done))
  (lambda () (call/cc (lambda (r) (set! return r) (producer)))))
(define (t-gen)
  (let ((g (make-gen '(a b c))))
    (let* ((x (g)) (y (g)) (z (g)) (w (g))) (list x y z w))))
(check "generator" (t-gen) '(a b c done))

;; amb by backtracking
(define fail-stack '())
(define (fail!) (if (null? fail-stack) (error "no more choices")
                    (let ((k (car fail-stack))) (set! fail-stack (cdr fail-stack)) (k k))))
(define (amb-list choices)
  (let ((cc (call/cc (lambda (k) k))))
    (if (null? choices) (fail!)
        (let ((c (car choices)))
          (set! choices (cdr choices))
          (set! fail-stack (cons cc fail-stack))
          c))))
(define (t-amb)
  (set! fail-stack '())
  (let* ((a (amb-list '(1 2 3 4 5 6 7))) (b (amb-list '(1 2 3 4 5 6 7))))
    (if (not (= (+ a b) 11)) (fail!))
    (if (not (< a b)) (fail!))
    (list a b)))
(check "amb" (t-amb) '(4 7))

;; dynamic-wind runs its thunks on every entry and exit
(define (t-wind)
  (let ((k #f) (n 0) (log '()))
    (dynamic-wind
      (lambda () (set! log (cons 'in log)))
      (lambda () (call/cc (lambda (c) (set! k c))) (set! log (cons 'body log)))
      (lambda () (set! log (cons 'out log))))
    (set! n (+ n 1))
    (if (< n 2) (k #f))
    (reverse log)))
(check "dynamic-wind on re-entry" (t-wind) '(in body out in body out))

;; ---- escapes keep working
(check "escape" (+ 1 (call/cc (lambda (k) (+ 10 (k 5))))) 6)
(check "escape from an exception handler"
       (call/cc (lambda (k) (with-exception-handler (lambda (e) (k 'caught)) (lambda () (raise 'x)))))
       'caught)
(check "escape out of a guard body"
       (call/cc (lambda (k) (guard (e (#f 'no)) (k 'out))))
       'out)
(check "escape from a guard clause"
       (call/cc (lambda (k) (guard (e (#t (k 'from-clause))) (raise 'x))))
       'from-clause)
(check "escape out of with-output-to-string"
       (call/cc (lambda (k) (with-output-to-string (lambda () (display "x") (k 'escaped)))))
       'escaped)
(check "escape through dynamic-wind"
       (let ((log '()))
         (call/cc (lambda (k) (dynamic-wind (lambda () (set! log (cons 'in log)))
                                            (lambda () (k 1))
                                            (lambda () (set! log (cons 'out log))))))
         (reverse log))
       '(in out))
(check "escape out of a C primitive's callback"
       (call/cc (lambda (k) (filter (lambda (x) (k 'out-of-filter)) '(3 1 2))))
       'out-of-filter)
(check "escape out of for-each" (call/cc (lambda (k) (for-each (lambda (x) (if (= x 2) (k x))) '(1 2 3)) 'none)) 2)
(check "escape from nested call/cc"
       (call/cc (lambda (a) (call/cc (lambda (b) (a 'outer)) ) 'inner))
       'outer)
(check "call/cc through apply" (apply call/cc (list (lambda (k) (k 5)))) 5)
(define ka #f)
(define (t-apply)
  (let ((n 0))
    (let ((v (apply call/cc (list (lambda (c) (set! ka c) 1)))))
      (set! n (+ n 1))
      (if (< n 3) (ka (+ v 10)))
      (list v n))))
(check "re-entry of a call/cc made through apply" (t-apply) '(21 3))
(define kt #f)
(define (tail-cc) (call/cc (lambda (c) (set! kt c) 1)))     ; the call/cc is a tail call
(define (t-tail)
  (let ((n 0))
    (let ((v (tail-cc)))
      (set! n (+ n 1))
      (if (< n 3) (kt (* 10 n)))
      (list v n))))
(check "re-entry of a call/cc in tail position" (t-tail) '(20 3))
(check "call/cc as a value" (map (lambda (f) (f (lambda (k) (k 7)))) (list call/cc)) '(7))
(check "values through a continuation"
       (call-with-values (lambda () (call/cc (lambda (k) (k 1 2)))) list)
       '(1 2))

;; dynamic-wind, entered from inside a call/cc that has not returned
(define (t-wind-deep)
  (let ((k #f) (n 0) (log '()))
    (dynamic-wind
      (lambda () (set! log (cons 'in log)))
      (lambda () (call/cc (lambda (c) (set! k c))) (set! log (cons 'body log)))
      (lambda () (set! log (cons 'out log))))
    (set! n (+ n 1))
    (if (< n 2) (call/cc (lambda (esc) (k #f))))
    (reverse log)))
(check "dynamic-wind, entered from inside a live call/cc" (t-wind-deep) '(in body out in body out))

;; ---- under a C frame: escape-only, with an error after the call/cc has returned
(define saved-under-filter #f)
(check "a call/cc under filter returns normally"
       (filter (lambda (x) (call/cc (lambda (k) (set! saved-under-filter k) #t))) '(1 2))
       '(1 2))
(check "a continuation captured under filter cannot be entered after it returned"
       (let ((msg (error-text (lambda () (saved-under-filter #t)))))
         (and (string? msg) (contains? msg "call/cc")))
       #t)

;; ---- a loop that leaves through call/cc on every pass keeps a flat stack
(define (t-loop n)
  (let loop ((i 0) (sum 0))
    (if (< i n) (loop (+ i 1) (+ sum (call/cc (lambda (k) (+ 1 (k 5)))))) sum)))
(check "100000 escapes" (t-loop 100000) 500000)

;; ---- a continuation captured by plain call/cc and entered from a deeper live call/cc
(define (t-deep)
  (let ((k #f) (n 0))
    (let ((v (call/cc (lambda (c) (set! k c) 0))))
      (set! n (+ n 1))
      (if (< n 3)
          (call/cc (lambda (esc) (k n)))   ; entered from inside a call/cc that has not returned
          (list v n)))))
(check "entered from inside a live call/cc" (t-deep) '(2 3))

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1))
