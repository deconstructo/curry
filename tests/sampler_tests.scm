;;; Sampling profiler (src/sampler.c, exposed by (curry profiling)).
;;;
;;; A helper thread signals every thread that has a VM and copies the names of
;;; its Scheme frames. Timing is machine-dependent, so these tests run each
;;; workload until it has used a fixed amount of CPU time and then check
;;; shares loosely, never exact counts.

(import (scheme base) (scheme write) (scheme file) (scheme time)
        (scheme process-context) (srfi 1) (curry profiling) (curry sync))

(define failures 0)
(define (check name ok)
  (unless ok
    (set! failures (+ failures 1))
    (display "FAIL: ") (display name) (newline)))

;; A `do` loop is its own procedure (<do>), and a tail call replaces its
;; caller's frame. The loops below are not in tail position, so the enclosing
;; procedure stays on the stack, and the samples are charged to <do> and
;; show hot-leaf as its caller.
(define (deadline ms) (+ (current-jiffy) (quotient (* ms (jiffies-per-second)) 1000)))
(define (hot-leaf ms)
  (let ((end (deadline ms)))
    (+ 0 (do ((a 0 (+ a 1))) ((>= (current-jiffy) end) 0)))))
(define (hot-caller ms) (+ 1 (hot-leaf ms)))       ; not a tail call: stays on the stack
(define (rec n ms) (if (= n 0) (+ 1 (hot-leaf ms)) (+ 1 (rec (- n 1) ms))))

(define (contains? s sub)
  (let ((n (string-length s)) (m (string-length sub)))
    (let loop ((i 0))
      (cond ((> (+ i m) n) #f)
            ((string=? (substring s i (+ i m)) sub) #t)
            (else (loop (+ i 1)))))))

(define (entry report name)
  (let ((e (assq name report))) (and e (cdr e))))
(define (self e) (car e))
(define (incl e) (cdr e))

;; ---- start, stop, state ---------------------------------------------------
(check "not running at first" (not (sampler-running?)))
(check "start returns #t" (eq? (sampler-start 1) #t))
(check "running" (sampler-running?))
(check "second start returns #f" (eq? (sampler-start 1) #f))
(hot-caller 300)
(sampler-stop)
(check "stopped" (not (sampler-running?)))
(sampler-stop)   ; stopping twice is harmless

;; ---- bad arguments are errors, not silent defaults -----------------------------
(define (raises? thunk)
  (call/cc (lambda (k) (with-exception-handler (lambda (e) (k #t)) (lambda () (thunk) #f)))))
(check "start rejects a non-integer interval" (raises? (lambda () (sampler-start 2.5))))
(check "report rejects a non-integer count" (raises? (lambda () (sampler-report "x"))))
(check "still not running after the bad calls" (not (sampler-running?)))

;; ---- attribution ------------------------------------------------------------
(define n (sampler-samples))
(check "took samples" (> n 20))
(define rep (sampler-report))
(define loop-row (entry rep '<do>))
(define leaf (entry rep 'hot-leaf))
(define caller (entry rep 'hot-caller))
(check "the loop is listed" loop-row)
(check "leaf is listed" leaf)
(check "caller is listed" caller)
(check "the loop has most of the self time" (and loop-row (> (self loop-row) (* 0.7 n))))
(check "the leaf's time is inclusive of the loop" (and leaf (>= (incl leaf) (self loop-row))))
(check "the caller has almost no self time" (and caller (< (self caller) (* 0.3 n))))
(check "the caller's inclusive time covers the leaf"
       (and leaf caller (>= (incl caller) (incl leaf))))
(check "the busiest procedure comes first"
       (eq? (car (car rep)) '<do>))
(check "report n limits the rows" (<= (length (sampler-report 1)) 1))

;; ---- recursion is counted once per sample ------------------------------------
(sampler-reset)
(check "reset clears samples" (= (sampler-samples) 0))
(check "reset clears the report" (null? (sampler-report)))
(sampler-start 1)
(rec 50 250)
(sampler-stop)
(define n2 (sampler-samples))
(define r (entry (sampler-report) 'rec))
(check "recursive procedure is listed" r)
(check "inclusive time is at most the number of samples" (and r (<= (incl r) n2)))
(check "recursion is almost all of the run" (and r (> (incl r) (* 0.8 n2))))

;; ---- collapsed stacks ---------------------------------------------------------
(define path "sampler_tests_collapsed.tmp")
(check "write-collapsed returns #t" (eq? (sampler-write-collapsed path) #t))
(define (read-lines p)
  (call-with-input-file p
    (lambda (in) (let loop ((acc '()))
                   (let ((l (read-line in)))
                     (if (eof-object? l) (reverse acc) (loop (cons l acc))))))))
(define lines (read-lines path))
(define (last-space l)
  (let loop ((i (- (string-length l) 1)))
    (cond ((< i 0) #f) ((char=? (string-ref l i) #\space) i) (else (loop (- i 1))))))
(define (line-count l) (string->number (substring l (+ 1 (last-space l)) (string-length l))))
(check "has lines" (pair? lines))
(check "every line is stack and count"
       (every (lambda (l) (and (last-space l) (line-count l) (> (line-count l) 0))) lines))
(check "counts add up to the samples" (= (apply + (map line-count lines)) n2))
(check "stacks name the thread and the procedure"
       (any (lambda (l) (and (> (string-length l) 7) (string=? (substring l 0 7) "thread-")
                             (contains? l "rec;rec")))
            lines))
(delete-file path)
(check "unwritable path gives #f"
       (eq? (sampler-write-collapsed "/nonexistent-dir/x.txt") #f))

;; ---- long names are cut at a character boundary -------------------------------
(define (ééééééééééééééééééééééééééééééééééééééééééé ms)
  (let ((end (deadline ms)))
    (+ 0 (do ((a 0 (+ a 1))) ((>= (current-jiffy) end) 0)))))
(sampler-reset)
(sampler-start 1)
(+ 0 (ééééééééééééééééééééééééééééééééééééééééééé 100))
(sampler-stop)
(check "a long multi-byte name is cut to whole characters"
       (any (lambda (e)
              (let ((str (symbol->string (car e))))
                (and (> (string-length str) 20) (< (string-length str) 42)
                     (char=? (string-ref str 0) #\é)
                     (every (lambda (c) (char=? c #\é)) (string->list str)))))
            (sampler-report)))

;; ---- another thread --------------------------------------------------------------
(define (actor-spin ms)
  (let ((end (deadline ms)))
    (list (do ((a 0 (+ a 1))) ((>= (current-jiffy) end) 'done)))))
(sampler-reset)
(define done (make-semaphore 0))
(sampler-start 1)
(spawn (lambda () (actor-spin 300) (sem-post! done)))
(sem-wait! done)
(sampler-stop)
(define a (entry (sampler-report) 'actor-spin))
(check "an actor's frames are sampled" (and a (> (incl a) 20)))

(if (> failures 0)
    (begin (display failures) (display " failure(s)") (newline) (exit 1))
    (begin (display "sampler tests passed") (newline)))
