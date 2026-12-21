#!/bin/bash
# Gap G1 of docs/thoughts/flat-closures-2026-12-21.md: when the second compile
# pass (the one with boxes, #448) binds a different number of boxable locals
# than the first, compiling is an error that names the form. It used to keep
# the first, unboxed code without a word.
#
# No real program reaches that error (a survey of the test suite, lib/ and
# r7rs-benchmarks found none on 2026-12-22), so a Debug build has a hook:
# CURRY_DEBUG_BOX_MISMATCH makes the second pass report one local more. The
# hook does not exist in other builds, where this test is skipped.
#
# Usage: test_box_pass_mismatch.sh <curry> <build type>

CURRY="${1:?usage: test_box_pass_mismatch.sh <curry> <build type>}"
if [ "$2" != "Debug" ]; then
    echo "SKIP: the test hook exists only in Debug builds (this is '$2')"
    exit 77
fi
command -v python3 >/dev/null 2>&1 || { echo "SKIP: python3 not found"; exit 77; }

dir="$(mktemp -d)"
trap 'rm -rf "$dir"' EXIT
pass=0; fail=0
ok()  { echo "PASS: $1"; pass=$((pass + 1)); }
bad() { echo "FAIL: $1"; fail=$((fail + 1)); }

MSG="compile: internal error: the second pass (with boxes) bound"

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
    *"$MSG"*"(define (counter) (let ((n 0))"*) ok "a script: the error names the form" ;;
    *) bad "a script: the error names the form (got: $out)" ;;
esac
[ $rc -ne 0 ] && ok "a script: the run fails" || bad "a script: the run fails (status 0)"
case "$out" in
    *"1"[[:space:]]*|"1") bad "a script: the unboxed code did not run (got: $out)" ;;
    *) ok "a script: the unboxed code did not run" ;;
esac

out="$(CURRY_DEBUG_BOX_MISMATCH=1 "$CURRY" -e \
    '(guard (e ((error-object? e) (display (error-object-message e))))
       (eval (quote (let ((k 0)) (lambda () (set! k 1) k))) (interaction-environment)))' 2>&1)"
case "$out" in
    *"$MSG"*"(let ((k 0)) (lambda () (set! k 1) k))"*) ok "eval: a catchable error that names the form" ;;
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
