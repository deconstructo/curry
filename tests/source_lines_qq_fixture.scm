;;; source_lines_qq_fixture.scm -- run by the source_lines_qq test: the
;;; failing call sits in unquoted code inside a quote inside a quasiquote,
;;; and the error must name its own line (9), not the enclosing form's (6).
(define (g y)
  (car y))
(display
 `(a
   '(b
     ,(g 5))))
