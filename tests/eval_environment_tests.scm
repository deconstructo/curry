;;; eval raises on a second argument that is not an environment (#780): it used
;;; to use the global one, so a failed attempt to restrict evaluation got all.
(import (scheme base) (scheme write) (scheme process-context)
        (scheme eval) (scheme repl))

(define pass 0)
(define fail 0)
(define (check name got want)
  (if (equal? got want)
      (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display name)
             (display " got ") (write got)
             (display " want ") (write want) (newline))))
(define (try . args) (guard (e (#t 'raised)) (apply eval args)))

(check "not environments"
  (map (lambda (env) (try '(+ 1 1) env))
       (list 5 #f #t '() "scheme base" '(scheme base) 'env car (vector)))
  (make-list 9 'raised))
(check "no second argument" (try '(+ 1 1)) 2)
(check "environments"
  (list (try '(+ 1 1) (environment '(scheme base)))
        (try '(+ 1 1) (interaction-environment)))
  '(2 2))
(check "a restricted one stays restricted"
  (try '(car '(1)) (environment '(only (scheme base) +)))
  'raised)

(display pass) (display " passed, ") (display fail) (display " failed") (newline)
(exit (if (> fail 0) 1 0))
