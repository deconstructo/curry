;;; #514: compiling nested lambdas took quadratic time, because every form
;;; walked all its enclosing compilers to see whether its head was shadowed.
;;; The checks below time repeated compiles of nests that the old code needs
;;; several seconds for and the new code well under one second.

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
;; that reference a global at 8000). Each form is compiled several times, so a
;; quadratic compiler is clearly slower than a linear one even at this size.
(define g 0)
(define (seconds-to-compile form reps)
  (let ((t0 (current-jiffy)))
    (do ((i 0 (+ i 1))) ((= i reps))
      (eval form (interaction-environment)))
    (/ (- (current-jiffy) t0) (jiffies-per-second) 1.0)))

;; Before the fix: 1.7 s per compile of this form, 0.01 s after.
(define plain-form (nest 6000 (lambda (b) (list 'lambda '() b)) 1))
(check "6000 nested lambdas compile 4 times in under 2 s"
       (< (seconds-to-compile plain-form 4) 2.0) #t)

;; A global referenced or assigned at every level also walked every enclosing
;; compiler (resolve_upvalue, box_mark_assigned). Before the fix: 0.04 s and
;; 0.08 s per compile of these, 0.003 s after.
(define ref-form (nest 2500 (lambda (b) (list 'lambda '() (list 'car b))) 1))
(define set-form (nest 2500 (lambda (b) (list 'lambda '() (list 'set! 'g b))) 1))
(check "2500 levels with a global reference compile 100 times in under 2 s"
       (< (seconds-to-compile ref-form 100) 2.0) #t)
(check "2500 levels with a global assignment compile 100 times in under 2 s"
       (< (seconds-to-compile set-form 100) 2.0) #t)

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
