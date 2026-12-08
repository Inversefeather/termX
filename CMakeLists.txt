cmake_minimum_required(VERSION 3.20)
project(TermX VERSION 1.7.0 LANGUAGES CXX)

# Semantic version: project() VERSION is the single source of truth.
# Generate a C++ header and a Windows VERSIONINFO resource from it.
set(TX_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${TX_GENERATED_DIR}")
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/src/Version.h.in"
               "${TX_GENERATED_DIR}/Version.h" @ONLY)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/resources/Version.rc.in"
               "${CMAKE_CURRENT_BINARY_DIR}/Version.rc" @ONLY)

# bin/ holds only shipped artifacts (TermX.exe + runtime DLLs).
# bin/tests/ holds test executables and their staged DLL copies.
set(TX_BIN_DIR "${CMAKE_CURRENT_SOURCE_DIR}/bin")
set(TX_TEST_DIR "${TX_BIN_DIR}/tests")
file(MAKE_DIRECTORY "${TX_BIN_DIR}" "${TX_TEST_DIR}")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBSSH2 REQUIRED libssh2)
pkg_check_modules(JSONCPP REQUIRED jsoncpp)

file(GLOB_RECURSE TX_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp)
set(TX_APP_SOURCES ${TX_SOURCES})
list(FILTER TX_APP_SOURCES EXCLUDE REGEX ".*/tests/.*")

find_program(TX_RC_COMPILER NAMES windres REQUIRED)
set(TX_RC_INPUT "${CMAKE_CURRENT_SOURCE_DIR}/resources/TermX.rc")
set(TX_RC_OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/TermX.rc.o")
add_custom_command(
  OUTPUT "${TX_RC_OUTPUT}"
  COMMAND "${TX_RC_COMPILER}" -I "${CMAKE_CURRENT_SOURCE_DIR}/src"
          -i "${TX_RC_INPUT}" -o "${TX_RC_OUTPUT}"
  DEPENDS "${TX_RC_INPUT}"
          "${CMAKE_CURRENT_SOURCE_DIR}/resources/TermX.ico"
          "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/resource.h"
  WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
  VERBATIM)

set(TX_VERSION_RC_INPUT "${CMAKE_CURRENT_BINARY_DIR}/Version.rc")
set(TX_VERSION_RC_OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/Version.rc.o")
add_custom_command(
  OUTPUT "${TX_VERSION_RC_OUTPUT}"
  COMMAND "${TX_RC_COMPILER}" -I "${CMAKE_CURRENT_SOURCE_DIR}/src"
          -i "${TX_VERSION_RC_INPUT}" -o "${TX_VERSION_RC_OUTPUT}"
  DEPENDS "${TX_VERSION_RC_INPUT}"
          "${CMAKE_CURRENT_SOURCE_DIR}/resources/Version.rc.in"
          "${CMAKE_CURRENT_SOURCE_DIR}/CMakeLists.txt"
  VERBATIM)

add_executable(TermX WIN32 ${TX_APP_SOURCES}
               "${TX_RC_OUTPUT}" "${TX_VERSION_RC_OUTPUT}")
target_include_directories(TermX PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src
  ${TX_GENERATED_DIR}
  ${LIBSSH2_INCLUDE_DIRS}
  ${JSONCPP_INCLUDE_DIRS})
target_compile_options(TermX PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_compile_definitions(TermX PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_directories(TermX PRIVATE ${LIBSSH2_LIBRARY_DIRS} ${JSONCPP_LIBRARY_DIRS})
target_link_libraries(TermX PRIVATE
  ws2_32 crypt32 shell32 user32 gdi32 comdlg32 advapi32 dwmapi comctl32
  d2d1 dwrite
  ${LIBSSH2_LIBRARIES} ssl crypto ${JSONCPP_LIBRARIES})
target_link_options(TermX PRIVATE -municode -static-libgcc -static-libstdc++)

# Collect all non-system runtime DLLs (including transitive ones such as
# libgcc_s_seh-1.dll) and mirror them into both output directories.
find_program(TX_OBJDUMP NAMES objdump REQUIRED)
find_program(TX_PYTHON NAMES python python3 REQUIRED)
get_filename_component(TX_TOOLCHAIN_BIN "${CMAKE_CXX_COMPILER}" DIRECTORY)

set(TX_DEP_SEARCH_ARGS "--search" "${TX_TOOLCHAIN_BIN}")
foreach(dir ${LIBSSH2_LIBRARY_DIRS} ${JSONCPP_LIBRARY_DIRS})
  if(EXISTS "${dir}")
    list(APPEND TX_DEP_SEARCH_ARGS "--search" "${dir}")
  endif()
endforeach()

add_custom_target(tx_runtime_deps ALL
  COMMAND "${TX_PYTHON}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/collect_runtime_deps.py"
          --bin "${TX_BIN_DIR}"
          --test-dir "${TX_TEST_DIR}"
          --objdump "${TX_OBJDUMP}"
          ${TX_DEP_SEARCH_ARGS}
  VERBATIM
  COMMENT "Collecting runtime DLL dependencies")
add_dependencies(tx_runtime_deps TermX)

set(TX_TEST_SOURCES ${TX_APP_SOURCES})
list(REMOVE_ITEM TX_TEST_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp)
file(GLOB TX_TEST_FILES ${CMAKE_CURRENT_SOURCE_DIR}/tests/*.cpp)
foreach(test_file ${TX_TEST_FILES})
  get_filename_component(test_name ${test_file} NAME_WE)
  add_executable(${test_name} ${TX_TEST_SOURCES} ${test_file})
  target_include_directories(${test_name} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${TX_GENERATED_DIR}
    ${LIBSSH2_INCLUDE_DIRS}
    ${JSONCPP_INCLUDE_DIRS})
  target_compile_definitions(${test_name} PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
  target_link_directories(${test_name} PRIVATE ${LIBSSH2_LIBRARY_DIRS} ${JSONCPP_LIBRARY_DIRS})
  target_link_libraries(${test_name} PRIVATE
    ws2_32 crypt32 shell32 user32 gdi32 comdlg32 advapi32 dwmapi comctl32
    d2d1 dwrite
    ${LIBSSH2_LIBRARIES} ssl crypto ${JSONCPP_LIBRARIES})
  target_link_options(${test_name} PRIVATE -static-libgcc -static-libstdc++)
  add_dependencies(${test_name} tx_runtime_deps)
  set_target_properties(${test_name} PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${TX_TEST_DIR}")
endforeach()

set_target_properties(TermX PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${TX_BIN_DIR}")
