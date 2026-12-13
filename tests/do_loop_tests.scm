;;; do_loop_tests.scm -- `do` loops compiled as a self-tail-calling closure (#644)
;;;
;;; `do` used to compile to a closure called once that looped with a back jump,
;;; so the JIT's call counter never moved and it stayed in the interpreter. It
;;; is now a closure over its variables that tail-calls itself once per
;;; iteration, like a named let. These tests check that the semantics did not
;;; change: variables are fresh each iteration, inits are evaluated outside the
;;; loop, steps do not see each other's update, and a loop that crosses the
;;; JIT threshold (50 calls) in the middle gives the same answer. Counts go
;;; well past 50 so the compiled code finishes the loop. Run also with
;;; CURRY_JIT=off and CURRY_JIT=force (the second run in CMakeLists.txt).

(import (scheme base) (scheme write) (scheme process-context))

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected)
             (newline)
             (set! fail (+ fail 1)))))

;; sums, the shape of the issue
(check "sum 0..999 (crosses the threshold)"
       (do ((i 0 (+ i 1)) (s 0 (+ s i))) ((= i 1000) s)) 499500)
(check "no step: variable keeps its value"
       (do ((i 0 (+ i 1)) (k 7)) ((= i 200) k)) 7)
(check "no variables"
       (let ((n 0)) (do () ((= n 300) n) (set! n (+ n 1)))) 300)
(check "empty result gives an unspecified value, loop still runs"
       (let ((n 0)) (do ((i 0 (+ i 1))) ((= i 100)) (set! n (+ n i))) n) 4950)
(check "result with several expressions returns the last"
       (do ((i 0 (+ i 1))) ((= i 60) 'a 'b 'c)) 'c)
(check "test true at once: body and steps never run"
       (let ((n 0)) (do ((i 0 (+ i 1))) (#t n) (set! n 99))) 0)

;; steps see the old values of all variables
(check "steps use the previous values (fibonacci)"
       (do ((i 0 (+ i 1)) (a 0 b) (b 1 (+ a b))) ((= i 80) a)) 23416728348467685)
(check "swap"
       (do ((i 0 (+ i 1)) (x 1 y) (y 2 x)) ((= i 101) (list x y))) '(2 1))

;; inits are evaluated outside the loop, and do not see earlier variables (#495)
(define x 10)
(check "init does not see the loop's own variable"
       (do ((x 1 (+ x 1)) (y x (+ y x))) ((= x 60) y)) 1780)
(check "inits evaluated left to right, once"
       (let ((log '()))
         (do ((a (begin (set! log (cons 'a log)) 0) (+ a 1))
              (b (begin (set! log (cons 'b log)) 0) (+ b 1)))
             ((= a 80) (reverse log))))
       '(a b))

;; each iteration binds fresh variables
(check "closures capture that iteration's value"
       (let ((procs '()))
         (do ((i 0 (+ i 1))) ((= i 120)) (set! procs (cons (lambda () i) procs)))
         (list (length procs) ((car procs)) ((list-ref procs 119)) ((list-ref procs 60))))
       '(120 119 0 59))
(check "a captured and assigned variable (boxed) is fresh each iteration"
       (let ((procs '()))
         (do ((i 0 (+ i 1))) ((= i 100))
           (set! procs (cons (lambda () (set! i (+ i 1000)) i) procs)))
         (list ((car procs)) ((car procs)) ((cadr procs))))
       '(1099 2099 1098))
(check "set! on a loop variable changes what the step sees"
       (do ((i 0 (+ i 1))) ((>= i 100) i) (if (= i 10) (set! i 90))) 100)

;; step and body forms that bind locals of their own
(check "a step that is a let"
       (do ((i 0 (+ i 1)) (acc 0 (+ acc (let ((x 1)) x)))) ((= i 150) acc)) 150)
(check "two steps that are lets"
       (do ((i 0 (+ i 1))
            (a 0 (+ a (let ((x 2) (y 3)) (* x y))))
            (b 0 (+ b (let* ((p 1) (q (+ p 1))) q))))
           ((= i 100) (list a b)))
       '(600 200))
(check "a step that is a named let"
       (do ((i 0 (+ i 1)) (s 0 (+ s (let lp ((k 0) (t 0)) (if (= k 3) t (lp (+ k 1) (+ t k))))))) ((= i 100) s))
       300)
(check "a body that is a let"
       (let ((n 0)) (do ((i 0 (+ i 1))) ((= i 100) n) (let ((d (* i 2))) (set! n (+ n d)))))
       9900)

;; nested loops, and do as an argument or in tail position
(check "nested do"
       (do ((i 0 (+ i 1)) (t 0 (+ t (do ((j 0 (+ j 1)) (s 0 (+ s j))) ((= j 100) s))))) ((= i 100) t))
       495000)
(check "do as an argument, with other pending arguments"
       (list (+ 1 (do ((i 0 (+ i 1))) ((= i 80) i)) 2) 'z (do ((i 0 (+ i 2))) ((>= i 100) i)))
       '(83 z 100))
(define (count-to n) (do ((i 0 (+ i 1))) ((= i n) i)))
(check "do in tail position of a procedure, called many times"
       (let loop ((k 0) (t 0)) (if (= k 200) t (loop (+ k 1) (+ t (count-to 5))))) 1000)
(define (tail-do n) (do ((i 0 (+ i 1))) ((= i n) (* n 2))))
(check "do in tail position, result is a tail call" (tail-do 300) 600)
(check "do inside a deeply nested expression"
       (vector-ref (vector 1 (do ((i 0 (+ i 1))) ((= i 90) (+ i 1)))) 1) 91)

;; control flow out of a loop that is already compiled
(check "call/cc escape out of a loop"
       (call/cc (lambda (k) (do ((i 0 (+ i 1))) ((= i 1000) 'done) (if (= i 777) (k i))))) 777)
(check "guard around a raise deep in the loop"
       (guard (e ((symbol? e) (list 'caught e)))
         (do ((i 0 (+ i 1))) ((= i 1000) 'done) (if (= i 500) (raise 'boom))))
       '(caught boom))
(check "an error in a step is reported, and the loop works afterwards"
       (list (guard (e (#t 'err)) (do ((i 0 (+ i 1)) (v 0 (car v))) ((= i 100) v)))
             (do ((i 0 (+ i 1))) ((= i 100) i)))
       '(err 100))
(check "dynamic-wind around a loop that escapes"
       (let ((log '()))
         (call/cc (lambda (k)
           (dynamic-wind (lambda () (set! log (cons 'in log)))
                         (lambda () (do ((i 0 (+ i 1))) ((= i 500)) (if (= i 300) (k 1))))
                         (lambda () (set! log (cons 'out log))))))
         (reverse log))
       '(in out))

;; many variables
(check "ten variables"
       (do ((i 0 (+ i 1)) (a 0 (+ a 1)) (b 0 (+ b 2)) (c 0 (+ c 3)) (d 0 (+ d 4)) (e 0 (+ e 5))
            (f 0 (+ f 6)) (g 0 (+ g 7)) (h 0 (+ h 8)) (j 0 (+ j 9)))
           ((= i 100) (list a b c d e f g h j)))
       '(100 200 300 400 500 600 700 800 900))

;; upvalues: the loop reads and writes variables of the enclosing procedure
(define (counter-loop n)
  (let ((hits 0))
    (do ((i 0 (+ i 1))) ((= i n) hits)
      (if (even? i) (set! hits (+ hits 1))))))
(check "loop updates a variable of the enclosing procedure" (counter-loop 1000) 500)
(check "the same, called again" (counter-loop 10) 5)

;; floating point and strings (the JIT unboxes nothing here, but check types)
(check "flonum accumulator"
       (do ((i 0 (+ i 1)) (s 0.0 (+ s 0.5))) ((= i 200) s)) 100.0)
(check "string builder"
       (string-length (do ((i 0 (+ i 1)) (s "" (string-append s "ab"))) ((= i 100) s))) 200)

;; wrong forms are still reported
(check "malformed result clause"
       (guard (e (#t 'error)) (eval '(do ((i 0 (+ i 1))) 5) (interaction-environment))) 'error)
(check "variable spec without an init"
       (guard (e (#t 'error)) (eval '(do ((i)) (#t 1)) (interaction-environment))) 'error)

(newline)
(display "do_loop: ") (display pass) (display " passed, ")
(display fail) (display " failed") (newline)
(exit (if (= fail 0) 0 1))
