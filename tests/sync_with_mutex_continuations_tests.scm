;; with-mutex is Scheme (lib/curry/modules/curry/sync.scm), a dynamic-wind over
;; mutex-lock! and mutex-unlock!, so call/cc-full can capture inside its thunk.
;; Entering the continuation again runs the before thunk: the mutex is locked
;; again (R7RS); leaving it unlocks. Step 5c-2 of
;; docs/reference/core-library-plan.md. The primitives are (curry sync-core).

(import (scheme base) (scheme write) (curry sync))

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

;; ---- what with-mutex did before, still does ----
(define m (make-mutex))
(check "returns the thunk's value" (with-mutex m (lambda () 42)) 42)
(check "multiple values" (call-with-values (lambda () (with-mutex m (lambda () (values 1 2)))) list) '(1 2))
(check "unlocked afterwards" (let ((r (mutex-trylock! m))) (if r (mutex-unlock! m)) r) #t)
(check "locked inside" (with-mutex m (lambda () (mutex-trylock! m))) #f)
(check "unlocked after a raise"
       (begin (guard (e (#t 'x)) (with-mutex m (lambda () (raise 'boom))))
              (let ((r (mutex-trylock! m))) (if r (mutex-unlock! m)) r))
       #t)
(check "unlocked after an escape"
       (begin (call/cc (lambda (k) (with-mutex m (lambda () (k 1)))))
              (let ((r (mutex-trylock! m))) (if r (mutex-unlock! m)) r))
       #t)
(check "not a mutex" (contains? (message-of (lambda () (with-mutex 5 (lambda () 1)))) "mutex") #t)
(check "not a procedure" (message-of (lambda () (with-mutex m 5))) (message-of (lambda () (5))))
(check "unlocked after a failed thunk call"
       (begin (guard (e (#t 'x)) (with-mutex m 5))
              (let ((r (mutex-trylock! m))) (if r (mutex-unlock! m)) r))
       #t)

;; the Akkadian names are reader synonyms and reach the Scheme library's exports
(check "Akkadian names work through the Scheme library"
       (let ((mx (epēš-kanākim))) (ina-kanākim mx (lambda () 7))) 7)

;; ---- a continuation captured inside with-mutex ----
(define (try-lock-state mx) (let ((r (mutex-trylock! mx))) (if r (mutex-unlock! mx)) (if r 'unlocked 'locked)))

(define (t-reenter)
  (let ((mx (make-mutex)) (k #f) (n 0) (log '()))
    (define (note x) (set! log (cons x log)))
    (with-mutex mx
      (lambda ()
        (call/cc-full (lambda (c) (set! k c)))
        (note (list 'inside (try-lock-state mx)))))
    (note (list 'outside (try-lock-state mx)))
    (set! n (+ n 1))
    (if (< n 3) (k #f))
    (reverse log)))
(check "re-entry locks the mutex again; leaving unlocks it"
       (t-reenter)
       '((inside locked) (outside unlocked) (inside locked) (outside unlocked) (inside locked) (outside unlocked)))

;; a generator that yields from inside with-mutex: the mutex is free between yields
(define (t-generator)
  (let ((mx (make-mutex)) (return #f) (resume #f) (states '()))
    (define (yield v) (call/cc-full (lambda (k) (set! resume k) (return v))))
    (define (next)
      (call/cc-full (lambda (r)
        (set! return r)
        (if resume
            (resume #f)
            (begin
              (with-mutex mx (lambda () (yield 1) (yield 2)))
              (return 'done))))))
    (let* ((a (next)) (s1 (try-lock-state mx))
           (b (next)) (s2 (try-lock-state mx))
           (c (next)) (s3 (try-lock-state mx)))
      (list a b c s1 s2 s3))))
(check "a generator yielding inside with-mutex leaves the mutex free between values"
       (t-generator) '(1 2 done unlocked unlocked unlocked))

;; nested with-mutex on two mutexes: re-entry locks outer then inner
(define (t-nested)
  (let ((a (make-mutex)) (b (make-mutex)) (k #f) (n 0) (log '()))
    (with-mutex a
      (lambda ()
        (with-mutex b
          (lambda ()
            (call/cc-full (lambda (c) (set! k c)))
            (set! log (cons (list (try-lock-state a) (try-lock-state b)) log))))))
    (set! n (+ n 1))
    (if (< n 2) (k #f))
    (list (reverse log) (try-lock-state a) (try-lock-state b))))
(check "nested mutexes are both locked again on re-entry"
       (t-nested) '(((locked locked) (locked locked)) unlocked unlocked))

;; a stack overflow in Scheme recursion is the VM's frame limit; the C stack is
;; fine, so the after thunk runs and the mutex is released (it is skipped only
;; when the C stack itself is used up, see the module documentation)
(define (deep n) (+ 1 (deep (+ n 1))))
(check "unlocked after a stack overflow in the thunk"
       (let ((mx (make-mutex)))
         (guard (e (#t 'overflow)) (with-mutex mx (lambda () (deep 0))))
         (try-lock-state mx))
       'unlocked)

;; raise-continuable: the handler runs with the mutex held, and returns into the thunk
(check "raise-continuable inside with-mutex"
       (let ((mx (make-mutex)))
         (let ((r (with-exception-handler
                    (lambda (e) (list 'handled (try-lock-state mx)))
                    (lambda () (with-mutex mx (lambda () (raise-continuable 'c)))))))
           (list r (try-lock-state mx))))
       '((handled locked) unlocked))

;; a loop of with-mutex calls
(check "20000 with-mutex calls"
       (let ((mx (make-mutex)) (n 0))
         (let loop ((i 0)) (if (< i 20000) (begin (with-mutex mx (lambda () (set! n (+ n 1)))) (loop (+ i 1)))))
         n)
       20000)

;; with-read-lock, with-write-lock and once! are still C: a capture inside is refused
;; (message-of's own guard is outside the lock, so the refusal may name either;
;; the check after this one names the lock itself)
(check "a capture inside with-read-lock is still refused"
       (let ((l (make-rwlock)))
         (contains? (message-of (lambda () (with-read-lock l (lambda () (call/cc-full (lambda (c) 1)) 'ok))))
                    "full continuation: used "))
       #t)
;; #843: a plain call/cc there is an escape only, and entering it later names
;; the primitive in the way. The capture is outside any handler.
(define k-rl #f)
(let ((l (make-rwlock))) (with-read-lock l (lambda () (call/cc (lambda (c) (set! k-rl c) 0)))))
(check "#843: re-entering a capture made inside with-read-lock names with-read-lock"
       (contains? (message-of (lambda () (k-rl 1))) "with-read-lock")
       #t)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1))
