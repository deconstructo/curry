#!/usr/bin/env bash
# test_define_syntax_once.sh -- a top-level define-syntax whose transformer
# is a procedure runs its transformer expression once per run (#987), both
# in a run that compiles the script and in a run from its .scc cache.
#
# Usage: test_define_syntax_once.sh <curry-binary>
#
# The compiler evaluates the expression to define the macro for the forms
# after it; the compiled code defines it again, for a run from the cache,
# which does not compile. The compiled code now skips that second
# evaluation when this process compiled it.
#
# The transformer returns plain data: under the new expander, a #' template
# puts a syntax object in the code, which the .scc cache cannot hold yet, so
# no cache would be written.
#
# Run under each expander by ctest's environment (CURRY_EXPANDER).

set -uo pipefail
CURRY="${1:?usage: test_define_syntax_once.sh <curry>}"
dir="$(mktemp -d)"
trap 'rm -rf "$dir"' EXIT
export HOME="$dir/home"
mkdir -p "$HOME"
cat > "$dir/s.scm" <<'SCM'
(define count 0)
(define-syntax m
  (begin (set! count (+ count 1))
         (lambda (x) (list 'quote 'ok))))
(write (list (m) count (eval '(m) (interaction-environment))))
(newline)
SCM
first="$("$CURRY" "$dir/s.scm" 2>&1)"
[ -f "$HOME/.cache/curry$(cd "$dir" && pwd -P)/s.scc" ] || { echo "FAIL: no cache was written"; exit 1; }
second="$("$CURRY" "$dir/s.scm" 2>&1)"
want="(ok 1 ok)"
if [ "$first" = "$want" ] && [ "$second" = "$want" ]; then
    echo "PASS: first run and cached run both print $want"
else
    echo "FAIL: first run: '$first', cached run: '$second' (expected $want twice)"
    exit 1
fi
