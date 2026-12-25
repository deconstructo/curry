#!/usr/bin/env python3
"""Check that only src/gc.h and the backend files talk to the garbage collector.

Phase 1 of the 2.0 core rebuild (docs/thoughts/core-rebuild-2026-12-25.md)
replaces Boehm GC with curry's own collector behind src/gc.h. That works
only if no other file calls Boehm directly, so this check fails on any
Boehm function, macro or header named in code outside the allowed files.
Comments and string literals are ignored.

    tools/check-gc-boundary.py [ROOT]     exit 0 if clean, 1 with a list if not
"""
import os
import re
import sys

ALLOWED = {
    # The Boehm backend. gc.c, gc.h and gc_backend.h are not listed: they
    # must work with any backend.
    "src/gc_boehm.c",
    "src/gc_boehm.h",
    # LLVM's GC strategy registry, not Boehm; deleted in phase 3.
    "src/llvm/gc_strategy.cpp",
    "src/llvm/gc_strategy.h",
}
DIRS = ("src", "modules", "include", "tests")
EXTS = (".c", ".h", ".cpp", ".hpp", ".cc", ".m", ".mm")

# Boehm's functions are GC_ followed by a lower-case letter; its macros are
# listed by name. curry's own GC_ macros (GC_WB, GC_STW_RING_N, ...) are
# upper case and not in the list.
BOEHM = re.compile(
    r"\bGC_[a-z]\w*"
    r"|\bGC_(?:MALLOC\w*|FREE|REALLOC|NEW|HIDE_POINTER|REVEAL_POINTER|INIT"
    r"|ADD_ROOT\w*|THREADS|SUCCESS|DUPLICATE|UNIMPLEMENTED|NO_THREADS)\b"
    r"|#\s*include\s*[<\"]gc/"
)

CODE = re.compile(
    r"//[^\n]*"                      # line comment
    r"|/\*.*?\*/"                    # block comment
    r"|\"(?:\\.|[^\"\\\n])*\""       # string literal
    r"|'(?:\\.|[^'\\\n])*'",         # character literal
    re.S,
)


def blank(m):
    # Keep line breaks so line numbers stay right.
    return re.sub(r"[^\n]", " ", m.group(0))


def strip(text):
    # Protect #include lines first: their "..." is a file name, not a string.
    includes = {}

    def keep_include(m):
        key = "\0INC%d\0" % len(includes)
        includes[key] = m.group(0)
        return key

    text = re.sub(r"#\s*include\s*[<\"][^>\"\n]*[>\"]", keep_include, text)
    text = CODE.sub(blank, text)
    for key, val in includes.items():
        text = text.replace(key, val)
    return text


def main():
    root = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else
                           os.path.join(os.path.dirname(__file__), ".."))
    bad = []
    for d in DIRS:
        for dirpath, _, files in os.walk(os.path.join(root, d)):
            for name in sorted(files):
                if not name.endswith(EXTS):
                    continue
                path = os.path.join(dirpath, name)
                rel = os.path.relpath(path, root).replace(os.sep, "/")
                if rel in ALLOWED:
                    continue
                with open(path, encoding="utf-8", errors="replace") as f:
                    text = strip(f.read())
                for i, line in enumerate(text.split("\n"), 1):
                    for m in BOEHM.finditer(line):
                        bad.append("%s:%d: %s" % (rel, i, m.group(0)))
    if bad:
        print("Boehm GC used outside the Boehm backend (src/gc_boehm.[ch]); use the gc_* "
              "functions of src/gc.h instead:")
        for b in bad:
            print("  " + b)
        return 1
    print("gc boundary: clean")
    return 0


if __name__ == "__main__":
    sys.exit(main())
