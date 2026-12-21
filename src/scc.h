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
 * the same as this binary's.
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

/* Write chunks to the cache named by key.  Silent on any error. */
void scc_write_key(SccKey *key, Chunk **chunks, int n_chunks);
void scc_key_free(SccKey *key);

/* Load the cached chunks for src_path from the user's cache.
   On success: populates *chunks_out (malloc'd array, caller frees) and *n_out,
   returns true.  Returns false if no valid cache found. */
bool scc_load(const char *src_path, Chunk ***chunks_out, int *n_out);

/* Write <name>.scc beside the source (-c without -o). False if it failed. */
bool scc_write_beside(const char *src_path, Chunk **chunks, int n_chunks);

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

#endif /* CURRY_SCC_H */
