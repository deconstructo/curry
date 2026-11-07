# Module: (curry sdl3)

Windows, 2D rendering, events and input through [SDL3](https://libsdl.org), written in Scheme on top of `(curry ffi)`.

It is a port of the shape of Ryan McKay-Fleming's [racket-sdl3](https://github.com/rmckayfleming/racket-sdl3) (MIT licence): the same SDL3 functions, with symbols for flags and keys and records for handles. It is one idiomatic layer, not a 1:1 copy of the C API and not a copy of the Racket code, which relies on Racket's custodians and struct matching.

**Phase 1 only.** Done: initialisation, windows, the 2D renderer (colours, blending, rectangles, lines, points, debug text), events, keyboard and mouse state, timing. Not ported yet: textures and surfaces, audio, gamepads and joysticks, clipboard, dialogs, and SDL3_image / SDL3_ttf. SDL's GPU API is left out on purpose; `(curry qt6)` already has the `gpu-*` layer.

## Requirements

SDL3 3.2 or later on the running machine; an older library is refused at import. It is loaded when you `import` the module, not linked at build time, so the only build flag is `BUILD_FFI=ON`.

```bash
brew install sdl3                 # macOS
apt install libsdl3-dev           # Debian/Ubuntu, where the package exists
dnf install SDL3-devel            # Fedora
```

Set `SDL3_LIBRARY` to a full path to use a copy in another place. If no copy is found, `import` fails with a message that says so.

## Quick start

```scheme
(import (scheme base) (curry sdl3))

(call-with-sdl '(video)
  (lambda ()
    (let* ((win (make-sdl-window "hello" 640 480))
           (ren (make-sdl-renderer win)))
      (let loop ()
        (let ((e (sdl-poll-event)))
          (cond ((and e (eq? (car e) 'quit)) 'done)
                (else
                 (render-color-set! ren 20 20 40)
                 (render-clear! ren)
                 (render-color-set! ren 255 200 0)
                 (render-fill-rect! ren 100 100 200 120)
                 (render-present! ren)
                 (loop))))))))
```

A longer example is `examples/sdl3-demo.scm`.

Call everything from the main thread. SDL requires that on macOS.

## Initialisation

### `(sdl-init! [flags])`
`flags` is a symbol or a list from `audio video joystick haptic gamepad events sensor camera`. The default is `(video)`. Raises on failure with SDL's own message.

### `(sdl-quit!)`
### `(call-with-sdl flags proc)`
Initialise, call `proc`, and always quit, including when `proc` raises.

### `(sdl-version)` → `(major minor patch)`
### `(sdl-error)` → *string*
SDL's last error message.

## Windows

### `(make-sdl-window title width height [flags])`
`flags` is a symbol or a list from `fullscreen opengl hidden borderless resizable minimized maximized mouse-grabbed high-pixel-density always-on-top vulkan metal transparent`.

### `(sdl-window? x)` · `(sdl-window-destroy! w)`
Destroying twice is harmless. Using a destroyed window raises. Destroying a window also kills its renderer, and `sdl-quit!` kills every window and renderer made before it; using one afterwards raises and never reaches SDL.

### `(sdl-window-title-set! w title)`
### `(sdl-window-size w)` → `(width height)`
### `(sdl-window-size-set! w width height)`

## Renderer

### `(make-sdl-renderer window)` · `(sdl-renderer? x)` · `(sdl-renderer-destroy! r)`
Destroy the renderer before its window.

### `(render-color-set! r red green blue [alpha])`
Each component is an exact integer 0 to 255. Alpha defaults to 255.

### `(render-blend-mode-set! r mode)`
`mode` is one of `none blend add mod mul`.

### `(render-vsync-set! r on?)`
### `(render-clear! r)` · `(render-present! r)`
### `(render-point! r x y)`
### `(render-line! r x1 y1 x2 y2)`
### `(render-polyline! r points)`
`points` is a list of `(x . y)` pairs; every pair is checked before anything is drawn.

### `(render-rect! r x y w h)` · `(render-fill-rect! r x y w h)`
### `(render-text! r x y string)`
SDL's built-in 8×8 font. ASCII only. For other text you need SDL3_ttf, which is not ported yet.

### `(render-output-size r)` → `(width height)`
Pixels, which can differ from the window size on a high-density display.

Coordinates are any real numbers. A value that is not a number raises.

## Events

An event is a tagged list:

| Event | Shape |
|---|---|
| quit | `(quit)` |
| key | `(key down? key-name key-code mods repeat?)` |
| text | `(text-input "string")` |
| mouse moved | `(mouse-motion x y xrel yrel buttons)` |
| mouse button | `(mouse-button down? button x y clicks)` |
| mouse wheel | `(mouse-wheel x y)` |
| window | `(window kind data1 data2)` |
| anything else | `(other type-number)` |

`mods` is a list from `left-shift right-shift left-ctrl right-ctrl left-alt right-alt left-gui right-gui num-lock caps-lock`. `button` is `left middle right x1 x2`. `kind` is one of `shown hidden exposed moved resized pixel-size-changed minimized maximized restored mouse-enter mouse-leave focus-gained focus-lost close-requested`.

The tagged lists work with `case` on the head and with `(curry matchable)`.

### `(sdl-poll-event)` → *event* or `#f`
### `(sdl-wait-event timeout-ms)` → *event* or `#f`
Waits up to the timeout; a negative timeout waits for ever.

### `(sdl-pump-events!)`
### `(sdl-push-event! event)`
Queue an event, in the same shape `sdl-poll-event` returns. Supported: `quit key mouse-motion mouse-button mouse-wheel window`. SDL does not promise that the very next `sdl-poll-event` returns it; this shows up even in a plain C program. Use `sdl-wait-event` when you need it straight away.

### `(sdl-text-input-start! window)` · `(sdl-text-input-stop! window)`
Turn on or off `text-input` events.

## Keys and mouse

Keys are named by physical position (SDL scancodes), so `w` is the same key on every keyboard layout:

- letters `a` to `z`, digits `digit-0` to `digit-9`
- `return escape backspace tab space`, `minus equals left-bracket right-bracket backslash semicolon apostrophe grave comma period slash`
- arrows `up down left right`, `home end page-up page-down insert delete`, `f1` to `f12`
- `left-shift right-shift left-ctrl right-ctrl left-alt right-alt left-gui right-gui`, `caps-lock print-screen keypad-enter`

A key with no name is given as its scancode number.

### `(key-pressed? key)`
Whether the key is held, as of the last event poll. Raises when SDL is not initialised. `key` is a name or a scancode number.
### `(symbol->scancode key)` · `(scancode->symbol n)`
### `(mouse-state)` → `(x y buttons)`
`buttons` is a list from `left middle right x1 x2`.

## Timing

### `(sdl-ticks)` → milliseconds since SDL started
### `(sdl-ticks-ns)` → nanoseconds
### `(sdl-delay! ms)`

## Limits

- Event fields are read as little-endian, which is every platform SDL3 runs on today.
- `(curry ffi)` has no 8 or 16 bit types, so SDL's one-byte `bool` returns are read as a 32 bit integer and masked to the low byte.
- `sdl-push-event!` cannot send `text-input` events.
- Tested on SDL 3.4.20 on macOS with SDL's dummy video driver. Linux and a real display were not tested.

## Tests

`tests/sdl3_tests.scm` runs on SDL's `dummy` video driver, so it needs no display (`SDL_VIDEODRIVER=dummy`, set by ctest). It skips with a message when SDL3 is not installed.
