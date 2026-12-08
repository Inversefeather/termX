# Stage the runtime DLLs next to the test executables.
#
# TermX.exe and its DLLs live in bin/, while test executables live in
# bin/tests/.  Windows resolves imports from the executable's own folder, so
# each test needs a local copy of the DLLs it links against.  Missing DLLs are
# skipped instead of failing the build: a fresh checkout may not have populated
# bin/ with the third-party runtime yet.

if(NOT DEFINED TX_SOURCE_DIR OR NOT DEFINED TX_TEST_DIR)
  message(FATAL_ERROR "TX_SOURCE_DIR and TX_TEST_DIR must be provided")
endif()

file(MAKE_DIRECTORY "${TX_TEST_DIR}")

set(TX_RUNTIME_DLLS
  libcrypto-3-x64.dll
  libjsoncpp-26.dll
  libssh2-1.dll
  libssl-3-x64.dll)

foreach(_dll IN LISTS TX_RUNTIME_DLLS)
  set(_src "${TX_SOURCE_DIR}/${_dll}")
  if(EXISTS "${_src}")
    configure_file("${_src}" "${TX_TEST_DIR}/${_dll}" COPYONLY)
  else()
    message(STATUS "runtime dependency not found, skipped: ${_src}")
  endif()
endforeach()
