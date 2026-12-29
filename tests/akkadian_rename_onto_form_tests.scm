;;; Piece 3 (#1028): an import that renames a core form onto the name of a
;;; form a definition may take over ((rename (scheme base) (if when))) makes
;;; that name the import's, as an imported binding of that name would
;;; (hide_imported_form, #1024). It was silently the core when. In a file
;;; of its own: it takes over when for the whole program.

(import (rename (scheme base) (if when)) (scheme write) (scheme process-context))

(define result (when #f 'yes 'no))
(write result) (newline)
(exit (if (eq? result 'no) 0 1))
