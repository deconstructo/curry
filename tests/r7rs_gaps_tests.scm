;;; Four R7RS gaps (#519, #521, #522, #525): equal? terminates on circular
;;; structure, hex complex literals with an e digit before the sign,
;;; polar notation magnitude@angle, and make-parameter converting its
;;; initial value.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

;; #525: (make-parameter value converter) starts at (converter value).
(define p (make-parameter 5 (lambda (x) (* x 10))))
(check "make-parameter converts the initial value" (p) 50)
(check "parameterize converts the new value" (parameterize ((p 2)) (p)) 20)
(check "and restores the converted initial value" (p) 50)
(check "no converter: the value as given" ((make-parameter 'a)) 'a)
(check "a converter that raises on the initial value raises from make-parameter"
       (guard (e (#t 'raised)) (make-parameter 'bad (lambda (x) (if (eq? x 'bad) (raise 'no) x))))
       'raised)

;; #519: equal? on circular structure terminates.
(define (lastp l) (if (pair? (cdr l)) (lastp (cdr l)) l))
(define (circ . xs) (let ((l (apply list xs))) (set-cdr! (lastp l) l) l))
(check "two circular lists, same cycle" (equal? (circ 1) (circ 1)) #t)
(check "circular lists of different periods, same unfolding" (equal? (circ 1) (circ 1 1)) #t)
(check "circular lists that differ" (equal? (circ 1 2) (circ 1 3)) #f)
(check "circular list against a long proper list" (equal? (circ 1) (make-list 1000 1)) #f)
(define v (vector 1 #f)) (vector-set! v 1 v)
(define w (vector 1 #f)) (vector-set! w 1 w)
(check "self-containing vectors" (equal? v w) #t)
(define cc (list 1)) (set-car! cc cc)
(define dd (list 1)) (set-car! dd dd)
(check "a car cycle" (equal? cc dd) #t)
(define x1 (list 1 2)) (set-car! (cdr x1) x1)
(define x2 (list 1 2)) (set-car! (cdr x2) x2)
(check "a cycle through car and cdr" (equal? x1 x2) #t)
(check "acyclic data is unchanged"
       (list (equal? '(1 (2 #(3 "x")) . 4) '(1 (2 #(3 "x")) . 4))
             (equal? '(1 2) '(1 3)) (equal? "ab" "ab") (equal? #u8(1 2) #u8(1 2)))
       '(#t #f #t #t))
(check "long lists, equal and not"
       (list (equal? (make-list 300000 1) (make-list 300000 1))
             (equal? (make-list 300000 1) (append (make-list 299999 1) (list 2))))
       '(#t #f))
;; Deep nesting does not depend on the C stack (#652).
(define (nest-list n) (let loop ((i 0) (x 1)) (if (= i n) x (loop (+ i 1) (list x)))))
(check "120000-deep nesting" (equal? (nest-list 120000) (nest-list 120000)) #t)
(check "120000-deep nesting, different leaves"
       (equal? (nest-list 120000) (let loop ((i 0) (x 2)) (if (= i 120000) x (loop (+ i 1) (list x)))))
       #f)
(define (self-vector n) (let ((v (make-vector n 0))) (vector-set! v (- n 1) v) v))
(check "large self-containing vectors" (equal? (self-vector 10000) (self-vector 10000)) #t)
(check "1500000-deep nesting"
       (equal? (nest-list 1500000) (nest-list 1500000)) #t)
(define (nest-vec n leaf) (let loop ((i 0) (x leaf)) (if (= i n) x (loop (+ i 1) (vector x i)))))
(check "300000-deep vectors, equal and not"
       (list (equal? (nest-vec 300000 1) (nest-vec 300000 1))
             (equal? (nest-vec 300000 1) (nest-vec 300000 2)))
       '(#t #f))
(define (left-tree n leaf) (let loop ((i 0) (x leaf)) (if (= i n) x (loop (+ i 1) (cons x (list i))))))
(check "200000-deep with containers in car and cdr"
       (list (equal? (left-tree 200000 1) (left-tree 200000 1))
             (equal? (left-tree 200000 1) (left-tree 200000 2)))
       '(#t #f))
;; A circular key in a lookup: no hang (an overflow from hashing would also do).
(check "a circular key in an equal? hash table lookup ends"
       (let ((t (make-hash-table equal?)))
         (hash-table-set! t 'k 1)
         (and (memq (guard (e ((and (error-object? e) (eq? (error-object-code e) 'stack-overflow)) 'raised))
                      (hash-table-ref t (circ 1) 'none))
                    '(raised none))
              #t))
       #t)

;; #521: from radix 15 on, e is a digit, not an exponent marker.
(check "#x1e+2i" (string->number "#x1e+2i") 30+2i)
(check "radix 16 argument" (string->number "1e+2i" 16) 30+2i)
(check "#x literal in source" #x1e+2i 30+2i)
(check "decimal exponents are unchanged"
       (list (string->number "1e+5-2E+3i") (string->number "1e5+2i") (string->number "1e2+3e1i"))
       (list 100000.0-2000.0i 100000.0+2i 100.0+30.0i))

;; #522: polar notation.
(check "1@0 is 1, exact" (string->number "1@0") 1)
(check "#e and exact zero angle" (string->number "#e2@0") 2)
(check "a quarter turn" (let ((z (string->number "1@1.5707963267948966")))
                          (and (< (abs (real-part z)) 1e-12) (= (imag-part z) 1.0)))
       #t)
(check "in source" (let ((z 2@3.0)) (< (abs (- (magnitude z) 2.0)) 1e-12)) #t)
(check "angle round trip" (< (abs (- (angle (string->number "1@0.5")) 0.5)) 1e-12) #t)
(check "#e makes it exact" (exact? (string->number "#e2@1")) #t)
(check "#i and #e apply to the result, the same in the reader and string->number"
       (list (string->number "#i1@0") #i1@0 (string->number "#e1.5@0") #e1.5@0)
       '(1.0 1.0 3/2 3/2))
(check "radix applies to both parts" (string->number "#x10@0") 16)
(check "malformed polar text is not a number"
       (map string->number '("1@" "@1" "1@2@3" "1+2i@1" "a@1"))
       '(#f #f #f #f #f))
(check "a symbol with @ still reads as a symbol" (symbol? 'a@b) #t)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
