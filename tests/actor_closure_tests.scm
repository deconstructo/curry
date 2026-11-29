;;; What an actor sees of the variables its closure captures (#448), once a
;;; captured variable that is assigned lives in a heap box
;;; (docs/thoughts/assignment-conversion-448-2026-11-29.md): the parent and
;;; the actor share it, however the closure got to the actor. These checks
;;; describe the behaviour after that change; the file is registered in
;;; tests/CMakeLists.txt when the change lands.

(import (curry sync))

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(define g #f)

(define (run thunk)           ; run thunk in an actor and wait for it
  (let ((done (make-semaphore 0)))
    (spawn (lambda () (thunk) (sem-post! done)))
    (sem-wait! done)))

;; 1. The issue's example, direct and through a helper: a captured variable that
;; is assigned lives in one box that every closure shares (#448).
(check "a set! on a captured local is seen by the spawner (direct spawn)"
       (let ((r 'unset) (done (make-semaphore 0)))
         (spawn (lambda () (set! r 'set-by-actor) (sem-post! done)))
         (sem-wait! done)
         r)
       'set-by-actor)
(check "a set! on a captured local is seen by the spawner (through a helper)"
       (let ((r 'unset)) (run (lambda () (set! r 'set-by-actor))) r)
       'set-by-actor)
(check "a set! on a global is seen"
       (begin (run (lambda () (set! g 'set-by-actor))) g)
       'set-by-actor)

;; 2. The variable is shared in both directions.
(check "the actor sees a change the spawner made before it started"
       (let ((x 1) (out (vector #f)))
         (set! x 2)
         (run (lambda () (vector-set! out 0 x)))
         (vector-ref out 0))
       2)
(check "a counter kept by the actor and read by the spawner"
       (let ((n 0))
         (run (lambda () (set! n (+ n 1)) (set! n (+ n 1))))
         n)
       2)

;; 3. Heap objects and tvars still work as before.
(check "a captured vector is shared"
       (let ((v (vector 'unset))) (run (lambda () (vector-set! v 0 'set-by-actor))) (vector-ref v 0))
       'set-by-actor)
(check "a tvar is shared"
       (let ((tv (make-tvar 'unset)))
         (run (lambda () (atomically (lambda () (tvar-write! tv 'set-by-actor)))))
         (atomically (lambda () (tvar-read tv))))
       'set-by-actor)

;; 4. Closures in the same scope keep sharing the variable.
(check "sibling closures share the variable, before and after a spawn"
       (let ((n 0))
         (let ((inc! (lambda () (set! n (+ n 1))))
               (get  (lambda () n)))
           (run (lambda () (inc!)))
           (inc!)
           (get)))
       2)

;; 5. A variable that is never assigned is still a snapshot, and a loop variable
;; is fresh per iteration.
(check "actors spawned in a loop each see their own loop value"
       (let ((results (make-vector 50 #f)) (done (make-semaphore 0)))
         (let loop ((i 0))
           (if (< i 50)
               (begin (spawn (lambda () (vector-set! results i (* i i)) (sem-post! done)))
                      (loop (+ i 1)))))
         (let wait ((k 0)) (if (< k 50) (begin (sem-wait! done) (wait (+ k 1)))))
         (equal? (vector->list results) (let sq ((i 0)) (if (= i 50) '() (cons (* i i) (sq (+ i 1)))))))
       #t)
(check "a captured and assigned loop variable: one box per iteration"
       (let ((box-list '()) (done (make-semaphore 0)))
         (let loop ((i 0))
           (if (< i 5)
               (begin (set! i (+ i 0))   ; assigned, and captured below
                      (set! box-list (cons (lambda () i) box-list))
                      (loop (+ i 1)))))
         (map (lambda (f) (f)) (reverse box-list)))
       '(0 1 2 3 4))

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
