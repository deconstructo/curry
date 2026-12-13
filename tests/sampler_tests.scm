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

;; A workload runs until `enough?` says so or `ms` have passed, whichever is
;; first. A loaded machine takes fewer samples per second, so a fixed run
;; length would make these tests fail there (it did, on CI).
(define (enough-samples?) (>= (sampler-samples) 100))
(define-syntax spin
  (syntax-rules ()
    ((_ ms enough? result)
     (let ((end (deadline ms)))
       (do ((a 0 (+ a 1)))
           ((and (zero? (remainder a 512))
                 (or (>= (current-jiffy) end) (enough?)))
            result))))))

(define (hot-leaf ms)
  (+ 0 (spin ms enough-samples? 0)))
(define (hot-caller ms) (+ 1 (hot-leaf ms)))       ; not a tail call: stays on the stack
(define (rec n ms) (if (= n 0) (+ 1 (hot-leaf ms)) (+ 1 (rec (- n 1) ms))))

;; Under CURRY_JIT=force a procedure is compiled by LLVM on its first call, and
;; that takes tens of milliseconds, more on a loaded machine. The sampler would
;; count that time against <toplevel> and could reach `enough?` before the loop
;; ran at all (#660). Each workload is therefore called once with no time to
;; spend before sampling starts, so the compile happens first.
(hot-caller 0)
(rec 2 0)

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
(hot-caller 10000)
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
(rec 50 10000)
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
  (+ 0 (spin ms (lambda () (>= (sampler-samples) 20)) 0)))
(+ 0 (ééééééééééééééééééééééééééééééééééééééééééé 0))
(sampler-reset)
(sampler-start 1)
(+ 0 (ééééééééééééééééééééééééééééééééééééééééééé 10000))
(sampler-stop)
(check "a long multi-byte name is cut to whole characters"
       (any (lambda (e)
              (let ((str (symbol->string (car e))))
                (and (> (string-length str) 20) (< (string-length str) 42)
                     (char=? (string-ref str 0) #\é)
                     (every (lambda (c) (char=? c #\é)) (string->list str)))))
            (sampler-report)))

;; ---- another thread --------------------------------------------------------------
(define (actor-enough?)
  (let ((e (entry (sampler-report) 'actor-spin))) (and e (>= (incl e) 30))))
(define (actor-spin ms)
  (list (spin ms actor-enough? 'done)))
(actor-spin 0)
(sampler-reset)
(define done (make-semaphore 0))
(sampler-start 1)
(spawn (lambda () (actor-spin 10000) (sem-post! done)))
(sem-wait! done)
(sampler-stop)
(define a (entry (sampler-report) 'actor-spin))
(check "an actor's frames are sampled" (and a (> (incl a) 20)))

;; ---- threads starting and ending while sampling (#640) --------------------------
;; Each actor registers a VM and unregisters it as it ends. This must neither
;; hang (an ending thread waits for a signal already sent to it) nor crash
;; (a signal sent to a thread that has gone).
(sampler-reset)
(define churn-sem (make-semaphore 0))
(define (churn-work n) (let loop ((i 0) (a 0)) (if (< i n) (loop (+ i 1) (+ a i)) a)))
(sampler-start 1)
(do ((round 0 (+ round 1))) ((= round 10))
  (do ((i 0 (+ i 1))) ((= i 20))
    (spawn (lambda () (churn-work 5000) (sem-post! churn-sem))))
  (do ((i 0 (+ i 1))) ((= i 20)) (sem-wait! churn-sem)))
(sampler-stop)
(check "200 short actors ran under the sampler" (not (sampler-running?)))

(if (> failures 0)
    (begin (display failures) (display " failure(s)") (newline) (exit 1))
    (begin (display "sampler tests passed") (newline)))
