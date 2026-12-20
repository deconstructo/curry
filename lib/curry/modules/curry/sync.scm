;;; (curry sync) -- mutex, condition variable, semaphore, read-write lock, once and
;;; barrier over POSIX pthreads. The primitives are the C module (curry sync-core);
;;; this library re-exports them and defines `with-mutex` in Scheme.
;;;
;;; Why with-mutex is Scheme: in C it called its thunk from a C frame, which a
;;; continuation cannot be copied through. As a dynamic-wind it is an ordinary VM
;;; frame, so call/cc-full can capture inside it. Entering the continuation again
;;; locks the mutex again (R7RS before thunk), which blocks if another thread
;;; holds it, and the data it protected may have changed meanwhile.
;;; (docs/reference/core-library-plan.md, step 5c-2)
;;;
;;; with-read-lock, with-write-lock and once! are still C and still barriers.

(define-library (curry sync)
  (import (scheme base) (curry sync-core))
  (export
    with-mutex
    make-mutex mutex-destroy! mutex-lock! mutex-unlock! mutex-trylock!
    mutex? make-condvar condvar-destroy! cond-wait! cond-wait-timeout!
    cond-signal! cond-broadcast! condvar? make-semaphore semaphore-destroy!
    sem-wait! sem-post! sem-trywait! sem-value semaphore? make-rwlock
    rwlock-destroy! rwlock-read-lock! rwlock-write-lock!
    rwlock-try-read-lock! rwlock-try-write-lock! rwlock-unlock! rwlock?
    with-read-lock with-write-lock make-once once-destroy! once! once-done?
    once? make-barrier barrier-destroy! barrier-wait! barrier-parties
    barrier?
    )
  (begin
    ;; (with-mutex mutex thunk): lock, call thunk, unlock on a normal return, a
    ;; raise and an escape. A mutex that is not one raises from mutex-lock!.
    (define (with-mutex mutex thunk)
      (dynamic-wind
        (lambda () (mutex-lock! mutex))
        thunk
        (lambda () (mutex-unlock! mutex))))))
