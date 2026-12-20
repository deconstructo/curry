/* core_library.c -- load src/core.scm into the global environment at start-up.
 *
 * core.scm is compiled into core_scm.c by CMake (core_library_source). It is
 * read and compiled on every start, form by form, as a script is without its
 * cache; docs/reference/core-library-plan.md has the measured cost and the
 * options for precompiling it (a per-user cache, or a .scc built with curry).
 */
#include <string.h>

#include "core_library.h"
#include "env.h"
#include "eval.h"
#include "port.h"
#include "reader.h"
#include "vm.h"

/* Akkadian names for the procedures this file redefines: the aliases made when
 * the builtins were registered point at the C versions. */
void builtins_realias(val_t env);

void core_library_load(void) {
    val_t port = port_open_input_string(core_library_source, (uint32_t)strlen(core_library_source));
    val_t form;
    while (!vis_eof((form = scm_read(port))))
        vm_eval(form, GLOBAL_ENV);
    builtins_realias(GLOBAL_ENV);
}
