#ifndef CURRY_SCC_H
#define CURRY_SCC_H

/*
 * scc — Scheme Compiled Cache
 *
 * A .scc file stores one Chunk per top-level expression, preserving the
 * one-at-a-time compilation semantics of the original interpreter loop.
 * The cache is valid when a hash of the source file's contents matches the one
 * recorded at write time, and the Curry version string, the format version,
 * the build ID (a hash of the compiler's sources) and the opcode count are
 * the same as this binary's, and every file the script's code depends on
 * (below) is unchanged.
 *
 * Dependencies (#859): a macro that a script imports from a library, or that
 * a file it loads defines, is expanded into the script's own cached code. So
 * each Scheme library file and each file that load reads is recorded, with a
 * hash taken when it was read, and so is each library name that was looked
 * for and not found. A cache is refused when one of those files has changed,
 * when a library name now resolves to a different file (another
 * CURRY_MODULE_PATH, say) or to a file where there was none, or when a loaded
 * file's path now leads to another file (a symbolic link). Only the automatic
 * cache checks them: a .scc named on the command line runs as it is.
 *
 * Not recorded: C modules (.so, .dylib), and files whose existence the script
 * tests for itself (file-exists?). Every file loaded during the run counts,
 * not only those loaded while compiling, so a script that loads a file it
 * generates afresh on each run is never served from the cache.
 *
 * Cache location: ~/.cache/curry/<abs-path-mirrored>.scc, and nowhere else.
 * A .scc beside a source file is never picked up automatically (#518); it
 * runs only when named on the command line. Cache files are mode 0600, and
 * one owned by another user or writable by others is not loaded.
 *
 * File layout:
 *   8 bytes    magic + format version  ("CURRYBC" + SCC_FMT_VER in scc.c)
 *   1 byte     CURRY_VERSION string length
 *   N bytes    CURRY_VERSION string (no NUL)
 *   8 bytes    build ID, CURRY_SCC_BUILD_ID (uint64_t, little-endian; v17+)
 *   4 bytes    opcode count, OP_COUNT (uint32_t; v17+)
 *   8 bytes    FNV-1a 64 hash of the source (uint64_t, little-endian)
 *   4 bytes    number of dependencies (uint32_t; v19+), then for each,
 *              three strings (u32 length + bytes) and a uint64_t:
 *                library name ("mylib/m"; empty for a file that load read)
 *                path the file was opened by (only for a file load read)
 *                the file's real path (empty: the library was not found)
 *                FNV-1a 64 hash of the file's contents
 *   4 bytes    number of chunks (uint32_t)
 *   ...        repeated Chunk records
 *   4 bytes    sentinel 0xCAFEBEEF
 */

#include <stdbool.h>
#include <stdint.h>
#include "chunk.h"

/* #589: where a script's cache goes and what its source hashes to, taken
   BEFORE the script runs.  A script can change directory or edit its own
   source, so computing either one at exit gives the wrong file or the wrong
   hash.  ok is false when there is no cache to use (no HOME, a pipe, ...). */
typedef struct { char *path; uint64_t hash; bool ok; } SccKey;
SccKey scc_key(const char *src_path);

/* #859: record that the code compiled in this process depends on file_path:
   a Scheme library file found for the library lib_path ("mylib/m"), or, with
   lib_path NULL, a file that load read.  fd is the descriptor it was opened
   on; call this before any of it is read.  The hash is read through fd, so it
   is of the file that is read, and a change made while it is read only costs
   a cache miss later. */
void scc_note_dep(const char *lib_path, const char *file_path, int fd);

/* #859: record that no file was found for the library lib_path.  The cache
   misses once one is. */
void scc_note_absent(const char *lib_path);

/* Write chunks to the cache named by key.  Silent on any error. */
void scc_write_key(SccKey *key, Chunk **chunks, int n_chunks);
void scc_key_free(SccKey *key);

/* Load the cached chunks for src_path from the user's cache.
   On success: populates *chunks_out (malloc'd array, caller frees) and *n_out,
   returns true.  Returns false if no valid cache found. */
bool scc_load(const char *src_path, Chunk ***chunks_out, int *n_out);

/* Write <name>.scc beside the source (-c without -o). False if it failed. */
bool scc_write_beside(const char *src_path, Chunk **chunks, int n_chunks);
/* After a failed scc_write_*: true if it failed because the compiled code
 * holds a symbol made by gensym, which a .scc file cannot keep (#975). */
bool scc_refused_gensym(void);
/* The same for the new expander's syntax that a .scc file cannot keep. */
bool scc_refused_syntax(void);

/* Write chunks to an explicit output path (used by -c -o).  False if it failed;
   a symlink at out_path is not followed (#590).
   If executable, prepends a shebang line and sets +x on the file. */
bool scc_write_to(const char *out_path, const char *src_path,
                  Chunk **chunks, int n_chunks, bool executable);

/* Load a .scc file directly by path, skipping source mtime/size validation.
   Used when running a .scc file explicitly (no corresponding .scm present). */
bool scc_load_direct(const char *scc_path, Chunk ***chunks_out, int *n_out);

/* Delete the cached .scc for src_path from the user's cache (--clear-cache).
   A .scc beside the source is left alone: it is a file the user compiled. */
void scc_clear(const char *src_path);

/* Take the cache's folder from HOME now, at start-up: a program that changes
 * HOME later does not move where its libraries' caches are read and written.
 * Without it (an embedding), HOME is read at each use. */
void scc_init(void);

/* ── Library caches (expander piece 4) ──────────────────────────────────
 *
 * A Scheme library file's cache: what loading it did, as a plan that
 * modules.c replays (load_scheme_module), with the compiled units in it.
 * Kept beside the program caches, as <source path>.lscc. CURRY_LIB_CACHE=off
 * turns library caches off. */

/* The dependencies of one library compile, noted while it runs (scc_note_dep,
 * scc_note_absent) in it and in every compile it is inside, on this thread.
 * Pop each frame pushed, also when the compile raises. */
typedef struct SccDepFrame SccDepFrame;
SccDepFrame *scc_deps_push(void);
void scc_deps_pop(SccDepFrame *fr);

/* The dependencies of a library file's load, kept with the modules it
 * defined: an import of one of them while another library is compiled notes
 * them again in that compile (scc_deps_renote), since the importer's code is
 * compiled with them. Never freed. */
typedef struct SccDepSet SccDepSet;
SccDepSet *scc_deps_snapshot(SccDepFrame *fr);   /* NULL if they are not all known */
void scc_deps_renote(const SccDepSet *set);      /* into this thread's compiles */
void scc_deps_break(void);   /* this thread's compiles depend on something unknown */
bool scc_deps_active(void);  /* a library compile is in progress on this thread */
/* fn(lib, real path or NULL if it was missing) for each library in set,
 * until fn returns false; false if it did */
bool scc_deps_each_lib(const SccDepSet *set,
                       bool (*fn)(const char *lib, const char *path, void *ud), void *ud);
void scc_deps_free(SccDepSet *set);

/* The cache's path and the source's hash, taken before the source is read. */
SccKey scc_lib_key(const char *src_path);

/* Write the cache: envs, a list of the environments the code is compiled in
 * (mod_env first); plan, a list of steps, where a unit is a pair
 * (chunk . source form) and anything else is data. Nothing is written if a
 * dependency could not be recorded. */
bool scc_lib_write(SccKey *key, SccDepFrame *fr, val_t envs, val_t plan);

/* Load the cache of src_path, if it is current. mod_env is the file's own
 * frame; *envs_out gets the list of environments, mod_env first and a fresh
 * root for each library, and *plan_out the steps, where a unit is a chunk, or
 * (#f . form) for a unit kept as source. On success the cache's dependencies
 * are noted, as if the library had been compiled now, and *deps_out gets
 * them (NULL if they are not all known). */
bool scc_lib_load(const char *src_path, val_t mod_env, val_t *envs_out, val_t *plan_out,
                  SccDepSet **deps_out);

/* How many library files this process loaded from their caches, and how
 * many it compiled (--timings). */
void scc_lib_counts(unsigned *cached, unsigned *compiled);
void scc_lib_count_compiled(void);

/* --clear-cache: library caches are not read in this run (they are written). */
void scc_lib_skip_reads(void);

#endif /* CURRY_SCC_H */
