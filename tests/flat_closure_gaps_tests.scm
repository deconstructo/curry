;;; Gaps G2 to G4 of docs/thoughts/flat-closures-2026-12-21.md, section 5.
;;;
;;; Flat closures copy a captured variable's value into the closure. That is
;;; correct only if every variable that is both captured and assigned lives
;;; in a box (#448). Today a closure shares an Upvalue with the variable's
;;; slot, so a variable that should be boxed but is not still works, and only
;;; the box checks below (has-op? ... "BOX_LOCAL") show the gap. The result
;;; checks keep today's behaviour fixed for the switch.
;;;
;;; G2/G3: the loop name of a named let was bound without box_bind, so a
;;;        (set! loop ...) in the body assigned a captured variable that was
;;;        never boxed. Both ways of compiling a named let are covered: the
;;;        usual one, spliced into the enclosing function, and the wrapper
;;;        used near the 256-local limit.
;;; G3:    a local define-record-type: its descriptor's slot is set before
;;;        any accessor captures it.
;;; G4:    every way code is compiled runs the box pass: eval, a library
;;;        body, a macro transformer. All bytecode is compiled through
;;;        compiler_compile or compiler_compile_script, which open a box
;;;        session (checked 2026-12-22: their callers are compile_time_eval,
;;;        vm_eval, main.c's script, -e and REPL paths, and the Jupyter
;;;        kernel).

(import (scheme base) (scheme write) (scheme eval) (scheme repl))

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(define (has-op? proc name)
  (let ((text (disassemble proc)) (n (string-length name)))
    (let loop ((i 0))
      (cond ((> (+ i n) (string-length text)) #f)
            ((string=? (substring text i (+ i n)) name) #t)
            (else (loop (+ i 1)))))))

;; ── G2/G3: named let, the usual (spliced) way ─────────────────────────

;; 1. A loop variable assigned from a closure in the body: an ordinary
;;    parameter of the loop procedure, boxed already.
(define (loop-var-from-closure)
  (let loop ((i 0))
    (define (bump!) (set! i (+ i 1)))
    (bump!) (bump!)
    i))
(check "named let: a loop variable assigned from a closure" (loop-var-from-closure) 2)

;; 2. The loop name assigned in the body. A closure made before the set!
;;    must see the new procedure.
(define (loop-name-assigned)
  (let loop ((i 0))
    (let ((f (lambda (x) (loop x))))
      (if (= i 0)
          (begin (set! loop (lambda (j) (* j 100))) (f 7))
          i))))
(check "named let: the loop name assigned, seen by an earlier closure" (loop-name-assigned) 700)
(check "named let: an assigned loop name is boxed" (has-op? loop-name-assigned "BOX_LOCAL") #t)

;; 3. The same, assigned through a macro: the box pass sees the expansion.
(define-syntax reset-to!
  (syntax-rules () ((_ v e) (set! v e))))
(define (loop-name-assigned-by-macro)
  (let loop ((i 0))
    (let ((f (lambda (x) (loop x))))
      (if (= i 0)
          (begin (reset-to! loop (lambda (j) (+ j 1000))) (f 7))
          i))))
(check "named let: the loop name assigned by a macro" (loop-name-assigned-by-macro) 1007)
(check "named let: a loop name assigned by a macro is boxed"
       (has-op? loop-name-assigned-by-macro "BOX_LOCAL") #t)

;; 4. An ordinary loop pays nothing: no box.
(define (plain-loop n)
  (let loop ((i 0) (acc '()))
    (if (= i n) (reverse acc) (loop (+ i 1) (cons (lambda () i) acc)))))
(check "named let: an ordinary loop" (map (lambda (f) (f)) (plain-loop 3)) '(0 1 2))
(check "named let: an ordinary loop has no box" (has-op? plain-loop "BOX_LOCAL") #f)

;; ── G2: named let, the wrapper used near the 256-local limit ──────────
;; 250 locals in the enclosing function make the compiler use the wrapper
;; (ir_emit.c, local_count + 2 * argc + 2 >= MAX_LOCALS). The wrapper's own
;; parameters are forwarded unboxed (no_box); its loop name must still be
;; boxable.

(define (many-locals-around body)
  (let build ((k 0) (bindings '()))
    (if (= k 250)
        `(lambda () (let ,bindings ,body))
        (build (+ k 1)
               (cons (list (string->symbol (string-append "v" (number->string k))) k)
                     bindings)))))

(define wrapped-loop-var
  (eval (many-locals-around
         '(let loop ((i 0))
            (define (bump!) (set! i (+ i 1)))
            (bump!) (bump!) (bump!)
            (+ i v249)))
        (interaction-environment)))
(check "wrapper: a loop variable assigned from a closure" (wrapped-loop-var) 252)

(define wrapped-loop-name
  (eval (many-locals-around
         '(let loop ((i 0))
            (let ((f (lambda (x) (loop x))))
              (if (= i 0)
                  (begin (set! loop (lambda (j) (* j 10))) (f v3))
                  i))))
        (interaction-environment)))
(check "wrapper: the loop name assigned, seen by an earlier closure" (wrapped-loop-name) 30)
(check "wrapper: an assigned loop name is boxed" (has-op? wrapped-loop-name "BOX_LOCAL") #t)

(define wrapped-plain
  (eval (many-locals-around
         '(let loop ((i 0) (acc 0)) (if (= i 4) (+ acc v0) (loop (+ i 1) (+ acc i)))))
        (interaction-environment)))
(check "wrapper: an ordinary loop" (wrapped-plain) 6)

;; ── G3: a local define-record-type ────────────────────────────────────
;; The descriptor is stored before the accessors that capture it are made,
;; so it needs no box: it is never captured before it is set.
(define (local-records)
  (define-record-type point (make-point x y) point? (x point-x) (y point-y set-point-y!))
  (let* ((p (make-point 1 2))
         (get-y (lambda () (point-y p))))
    (set-point-y! p 5)
    (list (point? p) (point-x p) (get-y) (map point-x (list (make-point 7 0))))))
(check "a local define-record-type, accessors from closures" (local-records) '(#t 1 5 (7)))

;; ── G4: every way code is compiled runs the box pass ──────────────────

;; eval of a form built at run time
(define eval-counter
  (eval '(let ((n 0)) (lambda () (set! n (+ n 1)) n)) (interaction-environment)))
(eval-counter)
(check "eval: a counter" (eval-counter) 2)
;; The box is made by the evaluated let; the closure reads it.
(check "eval: the counter reads a box" (has-op? eval-counter "UNBOX") #t)

;; a library body
(define-library (flat-closure-gaps lib)
  (export lib-counter)
  (import (scheme base))
  (begin
    (define (lib-counter)
      (let ((n 0)) (lambda () (set! n (+ n 1)) n)))))
(import (flat-closure-gaps lib))
(define lc (lib-counter))
(lc)
(check "library body: a counter" (lc) 2)
(check "library body: the counter has a box" (has-op? lib-counter "BOX_LOCAL") #t)

;; a macro transformer: compiled when the macro is defined (compile_time_eval),
;; run at expansion
(define-syntax count-twice
  (lambda (stx)
    (syntax-case stx ()
      ((k) (let* ((n 0) (bump (lambda () (set! n (+ n 1)) n)))
             (bump)
             (bump)
             (datum->syntax (syntax k) n))))))
(check "macro transformer: a captured, assigned variable" (count-twice) 2)

(display "flat_closure_gaps: ") (display pass) (display " passed, ")
(display fail) (display " failed") (newline)
(exit (if (= fail 0) 0 1))
