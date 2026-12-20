#!/bin/sh
# C module handles (#165, #828): a handle is (tag . 8 bytes holding a pointer), which a
# program can build by hand. The core keeps a table of the pointers the modules made
# handles of (curry_handle_make); an operation accepts one only if it is in the table
# under the tag. This runs, for every module given, a forged handle (it used to reach
# the C library with an arbitrary pointer: a crash, or worse) and, where the module can
# be used without a server, a handle used after its close.
#
# Usage: module_handles_test.sh <curry> <module>...
curry=$1; shift
dir=$(mktemp -d) || exit 1
bad=0

# run MODULE "FORM": the output must say "not a live"
expect_refused() {
    mod=$1; form=$2
    printf '(import (scheme base) (scheme write) (curry %s))\n(display (guard (e (#t (error-object-message e))) %s (quote no-error)))\n' "$mod" "$form" > "$dir/t.scm"
    got=$("$curry" --clear-cache "$dir/t.scm" 2>&1)
    case $got in
        *"not a live"*) ;;
        *) echo "FAIL: $mod: $form gave: $got"; bad=1 ;;
    esac
}
# the form must print exactly WANT
expect_value() {
    mod=$1; form=$2; want=$3
    printf '(import (scheme base) (scheme write) (curry %s))\n(write %s)\n' "$mod" "$form" > "$dir/t.scm"
    got=$("$curry" --clear-cache "$dir/t.scm" 2>&1)
    [ "$got" = "$want" ] || { echo "FAIL: $mod: $form gave: $got (wanted $want)"; bad=1; }
}
forged() { printf "(cons (quote %s) (bytevector 1 2 3 4 5 6 7 8))" "$1"; }
wrongkind() { printf "(cons (quote %s) (bytevector 0 0 0 0 0 0 0 0))" "$1"; }   # a NULL pointer

for m in "$@"; do
    case $m in
    regex)
        expect_refused regex "(regex-free $(forged regex))"
        expect_refused regex "(regex-match $(wrongkind regex) \"a\")"
        expect_value regex "(regex? $(forged regex))" "#f"
        expect_refused regex "(let ((r (regex-compile \"a\"))) (regex-free r) (regex-free r))"
        expect_refused regex "(let ((r (regex-compile \"a\"))) (regex-free r) (regex-match r \"a\"))"
        expect_value regex "(let ((r (regex-compile \"a\"))) (list (regex? r) (begin (regex-free r) (regex? r))))" "(#t #f)"
        ;;
    redis)    expect_refused redis "(redis-close! $(forged redis-conn))"; expect_refused redis "(redis-get $(wrongkind redis-conn) \"k\")" ;;
    git)      expect_refused git "(git-close! $(forged git-repo))"; expect_refused git "(git-status $(wrongkind git-repo))" ;;
    sqlite)
        expect_refused sqlite "(sqlite-close $(forged sqlite-db))"
        expect_refused sqlite "(sqlite-step $(forged sqlite-stmt))"
        expect_refused sqlite "(sqlite-exec $(forged sqlite-stmt) \"select 1\")"   # right shape, wrong kind
        expect_refused sqlite "(let* ((d (sqlite-open-memory)) (s (sqlite-prepare d \"select 1\"))) (sqlite-close s))"   # a live statement is not a database
        expect_refused sqlite "(let ((d (sqlite-open-memory))) (sqlite-close d) (sqlite-close d))"
        expect_refused sqlite "(let ((d (sqlite-open-memory))) (sqlite-close d) (sqlite-exec d \"select 1\"))"
        expect_value sqlite "(let ((d (sqlite-open-memory))) (let ((r (sqlite-exec d \"select 1 as x\"))) (sqlite-close d) r))" "(((x . 1)))"
        ;;
    graphql)  expect_refused graphql "(graphql-query $(forged graphql-client) \"{x}\")" ;;
    mqtt)     expect_refused mqtt "(mqtt-disconnect $(forged mqtt-conn))"; expect_refused mqtt "(mqtt-publish $(wrongkind mqtt-conn) \"t\" \"p\")" ;;
    neo4j)
        expect_refused neo4j "(neo4j-disconnect $(forged neo4j-conn))"
        expect_refused neo4j "(neo4j-commit $(forged neo4j-tx))"
        ;;
    storage)  expect_refused storage "(swift-get $(forged storage-client) \"c\" \"o\")" ;;
    posix)
        expect_refused posix "(close-directory $(forged directory-stream))"
        expect_refused posix "(read-directory $(wrongkind directory-stream))"
        expect_refused posix "(let ((d (open-directory \".\"))) (close-directory d) (close-directory d))"
        expect_refused posix "(let ((d (open-directory \".\"))) (close-directory d) (read-directory d))"
        ;;
    *) echo "unknown module $m"; bad=1 ;;
    esac
done

rm -rf "$dir"
[ $bad = 0 ] && echo "module handles test passed"
exit $bad
