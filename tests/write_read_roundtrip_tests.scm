;;; What write produces, read must accept and give back (#749): symbols that
;;; need |bars|, and datum labels for shared and circular structure.
(import (scheme base) (scheme write) (scheme read) (scheme cxr) (scheme process-context))

(define pass 0)
(define fail 0)
(define (check name got want)
  (if (equal? got want)
      (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display name)
             (display " got ") (write got)
             (display " want ") (write want) (newline))))

(define (rd s)
  (guard (e (#t 'read-error)) (read (open-input-string s))))
(define (wr v)
  (let ((p (open-output-string))) (write v p) (get-output-string p)))
(define (shown v)
  (let ((p (open-output-string))) (display v p) (get-output-string p)))

;; the symbol comes back, alone and inside a list
(define (round-trips? name)
  (let ((s (string->symbol name)))
    (and (eq? (rd (wr s)) s)
         (equal? (rd (wr (list s s 1))) (list s s 1)))))
(define (bad-names names)
  (let loop ((l names) (bad '()))
    (cond ((null? l) (reverse bad))
          ((round-trips? (car l)) (loop (cdr l) bad))
          (else (loop (cdr l) (cons (car l) bad))))))

(check "awkward names"
  (bad-names
    '("" "." ".." "..." "a b" "(a b" "(" "a)b" "[" "]" "#t" "#" "#|" "|#"
      "'x" "`x" ",x" "a'b" "a#b" "a|b" "|" "|x|" "a\\b" "\"" ";" "a;b"
      "1" "-1" "+" "-" "+1" "1+" "-a" "+a" ".5" "1.5e3" "1/2" "1/0" "#e1"
      "+inf.0" "+INF.0" "-nan.0" "+i" "-i" "i" "1+2i" "1e999999999" "+.e"
      "->x" "λ" "a\tb" "a\nb" "x\x7f;y" "\x1;" "\x0;" "Foo"
      "i+k" "i-k" "j+k" "j-k" "I+K" "k+i" "+k" "#:a b" "#:(" "#:"
      "𒁹" "𒌋" "𒈷" "𒁹 𒌋" "𒁹x" "a𒁹" "𒀀x𒀀" "𒁹é𒁹" "𒀀?" "𒁹𒁹"))
  '())

;; random names over the characters that matter to the reader
(define chars " ()[]\"';|\\`,#.+-019aeiIjkxn/@:𒁹𒌋𒈷\t\n\x0;é")

;; every short name over the characters numbers are made of
(define (all-names alphabet n)
  (if (= n 0)
      '("")
      (let ((shorter (all-names alphabet (- n 1))))
        (apply append shorter
               (map (lambda (c)
                      (map (lambda (s) (string-append (string c) s)) shorter))
                    (string->list alphabet))))))
(check "number-like names" (bad-names (all-names "ijkIe+-.01" 3)) '())
(define seed 7)
(define (random k)
  (set! seed (modulo (+ (* seed 1103515245) 12345) 2147483648))
  (modulo (quotient seed 65536) k))
(define (random-name)
  (let loop ((j (random 6)) (acc '()))
    (if (= j 0)
        (list->string acc)
        (loop (- j 1) (cons (string-ref chars (random (string-length chars))) acc)))))
(check "random names"
  (let loop ((i 0) (names '()))
    (if (= i 3000) (bad-names names) (loop (+ i 1) (cons (random-name) names))))
  '())

(check "ordinary names are written bare"
  (map (lambda (n) (wr (string->symbol n))) '("foo" "list->vector" "+" "..." "<=?" "λ" "𒁹x"))
  '("foo" "list->vector" "+" "..." "<=?" "λ" "𒁹x"))
(check "keywords are written bare" (wr '(#:foo #:a)) "(#:foo #:a)")
(check "bars" (wr (string->symbol "a|b\\c\n")) "|a\\|b\\\\c\\n|")
(check "display is raw" (shown (list (string->symbol "a b") (string->symbol ""))) "(a b )")
(check "reading bars" (map symbol->string (rd "(|a b| |x\\x41;y| |Q|)")) '("a b" "xAy" "Q"))
(check "fold-case leaves bars alone" (symbol->string (rd "#!fold-case |AbC|")) "AbC")
(check "bad bars" (map rd '("|abc" "|a\\q|")) '(read-error read-error))

;; datum labels
(define (same-text s) (equal? (wr (rd s)) s))
(check "written labels read back"
  (map same-text '("#0=(1 2 . #0#)" "#0=#(a #0#)" "#0=(#0#)" "#0=(a . #1=(b #0# . #1#))"))
  '(#t #t #t #t))
(let ((c (rd "#0=(1 2 . #0#)")))
  (check "a cycle is a cycle" (eq? c (cddr c)) #t))
(let ((v (rd "#7=#(x #7# (#7#))")))
  (check "vector cycle" (list (eq? v (vector-ref v 1)) (eq? v (car (vector-ref v 2)))) '(#t #t)))
(let ((l (rd "(#0=\"s\" #0# #1=(a) #1#)")))
  (check "sharing" (list (eq? (car l) (cadr l)) (eq? (caddr l) (cadddr l))) '(#t #t)))
(check "non-compound labels" (rd "(#0=a #1=#0# #1# #2=7 #2#)") '(a a a 7 7))
(check "quote" (let ((q (rd "'#0=(x . #0#)"))) (eq? (cadr q) (cdr (cadr q)))) #t)
(check "comment between" (rd "(#0= #;x y #0#)") '(y y))
(check "labels end with their datum"
  (let ((p (open-input-string "#0=a #0#")))
    (list (read p) (guard (e (#t 'read-error)) (read p))))
  '(a read-error))
(check "label errors"
  (map rd '("#0#" "#0=#0#" "#0=#1=#0#" "(#0=1 #0=2)" "#0=" "(#0= )" "#0x"
            "#99999999999999999999=1" "#(1 . #0#)"))
  (make-list 9 'read-error))

;; a label defined in discarded data still names its datum, and the reader's
;; placeholder never shows: these write as ordinary data
(check "labels in discarded data"
  (map (lambda (s) (wr (rd s)))
       '("#;#0=a #0#" "#;#0=a #1=#0#" "(#;#0=(a #0#) #0#)" "#;#0=(x #0#) #0#"
         "(#(1 #0=(#0#)) #0#)" "(#;#0=#1=(b) #0# #1#)"))
  ;; the last is shared but not cyclic, so write gives it no labels (R7RS 6.13.3, #1063)
  '("a" "a" "(#0=(a #0#))" "#0=(x #0#)" "(#(1 #0=(#0#)) #0#)" "((b) (b))"))
(check "bytevector elements" (rd "(#u8(#0=1 #0#) #0#)") (list (bytevector 1 1) 1))

;; a long flat chain of labels, to be patched without recursion or rescans
(let* ((out (open-output-string)))
  (write-string "#0=(" out)
  (do ((i 1 (+ i 1))) ((= i 3000))
    (write-string "#" out) (write i out) (write-string "=#0# " out))
  (write-string ")" out)
  (let ((l (rd (get-output-string out))))
    (check "many labels" (list (length l) (eq? (list-ref l 2998) l)) '(2999 #t))))

;; 50000 labels, each naming the one before, or in descending order: either
;; took seconds when the chain was rewalked or the table shifted. In groups of
;; 100: the reader overflows on a very long flat list (#771).
(define (labels-text n item)
  (let ((out (open-output-string)))
    (write-string "((#0=(z) " out)
    (do ((i 1 (+ i 1))) ((= i n))
      (when (= 0 (modulo i 100)) (write-string ") (" out))
      (item out i n))
    (write-string "))" out)
    (get-output-string out)))
(define (last-of l) (car (reverse l)))
(let ((l (rd (labels-text 50000 (lambda (o i n)
                                  (write-string "#" o) (write i o) (write-string "=#" o)
                                  (write (- i 1) o) (write-string "# " o))))))
  (check "label chain"
    (list (length l) (eq? (last-of (last-of l)) (car (car l))))
    '(500 #t)))
(let ((l (rd (labels-text 50000 (lambda (o i n)
                                  (write-string "#" o) (write (- n i) o) (write-string "=1 " o))))))
  (check "descending labels" (length l) 500))

;; literals in source: shared structure stays shared
(define shared-literal '(#1=(a) #1#))
(check "shared literal" (eq? (car shared-literal) (cadr shared-literal)) #t)
(define circular-literal '#0=(1 2 . #0#))
(check "circular literal" (eq? circular-literal (cddr circular-literal)) #t)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
