#!/usr/bin/env bash
# test_scc_syntax_cache.sh -- syntax-case code in the .scc caches (expander
# piece 4, second PR; docs/thoughts/expander-design-2026-12-27.md).
#
# Usage: test_scc_syntax_cache.sh <curry-binary>
#
# Under the new expander, a program or library that uses syntax-case keeps
# syntax objects, their scopes and the scopes' bindings, compiled patterns
# and templates in its compiled code (src/expand/persist.c). Checks that
# runs from the caches give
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
#   - a template compiled from a cache drops the same scopes as from
#     source (code review): a transformer's own local `helper` is not
#     what its template's `helper` means, both for a cached library's macro
#     used by a program compiled now and for a program's macro used by
#     eval after its cache is read;
#   - a cache with bytes changed is refused or still runs, without a crash;
#   - under the new expander, forged files from the security review: each
#     procedure that syntax-case output calls swapped for another (they
#     took a pattern, template or macro record from any value), and a
#     pattern made malformed (it was compiled at first use to a null
#     pointer): each raises or runs, and the malformed pattern raises.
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

# pruning: the template's helper is the library's variable, 42
mkdir -p "$dir/lib/t"
cat > "$dir/lib/t/pr.sld" <<'EOF'
(define-library (t pr)
  (export m helper)
  (import (scheme base))
  (begin
    (define helper 42)
    (define-syntax m
      (lambda (stx)
        (let ((helper 1))
          (syntax-case stx () ((_ a) (syntax (list helper a)))))))))
EOF
for i in 1 2 3; do   # the program changes, so it compiles; the library's cache is used
    printf '(import (scheme base) (scheme write) (t pr))\n(display (m 5)) ; %s\n' "$i" > "$dir/s/pr.scm"
    expect "pruning, cached library ($i)" "$(run "$CURRY" "$dir/s/pr.scm")" "(42 5)"
done
cat > "$dir/s/pr2.scm" <<'EOF'
(import (scheme base) (scheme write) (scheme eval) (scheme repl))
(define helper 42)
(define-syntax m
  (lambda (stx)
    (let ((helper 1))
      (syntax-case stx () ((_ a) (syntax (list helper a)))))))
(display (list (m 5) (eval '(m 6) (interaction-environment))))
EOF
for i in 1 2; do
    expect "pruning, eval after the program's cache ($i)" "$(run "$CURRY" "$dir/s/pr2.scm")" "((42 5) (42 6))"
done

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
expect "define-getter in a program: not cached" "$(timing "$P2")" "MISS 1 0"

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

if command -v python3 >/dev/null 2>&1; then
    F="$dir/forge"; mkdir -p "$F"
    printf "%s\n" "(define (f x) (syntax-case x () ((a b zqz) (syntax b))))" \
        "(display (f '(1 2 3)))" > "$F/p.scm"
    printf "%s\n" "(define (f x) (syntax-case x () ((a ... b zqz) (syntax b))))" \
        "(display (f '(1 2 3)))" > "$F/q.scm"
    HOME="$dir/home" "$CURRY" -c "$F/p.scm" -o "$F/p.scc" >/dev/null 2>&1
    HOME="$dir/home" "$CURRY" -c "$F/q.scm" -o "$F/q.scc" >/dev/null 2>&1
    # p-<site>-<n>.scc: CTAG_EXPAND (16), X_PRIM (2), index -> n
    python3 - "$F" <<'EOF'
import sys
d = sys.argv[1]
b = open(d + '/p.scc', 'rb').read()
for k, i in enumerate(i for i in range(len(b) - 2) if b[i] == 16 and b[i + 1] == 2 and b[i + 2] < 6):
    for n in range(6):
        if n != b[i + 2]:
            f = bytearray(b); f[i + 2] = n
            open(f'{d}/p-{k}-{n}.scc', 'wb').write(bytes(f))
q = open(d + '/q.scc', 'rb').read()
for k, i in enumerate(i for i in range(len(q) - 2) if q[i:i + 3] == b'zqz'):
    f = bytearray(q); f[i:i + 3] = b'...'
    open(f'{d}/q-{k}.scc', 'wb').write(bytes(f))
EOF
    n=0; crashed=0
    for c in "$F"/p-*.scc "$F"/q-*.scc; do
        [ -f "$c" ] || continue
        n=$((n + 1))
        HOME="$dir/home" "$CURRY" "$c" >/dev/null 2>&1; st=$?
        if [ "$st" -ge 128 ]; then crashed=$((crashed + 1)); echo "  killed by signal $((st - 128)): $(basename "$c")"; fi
    done
    if [ "$n" -ge 10 ] && [ "$crashed" -eq 0 ]; then ok "forged files: $n run, none crashed"
    else bad "forged files: $n run, $crashed crashed"; fi
    qout="$(for c in "$F"/q-*.scc; do [ -f "$c" ] && HOME="$dir/home" "$CURRY" "$c" 2>&1; done)"
    if [[ "$qout" == *"malformed pattern in a cache"* ]]
    then ok "forged files: a malformed cached pattern raises"
    else bad "forged files: no malformed-pattern error"; fi
fi

# Macros a library's template writes into the program (#1043, #1044,
# #1050): a run from the caches gives what a run from source gives. The
# program quotes the library macro's procedure (#1044), so it is not cached
# itself, and runs from source with the library from its cache.
cat > "$dir/lib/t/tmpl.sld" <<'EOF'
(define-library (t tmpl)
  (export defcl mk-alias defuse)
  (import (scheme base) (scheme case-lambda))
  (begin
    (define-syntax defcl (syntax-rules () ((_ n) (define-syntax n case-lambda))))
    (define-syntax t-hid (lambda (x) (syntax-case x () ((_ e) #'(list 'lib-hid e)))))
    (define-syntax mk-alias (syntax-rules () ((_ n) (define-syntax n t-hid))))
    (define-syntax defuse
      (syntax-rules () ((_) (begin (define-syntax t-helper (syntax-rules () ((_) 'helper)))
                                   (define (t-use-helper) (t-helper))))))))
EOF
T="$dir/s/tmpl.scm"
cat > "$T" <<'EOF'
(import (scheme base) (scheme write) (scheme eval) (scheme repl) (t tmpl))
(defcl n)
(define-syntax t-hid (syntax-rules () ((_ e) (list 'program-hid e))))
(mk-alias hh)
(defuse)
(write (list ((n ((a) (list 'one a))) 1) (hh 9) (eval '(hh 10) (interaction-environment))
             (t-use-helper) (t-helper)))
(newline)
EOF
twant="$(fresh "$T")"
expect "library templates: from source" "$twant" "((one 1) (lib-hid 9) (lib-hid 10) helper helper)"
expect "library templates: first run" "$(run "$CURRY" "$T")" "$twant"
expect "library templates: from the caches" "$(run "$CURRY" "$T")" "$twant"

# #1045: a top-level macro that a macro defined in a let writes. It printed
# 42 from source and "unbound variable: foo" from the cache, since the
# compiled code did not define foo.
F="$dir/s/letdef.scm"
cat > "$F" <<'EOF'
(import (scheme base) (scheme write) (scheme eval) (scheme repl))
(define-syntax p (lambda (x) 42))
(define-syntax gen
  (let () (define-syntax inner (syntax-rules () ((_ n) (define-syntax n p))))
          (syntax-rules () ((_) (inner foo)))))
(gen)
(write (list (foo) (eval '(foo) (interaction-environment))))
(newline)
EOF
expect "#1045: from source" "$(fresh "$F")" "(42 42)"
expect "#1045: first run" "$(run "$CURRY" "$F")" "(42 42)"
expect "#1045: from the cache" "$(run "$CURRY" "$F")" "(42 42)"
expect "#1045: the cache is used" "$(timing "$F" | cut -d' ' -f1)" "HIT"

# An alias of a core form, (define-syntax my-if if), in a program and in a
# library: the compiled code defines it again ((%form-alias 'if)), so a run
# from the cache has it too, the library's from its own cache.
cat > "$dir/lib/t/falias.sld" <<'EOF'
(define-library (t falias)
  (import (scheme base))
  (export lib-if use-lib-if)
  (begin
    (define-syntax lib-if if)
    (define (use-lib-if x) (lib-if x 'lib-yes 'lib-no))))
EOF
F="$dir/s/falias.scm"
cat > "$F" <<'EOF'
(import (scheme base) (scheme write) (scheme eval) (scheme repl) (t falias))
(define-syntax my-if if)
(define-syntax my-lambda lambda)
(define (f x) ((my-lambda (y) (my-if y 1 2)) x))
(write (list (f #t) (f #f) (use-lib-if #f) (lib-if #t 'l1 'l2)
             (eval '(my-if #f 3 4) (interaction-environment))))
(newline)
EOF
expect "form alias: from source" "$(fresh "$F")" "(1 2 lib-no l1 4)"
expect "form alias: first run" "$(run "$CURRY" "$F")" "(1 2 lib-no l1 4)"
expect "form alias: from the cache" "$(run "$CURRY" "$F")" "(1 2 lib-no l1 4)"
expect "form alias: the caches are used" "$(timing "$F")" "HIT 1 0"

echo "passed $pass, failed $fail"
[ "$fail" -eq 0 ]
