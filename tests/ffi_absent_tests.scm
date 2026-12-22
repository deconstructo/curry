;;; (curry ffi) in a build without the FFI (BUILD_FFI=OFF; run only there).
;;; The library imports, so the parts of libraries built on it that need no C
;;; library still work; each foreign call says the FFI is missing. The
;;; pinning macros used to fail with "unbound variable: %ffi-tensor-ptr3"
;;; (#786). The predicates such as c-ptr? are #f. The feature identifier ffi
;;; is absent.

(import (scheme base) (scheme write) (curry ffi))

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

;; the message of the error a thunk raises, or #f
(define (raise-message thunk)
  (guard (e (#t (if (error-object? e) (error-object-message e) e))) (thunk) #f))
;; does the message name the build option?
(define (says-no-ffi? thunk)
  (let ((m (raise-message thunk)))
    (and (string? m) (string-contains m "BUILD_FFI=ON") #t)))

(check "no ffi feature" (memq 'ffi (features)) #f)
(check "with-pinned-tensor says the FFI is missing"
       (says-no-ffi? (lambda () (with-pinned-tensor (make-tensor '(3) 1.0) p 1))) #t)
(check "with-pinned-matrix says the FFI is missing"
       (says-no-ffi? (lambda () (with-pinned-matrix (make-matrix 2 2 1.0) p 1))) #t)
(check "with-pinned-bytevector says the FFI is missing"
       (says-no-ffi? (lambda () (with-pinned-bytevector (make-bytevector 4 0) p 1))) #t)
(check "foreign-load-library says the FFI is missing"
       (says-no-ffi? (lambda () (foreign-load-library "libm.so"))) #t)
(check "make-cptr says the FFI is missing"
       (says-no-ffi? (lambda () (make-cptr 0))) #t)

;; the predicates are core names libraries call on any value: #f, not unbound
(check "c-ptr? is #f" (c-ptr? 1) #f)
(check "foreign-lib? is #f" (foreign-lib? "x") #f)
(check "foreign-fn? is #f" (foreign-fn? car) #f)
(check "foreign-callback? is #f" (foreign-callback? car) #f)
(check "ffi-struct-type? is #f" (ffi-struct-type? 'x) #f)
(check "foreign-lib-path says the FFI is missing"
       (says-no-ffi? (lambda () (foreign-lib-path 1))) #t)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1) (exit 0))
