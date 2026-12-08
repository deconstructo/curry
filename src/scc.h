#ifndef CURRY_SCC_H
#define CURRY_SCC_H

/*
 * scc — Scheme Compiled Cache
 *
 * A .scc file stores one Chunk per top-level expression, preserving the
 * one-at-a-time compilation semantics of the original interpreter loop.
 * The cache is valid when a hash of the source file's contents matches the one
 * recorded at write time, and the Curry version string is the same.
 *
 * Cache location: ~/.cache/curry/<abs-path-mirrored>.scc, and nowhere else.
 * A .scc beside a source file is never picked up automatically (#518); it
 * runs only when named on the command line. Cache files are mode 0600, and
 * one owned by another user or writable by others is not loaded.
 *
 * File layout:
 *   8 bytes    magic + format version  ("CURRYBC\x01")
 *   1 byte     CURRY_VERSION string length
 *   N bytes    CURRY_VERSION string (no NUL)
 *   8 bytes    FNV-1a 64 hash of the source (uint64_t, little-endian)
 *   4 bytes    number of chunks (uint32_t)
 *   ...        repeated Chunk records
 *   4 bytes    sentinel 0xCAFEBEEF
 */

#include <stdbool.h>
#include "chunk.h"

/* Write chunks to the user's cache.  Silent on any error. */
void scc_write(const char *src_path, Chunk **chunks, int n_chunks);

/* Load the cached chunks for src_path from the user's cache.
   On success: populates *chunks_out (malloc'd array, caller frees) and *n_out,
   returns true.  Returns false if no valid cache found. */
bool scc_load(const char *src_path, Chunk ***chunks_out, int *n_out);

/* Write <name>.scc beside the source (-c without -o). False if it failed. */
bool scc_write_beside(const char *src_path, Chunk **chunks, int n_chunks);

/* Write chunks to an explicit output path (used by -c -o).
   If executable, prepends a shebang line and sets +x on the file. */
void scc_write_to(const char *out_path, const char *src_path,
                  Chunk **chunks, int n_chunks, bool executable);

/* Load a .scc file directly by path, skipping source mtime/size validation.
   Used when running a .scc file explicitly (no corresponding .scm present). */
bool scc_load_direct(const char *scc_path, Chunk ***chunks_out, int *n_out);

/* Delete the cached .scc for src_path from the user's cache (--clear-cache).
   A .scc beside the source is left alone: it is a file the user compiled. */
void scc_clear(const char *src_path);

#endif /* CURRY_SCC_H */
