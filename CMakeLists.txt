cmake_minimum_required(VERSION 3.20)

# Single source of truth: src/version.h
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/src/version.h" _ver_h)
string(REGEX MATCH "CURRY_VERSION \"([0-9]+\\.[0-9]+\\.[0-9]+)\"" _ "${_ver_h}")
project(curry VERSION ${CMAKE_MATCH_1} LANGUAGES C CXX)

include(GNUInstallDirs)

# An installed program keeps the library path of the built one, for libraries outside the
# system's folders; without it, it can load another version and fail to start (#917).
# A packager who does not want that path sets this to OFF.
if(NOT DEFINED CMAKE_INSTALL_RPATH_USE_LINK_PATH)
  set(CMAKE_INSTALL_RPATH_USE_LINK_PATH TRUE)
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug)
endif()

add_compile_options(-Wall -Wextra -Wpedantic)

# Collect every few allocations, to expose values the collector cannot see.
# For testing only (#601); see docs/reference/gc.md.
option(CURRY_GC_STRESS "Collect very often, to find lost GC references" OFF)
if(CURRY_GC_STRESS)
  add_compile_definitions(CURRY_GC_STRESS)
endif()
# Sanitisers, for testing (#791): -DCURRY_SANITIZE=undefined, address, or
# both as "address,undefined". Such a build is compiled at -O1, also as
# Debug: at -O0 every check keeps its own stack slot, and the compiler's
# recursive functions grow so much (ir_emit from 736 bytes to 16 KB) that
# its stack guard stops a nest of about 450 lambdas instead of 8000.
set(CURRY_SANITIZE "" CACHE STRING "Sanitisers to build with (-fsanitize=...), e.g. undefined")
if(CMAKE_BUILD_TYPE STREQUAL "Debug" AND NOT CURRY_SANITIZE)
  add_compile_options(-g -O0)
endif()
if(CURRY_SANITIZE)
  add_compile_options(-g -O1 -fno-omit-frame-pointer -fsanitize=${CURRY_SANITIZE})
  add_link_options(-fsanitize=${CURRY_SANITIZE})
endif()
if(CMAKE_BUILD_TYPE STREQUAL "Release")
  add_compile_options(-O2)
  # Boehm GC is a conservative stack scanner: it walks C stack frames to find
  # live heap pointers.  Clang omits frame pointers at -O2, which prevents the
  # GC from walking frames correctly and causes use-after-free segfaults.
  if(CMAKE_C_COMPILER_ID MATCHES "Clang")
    add_compile_options(-fno-omit-frame-pointer)
  endif()
endif()

# On macOS, prefer the Homebrew arm64 OpenSSL over any x86_64 copy in /usr/local.
if(APPLE)
  if(NOT OPENSSL_ROOT_DIR)
    execute_process(
      COMMAND brew --prefix openssl
      OUTPUT_VARIABLE OPENSSL_ROOT_DIR
      OUTPUT_STRIP_TRAILING_WHITESPACE
      ERROR_QUIET)
  endif()
  # Clear stale cache entries that point outside the desired root (e.g. a
  # previous configure found the x86_64 copy in /usr/local on an arm64 host).
  if(OPENSSL_ROOT_DIR AND OPENSSL_SSL_LIBRARY AND
     NOT OPENSSL_SSL_LIBRARY MATCHES "^${OPENSSL_ROOT_DIR}")
    message(STATUS "Clearing stale OpenSSL cache: ${OPENSSL_SSL_LIBRARY}")
    unset(OPENSSL_CRYPTO_LIBRARY CACHE)
    unset(OPENSSL_SSL_LIBRARY CACHE)
    unset(OPENSSL_INCLUDE_DIR CACHE)
  endif()
endif()

# ---- Required dependencies ----

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED)

# Boehm GC — the .pc file may live in /usr/local/lib/pkgconfig which CMake
# doesn't search by default.  Extend PKG_CONFIG_PATH then try pkg-config,
# with a find_library fallback for systems that have the lib but no .pc file.
if(NOT "$ENV{PKG_CONFIG_PATH}" STREQUAL "")
  set(ENV{PKG_CONFIG_PATH} "$ENV{PKG_CONFIG_PATH}:/usr/local/lib/pkgconfig")
else()
  set(ENV{PKG_CONFIG_PATH} "/usr/local/lib/pkgconfig")
endif()
# The garbage collector, behind src/gc.h: Boehm GC (the default), or
# curry's own collector, CURRY_GC=own (src/gc/, in development:
# docs/thoughts/own-collector-design-2026-12-26.md, section 8).
set(CURRY_GC "boehm" CACHE STRING "Garbage collector: boehm or own")
set_property(CACHE CURRY_GC PROPERTY STRINGS boehm own)
if(CURRY_GC STREQUAL "boehm")
  set(GC_BACKEND_SOURCES src/gc_boehm.c)
elseif(CURRY_GC STREQUAL "own")
  add_compile_definitions(CURRY_GC_OWN)
  set(GC_BACKEND_SOURCES src/gc/seg.c src/gc/own_heap.c src/gc/own_mark.c src/gc/own_threads.c)
else()
  message(FATAL_ERROR "CURRY_GC=${CURRY_GC}: choose boehm or own")
endif()
message(STATUS "Garbage collector: ${CURRY_GC}")

if(CURRY_GC STREQUAL "own")
  set(GC_FOUND TRUE)
  set(GC_LIBRARIES "")
  set(GC_INCLUDE_DIRS "")
  set(GC_CFLAGS_OTHER "")
else()
  pkg_check_modules(GC QUIET bdw-gc)
endif()

if(NOT GC_FOUND)
  find_library(GC_LIB_MANUAL NAMES gc
               HINTS /usr/local/lib /usr/lib
               PATH_SUFFIXES lib64 lib)
  find_path(GC_INCLUDE_MANUAL NAMES gc/gc.h gc.h
            HINTS /usr/local/include /usr/include)
  if(GC_LIB_MANUAL AND GC_INCLUDE_MANUAL)
    message(STATUS "Boehm GC found via find_library: ${GC_LIB_MANUAL}")
    set(GC_LIBRARIES    "${GC_LIB_MANUAL}")
    set(GC_INCLUDE_DIRS "${GC_INCLUDE_MANUAL}")
    set(GC_CFLAGS_OTHER "")
  else()
    message(FATAL_ERROR
      "Boehm GC not found.\n"
      "  Ubuntu/Debian : sudo apt install libgc-dev\n"
      "  macOS (brew)  : brew install bdw-gc\n"
      "  Other         : set PKG_CONFIG_PATH if installed to a custom prefix.")
  endif()
endif()

# GMP (arbitrary precision)
find_library(GMP_LIB NAMES gmp REQUIRED)
find_path(GMP_INCLUDE NAMES gmp.h REQUIRED)

# MPFR — arbitrary precision floating-point (built on GMP). Required: it is
# part of the numeric tower, not an option.
find_library(MPFR_LIB NAMES mpfr REQUIRED)
find_path(MPFR_INCLUDE NAMES mpfr.h REQUIRED)

# readline — optional, enhances the REPL with history and line editing
find_library(READLINE_LIB NAMES readline)
find_path(READLINE_INCLUDE NAMES readline/readline.h)

# ---- Core library ----

set(CORE_SOURCES
  src/gc.c
  ${GC_BACKEND_SOURCES}   # the collector chosen by CURRY_GC
  src/editor_assist.c
  src/chunk.c
  src/ir.c
  src/symbol.c
  src/curry_features.c
  src/numeric.c
  src/numtheory.c
  src/unicode.c
  src/unicode_tables.c
  src/port.c
  src/reader.c
  src/env.c
  src/runtime.c
  src/record_type.c
  src/akkadian_lang.c
  src/lang_registry.c
  src/builtins.c
  src/builtins_curry.c
  src/builtins_r6rs.c
  src/builtins_r7rs.c
  src/builtins_srfi.c
  src/core_library.c
  ${CMAKE_CURRENT_BINARY_DIR}/core_scm.c
  src/workpool.c
  src/set.c
  src/actors.c
  src/stm.c
  src/channel.c
  src/condition.c
  src/debug.c
  src/modules.c
  src/symbolic.c
  src/sx_pattern.c
  src/sx_rules.c
  src/sx_algebra.c
  src/sx_poly.c
  src/sx_solve.c
  src/sx_special.c
  src/symbolic_print.c
  src/quantum.c
  src/surreal.c
  src/multivec.c
  src/matrix.c
  src/spinor.c
  src/syntax_rules.c
  src/syntax_case.c
  src/profiling.c
  src/sampler.c
  src/compiler.c
  src/compiler_classic.c
  src/ir_lower.c
  src/ir_emit.c
  src/compiler_ir_checks.c
  src/vm.c
  src/scc.c
  src/runtime_init.c
  src/interrupt.c
  src/version_info.c
)

# vm.c uses computed gotos (GCC/Clang extension) for the dispatch table.
set_source_files_properties(src/vm.c PROPERTIES COMPILE_FLAGS "-Wno-gnu-label-as-value")


# ---- Build information for SRFI-176 (src/version_info.c) ----
#
# Two generated headers under ${CMAKE_BINARY_DIR}/generated:
#   build_static.h   written here, at configure time: platform, C compiler,
#                    compile and link flags, and the cache options this tree
#                    was configured with. A change to any of them makes CMake
#                    reconfigure, which rewrites the file.
#   build_dynamic.h  written at every build by cmake/BuildInfo.cmake: build
#                    date and git state. The file is replaced only when its
#                    content changes (the date is not counted), so
#                    version_info.c is not recompiled on every build.
option(CURRY_BUILD_INFO_PATHS
  "Put build-machine paths in SRFI-176 output (compiler and linker paths, -I/-L flags, install prefix, module search path, names of changed files)"
  OFF)
set(CURRY_GENERATED_DIR "${CMAKE_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${CURRY_GENERATED_DIR}")

function(curry_c_string out value)
  string(REPLACE "\\" "\\\\" v "${value}")
  string(REPLACE "\"" "\\\"" v "${v}")
  string(REPLACE "\n" " " v "${v}")
  string(REPLACE "\r" " " v "${v}")
  string(REPLACE "?" "\\?" v "${v}")   # no trigraphs (??/) in the C source
  string(REPLACE "<SEMI>" ";" v "${v}")   # see _curry_configure below
  # file(CONFIGURE ... @ONLY) would expand @name@; write the character as an
  # octal escape instead.
  string(REPLACE "@" "\\100" v "${v}")
  set(${out} "\"${v}\"" PARENT_SCOPE)
endfunction()

function(curry_c_string_array out)
  set(items "")
  foreach(item IN LISTS ARGN)
    curry_c_string(q "${item}")
    string(APPEND items "    ${q},\n")
  endforeach()
  set(${out} "${items}    NULL" PARENT_SCOPE)
endfunction()

string(TOUPPER "${CMAKE_BUILD_TYPE}" _curry_bt_upper)
set(_curry_cflags_all "${CMAKE_C_FLAGS} ${CMAKE_C_FLAGS_${_curry_bt_upper}}")
separate_arguments(_curry_compile_args UNIX_COMMAND "${_curry_cflags_all}")
separate_arguments(_curry_link_flags UNIX_COMMAND
  "${CMAKE_EXE_LINKER_FLAGS} ${CMAKE_EXE_LINKER_FLAGS_${_curry_bt_upper}}")
set(_curry_link_libs "")
foreach(l IN LISTS GC_LIBRARIES)
  if(l MATCHES "^-" OR l MATCHES "/")
    list(APPEND _curry_link_libs "${l}")
  else()
    list(APPEND _curry_link_libs "-l${l}")
  endif()
endforeach()
list(APPEND _curry_link_libs "${GMP_LIB}" "${MPFR_LIB}" -lm)

if(CURRY_BUILD_INFO_PATHS)
  set(_curry_cc "${CMAKE_C_COMPILER}")
else()
  # Keep the compiler's file name, flags that name no path, and libraries by
  # name (-lgmp instead of /opt/homebrew/lib/libgmp.dylib).
  get_filename_component(_curry_cc "${CMAKE_C_COMPILER}" NAME)
  set(_curry_keep "")
  foreach(a IN LISTS _curry_compile_args)
    if(NOT a MATCHES "/" AND NOT a MATCHES "^-(I|isystem|isysroot|F|iframework|L|include|iquote)")
      list(APPEND _curry_keep "${a}")
    endif()
  endforeach()
  set(_curry_compile_args ${_curry_keep})
  set(_curry_keep "")
  foreach(a IN LISTS _curry_link_flags)
    if(NOT a MATCHES "/" AND NOT a MATCHES "^-(I|isystem|isysroot|F|iframework|L|include|iquote)")
      list(APPEND _curry_keep "${a}")
    endif()
  endforeach()
  set(_curry_link_flags ${_curry_keep})
  set(_curry_keep "")
  foreach(a IN LISTS _curry_link_libs)
    if(a MATCHES "/")
      get_filename_component(a "${a}" NAME_WE)
      string(REGEX REPLACE "^lib" "" a "${a}")
      set(a "-l${a}")
    endif()
    list(APPEND _curry_keep "${a}")
  endforeach()
  set(_curry_link_libs ${_curry_keep})
endif()
set(_curry_compile_cmd "${_curry_cc}" ${_curry_compile_args})
set(_curry_link_cmd "${_curry_cc}" ${_curry_link_flags} ${_curry_link_libs})

# Cache options that decide what this binary contains.
get_cmake_property(_curry_cache_vars CACHE_VARIABLES)
set(_curry_configure "")
foreach(v IN LISTS _curry_cache_vars)
  if(v MATCHES "^(BUILD_[A-Z0-9_]+|CMAKE_BUILD_TYPE)$"
     OR (CURRY_BUILD_INFO_PATHS AND v MATCHES "^(CMAKE_INSTALL_PREFIX|CMAKE_PREFIX_PATH)$"))
    # A value such as CMAKE_PREFIX_PATH is itself a ;-list; keep it as one
    # element (curry_c_string turns <SEMI> back into ;).
    string(REPLACE ";" "<SEMI>" _value "${${v}}")
    list(APPEND _curry_configure "-D${v}=${_value}")
  endif()
endforeach()
list(SORT _curry_configure)

if(CURRY_BUILD_INFO_PATHS)
  set(_curry_paths_flag 1)
else()
  set(_curry_paths_flag 0)
endif()
curry_c_string(_q_platform "${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")
curry_c_string(_q_cc_version "${CMAKE_C_COMPILER_ID} ${CMAKE_C_COMPILER_VERSION}")
curry_c_string_array(_a_configure ${_curry_configure})
curry_c_string_array(_a_compile ${_curry_compile_cmd})
curry_c_string_array(_a_link ${_curry_link_cmd})

file(CONFIGURE OUTPUT "${CURRY_GENERATED_DIR}/build_static.h" CONTENT
"/* Generated by CMakeLists.txt at configure time. Do not edit. */
#define CURRY_BUILD_INFO_PATHS ${_curry_paths_flag}
#define CURRY_BUILD_PLATFORM ${_q_platform}
#define CURRY_BUILD_C_VERSION ${_q_cc_version}
static const char *const curry_build_configure[] = {
${_a_configure}
};
static const char *const curry_build_c_compile[] = {
${_a_compile}
};
static const char *const curry_build_c_link[] = {
${_a_link}
};
" @ONLY)

add_custom_target(curry_build_info
  COMMAND ${CMAKE_COMMAND}
    -DSRC_DIR=${CMAKE_CURRENT_SOURCE_DIR}
    -DOUT=${CURRY_GENERATED_DIR}/build_dynamic.h
    -DINFO_PATHS=${CURRY_BUILD_INFO_PATHS}
    -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/BuildInfo.cmake
  BYPRODUCTS ${CURRY_GENERATED_DIR}/build_dynamic.h
  COMMENT "Recording build date and git state"
  VERBATIM)

# scc_build_id.h: a hash of the compiler's sources, written into every .scc
# cache file so that a binary built from other sources refuses it (src/scc.c,
# SCC_FMT_VER v17). Run at every build; the file is replaced only when the
# hash changes.
add_custom_target(curry_scc_build_id
  COMMAND ${CMAKE_COMMAND}
    -DSRC_DIR=${CMAKE_CURRENT_SOURCE_DIR}
    -DOUT=${CURRY_GENERATED_DIR}/scc_build_id.h
    -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/SccBuildId.cmake
  BYPRODUCTS ${CURRY_GENERATED_DIR}/scc_build_id.h
  COMMENT "Hashing the compiler's sources for the .scc cache"
  VERBATIM)

# src/core.scm is embedded in the binary as a C string (core_library.c loads it
# at start-up). Done at configure time; editing the file reconfigures.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS src/core.scm)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/src/core.scm" _core_scm)
string(REPLACE "\\" "\\\\" _core_scm "${_core_scm}")
string(REPLACE "\"" "\\\"" _core_scm "${_core_scm}")
string(REPLACE "\n" "\\n\"\n\"" _core_scm "${_core_scm}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/core_scm.c.tmp"
     "/* generated from src/core.scm by CMakeLists.txt */\n#include \"core_library.h\"\nconst char core_library_source[] =\n\"${_core_scm}\";\n")
execute_process(COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_BINARY_DIR}/core_scm.c.tmp" "${CMAKE_CURRENT_BINARY_DIR}/core_scm.c")

add_library(curry_core STATIC ${CORE_SOURCES})
set_target_properties(curry_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
add_dependencies(curry_core curry_build_info curry_scc_build_id)
target_include_directories(curry_core PRIVATE ${CURRY_GENERATED_DIR})
target_include_directories(curry_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/src
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${GC_INCLUDE_DIRS}
  ${GMP_INCLUDE}
)
target_link_libraries(curry_core PUBLIC
  ${GC_LIBRARIES}
  ${GMP_LIB}
  Threads::Threads
  ${CMAKE_DL_LIBS}
  m
)
target_compile_options(curry_core PUBLIC ${GC_CFLAGS_OTHER})
if(GC_LIBRARY_DIRS)
  target_link_directories(curry_core PUBLIC ${GC_LIBRARY_DIRS})
endif()

# Main REPL executable
# api.c is compiled directly into the binary (not only into curry_core.a) so
# that --export-dynamic actually exports all curry_* public API symbols.
# Static archive members are only linked when referenced; direct object files
# are always included.
add_executable(curry src/main.c src/api.c)
target_link_libraries(curry PRIVATE curry_core)
# Export all curry_core symbols so dynamically-loaded modules can resolve them
# without linking their own private copy of curry_core (which would give each
# module a separate symbol-intern table, breaking eq? across module boundaries).
set_target_properties(curry PROPERTIES ENABLE_EXPORTS ON)

if(READLINE_LIB AND READLINE_INCLUDE)
  target_link_libraries(curry PRIVATE ${READLINE_LIB})
  target_compile_definitions(curry PRIVATE HAVE_READLINE)
  target_include_directories(curry PRIVATE ${READLINE_INCLUDE})
  message(STATUS "readline found — REPL will use readline")
else()
  message(STATUS "readline not found — REPL uses basic line editing")
endif()

# ---- MPFR (arbitrary precision floating-point) ----

message(STATUS "Found MPFR: ${MPFR_LIB}")
target_sources(curry_core PRIVATE src/mpfr_num.c)
target_include_directories(curry_core PUBLIC ${MPFR_INCLUDE})
target_link_libraries(curry_core PUBLIC ${MPFR_LIB})

# ---- FFI (libffi-backed foreign function interface) ----

option(BUILD_FFI "Build general C FFI (requires libffi)" OFF)
if(BUILD_FFI)
  find_package(PkgConfig REQUIRED)
  # On macOS/Homebrew libffi is keg-only; its pkgconfig is not on the default path.
  execute_process(
    COMMAND brew --prefix libffi
    OUTPUT_VARIABLE HOMEBREW_LIBFFI_PREFIX
    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  if(HOMEBREW_LIBFFI_PREFIX)
    set(ENV{PKG_CONFIG_PATH} "${HOMEBREW_LIBFFI_PREFIX}/lib/pkgconfig:$ENV{PKG_CONFIG_PATH}")
  endif()
  pkg_check_modules(LIBFFI REQUIRED libffi)
  message(STATUS "Found libffi ${LIBFFI_VERSION} — FFI enabled")
  message(STATUS "libffi include dirs: ${LIBFFI_INCLUDE_DIRS}")
  message(STATUS "libffi libraries: ${LIBFFI_LIBRARIES}")

  target_sources(curry_core PRIVATE src/ffi.c)
  target_compile_definitions(curry_core PUBLIC BUILD_FFI)
  # pkg_check_modules may return an empty INCLUDE_DIRS if the path is
  # considered standard; fall back to the homebrew prefix explicitly.
  if(LIBFFI_INCLUDE_DIRS)
    target_include_directories(curry_core PRIVATE ${LIBFFI_INCLUDE_DIRS})
  elseif(HOMEBREW_LIBFFI_PREFIX)
    target_include_directories(curry_core PRIVATE "${HOMEBREW_LIBFFI_PREFIX}/include")
  endif()
  target_link_libraries(curry_core PUBLIC ${LIBFFI_LIBRARIES})
  if(LIBFFI_LIBRARY_DIRS)
    target_link_directories(curry_core PUBLIC ${LIBFFI_LIBRARY_DIRS})
  elseif(HOMEBREW_LIBFFI_PREFIX)
    target_link_directories(curry_core PUBLIC "${HOMEBREW_LIBFFI_PREFIX}/lib")
  endif()
endif()

# ---- LLVM JIT backend (tiered compilation) ----

option(BUILD_LLVM "Build LLVM ORC JIT backend (tiered native compilation)" OFF)
if(BUILD_LLVM)
  find_package(LLVM REQUIRED CONFIG)
  message(STATUS "Found LLVM ${LLVM_PACKAGE_VERSION} — JIT backend enabled")
  message(STATUS "LLVM include dirs: ${LLVM_INCLUDE_DIRS}")

  # Source files for the JIT backend (C++ compilation units)
  set(LLVM_BACKEND_SOURCES
    src/llvm/gc_strategy.cpp
    src/llvm/jit.cpp
    src/llvm/perf_map.cpp
    src/llvm/bcjit.cpp
    src/llvm/curry_llvm.cpp
  )

  target_sources(curry_core PRIVATE ${LLVM_BACKEND_SOURCES})
  target_compile_definitions(curry_core PUBLIC BUILD_LLVM)
  target_include_directories(curry_core PRIVATE ${LLVM_INCLUDE_DIRS})
  target_compile_definitions(curry_core PRIVATE ${LLVM_DEFINITIONS})

  # Prefer the single shared libLLVM dylib to avoid duplicate-symbol crashes
  # when Mesa/llvmpipe also loads LLVM at runtime (e.g. Qt6 OpenGL on ARM).
  find_library(LLVM_DYLIB NAMES LLVM LLVM-${LLVM_VERSION_MAJOR}
               HINTS ${LLVM_LIBRARY_DIRS})
  if(LLVM_DYLIB)
    target_link_libraries(curry_core PUBLIC ${LLVM_DYLIB})
    message(STATUS "LLVM JIT libs: ${LLVM_DYLIB} (shared dylib)")
  else()
    llvm_map_components_to_libnames(LLVM_LIBS
      core support irreader orcjit executionengine runtimedyld
      native nativecodegen passes bitwriter object)
    target_link_libraries(curry_core PUBLIC ${LLVM_LIBS})
    message(STATUS "LLVM JIT libs: ${LLVM_LIBS}")
  endif()
endif()

# ---- Optional modules (shared libraries loaded at runtime) ----

option(BUILD_MODULE_F64VECTOR "Build f64vector typed numeric array module" ON)
option(BUILD_MODULE_TYPEDVEC  "Build typedvec module (SRFI-4 u8/s8/u16/s16/u32/s32/u64/s64 vectors)" ON)
option(BUILD_MODULE_JSON      "Build JSON module"                  ON)
option(BUILD_MODULE_SQLITE    "Build SQLite module"                ON)
option(BUILD_MODULE_NETWORK   "Build network module"               ON)
option(BUILD_MODULE_CRYPTO    "Build crypto module (base64/MD5/SHA)" ON)
option(BUILD_MODULE_LDAP      "Build LDAP/LDAPS module"            OFF)
option(BUILD_MODULE_STORAGE   "Build object storage module (S3/GCS/Azure/Swift)" ON)
option(BUILD_MODULE_HTTP      "Build HTTP client module (libcurl)"  ON)
option(BUILD_MODULE_GRAPHQL   "Build GraphQL client module"         ON)
option(BUILD_MODULE_NEO4J     "Build Neo4j module"                  ON)
option(BUILD_MODULE_PIPER     "Build Piper neural TTS module (requires libpiper -- see docs/reference/module-piper.md)" OFF)
option(BUILD_MODULE_REDIS     "Build Redis client module"           ON)
option(BUILD_MODULE_MQTT      "Build MQTT client module (Paho C)"   ON)
option(BUILD_MODULE_IMAGE     "Build PNG/JPEG/GIF image module"     ON)
option(BUILD_MODULE_GIT       "Build Git module (libgit2)"          ON)
option(BUILD_MODULE_VECDB     "Build vector DB module"              OFF)
option(BUILD_MODULE_QT6       "Build Qt6 graphics module"           OFF)
option(BUILD_MODULE_PLPLOT    "Build PLplot scientific plotting module" ON)
option(BUILD_MODULE_REGEX     "Build POSIX regex module"            ON)
option(BUILD_MODULE_SYNC      "Build mutex/condvar/semaphore module" ON)
option(BUILD_MODULE_FUTURE    "Build the futures module (work-pool futures)" ON)
option(BUILD_MODULE_MCP       "Build MCP server module"              ON)
option(BUILD_MODULE_LSP       "Build Language Server Protocol module" ON)
option(BUILD_MODULE_PROFILING "Build profiling consumer module"      ON)
option(BUILD_MODULE_POSIX     "Build POSIX filesystem/process module (SRFI-170 subset)" ON)
option(BUILD_MODULE_CODESETS  "Build codesets module (SRFI-238: errno/signal/http-status)" ON)
option(BUILD_JUPYTER_KERNEL   "Build the Jupyter kernel (xeus/xeus-zmq; not a (curry X) module -- a standalone executable, see docs/reference/jupyter-kernel.md)" OFF)

# Modules are loaded as (curry name), which maps to the path "curry/name.so".
# So the output file must be named "name.so" and placed in a "curry/" subdirectory
# of the module search path.  At build time we put them in build/curry/.

# Modules are loaded as (curry name) → path "curry/name.so".
# In the build tree we place them in build/mods/curry/ so the default
# search dir "mods" finds them.  Installed files go to lib/curry/modules/curry/.

file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/mods/curry)
file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/mods/curry/math)

# Sub-module helper for (curry math <name>) → curry/math/<name>.so
function(curry_math_module name)
  add_library(curry_math_${name} MODULE modules/math/${name}.c)
  if(APPLE)
    target_link_options(curry_math_${name} PRIVATE -undefined dynamic_lookup)
  endif()
  target_include_directories(curry_math_${name} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${GC_INCLUDE_DIRS}
    ${GMP_INCLUDE}
    ${MPFR_INCLUDE}
  )
  set_target_properties(curry_math_${name} PROPERTIES
    PREFIX ""
    OUTPUT_NAME "${name}"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/mods/curry/math"
  )
  install(TARGETS curry_math_${name} DESTINATION lib/curry/modules/curry/math)
endfunction()

curry_math_module(matrix)
curry_math_module(tensor)

function(curry_c_module name)
  add_library(curry_${name} MODULE modules/${name}/${name}.c)
  # Do NOT link curry_core here — modules resolve curry_core symbols from the
  # main binary at dlopen time (main binary is built with -rdynamic).  Linking
  # curry_core privately would embed a duplicate symbol-intern table, causing
  # symbols created by the module to be pointer-inequal to the same symbols in
  # the main binary and breaking frame_lookup.
  # On macOS the static linker rejects unresolved symbols by default; tell it
  # to defer resolution to dlopen time (same effect as -rdynamic on Linux).
  if(APPLE)
    target_link_options(curry_${name} PRIVATE -undefined dynamic_lookup)
  endif()
  target_include_directories(curry_${name} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${GC_INCLUDE_DIRS}
    ${GMP_INCLUDE}
    ${MPFR_INCLUDE}
  )
  set_target_properties(curry_${name} PROPERTIES
    PREFIX ""
    OUTPUT_NAME "${name}"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/mods/curry"
  )
  install(TARGETS curry_${name} DESTINATION lib/curry/modules/curry)
endfunction()

function(curry_cxx_module name)
  add_library(curry_${name} MODULE modules/${name}/${name}.cpp)
  # Same rationale as curry_c_module: no curry_core link; resolved from main binary.
  if(APPLE)
    target_link_options(curry_${name} PRIVATE -undefined dynamic_lookup)
  endif()
  target_include_directories(curry_${name} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${GC_INCLUDE_DIRS}
    ${GMP_INCLUDE}
    ${MPFR_INCLUDE}
  )
  set_target_properties(curry_${name} PROPERTIES
    PREFIX ""
    OUTPUT_NAME "${name}"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/mods/curry"
  )
  install(TARGETS curry_${name} DESTINATION lib/curry/modules/curry)
endfunction()

if(BUILD_MODULE_F64VECTOR)
  curry_c_module(f64vector)
  target_link_libraries(curry_f64vector PRIVATE m)
  message(STATUS "Building f64vector module (typed double[] arrays)")
endif()

if(BUILD_MODULE_TYPEDVEC)
  curry_c_module(typedvec)
  target_link_libraries(curry_typedvec PRIVATE ${GMP_LIB})
  message(STATUS "Building typedvec module (SRFI-4 u8/s8/u16/s16/u32/s32/u64/s64 vectors)")
endif()

if(BUILD_MODULE_JSON)
  curry_c_module(json)
endif()

if(BUILD_MODULE_SQLITE)
  find_package(SQLite3 QUIET)
  if(SQLite3_FOUND)
    curry_c_module(sqlite)
    target_link_libraries(curry_sqlite PRIVATE SQLite::SQLite3)
  else()
    message(WARNING "SQLite3 not found, skipping sqlite module")
  endif()
endif()

if(BUILD_MODULE_NETWORK)
  curry_c_module(network)
  # TLS client support (tcp-connect-tls) lives in its own file to keep
  # OpenSSL's includes/link isolated from the plain-socket code, but
  # compiles into the same curry_network.so target.
  target_sources(curry_network PRIVATE modules/network/tls.c)
  target_link_libraries(curry_network PRIVATE OpenSSL::SSL OpenSSL::Crypto)
  # SRFI 106 (Basic Socket Interface) native primitives -- same
  # one-file-per-concern pattern as tls.c above, no extra link deps
  # (plain POSIX sockets only).
  target_sources(curry_network PRIVATE modules/network/srfi106.c)
endif()

if(BUILD_MODULE_CRYPTO)
  curry_c_module(crypto)
  target_link_libraries(curry_crypto PRIVATE OpenSSL::Crypto)
endif()

if(BUILD_MODULE_LDAP)
  pkg_check_modules(LDAP QUIET ldap)
  if(LDAP_FOUND)
    curry_c_module(ldap)
    target_link_libraries(curry_ldap PRIVATE ${LDAP_LIBRARIES})
    target_include_directories(curry_ldap PRIVATE ${LDAP_INCLUDE_DIRS})
  else()
    find_library(LDAP_LIB NAMES ldap)
    if(LDAP_LIB)
      curry_c_module(ldap)
      target_link_libraries(curry_ldap PRIVATE ${LDAP_LIB})
    else()
      message(WARNING "libldap not found, skipping ldap module")
    endif()
  endif()
endif()


if(BUILD_MODULE_STORAGE)
  find_package(CURL QUIET)
  if(CURL_FOUND)
    curry_c_module(storage)
    target_link_libraries(curry_storage PRIVATE CURL::libcurl OpenSSL::Crypto)
  else()
    message(WARNING "libcurl not found — run: sudo apt install libcurl4-openssl-dev")
  endif()
endif()

if(BUILD_MODULE_HTTP)
  find_package(CURL QUIET)
  if(CURL_FOUND)
    curry_c_module(http)
    target_link_libraries(curry_http PRIVATE CURL::libcurl)
  else()
    message(WARNING "libcurl not found — http module disabled")
  endif()
endif()

if(BUILD_MODULE_GRAPHQL)
  find_package(CURL QUIET)
  if(CURL_FOUND)
    curry_c_module(graphql)
    target_link_libraries(curry_graphql PRIVATE CURL::libcurl)
  else()
    message(WARNING "libcurl not found — run: sudo apt install libcurl4-openssl-dev")
  endif()
endif()

if(BUILD_MODULE_NEO4J)
  curry_c_module(neo4j)
  find_package(OpenSSL QUIET)
  if(OpenSSL_FOUND)
    target_compile_definitions(curry_neo4j PRIVATE HAVE_NEO4J_TLS)
    target_link_libraries(curry_neo4j PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    message(STATUS "Neo4j TLS support enabled (OpenSSL ${OPENSSL_VERSION})")
  else()
    message(STATUS "Neo4j TLS support disabled (OpenSSL not found)")
  endif()
endif()

# Piper (https://github.com/OHF-Voice/piper1-gpl) has no system package yet --
# build libpiper/ from that repo yourself first (see docs/reference/
# module-piper.md), then either install it to a default search path or pass
# -DPIPER_ROOT=<install prefix> (the libpiper build's own -DCMAKE_INSTALL_PREFIX).
if(BUILD_MODULE_PIPER)
  find_path(PIPER_INCLUDE_DIR NAMES piper.h HINTS "${PIPER_ROOT}/include")
  find_library(PIPER_LIB NAMES piper HINTS "${PIPER_ROOT}/lib")
  find_library(ONNXRUNTIME_LIB NAMES onnxruntime HINTS "${PIPER_ROOT}/lib")
  if(NOT PIPER_INCLUDE_DIR OR NOT PIPER_LIB OR NOT ONNXRUNTIME_LIB)
    message(FATAL_ERROR
      "BUILD_MODULE_PIPER=ON but libpiper/onnxruntime were not found.\n"
      "  1. git clone https://github.com/OHF-Voice/piper1-gpl\n"
      "  2. cd piper1-gpl/libpiper && cmake -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=$PWD/install\n"
      "     cmake --build build --config Release && cmake --install build --config Release\n"
      "  3. Re-run curry's own cmake configure with -DPIPER_ROOT=<that install prefix>")
  endif()
  curry_c_module(piper)
  target_include_directories(curry_piper PRIVATE ${PIPER_INCLUDE_DIR})
  target_link_libraries(curry_piper PRIVATE ${PIPER_LIB} ${ONNXRUNTIME_LIB})
  if(APPLE)
    # Native direct-to-speaker playback (piper-speak-async) via CoreAudio's
    # AudioQueue API -- always present on macOS, nothing extra to install.
    target_link_libraries(curry_piper PRIVATE "-framework AudioToolbox")
  elseif(UNIX)
    # ALSA is optional, not required: piper-save (WAV file output) never
    # touches an audio device at all, and piper.c's own runtime fallback
    # (no PIPER_HAVE_COREAUDIO/PIPER_HAVE_ALSA) raises a clear error from
    # piper-speak-async specifically rather than failing to build or
    # crashing, so it's safe to build without it.
    find_library(ALSA_LIB NAMES asound)
    find_path(ALSA_INCLUDE_DIR NAMES alsa/asoundlib.h)
    if(ALSA_LIB AND ALSA_INCLUDE_DIR)
      target_link_libraries(curry_piper PRIVATE ${ALSA_LIB})
      target_include_directories(curry_piper PRIVATE ${ALSA_INCLUDE_DIR})
      # Without this, piper.c's own #if defined(PIPER_BUILD_HAVE_ALSA)
      # guard (modules/piper/piper.c) stays false even though ALSA was
      # just linked above -- the module would silently compile with NO
      # native audio backend on Linux at all, always falling into the
      # "no native audio output" runtime-error fallback regardless of
      # whether ALSA is actually present. Found missing here on a
      # self-review pass before this was ever wired up correctly.
      target_compile_definitions(curry_piper PRIVATE PIPER_BUILD_HAVE_ALSA)
      message(STATUS "Piper: ALSA found -- piper-speak-async (direct-to-speaker) enabled")
    else()
      message(WARNING "Piper: ALSA (libasound-dev/alsa-lib-devel) not found -- "
                       "piper-speak-async will raise at runtime; piper-save (WAV file output) still works")
    endif()
  endif()
endif()

if(BUILD_MODULE_REDIS)
  curry_c_module(redis)
  find_package(OpenSSL QUIET)
  if(OpenSSL_FOUND)
    target_compile_definitions(curry_redis PRIVATE HAVE_REDIS_TLS)
    target_link_libraries(curry_redis PRIVATE OpenSSL::SSL OpenSSL::Crypto)
    message(STATUS "Redis TLS support enabled (OpenSSL ${OPENSSL_VERSION})")
  else()
    message(STATUS "Redis TLS support disabled (OpenSSL not found)")
  endif()
endif()

if(BUILD_MODULE_MQTT)
  find_path(PAHO_INCLUDE_DIR MQTTClient.h
    HINTS /opt/homebrew/include /usr/local/include /usr/include)
  find_library(PAHO_CS_LIB NAMES paho-mqtt3cs
    HINTS /opt/homebrew/lib /usr/local/lib /usr/lib)
  find_library(PAHO_C_LIB NAMES paho-mqtt3c
    HINTS /opt/homebrew/lib /usr/local/lib /usr/lib)
  if(PAHO_INCLUDE_DIR AND (PAHO_CS_LIB OR PAHO_C_LIB))
    curry_c_module(mqtt)
    target_include_directories(curry_mqtt PRIVATE ${PAHO_INCLUDE_DIR})
    if(PAHO_CS_LIB)
      target_link_libraries(curry_mqtt PRIVATE ${PAHO_CS_LIB} Threads::Threads)
      target_compile_definitions(curry_mqtt PRIVATE HAVE_MQTT_TLS)
      message(STATUS "MQTT module enabled with TLS (libpaho-mqtt3cs)")
    else()
      target_link_libraries(curry_mqtt PRIVATE ${PAHO_C_LIB} Threads::Threads)
      message(STATUS "MQTT module enabled without TLS (libpaho-mqtt3c)")
    endif()
  else()
    message(STATUS "MQTT module disabled — install: brew install libpaho-mqtt / sudo apt install libpaho-mqtt-dev")
  endif()
endif()

if(BUILD_MODULE_IMAGE)
  find_package(PNG QUIET)
  find_package(JPEG QUIET)
  if(PNG_FOUND OR JPEG_FOUND)
    curry_c_module(image)
    if(PNG_FOUND)
      target_link_libraries(curry_image PRIVATE PNG::PNG)
      target_compile_definitions(curry_image PRIVATE HAVE_PNG)
    endif()
    if(JPEG_FOUND)
      target_link_libraries(curry_image PRIVATE JPEG::JPEG)
      target_compile_definitions(curry_image PRIVATE HAVE_JPEG)
    endif()
  else()
    message(WARNING "libpng and libjpeg not found, skipping image module")
  endif()
endif()

if(BUILD_MODULE_GIT)
  pkg_check_modules(LIBGIT2 QUIET libgit2)
  if(LIBGIT2_FOUND)
    curry_c_module(git)
    target_link_libraries(curry_git PRIVATE ${LIBGIT2_LIBRARIES})
    target_include_directories(curry_git PRIVATE ${LIBGIT2_INCLUDE_DIRS})
    if(LIBGIT2_LIBRARY_DIRS)
      target_link_directories(curry_git PRIVATE ${LIBGIT2_LIBRARY_DIRS})
    endif()
  else()
    find_library(LIBGIT2_LIB NAMES git2)
    find_path(LIBGIT2_INCLUDE NAMES git2.h)
    if(LIBGIT2_LIB AND LIBGIT2_INCLUDE)
      curry_c_module(git)
      target_link_libraries(curry_git PRIVATE ${LIBGIT2_LIB})
      target_include_directories(curry_git PRIVATE ${LIBGIT2_INCLUDE})
    else()
      message(WARNING "libgit2 not found, skipping git module")
    endif()
  endif()
endif()

if(BUILD_MODULE_VECDB)
  # Uses usearch or hnswlib via C wrapper
  curry_cxx_module(vecdb)
endif()

if(BUILD_MODULE_QT6)
  find_package(Qt6 QUIET COMPONENTS Core Gui Widgets OpenGL OpenGLWidgets)
  if(NOT Qt6_FOUND AND APPLE)
    # Homebrew's umbrella "qt" formula (what `brew --prefix qt@6` resolves
    # to) does not symlink Qt6Config.cmake into its own lib/cmake/Qt6 —
    # only the "qtbase" keg it depends on actually ships it. Fall back to
    # asking brew for qtbase directly before giving up.
    find_program(CURRY_BREW_EXE brew)
    if(CURRY_BREW_EXE)
      execute_process(
        COMMAND ${CURRY_BREW_EXE} --prefix qtbase
        OUTPUT_VARIABLE CURRY_QTBASE_PREFIX
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
      if(CURRY_QTBASE_PREFIX AND EXISTS "${CURRY_QTBASE_PREFIX}/lib/cmake/Qt6")
        # Prepend (not append): a broken umbrella "qt" prefix earlier in the
        # list can shadow qtbase's working Qt6*Targets.cmake files with its
        # own dangling ones and produce confusing "referenced file not
        # found" errors even after qtbase is added. qtbase must win.
        list(PREPEND CMAKE_PREFIX_PATH "${CURRY_QTBASE_PREFIX}")
        find_package(Qt6 QUIET COMPONENTS Core Gui Widgets OpenGL OpenGLWidgets)
      endif()
    endif()
  endif()
  if(Qt6_FOUND)
    curry_cxx_module(qt6)
    set_target_properties(curry_qt6 PROPERTIES AUTOMOC ON)
    target_link_libraries(curry_qt6 PRIVATE
      Qt6::Core Qt6::Gui Qt6::Widgets Qt6::OpenGL Qt6::OpenGLWidgets)
    message(STATUS "Qt6 ${Qt6_VERSION} found — building qt6 module")
    # gpu-* layer (modules/qt6/gpu.cpp): QRhi (Metal/Vulkan/D3D/GL) via
    # QRhiWidget, which needs Qt >= 6.7, plus QShaderBaker from the separate
    # ShaderTools package for runtime GLSL -> SPIR-V/MSL/HLSL compilation.
    # Optional: without either, the module builds exactly as before.
    option(BUILD_QT6_GPU "Build the QRhi gpu-* layer of the qt6 module" ON)
    if(BUILD_QT6_GPU)
      if(Qt6_VERSION VERSION_LESS 6.7)
        message(WARNING "Qt6 ${Qt6_VERSION} < 6.7 (no QRhiWidget) — qt6 gpu-* layer skipped")
      else()
        find_package(Qt6 QUIET COMPONENTS GuiPrivate ShaderTools ShaderToolsPrivate)
        # Qt6Config looks up its components with NO_DEFAULT_PATH, so
        # CMAKE_PREFIX_PATH is ignored for them, and Homebrew installs
        # qtshadertools in its own keg, outside qtbase's prefix.  So ask for
        # the component packages directly, in every CMAKE_PREFIX_PATH entry
        # (the Homebrew formula passes the qtshadertools keg there) and, on
        # macOS, wherever `brew --prefix qtshadertools` says.
        if(NOT TARGET Qt6::ShaderToolsPrivate)
          set(_curry_st_prefixes ${CMAKE_PREFIX_PATH})
          if(APPLE)
            find_program(CURRY_BREW_EXE brew)
            if(CURRY_BREW_EXE)
              execute_process(
                COMMAND ${CURRY_BREW_EXE} --prefix qtshadertools
                OUTPUT_VARIABLE CURRY_QTSHADERTOOLS_PREFIX
                OUTPUT_STRIP_TRAILING_WHITESPACE
                ERROR_QUIET)
              if(CURRY_QTSHADERTOOLS_PREFIX)
                list(APPEND _curry_st_prefixes "${CURRY_QTSHADERTOOLS_PREFIX}")
              endif()
            endif()
          endif()
          foreach(_prefix ${_curry_st_prefixes})
            if(NOT TARGET Qt6::ShaderToolsPrivate AND EXISTS "${_prefix}/lib/cmake/Qt6ShaderToolsPrivate")
              foreach(_pkg Qt6ShaderTools Qt6ShaderToolsPrivate)
                find_package(${_pkg} CONFIG QUIET
                  PATHS "${_prefix}/lib/cmake/${_pkg}"
                  NO_DEFAULT_PATH)
              endforeach()
            endif()
          endforeach()
        endif()
        if(TARGET Qt6::ShaderToolsPrivate AND TARGET Qt6::GuiPrivate)
          target_sources(curry_qt6 PRIVATE modules/qt6/gpu.cpp)
          # QRhi and QShaderBaker are public API with limited compatibility
          # guarantees; Qt ships their headers (rhi/qrhi.h,
          # rhi/qshaderbaker.h) through the *Private targets.
          target_link_libraries(curry_qt6 PRIVATE Qt6::GuiPrivate Qt6::ShaderToolsPrivate)
          target_compile_definitions(curry_qt6 PRIVATE CURRY_QT6_GPU)
          set(CURRY_QT6_GPU_BUILT ON)   # tests/CMakeLists.txt registers gpu_tests
          message(STATUS "Qt6 ShaderTools found — building qt6 gpu-* (QRhi) layer")
        else()
          message(WARNING "Qt6 ShaderTools not found — qt6 gpu-* layer skipped "
                          "(Debian/Ubuntu: qt6-shadertools-dev, Homebrew: qtshadertools)")
        endif()
      endif()
    endif()
    if(APPLE)
      # Bake in Homebrew's platform-plugins directory (libqcocoa.dylib etc.)
      # so the module works without the user having to set
      # QT_QPA_PLATFORM_PLUGIN_PATH themselves — see ensure_app() in
      # modules/qt6/qt6.cpp. Qt6_DIR is <prefix>/lib/cmake/Qt6; Homebrew
      # installs plugins under <prefix>/share/qt/plugins. This layout is
      # Homebrew-specific, so it's scoped to APPLE rather than applied to
      # every platform's Qt6_DIR guess.
      get_filename_component(CURRY_QT6_PREFIX "${Qt6_DIR}/../../.." ABSOLUTE)
      set(CURRY_QT6_PLUGIN_DIR "${CURRY_QT6_PREFIX}/share/qt/plugins")
      if(EXISTS "${CURRY_QT6_PLUGIN_DIR}/platforms")
        target_compile_definitions(curry_qt6 PRIVATE
          "CURRY_QT6_PLUGIN_DIR=\"${CURRY_QT6_PLUGIN_DIR}\"")
      endif()
    endif()
  else()
    message(WARNING "Qt6 not found, skipping qt6 module")
  endif()
endif()

if(BUILD_JUPYTER_KERNEL)
  # xeus/xeus-zmq/xtl/cppzmq/nlohmann_json are conda-forge packages, not
  # available via Homebrew -- point CMAKE_PREFIX_PATH at a micromamba/conda
  # env that has them, e.g.:
  #   micromamba create -n curry-jupyter -c conda-forge xeus xeus-zmq xtl cppzmq nlohmann_json
  #   cmake -B build -DBUILD_JUPYTER_KERNEL=ON \
  #     -DCMAKE_PREFIX_PATH="$HOME/mamba/envs/curry-jupyter"
  find_package(xeus QUIET)
  find_package(xeus-zmq QUIET)
  if(xeus_FOUND AND xeus-zmq_FOUND)
    # Same rationale as the `curry` binary above: api.c compiled directly in
    # (not only via curry_core.a, whose members are only pulled in when
    # referenced) plus ENABLE_EXPORTS, so a notebook cell's (import (curry
    # X)) can dlopen a C module and have it resolve curry_core symbols
    # against this process -- without this, every C module import silently
    # fails to resolve its expected symbols at dlopen time.
    add_executable(curry_jupyter
      modules/jupyter/main.cpp
      modules/jupyter/interpreter.cpp
      src/api.c)
    target_include_directories(curry_jupyter PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/src
      ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(curry_jupyter PRIVATE curry_core xeus xeus-zmq)
    set_target_properties(curry_jupyter PROPERTIES
      OUTPUT_NAME "curry_jupyter"
      ENABLE_EXPORTS ON)
    install(TARGETS curry_jupyter DESTINATION bin)
    message(STATUS "xeus ${xeus_VERSION} found — building Jupyter kernel (curry_jupyter)")
  else()
    message(WARNING "xeus/xeus-zmq not found (conda-forge only, not Homebrew) -- skipping Jupyter kernel; see BUILD_JUPYTER_KERNEL's option help")
  endif()
endif()

if(BUILD_MODULE_PLPLOT)
  pkg_check_modules(PLPLOT QUIET plplot)
  if(PLPLOT_FOUND)
    curry_c_module(plplot)
    target_include_directories(curry_plplot PRIVATE ${PLPLOT_INCLUDE_DIRS})
    target_link_directories(curry_plplot PRIVATE ${PLPLOT_LIBRARY_DIRS})
    target_link_libraries(curry_plplot PRIVATE ${PLPLOT_LIBRARIES})
    target_compile_options(curry_plplot PRIVATE ${PLPLOT_CFLAGS_OTHER})
    message(STATUS "PLplot ${PLPLOT_VERSION} found — building plplot module")
  else()
    message(WARNING "PLplot not found, skipping plplot module (Linux: sudo apt install libplplot-dev  |  macOS: brew install plplot)")
  endif()
endif()

if(BUILD_MODULE_REGEX)
  curry_c_module(regex)
  message(STATUS "Building regex module (system POSIX regex.h)")
endif()

if(BUILD_MODULE_POSIX)
  curry_c_module(posix)
  message(STATUS "Building posix module (SRFI-170 subset, system libc)")
endif()

if(BUILD_MODULE_CODESETS)
  curry_c_module(codesets)
  message(STATUS "Building codesets module (SRFI-238, system libc)")
endif()

if(BUILD_MODULE_SYNC)
  curry_c_module(sync)
  # The C half is (curry sync-core); (curry sync) is the Scheme library
  # lib/curry/modules/curry/sync.scm over it, which defines with-mutex over
  # dynamic-wind so a continuation can be captured inside it.
  set_target_properties(curry_sync PROPERTIES OUTPUT_NAME "sync-core")
  # A build directory made before the split still has sync.so; the loader tries
  # .so before .scm, so it would hide sync.scm. Remove it after each build.
  add_custom_command(TARGET curry_sync POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E remove -f
      "${CMAKE_BINARY_DIR}/mods/curry/sync.so" "${CMAKE_BINARY_DIR}/mods/curry/sync.dylib")
  message(STATUS "Building sync module (pthreads mutex/condvar/semaphore)")
endif()

if(BUILD_MODULE_FUTURE)
  curry_c_module(future)
  message(STATUS "Building future module (futures on the work pool)")
endif()

if(BUILD_MODULE_MCP)
  find_package(OpenSSL REQUIRED)
  # Multi-source module — expand the macro manually so we can add mcp_auth.c
  add_library(curry_mcp MODULE
    modules/mcp/mcp.c
    modules/mcp/mcp_auth.c)
  if(APPLE)
    target_link_options(curry_mcp PRIVATE -undefined dynamic_lookup)
  endif()
  target_include_directories(curry_mcp PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${GC_INCLUDE_DIRS}
    ${GMP_INCLUDE}
    ${MPFR_INCLUDE}
    ${OPENSSL_INCLUDE_DIR})
  target_link_libraries(curry_mcp PRIVATE OpenSSL::SSL OpenSSL::Crypto)
  set_target_properties(curry_mcp PROPERTIES
    PREFIX ""
    OUTPUT_NAME "mcp"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/mods/curry")
  install(TARGETS curry_mcp DESTINATION lib/curry/modules/curry)
  message(STATUS "Building MCP server module (OAuth2, OpenSSL ${OPENSSL_VERSION})")
endif()

if(BUILD_MODULE_LSP)
  curry_c_module(lsp)
  # editor_assist.c is in curry_core for the Jupyter kernel, but nothing in the
  # main binary references it, so the linker drops it from the static library
  # and lsp.so would find no assist_* symbols at dlopen. Compile it into the
  # module too; its calls into the core still resolve from the main binary.
  target_sources(curry_lsp PRIVATE src/editor_assist.c)
  message(STATUS "Building Language Server Protocol module")
endif()

if(BUILD_MODULE_PROFILING)
  curry_c_module(profiling)
  message(STATUS "Building profiling consumer module")
endif()

if(BUILD_MODULE_RPI)
  if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "BUILD_MODULE_RPI is only supported on Linux")
  endif()
  pkg_check_modules(GPIOD QUIET libgpiod)
  if(GPIOD_FOUND)
    curry_c_module(rpi)
    target_include_directories(curry_rpi PRIVATE ${GPIOD_INCLUDE_DIRS})
    target_link_libraries(curry_rpi PRIVATE ${GPIOD_LINK_LIBRARIES})   # full path: another prefix works
    message(STATUS "Building rpi module (GPIO/I2C/SPI/PWM/Camera/UART/1-Wire/Watchdog) with libgpiod ${GPIOD_VERSION}")
  else()
    find_library(GPIOD_LIB NAMES gpiod)
    find_path(GPIOD_INCLUDE NAMES gpiod.h)
    if(GPIOD_LIB AND GPIOD_INCLUDE)
      curry_c_module(rpi)
      target_include_directories(curry_rpi PRIVATE ${GPIOD_INCLUDE})
      target_link_libraries(curry_rpi PRIVATE ${GPIOD_LIB})
      message(STATUS "Building rpi module (GPIO/I2C/SPI/PWM/Camera/UART/1-Wire/Watchdog)")
    else()
      message(FATAL_ERROR "BUILD_MODULE_RPI requires libgpiod: sudo apt install libgpiod-dev")
    endif()
  endif()
  # As for sync above: the C half is (curry rpi-core), under the Scheme library
  # lib/curry/modules/curry/rpi.scm, and an old rpi.so would hide that library.
  set_target_properties(curry_rpi PROPERTIES OUTPUT_NAME "rpi-core")
  add_custom_command(TARGET curry_rpi POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E remove -f "${CMAKE_BINARY_DIR}/mods/curry/rpi.so")
endif()

# ---- Tests ----

enable_testing()
add_subdirectory(tests)

# ---- Install ----

install(TARGETS curry DESTINATION ${CMAKE_INSTALL_BINDIR})
install(TARGETS curry_core DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/curry)
# Scheme source modules (gravity.scm etc.) — placed so <exe>/../lib/curry/modules finds them:
# "lib" as for the C modules, not CMAKE_INSTALL_LIBDIR, which can be lib64 (#919).
# Matches both extensions the module loader itself accepts at a given
# library path (modules.c tries .sld before .scm): the top-level SRFI
# shims (srfi/N.sld, srfi/srfi-N.sld) are pure re-export manifests with
# no implementation of their own, distinct from the real .scm
# implementation files they import.
install(DIRECTORY lib/curry/modules/
        DESTINATION lib/curry/modules
        OPTIONAL
        FILES_MATCHING PATTERN "*.scm" PATTERN "*.sld")

# Documentation
install(DIRECTORY docs/
        DESTINATION ${CMAKE_INSTALL_DOCDIR}
        FILES_MATCHING PATTERN "*.md" PATTERN "*.pdf")
install(FILES README.md LICENSE
        DESTINATION ${CMAKE_INSTALL_DOCDIR})

# ---- Packaging (CPack / .deb) ----
#
# For packages that go to other computers, configure with
# -DCMAKE_INSTALL_RPATH_USE_LINK_PATH=OFF, or they carry this computer's library paths.

set(CPACK_PACKAGE_NAME              "curry-scheme")
set(CPACK_PACKAGE_VENDOR            "Chris Ó Luanaigh")
set(CPACK_PACKAGE_CONTACT           "metanoia@gmail.com")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
    "Curry Scheme — R7RS interpreter with actor concurrency and extended numerics")
set(CPACK_PACKAGE_DESCRIPTION "\
R7RS Scheme interpreter featuring Boehm GC, GMP arbitrary-precision\
 arithmetic, actor-model concurrency (pthreads), Clifford algebra\
 multivectors, and a built-in computer algebra system with symbolic\
 differentiation, integration (definite and indefinite), polynomial\
 operations (expand, collect, degree), Wirtinger calculus, fractional\
 calculus, and a full transcendental function library. Rich optional\
 module system: JSON, SQLite, Redis, S3/Azure/GCS, GraphQL, Git,\
 image I/O, Qt6, PLplot.")
set(CPACK_RESOURCE_FILE_LICENSE     "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
set(CPACK_RESOURCE_FILE_README      "${CMAKE_CURRENT_SOURCE_DIR}/README.md")

# DEB + RPM
set(CPACK_GENERATOR                 "DEB;RPM")
set(CPACK_PACKAGE_VERSION           "${PROJECT_VERSION}")
set(CPACK_DEBIAN_FILE_NAME          DEB-DEFAULT)   # curry-scheme_1.7.0_<arch>.deb
set(CPACK_DEBIAN_PACKAGE_RELEASE    "1")           # reset to 1 on upstream bumps; bump for packaging-only changes
set(CPACK_PACKAGING_INSTALL_PREFIX  "/usr")
set(CPACK_DEBIAN_PACKAGE_SECTION    "interpreters")
set(CPACK_DEBIAN_PACKAGE_PRIORITY   "optional")

# Hard runtime deps — always required regardless of which modules are built
# libsqlite3-0 is included because the sqlite module is always compiled into the package
set(CPACK_DEBIAN_PACKAGE_DEPENDS
    "libgc1t64 | libgc1 | libgc2, libgmp10, libmpfr6, libreadline8 | libreadline8t64 | libreadline9, libsqlite3-0")

# Optional modules — only needed if those modules were built into this package.
# libhdf5 is the one exception: (curry hdf5) is pure Scheme + FFI and dlopen's
# it at runtime rather than linking at build time, so it's recommended
# regardless of build configuration — package name suffixes drift across
# Debian/Ubuntu releases (worth re-checking against current targets).
set(CPACK_DEBIAN_PACKAGE_RECOMMENDS
    "libssl3 | libssl1.1, \
     libcurl4 | libcurl4t64, \
     libgit2-1.1 | libgit2-1.5 | libgit2-1.7 | libgit2-1.9, \
     libpng16-16 | libpng16-16t64, \
     libjpeg-turbo8 | libjpeg62-turbo | libjpeg-turbo9, \
     libpaho-mqtt3cs1 | libpaho-mqtt3c1, \
     libldap-2.5-0 | libldap-2.4-2, \
     libhdf5-103 | libhdf5-200 | libhdf5-cpp-103")

# Heavy optional modules — useful but not installed by default
set(CPACK_DEBIAN_PACKAGE_SUGGESTS
    "libqt6widgets6, libqt6opengl6, \
     libplplot19 | libplplot17")

# RPM-specific
set(CPACK_RPM_FILE_NAME             RPM-DEFAULT)
set(CPACK_RPM_PACKAGE_RELEASE       "1")
set(CPACK_RPM_PACKAGE_LICENSE       "GPL-3.0-only")
set(CPACK_RPM_PACKAGE_GROUP         "Development/Languages")
set(CPACK_RPM_PACKAGE_REQUIRES
    "gc >= 8.0, gmp >= 6.0, mpfr >= 4.0, readline >= 8.0, sqlite-libs")
set(CPACK_RPM_PACKAGE_RECOMMENDS
    "openssl-libs, libcurl, libgit2, libpng, libjpeg-turbo, paho-c, openldap, hdf5")
set(CPACK_RPM_PACKAGE_SUGGESTS
    "qt6-qtbase, plplot")

include(CPack)
