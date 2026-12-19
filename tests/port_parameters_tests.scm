;;; current-input-port, current-output-port and current-error-port are parameter
;;; objects (R7RS 6.13.1), so parameterize can rebind them (#797), and the
;;; with-...-file and with-output-to-string forms bind them the same way.
(import (scheme base) (scheme write) (scheme read) (scheme file)
        (scheme process-context) (scheme case-lambda))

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

(define stdout (current-output-port))
(define stderr (current-error-port))
(define stdin (current-input-port))

;; ---- output
(check "the example from the issue"
  (let ((out (open-output-string)))
    (parameterize ((current-output-port out)) (display "x"))
    (get-output-string out))
  "x")
(check "every default-port writer"
  (let ((out (open-output-string)))
    (parameterize ((current-output-port out))
      (display "a") (write "b") (write-string "c") (write-char #\d) (newline)
      (write-shared 'e) (write-simple 'f) (flush-output-port))
    (get-output-string out))
  "a\"b\"cd\nef")
(check "write-u8 to a binary port"
  (let ((out (open-output-bytevector)))
    (parameterize ((current-output-port out)) (write-u8 7) (write-u8 9))
    (get-output-bytevector out))
  (bytevector 7 9))
(check "the port is restored" (eq? (current-output-port) stdout) #t)
(check "restored after a raise"
  (let ((out (open-output-string)))
    (guard (e (#t #f)) (parameterize ((current-output-port out)) (error "x")))
    (eq? (current-output-port) stdout))
  #t)
(check "restored after an escape"
  (let ((out (open-output-string)))
    (call/cc (lambda (k) (parameterize ((current-output-port out)) (k 1))))
    (eq? (current-output-port) stdout))
  #t)
(check "nested"
  (let ((a (open-output-string)) (b (open-output-string)))
    (parameterize ((current-output-port a))
      (display "1")
      (parameterize ((current-output-port b)) (display "2"))
      (display "3"))
    (list (get-output-string a) (get-output-string b)))
  '("13" "2"))
(check "(current-output-port) inside is the new port"
  (let ((out (open-output-string)))
    (parameterize ((current-output-port out)) (eq? (current-output-port) out)))
  #t)
(check "an explicit port argument still wins"
  (let ((a (open-output-string)) (b (open-output-string)))
    (parameterize ((current-output-port a)) (display "x" b))
    (list (get-output-string a) (get-output-string b)))
  '("" "x"))

;; ---- error port
(check "current-error-port"
  (let ((err (open-output-string)))
    (parameterize ((current-error-port err)) (display "warn" (current-error-port)))
    (get-output-string err))
  "warn")
(check "the error port is restored" (eq? (current-error-port) stderr) #t)

;; ---- input
(check "current-input-port: read-char and read-line"
  (parameterize ((current-input-port (open-input-string "abc\ndef")))
    (let* ((c (read-char)) (p (peek-char)) (l (read-line)) (l2 (read-line)))
      (list c p l l2 (eof-object? (read-line)))))
  '(#\a #\b "bc" "def" #t))
(check "current-input-port: read"
  (parameterize ((current-input-port (open-input-string "(1 2) foo")))
    (let* ((a (read)) (b (read))) (list a b)))
  '((1 2) foo))
(check "read-string and char-ready?"
  (parameterize ((current-input-port (open-input-string "hello")))
    (list (char-ready?) (read-string 3)))
  '(#t "hel"))
(check "read-u8"
  (parameterize ((current-input-port (open-input-bytevector (bytevector 5 6))))
    (list (peek-u8) (read-u8) (read-u8) (eof-object? (read-u8))))
  '(5 5 6 #t))
(check "the input port is restored" (eq? (current-input-port) stdin) #t)

;; ---- a value of the wrong kind
(check "a non-port is refused"
  (raises? (lambda () (parameterize ((current-output-port 5)) 1))) #t)
(check "an input port as the output port is refused"
  (raises? (lambda () (parameterize ((current-output-port (open-input-string "x"))) 1))) #t)
(check "an output port as the input port is refused"
  (raises? (lambda () (parameterize ((current-input-port (open-output-string))) 1))) #t)
(check "nothing changed after a refusal" (eq? (current-output-port) stdout) #t)

;; ---- they are procedures
(check "procedure?" (list (procedure? current-output-port) (procedure? current-input-port)
                          (procedure? current-error-port)) '(#t #t #t))
(check "called with no argument" (output-port? (current-output-port)) #t)

;; ---- with-output-to-string and the file forms bind the same parameter
(check "with-output-to-string"
  (with-output-to-string (lambda () (display "hi") (display "!" (current-output-port))))
  "hi!")
(check "with-output-to-string sees (current-output-port)"
  (let ((p #f))
    (with-output-to-string (lambda () (set! p (current-output-port))))
    (and p (not (eq? p stdout))))
  #t)
(check "with-output-to-string inside parameterize"
  (let ((out (open-output-string)))
    (let ((s (parameterize ((current-output-port out))
               (display "a")
               (with-output-to-string (lambda () (display "b"))))))
      (list s (get-output-string out))))
  '("b" "a"))
(check "parameterize inside with-output-to-string"
  (let ((out (open-output-string)))
    (let ((s (with-output-to-string
               (lambda ()
                 (display "a")
                 (parameterize ((current-output-port out)) (display "b"))
                 (display "c")))))
      (list s (get-output-string out))))
  '("ac" "b"))
(check "with-output-to-string restores after a raise"
  (begin (guard (e (#t #f)) (with-output-to-string (lambda () (error "x"))))
         (eq? (current-output-port) stdout))
  #t)
(check "with-output-to-string restores after an escape"
  (begin (call/cc (lambda (k) (with-output-to-string (lambda () (k 1)))))
         (eq? (current-output-port) stdout))
  #t)

(define tmp "port_parameters_tests.tmp")
(with-output-to-file tmp (lambda () (display "(1 2 3)") (newline) (display "second")))
(check "with-output-to-file wrote the file"
  (call-with-input-file tmp (lambda (p) (list (read p) (read p)))) '((1 2 3) second))
(check "with-input-from-file"
  (with-input-from-file tmp (lambda () (list (read-line) (read-line) (eof-object? (read-line)))))
  '("(1 2 3)" "second" #t))
(check "the ports are restored after the file forms"
  (list (eq? (current-output-port) stdout) (eq? (current-input-port) stdin)) '(#t #t))
(delete-file tmp)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
