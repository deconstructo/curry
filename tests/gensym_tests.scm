;;; gensym returns a fresh uninterned symbol (#975).
;;; Before, it interned "g0", "g1" ... so (eq? (gensym) 'g0) was #t: a
;;; generated name could capture or overwrite one the program already used.
;;; The same symbols in a .scc cache: tests/gensym_scc_test.sh.

(define pass 0)
(define fail 0)
(define (check label result expected)
  (if (equal? result expected)
      (begin (display "PASS: ") (display label) (newline)
             (set! pass (+ pass 1)))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write result)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(define g (gensym))
(check "a symbol" (symbol? g) #t)
(check "not eq? to the interned symbol of its name"
       (eq? g (string->symbol (symbol->string g))) #f)
(check "nor equal?" (equal? g (string->symbol (symbol->string g))) #f)
(check "eq? to itself" (eq? g g) #t)
(check "two are different" (eq? (gensym) (gensym)) #f)

(define p (gensym "tmp"))
(check "a string prefix" (substring (symbol->string p) 0 3) "tmp")
(check "a symbol prefix" (substring (symbol->string (gensym 'loop)) 0 4) "loop")
(check "a non-ASCII prefix" (substring (symbol->string (gensym "šumma")) 0 5) "šumma")
(check "a NUL in the prefix is kept" (substring (symbol->string (gensym "a\x0;b")) 0 3) "a\x0;b")
(check "a long prefix is cut"
       (<= (string-length (symbol->string (gensym (make-string 200 #\a)))) 90) #t)
(check "a prefix of another type is an error"
       (guard (e (#t 'error)) (gensym 42)) 'error)

;; printed by its name
(define out (open-output-string))
(write p out)
(check "write prints the name" (get-output-string out) (symbol->string p))

;; usable as a key: eq? hashing, and not confused with the interned name
(define al (list (cons p 1) (cons (string->symbol (symbol->string p)) 2)))
(check "assq finds the uninterned one" (cdr (assq p al)) 1)

;; many: the collector may free them while the program runs
(define (make-many n acc) (if (= n 0) acc (make-many (- n 1) (cons (gensym) acc))))
(define many (make-many 20000 '()))
(check "20000 distinct" (let loop ((l many) (n 0)) (if (null? l) n (loop (cdr l) (+ n 1)))) 20000)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
