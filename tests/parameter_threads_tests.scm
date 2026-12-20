;;; parameterize is per thread (#504). A binding made on one thread used to be
;;; visible on every other, because a parameter was one global cell. Now the
;;; binding belongs to the thread that made it: another thread sees the
;;; parameter's default, and a thread started inside parameterize starts with a
;;; copy of its parent's bindings (a later change on either side is not seen by
;;; the other).

(import (srfi 1))

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline))))

(define p (make-parameter 1))
(define q (make-parameter 10 (lambda (x) (* x 2))))   ; converter: doubles

;; Run thunk on a new actor and return what it returns.
(define (on-actor thunk)
  (let ((ch (make-channel)))
    (spawn (lambda () (channel-send! ch (thunk))))
    (channel-recv! ch)))

;; The example from the issue: an actor that already existed does not see the
;; main thread's binding.
(define go (make-channel))
(define out (make-channel))
(spawn (lambda () (channel-recv! go) (channel-send! out (p))))
(check "an existing actor sees the default, not the main thread's binding"
       (parameterize ((p 2)) (channel-send! go 'now) (channel-recv! out))
       1)

;; The binding is still there on this thread, and gone afterwards.
(check "this thread sees its own binding" (parameterize ((p 2)) (p)) 2)
(check "restored afterwards" (p) 1)

;; An actor started inside parameterize starts with its parent's bindings.
(check "a new actor inherits the parent's bindings"
       (parameterize ((p 3)) (on-actor (lambda () (p))))
       3)
(check "an inherited binding is a copy: the child's change stays in the child"
       (parameterize ((p 3))
         (let ((child (on-actor (lambda () (p 99) (p)))))
           (list child (p))))
       '(99 3))
(check "the parent's later binding is not seen by an actor that was started earlier"
       (let ((child-in (make-channel)) (child-out (make-channel)))
         (spawn (lambda () (channel-recv! child-in) (channel-send! child-out (p))))
         (parameterize ((p 5)) (channel-send! child-in 'go) (channel-recv! child-out)))
       1)
(check "an actor started outside parameterize sees the default"
       (begin (parameterize ((p 4)) 'ignored) (on-actor (lambda () (p))))
       1)

;; The converter applies to a binding, and nesting works.
(check "converter applies to a binding" (parameterize ((q 4)) (q)) 8)
(check "nested bindings, inner wins then unwinds"
       (parameterize ((p 2))
         (list (p) (parameterize ((p 3)) (p)) (p)))
       '(2 3 2))
(check "two parameters in one parameterize" (parameterize ((p 7) (q 1)) (list (p) (q))) '(7 2))

;; Setting a parameter by calling it with a value.
(check "setting inside parameterize changes the binding, not the default"
       (list (parameterize ((p 2)) (p 50) (p)) (p))
       '(50 1))
(check "setting outside parameterize changes the default"
       (begin (p 6) (let ((v (p))) (p 1) v))
       6)

;; Leaving by an error or an escape restores the bindings.
(check "restored after an error"
       (begin (guard (e (#t 'caught)) (parameterize ((p 9)) (raise 'boom)))
              (p))
       1)
(check "restored after an escape by continuation"
       (begin (call/cc (lambda (k) (parameterize ((p 9)) (k 'out))))
              (p))
       1)

;; parallel map: a worker runs under the bindings of the thread that called map.
(check "parallel map sees the caller's binding"
       (parameterize ((p 8)) (map/par (lambda (x) (+ x (p))) (iota 40)))
       (map (lambda (x) (+ x 8)) (iota 40)))
(check "a worker's own bindings are clean afterwards"
       (begin (parameterize ((p 8)) (map/par (lambda (x) (p)) (iota 40)))
              (map/par (lambda (x) (p)) (iota 40)))
       (map (lambda (x) 1) (iota 40)))

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1))
