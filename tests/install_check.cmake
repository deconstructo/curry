# Installs the build into a scratch folder and runs the installed curry from there.
# Covers: the installed program finds the same shared libraries as the built one (#917:
# the install step removed its library path) and the installed Scheme and C modules
# (#919: the Scheme libraries went to CMAKE_INSTALL_LIBDIR, which can be lib64).
#
# cmake -DBUILD=<build folder> -DBINDIR=<bin> -DCONFIG=<type> -DMODULE=<a C module or empty> -P install_check.cmake

set(prefix "${BUILD}/install-check")
file(REMOVE_RECURSE "${prefix}")
unset(ENV{DESTDIR})
unset(ENV{CURRY_MODULE_PATH})
unset(ENV{LD_LIBRARY_PATH})
# cmake writes a list of the installed files. Move that of a real install away for the
# moment; after "sudo cmake --install" it belongs to root and could not be written.
set(list "${BUILD}/install_manifest.txt")
if(EXISTS "${list}")
  file(RENAME "${list}" "${list}.kept")
endif()
execute_process(COMMAND ${CMAKE_COMMAND} --install "${BUILD}" --prefix "${prefix}" --config "${CONFIG}"
  RESULT_VARIABLE status OUTPUT_QUIET)
file(REMOVE "${list}")
if(EXISTS "${list}.kept")
  file(RENAME "${list}.kept" "${list}")
endif()
if(status)
  message(FATAL_ERROR "the install step failed")
endif()

set(import "(import (scheme base) (scheme write) (srfi 1)")
if(MODULE)
  string(APPEND import " (curry ${MODULE})")
endif()
file(WRITE "${prefix}/check.scm" "${import})\n(display (fold + 0 (iota 5)))\n")
execute_process(COMMAND "${prefix}/${BINDIR}/curry" --clear-cache check.scm
  WORKING_DIRECTORY "${prefix}" RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err)
file(REMOVE_RECURSE "${prefix}")
if(status OR NOT out STREQUAL "10")
  message(FATAL_ERROR "the installed curry failed (${status}): ${out} ${err}")
endif()
