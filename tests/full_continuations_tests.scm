;; Full (multi-shot) continuations, prototype: call/cc-full copies the VM's
;; frames and value stack, so a continuation can be entered more than once.
;; Design: docs/archive/full-continuations-design-2026-12-19.md
;;
;; Primitives that call back into Scheme (vector-for-each, string-for-each, ...) are still C
;; frames, so a capture or call through them is refused. apply, call-with-values,
;; map and for-each are VM frames now.
;; Native (JIT) frames and plain call plumbing under a capture are covered by
;; full_continuations_native_tests.scm; this file covers the basics and the
;; refusals. Anything that cannot be copied raises continuation-expired with
;; a message naming the limit. An assigned local is
;; boxed when its function contains a call (compiler.c), because the copy
;; restores unboxed stack slots and would undo a set!.

(define pass 0) (define fail 0)
(define (check name got want)
  (if (equal? got want) (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display name) (display " got ") (write got)
             (display " expected ") (write want) (newline))))

;; re-enter twice; a set! local keeps its value across re-entry
(define (t1)
  (let ((k #f) (n 0) (log '()))
    (let ((v (call/cc-full (lambda (c) (set! k c) 0))))
      (set! log (cons v log))
      (set! n (+ n 1))
      (if (< n 3) (k n))
      (reverse log))))
(check "re-enter twice" (t1) '(0 1 2))

;; internal define, assigned, not captured
(define (t2)
  (define k #f)
  (define x 10)
  (let ((v (call/cc-full (lambda (c) (set! k c) 0))))
    (set! x (+ x 1))
    (if (< v 2) (k (+ v 1)))
    (list v x)))
(check "internal define and set!" (t2) '(2 13))

;; closures made before re-entry share the variable
(define (t3)
  (let ((k #f) (count 0) (fs '()))
    (let ((v (call/cc-full (lambda (c) (set! k c) 0))))
      (set! fs (cons (lambda () (set! count (+ count 1)) count) fs))
      (if (< v 2) (k (+ v 1)))
      (map (lambda (f) (f)) fs))))
(check "shared box" (t3) '(1 2 3))

;; capture below several non-tail frames
(define (t4)
  (let ((k #f) (hits 0))
    (let ((r (+ 1000 (let loop ((i 0))
                       (if (< i 3) (+ 1 (loop (+ i 1)))
                           (call/cc-full (lambda (c) (set! k c) 0)))))))
      (set! hits (+ hits 1))
      (if (< hits 3) (k hits) (list r hits)))))
(check "deep frames" (t4) '(1005 3))

;; capture in tail position of a procedure: the continuation is its return
(define (t5)
  (let ((k #f) (n 0))
    (let ((v (let () (call/cc-full (lambda (c) (set! k c) 'first)))))
      (set! n (+ n 1))
      (if (< n 3) (k n) (list v n)))))
(check "tail position capture" (t5) '(2 3))

;; fold-left and fold-right are Scheme (src/core.scm, #852), so a continuation
;; captured in f can be re-entered; the C versions refused it. The fold goes on
;; from the captured element with the accumulator it had there.
(define (re-enter-fold fold . lists)
  (let ((k #f) (n 0))
    (let ((r (apply fold
                    (lambda (acc x . more)
                      (+ acc (if (= x 2) (call/cc-full (lambda (c) (set! k c) x)) x)))
                    0 lists)))
      (set! n (+ n 1))
      (if (< n 3) (k 100) (list r n)))))
(define (right-to-left f) (lambda (g acc . lists)
                            (apply f (lambda args (apply g (car (reverse args)) (reverse (cdr (reverse args))))) acc lists)))
(check "re-enter fold-left" (re-enter-fold fold-left '(1 2 3)) '(104 3))
(check "re-enter fold-left, two lists" (re-enter-fold fold-left '(1 2 3) '(a b c)) '(104 3))
(check "re-enter fold-right" (re-enter-fold (right-to-left fold-right) '(1 2 3)) '(104 3))
(check "re-enter fold-right, two lists" (re-enter-fold (right-to-left fold-right) '(1 2 3) '(a b c)) '(104 3))

;; through a C frame: refused, not a crash
(define (through-map) (map (lambda (x) (call/cc-full (lambda (c) c))) '(1 2)))
(check "refused through map"
       (guard (e (#t (and (error-object? e) 'refused))) (through-map)) 'refused)

;; ---- what a refusal says, so a user can tell the limit from a bug
(define (message-of thunk)
  (guard (e ((error-object? e) (error-object-message e)) (#t 'other)) (thunk) 'no-error))
(define (mentions? text sub)
  (and (string? text)
       (let ((n (string-length sub)))
         (let loop ((i 0))
           (cond ((> (+ i n) (string-length text)) #f)
                 ((string=? (substring text i (+ i n)) sub) #t)
                 (else (loop (+ i 1))))))))

;; a full continuation called by a C primitive: refused with its own message
(define saved-k #f)
(define (grab) (call/cc-full (lambda (c) (set! saved-k c) 0)))
(grab)
;; apply, call-with-values, map and for-each run a closure as a VM frame (see
;; core_library_tests.scm and full_continuations_apply_tests.scm), so they are no
;; longer refusals. A primitive that calls back into Scheme still is one:
(check "vector-for-each of a full continuation names the C frame"
       (mentions? (message-of (lambda () (vector-for-each saved-k (vector 1)))) "C frame") #t)
(check "string-for-each of a full continuation names the C frame"
       (mentions? (message-of (lambda () (string-for-each saved-k "ab"))) "C frame") #t)

;; #843: an escape-only continuation says why it got no copy. A call/cc inside a
;; guard body is one (the body runs under guard's own call/cc, called from C),
;; and its message named "a C primitive that calls back (filter, ...)" instead.
;; The captures are made at top level, outside message-of's own guard; only the
;; entry, which raises at once, is inside it.
(define k843 #f)
(define (cap843) (call/cc (lambda (c) (set! k843 c) 0)))
(define (enter843) (message-of (lambda () (k843 1))))
(guard (e (#t #f)) (cap843))
(define guard-msg (enter843))
(check "#843: re-entry of a capture in a guard body names the guard body"
       (mentions? guard-msg "guard body") #t)
(check "#843: re-entry of a capture in a guard body does not blame filter"
       (mentions? guard-msg "filter") #f)
(vector-for-each (lambda (x) (cap843)) (vector 1))
(define vfe-msg (enter843))
(check "#843: re-entry of a capture under a C primitive names that primitive"
       (mentions? vfe-msg "vector-for-each") #t)
(check "#843: no message says prototype limit"
       (or (mentions? guard-msg "prototype") (mentions? vfe-msg "prototype")
           (mentions? (message-of (lambda () (string-for-each saved-k "ab"))) "prototype"))
       #f)

;; another thread has its own VM: entering this copy there must be refused
(define (t-thread)
  (let ((k #f))
    (let ((v (call/cc-full (lambda (c) (set! k c) 0))))
      (if (eqv? v 0)
          (message-of (lambda () (thread-join! (thread-start! (make-thread (lambda () (k 1)))))))
          v))))
(check "another thread is refused"
       (let ((m (t-thread))) (or (mentions? m "thread") (and (string? m) (mentions? m "different"))))
       #t)

;; a generator: the classic use, with a producer re-entered after each yield
(define (make-generator lst)
  (define return #f)
  (define resume #f)
  (define (walk l)
    (if (pair? l)
        (begin
          (call/cc-full (lambda (k) (set! resume k) (return (car l))))
          (walk (cdr l)))))
  (lambda ()
    (call/cc-full
      (lambda (r)
        (set! return r)
        (if resume
            (resume #f)
            (begin (walk lst) (return 'done)))))))
(define (t-gen)
  (let* ((g (make-generator '(a b c)))
         (x1 (g)) (x2 (g)) (x3 (g)) (x4 (g)))
    (list x1 x2 x3 x4)))
(check "generator yields each element, then done" (t-gen) '(a b c done))

;; amb: backtracking by re-entering the choice point
(define fail-stack '())
(define (fail!) (if (null? fail-stack) (error "no more choices")
                    (let ((k (car fail-stack))) (set! fail-stack (cdr fail-stack)) (k k))))
(define (amb-list choices)
  (let ((cc (call/cc-full (lambda (c) c))))
    (if (null? choices) (fail!)
        (let ((choice (car choices)))
          (set! choices (cdr choices))
          (set! fail-stack (cons cc fail-stack))
          choice))))
(define (t-amb)
  (set! fail-stack '())
  (let* ((a (amb-list '(1 2 3 4 5)))
         (b (amb-list '(1 2 3 4 5))))
    (if (not (and (< a b) (= (+ a b) 7) (= (* a b) 12))) (fail!))
    (list a b)))
;; (full_continuations_native_tests.scm runs the same kind of search through
;; native frames.)
(check "amb finds two numbers with sum 7 and product 12" (t-amb) '(3 4))

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1))
