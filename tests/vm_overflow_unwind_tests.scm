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

;; After thunks that each raise (#517): every raise starts an unwind inside
;; the after thunk before it, so the C stack grows once per wind frame. Once
;; even the margin is used up, the remaining Scheme after thunks are skipped
;; and the guard gets a stack-overflow, instead of a segmentation fault.
(define (code e) (if (error-object? e) (error-object-code e) e))
(define (raising-afters n)
  (dynamic-wind (lambda () #f)
                (lambda () (if (= n 0) (raise 1) (raising-afters (- n 1))))
                (lambda () (raise 2))))
(check "raising after thunks, shallow: the last raise wins"
       (guard (e (#t (code e))) (raising-afters 10)) 2)
;; At the issue's depth the answer depends on the stack size (ctest raises the
;; limit to 64 MB): the last raise if everything fits, else the overflow.
(check "raising after thunks, the issue's depth"
       (and (memv (guard (e (#t (code e))) (raising-afters 300)) '(2 stack-overflow)) #t) #t)

;; Checks that need the C stack to run out go in an actor: its stack size is
;; fixed, while on the main thread whether a depth fits depends on the
;; process's limit and the build's frame sizes (#562).
(define (in-actor thunk)
  (define sem (make-semaphore 0))
  (define result #f)
  (spawn (lambda ()
           (set! result (guard (e (#t (code e))) (thunk)))
           (sem-post! sem)))
  (sem-wait! sem)
  result)
(check "raising after thunks, far too deep"
       (in-actor (lambda () (raising-afters 100000))) 'stack-overflow)
(define afters-run 0)
(define (counting-raising-afters n)
  (dynamic-wind (lambda () #f)
                (lambda () (if (= n 0) (raise 1) (counting-raising-afters (- n 1))))
                (lambda () (set! afters-run (+ afters-run 1)) (raise 2))))
(guard (e (#t #f)) (counting-raising-afters 3000))
(check "the after thunks run while there is stack" (> afters-run 10) #t)
(define mx517 (make-mutex))
(define (mutex-raising-afters n)
  (dynamic-wind (lambda () #f)
                (lambda () (if (= n 0) (raise 1)
                               (with-mutex mx517 (lambda () (mutex-raising-afters (- n 1))))))
                (lambda () (raise 2))))
(check "with-mutex inside raising after thunks"
       (guard (e (#t (code e))) (mutex-raising-afters 1)) 2)
(check "the mutex is free afterwards"
       (with-mutex mx517 (lambda () 'locked-again)) 'locked-again)
(check "raising after thunks in an actor"
       (in-actor (lambda () (raising-afters 3000))) 'stack-overflow)
;; An after thunk that handles its own overflow and returns leaves the
;; exception being unwound as it was (#597).
(check "an overflow handled inside an after thunk does not replace the raise"
       (in-actor (lambda ()
                   (dynamic-wind (lambda () #f)
                                 (lambda () (raise 'mine))
                                 (lambda () (guard (x (#t #f)) (raising-afters 3000))))))
       'mine)

;; parameterize and with-assumptions restore through a C cleanup, which runs
;; even where the Scheme after thunks are skipped.
(define p517 (make-parameter 'outer))
(check "parameterize around raising after thunks: the overflow arrives"
       (in-actor (lambda () (parameterize ((p517 'inner)) (raising-afters 3000))))
       'stack-overflow)
(check "and the parameter is restored" (p517) 'outer)
(define x517 (sym-var 'x517))
(check "with-assumptions around raising after thunks: the overflow arrives"
       (in-actor (lambda () (with-assumptions ((x517 positive)) (raising-afters 3000))))
       'stack-overflow)
(check "with-assumptions around raising after thunks: the assumption is removed"
       (equal? (simplify (sqrt (* x517 x517))) (abs x517)) #t)

;; What parameterize keeps doing.
(define conv-calls 0)
(define pc (make-parameter 1 (lambda (v) (set! conv-calls (+ conv-calls 1)) (* v 10))))
(define pc-before (pc))
(set! conv-calls 0)
(check "parameterize converts the new value" (parameterize ((pc 2)) (pc)) 20)
(check "and runs the converter once, not again to restore" conv-calls 1)
(check "the old value is back, unconverted" (pc) pc-before)
(check "restored after a raise"
       (begin (guard (e (#t #f)) (parameterize ((p517 'in)) (raise 'x))) (p517)) 'outer)
(check "restored after an escape"
       (begin (call/cc (lambda (k) (parameterize ((p517 'in)) (k #f)))) (p517)) 'outer)
(check "nested, same parameter"
       (parameterize ((p517 'a)) (list (parameterize ((p517 'b)) (p517)) (p517))) '(b a))
(define (upto n) (let loop ((i (- n 1)) (acc '())) (if (< i 0) acc (loop (- i 1) (cons i acc)))))
(define many (map (lambda (i) (make-parameter i)) (upto 40)))
(check "more than 32 bindings"
       (eval `(parameterize ,(map (lambda (p) (list p 0)) many) (apply + (map (lambda (p) (p)) ',many)))
             (interaction-environment))
       0)
(check "all 40 restored" (apply + (map (lambda (p) (p)) many)) (apply + (upto 40)))
(check "a procedure that is not a parameter object raises, does not crash"
       (guard (e (#t 'raised)) (parameterize ((car 5)) 1)) 'raised)
(check "dynamic-wind with a primitive of the wrong arity raises, does not crash"
       (guard (e (#t 'raised)) (dynamic-wind car (lambda () 1) car)) 'raised)
(define bad-conv (make-parameter 1 (lambda (v) (if (eq? v 'bad) (raise 'no) v))))
(check "a converter that raises changes nothing"
       (begin (guard (e (#t #f)) (parameterize ((p517 'in) (bad-conv 'bad)) 'body)) (list (p517) (bad-conv)))
       '(outer 1))
(define (bad-setter . a) (if (null? a) 0 (error "no")))
(check "a setter that raises: the bindings set before it are restored"
       (begin (guard (e (#t #f)) (parameterize ((p517 'in) (bad-setter 3)) 1)) (p517)) 'outer)
(check "with-assumptions, a variable in two clauses"
       (begin (with-assumptions ((x517 positive) (x517 integer)) #t)
              (equal? (simplify (sqrt (* x517 x517))) (abs x517)))
       #t)

(check "the interpreter works afterwards" (let loop ((i 0)) (if (= i 10) i (loop (+ i 1)))) 10)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
