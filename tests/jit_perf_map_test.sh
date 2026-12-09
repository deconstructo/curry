#!/bin/sh
# CURRY_JIT_PERF_MAP=1 writes /tmp/perf-<pid>.map for Linux perf: one
# "<start hex> <size hex> <name>" line per JIT-compiled function. The file is
# in a shared directory, so a symlink planted there must not be followed.
# Usage: jit_perf_map_test.sh <curry>
curry=$1
dir=$(mktemp -d) || exit 1
fail() { echo "FAIL: $*"; rm -rf "$dir"; exit 1; }

cat > "$dir/p.scm" <<'SCM'
(define (perf-map-probe n) (+ n 1))
(jit-compile! perf-map-probe)
(unless (jit-compiled? perf-map-probe) (error "not compiled"))
SCM

# $$ of the inner shell is curry's pid after exec.
run() {   # run <env value> <setup command>
    CURRY_JIT_PERF_MAP=$1 sh -c '
        map=/tmp/perf-$$.map
        echo "$map" > "$0/map"
        eval "$3"
        exec "$1" --clear-cache "$2"' "$dir" "$curry" "$dir/p.scm" "$2" \
        || fail "curry exited with $?"
    map=$(cat "$dir/map")
}

run 1 ':'
[ -f "$map" ] || fail "no map written"
grep -Eq '^[0-9a-f]+ [0-9a-f]+ scheme:perf-map-probe \(.*p\.scm:[0-9]+\) \[curry_bc_[0-9]+\]$' "$map" \
    || { cat "$map"; rm -f "$map"; fail "probe not listed"; }
awk '$2 == "0" { exit 1 }' "$map" || { rm -f "$map"; fail "a function has size 0"; }
rm -f "$map"

run 0 ':'
[ ! -e "$map" ] || { rm -f "$map"; fail "map written without being asked for"; }

echo keep > "$dir/victim"
run 1 "ln -s '$dir/victim' \"\$map\""
rm -f "$map"
[ "$(cat "$dir/victim")" = keep ] || fail "followed a symlink"

rm -rf "$dir"
echo "perf map test passed"
