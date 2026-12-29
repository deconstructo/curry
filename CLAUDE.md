# CLAUDE.md

Curry is a Scheme implementation in C11 (bytecode compiler and VM, LLVM JIT, its own garbage collector).

**Keep this file short.** It holds only rules and traps that apply across tasks. Don't add a row or paragraph for a new test or fix: put that in the test file's header comment or in `docs/`.

## Workflow

- Commit after each meaningful step, so history stays bisectable.
- After non-trivial C or Scheme, get an independent code review and security review (a fresh subagent that doesn't share your context, or `/code-review` and `/security-review`). Watch array bounds vs loop bounds, off-by-one errors in sexagesimal/numeric code, and cuneiform reader edge cases.
- File every real bug found in existing code as a GitHub issue (`gh issue create`), even if you fix it in the same session.
- For a dependency not in Homebrew/apt, write a tap-local formula (`Formula/libpiper.rb` is an example) rather than adding conda/pip/etc.

## Build and test

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j$(sysctl -n hw.logicalcpu)   # Linux: -j$(nproc)
ctest --test-dir build
./build/curry --clear-cache tests/r7rs_tests.scm   # one suite
```

- **`.scc` caches** (under `~/.cache/curry/`) carry a hash of `src/` and `lib/` taken at build time, so a rebuild makes them miss. They also record each library the script imported and each file it loaded, and miss when one of those changes (#859); a file that `include` reads disables the cache for that script. Each library file has its own cache (`.lscc`), checked the same way. `--timings` shows HIT/MISS; `--clear-cache` recompiles the libraries too.
- CI builds Debug on Linux and macOS. Check the type of an existing `build/` before trusting it for VM, runtime or thread changes.
- Register new test files in `tests/CMakeLists.txt`.

## Code traps

- The compiler and VM are the only evaluator; there is no tree-walking `eval()`.
- A `define-library` body sees only what it imports, not even core builtins. `(import (scheme base))` gives the core set.
- An exported macro's expansion sees the library's own macros, but not its variables: export every procedure or value it references.
- Akkadian/cuneiform aliases are declared where the name is defined: core and C-module names in `src/akkadian_names.h`; pure-Scheme library names in that library, using `(curry private lang-aliases)`.
- Call `gc_register_thread()` at the start of every new pthread.
- `ffi.h` is libffi's; curry's header is `curry_ffi.h`.

## Where to look

| Topic | File |
|-------|------|
| Value representation, numeric tower, subsystems, CLI, REPL | `docs/reference/architecture.md` |
| Optional modules, dependencies, macOS flags, Docker checks | `docs/guides/building.md` |
| What each test suite covers | `tests/README.md` |
| Writing a Scheme module | `docs/reference/writing-a-module.md` |
| Per-feature references (CAS, debugger, GC, modules) | `docs/reference/` |

Adding a builtin: put it in the file for the standard it comes from (R7RS-small, R7RS-large, R6RS, other SRFI, or curry's own; the list is at the top of `src/builtins.h`) and register it with `DEF` in that file's register function. Then regenerate the editor files with `python3 tools/gen-editor-syntax.py --curry <build>/curry`, from a build with `-DBUILD_LLVM=ON -DBUILD_FFI=ON`; the `editor_syntax_current` test fails in such a build until you do. A builtin with a standard's name but curry's behaviour goes in `builtins_curry.c`, with a comment naming the standard. Adding a C module: see "Adding a new C module" in the architecture doc.
