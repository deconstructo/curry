;;; Call profiler: counts must not depend on the level or on how a call ends
;;; (#594). Levels 2 and 3 used to count on exit, so a call that ended by
;;; tail-calling a primitive was lost, and one reached by a tail call was
;;; counted twice. A self tail call (a loop) is deliberately not counted.

(import (scheme base) (scheme write) (scheme process-context)
        (scheme time)
        (curry profiling))

(define failures 0)
(define (check name got expected)
  (unless (equal? got expected)
    (set! failures (+ failures 1))
    (display "FAIL: ") (display name)
    (display " got ") (write got)
    (display " expected ") (write expected) (newline)))

(define (leaf x) x)
(define (to-prim x) (+ x 1))                 ; tail call to a global primitive
(define (to-local-prim f x) (f x))           ; tail call to a local primitive
(define (to-closure x) (leaf x))             ; tail call to a closure
(define (apply-prim x) (apply + (list x)))
(define (apply-closure x) (apply leaf (list x)))
(define (cwv-prim) (call-with-values (lambda () (values 1 2)) +))
(define (cwv-closure) (call-with-values (lambda () 1) leaf))
(define (loop i) (if (> i 0) (loop (- i 1)) i))
(define (thrower) (raise 'boom))
(define (fib n) (if (< n 2) n (+ (fib (- n 1)) (fib (- n 2)))))

;; (calls . ns) recorded for `name` while running thunk at `level`
(define (profile level name thunk)
  (profiler-reset)
  (profiler-start level)
  (thunk)
  (profiler-stop)
  (let ((e (assq name (profiler-report))))
    (if e (cdr e) '(0 . 0))))

(define (times n thunk)
  (lambda () (do ((i 0 (+ i 1))) ((= i n)) (thunk))))

(define (check-calls name sym expected thunk)
  (for-each
    (lambda (level)
      (check (list name sym 'level level)
             (car (profile level sym thunk))
             expected))
    '(1 2 3)))

(check-calls "plain return" 'leaf 5 (times 5 (lambda () (leaf 1) #t)))
(check-calls "recursion" 'fib 177 (lambda () (fib 10) #t))
(check-calls "tail to global primitive" 'to-prim 5
             (times 5 (lambda () (to-prim 1) #t)))
(check-calls "tail to local primitive" 'to-local-prim 5
             (times 5 (lambda () (to-local-prim - 1) #t)))
(check-calls "tail to closure, caller" 'to-closure 5
             (times 5 (lambda () (to-closure 1) #t)))
(check-calls "tail to closure, callee" 'leaf 5
             (times 5 (lambda () (to-closure 1) #t)))
(check-calls "tail apply of primitive" 'apply-prim 5
             (times 5 (lambda () (apply-prim 1) #t)))
(check-calls "tail apply of closure, callee" 'leaf 5
             (times 5 (lambda () (apply-closure 1) #t)))
(check-calls "tail call-with-values of primitive" 'cwv-prim 5
             (times 5 (lambda () (cwv-prim) #t)))
(check-calls "tail call-with-values of closure, callee" 'leaf 5
             (times 5 (lambda () (cwv-closure) #t)))
(check-calls "self tail loop counts once" 'loop 1 (lambda () (loop 50) #t))
(check-calls "called from a primitive" 'leaf 3
             (lambda () (map leaf '(1 2 3)) #t))
(check-calls "left by raise" 'thrower 5
             (times 5 (lambda () (guard (e (#t #f)) (thrower)))))

;; Time is recorded for a procedure that ends in a primitive tail call.
(define (spin) (define v (make-vector 100000 0)) (vector-length v))
(check "time recorded on a primitive tail exit"
       (> (cdr (profile 2 'spin (times 20 (lambda () (spin) #t)))) 0)
       #t)

;; A loop entered from a primitive is timed once, not once by the primitive's
;; caller and again by the VM: its time cannot exceed the time around it.
(define (busy n) (if (> n 0) (busy (- n 1)) n))
(let* ((t0 (current-jiffy))
       (ns (cdr (profile 2 'busy (lambda () (for-each busy '(200000)) #t))))
       (wall (* (- (current-jiffy) t0) (/ 1000000000 (jiffies-per-second)))))
  (check "loop called from a primitive is timed once" (<= ns wall) #t))

;; profiler-reset during a call leaves no entry with time but no calls.
(define (resets) (profiler-reset) 1)
(check "no entry after reset inside a call"
       (profile 2 'resets (lambda () (resets) #t))
       '(0 . 0))

;; A call with the wrong number of arguments is not counted on any path.
(define (two a b) a)
(define (tail-two) (two))
(check-calls "arity error" 'two 0
             (lambda ()
               (guard (e (#t #f)) (two))
               (guard (e (#t #f)) (tail-two))
               (guard (e (#t #f)) (apply two '()))))

;; The procedures made for `do` and `letrec` are not reported (#595), and
;; their time belongs to the procedure they are written in.
(define (do-tail) (do ((i 0 (+ i 1))) ((= i 200000) i)))
(define (do-inner) (do ((i 0 (+ i 1))) ((= i 200000))) 1)
(define (with-defines n)
  (define (helper x) x)
  (if (= n 0) (helper n) (with-defines (- n 1))))

(define (names level thunk)
  (profiler-reset)
  (profiler-start level)
  (thunk)
  (profiler-stop)
  (map car (profiler-report)))

(for-each
  (lambda (level)
    (for-each
      (lambda (thunk)
        (for-each
          (lambda (internal)
            (check (list "not reported" internal level)
                   (memq internal (names level thunk))
                   #f))
          (list (string->symbol "<do>") (string->symbol "<letrec>"))))
      (list do-tail do-inner (lambda () (with-defines 3)))))
  '(1 2 3))

(check-calls "do in tail position" 'do-tail 1 (lambda () (do-tail) #t))
(check-calls "do not in tail position" 'do-inner 1 (lambda () (do-inner) #t))
(check-calls "self tail call past internal defines" 'with-defines 1
             (lambda () (with-defines 3) #t))

;; The loop is most of the elapsed time, so a procedure that is charged it has
;; far more than a tenth; one that is not has almost none. The wide margin
;; allows for a busy machine.
(for-each
  (lambda (name proc)
    (let* ((t0 (current-jiffy))
           (ns (cdr (profile 2 name (lambda () (proc) #t))))
           (wall (* (- (current-jiffy) t0)
                    (/ 1000000000 (jiffies-per-second)))))
      (check (list "loop time charged to" name) (> ns (/ wall 10)) #t)))
  '(do-tail do-inner)
  (list do-tail do-inner))

;; Switching profiling on or off while frames are live (#623). A frame records
;; whether it is profiled only when its call begins, so frames begun with
;; profiling off must unwind without being charged, and frames left over from
;; an earlier profiled run must not be mistaken for profiled ones.
(define (deep n thunk) (if (= n 0) (thunk) (+ 1 (deep (- n 1) thunk))))
(profiler-reset)
(profiler-start 2)                       ; leave profiled frames in the stack
(deep 50 (lambda () (fib 5)))
(profiler-stop)
(profiler-reset)
(deep 50 (lambda ()                      ; profiling off while these 50 begin
           (profiler-start 2)
           (fib 10)
           (profiler-stop)
           0))
(let ((e (assq 'deep (profiler-report))))
  (check "frames begun with profiling off are not charged" (if e (car (cdr e)) 0) 0))
(let ((e (assq 'fib (profiler-report))))
  (check "calls made while profiling are counted" (if e (car (cdr e)) 0) 177))

(if (= failures 0)
    (begin (display "profiler tests passed") (newline))
    (exit 1))
