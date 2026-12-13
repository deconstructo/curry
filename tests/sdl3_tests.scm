;;; sdl3_tests.scm -- (curry sdl3)
;;;
;;; libSDL3 is a runtime-only dependency (dlopen'd, see sdl3.scm), so it may not
;;; be installed here. If the import fails, skip cleanly. The tests run on SDL's
;;; "dummy" video driver (SDL_VIDEODRIVER=dummy, set by ctest): no window appears
;;; and no display is needed.

;; Skip only when the library is missing. Any other import error (a syntax error,
;; an unbound name, a wrong foreign signature) is a real failure and must show.
(define sdl3-available
  (guard (e ((and (error-object? e)
                  (let ((m (error-object-message e)))
                    (and (string? m) (>= (string-length m) 11)
                         (string=? (substring m 0 11) "libSDL3 not"))))
             #f))
    (import (curry sdl3))
    #t))

(if (not sdl3-available)
    (begin
      (display "SKIP: libSDL3 not found on this system -- install it to run this suite") (newline)
      (display "  macOS:         brew install sdl3") (newline)
      (display "  Debian/Ubuntu: apt install libsdl3-dev") (newline)
      (display "  Fedora/RHEL:   dnf install SDL3-devel") (newline)
      (exit 0))
    (begin

(define pass 0)
(define fail 0)

(define (check label got expected)
  (if (equal? got expected)
      (set! pass (+ pass 1))
      (begin (set! fail (+ fail 1))
             (display "FAIL: ") (display label)
             (display " -- got ") (write got)
             (display "  expected ") (write expected) (newline))))

(define (raises? thunk) (guard (e (#t #t)) (thunk) #f))

;; version
(let ((v (sdl-version)))
  (check "version has three parts" (length v) 3)
  (check "major version is 3" (car v) 3))

;; keys
(check "w is scancode 26" (symbol->scancode 'w) 26)
(check "a is scancode 4" (symbol->scancode 'a) 4)
(check "digit-0 is 39" (symbol->scancode 'digit-0) 39)
(check "digit-1 is 30" (symbol->scancode 'digit-1) 30)
(check "escape is 41" (symbol->scancode 'escape) 41)
(check "f12 is 69" (symbol->scancode 'f12) 69)
(check "left-shift is 225" (symbol->scancode 'left-shift) 225)
(check "up is 82" (symbol->scancode 'up) 82)
(check "a number passes through" (symbol->scancode 100) 100)
(check "scancode 26 is w" (scancode->symbol 26) 'w)
(check "scancode 82 is up" (scancode->symbol 82) 'up)
(check "unnamed scancode stays a number" (scancode->symbol 500) 500)
(check "unknown key is an error" (raises? (lambda () (symbol->scancode 'no-such-key))) #t)
(let loop ((i 4))
  (when (< i 30)
    (check (list "letter round trip" i) (symbol->scancode (scancode->symbol i)) i)
    (loop (+ i 1))))

;; errors before init
(check "unknown init flag is an error" (raises? (lambda () (sdl-init! '(no-such-flag)))) #t)
(check "unknown window flag is an error"
       (raises? (lambda () (make-sdl-window "x" 10 10 '(no-such-flag)))) #t)

;; a full session on the dummy driver
(check "init video" (sdl-init! '(video)) #t)
(define win (make-sdl-window "test" 320 200 '(hidden)))
(check "window record" (sdl-window? win) #t)
(check "window size" (sdl-window-size win) '(320 200))
(sdl-window-size-set! win 400 300)
(check "window resized" (sdl-window-size win) '(400 300))
(sdl-window-title-set! win "renamed")

(define ren (make-sdl-renderer win))
(check "renderer record" (sdl-renderer? ren) #t)
(check "output size is a pair of positive integers"
       (let ((s (render-output-size ren)))
         (and (= (length s) 2) (> (car s) 0) (> (cadr s) 0)))
       #t)

(render-color-set! ren 10 20 30)
(render-color-set! ren 10 20 30 128)
(render-blend-mode-set! ren 'blend)
(render-blend-mode-set! ren 'none)
(render-clear! ren)
(render-point! ren 1 1)
(render-line! ren 0 0 50.5 50)
(render-polyline! ren '((0 . 0) (10 . 10) (20 . 0)))
(render-rect! ren 5 5 20 20)
(render-fill-rect! ren 5 5 20 20)
(render-text! ren 8 8 "hello")
(render-present! ren)
(check "colour out of range is an error" (raises? (lambda () (render-color-set! ren 256 0 0))) #t)
(check "bad polyline point is an error before drawing anything"
       (raises? (lambda () (render-polyline! ren '((0 . 0) (5 . 5) (a . 1))))) #t)
(check "non-number coordinate is an error" (raises? (lambda () (render-point! ren 'a 1))) #t)
(check "unknown blend mode is an error" (raises? (lambda () (render-blend-mode-set! ren 'sparkly))) #t)
(check "non-string text is an error" (raises? (lambda () (render-text! ren 0 0 42))) #t)

;; events: none pending is #f or a startup event; drain what is there
(let drain ((n 0))
  (when (and (< n 100) (sdl-poll-event)) (drain (+ n 1))))
(check "no event after draining" (sdl-poll-event) #f)
(check "wait times out" (sdl-wait-event 5) #f)
(sdl-pump-events!)

;; events pushed in and decoded coming out
;; SDL itself (checked with a C program) sometimes does not return a just-pushed
;; event from the very next SDL_PollEvent, so wait for it with a timeout.
(define (round-trip e)
  (sdl-push-event! e)
  (sdl-wait-event 500))
(check "quit" (round-trip '(quit)) '(quit))
(check "key down" (round-trip '(key #t w 119 (left-shift) #f)) '(key #t w 119 (left-shift) #f))
(check "key up with two mods, repeat" (round-trip '(key #f escape 27 (left-ctrl right-alt) #t))
       '(key #f escape 27 (left-ctrl right-alt) #t))
(check "key with an unnamed scancode" (round-trip '(key #t 300 0 () #f)) '(key #t 300 0 () #f))
(check "mouse motion" (round-trip '(mouse-motion 10.5 20.25 -1.5 2.0 (left right)))
       '(mouse-motion 10.5 20.25 -1.5 2.0 (left right)))
(check "mouse button" (round-trip '(mouse-button #t left 7.0 9.5 2)) '(mouse-button #t left 7.0 9.5 2))
(check "mouse button x2 up" (round-trip '(mouse-button #f x2 1.0 2.0 1)) '(mouse-button #f x2 1.0 2.0 1))
(check "mouse wheel" (round-trip '(mouse-wheel 0.0 -3.0)) '(mouse-wheel 0.0 -3.0))
(check "window resized" (round-trip '(window resized 640 480)) '(window resized 640 480))
(check "window negative data" (round-trip '(window moved -10 -20)) '(window moved -10 -20))
(check "window close requested" (round-trip '(window close-requested 0 0)) '(window close-requested 0 0))
(check "events come out in order"
       (begin (sdl-push-event! '(quit)) (sdl-push-event! '(mouse-wheel 1.0 1.0))
              (list (sdl-wait-event 500) (sdl-wait-event 500)))
       '((quit) (mouse-wheel 1.0 1.0)))
(check "unknown push kind is an error" (raises? (lambda () (sdl-push-event! '(nonsense)))) #t)
(check "unknown window event is an error" (raises? (lambda () (sdl-push-event! '(window bogus 0 0)))) #t)
(check "wait returns a pushed event" (begin (sdl-push-event! '(quit)) (sdl-wait-event 100)) '(quit))

;; input state
(check "key not pressed" (key-pressed? 'w) #f)
(check "key by number not pressed" (key-pressed? 26) #f)
(let ((m (mouse-state)))
  (check "mouse state shape" (and (= (length m) 3) (real? (car m)) (real? (cadr m)) (list? (caddr m))) #t))

;; timing
(let ((t0 (sdl-ticks)))
  (sdl-delay! 20)
  (check "ticks advance" (>= (- (sdl-ticks) t0) 15) #t))
(check "ticks-ns is larger than ticks" (> (sdl-ticks-ns) (sdl-ticks)) #t)

;; a window destroyed before its renderer takes the renderer with it
(let* ((w2 (make-sdl-window "two" 50 50 '(hidden))) (r2 (make-sdl-renderer w2)))
  (sdl-window-destroy! w2)
  (check "renderer dies with its window" (raises? (lambda () (render-clear! r2))) #t)
  (sdl-renderer-destroy! r2))
(check "key-pressed? with SDL up" (key-pressed? 'a) #f)

;; teardown, and use after destroy
(sdl-renderer-destroy! ren)
(check "destroyed renderer is rejected" (raises? (lambda () (render-clear! ren))) #t)
(sdl-renderer-destroy! ren)
(sdl-window-destroy! win)
(check "destroyed window is rejected" (raises? (lambda () (sdl-window-size win))) #t)
(sdl-window-destroy! win)
(sdl-quit!)
(check "key-pressed? after quit is an error" (raises? (lambda () (key-pressed? 'a))) #t)

;; handles from before a quit are dead and never reach SDL
(sdl-init! '(video))
(let* ((w3 (make-sdl-window "three" 50 50 '(hidden))) (r3 (make-sdl-renderer w3)))
  (sdl-quit!)
  (check "window is dead after quit" (raises? (lambda () (sdl-window-size w3))) #t)
  (check "renderer is dead after quit" (raises? (lambda () (render-clear! r3))) #t)
  (sdl-window-destroy! w3)            ; must not touch freed memory
  (sdl-renderer-destroy! r3))

;; call-with-sdl quits even when the body raises
(check "call-with-sdl result" (call-with-sdl '(video) (lambda () 42)) 42)
(check "call-with-sdl raises through" (raises? (lambda () (call-with-sdl '(video) (lambda () (error "boom"))))) #t)
(check "can init again after" (sdl-init! '(video)) #t)
(sdl-quit!)

(display "sdl3: ") (display pass) (display " passed, ")
(display fail) (display " failed") (newline)
(exit (if (= fail 0) 0 1))
))
