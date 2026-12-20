;; Full continuations through native (JIT) frames: step 4 of
;; docs/thoughts/full-continuations-design-2026-12-19.md.
;;
;; A capture and a re-entry may have native frames and nested vm_runs of plain
;; call plumbing (bcjit_call, apply_arr, jit_invoke) under them. Capture copies
;; them like any frame; entering a continuation from deeper in the C stack
;; abandons that plumbing with a longjmp to the outermost vm_run and resumes
;; every restored frame in the interpreter, where a frame that was made from
;; C removes its caller's pending operands when it returns (FRAME_FIXUP).
;;
;; This file must pass the same with CURRY_JIT=off, the default (functions
;; compile after 50 calls) and CURRY_JIT=force (everything is native).
;; Each "warm" call below pushes a function past the threshold, so the later
;; checks run it as native code in the default mode; the jit-compiled? checks
;; make sure that really happened when a JIT is there and not turned off.
;; Several checks re-enter from a later top-level form, because a
;; continuation covers the rest of its own form.

(define pass 0) (define fail 0)
(define (check name got want)
  (if (equal? got want) (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display name) (display " got ") (write got)
             (display " expected ") (write want) (newline))))

(define jit-wanted
  (and (not (equal? (get-environment-variable "CURRY_JIT") "off"))
       (guard (e (#t #f)) (curry-llvm-available?))))
(define (check-native name f)
  (if jit-wanted (check name (jit-compiled? f) #t)))
(define (range from n) (let loop ((i (- n 1)) (acc '())) (if (< i 0) acc (loop (- i 1) (cons (+ from i) acc))))) 
(define (warm f n) (if (> n 0) (begin (f) (warm f (- n 1)))))

;; 1. A generator that runs long enough for every function in it to be native.
(define g-return #f) (define g-resume #f)
(define (g-walk l)
  (if (pair? l)
      (begin (call/cc-full (lambda (k) (set! g-resume k) (g-return (car l))))
             (g-walk (cdr l)))))
(define (g-next lst)
  (call/cc-full
    (lambda (r)
      (set! g-return r)
      (if g-resume (g-resume #f) (begin (g-walk lst) (g-return 'done))))))
(define (g-sum n lst) (let loop ((i 0) (acc 0)) (if (= i n) acc (loop (+ i 1) (+ acc (g-next lst))))))
(check "generator, 400 elements" (g-sum 400 (range 0 400)) (apply + (range 0 400)))
(check-native "the generator's walker became native" g-walk)
(check "the generator ends" (g-next '()) 'done)

;; 2. Multi-shot: one frame re-entered several times; the counter is assigned
;; and the function has a call, so it is boxed.
(define (count-to n)
  (let ((i 0) (k #f))
    (call/cc-full (lambda (c) (set! k c)))
    (set! i (+ i 1))
    (if (< i n) (k #f))
    i))
(check "re-enter a frame 5 times" (count-to 5) 5)
(warm (lambda () (count-to 2)) 100)
(check-native "count-to became native" count-to)
(check "re-enter a native frame 7 times" (count-to 7) 7)

;; 3. A capture under native recursion, entered from a later form.
(define saved #f)
(define (deep n) (if (= n 0) (call/cc-full (lambda (k) (set! saved k) 0)) (+ 1 (deep (- n 1)))))
(warm (lambda () (deep 10)) 100)
(check-native "deep became native" deep)
(define cnt3 0)
(define r3 (deep 30))
(set! cnt3 (+ cnt3 1))
(if (= cnt3 1) (saved 100))
(check "30 native frames restored and returned through" r3 130)

;; 4. A full continuation called from native code.
(define (call-it k v) (+ 1 (k v)))
(warm (lambda () (call-it (lambda (x) x) 1)) 100)
(check-native "call-it became native" call-it)
(define (t4)
  (let ((r (call/cc-full (lambda (k) k))))
    (if (procedure? r) (call-it r 41) r)))
(check "enter a continuation from a native function" (t4) 41)

;; 5. Capture in tail position of a function that has a C caller (native).
(define (tail-cap) (call/cc-full (lambda (k) (set! saved k) 5)))
(warm tail-cap 100)
(check-native "tail-cap became native" tail-cap)
(define cnt5 0)
(define r5 (+ 1 (tail-cap)))
(set! cnt5 (+ cnt5 1))
(if (= cnt5 1) (saved 10))
(check "native tail capture, re-entered" r5 11)

;; 6. Native code calls a function the JIT refuses (it uses apply), so that
;; function runs in a nested vm_run, and the capture is made in it.
(define (cold) (let ((z (apply + '(0)))) (call/cc-full (lambda (k) (set! saved k) z))))
(define (hot) (+ 1 (cold)))
(warm hot 100)
(check-native "hot became native" hot)
(if jit-wanted (check "cold is refused by the JIT" (string? (jit-refusal-reason cold)) #t))
(define cnt6 0)
(define r6 (hot))
(set! cnt6 (+ cnt6 1))
(if (= cnt6 1) (saved 41))
(check "capture in a nested vm_run under native code" r6 42)

;; 7. The same, with the capture in tail position of the cold function.
(define (cold-tail) (let ((z (apply + '(0)))) (call/cc-full (lambda (k) (set! saved k) 5))))
(define (hot-tail) (+ 1 (cold-tail)))
(warm hot-tail 100)
(define cnt7 0)
(define r7 (hot-tail))
(set! cnt7 (+ cnt7 1))
(if (= cnt7 1) (saved 9))
(check "tail capture in a nested vm_run, re-entered" r7 10)

;; 9. A restored native frame whose caller is waiting on a TAIL call: the caller
;; returns the value too (pop_frame's fixup loop). `cold9` is refused by the JIT
;; (apply) and tail-calls the native `hot9`, which captures in a non-tail position.
(define saved9 #f)
(define (hot9) (+ 1 (call/cc-full (lambda (k) (set! saved9 k) 1))))
(define (cold9) (apply + '(0)) (hot9))
(warm hot9 100)
(check-native "hot9 became native" hot9)
(warm cold9 100)
(if jit-wanted (check "cold9 is refused by the JIT" (string? (jit-refusal-reason cold9)) #t))
(define cnt9 0)
(define r9 (+ 100 (cold9)))
(set! cnt9 (+ cnt9 1))
(if (= cnt9 1) (saved9 6))
(check "restored native frame under a tail-calling caller" r9 107)
;; Two such callers in a chain.
(define (cold9b) (apply + '(0)) (cold9))
(define cnt9b 0)
(define r9b (+ 1000 (cold9b)))
(set! cnt9b (+ cnt9b 1))
(if (= cnt9b 1) (saved9 7))
(check "restored native frame under a chain of tail-calling callers" r9b 1008)

;; 8. Backtracking with a search that runs well past the JIT threshold.
(define fail-stack '())
(define (fail!) (if (null? fail-stack) (error "no more choices")
                    (let ((k (car fail-stack))) (set! fail-stack (cdr fail-stack)) (k k))))
(define (amb-list choices)
  (let ((cc (call/cc-full (lambda (c) c))))
    (if (null? choices) (fail!)
        (let ((choice (car choices)))
          (set! choices (cdr choices))
          (set! fail-stack (cons cc fail-stack))
          choice))))
(define (t-amb)
  (set! fail-stack '())
  (let* ((a (amb-list (range 1 30)))
         (b (amb-list (range 1 30))))
    (if (not (and (< a b) (= (+ a b) 47) (= (* a b) 546))) (fail!))
    (list a b)))
(check "amb over 900 pairs finds sum 47 and product 546" (t-amb) '(21 26))

;; #831: a loop that leaves through call/cc-full on every pass must not grow
;; the frame stack. Once the loop is native, a tail call from a frame resumed
;; out of a copy used to keep that frame while the native call ran, so each
;; escape added a frame, each capture copied a longer stack, and the loop was
;; quadratic (200000 passes took six minutes). It finishes in well under a
;; second now; the pass count is high enough that growth runs out of frames
;; or of patience.
(define (loop-escape-full) (call/cc-full (lambda (k) (+ 1 (k 5)))))
(define (escape-loop n)
  (let loop ((i 0) (sum 0))
    (if (< i n) (loop (+ i 1) (+ sum (loop-escape-full))) sum)))
(check "escape loop, warm-up" (escape-loop 100) 500)
(check "escape loop, 100000 passes" (escape-loop 100000) 500000)
(define (escape-loop-unit n)       ; the same, with a thunk call per pass
  (let loop ((i 0)) (if (< i n) (begin (loop-escape-full) (loop (+ i 1))) i)))
(check "escape loop with a body, 100000 passes" (escape-loop-unit 100000) 100000)

;; the same through two global functions that tail-call each other
;; (OP_TAIL_CALL_GLOBAL, not the named-let self call above)
(define (ping i n) (if (< i n) (begin (loop-escape-full) (pong (+ i 1) n)) i))
(define (pong i n) (if (< i n) (begin (loop-escape-full) (ping (+ i 1) n)) i))
(check "ping-pong warm-up" (ping 0 100) 100)
(check "ping-pong escape loop, 100000 passes" (ping 0 100000) 100000)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1))
