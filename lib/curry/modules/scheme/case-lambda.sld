;; (scheme case-lambda), R7RS.
;;
;; case-lambda is a core form (#866): it works without this import. The
;; library still exports a macro of its own, so that an import can rename
;; or prefix it, (import (rename (scheme case-lambda) (case-lambda cl))):
;; a core form has no value an import could carry under another name. The
;; macro expands to the core form by its Akkadian name, epēšum-minûtim,
;; since case-lambda here is the macro itself.
(define-library (scheme case-lambda)
  (import (scheme base))
  (export case-lambda)
  (begin
    (define-syntax case-lambda
      (syntax-rules ()
        ((_ clause ...) (epēšum-minûtim clause ...))))))
