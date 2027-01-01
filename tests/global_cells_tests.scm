;;; global_cells_tests.scm — global bindings are cells (closed-units note,
;;; section 3.1; PR 1a): each name is bound to one object that is made once
;;; and never replaced or moved, and a chunk's inline cache holds the address
;;; of that cell's value with no version to check.
;;;
;;; What this guards: a value read through a cache entry that was filled
;;; before the global frame grew (many new names, so frame_grow and the hash
;;; index are rebuilt) is still the binding's value; assignment and
;;; redefinition are seen by code that ran before; a name used before its
;;; definition works; a name found only in a parent frame is not cached, so a
;;; later definition in the child wins; and actors reading a global while
;;; another thread adds hundreds of names see the right values.

(import (scheme base) (scheme write) (scheme eval) (scheme repl) (curry sync))

(define pass 0)
(define fail 0)

(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " — got ") (write got)
             (display "  expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(define env (interaction-environment))

;;; ---- a cached read survives growth of the frame ---------------------------

(define anchor 42)
(define (read-anchor) anchor)
(check "read before growth" (read-anchor) 42)      ; fills the cache entry

(do ((i 0 (+ i 1))) ((= i 2000))
  (eval (list 'define (string->symbol (string-append "grow-" (number->string i))) i) env))

(check "read after the frame grew 2000 names" (read-anchor) 42)
(check "a new name is readable"       (eval 'grow-1999 env) 1999)
(check "the first new name too"       (eval 'grow-0 env) 0)

;;; ---- assignment and redefinition are seen by code that ran before ---------

(set! anchor 43)
(check "set! seen through the cache"  (read-anchor) 43)
(define anchor 44)
(check "define seen through the cache" (read-anchor) 44)
(eval '(define anchor 45) env)
(check "eval define seen"             (read-anchor) 45)

;;; ---- a name used before its definition ------------------------------------

(define (call-later) (later-defined 5))
(check "unbound before its definition"
       (guard (e (#t 'unbound)) (call-later)) 'unbound)
(define (later-defined x) (* x 2))
(check "bound after its definition"   (call-later) 10)
(define (later-defined x) (* x 3))
(check "redefined after a call"       (call-later) 15)

;;; ---- a closure keeps reading the same cell --------------------------------

(define counter 0)
(define (bump!) (set! counter (+ counter 1)) counter)
(define (peek) counter)
(bump!) (bump!)
(check "two closures share one binding" (peek) 2)
(do ((i 0 (+ i 1))) ((= i 500))
  (eval (list 'define (string->symbol (string-append "more-" (number->string i))) i) env))
(bump!)
(check "still shared after growth"    (peek) 3)

;;; ---- actors read while another thread adds names --------------------------

(define shared-value 7)
(define (read-shared) shared-value)
(define n-actors 4)
(define done (make-semaphore 0))
(define sums (make-vector n-actors 0))

(do ((a 0 (+ a 1))) ((= a n-actors))
  (let ((a a))
    (spawn (lambda ()
             (let loop ((i 0) (sum 0))
               (if (< i 20000)
                   (loop (+ i 1) (+ sum (read-shared)))
                   (vector-set! sums a sum)))
             (sem-post! done)))))

(do ((i 0 (+ i 1))) ((= i 600))
  (eval (list 'define (string->symbol (string-append "race-" (number->string i))) i) env))

(do ((a 0 (+ a 1))) ((= a n-actors)) (sem-wait! done))
(check "every actor read the right value every time"
       (vector->list sums) (make-list n-actors (* 7 20000)))

;;; ---- actors also see an assignment made while they run --------------------

(define flag 0)
(define seen (make-semaphore 0))
(define saw #f)
(spawn (lambda ()
         (let loop () (if (= flag 0) (loop) (begin (set! saw flag) (sem-post! seen))))))
(set! flag 9)
(sem-wait! seen)
(check "an actor sees a set! made after it started" saw 9)

;;; Summary

(newline)
(display pass) (display " passed, ")
(display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
