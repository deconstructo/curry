;;; eqv?, equal?, member, assoc and hash tables compare surreals by their terms (#688).

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(define w  (make-surreal '((1 . 1))))
(define w2 (make-surreal '((1 . 1))))

(check "= already true" (= w w2) #t)
(check "eqv? on equal terms" (eqv? w w2) #t)
(check "equal? on equal terms" (equal? w w2) #t)
(check "epsilon is 1/omega" (equal? epsilon (/ 1 w)) #t)
(check "memv finds it" (and (memv w2 (list 3 w)) #t) #t)
(check "member finds it" (and (member w2 (list w)) #t) #t)
(check "assoc finds it" (cdr (assoc w2 (list (cons w 1)))) 1)
(check "assv finds it" (cdr (assv w2 (list (cons w 1)))) 1)
(check "equal? inside a list" (equal? (list w 1) (list w2 1)) #t)

;; different terms are different
(check "other coefficient" (eqv? w (make-surreal '((1 . 2)))) #f)
(check "other exponent" (eqv? w (make-surreal '((2 . 1)))) #f)
(check "extra term" (eqv? w (make-surreal '((1 . 1) (0 . 1)))) #f)
(check "inexact coefficient is not eqv" (eqv? w (make-surreal '((1 . 1.0)))) #f)
(check "two terms, equal" (eqv? (make-surreal '((1 . 1) (0 . 1))) (+ w 1)) #t)
(check "a surreal is not a real" (eqv? w 1) #f)
(check "zero surreal" (eqv? (- w w2) 0) #t)
(check "finite surreal is the number" (eqv? (- (+ w 1) w) 1) #t)
(check "finite surreal against an inexact number" (eqv? (- (+ w 1) w) 1.0) #f)
(check "equal? of a finite surreal and a number" (equal? (make-surreal '((0 . 3))) 3) #t)
(check "finite surreals with different values" (eqv? (make-surreal '((0 . 3))) 4) #f)

;; keys of an equal?-based hash table and of a set
(let ((h (make-hash-table equal?)))
  (hash-table-set! h w 'a)
  (check "hash table lookup by terms" (hash-table-ref h w2 'none) 'a)
  (check "hash table other key" (hash-table-ref h (make-surreal '((1 . 2))) 'none) 'none))
(let ((h (make-hash-table equal?)))
  (hash-table-set! h 3 'three)
  (check "a finite surreal finds the number's key" (hash-table-ref h (make-surreal '((0 . 3))) 'none) 'three))
(let ((s (list->set (list w w2 1))))
  (check "a set holds equal surreals once" (set-size s) 2))

;; A surreal nested very deeply as a coefficient must not crash the hash: it either raises the
;; stack-overflow condition or, where the stack is large enough (ctest and `ulimit -s` can raise
;; the limit well past 8 MB), completes. Which of the two depends on the stack, not on curry.
(define (nest n) (let loop ((i 0) (s 1)) (if (= i n) s (loop (+ i 1) (make-surreal (list (cons 1 s)))))))
(check "hashing a very deep surreal raises or completes"
       (and (memq (guard (e (#t 'raised)) (hash-table-set! (make-hash-table equal?) (nest 200000) 1) 'ok)
                  '(ok raised))
            #t)
       #t)
(check "a surreal wrapped in a surreal is the number" (eqv? (make-surreal (list (cons 0 (make-surreal '((0 . 5)))))) 5) #t)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1) (exit 0))
