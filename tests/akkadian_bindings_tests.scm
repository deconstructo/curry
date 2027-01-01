;;; Piece 3 of the expander work (docs/thoughts/expander-design-2026-12-27.md,
;;; "Piece 3, as decided"): Akkadian and cuneiform names as bindings.
;;;
;;; - #1029 (P1): an Akkadian name of a form names the core form, even after
;;;   a program's definition took over the English name, as the procedure
;;;   aliases already did. In the new expander nikkassū (values) followed a
;;;   program's own values.
;;; - #1028 (P2): an import can rename or prefix a core form, and a library
;;;   can re-export one. Forms are still seen everywhere, imported or not.
;;; - #940 (P3): (matāḫum a b) and the other aliases of the open-coded
;;;   procedures compile to the same opcode as (+ a b), which checks the
;;;   alias's own variable when it runs.

(define-library (akk re-export)
  (export when if values šumma)
  (import (scheme base)))

(define-library (akk export-list)
  ;; an export list entry that is not a name, with a prefixed import of
  ;; the library (it once reached the form-name code as a pair)
  (export (rename car kar) if)
  (import (scheme base)))

(define-library (akk uses-alias)
  (export t)
  (import (only (scheme base) define quote))
  (begin (define (t) (šumma #t 'yes 'no))))

;; #1053: an (only ...) import keeps the Akkadian names of the procedures
;; it lists, as a plain import does
(define-library (akk only-aliases)
  (export t-only)
  (import (only (scheme base) car send! eq? define quote list))
  (begin (define (t-only) (list (rēšum '(1 2)) (eq? šapārum send!)))))
(define-library (akk only-own-binding)
  (export t-only-mine)
  (import (only (scheme base) car define quote))
  (begin (define (rēšum x) 'mine)          ; the library's own rēšum wins
         (define (t-only-mine) (rēšum '(1 2)))))

(import (scheme base) (scheme write) (scheme process-context)
        (rename (only (scheme base) if let values) (if si) (let lèt) (values vals))
        (prefix (only (scheme base) when unless) b:)
        (rename (akk re-export) (when w2) (if if2) (values v2) (šumma š2))
        (akk uses-alias)
        (akk only-aliases)
        (akk only-own-binding)
        (prefix (akk export-list) x:))

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

;; #1028: renamed, prefixed and re-exported forms
(check "#1028: a renamed if" (si #t 1 2) 1)
(check "#1028: a renamed if, false branch" (si #f 1 2) 2)
(check "#1028: a renamed let" (lèt ((a 1) (b 2)) (+ a b)) 3)
(check "#1028: a renamed values" (call-with-values (lambda () (vals 1 2)) list) '(1 2))
(check "#1028: a prefixed when" (b:when #t 3) 3)
(check "#1028: a prefixed unless" (b:unless #f 4) 4)
(check "#1028: a re-exported when, renamed" (w2 #t 'yes) 'yes)
(check "#1028: a re-exported if, renamed" (if2 #f 'no 'ok) 'ok)
(check "#1028: a re-exported values, renamed" (call-with-values (lambda () (v2 5 6)) list) '(5 6))
(check "#1028: a re-exported Akkadian form name, renamed" (š2 #f 'no 'ok) 'ok)
(check "#1028: the form under its own name still works" (if #t 'a 'b) 'a)
(check "#1028: a prefixed re-export beside an export entry that is not a name" (x:if #f 1 2) 2)
(check "#1028: a local named if does not capture a renamed if" (let ((if list)) (si #f 2 3)) 3)
(check "#1028: a local named when does not capture a prefixed when"
       ((lambda (when) (b:when #t 'core-when)) list) 'core-when)
(check "#1028: a renamed form is shadowed by a local of its name"
       (let ((si (lambda (a b c) 'local))) (si #t 1 2)) 'local)

;; Forms are seen everywhere (P2 = A): a library that imports neither if
;; nor its alias still has šumma
(check "a form's Akkadian name in a library that imports only define and quote" (t) 'yes)

(check "#1053: an only import keeps car's and send!'s Akkadian names" (t-only) '(1 #t))
(check "#1053: a library's own definition of an alias is kept" (t-only-mine) 'mine)

;; Akkadian form names are bindings: a local variable shadows one
(check "a local šumma shadows the form" (let ((šumma (lambda (a b c) 'local))) (šumma #t 1 2)) 'local)
(check "šumma is if" (šumma #f 1 2) 2)

;; #940: the aliases of open-coded procedures compile to the opcode
(define (uses-alias a) (car (cons (matāḫum a 1) '())))
(define (uses-english a) (car (cons (+ a 1) '())))
(define (contains? s sub)
  (let loop ((i 0))
    (cond ((> (+ i (string-length sub)) (string-length s)) #f)
          ((string=? (substring s i (+ i (string-length sub))) sub) #t)
          (else (loop (+ i 1))))))
(define (has-op? f op) (contains? (disassemble f) op))
(check "#940: (+ a 1) is open-coded" (has-op? uses-english " ADD ") #t)
(check "#940: (matāḫum a 1) is open-coded" (has-op? uses-alias " ADD ") #t)
(check "#940: rēšum is open-coded" (has-op? (lambda (x) (cons (rēšum x) 1)) " CAR ") #t)
(check "#940: the open-coded alias gives the same answer" (uses-alias 41) 42)

;; #1029: an alias names the core form after the English name is taken
;; over. A procedure alias already did; these come last, as they redefine
;; names this file uses.
(define saved-plus +)
(define (+ . x) (cons 'my+ x))
(define got-plus (list (matāḫum 1 2) (+ 1 2)))   ; check itself adds with +
(set! + saved-plus)
(check "a procedure alias names the core procedure; the program's + under its name"
       got-plus '(3 (my+ 1 2)))
(define (when . x) (cons 'my-when x))
(check "#1029: inūma is the core when" (inūma #t 2) 2)
(check "#1029: the program's when under its name" (when 1 2) '(my-when 1 2))
(define (values . x) (cons 'my-values x))
(check "#1029: nikkassū is the core values" (call-with-values (lambda () (nikkassū 1 2)) list) '(1 2))
(check "#1029: a renamed values is the core values" (call-with-values (lambda () (vals 3 4)) list) '(3 4))
(check "#1029: the program's values under its name" (values 1 2) '(my-values 1 2))
(check "#1029: a local named nikkassū does not capture a renamed values"
       (let ((nikkassū list)) (call-with-values (lambda () (vals 7 8)) list)) '(7 8))
(check "#1029: a local named nikkassū is that local" (let ((nikkassū list)) (nikkassū 1 2)) '(1 2))
;; an alias is its own variable (P3 = A). It is a core binding, so set! of it is
;; an error (C3); a define of it makes the program's own, seen by code that
;; runs after it.
(define matāḫum -)
(define (uses-own-alias a) (matāḫum a 1))
(check "a define of matāḫum is seen by code compiled after it" (uses-own-alias 5) 4)
(check "code compiled before it keeps the core binding (C1)" (uses-alias 5) 6)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (= fail 0) (exit 0) (exit 1))
