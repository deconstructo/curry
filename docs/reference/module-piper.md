# Module: `(curry piper)`

*unreleased*

Native bindings to [Piper](https://github.com/OHF-Voice/piper1-gpl) (`libpiper`), a neural text-to-speech engine — wired into `(curry tts)` as the `'piper` backend (`(curry tts piper)`). Unlike `(curry tts)`'s other two backends (`'macos-say`, `'espeak-ng`, both plain command-line tools spawned through `(curry posix)`), this is a real C module: `libpiper`'s own C API streams synthesized audio in chunks via structs with raw `float*` sample arrays (`piper_audio_chunk`), which is exactly the "deep struct traversal" case `docs/reference/module-ffi.md` itself says to write a C module for rather than force through the generic FFI layer.

## Why a C module, not FFI

`(curry ffi)` is for simple scalar-in/scalar-out calls with no struct traversal. `libpiper` needs:
- `piper_synthesize_next` filling a 9-field struct per call (sample data, phoneme alignment arrays, an `is_last` flag) in a streaming loop until synthesis is done.
- `piper_default_synthesize_options`/`piper_create_with_options` passing structs by value/pointer, one of them a versioned struct (`struct_size` field).

Building this through curry's generic FFI primitives (`peek-bytes`, pinned bytevectors, manual struct-offset arithmetic) would be slower, harder to get right, and harder to review than a real C module wrapping the same six functions directly.

## Install

The [Piper guide](../guides/tts-piper.md) has the full steps. In short:

- **macOS, Homebrew:** `brew install deconstructo/curry/curry --with-piper`
  (after `brew tap deconstructo/curry https://github.com/deconstructo/curry`).
  For your own build of curry, `brew install deconstructo/curry/libpiper`, then
  configure with `-DBUILD_MODULE_PIPER=ON -DPIPER_ROOT="$(brew --prefix libpiper)"`.
- **Linux:** build `libpiper` from [source](https://github.com/OHF-Voice/piper1-gpl)
  (needs CMake 3.26 or newer; its build downloads `onnxruntime` and builds
  `espeak-ng` itself) and install it to `/usr/local`; register its library
  directory with `ldconfig`, or the module fails to load with
  `libonnxruntime.so.1: cannot open shared object file` ([#936](https://github.com/deconstructo/curry/issues/936));
  then configure curry with `-DBUILD_MODULE_PIPER=ON -DPIPER_ROOT=/usr/local`.
  The guide has the commands for Debian, Ubuntu and RHEL/Rocky/Alma, and
  which releases work.

`PIPER_ROOT` is only a search hint (`find_path`/`find_library` `HINTS`); leave it out if `libpiper` is in a standard prefix. If `piper.h`, `libpiper` or `libonnxruntime` cannot be found, configuration stops with an error instead of leaving the module out.

**Linux:** playback through the speakers (`tts-speak`, `piper-speak-async`) needs ALSA (`libasound2-dev` on Debian/Ubuntu, `alsa-lib-devel` on Fedora). Without it, configuration prints a warning, `piper-save` still works, and `piper-speak-async` raises an error.

**macOS:** playback uses CoreAudio's `AudioQueue`, which is part of the system.

## Voice models

A voice is a `<name>.onnx` model and its `<name>.onnx.json` settings file, in the same directory. Download them from [`rhasspy/piper-voices`](https://huggingface.co/rhasspy/piper-voices) with `curl`, or with Piper's Python downloader; the [guide](../guides/tts-piper.md#part-2-get-a-voice) shows both. curry itself never uses Python.

`(current-piper-voice-dir)`, a parameter exported by `(curry tts piper)`, is where the `tts` backend looks for voices. Its default is the current directory when the library is imported, which is also Piper's own default.

## Import

```scheme
(import (curry piper))          ; low-level primitives
(import (curry tts piper))      ; registers 'piper into (curry tts)'s backend table
(import (curry tts))            ; then use tts-speak/tts-save/etc. with #:backend 'piper
```

`(curry tts)` does **not** unconditionally import `(curry tts piper)` the way it does the macOS/espeak-ng backends, since this library may not exist at all depending on how curry was built — `(import (curry tts piper))` explicitly is what registers it (see `(curry tts)`'s own doc for the registry design this required).

```scheme
(import (curry tts) (curry tts piper))
(current-piper-voice-dir "/home/me/piper-voices")
(tts-speak "hello from piper" #:backend 'piper #:voice "en_US-lessac-medium")
```

## Low-level API (`(curry piper)`)

```scheme
(piper-create model-path config-path-or-#f espeak-data-path-or-#f) -> synth
(piper-synth? v) -> bool
(piper-free! synth) -> void
(piper-version) -> string

(piper-speak-async synth text speaker-id-or-#f length-scale-or-#f) -> handle
(piper-handle? v) -> bool
(piper-wait h) -> void       ; blocks until playback finishes
(piper-stop! h) -> void      ; cooperative -- signals the playback loop to stop
                              ; between chunks, doesn't forcibly kill anything
(piper-alive? h) -> bool

(piper-save synth text path speaker-id-or-#f length-scale-or-#f) -> void  ; blocking
```

Arguments:

- `model-path`: the `.onnx` file. An error is raised if it does not exist.
- `config-path-or-#f`: the `.onnx.json` file; `#f` means `<model-path>.json`.
- `espeak-data-path-or-#f`: the `espeak-ng-data` directory. **Do not pass `#f`.** `libpiper` then uses a directory fixed when it was compiled, which for a Homebrew `libpiper` is a deleted build directory, and espeak-ng ends the whole process (`guard` cannot catch it; [#933](https://github.com/deconstructo/curry/issues/933)). Pass `(current-piper-espeak-data-path)` from `(curry tts piper)`, which finds the installed directory.
- `speaker-id-or-#f`: for a voice with several speakers, the number from `speaker_id_map` in the `.onnx.json` file (not the speaker's position in that list). `#f` means speaker 0.
- `length-scale-or-#f`: speed factor; 0.5 is twice as fast, 2.0 half as fast. `#f` means the voice's own value.

`piper-speak-async` synthesizes on a background thread and feeds each audio chunk directly to the platform's audio output device as it's produced (CoreAudio `AudioQueue` on macOS, ALSA on Linux) — no temp file, no external player process. `piper-save` writes a 16-bit PCM WAV file instead, blocking, no audio device involved.

A `piper-speak-async` handle stays valid indefinitely after `piper-wait` returns — same as a `(curry posix)` process handle staying valid after `process-wait`, which is exactly the behavior `(curry tts)`'s own `tts-stop`/`tts-wait`/`tts-speaking?` dispatch relies on (it calls all three on the same handle in sequence for every backend, piper included). There is no `piper-handle-free!`: handles are reclaimed automatically at process exit instead, so ordinary use never needs to think about it. (An earlier version of this module freed the handle's backing struct inside `piper-wait` itself; that broke the exact `tts-stop`+`tts-wait`+`tts-speaking?` sequence above with a use-after-free, caught by `piper_tests.scm`, and was replaced with exit-time reclamation instead.)

**`piper-synth`, by contrast, still needs an explicit `piper-free!`** — the same "must be released, no GC finalizer" contract as before. Skipping it isn't just a leak, either: `libpiper` depends on `onnxruntime`, whose process-global `OrtEnv` singleton crashes the whole process (`SIGABRT`) at exit if any `piper_synthesizer` is still alive when its own static destructor runs. This module backstops that with an `atexit()`-registered sweep that force-frees any synth (and any finished playback handle) still outstanding, so forgetting `piper-free!`/`piper-wait` degrades to an ordinary leak instead of a guaranteed crash — but calling `piper-free!` promptly is still the correct, recommended usage.

### Threading and GC safety

The background thread `piper-speak-async` spawns never constructs a `curry_val` or touches any GC-heap pointer — the text is copied with `strdup` (not borrowed via `curry_string`'s GC-heap pointer) before the thread starts, so the thread has no dependency on curry's GC being aware of it at all (unlike e.g. `modules/mcp/mcp.c`'s per-connection threads, which *do* construct `curry_val`s off the main thread and therefore *do* need `gc_register_thread()`). Everything the background thread produces for the calling thread to read (`done`/`stop_requested`/error state) is plain C state behind a mutex; `piper-wait`/`piper-alive?` only ever build `curry_val`s back on the calling (VM) thread, after reading that state.

## `(curry tts piper)` — the `(curry tts)` backend

Registers `'piper` into `(curry tts)`'s backend table as a side effect of being imported (see above). Two real differences from `'macos-say`/`'espeak-ng`, both consequences of Piper being a neural model loaded from a file rather than a system command:

- **`#:voice`** means an `.onnx` model file's basename (e.g. `"en_US-lessac-medium"`), discovered by listing `(current-piper-voice-dir)` for `*.onnx` files — there's no runtime "list installed voices" command the way `espeak-ng --voices` gives one. `tts-voices #:backend 'piper` returns `(name . #f)` pairs (no locale metadata available without parsing each voice's own `.onnx.json` config). Loaded synthesizers are cached by voice name, since reloading an ONNX model on every `tts-speak` call would be real, avoidable cost the other two backends don't have (spawning `say`/`espeak-ng` fresh each call is cheap by comparison).
- **`#:rate`** (words per minute, same unit as the other two backends) has no native Piper equivalent — Piper's own knob is `length_scale`, a speed *multiplier* (0.5 = twice as fast). `(curry tts piper)` converts using a fixed reference-WPM constant (150), which is necessarily a heuristic, not an exact WPM the way it genuinely is for `say`/`espeak-ng`.

`tts-speak`/`tts-wait`/`tts-stop`/`tts-speaking?` all work identically to the other two backends despite `piper-speak-async`'s handle not being a real OS process — `(curry tts)`'s own dispatch checks `process-handle?` first (the common case, unchanged for `'macos-say`/`'espeak-ng`), falling back to whichever registered backend's own `handle?` predicate recognizes the handle otherwise.

## See also

- [`tts-piper.md`](../guides/tts-piper.md) — narrative walkthrough: building on macOS/Linux, speaking, sourcing and adding voices
- [`module-tts.md`](module-tts.md) — the full `(curry tts)` API this backend plugs into
- [`module-ffi.md`](module-ffi.md) — "When to use the FFI vs writing a C module," the design question this whole module answers
