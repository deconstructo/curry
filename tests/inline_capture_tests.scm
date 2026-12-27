;;; The local inliner (Tier 2.3 internal defines, Tier 2.4 let-bound
;;; lambdas) splices a known lambda's body into the call site. The body was
;;; checked closed where the lambda was defined (its free names were
;;; globals there); a local of the same name between the definition and the
;;; call must not capture them (#558). The call site checks again and
;;; leaves such a call a real call.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(define (contains? s sub)
  (let ((n (string-length s)) (m (string-length sub)))
    (let loop ((i 0))
      (cond ((> (+ i m) n) #f)
            ((string=? (substring s i (+ i m)) sub) #t)
            (else (loop (+ i 1)))))))

(define (gg) 'global-proc)
(define gv 'global-value)

;; 1. The issue's examples.
(check "let-bound lambda, shadowed global procedure"
       (let ((f (lambda () (gg)))) (let ((gg (lambda () 'local))) (f)))
       'global-proc)
(check "let-bound lambda, shadowed global variable"
       (let ((f (lambda () gv))) (let ((gv 5)) (f)))
       'global-value)
(define (h1) (define (f) (gg)) (let ((gg (lambda () 'local))) (f)))
(check "internal define, shadowed global procedure" (h1) 'global-proc)

;; 2. Other binders at the call site: a lambda parameter, do, let*,
;;    letrec, named let, a nested internal define.
(define (h2) (define (f) gv) ((lambda (gv) (f)) 'param))
(check "lambda parameter at the call site" (h2) 'global-value)
(define (h3) (define (f) gv) (do ((gv 0 (+ gv 1)) (r #f (f))) ((= gv 2) r)))
(check "do variable at the call site" (h3) 'global-value)
(define (h4) (define (f) gv) (let* ((a 1) (gv 2)) (f)))
(check "let* at the call site" (h4) 'global-value)
(define (h5) (define (f) gv) (letrec ((gv 3)) (f)))
(check "letrec at the call site" (h5) 'global-value)
(define (h6) (define (f) gv) (let gv ((i 0)) (if (= i 1) (f) (gv (+ i 1)))))
(check "named let at the call site" (h6) 'global-value)
(define (h7) (define (f) gv) (let () (define gv 'inner) (f)))
(check "internal define at the call site" (h7) 'global-value)

;; 3. Arguments, a nested lambda in the body, set! of a global.
(define (h8) (define (f x) (list x gv)) (let ((gv 'local)) (f gv)))
(check "argument uses the local, body the global" (h8) '(local global-value))
(define (h9) (define (f) (lambda () gv)) (let ((gv 'local)) ((f))))
(check "nested lambda in the body" (h9) 'global-value)
(define counter 0)
(define (h10) (define (bump) (set! counter (+ counter 1))) (let ((counter 100)) (bump) counter))
(check "set! in the body changes the global" (list (h10) counter) '(100 1))

;; 4. Deeper: two scopes between definition and call, and an inlined
;;    lambda calling another known lambda.
(define (h11)
  (define (f) gv)
  (let ((a 1)) (let ((gv 'deep)) (let ((b 2)) (f)))))
(check "shadow two scopes deep" (h11) 'global-value)
(define (h12)
  (define (f) gv)
  (define (k) (f))
  (let ((gv 'local)) (k)))
(check "known lambda calling a known lambda" (h12) 'global-value)

;; 5. Through eval.
(check "eval"
       (eval '(let ((f (lambda () gv))) (let ((gv 5)) (f))) (interaction-environment))
       'global-value)

;; 6. Without a shadow the call is still inlined.
(define (h13) (define (f) (car '(1))) (f))
;; Inlined, h13's own code calls car itself; a real call of f would not.
(check "unshadowed call still inlined" (contains? (disassemble h13) "; car") #t)
(check "unshadowed call still inlined (value)" (h13) 1)
(define (h14) (define (f) (gg)) (let ((other 1)) (f)))
(check "an unrelated local does not stop inlining"
       (contains? (disassemble h14) "; gg") #t)
;; Under the new expander (CURRY_EXPANDER=new) the shadowing local is a
;; renamed (uninterned) symbol, so the inlined gg cannot be captured and
;; inlining is safe: only the old expander must refuse it.
(define new-expander? (equal? (get-environment-variable "CURRY_EXPANDER") "new"))
(check "a shadowing local stops inlining"
       (or new-expander? (not (contains? (disassemble h1) "; gg"))) #t)
(check "an unrelated local: value" (h14) 'global-proc)
;; 7. Review: a local macro at the call site named like a global procedure
;;    the body calls; a global macro in the body whose expansion uses a
;;    free name the call site shadows.
(define (h15) (define (f) (gg)) (let-syntax ((gg (syntax-rules () ((_) 'local-macro)))) (f)))
(check "local macro at the call site (internal define)" (h15) 'global-proc)
(check "local macro at the call site (let-bound)"
       (let ((f (lambda () (gg))))
         (let-syntax ((gg (syntax-rules () ((_) 'local-macro)))) (f)))
       'global-proc)
(define-syntax get-gv (syntax-rules () ((_) gv)))
(define (h16) (define (f) (get-gv)) (let ((gv 'local)) (f)))
(check "global macro in the body expanding to a shadowed name" (h16) 'global-value)
;; A local named like a special form at the call site stops inlining.
(define (h17) (define (f) (let ((a 1)) (gg))) (let ((let 0)) (f)))
(check "local named like a special form at the call site" (h17) 'global-proc)
(check "local named like a special form: not inlined"
       (or new-expander? (not (contains? (disassemble h17) "; gg"))) #t)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
