#!/usr/bin/env bash
# test_cli_paths.sh -- where curry reads and writes files (#589, #590, #591).
#
# Usage: test_cli_paths.sh <curry-binary>
#
#   #591  a lib/curry/modules directory under the current directory is not on
#         the module search path.
#   #590  -c does not write through a symlink at the output path, and reports
#         failure (nonzero exit) when it cannot write the output.
#   #589  a script that changes directory, or edits its own source, while it
#         runs is cached under the path and hash it had when it started.
# The cache lives under $HOME/.cache/curry, so HOME is set to a temp directory.

set -uo pipefail
CURRY="${1:?usage: test_cli_paths.sh <curry>}"
case "$CURRY" in /*) ;; *) CURRY="$PWD/$CURRY" ;; esac

dir="$(mktemp -d)"
trap 'chmod -R u+w "$dir" 2>/dev/null; rm -rf "$dir"' EXIT
export HOME="$dir/home"; mkdir -p "$HOME"
pass=0; fail=0
ok()  { echo "PASS: $1"; pass=$((pass + 1)); }
bad() { echo "FAIL: $1"; fail=$((fail + 1)); }

# ── #591 ────────────────────────────────────────────────────────────────────
mkdir -p "$dir/tree/lib/curry/modules"
cat > "$dir/tree/lib/curry/modules/planted.sld" <<'SCM'
(define-library (planted)
  (import (scheme base))
  (export planted-value)
  (begin (define planted-value 42)))
SCM
echo '(import (planted)) (display planted-value)' > "$dir/tree/use.scm"
out="$(cd "$dir/tree" && "$CURRY" --clear-cache use.scm 2>&1)"
[ "$out" != "42" ] && ok "a lib/curry/modules under the current directory is not searched" \
                   || bad "imported a module from ./lib/curry/modules"
out="$(cd "$dir/tree" && CURRY_MODULE_PATH="$dir/tree/lib/curry/modules" "$CURRY" --clear-cache use.scm 2>&1)"
[ "$out" = "42" ] && ok "CURRY_MODULE_PATH still finds it" \
                  || bad "CURRY_MODULE_PATH did not find the module: $out"

# ── #590 ────────────────────────────────────────────────────────────────────
echo '(display "hi")' > "$dir/l.scm"
echo SENTINEL > "$dir/target.txt"
ln -s target.txt "$dir/l.scc"
"$CURRY" -c "$dir/l.scm" >/dev/null 2>&1; rc=$?
[ "$(cat "$dir/target.txt")" = "SENTINEL" ] && ok "-c does not write through a symlink" \
                                           || bad "-c overwrote the file a symlink points at"
[ "$rc" -ne 0 ] && ok "-c reports failure when the output is a symlink" \
                || bad "-c exited 0 though it wrote nothing"

mkdir "$dir/ro"; echo '(display 1)' > "$dir/ro/a.scm"; chmod 555 "$dir/ro"
if [ -w "$dir/ro" ]; then
    echo "SKIP: read-only directory is writable (running as root)"
else
    "$CURRY" -c "$dir/ro/a.scm" -o "$dir/ro/z.scc" >/dev/null 2>&1; rc=$?
    [ "$rc" -ne 0 ] && ok "-c -o in a read-only directory exits nonzero" \
                    || bad "-c -o in a read-only directory exited 0"
fi

# ── #589 ────────────────────────────────────────────────────────────────────
mkdir -p "$dir/A" "$dir/B"
cat > "$dir/A/s.scm" <<SCM
(import (curry posix)) (display "A-code") (set-current-directory! "$dir/B")
SCM
echo '(display "B-code")' > "$dir/B/s.scm"
( cd "$dir/A" && "$CURRY" s.scm >/dev/null 2>&1 )
out="$("$CURRY" "$dir/B/s.scm" 2>&1)"
[ "$out" = "B-code" ] && ok "a script that changes directory is cached under its own path" \
                      || bad "B/s.scm ran as: $out"

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
