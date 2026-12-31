;;; #514: compiling nested lambdas took quadratic time, because every form
;;; walked all its enclosing compilers to see whether its head was shadowed.
;;; The checks below compare how the compile time grows when the depth doubles.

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

;; Depths are small because the compiler's stack guard stops at a smaller
;; depth in a Debug build on Linux (plain nests overflow at 16000 there, nests
;; that reference a global at 8000). An absolute time limit does not work
;; across Release, Debug and loaded CI machines, so the checks compare the time
;; to compile a nest of depth n with the time for depth 4n: about 4 for a
;; linear compiler, about 16 for a quadratic one. Each time is the best of 7
;; runs. Measured here, with 8 copies running at once: 5.4 to 6.7 for the fixed
;; compiler and 19 to 39 for the old one; the limit is 11.
(define g 0)
(define (seconds-to-compile form reps)
  (let ((t0 (current-jiffy)))
    (do ((i 0 (+ i 1))) ((= i reps))
      (eval form (interaction-environment)))
    (/ (- (current-jiffy) t0) (jiffies-per-second) 1.0)))
(define (best-of-7 form reps)
  (let loop ((i 0) (best 1e9))
    (if (= i 7) best (loop (+ i 1) (min best (seconds-to-compile form reps))))))
(define (growth make-form n reps)
  (let ((small (make-form n)) (big (make-form (* 4 n))))
    (seconds-to-compile small 1)   ; warm up
    (/ (best-of-7 big reps) (max 1e-6 (best-of-7 small reps)))))

(define (plain-form n) (nest n (lambda (b) (list 'lambda '() b)) 1))
(define (ref-form n)   (nest n (lambda (b) (list 'lambda '() (list 'car b))) 1))
(define (set-form n)   (nest n (lambda (b) (list 'lambda '() (list 'set! 'g b))) 1))

(define plain-growth (growth plain-form 1500 3))
(define ref-growth   (growth ref-form 600 20))
(define set-growth   (growth set-form 600 20))
(display "growth when the depth quadruples: plain ") (display plain-growth)
(display ", global reference ") (display ref-growth)
(display ", global assignment ") (display set-growth) (newline)
(check "nested lambdas: compile time about quadruples when the depth quadruples"
       (< plain-growth 11.0) #t)
(check "a global referenced at every level: compile time about quadruples"
       (< ref-growth 11.0) #t)
(check "a global assigned at every level: compile time about quadruples"
       (< set-growth 11.0) #t)

;; #1052: a long body of distinct globals (or strings, or numbers) compiled
;; in quadratic time: each new constant was compared with every one before it.
(define (names prefix n)
  (let loop ((i 0) (acc '()))
    (if (= i n) acc
        (loop (+ i 1) (cons (string->symbol (string-append prefix (number->string i))) acc)))))
(define (strings n)
  (let loop ((i 0) (acc '()))
    (if (= i n) acc (loop (+ i 1) (cons (string-append "s" (number->string i)) acc)))))
(define (body-form items) (list 'lambda '() (cons 'begin items)))
(define globals-growth (growth (lambda (n) (body-form (names "v" n))) 2000 3))
(define strings-growth (growth (lambda (n) (body-form (strings n))) 2000 3))
(define flonums-growth (growth (lambda (n) (body-form (let loop ((i 0) (acc '())) (if (= i n) acc (loop (+ i 1) (cons (+ i 0.5) acc)))))) 2000 3))
(display "growth when the body quadruples: globals ") (display globals-growth)
(display ", strings ") (display strings-growth)
(display ", flonums ") (display flonums-growth) (newline)
(check "a body of distinct globals: compile time about quadruples" (< globals-growth 11.0) #t)
(check "a body of distinct strings: compile time about quadruples" (< strings-growth 11.0) #t)
(check "a body of distinct flonums: compile time about quadruples" (< flonums-growth 11.0) #t)
;; the index keeps equal constants shared, as the search did
(define (const-share) (list "abc" "abc" 1.5 1.5 'q 'q))
(check "equal constants still work" (const-share) '("abc" "abc" 1.5 1.5 q q))
(check "constants in a long body keep their values"
       ((eval (list 'lambda '() (cons 'list (append (strings 40) (list "s3" 2.5 2.5 "x"))))
              (interaction-environment)))
       (append (strings 40) (list "s3" 2.5 2.5 "x")))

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
