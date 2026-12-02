;;; tests/conditions_tests.scm — CL-style condition system tests
;;;
;;; Run: ./build/curry tests/conditions_tests.scm
;;;
;;; Covers: condition creation and hierarchy, signal (non-unwinding),
;;; handler-bind + invoke-restart, with-restarts, handler-case,
;;; ignore-errors, multi-level hierarchy matching, nested with-restarts.

(import (curry conditions))

(define pass 0)
(define fail 0)

(define-syntax check
  (syntax-rules ()
    ((_ desc expr expected)
     (let ((got expr))
       (if (equal? got expected)
           (begin (set! pass (+ pass 1)))
           (begin
             (set! fail (+ fail 1))
             (display "FAIL: ") (display desc) (newline)
             (display "  expected: ") (display expected) (newline)
             (display "  got:      ") (display got) (newline)))))))

;;; ---- Condition creation ----

(define c1 (make-condition 'math-error
              (list (cons 'expr '(/ 1 0)))
              "division by zero"))

(check "condition?"            (condition? c1)                   #t)
(check "condition-type"        (condition-type c1)               'math-error)
(check "condition-message"     (condition-message c1)            "division by zero")
(check "condition-field"       (condition-field c1 'expr)        '(/ 1 0))
(check "non-condition"         (condition? 42)                   #f)

;;; ---- Hierarchy ----

(define c2 (make-condition 'singular-matrix '() "singular"))

(check "is-a? direct"          (condition-is-a? c2 'singular-matrix) #t)
(check "is-a? parent"          (condition-is-a? c2 'math-error)      #t)
(check "is-a? grandparent"     (condition-is-a? c2 'error)           #t)
(check "is-a? root"            (condition-is-a? c2 'condition)       #t)
(check "is-a? unrelated"       (condition-is-a? c2 'warning)         #f)

;;; ---- T_ERROR objects also match 'error ----

(check "error-obj is-a? error"
  (guard (e (#t (condition-is-a? e 'error)))
    (error "boom"))
  #t)

;;; ---- signal (non-unwinding) ----

(define log '())
(handler-bind
  (('gc-pressure (lambda (c)
      (set! log (cons 'pressure log)))))
  (signal (make-condition 'gc-pressure '() "heap"))
  (set! log (cons 'after-signal log)))

(check "signal: handler called"      (member 'pressure log)     '(pressure))
(check "signal: execution continues" (member 'after-signal log) '(after-signal pressure))

;;; ---- handler-bind: multiple handlers, type matching ----

(define hb-log '())
(handler-bind
  (('warning    (lambda (c) (set! hb-log (cons 'warning-h  hb-log))))
   ('gc-pressure (lambda (c) (set! hb-log (cons 'pressure-h hb-log)))))
  (signal (make-condition 'gc-pressure '() "full")))

; gc-pressure is-a warning, so BOTH handlers fire
(check "handler-bind: specific handler fired" (member 'pressure-h hb-log) '(pressure-h))
(check "handler-bind: parent fires too"       (member 'warning-h  hb-log) '(warning-h pressure-h))

; unrelated type handler should NOT fire
(define hb-log2 '())
(handler-bind
  (('math-error (lambda (c) (set! hb-log2 (cons 'math-h hb-log2)))))
  (signal (make-condition 'gc-pressure '() "full")))
(check "handler-bind: unrelated type not fired" hb-log2 '())

;;; ---- with-restarts + invoke-restart ----

(define r1
  (with-restarts ((use-zero "Return zero" 0)
                  (use-one  "Return one"  1))
    (invoke-restart 'use-zero)))
(check "invoke-restart use-zero" r1 0)

(define r2
  (with-restarts ((use-zero "Return zero" 0)
                  (use-one  "Return one"  1))
    (invoke-restart 'use-one)))
(check "invoke-restart use-one" r2 1)

;;; handler-bind + with-restarts (the CL recovery pattern)

(define recovered
  (with-restarts
    ((use-pseudoinverse "Use pseudoinverse" 'pseudo)
     (use-identity      "Use identity"      'id))
    (handler-bind
      (('math-error (lambda (c)
          (invoke-restart 'use-pseudoinverse))))
      (condition-error 'math-error '() "singular matrix"))))
(check "handler-bind + invoke-restart" recovered 'pseudo)

;;; handler not invoked if type doesn't match

(define hb-fired #f)
(handler-bind
  (('warning (lambda (c) (set! hb-fired #t))))
  (with-restarts ((use-zero "zero" 0))
    (handler-bind
      (('math-error (lambda (c) (invoke-restart 'use-zero))))
      (condition-error 'math-error '() "oops"))))
(check "warning handler not fired for math-error" hb-fired #f)

;;; ---- handler-case ----

(define hc1
  (handler-case
    (condition-error 'math-error '() "bad math")
    ((math-error c) (string-append "caught: " (condition-message c)))))
(check "handler-case: direct match"
  hc1 "caught: bad math")

(define hc2
  (handler-case
    (condition-error 'singular-matrix '() "M")
    ((singular-matrix c) 'singular)
    ((math-error      c) 'math)
    ((error           c) 'error-level)))
(check "handler-case: most specific wins" hc2 'singular)

(define hc3
  (handler-case
    (condition-error 'singular-matrix '() "M")
    ((math-error c) 'math)      ; parent type — should catch
    ((error      c) 'error-level)))
(check "handler-case: parent type catches child" hc3 'math)

(define hc4
  (handler-case
    42                          ; no exception raised
    ((math-error c) 'never)))
(check "handler-case: no exception = normal return" hc4 42)

;;; ---- ignore-errors ----
;;; (define-values not yet in curry — use call-with-values)

(define v1 #f) (define e1 #f)
(call-with-values
  (lambda () (ignore-errors 99))
  (lambda (v e) (set! v1 v) (set! e1 e)))
(check "ignore-errors: success value"     v1  99)
(check "ignore-errors: success no-error"  e1  #f)

(define v2 #f) (define e2 #f)
(call-with-values
  (lambda () (ignore-errors (condition-error 'math-error '() "oops")))
  (lambda (v e) (set! v2 v) (set! e2 e)))
(check "ignore-errors: error value"     v2 #f)
(check "ignore-errors: error is cond?"  (condition? e2) #t)

;;; ---- nested with-restarts ----

(define nested
  (with-restarts ((outer "outer" 'outer-val))
    (with-restarts ((inner "inner" 'inner-val))
      (invoke-restart 'outer))))     ; invoke outer from inner context
(check "nested with-restarts: invoke outer from inner" nested 'outer-val)

;;; ---- find-restart ----

(define fr-result #f)
(with-restarts ((find-me "find me" 99))
  (set! fr-result (find-restart 'find-me)))
(check "find-restart: found inside frame"  (restart? fr-result) #t)
(check "find-restart: correct name"        (restart-name fr-result) 'find-me)
(check "find-restart: outside frame = #f"  (find-restart 'find-me) #f)

;;; ---- condition-backtrace on a real VM-raised error ----

(define (bt-inner x) (car x))
(define (bt-outer x) (bt-inner x))

(define bt-result #f)
(call/cc (lambda (k)
  (with-exception-handler
    (lambda (e) (set! bt-result (condition-backtrace e)) (k #f))
    (lambda () (bt-outer 5)))))

(check "condition-backtrace: non-empty for VM error"
       (pair? bt-result) #t)
(check "condition-backtrace: innermost frame name"
       (car (car bt-result)) "bt-inner")
(check "condition-backtrace: frame is (name file line)"
       (length (car bt-result)) 3)
(check "condition-backtrace: line is a fixnum"
       (integer? (caddr (car bt-result))) #t)

;;; error-object? conditions from (error ...) also carry a backtrace
(define (bt-error-fn) (error "boom" 1 2))
(define bt-err-result #f)
(call/cc (lambda (k)
  (with-exception-handler
    (lambda (e) (set! bt-err-result (condition-backtrace e)) (k #f))
    (lambda () (bt-error-fn)))))
(check "condition-backtrace: (error ...) also captured"
       (pair? bt-err-result) #t)

;;; ---- error codes ----

(define (code-of thunk)
  (call/cc (lambda (k)
    (with-exception-handler
      (lambda (e) (k (error-object-code e)))
      thunk))))

(check "code: wrong-type-argument (car)"
       (code-of (lambda () (car 5))) 'wrong-type-argument)
(check "code: wrong-type-argument (vector-ref not a vector)"
       (code-of (lambda () (vector-ref 5 0))) 'wrong-type-argument)
(check "code: unbound-variable"
       (code-of (lambda () (eval 'totally-unbound-xyz (interaction-environment))))
       'unbound-variable)
(check "code: not-a-procedure"
       (code-of (lambda () (5 6))) 'not-a-procedure)
(check "code: wrong-number-of-arguments (primitive, too few)"
       (code-of (lambda () (cons 1))) 'wrong-number-of-arguments)
(check "code: wrong-number-of-arguments (primitive, too many)"
       (code-of (lambda () (cons 1 2 3))) 'wrong-number-of-arguments)
(check "code: division-by-zero (/)"
       (code-of (lambda () (/ 1 0))) 'division-by-zero)
(check "code: division-by-zero (quotient)"
       (code-of (lambda () (quotient 5 0))) 'division-by-zero)
(check "code: division-by-zero (remainder)"
       (code-of (lambda () (remainder 5 0))) 'division-by-zero)
(check "code: division-by-zero (modulo)"
       (code-of (lambda () (modulo 5 0))) 'division-by-zero)
(check "code: index-out-of-range (vector-ref)"
       (code-of (lambda () (vector-ref (vector 1 2 3) 10))) 'index-out-of-range)
(check "code: index-out-of-range (substring)"
       (code-of (lambda () (substring "hi" 0 5))) 'index-out-of-range)
(check "code: uncoded site returns #f"
       (code-of (lambda () (error "plain user error"))) #f)
(check "condition-code matches error-object-code"
       (call/cc (lambda (k)
         (with-exception-handler
           (lambda (e) (k (condition-code e)))
           (lambda () (car 5)))))
       'wrong-type-argument)

;;; ---- A handler that raises; stack overflow under handler-bind (#523) ----

(import (curry sync))
(define (code523 e) (if (error-object? e) (error-object-code e) e))

;; A handler that raises: the new condition goes to the handlers outside it,
;; and the handler is not called again with its own condition.
(define inner-calls 0)
(define outer-seen #f)
(check "a raising handler is not called again; the outer handler sees the new condition"
       (guard (e (#t (list 'caught (error-object-message e))))
         (handler-bind (('error (lambda (c) (set! outer-seen (error-object-message c)) #f)))
           (handler-bind (('error (lambda (c) (set! inner-calls (+ inner-calls 1)) (error "from handler"))))
             (error "original"))))
       '(caught "from handler"))
(check "the raising handler ran once" inner-calls 1)
(check "the outer handler saw the handler's condition" outer-seen "from handler")

;; The chain is whole again after the raise lands: a guard inside the
;; handler-bind keeps the handler-bind's handler for later conditions.
(define later-hits 0)
(check "after a raising handler is caught inside the handler-bind, its handler is still bound"
       (handler-bind (('error (lambda (c) (set! later-hits (+ later-hits 1)) (error "again"))))
         (guard (e (#t #f)) (error "first"))
         (guard (e (#t #f)) (error "second"))
         later-hits)
       2)

;; The outer handlers see a raising handler's condition once, not twice
;; (2^n calls for n nested raising handlers before), also when they allocate
;; heavily while the raise is in progress.
(define outer-count 0)
(guard (e (#t #f))
  (handler-bind (('error (lambda (c) (set! outer-count (+ outer-count 1)) #f)))
    (handler-bind (('error (lambda (c) (error "from handler"))))
      (error "original"))))
;; The inner handler raises before the walk reaches the outer one, so the
;; outer handler sees only the handler's condition.
(check "the outer handler runs once for a raising inner handler" outer-count 1)
(define (nest-raising n thunk)
  (if (= n 0) (thunk)
      (handler-bind (('error (lambda (c) (error "level")))) (nest-raising (- n 1) thunk))))
(define calls 0)
(check "20 nested raising handlers finish (were 2^20 calls)"
       (guard (e (#t 'caught))
         (handler-bind (('error (lambda (c) (set! calls (+ calls 1)) #f)))
           (nest-raising 20 (lambda () (error "x")))))
       'caught)
(check "and the outermost handler ran once" calls 1)
(define (churn) (let loop ((i 0)) (when (< i 100000) (make-vector 8 i) (loop (+ i 1)))))
(check "an outer handler that allocates heavily while a handler's raise is on its way"
       (guard (e (#t 'caught))
         (handler-bind (('error (lambda (c) (churn) (gc) (churn) #f)))
           (nest-raising 10 (lambda () (error "x")))))
       'caught)

;; Each of these was a segmentation fault: a handler called at the raise point
;; of a stack overflow overflowed again, one level deeper each time. Run on
;; an actor thread, whose stack size is fixed (ctest raises the process limit).
(define (in-actor thunk)
  (let ((sem (make-semaphore 0)) (result #f))
    (spawn (lambda () (set! result (guard (e (#t (code523 e))) (thunk))) (sem-post! sem)))
    (sem-wait! sem)
    result))
(define (deep-apply n) (+ 1 (apply deep-apply (list n))))
(check "handler-bind around a C-stack overflow"
       (in-actor (lambda () (handler-bind (('error (lambda (c) #f))) (deep-apply 0))))
       'stack-overflow)
(define (nested-binds n)
  (handler-bind (('error (lambda (c) #f)))
    (if (= n 0) (error "x") (nested-binds (- n 1)))))
(check "many nested handler-binds and one error"
       (and (memq (in-actor (lambda () (nested-binds 3000))) '(stack-overflow #f)) #t)
       #t)
(define (binds-with-raising-afters n)
  (handler-bind (('error (lambda (c) #f)))
    (dynamic-wind (lambda () #f)
                  (lambda () (if (= n 0) (error "x") (binds-with-raising-afters (- n 1))))
                  (lambda () (error "after")))))
(check "handler-bind with raising after thunks"
       (in-actor (lambda () (binds-with-raising-afters 3000)))
       'stack-overflow)
(check "a restart still works after these"
       (with-restarts ((use-zero "Return zero" 0))
         (handler-bind (('error (lambda (c) (invoke-restart 'use-zero))))
           (error "boom")))
       0)

;;; ---- Summary ----

(newline)
(display pass) (display " passed, ")
(display fail) (display " failed")
(newline)
(when (> fail 0) (error "condition tests failed"))
