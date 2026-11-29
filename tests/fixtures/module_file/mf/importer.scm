;; An import inside a module file without define-library, run by a function
;; called later (the import form is evaluated by OP_MODULE_FORM in the
;; module's own frame).
(import (only (srfi 1) fold))
(define (use-fold) (fold + 0 '(1 2 3 4)))
