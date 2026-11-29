;;; An unwind action (a dynamic-wind after thunk, a cleanup) runs when the VM
;;; call stack or value stack is full (#466). It runs at the raise point, so it
;;; needs room of its own: while an action runs the VM limits are raised by a
;;; fixed amount, and put back when it returns or the control lands outside it.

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

(define out '())
(define (note x) (set! out (cons x out)))
(define (deep n) (+ 1 (deep (+ n 1))))

;; The issue's example.
(set! out '())
(check "the guard catches the overflow"
       (guard (e (#t 'caught))
         (dynamic-wind (lambda () #f) (lambda () (deep 0)) (lambda () (note 'after))))
       'caught)
(check "and the after thunk ran" out '(after))

;; After thunks at several levels of one recursion.
(define (deep-wind n)
  (dynamic-wind (lambda () #f)
                (lambda () (+ 1 (deep-wind (+ n 1))))
                (lambda () (note n))))
(set! out '())
(check "an overflow in nested dynamic-winds is caught"
       (guard (e (#t 'caught)) (deep-wind 0)) 'caught)
(check "every level's after thunk ran, innermost first (so the list reads 0, 1, 2, ...)"
       (and (> (length out) 100)
            (let loop ((l out) (i 0))
              (cond ((null? l) #t)
                    ((= (car l) i) (loop (cdr l) (+ i 1)))
                    (else #f))))
       #t)

;; An after thunk that calls procedures of its own.
(define (helper k) (if (= k 0) 0 (+ 1 (helper (- k 1)))))
(set! out '())
(check "an after thunk that recurses a little"
       (guard (e (#t 'caught))
         (dynamic-wind (lambda () #f) (lambda () (deep 0)) (lambda () (note (helper 100)))))
       'caught)
(check "ran to its end" out '(100))

;; An after thunk that overflows again does not hang or crash.
(set! out '())
(check "an after thunk that itself overflows"
       (guard (e (#t 'caught))
         (dynamic-wind (lambda () #f) (lambda () (deep 0)) (lambda () (deep 0))))
       'caught)

;; The limits are back after the action: a second overflow is caught the same way.
(set! out '())
(check "a second overflow after the first"
       (guard (e (#t 'caught))
         (dynamic-wind (lambda () #f) (lambda () (deep 0)) (lambda () (note 'second))))
       'caught)
(check "its after thunk ran too" out '(second))
(check "and an ordinary deep recursion that does not overflow still works"
       (let count ((n 0)) (if (= n 20000) n (+ 0 (count (+ n 1)) 0))) 20000)

;; An after thunk that escapes through a continuation during an overflow: the
;; relaxation must end, so a later overflow still runs its after thunk.
(set! out '())
(define escaped
  (call/cc (lambda (k)
    (dynamic-wind (lambda () #f)
                  (lambda () (guard (e (#t 'caught)) (deep 0)))
                  (lambda () (note 'a))))))
(check "overflow inside dynamic-inside-guard" escaped 'caught)
(define esc-k #f)
(set! out '())
(check "an after thunk that escapes, then another overflow"
       (list
        (call/cc (lambda (k)
          (guard (e (#t 'outer))
            (dynamic-wind (lambda () #f)
                          (lambda () (deep 0))
                          (lambda () (k 'escaped))))))
        (guard (e (#t 'caught))
          (dynamic-wind (lambda () #f) (lambda () (deep 0)) (lambda () (note 'late)))))
       '(escaped caught))
(check "the later overflow's after thunk ran" out '(late))

;; Value stack: many arguments on every level.
(define (wide n) (+ 1 (wide2 n 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16)))
(define (wide2 n a b c d e f g h i j k l m o p) (wide (+ n 1)))
(set! out '())
(check "an overflow with a wide frame per level"
       (guard (e (#t 'caught))
         (dynamic-wind (lambda () #f) (lambda () (wide 0)) (lambda () (note 'wide-after))))
       'caught)
(check "and its after thunk ran" out '(wide-after))

;; In an actor.
(define done (make-semaphore 0))
(define actor-out '())
(spawn (lambda ()
  (guard (e (#t #f))
    (dynamic-wind (lambda () #f) (lambda () (deep 0)) (lambda () (set! actor-out (cons 'actor-after actor-out)))))
  (sem-post! done)))
(sem-wait! done)
(check "in an actor" actor-out '(actor-after))

;; An after thunk that catches an error of its own while the stack is full:
;; the relaxation must stay on until the thunk returns, and end after it
;; (landing sites that restore the VM by hand: with-exception-handler, guard).
(set! out '())
(check "an after thunk with its own guard catching"
       (guard (e (#t 'caught))
         (dynamic-wind (lambda () #f) (lambda () (deep 0))
                       (lambda () (guard (x (#t (note 'inner))) (raise 'boom)) (note 'rest))))
       'caught)
(check "it ran to its end" out '(rest inner))
(set! out '())
(check "an after thunk with with-exception-handler and an escape"
       (guard (e (#t 'caught))
         (dynamic-wind (lambda () #f) (lambda () (deep 0))
                       (lambda ()
                         (call/cc (lambda (k)
                           (with-exception-handler (lambda (x) (k (note 'handled)))
                                                   (lambda () (raise 'boom)))))
                         (note 'rest2))))
       'caught)
(check "that ran to its end too" out '(rest2 handled))
(set! out '())
(check "and a later overflow still gets its room"
       (guard (e (#t 'caught))
         (dynamic-wind (lambda () #f) (lambda () (deep 0)) (lambda () (note 'later))))
       'caught)
(check "its after thunk ran" out '(later))

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
