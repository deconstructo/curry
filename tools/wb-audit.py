#!/usr/bin/env python3
"""tools/wb-audit.py -- check the write-barrier rule (src/gc.h, "Write barrier").

Lists every C/C++ store of a val_t through a pointer, using libclang on the
compile commands of a build, and sorts each one:

  H  into a heap object (a struct whose first field is `Hdr hdr`, or an array
     field of one). Must use GC_WB / gc_wb_slot, unless it fills in an object
     allocated in the same function with nothing that can allocate in between.
  C  into another struct reached through a pointer (compiler, VM, IR state).
  P  through a bare val_t * (the VM stack, an out-parameter, a scratch array).

Exit status 1 if any H store breaks the rule. C and P are summarised only:
whether they need the barrier depends on whether their memory is scratch
(gc_alloc_scratch), which this tool does not trace yet.

Needs a build configured with -DCMAKE_EXPORT_COMPILE_COMMANDS=ON, and
libclang with its Python bindings (Homebrew's llvm has both). The library is
found through LIBCLANG (the .dylib/.so), else `llvm-config --libdir`.

Usage: tools/wb-audit.py BUILD_DIR [--json FILE] [--all]
"""
import argparse, glob, json, os, shlex, subprocess, sys


def find_llvm():
    lib = os.environ.get('LIBCLANG')
    for cfg in ('llvm-config', '/opt/homebrew/opt/llvm/bin/llvm-config', '/usr/local/opt/llvm/bin/llvm-config'):
        try:
            libdir = subprocess.run([cfg, '--libdir'], capture_output=True, text=True, check=True).stdout.strip()
            bindir = subprocess.run([cfg, '--bindir'], capture_output=True, text=True, check=True).stdout.strip()
            break
        except (OSError, subprocess.CalledProcessError):
            libdir = bindir = None
    if not lib and libdir:
        for name in ('libclang.dylib', 'libclang.so'):
            if os.path.exists(os.path.join(libdir, name)):
                lib = os.path.join(libdir, name)
    if not lib:
        sys.exit('wb-audit: libclang not found; set LIBCLANG')
    libdir = os.path.dirname(lib)
    v = '%d.%d' % sys.version_info[:2]
    sys.path.insert(0, os.path.join(libdir, 'python' + v, 'site-packages'))
    resdir = None
    clang = os.path.join(bindir or os.path.join(libdir, '..', 'bin'), 'clang')
    try:
        resdir = subprocess.run([clang, '-print-resource-dir'], capture_output=True, text=True, check=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        pass
    return lib, resdir


ap = argparse.ArgumentParser(description='Check the write-barrier rule.')
ap.add_argument('build')
ap.add_argument('--json', help='write every store found, with its class, to this file')
ap.add_argument('--all', action='store_true', help='also list the C and P stores')
opt = ap.parse_args()

LIB, RESDIR = find_llvm()
try:
    import clang.cindex as ci
except ImportError:
    sys.exit('wb-audit: the clang Python bindings for this Python (%d.%d) were not found next to %s'
             % (sys.version_info[0], sys.version_info[1], LIB))
ci.Config.set_library_file(LIB)
K = ci.CursorKind

build = os.path.abspath(opt.build)
root = os.path.dirname(os.path.abspath(os.path.dirname(__file__)))
cc = json.load(open(os.path.join(build, 'compile_commands.json')))
SDK = None
if sys.platform == 'darwin':
    try:
        SDK = subprocess.run(['xcrun', '--show-sdk-path'], capture_output=True, text=True, check=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        pass

ALLOC_FUNCS = {'gc_alloc', 'gc_alloc_atomic', 'gc_alloc_scratch', 'gc_realloc'}
# Structs without a header that are object memory (src/gc.h, "Write barrier"):
# long-lived, or reachable from an object. Stores into them, and into their
# array fields, follow the object rule.
OBJECT_STRUCTS = {'EnvFrame', 'Actor', 'Mailbox', 'WindFrame', 'SavedBindings', 'FullCont',
                  'VmHandlerInfo', 'SyntaxRulesData', 'PartialFn', 'DCapture', 'SxRule',
                  'ModuleEntry', 'CurryVM', 'WorkItem', 'WorkPool', 'WSDeque',
                  'GlobCacheEntry', 'LocalDebugEntry'}
# The barrier itself and the allocator are allowed to store.
SKIP_FILES = ('src/gc.h', 'src/gc.c')


def in_repo(f):
    return f and f.startswith(root + '/') and '/build/' not in f


def strip(c):
    """Skip parens and implicit casts."""
    while c.kind in (K.PAREN_EXPR, K.UNEXPOSED_EXPR):
        ch = list(c.get_children())
        if len(ch) != 1:
            break
        c = ch[0]
    return c


def text(c):
    toks = [t.spelling for t in c.get_tokens()]
    return ' '.join(toks)


def is_val_t(t):
    return t.spelling in ('val_t', 'const val_t', 'volatile val_t', '_Atomic(val_t)')


def struct_has_hdr(t):
    """t: a record type. True if its first field is `Hdr hdr` (a heap object)."""
    t = t.get_canonical()
    decl = t.get_declaration()
    for f in decl.get_children():
        if f.kind == K.FIELD_DECL:
            return f.type.get_canonical().spelling in ('Hdr', 'struct Hdr')
    return False


def describe_lhs(lhs):
    """Walk the l-value to its root. Return (deref_kind, base_expr, base_type, root_cursor).
    deref_kind: 'arrow' (p->f), 'star' (*p), 'index' (p[i] with p a pointer), or None.
    The base is the expression that is dereferenced last (closest to the store)."""
    c = strip(lhs)
    first = None  # the innermost-to-store dereference
    while True:
        if c.kind == K.MEMBER_REF_EXPR:
            ch = list(c.get_children())
            if not ch:
                return first, None
            base = ch[0]
            # arrow if the base has pointer type
            if strip(base).type.get_canonical().kind == ci.TypeKind.POINTER or base.type.get_canonical().kind == ci.TypeKind.POINTER:
                if first is None:
                    first = ('arrow', base)
            c = strip(base)
        elif c.kind == K.ARRAY_SUBSCRIPT_EXPR:
            ch = list(c.get_children())
            base = ch[0]
            sb = strip(base)
            # a real pointer (not a decayed array)
            if sb.type.get_canonical().kind == ci.TypeKind.POINTER:
                if first is None:
                    first = ('index', base)
            c = sb
        elif c.kind == K.UNARY_OPERATOR:
            ch = list(c.get_children())
            toks = [t.spelling for t in c.get_tokens()]
            if toks and toks[0] == '*':
                if first is None:
                    first = ('star', ch[0])
            c = strip(ch[0]) if ch else c
            if not ch:
                return first, None
        elif c.kind in (K.CSTYLE_CAST_EXPR,):
            ch = list(c.get_children())
            c = strip(ch[-1])
        else:
            return first, c


def type_names(*ts):
    names = set()
    for t in ts:
        if t is None:
            continue
        for x in (t, t.get_canonical()):
            for n in (x.spelling, x.get_declaration().spelling):
                n = n.replace('const ', '').replace('struct ', '').strip()
                if n:
                    names.add(n)
    return names


def raw_pointee(t):
    while t.kind in (ci.TypeKind.TYPEDEF, ci.TypeKind.ELABORATED) and t.get_canonical().kind == ci.TypeKind.POINTER:
        t = t.get_canonical()
    if t.kind == ci.TypeKind.POINTER:
        return t.get_pointee()
    return None


def pointee(t):
    t = t.get_canonical()
    if t.kind == ci.TypeKind.POINTER:
        return t.get_pointee().get_canonical()
    return t


results = []
seen = set()
parse_failed = []

LIBC_SAFE = {'memcpy', 'memmove', 'memset', 'strlen', 'strcmp', 'strncmp', 'memcmp', 'abort',
             '__builtin_expect', '__builtin_unreachable', '__assert_rtn', 'assert'}
_noalloc = {}


def callee_noalloc(call):
    """True if the called function cannot allocate: a libc function in LIBC_SAFE, or an
    inline function defined in a header whose body calls only such functions."""
    d = call.referenced
    name = call.spelling
    if name in LIBC_SAFE:
        return True
    if name in ALLOC_FUNCS or d is None:
        return False
    usr = d.get_usr()
    if usr in _noalloc:
        return _noalloc[usr]
    _noalloc[usr] = False  # recursion guard
    df = d.get_definition()
    ok = False
    if df is not None and df.location.file and df.location.file.name.endswith('.h'):
        ok = all(callee_noalloc(c) for c in df.walk_preorder() if c.kind == K.CALL_EXPR)
    _noalloc[usr] = ok
    return ok


def obj_root_var(e):
    """The local variable an object pointer comes from: p, as_pair(v), (Pair *)p, vptr(p)."""
    e = strip(e)
    for _ in range(6):
        if e.kind == K.DECL_REF_EXPR:
            return e.referenced
        if e.kind == K.CSTYLE_CAST_EXPR:
            e = strip(list(e.get_children())[-1]); continue
        if e.kind == K.CALL_EXPR:
            args = list(e.get_arguments())
            if len(args) == 1 and callee_noalloc(e):
                e = strip(args[0]); continue
        return None
    return None


def has_alloc(e):
    return any(c.kind == K.CALL_EXPR and c.spelling in ALLOC_FUNCS for c in e.walk_preorder())


def owner_struct(base):
    """For p->field[i] or *p->field: the struct type that holds the field, and the object pointer."""
    b = strip(base)
    if b.kind == K.MEMBER_REF_EXPR:
        ch = list(b.get_children())
        if ch:
            ob = ch[0]
            t = strip(ob).type.get_canonical()
            if t.kind == ci.TypeKind.POINTER and t.get_pointee().get_canonical().kind == ci.TypeKind.RECORD:
                return t.get_pointee().get_canonical(), ob
    return None, None


def owner_raw(base):
    b = strip(base)
    if b.kind == K.MEMBER_REF_EXPR:
        ch = list(b.get_children())
        if ch:
            return raw_pointee(strip(ch[0]).type) or raw_pointee(ch[0].type)
    return None


def analyse_function(fn, tufile):
    nodes = list(fn.walk_preorder())
    calls = [(c.extent.start.offset, c) for c in nodes if c.kind == K.CALL_EXPR]
    loops = [c for c in nodes if c.kind in (K.FOR_STMT, K.WHILE_STMT, K.DO_STMT)]
    # definitions of local variables: var usr -> [(start, end, alloc?)]
    defs = {}
    for c in nodes:
        if c.kind == K.VAR_DECL:
            init = [x for x in c.get_children() if x.kind != K.TYPE_REF]
            defs.setdefault(c.get_usr(), []).append((c.extent.start.offset, c.extent.end.offset,
                                                     bool(init) and has_alloc(init[-1])))
        elif c.kind == K.BINARY_OPERATOR:
            try:
                if c.binary_operator.name != 'Assign':
                    continue
            except Exception:
                continue
            l, r = list(c.get_children())
            l = strip(l)
            if l.kind == K.DECL_REF_EXPR and l.referenced is not None:
                defs.setdefault(l.referenced.get_usr(), []).append(
                    (c.extent.start.offset, c.extent.end.offset, has_alloc(r)))

    def fresh(objptr, store):
        v = obj_root_var(objptr)
        if v is None or v.kind != K.VAR_DECL:
            return False, 'no local'
        s0, s1 = store.extent.start.offset, store.extent.end.offset
        ds = [d for d in defs.get(v.get_usr(), []) if d[0] < s0]
        if not ds:
            return False, 'no def'
        d = max(ds)
        if not d[2]:
            return False, 'not allocated here'
        for off, c in calls:
            if d[1] <= off < s1 and not callee_noalloc(c):
                return False, 'call ' + c.spelling
        for lp in loops:
            if lp.extent.start.offset <= s0 < lp.extent.end.offset and not (lp.extent.start.offset <= d[0] < lp.extent.end.offset):
                for off, c in calls:
                    if lp.extent.start.offset <= off < lp.extent.end.offset and not callee_noalloc(c):
                        return False, 'loop call ' + c.spelling
        return True, ''

    for node in nodes:
        if node.kind not in (K.BINARY_OPERATOR, K.COMPOUND_ASSIGNMENT_OPERATOR):
            continue
        if node.kind == K.BINARY_OPERATOR:
            try:
                if node.binary_operator.name != 'Assign':
                    continue
            except Exception:
                continue
        ch = list(node.get_children())
        if len(ch) != 2:
            continue
        lhs, rhs = ch
        if not is_val_t(lhs.type):
            continue
        key = (node.location.file.name, node.location.line, node.location.column)
        if key in seen or not in_repo(key[0]):
            continue
        seen.add(key)
        first, rootc = describe_lhs(lhs)
        if first is None:
            continue
        kind, base = first
        pt = pointee(strip(base).type)
        objptr = base
        if pt.kind == ci.TypeKind.RECORD:
            st = pt
        else:
            st, objptr = owner_struct(base)
            if st is None:
                objptr = base
        if st is not None:
            raw = raw_pointee(strip(base).type) if st is pt else owner_raw(base)
            names = type_names(st, raw)
            cat = 'H' if struct_has_hdr(st) or names & OBJECT_STRUCTS else 'C'
            nm = sorted(names & OBJECT_STRUCTS) or [st.spelling]
            tname = nm[0] + ('' if st is pt else ' (field array)')
        else:
            cat, tname = 'P', pt.spelling
        isfresh, why = fresh(objptr, node)
        results.append({
            'file': os.path.relpath(key[0], root), 'line': key[1], 'col': key[2],
            'func': fn.spelling, 'cat': cat, 'fresh': isfresh, 'why': why, 'deref': kind,
            'type': tname, 'base': text(base)[:80], 'lhs': text(lhs)[:100], 'rhs': text(rhs)[:80],
        })


for ent in cc:
    f = ent['file']
    if not in_repo(f):
        continue
    args = shlex.split(ent['command']) if 'command' in ent else ent['arguments']
    # drop compiler, -c, -o X, source file
    out = []
    skip = False
    for a in args[1:]:
        if skip:
            skip = False
            continue
        if a in ('-c',):
            continue
        if a == '-o':
            skip = True
            continue
        if a == f or a.endswith(os.path.basename(f)) and os.path.abspath(os.path.join(ent['directory'], a)) == f:
            continue
        out.append(a)
    if RESDIR:
        out = ['-resource-dir', RESDIR] + out
    if SDK and not any(a.startswith('-isysroot') for a in out):
        out += ['-isysroot', SDK]
    idx = ci.Index.create()
    tu = idx.parse(f, args=out, options=ci.TranslationUnit.PARSE_DETAILED_PROCESSING_RECORD * 0)
    errs = [d for d in tu.diagnostics if d.severity >= ci.Diagnostic.Error]
    if errs:
        print('wb-audit: cannot parse %s: %s' % (os.path.relpath(f, root), errs[0]), file=sys.stderr)
        parse_failed.append(f)

    for fn in tu.cursor.walk_preorder():
        if fn.kind not in (K.FUNCTION_DECL, K.CXX_METHOD, K.CONSTRUCTOR) or not fn.is_definition():
            continue
        loc = fn.location.file.name if fn.location.file else None
        if not in_repo(loc):
            continue
        analyse_function(fn, f)


results = [r for r in results if r['file'] not in SKIP_FILES]
if opt.json:
    json.dump(results, open(opt.json, 'w'), indent=0)
bad = sorted((r for r in results if r['cat'] == 'H' and not r['fresh']), key=lambda r: (r['file'], r['line']))
for r in bad:
    print('%s:%d: store into %s without the write barrier: %s = %s'
          % (r['file'], r['line'], r['type'], r['lhs'] or '(macro)', r['rhs']))
if opt.all:
    for r in sorted((r for r in results if r['cat'] in 'CP' and not r['fresh']), key=lambda r: (r['file'], r['line'])):
        print('%s:%d: [%s] %s = %s' % (r['file'], r['line'], r['cat'], r['lhs'] or '(macro)', r['rhs']))
n = {c: sum(1 for r in results if r['cat'] == c and not r['fresh']) for c in 'HCP'}
print('wb-audit: %d stores through a pointer; %d into objects without the barrier; '
      '%d into other structs and %d through a val_t * not classified yet'
      % (len(results), n['H'], n['C'], n['P']), file=sys.stderr)
if parse_failed:
    sys.exit(2)
sys.exit(1 if bad else 0)
