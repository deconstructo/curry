# Curry Scheme

Curry is an R7RS Scheme implementation with practical R6RS compatibility, a numeric tower extending through the hypercomplex numbers into Clifford algebra, a built-in computer algebra system, quantum superposition values, first-class matrices, tensors, and spinors, a CL-style condition system with restarts, a general C FFI, STM and CSP channels alongside the actor-model concurrency system, a modular C extension interface, and a built-in LLM client that can talk to Claude, GPT-4o, Ollama, or any OpenAI-compatible endpoint — with multi-turn conversation, tool use, and a full agentic loop.

Source is compiled to bytecode and executed on a stack-based VM. When built with LLVM (`-DBUILD_LLVM=ON`), hot closures are automatically compiled to native machine code after 50 calls via an ORC v2 JIT backend. Compiled chunks are cached in `.scc` files under `~/.cache/curry/` and reused on subsequent runs, invalidated automatically on source change or version bump. Use `-c file.scm` to pre-compile without running; `.scc` files can also be passed directly as the script argument.

Error messages are rendered in Standard Babylonian Akkadian with cuneiform script (𒀭 ḫiṭītu — *great fault*), as scribal tradition demands.


# News and plans

Curry is presently at v1.42.0

I'm presently working on a v2.0 release.

## Version 2.0.0

The main focus for Curry v2.0.0 will be:
- Full continuations 
- Performance improvements
- Replace Bohme with a native GC
- Retirement of bugs

If you want to get a sneak peek at what is coming, check out the pre-2.0 branch.


## Version 2.1

** Packages **

The next big thing that I want to work on is package management. It feels like it's time to do this - 
it'll allow me to slim the curry repository down by moving a lot of the modules out to packages that 
can be brought in as needed.

I've not worked out all of the detail as yet, though I have been mining other schemes for ideas. What I am clear on is that I'll support:

- Pure scheme packages - this is the preferred approach for extending Curry
- Packages that load external libraries via FFI, with sensible Pure scheme shim code. This will be the preferred approach to bringing in support for C/C++ Libraries
- Packages with C/C++ shim code where FFI is not practical.

Preliminary thoughts on the design are here [Package Management Design](docs/thoughts/package-management-design.md)

If you want to contribute to this, drop me a line - perhaps in the Discussion section

## Documents

Documentation is split into two directories:

- **[`docs/reference/`](docs/reference/)** — language specification, numeric tower, CAS, module APIs
- **[`docs/guides/`](docs/guides/)** — installation, tutorials, how-tos, worked examples

### Language reference

- [Language reference](docs/reference/language.md) — syntax, types, special forms, numeric tower, symbolic math, quantum values, Akkadian syntax, actors, module system
- [Symbolic expressions](docs/reference/symbolic.md) — CAS reference: variables, differentiation, integration, simplification, substitution, complex operators, Wirtinger calculus, auto-diff
- [Quantum superposition](docs/reference/quantum.md) — quantum value type: construction, observation, arithmetic
- [Surreal numbers](docs/reference/surreal.md) — Hahn-series surreals: ω, ε, exact infinitesimals, auto-diff
- [Multivectors](docs/reference/multivec.md) — Clifford algebra Cl(p,q,r): geometric product, rotors, PGA, CGA
- [Akkadian / Cuneiform reference](docs/reference/akkadian-reference.md) — complete vocabulary of special forms and procedures in all three languages, plus the runtime error-message phrase table
- [Error codes](docs/reference/error-codes.md) — stable machine-legible `error-object-code`/`condition-code` registry for tooling
- [Module index](docs/reference/modules.md) — the full list of `(curry ...)` modules, import names, and extra build dependencies
- [Jupyter kernel](docs/reference/jupyter-kernel.md) — `curry_jupyter`, an xeus/xeus-zmq kernel for notebooks/JupyterLab (`-DBUILD_JUPYTER_KERNEL=ON`; not a `(curry X)` module)
- [SRFI compatibility](docs/reference/srfi/index.md) — the 47 portable `(srfi sN name)` libraries, one page each
- [Parallel map/reduce](docs/reference/parallel.md) — the work-stealing thread pool behind `map`/`reduce`
- [LLVM JIT backend](docs/reference/llvm-jit.md) — auto-JIT, benchmark numbers, build flags
- [The compiler and its IR](docs/reference/compiler-ir.md) — passes, tree IR, boxes, the `.scc` cache
- [Full continuations and the core library](docs/reference/core-library-plan.md) — plan, status, open decisions, precompile options
- [Garbage collector reference](docs/reference/gc.md) — the two GC backends and `(gc-stats)` fields

### Guides

- [Installation](docs/guides/INSTALL.md) — Homebrew (macOS), build from source, Qt6, test suite
- [LLM integration](docs/guides/guide-llm.md) — talking to Claude, OpenAI, and Ollama; tool use, agentic loops, structured output, MCP servers, CAS-backed AI
- [Raspberry Pi / embedded hardware](docs/guides/RPI.md) — setup guide for Pi; GPIO, I2C, SPI, PWM
- [Orange Pi 5 Plus](docs/guides/orange-pi-5-plus.md) — enabling SPI and PWM (overlays, udev rules), pin numbering, hardware test
- [MCP server](docs/guides/mcp-clients.md) — expose Curry procedures as Model Context Protocol tools callable from Claude Code and other AI clients
- [macOS app bundler](docs/guides/make-macos-app.md) — bundle any Curry script as a `.app` with Qt frameworks embedded
- [Monitoring guide](docs/guides/guide-monitoring.md) — using `(gc-stats)`, running the Grafana stack (Docker and Apple Containers), customizing dashboards, publishing custom metrics
- [Text-to-speech with Piper](docs/guides/tts-piper.md) — building `libpiper` and curry against it on macOS/Linux, speaking/saving audio via `(curry tts)`, sourcing and adding voice models
- [Simulating cell biochemistry with Gillespie](docs/guides/gillespie-cells.md) — stochastic reaction networks, composable temperature/pH/nutrient-sensitive rate laws, multi-cell simulation via actors
- [Talking to a tracked robot over rosbridge](docs/guides/ros-robot.md) — `(curry ros)` + `(curry rpi)`: ROS1/ROS2 teleop over `/cmd_vel` driving real GPIO/PWM motor control
- [Falling into a black hole](docs/guides/blackhole.md) — GPU ray tracing through a Kerr black hole generated from a symbolic metric: what you see, why, and the controls (standard and red/cyan 3D)
- [Benchmarking reference](docs/reference/benchmarking.md) — bench suites, MQTT event schema, all GC stat fields
- [Profiling reference](docs/reference/profiling.md) — `**eval-profiler**`, `(curry profiling)` API, `,profile` REPL command, timing workflows

## Features

The numeric tower, CAS, quantum values, parallel map/reduce, modules, SRFI
compatibility, LLM/AI integration, the LLVM JIT backend, C FFI, the garbage
collector, and Akkadian error messages all live in
**[FEATURES.md](FEATURES.md)**.

---

## Installation & Building

See [docs/guides/INSTALL.md](docs/guides/INSTALL.md) for Homebrew installation (macOS), building from source on Linux and macOS (including Qt6 and `.deb`/`.rpm` packaging), and running the test suite.

---

## AI and development: my philosophy

Yes, I do use Claude for development. My apology is this:

* I treat Claude more as a dialogue partner than as just a simple tool. I discuss ideas that I have. I discuss things that I find in papers or in other lisp or scheme implementations and work through what goes in, what remains on the table, and what is pulled out and/or replaced. 

* AI may do the coding and a lot of the documentation, but **I am responsible** for bugs, errors, omissions in the code and in the documentation. If there's something wrong, I will do my best to fix it.

## Get involved!

I'd love to work with others on this, dare I say rather unique language. I'd also like to be useful for others. So Feel free to drop issues in or PRs.

---

## Changelog

See [CHANGELOG.md](CHANGELOG.md) for the full release history.
