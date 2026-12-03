;;; Reader and writer gaps (#554): octonions and control characters write
;;; so they read back; quaternions in another radix; case does not matter in
;;; number text, #t/#f and #u8; a comment or directive just before a closing
;;; parenthesis; two exactness prefixes and #e/#i on a non-number.

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))
(define (rd s) (guard (e (#t 'read-error)) (read (open-input-string s))))
(define (ws x) (let ((p (open-output-string))) (write x p) (get-output-string p)))

;; 1. Octonions.
(define o (make-octonion +nan.0 1e-7 (/ 1. 3) -inf.0 0 -0. 1e300 5))
(check "octonion text" (ws o) "#oct(+nan.0 1e-07 0.3333333333333333 -inf.0 0 -0.0 1e+300 5)")
(check "octonion reads back" (ws (rd (ws o))) (ws o))
(check "-0.0 part keeps its sign" (/ 1. (octonion-ref (rd (ws o)) 5)) -inf.0)
(check "#oct( with seven parts" (rd "#oct(1 2 3 4 5 6 7)") 'read-error)
(check "#oct( with a symbol" (rd "#oct(1 2 3 4 5 6 7 a)") 'read-error)
(check "#o17 is still octal" (rd "#o17") 15)

;; 2. Control characters.
(for-each
 (lambda (c) (check (string-append "write and read back " (ws c)) (rd (ws c)) c))
 (list #\null #\alarm #\backspace #\delete #\escape #\return #\x1 #\x1f #\a #\space))
(check "#\\null text" (ws #\null) "#\\null")
(check "a control character without a name" (ws (integer->char 1)) "#\\x1")

;; 3. Quaternions in another radix.
(define q (make-quaternion 10 -2 3 -4))
(check "radix 16" (number->string q 16) "a-2i+3j-4k")
(check "and back" (string->number (number->string q 16) 16) q)
(check "radix 2" (number->string q 2) "1010-10i+11j-100k")
(check "a fractional part keeps decimal text" (number->string (make-quaternion 1.5 2 3 4) 16) "1.5+2i+3j+4k")
(check "-0.0 quaternion part" (ws (make-quaternion -0. 1 2 3)) "-0.0+1i+2j+3k")

;; 4. Case in number text, #t/#f, #u8.
(check "1+2I" (string->number "1+2I") 1+2i)
(check "+INF.0" (string->number "+INF.0") +inf.0)
(check "1+INF.0k" (quaternion-z (string->number "1+INF.0k")) +inf.0)
(check "1+2I+3J+4K" (string->number "1+2I+3J+4K") (make-quaternion 1 2 3 4))
(check "upper case in source" '(+INF.0 1+2I) (list +inf.0 1+2i))
(check "an identifier stays a symbol" (symbol? (rd "ABC")) #t)
(check "#T #TRUE #True #F #FALSE" (map rd '("#T" "#TRUE" "#True" "#F" "#FALSE")) '(#t #t #t #f #f))
(check "#tx is not #t" (rd "#tx") 'read-error)
(check "#truex is not #t" (rd "#truex") 'read-error)
(check "#U8(" (rd "#U8(1 2)") #u8(1 2))

;; 5. A comment or directive just before a closing parenthesis.
(check "(a #;b)" (rd "(a #;b)") '(a))
(check "(a #|c|#)" (rd "(a #|c|#)") '(a))
(check "(a #!fold-case)" (rd "(a #!fold-case)") '(a))
(check "#(a #;b)" (rd "#(a #;b)") #(a))
(check "(#;a)" (rd "(#;a)") '())
(check "(1 #;2 #;3)" (rd "(1 #;2 #;3)") '(1))
(check "(a . b #;c)" (rd "(a . b #;c)") '(a . b))
(check "(a . #;b) has no tail" (rd "(a . #;b)") 'read-error)
(check "(a . b c) is still an error" (rd "(a . b c)") 'read-error)
(check "a quote before a closing parenthesis" (rd "('#;a)") 'read-error)
(check "#;a at the end of input" (eof-object? (rd "#;a")) #t)
(check "#| |# at the end of input" (eof-object? (rd "#|x|#")) #t)

;; 6. Exactness prefixes.
(check "#i#e1" (rd "#i#e1") 'read-error)
(check "#e#i1.5" (rd "#e#i1.5") 'read-error)
(check "#e(1 2)" (rd "#e(1 2)") 'read-error)
(check "#e\"1\"" (rd "#e\"1\"") 'read-error)
(check "#ex" (rd "#ex") 'read-error)
(check "#i1/2" (rd "#i1/2") 0.5)
(check "#i#x10 and #x#i10" (list (rd "#i#x10") (rd "#x#i10")) '(16.0 16.0))

;; 7. Review findings.
(check "#i#s1;30" (rd "#i#s1;30") 1.5)
(check "#e#s1;30" (rd "#e#s1;30") 3/2)
(check "#i#oct(" (rd "#i#oct(1 2 3 4 5 6 7 8)") (make-octonion 1 2 3 4 5 6 7 8))
(check "#i#o17" (rd "#i#o17") 15.0)
(check "(a #;b . c)" (rd "(a #;b . c)") '(a . c))
(check "(a #|x|# . c)" (rd "(a #|x|# . c)") '(a . c))
(check "(#;a . b) is an error" (rd "(#;a . b)") 'read-error)
(check "(a #;b .5)" (rd "(a #;b .5)") '(a 0.5))
(check "(a #;b ...)" (rd "(a #;b ...)") '(a ...))
(check "cuneiform numerals in #oct( stay separate"
       (rd "#oct(𒌋𒁹 𒌋𒁹 𒌋𒁹 𒌋𒁹 𒌋𒁹 𒌋𒁹 𒌋𒁹 𒌋𒁹)") (make-octonion 11 11 11 11 11 11 11 11))
(check "a quote at the end of input" (rd "'") 'read-error)
(check "radix 20 keeps decimal text" (number->string (string->number "18+19i+0j+0k") 20) "18+19i+0j+0k")
(check "-0.0 in radix 2" (number->string (make-quaternion -0. 1 2 3) 2) "-0+1i+10j+11k")

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
