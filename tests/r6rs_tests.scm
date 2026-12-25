;;; R6RS compatibility tests for Curry Scheme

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

;;; ---- (rnrs) import ----

(import (rnrs))

(check "rnrs: +" (+ 1 2) 3)
(check "rnrs: map" (map (lambda (x) (* x x)) '(1 2 3)) '(1 4 9))
(check "rnrs: filter" (filter odd? '(1 2 3 4 5)) '(1 3 5))

;;; ---- (rnrs base) ----

(import (rnrs base))
(check "rnrs base: append" (append '(1 2) '(3 4)) '(1 2 3 4))

;;; ---- (except (rnrs) ...) ----

(import (except (rnrs) remove))
(check "except-rnrs: +" (+ 10 20) 30)

;;; ---- R6RS library form ----

(library (test-lib-a)
  (export square cube)
  (import (rnrs))
  (define (square x) (* x x))
  (define (cube x)   (* x x x)))

(import (test-lib-a))
(check "library: square" (square 5) 25)
(check "library: cube"   (cube 3)   27)

;;; ---- library importing another library ----

(library (test-lib-b)
  (export square+cube)
  (import (rnrs) (test-lib-a))
  (define (square+cube x) (+ (square x) (cube x))))

(import (test-lib-b))
(check "library chain: square+cube 2" (square+cube 2) 12)

;;; ---- (only ...) and (except ...) import filters ----

(library (test-lib-c)
  (export foo bar baz)
  (import (rnrs))
  (define (foo) 'foo)
  (define (bar) 'bar)
  (define (baz) 'baz))

(import (only (test-lib-c) foo bar))
(check "only: foo" (foo) 'foo)
(check "only: bar" (bar) 'bar)

;;; ---- R6RS define-record-type with (fields ...) ----

(library (test-records)
  (export make-point point? point-x point-y point-x-set! point-y-set!
          make-color color? color-r color-g color-b)
  (import (rnrs))

  (define-record-type point
    (fields (mutable x)
            (mutable y)))

  (define-record-type color
    (fields (immutable r)
            (immutable g)
            (immutable b))))

(import (test-records))

(define p (make-point 3 4))
(check "r6rs record: constructor" (point? p) #t)
(check "r6rs record: accessor x"  (point-x p) 3)
(check "r6rs record: accessor y"  (point-y p) 4)
(point-x-set! p 10)
(check "r6rs record: mutator x"   (point-x p) 10)
(point-y-set! p 20)
(check "r6rs record: mutator y"   (point-y p) 20)
(check "r6rs record: predicate #f" (point? 'not-a-point) #f)

(define c (make-color 255 128 0))
(check "r6rs record immutable: r" (color-r c) 255)
(check "r6rs record immutable: g" (color-g c) 128)
(check "r6rs record immutable: b" (color-b c) 0)

;;; record-type-constructor/-predicate/-accessors/-mutators via the
;;; R6RS (fields ...) codegen path (record_type.c's is_r6rs branch),
;;; a different name-derivation shape from R7RS's explicit
;;; (ctor-name field...)/pred/(field acc [mut])... forms above.
(define point-rtd (record-rtd p))
(check "r6rs rtd: constructor field values"
  (let ((q ((record-type-constructor point-rtd) 7 8))) (list (point-x q) (point-y q)))
  '(7 8))
(check "r6rs rtd: predicate" ((record-type-predicate point-rtd) p) #t)
(check "r6rs rtd: both point fields are mutable"
  (map (lambda (m) (procedure? m)) (record-type-mutators point-rtd))
  '(#t #t))

(define color-rtd (record-rtd c))
(check "r6rs rtd: all-immutable record has no mutators"
  (record-type-mutators color-rtd) '(#f #f #f))
(check "r6rs rtd: accessors still work for an all-immutable record"
  (map (lambda (acc) (acc c)) (record-type-accessors color-rtd))
  '(255 128 0))

;;; ---- (rnrs) sub-library aliases ----

(import (rnrs lists))
(check "rnrs lists: filter" (filter even? '(1 2 3 4 5)) '(2 4))

(import (rnrs io simple))
; Just checking it loads without error — output primitives are in the global env
(check "rnrs io simple: display" (procedure? display) #t)

;;; ---- random-real (SRFI-27 primitives) ----

; random-real returns a float in [0,1)
(let ((r (random-real)))
  (check "random-real: >= 0" (>= r 0.0) #t)
  (check "random-real: < 1"  (<  r 1.0) #t))

; random-integer
(let ((n (random-integer 10)))
  (check "random-integer: >= 0" (>= n 0)  #t)
  (check "random-integer: < 10" (<  n 10) #t))

; default-random-source and randomize!
(check "default-random-source: bound" (symbol? default-random-source) #t)
(random-source-randomize! default-random-source)
(let ((r (random-real)))
  (check "random-real after seed: in range" (and (>= r 0.0) (< r 1.0)) #t))

;;; ---- R6RS define-record-type with (parent ...) (#542) ----
;;; The constructor takes the parent's fields, then its own; a child record
;;; satisfies the parent's predicate and accessors.

(define-record-type par542 (fields x (mutable z)))
(define-record-type kid542 (parent par542) (fields y))
(define-record-type grand542 (parent kid542) (fields x))   ; same name as par542's x
(define-record-type other542 (fields q))
(define (raises542 thunk) (guard (e (#t 'raised)) (thunk) 'no-error))

(define kid542-v (make-kid542 1 2 3))
(check "parent: child satisfies the parent predicate" (par542? kid542-v) #t)
(check "parent: child satisfies its own predicate" (kid542? kid542-v) #t)
(check "parent: a parent record is not a child" (kid542? (make-par542 1 2)) #f)
(check "parent: an unrelated record is not a parent" (par542? (make-other542 1)) #f)
(check "parent: constructor order is parent fields then own"
       (list (par542-x kid542-v) (par542-z kid542-v) (kid542-y kid542-v)) '(1 2 3))
(par542-z-set! kid542-v 20)
(check "parent: parent mutator works on a child" (par542-z kid542-v) 20)
(check "parent: constructor with too few arguments raises"
       (raises542 (lambda () (make-kid542 1 2))) 'raised)
(check "parent: constructor with too many arguments raises"
       (raises542 (lambda () (make-kid542 1 2 3 4))) 'raised)
(check "parent: child accessor rejects a parent record"
       (raises542 (lambda () (kid542-y (make-par542 1 2)))) 'raised)
(let ((g (make-grand542 1 2 3 4)))
  (check "parent: three levels, predicates"
         (list (par542? g) (kid542? g) (grand542? g)) '(#t #t #t))
  (check "parent: three levels, a field name repeated down the chain"
         (list (par542-x g) (kid542-y g) (grand542-x g)) '(1 3 4))
  (check "parent: a grandchild is not accepted by a sibling's accessor"
         (raises542 (lambda () (grand542-x kid542-v))) 'raised))
(check "parent: record type inside a body"
       (let ()
         (define-record-type lp542 (fields m))
         (define-record-type lq542 (parent lp542) (fields n))
         (let ((r (make-lq542 1 2))) (list (lp542? r) (lp542-m r) (lq542-n r))))
       '(#t 1 2))
(check "parent: an unbound parent name raises"
       (raises542 (lambda ()
                    (eval '(define-record-type orphan542 (parent no-such-record) (fields a))
                          (interaction-environment))))
       'raised)

;;; ---- (rnrs records inspection) (#846) ----
;;; record-type-field-names gives a vector of the type's own fields, without
;;; the parent's.

(define-record-type pt846 (fields x y))
(check "inspection: record-type-field-names is a vector"
       (record-type-field-names (record-rtd (make-pt846 1 2))) '#(x y))
(check "inspection: field names of a type with a parent are its own only"
       (record-type-field-names (record-rtd kid542-v)) '#(y))
(check "inspection: field names of the parent"
       (record-type-field-names (record-rtd (make-par542 1 2))) '#(x z))
(check "inspection: field names of a grandchild"
       (record-type-field-names (record-rtd (make-grand542 1 2 3 4))) '#(x))
(check "inspection: record-type-parent of a child is the parent's rtd"
       (eq? (record-type-parent (record-rtd kid542-v))
            (record-rtd (make-par542 1 2)))
       #t)
(check "inspection: record-type-parent without a parent is #f"
       (record-type-parent (record-rtd (make-pt846 1 2))) #f)
(check "inspection: record-type-parent rejects a non-rtd"
       (raises542 (lambda () (record-type-parent 42))) 'raised)
(check "inspection: field names of a type without fields"
       (let () (define-record-type e846 (fields)) (record-type-field-names (record-rtd (make-e846))))
       '#())

;;; ---- Summary ----

(newline)
(display pass) (display " passed, ")
(display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
