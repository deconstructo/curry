;; Full (multi-shot) continuations, prototype: call/cc-full copies the VM's
;; frames and value stack, so a continuation can be entered more than once.
;; Design: docs/thoughts/full-continuations-design-2026-12-19.md
;;
;; call-with-values, map, for-each and apply are still C frames, so a capture
;; or call through them is refused until they move into the VM.
;; What the prototype covers: capture and call in the outermost vm_run, with
;; no native (JIT) frame on the stack. Everything else raises
;; continuation-expired with a message naming the limit. Every assigned local
;; is boxed (compiler.c), because the copy restores unboxed stack slots.

;; CURRY_JIT=force compiles every function to native code, and a native frame
;; under a capture is not supported yet (see the design note), so skip there.
(when (equal? (get-environment-variable "CURRY_JIT") "force")
  (display "skipped: native frames are not supported yet") (newline)
  (exit 0))

(define pass 0) (define fail 0)
(define (check name got want)
  (if (equal? got want) (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display name) (display " got ") (write got)
             (display " expected ") (write want) (newline))))

;; re-enter twice; a set! local keeps its value across re-entry
(define (t1)
  (let ((k #f) (n 0) (log '()))
    (let ((v (call/cc-full (lambda (c) (set! k c) 0))))
      (set! log (cons v log))
      (set! n (+ n 1))
      (if (< n 3) (k n))
      (reverse log))))
(check "re-enter twice" (t1) '(0 1 2))

;; internal define, assigned, not captured
(define (t2)
  (define k #f)
  (define x 10)
  (let ((v (call/cc-full (lambda (c) (set! k c) 0))))
    (set! x (+ x 1))
    (if (< v 2) (k (+ v 1)))
    (list v x)))
(check "internal define and set!" (t2) '(2 13))

;; closures made before re-entry share the variable
(define (t3)
  (let ((k #f) (count 0) (fs '()))
    (let ((v (call/cc-full (lambda (c) (set! k c) 0))))
      (set! fs (cons (lambda () (set! count (+ count 1)) count) fs))
      (if (< v 2) (k (+ v 1)))
      (map (lambda (f) (f)) fs))))
(check "shared box" (t3) '(1 2 3))

;; capture below several non-tail frames
(define (t4)
  (let ((k #f) (hits 0))
    (let ((r (+ 1000 (let loop ((i 0))
                       (if (< i 3) (+ 1 (loop (+ i 1)))
                           (call/cc-full (lambda (c) (set! k c) 0)))))))
      (set! hits (+ hits 1))
      (if (< hits 3) (k hits) (list r hits)))))
(check "deep frames" (t4) '(1005 3))

;; capture in tail position of a procedure: the continuation is its return
(define (t5)
  (let ((k #f) (n 0))
    (let ((v (let () (call/cc-full (lambda (c) (set! k c) 'first)))))
      (set! n (+ n 1))
      (if (< n 3) (k n) (list v n)))))
(check "tail position capture" (t5) '(2 3))

;; through a C frame: refused, not a crash
(define (through-map) (map (lambda (x) (call/cc-full (lambda (c) c))) '(1 2)))
(check "refused through map"
       (guard (e (#t (and (error-object? e) 'refused))) (through-map)) 'refused)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1))
