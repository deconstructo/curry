;;; #514: compiling nested lambdas took quadratic time, because every form
;;; walked all its enclosing compilers to see whether its head was shadowed.
;;; Depth 64000 took 37 s before the fix and about 0.1 s after; the test has a
;;; time limit in tests/CMakeLists.txt that the old code exceeds.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(define (nest n f x) (if (= n 0) x (nest (- n 1) f (f x))))

(define deep (nest 64000 (lambda (b) (list 'lambda '() b)) 1))
(check "a 64000-deep nest of lambdas compiles"
       (procedure? (eval deep (interaction-environment))) #t)

;; A global referenced or assigned at every level used to walk all enclosing
;; compilers too (resolve_upvalue, box_mark_assigned). Depth 30000 took about
;; 6 s before the fix and under 0.1 s after, so a 2 s limit tells them apart.
(define g 0)
(define (seconds-to-compile form)
  (let ((t0 (current-jiffy)))
    (eval form (interaction-environment))
    (/ (- (current-jiffy) t0) (jiffies-per-second) 1.0)))
(define ref-form (nest 30000 (lambda (b) (list 'lambda '() (list 'car b))) 1))
(define set-form (nest 30000 (lambda (b) (list 'lambda '() (list 'set! 'g b))) 1))
(check "a global referenced at every one of 30000 levels compiles in under 2 s"
       (< (seconds-to-compile ref-form) 2.0) #t)
(check "a global assigned at every one of 30000 levels compiles in under 2 s"
       (< (seconds-to-compile set-form) 2.0) #t)

;; A name that is bound as a local must still hide a special form, also after
;; the compiler has seen it used as a plain head many times.
(define (use-when-as-form x) (when x 1))
(define (use-when-as-local when) (when 5))
(check "when as a special form" (use-when-as-form #t) 1)
(check "when as a local, after the form was compiled"
       (use-when-as-local (lambda (x) (* x 2))) 10)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
