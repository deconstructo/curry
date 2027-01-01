;;; The built-in libraries ((scheme base), (rnrs), ...) export the core
;;; bindings as they were at startup, not the program's global environment
;;; (#533). A program's top-level define, set! or import changes what the
;;; program sees, and a library that imports (scheme base) still gets the
;;; core procedures.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(define core-map map)
(define core-member member)
(define core-assoc assoc)

;; 1. A top-level define of a core name.
(define (map . args) 'program-map)
(define-library (core-frame a)
  (import (scheme base))
  (export lib-map use-map)
  (begin (define (lib-map) map)
         (define (use-map) (map car '((1) (2))))))
(import (core-frame a))
(check "the program sees its own map" (map 1) 'program-map)
(check "a library gets the core map" (eq? (lib-map) core-map) #t)
(check "a library's map works" (use-map) '(1 2))

;; 2. A top-level set! of a core name.
(define member (lambda args 'program-member))
(define-library (core-frame b)
  (import (scheme base))
  (export lib-member)
  (begin (define (lib-member x l) (member x l))))
(import (core-frame b))
(check "the program sees its set!" (member 1 '(1)) 'program-member)
(check "a library gets the core member" (lib-member 2 '(1 2 3)) '(2 3))

;; 3. A top-level import of a library that exports its own assoc.
(define-library (core-frame c)
  (import (scheme base))
  (export assoc)
  (begin (define (assoc . args) 'library-assoc)))
(import (core-frame c))
(define-library (core-frame d)
  (import (scheme base))
  (export lib-assoc)
  (begin (define (lib-assoc) assoc)))
(import (core-frame d))
(check "the program sees the imported assoc" (assoc 1 '()) 'library-assoc)
(check "a later library gets the core assoc" (eq? (lib-assoc) core-assoc) #t)

;; 4. A program's own new name is not visible through (scheme base).
(define program-only-name 42)
(define-library (core-frame e)
  (import (scheme base))
  (export probe)
  (begin (define (probe) program-only-name)))
(import (core-frame e))
(check "a program's name does not reach a library"
       (guard (e (#t 'unbound)) (probe))
       'unbound)

;; 5. (environment '(scheme base)) gets the core bindings.
(check "environment gets the core map"
       (eval '(map car '((1) (2))) (environment '(scheme base)))
       '(1 2))

;; 6. eval in the interaction environment sees the program's bindings.
(check "eval sees the program's map"
       (eval '(map 1) (interaction-environment))
       'program-map)

;; 7. A built-in library never replaces a name the importer already binds:
;;    a later top-level import of (scheme base), or one at the top of a
;;    loaded file, keeps the program's definitions (it did nothing before).
(import (scheme base) (scheme write) (scheme char))
(check "re-importing (scheme base) keeps the program's map" (map 1) 'program-map)
(check "and the program's set! of member" (member 1 '(1)) 'program-member)
(define helper-file
  (string-append (or (get-environment-variable "TMPDIR") "/tmp")
                 "/core-frame-helper-" (number->string (current-jiffy)) ".scm"))
(call-with-output-file helper-file
  (lambda (p) (write '(import (scheme base) (scheme write)) p)
              (write '(define (core-frame-helper) (map 2)) p)))
(dynamic-wind (lambda () #f)
              (lambda () (load helper-file))
              (lambda () (delete-file helper-file)))
(check "a loaded file importing (scheme base) keeps the program's map" (map 1) 'program-map)
(check "and sees it itself" (core-frame-helper) 'program-map)

;; 7b. An explicit rename or only asks for the binding, so it is defined
;;     even over an existing name.
(define (head x) 'program-head)
(import (rename (scheme base) (car head)))
(check "rename over an existing name" (head '(1 2)) 1)
(define cadr 'program-cadr)
(import (only (scheme base) cadr))
(check "only over an existing name" (cadr '(1 2)) 2)

;; 7b'. A rename imports the whole library, but only the renamed name is
;;      asked for: the program's other names are kept.
(import (rename (scheme base) (car first-of)))
(check "rename keeps the program's other names" (map 1) 'program-map)
(check "and the program's member" (member 1 '(1)) 'program-member)
(check "and binds the renamed name" (first-of '(5 6)) 5)
(define-library (core-frame rename-lib)
  (export rl-map rl-first)
  (begin (define (map . a) 'lib-map))
  (import (rename (scheme base) (car rl-car)))
  (begin (define (rl-map) (map 1)) (define (rl-first) (rl-car '(7)))))
(import (core-frame rename-lib))
(check "a library's rename keeps its own map" (rl-map) 'lib-map)
(check "a library's renamed name" (rl-first) 7)

;; 7b''. only and prefix bind no unrequested alias names.
(define-library (core-frame only-lib)
  (export ol-alias)
  (begin (define (rēšum x) 'mine))
  (import (only (scheme base) car list quote define))
  (begin (define (ol-alias) (rēšum '(1)))))
(import (core-frame only-lib))
(check "only keeps the library's own alias name" (ol-alias) 'mine)
(define-library (core-frame prefix-lib)
  (export pl-probe)
  (import (prefix (scheme base) s:))
  (begin (define (pl-probe) rēšum)))
(import (core-frame prefix-lib))
(check "prefix binds no unprefixed alias" (guard (e (#t 'unbound)) (pl-probe)) 'unbound)

;; 7c. A library's own car keeps its Akkadian aliases with it.
(define-library (core-frame alias)
  (export alias-pair)
  (begin (define (car x) 'local-car))
  (import (scheme base))
  (begin (define (alias-pair) (list (car '(1)) (rēšum '(1))))))
(import (core-frame alias))
(check "an alias names the same procedure as its English name"
       (let ((p (alias-pair))) (eq? (car p) (cadr p)))
       #t)

;; 8. A core name the program never touched is the same object everywhere.
(define-library (core-frame f)
  (import (scheme base))
  (export lib-car)
  (begin (define (lib-car) car)))
(import (core-frame f))
(check "an untouched core name is shared" (eq? (lib-car) car) #t)

;; 9. command-line, defined after startup, reaches a library.
(define-library (core-frame g)
  (import (scheme base) (scheme process-context))
  (export lib-command-line)
  (begin (define (lib-command-line) (command-line))))
(import (core-frame g))
(check "a library sees the script's command line"
       (equal? (lib-command-line) (command-line)) #t)
(check "the command line names this script"
       (and (pair? (command-line)) (string? (car (command-line)))) #t)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
