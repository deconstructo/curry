;; #752: invalid input is an error, not a value. Each case below used to
;; return something: an unspecified value that wrote as nothing, a letrec
;; variable read before its init, extra operands to if and quote, repeated
;; lambda parameters, non-characters given to char procedures, bytes outside
;; 0-255, and reads and writes on the wrong or a closed port.

(define pass 0) (define fail 0)
(define (ok name v)
  (if v (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1)) (display "FAIL: ") (display name) (newline))))
(define-syntax raises
  (syntax-rules ()
    ((_ name expr)
     (ok name (call/cc (lambda (k) (with-exception-handler (lambda (e) (k #t)) (lambda () expr #f))))))))
(define (ev x) (eval x (interaction-environment)))
(define (written v) (let ((p (open-output-string))) (write v p) (get-output-string p)))

;; the unspecified value inside a container
(ok "list of unspecified" (equal? (written (list (if #f #f))) "(#<unspecified>)"))
(ok "unspecified then 1" (equal? (written (list (if #f #f) 1)) "(#<unspecified> 1)"))
(ok "vector" (equal? (written (vector 1 (if #f #f))) "#(1 #<unspecified>)"))
(ok "dotted" (equal? (written (cons 1 (if #f #f))) "(1 . #<unspecified>)"))
(ok "alone writes nothing" (equal? (written (if #f #f)) ""))

;; letrec and internal defines: a read before the init has run
(raises "letrec later variable" (letrec ((a b) (b 1)) a))
(raises "body define later variable" ((lambda () (define a b) (define b 1) a)))
(ok "letrec earlier variable" (= (letrec ((a 1) (b (+ a 1))) b) 2))
(ok "letrec mutual recursion"
    (letrec ((ev? (lambda (n) (if (= n 0) #t (od? (- n 1)))))
             (od? (lambda (n) (if (= n 0) #f (ev? (- n 1))))))
      (ev? 10)))
(ok "letrec read in an untaken branch" (= (letrec ((a (if #f b 5)) (b 1)) a) 5))
(ok "body define used by a later lambda" (= ((lambda () (define (f) (g)) (define (g) 7) (f))) 7))

;; special forms
(raises "lambda repeated parameter" (ev '(lambda (x x) x)))
(raises "lambda repeated rest parameter" (ev '(lambda (x . x) x)))
(ok "lambda distinct parameters" (procedure? (ev '(lambda (x y . z) x))))
(raises "if with four operands" (ev '(if 1 2 3 4)))
(raises "if with one operand" (ev '(if 1)))
(ok "if with two or three" (and (eqv? (ev '(if #t 1)) 1) (eqv? (ev '(if #f 1 2)) 2)))
(raises "quote with two operands" (ev '(quote 1 2)))
(raises "quote with none" (ev '(quote)))
(ok "quote" (equal? (ev '(quote (a b))) '(a b)))

;; characters
(raises "char<? of numbers" (char<? 1 2))
(raises "char<? late non-character" (char<? #\b #\a 5))
(raises "char=? non-character" (char=? #\a 'a))
(raises "char-ci=? non-character" (char-ci=? #\a "a"))
(raises "char-upcase 5" (char-upcase 5))
(raises "char-downcase 5" (char-downcase 5))
(raises "char-foldcase 5" (char-foldcase 5))
(raises "char->integer 5" (char->integer 5))
(raises "char-alphabetic? 5" (char-alphabetic? 5))
(raises "char-numeric? 5" (char-numeric? 5))
(raises "digit-value 5" (digit-value 5))
(raises "make-string fill" (make-string 2 5))
(raises "string with non-character" (string #\a 5))
(raises "string-fill! with non-character" (string-fill! (make-string 2 #\a) 5))
(raises "string-set! with non-character" (string-set! (make-string 2 #\a) 0 5))
(ok "characters still work"
    (and (char<? #\a #\b #\c) (eqv? (char-upcase #\a) #\A) (= (char->integer #\a) 97)))

;; bytes
(raises "bytevector 300" (bytevector 300))
(raises "bytevector -1" (bytevector 1 -1))
(raises "bytevector non-integer" (bytevector 'a))
(raises "bytevector-u8-set! -1" (bytevector-u8-set! (make-bytevector 1 0) 0 -1))
(raises "bytevector-u8-set! 256" (bytevector-u8-set! (make-bytevector 1 0) 0 256))
(raises "make-bytevector fill 256" (make-bytevector 2 256))
(raises "write-u8 300" (write-u8 300 (open-output-bytevector)))
(ok "bytes at the limits"
    (equal? (bytevector 0 255) (let ((b (make-bytevector 2 0))) (bytevector-u8-set! b 1 255) b)))

;; shifts (fixed by #758, kept here with the rest of #752)
(raises "arithmetic-shift by #t" (arithmetic-shift -1 #t))

;; ports
(raises "write-char to an input port" (write-char #\a (open-input-string "x")))
(raises "read-char from an output port" (read-char (open-output-string)))
(raises "peek-char from an output port" (peek-char (open-output-string)))
(raises "read-char from a closed port"
        (let ((p (open-input-string "x"))) (close-port p) (read-char p)))
(raises "peek-char from a closed port"
        (let ((p (open-input-string "x"))) (close-port p) (peek-char p)))
(raises "write-char to a closed port"
        (let ((p (open-output-string))) (close-port p) (write-char #\a p)))
(ok "ports still work"
    (let ((i (open-input-string "ab")) (o (open-output-string)))
      (write-char (read-char i) o) (write-char (peek-char i) o)
      (equal? (get-output-string o) "ab")))

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1))
