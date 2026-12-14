;;; profile-app.scm: run a Qt example under the sampling profiler and send what
;;; the sampler saw to the bench stack (Grafana), once a second.
;;;
;;;   curry tools/profile-apps/profile-app.scm --app maze4d --seconds 30
;;;   curry tools/profile-apps/profile-app.scm --app spacetime --seconds 30 --spin 0.9
;;;
;;; Options (the example reads its own options from the same command line):
;;;   --app NAME        maze4d | maze4d-gl | spacetime            (required)
;;;   --seconds N       run time, default 30
;;;   --label TEXT      name of this run in Grafana, default the app name
;;;   --mqtt HOST:PORT  broker, default localhost:1883; "off" sends nothing
;;;   --file PATH       load PATH instead of the app's own file (to compare two versions)
;;;   --top N           procedures sent per second, default 25
;;;
;;; The example is loaded as it is. This file only adds a timer that takes a
;;; sample report every second, steers the maze (it holds "w" and turns) so the
;;; picture changes the way it does when someone plays, and quits at the end.
;;; See docs/guides/profiling-apps.md.

(import (scheme base) (scheme write) (scheme time) (scheme load)
        (scheme process-context) (curry profiling) (curry qt6)
        (curry mqtt) (curry json))

(define (pa:arg-value name default)
  (let loop ((args (command-line)))
    (cond ((or (null? args) (null? (cdr args))) default)
          ((string=? (car args) name) (cadr args))
          (else (loop (cdr args))))))

(define pa:app      (pa:arg-value "--app" #f))
(define pa:seconds  (string->number (pa:arg-value "--seconds" "30")))
(define pa:label    (pa:arg-value "--label" pa:app))
(define pa:file-arg (pa:arg-value "--file" #f))   ; load this file instead of the app's own
(define pa:top-n    (string->number (pa:arg-value "--top" "25")))
(define pa:mqtt-arg (pa:arg-value "--mqtt" "localhost:1883"))

(define pa:app-files
  '(("maze4d"     . "../../examples/maze4d.scm")
    ("maze4d-gl"  . "../../examples/maze4d-gl.scm")
    ("spacetime"  . "../../examples/spacetime-horizon/main.scm")))

(unless (and pa:app (assoc pa:app pa:app-files))
  (display "usage: profile-app.scm --app maze4d|maze4d-gl|spacetime [--seconds N]")
  (newline)
  (exit 2))

;; ---- sending ---------------------------------------------------------------
(define pa:client
  (and (not (string=? pa:mqtt-arg "off"))
       (let* ((colon (let loop ((i 0))
                       (cond ((= i (string-length pa:mqtt-arg)) #f)
                             ((char=? (string-ref pa:mqtt-arg i) #\:) i)
                             (else (loop (+ i 1))))))
              (host (if colon (substring pa:mqtt-arg 0 colon) pa:mqtt-arg))
              (port (if colon (string->number (substring pa:mqtt-arg (+ colon 1) (string-length pa:mqtt-arg))) 1883)))
         (mqtt-connect host port (string-append "profile-app-" pa:app)))))

(define (pa:now-ms) (inexact->exact (floor (* 1000 (current-second)))))
(define (pa:send! alist)
  (when pa:client (mqtt-publish pa:client "curry/profile/events" (json-stringify alist) 0)))

;; ---- one report per second -------------------------------------------------
(define pa:started (current-jiffy))
(define (pa:elapsed-s) (/ (- (current-jiffy) pa:started) (jiffies-per-second)))
(define pa:previous '())   ; name -> (self . incl) at the last report
(define pa:previous-samples 0)
(define pa:ticks 0)

(define (pa:delta name e)
  (let ((p (assq name pa:previous)))
    (cons (- (car e) (if p (cadr p) 0)) (- (cdr e) (if p (cddr p) 0)))))

(define (pa:report!)
  (let* ((rep (sampler-report))
         (n (sampler-samples))
         (t (pa:now-ms)))
    (pa:send! `((event . "total") (app . ,pa:label) (samples . ,(- n pa:previous-samples))
             (ticks . ,pa:ticks) (timestamp_ms . ,t)))
    (let loop ((rows rep) (sent 0))
      (when (and (pair? rows) (< sent pa:top-n))
        (let* ((name (car (car rows))) (d (pa:delta name (cdr (car rows)))))
          (when (> (cdr d) 0)
            (pa:send! `((event . "proc") (app . ,pa:label)
                     (proc . ,(symbol->string name))
                     (self . ,(car d)) (incl . ,(cdr d)) (timestamp_ms . ,t))))
          (loop (cdr rows) (+ sent 1)))))
    (set! pa:previous rep)
    (set! pa:previous-samples n)
    (set! pa:ticks 0)))

;; ---- drive and stop --------------------------------------------------------
;; run-event-loop ends the process when the loop stops (it calls exit), so the
;; last report and the summary are written from the last timer callback.
(define (pa:finish!)
  (sampler-stop)
  (pa:report!)
  (when pa:client (mqtt-disconnect pa:client))
  (display "profile-app: ") (display pa:label) (display ", ")
  (display (sampler-samples)) (display " samples") (newline)
  (for-each (lambda (e)
              (display "  ") (display (car e)) (display "  self ") (display (cadr e))
              (display "  incl ") (display (cddr e)) (newline))
            (sampler-report 20))
  (quit-event-loop))

;; A callback that raises is only logged by Qt, so a failed report must not
;; stop the run from ending.
(define (pa:safely thunk)
  (guard (e (#t (display "profile-app: ") (write (if (error-object? e) (error-object-message e) e))
                (newline)))
    (thunk)))
(define pa:driver
  (make-timer 1000
    (lambda ()
      (if (>= (pa:elapsed-s) pa:seconds)
          (begin (pa:safely pa:finish!) (quit-event-loop))
          (pa:safely pa:report!)))))
(define (pa:count-ticks!) (set! pa:ticks (+ pa:ticks 1)))
(define pa:counter (make-timer 16 pa:count-ticks!))

;; A player in the maze holds forward and turns now and then; every few seconds
;; steps through w. These names are the maze's own globals, read when the timer
;; fires, after the maze has been loaded.
(define (pa:maze?) (and (>= (string-length pa:app) 6) (string=? (substring pa:app 0 6) "maze4d")))
(define (pa:steer!)
  (let ((k (inexact->exact (floor (* 2 (pa:elapsed-s))))))   ; half seconds
    (hash-table-set! *held* "w" #t)
    (if (member (remainder k 6) '(4 5))
        (hash-table-set! *held* "d" #t)
        (hash-table-delete! *held* "d"))
    (when (and (= (remainder k 10) 9) (not (eq? k pa:steered-at)))
      (set! pa:steered-at k)
      (try-step-w! (if (even? (quotient k 10)) 1 -1))
      (update-status!))))
(define pa:steered-at -1)
(define pa:steer-timer (make-timer 50 pa:steer!))

(sampler-start 2)
(timer-start! pa:driver)
(timer-start! pa:counter)
(when (pa:maze?) (timer-start! pa:steer-timer))
(load (or pa:file-arg (cdr (assoc pa:app pa:app-files))))
