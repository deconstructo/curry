;;; (curry sdl3) — windows, 2D rendering, events and input via SDL3, pure Scheme + FFI.
;;;
;;; Requires SDL3 (3.2 or later) installed on the *running* system. It is
;;; dlopen'd at import time through (curry ffi), not linked at build time, so
;;; the only build flag needed is BUILD_FFI=ON:
;;;   macOS:         brew install sdl3
;;;   Debian/Ubuntu: apt install libsdl3-dev   (or build from source)
;;;   Fedora:        dnf install SDL3-devel
;;; Set SDL3_LIBRARY to a full path to use a copy somewhere else.
;;;
;;; This is a port of the shape of Ryan McKay-Fleming's racket-sdl3 (MIT
;;; licence, https://github.com/rmckayfleming/racket-sdl3): the same SDL3
;;; entry points, with symbols for flags and keys and records for handles. It
;;; is one idiomatic layer, not a 1:1 copy of the C API and not a copy of the
;;; Racket code, which is built on Racket's custodians and struct matching.
;;; The raw %sdl-* bindings below are private.
;;;
;;; What is here (phase 1): initialisation, windows, the 2D renderer (colours,
;;; rectangles, lines, points, debug text), events, keyboard and mouse state,
;;; and timing. Textures, surfaces, audio, gamepads and SDL3_image/SDL3_ttf
;;; are not ported yet.
;;;
;;; Events are tagged lists, so they work with `case` on the head and with
;;; (curry matchable):
;;;   (quit)
;;;   (key down? scancode-symbol key-code mods repeat?)
;;;   (text-input "string")
;;;   (mouse-motion x y xrel yrel buttons)
;;;   (mouse-button down? button x y clicks)      button: left middle right x1 x2
;;;   (mouse-wheel x y)
;;;   (window kind data1 data2)                   kind: shown hidden exposed moved
;;;                                               resized pixel-size-changed minimized
;;;                                               maximized restored mouse-enter
;;;                                               mouse-leave focus-gained focus-lost
;;;                                               close-requested
;;;   (other type-number)
;;;
;;; Keys are named by physical position (SDL scancodes), so 'w is the same key
;;; on every keyboard layout: letters 'a-'z, digits 'digit-0-'digit-9,
;;; 'return 'escape 'backspace 'tab 'space, arrows 'up 'down 'left 'right,
;;; 'f1-'f12, 'home 'end 'page-up 'page-down 'insert 'delete, and the
;;; modifiers 'left-shift 'right-shift 'left-ctrl 'right-ctrl 'left-alt
;;; 'right-alt 'left-gui 'right-gui. A key with no name comes back as its
;;; scancode number.
;;;
;;; All coordinates and sizes passed to the renderer are real numbers in
;;; pixels of the window's render output.
;;;
;;; Known limits:
;;;   - Event fields are read as little-endian, which is every platform SDL3
;;;     runs on today.
;;;   - Call everything from the main thread; SDL requires it on macOS.
;;;   - (curry ffi) has no 8 or 16 bit types, so SDL's `bool` returns are read
;;;     as a 32 bit int and masked to the low byte.

(define-library (curry sdl3)
  (import (scheme base) (scheme char) (scheme inexact) (scheme process-context)
          (curry ffi))
  (export
    sdl-version sdl-error
    sdl-init! sdl-quit! call-with-sdl
    sdl-window? make-sdl-window sdl-window-destroy! sdl-window-title-set!
    sdl-window-size sdl-window-size-set!
    sdl-renderer? make-sdl-renderer sdl-renderer-destroy!
    render-color-set! render-blend-mode-set! render-vsync-set!
    render-clear! render-present!
    render-point! render-line! render-polyline! render-rect! render-fill-rect!
    render-text! render-output-size
    sdl-poll-event sdl-wait-event sdl-pump-events! sdl-push-event!
    sdl-ticks sdl-ticks-ns sdl-delay!
    key-pressed? scancode->symbol symbol->scancode
    mouse-state
    sdl-text-input-start! sdl-text-input-stop!)
  (begin

;;; ── Loading the library ──────────────────────────────────────────────────────

(define %sdl-candidates
  (list
    "libSDL3.dylib"                                         ; macOS, on the loader path
    "libSDL3.so.0"                                          ; Linux
    "libSDL3.so"
    "/opt/homebrew/opt/sdl3/lib/libSDL3.dylib"              ; Homebrew, Apple Silicon
    "/usr/local/opt/sdl3/lib/libSDL3.dylib"                 ; Homebrew, Intel Mac
    "/usr/lib/x86_64-linux-gnu/libSDL3.so.0"                ; Debian/Ubuntu, x86_64
    "/usr/lib/aarch64-linux-gnu/libSDL3.so.0"               ; Debian/Ubuntu, arm64
    "/usr/lib64/libSDL3.so.0"                               ; Fedora/RHEL
    "/usr/local/lib/libSDL3.so.0"
    "/usr/local/lib/libSDL3.dylib"))

(define (%sdl-try-load candidates)
  (let loop ((c candidates))
    (if (null? c)
        #f
        (guard (exn (#t (loop (cdr c))))
          (foreign-load-library (car c))))))

(define %sdl
  (or (let ((env (get-environment-variable "SDL3_LIBRARY")))
        (and env (%sdl-try-load (list env))))
      (%sdl-try-load %sdl-candidates)
      (error "libSDL3 not found: install SDL3 (brew install sdl3 / apt install libsdl3-dev) or set SDL3_LIBRARY")))

;;; ── Raw bindings (private) ───────────────────────────────────────────────────
;;; SDL's `bool` is a one-byte C99 bool; declare it `int` and mask it (%ok?).

(define-foreign (%sdl-GetVersion) → int #:from %sdl #:c-name "SDL_GetVersion")
(define-foreign (%sdl-GetError) → string #:from %sdl #:c-name "SDL_GetError")
(define-foreign (%sdl-Init (flags uint32)) → int #:from %sdl #:c-name "SDL_Init")
(define-foreign (%sdl-Quit) → void #:from %sdl #:c-name "SDL_Quit")
(define-foreign (%sdl-CreateWindow (title string) (w int) (h int) (flags uint64)) → c-ptr
  #:from %sdl #:c-name "SDL_CreateWindow")
(define-foreign (%sdl-DestroyWindow (win c-ptr)) → void #:from %sdl #:c-name "SDL_DestroyWindow")
(define-foreign (%sdl-SetWindowTitle (win c-ptr) (title string)) → int
  #:from %sdl #:c-name "SDL_SetWindowTitle")
(define-foreign (%sdl-GetWindowSize (win c-ptr) (w c-ptr) (h c-ptr)) → int
  #:from %sdl #:c-name "SDL_GetWindowSize")
(define-foreign (%sdl-SetWindowSize (win c-ptr) (w int) (h int)) → int
  #:from %sdl #:c-name "SDL_SetWindowSize")
(define-foreign (%sdl-CreateRenderer (win c-ptr) (name c-ptr)) → c-ptr
  #:from %sdl #:c-name "SDL_CreateRenderer")
(define-foreign (%sdl-DestroyRenderer (r c-ptr)) → void #:from %sdl #:c-name "SDL_DestroyRenderer")
(define-foreign (%sdl-SetRenderVSync (r c-ptr) (v int)) → int #:from %sdl #:c-name "SDL_SetRenderVSync")
(define-foreign (%sdl-SetRenderDrawColor (r c-ptr) (rr int) (g int) (b int) (a int)) → int
  #:from %sdl #:c-name "SDL_SetRenderDrawColor")
(define-foreign (%sdl-SetRenderDrawBlendMode (r c-ptr) (mode uint32)) → int
  #:from %sdl #:c-name "SDL_SetRenderDrawBlendMode")
(define-foreign (%sdl-RenderClear (r c-ptr)) → int #:from %sdl #:c-name "SDL_RenderClear")
(define-foreign (%sdl-RenderPresent (r c-ptr)) → int #:from %sdl #:c-name "SDL_RenderPresent")
(define-foreign (%sdl-RenderPoint (r c-ptr) (x float) (y float)) → int
  #:from %sdl #:c-name "SDL_RenderPoint")
(define-foreign (%sdl-RenderLine (r c-ptr) (x1 float) (y1 float) (x2 float) (y2 float)) → int
  #:from %sdl #:c-name "SDL_RenderLine")
(define-foreign (%sdl-RenderRect (r c-ptr) (rect c-ptr)) → int #:from %sdl #:c-name "SDL_RenderRect")
(define-foreign (%sdl-RenderFillRect (r c-ptr) (rect c-ptr)) → int
  #:from %sdl #:c-name "SDL_RenderFillRect")
(define-foreign (%sdl-RenderDebugText (r c-ptr) (x float) (y float) (s string)) → int
  #:from %sdl #:c-name "SDL_RenderDebugText")
(define-foreign (%sdl-GetRenderOutputSize (r c-ptr) (w c-ptr) (h c-ptr)) → int
  #:from %sdl #:c-name "SDL_GetRenderOutputSize")
(define-foreign (%sdl-PumpEvents) → void #:from %sdl #:c-name "SDL_PumpEvents")
(define-foreign (%sdl-PollEvent (e c-ptr)) → int #:from %sdl #:c-name "SDL_PollEvent")
(define-foreign (%sdl-PushEvent (e c-ptr)) → int #:from %sdl #:c-name "SDL_PushEvent")
(define-foreign (%sdl-WaitEventTimeout (e c-ptr) (ms int)) → int
  #:from %sdl #:c-name "SDL_WaitEventTimeout")
(define-foreign (%sdl-GetTicks) → uint64 #:from %sdl #:c-name "SDL_GetTicks")
(define-foreign (%sdl-GetTicksNS) → uint64 #:from %sdl #:c-name "SDL_GetTicksNS")
(define-foreign (%sdl-Delay (ms uint32)) → void #:from %sdl #:c-name "SDL_Delay")
(define-foreign (%sdl-GetKeyboardState (numkeys c-ptr)) → c-ptr
  #:from %sdl #:c-name "SDL_GetKeyboardState")
(define-foreign (%sdl-GetMouseState (x c-ptr) (y c-ptr)) → uint32
  #:from %sdl #:c-name "SDL_GetMouseState")
(define-foreign (%sdl-StartTextInput (win c-ptr)) → int #:from %sdl #:c-name "SDL_StartTextInput")
(define-foreign (%sdl-StopTextInput (win c-ptr)) → int #:from %sdl #:c-name "SDL_StopTextInput")

(define-foreign (%sdl-strlen (s c-ptr)) → uint64 #:from %sdl #:c-name "SDL_strlen")

;; SDL 3.1 previews load fine but differ in the calls and event layouts used here.
(let ((v (%sdl-GetVersion)))
  (when (< v 3002000)
    (error (string-append "sdl3: SDL3 3.2 or later is required, found "
                          (number->string (quotient v 1000000)) "."
                          (number->string (modulo (quotient v 1000) 1000)) "."
                          (number->string (modulo v 1000))))))

(define (%ok? r) (not (= 0 (bitwise-and r 255))))

(define (%check r what)
  (if (%ok? r)
      #t
      (error (string-append "sdl3: " what " failed: " (%sdl-GetError)))))

;;; ── Little-endian decoding of event bytes ────────────────────────────────────

(define (%u8 bv i) (bytevector-u8-ref bv i))
(define (%u16 bv i) (+ (%u8 bv i) (* 256 (%u8 bv (+ i 1)))))
(define (%u32 bv i) (+ (%u16 bv i) (* 65536 (%u16 bv (+ i 2)))))
(define (%i32 bv i)
  (let ((u (%u32 bv i))) (if (>= u 2147483648) (- u 4294967296) u)))
(define (%u64 bv i) (+ (%u32 bv i) (* 4294967296 (%u32 bv (+ i 4)))))

(define-c-struct %f32 (v float))
(define (%f32-at bv i) (ffi-struct-ref %f32 (bytevector-copy bv i (+ i 4)) 'v))

(define (%read-i32 bv) (%i32 bv 0))

;;; ── Version, init ────────────────────────────────────────────────────────────

;;; (sdl-version) -> (major minor patch)
(define (sdl-version)
  (let ((v (%sdl-GetVersion)))
    (list (quotient v 1000000) (modulo (quotient v 1000) 1000) (modulo v 1000))))

(define (sdl-error) (%sdl-GetError))

(define %init-flags
  '((audio . #x10) (video . #x20) (joystick . #x200) (haptic . #x1000)
    (gamepad . #x2000) (events . #x4000) (sensor . #x8000) (camera . #x10000)))

(define (%flags->int flags table what)
  (let loop ((fs (if (symbol? flags) (list flags) flags)) (acc 0))
    (if (null? fs)
        acc
        (let ((e (assq (car fs) table)))
          (if e
              (loop (cdr fs) (bitwise-ior acc (cdr e)))
              (error (string-append "sdl3: unknown " what " flag:") (car fs)))))))

;;; (sdl-init! [flags]) — flags: a symbol or list from audio video joystick haptic
;;; gamepad events sensor camera; default '(video).
(define (sdl-init! . rest)
  (let ((flags (if (null? rest) '(video) (car rest))))
    (%check (%sdl-Init (%flags->int flags %init-flags "init")) "SDL_Init")
    (set! %keyboard-state #f)
    (set! %initialised #t)
    #t))

;;; SDL_Quit frees every window and renderer. Each handle remembers the
;;; generation it was made in; quitting starts a new one, so a handle from before
;;; reads as destroyed and is never passed back to SDL.
(define %generation 0)
(define %initialised #f)

(define (sdl-quit!)
  (set! %keyboard-state #f)
  (set! %initialised #f)
  (set! %generation (+ %generation 1))
  (%sdl-Quit))

;;; (call-with-sdl flags proc) — init, call proc, and always quit.
(define (call-with-sdl flags proc)
  (sdl-init! flags)
  (dynamic-wind (lambda () #f) proc sdl-quit!))

;;; ── Windows ──────────────────────────────────────────────────────────────────

(define-record-type <sdl-window> (%make-window ptr live gen) sdl-window?
  (ptr %window-ptr) (live %window-live %window-live-set!) (gen %window-gen)
  (renderers %window-renderers %window-renderers-set!))

(define (%window-live? w) (and (%window-live w) (= (%window-gen w) %generation)))

(define %window-flags
  '((fullscreen . #x1) (opengl . #x2) (hidden . #x8) (borderless . #x10)
    (resizable . #x20) (minimized . #x40) (maximized . #x80)
    (mouse-grabbed . #x100) (high-pixel-density . #x2000)
    (always-on-top . #x10000) (vulkan . #x10000000) (metal . #x20000000)
    (transparent . #x40000000)))

(define (%live-window w)
  (unless (sdl-window? w) (error "sdl3: not a window:" w))
  (unless (%window-live? w) (error "sdl3: window was destroyed"))
  (%window-ptr w))

;;; (make-sdl-window title width height [flags]) — flags: a symbol or list from
;;; fullscreen opengl hidden borderless resizable minimized maximized
;;; mouse-grabbed high-pixel-density always-on-top vulkan metal transparent.
(define (make-sdl-window title width height . rest)
  (let* ((flags (if (null? rest) '() (car rest)))
         (p (%sdl-CreateWindow title width height (%flags->int flags %window-flags "window"))))
    (when (cptr-null? p)
      (error (string-append "sdl3: SDL_CreateWindow failed: " (%sdl-GetError))))
    (let ((w (%make-window p #t %generation)))
      (%window-renderers-set! w '())
      w)))

(define (sdl-window-destroy! w)
  (when (and (sdl-window? w) (%window-live? w))
    ;; SDL destroys a window's renderer with the window
    (for-each (lambda (r) (%renderer-live-set! r #f)) (%window-renderers w))
    (%window-live-set! w #f)
    (%sdl-DestroyWindow (%window-ptr w))))

(define (sdl-window-title-set! w title)
  (%check (%sdl-SetWindowTitle (%live-window w) title) "SDL_SetWindowTitle"))

(define (%size-of call)
  (let ((wb (make-bytevector 4 0)) (hb (make-bytevector 4 0)))
    (with-pinned-bytevector wb wp
      (with-pinned-bytevector hb hp
        (call wp hp)))
    (list (%read-i32 wb) (%read-i32 hb))))

;;; (sdl-window-size w) -> (width height)
(define (sdl-window-size w)
  (let ((p (%live-window w)))
    (%size-of (lambda (wp hp) (%check (%sdl-GetWindowSize p wp hp) "SDL_GetWindowSize")))))

(define (sdl-window-size-set! w width height)
  (%check (%sdl-SetWindowSize (%live-window w) width height) "SDL_SetWindowSize"))

;;; ── Renderer ─────────────────────────────────────────────────────────────────

(define-record-type <sdl-renderer> (%make-renderer ptr window live gen) sdl-renderer?
  (ptr %renderer-ptr) (window %renderer-window) (live %renderer-live %renderer-live-set!)
  (gen %renderer-gen))

(define (%renderer-live? r) (and (%renderer-live r) (= (%renderer-gen r) %generation)))

(define (%live-renderer r)
  (unless (sdl-renderer? r) (error "sdl3: not a renderer:" r))
  (unless (%renderer-live? r) (error "sdl3: renderer was destroyed"))
  (%renderer-ptr r))

;;; (make-sdl-renderer window) — the default renderer for the window. Destroy it
;;; before its window.
(define (make-sdl-renderer window)
  (let ((p (%sdl-CreateRenderer (%live-window window) (cptr-null))))
    (when (cptr-null? p)
      (error (string-append "sdl3: SDL_CreateRenderer failed: " (%sdl-GetError))))
    (let ((r (%make-renderer p window #t %generation)))
      (%window-renderers-set! window (cons r (%window-renderers window)))
      r)))

(define (sdl-renderer-destroy! r)
  (when (and (sdl-renderer? r) (%renderer-live? r))
    (%renderer-live-set! r #f)
    (%sdl-DestroyRenderer (%renderer-ptr r))))

(define (%byte x who)
  (unless (and (exact-integer? x) (<= 0 x 255))
    (error (string-append "sdl3: " who ": colour component must be 0-255:") x))
  x)

;;; (render-color-set! r red green blue [alpha]) — components are 0-255.
(define (render-color-set! r red green blue . rest)
  (let ((a (if (null? rest) 255 (car rest))))
    (%check (%sdl-SetRenderDrawColor (%live-renderer r) (%byte red "render-color-set!")
                                     (%byte green "render-color-set!")
                                     (%byte blue "render-color-set!") (%byte a "render-color-set!"))
            "SDL_SetRenderDrawColor")))

(define %blend-modes '((none . 0) (blend . 1) (add . 2) (mod . 4) (mul . 8)))

;;; (render-blend-mode-set! r mode) — mode: none blend add mod mul.
(define (render-blend-mode-set! r mode)
  (let ((e (assq mode %blend-modes)))
    (unless e (error "sdl3: unknown blend mode:" mode))
    (%check (%sdl-SetRenderDrawBlendMode (%live-renderer r) (cdr e)) "SDL_SetRenderDrawBlendMode")))

;;; (render-vsync-set! r on?) — #f or #t.
(define (render-vsync-set! r on?)
  (%check (%sdl-SetRenderVSync (%live-renderer r) (if on? 1 0)) "SDL_SetRenderVSync"))

(define (render-clear! r) (%check (%sdl-RenderClear (%live-renderer r)) "SDL_RenderClear"))
(define (render-present! r) (%check (%sdl-RenderPresent (%live-renderer r)) "SDL_RenderPresent"))

(define (%real x who)
  (unless (real? x) (error (string-append "sdl3: " who ": not a real number:") x))
  (inexact x))

(define (render-point! r x y)
  (%check (%sdl-RenderPoint (%live-renderer r) (%real x "render-point!") (%real y "render-point!"))
          "SDL_RenderPoint"))

(define (render-line! r x1 y1 x2 y2)
  (%check (%sdl-RenderLine (%live-renderer r) (%real x1 "render-line!") (%real y1 "render-line!")
                           (%real x2 "render-line!") (%real y2 "render-line!"))
          "SDL_RenderLine"))

;;; (render-polyline! r points) — points is a list of (x . y) pairs.
(define (render-polyline! r points)
  (%live-renderer r)
  (for-each (lambda (p)
              (unless (and (pair? p) (real? (car p)) (real? (cdr p)))
                (error "sdl3: render-polyline!: not an (x . y) pair of numbers:" p)))
            points)
  (let loop ((p points))
    (when (and (pair? p) (pair? (cdr p)))
      (render-line! r (car (car p)) (cdr (car p)) (car (cadr p)) (cdr (cadr p)))
      (loop (cdr p)))))

(define-c-struct %frect (x float) (y float) (w float) (h float))

(define (%with-frect x y w h who proc)
  (let ((rect (ffi-struct-make %frect)))
    (ffi-struct-set! %frect rect 'x (%real x who))
    (ffi-struct-set! %frect rect 'y (%real y who))
    (ffi-struct-set! %frect rect 'w (%real w who))
    (ffi-struct-set! %frect rect 'h (%real h who))
    (with-pinned-bytevector rect p (proc p))))

(define (render-rect! r x y w h)
  (let ((rp (%live-renderer r)))
    (%with-frect x y w h "render-rect!"
                 (lambda (p) (%check (%sdl-RenderRect rp p) "SDL_RenderRect")))))

(define (render-fill-rect! r x y w h)
  (let ((rp (%live-renderer r)))
    (%with-frect x y w h "render-fill-rect!"
                 (lambda (p) (%check (%sdl-RenderFillRect rp p) "SDL_RenderFillRect")))))

;;; (render-text! r x y string) — SDL's built-in 8x8 debug font; ASCII only.
(define (render-text! r x y str)
  (unless (string? str) (error "sdl3: render-text!: not a string:" str))
  (%check (%sdl-RenderDebugText (%live-renderer r) (%real x "render-text!") (%real y "render-text!") str)
          "SDL_RenderDebugText"))

;;; (render-output-size r) -> (width height) in pixels
(define (render-output-size r)
  (let ((p (%live-renderer r)))
    (%size-of (lambda (wp hp) (%check (%sdl-GetRenderOutputSize p wp hp) "SDL_GetRenderOutputSize")))))

;;; ── Timing ───────────────────────────────────────────────────────────────────

(define (sdl-ticks) (%sdl-GetTicks))
(define (sdl-ticks-ns) (%sdl-GetTicksNS))
(define (sdl-delay! ms) (%sdl-Delay ms))

;;; ── Keys ─────────────────────────────────────────────────────────────────────

(define %scancode-names
  (append
   (let loop ((i 0) (acc '()))                      ; a-z are scancodes 4-29
     (if (= i 26)
         (reverse acc)
         (loop (+ i 1)
               (cons (cons (string->symbol (string (integer->char (+ 97 i)))) (+ 4 i)) acc))))
   (let loop ((i 1) (acc '()))                      ; digits: 1-9 are 30-38, 0 is 39
     (if (= i 11)
         (reverse acc)
         (loop (+ i 1)
               (cons (cons (string->symbol (string-append "digit-" (number->string (modulo i 10))))
                           (+ 29 i))
                     acc))))
   (let loop ((i 1) (acc '()))                      ; f1-f12 are 58-69
     (if (= i 13)
         (reverse acc)
         (loop (+ i 1)
               (cons (cons (string->symbol (string-append "f" (number->string i))) (+ 57 i)) acc))))
   '((return . 40) (escape . 41) (backspace . 42) (tab . 43) (space . 44)
     (minus . 45) (equals . 46) (left-bracket . 47) (right-bracket . 48)
     (backslash . 49) (semicolon . 51) (apostrophe . 52) (grave . 53)
     (comma . 54) (period . 55) (slash . 56) (caps-lock . 57)
     (print-screen . 70) (insert . 73) (home . 74) (page-up . 75) (delete . 76)
     (end . 77) (page-down . 78) (right . 79) (left . 80) (down . 81) (up . 82)
     (keypad-enter . 88)
     (left-ctrl . 224) (left-shift . 225) (left-alt . 226) (left-gui . 227)
     (right-ctrl . 228) (right-shift . 229) (right-alt . 230) (right-gui . 231))))

;;; (symbol->scancode 'w) -> 26 ; an exact integer is returned as it is
(define (symbol->scancode k)
  (cond ((and (exact-integer? k) (<= 0 k 511)) k)
        ((assq k %scancode-names) => cdr)
        (else (error "sdl3: unknown key:" k))))

;;; (scancode->symbol 26) -> w ; the number itself for an unnamed key
(define (scancode->symbol n)
  (let loop ((t %scancode-names))
    (cond ((null? t) n)
          ((= (cdr (car t)) n) (car (car t)))
          (else (loop (cdr t))))))

(define %keyboard-state #f)   ; (address . count) of SDL's key-state array

(define (%keyboard)
  (or %keyboard-state
      (let ((nb (make-bytevector 4 0)))
        (let ((base (with-pinned-bytevector nb np (%sdl-GetKeyboardState np))))
          (set! %keyboard-state (cons (cptr-address base) (%read-i32 nb)))
          %keyboard-state))))

;;; (key-pressed? 'w) — whether the key is held down as of the last event poll.
(define (key-pressed? k)
  (unless %initialised (error "sdl3: key-pressed?: SDL is not initialised"))
  (let* ((sc (symbol->scancode k))
         (kb (%keyboard)))
    (and (< sc (cdr kb))
         (not (= 0 (bytevector-u8-ref (peek-bytes (make-cptr (+ (car kb) sc)) 1) 0))))))

;;; ── Mouse ────────────────────────────────────────────────────────────────────

(define %mouse-buttons '((1 . left) (2 . middle) (3 . right) (4 . x1) (5 . x2)))

(define (%button-symbol n)
  (let ((e (assv n %mouse-buttons))) (if e (cdr e) n)))

(define (%buttons-down mask)
  (let loop ((t %mouse-buttons) (acc '()))
    (cond ((null? t) (reverse acc))
          ((not (= 0 (bitwise-and mask (arithmetic-shift 1 (- (car (car t)) 1)))))
           (loop (cdr t) (cons (cdr (car t)) acc)))
          (else (loop (cdr t) acc)))))

;;; (mouse-state) -> (x y buttons) with buttons a list of left middle right x1 x2
(define (mouse-state)
  (let ((xb (make-bytevector 4 0)) (yb (make-bytevector 4 0)))
    (let ((mask (with-pinned-bytevector xb xp
                  (with-pinned-bytevector yb yp
                    (%sdl-GetMouseState xp yp)))))
      (list (%f32-at xb 0) (%f32-at yb 0) (%buttons-down mask)))))

;;; ── Events ───────────────────────────────────────────────────────────────────

(define %mod-table
  '((#x1 . left-shift) (#x2 . right-shift) (#x40 . left-ctrl) (#x80 . right-ctrl)
    (#x100 . left-alt) (#x200 . right-alt) (#x400 . left-gui) (#x800 . right-gui)
    (#x1000 . num-lock) (#x2000 . caps-lock)))

(define (%mods->list m)
  (let loop ((t %mod-table) (acc '()))
    (cond ((null? t) (reverse acc))
          ((not (= 0 (bitwise-and m (car (car t))))) (loop (cdr t) (cons (cdr (car t)) acc)))
          (else (loop (cdr t) acc)))))

;; the number for a name in a (number . name) table
(define (%number-of name table what)
  (let loop ((t table))
    (cond ((null? t) (error (string-append "sdl3: unknown " what ":") name))
          ((eq? (cdr (car t)) name) (car (car t)))
          (else (loop (cdr t))))))

(define %window-kinds
  '((514 . shown) (515 . hidden) (516 . exposed) (517 . moved) (518 . resized)
    (519 . pixel-size-changed) (521 . minimized) (522 . maximized) (523 . restored)
    (524 . mouse-enter) (525 . mouse-leave) (526 . focus-gained) (527 . focus-lost)
    (528 . close-requested)))

(define (%c-string-at addr)
  ;; read the NUL-terminated UTF-8 string at addr: measure it, then copy it once
  (if (= addr 0)
      ""
      (let ((n (%sdl-strlen (make-cptr addr))))
        (if (= n 0) "" (utf8->string (peek-bytes (make-cptr addr) n))))))

;;; Decode a 128-byte SDL_Event buffer into a tagged list.
(define (%decode-event ev)
  (let ((type (%u32 ev 0)))
    (cond
      ((= type 256) (list 'quit))
      ((or (= type 768) (= type 769))
       (list 'key (= type 768) (scancode->symbol (%u32 ev 24)) (%u32 ev 28)
             (%mods->list (%u16 ev 32)) (not (= 0 (%u8 ev 37)))))
      ((= type 771)
       (list 'text-input (%c-string-at (%u64 ev 24))))
      ((= type 1024)
       (list 'mouse-motion (%f32-at ev 28) (%f32-at ev 32) (%f32-at ev 36) (%f32-at ev 40)
             (%buttons-down (%u32 ev 24))))
      ((or (= type 1025) (= type 1026))
       (list 'mouse-button (= type 1025) (%button-symbol (%u8 ev 24))
             (%f32-at ev 28) (%f32-at ev 32) (%u8 ev 26)))
      ((= type 1027)
       (list 'mouse-wheel (%f32-at ev 24) (%f32-at ev 28)))
      ((assv type %window-kinds)
       => (lambda (e) (list 'window (cdr e) (%i32 ev 20) (%i32 ev 24))))
      (else (list 'other type)))))

;;; (sdl-poll-event) -> an event list, or #f when none is waiting.
(define (sdl-poll-event)
  (let ((ev (make-bytevector 128 0)))
    (if (%ok? (with-pinned-bytevector ev p (%sdl-PollEvent p)))
        (%decode-event ev)
        #f)))

;;; (sdl-wait-event timeout-ms) -> an event list, or #f on timeout. A negative
;;; timeout waits forever.
(define (sdl-wait-event timeout-ms)
  (let ((ev (make-bytevector 128 0)))
    (if (%ok? (with-pinned-bytevector ev p (%sdl-WaitEventTimeout p timeout-ms)))
        (%decode-event ev)
        #f)))

(define (sdl-pump-events!) (%sdl-PumpEvents))

;;; ── Pushing events ───────────────────────────────────────────────────────────

(define (%put-u8! bv i v) (bytevector-u8-set! bv i (bitwise-and v 255)))
(define (%put-u16! bv i v) (%put-u8! bv i v) (%put-u8! bv (+ i 1) (arithmetic-shift v -8)))
(define (%put-u32! bv i v) (%put-u16! bv i v) (%put-u16! bv (+ i 2) (arithmetic-shift v -16)))
(define (%put-f32! bv i v)
  (let ((tmp (ffi-struct-make %f32)))
    (ffi-struct-set! %f32 tmp 'v (%real v "sdl-push-event!"))
    (bytevector-copy! bv i tmp 0 4)))

(define (%mods-mask mods)
  (let loop ((m mods) (acc 0))
    (if (null? m)
        acc
        (loop (cdr m) (bitwise-ior acc (%number-of (car m) %mod-table "modifier"))))))

(define (%button-number b)
  (if (exact-integer? b) b (%number-of b %mouse-buttons "mouse button")))

;;; Encode an event list, in the shape sdl-poll-event returns, into a 128-byte buffer.
(define (%encode-event e)
  (let ((ev (make-bytevector 128 0)))
    (unless (pair? e) (error "sdl3: not an event:" e))
    (case (car e)
      ((quit) (%put-u32! ev 0 256))
      ((key)                                   ; (key down? scancode keycode mods repeat?)
       (%put-u32! ev 0 (if (list-ref e 1) 768 769))
       (%put-u32! ev 24 (symbol->scancode (list-ref e 2)))
       (%put-u32! ev 28 (list-ref e 3))
       (%put-u16! ev 32 (%mods-mask (list-ref e 4)))
       (%put-u8! ev 36 (if (list-ref e 1) 1 0))
       (%put-u8! ev 37 (if (list-ref e 5) 1 0)))
      ((mouse-motion)                          ; (mouse-motion x y xrel yrel buttons)
       (%put-u32! ev 0 1024)
       (%put-f32! ev 28 (list-ref e 1)) (%put-f32! ev 32 (list-ref e 2))
       (%put-f32! ev 36 (list-ref e 3)) (%put-f32! ev 40 (list-ref e 4))
       (%put-u32! ev 24 (let loop ((b (list-ref e 5)) (acc 0))
                          (if (null? b)
                              acc
                              (loop (cdr b)
                                    (bitwise-ior acc (arithmetic-shift 1 (- (%button-number (car b)) 1))))))))
      ((mouse-button)                          ; (mouse-button down? button x y clicks)
       (%put-u32! ev 0 (if (list-ref e 1) 1025 1026))
       (%put-u8! ev 24 (%button-number (list-ref e 2)))
       (%put-u8! ev 25 (if (list-ref e 1) 1 0))
       (%put-u8! ev 26 (list-ref e 5))
       (%put-f32! ev 28 (list-ref e 3)) (%put-f32! ev 32 (list-ref e 4)))
      ((mouse-wheel)                           ; (mouse-wheel x y)
       (%put-u32! ev 0 1027)
       (%put-f32! ev 24 (list-ref e 1)) (%put-f32! ev 28 (list-ref e 2)))
      ((window)                                ; (window kind data1 data2)
       (let ((k (%number-of (list-ref e 1) %window-kinds "window event")))
         (%put-u32! ev 0 k)
         (%put-u32! ev 20 (list-ref e 2))
         (%put-u32! ev 24 (list-ref e 3))))
      (else (error "sdl3: cannot push this kind of event:" (car e))))
    ev))

;;; (sdl-push-event! event) — queue an event, in the same list shape sdl-poll-event
;;; returns, as if it came from the system. Handy for tests and for a quit button.
;;; SDL does not promise that the very next sdl-poll-event returns it; use
;;; sdl-wait-event if you need it straight away.
;;; Kinds: quit key mouse-motion mouse-button mouse-wheel window.
(define (sdl-push-event! e)
  (let ((ev (%encode-event e)))
    (%check (with-pinned-bytevector ev p (%sdl-PushEvent p)) "SDL_PushEvent")))

(define (sdl-text-input-start! window)
  (%check (%sdl-StartTextInput (%live-window window)) "SDL_StartTextInput"))
(define (sdl-text-input-stop! window)
  (%check (%sdl-StopTextInput (%live-window window)) "SDL_StopTextInput"))

))
