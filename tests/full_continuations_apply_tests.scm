;; apply, call-with-values and the many-list shapes of map / for-each / vector-map
;; run a closure as a VM frame (step 5b of docs/reference/core-library-plan.md),
;; so a continuation captured inside them with call/cc-full can be re-entered.
;; Before 5b each of them called the closure from C, a frame a copy of the VM's
;; stack does not contain.
;;
;; (call-with-values p c) compiles to  c p SWAP CALL 0 VALUES_TO_LIST APPLY 2;
;; OP_APPLY pushes the flattened arguments and a frame, as OP_CALL does.

(define pass 0) (define fail 0)
(define (check name got want)
  (if (equal? got want) (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display name) (display " got ") (write got)
             (display " expected ") (write want) (newline))))
(define (message-of thunk)
  (guard (e (#t (if (error-object? e) (error-object-message e) 'not-an-error-object)))
    (thunk) 'no-error))
(define (ends-with? s suffix)
  (let ((n (string-length s)) (m (string-length suffix)))
    (and (>= n m) (string=? (substring s (- n m) n) suffix))))
(define (range n) (let loop ((i (- n 1)) (acc '())) (if (< i 0) acc (loop (- i 1) (cons i acc)))))

;; a generator: traverse calls yield on each element; resumed later
(define (make-generator traverse)
  (let ((return #f) (resume #f))
    (lambda ()
      (call/cc-full
       (lambda (r)
         (set! return r)
         (if resume
             (resume #f)
             (begin
               (traverse (lambda (x) (call/cc-full (lambda (k) (set! resume k) (return x)))))
               (return 'done))))))))
(define (drain gen) (let loop ((acc '())) (let ((x (gen))) (if (eq? x 'done) (reverse acc) (loop (cons x acc))))))

;; ---- apply computes what it did ----
(check "apply, plain" (apply + 1 2 '(3 4)) 10)
(check "apply, a long list" (apply + (range 1000)) 499500)
(check "apply, a closure with a long list" (apply (lambda args (length args)) (range 5000)) 5000)
(check "apply of a rest closure" (apply (lambda (a . r) (list a r)) 1 '(2 3)) '(1 (2 3)))
(define (nontail n) (if (= n 0) 0 (+ 1 (apply nontail (list (- n 1))))))
(check "apply recursion, 5000 deep, not a tail call" (nontail 5000) 5000)
(define (tail n) (if (= n 0) 'done (apply tail (list (- n 1)))))
(check "apply in tail position loops" (tail 300000) 'done)
(check "apply: no list" (ends-with? (message-of (lambda () (apply +))) "needs a procedure and a list of arguments") #t)
(check "apply: not a list" (ends-with? (message-of (lambda () (apply + 5))) "the last argument must be a proper list") #t)
(check "apply: too many arguments" (ends-with? (message-of (lambda () (apply (lambda (x) x) '(1 2)))) "too many arguments (got 2, need 1)") #t)

;; ---- a continuation captured inside a function called by apply, re-entered ----
;; One function per scenario, with its counter and log local: re-entering from a
;; later top-level form would only replay the rest of the form that captured it.
(define k-ap #f)
(define (grab-ap x) (+ x (call/cc-full (lambda (k) (set! k-ap k) 0))))
(define (t-ap)
  (let ((n 0) (log '()))
    (let ((v (+ 100 (apply grab-ap '(1)))))
      (set! log (cons v log)) (set! n (+ n 1))
      (if (< n 3) (k-ap (* n 10)))
      (reverse log))))
(check "apply: re-entered twice" (t-ap) '(101 111 121))

(define (via-tail-apply x) (apply grab-ap (list x)))
(define (t-tap)
  (let ((n 0) (log '()))
    (let ((v (+ 100 (via-tail-apply 1))))
      (set! log (cons v log)) (set! n (+ n 1))
      (if (< n 3) (k-ap (* n 10)))
      (reverse log))))
(check "apply in tail position: re-entered twice" (t-tap) '(101 111 121))

;; ---- the continuation itself, and call/cc-full, through apply ----
(define (t-val)
  (let ((k #f) (n 0))
    (let ((v (+ 1 (call/cc-full (lambda (c) (set! k c) 1)))))
      (set! n (+ n 1))
      (if (= n 1) (apply k '(41)))
      (list n v))))
(check "apply of a full continuation" (t-val) '(2 42))
(check "apply of call/cc-full" (+ 1 (apply call/cc-full (list (lambda (k) (k 41))))) 42)
(check "apply of call/cc-full, in tail position"
       ((lambda () (apply call/cc-full (list (lambda (k) (k 7)))))) 7)

;; ---- call-with-values ----
(check "call-with-values, many values" (call-with-values (lambda () (values 1 2 3)) list) '(1 2 3))
(check "call-with-values, one value" (call-with-values (lambda () 5) (lambda (x) (* x 2))) 10)
(check "call-with-values, no values" (call-with-values (lambda () (values)) (lambda () 'none)) 'none)
(check "call-with-values, a rest consumer" (call-with-values (lambda () (values 1 2 3)) (lambda (a . r) (list a r))) '(1 (2 3)))
(check "call-with-values, a primitive consumer" (call-with-values (lambda () (values 1 2 3)) +) 6)
(check "call-with-values, too few values" (ends-with? (message-of (lambda () (call-with-values (lambda () (values 1)) (lambda (a b) a)))) "too few arguments (got 1, need 2)") #t)
(define (cwv-loop n acc) (if (= n 0) acc (call-with-values (lambda () (values (- n 1) (+ acc 1))) cwv-loop)))
(check "call-with-values in tail position loops" (cwv-loop 300000 0) 300000)
(check "let-values" (let-values (((a b) (values 1 2)) ((c) (values 3))) (list a b c)) '(1 2 3))
(check "receive" (receive (x . rest) (values 1 2 3) (list x rest)) '(1 (2 3)))
(define-values (dv1 dv2) (values 'a 'b))
(check "define-values" (list dv1 dv2) '(a b))

;; a continuation captured in the producer and in the consumer, re-entered
(define (t-prod)
  (let ((k #f) (n 0) (log '()))
    (let ((v (call-with-values (lambda () (values 1 (call/cc-full (lambda (c) (set! k c) 2)))) list)))
      (set! log (cons v log)) (set! n (+ n 1))
      (if (< n 3) (k (* 10 n)))
      (reverse log))))
(check "call-with-values: re-entered in the producer" (t-prod) '((1 2) (1 10) (1 20)))

(define (t-cons)
  (let ((k #f) (n 0) (log '()))
    (let ((v (call-with-values (lambda () (values 1 2))
                               (lambda (a b) (+ a b (call/cc-full (lambda (c) (set! k c) 0)))))))
      (set! log (cons v log)) (set! n (+ n 1))
      (if (< n 3) (k (* 100 n)))
      (reverse log))))
(check "call-with-values: re-entered in the consumer" (t-cons) '(3 103 203))
(define (t-cons-tail)
  (let ((k #f) (n 0) (log '()))
    (let ((v ((lambda ()
                (call-with-values (lambda () (values 1 2))
                                  (lambda (a b) (+ a b (call/cc-full (lambda (c) (set! k c) 0)))))))))
      (set! log (cons v log)) (set! n (+ n 1))
      (if (< n 3) (k (* 100 n)))
      (reverse log))))
(check "call-with-values in tail position: re-entered in the consumer" (t-cons-tail) '(3 103 203))

;; ---- many lists and vectors: generators through them ----
(check "generator through a four-list map"
       (drain (make-generator (lambda (yield) (map (lambda (a b c d) (yield (+ a b c d))) '(1 2) '(10 20) '(100 200) '(1000 2000)))))
       '(1111 2222))
(check "four-list map computes" (map list '(1 2) '(a b) '(x y) '(p q)) '((1 a x p) (2 b y q)))
(check "four-list map stops at the shortest" (map + '(1 2 3) '(1 2) '(1 2 3) '(1 2 3)) '(4 8))
(check "generator through a five-list for-each"
       (drain (make-generator (lambda (yield) (for-each (lambda (a b c d e) (yield (list a b c d e))) '(1 2) '(3 4) '(5 6) '(7 8) '(9 10)))))
       '((1 3 5 7 9) (2 4 6 8 10)))
(check "generator through a three-vector vector-map"
       (drain (make-generator (lambda (yield) (vector-map (lambda (a b c) (yield (+ a b c))) #(1 2) #(10 20) #(100 200)))))
       '(111 222))
(check "three-vector vector-map computes" (vector-map + #(1 2 3) #(10 20 30) #(100 200)) #(111 222))
(check "four-list for-each computes"
       (let ((acc '())) (for-each (lambda (a b c d) (set! acc (cons (+ a b c d) acc))) '(1) '(2) '(3) '(4)) acc) '(10))

;; the C versions' errors, kept
(check "four-list map: not a list" (ends-with? (message-of (lambda () (map list '(1) '(2) '(3) 4))) "map: not a list") #t)
(check "four-list map: improper tail" (ends-with? (message-of (lambda () (map list '(1 2) '(1 2) '(1 2) '(1 . 2)))) "map: not a proper list") #t)
(check "four-list for-each: not a list" (ends-with? (message-of (lambda () (for-each list '(1) '(2) '(3) 4))) "for-each: not a list") #t)
(check "three-vector vector-map: not a vector" (ends-with? (message-of (lambda () (vector-map list #(1) #(2) '(3)))) "vector-map: not a vector") #t)
(check "four-list map: nothing is called when one list is not a list"
       (let ((n 0)) (guard (e (#t n)) (map (lambda (a b c d) (set! n (+ n 1))) '(1) '(2) '(3) 4))) 0)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1))
