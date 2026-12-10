#!/bin/sh
# #601: Boehm does not scan thread-local storage. A thread-local variable that
# holds a Scheme value (val_t) must say why the value stays reachable, with a
# "gc-ok:" comment on its line or the line above. See "Stress mode" in
# docs/reference/gc.md. Usage: check_tls_values.sh <source dir>
src="${1:?usage: check_tls_values.sh <source dir>}"
bad=$(awk '
    FNR == 1 { prev = "" }
    $0 !~ /^[ \t]*extern/ && /(CURRY_THREAD_LOCAL|_Thread_local)[^;(]*[ \t]val_t[ \t]/ {
        if ($0 !~ /gc-ok:/ && prev !~ /gc-ok:/) print FILENAME ":" FNR ": " $0
    }
    { prev = $0 }
' "$src"/*.c "$src"/*.h)
if [ -n "$bad" ]; then
    echo "thread-local val_t without a gc-ok: comment (see docs/reference/gc.md):"
    echo "$bad"
    exit 1
fi
