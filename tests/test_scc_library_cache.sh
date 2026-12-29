#!/usr/bin/env bash
# test_scc_library_cache.sh -- a library file's .scc cache (expander piece 4,
# docs/thoughts/expander-design-2026-12-27.md).
#
# Usage: test_scc_library_cache.sh <curry-binary>
#
# A library file loaded from source writes a cache of what its load did; the
# next load replays it. Checks, under whichever expander CURRY_EXPANDER picks:
#   - a second run loads every library from its cache, with the same output:
#     procedures, an exported syntax-rules macro that uses another macro and
#     a helper procedure, a record type, a parameter, state set
#     when the library loads, cond-expand, an R6RS library, two libraries in
#     one file, a file with no define-library, and a syntax-case macro (kept
#     as source in the cache under the new expander);
#   - a library loaded from its cache by an import that runs inside a call
#     leaves the caller's values as they were;
#   - a library whose code holds an imported library's macro expanded misses
#     its cache when that library changes (the dependency is transitive);
#   - a library that uses include is not cached, and still loads;
#   - --clear-cache compiles the libraries again;
#   - CURRY_LIB_CACHE=off writes no library cache;
#   - a cache cut short, or with bytes changed, is refused without a crash,
#     and the library is compiled again.
# The caches go under a HOME made for the test.

set -uo pipefail
CURRY="${1:?usage: test_scc_library_cache.sh <curry>}"

dir="$(mktemp -d)"
trap 'rm -rf "$dir"' EXIT
dir="$(cd "$dir" && pwd -P)"   # the real path: the cache mirrors it
mkdir -p "$dir/home" "$dir/lib/t" "$dir/s"
# the module path goes through a symbolic link and "..", as the standard
# one (<exe>/../lib/curry/modules) does: libraries are known by real path
ln -s "$dir/lib" "$dir/ln"
LIBPATH="$dir/ln/../lib"

pass=0; fail=0
ok()  { echo "PASS: $1"; pass=$((pass + 1)); }
bad() { echo "FAIL: $1"; fail=$((fail + 1)); }
expect() {   # expect <what> <got> <wanted>
    if [ "$2" = "$3" ]; then ok "$1"; else bad "$1: got '$2', wanted '$3'"; fi
}

# run [env...] <script>: the script's output
run() { env HOME="$dir/home" CURRY_MODULE_PATH="$LIBPATH" "$@" 2>&1; }
# libs <script> [curry options]: "<cached> <compiled>" from --timings
libs() {
    local s="$1"; shift
    HOME="$dir/home" CURRY_MODULE_PATH="$LIBPATH" "$CURRY" --timings "$@" "$s" 2>&1 \
        | awk '$1 == "libraries" { c = $2; m = $4 } END { print (c == "" ? 0 : c) " " (m == "" ? 0 : m) }'
}

# (t base): procedures, macros, a record type, a parameter, load-time state
cat > "$dir/lib/t/base.sld" <<'EOF'
(define-library (t base)
  ;; helper and inner: an exported syntax-rules macro's expansion names them
  ;; (the rule in CLAUDE.md)
  (export twice inner helper make-pt pt-x pt? scale with-scale loads add-all)
  (import (scheme base))
  (cond-expand
    (r7rs (begin (define flavour 'r7rs)))
    (else (begin (define flavour 'other))))
  (begin
    (define loads 0)
    (set! loads (+ loads 1))
    (define (helper x) (* 2 x))
    (define-syntax inner (syntax-rules () ((_ x) (helper x))))
    (define-syntax twice (syntax-rules () ((_ x) (inner x))))
    (define-record-type pt (make-pt x) pt? (x pt-x))
    (define scale (make-parameter 10))
    (define-syntax with-scale
      (syntax-rules () ((_ n body) (parameterize ((scale n)) body))))
    (define (add-all . xs) (apply + xs))))
EOF
# (t user): holds (t base)'s macro expanded in its own code
cat > "$dir/lib/t/user.sld" <<'EOF'
(define-library (t user)
  (export use-twice)
  (import (scheme base) (t base))
  (begin (define (use-twice x) (twice x))))
EOF
# R6RS
cat > "$dir/lib/t/six.sld" <<'EOF'
(library (t six) (export six) (import (rnrs)) (define (six) 6))
EOF
# two libraries in one file: (t pair) and (t pair-extra)
cat > "$dir/lib/t/pair.sld" <<'EOF'
(define-library (t pair-extra) (export extra) (import (scheme base)) (begin (define extra 40)))
(define-library (t pair) (export p) (import (scheme base) (t pair-extra)) (begin (define p (+ extra 2))))
EOF
# a file with no define-library
cat > "$dir/lib/t/plain.scm" <<'EOF'
(define plain-value 99)
EOF
# syntax-case
cat > "$dir/lib/t/sc.sld" <<'EOF'
(define-library (t sc)
  (export swap!)
  (import (scheme base))
  (begin
    (define-syntax swap!
      (lambda (stx)
        (syntax-case stx ()
          ((_ a b) (syntax (let ((tmp a)) (set! a b) (set! b tmp)))))))))
EOF
# include: not cached
printf '(define included 7)\n' > "$dir/lib/t/inc-body.scm"
cat > "$dir/lib/t/inc.sld" <<'EOF'
(define-library (t inc) (export included) (import (scheme base)) (include "inc-body.scm"))
EOF

M="$dir/s/main.scm"
cat > "$M" <<'EOF'
(import (scheme base) (scheme write) (t base) (t user) (t six) (t pair) (t sc) (t inc))
(display (list (twice 5) (use-twice 4) (pt-x (make-pt 3)) (pt? (make-pt 1))
               (scale) (with-scale 3 (scale)) loads (add-all 1 2 3) (six) p included))
(let ((a 1) (b 2)) (swap! a b) (display (list a b)))
(newline)
EOF
# a library loaded (from its cache, the second time) by an import that runs
# inside a call, with values on the stack below it
cat > "$dir/lib/t/late.sld" <<'EOF2'
(define-library (t late) (export late) (import (scheme base))
  (begin (define (late) 'late) (define x (list 1 2 3)) (set! x (cdr x))))
EOF2
D="$dir/s/deep.scm"
cat > "$D" <<'EOF2'
(import (scheme base) (scheme write) (scheme eval) (scheme repl))
(define (f a b c)
  ;; the library loads while a, b and c are on the stack as arguments of list
  (list a b c (eval '(late) (environment '(t late))) a b c))
(display (list (f 1 2 3) (f 4 5 6)))
EOF2
P="$dir/s/plain.scm"
printf '(import (scheme base) (scheme write) (t plain))\n(display plain-value)\n' > "$P"

want='(10 8 3 #t 10 3 1 6 6 42 7)(2 1)'
expect "first run"                      "$(run "$CURRY" "$M")" "$want"
cached="$(find "$dir/home" -name '*.lscc' | wc -l | tr -d ' ')"
expect "caches written (all but the include)" "$cached" 5
expect "second run: same output"        "$(run "$CURRY" "$M")" "$want"
expect "second run: libraries cached"   "$(libs "$M")" "5 1"
expect "second run: no include cache"   "$(find "$dir/home" -name 'inc.sld.lscc' | wc -l | tr -d ' ')" 0
expect "plain file: first run"          "$(run "$CURRY" "$P")" 99
expect "plain file: cached"             "$(libs "$P")" "1 0"
expect "plain file: from the cache"     "$(run "$CURRY" "$P")" 99

want_d='((1 2 3 late 1 2 3) (4 5 6 late 4 5 6))'
expect "import in a call: first run"     "$(run "$CURRY" "$D")" "$want_d"
expect "import in a call: from the cache" "$(run "$CURRY" "$D")" "$want_d"
expect "import in a call: cached"        "$(libs "$D")" "1 0"

# (t base) changes: (t user)'s code holds its macro, so (t user) misses too
sed -i.bak 's/(\* 2 x)/(* 3 x)/' "$dir/lib/t/base.sld"
expect "changed library: both compiled" "$(libs "$M")" "3 3"
expect "changed library: new result"    "$(run "$CURRY" "$M")" '(15 12 3 #t 10 3 1 6 6 42 7)(2 1)'
expect "changed library: cached again"  "$(libs "$M")" "5 1"

expect "--clear-cache compiles them"    "$(libs "$M" --clear-cache)" "0 6"
expect "--clear-cache: same output"     "$(run "$CURRY" --clear-cache "$M")" '(15 12 3 #t 10 3 1 6 6 42 7)(2 1)'

rm -rf "$dir/home2"; mkdir -p "$dir/home2"
HOME="$dir/home2" CURRY_MODULE_PATH="$LIBPATH" CURRY_LIB_CACHE=off "$CURRY" "$M" >/dev/null 2>&1
expect "CURRY_LIB_CACHE=off: none written" "$(find "$dir/home2" -name '*.lscc' | wc -l | tr -d ' ')" 0

# a damaged cache is refused, and the library compiled again
C="$(find "$dir/home" -name 'user.sld.lscc')"
size=$(wc -c < "$C" | tr -d ' ')
head -c $((size / 2)) "$C" > "$C.cut" && cat "$C.cut" > "$C" && rm -f "$C.cut"
expect "cut cache: same output"         "$(run "$CURRY" "$M")" '(15 12 3 #t 10 3 1 6 6 42 7)(2 1)'
expect "cut cache: rewritten, cached"   "$(libs "$M")" "5 1"
if command -v python3 >/dev/null 2>&1; then
    for seed in 1 2 3 4 5 6 7 8; do
        python3 - "$C" "$seed" <<'EOF'
import random, sys
p, seed = sys.argv[1], int(sys.argv[2])
b = bytearray(open(p, 'rb').read())
r = random.Random(seed)
for _ in range(4):
    i = r.randrange(40, len(b))
    b[i] = r.randrange(256)
open(p, 'wb').write(bytes(b))
EOF
        out="$(run "$CURRY" "$M")"; st=$?
        # a crash's message comes from the shell, outside what is captured
        if [ "$st" -ge 128 ]; then bad "changed bytes ($seed): killed by signal $((st - 128))"; continue; fi
        case "$out" in
            *'(15 12 3 #t 10 3 1 6 6 42 7)(2 1)'*) ok "changed bytes ($seed): same output" ;;
            *) # a change the checks cannot see (in a string or a number) may
               # change a value, but must not crash
               case "$out" in
                   *egmentation*|*bort*|*"internal error"*) bad "changed bytes ($seed): $out" ;;
                   *) ok "changed bytes ($seed): no crash" ;;
               esac ;;
        esac
        run "$CURRY" --clear-cache "$M" >/dev/null   # a fresh cache for the next round
        C="$(find "$dir/home" -name 'user.sld.lscc')"
    done
fi

# --- found in review (2026-12-29) ---
mkdir -p "$dir/lib/u"

# an include in a library's body: the included file is a dependency
printf '(define inc-v 1)\n' > "$dir/lib/u/inc-body.scm"
cat > "$dir/lib/u/inc.sld" <<'EOF'
(define-library (u inc) (export inc-v) (import (scheme base)) (begin (include "inc-body.scm")))
EOF
I="$dir/s/inc.scm"
printf '(import (scheme base) (scheme write) (u inc))\n(display inc-v)\n' > "$I"
expect "body include: first run"        "$(run "$CURRY" "$I")" 1
expect "body include: cached"           "$(libs "$I")" "1 0"
printf '(define inc-v 2)\n' > "$dir/lib/u/inc-body.scm"
expect "body include: file changed"     "$(run "$CURRY" "$I")" 2

# a program's own macro, which a library uses without importing it: under
# the old expander the library sees it, so the library is not kept in a
# cache for other programs; under the new one it does not see it (#1038),
# and the library is cached as any other
cat > "$dir/lib/u/dl.sld" <<'EOF'
(define-library (u dl) (export fv) (import (scheme base)) (begin (define (fv) (pmac 21))))
EOF
P1="$dir/s/pmac1.scm"; P2="$dir/s/pmac2.scm"
cat > "$P1" <<'EOF'
(define-syntax pmac (syntax-rules () ((_ x) (* 2 x))))
(import (scheme base) (scheme write) (u dl))
(display (fv))
EOF
printf '(import (scheme base) (scheme write) (u dl))\n(display (guard (e (#t (quote unbound))) (fv)))\n' > "$P2"
if [ "${CURRY_EXPANDER:-}" != old ]; then
    expect "program macro: not seen by the library (#1038)" \
           "$(run "$CURRY" "$P1" | grep -c 'unbound variable: pmac')" 1
    expect "program macro: the library is cached" \
           "$(find "$dir/home" -name 'dl.sld.lscc' | wc -l | tr -d ' ')" 1
else
    expect "program macro: first program"   "$(run "$CURRY" "$P1")" 42
    expect "program macro: not cached"      "$(find "$dir/home" -name 'dl.sld.lscc' | wc -l | tr -d ' ')" 0
fi
expect "program macro: other program"   "$(run "$CURRY" "$P2")" unbound

# a library the program defines under the name of a library file: a cache
# compiled against the file's macros is not used
cat > "$dir/lib/u/y.sld" <<'EOF'
(define-library (u y) (export m) (import (scheme base)) (begin (define-syntax m (syntax-rules () ((_ x) (* 2 x))))))
EOF
cat > "$dir/lib/u/x.sld" <<'EOF'
(define-library (u x) (export f) (import (scheme base) (u y)) (begin (define (f) (m 21))))
EOF
A="$dir/s/ya.scm"; B="$dir/s/yb.scm"
printf '(import (scheme base) (scheme write) (u x))\n(display (f))\n' > "$A"
cat > "$B" <<'EOF'
(define-library (u y) (export m) (import (scheme base)) (begin (define-syntax m (syntax-rules () ((_ x) (* 3 x))))))
(import (scheme base) (scheme write) (u x))
(display (f))
EOF
expect "program's library: file's first" "$(run "$CURRY" "$A")" 42
expect "program's library: file's again" "$(run "$CURRY" "$A")" 42
expect "program's library: its own"      "$(run "$CURRY" "$B")" 63
expect "program's library: file's after" "$(run "$CURRY" "$A")" 42

# the same, a level down: (u x2) holds the expansion of (u z)'s macro,
# reached through (u y2)'s
cat > "$dir/lib/u/z.sld" <<'EOF'
(define-library (u z) (export zm) (import (scheme base)) (begin (define-syntax zm (syntax-rules () ((_ x) (* 2 x))))))
EOF
cat > "$dir/lib/u/y2.sld" <<'EOF'
(define-library (u y2) (export ym zm) (import (scheme base) (u z)) (begin (define-syntax ym (syntax-rules () ((_ x) (zm x))))))
EOF
cat > "$dir/lib/u/x2.sld" <<'EOF'
(define-library (u x2) (export f2) (import (scheme base) (u y2)) (begin (define (f2) (ym 21))))
EOF
A2="$dir/s/za.scm"; B2="$dir/s/zb.scm"
printf '(import (scheme base) (scheme write) (u x2))
(display (f2))
' > "$A2"
cat > "$B2" <<'EOF'
(define-library (u z) (export zm) (import (scheme base)) (begin (define-syntax zm (syntax-rules () ((_ x) (* 3 x))))))
(import (scheme base) (scheme write) (u x2))
(display (f2))
EOF
expect "program's library below: file's"  "$(run "$CURRY" "$A2")" 42
expect "program's library below: cached"  "$(libs "$A2")" "3 0"
expect "program's library below: its own" "$(run "$CURRY" "$B2")" 63

# a library that imports one already loaded is cached
L="$dir/s/loaded.scm"
printf '(import (scheme base) (scheme write) (u y) (u x))
(display (f))
' > "$L"
expect "already loaded: first run"      "$(run "$CURRY" "$L")" 42
expect "already loaded: all cached"     "$(libs "$L")" "2 0"

# two libraries in a file, the second importing the first: a library that
# imports the second is cached
cat > "$dir/lib/u/two.sld" <<'EOF'
(define-library (u two-a) (export a) (import (scheme base)) (begin (define a 1)))
(define-library (u two) (export b) (import (scheme base) (u two-a)) (begin (define b (+ a 1))))
EOF
cat > "$dir/lib/u/outer.sld" <<'EOF'
(define-library (u outer) (export c) (import (scheme base) (u two)) (begin (define c (+ b 1))))
EOF
O="$dir/s/outer.scm"
printf '(import (scheme base) (scheme write) (u outer))\n(display c)\n' > "$O"
expect "two in a file: first run"       "$(run "$CURRY" "$O")" 3
expect "two in a file: both cached"     "$(libs "$O")" "2 0"
touch "$dir/lib/u/outer.sld"; printf '\n' >> "$dir/lib/u/outer.sld"
expect "two in a file: outer compiled"  "$(libs "$O")" "1 1"
expect "two in a file: outer cached"    "$(libs "$O")" "2 0"

# cond-expand's (library X) loads X, from the cache as from source
cat > "$dir/lib/u/side.sld" <<'EOF'
(define-library (u side) (export) (import (scheme base) (scheme write)) (begin (display "side ")))
EOF
cat > "$dir/lib/u/ce.sld" <<'EOF'
(define-library (u ce) (export has) (import (scheme base))
  (cond-expand ((library (u side)) (begin (define has #t))) (else (begin (define has #f)))))
EOF
E="$dir/s/ce.scm"
printf '(import (scheme base) (scheme write) (u ce))\n(display has)\n' > "$E"
expect "cond-expand library: first run" "$(run "$CURRY" "$E")" "side #t"
expect "cond-expand library: cached"    "$(run "$CURRY" "$E")" "side #t"
expect "cond-expand library: counts"    "$(libs "$E")" "2 0"

expect "program's library below: file's after" "$(run "$CURRY" "$A2")" 42

# a program's library whose name has no path (an R6RS version, a string):
# the checks of a cache pass it by, and raise nothing
V="$dir/s/version.scm"
cat > "$V" <<'EOF'
(library (vv lib (1 0)) (export q) (import (rnrs)) (define q 1))
(import (scheme base) (scheme write) (u x))
(display (f))
(guard (e (#t (display " caught")))
  (display (eval '(f2) (environment '(u x2)))))
(define-library (vv "s") (export r) (import (scheme base)) (begin (define r 2)))
(display " done")
EOF
expect "odd library names: first run"   "$(run timeout 30 "$CURRY" "$V")" "4242 done"
expect "odd library names: from caches" "$(run timeout 30 "$CURRY" "$V")" "4242 done"

echo "passed $pass, failed $fail"
[ "$fail" -eq 0 ]
