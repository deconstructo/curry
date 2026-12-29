;;; sqlite_tests.scm — regression tests for (curry sqlite)

(import (curry sqlite))

(define pass 0)
(define fail 0)

(define (check name got expect)
  (if (equal? got expect)
      (set! pass (+ pass 1))
      (begin
        (set! fail (+ fail 1))
        (display "FAIL: ") (display name)
        (display " got=") (write got)
        (display " expect=") (write expect)
        (newline))))

(define db (sqlite-open-memory))
(sqlite-exec db "CREATE TABLE t (k TEXT, v TEXT)")

(check "exec-empty" (sqlite-exec db "SELECT * FROM t") '())

(sqlite-exec db "INSERT INTO t (k, v) VALUES ('a', 'alpha')")
(check "select-basic"
       (cdr (assq 'v (car (sqlite-exec db "SELECT * FROM t WHERE k = 'a'"))))
       "alpha")

;;; embedded NUL byte: strings are length-prefixed, not NUL-terminated at the
;;; language level — sqlite3_bind_text/sqlite3_column_text are strlen-based
;;; C APIs and must be given explicit lengths or they silently truncate.
(let ((nul-str (string #\a #\b (integer->char 0) #\c #\d)))
  (let ((stmt (sqlite-prepare db "INSERT INTO t (k, v) VALUES (?, ?)")))
    (sqlite-bind stmt 1 "nulkey")
    (sqlite-bind stmt 2 nul-str)
    (sqlite-step stmt)
    (sqlite-finalize stmt))
  (let* ((rows (sqlite-exec db "SELECT v FROM t WHERE k = 'nulkey'"))
         (got  (cdr (assq 'v (car rows)))))
    (check "nul-byte-length" (string-length got) (string-length nul-str))
    (check "nul-byte-roundtrip" got nul-str)))

(define (check-error name thunk)
  (if (guard (e (#t #t)) (thunk) #f)
      (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display name) (display " did not raise") (newline))))

;;; Regression: sqlite-exec's step loop used to distinguish only
;;; SQLITE_ROW from "anything else", silently treating a genuine
;;; step-time error (e.g. ROLLBACK with no active transaction) exactly
;;; like a normal end-of-results -- returning an empty row list rather
;;; than raising. This mattered in practice for (curry sql)'s own
;;; sql-with-transaction, whose dynamic-wind-based rollback guarantee
;;; depended on sqlite-exec actually raising when a rollback fails.
(check-error "exec-rollback-with-no-active-transaction-raises"
  (lambda () (sqlite-exec db "ROLLBACK")))

;;; Regression: sqlite-bind had no catch-all case -- a boolean #t, a
;;; symbol, a pair, a vector, or a bytevector all fell through every
;;; branch silently, leaving that parameter position bound to NULL
;;; rather than raising. A caller's type mistake (a symbol where a
;;; string was meant, say) would then silently corrupt the bound row.
(let ((stmt (sqlite-prepare db "SELECT 1 WHERE 1 = ?")))
  (check-error "bind-symbol-raises" (lambda () (sqlite-bind stmt 1 'not-a-valid-type)))
  (check-error "bind-boolean-true-raises" (lambda () (sqlite-bind stmt 1 #t)))
  (sqlite-finalize stmt))

(sqlite-close db)

;;; Issue #165: get_opaque checked NOTHING at all before this fix -- not
;;; even that its argument was a pair, let alone the tag or that the cdr
;;; was really a pointer-holding bytevector. Confirmed reproducible
;;; SIGSEGV via (sqlite-close 42) alone, no forged pair even needed.
(check-error "sqlite-close-rejects-non-handle" (lambda () (sqlite-close 42)))
(check-error "sqlite-close-rejects-forged-handle"
  (lambda () (sqlite-close (cons 'sqlite-db 42))))
(check-error "sqlite-exec-rejects-non-handle" (lambda () (sqlite-exec 42 "SELECT 1")))

;;; Issue #189: curry_define_fn only enforces arity, not argument types --
;;; sqlite-open passed av[0] straight to curry_string with no
;;; curry_is_string check, confirmed reproducible SIGSEGV via
;;; (sqlite-open 42) pre-fix.
(check-error "sqlite-open-rejects-non-string (was a reproducible SIGSEGV)"
  (lambda () (sqlite-open 42)))

;; sqlite-close with a statement still live (#834). sqlite3_close refuses such a close
;; (SQLITE_BUSY) and the module ignored that, so the connection stayed open for the life
;; of the process. An exclusive lock on a file database is held until the connection
;; really closes, so a second connection can write only once it has.
(define close-file (string-append "/tmp/curry-sqlite-close-" (number->string (current-jiffy)) ".db"))
(define d1 (sqlite-open close-file))
(sqlite-exec d1 "PRAGMA locking_mode=EXCLUSIVE")
(sqlite-exec d1 "CREATE TABLE t (a)")
(sqlite-exec d1 "INSERT INTO t VALUES (1)")
(define live-stmt (sqlite-prepare d1 "SELECT a FROM t"))
(sqlite-close d1)
(check "a statement still works after its database was closed"
       (sqlite-step live-stmt) '((a . 1)))
(sqlite-finalize live-stmt)
(define d2 (sqlite-open close-file))
(check "the connection is closed once the last statement is finalized"
       (guard (e (#t 'locked)) (sqlite-exec d2 "INSERT INTO t VALUES (2)") 'written)
       'written)
(sqlite-close d2)
(delete-file close-file)

;;; ── Integers of 64 bits: those outside the fixnum range came back as others (#924) ──
(define big-db (sqlite-open ":memory:"))
(define bigs (list 9223372036854775807 -9223372036854775808 2305843009213693952 2305843009213693951
                   -2305843009213693952 -2305843009213693953 0 -1))
(sqlite-exec big-db "CREATE TABLE b (i INTEGER PRIMARY KEY)")
(define big-insert (sqlite-prepare big-db "INSERT INTO b VALUES (?)"))
(sqlite-bind big-insert 1 9223372036854775806)
(sqlite-step big-insert)
(sqlite-finalize big-insert)
(check "a large rowid" (sqlite-last-insert-rowid big-db) 9223372036854775806)
(define big-select (sqlite-prepare big-db "SELECT ? AS x, 9223372036854775807 AS y"))
(sqlite-bind big-select 1 -9223372036854775808)
(check "64-bit integers, bound and selected" (sqlite-step big-select)
       '((x . -9223372036854775808) (y . 9223372036854775807)))
(check-error "an integer over 64 bits is refused" (lambda () (sqlite-bind big-select 1 9223372036854775808)))
(sqlite-finalize big-select)
(check "each comes back as it was sent"
       (map (lambda (n)
              (let ((s (sqlite-prepare big-db "SELECT ? AS x")))
                (sqlite-bind s 1 n)
                (let ((row (sqlite-step s))) (sqlite-finalize s) (cdar row))))
            bigs)
       bigs)
(sqlite-close big-db)
;;; #893: a bind that SQLite refuses raises; the parameter was left NULL
;;; and the statement ran. A string over SQLITE_MAX_LENGTH (SQLITE_TOOBIG)
;;; takes a gigabyte to show, so the refusal shown is an index the
;;; statement does not have (SQLITE_RANGE), which goes through the same check.
(define r-db (sqlite-open ":memory:"))
(define r-stmt (sqlite-prepare r-db "SELECT ? AS x"))
(check-error "#893: an index the statement does not have" (lambda () (sqlite-bind r-stmt 2 "x")))
(check-error "#893: index 0" (lambda () (sqlite-bind r-stmt 0 1)))
(check-error "#893: 2^32 + 1 is not index 1" (lambda () (sqlite-bind r-stmt 4294967297 1)))
(check-error "#893: a NULL bind out of range" (lambda () (sqlite-bind r-stmt 5 #f)))
(sqlite-bind r-stmt 1 7)
(check "#893: a good bind still works" (cdar (sqlite-step r-stmt)) 7)
(sqlite-finalize r-stmt)
(sqlite-close r-db)

(newline)
(display pass) (display " passed, ")
(display fail) (display " failed")
(newline)
(if (> fail 0) (exit 1) (exit 0))
