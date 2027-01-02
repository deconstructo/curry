;;; Open-coding by binding (closed-units note, piece 2, 3.5): a call is open-coded
;;; when its head is bound to the core's own cell of a primitive, whatever the
;;; name is, and not when the name is the primitive's but the binding is another.
;;;
;;;  - a renamed or prefixed import of car, + is open-coded;
;;;  - a program's own car, or a local one, is an ordinary call;
;;;  - a library that defines a core name after an earlier form of it open-coded
;;;    the core's is refused, with a message that names the fix; import (except ...)
;;;    makes the name its own.
(import (scheme base) (scheme write) (scheme eval) (scheme cxr))

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got) (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))
(define (contains? s sub)
  (let loop ((i 0))
    (cond ((> (+ i (string-length sub)) (string-length s)) #f)
          ((string=? (substring s i (+ i (string-length sub))) sub) #t)
          (else (loop (+ i 1))))))
(define (has-op? f op) (contains? (disassemble f) op))

(define (plain a) (list (+ a 1)))
(check "+ is open-coded" (has-op? plain " ADD ") #t)

;; A rename and a prefix: another name, the same cell.
(import (rename (scheme base) (car first) (+ plus)))
(import (prefix (only (scheme base) cdr) c:))
(define (uses-first x) (list (first x)))
(define (uses-plus a) (list (plus a 1)))
(define (uses-prefixed x) (list (c:cdr x)))
(check "a renamed car is open-coded" (has-op? uses-first " CAR ") #t)
(check "a renamed + is open-coded" (has-op? uses-plus " ADD ") #t)
(check "a prefixed cdr is open-coded" (has-op? uses-prefixed " CDR ") #t)
(check "... and gives the right answer" (list (uses-first '(1 2)) (uses-plus 1) (uses-prefixed '(1 2)))
       '((1) (2) ((2))))

;; A local variable of the name, and the program's own definition, are not the core's.
(define (local-car car x) (list (car x)))
(check "a local car is an ordinary call" (has-op? local-car " CAR ") #f)
(check "... and is called" (local-car (lambda (x) 'local) 1) '(local))
(define (mine-first x) 'mine)
(define-library (oc lib-own)
  (import (scheme base))
  (export cdr-of)
  (begin (define (cdr-of x) (list (cdr x)))))
(import (oc lib-own))
(check "a library's use is open-coded" (has-op? cdr-of " CDR ") #t)

;; A program's own definition of a core name: an ordinary call for code after it.
(define (before x) (list (cadr x)))
(define cadr (lambda (x) 'mine))
(define (after x) (list (cadr x)))
(check "the program's own cadr is not open-coded"
       (list (has-op? after " CAR ") (after '(1 2))) '(#f (mine)))
(check "code compiled before keeps the core one" (before '(1 2)) '(2))

;; A library that defines a core name later in its body: the uses before the definition
;; mean the library's own, and are not open-coded (the body is scanned first).
(define-library (oc forward)
  (import (scheme base))
  (export use-fwd)
  (begin (define (use-fwd x) (list (car x)))
         (define (car x) 'own-car)))
(import (oc forward))
(check "a use before the library's own definition of car means that car"
       (list (use-fwd '(1 2)) (has-op? use-fwd " CAR ")) '((own-car) #f))
;; A definition a macro makes is not seen by the scan: refused, if an earlier form
;; open-coded the core's.
(define (raises? thunk) (guard (e (#t #t)) (thunk) #f))
(check "a macro-made define of car after an open-coded use is refused"
       (raises? (lambda ()
                  (eval '(begin
                           (define-library (oc late)
                             (import (scheme base))
                             (export use)
                             (begin (define-syntax def-car (syntax-rules () ((_) (define (car x) 'own-car))))
                                    (define (use x) (list (car x)))
                                    (def-car)))
                           (import (oc late)))
                        (interaction-environment))))
       #t)
;; The fix the message names.
(define-library (oc except)
  (import (except (scheme base) car))
  (export use2 (rename car car2))
  (begin (define (use2 x) (list (car x)))
         (define (car x) 'own-car)))
(import (oc except))
(check "import (except ...) makes the name the library's own" (use2 '(1 2)) '(own-car))
(check "... and it is an ordinary call" (has-op? use2 " CAR ") #f)
;; A library that does not define a core name is not affected by others that do.
(check "another library's use is still open-coded" (has-op? cdr-of " CDR ") #t)

;; A define and a use in the same compiled form: the use is after the define, so it
;; is an ordinary call of the new procedure; the define's own body too.
(check "define then use in one begin"
       (eval '(begin (define (pair? x) 'mine) (list (pair? 1))) (environment '(scheme base)))
       '(mine))
(check "a recursive define of a core name"
       (eval '(begin (define (car x) (if (null? x) 'end (car (cdr x)))) (list (car '(1 2))))
             (environment '(scheme base)))
       '(end))
;; Unguarded: code compiled before a define runs the core primitive, as C1 says.
(define (uses-null x) (list (null? x)))
(define null? (lambda (x) 'redefined))
(check "compiled before the define: the core null?" (uses-null '()) '(#t))

;; Tail position: open-coded too. A redefined name is a different cell, so its tail
;; call is an ordinary tail call and keeps proper tail calls (the guarded opcodes
;; could not do that, and were never emitted in tail position).
(define (tail-add a) (+ a 1))
(define (tail-car x) (car x))
(check "+ in tail position is open-coded" (has-op? tail-add " ADD ") #t)
(check "car in tail position is open-coded" (has-op? tail-car " CAR ") #t)
(check "... and right" (list (tail-add 1) (tail-car '(7 8))) '(2 7))
(check "an if with open-coded tail calls"
       ((lambda (x) (if (pair? x) (car x) (cdr '(0 . z)))) '(5)) 5)
(check "a self-tail-recursive redefinition of cdr keeps proper tail calls"
       (eval '(begin (define (cdr n) (if (= n 0) 'done (cdr (- n 1)))) (cdr 2000000))
             (environment '(scheme base)))
       'done)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1))
