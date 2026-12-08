/* Names for JIT-compiled code in external profilers. See perf_map.cpp. */
#ifndef CURRY_PERF_MAP_H
#define CURRY_PERF_MAP_H

#include <llvm/Support/MemoryBufferRef.h>

#include <cstdint>
#include <functional>
#include <string>

namespace curry {

/* True when CURRY_JIT_PERF_MAP=1. */
bool perf_map_enabled();

/* Remember the global functions of a freshly compiled object file. */
void perf_map_note_object(llvm::MemoryBufferRef obj, char global_prefix);

/* Forget functions remembered by a compile that did not finish. */
void perf_map_discard();

/* Write a line for each remembered function, named after `label`. `address`
 * returns a symbol's load address. The caller holds the JIT lock. */
void perf_map_write(const std::string &label,
                    const std::function<uint64_t(const std::string &)> &address);

} /* namespace curry */

#endif
