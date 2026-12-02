;;; An SRFI library exports its implementation's own definitions, also for
;;; names the core defines too (#533). The SRFI libraries import
;;; (curry private lang-aliases), a module without an export list; importing
;;; such a module used to walk on into the global environment and re-import
;;; every core name over the SRFI's own (make-hash-table, member, reduce, ...).

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

;; 1. Every SRFI library file that imports lang-aliases: each exported name
;;    the implementation library binds is the implementation's binding.
(define srfi-dir
  (let* ((script (car (command-line)))
         (cut (let loop ((i (- (string-length script) 1)))
                (cond ((< i 0) 0)
                      ((char=? (string-ref script i) #\/) (+ i 1))
                      (else (loop (- i 1)))))))
    (string-append (substring script 0 cut) "../lib/curry/modules/srfi/")))

(define (library-form file)
  (call-with-input-file (string-append srfi-dir file) read))

(define (import-names form)
  (let loop ((cs (cddr form)) (acc '()))
    (cond ((null? cs) (reverse acc))
          ((eq? (caar cs) 'import) (loop (cdr cs) (append (reverse (cdar cs)) acc)))
          (else (loop (cdr cs) acc)))))

(define (export-names form)
  (let loop ((cs (cddr form)) (acc '()))
    (cond ((null? cs) acc)
          ((eq? (caar cs) 'export) (loop (cdr cs) (append (cdar cs) acc)))
          (else (loop (cdr cs) acc)))))

(define (value-in env name) (guard (e (#t 'unbound)) (eval name env)))

(define shim-files
  '("1.sld" "27.sld" "69.sld" "113.sld" "125.sld" "133.sld" "128.sld" "126.sld"
    "158.sld" "194.sld" "132.sld" "srfi-1.sld" "srfi-69.sld" "srfi-125.sld"
    "srfi-133.sld" "srfi-27.sld"))

(define checked 0)
(for-each
 (lambda (file)
   (let* ((form (library-form file))
          (impl (let loop ((is (import-names form)))
                  (cond ((null? is) #f)
                        ((member (car is) '((scheme base) (curry private lang-aliases)))
                         (loop (cdr is)))
                        (else (car is)))))
          (shim-env (environment (cadr form)))
          (impl-env (environment impl))
          (wrong '()))
     (for-each (lambda (name)
                 (let ((iv (value-in impl-env name)))
                   (if (not (eq? iv 'unbound))
                       (begin (set! checked (+ checked 1))
                              (if (not (eq? iv (value-in shim-env name)))
                                  (set! wrong (cons name wrong)))))))
               (export-names form))
     (check (string-append file ": every export is the implementation's") wrong '())))
 shim-files)
(check "names compared" (> checked 500) #t)

;; 2. The issue's example: (srfi 125)'s make-hash-table, with a comparator.
(import (prefix (srfi 125) s125:))
(import (prefix (srfi 128) s128:))
(check "srfi 125 make-hash-table is not the core one"
       (eq? s125:make-hash-table (eval 'make-hash-table (environment '(scheme base))))
       #f)
(let ((t (s125:make-hash-table s128:string-comparator)))
  (s125:hash-table-set! t "a" 1)
  (check "srfi 125 table with a string comparator"
         (s125:hash-table-ref/default t (string #\a) 'none) 1))

;; 3. SRFI 69's own hash-table-ref takes a failure thunk.
(import (prefix (srfi 69) s69:))
(let ((t (s69:make-hash-table)))
  (check "srfi 69 hash-table-ref failure thunk"
         (s69:hash-table-ref t 'missing (lambda () 'fallback)) 'fallback))

;; 4. SRFI 1's own reduce and member.
(import (prefix (srfi 1) s1:))
(check "srfi 1 reduce" (s1:reduce + 0 '(1 2 3 4)) 10)
(check "srfi 1 reduce of an empty list gives ridentity" (s1:reduce + 'none '()) 'none)
(check "srfi 1 member with a predicate" (s1:member 2.0 '(1 2 3) =) '(2 3))
(check "srfi 1 assoc with a predicate" (s1:assoc 2.0 '((1 . a) (2 . b)) =) '(2 . b))

;; 4b. The order of the imports does not matter: a (scheme X) import after
;;     the SRFI does not put the core names back, at top level or in a library.
(define-library (own-names order)
  (import (srfi 125) (scheme write) (scheme base) (scheme char))
  (export order-make-hash-table)
  (begin (define (order-make-hash-table) make-hash-table)))
(import (own-names order))
(check "a library importing (scheme write) after srfi 125"
       (eq? (order-make-hash-table) s125:make-hash-table) #t)
(import (srfi 125) (scheme write) (scheme char))
(check "a top-level (scheme write) import after srfi 125"
       (eq? make-hash-table s125:make-hash-table) #t)

;; 5. Unprefixed imports of 69 and 125 at the top level do not change what a
;;    library sees: srfi 113 (built on hash tables) still works afterwards.
(import (srfi 69))
(import (srfi 125))
(import (srfi 113))
(let ((s (set s128:default-comparator 1 2 3)))
  (check "srfi 113 after top-level 69 and 125" (set-contains? s 2) #t)
  (check "srfi 113 set-size" (set-size s) 3))
(define-library (own-names probe)
  (import (scheme base))
  (export probe-make-hash-table)
  (begin (define (probe-make-hash-table) make-hash-table)))
(import (own-names probe))
(check "a library still gets the core make-hash-table"
       (eq? (probe-make-hash-table) (eval 'make-hash-table (environment '(scheme base))))
       #t)
(check "the program gets srfi 125's" (eq? make-hash-table s125:make-hash-table) #t)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
