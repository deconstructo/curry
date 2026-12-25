;; The Scheme core library (src/core.scm): map, for-each and vector-map are
;; Scheme closures, not C primitives, so a continuation captured inside them can
;; be re-entered (call/cc-full), and map/par is the explicit parallel map. map is
;; sequential unless the program turns the pool on with set-map-parallel-threshold!.
;; Plan and status: docs/reference/core-library-plan.md, step 5.
;;
;; Errors keep the messages the C versions gave; list_traversal_arguments_tests.scm
;; covers more of them. A map over four or more lists and a vector-map over three
;; or more vectors still call the C version and stay barriers for continuations
;; (until `apply` is in the VM), which full_continuations_tests.scm checks.

(define pass 0) (define fail 0)
(define (check name got want)
  (if (equal? got want) (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display name) (display " got ") (write got)
             (display " expected ") (write want) (newline))))
(define (message-of thunk)
  (guard (e (#t (if (error-object? e) (error-object-message e) 'not-an-error-object)))
    (thunk) 'no-error))
;; the message is "<localised heading>\n  who: what": compare its end
(define (ends-with? s suffix)
  (let ((n (string-length s)) (m (string-length suffix)))
    (and (>= n m) (string=? (substring s (- n m) n) suffix))))
(define (contains? s part)
  (let ((n (string-length s)) (m (string-length part)))
    (let loop ((i 0))
      (cond ((> (+ i m) n) #f) ((string=? (substring s i (+ i m)) part) #t) (else (loop (+ i 1)))))))
(define (range n) (let loop ((i (- n 1)) (acc '())) (if (< i 0) acc (loop (- i 1) (cons i acc)))))
(define (sq x) (* x x))

;; ---- what they are, and that they still compute ----
(define (symbol->string* x) (if (string? x) x "entered"))
(define (shown x) (let ((p (open-output-string))) (display x p) (get-output-string p)))
(check "map is a Scheme procedure" (shown map) "#<procedure map>")
(check "for-each is a Scheme procedure" (shown for-each) "#<procedure for-each>")
(check "vector-map is a Scheme procedure" (shown vector-map) "#<procedure vector-map>")
(check "the Akkadian names are the same procedures" (list (eq? šutakūlum-nindabî map) (eq? 𒈷𒅆 map) (eq? ana-kālāma for-each) (eq? šutakūlum-ṣindim vector-map)) '(#t #t #t #t))
(check "map/seq is a Scheme procedure" (shown map/seq) "#<procedure map/seq>")
(check "map, one list" (map sq '(1 2 3 4)) '(1 4 9 16))
(check "map, empty" (map sq '()) '())
(check "map, two lists, the shorter ends it" (map + '(1 2 3) '(10 20)) '(11 22))
(check "map, three lists" (map list '(1 2) '(a b) '(x y)) '((1 a x) (2 b y)))
(check "map, four lists (the C version)" (map list '(1 2) '(a b) '(x y) '(p q)) '((1 a x p) (2 b y q)))
(check "map, applies left to right"
       (let ((log '())) (map (lambda (x) (set! log (cons x log)) x) '(1 2 3)) log) '(3 2 1))
(check "for-each, one list"
       (let ((acc '())) (for-each (lambda (x) (set! acc (cons x acc))) '(1 2 3)) acc) '(3 2 1))
(check "for-each, two lists"
       (let ((acc '())) (for-each (lambda (x y) (set! acc (cons (+ x y) acc))) '(1 2) '(10 20 30)) acc) '(22 11))
(check "for-each, three lists"
       (let ((acc '())) (for-each (lambda (x y z) (set! acc (cons (list x y z) acc))) '(1) '(2) '(3)) acc) '((1 2 3)))
(check "vector-map, one vector" (vector-map sq #(1 2 3)) #(1 4 9))
(check "vector-map, two vectors, the shorter ends it" (vector-map + #(1 2 3) #(10 20)) #(11 22))
(check "vector-map, three vectors (the C version)" (vector-map list #(1) #(2) #(3)) #(( 1 2 3)))
(check "vector-map, empty" (vector-map sq #()) #())

;; ---- the pool: 8 elements or more, and map/par ----
(define long (range 200))
(check "map, a long list" (map sq long) (map/seq sq long))
(check "map, a long list under a handler (sequential)"
       (with-exception-handler (lambda (e) 0) (lambda () (map sq long))) (map/seq sq long))
(check "map/par equals map/seq" (map/par sq long) (map/seq sq long))
(check "map/par, two elements" (map/par sq '(3 4)) '(9 16))
(check "map/par, one element and none" (list (map/par sq '(3)) (map/par sq '())) '((9) ()))
;; map/par over several lists and for-each/par advance their own copy of the
;; lists: called through apply, av can be a values object's array, which must
;; stay as it was (call-with-values passed as a procedure gives it that array).
;; Issue #951.
(let* ((keep #f)
       (thunk (lambda () (let ((x (values + '(1 2 3) '(10 20 30)))) (set! keep x) x)))
       (cwv call-with-values))
  (check "map/par over two lists, through call-with-values as a procedure" (cwv thunk map/par) '(11 22 33))
  (check "... leaves the values object as it was" (cwv (lambda () keep) list) (list + '(1 2 3) '(10 20 30)))
  (cwv thunk for-each/par)
  (check "for-each/par over two lists leaves it as it was too" (cwv (lambda () keep) list) (list + '(1 2 3) '(10 20 30))))
(check "map/par over several lists is sequential" (map/par + '(1 2) '(10 20)) '(11 22))
(check "map/par inside a worker is sequential"
       (map/par (lambda (x) (apply + (map/par sq (range 10)))) (range 20))
       (map/seq (lambda (x) 285) (range 20)))
(check "map/par: not a list" (ends-with? (message-of (lambda () (map/par sq 5))) "map/par: not a list") #t)
(check "map-parallel-threshold is 8" (map-parallel-threshold) 8)

;; ---- map is sequential unless the program turns the pool on ----
;; A continuation captured on a pool thread cannot be entered from this one, which
;; tells the two apart.
(define (probe-long-map)
  (let ((k #f))
    (map (lambda (x) (call/cc-full (lambda (c) (if (= x 5) (set! k c)) x))) long)
    (guard (e (#t (error-object-message e))) (k 0) 'entered)))
(check "map of a long list runs on this thread by default" (contains? (symbol->string* (probe-long-map)) "different thread") #f)
(set-map-parallel-threshold! 8)
(check "after (set-map-parallel-threshold! 8), map uses the pool" (contains? (symbol->string* (probe-long-map)) "different thread") #t)
(check "the pool's result is the same" (map sq long) (map/seq sq long))
(set-map-parallel-threshold! 300)
(check "below the threshold it stays on this thread" (contains? (symbol->string* (probe-long-map)) "different thread") #f)
(set-map-parallel-threshold! #f)
(check "#f turns it off again" (contains? (symbol->string* (probe-long-map)) "different thread") #f)
(check "the threshold itself is kept (reduce and for-each/par use it)" (map-parallel-threshold) 300)
(set-map-parallel-threshold! 8)
(set-map-parallel-threshold! #f)
(check "set-map-parallel-threshold!: 0 is refused" (ends-with? (message-of (lambda () (set-map-parallel-threshold! 0))) "expected positive integer or #f") #t)

;; ---- errors, as the C versions gave them ----
(check "map: too few arguments" (ends-with? (message-of (lambda () (map car))) "too few arguments (got 1, need at least 2)") #t)
(check "for-each: too few arguments" (ends-with? (message-of (lambda () (for-each car))) "too few arguments (got 1, need at least 2)") #t)
(check "vector-map: too few arguments" (ends-with? (message-of (lambda () (vector-map car))) "too few arguments (got 1, need at least 2)") #t)
(check "map/seq: not a list" (ends-with? (message-of (lambda () (map/seq car 5))) "map: not a list") #t)
(check "map: not a list" (ends-with? (message-of (lambda () (map car 5))) "map: not a list") #t)
(check "map: improper list" (ends-with? (message-of (lambda () (map car '(1 . 2)))) "map: not a proper list") #t)
(check "map: improper tail, two lists" (ends-with? (message-of (lambda () (map + '(1 2) '(1 . 2)))) "map: not a proper list") #t)
(check "for-each: not a list" (ends-with? (message-of (lambda () (for-each car 5))) "for-each: not a list") #t)
(check "for-each: improper tail" (ends-with? (message-of (lambda () (for-each car '(1 . 2)))) "for-each: not a proper list") #t)
(check "vector-map: not a vector" (ends-with? (message-of (lambda () (vector-map car '(1)))) "vector-map: not a vector") #t)
(check "map: nothing is called for a non-list"
       (let ((n 0)) (guard (e (#t n)) (map (lambda (x) (set! n (+ n 1))) 5))) 0)
;; one improper list is refused before anything is called; with a proper list beside it
;; the error comes where the improper one ends
(check "map: nothing is called for one improper list"
       (let ((n 0)) (guard (e (#t n)) (map (lambda (x) (set! n (+ n 1)) x) '(1 2 . 3)))) 0)
(check "map: two lists, the error comes after the earlier calls"
       (let ((n 0)) (guard (e (#t n)) (map (lambda (x y) (set! n (+ n 1)) x) '(1 2 . 3) '(1 2 3 4)))) 2)

;; ---- generators: a continuation captured inside map / for-each / vector-map ----
;; The point of the change. A generator yields each element from inside the
;; traversal and is resumed later, from a different place on the C stack.
(define (make-generator traverse)
  (let ((return #f) (resume #f))
    (lambda ()
      (call/cc-full
       (lambda (r)
         (set! return r)
         (if resume
             (resume #f)
             (begin
               (traverse (lambda (x) (call/cc-full (lambda (k) (set! resume k) (return x)))))
               (return 'done))))))))
(define (drain gen) (let loop ((acc '())) (let ((x (gen))) (if (eq? x 'done) (reverse acc) (loop (cons x acc))))))
(check "a generator over for-each" (drain (make-generator (lambda (yield) (for-each yield '(a b c))))) '(a b c))
(check "a generator over map" (drain (make-generator (lambda (yield) (map yield '(1 2 3 4))))) '(1 2 3 4))
(check "a generator over two-list map" (drain (make-generator (lambda (yield) (map (lambda (a b) (yield (+ a b))) '(1 2) '(10 20))))) '(11 22))
(check "a generator over vector-map" (drain (make-generator (lambda (yield) (vector-map yield #(x y z))))) '(x y z))
(check "a generator over a long list, for-each" (length (drain (make-generator (lambda (yield) (for-each yield long))))) 200)
;; map is sequential unless the pool was turned on (set-map-parallel-threshold!), so
;; a generator can pass through a long list. With the pool on, f runs on worker
;; threads, where a continuation cannot be re-entered from this thread; map/seq
;; is the same procedure without the pool.
(check "a generator over a long list, map" (length (drain (make-generator (lambda (yield) (map yield long))))) 200)
(check "a generator over a long list, map/seq" (length (drain (make-generator (lambda (yield) (map/seq yield long))))) 200)
(check "map/seq: a long list gives what map gives" (map/seq sq long) (map sq long))
(check "two generators interleaved"
       (let ((g1 (make-generator (lambda (yield) (for-each yield '(1 2 3)))))
             (g2 (make-generator (lambda (yield) (for-each yield '(a b c))))))
         (let* ((a (g1)) (b (g2)) (c (g1)) (d (g2)) (e (g1)) (f (g2))) (list a b c d e f)))
       '(1 a 2 b 3 c))

;; ---- R7RS: if proc returns more than once, earlier results are not changed ----
(define k-map #f) (define n-map 0) (define first-map #f)
(define r-map (map (lambda (x) (call/cc-full (lambda (c) (if (= x 2) (set! k-map c)) x))) '(1 2 3)))
(if (not first-map) (set! first-map r-map))
(set! n-map (+ n-map 1))
(if (= n-map 1) (k-map 20))
(check "map: the second return gives a new list" r-map '(1 20 3))
(check "map: the first result is not changed" first-map '(1 2 3))

(define k-vm #f) (define n-vm 0) (define first-vm #f)
(define r-vm (vector-map (lambda (x) (call/cc-full (lambda (c) (if (= x 2) (set! k-vm c)) x))) #(1 2 3)))
(if (not first-vm) (set! first-vm r-vm))
(set! n-vm (+ n-vm 1))
(if (= n-vm 1) (k-vm 20))
(check "vector-map: the second return gives a new vector" r-vm #(1 20 3))
(check "vector-map: the first result is not changed" first-vm #(1 2 3))

;; ---- a library sees the core's map, not the user's ----
(define-library (core-library-test)
  (export lib-map)
  (import (scheme base))
  (begin (define (lib-map f l) (map f l))))
(import (core-library-test))
(define (reverse . args) 'the-users-reverse)
(define (car . args) 'the-users-car)
(define (min . args) 'the-users-min)
(define (apply . args) 'the-users-apply)
(define (cdr . args) 'the-users-cdr)
(define (map . args) 'the-users-map)
(check "a user may redefine map" (map sq '(1 2)) 'the-users-map)
(check "a library still uses the core map" (lib-map sq '(1 2 3)) '(1 4 9))

;; the core procedures do not call the script's reverse, car, cdr, min or apply either
;; (the script's own map is the one defined above, so reach the core ones as a
;; library does)
(define-library (core-library-test2)
  (export lib-for-each lib-vector-map lib-map-many lib-map2)
  (import (scheme base))
  (begin
    (define (lib-for-each f l) (for-each f l))
    (define (lib-vector-map f v) (vector-map f v))
    (define (lib-map-many f . ls) (apply map f ls))
    (define (lib-map2 f a b) (map f a b))))
(import (core-library-test2))
(check "a library's vector-map, after the script redefined min and reverse" (lib-vector-map (lambda (x) (+ x 1)) #(1 2 3)) #(2 3 4))
(check "a library's two-list map, after the script redefined car, cdr and reverse" (lib-map2 + '(1 2) '(10 20)) '(11 22))
(check "a library's for-each" (let ((acc '())) (lib-for-each (lambda (x) (set! acc (cons x acc))) '(1 2 3)) acc) '(3 2 1))

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1))
