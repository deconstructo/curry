#ifndef CURRY_MODULES_H
#define CURRY_MODULES_H

/*
 * Module / library system for Curry Scheme.
 *
 * Implements R7RS define-library / import and R6RS library form.
 * Also supports loading compiled C extension modules as shared libraries.
 *
 * Module names are lists of symbols, e.g. (curry json) or (scheme base).
 *
 * C extension API:
 *   A .so module exports a function:
 *     void curry_module_init(CurryVM *vm);
 *   which calls curry_define_fn() / curry_define_val() to register bindings.
 *
 *   The module's Scheme name is declared via:
 *     CURRY_MODULE("curry" "json")
 *
 * Module search path:
 *   1. Built-in modules (scheme base, scheme write, ...)
 *   2. CURRY_MODULE_PATH environment variable (colon-separated)
 *   3. lib/ directory relative to the executable
 */

#include "value.h"
#include <stdbool.h>

/* Initialize the module registry */
void modules_init(void);

/* Load and return a module by name list (e.g. (curry json)) */
val_t modules_load(val_t name_list);

/* True iff modules_load(name_list) would succeed right now, without
 * raising on failure -- backs cond-expand's `(library <name>)` requirement. */
bool modules_available(val_t name_list);

/* #859: the file that a library with path name lib_path ("mylib/m") would be
   loaded from now, the first of <dir>/<lib_path>.so, .dylib, .sld and .scm
   that exists in the search path, as a real path in out (PATH_MAX bytes).
   False if none exists.  It does not load or open the file. */
bool modules_find_file(const char *lib_path, char *out);

/* Module search directories in search order (SRFI-176 scheme.path). Returns
 * the number of entries; *dirs points at internal storage, do not modify. */
int modules_search_dirs(const char *const **dirs);

/* Import a module spec into env */
val_t modules_import(val_t spec, val_t env);

/* Register a built-in module */
void modules_register_builtin(val_t name_list, val_t env);

/* #533: copies the core bindings (everything in GLOBAL_ENV once startup is
 * done) into a root frame of their own, which the built-in libraries
 * ((scheme base), (rnrs), ...) export from then on. A program's top-level
 * import or define changes GLOBAL_ENV only, so a library that imports
 * (scheme base) still gets the core procedures. Called once, at the end of
 * curry_runtime_init. Before it runs (or if it never does), the built-in
 * libraries export GLOBAL_ENV itself, as they always did. */
void modules_seal_core(void);

/* Defines sym in GLOBAL_ENV and, once sealed, in the core frame too: for a
 * core binding made after startup (main.c's command-line). */
void modules_note_macro_use(val_t sym, val_t *slot, bool from_global);   /* env_binding, transformer_value */
void modules_define_core(val_t sym, val_t val);

/* #526: the core slot of sym when sym is one of the procedures the
 * compiler's desugarings call (%memv, %cons, %parameterize, ...; a closed
 * list in modules.c), else NULL. The VM's global load falls back to it for
 * such a name a library does not bind itself. */
#include <stdint.h>
val_t *modules_core_slot(val_t sym, uint32_t *ver);

/* True for GLOBAL_ENV and the core frame: environments code that imported
 * nothing must not define into. */
bool modules_env_is_shared_root(val_t env);

/* Define-library: install a library form (R7RS) */
val_t modules_define_library(val_t form, val_t env);

/* R6RS library form */
val_t modules_define_r6rs_library(val_t form, val_t env);
/* import, define-library or library, evaluated in `env` (what OP_MODULE_FORM runs) */
val_t modules_eval_form(val_t expr, val_t env);

/* ---- C extension API ---- */

struct CurryVM;
typedef struct CurryVM CurryVM;

typedef val_t (*CurryFn)(int argc, val_t *argv, void *ud);

typedef struct {
    const char *name;
    CurryFn     fn;
    int         min_args;
    int         max_args;  /* -1 = variadic */
    void       *ud;
} CurryFnDef;

/* Call from curry_module_init() to register procedures */
void curry_define_fn(CurryVM *vm, const char *name, CurryFn fn,
                     int min_args, int max_args, void *ud);
void curry_define_val(CurryVM *vm, const char *name, val_t value);

/* CurryVM handle (passed to curry_module_init) */
CurryVM *curry_vm_new(val_t module_env);
val_t    curry_vm_env(CurryVM *vm);

/* Module init function type */
typedef void (*CurryModuleInitFn)(CurryVM *vm);

#endif /* CURRY_MODULES_H */
