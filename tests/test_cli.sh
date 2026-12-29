#!/usr/bin/env bash
# test_cli.sh — CLI feature tests.
#
# Usage: test_cli.sh <curry-binary>
#   curry-binary  path to the curry executable
#
# Covers: shebang in .scm, -c compilation, -o custom output, -x executable
# flag, combined getopt flags, magic-byte detection for extension-less files.
#
# Exits 0 on all-pass, 1 on any failure.

set -euo pipefail

CURRY="${1:?usage: test_cli.sh <curry>}"
# Put the build-tree curry binary first in PATH so #!/usr/bin/env curry picks it up
export PATH="$(dirname "$CURRY"):$PATH"

pass=0
fail=0

check() {
    local label="$1" actual="$2" expected="$3"
    if [ "$actual" = "$expected" ]; then
        echo "PASS: $label"
        (( pass++ )) || true
    else
        echo "FAIL: $label"
        echo "  expected: $(printf '%q' "$expected")"
        echo "  got:      $(printf '%q' "$actual")"
        (( fail++ )) || true
    fi
}

check_contains() {
    local label="$1" haystack="$2" needle="$3"
    if grep -qF -- "$needle" <<<"$haystack"; then
        echo "PASS: $label"
        (( pass++ )) || true
    else
        echo "FAIL: $label (string not found)"
        echo "  looking for: $needle"
        echo "  in: $haystack"
        (( fail++ )) || true
    fi
}

# Like check_contains, but greps a FILE directly instead of piping a shell
# variable's contents through printf | grep -q. Independent security review
# of issue #152's ,env regression test found that check_contains's
# printf '%s' "$haystack" | grep -qF pattern is flaky (~1-in-4 to 1-in-5,
# on macOS specifically) once $haystack is large (tens of KB) and
# multi-byte-heavy (curry's Akkadian/cuneiform symbol names in this case) --
# traced to a timing-sensitive interaction with macOS's shipped BSD grep
# 2.6.0-FreeBSD (~2010) and -q's early-exit-on-first-match behavior when fed
# a large buffer through a pipe under load, NOT a bug in curry itself
# (verified: the byte sequence being searched for was always present,
# byte-for-byte, in curry's actual output on every observed failure --
# replaying the identical captured bytes through the same grep command
# afterward always succeeded). Writing output straight to a file and
# grepping the file sidesteps the pipe entirely.
check_contains_file() {
    local label="$1" file="$2" needle="$3"
    if grep -qF -- "$needle" "$file"; then
        echo "PASS: $label"
        (( pass++ )) || true
    else
        echo "FAIL: $label (string not found)"
        echo "  looking for: $needle"
        echo "  in file: $file"
        (( fail++ )) || true
    fi
}

check_file_exists() {
    local label="$1" path="$2"
    if [ -f "$path" ]; then
        echo "PASS: $label"
        (( pass++ )) || true
    else
        echo "FAIL: $label (file not found: $path)"
        (( fail++ )) || true
    fi
}

check_executable() {
    local label="$1" path="$2"
    if [ -x "$path" ]; then
        echo "PASS: $label"
        (( pass++ )) || true
    else
        echo "FAIL: $label (file not executable: $path)"
        (( fail++ )) || true
    fi
}

check_has_shebang() {
    local label="$1" path="$2"
    # Check first 2 bytes are '#!' without touching binary data
    if [ "$(dd if="$path" bs=2 count=1 2>/dev/null | od -A n -t x1 | tr -d ' \n')" = "2321" ]; then
        echo "PASS: $label"
        (( pass++ )) || true
    else
        echo "FAIL: $label (no shebang in: $path)"
        (( fail++ )) || true
    fi
}

TMPDIR_CLI=$(mktemp -d /tmp/curry_cli_test_XXXXXX)
# Automatic caches go under $HOME/.cache/curry; keep them in the temp dir.
export HOME="$TMPDIR_CLI/home"
mkdir -p "$HOME"
# cache_of NAME: the cache file of $TMPDIR_CLI/NAME.scm
cache_of() { echo "$HOME/.cache/curry$(cd "$TMPDIR_CLI" && pwd -P)/$1.scc"; }
trap 'rm -rf "$TMPDIR_CLI"' EXIT

# ─── helpers ──────────────────────────────────────────────────────────────────

# A minimal Scheme script used throughout
HELLO_SCM="$TMPDIR_CLI/hello.scm"
cat > "$HELLO_SCM" << 'SCHEME'
(display "hello")
(newline)
SCHEME

# A script with a shebang line
SHEBANG_SCM="$TMPDIR_CLI/shebang.scm"
cat > "$SHEBANG_SCM" << 'SCHEME'
#!/usr/bin/env curry
(display "shebang-ok")
(newline)
SCHEME

# ─── Basic invocation ─────────────────────────────────────────────────────────

out=$("$CURRY" "$HELLO_SCM")
check "-e-less script" "$out" "hello"

out=$("$CURRY" -e '(display "eval-ok") (newline)')
check "-e expression" "$out" "eval-ok"

# #535: a read error in -e text is reported and the run fails, like the same
# text in a script file (it used to stop silently and exit 0).
rc=0; err=$("$CURRY" -e '(display 1) (quote #b2) (display 2)' 2>&1 >/dev/null) || rc=$?
check "-e read error exits 1" "$rc" "1"
check_contains "-e read error is reported" "$err" "read-error"
out=$("$CURRY" -e '(display 1) (quote #b2) (display 2)' 2>/dev/null) || true
check "-e stops at the read error" "$out" "1"
rc=0; "$CURRY" -e '(display 1) (display 2' >/dev/null 2>&1 || rc=$?
check "-e unterminated list exits 1" "$rc" "1"
rc=0; "$CURRY" -e '' >/dev/null 2>&1 || rc=$?
check "-e empty text exits 0" "$rc" "0"

out=$("$CURRY" -v 2>&1 || true)
check_contains "-v shows version" "$out" "Curry"

# SRFI-176: -V prints version-alist info in LOSE format and exits 0.
set +e
out=$("$CURRY" -V 2>&1)
exit_code=$?
set -e
check "-V exits 0" "$exit_code" "0"
check_contains "-V output has (command ...)" "$out" "(command \"curry\")"
check_contains "-V output has (version ...)" "$out" "(version "
first_char=$(printf '%s' "$out" | head -c1)
check "-V's first line starts with '(' in column 1 (LOSE requirement)" "$first_char" "("

# -V prints the full version-alist: every line is one property starting with
# '(' in column 1, and the build and C properties are present.
bad_lines=$(grep -vc '^(' <<<"$out" || true)
check "-V: every line starts with '(' in column 1" "$bad_lines" "0"
for key in command website version languages build.date build.platform \
           build.configure scheme.id scheme.srfi scheme.features \
           c.version c.compile c.link c.type-bits; do
    check_contains "-V has ($key ...)" "$out" "($key "
done

# Without -DCURRY_BUILD_INFO_PATHS=ON no property holds an absolute path and
# there is no scheme.path or build.git.modified. (A branch name may contain
# a slash, so look for a string that starts with one.) Skipped for a build
# that turned the option on.
if ! grep -q '^(scheme\.path ' <<<"$out"; then
    leaked=$(grep -c '"/' <<<"$out" || true)
    check "-V has no absolute paths (default build)" "$leaked" "0"
    check_contains "-V default build has no build.git.modified" "$(grep -c '^(build\.git\.modified ' <<<"$out" || true)" "0"
fi

# -V and (version-alist) report the same properties in the same order.
keys_v=$(sed -n 's/^(\([^ )]*\).*/\1/p' <<<"$out")
keys_a=$("$CURRY" -e '(import (srfi 176)) (for-each (lambda (e) (display (car e)) (newline)) (version-alist))')
check "-V property names match (version-alist)" "$keys_v" "$keys_a"

# scheme.srfi lists every SRFI under lib/curry/modules/srfi (plus the
# built-in 0 and 61). Fails when a new SRFI is added without updating
# SRFI_NUMBERS in src/version_info.c.
srfi_dir="$(dirname "${BASH_SOURCE[0]}")/../lib/curry/modules/srfi"
expected_srfis=$( (ls "$srfi_dir" | sed -En 's/^([0-9]+)\.s(ld|cm)$/\1/p'; echo 0; echo 61) | sort -un | tr '\n' ' ')
actual_srfis=$(sed -n 's/^(scheme\.srfi \(.*\))$/\1/p' <<<"$out" | tr ' ' '\n' | sort -n | tr '\n' ' ')
check "-V scheme.srfi matches lib/curry/modules/srfi" "$actual_srfis" "$expected_srfis"

# ─── --list-globals (read by tools/gen-editor-syntax.py, #850) ────────────────

out=$("$CURRY" --list-globals 2>&1); rc=$?
check "--list-globals exits 0" "$rc" "0"
# A C builtin, a core.scm definition, a port parameter, an env_define alias,
# a global macro and a constant, each with its kind.
for line in "car	procedure" "map	procedure" "dynamic-wind	procedure" \
            "current-output-port	procedure" "bitwise-length	procedure" \
            "with-precision	syntax" "pi	value"; do
    check_contains "--list-globals has '$line'" "$out" "$line"
done
bad=$(grep -cv '^[^	]*	\(procedure\|syntax\|value\)$' <<<"$out" || true)
check "--list-globals: every line is name<TAB>kind" "$bad" "0"

# ─── Shebang handling in .scm files ───────────────────────────────────────────

out=$("$CURRY" "$SHEBANG_SCM")
check "shebang line is ignored by reader" "$out" "shebang-ok"

# Shebang mid-script should not be special (only #! at start of file)
MID_SHEBANG="$TMPDIR_CLI/mid_shebang.scm"
cat > "$MID_SHEBANG" << 'SCHEME'
(display "before")
; the next line starts with # but NOT at position 0
SCHEME
out=$("$CURRY" "$MID_SHEBANG")
check "non-leading # is a comment" "$out" "before"

# ─── -c: compile to .scc ─────────────────────────────────────────────────────

"$CURRY" -c "$HELLO_SCM"
SCC_DEFAULT="$TMPDIR_CLI/hello.scc"
check_file_exists "-c produces .scc alongside source" "$SCC_DEFAULT"

# Default .scc should NOT be executable (it's a library artifact)
if [ -x "$SCC_DEFAULT" ]; then
    echo "FAIL: -c without -x should not set +x on output"
    (( fail++ )) || true
else
    echo "PASS: -c without -x leaves output non-executable"
    (( pass++ )) || true
fi

# Default .scc should NOT have a shebang
first_bytes=$(head -c 8 "$SCC_DEFAULT" | xxd -p 2>/dev/null || od -A n -t x1 -N 8 "$SCC_DEFAULT" | tr -d ' \n')
if grep -qi '2321' <<<"$first_bytes"; then
    echo "FAIL: -c without -x should not prepend shebang"
    (( fail++ )) || true
else
    echo "PASS: -c without -x has no shebang"
    (( pass++ )) || true
fi

# Running the .scc directly should produce same output
out=$("$CURRY" "$SCC_DEFAULT")
check "run .scc directly produces correct output" "$out" "hello"

# ─── -c -o: custom output path ────────────────────────────────────────────────

CUSTOM_SCC="$TMPDIR_CLI/myprog.scc"
"$CURRY" -c "$HELLO_SCM" -o "$CUSTOM_SCC"
check_file_exists "-c -o produces file at custom path" "$CUSTOM_SCC"

out=$("$CURRY" "$CUSTOM_SCC")
check "run custom-named .scc produces correct output" "$out" "hello"

# -o before -c (flags in reverse order) should also work
CUSTOM_SCC2="$TMPDIR_CLI/myprog2.scc"
"$CURRY" -o "$CUSTOM_SCC2" -c "$HELLO_SCM"
check_file_exists "-o before -c also works" "$CUSTOM_SCC2"

out=$("$CURRY" "$CUSTOM_SCC2")
check "output of -o-first compilation is correct" "$out" "hello"

# ─── -c -x: executable flag ───────────────────────────────────────────────────

EXEC_SCC="$TMPDIR_CLI/exec.scc"
"$CURRY" -c "$HELLO_SCM" -o "$EXEC_SCC" -x
check_file_exists "-c -o -x produces output file" "$EXEC_SCC"
check_executable "-c -x sets +x on output" "$EXEC_SCC"
check_has_shebang "-c -x prepends shebang" "$EXEC_SCC"

out=$("$CURRY" "$EXEC_SCC")
check "executable .scc runs correctly via curry" "$out" "hello"

out=$("$EXEC_SCC")
check "executable .scc runs directly (no curry prefix)" "$out" "hello"

# ─── Combined getopt flags ─────────────────────────────────────────────────────

COMBINED_SCC="$TMPDIR_CLI/combined.scc"

# -xc FILE  (combined short flags, -c takes argument)
"$CURRY" -xc "$HELLO_SCM" -o "$COMBINED_SCC"
check_file_exists "-xc combined flag produces output" "$COMBINED_SCC"
check_executable "-xc sets +x" "$COMBINED_SCC"

COMBINED_SCC2="$TMPDIR_CLI/combined2.scc"
# -x -o PATH -c FILE
"$CURRY" -x -o "$COMBINED_SCC2" -c "$HELLO_SCM"
check_file_exists "-x -o PATH -c FILE works" "$COMBINED_SCC2"
check_executable "-x -o -c combined sets +x" "$COMBINED_SCC2"
out=$("$CURRY" "$COMBINED_SCC2")
check "-x -o -c output is correct" "$out" "hello"

# ─── Magic-byte detection: extension-less .scc files ─────────────────────────

NOEXT="$TMPDIR_CLI/myprog"
"$CURRY" -c "$HELLO_SCM" -o "$NOEXT" -x
check_file_exists "extension-less output created" "$NOEXT"
check_executable "extension-less output is executable" "$NOEXT"

# Run via curry (magic-byte probe should detect it as .scc)
out=$("$CURRY" "$NOEXT")
check "curry detects extension-less .scc by magic bytes" "$out" "hello"

# Run directly (shebang makes it executable)
out=$("$NOEXT")
check "extension-less .scc runs directly" "$out" "hello"

# ─── -l: load file before REPL expression ─────────────────────────────────────

DEFN_SCM="$TMPDIR_CLI/defn.scm"
cat > "$DEFN_SCM" << 'SCHEME'
(define (greet who) (string-append "hi " who))
SCHEME

out=$("$CURRY" -l "$DEFN_SCM" -e '(display (greet "world")) (newline)')
check "-l loads file before -e expression" "$out" "hi world"

# -l runs via the tree-walker (eval.c), not the compiler — regression test
# for a bug found in a full-codebase audit: the tree-walker's function-
# application dispatch used a fixed 64-slot array for evaluated arguments,
# and its loop bound (`argc < 64`) stopped EVALUATING argument expressions
# past the 64th, silently dropping their side effects too, with no error.
MANYARGS_SCM="$TMPDIR_CLI/manyargs.scm"
python3 - "$MANYARGS_SCM" << 'PYEOF'
import sys
path = sys.argv[1]
n = 70
marks = " ".join(f"(mark! {i})" for i in range(n))
with open(path, "w") as f:
    f.write("(define side-effects (make-vector %d #f))\n" % n)
    f.write("(define (mark! i) (vector-set! side-effects i #t) i)\n")
    f.write("(define (f . xs) (length xs))\n")
    f.write("(define result (f %s))\n" % marks)
    f.write("(define missed 0)\n")
    f.write("(let loop ((i 0)) (when (< i %d) (unless (vector-ref side-effects i) (set! missed (+ missed 1))) (loop (+ i 1))))\n" % n)
PYEOF
out=$("$CURRY" -l "$MANYARGS_SCM" -e '(display result) (display " ") (display missed) (newline)')
check "-l (tree-walker): >64-arg call preserves count and all side effects" "$out" "70 0"

# ─── Script receives arguments ────────────────────────────────────────────────

ARGS_SCM="$TMPDIR_CLI/args.scm"
cat > "$ARGS_SCM" << 'SCHEME'
; command-line-args includes the script path as first element
; Display only the script args (skip first element which is the script path)
(for-each (lambda (a) (display a) (display " ")) (cdr command-line-args))
(newline)
SCHEME

out=$("$CURRY" "$ARGS_SCM" foo bar baz)
check "script args available via command-line-args" "$out" "foo bar baz "

# Flags after positional arg should NOT be consumed by curry
PASSTHROUGH_SCM="$TMPDIR_CLI/passthrough.scm"
cat > "$PASSTHROUGH_SCM" << 'SCHEME'
; command-line-args = (script-path extra-args...), so length is 1 + n-extra-args
(display (- (length command-line-args) 1))
(newline)
SCHEME
out=$("$CURRY" "$PASSTHROUGH_SCM" --not-a-curry-flag)
check "flags after script path are passed as args, not parsed" "$out" "1"

# ─── define-syntax survives .scc cache-hit reruns ─────────────────────────────
# Regression test for a bug in native (compiler-driven, not tree-eval-punted)
# define-syntax codegen: a top-level macro must still be usable from the
# post-script REPL (-i) on a SECOND run of the same script, once its .scc
# cache exists — not just on the first run, which compiles (and thus
# eagerly registers) the macro fresh.
MACRO_SCM="$TMPDIR_CLI/macro_cache.scm"
cat > "$MACRO_SCM" << 'SCHEME'
(define-syntax my-double
  (syntax-rules ()
    ((_ x) (* 2 x))))
(display (my-double 5))
(newline)
SCHEME
rm -f "$(cache_of macro_cache)"
out=$(printf '(display (my-double 21))\n(newline)\n' | "$CURRY" -i "$MACRO_SCM")
check_contains "define-syntax usable from -i REPL on cache-miss run" "$out" "42"
check_file_exists "cache-miss run wrote .scc" "$(cache_of macro_cache)"
out=$(printf '(display (my-double 21))\n(newline)\n' | "$CURRY" -i "$MACRO_SCM")
check_contains "define-syntax usable from -i REPL on cache-hit run" "$out" "42"

# ─── A macro use that fails to expand survives the .scc cache (#380) ──────────
# The compiler defers an expansion error to run time as (raise <error>). It
# used to embed the error object itself in the constant pool, which the .scc
# writer cannot store: "scc: internal error: constant of type 26 ..." on
# stderr, and no cache. The error is now rebuilt from plain data at run time.
EXPFAIL_SCM="$TMPDIR_CLI/expand_fail.scm"
cat > "$EXPFAIL_SCM" << 'SCHEME'
(define-syntax no-rules (syntax-rules ()))
(define-syntax needs-two (syntax-rules () ((_ a b) (list a b))))
(display (guard (e (#t (list 'caught (error-object? e)))) (no-rules foo)))
(newline)
(define-syntax boom (lambda (form) (error "boom" 'a "b" 3 (list 1 2 'x) car)))
(display (guard (e (#t (list (error-object-message e) (error-object-irritants e))))
  (boom)))
(newline)
(display (guard (e ((error-object? e) 'rebuilt)) (needs-two 1)))
(newline)
(display (guard (e ((string? (error-object-message e)) 'has-message)) (no-rules x y)))
(newline)
SCHEME
rm -f "$(cache_of expand_fail)"
EXPFAIL_ERR="$TMPDIR_CLI/expand_fail.err"
out=$("$CURRY" "$EXPFAIL_SCM" 2>"$EXPFAIL_ERR")
check "a failed macro expansion is still a catchable error (cache-miss run)" "$out" "(caught #t)
(boom (a b 3 (1 2 x) #<primitive car>))
rebuilt
has-message"
check "... and prints nothing to stderr" "$(cat "$EXPFAIL_ERR")" ""
check_file_exists "... and the run wrote the .scc cache" "$(cache_of expand_fail)"
out=$("$CURRY" "$EXPFAIL_SCM" 2>"$EXPFAIL_ERR")
check "the cache-hit run gives the same output" "$out" "(caught #t)
(boom (a b 3 (1 2 x) #<primitive car>))
rebuilt
has-message"
check "... and prints nothing to stderr either" "$(cat "$EXPFAIL_ERR")" ""

# ─── (symbolic ...) survives .scc cache-hit reruns ─────────────────────────────
# Regression test: an earlier fix for symbolic's compiler codegen embedded
# the resolved sym-var primitive directly as a bytecode constant to make it
# immune to local shadowing. That crashed .scc serialization (a Primitive
# closes over a C function pointer, which can't be written to a cache file)
# on EVERY run, not just a cache-hit one — so this exercises both a fresh
# compile-and-write and a cache-hit reload.
SYMBOLIC_SCM="$TMPDIR_CLI/symbolic_cache.scm"
cat > "$SYMBOLIC_SCM" << 'SCHEME'
(symbolic x)
(display (symbolic? x))
(newline)
SCHEME
rm -f "$(cache_of symbolic_cache)"
out=$("$CURRY" "$SYMBOLIC_SCM")
check "symbolic works on cache-miss run" "$out" "#t"
check_file_exists "symbolic cache-miss run wrote .scc" "$(cache_of symbolic_cache)"
out=$("$CURRY" "$SYMBOLIC_SCM")
check "symbolic works on cache-hit run" "$out" "#t"

# ─── define-record-type survives .scc cache-hit reruns ────────────────────────
# Regression test: define-record-type's compiler codegen embeds the built
# RecordType (RTD) as an independent quoted constant in each of the
# constructor/predicate/accessor/mutator closures. In memory that's the
# same pointer referenced four times (harmless); serialized to a .scc file
# and read back, each becomes an INDEPENDENT reconstruction — four
# non-eq? RecordType objects — breaking the predicate's pointer-equality
# check. The cache-MISS run (same process that compiled it) doesn't
# exercise this, since it never round-trips through the file; only a
# cache-HIT run (a fresh process loading the .scc) does.
RECORD_SCM="$TMPDIR_CLI/record_cache.scm"
cat > "$RECORD_SCM" << 'SCHEME'
(define-record-type <point>
  (make-point x y)
  point?
  (x point-x)
  (y point-y))
(define p (make-point 3 4))
(display (point? p))
(display " ")
(display (point-x p))
(newline)
SCHEME
rm -f "$(cache_of record_cache)"
out=$("$CURRY" "$RECORD_SCM")
check "define-record-type works on cache-miss run" "$out" "#t 3"
check_file_exists "record cache-miss run wrote .scc" "$(cache_of record_cache)"
out=$("$CURRY" "$RECORD_SCM")
check "define-record-type predicate survives cache-hit run" "$out" "#t 3"

# ─── .scc cache: script that exits via (exit) never returns control to the
# read/compile loop's own end-of-loop scc_write() call — same root cause as
# (curry qt6)'s run-event-loop, which calls exit(3) itself once the Qt
# event loop returns and never hands control back to main.c. Without the
# atexit-based fallback, a script ending in (exit) would never get its
# .scc cache written, defeating transparent caching for every such script
# on every single run. ─────────────────────────────────────────────────────
EXIT_SCM="$TMPDIR_CLI/exit_cache.scm"
cat > "$EXIT_SCM" << 'SCHEME'
(display "before-exit")
(newline)
(exit 0)
SCHEME
rm -f "$(cache_of exit_cache)"
out=$("$CURRY" "$EXIT_SCM")
check "(exit)-ending script still runs correctly" "$out" "before-exit"
check_file_exists "(exit)-ending script's .scc gets written despite never reaching the loop's own scc_write" "$(cache_of exit_cache)"
out=$("$CURRY" --timings "$EXIT_SCM" 2>&1 >/dev/null)
check_contains "(exit)-ending script: second run is a cache HIT" "$out" "HIT"

# A genuine compile/runtime error must NOT leave behind a partial .scc: a
# later unchanged-content run would treat it as a complete, valid HIT and
# silently truncate execution to whatever compiled before the error.
ERR_SCM="$TMPDIR_CLI/err_cache.scm"
cat > "$ERR_SCM" << 'SCHEME'
(display "reached")
(newline)
(car '())
(display "never-reached")
SCHEME
rm -f "$(cache_of err_cache)"
"$CURRY" "$ERR_SCM" > /dev/null 2>&1 || true
if [ -f "$(cache_of err_cache)" ]; then
    echo "FAIL: a script that errors mid-compile does not write a partial .scc"
    (( fail++ )) || true
else
    echo "PASS: a script that errors mid-compile does not write a partial .scc"
    (( pass++ )) || true
fi

# ─── --timings: read/expand/compile/execute pipeline report ───────────────────
TIMINGS_SCM="$TMPDIR_CLI/timings_test.scm"
cat > "$TIMINGS_SCM" << 'SCHEME'
(define-syntax my-macro
  (syntax-rules ()
    [(my-macro x) (* x x)]))
(display (my-macro 21))
(newline)
SCHEME
rm -f "$(cache_of timings_test)"

# Disabled by default: no report, stdout unaffected.
out=$("$CURRY" "$TIMINGS_SCM")
check "no --timings: report absent" "$out" "441"

# Cache-miss run: goes through read+expand+compile+execute for real.
out=$("$CURRY" --timings "$TIMINGS_SCM" 2>&1 >/dev/null)
check_contains "--timings: report header present" "$out" "--timings (ms):"
check_contains "--timings: read line present"    "$out" "read"
check_contains "--timings: expand line present"  "$out" "expand"
check_contains "--timings: compile line present" "$out" "compile"
check_contains "--timings: execute line present" "$out" "execute"
check_contains "--timings: total line present"   "$out" "total"
out=$("$CURRY" --timings "$TIMINGS_SCM" 2>/dev/null)
check "--timings: stdout unaffected by report (report goes to stderr)" "$out" "441"

# Cache-hit run: compiled work should collapse to (near) zero, matching a
# skipped compile stage — this is the whole point of the instrumentation.
out=$("$CURRY" --timings "$TIMINGS_SCM" 2>&1 >/dev/null | grep 'compile')
check_contains "--timings: compile stage near-zero on .scc cache hit" "$out" "0.000"

# ─── .scc cache: content-hash keyed, with HIT/MISS visibility ─────────────────
CACHEHASH_SCM="$TMPDIR_CLI/cachehash_test.scm"
echo '(display (+ 1 2)) (newline)' > "$CACHEHASH_SCM"
rm -f "$(cache_of cachehash_test)"

out=$("$CURRY" --timings "$CACHEHASH_SCM" 2>&1 >/dev/null)
check_contains "cache: MISS reported on first (cache-miss) run" "$out" "MISS"
out=$("$CURRY" --timings "$CACHEHASH_SCM" 2>&1 >/dev/null)
check_contains "cache: HIT reported on second (cache-hit) run" "$out" "HIT"

# Content-hash keyed, not mtime: touching mtime with unchanged content must
# stay a HIT (mtime alone doesn't invalidate — the whole point of moving off
# the pre-v4 mtime+size scheme, which git checkout / cp -p / some editors
# can flip without changing content).
touch "$CACHEHASH_SCM"
out=$("$CURRY" --timings "$CACHEHASH_SCM" 2>&1 >/dev/null)
check_contains "cache: HIT survives an mtime touch with unchanged content" "$out" "HIT"

# Changed content must still invalidate the cache. One run does double duty:
# stdout must reflect the new content AND stderr must report MISS — check
# both from the same invocation (a prior plain run would itself consume the
# one available "miss" by recompiling and rewriting the cache).
echo '(display 99) (newline)' >> "$CACHEHASH_SCM"
out=$("$CURRY" --timings "$CACHEHASH_SCM" 2>/tmp/cachehash_stderr.$$)
err=$(cat /tmp/cachehash_stderr.$$); rm -f /tmp/cachehash_stderr.$$
check "cache: changed content is reflected (not served from stale cache)" "$out" "$(printf '3\n99')"
check_contains "cache: MISS reported after content actually changed" "$err" "MISS"

# -e/REPL don't go through the script-file cache at all — no cache line.
out=$("$CURRY" --timings -e '(display 1)' 2>&1 >/dev/null)
if grep -q 'cache' <<<"$out"; then
    echo "FAIL: --timings -e: no cache line (none expected, no cache decision made)"
    (( fail++ )) || true
else
    echo "PASS: --timings -e: no cache line (none expected, no cache decision made)"
    (( pass++ )) || true
fi

# Regression test: a process-substitution / pipe "source path" (bash's
# curry <(...), used by test_mcp.sh) must not be drained by cache-key
# hashing before the real compile pass gets to read it. Reading a whole
# file to hash it (the v4 content-hash scheme) consumes a one-shot,
# non-seekable stream — src_hash() now refuses non-regular files (checked
# via stat(), which doesn't touch content) rather than hashing them, so
# such inputs are simply never cached instead of silently losing their data.
out=$(printf '' | "$CURRY" <(echo '(display (+ 40 2)) (newline)'))
check "cache: process-substitution source is not drained by hashing" "$out" "42"

# A stale/wrong-format .scc (e.g. left over from an older curry build using
# the pre-v4 mtime+size scheme) must be rejected cleanly — recompiled from
# source, not misread/corrupted/crashed on. Hand-craft one: correct magic,
# wrong format-version byte (garbage after that is never reached, since the
# version check is the very next byte compared).
CACHEVER_SCM="$TMPDIR_CLI/cachever_test.scm"
echo '(display (* 6 7)) (newline)' > "$CACHEVER_SCM"
CACHEVER_SCC="$(cache_of cachever_test)"
mkdir -p "$(dirname "$CACHEVER_SCC")"
printf 'CURRYBC\x03garbage-not-a-real-v3-body' > "$CACHEVER_SCC"
out=$("$CURRY" "$CACHEVER_SCM")
check "cache: stale/wrong-version .scc rejected cleanly, recompiles" "$out" "42"
ver_byte=$(od -An -tx1 -j 7 -N 1 "$CACHEVER_SCC" | tr -d ' \n')
# The current number, from SCC_FMT_VER in src/scc.c (written there as '\xNN').
cur_ver=$(sed -n "s/^#define SCC_FMT_VER *'\\\\x\\([0-9a-fA-F][0-9a-fA-F]\\)'.*/\\1/p" \
          "$(dirname "$0")/../src/scc.c" | tr 'A-F' 'a-f')
check "cache: stale .scc rewritten in the current format version" "$ver_byte" "${cur_ver:-unknown}"

# Regression: Chunk.src_lambda (procedure-lambda/procedure-arglist's data
# source) used to never be written to .scc at all, so a script's SECOND run
# (a cache HIT, loaded from disk) silently lost it and returned #f, even
# though the exact same script's FIRST run (a cache MISS, compiled fresh in
# memory) had it correctly. Run the identical script twice and confirm both
# runs -- not just the first -- report the real lambda form.
SRCLAMBDA_SCM="$TMPDIR_CLI/srclambda_test.scm"
cat > "$SRCLAMBDA_SCM" <<'EOF'
(define (add x y) (+ x y))
(display (procedure-lambda add))
(newline)
(display (procedure-arglist add))
(newline)
EOF
rm -f "$(cache_of srclambda_test)"
out1=$("$CURRY" "$SRCLAMBDA_SCM")
out2=$("$CURRY" "$SRCLAMBDA_SCM")
expected=$'(lambda (x y) (+ x y))\n(x y)'
check "cache: procedure-lambda survives the first (cache MISS) run" "$out1" "$expected"
check "cache: procedure-lambda survives a second (cache HIT) run" "$out2" "$expected"

# #544 review: the hidden variable that holds a record type has a name that a
# .scc cache carries into later runs; a record type compiled in that later
# run (here through load) must not get the same name and take it over.
RTD_MAIN="$TMPDIR_CLI/rtd_main.scm"
RTD_OTHER="$TMPDIR_CLI/rtd_other.scm"
cat > "$RTD_OTHER" <<'RTDEOF'
(define-record-type other (make-other y) other? (y other-y))
RTDEOF
cat > "$RTD_MAIN" <<'RTDEOF'
(define-record-type point (make-point x) point? (x point-x))
(define p (make-point 1))
(load "rtd_other.scm")
(display (list (point? p) (point-x p) (point? (make-point 2))))
RTDEOF
rm -f "$(cache_of rtd_main)"
out1=$("$CURRY" "$RTD_MAIN" 2>&1)
out2=$("$CURRY" "$RTD_MAIN" 2>&1)
check "record type: first run (cache MISS)" "$out1" "(#t 1 #t)"
check "record type: second run (cache HIT) keeps its own type" "$out2" "(#t 1 #t)"

# #540: -l prints the error message (it printed #<error>) and fails the run;
# piped REPL input reports a read error once, drops the rest of that line and
# goes on with the next.
LBAD_SCM="$TMPDIR_CLI/lbad.scm"
printf '(quote #b2)\n' > "$LBAD_SCM"
rc=0; err=$("$CURRY" -l "$LBAD_SCM" 2>&1 >/dev/null) || rc=$?
check "-l with a read error exits 1" "$rc" "1"
check_contains "-l prints the read error message" "$err" "invalid number after #b"
LRAISE_SCM="$TMPDIR_CLI/lraise.scm"
printf '(error "lraise-boom")\n' > "$LRAISE_SCM"
rc=0; err=$("$CURRY" -l "$LRAISE_SCM" 2>&1 >/dev/null) || rc=$?
check "-l with a raise exits 1" "$rc" "1"
check_contains "-l prints the raised message" "$err" "lraise-boom"
REPL_ERR="$TMPDIR_CLI/repl_err.txt"
out=$(printf '(display 1) (quote #b2) (display 9)\n(display 3)\n' | "$CURRY" 2>"$REPL_ERR" | tail -1)
err=$(cat "$REPL_ERR")
check_contains "piped REPL prints the read error message" "$err" "invalid number after #b"
check "piped REPL drops the rest of the bad line, runs the next" "$out" "13"
n=$(printf '%s\n' "$err" | grep -c "read-error" || true)
check "piped REPL reports the bad line once" "$n" "1"

# #653: GNU readline wrote prompts and echoed piped input; a piped ,quit must
# also leave the history file alone.
HIST_HOME="$TMPDIR_CLI/histhome"
mkdir -p "$HIST_HOME"
printf 'keep-me\n' > "$HIST_HOME/.curry_history"
out=$(printf '(display 42)\n,quit\n' | HOME="$HIST_HOME" "$CURRY" 2>/dev/null | tail -1)
check "piped REPL writes no prompt or echo" "$out" "42"
check "piped ,quit leaves the history file alone" "$(cat "$HIST_HOME/.curry_history")" "keep-me"

# #547: a script that ends while an actor is still compiling under
# CURRY_JIT=force crashed in about half the runs (exit() destroyed LLVM's
# global objects under the actor's compile). Ten runs, each must exit 0.
JITEXIT_SCM="$TMPDIR_CLI/jit_exit.scm"
cat > "$JITEXIT_SCM" <<'JEOF'
(define-record-type a (make-a x) a? (x a-x set-a-x!))
(define-record-type b (make-b x) b? (x b-x))
(define (loop n acc) (if (= n 0) acc (loop (- n 1) (+ acc (a-x (make-a 1))))))
(display (loop 5000 0))
(define ac (spawn (lambda () (send! (receive) (list 9 (guard (e (#t 'raised)) (a-x (make-b 1))))))))
(send! ac (self))
JEOF
jit_fail=0
for i in 1 2 3 4 5 6 7 8 9 10; do
  CURRY_JIT=force "$CURRY" --clear-cache "$JITEXIT_SCM" >/dev/null 2>&1 || jit_fail=$((jit_fail+1))
done
check "an actor compiling at exit under CURRY_JIT=force: no crash in 10 runs" "$jit_fail" "0"

# exit's status (#547 review): #t 0, #f 1, an integer 0-255 itself, else 1
for pair in '(exit):0' '(exit #t):0' '(exit #f):1' '(exit 3):3' "(exit 'x):1" '(exit 256):1' '(exit -1):1'; do
  expr=${pair%:*}; want=${pair##*:}
  rc=0; "$CURRY" -e "$expr" >/dev/null 2>&1 || rc=$?
  check "exit status of $expr" "$rc" "$want"
done

# -e also reports.
out=$("$CURRY" --timings -e '(display (+ 1 2))' 2>&1 >/dev/null)
check_contains "--timings: works with -e" "$out" "--timings (ms):"

# -c (compile-only) must report real read/compile numbers too, not just
# expand — regression test for a review finding: the -c loop's
# scm_read/compiler_compile calls were originally uninstrumented, so
# --timings -c on a file using a macro silently showed read/compile/execute
# all at 0.000 while expand alone reported nonzero, misleadingly implying
# no real compiler work happened.
CTIMINGS_SCM="$TMPDIR_CLI/ctimings_test.scm"
cat > "$CTIMINGS_SCM" << 'SCHEME'
(define-syntax my-macro
  (syntax-rules ()
    [(my-macro x) (* x x)]))
(display (my-macro 21))
(newline)
SCHEME
rm -f "$TMPDIR_CLI/ctimings_test.scc"
out=$("$CURRY" --timings -c "$CTIMINGS_SCM" -o "$TMPDIR_CLI/ctimings_test.scc" 2>&1 >/dev/null)
check_contains "--timings -c: read line present"    "$out" "read"
read_val=$(printf '%s\n' "$out" | grep 'read' | awk '{print $2}')
compile_val=$(printf '%s\n' "$out" | grep 'compile' | awk '{print $2}')
[ "$read_val" != "0.000" ] && check "--timings -c: read is nonzero" "nonzero" "nonzero" \
    || check "--timings -c: read is nonzero" "$read_val" "nonzero"
[ "$compile_val" != "0.000" ] && check "--timings -c: compile is nonzero" "nonzero" "nonzero" \
    || check "--timings -c: compile is nonzero" "$compile_val" "nonzero"

# --help documents it.
out=$("$CURRY" --help 2>&1 || true)
check_contains "--help documents --timings" "$out" "--timings"

# ─── REPL commands survive a malformed argument (regression) ──────────────────
#
# ,expand/,asm/,break/,unbreak/,debug all read a second form (their
# argument) via scm_read after the top-level ,command read already
# succeeded. That second read used to run with no exception handler
# installed -- a malformed s-expression (e.g. an improper "(1 . . 2)")
# raised past it with nowhere to go, killing the whole REPL process
# instead of printing a read error and continuing. Found by independent
# review while verifying PR #97. If the REPL is still alive afterward,
# the trailing (display "still alive") runs and its output shows up.
for cmd in expand asm break unbreak debug; do
    out=$(printf ',%s (1 . . 2)\n(display "still alive")(newline)\n,quit\n' "$cmd" | "$CURRY" -i 2>&1 || true)
    check_contains "REPL survives malformed argument to ,$cmd" "$out" "still alive"
done

# ─── Malformed let/do/let-syntax/guard binding compiles to a clean error,
#     not a SIGSEGV (regression, issue #124) ──────────────────────────────────
#
# A let/let*/letrec/do/let-syntax/guard binding or clause with the wrong
# shape (not a pair, or a pair missing its init/body) was destructured via
# unchecked vcar/vcdr chains with no check that the binding itself was even
# a pair -- e.g. (let ((a)) 1) SIGSEGV'd the compiler instead of raising a
# catchable error. Three independent implementations had this bug: the
# Tier 2.1 IR pipeline (ir_lower.c/ir_emit.c), the classic bytecode
# compiler (compiler_classic.c), and the tree-walking evaluator (eval.c,
# reachable via the `eval` builtin -- covered separately in
# r7rs_tests.scm, since testing that path doesn't require a subprocess).
# do/let-syntax/guard specifically have NO IR lowering at all, so
# compiler_classic.c's own copy of the fix is these three forms' ONLY live
# compilation path outside eval.c's tree-walker -- this is the one place
# that path can actually be exercised, since a malformed TOP-LEVEL form
# must crash (or not) during the compile phase of a fresh `curry -e`
# invocation, before any runtime `guard` in a long-running test script
# could ever catch it.
#
# A bash pipeline's $? for a process killed by a signal is 128+signal
# (139 for SIGSEGV specifically on every platform this project targets);
# a clean Scheme-level error instead exits 1 via main.c's own error path.
# Asserting the exact clean-error exit code (not just "not 139") also
# catches a fix that silently swallows the error instead of reporting it.
check_no_segv() {
    local label="$1" form="$2"
    set +e
    "$CURRY" -e "$form" >/dev/null 2>&1
    local code=$?
    set -e
    check "$label" "$code" "1"
}
check_no_segv "let: malformed binding compiles to a clean error"          '(let ((a)) 1)'
check_no_segv "named let: malformed binding compiles to a clean error"    '(let loop ((a)) 1)'
check_no_segv "let*: malformed binding compiles to a clean error"         '(let* ((a)) 1)'
check_no_segv "letrec: malformed binding compiles to a clean error"       '(letrec ((a)) 1)'
check_no_segv "letrec*: malformed binding compiles to a clean error"      '(letrec* ((a)) 1)'
check_no_segv "do: malformed var-spec compiles to a clean error"          '(do ((a)) (#t) 1)'
check_no_segv "let-syntax: malformed binding compiles to a clean error"   '(let-syntax ((m)) 1)'
check_no_segv "letrec-syntax: malformed binding compiles to a clean error" '(letrec-syntax ((m)) 1)'
check_no_segv "guard: empty clause compiles to a clean error"             '(guard (e ()) 1)'

# ir_lower_letrec is shared by S_LETREC and S_LETREC_STAR; independent
# code review found it hardcoded "letrec" (not "letrec*") in the raised
# error message even for a letrec*-specific input -- cosmetic, but a
# wrong form name in an error message sent a developer looking at the
# wrong compiler code path. Checked here (not r7rs_tests.scm) because
# the malformed binding is a COMPILE-time error for the whole enclosing
# top-level form -- no runtime `guard` inside the same script could ever
# see it, so this needs the real subprocess-stderr text, same as every
# other compiler-path check in this section.
letrec_star_err=$("$CURRY" -e '(let ((f (lambda () (letrec* ((a)) 1)))) (f))' 2>&1 || true)
check "letrec*: malformed binding names letrec* (not letrec) in the error" \
      "$(echo "$letrec_star_err" | grep -c 'letrec\*: ill-formed special form')" "1"

# Issue #127: compile_cond/compile_case (compiler_classic.c) had the
# identical unchecked-clause-destructure crash as the let/letrec/do
# family above, found by independent security review of the #124/#125
# fix -- missed entirely since it's a different form family, not a
# variant of let. r7rs_tests.scm covers the eval.c (tree-walker) half
# via `eval`; these need a real subprocess compile for the same reason
# every other compiler-path check in this section does.
check_no_segv "cond: empty clause compiles to a clean error"  '(cond ())'
check_no_segv "cond: non-pair clause compiles to a clean error" '(cond 1)'
check_no_segv "case: empty clause compiles to a clean error"  '(case 1 ())'
check_no_segv "case: non-pair clause compiles to a clean error" '(case 1 1)'
out=$("$CURRY" -e '(display (list (cond (#f 1) (#t 2)) (case 2 ((1) (quote one)) ((2) (quote two)))))')
check "cond/case still compile and run correctly" "$out" "(2 two)"

# Confirms ordinary usage of all of these still compiles and runs correctly.
out=$("$CURRY" -e '(display (list (let ((a 1) (b 2)) (+ a b))
                                   (let* ((a 1) (b (+ a 1))) b)
                                   (letrec ((f (lambda (n) (if (= n 0) 1 (* n (f (- n 1))))))) (f 5))
                                   (do ((i 0 (+ i 1)) (s 0 (+ s i))) ((= i 5) s))
                                   (let-syntax ((m (syntax-rules () ((_ x) (+ x 1))))) (m 5))
                                   (guard (e (#t (quote caught))) (raise (quote oops)))))')
check "let/let*/letrec/do/let-syntax/guard still compile and run correctly" "$out" "(3 2 120 10 6 caught)"

# ─── Deeply nested let* compiles to a catchable stack-overflow, not a
#     SIGSEGV (regression, issue #125) ────────────────────────────────────────
#
# ir_emit and ir_emit_inline_call (Tier 2.1 IR pipeline, ir_emit.c)
# recurse into each other once per binding of a flat let*/letrec*/do
# chain -- unlike eval()'s own goto-tail trampoline, nothing here reuses
# a C frame, so a few hundred sequential bindings SIGSEGVs the whole
# process once the real C stack is exhausted, instead of the catchable
# stack-overflow condition eval() already raises for its own equivalent
# unbounded recursion. Fixed by sharing eval()'s own guard
# (check_c_stack_depth, runtime.c) at ir_emit's entry point. Must be
# tested via a real subprocess compile: `eval` exercises eval.c's own
# tree-walking let*, a plain while loop over bindings rather than
# per-binding C recursion, so it can't reach ir_emit.c's bug at all
# (see r7rs_tests.scm's own note at the same point).
#
# Built as literal source text, not generated Scheme, for the same
# reason r7rs_tests.scm's own 254-loop-variable named-let test (issue
# #120) is: this needs to appear as a real top-level form a subprocess
# actually compiles, and a plain bash loop avoids a python/perl
# dependency in this shell-based suite.
#
# 20001 bindings, not ~220 or even 3001: the guard fires at a FRACTION
# of the real per-thread C stack limit (check_c_stack_depth, runtime.c),
# and both the actual stack limit AND how much of it each recursion
# level of ir_emit consumes vary a lot across how this suite is built
# and invoked -- confirmed empirically twice:
#  - an interactive Debug-build shell here defaulted to an 8MB stack,
#    where ~220 bindings was enough to cross the guard's threshold, but
#    CTest's own test-runner process launches this script under a 64MB
#    stack, where 220 (and even 3000) bindings finished cleanly (exit
#    0, guard never fired) -- bumped to 3001, confirmed safe under a
#    64MB stack too.
#  - that 3001 figure then still failed the SAME way (exit 0, no
#    SIGSEGV) under CI's macOS Release build specifically: a Release
#    build's optimizer shrinks ir_emit's own per-call stack frame
#    enough that 3001 recursion levels no longer reaches the guard's
#    threshold at all, on top of the ulimit difference above. 20001 is
#    comfortably past the threshold measured empirically under a
#    Release build AND a 64MB stack simultaneously (triggers reliably
#    above ~8000 in that combination), while staying well under the
#    reader's own unrelated ~50000-element recursion limit (issue
#    #129) so this test keeps testing ir_emit's guard specifically,
#    not the reader's.
bindings=""
names=""
for i in $(seq 0 20000); do
    bindings="$bindings(p$i 1)"
    names="$names p$i"
done
big_letstar="(display (let* ($bindings) (+$names)))"
# Written to a real script file and run as a positional argument, NOT
# passed via -e: this form is ~300KB of source text, comfortably past
# Linux's default single-argument/whole-argv length limits (ARG_MAX) --
# confirmed the hard way when CI's ubuntu runners reported exit 126
# ("argument list too long", bash's own report for an execve() E2BIG)
# on the very first version of this test that used -e. A script file
# has no such limit.
BIG_LETSTAR_SCM="$TMPDIR_CLI/big_letstar.scm"
printf '%s\n' "$big_letstar" > "$BIG_LETSTAR_SCM"
set +e
"$CURRY" "$BIG_LETSTAR_SCM" >/dev/null 2>&1
big_letstar_code=$?
set -e
# Must be exactly 1: a clean error. Its body (+ p0 ... p20000) is a call
# with 20001 arguments, a compile error since #297. Exit 0 would mean a
# wrong answer (before #297 the argument count wrapped modulo 256 and this
# printed 33); a signal (>= 128) would mean a crash. Before issue #292 this
# exited 1 for a different reason: the old 4096-slot value stack overflowed.
check "let* with 20001 sequential bindings ending in a 20001-argument call is a clean error, not a SIGSEGV or a wrong answer" "$big_letstar_code" "1"
# Confirms a much smaller, entirely ordinary let* chain (nowhere near
# where the guard fires) still compiles and runs correctly.
out=$("$CURRY" -e '(display (let* ((p0 1) (p1 1) (p2 1) (p3 1) (p4 1) (p5 1) (p6 1) (p7 1) (p8 1) (p9 1)
                                    (p10 1) (p11 1) (p12 1) (p13 1) (p14 1) (p15 1) (p16 1) (p17 1) (p18 1) (p19 1))
                          (+ p0 p1 p2 p3 p4 p5 p6 p7 p8 p9 p10 p11 p12 p13 p14 p15 p16 p17 p18 p19)))')
check "let* with 20 sequential bindings still compiles and runs correctly" "$out" "20"

# ─── Compiler limits raise a compile error instead of compiling wrong code ──
#
# Bytecode operands are one byte: a call carries at most 255 arguments, a
# procedure at most 256 locals and 256 captured variables. Before, a call
# with 300 arguments had its count wrap modulo 256 ((+ 1 1 ...) with 300
# ones printed 44), and the locals/upvalue limits printed a message and
# carried on with slot 0. Tested through script files because `eval` uses
# the tree-walker, which has no such limit.
limit_script() {   # name, body
    printf '%s\n' "$2" > "$TMPDIR_CLI/$1.scm"
    set +e
    limit_out=$("$CURRY" "$TMPDIR_CLI/$1.scm" 2>&1)
    limit_code=$?
    set -e
}
ones() { local s=""; for i in $(seq 1 "$1"); do s="$s 1"; done; echo "$s"; }
names() { local s=""; for i in $(seq 0 $(( $2 - 1 ))); do s="$s $1$i"; done; echo "$s"; }
binds() { local s=""; for i in $(seq 0 $(( $2 - 1 ))); do s="$s ($1$i 1)"; done; echo "$s"; }

limit_script args255 "(display (+$(ones 255)))"
check "a call with 255 arguments still works" "$limit_code:$limit_out" "0:255"
limit_script args300 "(display (+$(ones 300)))"
check "a call with 300 arguments is a compile error (printed 44 before)" \
      "$limit_code:$(echo "$limit_out" | grep -c 'too many arguments in one call')" "1:1"
limit_script params300 "(define (f$(names a 300)) 0) (display 'compiled)"
check "a procedure with 300 parameters is a compile error" \
      "$limit_code:$(echo "$limit_out" | grep -c 'too many local variables')" "1:1"
# The closure is returned, so it is made: a lambda called where it is
# written is lowered as a let, and captures nothing (2e).
limit_script upvals300 "(define (f) (let* ($(binds p 300)) (lambda () (+ (+$(names p 100)) (+ $(names p 300 | cut -d' ' -f102-201)) (+ $(names p 300 | cut -d' ' -f202-301)))))) (display ((f)))"
check "a procedure capturing 300 variables is a compile error" \
      "$limit_code:$(echo "$limit_out" | grep -c 'captures too many variables')" "1:1"
limit_script upvals200 "(define (f) (let* ($(binds q 200)) ((lambda () (+ (+$(names q 100)) (+ $(names q 200 | cut -d' ' -f102-201))))))) (display (f))"
check "a procedure capturing 200 variables still works" "$limit_code:$limit_out" "0:200"
# Compilation recurses once per nested let* binding, and a Compiler is ~20 KB,
# so holding one in each recursive C frame overflowed the default 8 MB stack
# at about 200 bindings in an unoptimised build (#304). They live on the heap
# now; a 2 MB stack and 600 bindings is far beyond what the old frames allowed.
deep_out=$( (ulimit -s 2048; "$CURRY" -e "(define (f) (let* ($(binds q 600)) ((lambda () (+ (+$(names q 100))))))) (display (f))" 2>&1) || true)
check "a let* with 600 bindings compiles on a 2 MB stack (#304)" "$deep_out" "100"
limit_script values300 "(define (g) (call-with-values (lambda () (values$(ones 300))) (lambda a (length a)))) (display (g))"
check "values with 300 values is a compile error (gave 44 before)" \
      "$limit_code:$(echo "$limit_out" | grep -c 'too many arguments in one call')" "1:1"
limit_script applyargs300 "(define (g) (apply list$(ones 300) '(a))) (display (length (g)))"
check "apply with 300 spread arguments is a compile error" \
      "$limit_code:$(echo "$limit_out" | grep -c 'too many arguments in one call')" "1:1"
limit_script apply300 "(display (apply + (make-list 300 1)))"
check "apply with a 300-element list has no such limit" "$limit_code:$limit_out" "0:300"

# ─── Symbolic CAS (sx_simplify/sx_diff/etc, symbolic.c) shares the same
#     stack-depth guard -- deep expression construction raises a
#     catchable stack-overflow instead of a SIGSEGV (issue #134) ────────────
#
# Originally built via a chain of N nested `(sin ...)` applications one
# at a time (each call re-simplifying the whole existing tree so far),
# which cost O(depth-at-guard^2) before issue #137 added memoization to
# sx_simplify -- after #137, that exact construction no longer deepens
# the real C stack at all (each wrap only ever touches the ONE new
# outer node; the already-tagged subtree beneath it returns instantly
# with no recursion), so it can no longer reach this guard regardless
# of N. Switched to `up`-tuple nesting (O(1) per level, no
# simplification pass at all, same construction #134's own r7rs_tests.scm
# regression test for sx_depends_on/∫ already uses) consumed by `∂`
# (sx_diff has no memoization of its own -- #137 was scoped to
# sx_simplify only, see that issue), which still recurses the real C
# stack once per level and reaches the guard reliably. This test
# explicitly constrains the CHILD process's own stack via `ulimit -s`
# first, making the guard's threshold small, deterministic, and fast
# regardless of the host environment's default stack or build type.
#
# N was originally 3000, verified against a Debug build only -- an
# independent security review found that a Release build (smaller
# per-recursion-level stack frames under optimization, the same
# Debug-vs-Release threshold gap seen tuning #125/#129/#133/#134's own
# guards) does NOT reach the guard at N=3000 under this ulimit, so the
# "no-crash" branch fires instead and the test silently stops testing
# anything. Re-measured directly against both a Debug and a Release
# build here: N=3000 overflows in Debug but not Release; N=20000
# overflows in both. N=50000 keeps a comfortable margin above that
# while still finishing in well under a tenth of a second.
SYMDEEP_SCM="$TMPDIR_CLI/symdeep.scm"
cat > "$SYMDEEP_SCM" << 'SYMDEEP_EOF'
(define x (sym-var 'x))
(define (build-up n e) (if (= n 0) e (build-up (- n 1) (up e))))
(define big (build-up 50000 x))
(guard (e (#t (display (error-message e)))) (∂ big x) (display "no-crash"))
SYMDEEP_EOF
set +e
symdeep_out=$(bash -c "ulimit -s 2048; \"$CURRY\" \"$SYMDEEP_SCM\"" 2>&1)
set -e
# Matches on the specific stack-overflow condition's own message
# (via error-message), not just "guard caught something" -- an
# unrelated error (a typo, an unbound name) would otherwise also
# satisfy a bare "did guard's #t clause fire" check.
check_contains "symbolic: deep expression construction raises a catchable stack-overflow, not a SIGSEGV" \
               "$symdeep_out" "call stack overflow"
# Confirms ordinary symbolic construction/simplification/differentiation/
# printing (nowhere near where the guard fires) still works correctly.
sym_out=$("$CURRY" -e '(define x (sym-var (quote x)))
(display (list (sym->string (sym-expr (quote +) (sym-expr (quote sin) x) (sym-expr (quote *) x x)))
               (simplify (sym-expr (quote +) x 0))
               (∂ (sym-expr (quote sin) x) x)))')
check "symbolic: ordinary construction/simplify/diff/printing still work correctly" \
      "$sym_out" "(sin(x) + x^2 x (cos x))"

# ─── define-record-type / syntax-rules crash on malformed input on BOTH
#     the compiled and tree-walked paths (issue #135) ───────────────────────
#
# Unlike every other issue in this series (#124-#132), record_type_build_spec
# and sr_compile_fn are each a single function shared by compiler.c's native
# codegen and eval.c's own tree-walker case -- tests/r7rs_tests.scm's own
# `eval`-based checks already exercise this same shared code, but these
# subprocess checks confirm the actual top-level compiled path too.
check_no_segv "define-record-type: missing ctor/pred compiles to a clean error" \
              '(define-record-type x)'
check_no_segv "define-record-type: name itself a list compiles to a clean error" \
              '(define-record-type (x))'
check_no_segv "define-record-type: non-pair ctor-form compiles to a clean error" \
              '(define-record-type point x point? (x px))'
check_no_segv "define-record-type: non-pair field-spec compiles to a clean error" \
              '(define-record-type point (mk-point x) point? y)'
check_no_segv "syntax-rules: ellipsis identifier with nothing after it compiles to a clean error" \
              '(define-syntax m (syntax-rules x))'
check_no_segv "syntax-rules: empty rule compiles to a clean error" \
              '(define-syntax m (syntax-rules () ()))'
out=$("$CURRY" -e '(define-record-type point (mk-point x y) point? (x point-x) (y point-y set-point-y!))
(define-syntax my-if (syntax-rules () ((_ c t e) (cond (c t) (else e)))))
(display (list (point? (mk-point 1 2)) (point-x (mk-point 1 2)) (my-if #t (quote yes) (quote no))))')
check "define-record-type/syntax-rules still compile and run correctly" "$out" "(#t 1 yes)"

# A second round of independent review found the R6RS branch of
# record_type_build_spec had no validation at all, and that a
# malformed syntax-rules pattern (as opposed to a malformed rule)
# passed definition-time validation but crashed on first USE of the
# macro -- fixed to raise at definition time instead, so these need
# only the bare (define-syntax ...) form, not a call to the macro.
check_no_segv "define-record-type: R6RS field-spec too short compiles to a clean error" \
              '(define-record-type x (fields (mutable)))'
check_no_segv "define-record-type: R6RS non-symbol field name compiles to a clean error" \
              '(define-record-type x (fields 5))'
check_no_segv "define-record-type: non-symbol name compiles to a clean error" \
              '(define-record-type 5 (fields a))'
check_no_segv "define-record-type: name itself a pair compiles to a clean error" \
              '(define-record-type (x) (fields a))'
check_no_segv "syntax-rules: non-pair pattern compiles to a clean error" \
              '(define-syntax m (syntax-rules () (x 1)))'
check_no_segv "syntax-rules: fixnum pattern compiles to a clean error" \
              '(define-syntax m (syntax-rules () (5 1)))'
out2=$("$CURRY" -e '(define-record-type point2 (fields (mutable x) (immutable y) z))
(display (list (point2? (make-point2 1 2 3)) (point2-x (make-point2 1 2 3))))')
check "define-record-type R6RS with valid field specs still compiles and runs correctly" "$out2" "(#t 1)"

# ─── ,env REPL command vs concurrent GLOBAL_ENV mutation (issue #152) ──────────
#
# The REPL's ,env command used to read GLOBAL_ENV's frame->size/frame->syms
# directly with no synchronization, racing any actor's concurrent top-level
# (define ...) the same way modules_import's no-export-list import walk did
# before issue #148's fix -- both bypassed env.c's seqlock protocol, the
# only thing making GLOBAL_ENV safe to read while another actor's
# frame_define is reallocating its syms/vals/hidx arrays (frame_grow/
# frame_hash_rehash). Fixed by switching ,env to frame_snapshot_bindings
# (env.c), the same whole-frame seqlock-validated copy #148 introduced.
# Spawns several actors continuously defining fresh top-level globals while
# ,env runs repeatedly, verifying the REPL survives without crashing or
# hanging (piped stdin driving -i, matching this file's existing pattern
# for REPL command tests above).
ENV_SPAWN_SCM="$TMPDIR_CLI/env152_spawn.scm"
cat > "$ENV_SPAWN_SCM" << 'ENV152_EOF'
(define (definer-loop n tag)
  (if (> n 0)
      (begin
        (eval (list 'define (string->symbol (string-append "env152-" (symbol->string tag) "-" (number->string n))) n)
              (interaction-environment))
        (definer-loop (- n 1) tag))))
(define env152-d1 (spawn (lambda () (definer-loop 20000 'a))))
(define env152-d2 (spawn (lambda () (definer-loop 20000 'b))))
(display "env152-spawned")(newline)
ENV152_EOF
ENV_WAIT_SCM="$TMPDIR_CLI/env152_wait.scm"
cat > "$ENV_WAIT_SCM" << 'ENV152_EOF'
(let env152-loop ()
  (if (or (actor-alive? env152-d1) (actor-alive? env152-d2)) (env152-loop)))
(display "env152-defines-done")(newline)
ENV152_EOF
# ,env is issued as its own stdin line WHILE the two actors above are still
# actively running (spawn returns immediately; the REPL reads and runs the
# next line -- ,env -- with no wait in between), then the wait-script drains
# both actors before ,quit so the process doesn't exit mid-definition.
ENV152_OUT="$TMPDIR_CLI/env152_out.txt"
printf '%s\n,env\n,env\n%s\n,quit\n' "$(cat "$ENV_SPAWN_SCM")" "$(cat "$ENV_WAIT_SCM")" | "$CURRY" -i > "$ENV152_OUT" 2>&1
check_contains_file ",env survives concurrent GLOBAL_ENV mutation from other actors (issue #152) -- spawn completed" \
  "$ENV152_OUT" "env152-spawned"
check_contains_file ",env survives concurrent GLOBAL_ENV mutation from other actors (issue #152) -- actors ran to completion afterward" \
  "$ENV152_OUT" "env152-defines-done"

# ─── include is not cached (#779) ─────────────────────────────────────────────
#
# The cache is keyed on the script's own text, so a script with another file's
# forms compiled into it must not be cached: change the file and the old forms
# would still run.

INC_DATA="$TMPDIR_CLI/inc_data.scm"
INC_MAIN="$TMPDIR_CLI/inc_main.scm"
printf '(define inc-value 1)\n' > "$INC_DATA"
printf '(include "inc_data.scm")\n(display inc-value)\n(newline)\n' > "$INC_MAIN"
rm -f "$(cache_of inc_main)"
out=$("$CURRY" "$INC_MAIN" 2>&1)
check "include: first run" "$out" "1"
if [ -e "$(cache_of inc_main)" ]; then
    echo "FAIL: include: no .scc is written for a script that includes a file"
    (( fail++ )) || true
else
    echo "PASS: include: no .scc is written for a script that includes a file"
    (( pass++ )) || true
fi
printf '(define inc-value 2)\n' > "$INC_DATA"
out=$("$CURRY" "$INC_MAIN" 2>&1)
check "include: a change in the included file is seen on the next run" "$out" "2"

# ─── Summary ──────────────────────────────────────────────────────────────────

echo
echo "Results: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
