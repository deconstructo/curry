#!/usr/bin/env bash
# test_global_shadowing_cache.sh -- a script that defines a name hiding a form
# still hides it when it runs from its .scc cache (#557).
#
# Usage: test_global_shadowing_cache.sh <curry-binary>
#
# The compiler registers the definition when it compiles the script; a cached
# script is not compiled, so the VM registers it as the definition runs. The
# script defines `when`, then evals `(when 6)` at run time: the second run,
# from the cache, must give the same answer as the first.

set -uo pipefail
CURRY="${1:?usage: test_global_shadowing_cache.sh <curry>}"
dir="$(mktemp -d)"
trap 'rm -rf "$dir"' EXIT
export HOME="$dir/home"
mkdir -p "$HOME"
cat > "$dir/s.scm" <<'SCM'
(define (when x) (* x 2))
(display (eval '(when 6) (interaction-environment)))
(newline)
SCM
first="$("$CURRY" "$dir/s.scm" 2>&1)"
[ -f "$HOME/.cache/curry$(cd "$dir" && pwd -P)/s.scc" ] || { echo "FAIL: no cache was written"; exit 1; }
second="$("$CURRY" "$dir/s.scm" 2>&1)"
if [ "$first" = "12" ] && [ "$second" = "12" ]; then
    echo "PASS: first run and cached run both print 12"
else
    echo "FAIL: first run: '$first', cached run: '$second' (expected 12 twice)"
    exit 1
fi
