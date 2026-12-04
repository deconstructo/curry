;;; The compiler rewrites case, quasiquote, parameterize, guard, records,
;;; syntax-case and others into calls of internal %-procedures. A local
;;; variable with one of those names does not take the call over (#560).

(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(define (no . a) #f)
(define gv 1)

(check "case with a local %memv"
       (let ((%memv no)) (case gv ((1) 'one) (else 'other))) 'one)
(check "parameter %memv, upvalue"
       (((lambda (%memv) (lambda () (case 2 ((2) 'two) (else 'other)))) no)) 'two)
(check "quasiquote with local %cons, %list, %append"
       (let ((%cons no) (%list no) (%append no)) `(a ,gv ,@(list 2 3) b)) '(a 1 2 3 b))
(check "nested quasiquote" (let ((%list no) (%cons no)) `(a `(b ,(c ,gv))))
       '(a (quasiquote (b (unquote (c 1))))))
(check "vector quasiquote" (let ((%list->vector no) (%cons no)) `#(1 ,gv)) '#(1 1))
(check "parameterize"
       (let ((p (make-parameter 0)))
         (let ((%parameterize no)) (parameterize ((p 2)) (p))))
       2)
(check "guard" (let ((%raise no) (%memv no)) (guard (e ((number? e) e)) (raise 5))) 5)
(check "record type"
       (let ((%make-record-type no) (%record-ctor no) (%record-pred? no) (%record-ref no)
             (%record-set! no))
         (define-record-type r (mk a) r? (a ra set-ra!))
         (let ((x (mk 1))) (set-ra! x 9) (list (r? x) (ra x))))
       '(#t 9))
(check "symbolic" (let ((%sym-var no)) (symbolic q) (symbolic? q)) #t)
(check "with-assumptions"
       (let ((%with-assumptions no) (x (sym-var 'x)))
         (with-assumptions ((x positive)) 'in))
       'in)
(define-syntax sc-two
  (lambda (s) (syntax-case s () ((_ a) (with-syntax ((b #'a)) #`(list b #,#'a))))))
(check "syntax-case, with-syntax, quasisyntax" (sc-two 3) '(3 3))
(define (inner-sc %sc-match %sc-instantiate)
  (define-syntax m (lambda (s) (syntax-case s () ((_ a) #'(list a a)))))
  (m 4))
(check "body syntax-case under local %sc names" (inner-sc no no) '(4 4))
;; The user's own call of such a name is still the local.
(check "a user call of a local %memv" (let ((%memv list)) (%memv 1 2)) '(1 2))
(check "eval"
       (eval '(let ((%memv (lambda a #f))) (case 1 ((1) 'ok) (else 'no)))
             (interaction-environment))
       'ok)
(define (many i) (let ((%cons no)) (if (= i 0) `(done ,i) (many (- i 1)))))
(check "hot loop" (many 2000) '(done 0))
;; Review: syntax-case run directly under hostile locals, define-algebra's
;; operator, error lines.
(define (sc-direct %sc-match %sc-instantiate %sc-cons %sc-list)
  (syntax-case '(1 2) () ((a b) (syntax->datum (syntax (b a))))))
(check "direct syntax-case under hostile names" (sc-direct no no no no) '(2 1))
(define (sc-none %sc-no-match) (syntax-case '(1 2) () ((a) 'x)))
(check "no match still raises" (guard (e (#t 'raised)) (sc-none (lambda (v) 'hostile))) 'raised)
(define (da %sym-expr %sym-expr-list apply)
  (define-algebra (string->symbol "op560") #:commutative)
  'ok)
(da 1 2 3)
(check "define-algebra operator under hostile names" (symbolic? (op560 'b 'a)) #t)
(define-algebra 'op560b #:commutative)
(check "static define-algebra operator" (symbolic? (op560b 1 2)) #t)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
