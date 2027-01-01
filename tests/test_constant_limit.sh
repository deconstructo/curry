#!/usr/bin/env bash
# test_constant_limit.sh -- a chunk with more than 256 constants (#747).
#
# Usage: test_constant_limit.sh <curry-binary>
#
# Past index 255 the compiler emits the wide forms of the constant-index
# instructions (opcode.h). The script generates a file that needs every one of
# them and runs it three times: compiled fresh, from its .scc cache, and with
# every closure translated by the JIT, since the VM, the cache verifier and the
# translator each decode the bytecode themselves.

set -uo pipefail
CURRY="${1:?usage: test_constant_limit.sh <curry>}"
dir="$(mktemp -d)"
trap 'rm -rf "$dir"' EXIT
export HOME="$dir/home"
mkdir -p "$HOME"
f="$dir/big.scm"

# n words, each made from the pattern by replacing @ with 1..n
seq_of() { local i; for ((i = 1; i <= $1; i++)); do printf '%s ' "${2//@/$i}"; done; }
# the same 300 words as a list, in two calls: a call takes at most 255 arguments
list_of() {
    local i
    printf '(append (list '
    for ((i = 1; i <= 300; i++)); do
        printf '%s ' "${1//@/$i}"
        if ((i == 150)); then printf ') (list '; fi
    done
    printf '))'
}

{
    echo '(import (scheme base) (scheme write) (scheme case-lambda))'
    # 300 top-level definitions: DEF_GLOBAL_W
    seq_of 300 '(define g@ @)'; echo
    echo "(define (check name got want)"
    echo "  (if (not (equal? got want)) (begin (write (list 'FAIL name got want)) (newline))))"
    # In one procedure, 300 literals first, so that every later constant of the
    # same chunk has a wide index.
    echo "(define (wide x)"
    echo "  (define strings $(list_of '"s@"'))"
    echo "  (define (loop i acc) (if (= i 0) acc (loop (- i 1) (+ acc x))))"
    echo "  (check 'literal (list-ref strings 299) \"s300\")"
    echo "  (check 'load (+ g1 g300) 301)"                  # LOAD_GLOBAL_W, no open-coding
    echo "  (set! g2 (* g2 10))"                            # STORE_GLOBAL_W
    echo "  (check 'store g2 20)"
    echo "  (set! g2 2)"
    echo "  (check 'closure ((lambda (y) (+ x y)) 1) (+ x 1))"     # CLOSURE_W
    echo "  (check 'named-let (let lp ((i 3) (a 0)) (if (= i 0) a (lp (- i 1) (+ a x)))) (* 3 x))"
    echo "  (check 'inner (loop 4 0) (* 4 x))"
    echo "  (check 'open-coded (car (cons x '())) x)"
    echo "  (check 'case-lambda ((case-lambda ((a) a) ((a b) b)) 1 2) 2)"
    echo "  (list-ref strings x))"
    # what the JIT does not translate, apart so that it does translate "wide"
    echo "(define (untranslated)"
    echo "  (define strings $(list_of '"u@"'))"
    echo "  (check 'defined (list (defined? g3) (defined? not-there)) '(#t #f))"
    echo "  (guard (e (#t (check 'guard e 'boom))) (raise 'boom)))"
    # tail calls of a global through a wide index
    echo "(define (tail) $(list_of "'t@") (check 'tail-arg 1 1) (vector-length (vector 1 2)))"
    # a case and a cond with 300 clauses
    echo "(define (pick k) (case k $(seq_of 300 '((@) "c@")') (else \"none\")))"
    echo "(define (pick2 k) (cond $(seq_of 300 '((= k @) "d@")') (else \"none\")))"
    # A call means the same past index 255: the callee is looked up after the
    # arguments are evaluated, also for an open-coded primitive redefined there.
    echo "(define (old x) (list 'old x))"
    echo "(define (order)"
    echo "  (define strings $(list_of '"o@"'))"
    echo "  (define (new x) (list 'new x))"
    echo "  (set! old-or-new old)"
    echo "  (check 'order (old-or-new (begin (set! old-or-new new) 1)) '(new 1))"
    echo "  (check 'redefined (mycar (begin (set! mycar cdr) (list 1 2))) '(2)))"
    echo "(define old-or-new #f)"
    echo "(define mycar car)"
    # DEF_GLOBAL_W and STORE_GLOBAL_W against a library's own environment
    echo "(define-library (wide lib) (export lib-last) (import (scheme base))"
    echo "  (begin $(seq_of 300 '(define l@ @)') (set! l300 (+ l300 1)) (define (lib-last) l300)))"
    echo "(import (wide lib))"
    # MODULE_FORM_W: an import inside a body that already has 300 constants
    echo "(define (late) $(list_of '"m@"') (import (scheme char)) (char-upcase #\\a))"
    echo "(define (run)"
    echo "  (check 'wide (wide 5) \"s6\")"
    echo "  (untranslated)"
    echo "  (check 'tail (tail) 2)"
    echo "  (check 'case (list (pick 1) (pick 300) (pick 301)) '(\"c1\" \"c300\" \"none\"))"
    echo "  (check 'cond (list (pick2 1) (pick2 300) (pick2 301)) '(\"d1\" \"d300\" \"none\"))"
    echo "  (check 'module (late) #\\A)"
    echo "  (check 'library (lib-last) 301))"
    # often enough to reach the JIT's threshold without CURRY_JIT=force, too
    echo "(do ((i 0 (+ i 1))) ((= i 200)) (run))"
    echo "(order)"
    echo '(display "done") (newline)'
} > "$f"

fail=0
expect() {   # label, output
    if [ "$2" = "done" ]; then echo "PASS: $1"; else echo "FAIL: $1: $(printf '%s' "$2" | head -c 600)"; fail=1; fi
}
expect "compiled" "$("$CURRY" --clear-cache "$f" 2>&1)"
[ -f "$HOME/.cache/curry$(cd "$dir" && pwd -P)/big.scc" ] || { echo "FAIL: no cache was written"; exit 1; }
expect "from the cache" "$("$CURRY" "$f" 2>&1)"
expect "JIT forced" "$(CURRY_JIT=force "$CURRY" "$f" 2>&1)"
# with an LLVM build, the translator must have taken the procedure, not refused it
log="$(CURRY_JIT=force CURRY_JIT_LOG=2 "$CURRY" "$f" 2>&1)"
if printf '%s' "$log" | grep -q 'chunks compiled' && printf '%s' "$log" | grep -q 'refused wide:'; then
    echo "FAIL: the JIT refused the procedure: $(printf '%s' "$log" | grep 'refused wide:')"; fail=1
fi
expect "JIT off" "$(CURRY_JIT=off "$CURRY" "$f" 2>&1)"
exit $fail
