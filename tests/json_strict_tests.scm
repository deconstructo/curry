;;; json: the strict reader and the writer fixes of #790. The same reader is
;;; used by (curry mcp), (curry lsp) and (curry graphql) (#806); their tests
;;; send it bad input too.
(import (scheme base) (scheme write) (scheme file) (scheme complex)
        (scheme process-context) (curry json))

(define pass 0)
(define fail 0)
(define (check name got want)
  (if (equal? got want)
      (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display name)
             (display " got ") (write got)
             (display " want ") (write want) (newline))))
(define (raises? thunk) (guard (e (#t #t)) (thunk) #f))
(define (rejects s) (raises? (lambda () (json-parse s))))
(define (all-true n) (make-list n #t))

;; ---- text that is not JSON
(check "rejected: containers"
  (map rejects '("[1,]" "[,1]" "[1 2]" "[,]" "{\"a\":}" "{\"a\" 1}" "{\"a\":1,}" "{,}" "{a:1}"
                 "{\"a\":1 \"b\":2}" "[1" "[" "{" "{\"a\"" "{\"a\":" "]" "}" "[}" "{]"))
  (all-true 19))
(check "rejected: numbers"
  (map rejects '("01" "-01" "1." ".5" "+1" "-" "--1" "1e" "1e+" "1.e2" "0x10" "1_0" "Infinity" "NaN" "-Infinity" "1e999"))
  (all-true 16))
(check "rejected: literals"
  (map rejects '("tru" "nul" "fals" "trueish" "nullx" "True" "NULL" "undefined"))
  (all-true 8))
(check "rejected: text after the value"
  (map rejects '("[1] x" "1 2" "{} {}" "\"a\" \"b\"" "true false" "[]]"))
  (all-true 6))
(check "rejected: empty" (map rejects '("" "   " "\n")) '(#t #t #t))
(check "rejected: strings"
  (map rejects '("\"abc" "\"abc\\" "\"\\q\"" "\"\\u12\"" "\"\\u12G4\"" "\"\\x41\"" "'a'"
                 "\"a\tb\"" "\"a\nb\"" "\"\x01;\""))
  (all-true 10))
(check "rejected: lone surrogates"
  (map rejects '("\"\\ud800\"" "\"\\udc00\"" "\"\\ud800x\"" "\"\\ud800\\u0041\"" "\"\\udbff\\ud800\""))
  '(#t #t #t #t #t))
(check "rejected: invalid UTF-8"
  (map (lambda (bytes) (raises? (lambda () (json-read (open-input-bytevector (apply bytevector bytes))))))
       '((34 255 34) (34 195 34) (34 128 34) (34 192 128 34) (34 237 160 128 34) (34 244 144 128 128 34)))
  '(#t #t #t #t #t #t))
(check "rejected: the vertical tab and form feed are not white space"
  (list (rejects "[1,\x0B;2]") (rejects "\x0C;[]")) '(#t #t))

;; ---- text that is JSON
(check "accepted: white space" (json-parse " \t\r\n[ 1 ,\n2 ]\r\n") #(1 2))
(check "accepted: scalars at the top"
  (list (json-parse "true") (json-parse "false") (json-parse "null") (json-parse "-0") (json-parse "\"x\""))
  (list #t #f #f 0 "x"))
(check "accepted: numbers"
  (json-parse "[0, -1, 10, 1.5, -0.5, 1e2, 1E+2, 1e-2, 0.5e1, 12345678901234567890, -0.0]")
  (vector 0 -1 10 1.5 -0.5 100.0 100.0 0.01 5.0 12345678901234567890 -0.0))
(check "accepted: nesting" (json-parse "{\"a\":[1,{\"b\":[]}],\"c\":{}}")
  '(("c") ("a" . #(1 (("b" . #()))))))

;; ---- [] is an empty vector, and writes back as []
(check "[] parses to an empty vector" (json-parse "[]") (vector))
(check "an empty vector writes as []" (json-stringify (vector)) "[]")
(check "[] round trips" (json-stringify (json-parse "[[],[[]],{}]")) "[[],[[]],null]")
(check "an empty array inside an object" (json-parse "{\"a\":[]}") (list (cons "a" (vector))))

;; ---- \u escapes
(check "\\u escapes" (json-parse "\"\\u0041\\u00e9\\u20ac\"") "A\x00E9;\x20AC;")
(check "a surrogate pair is one character"
  (let ((s (json-parse "\"\\ud83d\\ude00\"")))
    (list (string-length s) (char->integer (string-ref s 0))))
  '(1 #x1F600))
(check "a surrogate pair among other text" (json-parse "\"a\\uD83D\\uDE00b\"") "a\x1F600;b")
(check "\\u0000 is kept, not a cut-off"
  (let ((s (json-parse "\"a\\u0000b\"")))
    (list (string-length s) (char->integer (string-ref s 1))))
  '(3 0))
(check "UTF-8 in the text is kept" (json-parse "\"h\x00E9;llo \x1F600;\"") "h\x00E9;llo \x1F600;")
(check "all the simple escapes" (json-parse "\"\\\"\\\\\\/\\b\\f\\n\\r\\t\"") "\"\\/\x08;\x0C;\n\r\t")

;; ---- the writer
(check "control characters are escaped"
  (json-stringify (string #\x01 #\x1f #\return #\x08 #\x0C #\newline #\tab #\" #\\))
  "\"\\u0001\\u001f\\r\\b\\f\\n\\t\\\"\\\\\"")
(check "a NUL is escaped, and read back"
  (let ((s (string #\a (integer->char 0) #\b)))
    (list (json-stringify s) (equal? (json-parse (json-stringify s)) s)))
  (list "\"a\\u0000b\"" #t))
(check "every control character round trips"
  (let loop ((i 0))
    (cond ((= i 32) #t)
          ((let ((s (string (integer->char i)))) (equal? (json-parse (json-stringify s)) s)) (loop (+ i 1)))
          (else i)))
  #t)
(check "non-ASCII text is written as it is" (json-stringify "h\x00E9;llo \x1F600;") "\"h\x00E9;llo \x1F600;\"")
(check "a string round trips" (let ((s "line1\nline2\t\"q\" \x00E9; \x1F600;")) (equal? (json-parse (json-stringify s)) s)) #t)
(check "a symbol key is written as a string" (json-stringify '((a . 1))) "{\"a\":1}")
(check "output has no raw control character"
  (let ((out (json-stringify (list (cons "k\x01;" "v\x02;")))))
    (let loop ((i 0)) (cond ((= i (string-length out)) #t)
                            ((< (char->integer (string-ref out i)) 32) #f)
                            (else (loop (+ i 1))))))
  #t)

;; ---- a number that is not real
(check "a complex number is an error, not its real part"
  (list (raises? (lambda () (json-stringify (make-rectangular 1 2))))
        (raises? (lambda () (json-stringify (vector 1 (make-rectangular 1.5 -2.5)))))
        (raises? (lambda () (json-stringify (list (cons "z" (make-polar 1 2)))))))
  '(#t #t #t))
(check "a real number with a zero imaginary part is still a number"
  (json-stringify (make-rectangular 3 0)) "3")
(check "an exact ratio is still written" (json-stringify (/ 1 4)) "0.25")

;; ---- circular values
(define (timed-raises? thunk) (raises? thunk))
(check "a list that reaches itself through a car"
  (let ((l (list 1 2 3))) (set-car! (cdr l) l) (timed-raises? (lambda () (json-stringify l)))) #t)
(check "a long list that reaches itself through a car (was 12 s)"
  (let ((l (make-list 20000 1))) (set-car! (list-tail l 19999) l) (timed-raises? (lambda () (json-stringify l)))) #t)
(check "a vector that holds itself"
  (let ((v (vector 1 2))) (vector-set! v 0 v) (timed-raises? (lambda () (json-stringify v)))) #t)
(check "an alist whose value is the alist"
  (let* ((a (list (cons "k" 1)))) (set-cdr! (car a) a) (timed-raises? (lambda () (json-stringify a)))) #t)
(check "a value that is shared but not circular is fine"
  (let ((x (vector 1 2))) (json-stringify (list x x (list x))))
  "[[1,2],[1,2],[[1,2]]]")
(check "the same list twice in a row" (let ((l (list 1 2))) (json-stringify (vector l l))) "[[1,2],[1,2]]")

;; ---- files and ports
(check "json-dump-file to a path that cannot be opened raises"
  (raises? (lambda () (json-dump-file (vector 1) "/nonexistent-directory-for-json-test/x.json"))) #t)
(check "json-read: text after the value is an error"
  (raises? (lambda () (json-read (open-input-string "[1] [2]")))) #t)
(check "json-read reads one value from a port" (json-read (open-input-string " {\"a\" : [1, 2]} ")) '(("a" . #(1 2))))

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
