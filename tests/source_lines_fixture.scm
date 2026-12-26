;;; source_lines_fixture.scm -- run by the source_lines test, which checks
;;; that the error below reports the lines of g's body (5) and of the call
;;; (9). The reader keeps lines in source pairs (object.h, SrcPair).
(define (g y)
  (car y))

(display "before")
(newline)
(g 5)
