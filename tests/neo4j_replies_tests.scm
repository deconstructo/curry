;;; neo4j_replies_tests.scm — (curry neo4j) against a stand-in Bolt server in a second
;;; thread, which gives replies that a real server does not.
;;;
;;; Covers: replies that are nested too deeply, claim more bytes than they have, or are
;;; larger than 256 MB; errors in the middle of an exchange, after which the next query
;;; must not get the old replies; transactions that an error has ended; a server that
;;; closes the connection (#902). Parameters that share structure, whose encoding grows
;;; to 2^n parts, are refused at 256 MB (#898).

(import (scheme base) (scheme write) (scheme time) (scheme process-context)
        (curry network) (curry neo4j) (curry conditions)
        (only (srfi s18 multithreading) make-thread thread-start! thread-join!))

(define pass 0) (define fail 0)
(define (check label got expected)
  (if (equal? got expected) (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label) (display " got ") (write got)
             (display " expected ") (write expected) (newline) (set! fail (+ fail 1)))))
(define (contains? s part)
  (let ((n (string-length part)))
    (let loop ((i 0))
      (cond ((> (+ i n) (string-length s)) #f)
            ((string=? (substring s i (+ i n)) part) #t)
            (else (loop (+ i 1)))))))
(define (check-error label part thunk)
  (let ((got (guard (e (#t (error-object-message e))) (thunk) 'no-error)))
    (check label (if (and (string? got) (contains? got part)) 'raised got) 'raised)))

;;; ── The stand-in server ─────────────────────────────────────────────

(define-values (listener port)
  (let loop ((p (+ 20000 (modulo (current-jiffy) 20000))) (tries 0))
    (let ((l (guard (e (#t (if (> tries 50) (raise e) #f))) (tcp-listen p))))
      (if l (values l p) (loop (+ p 1) (+ tries 1))))))

;; A message in chunks of at most 65535 bytes
(define (framed bv)
  (let loop ((at 0) (parts '()))
    (if (= at (bytevector-length bv))
        (apply bytevector-append (reverse (cons (bytevector 0 0) parts)))
        (let ((n (min 65535 (- (bytevector-length bv) at))))
          (loop (+ at n)
                (cons (bytevector-copy bv at (+ at n))
                      (cons (bytevector (quotient n 256) (modulo n 256)) parts)))))))
(define (message . bytes-or-parts)
  (framed (apply bytevector-append
                 (map (lambda (x) (if (bytevector? x) x (bytevector x))) bytes-or-parts))))
(define (str s) (bytevector-append (bytevector (+ #x80 (string-length s))) (string->utf8 s)))

(define ok       (message #xB1 #x70 #xA0))
(define fields-n (message #xB1 #x70 #xA1 (str "fields") #x91 (str "n")))
(define failure  (message #xB1 #x7F #xA1 (str "message") (str "no good")))
(define ignored  (message #xB0 #x7E))
(define (record . value) (apply message #xB1 #x71 #x91 value))

;; Read one message; its tag, or 'eof
(define (read-tag in)
  (let loop ((tag #f))
    (let ((h (read-u8 in)))
      (if (eof-object? h) 'eof
          (let ((n (+ (* 256 h) (read-u8 in))))
            (if (= n 0) tag
                (let ((chunk (read-bytevector n in)))
                  (loop (or tag (bytevector-u8-ref chunk 1))))))))))

;; Serve one connection: each step is what to send after the next request (a list of
;; bytevectors), or 'close. The result is the list of the tags that came in.
(define (serve steps)
  (let* ((ports (tcp-accept listener)) (in (car ports)) (out (cdr ports)))
    (define (send bv) (write-bytevector bv out) (flush-output-port out))
    (define (finish tags) (close-port out) (close-port in) (reverse tags))
    (read-bytevector 20 in)
    (send (bytevector 0 0 4 4))
    (read-tag in)
    (send ok)
    (let loop ((steps steps) (tags '()))
      (if (and (pair? steps) (eq? (car steps) 'close)) (finish tags)
          (let ((tag (read-tag in)))
            (cond ((eq? tag 'eof) (finish tags))
                  ((null? steps) (finish (cons tag tags)))
                  (else (for-each send (car steps))
                        (loop (cdr steps) (cons tag tags)))))))))

;; Run body with a connection to a server that follows steps; then check the requests
(define (with-server label steps requests body)
  (let ((server (thread-start! (make-thread (lambda () (serve steps))))))
    (let ((db (neo4j-connect "127.0.0.1" port)))
      (body db)
      (neo4j-disconnect db)
      (check (string-append label ": the requests sent") (thread-join! server) requests))))

(define RUN #x10) (define PULL #x3F) (define RESET #x0F) (define BYE #x02)
(define BEGIN-TX #x11) (define COMMIT #x12) (define ROLLBACK #x13)
(define good (list (list fields-n) (list (record 42) ok)))
(define (query db) (neo4j-run db "RETURN 1 AS n"))
(define answer '(((n . 42))))

;;; ── Replies that cannot be decoded ──────────────────────────────────

(define (bad-reply label part . value)
  (with-server label
    (append (list (list fields-n) (list (apply record value) (record 1) ok) (list ok)) good)
    (list RUN PULL RESET RUN PULL BYE)
    (lambda (db)
      (check-error label part (lambda () (query db)))
      (check (string-append label ": the next query gets its own answer") (query db) answer))))

(bad-reply "lists nested 200000 deep" "nested more than" (make-bytevector 200000 #x91) 1)
(bad-reply "maps nested 100000 deep" "nested more than"
           (let ((bv (make-bytevector 300000 #xA1)))
             (let loop ((i 0))
               (when (< i 300000)
                 (bytevector-u8-set! bv (+ i 1) #x81) (bytevector-u8-set! bv (+ i 2) 97)
                 (loop (+ i 3))))
             bv) 1)
(bad-reply "structures nested 100000 deep" "nested more than"
           (let ((bv (make-bytevector 200000 #xB1)))
             (let loop ((i 1)) (when (< i 200000) (bytevector-u8-set! bv i 1) (loop (+ i 2))))
             bv) 1)
(bad-reply "bytes longer than the message" "bytes overrun" #xCE 255 255 255 255 1)
(bad-reply "a string longer than the message" "string overrun" #xD2 255 255 255 255 1)
(bad-reply "a list longer than the message" "list overrun" #xD6 255 255 255 255 1)
(bad-reply "an unknown marker" "unknown PackStream marker" #xC7)

(define (nested k) (if (= k 0) 7 (list (nested (- k 1)))))
(with-server "900 deep" (list (list fields-n) (list (record (make-bytevector 900 #x91) 7) ok))
  (list RUN PULL BYE)
  (lambda (db) (check "lists nested 900 deep are accepted" (query db) `(((n . ,(nested 900)))))))

(with-server "bytes" (list (list fields-n) (list (record #xCC 3 1 2 3) ok)) (list RUN PULL BYE)
  (lambda (db) (check "bytes" (query db) (list (list (cons 'n (bytevector 1 2 3)))))))

(with-server "large integers"
  (list (list fields-n)
        (list (record #xCB #x7F 255 255 255 255 255 255 255) (record #xCB #x80 0 0 0 0 0 0 0) ok))
  (list RUN PULL BYE)
  (lambda (db)
    (check "integers outside the fixnum range (#924)" (query db)
           '(((n . 9223372036854775807)) ((n . -9223372036854775808))))))

;;; ── Errors in the middle of an exchange ─────────────────────────────

(with-server "FAILURE on RUN" (append (list (list failure) (list ok)) good)
  (list RUN RESET RUN PULL BYE)
  (lambda (db)
    (check-error "FAILURE on RUN" "no good" (lambda () (query db)))
    (check "after FAILURE on RUN" (query db) answer)))
(with-server "FAILURE on PULL" (append (list (list fields-n) (list (record 1) failure) (list ok)) good)
  (list RUN PULL RESET RUN PULL BYE)
  (lambda (db)
    (check-error "FAILURE on PULL" "no good" (lambda () (query db)))
    (check "after FAILURE on PULL" (query db) answer)))
(with-server "IGNORED on PULL" (append (list (list fields-n) (list ignored) (list ok)) good)
  (list RUN PULL RESET RUN PULL BYE)
  (lambda (db)
    (check-error "IGNORED on PULL raises" "ignored" (lambda () (query db)))
    (check "after IGNORED on PULL" (query db) answer)))
;; The server is then waiting for PULL, and would refuse another RUN
(with-server "bad reply to RUN" (append (list (list (message #xB1 #x70 #xC7)) (list ok)) good)
  (list RUN RESET RUN PULL BYE)
  (lambda (db)
    (check-error "a reply to RUN that cannot be decoded" "unknown PackStream marker" (lambda () (query db)))
    (check "after a bad reply to RUN" (query db) answer)))
(with-server "RESET without an answer" (list (list failure) 'close)
  (list RUN)
  (lambda (db)
    (check-error "the first error is the one reported" "no good" (lambda () (query db)))
    (check-error "RESET failed, so the connection is refused" "connect again" (lambda () (query db)))))
(with-server "keep-alive" (list (list (bytevector 0 0 0 0) fields-n) (list (record 42) (bytevector 0 0) ok))
  (list RUN PULL BYE)
  (lambda (db) (check "empty chunks between messages are passed over" (query db) answer)))
(with-server "not Bolt" (list (list (framed (string->utf8 "HTTP/1.1 400"))))
  (list RUN)
  (lambda (db)
    (check-error "a reply that is not Bolt" "not a Bolt reply" (lambda () (query db)))
    (check-error "the connection is then refused" "connect again" (lambda () (query db)))))

(with-server "closed" (list 'close) '()
  (lambda (db)
    (check-error "a closed connection raises" "neo4j" (lambda () (query db)))
    (check-error "and again" "connect again" (lambda () (query db)))))

;;; handler-bind handlers run before the stack unwinds, inside the failed request

(let ((server (thread-start! (make-thread (lambda () (serve (list (list failure))))))) (calls 0))
  (let ((db (neo4j-connect "127.0.0.1" port)))
    (check-error "disconnecting in a handler-bind handler" "no good"
      (lambda ()
        (handler-bind ((#f (lambda (e) (set! calls (+ calls 1)) (neo4j-disconnect db))))
          (query db))))
    (check "the handler ran once" calls 1)
    (check "the connection is closed, with nothing more sent" (thread-join! server) (list RUN))
    (check-error "and its handle is refused" "" (lambda () (query db)))))
(with-server "query in a handler" (append (list (list failure) (list ok)) good good)
  (list RUN RESET RUN PULL RUN PULL BYE)
  (lambda (db)
    (let ((inner #f))
      (check-error "a query in a handler-bind handler: the first error is raised" "no good"
        (lambda ()
          (handler-bind ((#f (lambda (e) (set! inner (query db)))))
            (query db))))
      (check "and that query has its answer" inner answer)
      (check "and so has the next one" (query db) answer))))
(with-server "RESET fails, with a handler" (list (list failure) 'close) (list RUN)
  (lambda (db)
    (let ((seen '()))
      (check-error "RESET fails under handler-bind" "no good"
        (lambda ()
          (handler-bind ((#f (lambda (e) (set! seen (cons (error-object-message e) seen)))))
            (query db))))
      (check "the handler is not shown the failed RESET" (length seen) 1))))

;;; ── Transactions ended by an error ──────────────────────────────────

(with-server "failed transaction"
  (append (list (list ok) (list failure) (list ok)) good (list (list ok) (list ok)))
  (list BEGIN-TX RUN RESET RUN PULL BEGIN-TX COMMIT BYE)
  (lambda (db)
    (let ((tx (neo4j-begin-tx db)))
      (check-error "a query fails in the transaction" "no good" (lambda () (query tx)))
      (check-error "a later query in it is not run on its own" "ended this transaction" (lambda () (query tx)))
      (check-error "it cannot be committed" "ended this transaction" (lambda () (neo4j-commit tx)))
      (neo4j-rollback tx)
      (check-error "it is rolled back once" "no transaction is open" (lambda () (neo4j-rollback tx)))
      (check "the connection still works" (query db) answer)
      (let ((tx2 (neo4j-begin-tx db)))
        (neo4j-commit tx2)
        (check-error "a query in a committed transaction" "no transaction is open" (lambda () (query tx2)))))))

(with-server "bad reply to COMMIT"
  (list (list ok) (list (message #xB1 #x70 #xC7)) (list ok))
  (list BEGIN-TX COMMIT RESET BYE)
  (lambda (db)
    (let ((tx (neo4j-begin-tx db)))
      (check-error "a reply to COMMIT that cannot be decoded" "unknown PackStream marker" (lambda () (neo4j-commit tx)))
      (check-error "a query after it is not run on its own" "ended this transaction" (lambda () (query tx))))))
(with-server "two transactions"
  (append (list (list ok) (list failure) (list ok) (list ok)) good (list (list ok)))
  (list BEGIN-TX RUN RESET BEGIN-TX RUN PULL COMMIT BYE)
  (lambda (db)
    (let* ((tx1 (neo4j-begin-tx db))
           (failed (guard (e (#t 'raised)) (query tx1)))
           (tx2 (neo4j-begin-tx db)))
      (check-error "an old handle does not commit the next transaction" "later one" (lambda () (neo4j-commit tx1)))
      (check-error "nor roll it back" "later one" (lambda () (neo4j-rollback tx1)))
      (check-error "nor run a query in it" "later one" (lambda () (query tx1)))
      (check "the new transaction works" (query tx2) answer)
      (neo4j-commit tx2))))
;; The new connection can have the address of the old one
(let ((old #f))
  (with-server "first connection" (list (list ok)) (list BEGIN-TX BYE)
    (lambda (db) (set! old (neo4j-begin-tx db))))
  (with-server "second connection" (list (list ok) (list ok)) (list BEGIN-TX COMMIT BYE)
    (lambda (db)
      (let ((tx (neo4j-begin-tx db)))
        (check-error "a handle of a closed connection cannot roll back" "neo4j-rollback" (lambda () (neo4j-rollback old)))
        (neo4j-commit tx)))))
(with-server "undecodable reply in a transaction"
  (list (list ok) (list fields-n) (list (record #xC7) ok) (list ok))
  (list BEGIN-TX RUN PULL RESET BYE)
  (lambda (db)
    (let ((tx (neo4j-begin-tx db)))
      (check-error "undecodable" "unknown PackStream marker" (lambda () (query tx)))
      (check-error "the transaction is over" "ended this transaction" (lambda () (neo4j-commit tx)))
      (neo4j-rollback tx))))

;;; ── A connection that is refused ─────────────────────────────────────

(let ((server (thread-start! (make-thread
                (lambda ()
                  (let* ((ports (tcp-accept listener)) (in (car ports)) (out (cdr ports)))
                    (read-bytevector 20 in)
                    (write-bytevector (bytevector 0 0 4 4) out) (flush-output-port out)
                    (read-tag in)
                    (write-bytevector failure out) (flush-output-port out)
                    (let ((next (read-tag in))) (close-port out) (close-port in) next)))))))
  (check-error "a refused login raises" "no good" (lambda () (neo4j-connect "127.0.0.1" port)))
  (check "and closes the socket" (thread-join! server) 'eof))

;;; ── Sizes ───────────────────────────────────────────────────────────

(define (shared k) (let loop ((i 0) (v (make-string 1000000 #\a))) (if (= i k) v (loop (+ i 1) (list v v)))))
(with-server "shared parameter" good (list RUN PULL BYE)
  (lambda (db)
    (check-error "a parameter of 2^60 parts" "larger than 256 MB"
                 (lambda () (neo4j-run db "RETURN 1 AS n" (list (cons 'x (shared 60))))))
    (check "nothing was sent, and the next query works" (query db) answer)))

(with-server "huge reply"
  (list (let ((chunk (bytevector-append (bytevector 255 255) (make-bytevector 65535 #xC0))))
          (append (make-list 4096 chunk) (list (bytevector 255 255)))))
  (list RUN)
  (lambda (db)
    (check-error "a reply over 256 MB" "larger than 256 MB" (lambda () (query db)))
    (check-error "the connection is then refused" "connect again" (lambda () (query db)))))

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
