#!/usr/bin/env bash
# test_scc_dependencies.sh -- a script's .scc cache is refused when a file its
# code depends on has changed (#859).
#
# Usage: test_scc_dependencies.sh <curry-binary>
#
# A macro that a script imports from a library, or that a file it loads
# defines, is expanded into the script's own cached code. Checks that:
#   - an unchanged script with an imported library hits its cache;
#   - after the library's macro changes, the cache misses and the new
#     expansion runs;
#   - after a file that load read changes, the new macro runs;
#   - with CURRY_MODULE_PATH pointing at another copy of the library, that
#     copy's macro runs, and the first one again when it is switched back;
#   - with the library gone, the run fails without a crash (the import runs
#     again and finds nothing, so this holds without #859's fix too);
#   - a cache whose dependency count is forged to 0xFFFFFFFF is refused
#     without a crash, and the script is compiled again.
# The cache goes under a HOME made for the test.

set -uo pipefail
CURRY="${1:?usage: test_scc_dependencies.sh <curry>}"
command -v python3 >/dev/null 2>&1 || { echo "SKIP: python3 not found"; exit 0; }

dir="$(mktemp -d)"
trap 'rm -rf "$dir"' EXIT
dir="$(cd "$dir" && pwd -P)"   # the real path: the cache mirrors it
mkdir -p "$dir/home" "$dir/a/mylib" "$dir/b/mylib" "$dir/s"

lib() {   # lib <dir> <factor>
    printf '(define-library (mylib m) (export twice) (import (scheme base))\n  (begin (define-syntax twice (syntax-rules () ((_ x) (* %s x))))))\n' "$2" > "$1/mylib/m.sld"
}
lib "$dir/a" 2
lib "$dir/b" 7
printf '(import (scheme base) (scheme write) (mylib m))\n(display (twice 5))\n' > "$dir/s/main.scm"
printf '(define-syntax thrice (syntax-rules () ((_ x) (* 3 x))))\n' > "$dir/s/mac.scm"
printf '(import (scheme base) (scheme write) (scheme load))\n(load "mac.scm")\n(display (thrice 5))\n' > "$dir/s/loads.scm"

pass=0; fail=0
ok()  { echo "PASS: $1"; pass=$((pass + 1)); }
bad() { echo "FAIL: $1"; fail=$((fail + 1)); }

# run <module-path> <script>: prints the script's output
run() { HOME="$dir/home" CURRY_MODULE_PATH="$1" "$CURRY" "$2" 2>&1; }
# cache <module-path> <script>: prints HIT or MISS
cache() {
    HOME="$dir/home" CURRY_MODULE_PATH="$1" "$CURRY" --timings "$2" 2>&1 \
        | awk '$1 == "cache" { print $2 }'
}
expect() {   # expect <what> <got> <wanted>
    if [ "$2" = "$3" ]; then ok "$1"; else bad "$1: got '$2', wanted '$3'"; fi
}

M="$dir/s/main.scm"
expect "first run"                     "$(run "$dir/a" "$M")" 10
expect "unchanged library: cache hit"  "$(cache "$dir/a" "$M")" HIT
expect "unchanged library: old result" "$(run "$dir/a" "$M")" 10

lib "$dir/a" 3
expect "changed library: cache miss"   "$(cache "$dir/a" "$M")" MISS
expect "changed library: new result"   "$(run "$dir/a" "$M")" 15
expect "changed library: hit again"    "$(cache "$dir/a" "$M")" HIT

expect "other library path"            "$(run "$dir/b" "$M")" 35
expect "first library path again"      "$(run "$dir/a" "$M")" 15

L="$dir/s/loads.scm"
expect "load: first run"               "$(run "$dir/a" "$L")" 15
expect "load: cache hit"               "$(cache "$dir/a" "$L")" HIT
printf '(define-syntax thrice (syntax-rules () ((_ x) (* 4 x))))\n' > "$dir/s/mac.scm"
expect "load: changed file, new result" "$(run "$dir/a" "$L")" 20

run "$dir/a" "$M" >/dev/null           # cache it again
rm "$dir/a/mylib/m.sld"
out="$(run "$dir/a" "$M")"; rc=$?
if [ $rc -ne 0 ] && [ $rc -lt 128 ]; then ok "library removed: an error, no crash"
else bad "library removed: status $rc, output '$out'"; fi

# Forge the dependency count of main.scm's cache.
lib "$dir/a" 2
run "$dir/a" "$M" >/dev/null
scc="$dir/home/.cache/curry$dir/s/main.scc"
if [ -f "$scc" ]; then
    python3 - "$scc" <<'PY'
import struct, sys
p = sys.argv[1]
b = bytearray(open(p, 'rb').read())
off = 8 + 1 + b[8] + 8 + 4 + 8   # magic, version string, build ID, opcodes, hash
b[off:off + 4] = struct.pack('<I', 0xFFFFFFFF)
open(p, 'wb').write(b)
PY
    out="$(run "$dir/a" "$M")"; rc=$?
    if [ "$out" = 10 ] && [ $rc -eq 0 ]; then ok "forged dependency count: refused, compiled again"
    else bad "forged dependency count: status $rc, output '$out'"; fi
else
    bad "no cache file at $scc"
fi

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
