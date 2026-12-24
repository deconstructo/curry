# Text-to-speech with Piper: installing, speaking, and adding voices

This guide takes you from nothing to speech with curry's `'piper` backend:
installing `libpiper` and a curry that uses it, downloading voices, speaking
and saving audio through `(curry tts)`, choosing one speaker from a voice
that has several, and testing the installation.

For the full API, see [`module-tts.md`](../reference/module-tts.md) (the
`(curry tts)` layer that works with every backend) and
[`module-piper.md`](../reference/module-piper.md) (the low-level
`(curry piper)` procedures).

---

## What Piper is, and why it needs an extra step

`(curry tts)` has three backends:

| Backend | What it uses | Installed with curry? |
|---|---|---|
| `'macos-say` | macOS's `say` command | Yes (macOS only) |
| `'espeak-ng` | the `espeak-ng` or `espeak` command | Yes; install `espeak-ng` itself from your package manager |
| `'piper` | [Piper](https://github.com/OHF-Voice/piper1-gpl), a neural speech engine, through `libpiper` | No: needs `libpiper` and `-DBUILD_MODULE_PIPER=ON` |

The first two run a command for each utterance. Piper is a C module,
`(curry piper)`, that loads a neural voice model and sends the audio
straight to the sound device. It sounds much more natural than `espeak-ng`,
but it needs `libpiper`, which no Linux distribution and no Homebrew core
formula provides. curry's own Homebrew tap has a formula for it, so on macOS
it is one command; on Linux you build it from source once.

## Part 1: Install

### macOS with Homebrew (recommended)

To install a released curry with Piper:

```bash
brew tap deconstructo/curry https://github.com/deconstructo/curry
brew install deconstructo/curry/curry --with-piper
```

`--with-piper` installs the tap's `libpiper` formula first. You can combine
it with the other options, for example `--with-qt6 --with-piper`. The
formula needs network access while it builds, because `libpiper`'s own build
downloads `onnxruntime` and `espeak-ng`.

If you already have curry installed without Piper, run
`brew reinstall deconstructo/curry/curry --with-piper`.

### macOS: your own build of curry, with Homebrew's libpiper

When you build curry from a source tree, you can still let Homebrew build
`libpiper`:

```bash
brew install deconstructo/curry/libpiper
cmake -B build -DCMAKE_BUILD_TYPE=Debug \
  -DBUILD_MODULE_PIPER=ON \
  -DPIPER_ROOT="$(brew --prefix libpiper)"
cmake --build build -j$(sysctl -n hw.logicalcpu)
```

Playback on macOS uses CoreAudio's `AudioQueue`, which is part of the
system. Nothing else is needed.

### Linux: build libpiper from source

No Linux distribution packages `libpiper`, so you build it once from
source. Its CMake build downloads the `onnxruntime` libraries and builds
`espeak-ng` itself; you do not install either. The steps below were tested
on 2026-12-24, on arm64, on each distribution in the table.

| Distribution | Works? | Note |
|---|---|---|
| Debian 13, Ubuntu 24.04 | Yes | Everything from the distribution's packages |
| Debian 12 | Yes | `libpiper` needs CMake 3.26 or newer: install `cmake` from `bookworm-backports` (step 1) |
| Ubuntu 22.04 | Not yet | Needs a newer CMake (step 1), and curry itself does not build with Ubuntu 22.04's Boehm GC 8.0 until [#935](https://github.com/deconstructo/curry/issues/935) is fixed |
| RHEL, Rocky, Alma Linux 9; CentOS Stream 9 | Not yet | Needs the CRB repository (step 1); same Boehm GC problem as Ubuntu 22.04 ([#935](https://github.com/deconstructo/curry/issues/935)) |
| RHEL, Rocky, Alma Linux 8 | No | Its Boehm GC 7.6 is too old for curry |
| Fedora | Not tested | Same packages as RHEL 9, without CRB |

With the Boehm GC problem worked around, Ubuntu 22.04 and Rocky Linux 9
passed every Piper test, so only that fix is missing.

#### 1. Install the build tools and libraries

These are curry's own requirements plus what `libpiper` needs (`git`, a C++
compiler) and ALSA, which speaking through the speakers needs. Install ALSA
**before** you configure curry: CMake remembers the result of its search.

Debian 13, Ubuntu 24.04:

```bash
sudo apt install build-essential cmake git pkg-config \
  libgc-dev libgmp-dev libmpfr-dev libssl-dev libsqlite3-dev libasound2-dev
```

Debian 12: the same, but take CMake from backports:

```bash
echo "deb http://deb.debian.org/debian bookworm-backports main" \
  | sudo tee /etc/apt/sources.list.d/backports.list
sudo apt update
sudo apt install build-essential git pkg-config \
  libgc-dev libgmp-dev libmpfr-dev libssl-dev libsqlite3-dev libasound2-dev
sudo apt install -t bookworm-backports cmake
```

Ubuntu 22.04: the same packages as Ubuntu 24.04, with CMake from Kitware's
repository:

```bash
sudo apt install ca-certificates gpg wget
wget -qO- https://apt.kitware.com/keys/kitware-archive-latest.asc \
  | sudo gpg --dearmor -o /usr/share/keyrings/kitware-archive-keyring.gpg
echo "deb [signed-by=/usr/share/keyrings/kitware-archive-keyring.gpg] https://apt.kitware.com/ubuntu/ jammy main" \
  | sudo tee /etc/apt/sources.list.d/kitware.list
sudo apt update
sudo apt install build-essential cmake git pkg-config \
  libgc-dev libgmp-dev libmpfr-dev libssl-dev libsqlite3-dev libasound2-dev
```

RHEL, Rocky, Alma Linux 9 (on RHEL itself, enable CRB with
`sudo subscription-manager repos --enable codeready-builder-for-rhel-9-$(arch)-rpms`):

```bash
sudo dnf install dnf-plugins-core
sudo dnf config-manager --set-enabled crb
sudo dnf install gcc gcc-c++ make cmake git pkgconfig \
  gc-devel gmp-devel mpfr-devel openssl-devel sqlite-devel alsa-lib-devel
```

Without ALSA, curry's configure step prints a warning and still builds the
module. Saving to a WAV file works; speaking aloud raises an error.

#### 2. Build and install libpiper

Install it to `/usr/local`. With that prefix, `(curry tts piper)` finds
libpiper's `espeak-ng-data` by itself, and nothing depends on the build
directory afterwards. Use the same version as the Homebrew formula:

```bash
git clone --branch v1.7.0 https://github.com/OHF-Voice/piper1-gpl
cd piper1-gpl/libpiper
cmake -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr/local
cmake --build build -j$(nproc)
sudo cmake --install build
```

Clone into a short path, such as your home directory. espeak-ng keeps its
install path in a 160-byte buffer, and a very long build path makes its
build fail.

#### 3. Register libpiper with the dynamic linker

`libpiper.so` needs `libonnxruntime.so.1`, which is installed next to it,
but the installed `libpiper.so` has no search path of its own. Without this
step curry builds, but `(import (curry piper))` fails with
`libonnxruntime.so.1: cannot open shared object file`
([#936](https://github.com/deconstructo/curry/issues/936)).

```bash
dirname "$(find /usr/local/lib /usr/local/lib64 -name libpiper.so 2>/dev/null | head -1)" \
  | sudo tee /etc/ld.so.conf.d/libpiper.conf
sudo ldconfig
ldconfig -p | grep -E 'libpiper|libonnxruntime'     # both should be listed
```

The directory is `/usr/local/lib` on Debian and Ubuntu, and
`/usr/local/lib64` on RHEL and its relatives.

#### 4. Build curry

```bash
cd /path/to/curry
cmake -B build -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_MODULE_PIPER=ON -DPIPER_ROOT=/usr/local
cmake --build build -j$(nproc)
```

The configure output should include
`Piper: ALSA found -- piper-speak-async (direct-to-speaker) enabled`. If
CMake cannot find `piper.h`, `libpiper` or `libonnxruntime`, configuration
stops with an error; it never leaves the module out without telling you.

To install curry as well, run `sudo cmake --install build`. The installed
curry loads Piper through the same `ldconfig` entry.

### macOS without Homebrew

This has not been tested. Build libpiper as in Linux step 2, then configure
curry with `-DBUILD_MODULE_PIPER=ON -DPIPER_ROOT=<prefix>`. macOS has no
`ldconfig`, and libpiper's own build gives `libpiper.dylib` and the
onnxruntime library `@rpath`-relative names, so loading the module can fail
with `no LC_RPATH's found`. The Homebrew formula (`Formula/libpiper.rb`)
fixes this with `install_name_tool`; see its comments for the commands. The
Homebrew route above is simpler.

If you used a prefix other than `/usr/local`, also tell `(curry tts piper)`
where the espeak data is:

```scheme
(current-piper-espeak-data-path "/your/prefix/share/espeak-ng-data")
```

### Check the installation

```bash
curry -e '(import (curry piper)) (display (piper-version)) (newline)'
```

Use `./build/curry` instead of `curry` to check your own build. This prints
the `libpiper` version, for example `1.7.0`. If curry was built without
Piper, the import fails because the library `(curry piper)` does not exist.

## Part 2: Get a voice

A Piper voice is two files that must be in the same directory:
`<name>.onnx` (the model) and `<name>.onnx.json` (its settings: sample rate,
phonemes, speakers). Names have the form
`<language>_<REGION>-<name>-<quality>`, for example `en_GB-alan-medium` or
`de_DE-thorsten-high`. The quality levels are `x_low`, `low`, `medium` and
`high`; higher quality means a larger file and more CPU time.

All voices are published at
[`rhasspy/piper-voices`](https://huggingface.co/rhasspy/piper-voices) on
Hugging Face, with sound samples. `voices.json` in that repository lists
every voice.

### Download with curl (no Python needed)

Each file's address follows this pattern:

```
https://huggingface.co/rhasspy/piper-voices/resolve/main/<family>/<lang_REGION>/<name>/<quality>/<voice>.onnx
```

For `en_GB-alan-medium`, `<family>` is `en`, `<lang_REGION>` is `en_GB`,
`<name>` is `alan` and `<quality>` is `medium`:

```bash
mkdir -p ~/piper-voices && cd ~/piper-voices
base=https://huggingface.co/rhasspy/piper-voices/resolve/main/en/en_GB/alan/medium
curl -fLO "$base/en_GB-alan-medium.onnx"
curl -fLO "$base/en_GB-alan-medium.onnx.json"
```

### Download with Piper's Python tool

Piper's own downloader does the same. It needs Python only for the download;
curry never uses Python. On macOS, Homebrew's Python refuses
`pip install` outside a virtual environment, so make one:

```bash
python3 -m venv ~/.venvs/piper
~/.venvs/piper/bin/pip install piper-tts
~/.venvs/piper/bin/python -m piper.download_voices                 # list voices
~/.venvs/piper/bin/python -m piper.download_voices --data-dir ~/piper-voices en_GB-alan-medium
```

### Tell curry where the voices are

`current-piper-voice-dir` is a parameter. Its default is the directory curry
was started in, which is the same default Piper itself uses. Set it to your
voice directory:

```scheme
(import (curry tts) (curry tts piper))
(current-piper-voice-dir "/Users/me/piper-voices")   ; an absolute path; ~ is not expanded
(tts-voices #:backend 'piper)
; => (("en_GB-alan-medium" . #f))
```

A voice's name is its file name without `.onnx`. The locale is `#f` for
Piper voices, because curry does not read it from the `.onnx.json` file.
So `current-tts-language` cannot choose a Piper voice; give `#:voice` or set
`current-tts-voice` instead
([#934](https://github.com/deconstructo/curry/issues/934)).

## Part 3: Speak

```scheme
(import (curry tts) (curry tts piper))
(current-piper-voice-dir "/Users/me/piper-voices")

;; Speak, and wait until it has finished
(tts-speak "Hello from piper" #:backend 'piper #:voice "en_GB-alan-medium")

;; Write a WAV file (16-bit PCM, mono) and play nothing
(tts-save "Hello from piper" "greeting.wav"
          #:backend 'piper #:voice "en_GB-alan-medium")

;; Start speaking and return at once; stop early if you want
(define h (tts-speak-async "A long paragraph..." #:backend 'piper
                            #:voice "en_GB-alan-medium"))
(tts-speaking? h)   ; => #t
(tts-stop h)
(tts-wait h)
```

To make Piper and one voice the default, so that you need no keywords:

```scheme
(current-tts-backend 'piper)
(current-tts-voice "en_GB-alan-medium")
(tts-speak "No keywords needed now")
```

If you give no voice at all, the Piper backend uses the first `.onnx` file
it finds in the voice directory.

Things that work differently from the other backends:

- **Loading a voice takes time.** The first use of a voice loads its model,
  which can be 60 MB or more. The backend keeps each loaded voice in memory
  for the rest of the session, so later calls start at once. In a script
  that speaks only once, most of the time is the loading.
- **`#:rate` is approximate.** Piper has no words-per-minute setting; it has
  a speed factor (`length_scale`; 0.5 is twice as fast). curry converts a
  rate by taking 150 words per minute as normal speed. Leave `#:rate` unset
  to use the voice's own speed.
- **Pronunciation comes from espeak-ng.** Piper turns text into phonemes with
  espeak-ng's rules for the language named in the voice's `.onnx.json`, then
  the model turns the phonemes into sound. A word that espeak-ng pronounces
  wrongly will also be wrong in Piper.

## Part 4: Voices with several speakers

Some voices contain many speakers in one model. For example,
`en_GB-vctk-medium` has 109 speakers with different accents, from the VCTK
corpus. `(curry tts)` has no `#:speaker` option, so choose the speaker with
the low-level `(curry piper)` procedures.

A speaker is given by a **number**. The `.onnx.json` file maps speaker
names to numbers in `speaker_id_map`. The numbers are not in the same order
as the names, so look the number up; do not count:

```bash
python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["speaker_id_map"]["p245"])' \
  ~/piper-voices/en_GB-vctk-medium.onnx.json
# => 97
```

Then:

```scheme
(import (curry piper) (curry tts piper))

(define synth
  (piper-create "/Users/me/piper-voices/en_GB-vctk-medium.onnx"
                #f                                  ; settings file: <model>.onnx.json
                (current-piper-espeak-data-path)))  ; see the warning below

(piper-wait (piper-speak-async synth "Hello from Dublin." 97 #f))  ; speaker 97 = p245
(piper-save synth "Hello from Dublin." "dublin.wav" 97 #f)
(piper-free! synth)
```

The last argument of `piper-speak-async` and `piper-save` is the speed
factor; `#f` means the voice's own speed.

**Always pass an espeak-ng data directory to `piper-create`.** If you pass
`#f`, `libpiper` uses a directory that was fixed when it was compiled. For a
Homebrew `libpiper`, that is a temporary build directory which no longer
exists, and espeak-ng then ends the whole process with
`Error processing file '…/phontab'`; `guard` cannot catch this
([#933](https://github.com/deconstructo/curry/issues/933)). Importing
`(curry tts piper)` gives you `current-piper-espeak-data-path`, which finds
the installed directory.

**Always call `piper-free!` on a synth you made with `piper-create`.** See
[Troubleshooting](#troubleshooting) for what happens if you do not.

## Part 5: Test the installation

curry's test suite has `tests/piper_tests.scm` (only when curry was built
with `-DBUILD_MODULE_PIPER=ON`) and `tests/tts_tests.scm`:

```bash
ctest --test-dir build -R 'piper|tts' --output-on-failure
```

The live part of `piper_tests.scm` (save a WAV file, speak, stop) runs only
when it finds a voice in `current-piper-voice-dir`. Under ctest that is
`build/tests`, which normally has none, so the live tests are skipped and
the output says `SKIP: piper backend not available`. The suite still
passes. To run the live tests, run the suite from your voice directory:

```bash
cd ~/piper-voices
CURRY_MODULE_PATH=/path/to/curry/build/mods \
  /path/to/curry/build/curry --clear-cache /path/to/curry/tests/piper_tests.scm
```

or link a voice into `build/tests` and run ctest again. The `piper` source
tree has a very small model, `piper1-gpl/tests/test_voice.onnx`, that is
enough for these tests; it does not produce real speech.

## Troubleshooting

**`tts: no piper voices found in <dir>`**: `current-piper-voice-dir` points
to a directory without `.onnx` files. Download a voice (Part 2) or set the
parameter.

**`tts: no such piper voice: <name>`** or an unknown-voice error: there is
no `<name>.onnx` in the voice directory. Names are compared exactly,
including upper and lower case.

**The process ends with `Error processing file '…/espeak-ng-data/phontab'`**:
`piper-create` was given `#f` as its espeak-ng data directory, or the
directory is wrong. See Part 4. `(curry tts piper)` searches these
directories, in this order, when it is imported, and uses the first one that
exists:

1. `/opt/homebrew/opt/libpiper/share/espeak-ng-data` (Homebrew `libpiper`)
2. `/opt/homebrew/share/espeak-ng-data`
3. `/usr/local/share/espeak-ng-data`
4. `/usr/share/espeak-ng-data`

If your data is elsewhere, set it before you speak:
`(current-piper-espeak-data-path "/path/to/espeak-ng-data")`. The directory
must contain `phontab`. Data from a different espeak-ng version than the one
`libpiper` was built with may not work; the data `libpiper` installs is the
safe choice.

**`libonnxruntime.so.1: cannot open shared object file` (Linux)**: the
dynamic linker does not know libpiper's directory. Do Linux step 3
(`ldconfig`) in Part 1.

**Speaking raises an error but `tts-save` works (Linux)**: curry was
configured without ALSA. Install `libasound2-dev` or `alsa-lib-devel`, then
delete `build/CMakeCache.txt`, configure and build again.

**The process aborts (`SIGABRT`) when it exits**: a synth made with
`piper-create` was not freed with `piper-free!`. `onnxruntime` aborts at
exit if a synth is still open. `(curry piper)` frees any open synth at exit
to prevent this, so it should not happen; if it does, add the missing
`piper-free!`. Synths that `(curry tts piper)` keeps in its cache are
handled for you.

**`(import (curry piper))` fails: library not found**: this curry was built
without Piper. Check with
`grep BUILD_MODULE_PIPER build/CMakeCache.txt`, or for Homebrew, install
again with `--with-piper` (Part 1).

## See also

- [`module-tts.md`](../reference/module-tts.md): the `(curry tts)` API
- [`module-piper.md`](../reference/module-piper.md): the `(curry piper)` API, and how the module handles threads and memory
- [`module-ffi.md`](../reference/module-ffi.md): why Piper is a C module and not built on `(curry ffi)`
