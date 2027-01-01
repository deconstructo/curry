;;; Imports and the core share the exporter's cell (closed-units note, piece 1b).
;;;
;;;  - a library that assigns its exported variable is seen by its importers,
;;;    under any rename or prefix (R7RS);
;;;  - a define of an imported or core name makes a new binding that only code
;;;    compiled after it sees (C1); the core, and every library, keep theirs;
;;;  - a set! of an imported or core name is an error (C3), also when an
;;;    earlier load of the same name in the same procedure filled its cache,
;;;    and through eval.
(import (scheme base) (scheme write) (scheme eval) (scheme cxr))

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got) (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))
(define-syntax raises?
  (syntax-rules () ((_ e) (guard (x (#t #t)) e #f))))

;; 1. A library's own assignment is seen by its importers.
(define-library (shared a)
  (import (scheme base))
  (export cnt bump get)
  (begin (define cnt 0)
         (define (bump) (set! cnt (+ cnt 1)))
         (define (get) cnt)))
(import (shared a))
(import (prefix (rename (shared a) (cnt renamed-cnt)) p:))
(bump) (bump)
(check "importer sees the library's set!" cnt 2)
(check "under a rename and a prefix" p:renamed-cnt 2)
(check "the library sees its own" (get) 2)

;; 2. The importer cannot assign the imported name.
(check "set! of an import is an error" (raises? (eval '(set! cnt 9) (interaction-environment))) #t)
(check "... and leaves it as it was" cnt 2)
(define (assign-import) (set! cnt 7))
(check "compiled set! of an import is an error" (raises? (assign-import)) #t)
(check "... also the second time (cached)" (raises? (assign-import)) #t)
(check "... leaves it as it was" (get) 2)

;; 3. A load of a name, then a set! of it in the same procedure: the load
;; filled the cache entry, and the set! still finds the name shared.
(define (load-then-store) (let ((old cdr)) (set! cdr car) old))
(check "load then set! of a core name: error" (raises? (load-then-store)) #t)
(check "... also the second time" (raises? (load-then-store)) #t)
(check "cdr is still cdr" (cdr '(1 2)) '(2))
(check "set! of a core name through eval" (raises? (eval '(set! car cdr) (interaction-environment))) #t)
(check "car is still car" (car '(1 2)) 1)

;; 4. A define of a core name (C1): code compiled before it keeps the core
;; one, whether it has run or not; code compiled after it sees the new one.
(define (before-ran x) (cadr x))
(define (before-not-run x) (caddr x))
(define (uses-list x) (list x))
(check "run once before the define" (before-ran '(1 2 3)) 2)
(define cadr (lambda (x) 'mine))
(define caddr (lambda (x) 'mine-too))
(check "compiled before, has run: core" (before-ran '(1 2 3)) 2)
(check "compiled before, has not run: core" (before-not-run '(1 2 3)) 3)
(define (after x) (cadr x))
(check "compiled after: the program's" (after '(1 2 3)) 'mine)
(check "eval after: the program's" ((eval '(lambda (x) (caddr x)) (interaction-environment)) '(1 2 3)) 'mine-too)
(check "the name itself is the program's" (cadr '(1 2 3)) 'mine)

;; A library keeps the core binding, and can define the name itself.
(define-library (shared b)
  (import (scheme base) (scheme cxr))
  (export lib-cadr own-length)
  (begin (define (lib-cadr x) (cadr x))
         (define (own-length x) (length x))))
(import (shared b))
(check "a library gets the core binding" (lib-cadr '(1 2 3)) 2)

;; The program's define of an imported library name: the library keeps its own.
(define-library (shared c)
  (import (scheme base))
  (export cval use-cval)
  (begin (define (cval) 'library)
         (define (use-cval) (cval))))
(import (shared c))
(define (early) (cval))
(define (cval) 'program)
(check "library's own procedure still uses the library's" (use-cval) 'library)
(check "code compiled before the define keeps the import" (early) 'library)
(check "code compiled after sees the program's" ((lambda () (cval))) 'program)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1))
