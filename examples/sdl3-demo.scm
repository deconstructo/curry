;;; sdl3-demo.scm -- a window, a square you move, and a mouse trail, with (curry sdl3)
;;;
;;;   curry examples/sdl3-demo.scm            run until you close the window or press Escape
;;;   curry examples/sdl3-demo.scm --frames N  quit by itself after N frames (for testing)
;;;
;;; Arrow keys or WASD move the square. The mouse leaves a trail; hold the left
;;; button to draw it in red. Needs SDL3 (brew install sdl3).

(import (scheme base) (scheme write) (scheme process-context) (curry sdl3))

(define max-frames
  (let ((args (command-line)))
    (let loop ((a args))
      (cond ((or (null? a) (null? (cdr a))) #f)
            ((string=? (car a) "--frames") (string->number (cadr a)))
            (else (loop (cdr a)))))))

(define trail-length 60)

(call-with-sdl '(video)
  (lambda ()
    (let* ((win (make-sdl-window "curry + SDL3" 800 600 '(resizable)))
           (ren (make-sdl-renderer win)))
      (render-vsync-set! ren #t)
      (render-blend-mode-set! ren 'blend)
      (let loop ((x 380.0) (y 280.0) (trail '()) (frame 0) (last (sdl-ticks)))
        (let* ((now (sdl-ticks))
               (dt (/ (- now last) 1000.0))
               (quit? #f))
          ;; events
          (let drain ()
            (let ((e (sdl-poll-event)))
              (when e
                (case (car e)
                  ((quit) (set! quit? #t))
                  ((key) (when (and (cadr e) (eq? (caddr e) 'escape)) (set! quit? #t))))
                (drain))))
          ;; input
          (let* ((speed 300.0)
                 (dx (+ (if (or (key-pressed? 'right) (key-pressed? 'd)) 1 0)
                        (if (or (key-pressed? 'left) (key-pressed? 'a)) -1 0)))
                 (dy (+ (if (or (key-pressed? 'down) (key-pressed? 's)) 1 0)
                        (if (or (key-pressed? 'up) (key-pressed? 'w)) -1 0)))
                 (nx (+ x (* dx speed dt)))
                 (ny (+ y (* dy speed dt)))
                 (m (mouse-state))
                 (pen (cons (car m) (cadr m)))
                 (drawing? (memq 'left (caddr m)))
                 (ntrail (let ((t (cons pen trail)))
                           (if (> (length t) trail-length)
                               (list-head t trail-length)
                               t))))
            ;; draw
            (render-color-set! ren 16 18 28)
            (render-clear! ren)
            (render-color-set! ren 90 200 255 160)
            (render-polyline! ren ntrail)
            (when drawing?
              (render-color-set! ren 255 90 90)
              (render-fill-rect! ren (- (car pen) 6) (- (cdr pen) 6) 12 12))
            (render-color-set! ren 255 210 80)
            (render-fill-rect! ren nx ny 40 40)
            (render-color-set! ren 255 255 255)
            (render-text! ren 8 8 "arrows/WASD move, mouse draws, Esc quits")
            (render-text! ren 8 24 (string-append "frame " (number->string frame)))
            (render-present! ren)
            (unless (or quit? (and max-frames (>= (+ frame 1) max-frames)))
              (loop nx ny ntrail (+ frame 1) now))))))))
