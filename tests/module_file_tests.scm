;;; A module file without define-library runs in a child of the global
;;; environment (load_scheme_module). B2 step 3 review: the global-slot caches
;;; must follow the frame when it grows, a module may shadow a core name
;;; without changing it for others, and set! of an inherited global reaches
;;; the global.
(import (scheme base) (scheme write) (mf counter) (mf importer))
(define pass 0)
(define fail 0)
(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (display "FAIL: ") (display label)
             (display " got ") (write got)
             (display " expected ") (write expected) (newline)
             (set! fail (+ fail 1)))))

(check "a set! after the frame grew is seen by an earlier closure" (get) 100)
(check "inc! after growth works on the same variable" (inc!) 101)
(check "get after inc!" (get) 101)
(check "twenty definitions are all reachable" (sum-d) 210)
(check "the module's iota is the module's" (iota) 'module-iota)
(check "the core iota used from this file is unchanged elsewhere"
       (let ((r ((lambda () (guard (e (#t 'raised)) (list-tail '(1 2 3) 1)))))) r) '(2 3))
(check "an import inside a module file works" (use-fold) 10)

(newline)
(display pass) (display " passed, ") (display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
