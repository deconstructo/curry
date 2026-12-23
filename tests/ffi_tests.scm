;;; (curry ffi) tests — general C FFI (define-foreign / %ffi-call and the
;;; variadic extension: define-foreign's #:variadic marker, va,
;;; %ffi-make-fn-variadic, %ffi-call-variadic).
;;; Only run when curry is compiled with -DBUILD_FFI=ON.
;;;
;;; Exercises real libc functions (strlen, printf) rather than a fake
;;; library, since libc is guaranteed present on every platform this runs
;;; on and its ABI for these functions is completely stable — the point
;;; is testing curry's own marshaling/cif-building, not libc itself.

(import (curry ffi))
(import (scheme base))
(import (scheme write))
(import (only (srfi s18 multithreading) make-thread thread-start! thread-join!))

(define pass 0)
(define fail 0)

(define (check label result expected)
  (if (equal? result expected)
      (begin (display "PASS: ") (display label) (newline)
             (set! pass (+ pass 1)))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write result)
             (display " expected ") (write expected)
             (newline)
             (set! fail (+ fail 1)))))

(define (check-pred label result)
  (if result
      (begin (display "PASS: ") (display label) (newline)
             (set! pass (+ pass 1)))
      (begin (display "FAIL: ") (display label) (newline)
             (set! fail (+ fail 1)))))

;;; ── Locating libc ────────────────────────────────────────────────────────────
;;; Same candidate-list-and-guard pattern (curry hdf5) uses — libc's own
;;; path isn't uniform across platforms.

(define %libc-candidates
  (list
    "/usr/lib/libSystem.B.dylib"          ; macOS
    "libc.so.6"                            ; Linux, on loader path
    "/lib/x86_64-linux-gnu/libc.so.6"      ; Debian/Ubuntu, x86_64
    "/lib/aarch64-linux-gnu/libc.so.6"     ; Debian/Ubuntu, arm64
    "/lib64/libc.so.6"))                   ; Fedora/RHEL

(define (%try-load candidates)
  (let loop ((c candidates))
    (if (null? c)
        #f
        (guard (exn (#t (loop (cdr c))))
          (foreign-load-library (car c))))))

(define libc
  (or (%try-load %libc-candidates)
      (error "ffi_tests: could not locate libc on this platform")))

;;; ----------------------------------------------------------------------
;;; Fixed-arity define-foreign (pre-existing, not the new work, but
;;; nothing in (curry ffi) had test coverage before this file at all)
;;; ----------------------------------------------------------------------

(define-foreign (c-strlen (s string)) → uint #:from libc #:c-name "strlen")
(check "strlen empty"  (c-strlen "")      0)
(check "strlen hello"  (c-strlen "hello") 5)

(define-foreign (c-abs (n int)) → int #:from libc #:c-name "abs")
(check "abs -5" (c-abs -5) 5)
(check "abs 0"  (c-abs 0)  0)

;;; ----------------------------------------------------------------------
;;; Variadic define-foreign — #:variadic, va, %ffi-make-fn-variadic,
;;; %ffi-call-variadic
;;; ----------------------------------------------------------------------

;;; snprintf(buf, size, fmt, ...) → int (bytes that would have been
;;; written) -- return value alone is enough to prove the variadic call
;;; actually reached the right C formatting logic without needing to peek
;;; the written buffer.
(define-foreign (c-snprintf (buf c-ptr) (size uint) (fmt string) #:variadic)
  → int #:from libc #:c-name "snprintf")

(define scratch (make-bytevector 64 0))

(check "snprintf int arg"
       (with-pinned-bytevector scratch buf
         (c-snprintf buf 64 "%d" (va 'int 12345)))
       5)  ; "12345" is 5 chars

(check "snprintf string arg"
       (with-pinned-bytevector scratch buf
         (c-snprintf buf 64 "%s" (va 'string "hello")))
       5)

(check "snprintf mixed int/string/double args"
       (with-pinned-bytevector scratch buf
         (c-snprintf buf 64 "%d-%s-%.2f"
                     (va 'int 7) (va 'string "x") (va 'double 3.5)))
       8)  ; "7-x-3.50" is 8 chars

(check "snprintf zero variadic args (nfixed == ntotal path)"
       (with-pinned-bytevector scratch buf
         (c-snprintf buf 64 "no format specifiers"))
       20)

(check "snprintf float promoted to double"
       (with-pinned-bytevector scratch buf
         (c-snprintf buf 64 "%.1f" (va 'float 2.5)))
       3)  ; "2.5" is 3 chars

;;; ── Error paths ──────────────────────────────────────────────────────────────

;;; error-object-message includes curry's Akkadian preamble ahead of the
;;; actual FFI message, so check substring containment rather than exact
;;; equality.
;; #786: the feature identifier for this build's FFI
(check-pred "ffi is a feature" (memq 'ffi (features)))

(check-pred "variadic fn called via %ffi-call-variadic with wrong fixed-arg count"
       (string-contains
         (guard (e (#t (error-object-message e)))
           (let ((ff (%ffi-make-fn-variadic libc "snprintf" 'int
                                            (list 'c_ptr 'uint 'string))))
             (%ffi-call-variadic ff '() '())))  ; expects 3 fixed args, got 0
         "ffi-call-variadic: snprintf expects 3 fixed args, got 0"))

(check-pred "non-variadic fn rejected by %ffi-call-variadic"
       (string-contains
         (guard (e (#t (error-object-message e)))
           (%ffi-call-variadic (%ffi-make-fn libc "strlen" 'uint (list 'string))
                               (list "hi") '()))
         "ffi-call-variadic: strlen was not declared variadic (define-foreign it with #:variadic)"))

(check "variadic fn rejected by plain %ffi-call when arg count doesn't match nfixed"
       (guard (e (#t 'raised))
         (%ffi-call (%ffi-make-fn-variadic libc "snprintf" 'int (list 'c_ptr 'uint 'string))
                    (list (make-cptr 0))))  ; only 1 of 3 fixed args
       'raised)

;;; Regression test for a pre-existing bug found during review of the
;;; variadic work (GitHub issue #249): %ffi-make-fn/%ffi-make-fn-variadic
;;; had no check that the declared arg count fits the fixed-size
;;; FFI_MAX_ARGS(64)-element stack buffers ffi_call_fn/ffi_call_fn_variadic
;;; marshal into at call time -- a define-foreign form with more than 64
;;; parameters was a real stack buffer overflow reachable from ordinary
;;; Scheme source. Both constructors now reject an over-wide signature at
;;; definition time instead.
(check-pred "%ffi-make-fn rejects 65 args (FFI_MAX_ARGS boundary)"
       (string-contains
         (guard (e (#t (error-object-message e)))
           (%ffi-make-fn libc "abs" 'int (make-list 65 'int))
           "no error raised")
         "65 args exceeds max 64"))

(check-pred "%ffi-make-fn accepts exactly 64 args (no off-by-one)"
       (guard (e (#t #f))
         (%ffi-make-fn libc "abs" 'int (make-list 64 'int))
         #t))

(check-pred "%ffi-make-fn-variadic rejects 65 fixed args (FFI_MAX_ARGS boundary)"
       (string-contains
         (guard (e (#t (error-object-message e)))
           (%ffi-make-fn-variadic libc "snprintf" 'int (make-list 65 'int))
           "no error raised")
         "65 fixed args exceeds max 64"))

;;; ----------------------------------------------------------------------
;;; Foreign callbacks — define-foreign-callback, foreign-callback-ptr,
;;; foreign-callback-free!, %ffi-make-callback/%ffi-callback-ptr/
;;; %ffi-callback-free!. Exercised against real libc qsort -- a Scheme
;;; comparator gets exposed as a real C function pointer and libc's own C
;;; code calls back into it repeatedly to sort an array in place. This is
;;; the closest thing to an authentic end-to-end proof this mechanism
;;; actually works: it isn't just "a value round-tripped correctly", it's
;;; "a real C library, given only a function pointer, drove the sort
;;; using logic that runs inside curry's own evaluator".
;;; ----------------------------------------------------------------------

(define-foreign (c-qsort (base c-ptr) (nmemb uint) (width uint) (compar c-ptr)) → void
  #:from libc #:c-name "qsort")

;; little-endian int32 encode/decode into a bytevector -- local test-only
;; helpers, not part of the module's own API.
(define (s32->u32 n) (if (< n 0) (+ n 4294967296) n))
(define (encode-s32-le! bv off n)
  (let ((u (s32->u32 n)))
    (bytevector-u8-set! bv off       (bitwise-and u 255))
    (bytevector-u8-set! bv (+ off 1) (bitwise-and (arithmetic-shift u -8) 255))
    (bytevector-u8-set! bv (+ off 2) (bitwise-and (arithmetic-shift u -16) 255))
    (bytevector-u8-set! bv (+ off 3) (bitwise-and (arithmetic-shift u -24) 255))))
(define (decode-s32-le bv off)
  (let ((n (+ (bytevector-u8-ref bv off)
              (* 256 (bytevector-u8-ref bv (+ off 1)))
              (* 65536 (bytevector-u8-ref bv (+ off 2)))
              (* 16777216 (bytevector-u8-ref bv (+ off 3))))))
    (if (>= n 2147483648) (- n 4294967296) n)))

(define-foreign-callback (int-compar (a c-ptr) (b c-ptr)) → int
  (- (decode-s32-le (%ffi-peek-bytes a 4) 0)
     (decode-s32-le (%ffi-peek-bytes b 4) 0)))

(check "foreign-callback?: a define-foreign-callback result is one" (foreign-callback? int-compar) #t)
(check "foreign-callback?: an ordinary value is not" (foreign-callback? 42) #f)

(define (sort-via-qsort-with-ptr! vals compar-ptr)
  (let* ((n (length vals))
         (buf (make-bytevector (* 4 n) 0)))
    (let loop ((i 0) (vs vals))
      (unless (null? vs)
        (encode-s32-le! buf (* i 4) (car vs))
        (loop (+ i 1) (cdr vs))))
    (with-pinned-bytevector buf base
      (c-qsort base n 4 compar-ptr))
    (let loop ((i 0) (acc '()))
      (if (= i n) (reverse acc) (loop (+ i 1) (cons (decode-s32-le buf (* i 4)) acc))))))

(define (sort-via-qsort! vals)
  (sort-via-qsort-with-ptr! vals (foreign-callback-ptr int-compar)))

(check "qsort via a Scheme comparator callback: unsorted -> sorted"
       (sort-via-qsort! '(42 -7 100 0 17))
       '(-7 0 17 42 100))

(check "qsort via callback: already sorted stays sorted"
       (sort-via-qsort! '(1 2 3 4 5))
       '(1 2 3 4 5))

(check "qsort via callback: duplicates and negatives"
       (sort-via-qsort! '(3 1 4 1 5 -9 2 6 -5 3 5))
       '(-9 -5 1 1 2 3 3 4 5 5 6))

;; the same callback object works across multiple separate qsort calls --
;; confirms the underlying closure isn't somehow single-use.
(check "the same callback object is reusable across calls"
       (list (sort-via-qsort! '(5 3 1)) (sort-via-qsort! '(9 8 7)))
       '((1 3 5) (7 8 9)))

;;; ── Callback error paths ─────────────────────────────────────────────────────

(check-pred "%ffi-make-callback rejects 'string as a return type"
  (string-contains
    (guard (e (#t (error-object-message e)))
      (%ffi-make-callback (lambda (x) "hi") 'string (list 'int))
      "no error raised")
    "'string is not a supported callback return type"))

(check-pred "%ffi-make-callback rejects 65 args (FFI_MAX_ARGS boundary)"
  (string-contains
    (guard (e (#t (error-object-message e)))
      (%ffi-make-callback (lambda args 0) 'int (make-list 65 'int))
      "no error raised")
    "65 args exceeds max 64"))

(check-pred "%ffi-make-callback accepts exactly 64 args (no off-by-one)"
  (guard (e (#t #f))
    (%ffi-make-callback (lambda args 0) 'int (make-list 64 'int))
    #t))

;; A callback whose Scheme body raises must not crash the process or
;; corrupt VM state -- it should report to stderr and return a default
;; value, and the VM must keep working normally afterward.
(define-foreign-callback (raising-compar (a c-ptr) (b c-ptr)) → int
  (error "deliberate failure inside a foreign-callback, for test purposes"))

(check "a raising callback doesn't crash the process (qsort completes)"
       (let ((buf (make-bytevector 12 0)))
         (encode-s32-le! buf 0 3) (encode-s32-le! buf 4 1) (encode-s32-le! buf 8 2)
         (with-pinned-bytevector buf base
           (c-qsort base 3 4 (foreign-callback-ptr raising-compar)))
         'survived)
       'survived)

(check "VM state is intact after a raising callback (ordinary eval still works)"
       (+ 1 2)
       3)

;;; ── GC lifetime: a callback must survive collection even when nothing on
;;; the Scheme side references it, as long as C might still hold its raw
;;; function pointer ────────────────────────────────────────────────────────
;;;
;;; CURRY_NEW_PINNED is an ORDINARY COLLECTIBLE allocation under the
;;; current Boehm backend (PIN only means non-moving for a future
;;; precise/generational backend) -- without an explicit GC root, a
;;; <foreign-callback> reachable only via the bare C function pointer
;;; handed to a C library (nothing on the Scheme side references the
;;; object itself) is a real use-after-free waiting to happen the next
;;; time GC runs. This regression test was confirmed to actually catch
;;; that: temporarily disabling ffi_make_callback's gc_register_root_val
;;; call made this exact test fail (the array came back unsorted and the
;;; callback raised spurious "not a foreign-callback"-shaped exceptions
;;; after a few forced collections) before the fix was restored.
;;;
;;; Uses %ffi-make-callback directly rather than define-foreign-callback:
;;; the latter is a macro, and curry has a separate, unrelated pre-existing
;;; bug (GitHub issue #253) where a macro-expanded internal define doesn't
;;; bind correctly -- irrelevant to what this test is actually checking,
;;; so routed around rather than tripped over.
(define (make-detached-comparator-ptr)
  (define cb (%ffi-make-callback
               (lambda (a b)
                 (- (decode-s32-le (%ffi-peek-bytes a 4) 0)
                    (decode-s32-le (%ffi-peek-bytes b 4) 0)))
               'int (list 'c_ptr 'c_ptr)))
  (%ffi-callback-ptr cb))

;; The <foreign-callback> object itself never escapes the helper above --
;; only its raw function pointer does. Nothing on the Scheme side
;; references the object from here on.
(define detached-cb-ptr (make-detached-comparator-ptr))

;; Allocate heavily and force real collections, specifically to disturb
;; stack/register content that could otherwise accidentally (and only by
;; luck, under Boehm's conservative scanning) keep the callback alive even
;; without a real root -- the point is to make an absent root actually
;; observable, not just theoretically wrong.
(define (gc-churn! n)
  (when (> n 0)
    (let loop ((i 0) (acc '()))
      (if (< i 2000)
          (loop (+ i 1) (cons (list i (* i i) (vector i i i)) acc))
          (begin (gc) (gc-churn! (- n 1)))))))
(gc-churn! 20)

(check "a callback reachable only via its raw C pointer survives 20 forced GCs"
       (sort-via-qsort-with-ptr! '(42 -7 100 0 17) detached-cb-ptr)
       '(-7 0 17 42 100))

;;; ── Explicit free / double-free guard ────────────────────────────────────────

(define-foreign-callback (freeable (x int)) → int x)
(check "foreign-callback-free! succeeds the first time"
       (begin (foreign-callback-free! freeable) 'freed)
       'freed)
(check-pred "foreign-callback-free! rejects a double free"
  (string-contains
    (guard (e (#t (error-object-message e)))
      (foreign-callback-free! freeable)
      "no error raised")
    "already freed (double free)"))

;;; ----------------------------------------------------------------------
;;; Struct-by-value — define-c-struct, ffi-struct-size/-make/-ref/-set!,
;;; %ffi-make-struct-type. Two real, independently-compiled ABIs back
;;; this: libc's own div()/ldiv() for struct-by-value RETURN (div_t is a
;;; real, standard, always-present {int quot; int rem;} struct returned
;;; by value), and a tiny CMake-built shared library (fixtures/
;;; ffi_struct_shim/shim.c, built as the ffi_struct_shim target, only
;;; when BUILD_FFI=ON -- see tests/CMakeLists.txt) for struct-by-value
;;; ARGUMENTS and real struct padding/alignment, since standard libc has
;;; essentially no by-value struct-argument functions to test against
;;; (everything that takes a struct takes it by pointer). Both directions
;;; matter: curry's own code correctly agreeing with itself would prove
;;; nothing about real cross-ABI correctness.
;;; ----------------------------------------------------------------------

;;; ── div_t div(int, int) -- struct-by-value RETURN, real libc ─────────────────

(define div-t (%ffi-make-struct-type (list 'int 'int) '(quot rem)))
(check "div_t size (2 ints, should be 8)" (ffi-struct-size div-t) 8)

(define c-div (%ffi-make-fn libc "div" div-t (list 'int 'int)))

(define (div-quot-rem n d)
  (let ((r (%ffi-call c-div (list n d))))
    (list (ffi-struct-ref div-t r 'quot) (ffi-struct-ref div-t r 'rem))))

(check "div(17,5) via real libc struct-by-value return" (div-quot-rem 17 5) '(3 2))
(check "div(-17,5) via real libc struct-by-value return" (div-quot-rem -17 5) '(-3 -2))
(check "div(100,7) via real libc struct-by-value return" (div-quot-rem 100 7) '(14 2))
(check "div(0,5) via real libc struct-by-value return" (div-quot-rem 0 5) '(0 0))

;;; ── struct-by-value ARGUMENTS + real padding/alignment, via the shim ─────────

(define ffi-struct-shim-path (get-environment-variable "CURRY_TEST_FFI_STRUCT_SHIM"))

(if (not ffi-struct-shim-path)
    (begin
      (display "SKIP: struct-argument tests (CURRY_TEST_FFI_STRUCT_SHIM not set --")
      (display " run via ctest, not a bare curry invocation, to get this)")
      (newline))
    (let ()
      (define-foreign-library shimlib ffi-struct-shim-path)

      (define-c-struct point (x double) (y double))
      (define c-point-dot (%ffi-make-fn shimlib "point_dot" 'double (list point point)))
      (define (dot x1 y1 x2 y2)
        (let ((p1 (ffi-struct-make point)) (p2 (ffi-struct-make point)))
          (ffi-struct-set! point p1 'x x1) (ffi-struct-set! point p1 'y y1)
          (ffi-struct-set! point p2 'x x2) (ffi-struct-set! point p2 'y y2)
          (%ffi-call c-point-dot (list p1 p2))))

      ;; {int32 a; double b; int32 c;} has real ABI padding on every
      ;; platform this runs on: 4 bytes before b to align it to 8, and 4
      ;; trailing bytes after c to round the whole struct up to a
      ;; multiple of double's own 8-byte alignment -- 24 bytes total, NOT
      ;; the naive 4+8+4=16 a hand-rolled layout might get wrong. This is
      ;; exactly the class of bug ffi_get_struct_offsets (libffi's own
      ;; computation, not hand-rolled) exists to avoid.
      (define-c-struct mixed (a int32) (b double) (c int32))
      (define c-mixed (%ffi-make-fn shimlib "mixed_double_a_and_c" mixed (list mixed)))

      (check "Point {double x; double y;} size (should be 16)" (ffi-struct-size point) 16)
      (check "point_dot((3,4),(1,2)) via a real, independently-compiled shim"
             (dot 3.0 4.0 1.0 2.0) 11.0)
      (check "point_dot((1,0),(0,1)) orthogonal vectors -> 0"
             (dot 1.0 0.0 0.0 1.0) 0.0)
      (check "Mixed {int32,double,int32} size is the REAL padded ABI size (24), not naive 16"
             (ffi-struct-size mixed) 24)

      (let ((m (ffi-struct-make mixed)))
        (ffi-struct-set! mixed m 'a 7)
        (ffi-struct-set! mixed m 'b 3.5)
        (ffi-struct-set! mixed m 'c -9)
        (let ((result (%ffi-call c-mixed (list m))))
          (check "mixed struct arg+return: a doubled (7 -> 14)" (ffi-struct-ref mixed result 'a) 14)
          (check "mixed struct arg+return: b passed through unchanged (3.5)"
                 (ffi-struct-ref mixed result 'b) 3.5)
          (check "mixed struct arg+return: c doubled (-9 -> -18)" (ffi-struct-ref mixed result 'c) -18)))))

;;; ── Manual construction / field access, no C call involved ───────────────────

(let ((p (ffi-struct-make div-t)))
  (ffi-struct-set! div-t p 'quot 42)
  (ffi-struct-set! div-t p 'rem -7)
  (check "manual struct set!/ref by name" (list (ffi-struct-ref div-t p 'quot) (ffi-struct-ref div-t p 'rem))
         '(42 -7))
  (check "manual struct set!/ref by index" (list (ffi-struct-ref div-t p 0) (ffi-struct-ref div-t p 1))
         '(42 -7)))

;;; ── Error paths ──────────────────────────────────────────────────────────────

(check-pred "%ffi-make-struct-type rejects a nested struct field"
  (string-contains
    (guard (e (#t (error-object-message e)))
      (%ffi-make-struct-type (list div-t 'int) '())
      "no error raised")
    "nested structs are not supported"))

(check-pred "%ffi-make-struct-type rejects 'void as a field type"
  (string-contains
    (guard (e (#t (error-object-message e)))
      (%ffi-make-struct-type (list 'void 'int) '())
      "no error raised")
    "is not a valid struct field type"))

(check-pred "%ffi-make-struct-type rejects an empty field list"
  (string-contains
    (guard (e (#t (error-object-message e)))
      (%ffi-make-struct-type '() '())
      "no error raised")
    "at least one field"))

(check-pred "%ffi-make-struct-type rejects a mismatched field-names length"
  (string-contains
    (guard (e (#t (error-object-message e)))
      (%ffi-make-struct-type (list 'int 'int) '(only-one-name))
      "no error raised")
    "names for"))

(check-pred "ffi-struct-ref rejects a wrong-size bytevector"
  (string-contains
    (guard (e (#t (error-object-message e)))
      (ffi-struct-ref div-t (make-bytevector 4 0) 0)
      "no error raised")
    "not a 8-byte struct instance"))

(check-pred "ffi-struct-ref rejects an out-of-range index"
  (string-contains
    (guard (e (#t (error-object-message e)))
      (ffi-struct-ref div-t (ffi-struct-make div-t) 5)
      "no error raised")
    "out of range"))

(check-pred "ffi-struct-ref rejects an unknown field name"
  (string-contains
    (guard (e (#t (error-object-message e)))
      (ffi-struct-ref div-t (ffi-struct-make div-t) 'nope)
      "no error raised")
    "no field named"))

(check "ffi-struct-type? recognizes a struct type" (ffi-struct-type? div-t) #t)
(check "ffi-struct-type? rejects an ordinary value" (ffi-struct-type? 42) #f)

;;; ── Scope-limit rejections: struct types are NOT supported for variadic
;;; trailing/fixed arguments or for foreign-callback signatures (v1) ───────────

(check-pred "%ffi-make-fn-variadic rejects a struct-type fixed argument"
  (string-contains
    (guard (e (#t (error-object-message e)))
      (%ffi-make-fn-variadic libc "printf" 'int (list div-t))
      "no error raised")
    "struct-by-value fixed arguments are not supported"))

(check-pred "%ffi-make-callback rejects a struct-type argument"
  (string-contains
    (guard (e (#t (error-object-message e)))
      (%ffi-make-callback (lambda (p) 0) 'int (list div-t))
      "no error raised")
    "struct-by-value arguments are not supported"))

(check-pred "%ffi-make-callback rejects a struct-type return type"
  (string-contains
    (guard (e (#t (error-object-message e)))
      (%ffi-make-callback (lambda () 0) div-t (list))
      "no error raised")
    "ret-type must be a symbol"))

;;; ----------------------------------------------------------------------
;;; The caller's lists are copied (#897): changing one after the call that took it
;;; changes nothing. Before, a shortened list was read past its end (a crash), and a
;;; changed type name no longer agreed with the call that libffi had prepared.
;;; ----------------------------------------------------------------------

(let* ((tags (list 'string))
       (f (%ffi-make-fn libc "strlen" 'uint tags)))
  (set-car! tags 'double)
  (check "a type changed after %ffi-make-fn has no effect" (%ffi-call f '("hello")) 5))
(let* ((tags (list 'int 'int))
       (f (%ffi-make-fn libc "div" div-t tags)))
  (set-cdr! tags 5)
  (check "a list cut short after %ffi-make-fn has no effect"
         (ffi-struct-ref div-t (%ffi-call f '(17 5)) 'rem) 2))
(let* ((tags (list 'c-ptr 'size-t 'string))
       (f (%ffi-make-fn-variadic libc "snprintf" 'int tags))
       (buf (make-bytevector 16 0)))
  (set-cdr! tags '())
  (check "a list cut short after %ffi-make-fn-variadic has no effect"
         (with-pinned-bytevector buf base
           (%ffi-call-variadic f (list base 16 "%d") (list (cons 'int 1234))))
         4))
(let* ((tags (list 'c-ptr 'c-ptr))
       (cb (%ffi-make-callback
             (lambda (a b) (- (decode-s32-le (%ffi-peek-bytes a 4) 0)
                              (decode-s32-le (%ffi-peek-bytes b 4) 0)))
             'int tags)))
  (set-cdr! tags 5)
  (check "a list cut short after %ffi-make-callback has no effect"
         (sort-via-qsort-with-ptr! '(3 1 2) (foreign-callback-ptr cb)) '(1 2 3))
  (foreign-callback-free! cb))
(let* ((tags (list 'int 'int)) (names (list 'a 'b))
       (st (%ffi-make-struct-type tags names))
       (s (ffi-struct-make st)))
  (set-cdr! tags 5) (set-cdr! names 5)
  (ffi-struct-set! st s 'b 7)
  (check "lists cut short after %ffi-make-struct-type have no effect"
         (list (ffi-struct-ref st s 'b) (ffi-struct-ref st s 1)) '(7 7)))

;; Descriptors are GC memory now: they must live as long as they are used, and an
;; error on the way must leave the next call working (#905).
(define (churn) (let loop ((i 0)) (when (< i 20000) (make-vector 20 i) (loop (+ i 1)))))
(check "functions, struct types and callbacks still work after garbage collections"
       (let ((f (%ffi-make-fn libc "div" (%ffi-make-struct-type (list 'int 'int) '()) (list 'int 'int)))
             (cb (%ffi-make-callback
                   (lambda (a b) (- (decode-s32-le (%ffi-peek-bytes a 4) 0)
                                    (decode-s32-le (%ffi-peek-bytes b 4) 0)))
                   'int (list 'c-ptr 'c-ptr))))
         (churn) (gc) (churn) (gc)
         (list (ffi-struct-ref div-t (%ffi-call f '(17 5)) 'quot)
               (sort-via-qsort-with-ptr! '(3 1 2) (foreign-callback-ptr cb))))
       '(3 (1 2 3)))
(when ffi-struct-shim-path
  (let* ((lib (foreign-load-library ffi-struct-shim-path))
         (big (%ffi-make-struct-type (list 'int32 'double 'int32) '()))
         (f (%ffi-make-fn lib "mixed_double_a_and_c" big (list big)))
         (g (%ffi-make-fn lib "mixed_double_a_and_c" big (list big 'double)))
         (s (ffi-struct-make big)))
    (ffi-struct-set! big s 0 21)
    (check "a wrong argument after a large struct raises, 1000 times"
           (let loop ((i 0))
             (if (= i 1000) 'all-raised
                 (if (guard (e (#t #t)) (%ffi-call g (list s "x")) #f) (loop (+ i 1)) i)))
           'all-raised)
    (check "and a good call works afterwards" (ffi-struct-ref big (%ffi-call f (list s)) 0) 42)))

;;; Integers outside the fixnum range (#924): results were cut to 62 bits, a bignum
;;; argument was passed as 0, and unsigned results came back as signed.
(let ((labs* (%ffi-make-fn libc "labs" 'int64 '(int64)))
      (strtoull* (%ffi-make-fn libc "strtoull" 'uint64 '(string c-ptr int)))
      (strtoll* (%ffi-make-fn libc "strtoll" 'int64 '(string c-ptr int)))
      (atoi* (%ffi-make-fn libc "atoi" 'uint32 '(string)))
      (st (%ffi-make-struct-type '(uint64 int64) '())))
  (check "a large negative int64 argument" (%ffi-call labs* '(-9223372036854775807)) 9223372036854775807)
  (check "int64 results" (map (lambda (s) (%ffi-call strtoll* (list s #f 10)))
                              '("9223372036854775807" "-9223372036854775808" "2305843009213693951" "-1"))
         '(9223372036854775807 -9223372036854775808 2305843009213693951 -1))
  (check "uint64 results" (map (lambda (s) (%ffi-call strtoull* (list s #f 10)))
                               '("18446744073709551615" "9223372036854775808" "2305843009213693952" "7"))
         '(18446744073709551615 9223372036854775808 2305843009213693952 7))
  (check "a uint32 result is not negative" (%ffi-call atoi* '("-1")) 4294967295)
  (check-pred "an int argument that is a bignum is refused"
    (string-contains
      (guard (e (#t (error-object-message e))) (%ffi-call strtoll* '("1" #f 2305843009213693952)) "no error raised")
      "cannot marshal arg 3"))
  (check "an address over 64 bits is refused"
         (guard (e (#t 'raised)) (make-cptr 18446744073709551616)) 'raised)
  (check "an address of 64 bits as a pointer"
         (cptr-address (make-cptr 18446744073709551615)) (cptr-address (make-cptr -1)))
  (check-pred "an int64 argument over 64 bits is refused"
    (string-contains
      (guard (e (#t (error-object-message e))) (%ffi-call labs* '(9223372036854775808)) "no error raised")
      "cannot marshal arg 1"))
  (let ((s (ffi-struct-make st)))
    (ffi-struct-set! st s 0 18446744073709551615)
    (ffi-struct-set! st s 1 -9223372036854775808)
    (check "struct fields" (list (ffi-struct-ref st s 0) (ffi-struct-ref st s 1))
           '(18446744073709551615 -9223372036854775808))
    (ffi-struct-set! st s 0 -1)
    (check "a negative number in an unsigned field, as in C" (ffi-struct-ref st s 0) 18446744073709551615)))

;;; Type names were compared in one buffer shared by all threads (#923): with several
;;; threads in calls of different types, arguments and results were converted as the
;;; wrong type.
(let* ((fabs* (%ffi-make-fn libc "strtod" 'double (list 'string 'c-ptr)))
       (labs* (%ffi-make-fn libc "labs" 'long (list 'long)))
       (len*  (%ffi-make-fn libc "strlen" 'size-t (list 'string)))
       (count-wrong
         (lambda (thunk expected)
           (lambda ()
             (let loop ((i 0) (wrong 0))
               (if (= i 20000) wrong
                   (loop (+ i 1)
                         (if (equal? (guard (e (#t 'raised)) (thunk)) expected) wrong (+ wrong 1))))))))
       (threads (map make-thread
                     (list (count-wrong (lambda () (%ffi-call fabs* '("2.5" #f))) 2.5)
                           (count-wrong (lambda () (%ffi-call labs* '(-5000000000))) 5000000000)
                           (count-wrong (lambda () (%ffi-call len* '("four"))) 4)))))
  (for-each thread-start! threads)
  (check "threads in calls of different types get right results" (map thread-join! threads) '(0 0 0)))

;;; ----------------------------------------------------------------------
;;; Summary
;;; ----------------------------------------------------------------------
(newline)
(display pass) (display " passed, ")
(display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
