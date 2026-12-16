;;; The per-string cache of character count, ASCII-ness and cursor position is
;;; updated, not discarded, by string-set!, string-copy! and string-fill!
;;; (#748). Every mutation here is compared against the same operation on a
;;; vector of characters.

(import (scheme base) (scheme write) (scheme process-context))

(define pass 0)
(define fail 0)
(define (check name got want)
  (if (equal? got want)
      (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display name)
             (display " got ") (write got)
             (display " want ") (write want) (newline))))

;; a small linear congruential generator, so that a failure repeats
(define seed 12345)
(define (random n)
  (set! seed (modulo (+ (* seed 1103515245) 12345) 2147483648))
  (modulo (quotient seed 65536) n))

(define alphabet (vector #\a #\z #\é #\ê #\€ #\𒀭))   ; 1, 1, 2, 2, 3 and 4 bytes
(define (random-char) (vector-ref alphabet (random (vector-length alphabet))))

;; the whole string read through the cache, by length and index, and by
;; substring, which finds its end points the same way
(define (agrees? s v i)
  (and (= (string-length s) (vector-length v))
       (char=? (string-ref s i) (vector-ref v i))
       (equal? (substring s i (string-length s))
               (list->string (vector->list (vector-copy v i))))))

(define (run name n rounds chars)
  (let* ((v (make-vector n #\a))
         (s (make-string n #\a)))
    (define (pick) (vector-ref chars (random (vector-length chars))))
    (do ((i 0 (+ i 1))) ((= i n))
      (let ((c (pick))) (string-set! s i c) (vector-set! v i c)))
    (let loop ((r 0) (bad #f))
      (if (or bad (= r rounds))
          (check name bad #f)
          (let ((i (random n))
                (op (random 6)))
            (case op
              ((0 1) (let ((c (pick))) (string-set! s i c) (vector-set! v i c)))
              ((2) (let* ((c (pick)) (end (+ i (random (- (+ n 1) i)))))
                     (string-fill! s c i end)
                     (vector-fill! v c i end)))
              ((3) (let* ((from (random n))
                          (len (random (- (+ n 1) (max i from)))))
                     (string-copy! s i s from (+ from len))
                     (vector-copy! v i v from (+ from len))))
              ((4) (let ((j (max 0 (- i 1))))          ; a step backwards
                     (string-ref s i)
                     (unless (char=? (string-ref s j) (vector-ref v j)) (set! bad (list 'back r j)))))
              (else (string-ref s (random n))))
            (loop (+ r 1)
                  (or bad (and (not (agrees? s v (random n))) (list 'round r 'op op 'at i)))))))))

(run "mixed widths" 40 4000 alphabet)
(run "ascii and two bytes" 17 3000 (vector #\a #\b #\é))
(run "same width" 25 2000 (vector #\é #\ê #\à))
(run "one character" 1 200 alphabet)

;; loops in both directions, long enough that rescanning each time would time out
(define (loops n from to)
  (let ((f (make-string n from)) (b (make-string n from)))
    (do ((i 0 (+ i 1))) ((= i n)) (string-set! f i to))
    (do ((i (- n 1) (- i 1))) ((< i 0)) (string-set! b i to))
    (and (string=? f (make-string n to)) (string=? b (make-string n to)))))
(check "ascii loops" (loops 400000 #\a #\b) #t)
(check "same width loops" (loops 400000 #\é #\ê) #t)

(let ((f (make-string 400000 #\a)) (src (make-string 1 #\b)))
  (do ((i 0 (+ i 1))) ((= i 400000)) (string-copy! f i src))
  (check "string-copy! loop" (string=? f (make-string 400000 #\b)) #t)
  (do ((i 0 (+ i 1))) ((= i 400000)) (string-fill! f #\c i (+ i 1)))
  (check "string-fill! loop" (string=? f (make-string 400000 #\c)) #t))

(let ((s (make-string 5 #\é)) (from "a€b𒀭c"))     ; from another string
  (string-copy! s 1 from 1 4)
  (check "copy from another" (list s (string-length s) (string-ref s 4)) '("é€b𒀭é" 5 #\é))
  (string-fill! s #\z)
  (check "fill without a range" (list s (string-ref s 4)) '("zzzzz" #\z)))
(let ((e (make-string 0)))
  (string-fill! e #\é)
  (string-copy! e 0 "")
  (check "empty" (list e (string-length e)) '("" 0)))

;; threads that only read a string share its cursor (#773)
(define shared-length 60)
(define (expected i) (integer->char (+ 1000 i)))   ; two bytes each
(define shared (make-string shared-length))
(do ((i 0 (+ i 1))) ((= i shared-length)) (string-set! shared i (expected i)))
(define done (make-channel 4))
(define (wrong-reads rounds x)
  (let loop ((r 0) (x x) (bad 0))
    (if (= r rounds)
        bad
        (let* ((x (modulo (+ (* x 1103515245) 12345) 2147483648))
               (i (modulo (quotient x 65536) shared-length)))
          (loop (+ r 1) x (if (char=? (string-ref shared i) (expected i)) bad (+ bad 1)))))))
(for-each (lambda (k)
            (spawn (lambda ()
                     (channel-send! done (guard (e (#t 'raised)) (wrong-reads 50000 k))))))
          '(1 2 3 4))
(check "concurrent readers" (map (lambda (k) (channel-recv! done)) '(1 2 3 4)) '(0 0 0 0))
(check "after concurrent readers" (wrong-reads 1000 5) 0)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
