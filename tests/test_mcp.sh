#!/usr/bin/env bash
# MCP module tests — covers both transports.
#
# Usage: test_mcp.sh <curry-binary> <mods-dir>
#   curry-binary  path to the curry executable
#   mods-dir      directory containing mcp.so (CURRY_MODULE_PATH)
#
# Exits 0 on all-pass, 1 on any failure.

set -euo pipefail

CURRY="${1:?usage: test_mcp.sh <curry> <mods-dir>}"
MOD_PATH="${2:?usage: test_mcp.sh <curry> <mods-dir>}"
export CURRY_MODULE_PATH="$MOD_PATH"

pass=0
fail=0

check() {
    local label="$1" actual="$2" expected="$3"
    if [ "$actual" = "$expected" ]; then
        echo "PASS: $label"
        (( pass++ )) || true
    else
        echo "FAIL: $label"
        echo "  expected: $expected"
        echo "  got:      $actual"
        (( fail++ )) || true
    fi
}

check_contains() {
    local label="$1" haystack="$2" needle="$3"
    if grep -qF -- "$needle" <<<"$haystack"; then
        echo "PASS: $label"
        (( pass++ )) || true
    else
        echo "FAIL: $label (string not found)"
        echo "  looking for: $needle"
        echo "  in: $haystack"
        (( fail++ )) || true
    fi
}

check_not_contains() {
    local label="$1" haystack="$2" needle="$3"
    if grep -qF -- "$needle" <<<"$haystack"; then
        echo "FAIL: $label (string unexpectedly found)"
        echo "  not looking for: $needle"
        echo "  in: $haystack"
        (( fail++ )) || true
    else
        echo "PASS: $label"
        (( pass++ )) || true
    fi
}

# ---- waiting for the server ----
#
# The SSE part talks to a server running in the background. Waiting a fixed
# time for it (sleep 0.4, 0.3, 0.2) failed on a loaded machine: the server was
# not ready, a grep found nothing, and `set -e` ended the script with no FAIL
# line (#656). So wait for what the next step needs, and only as long as it
# takes, up to a limit that a slow machine will not reach.

WAIT_SECONDS=30

# wait_until CMD ARGS... : run CMD every 0.1 s until it succeeds; 1 on timeout.
wait_until() {
    local tries=$(( WAIT_SECONDS * 10 )) i=0
    while ! "$@"; do
        i=$(( i + 1 ))
        [ "$i" -ge "$tries" ] && return 1
        sleep 0.1
    done
    return 0
}

# stream_has FILE NEEDLE : the stream file contains the text.
stream_has() { grep -qF -- "$2" "$1" 2>/dev/null; }

# wait_stream FILE NEEDLE : wait for text to arrive in a stream file. A timeout
# is not an error here: the check that follows reports what is missing.
wait_stream() { wait_until stream_has "$1" "$2" || true; }

# ---- scratch files ----
#
# One directory, made with the X's last: BSD mktemp (macOS) only replaces
# trailing X's, so `mktemp /tmp/name_XXXXXX.scm` made a file with that literal
# name, and every later run failed with "File exists" if one was left behind.
TMP_DIR=$(mktemp -d "${TMPDIR:-/tmp}/mcp_test.XXXXXX")
SERVER_SCM="$TMP_DIR/server.scm"
SSE_SCM="$TMP_DIR/sse.scm"
SSE_LOG="$TMP_DIR/sse.log"
SSE_TMP="$TMP_DIR/stream1.txt"
SSE_TMP2="$TMP_DIR/stream2.txt"

SRV_PID="" CURL_PID="" CURL_PID2=""
cleanup_sse() {
    local pid
    for pid in $CURL_PID $CURL_PID2 $SRV_PID; do
        kill "$pid" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    done
}
trap 'cleanup_sse; rm -rf "$TMP_DIR"' EXIT

# ---- shared server script ----

cat > "$SERVER_SCM" << 'SCHEME'
(import (curry mcp))

(mcp-tool "add" "Add two integers"
  '((a . ((type . "integer") (description . "First operand")))
    (b . ((type . "integer") (description . "Second operand"))))
  (lambda (args)
    (let ((a (cdr (assq 'a args)))
          (b (cdr (assq 'b args))))
      (mcp-text (number->string (+ a b))))))

(mcp-tool "greet" "Return a greeting"
  '((name . ((type . "string")  (description . "Person to greet")))
    (lang . ((type . "string")  (description . "Language") (default . "en"))))
  (lambda (args)
    (let ((n (cdr (assq 'name args)))
          (lp (assq 'lang args)))
      (let ((l (if lp (cdr lp) "en")))
        (mcp-text (string-append "Hello, " n " [" l "]"))))))

(mcp-resource "info://version" "Server version" (lambda (uri) (mcp-text "0.1")))
SCHEME

# ---- helper: run a single JSON-RPC line through stdio and return response ----

stdio_rpc() {
    echo "$1" | CURRY_MODULE_PATH="$MOD_PATH" "$CURRY" - <<INNER 2>/dev/null
$(cat "$SERVER_SCM")
(mcp-serve)
INNER
}

# ================================================================
# 1. stdio transport
# ================================================================
echo ""
echo "=== stdio transport ==="

# initialize
INIT_OUT=$(printf '{"jsonrpc":"2.0","method":"initialize","id":1,"params":{"protocolVersion":"2024-11-05","capabilities":{}}}\n' \
    | CURRY_MODULE_PATH="$MOD_PATH" "$CURRY" <(cat "$SERVER_SCM"; echo '(mcp-serve)') 2>/dev/null)
check_contains "stdio: initialize has protocolVersion" "$INIT_OUT" '"protocolVersion"'
check_contains "stdio: initialize has serverInfo"     "$INIT_OUT" '"serverInfo"'

# tools/list
TOOLS_OUT=$(printf '{"jsonrpc":"2.0","method":"tools/list","id":2,"params":{}}\n' \
    | CURRY_MODULE_PATH="$MOD_PATH" "$CURRY" <(cat "$SERVER_SCM"; echo '(mcp-serve)') 2>/dev/null)
check_contains "stdio: tools/list contains add"    "$TOOLS_OUT" '"add"'
check_contains "stdio: tools/list contains greet"  "$TOOLS_OUT" '"greet"'
check_contains "stdio: tools/list required array"  "$TOOLS_OUT" '"required"'

# tools/call — add
ADD_OUT=$(printf '{"jsonrpc":"2.0","method":"tools/call","id":3,"params":{"name":"add","arguments":{"a":17,"b":25}}}\n' \
    | CURRY_MODULE_PATH="$MOD_PATH" "$CURRY" <(cat "$SERVER_SCM"; echo '(mcp-serve)') 2>/dev/null)
check_contains "stdio: add 17+25 = 42" "$ADD_OUT" '"42"'

# tools/call — greet with default lang
GREET_OUT=$(printf '{"jsonrpc":"2.0","method":"tools/call","id":4,"params":{"name":"greet","arguments":{"name":"World"}}}\n' \
    | CURRY_MODULE_PATH="$MOD_PATH" "$CURRY" <(cat "$SERVER_SCM"; echo '(mcp-serve)') 2>/dev/null)
check_contains "stdio: greet default lang" "$GREET_OUT" 'Hello, World [en]'

# tools/call — greet with explicit lang
GREET2_OUT=$(printf '{"jsonrpc":"2.0","method":"tools/call","id":5,"params":{"name":"greet","arguments":{"name":"Monde","lang":"fr"}}}\n' \
    | CURRY_MODULE_PATH="$MOD_PATH" "$CURRY" <(cat "$SERVER_SCM"; echo '(mcp-serve)') 2>/dev/null)
check_contains "stdio: greet explicit lang" "$GREET2_OUT" 'Hello, Monde [fr]'

# resources/list
RES_OUT=$(printf '{"jsonrpc":"2.0","method":"resources/list","id":6,"params":{}}\n' \
    | CURRY_MODULE_PATH="$MOD_PATH" "$CURRY" <(cat "$SERVER_SCM"; echo '(mcp-serve)') 2>/dev/null)
check_contains "stdio: resources/list has uri" "$RES_OUT" 'info://version'

# resources/read
RESREAD_OUT=$(printf '{"jsonrpc":"2.0","method":"resources/read","id":7,"params":{"uri":"info://version"}}\n' \
    | CURRY_MODULE_PATH="$MOD_PATH" "$CURRY" <(cat "$SERVER_SCM"; echo '(mcp-serve)') 2>/dev/null)
check_contains "stdio: resources/read value" "$RESREAD_OUT" '"0.1"'

# unknown method — should get error -32601
UNK_OUT=$(printf '{"jsonrpc":"2.0","method":"no/such/method","id":8,"params":{}}\n' \
    | CURRY_MODULE_PATH="$MOD_PATH" "$CURRY" <(cat "$SERVER_SCM"; echo '(mcp-serve)') 2>/dev/null)
check_contains "stdio: unknown method → -32601" "$UNK_OUT" '-32601'

# ================================================================
# 2. SSE transport
# ================================================================
echo ""
echo "=== SSE transport ==="

if ! command -v curl &>/dev/null; then
    echo "SKIP: curl not found — skipping SSE tests"
else
    # MCP_TEST_PORT lets copies of this test run side by side.
    SSE_PORT="${MCP_TEST_PORT:-19873}"

    # Start server in background. It prints "listening" to stderr once the
    # socket is bound, so that line is the signal that it is ready.
    cat "$SERVER_SCM" > "$SSE_SCM"
    echo "(mcp-serve-sse $SSE_PORT)" >> "$SSE_SCM"

    CURRY_MODULE_PATH="$MOD_PATH" "$CURRY" "$SSE_SCM" 2> "$SSE_LOG" &
    SRV_PID=$!
    wait_until stream_has "$SSE_LOG" "SSE server listening" || true
    if ! kill -0 "$SRV_PID" 2>/dev/null; then
        echo "FAIL: SSE: the server exited before it was listening"
        cat "$SSE_LOG"
        (( fail++ )) || true
    fi

    # Open SSE stream, capture endpoint event, keep curl running in background
    curl -s -N "http://localhost:$SSE_PORT/sse" > "$SSE_TMP" &
    CURL_PID=$!
    wait_stream "$SSE_TMP" "sessionId="

    ENDPOINT=$(grep "sessionId=" "$SSE_TMP" | head -1 | sed 's/data: //' | tr -d '\r\n' || true)
    SESSID=$(echo "$ENDPOINT" | sed 's|.*sessionId=||')

    check_contains "SSE: endpoint event received" "$ENDPOINT" "sessionId="

    # initialize
    curl -s -X POST "http://localhost:$SSE_PORT/message?sessionId=$SESSID" \
        -H "Content-Type: application/json" \
        -d '{"jsonrpc":"2.0","method":"initialize","id":1,"params":{"protocolVersion":"2024-11-05","capabilities":{}}}' \
        > /dev/null
    wait_stream "$SSE_TMP" '"id":1'
    SSE_SO_FAR=$(cat "$SSE_TMP")
    check_contains "SSE: initialize response in stream"   "$SSE_SO_FAR" '"protocolVersion"'
    check_contains "SSE: initialize id=1 matched"         "$SSE_SO_FAR" '"id":1'

    # tools/list
    curl -s -X POST "http://localhost:$SSE_PORT/message?sessionId=$SESSID" \
        -H "Content-Type: application/json" \
        -d '{"jsonrpc":"2.0","method":"tools/list","id":2,"params":{}}' \
        > /dev/null
    wait_stream "$SSE_TMP" '"id":2'
    SSE_SO_FAR=$(cat "$SSE_TMP")
    check_contains "SSE: tools/list has add"   "$SSE_SO_FAR" '"add"'
    check_contains "SSE: tools/list has greet" "$SSE_SO_FAR" '"greet"'

    # tools/call — add
    curl -s -X POST "http://localhost:$SSE_PORT/message?sessionId=$SESSID" \
        -H "Content-Type: application/json" \
        -d '{"jsonrpc":"2.0","method":"tools/call","id":3,"params":{"name":"add","arguments":{"a":100,"b":23}}}' \
        > /dev/null
    wait_stream "$SSE_TMP" '"id":3'
    SSE_SO_FAR=$(cat "$SSE_TMP")
    check_contains "SSE: add 100+23 = 123" "$SSE_SO_FAR" '"123"'

    # tools/call — greet
    curl -s -X POST "http://localhost:$SSE_PORT/message?sessionId=$SESSID" \
        -H "Content-Type: application/json" \
        -d '{"jsonrpc":"2.0","method":"tools/call","id":4,"params":{"name":"greet","arguments":{"name":"SSE","lang":"de"}}}' \
        > /dev/null
    wait_stream "$SSE_TMP" '"id":4'
    SSE_SO_FAR=$(cat "$SSE_TMP")
    check_contains "SSE: greet result" "$SSE_SO_FAR" 'Hello, SSE [de]'

    # Two independent sessions get independent streams
    curl -s -N "http://localhost:$SSE_PORT/sse" > "$SSE_TMP2" &
    CURL_PID2=$!
    wait_stream "$SSE_TMP2" "sessionId="
    SESSID2=$(grep "sessionId=" "$SSE_TMP2" | head -1 | sed 's|.*sessionId=||' | tr -d '\r\n' || true)

    check "SSE: two sessions have distinct IDs" "$([ "$SESSID" != "$SESSID2" ] && echo yes || echo no)" "yes"

    # Send to session 1; only session 1 stream should get the response.
    curl -s -X POST "http://localhost:$SSE_PORT/message?sessionId=$SESSID" \
        -H "Content-Type: application/json" \
        -d '{"jsonrpc":"2.0","method":"tools/call","id":5,"params":{"name":"add","arguments":{"a":1,"b":1}}}' \
        > /dev/null
    # The answer reaching session 1 shows the server has handled the request;
    # only then is "session 2 got nothing" a meaningful thing to check.
    wait_stream "$SSE_TMP" '"id":5'
    # Session 2 has had nothing but its endpoint event: one "data:" line. (The
    # server also sends ": keepalive" comments every 15 s, so the size of the
    # stream is not a test; on a loaded machine one can arrive in between.)
    DATA_LINES=$(grep -c '^data:' "$SSE_TMP2" || true)
    check "SSE: response to session 1 not echoed to session 2" "$DATA_LINES" "1"

    # CORS preflight
    CORS_STATUS=$(curl -s -o /dev/null -w "%{http_code}" -X OPTIONS \
        -H "Origin: http://localhost" \
        "http://localhost:$SSE_PORT/sse")
    check "SSE: OPTIONS → 204" "$CORS_STATUS" "204"

    # 404 for unknown path
    STATUS_404=$(curl -s -o /dev/null -w "%{http_code}" "http://localhost:$SSE_PORT/nope")
    check "SSE: unknown path → 404" "$STATUS_404" "404"

    cleanup_sse
fi

# ================================================================
# JSON parser limits (#788)
#
# The parser kept array elements in a 1024-element array on the C stack (8 KB
# per nesting level), cut an array at 1024 elements and read the rest as
# something else, dropped the digits of a number past 63 and read them as the
# next value, and stepped past the end of the input on a trailing backslash.
# ================================================================
echo ""
echo "=== JSON parser limits ==="

LIMITS_SCM="$TMP_DIR/limits.scm"
cat > "$LIMITS_SCM" << 'SCHEME'
(import (curry mcp))
(mcp-tool "len" "Length of a string argument"
  '((s . ((type . "string") (description . "the string"))))
  (lambda (args)
    (let ((s (assq 's args)))
      (mcp-text (string-append "chars=" (number->string (if s (string-length (cdr s)) -1)))))))
(mcp-tool "info" "Describe the arguments"
  '((xs . ((type . "array") (description . "a list")))
    (n  . ((type . "integer") (description . "a number")))
    (c  . ((type . "integer") (description . "after the number"))))
  (lambda (args)
    (let ((xs (assq 'xs args)) (c (assq 'c args)))
      (mcp-text (string-append "len=" (number->string (if xs (length (cdr xs)) -1))
                               " c=" (if c (number->string (cdr c)) "missing"))))))
SCHEME

limits_rpc() {
    printf '%s\n' "$1" | CURRY_MODULE_PATH="$MOD_PATH" "$CURRY" <(cat "$LIMITS_SCM"; echo '(mcp-serve)') 2>/dev/null || true
}

ELEMS=$(python3 -I -c "print(','.join(['1']*3000))")
OUT=$(limits_rpc '{"jsonrpc":"2.0","method":"tools/call","id":1,"params":{"name":"info","arguments":{"xs":['"$ELEMS"'],"c":7}}}')
check_contains "an array of 3000 elements is read whole (was cut at 1024)" "$OUT" 'len=3000 c=7'

DIGITS=$(python3 -I -c "print('9'*100)")
OUT=$(limits_rpc '{"jsonrpc":"2.0","method":"tools/call","id":2,"params":{"name":"info","arguments":{"n":'"$DIGITS"',"c":7}}}')
check_contains "a 100-digit number does not turn into a second value" "$OUT" 'c=7'

DEEP=$(python3 -I -c "print('['*400)")
DEEP_IN=$(printf '%s\n%s\n' '{"jsonrpc":"2.0","method":"tools/call","id":3,"params":{"name":"info","arguments":{"xs":'"$DEEP"'}}}' '{"jsonrpc":"2.0","method":"tools/list","id":4,"params":{}}')
OUT=$(printf '%s' "$DEEP_IN" | CURRY_MODULE_PATH="$MOD_PATH" "$CURRY" <(cat "$LIMITS_SCM"; echo '(mcp-serve)') 2>/dev/null || true)
check_contains "400 unclosed levels of nesting: the server still answers the next request" "$OUT" '"info"'

OUT=$(limits_rpc '{"jsonrpc":"2.0","method":"tools/call","id":7,"params":{"name":"len","arguments":{"s":"\u0041\u00e9\ud83d\ude00"}}}')
check_contains "\\u escapes and a surrogate pair are decoded (3 characters) (#806)" "$OUT" 'chars=3'

OUT=$(printf '%s\n%s\n' '{"jsonrpc":"2.0","method":"tools/call","id":8,"params":{"name":"len","arguments":{"s":"\ud83d"}}}' '{"jsonrpc":"2.0","method":"tools/list","id":9,"params":{}}' \
    | CURRY_MODULE_PATH="$MOD_PATH" "$CURRY" <(cat "$LIMITS_SCM"; echo '(mcp-serve)') 2>/dev/null || true)
check_not_contains "a lone surrogate: the request is skipped" "$OUT" 'chars='
check_contains "a lone surrogate: the next request is answered" "$OUT" '"len"'

OUT=$(printf '%s\n%s\n' '{"jsonrpc":"2.0","method":"tools/call","id":12,"params":{"name":"len\u0000x","arguments":{"s":"x"}}}' '{"jsonrpc":"2.0","method":"tools/list","id":13,"params":{}}' \
    | CURRY_MODULE_PATH="$MOD_PATH" "$CURRY" <(cat "$LIMITS_SCM"; echo '(mcp-serve)') 2>/dev/null || true)
check_not_contains "a NUL in a tool name: the request is skipped, not matched to \"len\"" "$OUT" 'chars='
check_contains "a NUL in a tool name: the next request is answered" "$OUT" '"len"'

OUT=$(printf '%s\n%s\n' '{"jsonrpc":"2.0","method":"tools/call","id":10,"params":{"name":"len","arguments":{"s":"x",}}}' '{"jsonrpc":"2.0","method":"tools/list","id":11,"params":{}}' \
    | CURRY_MODULE_PATH="$MOD_PATH" "$CURRY" <(cat "$LIMITS_SCM"; echo '(mcp-serve)') 2>/dev/null || true)
check_not_contains "a trailing comma: the request is skipped" "$OUT" 'chars='

OUT=$(printf '%s\n%s\n' '{"jsonrpc":"2.0","method":"tools/call","id":5,"params":{"name":"info","arguments":{"xs":"\' '{"jsonrpc":"2.0","method":"tools/list","id":6,"params":{}}' \
    | CURRY_MODULE_PATH="$MOD_PATH" "$CURRY" <(cat "$LIMITS_SCM"; echo '(mcp-serve)') 2>/dev/null || true)
check_contains "a request ending in a backslash does not stop the server" "$OUT" '"info"'

# "arguments" as an array of arrays: [[1,2]] gives a pair whose key is a number.
# curry_symbol(1) read the wrong memory; with the checked accessors (#762) it
# raised outside any handler. Such an entry is now skipped, and the server
# answers the next request.
OUT=$(printf '%s\n%s\n' '{"jsonrpc":"2.0","method":"tools/call","id":12,"params":{"name":"len","arguments":[[1,2]]}}' '{"jsonrpc":"2.0","method":"tools/list","id":13,"params":{}}' \
    | CURRY_MODULE_PATH="$MOD_PATH" "$CURRY" <(cat "$LIMITS_SCM"; echo '(mcp-serve)') 2>/dev/null || true)
check_contains "arguments as an array of arrays: the server answers the next request" "$OUT" '"id":13'

# ================================================================
# Summary
# ================================================================
echo ""
echo "Results: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
