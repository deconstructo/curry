#!/usr/bin/env bash
# test_scc_syntax_cache.sh -- syntax-case code in the .scc caches (expander
# piece 4, second PR; docs/thoughts/expander-design-2026-12-27.md).
#
# Usage: test_scc_syntax_cache.sh <curry-binary>
#
# Under the new expander, a program or library that uses syntax-case keeps
# syntax objects, their scopes and the scopes' bindings, compiled patterns
# and templates in its compiled code (src/expand/persist.c). Checks, under
# whichever expander CURRY_EXPANDER picks, that runs from the caches give
# what a run from source gives:
#   - hygiene (a template's tmp beside the user's tmp), a recursive macro,
#     a fender, a literal (matched by binding: a local => does not match),
#     nested ellipses, with-syntax, quasisyntax and unsyntax-splicing, a
#     macro that defines a macro, a local syntax-rules macro around a
#     template, a plain symbol in a transformer's output;
#   - the same macros exported by a library, used by a program, and a
#     macro the library defines with its own macro-defining macro;
#   - the program's cache is used (HIT) and the library comes from its
#     cache;
#   - a program whose own code holds a scope of the library's environment
#     (it defines a macro with the library's define-getter) is not cached,
#     since a program's cache cannot name another library's environment,
#     and still runs;
#   - a cache with bytes changed is refused or still runs, without a crash.
# The caches go under a HOME made for the test.

set -uo pipefail
CURRY="${1:?usage: test_scc_syntax_cache.sh <curry>}"

dir="$(mktemp -d)"
trap 'rm -rf "$dir"' EXIT
dir="$(cd "$dir" && pwd -P)"
mkdir -p "$dir/home" "$dir/lib/t" "$dir/s"

pass=0; fail=0
ok()  { echo "PASS: $1"; pass=$((pass + 1)); }
bad() { echo "FAIL: $1"; fail=$((fail + 1)); }
expect() {   # expect <what> <got> <wanted>
    if [ "$2" = "$3" ]; then ok "$1"; else bad "$1: got '$2', wanted '$3'"; fi
}
run() { env HOME="$dir/home" CURRY_MODULE_PATH="$dir/lib" "$@" 2>&1; }
# from source, no cache read or written
fresh() { env HOME="$dir/nohome" CURRY_MODULE_PATH="$dir/lib" CURRY_LIB_CACHE=off "$CURRY" --clear-cache "$@" 2>&1; }
timing() {   # timing <script>: "<HIT|MISS> <cached> <compiled>"
    HOME="$dir/home" CURRY_MODULE_PATH="$dir/lib" "$CURRY" --timings "$1" 2>&1 \
        | awk '$1 == "cache" { h = $2 } $1 == "libraries" { c = $2; m = $4 } END { print h " " c " " m }'
}
mkdir -p "$dir/nohome"

cat > "$dir/lib/t/sc.sld" <<'EOF'
(define-library (t sc)
  (export swap! my-or my-cond pairs-of define-getter lib-seven qs-list with-helper twice2 plain-sym)
  (import (scheme base))
  (begin
    (define-syntax swap!
      (lambda (stx)
        (syntax-case stx ()
          ((_ a b) (syntax (let ((tmp a)) (set! a b) (set! b tmp)))))))
    (define-syntax my-or
      (lambda (stx)
        (syntax-case stx ()
          ((_) #'#f)
          ((_ e) #'e)
          ((_ e r ...) #'(let ((t e)) (if t t (my-or r ...)))))))
    ;; a literal, matched by binding
    (define-syntax my-cond
      (lambda (stx)
        (syntax-case stx (=>)
          ((_ (test => f)) #'(let ((v test)) (if v (f v) 'none)))
          ((_ (test e)) #'(if test e 'none)))))
    ;; nested ellipses and a fender
    (define-syntax pairs-of
      (lambda (stx)
        (syntax-case stx ()
          ((_ h (k v ...) ...) (identifier? #'h)   ; a fender
           #'(list 'h (cons 'k (list v ...)) ...))
          ((_ . rest) #''no))))
    ;; a macro that defines a macro
    (define-syntax define-getter
      (lambda (stx)
        (syntax-case stx ()
          ((_ name val)
           #'(define-syntax name
               (lambda (s) (syntax-case s () ((_) #'val))))))))
    (define-getter lib-seven 7)
    (define-syntax qs-list
      (lambda (stx)
        (syntax-case stx ()
          ((_ a b ...) #`(list a #,(length #'(b ...)) #,@#'(b ...))))))
    ;; a local syntax-rules macro around the template
    (define-syntax with-helper
      (lambda (stx)
        (let-syntax ((twice (syntax-rules () ((_ e) (list e e)))))
          (syntax-case stx ()
            ((_ x) (with-syntax ((y #'x)) #'(twice2 y)))))))
    (define (twice2 v) (list v v))
    ;; a plain symbol in the output: list as at the definition
    (define-syntax plain-sym
      (lambda (stx)
        (syntax-case stx ()
          ((_ a) (list 'list #'a #'a)))))))
EOF

P="$dir/s/prog.scm"
cat > "$P" <<'EOF'
(import (scheme base) (scheme write) (t sc))
(define-syntax local-swap!
  (lambda (stx)
    (syntax-case stx ()
      ((_ a b) #'(let ((tmp a)) (set! a b) (set! b tmp))))))
(let ((tmp 1) (other 2))
  (swap! tmp other)
  (local-swap! tmp other)
  (local-swap! tmp other)
  (display (list tmp other)))
(display (list (my-or #f #f 3) (my-or) (my-cond (5 => (lambda (v) (* v 2))))
               (let ((=> #f)) (my-cond (#t =>)))
               (pairs-of x (a 1 2) (b 3)) (pairs-of 1 2)
               (lib-seven) (qs-list 1 2 3) (with-helper 4)
               (let ((list vector)) (plain-sym 9))))
(newline)
EOF

want="$(fresh "$P")"
case "$want" in
    *rror*|*ḫiṭītu*) bad "from source: $want" ;;
    *) ok "from source: $want" ;;
esac
expect "first run"                "$(run "$CURRY" "$P")" "$want"
expect "second run: from caches"  "$(run "$CURRY" "$P")" "$want"
expect "third run: from caches"   "$(run "$CURRY" "$P")" "$want"
expect "caches used"              "$(timing "$P")" "HIT 1 0"

P2="$dir/s/prog2.scm"
cat > "$P2" <<'EOF'
(import (scheme base) (scheme write) (t sc))
(define-getter seven 7)
(display (list (seven) (lib-seven)))
(newline)
EOF
want2="$(fresh "$P2")"
expect "define-getter in a program: from source" "$want2" "(7 7)"
expect "define-getter in a program: first run"   "$(run "$CURRY" "$P2")" "$want2"
expect "define-getter in a program: second run"  "$(run "$CURRY" "$P2")" "$want2"
if [ "${CURRY_EXPANDER:-}" = new ]; then
    expect "define-getter in a program: not cached" "$(timing "$P2")" "MISS 1 0"
fi

# a damaged cache: refused, or run; never a crash
if command -v python3 >/dev/null 2>&1; then
    for which in sc.sld.lscc prog.scc; do
        for seed in 1 2 3 4 5 6; do
            run "$CURRY" "$P" >/dev/null   # a cache to damage
            C="$(find "$dir/home" -name "$which")"
            if [ -z "$C" ]; then bad "changed bytes ($which $seed): no cache to change"; continue; fi
            python3 - "$C" "$seed" <<'EOF'
import random, sys
p, seed = sys.argv[1], int(sys.argv[2])
b = bytearray(open(p, 'rb').read())
r = random.Random(seed)
for _ in range(6):
    i = r.randrange(40, len(b))
    b[i] = r.randrange(256)
open(p, 'wb').write(bytes(b))
EOF
            out="$(run "$CURRY" "$P")"; st=$?
            if [ "$st" -ge 128 ]; then bad "changed bytes ($which $seed): killed by signal $((st - 128))"
            else ok "changed bytes ($which $seed): no crash"; fi
            rm -f "$C"
        done
    done
fi

echo "passed $pass, failed $fail"
[ "$fail" -eq 0 ]
