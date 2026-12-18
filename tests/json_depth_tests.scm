;;; json: long arrays, deep and circular data, unfinished input (#763, and the
;;; 1024-element limit found with it).
(import (scheme base) (scheme write) (scheme file) (scheme process-context)
        (curry json))

(define pass 0)
(define fail 0)
(define (check name got want)
  (if (equal? got want)
      (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display name)
             (display " got ") (write got)
             (display " want ") (write want) (newline))))
(define-syntax raises
  (syntax-rules ()
    ((_ expr) (guard (e (#t 'raised)) expr 'returned))))

(define (numbers n)
  (let ((v (make-vector n)))
    (do ((i 0 (+ i 1))) ((= i n) v) (vector-set! v i i))))
(define long (numbers 100000))
(check "long array" (equal? (json-parse (json-stringify long)) long) #t)
(check "long array inside an object"
  (let ((r (json-parse (string-append "{\"a\":" (json-stringify (numbers 3000)) ",\"b\":1}"))))
    (list (vector-length (cdr (assoc "a" r))) (cdr (assoc "b" r))))
  '(3000 1))

(define (nested n) (string-append (make-string n #\[) (make-string n #\])))
(check "moderate nesting" (vector? (json-parse (nested 500))) #t)
(check "deep input" (list (raises (json-parse (make-string 2000000 #\[)))
                          (raises (json-parse (nested 100000)))
                          (raises (json-read (open-input-string (make-string 100000 #\{)))))
       '(raised raised raised))
(check "deep value" (raises (json-stringify (let loop ((i 0) (v 1)) (if (= i 100000) v (loop (+ i 1) (list v))))))
       'raised)

(define self (vector 1 2))
(vector-set! self 1 self)
(define ring (list 1 2))
(set-cdr! (cdr ring) ring)
(define car-ring (list 1))
(set-car! car-ring car-ring)
(check "circular values"
  (list (raises (json-stringify self)) (raises (json-stringify ring))
        (raises (json-stringify car-ring)) (raises (json-stringify (list (cons "k" ring)))))
  '(raised raised raised raised))

(define path "json_depth_test.json")
(json-dump-file (vector 1 2 3) path)
(check "a value that cannot be written leaves the file"
  (list (raises (json-dump-file self path)) (json-load-file path))
  (list 'raised (vector 1 2 3)))
(delete-file path)

(check "unfinished objects"
  (map (lambda (s) (raises (json-parse s))) '("{\"a\":1, " "{ " "{\"a\":1,"))
  '(returned returned returned))
(check "malformed containers"
  (map (lambda (s) (raises (json-parse s))) '("[x" "[1,@]" "{x:1}" "{\"a\":1 2}"))
  '(raised raised raised raised))

(check "continued-fraction terms"
  (list (length (continued-fraction 3.5 100000))
        (raises (continued-fraction 3.14 100000000))
        (raises (continued-fraction 3.14 4294967296))
        (continued-fraction 3.14 -1))
  '(2 raised raised ()))

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
