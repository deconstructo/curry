#!/bin/sh
# Uninterned symbols in a .scc cache (#975). A macro puts the same gensym
# into the code twice, as quoted data. The script must print the same
# answers when compiled and when loaded from its cache: the two constants
# are one symbol (eq?), and it is not the interned symbol of its name.
#
# Usage: gensym_scc_test.sh <curry>
curry=$1
dir=$(mktemp -d) || exit 1
trap 'rm -rf "$dir"' EXIT
cat > "$dir/t.scm" <<'SCM'
(define-syntax two
  (lambda (x)
    (let ((g (gensym "k")))
      #`(list '#,g '#,g))))
(define l (two))
(display (list (eq? (car l) (cadr l))
               (eq? (car l) (string->symbol (symbol->string (car l))))))
(newline)
SCM
want="(#t #f)"
bad=0
first=$(HOME="$dir" "$curry" --clear-cache "$dir/t.scm" 2>&1)
[ "$first" = "$want" ] || { echo "FAIL: compiled: $first (wanted $want)"; bad=1; }
# --timings reports on stderr whether the cache was used; the program's
# own line is somewhere in the same output.
second=$(HOME="$dir" "$curry" --timings "$dir/t.scm" 2>&1)
case $second in *HIT*) ;; *) echo "FAIL: the second run did not use the cache: $second"; exit 1 ;; esac
printf '%s\n' "$second" | grep -qxF "$want" || { echo "FAIL: from the cache: $second (wanted $want)"; bad=1; }
[ $bad = 0 ] && echo "PASS: gensym constants, compiled and from the cache"
exit $bad
