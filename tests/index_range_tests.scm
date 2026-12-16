;;; Indexes and lengths are not truncated to 32 bits (#744). Bounds checks used to read
;;; (uint32_t)i >= len and then index with the untruncated i, so 2^32 passed the check and
;;; addressed memory far outside the object.

(import (scheme base) (scheme write) (scheme process-context)
        (curry f64vector) (srfi 4))

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline))))

(define-syntax refused
  (syntax-rules ()
    ((_ label expr)
     (check label (guard (e (#t 'refused)) expr) 'refused))))

(define big 4294967296)        ; 2^32: truncates to 0
(define big1 4294967297)       ; 2^32 + 1: truncates to 1
(define huge (expt 2 70))      ; a bignum

(define v (vector 1 2 3))
(refused "vector-ref" (vector-ref v big))
(refused "vector-ref +1" (vector-ref v big1))
(refused "vector-set!" (vector-set! v big 0))
(refused "vector->list" (vector->list v big))
(check "vector unchanged" v (vector 1 2 3))
(check "vector-ref last" (vector-ref v 2) 3)
(check "vector->list range" (vector->list v 1 3) '(2 3))

(define b (bytevector 7 8))
(refused "bytevector-u8-ref" (bytevector-u8-ref b big1))
(refused "bytevector-u8-set!" (bytevector-u8-set! b big 1))
(check "bytevector unchanged" b (bytevector 7 8))

(define-record-type box (make-box x) box? (x unbox))

(define s (string-copy "abc"))
(refused "string-ref" (string-ref s big))
(refused "string-ref non-ascii" (string-ref "héllo" big1))
(refused "string-set!" (string-set! s big #\z))
(refused "substring" (substring s big big1))
(check "string unchanged" s "abc")

(refused "list-ref" (list-ref '(1 2) big))
(refused "list-ref +1" (list-ref '(1 2) big1))
(refused "list-tail" (list-tail '(1 2) big))
(check "list-ref in range" (list-ref '(1 2) 1) 2)

;; lengths
(refused "make-vector" (make-vector big1))
(refused "make-vector flonum" (make-vector 4294967297.0))
(refused "make-vector nan" (make-vector +nan.0))
(refused "make-string" (make-string big1 #\a))
(refused "make-string bytes wrap" (make-string 1431655766 #\€))
(refused "make-bytevector" (make-bytevector big1))
(check "make-vector flonum in range" (vector-length (make-vector 3.0)) 3)

;; read-string with a count beyond an int reads to the end
(check "read-string big k" (read-string big (open-input-string "abc")) "abc")

;; appends still work (the over-2^32 totals need gigabytes of input, so are not run here)
(check "vector-append" (vector-append (vector 1) (vector) (vector 2 3)) (vector 1 2 3))
(check "bytevector-append" (bytevector-append (bytevector 1) (bytevector 2)) (bytevector 1 2))

;; arithmetic-shift
(refused "shift left 2^40" (arithmetic-shift 1 (expt 2 40)))
(refused "shift left bignum" (arithmetic-shift 1 huge))
(refused "shift non-integer" (arithmetic-shift 1 #t))
(check "shift right 2^40" (arithmetic-shift 1000 (- (expt 2 40))) 0)
(check "shift right bignum, negative" (arithmetic-shift -1000 (- huge)) -1)
(check "shift zero far" (arithmetic-shift 0 (expt 2 40)) 0)
(check "shift left" (arithmetic-shift 1 40) 1099511627776)
(check "shift right" (arithmetic-shift -8 -1) -4)

;; typed vectors
(define f (make-f64vector 3 1.0))
(refused "f64vector-ref" (f64vector-ref f big))
(refused "f64vector-set!" (f64vector-set! f big 2.0))
(refused "f64vector-copy start" (f64vector-copy f big))
(refused "f64vector-copy end" (f64vector-copy f 0 big1))
(refused "make-f64vector" (make-f64vector big1))
(refused "f64vector-iota" (f64vector-iota big1))
(refused "f64vector-linspace" (f64vector-linspace 0 1 big1))
(define u (u8vector 1 2 3))
(refused "u8vector-ref" (u8vector-ref u big))

;; matrices and tensors
(define m (make-matrix 2 2))
(refused "matrix-ref" (matrix-ref m big 0))
(refused "matrix-set!" (matrix-set! m 0 big1 1.0))
(refused "make-matrix" (make-matrix big1 1))
(refused "make-matrix product" (make-matrix 65536 65537))
(refused "matrix-identity" (matrix-identity big1))
(define t (make-tensor '(2 2)))
(refused "tensor-ref" (tensor-ref t big 0))
(refused "tensor-set!" (tensor-set! t 0 big1 1.0))
(refused "make-tensor" (make-tensor (list big1 1)))

;; no tensor has more than 32 dimensions, whichever operation makes it (#753)
(define t32 (make-tensor (make-list 32 1)))
(define t16 (make-tensor (make-list 16 1)))
(check "outer up to 32" (tensor-ndim (tensor-outer t16 t16)) 32)
(refused "tensor-outer past 32" (tensor-outer t32 t16))

;; a reshape whose size product wraps past 2^32 to the old size is refused
(define t1 (make-tensor (list 1)))
(refused "tensor-reshape wrap" (tensor-reshape t1 (list 641 6700417)))           ; 2^32 + 1
(refused "tensor-reshape huge dims" (tensor-reshape t1 (list (expt 2 40) (expt 2 40))))
(check "tensor-reshape" (tensor-shape (tensor-reshape (make-tensor '(2 3)) '(3 2))) '(3 2))

;; shifts past the width of a machine word
(check "shift right 64" (arithmetic-shift 1 -64) 0)
(check "shift right 100, negative" (arithmetic-shift -5 -100) -1)
(check "shift left out of fixnum range" (arithmetic-shift (expt 2 40) 29) (expt 2 69))
(check "shift left, negative" (arithmetic-shift (- (expt 2 40)) 29) (- (expt 2 69)))

(define mv (make-mv 2 0 0))
(refused "mv-ref" (mv-ref mv big))
(refused "mv-ref list" (mv-ref mv (list big1)))

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
