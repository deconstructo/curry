#!/bin/sh
# Uninterned symbols and the .scc cache (#975). A script whose compiled
# constants hold an uninterned symbol is not cached: a loaded copy could not
# be the symbol that the running code makes. Two scripts, each run twice
# (the second run would use a cache if there were one); both runs must give
# the same answer, and the second must not be a cache hit.
#  1. a macro puts the same gensym, made while expanding, into the code twice;
#  2. a gensym made when the script runs is put into a macro's output, and
#     the code compares the two (found by review: from a cache this gave #f).
#
# Usage: gensym_scc_test.sh <curry>
curry=$1
dir=$(mktemp -d) || exit 1
trap 'rm -rf "$dir"' EXIT
bad=0

# check NAME WANT: run $dir/NAME.scm twice
check() {
    name=$1; want=$2
    first=$(HOME="$dir" "$curry" --clear-cache "$dir/$name.scm" 2>&1)
    [ "$first" = "$want" ] || { echo "FAIL: $name, first run: $first (wanted $want)"; bad=1; }
    # --timings reports on stderr whether the cache was used; the program's
    # own line is somewhere in the same output.
    second=$(HOME="$dir" "$curry" --timings "$dir/$name.scm" 2>&1)
    case $second in *HIT*) echo "FAIL: $name: cached, though its constants hold a gensym"; bad=1 ;; esac
    printf '%s\n' "$second" | grep -qxF "$want" || { echo "FAIL: $name, second run: $second (wanted $want)"; bad=1; }
}

cat > "$dir/expand.scm" <<'SCM'
(define-syntax two
  (lambda (x)
    (let ((g (gensym "k")))
      #`(list '#,g '#,g))))
(define l (two))
(display (list (eq? (car l) (cadr l))
               (eq? (car l) (string->symbol (symbol->string (car l))))))
(newline)
SCM
check expand "(#t #f)"

cat > "$dir/runtime.scm" <<'SCM'
(define tag (gensym))
(define-syntax tagged? (lambda (x) #`(lambda (v) (eq? v '#,tag))))
(display ((tagged?) tag))
(newline)
SCM
check runtime "#t"

# --compile says why it cannot write the file (the gensym of expand.scm is
# made while expanding; runtime.scm's only when it runs, which -c does not)
out=$("$curry" -c "$dir/expand.scm" 2>&1)
case $out in *"made by gensym"*) ;; *) echo "FAIL: --compile gave: $out"; bad=1 ;; esac

[ $bad = 0 ] && echo "PASS: gensym constants are not cached, and both runs agree"
exit $bad
