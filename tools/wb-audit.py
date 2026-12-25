#!/usr/bin/env python3
"""tools/wb-audit.py -- check the write-barrier rule (src/gc.h, "Write barrier").

Lists every C/C++ store of a val_t or another pointer through a pointer, every
copy of a struct that holds one (s->f = t), and
every memcpy/memmove/memset into memory that can hold references, using
libclang on the compile commands of a build, and decides what memory each one
writes:

  H  a heap object (a struct whose first field is `Hdr hdr`), a struct in
     OBJECT_STRUCTS, or an array field of either.
  O  object memory reached through another pointer (a pair's cdr through a
     tail pointer, an out-parameter that points into an object).
  S  scratch, stack or root memory: no barrier needed.
  U  could not tell.

H and O stores must use GC_WB / gc_wb_slot (a val_t), GC_WB_PTR /
GC_WB_PTR_AT (another pointer) or gc_wb_memmove (a copy), unless they fill in
memory allocated in the same function with nothing that can allocate in
between. A pointer store needs the barrier only if the field can hold a
pointer into the collected heap, judged from everything assigned to it (N:
the field never does).

Where a pointer points is found by following its values: through local
variables, arguments (to every call of a function, in every file),
return values, pointer fields, globals and out-parameters. Not followed:
memcpy of a struct that holds pointers, and pointers loaded from memory
other than a local array of pointers; those give U. A function whose
address is taken has callers that cannot all be seen: its parameters give U,
except the helpers in UNSEEN_CALLERS.

Exit status 1 if a store breaks the rule, if scratch memory is stored in an
object's field, or if a store is U; 2 if a file did not parse.

Needs a build configured with -DCMAKE_EXPORT_COMPILE_COMMANDS=ON, and
libclang with its Python bindings (Homebrew's llvm has both). The library is
found through LIBCLANG (the .dylib/.so), else `llvm-config --libdir`.

Usage: tools/wb-audit.py BUILD_DIR [--json FILE] [--dump-sym FILE]
"""
import argparse, ctypes, json, os, re, shlex, subprocess, sys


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
ap.add_argument('--dump-sym', help='write the symbolic flow table (for debugging the tool) to this file')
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
                  'GlobCacheEntry', 'LocalDebugEntry', 'ActorStart'}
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
    decl = decl.get_definition() or decl   # a forward declaration has no fields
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
             '__builtin_expect', '__builtin_unreachable', '__assert_rtn', 'assert',
             # what macOS's headers turn memcpy and friends into (_FORTIFY_SOURCE)
             '__builtin___memcpy_chk', '__builtin___memmove_chk', '__builtin___memset_chk',
             '__builtin_object_size', '__builtin_dynamic_object_size',
             '__builtin_memcpy', '__builtin_memmove', '__builtin_memset'}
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


# ── Where a pointer's memory comes from ─────────────────────────────────────
#
# origin(e) gives the set of places the pointer value e can point into:
#   object   object memory (gc_alloc, gc_alloc_atomic, gc_realloc, a field of an object)
#   atomic   gc_alloc_atomic, or a field of an object that holds no references
#            (a string's characters): no barrier needed
#   scratch  gc_alloc_scratch
#   stack    a C local, alloca
#   root     a global or static, uncollectable memory
#   nongc    malloc, mmap (the VM stack): not the collector's heap
#   unknown  could not tell
# Values that depend on another function or file stay symbolic until every file
# is read: ('A', fn, i) the arguments passed to parameter i, ('R', fn) what fn
# returns, ('F', field) what is assigned to a pointer field, ('G', var) to a
# global, ('O', fn, i) what fn stores through its pointer-to-pointer parameter i
# (an out-parameter, as in vm_exn_state_save(&fc, &sp)), ('P', fn, i) what
# *param holds on entry, for such a parameter, ('FE', field) what is stored
# into the elements of an array a pointer field points to.

ADDR_OF, DEREF = 5, 6
INCDEC = (1, 2, 3, 4)

SYM = {}            # symbol -> set of atoms (concrete or symbolic)
DEFINED = set()     # functions defined in the files read
# Functions that call a function they are given with an argument they are
# given: (index of the function, index of its argument).
# The pointer barrier: a call to one is the assignment *slot = value.
PTR_BARRIERS = {'gc_wb_ptr_slot', 'gc_wb_ptr_slot_atomic_relaxed'}
CALLBACK_RUNNERS = {'gc_with_alloc_lock': (0, 1), 'pthread_create': (2, 3), 'wind_push_cleanup': (0, 1)}
ADDR_TAKEN = set()  # functions whose address is taken: their callers are not all known
FN_REFS = {}        # fn usr -> (refs, calls) in the files read

SCRATCH_ALLOC = {'gc_alloc_scratch'}
OBJECT_ALLOC = {'gc_alloc', 'gc_realloc'}
ATOMIC_ALLOC = {'gc_alloc_atomic'}
ROOT_ALLOC = {'gc_alloc_uncollectable'}
STACK_ALLOC = {'alloca', '__builtin_alloca'}
NONGC_ALLOC = {'malloc', 'calloc', 'realloc', 'mmap', 'strdup', 'strndup', 'aligned_alloc'}
# Functions whose callers the tool cannot read, and whose pointer parameters
# point outside the collector's heap:
# - called from the code the JIT generates (src/llvm/bcjit.cpp, registered in
#   src/llvm/jit.cpp): pointers into the VM stack;
# - called by libffi (src/ffi.c, closure_trampoline): libffi's own buffers.
UNSEEN_CALLERS = {'bcjit_leave', 'bcjit_self_tail', 'bcjit_box_local', 'bcjit_call',
                  'bcjit_closure', 'bcjit_fix_free', 'curry_jit_apply_arr',
                  'closure_trampoline'}


_uop = ci.conf.lib.clang_getCursorUnaryOperatorKind   # libclang 17 and later
_uop.argtypes = [ci.Cursor]
_uop.restype = ctypes.c_uint


def uop(c):
    return _uop(c)


def add_sym(key, atoms):
    SYM.setdefault(key, set()).update(atoms)


def is_ptr(t):
    return t.get_canonical().kind == ci.TypeKind.POINTER


def is_array(t):
    return t.get_canonical().kind in (ci.TypeKind.CONSTANTARRAY, ci.TypeKind.INCOMPLETEARRAY,
                                      ci.TypeKind.VARIABLEARRAY, ci.TypeKind.DEPENDENTSIZEDARRAY)


def is_object_struct(t):
    """t: the pointee or record type. A heap object, or a struct in OBJECT_STRUCTS."""
    if t is None:
        return False
    c = t.get_canonical()
    if c.kind != ci.TypeKind.RECORD:
        return False
    return struct_has_hdr(c) or bool(type_names(t) & OBJECT_STRUCTS)


def is_local_var(d):
    return (d is not None and d.kind == K.VAR_DECL and d.semantic_parent is not None
            and d.semantic_parent.kind in (K.FUNCTION_DECL, K.CXX_METHOD, K.CONSTRUCTOR)
            and d.storage_class != ci.StorageClass.STATIC)


class FnInfo:
    def __init__(self, fn):
        self.usr = fn.get_usr()
        self.defs = {}       # local var usr -> [rhs]
        self.elems = {}      # local var usr -> [rhs] stored into its elements
        self.addr = set()    # local vars whose address is taken, other than as an out-parameter
        self.symdefs = {}    # local var usr -> atoms it gets through an out-parameter
        self.params = {a.get_usr(): i for i, a in enumerate(fn.get_arguments())}


def out_param_args(call):
    """(i, the & expression's operand) for each argument of call written &x."""
    for i, a in enumerate(call.get_arguments()):
        a = strip(a)
        while a.kind in (K.CSTYLE_CAST_EXPR, K.PAREN_EXPR):
            a = strip(list(a.get_children())[-1])
        if a.kind == K.UNARY_OPERATOR and uop(a) == ADDR_OF:
            yield i, a, strip(list(a.get_children())[0])


def scan_function(fn, nodes):
    fi = FnInfo(fn)
    outs = set()
    for c in nodes:
        if c.kind == K.CALL_EXPR and c.referenced is not None:
            for i, a, x in out_param_args(c):
                if x.kind == K.DECL_REF_EXPR and x.referenced is not None and is_local_var(x.referenced) \
                        and is_ptr(x.type):
                    fi.symdefs.setdefault(x.referenced.get_usr(), set()).add(('O', c.referenced.get_usr(), i))
                    outs.add(a.extent.start.offset)
    for c in nodes:
        if c.kind == K.VAR_DECL:
            init = [x for x in c.get_children() if x.kind != K.TYPE_REF]
            if init and is_local_var(c):
                fi.defs.setdefault(c.get_usr(), []).append(init[-1])
        elif c.kind == K.UNARY_OPERATOR and uop(c) == ADDR_OF and c.extent.start.offset not in outs:
            ch = list(c.get_children())
            if ch:
                x = strip(ch[0])
                if x.kind == K.DECL_REF_EXPR and x.referenced is not None:
                    fi.addr.add(x.referenced.get_usr())
        elif c.kind == K.BINARY_OPERATOR:
            try:
                op = c.binary_operator.name
            except Exception:
                continue
            if op != 'Assign':
                continue
            l, r = list(c.get_children())
            ls = strip(l)
            if ls.kind == K.DECL_REF_EXPR and ls.referenced is not None and is_local_var(ls.referenced):
                fi.defs.setdefault(ls.referenced.get_usr(), []).append(r)
            elif ls.kind == K.ARRAY_SUBSCRIPT_EXPR and is_ptr(l.type):
                b = strip(list(ls.get_children())[0])
                if b.kind == K.DECL_REF_EXPR and b.referenced is not None and is_local_var(b.referenced):
                    fi.elems.setdefault(b.referenced.get_usr(), []).append(r)
    return fi


def origin(e, fi, seen=frozenset()):
    """The atoms e (a pointer value) can point into."""
    e = strip(e)
    k = e.kind
    if k in (K.CSTYLE_CAST_EXPR, K.CXX_STATIC_CAST_EXPR, K.CXX_REINTERPRET_CAST_EXPR,
             K.CXX_CONST_CAST_EXPR, K.PAREN_EXPR, K.UNEXPOSED_EXPR, K.CXX_FUNCTIONAL_CAST_EXPR):
        ch = list(e.get_children())
        return origin(ch[-1], fi, seen) if ch else {'unknown'}
    if k in (K.INTEGER_LITERAL, K.GNU_NULL_EXPR, K.CXX_NULL_PTR_LITERAL_EXPR):
        return set()                      # NULL points nowhere
    if k == K.STRING_LITERAL:
        return {'root'}
    if k == K.UNARY_OPERATOR:
        ch = list(e.get_children())
        if not ch:
            return {'unknown'}
        o = uop(e)
        if o == ADDR_OF:
            return origin_addr(ch[0], fi, seen)
        if o in INCDEC:
            return origin(ch[0], fi, seen)
        if o == DEREF:
            return load_origin(ch[0], fi, seen)
        return {'unknown'}
    if k == K.BINARY_OPERATOR:
        ch = list(e.get_children())
        try:
            op = e.binary_operator.name
        except Exception:
            op = ''
        if op in ('Add', 'Sub'):
            return set().union(*(origin(x, fi, seen) for x in ch if is_ptr(x.type) or is_array(x.type)))
        if op == 'Comma':
            return origin(ch[-1], fi, seen)
        if op == 'Assign':
            return origin(ch[1], fi, seen)
        return {'unknown'}
    if k == K.CXX_NEW_EXPR:
        return {'nongc'}
    if k == K.CONDITIONAL_OPERATOR:
        ch = list(e.get_children())
        return origin(ch[1], fi, seen) | origin(ch[2], fi, seen)
    if k == K.CALL_EXPR:
        name = e.spelling
        if name in SCRATCH_ALLOC:
            return {'scratch'}
        if name in OBJECT_ALLOC:
            return {'object'}
        if name in ATOMIC_ALLOC:
            return {'atomic'}
        if name in ROOT_ALLOC:
            return {'root'}
        if name in STACK_ALLOC:
            return {'stack'}
        if name in NONGC_ALLOC:
            return {'nongc'}
        if is_object_struct(raw_pointee(e.type)):
            return {'object'}
        d = e.referenced
        if d is None:
            return {'unknown'}
        df = d.get_definition()
        decl_file = (df or d).location.file
        if df is None and (decl_file is None or not in_repo(decl_file.name)):
            return {'nongc'}     # a library function: only gc_* allocate in the collector's heap
        return {('R', d.get_usr())}
    if k == K.DECL_REF_EXPR:
        d = e.referenced
        if d is None:
            return {'unknown'}
        if is_array(d.type):
            return origin_addr(e, fi, seen)
        if d.kind == K.PARM_DECL:
            u = d.get_usr()
            i = fi.params.get(u)
            if i is None:
                return {'unknown'}
            return {('A', fi.usr, i)}
        if d.kind == K.VAR_DECL:
            u = d.get_usr()
            if not is_local_var(d):
                return {('G', u)}
            if u in seen:
                return set()
            out = set(fi.symdefs.get(u, ()))
            if u in fi.addr:
                out.add('unknown')
            ds = fi.defs.get(u) or []
            if not ds and not out:
                return {'unknown'}
            for r in ds:
                out |= origin(r, fi, seen | {u})
            return out
        if d.kind == K.FUNCTION_DECL:
            return {'root'}
        return {'unknown'}
    if k == K.MEMBER_REF_EXPR:
        d = e.referenced
        if d is not None and is_array(d.type):
            return origin_addr(e, fi, seen)
        if d is None:
            return {'unknown'}
        if d.location.file is None or not in_repo(d.location.file.name):
            return {'nongc'}     # a field of a struct from a system or library header
        return {('F', d.get_usr())}
    if k == K.ARRAY_SUBSCRIPT_EXPR:
        b = strip(list(e.get_children())[0])
        if b.kind == K.MEMBER_REF_EXPR and b.referenced is not None:
            return {('FE', b.referenced.get_usr())}
        if b.kind == K.DECL_REF_EXPR and b.referenced is not None and b.referenced.kind == K.VAR_DECL \
                and not is_local_var(b.referenced):
            return {('G', b.referenced.get_usr())}
        if b.kind == K.DECL_REF_EXPR and b.referenced is not None and is_local_var(b.referenced):
            u = ('elem', b.referenced.get_usr())
            if u in seen:
                return set()
            out = set()
            for r in fi.elems.get(u[1], []):
                out |= origin(r, fi, seen | {u})
            return out or {'unknown'}
        return {'unknown'}
    return {'unknown'}


def load_origin(p, fi, seen):
    """*p, where *p is a pointer: known for a local array of pointers, and for a
    pointer-to-pointer parameter (what the callers' variables hold, and what is
    stored through it)."""
    b = strip(p)
    while b.kind in (K.CSTYLE_CAST_EXPR, K.CXX_STATIC_CAST_EXPR, K.CXX_REINTERPRET_CAST_EXPR):
        ch = list(b.get_children())
        if not ch:
            break
        b = strip(ch[-1])
    if b.kind == K.DECL_REF_EXPR and b.referenced is not None and is_local_var(b.referenced) \
            and not is_array(b.referenced.type):
        # a local pointer-to-pointer: what each &X assigned to it holds
        u = ('load', b.referenced.get_usr())
        if u in seen:
            return set()
        ds = fi.defs.get(b.referenced.get_usr(), [])
        if not ds or b.referenced.get_usr() in fi.addr:
            return {'unknown'}
        out = set()
        for r in ds:
            r = strip(r)
            if r.kind == K.UNARY_OPERATOR and uop(r) == ADDR_OF:
                out |= value_of(list(r.get_children())[0], fi, seen | {u})
            else:
                out.add('unknown')
        return out
    if b.kind == K.DECL_REF_EXPR and b.referenced is not None and b.referenced.kind == K.PARM_DECL:
        i = fi.params.get(b.referenced.get_usr())
        if i is not None:
            return {('P', fi.usr, i), ('O', fi.usr, i)}
    if b.kind == K.DECL_REF_EXPR and b.referenced is not None and is_local_var(b.referenced):
        u = ('elem', b.referenced.get_usr())
        if u in seen:
            return set()
        out = set()
        for r in fi.elems.get(u[1], []):
            out |= origin(r, fi, seen | {u})
        return out or {'unknown'}
    return {'unknown'}


def value_of(lv, fi, seen):
    """The atoms the pointer stored in the l-value lv can be."""
    lv = strip(lv)
    if lv.kind in (K.DECL_REF_EXPR, K.MEMBER_REF_EXPR):
        return origin(lv, fi, seen)
    if lv.kind == K.ARRAY_SUBSCRIPT_EXPR:
        return origin(lv, fi, seen)
    if lv.kind == K.UNARY_OPERATOR and uop(lv) == DEREF:
        return load_origin(list(lv.get_children())[0], fi, seen)
    return {'unknown'}


def origin_addr(lv, fi, seen=frozenset()):
    """The atoms the address of the l-value lv points into."""
    lv = strip(lv)
    k = lv.kind
    if k == K.DECL_REF_EXPR:
        d = lv.referenced
        if d is None:
            return {'unknown'}
        if d.kind == K.PARM_DECL or is_local_var(d):
            return {'stack'}
        return {'root'}
    if k == K.MEMBER_REF_EXPR:
        ch = list(lv.get_children())
        if not ch:
            return {'unknown'}
        b = ch[0]
        if is_ptr(strip(b).type) or is_ptr(b.type):
            pt = raw_pointee(strip(b).type) or raw_pointee(b.type)
            if is_object_struct(pt):
                d = lv.referenced
                if d is not None and d.kind == K.FIELD_DECL and not holds_ref(d.type):
                    return {'atomic'}
                return {'object'}
            return origin(b, fi, seen)
        return origin_addr(b, fi, seen)
    if k == K.ARRAY_SUBSCRIPT_EXPR:
        b = list(lv.get_children())[0]
        sb = strip(b)
        if is_ptr(sb.type):
            return origin(b, fi, seen)
        return origin_addr(sb, fi, seen)
    if k == K.UNARY_OPERATOR and uop(lv) == DEREF:
        ch = list(lv.get_children())
        return origin(ch[0], fi, seen) if ch else {'unknown'}
    if k in (K.CSTYLE_CAST_EXPR, K.PAREN_EXPR, K.UNEXPOSED_EXPR):
        ch = list(lv.get_children())
        return origin_addr(ch[-1], fi, seen) if ch else {'unknown'}
    return {'unknown'}


def flow_assign(l, r, fi, c):
    """The flows of the pointer assignment l = r (c: the statement, for messages)."""
    ls = strip(l)
    if ls.kind == K.UNARY_OPERATOR and uop(ls) == DEREF:
        pp = strip(list(ls.get_children())[0])
        if pp.kind == K.DECL_REF_EXPR and pp.referenced is not None and pp.referenced.kind == K.PARM_DECL:
            i = fi.params.get(pp.referenced.get_usr())
            if i is not None:
                add_sym(('O', fi.usr, i), origin(r, fi))
    elif ls.kind == K.ARRAY_SUBSCRIPT_EXPR:
        b = strip(list(ls.get_children())[0])
        if b.kind == K.MEMBER_REF_EXPR and b.referenced is not None:
            add_sym(('FE', b.referenced.get_usr()), origin(r, fi))
        elif b.kind == K.DECL_REF_EXPR and b.referenced is not None and b.referenced.kind == K.VAR_DECL \
                and not is_local_var(b.referenced):
            add_sym(('G', b.referenced.get_usr()), origin(r, fi))
    elif ls.kind == K.MEMBER_REF_EXPR and ls.referenced is not None:
        o = origin(r, fi)
        add_sym(('F', ls.referenced.get_usr()), o)
        rr = strip(r)
        while rr.kind in (K.CSTYLE_CAST_EXPR,) and list(rr.get_children()):
            rr = strip(list(rr.get_children())[-1])
        if rr.kind == K.DECL_REF_EXPR and rr.referenced is not None and is_local_var(rr.referenced):
            # a local array handed to the field: its elements become the field's
            el = set()
            for x in fi.elems.get(rr.referenced.get_usr(), []):
                el |= origin(x, fi)
            add_sym(('FE', ls.referenced.get_usr()), el)
        owner = list(ls.get_children())
        if owner and is_object_struct(raw_pointee(strip(owner[0]).type) or raw_pointee(owner[0].type)):
            OBJECT_FIELD_STORES.append(((os.path.relpath(c.location.file.name, root), c.location.line),
                                        text(c)[:100], o))
    elif ls.kind == K.DECL_REF_EXPR and ls.referenced is not None and not is_local_var(ls.referenced) \
            and ls.referenced.kind == K.VAR_DECL:
        add_sym(('G', ls.referenced.get_usr()), origin(r, fi))


def record_flows(fn, nodes, fi):
    """Arguments, return values, and pointer stores into fields and globals: the symbolic edges."""
    for c in nodes:
        if c.kind == K.CALL_EXPR and c.spelling in PTR_BARRIERS:
            args = list(c.get_arguments())
            if len(args) == 2:
                a0 = strip(args[0])
                while a0.kind in (K.CSTYLE_CAST_EXPR,) and list(a0.get_children()):
                    a0 = strip(list(a0.get_children())[-1])
                if a0.kind == K.UNARY_OPERATOR and uop(a0) == ADDR_OF:
                    flow_assign(list(a0.get_children())[0], args[1], fi, c)
                elif a0.kind == K.DECL_REF_EXPR and a0.referenced is not None and a0.referenced.kind == K.PARM_DECL:
                    i = fi.params.get(a0.referenced.get_usr())
                    if i is not None:
                        add_sym(('O', fi.usr, i), origin(args[1], fi))
            continue
        if c.kind == K.CALL_EXPR:
            d = c.referenced
            if d is None or d.kind not in (K.FUNCTION_DECL, K.CXX_METHOD):
                continue
            u = d.get_usr()
            r, n = FN_REFS.get(u, (0, 0))
            FN_REFS[u] = (r, n + 1)
            if c.spelling in CALLBACK_RUNNERS:
                args = list(c.get_arguments())
                fi_, ai = CALLBACK_RUNNERS[c.spelling]
                if len(args) > max(fi_, ai):
                    f = strip(args[fi_])
                    while f.kind in (K.CSTYLE_CAST_EXPR, K.UNARY_OPERATOR) and list(f.get_children()):
                        f = strip(list(f.get_children())[-1])
                    if f.kind == K.DECL_REF_EXPR and f.referenced is not None and f.referenced.kind == K.FUNCTION_DECL:
                        fu = f.referenced.get_usr()
                        add_sym(('A', fu, 0), origin(args[ai], fi))
                        x = strip(args[ai])
                        if x.kind == K.UNARY_OPERATOR and uop(x) == ADDR_OF:
                            y = strip(list(x.get_children())[0])
                            if is_ptr(y.type):
                                add_sym(('P', fu, 0), origin(y, fi))
                        r2, n2 = FN_REFS.get(fu, (0, 0))
                        FN_REFS[fu] = (r2, n2 + 1)     # this reference is a call
            for i, a in enumerate(c.get_arguments()):
                if is_ptr(a.type) or is_array(a.type):
                    add_sym(('A', u, i), origin(a, fi))
            for i, a, x in out_param_args(c):
                if x.kind == K.MEMBER_REF_EXPR and x.referenced is not None and is_ptr(x.type):
                    add_sym(('F', x.referenced.get_usr()), {('O', u, i)})
                if is_ptr(x.type):
                    # what the callee finds at *param: the variable's or field's own values
                    add_sym(('P', u, i), origin(x, fi))
            for i, a in enumerate(c.get_arguments()):
                ta = a.type.get_canonical()
                if ta.kind == ci.TypeKind.POINTER and ta.get_pointee().get_canonical().kind == ci.TypeKind.POINTER:
                    sa = strip(a)
                    if not (sa.kind == K.UNARY_OPERATOR and uop(sa) == ADDR_OF):
                        add_sym(('P', u, i), {'unknown'})   # a pointer-to-pointer passed on: not followed
        elif c.kind == K.DECL_REF_EXPR and c.referenced is not None and c.referenced.kind == K.FUNCTION_DECL:
            u = c.referenced.get_usr()
            r, n = FN_REFS.get(u, (0, 0))
            FN_REFS[u] = (r + 1, n)
        elif c.kind == K.RETURN_STMT:
            ch = list(c.get_children())
            if ch and is_ptr(ch[0].type):
                add_sym(('R', fi.usr), origin(ch[0], fi))
        elif c.kind == K.BINARY_OPERATOR:
            try:
                if c.binary_operator.name != 'Assign':
                    continue
            except Exception:
                continue
            l, r = list(c.get_children())
            if is_ptr(l.type):
                flow_assign(l, r, fi, c)
        elif c.kind == K.INIT_LIST_EXPR and c.type.get_canonical().kind == ci.TypeKind.RECORD:
            init_list_flows(c, fi)
        elif c.kind == K.VAR_DECL and not is_local_var(c) and is_ptr(c.type):
            init = [x for x in c.get_children() if x.kind != K.TYPE_REF]
            if init:
                add_sym(('G', c.get_usr()), origin(init[-1], fi))


def init_list_flows(c, fi):
    """{ a, b } and { .f = a }: each value flows into its field."""
    decl = c.type.get_canonical().get_declaration()
    decl = decl.get_definition() or decl
    fields = [f for f in decl.get_children() if f.kind == K.FIELD_DECL]
    byname = {f.spelling: i for i, f in enumerate(fields)}
    i = 0
    for x in c.get_children():
        toks = [t.spelling for t in x.get_tokens()]
        val = x
        if toks and toks[0] in ('.', '['):
            if toks[0] == '.' and len(toks) > 2 and toks[2] == '=' and toks[1] in byname:
                i = byname[toks[1]]
                val = list(x.get_children())[-1]
            else:                       # a nested or array designator: give up on this list
                for f in fields:
                    if is_ptr(f.type):
                        add_sym(('F', f.get_usr()), {'unknown'})
                return
        if i < len(fields) and is_ptr(fields[i].type):
            add_sym(('F', fields[i].get_usr()), origin(val, fi))
        i += 1


BULK_FUNCS = {'memcpy', 'memmove', 'memset', '__builtin_memcpy', '__builtin_memmove', '__builtin_memset',
              '__builtin___memcpy_chk', '__builtin___memmove_chk', '__builtin___memset_chk'}
BULK_STORES = []
_holds = {}


def dest_type(e):
    """The pointee type of a memcpy destination, before its cast to void * (not canonical,
    so that val_t is still val_t)."""
    e = strip(e)
    while e.kind in (K.CSTYLE_CAST_EXPR, K.UNEXPOSED_EXPR, K.PAREN_EXPR, K.CXX_STATIC_CAST_EXPR,
                     K.CXX_REINTERPRET_CAST_EXPR):
        ch = list(e.get_children())
        if not ch:
            break
        e = strip(ch[-1])
    t = e.type
    if is_array(t):
        return t.get_array_element_type()
    p = raw_pointee(t)
    return p if p is not None else t


def bulk_root(e):
    """The expression a bulk destination is reached from: p in as_vector(p)->items + i, &p->a[i]."""
    for _ in range(12):
        e = strip(e)
        k = e.kind
        if k in (K.CSTYLE_CAST_EXPR, K.PAREN_EXPR, K.UNEXPOSED_EXPR, K.CXX_STATIC_CAST_EXPR,
                 K.CXX_REINTERPRET_CAST_EXPR):
            ch = list(e.get_children())
            if not ch:
                return e
            e = ch[-1]
        elif k == K.BINARY_OPERATOR:
            ch = [x for x in e.get_children() if is_ptr(x.type) or is_array(x.type)]
            if not ch:
                return e
            e = ch[0]
        elif k == K.UNARY_OPERATOR and uop(e) == ADDR_OF:
            e = list(e.get_children())[0]
        elif k in (K.MEMBER_REF_EXPR, K.ARRAY_SUBSCRIPT_EXPR):
            ch = list(e.get_children())
            if not ch:
                return e
            e = ch[0]
        else:
            return e
    return e


def holds_ref(t):
    """True if memory of type t can hold a reference the collector follows: a val_t or any
    pointer, or a struct or array with one. void (an untyped destination) counts, since
    it cannot be told."""
    if is_val_t(t) or t.spelling.replace('const ', '').strip() == 'val_t':
        return True
    c = t.get_canonical()
    if c.kind in (ci.TypeKind.VOID, ci.TypeKind.POINTER):
        return True
    if is_array(c):
        return holds_ref(t.get_array_element_type() if is_array(t) else c.get_array_element_type())
    if c.kind == ci.TypeKind.RECORD:
        key = c.spelling
        if key not in _holds:
            _holds[key] = False          # recursion guard
            decl = c.get_declaration()
            decl = decl.get_definition() or decl
            _holds[key] = any(f.kind == K.FIELD_DECL and holds_ref(f.type) for f in decl.get_children())
        return _holds[key]
    return False


OBJECT_FIELD_STORES = []   # (where, text, atoms): pointers stored in an object's field


def resolve(atoms):
    """Follow symbolic atoms to the concrete places they can reach."""
    out = set()
    todo = list(atoms)
    seen = set()
    while todo:
        a = todo.pop()
        if isinstance(a, str):
            out.add(a)
            continue
        if a in seen:
            continue
        seen.add(a)
        if a[0] == 'A':
            if a[1].split('@F@')[-1].split('#')[0] in UNSEEN_CALLERS:
                out.add('nongc')
            else:
                r, n = FN_REFS.get(a[1], (0, 0))
                if r > n:            # address taken: callers not all known
                    out.add('unknown')
            if a not in SYM:
                continue
        if a not in SYM:
            if a[0] == 'O':
                # nothing stored through it: nothing, if the function is ours;
                # a library function stores only its own memory
                if a[1] not in DEFINED:
                    out.add('nongc')
                continue
            out.add('unknown')
            continue
        todo.extend(SYM[a])
    return out


def analyse_function(fn, tufile):
    DEFINED.add(fn.get_usr())
    nodes = list(fn.walk_preorder())
    fi = scan_function(fn, nodes)
    record_flows(fn, nodes, fi)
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

    # member paths assigned in this function: text of p->f -> [(start, end, alloc?)]
    mdefs = {}

    def mkey(x):
        """p->f by identity (the field, and the variable p), not by its text: inside a
        macro expansion a cursor's tokens are the whole macro call."""
        x = strip(x)
        ch = list(x.get_children())
        b = strip(ch[0]) if ch else None
        while b is not None and b.kind in (K.CSTYLE_CAST_EXPR, K.PAREN_EXPR) and list(b.get_children()):
            b = strip(list(b.get_children())[-1])
        f = x.referenced.get_usr() if x.referenced is not None else text(x)
        if b is not None and b.kind == K.DECL_REF_EXPR and b.referenced is not None:
            return (f, b.referenced.get_usr())
        return (f, re.sub(r'[()\s]', '', text(x)))

    for c in nodes:
        if c.kind == K.CALL_EXPR and c.spelling in PTR_BARRIERS:
            args = list(c.get_arguments())
            if len(args) == 2:
                a0 = strip(args[0])
                if a0.kind == K.UNARY_OPERATOR and uop(a0) == ADDR_OF:
                    lv = strip(list(a0.get_children())[0])
                    if lv.kind == K.MEMBER_REF_EXPR:
                        mdefs.setdefault(mkey(lv), []).append(
                            (c.extent.start.offset, c.extent.end.offset, has_alloc(args[1])))
        if c.kind == K.BINARY_OPERATOR:
            try:
                if c.binary_operator.name != 'Assign':
                    continue
            except Exception:
                continue
            l, r = list(c.get_children())
            if strip(l).kind == K.MEMBER_REF_EXPR:
                mdefs.setdefault(mkey(strip(l)), []).append((c.extent.start.offset, c.extent.end.offset, has_alloc(r)))

    def fresh_member(dest, store):
        """dest is p->f (after casts), and p->f was just set to a new allocation."""
        d = strip(dest)
        while d.kind in (K.CSTYLE_CAST_EXPR, K.PAREN_EXPR, K.UNEXPOSED_EXPR):
            ch = list(d.get_children())
            if not ch:
                break
            d = strip(ch[-1])
        if d.kind != K.MEMBER_REF_EXPR:
            return False
        s0, s1 = store.extent.start.offset, store.extent.end.offset
        ds = [x for x in mdefs.get(mkey(d), []) if x[0] < s0]
        if not ds:
            return False
        dd = max(ds)
        if not dd[2]:
            return False
        return all(callee_noalloc(c) for off, c in calls if dd[1] <= off < s1)

    for c in nodes:
        if c.kind == K.CALL_EXPR and c.spelling in BULK_FUNCS and c.location.file and in_repo(c.location.file.name):
            args = list(c.get_arguments())
            if args and holds_ref(dest_type(args[0])):
                isfresh, _ = fresh(bulk_root(args[0]), c)
                if not isfresh:
                    isfresh = fresh_member(args[0], c)
                BULK_STORES.append(((os.path.relpath(c.location.file.name, root), c.location.line),
                                    fn.spelling, c.spelling, text(c)[:110], origin(args[0], fi), isfresh))

    # sizeof (and alignof) operands are never run: GC_WB_PTR checks types that way
    unevaluated = [(x.extent.start.offset, x.extent.end.offset) for x in nodes if x.kind == K.CXX_UNARY_EXPR]

    for node in nodes:
        if node.kind not in (K.BINARY_OPERATOR, K.COMPOUND_ASSIGNMENT_OPERATOR):
            continue
        if any(a <= node.extent.start.offset < b for a, b in unevaluated):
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
        isptr = isstruct = False
        if not is_val_t(lhs.type):
            if is_ptr(lhs.type):
                isptr = True
            elif lhs.type.get_canonical().kind == ci.TypeKind.RECORD and holds_ref(lhs.type):
                isstruct = True     # a struct copy: judged by its memory, like a bulk copy
            else:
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
        if not isfresh and kind == 'index' and strip(base).kind == K.MEMBER_REF_EXPR:
            # p->arr[i] = x, with p->arr just set to a new allocation
            isfresh = fresh_member(base, node)
        atoms = origin_addr(lhs, fi) if cat != 'H' else {'object'}
        lf = strip(lhs)
        field = ('F', lf.referenced.get_usr()) if (isptr and lf.kind == K.MEMBER_REF_EXPR
                                                   and lf.referenced is not None) else None
        results.append({
            'struct': isstruct,
            'ptr': isptr,
            'field': field,
            'val': origin(rhs, fi) if isptr else None,
            'atoms': atoms,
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
if opt.dump_sym:
    json.dump({repr(k): sorted(map(repr, v)) for k, v in SYM.items()}, open(opt.dump_sym, 'w'), indent=0)
SAFE = {'scratch', 'stack', 'root', 'nongc', 'atomic'}
HEAP = {'object', 'atomic', 'scratch', 'unknown'}
for r in results:
    if r['ptr']:
        # A pointer store needs the barrier only if the field can hold a pointer
        # into the collected heap: what this store writes, or anything else
        # assigned to the field anywhere.
        held = resolve(r.pop('val'))
        f = r.pop('field')
        if f is not None:
            held |= resolve({f})
        r['held'] = sorted(held)
        if not (held & HEAP):
            r['cat'] = 'N'      # the field never holds a heap pointer
            r.pop('atoms')
            continue
    else:
        r.pop('field'); r.pop('val')
    mem = resolve(r.pop('atoms'))
    r['mem'] = sorted(mem)
    if r['cat'] == 'H':
        continue
    if 'object' in mem:
        r['cat'] = 'O'          # a pointer into object memory
    elif mem <= SAFE:
        r['cat'] = 'S'          # scratch, stack or root memory: no barrier needed
    else:
        r['cat'] = 'U'          # could not tell
if opt.json:
    json.dump(results, open(opt.json, 'w'), indent=0)
bad = sorted((r for r in results if r['cat'] in 'HO' and not r['fresh']), key=lambda r: (r['file'], r['line']))
for r in bad:
    where = r['type'] if r['cat'] == 'H' else 'object memory through %s' % r['base']
    if r['struct']:
        where = 'object memory, a struct copy (use gc_wb_memmove),'
    print('%s:%d: store into %s without the write barrier: %s = %s'
          % (r['file'], r['line'], where, r['lhs'] or '(macro)', r['rhs']))
seen_sio = set()
for k, t, atoms in OBJECT_FIELD_STORES:
    if k in seen_sio or k[0] in SKIP_FILES or 'scratch' not in resolve(atoms):
        continue
    seen_sio.add(k)
    print('%s:%d: scratch memory stored in an object: %s' % (k[0], k[1], t))
for r in sorted((r for r in results if r['cat'] == 'U' and not r['fresh']), key=lambda r: (r['file'], r['line'])):
    print('%s:%d: cannot tell what memory this store writes (%s): %s = %s'
          % (r['file'], r['line'], ' '.join(r['mem']), r['lhs'] or '(macro)', r['rhs']))
seen_b = set()
bad_bulk = 0
for k, fname, callee, t, atoms, isfresh in sorted(BULK_STORES, key=lambda b: b[0]):
    if k in seen_b or k[0] in SKIP_FILES or isfresh:
        continue
    seen_b.add(k)
    mem = resolve(atoms)
    if mem <= SAFE:
        continue
    bad_bulk += 1
    if 'object' in mem:
        print('%s:%d: %s into object memory without the write barrier (use gc_wb_memmove)' % (k[0], k[1], callee))
    else:
        print('%s:%d: %s: cannot tell what memory it writes (%s)' % (k[0], k[1], callee, ' '.join(sorted(map(str, mem)))))
n = {c: sum(1 for r in results if r['cat'] == c and not r['fresh']) for c in 'HOSU'}
print('wb-audit: %d stores through a pointer; %d into object memory without the barrier; '
      '%d into scratch, stack or root memory; %d not classified; '
      '%d bulk copies into memory that holds references, %d of them wrong or not known'
      % (len(results), n['H'] + n['O'], n['S'], n['U'], len({b[0] for b in BULK_STORES}), bad_bulk),
      file=sys.stderr)
if parse_failed:
    sys.exit(2)
sys.exit(1 if bad or seen_sio or n['U'] or bad_bulk else 0)
