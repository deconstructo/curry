;; (curry sync) handles (#828). A handle is a pair (tag . 8 bytes holding a C
;; pointer): a program can build one with any bytes, or keep one after the object
;; was destroyed. Every pointer a make-* procedure returns is recorded with its
;; kind; a handle is accepted only when its pointer is recorded with its tag.
;; Mutexes are error-checking: unlocking one the thread does not hold, locking
;; one it holds, and destroying a locked one raise.
;; Before, these were pthread_* and free() on a chosen or freed address.

(import (scheme base) (scheme write) (curry sync))

(define pass 0) (define fail 0)
(define (check name got want)
  (if (equal? got want) (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display name) (display " got ") (write got)
             (display " expected ") (write want) (newline))))
(define (raises? thunk) (guard (e (#t #t)) (thunk) #f))
(define (message-of thunk)
  (guard (e (#t (if (error-object? e) (error-object-message e) 'not-an-error-object))) (thunk) 'no-error))
(define (contains? s sub)
  (let ((n (string-length s)) (m (string-length sub)))
    (let loop ((i 0)) (cond ((> (+ i m) n) #f) ((string=? (substring s i (+ i m)) sub) #t) (else (loop (+ i 1)))))))
(define (forged tag) (cons tag (make-bytevector 8 1)))
(define (null-handle tag) (cons tag (make-bytevector 8 0)))

;; ---- forged handles: every operation of every type raises ----
(check "forged mutex: lock" (raises? (lambda () (mutex-lock! (forged 'mutex)))) #t)
(check "forged mutex: unlock" (raises? (lambda () (mutex-unlock! (forged 'mutex)))) #t)
(check "forged mutex: trylock" (raises? (lambda () (mutex-trylock! (forged 'mutex)))) #t)
(check "forged mutex: destroy (was free of an arbitrary address)" (raises? (lambda () (mutex-destroy! (forged 'mutex)))) #t)
(check "null mutex handle" (raises? (lambda () (mutex-lock! (null-handle 'mutex)))) #t)
(check "forged condvar" (raises? (lambda () (cond-signal! (forged 'condvar)))) #t)
(check "forged condvar: destroy" (raises? (lambda () (condvar-destroy! (forged 'condvar)))) #t)
(check "forged semaphore" (raises? (lambda () (sem-post! (forged 'semaphore)))) #t)
(check "forged semaphore: destroy" (raises? (lambda () (semaphore-destroy! (forged 'semaphore)))) #t)
(check "forged rwlock" (raises? (lambda () (rwlock-read-lock! (forged 'rwlock)))) #t)
(check "forged rwlock: destroy" (raises? (lambda () (rwlock-destroy! (forged 'rwlock)))) #t)
(check "forged once" (raises? (lambda () (once-done? (forged 'once)))) #t)
(check "forged once: destroy" (raises? (lambda () (once-destroy! (forged 'once)))) #t)
(check "forged barrier" (raises? (lambda () (barrier-parties (forged 'barrier)))) #t)
(check "forged barrier: destroy" (raises? (lambda () (barrier-destroy! (forged 'barrier)))) #t)
(check "the predicates say no to a forged handle"
       (list (mutex? (forged 'mutex)) (condvar? (forged 'condvar)) (semaphore? (forged 'semaphore))
             (rwlock? (forged 'rwlock)) (once? (forged 'once)) (barrier? (forged 'barrier)))
       '(#f #f #f #f #f #f))
(check "not a live handle" (contains? (message-of (lambda () (mutex-lock! (forged 'mutex)))) "not a live mutex") #t)

;; ---- a live pointer of another kind under the wrong tag ----
(define cv (make-condvar))
(define mx (make-mutex))
(define sm (make-semaphore 1))
(check "a condvar's pointer under the mutex tag" (raises? (lambda () (mutex-lock! (cons 'mutex (cdr cv))))) #t)
(check "a mutex's pointer under the semaphore tag" (raises? (lambda () (sem-post! (cons 'semaphore (cdr mx))))) #t)
(check "a semaphore's pointer under the condvar tag" (raises? (lambda () (cond-signal! (cons 'condvar (cdr sm))))) #t)

;; ---- destroyed handles ----
(define (destroyed-mutex) (let ((m (make-mutex))) (mutex-destroy! m) m))
(check "destroyed mutex: lock" (raises? (lambda () (mutex-lock! (destroyed-mutex)))) #t)
(check "destroyed mutex: second destroy (was a double free)"
       (let ((m (destroyed-mutex))) (raises? (lambda () (mutex-destroy! m)))) #t)
(check "destroyed mutex: unlock" (raises? (lambda () (mutex-unlock! (destroyed-mutex)))) #t)
(check "a destroyed mutex is no mutex" (mutex? (destroyed-mutex)) #f)
(check "with-mutex on a destroyed mutex"
       (raises? (lambda () (with-mutex (destroyed-mutex) (lambda () 1)))) #t)
(let ((c (make-condvar))) (condvar-destroy! c)
  (check "destroyed condvar" (list (condvar? c) (raises? (lambda () (cond-signal! c))) (raises? (lambda () (condvar-destroy! c)))) '(#f #t #t)))
(let ((s (make-semaphore 0))) (semaphore-destroy! s)
  (check "destroyed semaphore" (list (semaphore? s) (raises? (lambda () (sem-post! s))) (raises? (lambda () (semaphore-destroy! s)))) '(#f #t #t)))
(let ((l (make-rwlock))) (rwlock-destroy! l)
  (check "destroyed rwlock" (list (rwlock? l) (raises? (lambda () (rwlock-read-lock! l))) (raises? (lambda () (rwlock-destroy! l)))) '(#f #t #t)))
(let ((o (make-once))) (once-destroy! o)
  (check "destroyed once" (list (once? o) (raises? (lambda () (once-done? o))) (raises? (lambda () (once-destroy! o)))) '(#f #t #t)))
(let ((b (make-barrier 2))) (barrier-destroy! b)
  (check "destroyed barrier" (list (barrier? b) (raises? (lambda () (barrier-parties b))) (raises? (lambda () (barrier-destroy! b)))) '(#f #t #t)))

;; ---- live handles still work, and a new object after a destroy is a new handle ----
(let ((m (make-mutex)))
  (check "live mutex" (list (mutex? m) (mutex-trylock! m) (begin (mutex-unlock! m) 'unlocked)) '(#t #t unlocked))
  (mutex-destroy! m))
(check "a thousand create-and-destroy cycles"
       (let loop ((i 0))
         (if (< i 1000)
             (let ((m (make-mutex))) (mutex-lock! m) (mutex-unlock! m) (mutex-destroy! m) (loop (+ i 1)))
             'ok))
       'ok)

;; ---- error-checking mutexes ----
(let ((m (make-mutex)))
  (check "unlock of a mutex nobody holds" (contains? (message-of (lambda () (mutex-unlock! m))) "does not hold") #t)
  (mutex-lock! m)
  (check "lock of a mutex this thread holds raises, not deadlocks"
         (contains? (message-of (lambda () (mutex-lock! m))) "already holds") #t)
  (check "destroy of a locked mutex raises" (contains? (message-of (lambda () (mutex-destroy! m))) "locked") #t)
  (check "still held after the refused destroy" (mutex-trylock! m) #f)
  (mutex-unlock! m)
  (check "unlocked, it can be destroyed" (begin (mutex-destroy! m) (mutex? m)) #f))
;; a thunk that unlocks the mutex itself: the unlock that follows must not corrupt it
(check "with-mutex: a thunk that unlocks the mutex itself leaves it unlocked"
       (let ((m (make-mutex)))
         (guard (e (#t #f)) (with-mutex m (lambda () (mutex-unlock! m))))
         (let ((t (mutex-trylock! m))) (if t (mutex-unlock! m)) t))
       #t)
(check "cond-wait! without the mutex held raises"
       (raises? (lambda () (cond-wait! (make-condvar) (make-mutex)))) #t)
(check "cond-wait-timeout! without the mutex held raises"
       (raises? (lambda () (cond-wait-timeout! (make-condvar) (make-mutex) 0.01))) #t)
(check "cond-wait-timeout! with the mutex held times out"
       (let ((m (make-mutex)) (c (make-condvar)))
         (mutex-lock! m)
         (let ((r (cond-wait-timeout! c m 0.01))) (mutex-unlock! m) r))
       #f)

;; ---- what a thunk running under a cleanup record must not be able to free ----
(check "with-mutex on a mutex this thread holds raises and keeps the lock"
       (let ((m (make-mutex)))
         (mutex-lock! m)
         (let ((msg (message-of (lambda () (with-mutex m (lambda () 'ran))))))
           (let ((still-held (not (mutex-trylock! m))))
             (mutex-unlock! m)
             (list (contains? msg "already holds") still-held))))
       '(#t #t))
(check "rwlock-destroy! inside with-read-lock is refused"
       (let ((l (make-rwlock)))
         (let ((msg (message-of (lambda () (with-read-lock l (lambda () (rwlock-destroy! l)))))))
           (rwlock-destroy! l)    ; and works once nothing holds it
           (contains? msg "held")))
       #t)
(check "rwlock-destroy! inside with-write-lock is refused"
       (let ((l (make-rwlock)))
         (let ((msg (message-of (lambda () (with-write-lock l (lambda () (rwlock-destroy! l)))))))
           (rwlock-destroy! l)
           (contains? msg "held")))
       #t)
(check "once-destroy! inside once! is refused"
       (let ((o (make-once)))
         (let ((msg (message-of (lambda () (once! o (lambda () (once-destroy! o)))))))
           (list (contains? msg "running") (once-done? o) (begin (once-destroy! o) (once? o)))))
       '(#t #f #f))   ; the thunk raised, so the once is not used up
(check "a negative timeout is a timeout of zero"
       (let ((m (make-mutex)) (c (make-condvar)))
         (mutex-lock! m)
         (let ((r (cond-wait-timeout! c m -5))) (mutex-unlock! m) r))
       #f)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1))
