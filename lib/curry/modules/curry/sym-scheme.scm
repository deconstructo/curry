;;; (curry sym-scheme) — compile symbolic CAS expressions to Scheme procedures
;;;
;;; The Scheme counterpart of (curry glsl): a formula derived with the CAS
;;; (sym-var, ∂, simplify, ...) becomes ordinary Scheme code, compiled by the
;;; normal compiler, so the same formula can run on the GPU (as GLSL) and on
;;; the CPU (as a procedure) without being written twice.
;;;
;;;   (sym->scheme expr var-map)
;;;       one expression -> one Scheme expression (a datum).
;;;
;;;   (sym-bindings exprs var-map [prefix])
;;;       many expressions -> (values bindings results).  bindings is a list
;;;       of (name expr) for let*, holding every interior node that occurs
;;;       more than once (common subexpressions, computed once); results has
;;;       one Scheme expression per input, using those names.
;;;
;;;   (sym->procedure vars expr)
;;;       (lambda vars expr) compiled.  vars is a list of sym-vars.
;;;
;;;   (sym-compile datum library-name ...)
;;;       evaluate datum (code built from sym->scheme or sym-bindings) in
;;;       (scheme base), (scheme inexact) and the libraries named, with
;;;       %sign bound for the CAS's sign.
;;;
;;; var-map is an alist from a sym-var or sym-fn NAME (a symbol) to the
;;; Scheme symbol that holds its value, e.g. '((r . r) (M . mass)).  A name
;;; not in var-map raises an error, as in (curry glsl).
;;; The emitted code calls sqrt, expt, sin, ... and %sign by those names, so
;;; with sym->scheme and sym-bindings, map no variable to one of them; and
;;; sym-bindings refuses var-map symbols that start with its prefix (%c by
;;; default), the names of its temporaries.  sym->procedure renames every
;;; variable to an internal name itself (internal-names gives the alist).
;;;
;;; Numbers are emitted as inexact (flonum) literals and the arithmetic is
;;; the generic tower's.  Integer powers up to 8 become multiplications;
;;; x^(1/2) becomes (sqrt x).  Note that sqrt of a negative flonum is a
;;; complex number in Scheme, where GLSL gives NaN.
;;;
;;; Usage:
;;;   (import (curry sym-scheme))
;;;   (define r (sym-var 'r))
;;;   (sym->scheme (/ (* 2 (sym-var 'M)) r) '((r . r) (M . M)))
;;;     ; => (/ (* 2.0 M) r)
;;;   ((sym->procedure (list r) (* r r)) 3.0)   ; => 9.0

(define-library (curry sym-scheme)
  (import (scheme base) (scheme inexact) (scheme eval))
  (export sym->scheme sym-bindings sym->procedure sym-compile internal-names)
  (begin

    ;; curry's map may run in parallel above a threshold; the walks below
    ;; update hash tables from inside the mapped procedure, so they map
    ;; sequentially.
    (define (smap f l)
      (let loop ((l l) (acc '()))
        (if (null? l) (reverse acc) (loop (cdr l) (cons (f (car l)) acc)))))

    ;; Core hash-table-ref takes a default VALUE, SRFI 69's a THUNK; the
    ;; two-argument form on a key known to exist means the same in both.
    (define (href h k default)
      (if (hash-table-exists? h k) (hash-table-ref h k) default))

    ;; ---- leaves ----

    (define (scheme-number x)
      (cond ((and (number? x) (real? x)) (inexact x))
            ((number? x) (error "sym->scheme: complex and hypercomplex numbers are not supported" x))
            (else (error "sym->scheme: not a symbolic expression or real number" x))))

    (define (lookup-name name var-map what)
      (let ((e (assq name var-map)))
        (unless e
          (error (string-append "sym->scheme: no Scheme name given for " what) name))
        (unless (symbol? (cdr e))
          (error "sym->scheme: var-map values must be symbols" e))
        (cdr e)))

    (define (emit-leaf x var-map)
      (if (sym-var? x)
          (lookup-name (sym-var-name x) var-map "variable")
          (scheme-number x)))

    ;; ---- operators ----

    ;; CAS operator -> Scheme procedure of one argument.
    (define unary-functions
      '((sqrt . sqrt) (sin . sin) (cos . cos) (tan . tan) (exp . exp)
        (log . log) (abs . abs) (sinh . sinh) (cosh . cosh) (tanh . tanh)
        (asin . asin) (acos . acos) (atan . atan) (asinh . asinh)
        (acosh . acosh) (atanh . atanh)))

    (define reciprocal-functions '((cot . tan) (sec . cos) (csc . sin)))

    (define (power base n)
      (if (= n 1) base (cons '* (let loop ((k n) (acc '())) (if (= k 0) acc (loop (- k 1) (cons base acc)))))))

    ;; One node, given its children already emitted.  args are the CAS
    ;; arguments (to inspect exponents), kids the emitted children.
    (define (emit-node op args kids)
      (let ((n (length kids)))
        (cond
         ((memq op '(+ * -)) (cons op kids))
         ((eq? op 'neg) (list '- (car kids)))
         ((eq? op '/) (if (= n 1) (list '/ 1.0 (car kids)) (cons '/ kids)))
         ((eq? op 'expt)
          (let ((e (cadr args)) (base (car kids)))
            (cond
             ((and (exact-integer? e) (= e 0)) 1.0)
             ((and (exact-integer? e) (<= 1 e 8)) (power base e))
             ((and (exact-integer? e) (<= -8 e -1)) (list '/ 1.0 (power base (- e))))
             ((and (number? e) (exact? e) (= e 1/2)) (list 'sqrt base))
             ((and (number? e) (exact? e) (= e -1/2)) (list '/ 1.0 (list 'sqrt base)))
             (else (list 'expt base (cadr kids))))))
         ((eq? op 'sign)
          (unless (= n 1) (error "sym->scheme: wrong number of arguments for" op))
          (list '%sign (car kids)))
         ((assq op unary-functions)
          => (lambda (e)
               (unless (= n 1) (error "sym->scheme: wrong number of arguments for" op))
               (list (cdr e) (car kids))))
         ((assq op reciprocal-functions)
          => (lambda (e) (list '/ 1.0 (list (cdr e) (car kids)))))
         (else
          (error "sym->scheme: this CAS operation has no Scheme equivalent" op)))))

    ;; ---- tree walk ----

    ;; Returns (key . code): key is the node with no substitutions (its
    ;; structural identity, compared with equal?), code what to use for it.
    ;; on-node gets (key code x kids) for every interior node and returns
    ;; the code to use: code itself, or a temporary's name.
    (define (walk x var-map on-node)
      (define (args-of x)
        (let loop ((i (- (sym-expr-nargs x) 1)) (acc '()))
          (if (< i 0) acc (loop (- i 1) (cons (sym-expr-arg x i) acc)))))
      (cond
       ((sym-fn? x)
        (let* ((kids (smap (lambda (a) (walk a var-map on-node)) (args-of x)))
               (fname (lookup-name (sym-fn-name x) var-map "function"))
               (key (cons fname (smap car kids))))
          (cons key (on-node key (cons fname (smap cdr kids)) x kids))))
       ((sym-expr? x)
        (let* ((args (args-of x))
               (kids (smap (lambda (a) (walk a var-map on-node)) args))
               (key (emit-node (sym-expr-op x) args (smap car kids))))
          (cons key (on-node key (emit-node (sym-expr-op x) args (smap cdr kids)) x kids))))
       (else (let ((s (emit-leaf x var-map))) (cons s s)))))

    (define (sym->scheme expr var-map)
      (car (walk expr var-map (lambda (key code x kids) code))))

    ;; ---- many expressions, common subexpressions computed once ----

    (define (sym-bindings exprs var-map . opts)
      (let ((prefix (if (pair? opts) (car opts) "%c"))
            (counts (make-hash-table))
            (names (make-hash-table))
            (bindings '())
            (k 0))
        ;; A temporary must not capture a variable: refuse var-map symbols
        ;; that start with the temporaries' prefix.
        (for-each
         (lambda (e)
           (when (and (symbol? (cdr e))
                      (let ((n (symbol->string (cdr e))))
                        (and (>= (string-length n) (string-length prefix))
                             (string=? (substring n 0 (string-length prefix)) prefix))))
             (error "sym-bindings: a var-map symbol starts with the temporaries' prefix" (cdr e) prefix)))
         var-map)
        (for-each
         (lambda (e)
           (walk e var-map
                 (lambda (key code x kids)
                   (hash-table-set! counts key (+ 1 (href counts key 0)))
                   ;; An integer power repeats its base; count a non-trivial
                   ;; base once more so it becomes a temporary.
                   (when (and (sym-expr? x) (eq? (sym-expr-op x) 'expt) (pair? kids)
                              (let ((p (sym-expr-arg x 1))) (and (exact-integer? p) (<= 2 (abs p) 8)))
                              (sym-expr? (sym-expr-arg x 0)))
                     (let ((base-key (car (car kids))))
                       (hash-table-set! counts base-key (+ 1 (href counts base-key 0)))))
                   code)))
         exprs)
        (let ((results
               (smap (lambda (e)
                       (cdr (walk e var-map
                                  (lambda (key code x kids)
                                    (cond
                                     ((hash-table-exists? names key) (hash-table-ref names key))
                                     ((> (href counts key 0) 1)
                                      (let ((name (string->symbol (string-append prefix (number->string k)))))
                                        (set! k (+ k 1))
                                        (hash-table-set! names key name)
                                        (set! bindings (cons (list name code) bindings))
                                        name))
                                     (else code))))))
                     exprs)))
          (values (reverse bindings) results))))

    ;; ---- compiling ----

    (define sign-definition
      '(%sign (lambda (v) (cond ((> v 0) 1.0) ((< v 0) -1.0) (else 0.0)))))

    (define (sym-compile datum . libraries)
      (eval `(let (,sign-definition) ,datum)
            (apply environment '(scheme base) '(scheme inexact) libraries)))

    ;; Internal names %v0, %v1, ... for variables, so that a variable named
    ;; like a procedure the generated code calls (sqrt, exp, %sign) cannot
    ;; shadow it.  Returns an alist from each name to its internal symbol.
    (define (internal-names names)
      (let loop ((ns names) (k 0) (acc '()))
        (if (null? ns) (reverse acc)
            (loop (cdr ns) (+ k 1)
                  (cons (cons (car ns) (string->symbol (string-append "%v" (number->string k)))) acc)))))

    (define (sym->procedure vars expr)
      (let* ((names (smap (lambda (v)
                            (unless (sym-var? v) (error "sym->procedure: not a sym-var" v))
                            (sym-var-name v))
                          vars))
             (var-map (internal-names names)))
        (sym-compile `(lambda ,(smap cdr var-map) ,(sym->scheme expr var-map)))))))
