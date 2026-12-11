#!/bin/sh
# A dead actor's report must say why it died (#604). It used to print only
# "Actor N died: #<error>", so a CI log of a hung test never named the cause.
# Checks an error object (message and code) and a plain raised value.
# Usage: actor_death_message_test.sh <curry>
curry=$1
dir=$(mktemp -d) || exit 1
cat > "$dir/p.scm" <<'SCM'
(import (scheme base) (scheme write))
(define a (spawn (lambda () (error "boom-from-actor" 1 2))))
(define b (spawn (lambda () (raise 'plain-symbol-reason))))
;; Wait (bounded) until both actors have died and printed their report.
(let loop ((i 0))
  (if (and (< i 50000000) (or (actor-alive? a) (actor-alive? b)))
      (loop (+ i 1))))
SCM
got=$("$curry" --clear-cache "$dir/p.scm" 2>&1)
rm -rf "$dir"
bad=0
for want in "boom-from-actor" "plain-symbol-reason"; do
    case $got in
        *"died: "*"$want"*) ;;
        *) echo "FAIL: no 'died' line naming $want"; bad=1 ;;
    esac
done
case $got in
    *"#<error>"*) echo "FAIL: report still prints #<error>"; bad=1 ;;
esac
[ $bad = 0 ] && echo "actor death message test passed" || echo "$got"
exit $bad
