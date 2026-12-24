# Module index

The full list of `(curry ...)` modules. Optional modules that need an external library are gated by a `-DBUILD_MODULE_X=ON` CMake flag (most default `ON`); see each module's own doc page for its exact flag and any extra runtime dependency.

Looking for the [Jupyter kernel](jupyter-kernel.md)? It isn't a `(curry X)` module — it's a standalone executable (`curry_jupyter`, gated by `-DBUILD_JUPYTER_KERNEL=ON`) that Jupyter launches directly, not something `dlopen`'d into a running `curry` process, so it doesn't appear in the table below.

| Module | Import | Description | Extra deps |
|--------|--------|-------------|------------|
| [json](module-json.md) | `(curry json)` | JSON parse / stringify | — |
| [yaml](module-yaml.md) | `(curry yaml)` | YAML parse / stringify: anchors/aliases, merge keys, multi-doc streams *(pure Scheme, no build step)* | — |
| [toml](module-toml.md) | `(curry toml)` | TOML 1.0 parse / stringify: tables, arrays of tables, inline tables, all string/datetime forms *(pure Scheme, no build step)* | — |
| [okf](module-okf.md) | `(curry okf)` | Open Knowledge Format v0.2 bundle reader/query/writer: trust tiers, staleness, link graph, Attested Computations *(pure Scheme, no build step)* | — |
| [sqlite](module-sqlite.md) | `(curry sqlite)` | SQLite3 database | `libsqlite3-dev` |
| [network](module-network.md) | `(curry network)` | TCP / UDP sockets | — |
| [websocket](module-websocket.md) | `(curry websocket)` | RFC 6455 WebSocket client (`ws://` only) *(pure Scheme, no build step)* | — |
| [ros](module-ros.md) | `(curry ros)` | rosbridge v2.0 JSON protocol client for ROS1/ROS2 — topics, services *(pure Scheme, no build step)* | `(curry websocket)`, running `rosbridge_server` |
| [crypto](module-crypto.md) | `(curry crypto)` | base64, MD5, SHA-256, HMAC | `libssl-dev` |
| [ldap](module-ldap.md) | `(curry ldap)` | LDAP / LDAPS directory access | `libldap-dev` |
| [http](module-http.md) | `(curry http)` | General-purpose HTTP client — any method, headers, body | `libcurl4-openssl-dev` |
| [llm](module-llm.md) | `(curry llm)` | LLM client: Claude, OpenAI, Ollama, any OpenAI-compat endpoint; tool use, agentic loop *(pure Scheme, no build step)* | `(curry http)` |
| [storage](module-storage.md) | `(curry storage)` | Swift, Azure Blob | `libcurl4-openssl-dev` |
| [s3](module-s3.md) | `(curry s3)` | Amazon S3 client — also R2/MinIO/Ceph/GCS-via-S3-interop; listing, HEAD, copy, presigned URLs, multipart upload *(pure Scheme, no build step)* | `(curry crypto)`, `(curry http)`, `(curry xml)` |
| [graphql](module-graphql.md) | `(curry graphql)` | GraphQL HTTP client | `libcurl4-openssl-dev` |
| [redis](module-redis.md) | `(curry redis)` | Redis client (RESP2, no hiredis) | — |
| [neo4j](module-neo4j.md) | `(curry neo4j)` | Neo4j graph database client (Bolt 4.x/5.x, no libneo4j) | — |
| [image](module-image.md) | `(curry image)` | PNG / JPEG / GIF load, save, edit | `libpng-dev libjpeg-dev` |
| [git](module-git.md) | `(curry git)` | Git repository access | `libgit2-dev` |
| [qt6](module-qt6.md) | `(curry qt6)` | Qt6 windows, canvas, widgets, 4D math | Qt6 |
| [qt6 gpu-*](module-qt6-gpu.md) | `(curry qt6)` | GPU rendering and compute via QRhi (Metal/Vulkan/D3D/GL) | Qt6 ≥ 6.7 + Shader Tools |
| [gpu-math](module-qt6-gpu.md#curry-gpu-math) | `(curry gpu-math)` | 3-vectors and column-major 4x4 matrices | — |
| [glsl](module-spacetime.md#curry-glsl) | `(curry glsl)` | CAS expressions → GLSL, with common-subexpression elimination | — |
| [sym-scheme](module-spacetime.md#on-the-cpu-curry-sym-scheme-and-metric-procedure) | `(curry sym-scheme)` | CAS expressions → compiled Scheme procedures, with common-subexpression elimination | — |
| [spacetime](module-spacetime.md) | `(curry spacetime)` | Symbolic metrics (Kerr–Schild family) → GLSL or a Scheme procedure; geodesic integrator for GPU and CPU | — |
| [plplot](module-plplot.md) | `(curry plplot)` | Scientific 2D/3D plotting | `libplplot-dev` |
| [vecdb](module-vecdb.md) | `(curry vecdb)` | Vector nearest-neighbour search | — |
| [regex](module-regex.md) | `(curry regex)` | POSIX extended regular expressions | — |
| [sync](module-sync.md) | `(curry sync)` | Mutex, condition variable, semaphore | — |
| [stm](concurrency.md) | `(curry stm)` | STM (`atomically`/`retry`/`or-else`), CSP channels, `select` macro | — |
| [conditions](language.md#condition-system-cl-style----import-curry-conditions) | `(curry conditions)` | CL condition system: `handler-bind`, `with-restarts`, `invoke-restart`, `handler-case` | — |
| [ffi](module-ffi.md) | `(curry ffi)` | General C FFI: `define-foreign`, zero-copy matrix/tensor passthrough | `libffi-dev` (`-DBUILD_FFI=ON`) |
| [mqtt](module-mqtt.md) | `(curry mqtt)` | MQTT client: publish, subscribe, QoS 0/1/2, TLS | `libpaho-mqtt-dev` |
| [ode](module-ode.md) | `(curry ode)` | ODE solvers: Euler, RK4, Dormand-Prince RK45, Verlet | — |
| [mcp](../guides/mcp-clients.md) | `(curry mcp)` | MCP server: expose Curry tools to AI clients via stdio or SSE | — |
| [lsp](module-lsp.md) | `(curry lsp)` | Language Server Protocol server: diagnostics, hover, completion for any LSP editor | — |
| [profiling](profiling.md) | `(curry profiling)` | Runtime call-count and wall-clock profiler for named closures and primitives | — |
| [rpi](module-rpi.md) | `(curry rpi)` | GPIO, I2C, SPI, PWM for Raspberry Pi and Linux embedded boards *(Linux only)* | `libgpiod-dev` |
| [sicm](module-sicm.md) | `(curry sicm)` | Classical mechanics (SICM): Lagrangian, Hamiltonian, Poisson brackets | — |
| [fits](module-fits.md) | `(curry fits)` | FITS scientific image read/write *(pure Scheme, no build step)* | — |
| [netcdf](module-netcdf.md) | `(curry netcdf)` | NetCDF classic format reader *(pure Scheme, no build step)* | — |
| [hdf5](module-hdf5.md) | `(curry hdf5)` | HDF5 dataset/attribute read/write via FFI *(pure Scheme + FFI, no build step)* | `libhdf5` installed at runtime (`-DBUILD_FFI=ON`) |
| [posix](module-posix.md) | `(curry posix)` | Filesystem/process POSIX bindings (SRFI-170 subset): `file-info`, directories, symlinks, uid/gid, `umask`, users/groups | — |
| [codesets](module-codesets.md) | `(curry codesets)` | SRFI-238 codesets: `errno`/`signal`/`http-status` symbol ⟷ number ⟷ message lookup | — |
| [aviation-weather](module-aviation-weather.md) | `(curry aviation-weather)` | METAR / TAF / ATIS aviation weather report parsing *(pure Scheme, no build step)* | — |
| [base64](module-base64.md) | `(curry base64)` | RFC 4648 base64 encode/decode: string, bytevector, and streaming port forms *(pure Scheme, no build step)* | — |
| [naips](module-naips.md) | `(curry naips)` | Airservices Australia NAIPS briefing-service client (loc/area/met/notam briefing) *(pure Scheme, no build step)* | `(curry http)` |
| [babylonian-astronomy](module-babylonian-astronomy.md) | `(curry babylonian-astronomy)` | Babylonian mathematical astronomy: System-A zigzag function, synodic month/Saros eclipse cycle, civil calendar month names *(pure Scheme, no build step)* | — |
| [airports](module-airports.md) | `(curry airports)` | ICAO/name airport directory lookup, cached and staleness-checked against the source *(pure Scheme, no build step)* | `(curry http)`, `(curry posix)` |
| [ncurses](module-ncurses.md) | `(curry ncurses)` | Terminal UI via ncurses: windows, attributes, colors, key-symbol translation *(pure Scheme + FFI, no build step)* | `ncurses` installed at runtime (`-DBUILD_FFI=ON`) |
| [matchable](module-matchable.md) | `(curry matchable)` | Pattern matching (`match`/`match-lambda`/`match-let`), ported from Alex Shinn's public-domain match.scm *(pure Scheme, no build step)* | — |
| [csv](module-csv.md) | `(curry csv)` | RFC 4180 CSV parse / stringify: quoting, custom delimiter, optional header row *(pure Scheme, no build step)* | — |
| [schematic](module-schematic.md) | `(curry schematic read/extract/format/markdown/wiki)` | Scheme source reindenter, commented-definition extractor, and Markdown/svnwiki doc generators, ported from Evan Hanson's BSD-licensed schematic *(pure Scheme, no build step)* | — |
| [graphviz](module-graphviz.md) | `(curry graphviz)` | DOT graph builder/writer *(pure Scheme, no build step)*; `graph-render!` renders via libgvc/libcgraph, dlopen'd at runtime | Graphviz installed at runtime (`-DBUILD_FFI=ON`) |
| [xml](module-xml.md) | `(curry xml)` | Minimal XML reader/writer, scoped to feed-document needs *(pure Scheme, no build step)* | — |
| [rss](module-rss.md) | `(curry rss)` | RSS 2.0 feed parse / stringify *(pure Scheme, no build step)* | `(curry xml)` |
| [atom](module-atom.md) | `(curry atom)` | Atom 1.0 (RFC 4287) feed parse / stringify *(pure Scheme, no build step)* | `(curry xml)` |
| [dot-locking](module-dot-locking.md) | `(curry dot-locking)` | NFS-safe advisory file locking (obtain/release/break/with-dot-lock) *(pure Scheme, no build step)* | `(curry posix)` |
| [zeromq](module-zeromq.md) | `(curry zeromq)` | ZeroMQ messaging sockets: bind/connect, send/recv, pub/sub, multipart *(pure Scheme + FFI, no build step)* | `libzmq` installed at runtime (`-DBUILD_FFI=ON`) |
| [sql](module-sql.md) | `(curry sql)` | Cross-database layer over sqlite/mariadb/postgres — one `?`-placeholder style, alist rows, `sql-with-transaction` *(pure Scheme, no build step)* | `(curry sqlite)`, `(curry mariadb)`, `(curry postgres)`, `(curry conditions)` |
| [mariadb](module-mariadb.md) | `(curry mariadb)` | MariaDB/MySQL client *(pure Scheme + FFI, no build step)* | `libmariadb`/`libmysqlclient` installed at runtime (`-DBUILD_FFI=ON`) |
| [postgres](module-postgres.md) | `(curry postgres)` | PostgreSQL client *(pure Scheme + FFI, no build step)* | `libpq` installed at runtime (`-DBUILD_FFI=ON`) |
| [tts](module-tts.md) | `(curry tts)` | Cross-backend text-to-speech — macOS (`say`), Linux (`espeak-ng`/`espeak`), and neural voices through `(curry tts piper)` *(pure Scheme, no build step)* | `(curry posix)`, `(curry conditions)`; `say` or `espeak-ng`/`espeak` installed at runtime |
| [piper](module-piper.md) | `(curry piper)`, `(curry tts piper)` | Piper neural text-to-speech: speak through the sound device or write WAV files; the `'piper` backend of `(curry tts)` ([guide](../guides/tts-piper.md)) | `libpiper` (`-DBUILD_MODULE_PIPER=ON`, off by default); ALSA on Linux for playback |
| [gillespie](module-gillespie.md) | `(curry gillespie)` | Stochastic simulation of cell biochemistry (Gillespie/SSA): composable rate laws, temperature/pH/nutrient sensitivity *(pure Scheme, no build step)* | — |
| [typedvec](module-typedvec.md) | `(curry typedvec)` | SRFI-4 core typed numeric vectors: u8/s8/u16/s16/u32/s32/u64/s64vector | — |

## See also

- [`srfi/index.md`](srfi/index.md) — portable `(srfi sN name)` compatibility libraries
- [`writing-a-module.md`](writing-a-module.md) — how to wrap a pure-Scheme `(curry X)` module in `define-library`, including the macro-export gotcha
