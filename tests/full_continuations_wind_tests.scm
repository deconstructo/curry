;; dynamic-wind in Scheme, and re-entering a full continuation across wind frames
;; (step 5c of docs/reference/core-library-plan.md).
;;
;; dynamic-wind is a Scheme procedure over %wind-push / %wind-pop: its frame is
;; owned by a stack slot, not a C frame, so call/cc-full can capture inside the
;; thunk. Entering a continuation from another wind chain runs the `after`
;; thunks of the frames being left (newest first) and the `before` thunks of the
;; frames being entered (oldest first); frames the two chains share are not run
;; (R7RS 6.10). Each scenario is a function with its own log, because a later
;; top-level form re-entering an earlier one would only replay the rest of it.

(define pass 0) (define fail 0)
(define (check name got want)
  (if (equal? got want) (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display name) (display " got ") (write got)
             (display " expected ") (write want) (newline))))
(define (message-of thunk)
  (guard (e (#t (if (error-object? e) (error-object-message e) 'not-an-error-object)))
    (thunk) 'no-error))
(define (contains? s sub)
  (let ((n (string-length s)) (m (string-length sub)))
    (let loop ((i 0)) (cond ((> (+ i m) n) #f) ((string=? (substring s i (+ i m)) sub) #t) (else (loop (+ i 1)))))))

;; ---- what dynamic-wind did before, still does ----
(define (t-normal)
  (let ((log '()))
    (let ((v (dynamic-wind (lambda () (set! log (cons 'in log)))
                           (lambda () (set! log (cons 'body log)) 42)
                           (lambda () (set! log (cons 'out log))))))
      (list v (reverse log)))))
(check "normal exit" (t-normal) '(42 (in body out)))
(check "multiple values pass through"
       (call-with-values (lambda () (dynamic-wind (lambda () #f) (lambda () (values 1 2 3)) (lambda () #f))) list)
       '(1 2 3))
(check "no values" (call-with-values (lambda () (dynamic-wind (lambda () #f) (lambda () (values)) (lambda () #f))) list) '())
(define (t-raise)
  (let ((log '()))
    (let ((v (guard (e (#t (set! log (cons 'caught log)) 'g))
               (dynamic-wind (lambda () (set! log (cons 'in log)))
                             (lambda () (raise 'boom))
                             (lambda () (set! log (cons 'out log)))))))
      (list v (reverse log)))))
(check "raise runs the after thunk before the handler body" (t-raise) '(g (in out caught)))
(define (t-escape)
  (let ((log '()))
    (let ((v (call/cc (lambda (k)
                        (dynamic-wind (lambda () (set! log (cons 'in log)))
                                      (lambda () (k 'esc))
                                      (lambda () (set! log (cons 'out log))))))))
      (list v (reverse log)))))
(check "an escape runs the after thunk" (t-escape) '(esc (in out)))
(define (t-nested-escape)
  (let ((log '()))
    (define (note x) (set! log (cons x log)))
    (call/cc (lambda (k)
      (dynamic-wind (lambda () (note 'b1))
        (lambda () (dynamic-wind (lambda () (note 'b2)) (lambda () (k 1)) (lambda () (note 'a2))))
        (lambda () (note 'a1)))))
    (reverse log)))
(check "an escape leaves nested frames newest first" (t-nested-escape) '(b1 b2 a2 a1))
(check "not a procedure" (contains? (message-of (lambda () (dynamic-wind 1 (lambda () 1) (lambda () 1)))) "procedure") #t)
(check "the first-class value works" (call-with-values (lambda () (apply dynamic-wind (list (lambda () 1) (lambda () 2) (lambda () 3)))) list) '(2))

;; ---- the R7RS example: leave and re-enter a wind ----
(define (t-r7rs)
  (let ((path '()) (c #f))
    (let ((add (lambda (s) (set! path (cons s path)))))
      (dynamic-wind
        (lambda () (add 'connect))
        (lambda () (add (call/cc-full (lambda (c0) (set! c c0) 'talk1))))
        (lambda () (add 'disconnect)))
      (if (< (length path) 4)
          (c 'talk2)
          (reverse path)))))
(check "R7RS 6.10 example" (t-r7rs) '(connect talk1 disconnect connect talk2 disconnect))

;; ---- re-entry runs before and after thunks again ----
(define (t-reenter n)
  (let ((log '()) (k #f) (count 0))
    (define (note x) (set! log (cons x log)))
    (dynamic-wind (lambda () (note 'in))
                  (lambda () (call/cc-full (lambda (c) (set! k c))) (note 'body))
                  (lambda () (note 'out)))
    (set! count (+ count 1))
    (if (< count n) (k #f))
    (reverse log)))
(check "re-entered once" (t-reenter 2) '(in body out in body out))
(check "re-entered three times" (t-reenter 4) '(in body out in body out in body out in body out))

;; ---- nested frames, a common prefix is not run ----
;; outer wraps both; the continuation is captured inside inner1, entered from inner2
(define (t-prefix)
  (let ((log '()) (k #f) (done #f))
    (define (note x) (set! log (cons x log)))
    (dynamic-wind
      (lambda () (note 'outer-in))
      (lambda ()
        (dynamic-wind (lambda () (note 'in1))
                      (lambda () (call/cc-full (lambda (c) (set! k c))) (note 'body1))
                      (lambda () (note 'out1)))
        (if (not done)
            (dynamic-wind (lambda () (note 'in2))
                          (lambda () (set! done #t) (k #f))
                          (lambda () (note 'out2)))))
      (lambda () (note 'outer-out)))
    (reverse log)))
(check "the shared outer frame is not left or entered"
       (t-prefix)
       '(outer-in in1 body1 out1 in2 out2 in1 body1 out1 outer-out))

;; entering from outside every frame: all befores, outermost first
(define (t-deep)
  (let ((log '()) (k #f) (again #t))
    (define (note x) (set! log (cons x log)))
    (dynamic-wind (lambda () (note 'a-in))
      (lambda ()
        (dynamic-wind (lambda () (note 'b-in))
          (lambda () (dynamic-wind (lambda () (note 'c-in))
                       (lambda () (call/cc-full (lambda (c) (set! k c))))
                       (lambda () (note 'c-out))))
          (lambda () (note 'b-out))))
      (lambda () (note 'a-out)))
    (if again (begin (set! again #f) (k #f)))
    (reverse log)))
(check "outermost before first, innermost after first"
       (t-deep)
       '(a-in b-in c-in c-out b-out a-out a-in b-in c-in c-out b-out a-out))

;; ---- a generator that yields from inside a dynamic-wind ----
(define (t-generator)
  (let ((log '()) (return #f) (resume #f))
    (define (note x) (set! log (cons x log)))
    (define (yield v)
      (call/cc-full (lambda (k) (set! resume k) (return v))))
    (define (next)
      (call/cc-full (lambda (r)
        (set! return r)
        (if resume
            (resume #f)
            (begin
              (dynamic-wind (lambda () (note 'in))
                            (lambda () (yield 1) (yield 2) (yield 3))
                            (lambda () (note 'out)))
              (return 'done))))))
    (let* ((a (next)) (b (next)) (c (next)) (d (next)))
      (list a b c d (reverse log)))))
(check "a generator yields out of and back into a wind"
       (t-generator)
       '(1 2 3 done (in out in out in out in out)))

;; ---- refusals come before any thunk runs ----
;; Entering under an exception handler the capture was not under is refused
;; (a raise would jump into a copied frame). The wind thunks must not have run.
(define (t-handler-refused)
  (let ((k #f) (n 0) (log '()))
    (define (note x) (set! log (cons x log)))
    (dynamic-wind (lambda () (note 'in))
                  (lambda () (call/cc-full (lambda (c) (set! k c))) (note 'body))
                  (lambda () (note 'out)))
    (set! n (+ n 1))
    (let ((msg (if (= n 1) (guard (e (#t (error-object-message e))) (k #f)) 'none)))
      (list (contains? msg "exception handler") (reverse log)))))
(check "entry under a handler is refused before any thunk runs"
       (t-handler-refused) '(#t (in body out)))

;; A C primitive's cleanup frame (with-output-to-string) on the current side: entry
;; is refused (it installs a handler and a record the capture was not under), and
;; no thunk ran.
(define (t-refuse)
  (let ((log '()) (k #f))
    (dynamic-wind (lambda () (set! log (cons 'in log)))
                  (lambda () (call/cc-full (lambda (c) (set! k c))))
                  (lambda () (set! log (cons 'out log))))
    (let ((msg (guard (e (#t (error-object-message e)))
                 (with-output-to-string (lambda () (k #f))))))
      (list (and (string? msg) (contains? msg "control record")) (reverse log)))))
(check "entry from inside a C cleanup frame is refused before any thunk"
       (t-refuse) '(#t (in out)))

;; ---- the wind primitives are not for programs ----
;; A discarded %wind-push token would leave the control records pointing at a
;; frame nothing keeps alive.
(check "%wind-push is not callable from a program"
       (guard (e (#t 'raised)) (%wind-push (lambda () 1) (lambda () 2)) 'called) 'raised)
(check "%wind-pop is not callable from a program"
       (guard (e (#t 'raised)) (%wind-pop 1) 'called) 'raised)
(check "dynamic-wind still works after both are hidden" (dynamic-wind (lambda () 1) (lambda () 'ok) (lambda () 2)) 'ok)

;; ---- captured in one top-level form, entered from a later one ----
;; The outermost vm_run of the first form is gone; the frames are copies. The
;; wind chain must be entered and left in step, with nothing left linked when
;; the second form ends (a debug build aborts at the next raise otherwise).
(define tl-log '())
(define tl-k #f)
(define tl-n 0)
(dynamic-wind (lambda () (set! tl-log (cons 'in tl-log)))
              (lambda () (call/cc-full (lambda (c) (set! tl-k c))) (set! tl-log (cons 'body tl-log)))
              (lambda () (set! tl-log (cons 'out tl-log))))
(set! tl-n (+ tl-n 1))
(if (= tl-n 1) (tl-k #f))
(check "entered from a later top-level form" (reverse tl-log) '(in body out in body out))
(check "nothing is left linked afterwards"
       (guard (e (#t 'raised)) (dynamic-wind (lambda () #f) (lambda () (raise 'x)) (lambda () #f))) 'raised)

;; ---- loops and depth ----
(define (t-loop n)
  (let loop ((i 0) (acc 0))
    (if (= i n) acc
        (loop (+ i 1) (dynamic-wind (lambda () #f) (lambda () (+ acc 1)) (lambda () #f))))))
(check "a loop of 200000 dynamic-winds" (t-loop 200000) 200000)
(define (t-nest n) (if (= n 0) 0 (dynamic-wind (lambda () #f) (lambda () (+ 1 (t-nest (- n 1)))) (lambda () #f))))
(check "10000 nested dynamic-winds" (t-nest 10000) 10000)
(define (t-after-count)
  (let ((outs 0))
    (guard (e (#t #f))
      (let loop ((n 50))
        (if (> n 0) (dynamic-wind (lambda () #f) (lambda () (loop (- n 1))) (lambda () (set! outs (+ outs 1)))))
        (if (= n 0) (raise 'x))))
    outs))
(check "every after thunk runs when a raise unwinds 50 frames" (t-after-count) 50)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1))
