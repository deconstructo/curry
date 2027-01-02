/* core_library.c -- load src/core.scm into the global environment at start-up.
 *
 * core.scm is compiled into core_scm.c by CMake (core_library_source). It is
 * read and compiled on every start, form by form, as a script is without its
 * cache; docs/reference/core-library-plan.md has the measured cost (0.7 ms)
 * and the options for precompiling it if that grows.
 *
 * The forms are compiled against a private environment, as a define-library
 * body is (Chunk::target_env, chunk.h): a copy of the builtins as they are
 * before core.scm loads. Its closures resolve every global they call there,
 * so a script that redefines `reverse` or `car` in the global environment
 * does not change what `map` does, for the script or for a library. What
 * core.scm defines is then copied into the global environment, which
 * modules_seal_core() snapshots for the libraries.
 */
#include <stdio.h>
#include <string.h>

#include "core_library.h"
#include "env.h"
#include "compiler.h"
#include "eval.h"
#include "port.h"
#include "reader.h"
#include "symbol.h"
#include "vm.h"

/* Akkadian names for the procedures this file redefines: the aliases made when
 * the builtins were registered point at the C versions. */
void builtins_realias(val_t env);

void core_library_load(void) {
    val_t lib = env_new_root();
    /* core.scm compiles in `lib`. It shares the global environment's cells of
     * the open-coded names (car, + and the others), so that its calls of them
     * are open-coded by binding like any other code's; every other name is a
     * copy, as before: hiding %wind-push below must not reach core.scm's own. */
    val_t *syms; val_t **slots;
    uint32_t n = frame_snapshot_slots(as_env(GLOBAL_ENV), &syms, &slots);
    for (uint32_t i = 0; i < n; i++) {
        if (ir_emit_open_code_cell_p(slots[i])) frame_bind_shared(as_env(lib), syms[i], slots[i]);
        else frame_define(as_env(lib), syms[i], env_slot_load(slots[i]));
    }

    val_t port = port_open_input_string(core_library_source, (uint32_t)strlen(core_library_source));
    val_t form;
    int index = 0;
    while (!vis_eof((form = scm_read_source(port)))) {
        ExnHandler h;
        SCM_PROTECT(h, vm_eval(form, lib),
                    { fprintf(stderr, "core.scm: form %d failed to load\n", index); scm_raise_val(h.exn); });
        index++;
    }

    /* Publish: every binding that is new or different. */
    val_t *nsyms, *nvals;
    uint32_t m = frame_snapshot_bindings(as_env(lib), &nsyms, &nvals);
    for (uint32_t i = 0; i < m; i++) {
        val_t old = env_lookup_or_false(GLOBAL_ENV, nsyms[i]);
        if (old != nvals[i]) env_define(GLOBAL_ENV, nsyms[i], nvals[i]);
    }
    builtins_realias(GLOBAL_ENV);

    /* Internal primitives a program must not call. The wind frame that
     * %wind-push links is kept alive only by the token it returns, which
     * dynamic-wind keeps in a stack slot: a program that dropped the token
     * would leave the control records pointing at a frame the collector may
     * free. core.scm's closures look their globals up in `lib`, where the real
     * primitives stay; the global environment gets a value that is not a
     * procedure. */
    static const char *const hidden[] = { "%wind-push", "%wind-pop" };
    for (size_t i = 0; i < sizeof hidden / sizeof hidden[0]; i++)
        env_define(GLOBAL_ENV, sym_intern(hidden[i], (uint32_t)strlen(hidden[i])), V_FALSE);
}
