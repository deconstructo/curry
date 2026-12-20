/* core_library.h -- the Scheme part of the core environment (src/core.scm). */
#ifndef CURRY_CORE_LIBRARY_H
#define CURRY_CORE_LIBRARY_H

/* Evaluate src/core.scm (embedded in the binary) in GLOBAL_ENV. Called by
 * curry_runtime_init after the builtins exist and before modules_seal_core(),
 * so that the sealed core frame, which libraries import from, has these
 * definitions and not the C ones they replace. */
void core_library_load(void);

/* The embedded source, for tests and `--dump`-style tools. */
extern const char core_library_source[];

#endif
