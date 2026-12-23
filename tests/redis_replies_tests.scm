;;; redis_replies_tests.scm — (curry redis) against a stand-in server in a second thread,
;;; so that it runs without Redis (redis_tests.scm needs a server).
;;; Covers: integers beyond the fixnum range, both ways (#924).

(import (scheme base) (scheme write) (scheme time) (scheme process-context)
        (curry network) (curry redis)
        (only (srfi s18 multithreading) make-thread thread-start! thread-join!))

(define pass 0) (define fail 0)
(define (check label got expected)
  (if (equal? got expected) (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label) (display " got ") (write got)
             (display " expected ") (write expected) (newline) (set! fail (+ fail 1)))))

(define-values (listener port)
  (let loop ((p (+ 20000 (modulo (current-jiffy) 20000))) (tries 0))
    (let ((l (guard (e (#t (if (> tries 50) (raise e) #f))) (tcp-listen p))))
      (if l (values l p) (loop (+ p 1) (+ tries 1))))))

;; Read a request, "*n" and then n times "$length" and the text; send reply. The result
;; is the list of the requests, each a list of strings.
(define (serve replies)
  (let* ((ports (tcp-accept listener)) (in (car ports)) (out (cdr ports)))
    (define (line)
      (let loop ((acc '()))
        (let ((b (read-u8 in)))
          (cond ((eof-object? b) #f)
                ((= b 13) (read-u8 in) (utf8->string (apply bytevector (reverse acc))))
                (else (loop (cons b acc)))))))
    (define (count l) (string->number (string-copy l 1)))
    (define (request)
      (let loop ((n (count (line))) (acc '()))
        (if (= n 0) (reverse acc)
            (let ((text (begin (line) (line)))) (loop (- n 1) (cons text acc))))))
    (let loop ((replies replies) (acc '()))
      (if (null? replies)
          (begin (close-port out) (close-port in) (reverse acc))
          (let ((r (request)))
            (write-bytevector (string->utf8 (car replies)) out)
            (flush-output-port out)
            (loop (cdr replies) (cons r acc)))))))

(let* ((server (thread-start! (make-thread (lambda ()
                 (serve '(":9223372036854775807\r\n" ":-9223372036854775808\r\n" "+OK\r\n" ":5\r\n"))))))
       (r (redis-connect "127.0.0.1" port)))
  (check "the largest integer" (redis-incr! r "a") 9223372036854775807)
  (check "the smallest integer, and a large increment" (redis-incrby! r "a" 9223372036854775807) -9223372036854775808)
  (check "an increment over 64 bits is refused, with nothing sent"
         (guard (e (#t 'raised)) (redis-incrby! r "a" 9223372036854775808)) 'raised)
  ;; the start of a refused command was sent, and became part of the next one (#930)
  (check "a key that is no string is refused, with nothing sent"
         (guard (e (#t 'raised)) (redis-set! r "a" 5)) 'raised)
  ;; larger than the first buffer of a command, so it has to grow
  (redis-set! r "long" (make-string 100000 #\x))
  (check "a small integer" (redis-incr! r "a") 5)
  (check "the requests" (thread-join! server)
         (list '("INCR" "a") '("INCRBY" "a" "9223372036854775807")
               (list "SET" "long" (make-string 100000 #\x)) '("INCR" "a"))))

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
