;;; api_accessor_tests.scm — #762: the C module API accessors check types.
;;;
;;; tests/fixtures/api_accessors/apitest.c passes each argument straight to
;;; one accessor (curry_car, curry_string, curry_vector_ref, ...) with no
;;; check of its own. Each accessor used to assume the type, so a wrong
;;; argument crashed curry or read the wrong memory. Now it raises an error
;;; that names the accessor; correct arguments give the same results.

(import (scheme base) (scheme write) (apitest))

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (begin (display "PASS: ") (display label) (newline) (set! pass (+ pass 1)))
      (begin (display "FAIL: ") (display label) (display " — got ") (write got)
             (display "  expected ") (write expected) (newline) (set! fail (+ fail 1)))))

;; The error's message, or #f if nothing was raised.
(define (message-of thunk)
  (guard (e (#t (if (error-object? e) (error-object-message e) e))) (thunk) #f))
(define (contains? s sub)
  (and (string? s)
       (let ((n (string-length sub)))
         (let loop ((i 0)) (cond ((> (+ i n) (string-length s)) #f)
                                 ((string=? (substring s i (+ i n)) sub) #t)
                                 (else (loop (+ i 1))))))))
(define (raises-naming? name thunk) (contains? (message-of thunk) name))

;; Correct arguments: the same results as before.
(check "curry_car on a pair" (api-car '(1 . 2)) 1)
(check "curry_cdr on a pair" (api-cdr '(1 . 2)) 2)
(check "curry_fixnum" (api-fixnum 42) 42)
(check "curry_float on a flonum" (api-float 2.5) 2.5)
(check "curry_float on a fixnum" (api-float 3) 3.0)
(check "curry_char" (api-char #\A) 65)
(check "curry_string" (api-string "abc") "abc")
(check "curry_string_length counts bytes, U+0000 included" (api-string-length (string #\a (integer->char 0) #\b)) 3)
(check "curry_symbol" (api-symbol 'xyz) "xyz")
(check "curry_vector_ref" (api-vector-ref (vector 'a 'b 'c) 2) 'c)
(check "curry_vector_set" (let ((v (vector 1 2))) (api-vector-set v 1 'x) v) (vector 1 'x))
(check "curry_vector_length" (api-vector-length (vector 1 2 3)) 3)
(check "curry_bytevector_ref" (api-bytevector-ref (bytevector 7 8 9) 1) 8)
(check "curry_bytevector_set" (let ((b (bytevector 0 0))) (api-bytevector-set b 0 5) b) (bytevector 5 0))
(check "curry_bytevector_length" (api-bytevector-length (bytevector 1 2)) 2)
(check "curry_bytevector_data" (api-bytevector-data (bytevector 9)) 9)
(check "curry_car_unchecked on a pair" (api-car-unchecked '(x)) 'x)
(check "curry_vector_ref_unchecked" (api-vector-ref-unchecked (vector 'p 'q) 1) 'q)

;; curry_string_view (#754): the bytes and their length from one call.
(check "curry_string_view: length and bytes together" (api-string-view (string #\a (integer->char 0) #\b)) '(3 . 97))
(check "curry_string_view: empty string" (api-string-view "") '(0 . -1))
(check "curry_string_view on a symbol raises" (raises-naming? "curry_string_view" (lambda () (api-string-view 'abc))) #t)

;; Wrong types: an error naming the accessor, not a crash.
(check "curry_car on a fixnum raises" (raises-naming? "curry_car" (lambda () (api-car 42))) #t)
(check "curry_car on the empty list raises" (raises-naming? "curry_car" (lambda () (api-car '()))) #t)
(check "curry_cdr on a string raises" (raises-naming? "curry_cdr" (lambda () (api-cdr "s"))) #t)
(check "curry_fixnum on a flonum raises" (raises-naming? "curry_fixnum" (lambda () (api-fixnum 1.5))) #t)
(check "curry_fixnum on a bignum raises" (raises-naming? "curry_fixnum" (lambda () (api-fixnum (expt 2 100)))) #t)
(check "curry_float on a rational raises" (raises-naming? "curry_float" (lambda () (api-float 1/3))) #t)
(check "curry_float on a string raises" (raises-naming? "curry_float" (lambda () (api-float "1.0"))) #t)
(check "curry_char on a fixnum raises" (raises-naming? "curry_char" (lambda () (api-char 65))) #t)
(check "curry_string on a symbol raises" (raises-naming? "curry_string" (lambda () (api-string 'abc))) #t)
(check "curry_string_length on a fixnum raises" (raises-naming? "curry_string_length" (lambda () (api-string-length 3))) #t)
(check "curry_symbol on a string raises" (raises-naming? "curry_symbol" (lambda () (api-symbol "abc"))) #t)
(check "curry_vector_ref on a list raises" (raises-naming? "curry_vector_ref" (lambda () (api-vector-ref '(1 2) 0))) #t)
(check "curry_vector_length on a bytevector raises" (raises-naming? "curry_vector_length" (lambda () (api-vector-length (bytevector 1)))) #t)
(check "curry_bytevector_ref on a vector raises" (raises-naming? "curry_bytevector_ref" (lambda () (api-bytevector-ref (vector 1) 0))) #t)
(check "curry_bytevector_data on a string raises" (raises-naming? "curry_bytevector_data" (lambda () (api-bytevector-data "x"))) #t)

;; Indexes out of range: an error, not a read or write past the end.
(check "curry_vector_ref past the end raises" (raises-naming? "out of range" (lambda () (api-vector-ref (vector 1 2) 2))) #t)
(check "curry_vector_ref on an empty vector raises" (raises-naming? "out of range" (lambda () (api-vector-ref (vector) 0))) #t)
(check "curry_vector_set past the end raises" (raises-naming? "out of range" (lambda () (api-vector-set (vector 1) 5 'x))) #t)
(check "curry_bytevector_ref past the end raises" (raises-naming? "out of range" (lambda () (api-bytevector-ref (bytevector 1) 1))) #t)
(check "curry_bytevector_set past the end raises" (raises-naming? "out of range" (lambda () (api-bytevector-set (bytevector) 0 1))) #t)
(check "an index cast from -1 (4294967295) raises" (raises-naming? "out of range" (lambda () (api-vector-ref (vector 1) -1))) #t)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (= fail 0) 0 1))
