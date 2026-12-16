;;; The main thread is an actor: (self), (receive) and replies work from top-level code (#613).

(import (scheme base) (curry future))

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

;; the example of the issue
(define a (spawn (lambda () (send! (receive) 42))))
(send! a (self))
(check "a reply reaches the main thread" (receive) 42)

;; identity
(check "(self) is an actor" (actor? (self)) #t)
(check "(self) is the same object each time" (eq? (self) (self)) #t)
(check "the main actor has id 0" (actor-id (self)) 0)
(check "it is alive" (actor-alive? (self)) #t)
(check "it is named main" (cdr (assq 'name (actor-stats (self)))) 'main)
(check "it is in list-actors" (and (memq (self) (list-actors)) #t) #t)
(check "an actor started from here has a different id" (= (actor-id (spawn (lambda () 1))) 0) #f)

;; mailbox
(check "receive with a timeout returns #f when nothing came" (receive 20) #f)
(send! (self) 'x)
(send! (self) 'y)
(send! (self) 'z)
(check "messages come in the order sent" (list (receive) (receive) (receive)) '(x y z))
(check "a #f message is a message" (begin (send! (self) #f) (receive 1000)) #f)
(check "a queue that grew (more than the first capacity)"
       (begin (do ((i 0 (+ i 1))) ((= i 100)) (send! (self) i))
              (let loop ((i 0) (ok #t)) (if (= i 100) ok (loop (+ i 1) (and ok (= (receive) i))))))
       #t)

;; several actors reply
(define workers
  (let loop ((i 0) (acc '()))
    (if (= i 5) (reverse acc)
        (loop (+ i 1)
              (cons (spawn (lambda () (let ((from (receive))) (send! from (* i i))))) acc)))))
(for-each (lambda (w) (send! w (self))) workers)
(check "five replies, in any order: their sum is 0+1+4+9+16"
       (let loop ((n 0) (sum 0)) (if (= n 5) sum (loop (+ n 1) (+ sum (receive 5000)))))
       30)

;; a long reply chain: main -> a -> b -> main
(define b (spawn (lambda () (let ((m (receive))) (send! (car m) (list 'from-b (cdr m)))))))
(define c (spawn (lambda () (let ((m (receive))) (send! b (cons m 7))))))
(send! c (self))
(check "a reply through two actors" (receive 5000) '(from-b 7))

;; stats count the main thread's traffic
(let ((st (actor-stats (self))))
  (check "msgs-received counted" (> (cdr (assq 'msgs-received st)) 0) #t)
  (check "msgs-sent counted" (> (cdr (assq 'msgs-sent st)) 0) #t))

;; send! to a non-actor still raises
(check "send! to #f raises" (guard (e (#t 'raised)) (send! #f 1) 'no-error) 'raised)

;; a work-pool worker is not the main thread: it has no identity. The task is given time to
;; run on a worker (a timed receive is a sleep here) before the main thread asks for its value,
;; because future-get on the main thread may run an unstarted task itself.
(define f-self (pool-submit (lambda () (self))))
(define f-recv (pool-submit (lambda () (guard (e (#t 'raised)) (receive 5) 'no-error))))
(receive 400)
(check "(self) on a pool worker is #f" (future-get f-self) #f)
(check "(receive 5) on a pool worker raises" (future-get f-recv) 'raised)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1) (exit 0))
