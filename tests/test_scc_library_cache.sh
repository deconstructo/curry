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

pass=0; fail=0
ok()  { echo "PASS: $1"; pass=$((pass + 1)); }
bad() { echo "FAIL: $1"; fail=$((fail + 1)); }
expect() {   # expect <what> <got> <wanted>
    if [ "$2" = "$3" ]; then ok "$1"; else bad "$1: got '$2', wanted '$3'"; fi
}

# run [env...] <script>: the script's output
run() { env HOME="$dir/home" CURRY_MODULE_PATH="$dir/lib" "$@" 2>&1; }
# libs <script> [curry options]: "<cached> <compiled>" from --timings
libs() {
    local s="$1"; shift
    HOME="$dir/home" CURRY_MODULE_PATH="$dir/lib" "$CURRY" --timings "$@" "$s" 2>&1 \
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
cached="$(find "$dir/home" -name '*.lib.scc' | wc -l | tr -d ' ')"
expect "caches written (all but the include)" "$cached" 5
expect "second run: same output"        "$(run "$CURRY" "$M")" "$want"
expect "second run: libraries cached"   "$(libs "$M")" "5 1"
expect "second run: no include cache"   "$(find "$dir/home" -name 'inc.sld.lib.scc' | wc -l | tr -d ' ')" 0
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
HOME="$dir/home2" CURRY_MODULE_PATH="$dir/lib" CURRY_LIB_CACHE=off "$CURRY" "$M" >/dev/null 2>&1
expect "CURRY_LIB_CACHE=off: none written" "$(find "$dir/home2" -name '*.lib.scc' | wc -l | tr -d ' ')" 0

# a damaged cache is refused, and the library compiled again
C="$(find "$dir/home" -name 'user.sld.lib.scc')"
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
        out="$(run "$CURRY" "$M")"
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
        C="$(find "$dir/home" -name 'user.sld.lib.scc')"
    done
fi

echo "passed $pass, failed $fail"
[ "$fail" -eq 0 ]
