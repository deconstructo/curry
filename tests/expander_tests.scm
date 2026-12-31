;;; The new expander, pieces 2a and 2b (docs/thoughts/expander-design-2026-12-27.md):
;;; core forms, bodies, the renaming of locals, and syntax-rules. Registered twice in
;;; tests/CMakeLists.txt as `expander`. (Piece 5 deleted the old expander, which
;;; was the reference while both ran.)

(import (scheme case-lambda))

(define pass 0)
(define fail 0)
(define (check label result expected)
  (if (equal? result expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write result)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

;; ---- locals named like keywords -------------------------------------
(check "a local named if is a variable"
       (let ((if (lambda (a b c) (list a b c)))) (if 1 2 3)) '(1 2 3))
(check "a parameter named quote"
       ((lambda (quote) (quote 5)) (lambda (x) (* x 2))) 10)
(check "a local named lambda"
       (let ((lambda +)) (lambda 1 2)) 3)
(check "the keyword again outside the local"
       (begin (let ((if list)) (if 1 2 3)) (if #f 'no 'yes)) 'yes)

;; ---- shadowing --------------------------------------------------------
(check "inner shadows outer" ((lambda (x) ((lambda (x) x) 2)) 1) 2)
(check "let* rebinding" (let* ((x 1) (x (+ x 1)) (x (* x 10))) x) 20)
(check "named let: a variable named like the loop"
       (let loop ((loop 3)) loop) 3)
(check "letrec sees itself"
       (letrec ((ev? (lambda (n) (if (= n 0) #t (od? (- n 1)))))
                (od? (lambda (n) (if (= n 0) #f (ev? (- n 1))))))
         (ev? 10))
       #t)
(check "do: steps see the variables"
       (do ((i 0 (+ i 1)) (acc '() (cons i acc))) ((= i 3) acc)) '(2 1 0))
(check "let-values" (let-values (((a b) (values 1 2)) ((c) (values 3))) (list a b c)) '(1 2 3))
(check "let*-values sees earlier"
       (let*-values (((a) (values 1)) ((b) (values (+ a 1)))) (list a b)) '(1 2))
(check "receive" (receive (a . rest) (values 1 2 3) (list a rest)) '(1 (2 3)))

;; ---- bodies --------------------------------------------------------------
(define (body-test)
  (define a 1)
  (begin (define b (+ a 1)))
  (define (c) (* b 10))
  (c))
(check "internal defines, one spliced from begin" (body-test) 20)
(define (forward) (define (f) (g)) (define (g) 'g) (f))
(check "a use before its definition in the body" (forward) 'g)
(define (rest-only) (define (f . xs) xs) (f 1 2))
(check "a define with only a rest parameter" (rest-only) '(1 2))
(define (dv) (define-values (p q) (values 1 2)) (+ p q))
(check "define-values in a body" (dv) 3)

;; ---- derived forms passed through --------------------------------------
(check "cond =>" (cond ((assv 2 '((1 . a) (2 . b))) => cdr) (else 'no)) 'b)
(check "case =>" (case 5 ((1) 'one) (else => (lambda (x) (* x 2)))) 10)
;; Hygiene: a local else is a variable, not the keyword.
(let ()
  (check "an else bound locally is a variable"
         (let ((else #f)) (cond (else 'taken) (#t 'not-taken))) 'not-taken))
(check "guard binds its variable"
       (guard (e ((symbol? e) (list 'caught e))) (raise 'boom)) '(caught boom))
(define p (make-parameter 1))
(check "parameterize" (parameterize ((p 2)) (p)) 2)
(check "case-lambda" (let ((f (case-lambda ((x) 'one) ((x y) 'two)))) (f 1 2)) 'two)
(check "quasiquote" (let ((x 1) (l '(2 3))) `(a ,x ,@l (b ,(+ x 1)))) '(a 1 2 3 (b 2)))
(check "nested quasiquote" (let ((x 1)) `(a `(b ,(c ,x)))) '(a `(b ,(c 1))))
(check "quoted data keeps its names" (let ((x 1)) '(x y)) '(x y))
(check "defined? of a local" (let ((zz 1)) (defined? zz)) #t)
(check "set! of a local" (let ((x 1)) (set! x 2) x) 2)

;; ---- macros of the old expander, with renamed locals --------------------
(define (sr-param x)
  (define-syntax add-x (syntax-rules () ((_ y) (+ x y))))
  (add-x 10))
(check "a local macro names the enclosing parameter (#361)" (sr-param 1) 11)
(define-syntax my-let1 (syntax-rules () ((_ v e body) (let ((v e)) body))))
(check "a macro binds a use-site name"
       ((lambda (c) (my-let1 c 5 (+ c 1))) 100) 6)
(define-syntax quote-it (syntax-rules () ((_ x) 'x)))
(check "a macro quotes its operand" (let ((k 1)) (list k (quote-it k2))) '(1 k2))
(define (ls-param m) (let-syntax ((m (syntax-rules () ((_) 'local)))) (m)))
(check "let-syntax shadows a parameter" (ls-param 1) 'local)

;; ---- what the program sees of a local's name ------------------------------
(define (two-params alpha beta) (+ alpha beta))
(check "procedure-arglist gives the source names" (procedure-arglist two-params) '(alpha beta))
(check "an error names the variable as written"
       (guard (e (#t (list (error-object-message e) (error-object-irritants e))))
         (let ((x 1)) (no-such-procedure-here x)))
       (guard (e (#t (list (error-object-message e) (error-object-irritants e)))) (no-such-procedure-here 1)))

;; ---- shapes that must end -------------------------------------------------
(define circ (list 1 2))
(set-cdr! (cdr circ) circ)
(check "a circular form raises"
       (guard (e (#t 'raised)) (eval (cons 'list circ) (interaction-environment))) 'raised)
(check "a quoted circular list is data"
       (car (eval (list 'quote circ) (interaction-environment))) 1)
(define (nest n f x) (if (= n 0) x (nest (- n 1) f (f x))))
(check "lambdas nested 3000 deep"
       (procedure? (eval (nest 3000 (lambda (b) (list 'lambda '() b)) 1)
                         (interaction-environment)))
       #t)

;; ---- the first review's findings (piece 2a) -----------------------------
(check "an included circular form raises"
       (guard (e (#t 'raised))
         (eval '(define (inc-circ) (include "include_data/circular.scm")) (interaction-environment))
         'no-error)
       'raised)
(define (long-let* n)
  (let loop ((i 1) (bs '((x 0))))
    (if (= i n) `(let* ,(reverse bs) x) (loop (+ i 1) (cons '(x (+ x 1)) bs)))))
(check "let* with 1000 bindings of one name" (eval (long-let* 1000) (interaction-environment)) 999)
(define (rec6) (define-record-type pt (fields px py)) (pt-py (make-pt 1 2)))
(check "an R6RS record type in a body" (rec6) 2)
(check "do with an include in its test"
       (do ((i 0 (+ i 1))) ((> i (begin (include "include_data/expr.scm"))) i)) 13)
(define circ2 (list 'c 'd))
(set-cdr! (cdr circ2) circ2)
(check "quasiquote around a circular constant (in a vector: eval refuses a circular list)"
       (let ((t (eval (list 'quasiquote (list 'a (list 'unquote 1) (vector circ2))) (interaction-environment))))
         (list (car t) (cadr t) (car (vector-ref (caddr t) 0))))
       '(a 1 c))
(check "nested quasiquote, unquote at the inner level"
       (let ((y 5)) `(a `(b ,(c ,y) ,z))) '(a `(b ,(c 5) ,z)))

;; ---- operands a macro quotes or takes as data (the gap of 2a) -------------
;; 2a renamed the enclosing locals in an old-expander macro's operands, so a
;; quote or a datum the macro made of one held the renamed symbol. 2b runs
;; syntax-rules itself, and an operand under a quote is data.
(define-syntax field-of (syntax-rules () ((_ n) (cons 'n n))))
(define-syntax pass-through (syntax-rules () ((_ e) e)))
(check "a macro quotes a local operand" (let ((age 3)) (eq? (car (field-of age)) 'age)) #t)
(check "a case datum in an operand" (let ((a 1)) (pass-through (case 'a ((a) 'yes) (else 'no)))) 'yes)
(check "a quasiquote template in an operand" (let ((a 1)) (eq? (car (pass-through `(a ,a))) 'a)) #t)

;; ---- syntax-rules in the new expander (piece 2b) ---------------------------
(define-syntax my-or
  (syntax-rules () ((_) #f) ((_ e) e) ((_ e r ...) (let ((t e)) (if t t (my-or r ...))))))
(check "a binder the template introduces does not capture" (let ((t 5)) (my-or #f t)) 5)
(define-syntax swap!
  (syntax-rules () ((_ a b) (let ((tmp a)) (set! a b) (set! b tmp)))))
(check "swap! of a variable named tmp" (let ((tmp 1) (y 2)) (swap! tmp y) (list tmp y)) '(2 1))
(define-syntax nest (syntax-rules () ((_ (a b ...) ...) '((a b ...) ...))))
(check "nested ellipses" (nest (1 10 20) (2 30)) '((1 10 20) (2 30)))
(define-syntax last-first (syntax-rules () ((_ a ... z) '(z a ...))))
(check "a pattern element after the ellipsis" (last-first 1 2 3 4) '(4 1 2 3))
(define-syntax dotted (syntax-rules () ((_ a . r) '(a r))))
(check "a dotted pattern" (dotted 1 2 3) '(1 (2 3)))
(define-syntax ell-dot (syntax-rules () ((_ a ... . r) '((a ...) r))))
(check "an ellipsis then a dotted tail" (ell-dot 1 2 . 3) '((1 2) 3))
(define-syntax vec-pat (syntax-rules () ((_ #(a ...)) (list a ...))))
(check "a vector pattern" (vec-pat #(1 2 3)) '(1 2 3))
(define-syntax escaped (syntax-rules () ((_ a) '(a (... ...)))))
(check "an escaped ellipsis" (escaped 1) '(1 ...))
(define-syntax own-ellipsis (syntax-rules ::: () ((_ a :::) '(a ::: ...))))
(check "a custom ellipsis" (own-ellipsis 1 2) '(1 2 ...))
(define-syntax pairs-with (syntax-rules () ((_ k (v ...)) '((k v) ...))))
(check "a depth-0 variable under an ellipsis repeats" (pairs-with x (1 2)) '((x 1) (x 2)))
(define-syntax under (syntax-rules (_) ((_ _) 'literal) ((_ x) 'other)))
(check "_ listed as a literal" (list (under _) (under 3)) '(literal other))
(define-syntax my-if (syntax-rules (then else)
  ((_ c then t else e) (if c t e))))
(check "literals" (my-if #f then 1 else 2) 2)
(define (body-macros)
  (define-syntax def5 (syntax-rules () ((_ n) (define n 5))))
  (def5 q)
  (+ q 1))
(check "a macro in a body defines a use-site name" (body-macros) 6)
(define-syntax def-top (syntax-rules () ((_ n) (define n 7))))
(def-top top-seven)
(check "a macro at the top level defines a use-site name" top-seven 7)
(define (later-macro) (define (f) (twice 3)) (define-syntax twice (syntax-rules () ((_ e) (* 2 e)))) (f))
(check "a body macro used before its definition in the text" (later-macro) 6)
(define-syntax gen-macro
  (syntax-rules () ((_ name val) (define-syntax name (syntax-rules () ((_) val))))))
(gen-macro answer 42)
(check "a macro that defines a macro" (answer) 42)
(check "letrec-syntax with a recursive macro"
       (letrec-syntax ((cnt (syntax-rules () ((_) 0) ((_ x . r) (+ 1 (cnt . r)))))) (cnt a b c)) 3)
(define (ends-with? s tail)
  (and (>= (string-length s) (string-length tail))
       (string=? (substring s (- (string-length s) (string-length tail)) (string-length s)) tail)))
(check "no rule matches"
       (guard (e (#t (ends-with? (error-object-message e) "syntax-rules: no matching pattern for my-if")))
         (eval '(my-if 1 2) (interaction-environment)))
       #t)
(define-syntax forever (syntax-rules () ((_) (forever))))
(check "a macro that expands to itself raises"
       (guard (e (#t 'raised)) (eval '(forever) (interaction-environment)) 'ended) 'raised)

;; ---- review of 2b: a top-level macro the compiler has replaced ------------
(define-syntax pt7? (syntax-rules () ((_ x) 'macro)))
(define-record-type pt7 (mk-pt7) pt7?)
(check "a record type replaces a top-level macro" (pt7? (mk-pt7)) #t)
(define-syntax baz7 (syntax-rules () ((_ x) 'macro)))
(define-values (baz7) (values (lambda (x) 'proc)))
(check "define-values replaces a top-level macro" (baz7 1) 'proc)
(define-syntax ev7 (syntax-rules () ((_ x) 'macro)))
(eval '(define (ev7 x) 'proc) (interaction-environment))
(check "a define by eval replaces a top-level macro" (eval '(ev7 1) (interaction-environment)) 'proc)

;; ---- security review of 2b: costs that must stay linear ------------------------
(define-syntax splice-self (syntax-rules () ((_) (begin (splice-self)))))
(check "a body macro that splices itself raises"
       (guard (e (#t 'raised)) (eval '(define (f-splice) (splice-self)) (interaction-environment)) 'ended)
       'raised)
(define-syntax rv8 (syntax-rules () ((_ () acc) 'acc) ((_ (x . r) acc) (rv8 r (x . acc)))))
(check "a macro that walks a list one element a step"
       (length (eval `(rv8 ,(make-list 5000 'a) ()) (interaction-environment))) 5000)

;; ---- re-review of 2b ------------------------------------------------------
(define-syntax cnt9 (syntax-rules () ((_) 0) ((_ x . r) (+ 1 (cnt9 . r)))))

;; ---- 2c: syntax-case --------------------------------------------------------
(define-syntax sc-or2
  (lambda (stx)
    (syntax-case stx ()
      ((_ a b) #'(let ((t a)) (if t t b))))))
(check "syntax-case: a template's binder is hygienic" (let ((t 5)) (sc-or2 #f t)) 5)
(define-syntax sc-fender
  (lambda (stx)
    (syntax-case stx ()
      ((_ n) (number? (syntax->datum #'n)) #''number)
      ((_ n) #''other))))
(check "syntax-case: a fender" (list (sc-fender 1) (sc-fender x)) '(number other))
(define-syntax sc-lit
  (lambda (stx)
    (syntax-case stx (=>)
      ((_ a => b) #'(b a))
      ((_ a) #'a))))
(check "syntax-case: a literal" (list (sc-lit 4 => -) (sc-lit 4)) '(-4 4))
(define-syntax sc-ell
  (lambda (stx)
    (syntax-case stx ()
      ((_ (k v) ...) #'(list (cons 'k v) ...)))))
(check "syntax-case: an ellipsis" (sc-ell (a 1) (b 2)) '((a . 1) (b . 2)))
(define-syntax sc-nested
  (lambda (stx)
    (syntax-case stx ()
      ((_ x y)
       (syntax-case #'y ()
         ((a b) #'(list x a b)))))))
(check "syntax-case: an outer pattern variable in an inner template" (sc-nested 1 (2 3)) '(1 2 3))
(define-syntax sc-ws
  (lambda (stx)
    (syntax-case stx ()
      ((_ a b)
       (with-syntax ((sum #'(+ a b)) ((x ...) #'(a b)))
         #'(list sum x ...))))))
(check "with-syntax" (sc-ws 1 2) '(3 1 2))
(define-syntax sc-qs
  (lambda (stx)
    (syntax-case stx ()
      ((_ a ...)
       #`(list #,(length #'(a ...)) a ... #,@(map (lambda (x) #`(- #,x)) #'(a ...)))))))
(check "quasisyntax with unsyntax and unsyntax-splicing" (sc-qs 1 2) '(2 1 2 -1 -2))
(define-syntax sc-gen
  (lambda (stx)
    (syntax-case stx ()
      ((_ v ...)
       (with-syntax (((t ...) (generate-temporaries #'(v ...))))
         #'(let ((t v) ...) (list t ...)))))))
(check "generate-temporaries" (sc-gen 1 2 3) '(1 2 3))
(define-syntax sc-unhyg
  (lambda (stx)
    (syntax-case stx ()
      ((k e) (with-syntax ((it (datum->syntax #'k 'it))) #'(let ((it e)) it))))))
(check "datum->syntax: a name the caller sees" (sc-unhyg 7) 7)
(define-syntax sc-ids
  (lambda (stx)
    (syntax-case stx ()
      ((_ a b) #`(list #,(free-identifier=? #'a #'b) #,(bound-identifier=? #'a #'b))))))
(check "free- and bound-identifier=?" (list (sc-ids car car) (sc-ids car cdr)) '((#t #t) (#f #f)))
(define-syntax sc-cdr (lambda (x) (list 'quote (cdr x))))
(check "a transformer that takes its input apart with cdr" (sc-cdr 1 2) '(1 2))
(define (sc-local)
  (define y 'local)
  (define-syntax get-y (lambda (stx) #'y))
  (get-y))
(check "syntax-case at run time" (syntax-case '(1 (2 3)) () ((a (b c)) (syntax->datum #'(c b a)))) '(3 2 1))
(check "syntax-case: no matching clause is caught"
       (guard (e (#t 'raised)) (syntax-case 5 () ((a b) 1))) 'raised)

(define sc-circ (list 1 2))
(set-cdr! (cdr sc-circ) sc-circ)
(check "syntax->datum of a circular list returns it" (eq? (syntax->datum sc-circ) sc-circ) #t)
(let ()
  (check "syntax-case: a circular list before a syntax object is refused"
         (guard (e (#t 'raised)) (syntax-case (list sc-circ #'a) () ((x y) #'(x y)))) 'raised)
  ;; datum->syntax and syntax->datum give copies: a list user code holds
  ;; cannot be made into a cycle through a syntax object (the old expander
  ;; loops for ever on the first)
  (check "datum->syntax copies its list"
         (let* ((d (list 1 2)) (s (datum->syntax #'z d)))
           (set-cdr! (cdr d) s)
           (syntax-case s () ((a ...) (length (syntax->datum #'(a ...))))))
         2)
  (check "syntax->datum gives a copy"
         (let* ((s (datum->syntax #'z (list 1 2))) (d (syntax->datum s)))
           (set-cdr! (cdr d) s)
           (syntax->datum s))
         '(1 2))
  (check "syntax->datum keeps shared structure shared"
         (let* ((t (list 1)) (d (syntax->datum (datum->syntax #'z (list t t))))) (eq? (car d) (cadr d)))
         #t))
(check "generate-temporaries of a circular list raises"
       (guard (e (#t 'raised)) (generate-temporaries sc-circ)) 'raised)

;; A procedural macro made by a syntax-case template, in a body or a
;; let-syntax, is a macro of the expander that made it.
(define sc-vv 7)
(define-syntax sc-mk-get
  (lambda (x) (syntax-case x () ((_) #'(let () (define-syntax get (lambda (y) #'sc-vv)) (get))))))
(check "a template defines a procedural macro in a body" (sc-mk-get) 7)
(define-syntax sc-mk-let-get
  (lambda (x) (syntax-case x () ((_ e) #'(let ((v e)) (let-syntax ((get (lambda (y) (syntax-case y () ((_) #'(+ v 0)))))) (get)))))))
(let ()
  (check "a template defines a procedural macro in a let-syntax" (sc-mk-let-get 5) 5))
;; shared and circular data at run time take time in proportion to their size
(define (sc-dag n) (if (= n 0) '(x) (let ((s (sc-dag (- n 1)))) (list s s))))
(check "syntax-case on shared structure" (syntax-case (sc-dag 40) () (a (begin #'a 'built))) 'built)
(define sc-circ2 (list 1 2))
(set-cdr! (cdr sc-circ2) sc-circ2)
(check "syntax-case on a circular list with no syntax in it" (syntax-case (vector sc-circ2) () (#(a) (car #'a))) 1)
(check "syntax->datum on shared structure"
       (pair? (syntax->datum (datum->syntax #'here (sc-dag 40)))) #t)
(let ()
  (check "syntax->datum on shared structure with identifiers"
         (let ((r (syntax->datum (let loop ((n 40)) (if (= n 0) (list #'foo) (let ((s (loop (- n 1)))) (list s s)))))))
           (eq? (car r) (cadr r)))
         #t))
(define sc-k (list 1))
(set-car! sc-k sc-k)
(check "a cycle through a car keeps its shape"
       (syntax-case (vector sc-k) () (#(a) (let ((l #'a)) (eq? l (car l))))) #t)

;; What the old expander gets wrong: a use-site binder does not capture a
;; name the template introduces (as Racket and Chez); a literal bound
;; locally at the use is not the literal; a free name in a vector template
;; is not renamed; x ... ... flattens; #863; a variable used under its own
;; ellipsis inside a repeated part goes with that ellipsis (R7RS 4.3.2).
(define outer-x 'outer)
(define-syntax bind-it (syntax-rules () ((_ id) (let ((id 'inner)) outer-x))))
(define-syntax lit-else (syntax-rules (else) ((_ else) 'literal) ((_ x) 'other)))
(define-syntax vec-tmpl (syntax-rules () ((_ a ...) #(a ... end))))
(define-syntax flat (syntax-rules () ((_ (a ...) ...) '(a ... ...))))
(define-syntax all-get (syntax-rules () ((_ (name ...) (val ...)) '((name val ...) ...))))
(define-syntax inner-own (syntax-rules () ((_ (a ...) (b ...)) '((a b ...) ...))))
(define-syntax nested-quote (syntax-rules () ((_) (let-syntax ((m (syntax-rules () ((_ k) 'k)))) (m k)))))
(define-syntax sc-swap!
  (lambda (stx)
    (syntax-case stx ()
      ((_ a b) #'(let ((tmp a)) (set! a b) (set! b tmp))))))
(define-syntax sc-raw (lambda (stx) (syntax-case stx () ((_ a) (list 'list ''raw #'a)))))
(define-syntax sc-mk-f
  (lambda (stx)
    (syntax-case stx ()
      ((_ v) #`(let ((f (lambda () v))) #,(if #t #'(f) #'0))))))
(let ()
  (check "a use-site binder does not capture a template name" (bind-it outer-x) 'outer)
  (check "syntax-case: swap! with a variable named tmp"
         (let ((tmp 1) (y 2)) (sc-swap! tmp y) (list tmp y)) '(2 1))
  (check "a symbol a transformer made means what it means where the macro is (2c, A)"
         (let ((list vector)) (sc-raw 1)) '(raw 1))
  (check "a binder from one template, its reference from another" (sc-mk-f 9) 9)
  (check "a body macro's template names the body's variable" (sc-local) 'local)
  (check "a literal bound at the use is not the literal" (let ((else 1)) (lit-else else)) 'other)
  (check "a vector template" (vec-tmpl 1 2) #(1 2 end))
  (check "x ... ... flattens" (flat (1 2) (3)) '(1 2 3))
  (check "a quoted name in a nested template (#863)" (nested-quote) 'k)
  ;; the old expander's C stack runs out at this depth
  (check "a macro walking its operands in expression position"
         (eval `(cnt9 ,@(make-list 3000 'a)) (interaction-environment)) 3000)
  (check "a variable goes with its own, inner ellipsis" (all-get (a b) (1 2)) '((a 1 2) (b 1 2)))
  (check "a variable under more ellipses than in its pattern raises"
         (guard (e (#t 'raised))
           (eval '(let-syntax ((t10 (syntax-rules () ((_ a (b ...)) '((a b ...) ...))))) (t10 1 (2 3)))
                 (interaction-environment)))
         'raised)
  (check "x ... ... with x at depth 1 raises"
         (guard (e (#t 'raised))
           (eval '(let-syntax ((a1 (syntax-rules () ((_ x ...) '(x ... ...))))) (a1 1 2))
                 (interaction-environment)))
         'raised)
  (check "inner ellipsis, lengths differ" (inner-own (1 2) (x y z)) '((1 x y z) (2 x y z))))
;;; Libraries (2d): a library's macros, syntax-rules and procedural, are
;;; the library environment's; an import brings them as it brings values.
(define-library (expander-test lib)
  (import (scheme base))
  (export lib-swap! lib-or lib-twice lib-pair)
  (begin
    (define-syntax lib-helper (syntax-rules () ((_ x) (list 'helped x))))   ; not exported
    (define-syntax lib-twice (syntax-rules () ((_ e) (lib-helper (list e e)))))
    (define-syntax lib-swap!
      (syntax-rules () ((_ a b) (let ((tmp a)) (set! a b) (set! b tmp)))))
    (define-syntax lib-or
      (syntax-rules ()
        ((_) #f) ((_ e) e) ((_ e r ...) (let ((t e)) (if t t (lib-or r ...))))))
    (define-syntax lib-pair
      (lambda (x) (syntax-case x () ((_ a b) #'(cons a b)))))))
(import (expander-test lib))
(import (prefix (expander-test lib) pre:))
(define-syntax rest-only
  (syntax-rules () ((_ (s ...)) (lambda (s ... . rest) rest))))

(let ((tmp 1) (z 2))
  (lib-swap! tmp z)
  (check "an imported macro's binder does not capture the user's tmp" (list tmp z) '(2 1)))
(let ((t 5))
  (check "an imported macro's t is not the user's t" (lib-or #f t) 5))
(check "an import with a prefix brings the macro" (pre:lib-or #f 7) 7)
(check "(s ... . rest) with no s is rest" ((rest-only ()) 1 2) '(1 2))
(let ()
  (check "an imported macro's if is the core if" (let ((if list)) (lib-or #f 9)) 9)
  (check "an imported macro reaches its library's unexported macro" (lib-twice 3) '(helped (3 3)))
  (check "an imported procedural macro" (lib-pair 1 2) '(1 . 2)))
;;; Expander fixes after 2e-1: #992, #993, linear binding lists.
(define (raises? thunk) (guard (e (#t #t)) (thunk) #f))
(define (ev form) (eval form (interaction-environment)))
(let ()
  (check "a transformer returning its input is an error, not a hang (#992)"
         (raises? (lambda () (ev '(let () (define-syntax w (lambda (x) x)) (w))))) #t)
  (check "a procedural macro that never ends is an error (#992)"
         (raises? (lambda () (ev '(let () (define-syntax w2 (lambda (x) (list (car x)))) (w2))))) #t)
  (check "a syntax-rules chain of 30000 steps still expands"
         (ev `(let () (define-syntax cnt (syntax-rules () ((_ () k) 'k) ((_ (x . r) k) (cnt r k))))
                (cnt ,(make-list 30000 'a) done)))
         'done))
(define-syntax once-same (let ((n 0)) (lambda (x) (set! n (+ n 1)) (if (= n 1) x 42))))
(check "a transformer may return its input once" (once-same) 42)
(define-syntax same-twice (let ((k 0)) (lambda (x) (set! k (+ k 1)) (if (<= k 4) x 42))))
(check "a use that stopped with the #992 error does not count against the next"
       (begin (if #f (same-twice) 'skipped) (same-twice)) 42)
(define (formals n extra)
  (let loop ((i (- n 1)) (acc extra))
    (if (< i 0) acc (loop (- i 1) (cons (string->symbol (string-append "a" (number->string i))) acc)))))
(check "a parameter repeated after 40 others is still an error"
       (raises? (lambda () (ev `(lambda ,(formals 40 '(a5)) 1)))) #t)
(check "40 distinct parameters"
       (apply (ev `(lambda ,(formals 40 '()) a39)) (make-list 40 7)) 7)

;;; Derived forms as core forms (2e-1): the new expander rewrites cond, case,
;;; let, let*, do, when, unless, receive, let-values, let*-values, delay,
;;; delay-force, parameterize and guard into core forms (src/expand/derived.c).
;;; Every check holds under both expanders.
(check "cond: test only" (cond (#f) ((+ 1 2)) (else 'no)) 3)
(check "cond: no clause matches" (if (eq? (cond (#f 1)) (if #f #f)) 'void 'other) 'void)
(check "cond: else ends it" (cond (#f 1) (else 2) (#t 3)) 2)
(check "cond: => sees no temporary" (let ((t 5)) (cond ((assv 1 '((1 . 2))) => (lambda (p) (+ t (cdr p)))))) 7)
(check "cond: SRFI 61" (cond ((values 1 2) (lambda (a b) (> b a)) => (lambda (a b) (list a b))) (else 'no)) '(1 2))
(check "cond: SRFI 61, guard false" (cond ((values 2 1) (lambda (a b) (> b a)) => list) (else 'no)) 'no)
(check "cond: a body of several" (let ((x 0)) (cond (#t (set! x 1) (+ x 1)))) 2)
(check "case: the key once" (let ((n 0)) (case (begin (set! n (+ n 1)) 2) ((1) 'a) ((2) 'b)) n) 1)
(check "case: no clause" (if (eq? (case 9 ((1) 'a)) (if #f #f)) 'void 'other) 'void)
(check "case: chars and symbols" (list (case #\a ((#\a) 'ch)) (case 'x ((y) 1) ((x z) 2))) '(ch 2))
(check "case: => in a clause" (case 3 ((3) => (lambda (k) (* k k))) (else 'no)) 9)
(check "case: a local named memv" (let ((memv (lambda a #f)) (%memv (lambda a #f))) (case 1 ((1) 'one) (else 'other))) 'one)
(check "case: a local named key" (let ((key 7)) (case 1 ((1) key))) 7)
(check "let: parallel" (let ((x 1)) (let ((x 2) (y x)) (list x y))) '(2 1))
(check "let: no bindings, a body with definitions" (let () (define a 1) (define (b) (+ a 1)) (b)) 2)
(check "let: a closure keeps an assigned variable"
       (let ((f (let ((n 0)) (lambda () (set! n (+ n 1)) n)))) (f) (f)) 2)
(check "let: closures see separate variables"
       (let ((fs (map (lambda (i) (let ((j i)) (lambda () j))) '(1 2 3)))) (map (lambda (f) (f)) fs)) '(1 2 3))
(check "let*: empty" (let* () 5) 5)
(check "let*: each sees the ones before" (let* ((a 1) (b (+ a 1)) (c (* b 3))) (list a b c)) '(1 2 6))
(check "do: no step, no result" (if (eq? (do ((i 0 (+ i 1)) (k 'k)) ((= i 2))) (if #f #f)) 'void 'other) 'void)
(check "do: commands run" (let ((v (make-vector 3 0))) (do ((i 0 (+ i 1))) ((= i 3) v) (vector-set! v i (* i i)))) #(0 1 4))
(check "do: a variable named do-loop" (do ((do-loop 0 (+ do-loop 1))) ((= do-loop 3) do-loop)) 3)
(check "do: each iteration has its own variable"
       (let ((fs '())) (do ((i 0 (+ i 1))) ((= i 3)) (set! fs (cons (lambda () i) fs))) (map (lambda (f) (f)) fs)) '(2 1 0))
(check "do: long loop in a body" (let () (do ((i 0 (+ i 1))) ((= i 300000) i))) 300000)
(check "when: the last value" (when #t 1 2) 2)
(check "unless: the last value" (unless #f 1 2) 2)
(check "when: false is void" (if (eq? (when #f 1) (if #f #f)) 'void 'other) 'void)
(check "receive" (receive (a . rest) (values 1 2 3) (list a rest)) '(1 (2 3)))
(check "let-values: parallel" (let ((a 1)) (let-values (((a) (values 2)) ((b) (values a))) (list a b))) '(2 1))
(check "let-values: rest formals" (let-values (((a . r) (values 1 2 3)) (all (values 4 5))) (list a r all)) '(1 (2 3) (4 5)))
(check "let*-values: sequential" (let*-values (((a b) (values 1 2)) ((c) (values (+ a b)))) c) 3)
(check "let-values: empty" (let-values () 4) 4)
(check "delay" (let* ((n 0) (p (delay (begin (set! n (+ n 1)) n)))) (force p) (force p)) 1)
(check "delay-force" (force (delay-force (delay 'x))) 'x)
(check "make-promise and delay" (promise? (delay 1)) #t)
(define p2 (make-parameter 10 (lambda (x) (* x 2))))
(check "parameterize: the converter" (parameterize ((p2 3)) (p2)) 6)
(check "parameterize: restored" (begin (parameterize ((p2 3)) 'x) (p2)) 20)
(check "parameterize: empty" (parameterize () 'empty) 'empty)
(check "parameterize: restored after an escape"
       (begin (call/cc (lambda (k) (parameterize ((p2 4)) (k 'out)))) (p2)) 20)
(check "guard: =>" (guard (e ((assq 'a e) => cdr) (else 'no)) (raise '((a . 42)))) 42)
(check "guard: test only" (guard (e ((memq e '(x y)))) (raise 'y)) '(y))
(check "guard: no clause, raised again"
       (guard (outer (#t (list 'outer outer))) (guard (inner ((number? inner) 'num)) (raise 'sym))) '(outer sym))
(check "guard: else with no body" (if (eq? (guard (e (else)) (raise 1)) (if #f #f)) 'void 'other) 'void)
(check "guard: no raise" (guard (e (#t 'no)) 'body) 'body)
(check "guard: raise-continuable passes through to the outer handler"
       (with-exception-handler (lambda (c) 10)
         (lambda () (guard (e ((string? e) 's)) (+ 1 (raise-continuable 'c))))) 11)
(check "guard: dynamic-wind after runs before the clause"
       (let ((log '()))
         (guard (e (#t (set! log (cons 'clause log))))
           (dynamic-wind (lambda () #f) (lambda () (raise 'x)) (lambda () (set! log (cons 'after log)))))
         (reverse log)) '(after clause))
(check "guard: locals named like its temporaries"
       (let ((guard-k 1) (guard-sel 2) (guard-exn 3)) (guard (e (#t (+ guard-k guard-sel guard-exn))) (raise 0))) 6)
(check "a literal lambda call with a duplicate parameter is still an error (#752)"
       (guard (e (#t 'error)) (eval '((lambda (x x) x) 1 2) (interaction-environment))) 'error)
;; A literal lambda call with definitions in its body, in a frame with 250
;; variables: spliced only when its definitions fit too (code review of 2e-1).
(define (sym prefix i) (string->symbol (string-append prefix (number->string i))))
(define (upto n f) (let loop ((i (- n 1)) (acc '())) (if (< i 0) acc (loop (- i 1) (cons (f i) acc)))))
(check "a lambda call with definitions in a nearly full frame"
       ((eval `(lambda ()
                 (let* ,(upto 250 (lambda (i) (list (sym "p" i) i)))
                   ((lambda (a) ,@(upto 20 (lambda (i) (list 'define (sym "d" i) i))) (+ a d19 p0)) 1)))
              (interaction-environment)))
       20)
(define (compile-error? form) (guard (e (#t 'error)) (eval form (interaction-environment)) 'no-error))
(check "guard: an SRFI 61 clause (#994)"
       (guard (e ((values e 1) (lambda (a b) #t) => (lambda (a b) (list a b)))) (raise 'x)) '(x 1))
(check "guard: an SRFI 61 clause whose predicate refuses"
       (guard (e ((values e 1) (lambda (a b) #f) => list) (else 'else)) (raise 'x)) 'else)
(check "guard: a body (pred => recv) next to other clauses"
       (guard (e ((string? e) 's) ((values e 2) (lambda (a b) (symbol? a)) => (lambda (a b) (cons a b)))) (raise 'y))
       '(y . 2))
(check "let: a variable bound twice is an error (#995)" (compile-error? '(let ((a 1) (a 2)) a)) 'error)
(check "let*: a variable bound twice is not" (let* ((a 1) (a (+ a 1))) a) 2)
(check "do: a variable bound twice is an error" (compile-error? '(do ((i 0 (+ i 1)) (i 0)) ((= i 2) i))) 'error)
(check "delay with no expression is an error (#996)" (compile-error? '(delay)) 'error)
(check "delay-force with no expression is an error (#996)" (compile-error? '(delay-force)) 'error)
;; An R6RS record type defines names its form does not spell, and a hidden
;; descriptor: counted too (re-review of 2e-1).
(for-each
  (lambda (n)
    (check (list "an R6RS record type in a lambda call, frame of" n)
           ((eval `(lambda ()
                     ,@(upto n (lambda (i) (list 'define (sym "v" i) i)))
                     ((lambda () (define-record-type p (fields a)) (p-a (make-p v1)))))
                  (interaction-environment)))
           1))
  '(249 250 251 252 253))
;; A name defined twice takes two slots: counted twice (re-review of 2e-1).
(for-each
  (lambda (n)
    (check (list "define-values twice in a lambda call, frame of" n)
           ((eval `(lambda ()
                     ,@(upto n (lambda (i) (list 'define (sym "v" i) i)))
                     ((lambda () (define-values (a b) (values 2 3)) (define-values (a b) (values 4 5)) (list a b))))
                  (interaction-environment)))
           '(4 5)))
  '(252 253 254))
;; let-syntax's body definitions, and an inlined known lambda's, land in
;; the enclosing frame: counted (re-review of 2e-1).
(define (in-frame n body)
  ((eval `(lambda () ,@(upto n (lambda (i) (list 'define (sym "v" i) i))) ,@body)
         (interaction-environment))))
(check "let-syntax with definitions in a lambda call, frame of 254"
       (in-frame 254 '(((lambda () (let-syntax () (define a 1) (define b 2) (define c 3) (list a b c))))))
       '(1 2 3))
(check "let-syntax with definitions in a let, frame of 254"
       (in-frame 254 '((let () (let-syntax () (define a 1) (define b 2) (define c 3) (list a b c)))))
       '(1 2 3))
(check "let-syntax with definitions inside an expression of a lambda call, frame of 253"
       (in-frame 253 '(((lambda () (list (let-syntax () (define a 1) (define b 2) (define c 3) (define d 4) (+ a b c d)))))))
       '(10))
(check "a parameter named quote before a let-syntax, frame of 253"
       (in-frame 253 '(((lambda (quote) (list quote (let-syntax () (define a 1) (define b 2) (define c 3) (define d 4) (+ a b c d)))) 5)))
       '(5 10))
(check "let-syntax in a quasiquoted vector, frame of 253"
       (in-frame 253 '(((lambda () `#(,(let-syntax () (define a 1) (define b 2) (define c 3) (define d 4) (+ a b c d)))))))
       '#(10))
(check "a quoted circular define-record-type in a let body compiles"
       (eval '(let ((x 1)) (car '(define-record-type p (fields . #0=(a . #0#))))) (interaction-environment))
       'define-record-type)
;; Re-review of 72a2a394: an Akkadian record type, a vector in a list's
;; improper tail, argument slots pending under a let-syntax, a body's own
;; letrec-syntax macro defining names.
(check "an Akkadian define-record-type in a lambda call, frame of 252"
       (in-frame 252 '(((lambda () (šakānum-ṣimtim pt (fields)) (šakānum-ṣimtim qt (fields)) (pt? (make-pt))))))
       #t)
(check "let-syntax in a vector in an improper tail, frame of 252"
       (in-frame 252 '(((lambda () `(1 . #(,(let-syntax () (define x 1) (define y 2) (define z 3) (+ x y z))))))))
       '(1 . #(6)))
(check "let-syntax under pending arguments, frame of 244"
       (in-frame 244 '(((lambda () (list 0 1 2 3 4 5 6 7 8 9 (let-syntax () (define x 1) x))))))
       '(0 1 2 3 4 5 6 7 8 9 1))
(check "a body's letrec-syntax macro defining names, frame of 254"
       (in-frame 254 '(((lambda () (letrec-syntax ((m (syntax-rules () ((_ x) (define x 1))))) (m a) (m b) (m c) (list a b c))))))
       '(1 1 1))
;; A let-syntax whose definitions do not fit in the frame gets one of its
;; own (compile_let_syntax): they are local to it.
(define ls-defs '((define a 1) (define b 2) (define c 3) (define d 4) (define e 5)
                  (define f 6) (define g 7) (define h 8) (define i 9) (define j 10)))
(check "let-syntax in a frame of its own: its macro, its definitions"
       (in-frame 250 `((let-syntax ((tw (syntax-rules () ((_ x) (* 2 x))))) ,@ls-defs (tw (+ a j)))))
       22)
(check "let-syntax in a frame of its own: set! of an enclosing local"
       (in-frame 250 `((define x 0) (list (let-syntax () ,@ls-defs (set! x (+ x a j)) x) x)))
       '(11 11))
(check "let-syntax in a frame of its own: a tail call in a loop"
       (in-frame 250 `((define (loop k) (if (= k 0) 'done (let-syntax () ,@ls-defs (loop (- k 1))))) (loop 100000)))
       'done)
(check "let-syntax in a frame of its own: several values"
       (in-frame 250 `((call-with-values (lambda () (let-syntax () ,@ls-defs (values a j))) list)))
       '(1 10))
(check "let-syntax in an expression of a nearly full frame"
       (in-frame 253 '((list (let-syntax () (define a 1) (define b 2) (define c 3) (define d 4) (+ a b c d)))))
       '(10))
(check "a body macro defining more names than its use spells, frame of 244"
       (in-frame 244 '(((lambda ()
                          (define-syntax m (syntax-rules () ((_) (begin (define b1 1) (define b2 2) (define b3 3) (define b4 4) (define b5 5)))))
                          (m)
                          6))))
       6)
;; Re-review of 469db09f: macros whose uses define more names than the
;; bound could count (old expander): a body-level macro use does not fit.
(define-syntax defs10-m
  (syntax-rules () ((_) (begin (define d0 0) (define d1 1) (define d2 2) (define d3 3) (define d4 4)
                               (define d5 5) (define d6 6) (define d7 7) (define d8 8) (define d9 9)))))
(check "a let-syntax's own macro defining ten names, frame of 250"
       (in-frame 250 '((let-syntax ((m (syntax-rules () ((_) (defs10-m))))) (m) 7)))
       7)
(check "a recursive body macro, frame of 240"
       (in-frame 240 '((let () (define-syntax m (syntax-rules () ((_) (begin)) ((_ x . r) (begin (define tmp x) (m . r)))))
                         (m 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25) 7)))
       7)
(check "a global macro defining ten names in a lambda call, frame of 250"
       (in-frame 250 '(((lambda () (defs10-m) 7))))
       7)
(define-syntax ls-wrap (syntax-rules () ((_ b ...) (let-syntax () b ...))))
(define-syntax mydef (syntax-rules () ((_ n v) (define n v))))
(check "a macro expanding to let-syntax, frame of 253"
       (in-frame 253 '(((lambda () (list (ls-wrap (define a 1) (define b 2) (define c 3) (define d 4) (+ a b c d)))))))
       '(10))
(check "a macro expanding to a definition, frame of 253"
       (in-frame 253 '(((lambda () (mydef a 1) (mydef b 2) (mydef c 3) (mydef d 4) (+ a b c d)))))
       10)
(check "a known lambda with define-values, frame of 252"
       (in-frame 252 '((define g (lambda () (define-values (a b c d) (values 1 2 3 4)) a)) (g)))
       1)
;; Re-review of b2342370: a body-level syntax-rules use is expanded and
;; counted, so such a let, and a let-syntax using its own macro, are still
;; spliced with the old expander: no closure.
(define (has-text? s sub)
  (let ((n (string-length s)) (m (string-length sub)))
    (let loop ((i 0))
      (cond ((> (+ i m) n) #f) ((string=? (substring s i (+ i m)) sub) #t) (else (loop (+ i 1)))))))
(define-syntax add1-m (syntax-rules () ((_ x) (+ x 1))))
(define (spl-let n) (let ((y n)) (add1-m y)))
(define (spl-ls n) (let-syntax ((a2 (syntax-rules () ((_ x) (+ x 2))))) (a2 n)))
(check "a let whose body uses a macro is spliced"
       (list (spl-let 1) (has-text? (disassemble spl-let) "CLOSURE")) '(2 #f))
(check "a let-syntax using its own macro is spliced"
       (list (spl-ls 1) (has-text? (disassemble spl-ls) "CLOSURE")) '(3 #f))
(check "a let with a macro defining ten names, frame of 250"
       (in-frame 250 '((let () (defs10-m) 7))) 7)
(check "a let with a macro defining ten names, frame of 230"
       (in-frame 230 '((let () (defs10-m) 7))) 7)
(define-syntax my-unless (syntax-rules () ((_ c e ...) (if c #f (begin e ...)))))
(check "a macro's output inside cond" (cond ((my-unless #f 1)) (else 'no)) 1)
(define-syntax swap-case
  (syntax-rules () ((_ k a b) (case k ((a) 'first) ((b) 'second) (else 'neither)))))
(check "a macro whose template is a case" (list (swap-case 'x x y) (swap-case 'y x y)) '(first second))
;; tail position: these loops would use a frame per turn otherwise
(define (tail-cond n) (cond ((= n 0) 'done) (else (tail-cond (- n 1)))))
(define (tail-case n) (case n ((0) 'done) (else (tail-case (- n 1)))))
(define (tail-when n) (if (= n 0) 'done (when #t (tail-when (- n 1)))))
(define (tail-guard n) (if (= n 0) 'done (let* ((m (- n 1))) (tail-guard m))))
(check "tail calls in cond, case, when, let*"
       (list (tail-cond 200000) (tail-case 200000) (tail-when 200000) (tail-guard 200000)) '(done done done done))

;; ---- 2e-2: define-record-type and the CAS forms as core forms ----------
;; #1004: an R7RS constructor fills fields by name; a field it does not
;; name starts as #f; naming a missing field is an error.
(define-record-type rr1 (mk-rr1 b) rr1? (a rr1-a) (b rr1-b))
(check "#1004: a constructor naming only the second field" (list (rr1-a (mk-rr1 1)) (rr1-b (mk-rr1 1))) '(#f 1))
(define-record-type rr2 (mk-rr2 b a) rr2? (a rr2-a) (b rr2-b))
(check "#1004: a constructor with the fields in another order" (list (rr2-a (mk-rr2 1 2)) (rr2-b (mk-rr2 1 2))) '(2 1))
(check "#1004: a constructor naming a missing field is an error"
       (guard (e (#t 'error)) (eval '(define-record-type rr3 (mk-rr3 z) rr3? (a rr3-a)) (interaction-environment)) 'accepted)
       'error)
(check "#1004: a constructor naming a field twice is an error"
       (guard (e (#t 'error)) (eval '(define-record-type rr4 (mk-rr4 a a) rr4? (a rr4-a)) (interaction-environment)) 'accepted)
       'error)
(check "a record type in a body, and its procedures recorded on it"
       (let ()
         (define-record-type bt (mk-bt v) bt? (v bt-v set-bt-v!))
         (define o (mk-bt 1))
         (set-bt-v! o 5)
         (list (bt-v o) (bt? o) (eq? (record-type-constructor (record-rtd o)) mk-bt)
               ((car (record-type-mutators (record-rtd o))) o 6) (bt-v o)))
       (list 5 #t #t (if #f #f) 6))
(check "a record type beside locals named define, lambda and %record-ctor"
       (let ((define 1) (lambda 2) (%record-ctor 3))
         (define-record-type st (mk-st a) st? (a st-a))
         (list (st-a (mk-st 5)) define lambda %record-ctor))
       '(5 1 2 3))
(check "record fields named like the procedures' own parameters"
       (let ()
         (define-record-type pt (mk-pt x v) pt? (x pt-x) (v pt-v set-pt-v!))
         (define o (mk-pt 1 2))
         (set-pt-v! o 3)
         (list (pt-x o) (pt-v o)))
       '(1 3))
(check "an R6RS record type with a parent, in a body"
       (let ()
         (define-record-type shape (fields (mutable sides)))
         (define-record-type square (parent shape) (fields len))
         (define s (make-square 4 2))
         (shape-sides-set! s 5)
         (list (shape-sides s) (square-len s) (shape? s) (square? s)))
       '(5 2 #t #t))
(check "a record type in a body, frame of 244"
       (in-frame 244 '((let () (define-record-type t3 (mk3 a b) t3? (a t3a set-t3a!) (b t3b)) (t3b (mk3 1 2)))))
       2)
(check "a record type in a lambda call, frame of 244"
       (in-frame 244 '(((lambda () (define-record-type t4 (mk4 a b) t4? (a t4a set-t4a!) (b t4b)) (t4a (mk4 1 2))))))
       1)
;; Review of d90d41ec.
(check "record fields named quote and %record-ctor"
       (let ()
         (define-record-type qf (mk-qf quote %record-ctor) qf? (quote qf-q) (%record-ctor qf-r))
         (list (qf-q (mk-qf 1 2)) (qf-r (mk-qf 1 2))))
       '(1 2))
(check "an R6RS record type with fields named quote and %record-ctor"
       (let ()
         (define-record-type qs (fields quote %record-ctor))
         (list (qs-quote (make-qs 3 4)) (qs-%record-ctor (make-qs 3 4))))
       '(3 4))
(check "a record type in a body takes no more slots than its definitions, frame of 252"
       (in-frame 252 '((define-record-type r252 (mk252 a) r252? (a ra252)) (ra252 (mk252 7))))
       7)
(define acc-hyg (lambda (x) 'outer-acc))
(define-syntax defrec-hyg (syntax-rules () ((_ n f) (define-record-type n (mk-hyg f) pr-hyg? (f acc-hyg)))))
(let ()
  (check "a record type a macro defines in a body does not capture the body's names"
         (let () (defrec-hyg baz-hyg w) (acc-hyg 3))
         'outer-acc))
(check "with-assumptions without clauses sees a local (an empty list was passed through unexpanded)" (let ((y 2)) (with-assumptions () (+ y 1))) 3)
(check "with-assumptions on a local symbol"
       (let () (symbolic wz) (with-assumptions ((wz positive)) (can-assume? wz 'positive))) #t)
(check "define-rule: a pattern variable hides a local of its name, the template sees other locals"
       (let ((?ra 100) (k 10))
         (define-rule (rr-add ?ra) -> (+ ?ra k))
         (simplify (sym-expr 'rr-add 5)))
       15)
(check "define-ruleset in a body, a guard reading a local"
       (let ((limit 3))
         (define-ruleset rr-set
           ((rr-big ?a) -> 'big #:when (> ?a limit))
           ((rr-big ?a) -> 'small))
         (list (simplify (sym-expr 'rr-big 5)) (simplify (sym-expr 'rr-big 1))))
       '(big small))

;; Re-review of d1137b2a: a global macro named like a core keyword is not
;; used for it (the keyword wins), so the bound must not expand it either.
(define-syntax define-values (syntax-rules () ((_ . r) 'nothing)))
(check "define-values beside a global macro of that name, frame of 240"
       (guard (e (#t 'error))
         (in-frame 240 '((let () (define-values (b1 b2 b3 b4 b5 b6 b7 b8 b9 b10 b11 b12 b13 b14 b15 b16 b17 b18 b19 b20)
                                   (values 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20))
                             (list b1 b20)))))
       '(1 20))

;; #1003: a name twice in define-values is an error, at top level and in a body.
(check "define-values: a name twice at top level"
       (raises? (lambda () (eval '(define-values (dv-a dv-a) (values 1 2)) (interaction-environment)))) #t)
(check "define-values: a name twice in a body"
       (raises? (lambda () (eval '(let () (define-values (b b) (values 3 4)) b) (interaction-environment)))) #t)
(check "define-values: distinct names"
       (let () (define-values (c d) (values 3 4)) (list c d)) '(3 4))

;; #1002: a template whose quoted data shares its parts compiles in time
;; linear in the data, not in its unfolding (40 levels: 2^40 paths).
(let ()
  (define (sh-shared n) (let loop ((i 0) (x '(leaf))) (if (= i n) x (loop (+ i 1) (cons x x)))))
  (eval `(define-syntax sh-m (syntax-rules () ((_) ',(sh-shared 40)))) (interaction-environment))
  (check "a template with shared quoted data, 40 levels"
         (let ((r (eval '(sh-m) (interaction-environment)))) (eq? (car r) (cdr r))) #t)
  ;; syntax-case: the template's scan, unwrap, prune and strip each walk
  ;; shared data once (the result is equal, not necessarily shared)
  (eval `(define-syntax sh-sc (lambda (stx) (syntax-case stx () ((_ y) #'(quote (,(sh-shared 40) y))))))
        (interaction-environment))
  (check "a syntax-case template with shared quoted data, 40 levels"
         (let ((r (eval '(sh-sc 7) (interaction-environment)))) (list (equal? (caar r) (cdar r)) (cadr r)))
         '(#t 7))
  (eval `(define-syntax sh-qs (lambda (stx) (syntax-case stx () ((_ y) #`(quote (,(sh-shared 40) #,(+ 1 2) y))))))
        (interaction-environment))
  (check "a quasisyntax template with shared quoted data, 40 levels"
         (cdr (eval '(sh-qs 7) (interaction-environment))) '(3 7)))
(check "an escaped ellipsis next to shared data"
       (let ()
         (define-syntax esc (syntax-rules () ((_ a) '((... ...) a (... ...)))))
         (esc 1))
       '(... 1 ...))
;; #1011: in a nested quasisyntax, #,@ goes down a level as #, does
(define qs-x '(1 2))
(check "nested quasisyntax: #,@ lowers the level"
       (syntax->datum #`#`(a #,@#,(car qs-x) #,#,(cadr qs-x)))
       '(quasisyntax (a (unsyntax-splicing 1) (unsyntax 2))))
;; #1009: a variable in two let-values bindings is an error
(check "let-values: the same variable in two bindings"
       (raises? (lambda () (eval '(let-values (((a) (values 1)) ((a) (values 2))) a) (interaction-environment)))) #t)
(check "let*-values: the same variable in two bindings is fine"
       (let*-values (((a) (values 1)) ((a) (values (+ a 1)))) a) 2)
;; #1010: define-values with a rest formal or a single symbol
(check "define-values: a rest formal"
       (let () (define-values (a . r) (values 1 2 3)) (list a r)) '(1 (2 3)))
(check "define-values: a single symbol"
       (let () (define-values all (values 1 2)) all) '(1 2))
(check "define-values: an empty rest"
       (let () (define-values (p q . s) (values 1 2)) (list p q s)) '(1 2 ()))
(check "define-values: rest formals with set! and lambda bound locally"
       (let ((set! 1) (lambda 2)) (define-values (u . v) (values 1 2)) (list u v set! lambda)) '(1 (2) 1 2))
(define dv-a 1)
(define-values (dv-a . dv-r) (values (+ dv-a 1) 0))
(check "define-values: a rest form's expression runs before any name is defined" (list dv-a dv-r) '(2 (0)))
(check "define-values: too few values for a rest formal"
       (raises? (lambda () (eval '(let () (define-values (a b . c) (values 1)) a) (interaction-environment)))) #t)
;; #1008: unquote inside quasiquote goes by name, bound or not
(check "quasiquote: a bound unquote"
       (let ((unquote 5)) `(a ,unquote)) '(a 5))

;; #1007: a local macro a template introduces does not capture a call of
;; the same name in the user's operand (the old expander still does)
(define (h1007) 'global)
(define-syntax ls1007 (syntax-rules () ((_ e) (let-syntax ((h1007 (syntax-rules () ((_) 'local)))) (list (h1007) e)))))
(define-syntax lr1007 (syntax-rules () ((_ e) (letrec-syntax ((h1007 (syntax-rules () ((_) 'local)))) (list (h1007) e)))))
(define-syntax ds1007 (syntax-rules () ((_ e) (let () (define-syntax h1007 (syntax-rules () ((_) 'local))) (list (h1007) e)))))
(let ()
  (check "a template's let-syntax does not capture the user's call" (ls1007 (h1007)) '(local global))
  (check "a template's letrec-syntax does not capture the user's call" (lr1007 (h1007)) '(local global))
  (check "a template's define-syntax does not capture the user's call" (ds1007 (h1007)) '(local global)))
(check "a let-syntax macro still works in its own body"
       (let-syntax ((h1007 (syntax-rules () ((_) 'local)))) (h1007)) 'local)

;; Malformed binding forms raise a compile error (no crash, no silent
;; acceptance, no endless loop).
(define (bad? form) (raises? (lambda () (eval form (interaction-environment)))))
(check "let-values: a number as formals (crashed the process)" (bad? '(let-values ((5 (values))) 2)) #t)
(check "let-values: a string as formals" (bad? '(let-values (("a" (values 1))) 2)) #t)
(check "let-values: a number among the formals" (bad? '(let-values (((a 5) (values 1 2))) a)) #t)
(check "let-values: a number as the rest formal" (bad? '(let-values (((a . 5) (values 1 2))) a)) #t)
(check "let*-values: a number as formals" (bad? '(let*-values ((5 (values))) 2)) #t)
(check "receive: a number as formals" (bad? '(receive 5 (values) 2)) #t)
(check "lambda: a number as the rest parameter" (bad? '((lambda (a . 5) a) 1)) #t)
(check "lambda: a number as the parameters" (bad? '((lambda 5 2))) #t)
(check "let: dotted bindings" (bad? '(let ((a 1) . b) a)) #t)
(check "let: a binding with two inits" (bad? '(let ((a 1 2)) a)) #t)
(check "named let: dotted bindings" (bad? '(let lp ((a 1) . b) a)) #t)
(check "do: dotted bindings" (bad? '(do ((i 0) . j) (#t))) #t)
(check "do: a dotted binding (looped for ever)" (bad? '(do ((i 0 . s)) ((> i 2) i))) #t)
(check "do: a binding with four parts" (bad? '(do ((i 0 (+ i 1) 9)) ((> i 2) i))) #t)
(check "let-values with a rest formal still works"
       (let-values (((a . r) (values 1 2)) (s (values 3))) (list a r s)) '(1 (2) (3)))
(check "do with and without a step still works"
       (do ((i 0 (+ i 1)) (k 5)) ((> i 2) (list i k))) '(3 5))
;; ---- 2f: macroexpand ------------------------------------------------------
;; Under the new expander macroexpand gives plain data: a name the macro
;; introduced and binds is a fresh symbol written as its name, so the output
;; reads as the template and eval of it means what the use means.
(define (written x) (let ((p (open-output-string))) (write x p) (get-output-string p)))
(define mx-t 100)
(define-syntax mx-uses-t (syntax-rules () ((_ e) (let ((mx-t 1)) (+ mx-t e)))))
(define-syntax mx-sw (syntax-rules () ((_ a b) (let ((tmp a)) (set! a b) (set! b tmp)))))
(define-syntax mx-twice (syntax-rules () ((_ x) (mx-sw x x))))
(define-syntax mx-named (syntax-rules () ((_ e) (let loop ((i 0) (mx-t '())) (if (= i 3) (cons e mx-t) (loop (+ i 1) (cons i mx-t)))))))
(define-syntax mx-do (syntax-rules () ((_ e) (do ((mx-t 0 (+ mx-t 1)) (a '() (cons e a))) ((= mx-t 2) a)))))
(define-syntax mx-def (syntax-rules () ((_ e) (let () (define mx-t 5) (define (f) mx-t) (list (f) e)))))
(define-syntax mx-guard (syntax-rules () ((_ e) (guard (mx-t (#t (list mx-t e))) (raise 7)))))
(define-syntax mx-lv (syntax-rules () ((_ e) (let-values (((mx-t u) (values 1 2))) (list mx-t u e)))))
(define-syntax mx-qq (syntax-rules () ((_ e) (let ((mx-t 1)) `(mx-t ,mx-t ,e)))))
(define-syntax mx-case (syntax-rules () ((_ e) (let ((mx-t 'x)) (case mx-t ((mx-t) 'no) ((x) (list 'x e)))))))
(define-syntax mx-lst (syntax-rules () ((_) (let ((list (list 1 2))) list))))
(define-syntax mx-let1 (syntax-rules () ((_ v e b) (let ((v e)) b))))
(define-syntax mx-call (syntax-rules () ((_ f) (f (+ 1 2) 3))))
(define-syntax mx-top (syntax-rules () ((_ v) (define mx-top-var v))))
(define-syntax mx-loop (syntax-rules () ((_ x) (mx-loop x))))
(define-syntax mx-dbl (lambda (s) (syntax-case s () ((_ x) #'(let ((t x)) (+ t t))))))
(define (mx-eval form) (eval (macroexpand form) (interaction-environment)))
(let ()
  (check "macroexpand-1 writes introduced names as written"
         (written (macroexpand-1 '(mx-sw x y))) "(let ((tmp x)) (set! x y) (set! y tmp))")
  (check "macroexpand expands the head until it is no macro use"
         (written (macroexpand '(mx-twice q))) "(let ((tmp q)) (set! q q) (set! q tmp))")
  (check "an introduced binder whose name the user also uses is not the symbol it prints as"
         (eq? (car (car (cadr (macroexpand '(mx-sw tmp y))))) 'tmp) #f)
  (check "a binder whose name nothing else uses keeps its symbol"
         (eq? (car (car (cadr (macroexpand '(mx-sw x y))))) 'tmp) #t)
  (check "eval of the expansion: the macro's binder does not capture the user's name"
         (mx-eval '(mx-uses-t mx-t)) 101)
  (check "macroexpand: named let" (mx-eval '(mx-named mx-t)) '(100 2 1 0))
  (check "macroexpand: do" (mx-eval '(mx-do mx-t)) '(100 100))
  (check "macroexpand: internal definitions" (mx-eval '(mx-def mx-t)) '(5 100))
  (check "macroexpand: guard" (mx-eval '(mx-guard mx-t)) '(7 100))
  (check "macroexpand: let-values" (mx-eval '(mx-lv mx-t)) '(1 2 100))
  (check "macroexpand: quasiquote" (mx-eval '(mx-qq mx-t)) '(mx-t 1 100))
  (check "macroexpand: case datums are data" (mx-eval '(mx-case mx-t)) '(x 100))
  (check "macroexpand: a let's init does not see its own binder" (mx-eval '(mx-lst)) '(1 2))
  (check "macroexpand: a binder the user wrote keeps its name"
         (written (macroexpand '(mx-let1 mx-t 5 (+ mx-t 1)))) "(let ((mx-t 5)) (+ mx-t 1))")
  (check "macroexpand: a free name the user also passes" (mx-eval '(mx-call +)) 6)
  (check "macroexpand: a top-level define keeps its name"
         (written (macroexpand '(mx-top 3))) "(define mx-top-var 3)")
  (check "macroexpand: a use no rule matches raises"
         (guard (e (#t 'raised)) (macroexpand '(mx-sw 1))) 'raised)
  (check "macroexpand: a macro expanding to itself is stopped"
         (guard (e (#t 'raised)) (macroexpand '(mx-loop 1))) 'raised)
  (check "macroexpand: a procedural macro"
         (written (macroexpand '(mx-dbl 4))) "(let ((t 4)) (+ t t))")
  (check "macroexpand: a macro defined in a body is not seen from data"
         (let () (define-syntax mx-loc (syntax-rules () ((_) 1))) (macroexpand '(mx-loc))) '(mx-loc)))
;; Review of d1947f01: eval of the expansion means what the use means.
(define mx-p (make-parameter 1))
(define-syntax mx-same (syntax-rules () ((_ form) (equal? form (mx-eval 'form)))))
(define-syntax mx-ub (syntax-rules () ((_ v e) (let ((v e)) (list v mx-t)))))
(define-syntax mx-ubif (syntax-rules () ((_ v) (let ((v 0)) (if #t (list v) 'no)))))
(define-syntax mx-dobody (syntax-rules () ((_ x) (let ((r '())) (do ((i 0 (+ i 1))) ((= i 1) r) (let ((mx-t 5)) (set! r (list mx-t x))))))))
(define-syntax mx-par (syntax-rules () ((_ x) (parameterize ((mx-p 2)) (let ((mx-t 5)) (list mx-t x (mx-p)))))))
(define-syntax mx-ls (syntax-rules () ((_) (let* ((u 1) (u (+ u 1)) (u (* u 10))) u))))
(define-syntax mx-lsv (syntax-rules () ((_) (let*-values (((u) (values 1)) ((u) (values (+ u 1)))) u))))
(define-syntax mx-vq (syntax-rules () ((_ x) (let ((mx-t 5)) `#(,mx-t ,x)))))
(define-syntax mx-dq (syntax-rules () ((_ x) (let ((mx-t 5)) `(a ,x . ,mx-t)))))
(define-syntax mx-nl (syntax-rules () ((_) (let lp ((lp 1)) lp))))
(define-syntax mx-dv (syntax-rules () ((_ x) (let () (define-values (mx-t) (values 5)) (list mx-t x)))))
(define-syntax mx-dot (syntax-rules () ((_) (let ((a 1) . b) a))))
(define mx-x 'global-x)
(define-syntax mx-locm (syntax-rules () ((_ v) (let ((v 1)) (define-syntax g (syntax-rules () ((_) v))) (g)))))
(define-syntax mx-lets (syntax-rules () ((_ v) (let ((v 1)) (let-syntax ((g (syntax-rules () ((_) v)))) (g))))))
(define-syntax mx-q (syntax-rules () ((_ a) 'a)))
(define-syntax mx-dodot (syntax-rules () ((_) (do ((i 0) . j) (#t)))))
(define-syntax mx-shadow (syntax-rules () ((_ v b) (let ((mx-x 1)) (let ((v 2)) b)))))
(define-syntax mx-wrap (syntax-rules () ((_ e) (let ((v0 0)) e))))
(define-syntax mx-qb (syntax-rules () ((_ q e) (let ((q (lambda (v) v))) (let ((mx-x 1)) (list mx-x e))))))
(define-syntax mx-qq2 (syntax-rules () ((_ e) (let ((mx-x 1)) (list mx-x e)))))
(define-syntax mx-lsn (syntax-rules () ((_ e) (let ((mx-x 1)) (let-syntax ((mx-x (syntax-rules () ((_) 2)))) (list (mx-x) e))))))
(define-syntax mx-dsn (syntax-rules () ((_ e) (let ((mx-x 1)) (let () (define-syntax mx-x (syntax-rules () ((_) 2))) (list (mx-x) e))))))
(define (mx-nest n) (let loop ((i 0) (d 'x)) (if (= i n) d (loop (+ i 1) (list d)))))
(let ()
  (check "macroexpand: a binder the user wrote does not capture the template's name" (mx-same (mx-ub mx-t 5)) #t)
  (check "macroexpand: a user binder named if" (mx-same (mx-ubif if)) #t)
  (check "macroexpand: a let in a do body" (mx-same (mx-dobody mx-t)) #t)
  (check "macroexpand: a let in a parameterize body" (mx-same (mx-par mx-t)) #t)
  (check "macroexpand: let* binding one name three times" (mx-same (mx-ls)) #t)
  (check "macroexpand: let*-values binding one name twice" (mx-same (mx-lsv)) #t)
  (check "macroexpand: an unquote in a quasiquoted vector" (mx-same (mx-vq mx-t)) #t)
  (check "macroexpand: an unquote in a dotted tail" (mx-same (mx-dq mx-t)) #t)
  (check "macroexpand: a named let's var named as the let" (mx-same (mx-nl)) #t)
  (check "macroexpand: define-values in a body" (mx-same (mx-dv mx-t)) #t)
  (check "macroexpand: a user binder seen only by a local macro's template" (mx-same (mx-locm mx-x)) #t)
  (check "macroexpand: a user binder seen only by let-syntax's template" (mx-same (mx-lets mx-x)) #t)
  (check "macroexpand: a user binder a macro use in the output quotes" (mx-same (mx-let1 y 1 (eq? (mx-q y) 'y))) #t)
  (check "macroexpand: a let-syntax body is walked as a body" (mx-same (mx-shadow mx-x (let-syntax () mx-x))) #t)
  (check "macroexpand: a binder named quote does not hide a clash" (mx-same (mx-qb quote (quote mx-x))) #t)
  (check "macroexpand: a quote inside quasiquote does not hide a clash" (mx-same (mx-qq2 `',mx-x)) #t)
  (check "macroexpand: a let-syntax name shadowing a renamed variable" (mx-same (mx-lsn mx-x)) #t)
  (check "macroexpand: a define-syntax name in a body shadowing a renamed variable" (mx-same (mx-dsn mx-x)) #t)
  (check "macroexpand: deep quoted data is left alone"
         (pair? (macroexpand (list 'mx-wrap (list 'quote (mx-nest 100000))))) #t)
  (check "macroexpand: circular quoted data is left alone"
         (let ((c (list 1 2))) (set-cdr! (cdr c) c) (pair? (macroexpand (list 'mx-wrap (list 'quote c))))) #t)
  (check "macroexpand: a do with a dotted bindings list stays as written"
         (written (macroexpand '(mx-dodot))) "(do ((i 0) . j) (#t))")
  (check "macroexpand: a dotted bindings list stays as written"
         (written (macroexpand '(mx-dot))) "(let ((a 1) . b) a)"))
(check "macroexpand: no macro use is returned as it is"
       (list (macroexpand '(car x)) (macroexpand 5) (macroexpand '(if a b)))
       '((car x) 5 (if a b)))

;; ---- #1015, #1016: nested unquote-splicing; #,@ in a vector ---------------
;; Above the outermost level, the operands of an unquote (or unsyntax) go
;; down a level as a list, so one that is ,@ at the outermost level splices
;; into them (R7RS 4.2.8). Both expanders give the same answers.
(define qq-l '(1 2))
(define qq-x 9)
;; At the outermost level, an unquote of several operands inserts each,
;; and an unquote-splicing of several splices each (R6RS 11.17): this is
;; what the second stage of a nested ,,@ is. Only the first was kept, and
;; in the new expander the rest were resolved at top level.
(check "#1015: the second stage of `(a `(b ,,@l))"
       (eval (cadr `(a `(b ,,@qq-l))) (environment '(scheme base))) '(b 1 2))
(check "#1015: the second stage of ,@,@"
       (eval (cadr `(a `(b ,@,@'('(7) '(8))))) (environment '(scheme base))) '(b 7 8))
(define qq-y 'global)
(check "#1015: every operand is in the template's scope"
       (let ((qq-y 'local)) `(p (unquote qq-y 7))) '(p local 7))
(check "#1015: several operands in a vector"
       `#(a (unquote 1 2) (unquote-splicing '(3) '(4))) '#(a 1 2 3 4))
(check "#1015: (unquote) inserts nothing"
       `(a (unquote) b) '(a b))
(check "#1015: several operands outside a list raise"
       (guard (e (#t 'raised))
         (eval '(let ((a 1) (b 2)) `(x unquote a b)) (environment '(scheme base))))
       'raised)
;; #1021: #,@ of a value that is not a list raises an error naming #,@ in
;; both expanders (the old one dropped it; the new one blamed with-syntax).
(define (qs-splice-error tmpl)
  (guard (e ((error-object? e)
             (and (string? (error-object-message e))
                  (let loop ((i 0))
                    (cond ((> (+ i 17) (string-length (error-object-message e))) 'other)
                          ((string=? (substring (error-object-message e) i (+ i 17)) "unsyntax-splicing") 'raised)
                          (else (loop (+ i 1)))))))
            (#t 'other))
    (eval `(let () (define-syntax qs-m (lambda (x) ,tmpl)) (qs-m)) (environment '(scheme base)))))
(check "#1021: #,@ of a number" (qs-splice-error '(quasisyntax '(a (unsyntax-splicing 5)))) 'raised)
(check "#1021: #,@ of an improper list"
       (qs-splice-error '(quasisyntax '(a (unsyntax-splicing (syntax (1 . 2))) b))) 'raised)
(check "#1021: #,@ of a number in a vector" (qs-splice-error '(quasisyntax '#(a (unsyntax-splicing 5)))) 'raised)
(check "#1021: #,@ of a list of syntax still splices"
       (syntax->datum #`(a #,@(list #'x #'y) c)) '(a x y c))
;; #1022: a dotted #` tail is a quasisyntax, a level up.
(define qs-sx 9)
(check "#1022: (a . #`(b #,#,x))" (syntax->datum #`(a . #`(b #,#,qs-sx))) '(a quasisyntax (b (unsyntax 9))))
(check "#1022: (a . #`(b #,x)) keeps the inner #,"
       (syntax->datum #`(a . #`(b #,qs-sx))) '(a quasisyntax (b (unsyntax qs-sx))))
;; Review of ef654227: a local binding of the check's name does not hide
;; it; several operands of an unquote in a syntax-rules template, and a
;; dotted unquote there, are code in the template's scope (the old
;; expander walked them as data, so a template's binder was not renamed).
(check "#1021: a local %unsyntax-splicing-list does not hide the check"
       (let ((%unsyntax-splicing-list (lambda (x) '(local)))) (syntax->datum #`(a #,@(list 1 2) b)))
       '(a 1 2 b))
(define-syntax qq-sr1 (syntax-rules () ((_ v) (let ((tmp 1)) `(r (unquote tmp v))))))
(check "#1015: several unquote operands in a syntax-rules template"
       (cdr (let ((tmp 99)) (qq-sr1 tmp))) '(1 99))
(define-syntax qq-sr2 (syntax-rules () ((_ v) (let ((tmp 1)) `(r (unquote-splicing (list tmp) (list v)))))))
(check "#1015: several unquote-splicing operands in a syntax-rules template"
       (cdr (let ((tmp 99)) (qq-sr2 tmp))) '(1 99))
(define-syntax qq-sr3 (syntax-rules () ((_ v) (let ((tmp 1)) `(r . ,tmp)))))
(check "a dotted unquote in a syntax-rules template" (cdr (qq-sr3 0)) 1)
(check "an improper unquote-splicing operand list raises"
       (guard (e (#t 'raised)) (eval '`(a (unquote-splicing (list 1) . 2)) (environment '(scheme base))))
       'raised)
(check "an improper unquote-splicing operand list in a vector raises"
       (guard (e (#t 'raised)) (eval '`#(a (unquote-splicing (list 1) . 5)) (environment '(scheme base))))
       'raised)
(define-syntax qq-sr4 (syntax-rules () ((_) (let ((tmp 1)) `#(x unquote tmp)))))
(check "a vector's unquote symbol in a syntax-rules template is data"
       (vector-length (qq-sr4)) 3)
(define qs-dl #'(1 2))
(check "#1015: a dotted #,#,@ (b . #,#,@l)"
       (syntax->datum #`(a #`(b . #,#,@qs-dl))) '(a (quasisyntax (b unsyntax 1 2))))
(check "#1015: `(a `(b ,,@l))" `(a `(b ,,@qq-l)) '(a `(b (unquote 1 2))))
(check "#1015: `(a `(b ,@,@l))" `(a `(b ,@,@qq-l)) '(a `(b (unquote-splicing 1 2))))
(check "#1015: `(a `(b ,,l)) unchanged" `(a `(b ,,qq-l)) '(a `(b ,(1 2))))
(check "#1015: three levels" `(a `(b `(c ,,,@qq-l))) '(a `(b `(c ,(unquote 1 2)))))
(check "#1015: a dotted ,, tail" `(a `(b . ,,qq-x)) '(a `(b . ,9)))
(check "#1015: in a vector at level 2" `(a `#(b ,,@qq-l)) '(a `#(b (unquote 1 2))))
(check "#1015: #,#,@" (syntax->datum (let ((l #'(1 2))) #`(a #`(b #,#,@l))))
       '(a (quasisyntax (b (unsyntax 1 2)))))
(check "#1015: #,@#,@" (syntax->datum (let ((l #'(1 2))) #`(a #`(b #,@#,@l))))
       '(a (quasisyntax (b (unsyntax-splicing 1 2)))))
(check "#1015: #,#,@ three levels"
       (syntax->datum (let ((l #'(1 2))) #`(a #`(b #`(c #,#,#,@l)))))
       '(a (quasisyntax (b (quasisyntax (c (unsyntax (unsyntax 1 2))))))))
(check "#1016: #,@ in a vector splices" (let ((l '(1 2))) (syntax->datum #`#(a #,@l)))
       '#(a 1 2))
(check "#1016: two #,@ in a vector" (syntax->datum (let ((l #'(1 2))) #`#(a #,@l b #,@l)))
       '#(a 1 2 b 1 2))
(check "#1016: #,@ of an empty list in a vector" (syntax->datum (let ((l #'())) #`#(a #,@l)))
       '#(a))
(check "#1016: #, in a vector" (let ((l '(1 2))) (syntax->datum #`#(a #,l))) '#(a (1 2)))
;; A vector has no dotted tail: unsyntax among its items is a symbol. The
;; old expander read #(a unsyntax e) as (a . #,e) and made a vector of
;; length -1.
(check "a vector's unsyntax item is a symbol"
       (syntax->datum (let ((e #'5)) #`#(a unsyntax e))) '#(a unsyntax e))
(check "#`(a . #,x) still unsyntaxes the tail"
       (syntax->datum (let ((x #'9)) #`(a . #,x))) '(a . 9))
;; #1025: the expander reads a quasiquote template as the compiler does,
;; so a local named in an unusual shape is the local (it was the global).
(define qq-tmp 'global-tmp)
(define qq-q 'global-q)
(let ((qq-tmp 'local-tmp) (qq-q 'local-q) (l '(1 2)))
  (check "#1025: operands above level 1, one by one"
         `(x `(y (unquote qq-q unquote qq-tmp)))
         '(x (quasiquote (y (unquote qq-q . local-tmp)))))
  (check "#1025: an improper operand list above level 1"
         `(x `(y (unquote ,qq-tmp . z)))
         '(x (quasiquote (y (unquote local-tmp . z)))))
  (check "#1025: a spliced improper operand list above level 1"
         `(x `(y (unquote ,@l . z)))
         '(x (quasiquote (y (unquote 1 2 . z)))))
  (check "#1025: a dotted unquote tail with two operands above level 1"
         `(x `(y . (unquote ,qq-tmp ,qq-q)))
         '(x (quasiquote (y unquote local-tmp local-q))))
  (check "#1025: a quasiquote tail, one level up"
         `(a . `(b ,qq-tmp ,,qq-q))
         '(a quasiquote (b (unquote qq-tmp) (unquote local-q))))
  (check "#1025: quasiquote's extra operands are dropped"
         `(a (quasiquote ,,qq-tmp ,,qq-q))
         '(a (quasiquote (unquote local-tmp))))
  (check "#1025: a top-level ,@ is data"
         `,@qq-tmp '(unquote-splicing qq-tmp)))

;; Issues the new expander fixes and the old one has (piece 5).
(define-syntax issue782-mac (syntax-rules () ((_) 'leaked)))
(define-library (issue883 lib)
  (export issue883-m)
  (import (scheme base))
  (begin (define-syntax issue883-m (syntax-rules () ((_ x) (issue883-no-such-name x))))))
(import (issue883 lib))
(define (ends-with? s tail)
  (let ((n (string-length s)) (k (string-length tail)))
    (and (>= n k) (string=? (substring s (- n k) n) tail))))
(define-syntax issue1020-mk (syntax-rules () ((_ e) `(b ,e))))
(let ()
  (check "#782: a program's macro is not seen by eval in an environment"
         (guard (e (#t 'not-visible)) (eval '(issue782-mac) (environment '(scheme base))))
         'not-visible)
  (check "#883: an unbound name from a template is named as written"
         (guard (e (#t (ends-with? (error-object-message e) "unbound variable: issue883-no-such-name")))
           (issue883-m 1))
         #t)
  (check "#1020: a name in a template's quasiquote data is not renamed"
         (let ((r (issue1020-mk 1))) (list r (eq? (car r) 'b)))
         '((b 1) #t)))

;; From the review of piece 5 PR 1.
(define-library (review5 own-sr)
  (export review5-f)
  (import (scheme base))
  (begin (define (syntax-rules . x) (list 'mine x))
         (define (review5-f) (syntax-rules 1 2))))
(import (review5 own-sr))
(check "a library's own procedure named syntax-rules" (review5-f) '(mine (1 2)))
(define-syntax review5-m (syntax-rules () ((_) 1)))
(check "quasiquote with an extra operand: the template is expanded"
       (let ((x 2)) (quasiquote (a ,(review5-m) ,x) extra)) '(a 1 2))
(define review5-count 0)
(define review5-r
  (guard (e (#t 'raised))
    (eval '(define-syntax review5-bad (begin (set! review5-count (+ review5-count 1)) 5))
          (interaction-environment))))
(check "a transformer expression is evaluated once" review5-count 1)
(define (review5-outer)
  (define-syntax review5-foo
    (begin (define-syntax review5-helper (syntax-rules () ((_) 'leaked)))
           (syntax-rules () ((_) 1))))
  (review5-foo))
(check "a define-syntax inside a body's transformer" (review5-outer) 1)
(let ()
  (check "a transformer that is not a procedure is an error at the definition"
         review5-r 'raised)
  (check "a define-syntax inside a body's transformer stays local"
         (guard (e (#t 'not-leaked)) (eval '(review5-helper) (interaction-environment)))
         'not-leaked))

;; Re-review of b2342370: a program's own `when` used through its
;; Akkadian alias inūma is a macro use too, and counted. Last in the file,
;; since it redefines `when`, and a program's own macro of a form's name
;; is that macro from there on.
(define-syntax when
  (syntax-rules () ((_ c x) (begin (define t1 c) (define t2 c) (define t3 c) (define t4 c)
                                   (define t5 c) (define t6 c) (define t7 c) (define t8 c) x))))
(check "a macro reached through an Akkadian alias, frame of 250"
       (guard (e (#t 'error)) (in-frame 250 '((let () (inūma 1 5))))) 5)

;; ---- define-syntax where the compiler makes a lambda, and malformed ones (piece 5 PR 3) ----
;; A top-level define-syntax inside delay, case or receive is still a
;; top-level macro, though the compiler compiles it inside a lambda.
(define (ds-eval form) (eval form (interaction-environment)))
(define (ds-error form)
  (guard (e ((error-object? e) (error-object-message e))) (ds-eval form) 'no-error))
(define (ds-says? form text)
  (let ((m (ds-error form)))
    (and (string? m) (let loop ((i 0))
                       (cond ((> (+ i (string-length text)) (string-length m)) #f)
                             ((string=? (substring m i (+ i (string-length text))) text) #t)
                             (else (loop (+ i 1))))))))
(check "define-syntax inside delay"
       (ds-eval '(force (delay (begin (define-syntax ds-m1 (syntax-rules () ((_) 2))) (ds-m1))))) 2)
(check "define-syntax inside a case clause"
       (ds-eval '(case 1 ((1) (begin (define-syntax ds-m2 (syntax-rules () ((_) 3))) (ds-m2))))) 3)
(check "define-syntax inside receive's expression"
       (ds-eval '(receive (a) (begin (define-syntax ds-m3 (syntax-rules () ((_) 4))) (ds-m3)) a)) 4)
(check "a body's define-syntax with an extra operand"
       (ds-says? '(lambda () (define-syntax m (syntax-rules () ((_) 1)) extra) 1) "expected (define-syntax keyword transformer)") #t)
(check "a top-level define-syntax with an extra operand"
       (ds-says? '(define-syntax ds-m4 (syntax-rules () ((_) 1)) extra) "expected (define-syntax keyword transformer)") #t)
(check "a define-syntax keyword that is a number"
       (ds-says? '(lambda () (define-syntax 5 (syntax-rules () ((_) 1))) 1) "the keyword must be an identifier") #t)
(check "a define-syntax keyword that is a list"
       (ds-says? '(define-syntax (ds-a b) (syntax-rules () ((_) 1))) "the keyword must be an identifier") #t)
(check "define-syntax as an operand in a body"
       (ds-says? '(lambda () (list (define-syntax g (syntax-rules () ((_) 1)))) 2) "only at the top level or in a body") #t)
(check "define-syntax as an operand of if, at the top level"
       (ds-says? '(if #t (define-syntax ds-m5 (syntax-rules () ((_) 42)))) "only at the top level or in a body") #t)
(check "a malformed define-syntax in a body gives the define-syntax error"
       (ds-says? '(lambda () (define-syntax (m) 1) 1) "the keyword must be an identifier") #t)
;; A define-syntax a top-level macro writes, used as an expression in a
;; procedure, is that procedure's: not a top-level macro (review of PR 3).
(define-syntax ds-defh
  (syntax-rules () ((_ v) (begin (define-syntax ds-hid (syntax-rules () ((_) v))) (ds-hid)))))
(define (ds-f x) (if x (ds-defh 10) 0))
(define-syntax ds-hid (syntax-rules () ((_) 'outer)))
(define (ds-f2 x) (if x (ds-defh 11) 0))
(check "a macro-written define-syntax in a procedure stays local"
       (list (ds-hid) (ds-f #t) (ds-f2 #t)) '(outer 10 11))
;; A transformer that catches an error out of an expansion it started does
;; not leave the expander thinking it is still in a body.
(define-syntax ds-leak
  (lambda (x)
    (guard (e (#t #f))
      ((%expander-transformer (lambda (y) y) #f) '(lambda () (define-syntax z 5) 1)))
    ''leaked))
(define-syntax ds-e (syntax-rules () ((_) 'old-e)))
(check "a caught raise in a transformer leaves top-level define-syntax top-level"
       (ds-eval '(begin (ds-leak) (if #t (begin (define-syntax ds-e (syntax-rules () ((_) 'new-e))) (ds-e)) 0) (ds-e)))
       'new-e)

;;; Malformed derived forms (piece 5, PR 4): the compiler no longer knows
;;; cond, case, let*, do, guard and the rest, so the expander raises their
;;; errors, with the messages the compiler gave (derived.c, dv_malformed).
(check "cond: an improper clause" (ds-says? '(cond (1 . 2)) "cond: malformed clause (not a proper list)") #t)
(check "cond: (test =>) with no receiver" (ds-says? '(cond (1 =>)) "cond: a => clause takes one receiver") #t)
(check "case: no key" (ds-says? '(case) "case: ill-formed special form") #t)
(check "case: an improper form" (ds-says? '(case 1 . 2) "case: malformed form (the operands are not a proper list)") #t)
(check "let: a binding of three" (ds-says? '(let ((a 1 2)) a) "let: a binding must be (variable init)") #t)
(check "let: a duplicate" (ds-says? '(let ((a 1) (a 2)) a) "let: duplicate variable a") #t)
(check "let: a number as the variable" (ds-says? '(let ((1 2)) 3) "let: a binding must be (variable init)") #t)
(check "let*: a binding with no init" (ds-says? '(let* ((a)) a) "let*: ill-formed special form") #t)
(check "let-values: a duplicate" (ds-says? '(let-values (((a) 1) ((a) 2)) a) "let-values: duplicate variable a") #t)
(check "let-values: a number as a formal" (ds-says? '(let-values (((1) 2)) 3) "let-values: a formal must be a symbol") #t)
(check "receive: a number as a formal" (ds-says? '(receive (1) 2 3) "receive: a formal must be a symbol") #t)
(check "case-lambda: a clause with no body" (ds-says? '(case-lambda (x)) "case-lambda: each clause must be (formals body ...)") #t)
(check "do: no test clause" (ds-says? '(do ()) "do: ill-formed special form") #t)
(check "do: a binding of four" (ds-says? '(do ((a 1 2 3)) (#t)) "do: a binding must be (variable init) or (variable init step)") #t)
(check "do: a duplicate" (ds-says? '(do ((a 1) (a 2)) (#t)) "do: duplicate variable a") #t)
(check "do: an improper result clause" (ds-says? '(do () (#t . 1)) "do: malformed result clause (not a proper list)") #t)
(check "unless: no test" (ds-says? '(unless) "unless: ill-formed special form") #t)   ; when is this file's own macro
(check "a dotted core form" (ds-says? '(if 1 . 2) "if: malformed form (the operands are not a proper list)") #t)
(check "delay: an improper form" (ds-says? '(delay 1 . 2) "delay: malformed form (the operands are not a proper list)") #t)
(check "parameterize: bindings not a list" (ds-says? '(parameterize 1 2) "parameterize: the bindings are not a proper list") #t)
(check "guard: a number as the variable" (ds-says? '(guard (1) 1) "guard: the variable must be an identifier") #t)
(check "guard: a clause that is not a list" (ds-says? '(guard (e 1) 1) "guard: malformed clause") #t)
(check "guard: (else => f)" (ds-says? '(guard (e (else => car)) 1) "guard: a => clause takes one receiver") #t)
(check "with-assumptions: no clauses" (ds-says? '(with-assumptions) "with-assumptions: missing binding list") #t)
;; still accepted, as before
(check "unless with no body is void" (ds-eval '(unless #f)) (if #f #f))
(check "let with no body is void" (ds-eval '(let ())) (if #f #f))
(check "parameterize with no body is void" (ds-eval '(parameterize ())) (if #f #f))
(check "guard with no body is void" (ds-eval '(guard (e))) (if #f #f))
(check "cond (else) is void" (ds-eval '(cond (else))) (if #f #f))
(check "guard: (test . x) is (test)" (ds-eval '(guard (e (#t . 2)) (raise 1))) #t)
(check "guard: (test . x) sees the guard's variable" (ds-eval '(guard (e ((+ e 1) . 2)) (raise 1))) 2)
;; review fixes: a guard clause with a body before a dotted tail is an error
(check "guard: (test e . x) is malformed" (ds-says? '(guard (e ((symbol? e) 'y . 1)) (raise 'x)) "guard: malformed clause") #t)
(check "guard: (test => f . x)" (ds-says? '(guard (e (1 => cdr . 1)) (raise 1)) "guard: a => clause takes one receiver") #t)
(check "guard: (else . x)" (ds-says? '(guard (e (else . 1)) 1) "guard: malformed else clause") #t)
(check "let: no bindings, a name" (ds-says? '(let x) "let: ill-formed special form") #t)
(check "let: a number for the bindings" (ds-says? '(let 5) "let: the bindings are not a proper list") #t)
(check "do: an improper binding" (ds-says? '(do ((x 1 . 2)) (#t)) "do: a binding must be (variable init) or (variable init step)") #t)
(check "receive with formals and a producer, no body" (ds-eval '(receive x (values 1))) (if #f #f))
;; (receive) with fewer than three operands is the actors' procedure, a call
(check "(receive x) is a call" (ds-says? '(let ((receive (lambda (x) (error "called" x)))) (receive 1)) "called") #t)
;; an Akkadian name is the form's English one in the compiler (kīma is quote)
(check "kīma at the top" (ds-eval '(kīma hello)) 'hello)
(check "riksum (call/cc) is a procedure alias" (ds-eval '(+ 1 (riksum (lambda (k) (+ 2 (k 10)))))) 11)
(check "riksum as an argument" (ds-eval '(procedure? riksum)) #t)

;; #1049: a transformer named by an identifier that is not a macro, a
;; procedure such as car, made a macro here but a variable for the compiler,
;; so each use was a call of the transformer object ("apply: not a
;; procedure"). And a macro's keyword used as a variable gave that object.
(define-syntax tf-cadr cadr)
(check "#1049: a primitive as transformer" (tf-cadr 7 8) 7)
(check "#1049: a primitive as transformer, through eval"
       (eval '(tf-cadr 9 10) (interaction-environment)) 9)
;; the message after the Akkadian preamble
(define (keyword-error thunk)
  (guard (e ((error-object? e)
             (let* ((m (error-object-message e)) (k (string-length m)))
               (let loop ((i 0))
                 (cond ((>= i k) m)
                       ((char=? (string-ref m i) #\newline) (substring m (+ i 3) k))
                       (else (loop (+ i 1))))))))
    (thunk) 'no-error))
(define-syntax tf-car car)   ; (tf-car x) expands to tf-car itself
(check "#1049: (define-syntax m car): its use names the macro"
       (keyword-error (lambda () (tf-car '(1 2)))) "tf-car: a macro keyword cannot be used as a variable")
(define-syntax tf-sr (syntax-rules () ((_ a) a)))
(check "#1049: a global macro's keyword as a variable"
       (keyword-error (lambda () tf-sr)) "tf-sr: a macro keyword cannot be used as a variable")
(check "#1049: a local macro's keyword as a variable"
       (keyword-error (lambda () (let-syntax ((tf-l (syntax-rules () ((_) 1)))) tf-l)))
       "tf-l: a macro keyword cannot be used as a variable")
(check "#1049: the error comes when the reference runs, not before"
       (let ((f (lambda () tf-sr))) 'defined) 'defined)
(check "#1049: a variable defined over a macro is a variable"
       (eval '(begin (define-syntax tf-over (syntax-rules () ((_) 1))) (define tf-over 5) tf-over)
             (interaction-environment)) 5)
(check "#1049: macro? still answers for a macro" (macro? 'tf-sr) #t)
;; macroexpand's output: a local macro named like a free variable of the use
;; gets a name of its own, so eval of the output does not read the variable
;; as the macro
(define tf-x 'global-tf-x)
(define-syntax tf-ls (syntax-rules () ((_ e) (let-syntax ((tf-x (syntax-rules () ((_) 2)))) (list (tf-x) e)))))
(define-syntax tf-lrs (syntax-rules () ((_ e) (letrec-syntax ((tf-x (syntax-rules () ((_) 3)))) (list (tf-x) e)))))
(define-syntax tf-ds (syntax-rules () ((_ e) (let () (define-syntax tf-x (syntax-rules () ((_) 4))) (list (tf-x) e)))))
(check "#1049: macroexpand, let-syntax" (eval (macroexpand '(tf-ls tf-x)) (interaction-environment)) '(2 global-tf-x))
(check "#1049: macroexpand, letrec-syntax" (eval (macroexpand '(tf-lrs tf-x)) (interaction-environment)) '(3 global-tf-x))
(check "#1049: macroexpand, define-syntax in a body" (eval (macroexpand '(tf-ds tf-x)) (interaction-environment)) '(4 global-tf-x))
(check "#1049: the uses themselves" (list (tf-ls tf-x) (tf-lrs tf-x) (tf-ds tf-x))
       '((2 global-tf-x) (3 global-tf-x) (4 global-tf-x)))

;; #1042: a define-syntax inside a define-syntax's own transformer
;; expression at the top level took over the name being defined. It is
;; local to its begin now, as in a body (review5 above): the name gets the
;; expression's value.
(define-syntax tf-inner (syntax-rules () ((_) 'inner)))
(define-syntax tf-k (begin (define-syntax tf-k tf-inner) (syntax-rules () ((_) 'outer))))
(check "#1042: the outer definition wins" (tf-k) 'outer)
(define-syntax tf-mk (syntax-rules () ((_ n) (define-syntax n (begin (define-syntax n tf-inner) (syntax-rules () ((_) 'outer2)))))))
(tf-mk tf-k2)
(check "#1042: also from a macro's template" (tf-k2) 'outer2)
(define-syntax tf-k3 (begin (define-syntax tf-helper3 tf-inner) (syntax-rules () ((_) (list (tf-helper3))))))
(check "#1042: the inner macro is seen by the rest of its begin" (tf-k3) '(inner))
(check "#1042: and stays local to it"
       (guard (e (#t 'not-leaked)) (eval '(tf-helper3) (interaction-environment))) 'not-leaked)
(check "#1042: an outer macro keyword as the value is an error at the definition"
       (keyword-error (lambda ()
         (eval '(define-syntax tf-k4 (begin (define-syntax tf-k4 tf-inner) tf-inner)) (interaction-environment))))
       "tf-inner: a macro keyword cannot be used as a variable")
(define-syntax tf-body (let () (define-syntax z tf-inner) (syntax-rules () ((_) (list 'body (z))))))
(check "#1042: a define-syntax in a body inside the expression" (tf-body) '(body inner))

;; An alias of a core form, (define-syntax my-if if): the name is the form,
;; as an Akkadian name or an import's rename of it is. It was passed on as
;; an expression, the variable if, which is unbound.
(define-syntax fa-if if)
(define-syntax fa-lambda lambda)
(define-syntax fa-define define)
(define-syntax fa-when when)
(define-syntax fa-when2 fa-when)            ; an alias of an alias
(define-syntax fa-šumma šumma)              ; of an Akkadian spelling
(fa-define fa-five 5)
(define (fa-pick x) (fa-if x 'yes 'no))
(check "core form alias: if" (list (fa-pick #t) (fa-pick #f)) '(yes no))
(check "core form alias: lambda" ((fa-lambda (x) (* x 2)) 21) 42)
(check "core form alias: define" fa-five 5)
(check "core form alias: an alias of an alias" (fa-when2 #t 'w) 'w)
(check "core form alias: of an Akkadian name" (fa-šumma #f 'a 'b) 'b)
(check "core form alias: let-syntax" (let-syntax ((li if)) (li #f 1 2)) 2)
(check "core form alias: in a body"
       (let () (define-syntax fn lambda) (define g (fn (n) (if (= n 0) 'done (g (- n 1))))) (g 3)) 'done)
(check "core form alias: through eval" (eval '(fa-if #f 1 2) (interaction-environment)) 2)
(check "core form alias: as a variable, a keyword"
       (keyword-error (lambda () fa-if)) "fa-if: a macro keyword cannot be used as a variable")
(check "core form alias: a local one as a variable"
       (keyword-error (lambda () (let-syntax ((li if)) li))) "li: a macro keyword cannot be used as a variable")
(check "core form alias: if itself is still an unbound variable"
       (guard (e (#t (and (error-object? e) 'raised))) (eval 'if (interaction-environment))) 'raised)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(if (> fail 0) (exit 1))
