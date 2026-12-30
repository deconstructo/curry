;;; core.scm -- procedures that take a procedure, written in Scheme.
;;;
;;; Loaded at start-up, before the core environment is sealed (see
;;; core_library.c), so a library sees these as it sees any builtin.
;;;
;;; Why they are Scheme: a procedure that calls back into Scheme from C leaves a
;;; C frame on the stack, and a continuation captured inside it cannot be
;;; re-entered. Written here, `map` and `for-each` are ordinary VM frames
;;; (docs/reference/core-library-plan.md).
;;;
;;; Rules for this file:
;;;  - It is compiled against its own environment, a copy of the builtins made
;;;    before it loads (core_library.c), as a define-library body is, so the
;;;    names it calls (reverse, car, apply, ...) are the builtins even when a
;;;    script redefines them. The definitions are then copied into the global
;;;    environment, from where the core frame is sealed.
;;;  - A name that is not R7RS or curry API starts with %.
;;;  - The result of `map` is built with a fresh cons per element and a
;;;    NON-destructive reverse: a continuation captured inside f may return
;;;    again, and R7RS says the earlier results must not change.
;;;  - Errors (not a list, not a proper list) come from the C helpers, so the
;;;    messages are the ones the C versions gave.
;;;  - `apply` is an opcode that runs a closure as an ordinary frame (step 5b), so
;;;    the shapes with many lists or vectors, written with it, are as open to
;;;    continuations as the others.

;; ---- four or more lists, three or more vectors ----
;; In helpers, not inline: the JIT does not translate APPLY, and a function with
;; one is not compiled.

(define (%map-many f l rest)
  (let ((lists (cons l rest)))
    (apply %check-lists 0 lists)
    (let loop ((ls lists) (acc '()))
      (if (%lists-done? 0 ls)
          (reverse acc)
          (let ((v (apply f (%cars ls))))
            (loop (%cdrs ls) (cons v acc)))))))

(define (%for-each-many f l rest)
  (let ((lists (cons l rest)))
    (apply %check-lists 1 lists)
    (let loop ((ls lists))
      (if (%lists-done? 1 ls)
          (%list-end 1 '())
          (begin (apply f (%cars ls))
                 (loop (%cdrs ls)))))))

;; Every argument must be a vector: otherwise the C version raises the error
;; before f is called. The vectors are mapped as lists, which stops at the
;; shortest.
(define (%vector-map-many f v rest)
  (let check ((r (cons v rest)))
    (if (pair? r)
        (if (vector? (car r))
            (check (cdr r))
            (apply %vector-map-c f v rest))
        (let conv ((r rest) (acc '()))
          (if (pair? r)
              (conv (cdr r) (cons (vector->list (car r)) acc))
              (list->vector (%map-many f (vector->list v) (reverse acc))))))))

;; ---- map ----

;; Two lists or more, shared by map and map/seq.
(define (%map-rest f l rest)
  (if (null? (cdr rest))
      (%map2 f l (car rest))
      (if (null? (cddr rest))
          (%map3 f l (car rest) (cadr rest))
          (%map-many f l rest))))

;; Always sequential, and a continuation captured in f can be re-entered:
;; use it for a long list when map's thread pool (below) would get in the way.
(define (map/seq f l . rest)
  (if (null? rest)
      (begin
        (%check-lists 0 l)
        (let loop ((l l) (acc '()))
          (if (pair? l)
              (let ((v (f (car l)))) (loop (cdr l) (cons v acc)))
              (begin (%list-end 0 l) (reverse acc)))))
      (%map-rest f l rest)))

(define (%map2 f a b)
  (%check-lists 0 a b)
  (let loop ((a a) (b b) (acc '()))
    (if (and (pair? a) (pair? b))
        (let ((v (f (car a) (car b)))) (loop (cdr a) (cdr b) (cons v acc)))
        (begin (%list-end 0 a) (%list-end 0 b) (reverse acc)))))

(define (%map3 f a b c)
  (%check-lists 0 a b c)
  (let loop ((a a) (b b) (c c) (acc '()))
    (if (and (pair? a) (pair? b) (pair? c))
        (let ((v (f (car a) (car b) (car c)))) (loop (cdr a) (cdr b) (cdr c) (cons v acc)))
        (begin (%list-end 0 a) (%list-end 0 b) (%list-end 0 c) (reverse acc)))))

;; map is sequential. A program can turn the thread pool on for one list of
;; enough elements with (set-map-parallel-threshold! n) (%map-pool does that,
;; and checks the list), and (map/par f lst) always uses it. f then runs on
;; worker threads, where a continuation cannot be re-entered from this thread.
;; The one-list loop is written out here, not in a helper: a call costs more than
;; it saves (measured, docs/reference/core-library-plan.md). It reads the cdr
;; after the call to f, as the C version did.
(define (map f l . rest)
  (if (null? rest)
      (let ((r (%map-pool f l)))
        (if r
            r
            (let loop ((l l) (acc '()))
              (if (pair? l)
                  (let ((v (f (car l)))) (loop (cdr l) (cons v acc)))
                  (begin (%list-end 0 l) (reverse acc))))))
      (%map-rest f l rest)))

;; ---- for-each ----

(define (%for-each2 f a b)
  (%check-lists 1 a b)
  (let loop ((a a) (b b))
    (if (and (pair? a) (pair? b))
        (begin (f (car a) (car b)) (loop (cdr a) (cdr b)))
        (begin (%list-end 1 a) (%list-end 1 b)))))

(define (%for-each3 f a b c)
  (%check-lists 1 a b c)
  (let loop ((a a) (b b) (c c))
    (if (and (pair? a) (pair? b) (pair? c))
        (begin (f (car a) (car b) (car c)) (loop (cdr a) (cdr b) (cdr c)))
        (begin (%list-end 1 a) (%list-end 1 b) (%list-end 1 c)))))

(define (for-each f l . rest)
  (if (null? rest)
      (begin
        (%check-lists 1 l)
        (let loop ((l l))
          (if (pair? l)
              (begin (f (car l)) (loop (cdr l)))
              (%list-end 1 l))))
      (if (null? (cdr rest))
          (%for-each2 f l (car rest))
          (if (null? (cddr rest))
              (%for-each3 f l (car rest) (cadr rest))
              (%for-each-many f l rest)))))

;; ---- fold-left, fold-right ----
;; R6RS (rnrs lists) and SRFI 1 / (scheme list). With several lists, f gets one
;; element of each, and the fold stops at the end of the shortest list, as map
;; does (R6RS asks for lists of one length; SRFI 1 allows the shortest rule).
;; fold-left calls (f acc x ...), first element first; fold-right calls
;; (f x ... acc), last element first.
;; fold-left reads the cdrs after the call to f, as map does.

(define (%fold-left-many f acc lists)
  (apply %check-lists 3 lists)
  (let loop ((ls lists) (acc acc))
    (if (%lists-done? 3 ls)
        acc
        (let ((acc (apply f acc (%cars ls)))) (loop (%cdrs ls) acc)))))

(define (fold-left f acc l . rest)
  (if (null? rest)
      (begin
        (%check-lists 3 l)
        (let loop ((l l) (acc acc))
          (if (pair? l)
              (let ((acc (f acc (car l)))) (loop (cdr l) acc))
              (begin (%list-end 3 l) acc))))
      (%fold-left-many f acc (cons l rest))))

;; Every list is walked to its end (or the shortest one's) before f is called,
;; so an improper list is an error before any call. The rows of elements are
;; kept in reverse, so a long list costs no stack (#418).
(define (%fold-right-many f acc lists)
  (apply %check-lists 4 lists)
  (let collect ((ls lists) (rows '()))
    (if (%lists-done? 4 ls)
        (let loop ((rows rows) (acc acc))
          (if (pair? rows)
              (loop (cdr rows) (apply f (append (car rows) (list acc))))
              acc))
        (collect (%cdrs ls) (cons (%cars ls) rows)))))

(define (fold-right f acc l . rest)
  (if (null? rest)
      (begin
        (%check-lists 4 l)
        (let loop ((r (reverse l)) (acc acc))
          (if (pair? r)
              (loop (cdr r) (f (car r) acc))
              acc)))
      (%fold-right-many f acc (cons l rest))))

;; ---- vector-map ----
;; R7RS: if f returns more than once, the earlier results are not changed, so
;; the result vector is made from a list at the end, not filled in place.

(define (%vector-map1 f v)
  (let ((n (vector-length v)))
    (let loop ((i 0) (acc '()))
      (if (< i n)
          (let ((x (f (vector-ref v i)))) (loop (+ i 1) (cons x acc)))
          (list->vector (reverse acc))))))

(define (%vector-map2 f v w)
  (let ((n (min (vector-length v) (vector-length w))))
    (let loop ((i 0) (acc '()))
      (if (< i n)
          (let ((x (f (vector-ref v i) (vector-ref w i)))) (loop (+ i 1) (cons x acc)))
          (list->vector (reverse acc))))))

(define (vector-map f v . rest)
  (if (null? rest)
      (if (vector? v) (%vector-map1 f v) (%vector-map-c f v))
      (if (and (null? (cdr rest)) (vector? v) (vector? (car rest)))
          (%vector-map2 f v (car rest))
          (%vector-map-many f v rest))))

;; ---- dynamic-wind ----
;; The wind frame belongs to the closure's stack slot `w` (not to a C frame), so
;; a continuation captured in `thunk` copies it and can be entered again: the
;; unwinder (a raise, an escape) runs `after` from the control record, and a
;; full continuation entered from outside runs `before` again (R7RS).
;; %wind-push links the frame after `before` has run; %wind-pop unlinks it
;; before `after` runs, so `after` runs outside the extent, as R7RS says.
(define (dynamic-wind before thunk after)
  (before)
  (let ((w (%wind-push before after)))
    ;; v is whatever thunk returned, a multiple-values object included: it is
    ;; handed on as it is, as the C version did with its result.
    (let ((v (thunk)))
      (%wind-pop w)
      (after)
      v)))

;; ---- with-precision ----
;; (with-precision bits body ...): body run with MPFR precision bits.
(define-syntax with-precision
  (syntax-rules ()
    ((_ bits body ...) (call-with-precision bits (lambda () body ...)))))
