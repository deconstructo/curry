#!/usr/bin/env bash
# test_scc_hardening.sh -- a damaged or forged .scc file is refused, not run (#518).
#
# Usage: test_scc_hardening.sh <curry-binary>
#
# Compiles a small script to a .scc, then checks that:
#   - the good file runs;
#   - an immediate constant holding a forged heap pointer is refused;
#   - a vector length of 0xFFFFFFFF in a 100-byte file is refused without
#     allocating gigabytes (run under a 2 GB address-space limit);
#   - an OP_CONST whose constant index is out of range is refused;
#   - a top-level chunk with an upvalue and an unchecked opcode (OP_VECLEN)
#     are refused;
#   - a local slot above the stack, a pop of an empty stack and a handler
#     left pushed at return are refused;
#   - a captured local that is slid over without OP_CLOSE_UP is refused, and
#     the same function as compiled runs;
#   - every truncation of the file is refused or runs, and none crashes;
#   - a -c -o write that fails part-way leaves the file it would replace,
#     and no temporary file (#977); a successful one keeps that file's mode;
#     a symlink at the output path is neither written through nor replaced.
# "Refused" means a nonzero exit status below 128 (not killed by a signal).
#
# Popping below a live handler's saved stack is not refused by the loader: a
# catch makes the slots it exposes void instead (OP_PUSH_HANDLER in vm.c).
# That needs bytecode that cannot be made by changing bytes in place, and so
# is not tested here.

set -uo pipefail
CURRY="${1:?usage: test_scc_hardening.sh <curry>}"
command -v python3 >/dev/null 2>&1 || { echo "SKIP: python3 not found"; exit 0; }

# Stock macOS has no timeout(1); without one the run is not time-limited
# here, and the TIMEOUT property in tests/CMakeLists.txt is the backstop.
if command -v timeout >/dev/null 2>&1; then TMO=(timeout 60)
elif command -v gtimeout >/dev/null 2>&1; then TMO=(gtimeout 60)
else TMO=(); fi

dir="$(mktemp -d)"
trap 'rm -rf "$dir"' EXIT
cat > "$dir/a.scm" <<'SCM'
(define v '#(1 2 3))
(display 12345)
(display (vector-length v))
SCM
"$CURRY" -c "$dir/a.scm" -o "$dir/a.scc" || { echo "FAIL: could not compile"; exit 1; }
cat > "$dir/h.scm" <<'SCM'
(define (f) (with-exception-handler (lambda (e) 1) (lambda () 2)))
(f)
SCM
"$CURRY" -c "$dir/h.scm" -o "$dir/h.scc" || { echo "FAIL: could not compile"; exit 1; }

cat > "$dir/c.scm" <<'SCM'
(define (f) (let ((x 41)) (lambda () (+ x 1))))
(display ((f)))
SCM
"$CURRY" -c "$dir/c.scm" -o "$dir/c.scc" || { echo "FAIL: could not compile"; exit 1; }

pass=0; fail=0
ok()   { echo "PASS: $1"; pass=$((pass + 1)); }
bad()  { echo "FAIL: $1"; fail=$((fail + 1)); }

out="$("$CURRY" "$dir/a.scc" 2>&1)"
[ "$out" = "123453" ] && ok "the good file runs" || bad "the good file runs (got: $out)"

# Rewrite the file three ways and run each.
python3 -I - "$dir" "$(dirname "$0")/../src/opcode.h" <<'PY'
import re, struct, sys
d = sys.argv[1]
src = open(sys.argv[2]).read()
body = src[src.index("typedef enum {"):src.index("} OpCode;")]
body = re.sub(r"/\*.*?\*/", "", body, flags=re.S)
ops = re.findall(r"\b(OP_[A-Z0-9_]+)\s*,", body)
OP = {name: i for i, name in enumerate(ops)}
data = open(d + "/a.scc", "rb").read()

def code_start(buf):
    p = 8
    p += 1 + buf[p]
    p += 8 + 4                         # build ID, opcode count (format v17)
    p += 1                             # kind (format v21)
    p += 8 + 4
    p += 12
    nlen = struct.unpack_from("<I", buf, p)[0]
    p += 4 + nlen
    code_len = struct.unpack_from("<i", buf, p)[0]
    return p + 4, code_len, p - 4 - nlen - 12   # code, length, start of the chunk header

# 1. forged pointer: the fixnum 12345 as an immediate (tag 0 + 8 bytes)
fix = struct.pack("<Q", (12345 << 2) | 1)
i = data.find(b"\x00" + fix)
assert i >= 0, "fixnum constant not found"
open(d + "/imm.scc", "wb").write(data[:i + 1] + struct.pack("<Q", 0x414141414140) + data[i + 9:])

# 2. vector of length 3 (tag 11 + u32) claims 0xFFFFFFFF elements
i = data.find(b"\x0b" + struct.pack("<I", 3))
assert i >= 0, "vector constant not found"
open(d + "/vec.scc", "wb").write(data[:i + 1] + struct.pack("<I", 0xFFFFFFFF) + data[i + 5:])

# 3. the first instruction, OP_CONST, gets an index past the constants
p = 8                                  # magic and format version
p += 1 + data[p]                       # version string
p += 8 + 4                             # build ID, opcode count (format v17)
p += 1                                 # kind (format v21)
p += 8 + 4                             # source hash, chunk count
p += 12                                # arity, local_count, upval_count
nlen = struct.unpack_from("<I", data, p)[0]
p += 4 + nlen
code_len = struct.unpack_from("<i", data, p)[0]
p += 4
assert code_len > 2 and data[p] == 0, "first instruction is not OP_CONST"
open(d + "/idx.scc", "wb").write(data[:p + 1] + bytes([200]) + data[p + 2:])

# 4. the first chunk claims an upvalue (a top-level closure has none)
_, _, hdr = code_start(data)
open(d + "/upv.scc", "wb").write(data[:hdr + 8] + struct.pack("<i", 1) + data[hdr + 12:])

# 5. the last instruction becomes OP_VECLEN, which the VM runs unchecked
cs, cl, _ = code_start(data)
assert data[cs + cl - 1] == OP["OP_RETURN"], "last instruction is not OP_RETURN"
open(d + "/veclen.scc", "wb").write(data[:cs + cl - 1] + bytes([OP["OP_VECLEN"]]) + data[cs + cl:])

# 6. the first instruction reads a local slot above the stack, or pops the
#    empty stack (p is still the first instruction's offset)
open(d + "/slot.scc", "wb").write(data[:p] + bytes([OP["OP_LOAD_LOCAL"], 200]) + data[p + 2:])
open(d + "/under.scc", "wb").write(data[:p] + bytes([OP["OP_POP"], OP["OP_NOP"]]) + data[p + 2:])

# 7. a function that returns with its exception handler still pushed
h = open(d + "/h.scc", "rb").read()
seq = bytes([OP["OP_CALL"], 0, OP["OP_POP_HANDLER"]])
assert h.count(seq) == 1, "OP_CALL 0; OP_POP_HANDLER not found once"
open(d + "/handler.scc", "wb").write(h.replace(seq, seq[:2] + bytes([OP["OP_NOP"]])))

# 8. a function that slides over a captured local without closing its upvalue
c = open(d + "/c.scc", "rb").read()
seq = bytes([OP["OP_CLOSE_UP"], 0])
assert c.count(seq) == 1, "OP_CLOSE_UP 0 not found once"
open(d + "/noclose.scc", "wb").write(c.replace(seq, bytes([OP["OP_NOP"], OP["OP_NOP"]])))

# 9. every truncation
for n in range(0, len(data)):
    open("%s/trunc.%d.scc" % (d, n), "wb").write(data[:n])
print(len(data))
PY
size=$(wc -c < "$dir/a.scc")

refused() {   # refused <label> <file> : exit status 1..127
    local label="$1" file="$2" rc
    ( ulimit -v 2000000 2>/dev/null; ${TMO[@]+"${TMO[@]}"} "$CURRY" "$file" >/dev/null 2>&1 )
    rc=$?
    if [ "$rc" -ge 1 ] && [ "$rc" -lt 124 ]; then ok "$label"; else bad "$label (exit $rc)"; fi
}
refused "a forged heap pointer in an immediate is refused" "$dir/imm.scc"
refused "a vector claiming 4 billion elements is refused" "$dir/vec.scc"
refused "a constant index past the constants is refused" "$dir/idx.scc"
refused "a top-level chunk with an upvalue is refused" "$dir/upv.scc"
refused "an opcode the VM runs unchecked is refused" "$dir/veclen.scc"

# A .scc beside a source is not picked up, even with a matching source hash.
export HOME="$dir/home"
mkdir -p "$HOME"
echo '(display "from-source")' > "$dir/p.scm"
echo '(display "planted")'     > "$dir/q.scm"
"$CURRY" -c "$dir/p.scm" 2>/dev/null
"$CURRY" -c "$dir/q.scm" 2>/dev/null
python3 -I - "$dir" <<'PY'
import sys
d = sys.argv[1]
good = open(d + "/p.scc", "rb").read()
evil = open(d + "/q.scc", "rb").read()
h = 9 + good[8] + 13                 # magic, format, version string, build ID, opcode count, kind
open(d + "/p.scc", "wb").write(evil[:h] + good[h:h + 8] + evil[h + 8:])
PY
# Control: the planted file is a working program when it is named.
out="$("$CURRY" "$dir/p.scc" 2>&1)"
[ "$out" = "planted" ] && ok "the planted .scc runs when named" \
                       || bad "the planted .scc runs when named (got: $out)"
cache="$HOME/.cache/curry$(cd "$dir" && pwd -P)/p.scc"
for run in first second; do
    out="$("$CURRY" "$dir/p.scm" 2>&1)"
    [ "$out" = "from-source" ] && ok "$run run ignores a .scc beside the source" \
                               || bad "$run run ignores a .scc beside the source (got: $out)"
done
mode="$(ls -l "$cache" 2>/dev/null | cut -c1-10)"
[ "$mode" = "-rw-------" ] && ok "the cache is private to its owner" \
                           || bad "the cache is private to its owner (got: $mode)"
chmod 666 "$cache"
out="$("$CURRY" --timings "$dir/p.scm" 2>&1)"
case "$out" in
    *MISS*) ok "a cache that others can write is not loaded" ;;
    *) bad "a cache that others can write is not loaded (got: $out)" ;;
esac
# Format v17: a cache written by a binary built from other sources (another
# build ID) or with another opcode set is not loaded. Change one byte of
# each field in turn; the run before each change makes the cache good again.
for field in "build ID:0" "opcode count:8"; do
    label="${field%%:*}"; skip="${field##*:}"
    "$CURRY" "$dir/p.scm" >/dev/null 2>&1
    case "$("$CURRY" --timings "$dir/p.scm" 2>&1)" in   # control: it loads before the change
        *HIT*) ;;
        *) bad "the cache loads before its $label is changed"; continue ;;
    esac
    python3 -I - "$cache" "$skip" <<'PY'
import sys
p, skip = sys.argv[1], int(sys.argv[2])
b = bytearray(open(p, "rb").read())
b[9 + b[8] + skip] ^= 1          # after magic, format and version string
open(p, "wb").write(b)
PY
    out="$("$CURRY" --timings "$dir/p.scm" 2>&1)"
    case "$out" in
        *MISS*from-source*|*from-source*MISS*) ok "a cache with another $label is not loaded" ;;
        *) bad "a cache with another $label is not loaded (got: $out)" ;;
    esac
done
"$CURRY" --clear-cache "$dir/p.scm" >/dev/null 2>&1
[ -f "$dir/p.scc" ] && ok "--clear-cache leaves the .scc beside the source" \
                    || bad "--clear-cache leaves the .scc beside the source"
# These two also fail at run time without the check, so a nonzero status
# proves nothing: require the loader's own message.
rejected_by_loader() {   # rejected_by_loader <label> <file>
    local msg
    msg="$( ${TMO[@]+"${TMO[@]}"} "$CURRY" "$2" 2>&1 )"
    case "$msg" in
        *"cannot load bytecode file"*) ok "$1" ;;
        *) bad "$1 (got: $msg)" ;;
    esac
}
rejected_by_loader "a local slot above the stack is refused" "$dir/slot.scc"
rejected_by_loader "a pop of an empty stack is refused" "$dir/under.scc"
rejected_by_loader "a handler left pushed at return is refused" "$dir/handler.scc"
rejected_by_loader "a captured local slid over without OP_CLOSE_UP is refused" "$dir/noclose.scc"
out="$("$CURRY" "$dir/c.scc" 2>&1)"
[ "$out" = "42" ] && ok "the same function as compiled runs" || bad "the same function as compiled runs (got: $out)"

crashes=0
for ((n = 0; n < size; n++)); do
    ( ulimit -v 2000000 2>/dev/null; ${TMO[@]+"${TMO[@]}"} "$CURRY" "$dir/trunc.$n.scc" >/dev/null 2>&1 )
    rc=$?
    if [ "$rc" -ge 124 ]; then crashes=$((crashes + 1)); echo "  truncation at $n: exit $rc"; fi
done
[ "$crashes" -eq 0 ] && ok "no truncation of the file crashes or hangs" \
                     || bad "$crashes truncations crashed or hung"

# #977: the output is written beside its path and renamed over it when done.
python3 -c "import sys; open(sys.argv[1],'w').write(\"(define d '\" + '('*11000 + 'x' + ')'*11000 + \")\\n\")" "$dir/deep.scm"
mkdir -p "$dir/out"
printf 'precious' > "$dir/out/keep.scc"; chmod 640 "$dir/out/keep.scc"
"$CURRY" -c "$dir/deep.scm" -o "$dir/out/keep.scc" >/dev/null 2>&1
[ "$(cat "$dir/out/keep.scc")" = "precious" ] && ok "a failed -c -o write leaves the file it would replace" \
    || bad "a failed -c -o write leaves the file it would replace"
[ "$(ls "$dir/out")" = "keep.scc" ] && ok "a failed write leaves no temporary file" \
    || bad "a failed write leaves no temporary file (found: $(ls "$dir/out" | tr '\n' ' '))"
printf '(display 42)\n' > "$dir/ok.scm"
"$CURRY" -c "$dir/ok.scm" -o "$dir/out/keep.scc" >/dev/null 2>&1
out="$("$CURRY" "$dir/out/keep.scc" 2>&1)"
[ "$out" = "42" ] && ok "a successful write replaces the file" || bad "a successful write replaces the file (got: $out)"
mode="$(python3 -c "import os,sys; print(oct(os.stat(sys.argv[1]).st_mode & 0o777))" "$dir/out/keep.scc")"
[ "$mode" = "0o640" ] && ok "the replaced file keeps its mode" || bad "the replaced file keeps its mode (got $mode)"
printf 't' > "$dir/out/target"; ln -s "$dir/out/target" "$dir/out/link.scc"
"$CURRY" -c "$dir/ok.scm" -o "$dir/out/link.scc" >/dev/null 2>&1
[ -L "$dir/out/link.scc" ] && [ "$(cat "$dir/out/target")" = "t" ] && ok "a symlink at the output path is left alone" \
    || bad "a symlink at the output path is left alone"

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
