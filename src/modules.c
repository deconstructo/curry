#include "modules.h"
#include "compiler.h"
#include "object.h"
#include "eval.h"
#include "env.h"
#include "symbol.h"
#include "builtins.h"
#include "gc.h"
#include "reader.h"
#include "port.h"
#include "lang_registry.h"
#include "curry_features.h"
#include "vm.h"
#include "scc.h"
#include "expand/expand.h"
#include <dlfcn.h>
#include <limits.h>
#include <sys/stat.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
#include <pthread.h>
#ifdef __linux__
#  include <unistd.h>
#  include <limits.h>
#endif
#ifdef __APPLE__
#  include <mach-o/dyld.h>
#  include <limits.h>
#endif

extern void scm_raise(val_t kind, const char *fmt, ...) __attribute__((noreturn));

/* Module registry: map from name-list -> Module* */
typedef struct ModuleEntry {
    val_t           name;    /* list of symbols */
    Module         *module;
    struct ModuleEntry *next;
} ModuleEntry;

static ModuleEntry *registry = NULL;

/* Issue #143: found during review of #141's identical fix for
 * sx_rules.c's rtab / sx_algebra.c's atab -- curry actors are real OS
 * threads with no global interpreter lock, and this registry (like
 * those tables) was read and written with zero synchronization,
 * despite `import` being reachable from any actor concurrently.
 * registry_insert's prepend ("e->next = registry; registry = e;") is
 * an unsynchronized read-modify-write on the shared head pointer: two
 * concurrent inserts can both read the same old head, and whichever
 * write loses silently drops that entry from the list forever (the
 * exact same lost-update sx_rule_add's identical unsynchronized append
 * had). Single-writer/many-reader, matching sx_rules.c/sx_algebra.c's
 * rtab_lock/atab_lock design: mutation (module import) is comparatively
 * rare next to lookups.
 *
 * Unlike rtab/atab, this registry has no removal function at all
 * (modules are never unloaded), so there is no unlink-vs-traversal
 * hazard to worry about, and no per-entry field is ever mutated after
 * publish -- so registry_lookup's traversal never calls back into arbitrary Scheme
 * code, and needs no snapshot-then-release pattern the way
 * sx_rule_try's guard_fn/action_fn callbacks did. */
static pthread_rwlock_t module_registry_lock = PTHREAD_RWLOCK_INITIALIZER;

static bool names_equal(val_t a, val_t b) {
    while (vis_pair(a) && vis_pair(b)) {
        if (vcar(a) != vcar(b)) return false;
        a = vcdr(a); b = vcdr(b);
    }
    return vis_nil(a) && vis_nil(b);
}

static Module *registry_lookup(val_t name) {
    pthread_rwlock_rdlock(&module_registry_lock);
    Module *found = NULL;
    for (ModuleEntry *e = registry; e; e = e->next)
        if (names_equal(e->name, name)) { found = e->module; break; }
    pthread_rwlock_unlock(&module_registry_lock);
    return found;
}

static void registry_insert(val_t name, Module *mod) {
    /* Allocate before taking the lock: keep the critical section short. */
    ModuleEntry *e = (ModuleEntry *)gc_alloc(sizeof(ModuleEntry));
    e->name   = name;
    e->module = mod;
    pthread_rwlock_wrlock(&module_registry_lock);
    GC_WB_PTR(e, next, registry);
    registry  = e;
    pthread_rwlock_unlock(&module_registry_lock);
}

/* ---- Module search path ---- */

#define MAX_SEARCH_DIRS 32
static const char *search_dirs[MAX_SEARCH_DIRS];
static int num_search_dirs = 0;

static void add_search_dir(const char *dir) {
    if (num_search_dirs < MAX_SEARCH_DIRS)
        search_dirs[num_search_dirs++] = strdup(dir);
}

/* (curry json) -> "curry/json"; false, with buf empty, for a name with a
 * component that is not an identifier or an exact integer. Never raises:
 * dep_lib_ok calls it with the registry's lock held. */
static bool name_to_path_try(val_t name, char *buf, size_t cap) {
    size_t pos = 0;
    buf[0] = '\0';
    for (; vis_pair(name); name = vcdr(name)) {
        char numbuf[24];
        const char *seg;
        val_t component = vcar(name);
        if (vis_fixnum(component)) {
            snprintf(numbuf, sizeof(numbuf), "%ld", (long)vunfix(component));
            seg = numbuf;
        } else if (vis_symbol(component)) {
            seg = sym_cstr(component);
        } else {
            buf[0] = '\0';
            return false;
        }
        size_t slen = strlen(seg);
        if (pos + slen + 2 < cap) {
            if (pos > 0) buf[pos++] = '/';
            memcpy(buf + pos, seg, slen);
            pos += slen;
        }
    }
    buf[pos] = '\0';
    return true;
}

/* Convert (curry json) -> "curry/json" */
static void name_to_path(val_t name, char *buf, size_t cap) {
    if (name_to_path_try(name, buf, cap)) return;
    /* Anything else (bignum, string, boolean, ...) is not a valid
     * R7RS library-name component (identifier or exact non-negative
     * integer) — sym_cstr()/as_sym() assume a symbol object and would
     * misinterpret this value's header, so raise a clear error instead of
     * reading garbage or crashing. */
    scm_raise(V_FALSE, "invalid library name component (expected an identifier or exact integer)");
}

/* ---- C extension API ---- */

struct CurryVM {
    val_t env;
};

CurryVM *curry_vm_new(val_t module_env) {
    CurryVM *vm = (CurryVM *)gc_alloc(sizeof(CurryVM));
    vm->env = module_env;
    return vm;
}

val_t curry_vm_env(CurryVM *vm) { return vm->env; }

void curry_define_fn(CurryVM *vm, const char *name, CurryFn fn,
                     int min_args, int max_args, void *ud) {
    Primitive *p = CURRY_NEW(Primitive);
    p->hdr.type  = T_PRIMITIVE; p->hdr.flags = 0;
    p->name      = name;
    p->min_args  = min_args;
    p->max_args  = max_args;
    p->fn        = fn;
    p->ud        = ud;
    env_define(vm->env, sym_intern_cstr(name), vptr(p));
}

void curry_define_val(CurryVM *vm, const char *name, val_t value) {
    env_define(vm->env, sym_intern_cstr(name), value);
}

/* ---- Module allocation ---- */

/* has_exports = false means "no export list" — every binding in mod_env is
 * importable (C modules, plain .scm files loaded without define-library, and
 * always-on builtin module aliases). has_exports = true means only the
 * symbols in `exports` are importable. */
static Module *make_module(val_t name, val_t mod_env, val_t exports,
                            bool has_exports, void *dl_handle) {
    Module *mod = CURRY_NEW(Module);
    mod->hdr.type    = T_MODULE; mod->hdr.flags = 0;
    mod->name        = name;
    mod->env         = as_env(mod_env);
    mod->exports     = exports;
    mod->has_exports = has_exports;
    mod->dl_handle   = dl_handle;
    return mod;
}

/* ---- Load a C extension .so ---- */

static Module *load_c_module(val_t name, const char *so_path) {
    /* Probe silently first — missing file is normal (we fall back to .scm). */
    if (access(so_path, F_OK) != 0) return NULL;

    void *handle = dlopen(so_path, RTLD_LAZY | RTLD_LOCAL);
    if (!handle) {
        /* File exists but failed to load — that IS worth reporting. */
        fprintf(stderr, "modules: dlopen failed: %s\n", dlerror());
        return NULL;
    }

    CurryModuleInitFn init_fn = (CurryModuleInitFn)dlsym(handle, "curry_module_init");
    if (!init_fn) {
        fprintf(stderr, "modules: no curry_module_init in %s\n", so_path);
        dlclose(handle);
        return NULL;
    }

    val_t mod_env = env_new_root();
    CurryVM *vm = curry_vm_new(mod_env);
    /* Its globals may hold values. A function pointer copied to a data
     * pointer: POSIX makes them the same size (dlsym relies on it). */
    void *init_addr;
    memcpy(&init_addr, &init_fn, sizeof init_addr);
    gc_add_image_of(init_addr);
    init_fn(vm);

    return make_module(name, mod_env, V_NIL, false, handle);
}

/* ---- Library caches (expander piece 4) ---- */

/* A library file loaded from source records what its load does, so that the
 * next load can replay it from the cache (scc.h) without reading, expanding
 * or compiling: each library it defines, the library's export and import
 * declarations, the names its body defines (#557), and each unit compiled
 * for it, in order. One record per file load in progress on this thread,
 * innermost first. A load that does something the plan cannot replay (an
 * include, a define-library that is not one of the file's own forms) is
 * not cached. */
typedef struct LibRec {
    struct LibRec *outer;
    val_t steps;      /* in reverse */
    val_t envs;       /* in reverse: the file's own frame last */
    int   n_envs;
    val_t mod_env;    /* the file's own frame */
    val_t cur_env;    /* where units are compiled now: mod_env, or a library's */
    bool  direct;     /* the next modules_define_library is a form of the file */
    bool  broken;
    val_t mods;       /* the modules the file defined (MOD_ORIGIN_PENDING) */
} LibRec;
static CURRY_THREAD_LOCAL LibRec *g_librec;   /* gc-ok: the record is in load_scheme_module's frame */

/* The steps of a plan, besides units (pairs (chunk . form)): lists headed by
 * one of these fixnums. */
enum { LSTEP_LIB, LSTEP_EXPORT, LSTEP_IMPORT, LSTEP_NOTE, LSTEP_END, LSTEP_LOAD };

/* The record that units compiled for env, a library being recorded, go to. */
static LibRec *rec_for(val_t env) {
    LibRec *r = g_librec;
    return r && !r->broken && r->cur_env == env ? r : NULL;
}

static void rec_step(val_t env, int tag, val_t rest) {
    LibRec *r = rec_for(env);
    if (r) r->steps = scm_cons(scm_cons(vfix(tag), rest), r->steps);
}

/* vm_eval, and the unit recorded if env is being recorded. */
static val_t lib_eval(val_t form, val_t env) {
    LibRec *r = rec_for(env);
    if (!r) return vm_eval(form, env);
    val_t cl = vm_compile_in(form, env);
    r->steps = scm_cons(scm_cons(vptr(as_bcclosure(cl)->chunk), form), r->steps);
    vm_push(cl);
    return vm_run(as_bcclosure(cl), 0);
}

/* The start of a library's definition: the recording of the file in
 * progress follows it if this is one of the file's own forms, else the file
 * is not cached. Returns whether it is recorded. */
static bool rec_library_start(val_t name, val_t lib_env) {
    LibRec *r = g_librec;
    if (!r) return false;
    bool own = r->direct && !r->broken && r->cur_env == r->mod_env;
    r->direct = false;
    if (!own) { r->broken = true; return false; }
    r->envs = scm_cons(lib_env, r->envs);
    int k = r->n_envs++;
    r->steps = scm_cons(scm_cons(vfix(LSTEP_LIB), scm_cons(vfix(k), name)), r->steps);
    r->cur_env = lib_env;
    return true;
}

static void rec_library_end(bool recorded, val_t lib_env) {
    LibRec *r = g_librec;
    if (!recorded || !r || r->cur_env != lib_env) return;
    r->steps = scm_cons(scm_cons(vfix(LSTEP_END), V_NIL), r->steps);
    r->cur_env = r->mod_env;
}

static Module *register_library(val_t name_list, val_t mod_env, val_t exports, bool has_exports);

/* Where a module came from (object.h's Module.origin), set once its file's
 * dependencies are known: an importer compiled later notes them. */
static void set_origin(Module *m, SccDepSet *deps, const char *file) {
    if (deps && file) { m->scc_deps = deps; m->file = (char *)file; }
    __atomic_store_n(&m->origin, deps && file ? MOD_ORIGIN_FILE : MOD_ORIGIN_OTHER, __ATOMIC_RELEASE);
}

/* m came from the file its name finds now: an import of the name in a later
 * run loads that file. One that another file defined (a second library in
 * a file) is not found by its name. */
static bool module_is_named_file(Module *m, val_t name) {
    char base[256], found[PATH_MAX];
    if (!m->file || !name_to_path_try(name, base, sizeof base)) return false;
    return modules_find_file(base, found) && strcmp(found, m->file) == 0;
}

/* The library an import spec names, inside its only, except, prefix and
 * rename filters; V_FALSE if it is malformed. */
static val_t import_spec_library(val_t spec) {
    for (int depth = 0; depth < 64 && vis_pair(spec); depth++) {
        val_t h = vcar(spec);
        if ((h == S_ONLY || h == S_EXCEPT || h == S_PREFIX || h == S_RENAME || h == S_LIBRARY)
            && vis_pair(vcdr(spec)) && vis_pair(vcar(vcdr(spec))))
            spec = vcar(vcdr(spec));
        else
            return spec;
    }
    return V_FALSE;
}

/* A library just defined: one of the file's own, recorded, or else one
 * whose dependencies are not known. */
static void rec_library_module(bool recorded, Module *m) {
    LibRec *r = g_librec;
    if (recorded && r) {
        m->owner = r;
        __atomic_store_n(&m->origin, MOD_ORIGIN_PENDING, __ATOMIC_RELEASE);
        r->mods = scm_cons(vptr(m), r->mods);
    } else {
        set_origin(m, NULL, NULL);
    }
}

/* An import found m loaded: the code compiled now depends on what m's
 * definition depended on. */
/* The file whose cache this thread is replaying, if no source compile has
 * started inside the replay: an import of one of its own libraries (a
 * second library in the file importing the first) is in its dependencies
 * already. */
static CURRY_THREAD_LOCAL const char *g_replay_file;   /* gc-ok: malloc'd, kept by the modules */

static void note_import_origin(Module *m, val_t name) {
    if (!scc_deps_active()) return;
    if (m->file && g_replay_file && strcmp(m->file, g_replay_file) == 0) return;
    switch (__atomic_load_n(&m->origin, __ATOMIC_ACQUIRE)) {
    case MOD_ORIGIN_FILE:
        /* a later run that replays the import loads the file the name finds */
        if (!module_is_named_file(m, name)) { scc_deps_break(); break; }
        scc_deps_renote(m->scc_deps);
        break;
    case MOD_ORIGIN_PENDING:
        /* one of the file being loaded now: its file is in the list already */
        if (g_librec && m->owner == (void *)g_librec) break;
        scc_deps_break();
        break;
    case MOD_ORIGIN_OTHER:
        scc_deps_break();
        break;
    default:   /* built in, or a C module */
        break;
    }
}

/* The plan a cache gave, checked before any of it runs: every step one
 * that replay_plan knows, with arguments of the kinds it uses. */
static bool plan_ok(val_t envs, val_t plan) {
    long n_envs = scm_list_length(envs);
    bool in_lib = false;
    if (n_envs < 1 || scm_list_length(plan) < 0) return false;
    for (val_t p = plan; vis_pair(p); p = vcdr(p)) {
        val_t st = vcar(p);
        if (vis_type(st, T_CHUNK)) {
            if (vunptr(Chunk, st)->upval_count != 0) return false;   /* run with none */
            continue;
        }
        if (!vis_pair(st)) return false;
        if (vcar(st) == V_FALSE) continue;   /* a unit kept as source */
        if (!vis_fixnum(vcar(st))) return false;
        val_t a = vcdr(st);
        switch (vunfix(vcar(st))) {
        case LSTEP_LIB:
            if (in_lib || !vis_pair(a) || !vis_fixnum(vcar(a))
                || vunfix(vcar(a)) < 1 || vunfix(vcar(a)) >= n_envs) return false;
            in_lib = true;
            break;
        case LSTEP_EXPORT:
            if (!in_lib || scm_list_length(a) < 0) return false;
            break;
        case LSTEP_IMPORT:
            if (!in_lib) return false;
            break;
        case LSTEP_NOTE:
            if (!in_lib || scm_list_length(a) < 0) return false;
            for (val_t q = a; vis_pair(q); q = vcdr(q))
                if (!vis_symbol(vcar(q))) return false;
            break;
        case LSTEP_END:
            if (!in_lib) return false;
            in_lib = false;
            break;
        case LSTEP_LOAD:
            if (!vis_pair(a)) return false;
            break;
        default:
            return false;
        }
    }
    return !in_lib;
}

/* Every library the plan imports that is loaded already is the one the
 * cache was compiled with: the file its name finds. One that a program or
 * eval defined under that name, or that a file still loading defines, has
 * other macros. (One not loaded yet is loaded by the replay, from the file
 * the dependency check found unchanged.) */
static bool plan_imports_ok(val_t plan) {
    for (val_t p = plan; vis_pair(p); p = vcdr(p)) {
        val_t st = vcar(p);
        if (!vis_pair(st) || vcar(st) != vfix(LSTEP_IMPORT)) continue;
        val_t name = import_spec_library(vcdr(st));
        if (name == V_FALSE) return false;
        Module *m = registry_lookup(name);
        if (!m) continue;
        switch (__atomic_load_n(&m->origin, __ATOMIC_ACQUIRE)) {
        case MOD_ORIGIN_FILE:
            if (!module_is_named_file(m, name)) return false;
            break;
        case MOD_ORIGIN_PENDING:
        case MOD_ORIGIN_OTHER:
            return false;
        default:
            break;
        }
    }
    return true;
}

/* Each library a cache depended on, directly or through another library
 * (whose macros its code may hold), that is loaded already came from the
 * file the cache was compiled against: a program can define a library
 * under the name of a file library, and a file still loading has not
 * finished defining its own. */
static bool dep_lib_ok(const char *lib, const char *path, void *ud) {
    (void)ud;
    char base[256];
    Module *m = NULL;
    pthread_rwlock_rdlock(&module_registry_lock);
    for (ModuleEntry *e = registry; e && !m; e = e->next)
        /* a name with no path (an R6RS version, a string) has no file, and
         * no dependency names it */
        if (name_to_path_try(e->name, base, sizeof base) && strcmp(base, lib) == 0)
            m = e->module;
    pthread_rwlock_unlock(&module_registry_lock);
    if (!m) return true;   /* the replay loads it, from the file found unchanged */
    switch (__atomic_load_n(&m->origin, __ATOMIC_ACQUIRE)) {
    case MOD_ORIGIN_BUILTIN: return true;
    case MOD_ORIGIN_FILE:    return path && m->file && strcmp(m->file, path) == 0;
    default:                 return false;
    }
}

typedef struct { int mark; LibRec *rec; const char *replay; } ReplayCleanup;
static void replay_cleanup(void *arg) {
    ReplayCleanup *rc = arg;
    g_librec = rc->rec;
    g_replay_file = rc->replay;
    load_dir_release(rc->mark);
}

/* Do again what loading the file did, from its cache. */
static void replay_plan(const char *path, val_t envs, val_t plan,
                        SccDepSet *deps, const char *file) {
    val_t mod_env = vcar(envs);
    val_t env = mod_env, name = V_FALSE, exports = V_NIL;
    bool has_exports = false;
    /* as a load from source: a relative path in code that runs now (a load)
     * is the file's directory's */
    /* what the replay does is not part of a compile that imports the
     * library (a LSTEP_LOAD would otherwise be recorded there too) */
    ReplayCleanup rc = { load_dir_mark(), g_librec, g_replay_file };
    g_librec = NULL;
    g_replay_file = file;
    load_push_dir(path);
    WindFrame *wf = wind_push_cleanup(replay_cleanup, &rc);
    for (val_t p = plan; vis_pair(p); p = vcdr(p)) {
        val_t st = vcar(p);
        if (vis_type(st, T_CHUNK)) {
            Chunk *c = vunptr(Chunk, st);
            chunk_set_source_name_recursive(c, path);
            /* in the callee slot, as vm_eval does: a load runs inside running
             * code, and the frame's return takes the slot off */
            BcClosure *cl = vm_make_closure(c, 0);
            vm_push(vptr(cl));
            vm_run(cl, 0);
            continue;
        }
        if (vcar(st) == V_FALSE) { vm_eval(vcdr(st), env); continue; }
        val_t a = vcdr(st);
        switch (vunfix(vcar(st))) {
        case LSTEP_LIB:
            env = scm_list_ref(envs, vunfix(vcar(a)));
            name = vcdr(a);
            exports = V_NIL;
            has_exports = false;
            break;
        case LSTEP_EXPORT:   /* as define_library_clause */
            has_exports = true;
            for (; vis_pair(a); a = vcdr(a)) exports = scm_cons(vcar(a), exports);
            break;
        case LSTEP_IMPORT:
            modules_import(a, env);
            break;
        case LSTEP_NOTE:
            for (; vis_pair(a); a = vcdr(a)) compiler_note_defined_name(env, vcar(a));
            break;
        case LSTEP_END: {
            /* its dependencies are the cache's, known already: a second
             * library of the file that imports it notes them */
            Module *m = register_library(name, env, exports, has_exports);
            set_origin(m, deps, file);
            env = mod_env;
            break;
        }
        case LSTEP_LOAD:   /* as cond-expand's (library X) did when it compiled */
            (void)modules_available(a);
            break;
        }
    }
    wind_pop_cleanup(wf);
}

/* ---- Load a Scheme .sld / .scm library file ---- */

typedef struct { LoadCleanup lc; LibRec *rec; SccDepFrame *fr; SccKey *key; const char *replay; } ModLoadCleanup;
static void mod_load_cleanup(void *arg) {
    ModLoadCleanup *m = arg;
    /* a load that raised: what it defined has no known dependencies */
    for (val_t p = m->rec->mods; vis_pair(p); p = vcdr(p)) {
        Module *mod = vunptr(Module, vcar(p));
        if (__atomic_load_n(&mod->origin, __ATOMIC_ACQUIRE) == MOD_ORIGIN_PENDING) set_origin(mod, NULL, NULL);
    }
    g_librec = m->rec->outer;
    g_replay_file = m->replay;
    scc_deps_pop(m->fr);
    scc_key_free(m->key);
    load_cleanup(&m->lc);
}

static Module *load_scheme_module(val_t name, const char *lib_path,
                                  const char *path) {
    val_t mod_env = env_extend(GLOBAL_ENV);
    {
        val_t envs = V_NIL, plan = V_NIL;
        SccDepSet *deps = NULL;
        if (scc_lib_load(path, mod_env, &envs, &plan, &deps)) {
            if (plan_ok(envs, plan) && plan_imports_ok(plan)
                && scc_deps_each_lib(deps, dep_lib_ok, NULL)) {
                /* the real path, as the dependencies and modules_find_file
                 * give it; kept by the modules for good */
                char *file = realpath(path, NULL);
                replay_plan(path, envs, plan, file ? deps : NULL, file);
                Module *fm = make_module(name, mod_env, V_NIL, false, NULL);
                set_origin(fm, file ? deps : NULL, file);
                return fm;
            }
            scc_deps_free(deps);
        }
    }
    /* taken before the file is read (as a program's, #589) */
    SccKey key = scc_lib_key(path);
    val_t port = port_open_file(path, PORT_INPUT);
    if (vis_false(port)) { scc_key_free(&key); return NULL; }
    SccDepFrame *fr = scc_deps_push();
    scc_note_dep(lib_path, path, fileno(as_port(port)->u.fp));   /* #859 */
    scc_lib_count_compiled();

    LibRec rec = { g_librec, V_NIL, scm_cons(mod_env, V_NIL), 1, mod_env, mod_env,
                   false, !key.ok || !fr, V_NIL };
    g_librec = &rec;

    /* A second, independent file-reading loop from scm_load's own (see
     * that function's header comment in runtime.c) -- (include ...)
     * declarations inside this file's own define-library body are
     * reached from here, so this needs the same mark/release around its
     * read/eval loop for those to resolve relative to *this* file's
     * directory rather than the process's cwd, and the same
     * exception-safe release-then-reraise on error (SCM_PROTECT) so a
     * module that fails to load partway through doesn't leave stale
     * directory-context entries behind to corrupt a later, unrelated
     * load if the error is caught and execution continues. The cleanup
     * also ends the recording and pops the dependency frame. */
    ModLoadCleanup mc = { { load_dir_mark(), port }, &rec, fr, &key, g_replay_file };
    g_replay_file = NULL;   /* this compile notes every import */
    load_push_dir(path);
    WindFrame *wf = wind_push_cleanup(mod_load_cleanup, &mc);
    {
        val_t v;
        while (!vis_eof((v = scm_read_source(port)))) {
            if (vis_pair(v) && (vcar(v) == S_DEFINE_LIBRARY || vcar(v) == S_LIBRARY)) {
                /* as the compiler would: OP_MODULE_FORM, the form as read */
                rec.direct = true;
                modules_eval_form(v, mod_env);
                rec.direct = false;
            } else {
                lib_eval(v, mod_env);
            }
        }
    }
    /* Not cached if it used datum labels: .scc does not keep shared
     * structure (as for a program, main.c). */
    if (!rec.broken && !(as_port(port)->flags & PORT_HAS_LABELS)) {
        val_t envs = V_NIL, plan = V_NIL;
        for (val_t e = rec.envs; vis_pair(e); e = vcdr(e)) envs = scm_cons(vcar(e), envs);
        for (val_t s = rec.steps; vis_pair(s); s = vcdr(s)) plan = scm_cons(vcar(s), plan);
        scc_lib_write(&key, fr, envs, plan);
    }
    /* the file's dependencies, for code compiled later that imports what it
     * defined */
    SccDepSet *deps = scc_deps_snapshot(fr);
    char *file = deps ? realpath(path, NULL) : NULL;   /* as above */
    Module *fm = make_module(name, mod_env, V_NIL, false, NULL);
    set_origin(fm, deps, file);
    for (val_t p = rec.mods; vis_pair(p); p = vcdr(p)) set_origin(vunptr(Module, vcar(p)), deps, file);
    wind_pop_cleanup(wf);   /* frees the key */

    return fm;
}

/* Strip R6RS (for lib phase ...) wrapper from an import spec. */
static val_t strip_for(val_t spec) {
    if (vis_pair(spec) && vcar(spec) == S_FOR)
        return vcadr(spec);
    return spec;
}


/* ---- Public API ---- */

/* #526: the procedures the compiler's desugarings call (case calls memv,
 * quasiquote cons/list/append, define-algebra sym-expr), under %-names of
 * their own, so a user binding of the plain name -- a local variable named
 * cons, a program's own memv -- cannot change what they call. Together with
 * the core fallback for %-names in the VM's global load (vm.c), a library
 * can use these forms without importing anything. */
static void define_internal_aliases(void) {
    static const char *names[] = { "memv", "cons", "list", "append", "list->vector", "sym-expr", "sym-var", "raise", NULL };
    char buf[64];
    for (int i = 0; names[i]; i++) {
        val_t v = env_lookup_or_false(GLOBAL_ENV, sym_intern_cstr(names[i]));
        if (v == V_FALSE) continue;
        snprintf(buf, sizeof(buf), "%%%s", names[i]);
        env_define(GLOBAL_ENV, sym_intern_cstr(buf), v);
    }
}

/* #533: the core bindings, copied out of GLOBAL_ENV at the end of startup.
 * Set once, before any user code or second thread runs, and never again. */
static EnvFrame *core_frame = NULL;

/* #526: the procedures the compiler's desugarings call by name. A global load
 * of one of these that the target frames do not bind falls back to the core
 * (vm.c). A closed list, not every %-name: the core also holds %ffi-*,
 * %define-global!, %object-id and other internals that code which imported
 * nothing must not reach. %define-global! is left out on purpose (it writes
 * GLOBAL_ENV); define-algebra with a computed name needs it imported. */
static const char *desugar_names[] = {
    "%memv", "%cons", "%list", "%append", "%list->vector", "%unsyntax-splicing-list", "%sym-expr", "%sym-expr-list", "%sym-var",
    "%parameterize", "%with-assumptions",
    "%define-syntax-in!",   /* not %define-syntax!: it writes GLOBAL_ENV */
    "%syntax-not-compiled-here?",   /* #987: compile_define_syntax */
    "%case-lambda-pick",            /* expand/derived.c: case-lambda */
    "%expander-transformer",   /* expand.c: a procedural macro's definition */
    "%form-alias",             /* expand.c: (define-syntax my-if if) */
    "%delay-promise", "%delay-force-promise", "%raise",
    "%make-record-type", "%rtd-set-constructor!", "%rtd-set-predicate!",
    "%rtd-set-accessor!", "%rtd-set-mutator!",
    "%record-ctor", "%record-ctor-apply", "%record-pred?", "%record-ref", "%record-set!",   /* record_type.c */
    "%define-algebra!", "%define-rule!", "%raise-deferred-error",
    NULL
};
#define DESUGAR_NAMES_MAX (sizeof(desugar_names) / sizeof(desugar_names[0]))
static val_t desugar_syms[DESUGAR_NAMES_MAX];
static int   desugar_count = 0;

static void init_desugar_names(void) {
    if (desugar_count) return;
    for (size_t i = 0; desugar_names[i]; i++)
        desugar_syms[desugar_count++] = sym_intern_cstr(desugar_names[i]);
}

bool modules_env_is_shared_root(val_t env) {
    return env == GLOBAL_ENV || (core_frame && as_env(env) == core_frame);
}

/* The core slot of sym when sym is one of the desugaring names above,
 * else NULL. The core frame, or GLOBAL_ENV before sealing. */
val_t *modules_core_slot(val_t sym, uint32_t *ver) {
    bool listed = false;
    for (int i = 0; i < desugar_count; i++)
        if (desugar_syms[i] == sym) { listed = true; break; }
    if (!listed) return NULL;
    return frame_lookup_versioned(core_frame ? core_frame : as_env(GLOBAL_ENV), sym, ver);
}

void modules_init(void) {
    /* Add search dir relative to executable (handles build-tree and install) */
#if defined(__linux__) || defined(__APPLE__)
    {
        char exe[PATH_MAX], dir[PATH_MAX];
        bool got_exe = false;

#  ifdef __linux__
        ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
        if (n > 0) { exe[n] = '\0'; got_exe = true; }
#  endif
#  ifdef __APPLE__
        uint32_t sz = sizeof(exe);
        if (_NSGetExecutablePath(exe, &sz) == 0) got_exe = true;
#  endif

        if (got_exe) {
            char *slash = strrchr(exe, '/');
            if (slash) {
                *slash = '\0';
                snprintf(dir, sizeof(dir), "%s/mods", exe);
                add_search_dir(dir);
                snprintf(dir, sizeof(dir), "%s/../lib/curry/modules", exe);
                add_search_dir(dir);
            }
        }
    }
#endif
    const char *env_path = getenv("CURRY_MODULE_PATH");
    if (env_path) {
        char *copy = strdup(env_path);
        char *tok  = strtok(copy, ":");
        while (tok) { add_search_dir(tok); tok = strtok(NULL, ":"); }
        /* Note: copy is not freed (intentional - small leak, lives forever) */
    }

    /* Register built-in (scheme base) */
    extern void builtins_register(val_t env);
    builtins_register(GLOBAL_ENV);
    define_internal_aliases();
    init_desugar_names();

    /* Register all R7RS standard library names as aliases for the global env.
     * Everything lives in one flat namespace, so (scheme base), (scheme inexact),
     * (scheme write), etc. all expose the same bindings.
     *
     * Not (scheme case-lambda): case-lambda is a core form (#866), but the
     * library (lib/curry/modules/scheme/case-lambda.sld) exports a macro of
     * its own, so that an import can rename or prefix it. */
    static const char *scheme_libs[] = {
        "base", "char", "complex", "cxr",
        "eval", "file", "inexact", "lazy", "load",
        "process-context", "r5rs", "read", "repl", "time", "write",
        NULL
    };
    val_t scheme_sym = sym_intern_cstr("scheme");
    for (int i = 0; scheme_libs[i]; i++) {
        val_t name = scm_cons(scheme_sym,
                        scm_cons(sym_intern_cstr(scheme_libs[i]), V_NIL));
        modules_register_builtin(name, GLOBAL_ENV);
    }

    /* Register R6RS (rnrs) and sub-libraries as aliases for the global env.
     * R6RS procedures are almost identical to R7RS; aliasing to global env
     * covers the vast majority of (rnrs) usage. */
    val_t rnrs_sym = sym_intern_cstr("rnrs");
    /* (rnrs) itself */
    modules_register_builtin(scm_cons(rnrs_sym, V_NIL), GLOBAL_ENV);
    /* Two-segment (rnrs X) names */
    static const char *rnrs2[] = {
        "base", "bytevectors", "conditions", "control", "eval",
        "exceptions", "files", "hashtables", "lists", "programs",
        "r5rs", "sorting", "unicode",
        NULL
    };
    for (int i = 0; rnrs2[i]; i++) {
        val_t name = scm_cons(rnrs_sym,
                        scm_cons(sym_intern_cstr(rnrs2[i]), V_NIL));
        modules_register_builtin(name, GLOBAL_ENV);
    }
    /* Three-segment (rnrs X Y) names */
    static const struct { const char *a; const char *b; } rnrs3[] = {
        {"arithmetic", "bitwise"}, {"arithmetic", "fixnums"}, {"arithmetic", "flonums"},
        {"io",         "ports"},   {"io",         "simple"},
        {"mutable",    "pairs"},   {"mutable",    "strings"},
        {"records",    "procedural"}, {"records", "syntactic"}, {"records", "inspection"},
        {NULL, NULL}
    };
    for (int i = 0; rnrs3[i].a; i++) {
        val_t name = scm_cons(rnrs_sym,
                        scm_cons(sym_intern_cstr(rnrs3[i].a),
                        scm_cons(sym_intern_cstr(rnrs3[i].b), V_NIL)));
        modules_register_builtin(name, GLOBAL_ENV);
    }
}

/* Shared by modules_load (raises on failure) and modules_available (used by
 * cond-expand's `(library <name>)` feature requirement, which needs a
 * side-effect-free-on-failure probe rather than a longjmp) -- same registry
 * lookup + on-disk search, just returns NULL instead of raising when nothing
 * is found. A successful probe does register the module, same as a real
 * import would; that's fine (idempotent, and "available" conventionally
 * means "importable right now" in other R7RS implementations too). */
static Module *modules_try_load(val_t name_list) {
    Module *mod = registry_lookup(name_list);
    if (mod) { note_import_origin(mod, name_list); return mod; }

    char path_base[256];
    name_to_path(name_list, path_base, sizeof(path_base));

    /* Try each search dir */
    for (int i = 0; i < num_search_dirs; i++) {
        char full[512];

        /* Try .so first */
        snprintf(full, sizeof(full), "%s/%s.so", search_dirs[i], path_base);
        mod = load_c_module(name_list, full);
        if (mod) {
            /* Issue #149: two actors racing to first-import the same
             * not-yet-loaded C module can both see registry_lookup return
             * NULL above and both proceed to load_c_module -- each doing
             * its own dlopen + curry_module_init, independently. Without
             * this re-check (the exact same pattern the .sld/.scm branch
             * below already uses, for a same-load rather than cross-actor
             * reason -- a define-library body self-registering during its
             * own load), whichever registry_insert ran last would win as
             * the identity every FUTURE lookup resolves to, while each
             * racing importer still kept and used the Module* it
             * personally created, leaving them bound to two different
             * "singleton" instances. This doesn't undo curry_module_init
             * having run twice if the race was already lost by the time
             * we get here (that side effect already happened, and is a
             * known, accepted consequence -- same as the .sld/.scm path's
             * duplicate-load tolerance), but it does make every actor
             * converge on the SAME Module* going forward. */
            Module *self_reg = registry_lookup(name_list);
            if (self_reg) return self_reg;
            registry_insert(name_list, mod);
            return mod;
        }

        /* Try .dylib (macOS) */
        snprintf(full, sizeof(full), "%s/%s.dylib", search_dirs[i], path_base);
        mod = load_c_module(name_list, full);
        if (mod) {
            /* Same reasoning as the .so branch just above. */
            Module *self_reg = registry_lookup(name_list);
            if (self_reg) return self_reg;
            registry_insert(name_list, mod);
            return mod;
        }

        /* Try .sld (Scheme library definition) */
        snprintf(full, sizeof(full), "%s/%s.sld", search_dirs[i], path_base);
        mod = load_scheme_module(name_list, path_base, full);
        if (mod) {
            /* Prefer self-registration: if the file contained (library ...) or
             * (define-library ...), those forms already registered the module
             * under the correct env.  Don't overwrite with the file-level wrapper. */
            Module *self_reg = registry_lookup(name_list);
            if (self_reg) return self_reg;
            registry_insert(name_list, mod);
            return mod;
        }

        /* Try .scm */
        snprintf(full, sizeof(full), "%s/%s.scm", search_dirs[i], path_base);
        mod = load_scheme_module(name_list, path_base, full);
        if (mod) {
            Module *self_reg = registry_lookup(name_list);
            if (self_reg) return self_reg;
            registry_insert(name_list, mod);
            return mod;
        }
    }

    /* #859: code compiled now may depend on its absence (cond-expand's
     * (library ...), or an import that a guard catches). */
    scc_note_absent(path_base);
    return NULL;
}

val_t modules_load(val_t name_list) {
    Module *mod = modules_try_load(name_list);
    if (mod) return vptr(mod);

    char path_base[256];
    name_to_path(name_list, path_base, sizeof(path_base));
    scm_raise_code(EC_MODULE_NOT_FOUND, "module not found: %s", path_base);
}

bool modules_find_file(const char *lib_path, char *out) {
    /* The same files, in the same order, as modules_try_load tries. */
    static const char *const exts[] = { "so", "dylib", "sld", "scm" };
    for (int i = 0; i < num_search_dirs; i++) {
        for (size_t e = 0; e < sizeof exts / sizeof exts[0]; e++) {
            char full[512];
            int n = snprintf(full, sizeof(full), "%s/%s.%s",
                             search_dirs[i], lib_path, exts[e]);
            if (n < 0 || (size_t)n >= sizeof(full)) continue;
            struct stat st;
            if (stat(full, &st) == 0 && S_ISREG(st.st_mode))
                return realpath(full, out) != NULL;
        }
    }
    return false;
}

/* (library <name>) feature requirement inside cond-expand -- true iff
 * name_list would successfully modules_load() right now.
 *
 * A library whose file exists but which imports one that does not (a Scheme
 * library over a C module that was not built) is not available either (#918).
 * Any other error is a fault in the library: hiding it would only make the
 * program choose the wrong clause, so it goes on to the caller. */
bool modules_available(val_t name_list) {
    Module *volatile mod = NULL;
    ExnHandler h;
    SCM_PROTECT(h, mod = modules_try_load(name_list), {
        if (!vis_error(h.exn) || as_err(h.exn)->code != EC_MODULE_NOT_FOUND)
            scm_raise_val(h.exn);
    });
    /* cond-expand's (library X) loads X: the file being recorded loads it
     * again when its cache is replayed, at the same point */
    LibRec *r = g_librec;
    if (mod && r && !r->broken)
        r->steps = scm_cons(scm_cons(vfix(LSTEP_LOAD), name_list), r->steps);
    return mod != NULL;
}

/* Apply an importer's filter (only/except/rename/prefix) to one binding and,
 * if it survives, define it in the importing env. orig_sym is the module's
 * own name for the binding (used for the Akkadian/cuneiform alias lookup
 * below, which keys off canonical names, not import-side renames/prefixes). */
/* keep_existing (#533): a built-in library ((scheme base), (rnrs), ...)
 * never replaces a name the importing frame already binds. At top level that
 * keeps the program's own definitions (an import of (scheme base) there, or
 * at the top of a loaded file, did nothing before the core frame existed);
 * in a library it keeps an SRFI's own definitions whatever the order of the
 * imports, since every (scheme X) alias exports the whole core. */
static bool define_import(val_t env, val_t sym, val_t val, bool keep_existing) {
    if (keep_existing && frame_lookup(as_env(env), sym)) return false;
    env_define(env, sym, val);
    return true;
}

/* The same for a binding of another environment, bound as it is: the importer
 * shares the exporter's cell (closed-units note, 3.2), through a shared binding
 * it cannot assign. A library that assigns its own exported variable is seen by
 * its importers, as R7RS requires. */
static bool define_import_shared(val_t env, val_t sym, val_t *slot, bool keep_existing) {
    if (keep_existing && frame_lookup(as_env(env), sym)) return false;
    frame_bind_shared(as_env(env), sym, slot);
    return true;
}

/* An import set is a library name, or only/except/rename/prefix applied to
 * another import set, to any depth (R7RS 5.2): (rename (only (scheme base)
 * car cdr) (car kar)) (#781). */
static bool is_import_filter(val_t spec) {
    return vis_pair(spec) && (vcar(spec) == S_ONLY || vcar(spec) == S_EXCEPT ||
                              vcar(spec) == S_RENAME || vcar(spec) == S_PREFIX);
}

/* The library name at the bottom of an import set. */
static val_t import_base_name(val_t spec) {
    while (is_import_filter(spec)) {
        if (!vis_pair(vcdr(spec))) scm_raise(V_FALSE, "import: ill-formed import set");
        spec = vcadr(spec);
    }
    return spec;
}

/* Whether `filter` is one of the layers of the import set. */
static bool import_has_filter(val_t spec, val_t filter) {
    for (; is_import_filter(spec) && vis_pair(vcdr(spec)); spec = vcadr(spec))
        if (vcar(spec) == filter) return true;
    return false;
}

/* The name orig_sym is bound to in the importer after the spec's filters
 * (the innermost first), or V_FALSE when a filter leaves it out. */
static val_t import_local_name(val_t orig_sym, val_t spec, val_t filter) {
    val_t sym = orig_sym;

    if (filter != V_FALSE && vis_pair(vcdr(spec)) && is_import_filter(vcadr(spec))) {
        val_t inner = vcadr(spec);
        sym = import_local_name(orig_sym, inner, vcar(inner));
        if (sym == V_FALSE) return V_FALSE;
    }

    if (filter == S_ONLY) {
        /* (only name sym...) */
        val_t syms = vcddr(spec);
        bool found = false;
        while (vis_pair(syms)) { if (vcar(syms) == sym) { found = true; break; } syms = vcdr(syms); }
        if (!found) return V_FALSE;
    } else if (filter == S_EXCEPT) {
        /* (except name sym...) */
        val_t syms = vcddr(spec);
        bool found = false;
        while (vis_pair(syms)) { if (vcar(syms) == sym) { found = true; break; } syms = vcdr(syms); }
        if (found) return V_FALSE;
    } else if (filter == S_RENAME) {
        /* (rename name (old new)...) - translate sym */
        val_t renames = vcddr(spec);
        while (vis_pair(renames)) {
            val_t pair = vcar(renames);
            if (vcar(pair) == sym) { sym = vcadr(pair); break; }
            renames = vcdr(renames);
        }
    } else if (filter == S_PREFIX) {
        /* (prefix name pfx) */
        val_t pfx = vcaddr(spec);
        char buf[256];
        snprintf(buf, sizeof(buf), "%s%s", sym_cstr(pfx), sym_cstr(sym));
        sym = sym_intern_cstr(buf);
    }
    return sym;
}

/* A small map from symbol to value (open addressing on the symbol pointer),
 * for the aliases a core-frame import binds to the importer's own value. */
typedef struct { val_t *keys; val_t *vals; uint32_t cap; uint32_t shift; } SymMap;

/* Fibonacci hashing: the high bits of the product, which depend on every
 * bit of the pointer (the low bits would depend on its low bits only). */
static inline uint32_t symmap_slot(const SymMap *map, val_t sym) {
    return (uint32_t)(((uint64_t)sym * 0x9E3779B97F4A7C15ull) >> map->shift);
}

static val_t *symmap_find(const SymMap *map, val_t sym) {
    if (!map || !map->cap) return NULL;
    uint32_t h = symmap_slot(map, sym);
    while (map->keys[h]) {
        if (map->keys[h] == sym) return &map->vals[h];
        h = (h + 1) & (map->cap - 1);
    }
    return NULL;
}

static void symmap_put(SymMap *map, val_t sym, val_t val) {
    uint32_t h = symmap_slot(map, sym);
    while (map->keys[h]) {
        if (map->keys[h] == sym) { map->vals[h] = val; return; }
        h = (h + 1) & (map->cap - 1);
    }
    map->keys[h] = sym;
    map->vals[h] = val;
}

/* #533: before a core-frame import, the foreign-language forms of every
 * English name the importer already binds, each mapped to the importer's own
 * value for that name. The core frame holds these forms as names of their
 * own (builtins.c binds them at startup), so without this an importer that
 * defined car and then imported (scheme base) would keep its car but get the
 * core one under rēšum. Forms already bound are kept by keep_existing anyway
 * and are not added. */
static SymMap kept_alias_forms(val_t spec, val_t filter, val_t env) {
    SymMap set = { NULL, NULL, 0, 64 };
    int n = lang_pr_count();
    if (n <= 0) return set;
    uint32_t cap = 16, bits = 4;
    while (cap < (uint32_t)n * 2u * LANG_PR_MAX_FORMS) { cap <<= 1; bits++; }
    EnvFrame *f = as_env(env);
    for (int i = 0; i < n; i++) {
        val_t english, forms[LANG_PR_MAX_FORMS];
        int nforms = 0;
        if (!lang_pr_at(i, &english, forms, &nforms)) continue;
        val_t local = import_local_name(english, spec, filter);
        if (local == V_FALSE) continue;
        val_t *own = frame_lookup(f, local);
        if (!own) continue;
        val_t own_val = env_slot_load(own);
        for (int k = 0; k < nforms && k < LANG_PR_MAX_FORMS; k++) {
            val_t form = import_local_name(forms[k], spec, filter);
            if (form == V_FALSE || frame_lookup(f, form)) continue;
            if (!set.keys) {
                set.keys = (val_t *)gc_alloc_scratch(sizeof(val_t) * cap);
                set.vals = (val_t *)gc_alloc_scratch(sizeof(val_t) * cap);
                set.cap = cap;
                set.shift = 64 - bits;
            }
            symmap_put(&set, form, own_val);
        }
    }
    return set;
}

/* #557, #1024: an imported binding hides a form of its local name (when,
 * values, ...; see form_name_overridable in compiler.c) in the importing
 * environment as a definition of that name there would: if the library
 * itself defined the name, or if a rename or prefix put another binding
 * under the form's name. A binding that is the core one of that very name
 * (values re-exported as it is, or under an alias) leaves the form, which
 * compiles to the same thing faster. */
static void hide_imported_form(val_t env, val_t src_env, val_t orig_sym, val_t local,
                               val_t val) {
    if (!compiler_form_overridable(local)) return;
    if (compiler_name_defined_in(src_env, orig_sym)) {
        compiler_note_defined_name(env, local);
        return;
    }
    if (orig_sym == local) return;
    val_t *core = core_frame ? env_lookup_slot(vptr(core_frame), local) : NULL;
    if (core && env_slot_load(core) == val) return;
    compiler_note_defined_name(env, local);
}

static void import_binding(val_t orig_sym, val_t *src_slot, val_t spec, val_t filter, val_t env,
                           val_t src_env, bool keep_existing, const SymMap *kept_forms) {
    val_t val = env_slot_load(src_slot);
    val_t sym = import_local_name(orig_sym, spec, filter);
    if (sym == V_FALSE) return;
    if (keep_existing) {
        val_t *own = symmap_find(kept_forms, sym);
        if (own) { define_import(env, sym, *own, true); return; }
    }
    /* A name the spec lists itself -- in (only ...), or as the new name of a
     * (rename ...) clause -- is asked for, so it is defined even over an
     * existing one. Every other name of the library is kept as it is. */
    bool from_core = keep_existing;
    bool asked_for = import_has_filter(spec, S_ONLY) ||
                     (import_has_filter(spec, S_RENAME) && sym != orig_sym);
    if (!define_import_shared(env, sym, src_slot, keep_existing && !asked_for)) return;
    hide_imported_form(env, src_env, orig_sym, sym, val);
    /* The core frame holds the foreign-language forms as names of their own
     * (imported, filtered and kept like any other name above), so the alias
     * step below is only for other modules. But an (only ...) list names the
     * English names alone: a name it keeps brings its aliases with it, under
     * their own names, as for another module (#1053). They do not replace
     * a binding the importer has. */
    if (from_core) {
        if (!import_has_filter(spec, S_ONLY)) return;
        val_t forms[LANG_PR_MAX_FORMS];
        int nforms = lang_pr_lookup(orig_sym, forms, LANG_PR_MAX_FORMS);
        for (int f = 0; f < nforms; f++) {
            val_t *core = env_lookup_slot(vptr(core_frame), forms[f]);
            if (core && env_slot_load(core) == val) define_import_shared(env, forms[f], core, true);
        }
        return;
    }

    /* Foreign-language aliases (Akkadian and any other registered
     * language pack — see lang_registry.h): builtins.c's own startup
     * loop only ever sees names already bound in the global env at that
     * point (see the comment on that loop) — it never sees names that
     * live only inside a module's own environment until something
     * imports them, which is now. Alias under the module's ORIGINAL
     * export name (orig_sym), not whatever a rename/prefix filter
     * turned the local binding into — the synonym is a property of
     * what the module exports, not of the importer's local nickname
     * for it. only/except still apply, since we've already
     * returned past excluded names above. */
    val_t forms[LANG_PR_MAX_FORMS];
    int nforms = lang_pr_lookup(orig_sym, forms, LANG_PR_MAX_FORMS);
    for (int f = 0; f < nforms; f++) frame_bind_shared(as_env(env), forms[f], src_slot);
}

static EnvFrame *module_source_frame(Module *mod);

/* #1028 (piece 3, P2): a core form has no binding to copy, so an import
 * that renames or prefixes one binds the new name to a form alias
 * (expand_form_alias). Under its own name a form needs nothing: forms are
 * seen everywhere, imported or not. A name the spec asks for (only, or the
 * new name of a rename) replaces one the importer has; a prefixed one
 * does not. */
static void import_form_name(val_t name, val_t spec, val_t filter, val_t env) {
    /* an export list may hold anything, (rename a b) among them: only a
     * name can be a form's */
    if (!vis_symbol(name)) return;
    val_t local = import_local_name(name, spec, filter);
    if (local == V_FALSE || local == name || !vis_symbol(local)) return;
    val_t alias = expand_form_alias(name);
    if (alias == V_FALSE) return;
    bool asked_for = import_has_filter(spec, S_ONLY) || import_has_filter(spec, S_RENAME);
    if (!define_import(env, local, alias, !asked_for)) return;
    /* onto the name of a form a definition may take over, (rename (scheme
     * base) (if when)): that name is the import's from here on, as
     * hide_imported_form does for a binding. Another form's name keeps its
     * form, as a definition of it would. */
    if (compiler_form_overridable(local)) compiler_note_defined_name(env, local);
}

/* Every core form name and its Akkadian and cuneiform names, for an import
 * from a library that has them all (the core). */
static void import_form_names(val_t spec, val_t filter, val_t env) {
    if (filter == V_FALSE) return;   /* no rename or prefix */
    val_t name;
    for (int i = 0; (name = expand_core_form_name(i)) != V_VOID; i++)
        if (name != V_FALSE) import_form_name(name, spec, filter, env);
    int n = lang_sf_count();
    for (int j = 0; j < n; j++) {
        val_t foreign, english;
        if (lang_sf_at(j, &foreign, &english)) import_form_name(foreign, spec, filter, env);
    }
}

/* Import a single spec into env.
 * Specs: (name) | (only name sym...) | (except name sym...) |
 *        (rename name (old new)...) | (prefix name pfx) */
val_t modules_import(val_t spec, val_t env) {
    val_t mod_val = V_FALSE;
    val_t name    = spec;
    val_t filter  = V_FALSE; /* symbol indicating filter type */

    if (is_import_filter(spec)) {
        filter = vcar(spec);
        name   = import_base_name(spec);
    }

    /* (scheme base) and friends: use the global env */
    mod_val = modules_load(name);
    if (!vis_module(mod_val))
        scm_raise(V_FALSE, "import: module load failed");

    Module *mod = as_module(mod_val);

    if (mod->has_exports) {
        /* Explicit (export ...) clause: the export list is normally far
         * smaller than the module's full set of internal bindings, so look
         * each exported name up directly instead of scanning every binding
         * the module happens to define. */
        val_t mod_env_val = vptr(module_source_frame(mod));
        /* Issues #150/#203: copy the export list under the registry read
         * lock, then work from the copy. The original reason (the removed
         * generational GC moving these list cells during another actor's
         * collection) is gone; the snapshot is kept as a cheap precaution
         * against a concurrent load touching the same module. The buffer
         * is allocated between the two lock sections, not inside either. */
        pthread_rwlock_rdlock(&module_registry_lock);
        int export_count = 0;
        for (val_t es = mod->exports; vis_pair(es); es = vcdr(es)) export_count++;
        pthread_rwlock_unlock(&module_registry_lock);

        val_t *export_syms = export_count
            ? (val_t *)gc_alloc_scratch(sizeof(val_t) * (size_t)export_count) : NULL;

        pthread_rwlock_rdlock(&module_registry_lock);
        int export_n = 0;
        for (val_t es = mod->exports; vis_pair(es) && export_n < export_count; es = vcdr(es))
            export_syms[export_n++] = vcar(es);
        pthread_rwlock_unlock(&module_registry_lock);

        for (int i = 0; i < export_n; i++) {
            val_t sym = export_syms[i];
            val_t *slot = env_lookup_slot(mod_env_val, sym);
            if (!slot) {
                /* a core form the library re-exports (#1028); else
                 * declared exported but never defined */
                if (filter != V_FALSE) import_form_name(sym, spec, filter, env);
                continue;
            }
            /* issue #153: mod->env is a root frame (env_new_root()),
             * concurrently writable by another actor still loading/
             * defining into this module. */
            import_binding(sym, slot, spec, filter, env, mod_env_val, false, NULL);
        }
    } else {
        /* No export list: every binding in the module's own environment is
         * importable (C modules, plain .scm files loaded without
         * define-library, and always-on builtin module aliases).
         *
         * Issue #148 (TSan-confirmed): walking here can reach GLOBAL_ENV
         * itself -- directly, since every (scheme base)/(scheme write)/
         * etc. alias IS GLOBAL_ENV (modules_register_builtin), and
         * indirectly, since a plain .scm/.sld module loaded without
         * define-library gets mod->env = env_extend(GLOBAL_ENV), so the
         * parent-chain walk below reaches it too. GLOBAL_ENV is a root
         * frame (parent == NULL) and the one frame env.c's seqlock
         * protocol exists to protect, because it is the one frame actors
         * genuinely share: any other actor's ordinary top-level (define
         * ...) calls frame_define on this exact frame while this actor
         * is mid-import, with no relationship between the two beyond both
         * happening to run concurrently. (An earlier version of this
         * comment described a different, define-library-self-registration
         * scenario as the trigger; that path does not actually expose a
         * partially-loaded module today -- registry_insert only runs
         * after a define-library body's whole clause-processing loop
         * finishes. GLOBAL_ENV's own ordinary concurrent mutation is the
         * real and sufficient hazard, and is what the regression test in
         * tests/module_isolation_tests.scm actually exercises.) Indexing
         * f->syms[i]/f->vals[i] directly here bypassed that protocol
         * entirely -- a plain, unsynchronized read racing frame_define's
         * unsynchronized f->syms/f->vals reallocation (frame_grow) and
         * rehash. Uses frame_snapshot_bindings (env.c) instead, the same
         * seqlock-validated copy frame_lookup_versioned already does for
         * a single symbol, just for the whole frame at once. */
        /* #533: only the module's own frame. A C module or a plain .scm
         * module runs in a child of GLOBAL_ENV; walking on into that parent
         * re-imported every core name (and, at top level, the program's own
         * definitions) over what the importer had already bound -- e.g. an
         * SRFI library importing (curry private lang-aliases) after its
         * implementation lost the SRFI's own make-hash-table, map, ... */
        EnvFrame *f = module_source_frame(mod);
        bool keep_existing = core_frame && f == core_frame;
        SymMap kept_forms = { NULL, NULL, 0, 64 };
        if (keep_existing && !import_has_filter(spec, S_ONLY) && !import_has_filter(spec, S_RENAME))
            kept_forms = kept_alias_forms(spec, filter, env);
        {
            val_t *syms; val_t **slots;
            uint32_t n = frame_snapshot_slots(f, &syms, &slots);
            for (uint32_t i = 0; i < n; i++)
                if (env_slot_load(slots[i]) != V_UNDEF)   /* not an unassigned letrec slot */
                    import_binding(syms[i], slots[i], spec, filter, env, vptr(f), keep_existing, &kept_forms);
        }
        if (keep_existing) import_form_names(spec, filter, env);
    }
    return mod_val;
}

void modules_register_builtin(val_t name_list, val_t mod_env) {
    registry_insert(name_list, make_module(name_list, mod_env, V_NIL, false, NULL));
}



void modules_seal_core(void) {
    if (core_frame) return;
    val_t core = env_new_root();
    val_t *syms; val_t **slots;
    uint32_t n = frame_snapshot_slots(as_env(GLOBAL_ENV), &syms, &slots);
    /* The core frame and the global environment share one cell for every core
     * name, and both see it as shared: a program's define of a core name makes
     * a new cell in the global environment and leaves the core's (and every
     * library's) alone; assigning a core name is an error (C1, C3). */
    for (uint32_t i = 0; i < n; i++) {
        frame_bind_shared(as_env(core), syms[i], slots[i]);
        frame_bind_shared(as_env(GLOBAL_ENV), syms[i], slots[i]);
    }
    /* Kept alive the way GLOBAL_ENV is (env.c): a registered root, not only
     * the static pointer, which some macOS arm64 setups do not scan. */
    static val_t core_root;
    gc_register_root_val(&core_root, core);
    core_frame = as_env(core);
}

/* A compile on this thread found the macro in slot, by name sym. If the
 * slot is the global environment's own (not one of a library's
 * environment, which may hold the same macro, imported) and the core does
 * not bind sym to it, the program or eval defined or imported it there, and
 * a library's cache would keep its expansion for other programs: a library
 * compile in progress is not cached. */
void modules_note_macro_use(val_t sym, val_t *slot, bool from_global) {
    if (!core_frame || !scc_deps_active()) return;
    /* The caller says where it found the slot: the cells of a library's
     * imports are shared with the global environment's, so comparing slots
     * no longer tells a library's own binding from the global one. */
    if (!from_global) return;
    val_t *c = env_lookup_slot(vptr(core_frame), sym);
    if (c && env_slot_load(c) == env_slot_load(slot)) return;
    scc_deps_break();
}

void modules_define_core(val_t sym, val_t val) {
    env_define(GLOBAL_ENV, sym, val);
    if (core_frame) {
        val_t *slot = frame_lookup(as_env(GLOBAL_ENV), sym);
        frame_bind_shared(core_frame, sym, slot);
        frame_bind_shared(as_env(GLOBAL_ENV), sym, slot);
    }
}

/* The frame a module's bindings are imported from: the core frame for a
 * built-in library registered on GLOBAL_ENV, once sealed. */
static EnvFrame *module_source_frame(Module *mod) {
    if (core_frame && mod->env == as_env(GLOBAL_ENV)) return core_frame;
    return mod->env;
}

/* Register a library whose export list has already been determined by an
 * (export ...) clause in define-library / library. exports is a list of
 * exported symbol names (the library's own binding names — R7RS/R6RS export
 * renaming is not supported). */
static Module *register_library(val_t name_list, val_t mod_env, val_t exports,
                                bool has_exports) {
    Module *m = make_module(name_list, mod_env, exports, has_exports, NULL);
    /* until its definition's dependencies are known (rec_library_module) */
    m->origin = MOD_ORIGIN_OTHER;
    registry_insert(name_list, m);
    return m;
}

/* One define-library declaration: (export ...) | (import ...) | (begin ...)
 * | (include ...) | (cond-expand <ce-clause>...). Factored out of
 * modules_define_library so cond-expand can recurse into it -- a matched
 * cond-expand clause's body is itself a list of further declarations (this
 * is exactly how SRFI 279's own 279.sld picks its per-implementation
 * (import ...)/(include ...) pair), not expressions, so it can't just be
 * handed to eval() the way S_BEGIN's body is. */
/* #557: see define_library_clause. */
static void note_body_definitions(val_t forms, val_t lib_env, int depth, val_t *names) {
    if (depth > 64) return;
    for (val_t f = forms; vis_pair(f); f = vcdr(f)) {
        val_t form = vcar(f);
        if (!vis_pair(form)) continue;
        if (vcar(form) == S_BEGIN) { note_body_definitions(vcdr(form), lib_env, depth + 1, names); continue; }
        /* not define-syntax: a macro is the library's from its definition
         * on (compile_define_syntax records it there), as in a program; a
         * use before it is the form */
        if (vcar(form) != S_DEFINE || !vis_pair(vcdr(form))) continue;
        val_t target = vcar(vcdr(form));
        if (vis_pair(target)) target = vcar(target);
        compiler_note_defined_name(lib_env, target);
        /* A name the body defines that is the core's open-coded cell now (the
         * library imported it): a use of it in the body, before the definition
         * too, means the library's own, so it is not open-coded (ir_emit.c). A
         * definition a macro makes is not seen here: it is refused when it runs
         * after an open-coded use (env.c, frame_define). */
        if (vis_symbol(target)) {
            val_t *slot = frame_lookup(as_env(lib_env), target);
            if (slot && ir_emit_open_code_cell_p(slot)) compiler_note_defining_core(lib_env, target);
        }
        if (names && vis_symbol(target)) *names = scm_cons(target, *names);   /* for the cache */
    }
}

static void define_library_clause(val_t clause, val_t *exports, bool *has_exports,
                                   val_t lib_env) {
    check_c_stack_depth("define-library");
    if (!vis_pair(clause))
        scm_raise(V_FALSE, "define-library: malformed declaration (not a list)");
    val_t clause_type = vcar(clause);

    if (clause_type == S_EXPORT) {
        *has_exports = true;
        rec_step(lib_env, LSTEP_EXPORT, vcdr(clause));
        val_t es = vcdr(clause);
        while (vis_pair(es)) { *exports = scm_cons(vcar(es), *exports); es = vcdr(es); }
    } else if (clause_type == S_IMPORT) {
        /* (import spec ...) — one or more import specs */
        val_t specs = vcdr(clause);
        while (vis_pair(specs)) {
            rec_step(lib_env, LSTEP_IMPORT, vcar(specs));
            modules_import(vcar(specs), lib_env);
            specs = vcdr(specs);
        }
    } else if (clause_type == S_BEGIN) {
        val_t body = vcdr(clause);
        /* Compile+run against lib_env (an env_new_root() frame) instead of
         * tree-walking via eval() -- see chunk.h's Chunk::target_env
         * comment and the eval-elimination migration project memory. Each
         * form is compiled and run individually, same sequencing as the
         * eval() loop it replaces, so a later form still sees an earlier
         * form's own top-level defines. */
        /* #557: a definition in the body hides a form of its name for the
         * whole body, also for the forms before it, so note them all first
         * (also inside a nested begin; a define inside cond-expand is noted
         * only when it runs). */
        val_t names = V_NIL;
        note_body_definitions(body, lib_env, 0, &names);
        rec_step(lib_env, LSTEP_NOTE, names);
        while (vis_pair(body)) { lib_eval(vcar(body), lib_env); body = vcdr(body); }
    } else if (clause_type == S_INCLUDE) {
        /* not recorded: the file's cache is not written (a later piece) */
        LibRec *r = rec_for(lib_env);
        if (r) r->broken = true;
        val_t files = vcdr(clause);
        while (vis_pair(files)) {
            scm_load(str_data(as_str(vcar(files))), lib_env);
            files = vcdr(files);
        }
    } else if (clause_type == S_COND_EXPAND) {
        bool matched;
        val_t body = cond_expand_choose(vcdr(clause), &matched);
        if (!matched) scm_raise(V_FALSE, "cond-expand: no matching clause");
        while (vis_pair(body)) {
            define_library_clause(vcar(body), exports, has_exports, lib_env);
            body = vcdr(body);
        }
    }
}

/* (define-library (name) clause...) — R7RS */
val_t modules_define_library(val_t form, val_t env) {
    val_t rest = vcdr(form);
    /* A malformed `(define-library)` (no name at all) used to SIGSEGV
     * here on vcar(rest) -- same widespread bug class as compiler.c's
     * require_min_args, confirmed present on main too. */
    if (!vis_pair(rest))
        scm_raise(V_FALSE, "define-library: missing library name");
    val_t name = vcar(rest);   rest = vcdr(rest);
    val_t lib_env = env_new_root();
    val_t exports = V_NIL;
    val_t clause = V_NIL;
    bool  has_exports = false;
    bool  recorded = rec_library_start(name, lib_env);

    while (vis_pair(rest)) {
        clause = vcar(rest); rest = vcdr(rest);
        define_library_clause(clause, &exports, &has_exports, lib_env);
    }
    (void)env;
    rec_library_end(recorded, lib_env);
    rec_library_module(recorded, register_library(name, lib_env, exports, has_exports));
    return V_VOID;
}

/* (library (name) clause...) — R6RS
 *
 * Differs from R7RS define-library in two ways:
 *   1. The keyword is 'library', not 'define-library'.
 *   2. Body forms are inline after export/import clauses, not wrapped in (begin ...).
 *   3. (import spec ...) may contain multiple specs in one clause.
 *   4. (for lib phase) wrappers on import specs are stripped (phase is ignored
 *      in an interpreter — compile-time vs run-time is not meaningful here).
 */
val_t modules_define_r6rs_library(val_t form, val_t env) {
    val_t rest = vcdr(form);
    if (!vis_pair(rest))
        scm_raise(V_FALSE, "library: missing library name");
    val_t name = vcar(rest);   rest = vcdr(rest);
    val_t lib_env = env_new_root();
    val_t exports = V_NIL;
    val_t clause = V_NIL;
    bool  has_exports = false;
    bool  recorded = rec_library_start(name, lib_env);

    while (vis_pair(rest)) {
        clause = vcar(rest); rest = vcdr(rest);
        if (!vis_pair(clause)) {
            lib_eval(clause, lib_env);
            continue;
        }
        val_t clause_type = vcar(clause);

        if (clause_type == S_EXPORT) {
            has_exports = true;
            rec_step(lib_env, LSTEP_EXPORT, vcdr(clause));
            val_t es = vcdr(clause);
            while (vis_pair(es)) { exports = scm_cons(vcar(es), exports); es = vcdr(es); }
        } else if (clause_type == S_IMPORT) {
            /* R6RS: (import import-spec ...) — multiple specs per clause */
            val_t specs = vcdr(clause);
            while (vis_pair(specs)) {
                rec_step(lib_env, LSTEP_IMPORT, strip_for(vcar(specs)));
                modules_import(strip_for(vcar(specs)), lib_env);
                specs = vcdr(specs);
            }
        } else {
            /* Inline body form */
            lib_eval(clause, lib_env);
        }
    }
    (void)env;
    rec_library_end(recorded, lib_env);
    rec_library_module(recorded, register_library(name, lib_env, exports, has_exports));
    return V_VOID;
}

/* Module search directories in search order, for SRFI-176's scheme.path.
 * Returns the number of entries; *dirs points at internal storage. */
int modules_search_dirs(const char *const **dirs) {
    *dirs = search_dirs;
    return num_search_dirs;
}

/* The forms the compiler hands to the module system as one unit (OP_MODULE_FORM):
 * import, define-library and library. `env` is the environment the form
 * is evaluated in: GLOBAL_ENV for ordinary code, a module file's own frame for
 * code compiled with a target environment. */
val_t modules_eval_form(val_t expr, val_t env) {
    val_t op = vcar(expr);
    val_t rest = vcdr(expr);
    if (vis_env(env) && (as_env(env)->hdr.flags & ENV_SEALED))
        scm_raise_code(EC_WRONG_TYPE_ARGUMENT,
                       "import: this environment is fixed (it came from environment, null-environment or scheme-report-environment)");
    if (op == S_DEFINE_LIBRARY) return modules_define_library(expr, env);
    if (op == S_LIBRARY)        return modules_define_r6rs_library(expr, env);
    {
        /* Handled in modules.c; forward to the module system.
         *
         * Supports both the traditional R7RS filter wrapper forms:
         *   (import (prefix (curry redis) r/))
         *   (import (only   (curry redis) connect get))
         *
         * And the keyword-argument forms (more readable for single imports):
         *   (import (curry redis) #:prefix r/)
         *   (import (curry redis) #:only   (connect get))
         *   (import (curry redis) #:except (internal-helper))
         *   (import (curry redis) #:rename ((connect r/connect)))
         *
         * After consuming a module spec, peek at the next element: if it is
         * a #:keyword symbol (starts with "#:") treat it as a modifier and
         * the element after it as the argument, then build the equivalent
         * traditional filter form before passing to modules_import.
         */
        while (vis_pair(rest)) {
            val_t spec = vcar(rest);
            rest = vcdr(rest);

            /* Check for an immediately following #:keyword modifier */
            if (vis_pair(rest) && vis_symbol(vcar(rest))) {
                const char *kw = sym_cstr(vcar(rest));
                if (kw[0] == '#' && kw[1] == ':') {
                    val_t kw_sym = vcar(rest); rest = vcdr(rest);
                    /* Issue #132: a #:keyword modifier with no argument
                     * after it at all (e.g. `(import (curry redis)
                     * #:prefix)`) previously fell straight into
                     * vcar(rest) below on a nil rest and SIGSEGVed. */
                    if (!vis_pair(rest))
                        scm_raise_code(EC_WRONG_NUMBER_OF_ARGUMENTS,
                                        "import: missing argument after %s", sym_cstr(kw_sym));
                    val_t kw_arg = vcar(rest); rest = vcdr(rest);
                    const char *name = sym_cstr(kw_sym) + 2; /* skip "#:" */

                    if (!strcmp(name, "prefix")) {
                        /* (prefix spec pfx-sym) */
                        spec = scm_cons(S_PREFIX,
                               scm_cons(spec,
                               scm_cons(kw_arg, V_NIL)));
                    } else if (!strcmp(name, "only")) {
                        /* (only spec sym...) — kw_arg is a list */
                        spec = scm_cons(S_ONLY, scm_cons(spec, kw_arg));
                    } else if (!strcmp(name, "except")) {
                        spec = scm_cons(S_EXCEPT, scm_cons(spec, kw_arg));
                    } else if (!strcmp(name, "rename")) {
                        /* (rename spec (old new)...) — kw_arg is a list of pairs */
                        spec = scm_cons(S_RENAME, scm_cons(spec, kw_arg));
                    }
                    /* Unknown #:keyword: fall through, import spec as-is */
                }
            }

            modules_import(spec, env);
        }
        return V_VOID;
    }
}
