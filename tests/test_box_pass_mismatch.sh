#!/bin/bash
# Gap G1 of docs/thoughts/flat-closures-2026-12-21.md. The box pass (#448)
# compiles a form again with a plan of which locals to box, indexed by bind
# order. Its code is kept only if every local that it finds captured and
# assigned got a box; otherwise the form is compiled again with that pass's
# own plan, and a form that never agrees is a compile error that names it.
# Before, a second pass that bound other locals kept unboxed code or boxed
# the wrong locals without a word.
#
# Part 1 runs in every build: under the old expander, a macro used before
# its define-syntax in the same top-level begin makes the second pass
# compile a different program (#862). The boxes must still land on the
# captured, assigned variable. Under the new expander (the default)
# the forms are expanded in order, so such a use is a variable in both
# passes: there m is defined before the begin, and (e) checks #862 itself.
# Part 2 needs a hook that exists only in Debug builds,
# CURRY_DEBUG_BOX_MISMATCH, which makes no pass agree, to reach the error;
# it is skipped in other builds.
#
# Usage: test_box_pass_mismatch.sh <curry> <build type>

CURRY="${1:?usage: test_box_pass_mismatch.sh <curry> <build type>}"
command -v python3 >/dev/null 2>&1 || { echo "SKIP: python3 not found"; exit 77; }

dir="$(mktemp -d)"
trap 'rm -rf "$dir"' EXIT
pass=0; fail=0
ok()  { echo "PASS: $1"; pass=$((pass + 1)); }
bad() { echo "FAIL: $1"; fail=$((fail + 1)); }

MSG="compile: internal error: the compiler could not decide which variables of this form need a box"

# Under the new expander, m is defined first: the line is put before file $1.
new_first() {
    [ "${CURRY_EXPANDER:-}" != old ] || return 0
    { printf '%s\n' "$2"; cat "$1"; } > "$1.t" && mv "$1.t" "$1"
}

# -- Part 1: #862, in every build ------------------------------------------
# Pass 1 registers m; pass 2 then expands the uses of m that come before it.
# (a) pass 2 binds more boxable locals than pass 1
cat > "$dir/count.scm" <<'EOF'
(begin
  (define (f) (let ((n 0)) (lambda () (set! n 1) (m n))))
  (define-syntax m (syntax-rules () ((_ x) (let ((y x)) (list y y))))))
(display ((f)))
EOF
new_first "$dir/count.scm" '(define-syntax m (syntax-rules () ((_ x) (let ((y x)) (list y y)))))'
out="$("$CURRY" --clear-cache "$dir/count.scm" 2>&1)"
[ "$out" = "(1 1)" ] && ok "#862 (a): more locals in pass 2: compiles, set! seen" \
                     || bad "#862 (a): more locals in pass 2: compiles, set! seen (got: $out)"
# (b) the same number of other locals: pass 1's plan would box y, not n
cat > "$dir/order.scm" <<'EOF'
(begin
  (define (f)
    (list (m (let ((z 0)) z))
          (let ((n 0)) (lambda () (set! n (+ n 1)) n))
          (m 5)))
  (define-syntax m (syntax-rules (let) ((_ (let . r)) 'dropped) ((_ x) (let ((y x)) y)))))
(define c (cadr (f)))
(c)
(display (list (c) (c)))
(newline)
(display (disassemble c))
EOF
new_first "$dir/order.scm" "(define-syntax m (syntax-rules (let) ((_ (let . r)) 'dropped) ((_ x) (let ((y x)) y))))"
out="$("$CURRY" --clear-cache "$dir/order.scm" 2>&1)"
case "$out" in
    "(2 3)"*) ok "#862 (b): other locals in pass 2: the counter counts" ;;
    *) bad "#862 (b): other locals in pass 2: the counter counts (got: $out)" ;;
esac
case "$out" in
    *BOX_SET*) case "$out" in
                   *STORE_UP*) bad "#862 (b): n is boxed (STORE_UP found)" ;;
                   *) ok "#862 (b): n, captured and assigned, is boxed" ;;
               esac ;;
    *) bad "#862 (b): n, captured and assigned, is boxed (no BOX_SET: $out)" ;;
esac

# (c) #864: a later pass replays pass 1's transformers only to the same
# expression. Here pass 2's first compile-time evaluation is the let-syntax
# for k, which by position would get m's transformer.
cat > "$dir/replay.scm" <<'EOF'
(begin
  (define (f) (let ((n 0)) (lambda () (set! n (+ n 1)) (m n))))
  (define-syntax m
    (syntax-rules ()
      ((_ x) (let-syntax ((k (syntax-rules () ((_ y z) (list 'k y z))))) (k x 'extra)))
      ((_ a b) (list 'm a b)))))
(display ((f)))
EOF
new_first "$dir/replay.scm" "(define-syntax m (syntax-rules () ((_ x) (let-syntax ((k (syntax-rules () ((_ y z) (list 'k y z))))) (k x 'extra))) ((_ a b) (list 'm a b))))"
out="$("$CURRY" --clear-cache "$dir/replay.scm" 2>&1)"
case "$out" in   # (k... and not (k ...: the quoted k may be renamed (#863)
    "(k"*" 1 extra)") ok "#864: a later pass does not give k the transformer of m" ;;
    *) bad "#864: a later pass does not give k the transformer of m (got: $out)" ;;
esac

# (d) A transformer written in the source still runs once in a form that
# needs a second pass, also after one made by a macro expansion (a new
# object in each pass, so evaluated again).
cat > "$dir/once.scm" <<'EOF'
(define cnt 0)
(define-syntax bump (syntax-rules () ((_ e) (begin (set! cnt (+ cnt 1)) e))))
(define-syntax def-id (syntax-rules () ((_ name) (define-syntax name (syntax-rules () ((_ x) x))))))
(define (f)
  (def-id a)
  (define-syntax b (bump (syntax-rules () ((_ x) x))))
  (let ((n 0)) (lambda () (set! n (+ n 1)) (b (a n)))))
(display (list cnt ((f))))
EOF
out="$("$CURRY" --clear-cache "$dir/once.scm" 2>&1)"
[ "$out" = "(1 1)" ] && ok "a source transformer runs once after a generated one" \
                     || bad "a source transformer runs once after a generated one (got: $out)"

# (e) #862 under the new expander: a use before the define-syntax in the
# same top-level begin is a variable, whether or not a second pass runs
# (the issue's b.scm and c.scm agree).
if [ "${CURRY_EXPANDER:-}" != old ]; then
    cat > "$dir/b862.scm" <<'EOF'
(begin
  (define (f)
    (list (m (let ((z 0)) z))
          (let ((n 0)) (lambda () (set! n (+ n 1)) n))
          (m 5)))
  (define-syntax m (syntax-rules (let) ((_ (let . r)) 'dropped) ((_ x) (let ((y x)) y)))))
(display (guard (e (#t 'not-a-macro-here)) (car (f))))
EOF
    cat > "$dir/c862.scm" <<'EOF'
(begin
  (define (f) (list (m (let ((z 0)) z)) (m 5)))
  (define-syntax m (syntax-rules (let) ((_ (let . r)) 'dropped) ((_ x) (let ((y x)) y)))))
(display (guard (e (#t 'not-a-macro-here)) (car (f))))
EOF
    b="$("$CURRY" --clear-cache "$dir/b862.scm" 2>&1)"
    c="$("$CURRY" --clear-cache "$dir/c862.scm" 2>&1)"
    [ "$b" = not-a-macro-here ] && [ "$c" = not-a-macro-here ] \
        && ok "#862: a use before the define-syntax is a variable, with or without a second pass" \
        || bad "#862: a use before the define-syntax is a variable (got: $b / $c)"
fi

# -- Part 2: the Debug hook ------------------------------------------------
if [ "$2" != "Debug" ]; then
    echo "SKIP (part 2): the test hook exists only in Debug builds (this is '$2')"
    echo "$pass passed, $fail failed"
    [ $fail -eq 0 ]
    exit
fi

# A captured, assigned variable, so the second pass runs.
cat > "$dir/box.scm" <<'EOF'
(define (counter)
  (let ((n 0)) (lambda () (set! n (+ n 1)) n)))
(display ((counter)))
EOF

out="$("$CURRY" --clear-cache "$dir/box.scm" 2>&1)"
[ "$out" = "1" ] && ok "without the hook the form compiles and runs" \
                 || bad "without the hook the form compiles and runs (got: $out)"

out="$(CURRY_DEBUG_BOX_MISMATCH=1 "$CURRY" --clear-cache "$dir/box.scm" 2>&1)"; rc=$?
case "$out" in
    # the form as compiled: the new expander gives the let as the call it means
    *"$MSG"*"(define (counter) (let ((n 0))"*|*"$MSG"*"(define (counter) ((lambda (n)"*) ok "a script: the error names the form" ;;
    *) bad "a script: the error names the form (got: $out)" ;;
esac
[ $rc -ne 0 ] && ok "a script: the run fails" || bad "a script: the run fails (status 0)"
case "$out" in
    *"1"[[:space:]]*|"1") bad "a script: the unboxed code did not run (got: $out)" ;;
    *) ok "a script: the unboxed code did not run" ;;
esac

# Caught without guard: guard's own code assigns a variable its handler
# captures, so it needs a box, and the hook would fail it first.
out="$(CURRY_DEBUG_BOX_MISMATCH=1 "$CURRY" -e \
    '(call/cc (lambda (out)
       (with-exception-handler
         (lambda (e) (out (display (error-object-message e))))
         (lambda () (eval (quote (let ((k 0)) (lambda () (set! k 1) k))) (interaction-environment))))))' 2>&1)"
case "$out" in
    *"$MSG"*"(let ((k 0)) (lambda () (set! k 1) k))"*|*"$MSG"*"((lambda (k) (lambda () (set! k 1) k)) 0)"*) ok "eval: a catchable error that names the form" ;;
    *) bad "eval: a catchable error that names the form (got: $out)" ;;
esac

out="$(CURRY_DEBUG_BOX_MISMATCH=1 "$CURRY" -e '(display (let ((x 2)) (+ x 1)))' 2>&1)"
[ "$out" = "3" ] && ok "a form that needs no box has no second pass, so no error" \
                 || bad "a form that needs no box has no second pass, so no error (got: $out)"

# A long form is cut to 160 bytes and "...", never inside a UTF-8 character:
# byte 160 falls 3 bytes into a run of 4-byte characters (cuneiform).
python3 -I - "$dir/long.scm" <<'PY'
import sys
pad = "a" * 100
s = "(define (long)\n  (let ((n 0)) (lambda () (set! n 1) (list \"%s%s\" n))))\n" % (pad, "\U00012000" * 40)
open(sys.argv[1], "w", encoding="utf-8").write(s)
PY
CURRY_DEBUG_BOX_MISMATCH=1 "$CURRY" --clear-cache "$dir/long.scm" > "$dir/long.out" 2>&1
if python3 -I - "$dir/long.out" <<'PY'
import sys
raw = open(sys.argv[1], "rb").read()
text = raw.decode("utf-8")            # raises on a cut character
line = next(l for l in text.splitlines() if "please report it: " in l)
shown = line.split("please report it: ", 1)[1]
body = shown[:-3] if shown.endswith("...") else None
assert body is not None, "no ..."
assert len(body.encode("utf-8")) <= 160, len(body.encode("utf-8"))
assert body.startswith("(define (long)"), body[:30]
PY
then ok "a long form is cut at 160 bytes on a character boundary"
else bad "a long form is cut at 160 bytes on a character boundary ($(cat "$dir/long.out"))"
fi

echo "$pass passed, $fail failed"
[ $fail -eq 0 ]
