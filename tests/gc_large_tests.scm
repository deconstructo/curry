;;; gc_large_tests.scm -- objects over 8 KB, each in its own mapping
;;;
;;; Under curry's own collector (CURRY_GC=own) an object over 8 KB gets a
;;; mapping of its own, and a dead one is kept in a cache and reused for
;;; the next large object of the same mapping size, instead of being
;;; unmapped (src/gc/own_heap.c, large_cache). This file makes many large
;;; bignums, vectors and strings, keeps some and drops the rest, collects,
;;; makes more, and checks that every kept object is unchanged: a mapping
;;; reused while its object is still alive would overwrite it. Under Boehm
;;; the same checks hold.

(import (scheme base) (scheme write))

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(define (fact n) (let loop ((i 1) (a 1)) (if (> i n) a (loop (+ i 1) (* a i)))))

;; Bignums: 8000! is about 92,000 bits, 11.5 KB (over the 8 KB limit, with
;; room to spare if the bignum header grows).
(define f8000 (fact 8000))
(define kept-big
  (let loop ((k 0) (acc '()))
    (if (= k 20) acc
        (let ((x (fact 8000)))          ; the intermediate products die
          (gc)
          (loop (+ k 1) (if (even? k) (cons x acc) acc))))))
(check "kept bignums are unchanged" (map (lambda (x) (= x f8000)) kept-big) (make-list 10 #t))
(check "a bignum computed after reuse" (= (fact 8000) f8000) #t)
(check "quotient of reused bignums" (quotient (* f8000 8001) f8000) 8001)

;; Vectors: 2000 elements is 16 KB, a scanned large object.
(define (make-big-vector k)
  (let ((v (make-vector 2000 #f)))
    (do ((i 0 (+ i 1))) ((= i 2000) v)
      (vector-set! v i (list k i)))))
(define (vector-ok? v k)
  (let loop ((i 0))
    (or (= i 2000)
        (and (equal? (vector-ref v i) (list k i)) (loop (+ i 1))))))
(define kept-vec
  (let loop ((k 0) (acc '()))
    (if (= k 300) acc
        (let ((v (make-big-vector k)))
          (if (= 0 (modulo k 50)) (gc))
          (loop (+ k 1) (if (= 0 (modulo k 10)) (cons (cons k v) acc) acc))))))
(gc)
(define more (let loop ((k 0) (acc '())) (if (= k 100) acc (loop (+ k 1) (cons (make-big-vector (- k)) acc)))))
(gc)
(check "kept vectors are unchanged"
       (map (lambda (p) (vector-ok? (cdr p) (car p))) kept-vec) (make-list 30 #t))
(check "vectors made after reuse"
       (let loop ((l more) (k 99)) (or (null? l) (and (vector-ok? (car l) (- k)) (loop (cdr l) (- k 1))))) #t)
(check "a fresh large vector is filled as asked"
       (let ((v (make-vector 3000 'x))) (and (eq? (vector-ref v 0) 'x) (eq? (vector-ref v 2999) 'x))) #t)

;; Strings: 20000 characters, a large object.
(define (big-string k) (make-string 20000 (integer->char (+ 65 (modulo k 26)))))
(define kept-str
  (let loop ((k 0) (acc '()))
    (if (= k 200) acc
        (let ((s (big-string k)))
          (if (= 0 (modulo k 40)) (gc))
          (loop (+ k 1) (if (= 0 (modulo k 20)) (cons (cons k s) acc) acc))))))
(gc)
(let loop ((k 0)) (if (< k 100) (begin (big-string (+ k 7)) (loop (+ k 1)))))
(gc)
(check "kept strings are unchanged"
       (map (lambda (p) (string=? (cdr p) (big-string (car p)))) kept-str) (make-list 10 #t))

(newline)
(display "gc_large: ") (display pass) (display " passed, ")
(display fail) (display " failed") (newline)
(exit (if (= fail 0) 0 1))
