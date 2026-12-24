# Building curry

## Packaging an external dependency

When a build option needs a library that isn't in Homebrew/apt (conda-forge-only, GitHub-only, no distro package, etc.), default to writing a tap-local Homebrew formula that builds it from source (`Formula/libpiper.rb`, `Formula/xeus.rb`, `Formula/xeus-zmq.rb` are worked examples) rather than reaching for a second package manager (conda/mamba/pip/etc.). A formula that just runs the library's own `cmake`/`make`/`configure` against a tarball isn't exotic — most C/C++ libraries build the same way no matter which package manager fronts them. Reach for a second package manager only when the dependency genuinely can't be built this way. (The Jupyter kernel's `xeus`/`xeus-zmq` were originally documented as needing micromamba for exactly this reason — nothing about them actually required conda-forge, a tap-local formula works fine; see `docs/reference/jupyter-kernel.md`'s Method A vs Method B.)

## Build

```bash
# Configure (Debug)
cmake -B build -DCMAKE_BUILD_TYPE=Debug

# Configure with every optional module needing nothing beyond a brew/apt
# package (see Dependencies below) -- most already default ON, listed here
# for visibility. BUILD_MODULE_PIPER and BUILD_JUPYTER_KERNEL need one
# extra step first -- see docs/guides/tts-piper.md and
# docs/reference/jupyter-kernel.md.
cmake -B build -DCMAKE_BUILD_TYPE=Debug \
  -DBUILD_MODULE_CRYPTO=ON \
  -DBUILD_MODULE_LDAP=ON \
  -DBUILD_MODULE_STORAGE=ON \
  -DBUILD_MODULE_GRAPHQL=ON \
  -DBUILD_MODULE_IMAGE=ON \
  -DBUILD_MODULE_GIT=ON \
  -DBUILD_MODULE_PLPLOT=ON \
  -DBUILD_MODULE_QT6=ON \
  -DBUILD_MODULE_VECDB=ON \
  -DBUILD_FFI=ON \
  -DBUILD_LLVM=ON \
  -DCMAKE_PREFIX_PATH="$(brew --prefix llvm)"   # macOS only, see note below

# Build
cmake --build build -j$(nproc)                  # Linux
cmake --build build -j$(sysctl -n hw.logicalcpu) # macOS

# Run the REPL
./build/curry

# Run a script
./build/curry script.scm
```

**`CMAKE_PREFIX_PATH` on macOS, note:** required for `BUILD_LLVM` — Homebrew's `llvm` is keg-only, so `find_package(LLVM CONFIG)` fails outright without a hint. `BUILD_MODULE_QT6` does *not* need its own entry in the combined command above — see the Qt6 note below, its fallback already covers it. It's one semicolon-separated list, not one flag per library, if you ever need both explicitly: `"$(brew --prefix llvm);$(brew --prefix qt@6)"`.

**Qt6 on macOS, note:** `brew --prefix qt@6` resolves to Homebrew's umbrella `qt`
formula, whose `lib/cmake/Qt6/` does *not* actually contain `Qt6Config.cmake`
(only `qtbase`, a dependency of `qt`, ships it) — passing that prefix alone used
to make `find_package(Qt6 …)` silently fail and skip the module with just a
`WARNING`, not an error, so it's easy to not notice. `CMakeLists.txt` now
falls back to `brew --prefix qtbase` automatically on macOS when the initial
`find_package` misses, so the command above works either way; pass
`-DCMAKE_PREFIX_PATH="$(brew --prefix qtbase)"` directly if you want to skip
the fallback. Once found, the qt6 module also bakes in Homebrew's Qt plugin
directory at build time (see `CURRY_QT6_PLUGIN_DIR` in `modules/qt6/qt6.cpp`),
so `(import (curry qt6))` no longer aborts with *"Could not find the Qt
platform plugin cocoa"* — no `QT_QPA_PLATFORM_PLUGIN_PATH` env var needed.

### Sanitiser builds

```bash
cmake -B build-san -DCMAKE_BUILD_TYPE=Debug -DCURRY_SANITIZE=undefined
cmake --build build-san -j$(sysctl -n hw.logicalcpu)
ctest --test-dir build-san
```

`CURRY_SANITIZE` takes what `-fsanitize=` takes: `undefined`, `address`, or
`address,undefined`. Use it rather than adding `-fsanitize` to
`CMAKE_C_FLAGS`. It builds at `-O1`, also for Debug, because at `-O0` each
sanitiser check keeps its own stack slot: the compiler's recursive functions
then use about twenty times the stack (`ir_emit` grows from 736 bytes to
16 KB), and the compiler's stack guard stops `nested_lambda_compile` and the
600-binding `let*` check in `cli` with "compile: call stack overflow" (#791).

## Dependencies

Required: `libgc` (Boehm GC), `libgmp`, `libmpfr`, OpenSSL, `pkg-config`, pthreads, CMake ≥ 3.20, C11 compiler.

```bash
# Debian/Ubuntu
sudo apt install libgc-dev libgmp-dev libmpfr-dev libssl-dev cmake build-essential pkg-config

# macOS (Homebrew)
brew install bdw-gc gmp mpfr openssl pkgconf cmake

# Optional modules — Linux
sudo apt install libssl-dev libsqlite3-dev libcurl4-openssl-dev libldap-dev \
                 libpng-dev libjpeg-dev libgit2-dev libgtk-4-dev libplplot-dev
# BUILD_MODULE_QT6's gpu-* layer (BUILD_QT6_GPU, default ON) also needs
# Qt >= 6.7 + Qt Shader Tools: qt6-base-private-dev qt6-shadertools-dev
# (Homebrew's qt includes them); without them it is skipped with a warning.
# BUILD_MODULE_VECDB needs nothing extra (vendored usearch/hnswlib). Not
# covered by apt or Homebrew core: BUILD_MODULE_PIPER (see
# docs/guides/tts-piper.md) and BUILD_JUPYTER_KERNEL (see
# docs/reference/jupyter-kernel.md). On Linux both need a build step of
# their own first; on macOS this repository's Homebrew tap has formulas
# for their dependencies (Formula/libpiper.rb, Formula/xeus*.rb).

# LLVM JIT backend — Linux (requires LLVM ≥ 15)
# Ubuntu 24.04 / Debian bookworm: LLVM 18 is in the main repo
sudo apt install llvm-18-dev
cmake -B build -DBUILD_LLVM=ON -DLLVM_DIR=/usr/lib/llvm-18/lib/cmake/llvm

# Ubuntu 22.04 (jammy): default repo only has LLVM 14; add the LLVM apt repo first
wget -qO- https://apt.llvm.org/llvm-snapshot.gpg.key \
  | sudo tee /etc/apt/trusted.gpg.d/apt.llvm.org.asc
echo "deb http://apt.llvm.org/jammy/ llvm-toolchain-jammy-18 main" \
  | sudo tee /etc/apt/sources.list.d/llvm.list
sudo apt update && sudo apt install llvm-18-dev
cmake -B build -DBUILD_LLVM=ON -DLLVM_DIR=/usr/lib/llvm-18/lib/cmake/llvm

# Optional modules — macOS
brew install openssl sqlite libgit2 libpng jpeg-turbo mpfr
# curl, ldap, and qt@6 also available via brew; curl/ldap are bundled with
# macOS. BUILD_MODULE_VECDB/PIPER/JUPYTER_KERNEL: see the Linux block above.

# LLVM JIT backend — macOS
brew install llvm
cmake -B build -DBUILD_LLVM=ON -DCMAKE_PREFIX_PATH="$(brew --prefix llvm)"
```

## Cross-distro build verification (Docker)

CI (`.github/workflows/ci.yml`) only covers `ubuntu-latest` and `macos-latest`.
On an Apple Silicon Mac, Docker Desktop (or `podman`/the `container` CLI) can
pull and run **native arm64** Ubuntu and Fedora images — not cross-compilation,
a real compile on each distro's own libc/toolchain — to sanity-check a branch
before it hits CI, e.g. against distros CI doesn't run at all (Fedora) or to
double-check package-name/toolchain drift on Ubuntu ahead of time. Mount the
repo read-only and copy it inside the container before building, so the
container's build tree never touches the host's own `build/` directory:

```bash
# Ubuntu 24.04, arm64 — matches ci.yml's Linux dependency list (apt)
docker run --rm --platform linux/arm64 -v "$(pwd)":/src:ro ubuntu:24.04 bash -c '
  set -ex
  apt-get update
  apt-get install -y libgc-dev libgmp-dev libmpfr-dev cmake build-essential pkg-config \
    libssl-dev libsqlite3-dev libcurl4-openssl-dev \
    libpng-dev libjpeg-dev libgit2-dev libplplot-dev redis-server mosquitto git
  cp -r /src /work && cd /work
  cmake -B build -DCMAKE_BUILD_TYPE=Debug
  cmake --build build -j$(nproc)
  ctest --test-dir build --output-on-failure -j$(nproc)
'

# Fedora, arm64 — dnf package names differ from apt (gc-devel vs libgc-dev, etc.)
docker run --rm --platform linux/arm64 -v "$(pwd)":/src:ro fedora:latest bash -c '
  set -ex
  dnf install -y gc-devel gmp-devel mpfr-devel cmake gcc gcc-c++ make pkgconfig \
    openssl-devel sqlite-devel libcurl-devel \
    libpng-devel libjpeg-turbo-devel libgit2-devel plplot-devel redis mosquitto git
  cp -r /src /work && cd /work
  cmake -B build -DCMAKE_BUILD_TYPE=Debug
  cmake --build build -j$(nproc)
  ctest --test-dir build --output-on-failure -j$(nproc)
'
```

This is a manual, on-demand check (not wired into CI) — useful whenever a
change touches anything platform-sensitive: package availability, glibc vs.
musl assumptions, compiler-version-dependent C code, endianness/alignment,
or anything else CI's two-OS matrix wouldn't catch.
