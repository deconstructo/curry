;;; graphql_tests.scm — (curry graphql) issue #165 regression (unchecked
;;; handle-argument bytevector cast).
;;;
;;; No dedicated test file existed for this module before. A live query
;;; needs a real GraphQL endpoint, so this only covers the #165
;;; regression -- a forged handle is rejected before any network access
;;; is ever attempted.

(import (scheme base) (scheme write) (curry graphql) (curry network) (curry sync))

(define pass 0)
(define fail 0)

(define (check label got expected)
  (if (equal? got expected)
      (begin (display "PASS: ") (display label) (newline)
             (set! pass (+ pass 1)))
      (begin (display "FAIL: ") (display label)
             (display " — got ") (write got)
             (display "  expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(define (raises? thunk)
  (guard (e (#t #t)) (thunk) #f))

;;; ── Issue #165: unchecked handle-argument bytevector cast ───────────
;;;
;;; val_to_gql checked NOTHING at all -- not even a tag, let alone that
;;; the cdr was really a pointer-holding bytevector. Confirmed
;;; reproducible SIGSEGV via
;;; (graphql-query (cons 'graphql-client 42) "{x}") pre-fix.
(check "graphql-query rejects a forged handle (was a reproducible SIGSEGV)"
  (raises? (lambda () (graphql-query (cons 'graphql-client 42) "{x}"))) #t)
(check "graphql-query rejects a non-pair argument (was a reproducible SIGSEGV)"
  (raises? (lambda () (graphql-query 42 "{x}"))) #t)

;;; ── Issue #189: unchecked direct scalar argument casts ──────────────
;;; graphql-client passed av[0] straight to curry_string with no
;;; curry_is_string check.
(check "graphql-client rejects a non-string URL"
  (raises? (lambda () (graphql-client 42))) #t)

;;; ── Issue #192: unchecked list-element casts, one layer deeper ──────
;;; alist_to_json only validated the FIRST vars-alist element's shape
;;; before dispatching into the alist path; every later element's
;;; curry_car/curry_string was unguarded. Runs before any network I/O.
(check "graphql-query rejects a vars alist whose 2nd element isn't a pair"
  (raises? (lambda ()
    (graphql-query (graphql-client "http://example.invalid") "{x}"
                    (list (cons "a" 1) 42)))) #t)

;;; ── Issue #789: the response parser and the variables writer ────────
;;;
;;; The response parser read past the end of the buffer on a response that
;;; ended in a backslash, looped for ever (allocating) on "[x", cut strings
;;; at 4095 bytes, had no depth limit, and returned arrays in the wrong
;;; order. val_to_json had no depth or cycle check. These tests run a small
;;; server on loopback that gives each request the next canned response.

(define gql-port 17983)

(define (deep-open n) (make-string n #\[))
(define (deep-closed n) (string-append (make-string n #\[) (make-string n #\])))

(define responses
  (list
   "{\"data\":{\"a\":[1,2,3],\"s\":\"x\\ny\"}}"                      ; 0 ordinary
   "{\"data\":\"abc\\"                                                 ; 1 ends in a backslash
   "[x"                                                               ; 2 not JSON
   (string-append "{\"data\":\"" (make-string 10000 #\a) "\"}")      ; 3 long string
   (deep-open 5000)                                                   ; 4 nested too deep
   (string-append "{\"data\":" (deep-closed 100) "}")                ; 5 nested, within the limit
   "{\"data\":[1 2]}"                                                 ; 6 missing comma
   "{\"data\":{\"a\" 1}}"                                             ; 7 missing colon
   "{\"data\":[[1,2],[3],[]]}"                                        ; 8 nested arrays
   "{\"data\":\"\\u0041\\ud83d\\ude00\\u00e9\"}"                       ; 9 \u escapes and a surrogate pair
   "{\"data\":\"\\ud83d\"}"                                          ; 10 a lone surrogate
   "{\"data\":[1,]}"                                                ; 11 trailing comma
   "{\"data\":1} extra"                                             ; 12 text after the value
   "{\"data\":01}"                                                  ; 13 leading zero
   "{\"data\":\"a\\u0000b\"}"                                       ; 14 a NUL in a string
   "{\"data\":1}"                                                  ; 15 for the request body check
   "{\"data\":1}" "{\"data\":1}" "{\"data\":1}"                  ; 16-18 headers, three requests
   "{\"data\":1}"))                                                 ; 19 a U+0000 in the query

(define gql-listener (tcp-listen gql-port))

(define last-request-body "")   ; the body of the request the server read last
(define last-request-headers '()) ; its header lines, without the request line
(define (read-request! in)
  ;; headers up to the blank line, then Content-Length bytes of body
  (set! last-request-headers '())
  (read-line in)                  ; the request line
  (let loop ((len 0))
    (let ((line (read-line in)))
      (if (and (string? line) (not (string=? line "")) (not (string=? line "\r")))
          (set! last-request-headers (cons (string-trim-both line) last-request-headers)))
      (cond ((or (eof-object? line) (string=? line "") (string=? line "\r"))
             (if (> len 0) (read-string len in) ""))
            ((and (> (string-length line) 15)
                  (string-ci=? (substring line 0 15) "content-length:"))
             (loop (string->number (string-trim-both (substring line 15 (string-length line))))))
            (else (loop len))))))

(define (string-trim-both s)
  (let loop ((a 0) (b (string-length s)))
    (cond ((and (< a b) (memv (string-ref s a) '(#\space #\return))) (loop (+ a 1) b))
          ((and (< a b) (memv (string-ref s (- b 1)) '(#\space #\return))) (loop a (- b 1)))
          (else (substring s a b)))))

(define gql-server
  (spawn (lambda ()
    (for-each
     (lambda (body)
       (let* ((conn (tcp-accept gql-listener))
              (in (car conn)) (out (cdr conn)))
         (set! last-request-body (read-request! in))
         (write-string "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " out)
         (write-string (number->string (string-length body)) out)
         (write-string "\r\n\r\n" out)
         (write-string body out)
         (flush-output-port out)
         (close-port in) (close-port out)))
     responses))))

(define gql-client (graphql-client (string-append "http://127.0.0.1:" (number->string gql-port) "/")))
(define (ask) (graphql-query gql-client "{x}"))

(define r0 (ask))
(check "response: an array keeps its order" (cdr (assoc "a" r0)) '(1 2 3))
(check "response: an escape in a string" (cdr (assoc "s" r0)) "x\ny")
(check "response ending in a backslash raises (was a heap over-read)"
  (raises? ask) #t)
(check "response \"[x\" raises (was an endless loop)"
  (raises? ask) #t)
(check "a 10000-character string is not cut (was cut at 4095)"
  (string-length (ask)) 10000)
(check "5000 levels of nesting raise (was unbounded recursion)"
  (raises? ask) #t)
(check "100 levels of nesting are read (the innermost [] is the empty list)"
  (let loop ((v (ask)) (n 0)) (if (pair? v) (loop (car v) (+ n 1)) n)) 99)
(check "an array with a missing comma raises" (raises? ask) #t)
(check "an object with a missing colon raises" (raises? ask) #t)
(check "nested arrays keep their order" (ask) '((1 2) (3) ()))

(check "\\u escapes and a surrogate pair are decoded (#806)"
  (let ((s (ask))) (list (string-length s) (string-ref s 0) (char->integer (string-ref s 1)) (char->integer (string-ref s 2))))
  (list 3 #\A #x1F600 #xE9))
(check "a lone surrogate raises" (raises? ask) #t)
(check "a trailing comma raises" (raises? ask) #t)
(check "text after the value raises" (raises? ask) #t)
(check "a number with a leading zero raises" (raises? ask) #t)
(check "a NUL in a string raises (C code compares with strcmp)" (raises? ask) #t)

(define (has-char? s c)
  (let loop ((i 0)) (cond ((= i (string-length s)) #f) ((char=? (string-ref s i) c) #t) (else (loop (+ i 1))))))
(define (contains? s sub)
  (let ((n (string-length sub)))
    (let loop ((i 0)) (cond ((> (+ i n) (string-length s)) #f)
                            ((string=? (substring s i (+ i n)) sub) #t)
                            (else (loop (+ i 1)))))))
(graphql-query gql-client (string #\{ (integer->char 1) #\x (integer->char 31) (integer->char 8) #\}))
(check "control characters in the query are escaped in the request (#806)"
  (list (contains? last-request-body "\\u0001x\\u001f\\b")
        (has-char? last-request-body (integer->char 1))
        (has-char? last-request-body (integer->char 31)))
  '(#t #f #f))


;;; A client's header list: gql_post appended Content-Type to it on every
;;; request, so it grew by one header per request (and leaked a new list for a
;;; client without headers); headers were cut at 511 bytes.
(define (prefixed? s p) (and (>= (string-length s) (string-length p)) (string-ci=? (substring s 0 (string-length p)) p)))
(define (count-headers name) (length (filter-headers name)))
(define (filter-headers name)
  (let loop ((l last-request-headers) (acc '()))
    (cond ((null? l) acc) ((prefixed? (car l) name) (loop (cdr l) (cons (car l) acc))) (else (loop (cdr l) acc)))))
(define long-token (make-string 600 #\t))
(define gql-client2 (graphql-client (string-append "http://127.0.0.1:" (number->string gql-port) "/")
                                    (list (cons "X-Token" long-token))))
(graphql-query gql-client2 "{x}")
(graphql-query gql-client2 "{x}")
(graphql-query gql-client2 "{x}")
(check "one Content-Type header on the third request (it grew by one per request)"
  (count-headers "content-type:") 1)
(check "a 600-byte header arrives whole (was cut at 511 bytes)"
  (let ((h (filter-headers "x-token:"))) (and (pair? h) (string-length (car h))))
  (+ (string-length "X-Token: ") 600))
(graphql-query gql-client (string #\{ #\a (integer->char 0) #\b #\}))
(check "a U+0000 in the query is sent as \\u0000 (the query was cut there)"
  (contains? last-request-body "a\\u0000b") #t)

(tcp-close gql-listener)

;;; The variables are checked before anything is written or sent, so these
;;; need no server.
(define (mentions? e text)
  (let ((m (and (error-object? e) (error-object-message e))))
    (and (string? m)
         (let ((n (string-length text)))
           (let loop ((i 0))
             (cond ((> (+ i n) (string-length m)) #f)
                   ((string=? (substring m i (+ i n)) text) #t)
                   (else (loop (+ i 1)))))))))
(define bad-client (graphql-client "http://127.0.0.1:1/"))
(define (nest n) (if (= n 0) 1 (list (nest (- n 1)))))
(check "variables nested 100 deep pass the check (then fail to connect)"
  (raises? (lambda () (graphql-query bad-client "{x}" (nest 100)))) #t)
(check "variables nested 5000 deep are refused before connecting"
  (guard (e (#t (mentions? e "nested too deeply")))
    (graphql-query bad-client "{x}" (nest 5000)) #f) #t)
(define circular (list (cons "a" 1) (cons "b" 2)))
(set-cdr! (cdr circular) circular)
(check "a circular variables list is refused (was an endless loop)"
  (guard (e (#t (mentions? e "circular")))
    (graphql-query bad-client "{x}" circular) #f) #t)
(check "an improper variables list is refused"
  (raises? (lambda () (graphql-query bad-client "{x}" (cons (cons "a" 1) 5)))) #t)

;;; ════════════════════════════════════════════════════════════
;;; Summary
;;; ════════════════════════════════════════════════════════════

(newline)
(display pass) (display " passed, ")
(display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
