;;; neo4j_live_tests.scm — (curry neo4j) against a running Neo4j server.
;;;
;;; Skipped (exit 77) unless CURRY_NEO4J_PORT is set; CURRY_NEO4J_HOST defaults
;;; to 127.0.0.1. The server must allow connections without a login
;;; (dbms.security.auth_enabled=false). For example, with Homebrew's neo4j and a
;;; neo4j.conf in a scratch directory that sets the data, logs and run
;;; directories there, auth off and server.bolt.listen_address=127.0.0.1:17687:
;;;   NEO4J_CONF=<dir> neo4j console
;;;   CURRY_NEO4J_PORT=17687 ctest --test-dir build -R neo4j_live
;;;
;;; Covers: the Bolt 5.3+ HELLO (bolt_agent), parameter encoding of scalars,
;;; lists, maps and lists of lists, and the parameters that must raise before
;;; anything is sent: circular, self-containing, dotted and too deeply nested
;;; lists (#892). The connection must still work after those errors. Strings
;;; keep their length when they hold a NUL, both ways. Large list results
;;; keep every element.

(import (scheme base) (scheme write) (scheme process-context) (curry neo4j))

(define port-text (get-environment-variable "CURRY_NEO4J_PORT"))
(unless port-text
  (display "CURRY_NEO4J_PORT is not set: skipped") (newline)
  (exit 77))
(define host (or (get-environment-variable "CURRY_NEO4J_HOST") "127.0.0.1"))
(define port (string->number port-text))

(define pass 0) (define fail 0)
(define (check label got expected)
  (if (equal? got expected) (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label) (display " got ") (write got)
             (display " expected ") (write expected) (newline) (set! fail (+ fail 1)))))
(define (raises? thunk) (guard (e (#t #t)) (thunk) #f))
(define db (neo4j-connect host port))
(check "plain" (neo4j-run db "RETURN 1 AS n, 'hello' AS s") '(((n . 1) (s . "hello"))))
(check "scalar params" (neo4j-run db "RETURN $a + $b AS n" '((a . 2) (b . 3))) '(((n . 5))))
(check "list param" (neo4j-run db "RETURN size($l) AS n" '((l . (1 2 3 4)))) '(((n . 4))))
(check "map param" (neo4j-run db "RETURN $m.x AS x" '((m . ((x . 7) (y . 8))))) '(((x . 7))))
(check "nested list" (neo4j-run db "RETURN $l[1][0] AS x" '((l . ((1 2) (3 4))))) '(((x . 3))))
(define (nest k) (let loop ((i 0) (v 1)) (if (= i k) v (loop (+ i 1) (list v)))))
(check "200 deep is accepted" (neo4j-run db "RETURN size($l) AS n" (list (cons 'l (nest 200)))) '(((n . 1))))
(check "256 deep is accepted" (neo4j-run db "RETURN size($l) AS n" (list (cons 'l (nest 256)))) '(((n . 1))))
(check "258 deep raises" (raises? (lambda () (neo4j-run db "RETURN 1 AS n" (list (cons 'l (nest 258)))))) #t)
(check "string key in a nested map" (neo4j-run db "RETURN $m.k AS x" '((m . (("k" . 5))))) '(((x . 5))))
(check "a string with a NUL keeps its length"
       (neo4j-run db "RETURN size($s) AS n" (list (cons 's (string #\a (integer->char 0) #\b)))) '(((n . 3))))
(check "params that are not an alist raise" (raises? (lambda () (neo4j-run db "RETURN 1 AS n" '(1 2)))) #t)
(check "300 deep raises" (raises? (lambda () (neo4j-run db "RETURN 1 AS n" (list (cons 'l (nest 300)))))) #t)
(define circ (list 1 2 3)) (set-cdr! (cddr circ) circ)
(check "circular list value raises" (raises? (lambda () (neo4j-run db "RETURN 1 AS n" (list (cons 'l circ))))) #t)
(define self (list 1 2)) (set-car! self self)
(check "list holding itself raises" (raises? (lambda () (neo4j-run db "RETURN 1 AS n" (list (cons 'l self))))) #t)
(check "dotted value raises" (raises? (lambda () (neo4j-run db "RETURN 1 AS n" '((l . (1 . 2)))))) #t)
(define cparams (list (cons 'a 1))) (set-cdr! cparams cparams)
(check "circular params alist raises" (raises? (lambda () (neo4j-run db "RETURN 1 AS n" cparams))) #t)
;; A list result is decoded element by element; the elements decoded so far
;; were kept where the GC did not see them, and a collection during the rest
;; of the list reused their memory: wrong strings, no error.
(define (expected-element i) (string-append "s" (number->string i) "-0123456789abcdefghijklmnopqrstuvwxyz"))
(define (list-ok? l)
  (let loop ((l l) (i 0))
    (cond ((null? l) (= i 1500))
          ((equal? (car l) (expected-element i)) (loop (cdr l) (+ i 1)))
          (else #f))))
(check "300 results of 1500 strings, every element right"
       (let loop ((k 0))
         (cond ((= k 300) #t)
               ((list-ok? (cdr (assq 'l (car (neo4j-run db "RETURN [i IN range(0, 1499) | 's' + toString(i) + '-0123456789abcdefghijklmnopqrstuvwxyz'] AS l")))))
                (loop (+ k 1)))
               (else k)))
       #t)
(check "a string with a NUL comes back whole"
       (neo4j-run db "RETURN $s AS s" (list (cons 's (string #\a (integer->char 0) #\b))))
       (list (list (cons 's (string #\a (integer->char 0) #\b)))))
(check "connection still usable after errors" (neo4j-run db "RETURN $a AS n" '((a . 42))) '(((n . 42))))
(check "64-bit integers, both ways (#924)"
       (neo4j-run db "RETURN $a AS a, $b AS b" '((a . 9223372036854775807) (b . -9223372036854775808)))
       '(((a . 9223372036854775807) (b . -9223372036854775808))))
(check "an integer over 64 bits raises"
       (raises? (lambda () (neo4j-run db "RETURN $a AS a" '((a . 9223372036854775808))))) #t)
;; Transactions: an error ends one, and nothing after it is done on its own (#902).
(define (count-nodes) (cdr (assq 'n (car (neo4j-run db "MATCH (x:CurryTest902) RETURN count(x) AS n")))))
(neo4j-run db "MATCH (x:CurryTest902) DELETE x")
(define tx (neo4j-begin-tx db))
(neo4j-run tx "CREATE (:CurryTest902)")
(check "a query that fails in a transaction raises" (raises? (lambda () (neo4j-run tx "THIS IS NOT CYPHER"))) #t)
(check "a later query in it raises" (raises? (lambda () (neo4j-run tx "CREATE (:CurryTest902)"))) #t)
(check "commit raises" (raises? (lambda () (neo4j-commit tx))) #t)
(neo4j-rollback tx)
(check "nothing of it remains" (count-nodes) 0)
(define tx2 (neo4j-begin-tx db))
(neo4j-run tx2 "CREATE (:CurryTest902)")
(neo4j-commit tx2)
(check "the next transaction is committed" (count-nodes) 1)
(define tx3 (neo4j-begin-tx db))
(neo4j-run tx3 "MATCH (x:CurryTest902) DELETE x")
(neo4j-rollback tx3)
(check "rollback undoes" (count-nodes) 1)
(neo4j-run db "MATCH (x:CurryTest902) DELETE x")
(check "a query that fails while its rows are read (division by zero)"
       (raises? (lambda () (neo4j-run db "UNWIND [1, 0] AS d RETURN 1 / d AS n"))) #t)
(check "and the next query gets its own answer" (neo4j-run db "RETURN 5 AS n") '(((n . 5))))
(neo4j-disconnect db)
(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1) (exit 0))
