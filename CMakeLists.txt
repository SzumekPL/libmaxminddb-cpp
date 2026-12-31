cmake_minimum_required(VERSION 3.24)
project(libmaxminddb_cpp LANGUAGES C CXX)

include(FetchContent)
# Only the static library, whatever the project around us asks for: no mmdblookup, no tests, no install rules.
set(BUILD_SHARED_LIBS OFF)
set(BUILD_TESTING OFF)
set(BUILD_FUZZING OFF)
set(MAXMINDDB_BUILD_BINARIES OFF)
set(MAXMINDDB_INSTALL OFF)
# The test databases are a submodule of upstream: only our own tests need them.
set(test_databases "")
if(PROJECT_IS_TOP_LEVEL)
    set(test_databases t/maxmind-db)
endif()
FetchContent_Declare(maxminddb
    GIT_REPOSITORY https://github.com/maxmind/libmaxminddb.git
    GIT_TAG        1.14.1 # .github/upstream-check.sh reads and bumps this line
    GIT_SHALLOW    TRUE
    GIT_SUBMODULES "${test_databases}"
    GIT_SUBMODULES_RECURSE FALSE
    PATCH_COMMAND  ${CMAKE_COMMAND} -E make_directory man # else upstream runs Perl to write man pages
)
FetchContent_MakeAvailable(maxminddb)
unset(BUILD_SHARED_LIBS)
unset(BUILD_TESTING)

# C++17 stand-ins for std::expected and std::span (header-only; the header picks std:: when it can).
# SOURCE_SUBDIR points nowhere on purpose: we only need their headers, not their CMake projects.
FetchContent_Declare(tl_expected
    GIT_REPOSITORY https://github.com/TartanLlama/expected.git
    GIT_TAG        v1.3.1
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  none)
FetchContent_Declare(span_lite
    GIT_REPOSITORY https://github.com/martinmoene/span-lite.git
    GIT_TAG        v0.11.0
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  none)
FetchContent_MakeAvailable(tl_expected span_lite)

include(GNUInstallDirs)
add_library(libmaxminddb_cpp INTERFACE)
add_library(libmaxminddb_cpp::libmaxminddb_cpp ALIAS libmaxminddb_cpp) # same name as after find_package
target_include_directories(libmaxminddb_cpp INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${tl_expected_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${span_lite_SOURCE_DIR}/include>
    # libmaxminddb_cpp/ first: our maxminddb.h and stand-ins win over other copies in the same prefix
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/libmaxminddb_cpp>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_link_libraries(libmaxminddb_cpp INTERFACE maxminddb)
target_compile_features(libmaxminddb_cpp INTERFACE cxx_std_17)

# cmake --install, then find_package(libmaxminddb_cpp CONFIG) + libmaxminddb_cpp::libmaxminddb_cpp.
install(FILES include/maxminddb.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
# maxminddb.h, the library and the stand-ins in subdirectories, so they never overwrite another
# package's copy of the same files (a system libmaxminddb installs maxminddb.h and libmaxminddb.a too).
install(FILES ${tl_expected_SOURCE_DIR}/include/tl/expected.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/libmaxminddb_cpp/tl)
install(FILES ${span_lite_SOURCE_DIR}/include/nonstd/span.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/libmaxminddb_cpp/nonstd)
# Upstream names its header by a relative path, which install() here would look for in this folder.
set_target_properties(maxminddb PROPERTIES PUBLIC_HEADER
    "${maxminddb_SOURCE_DIR}/include/maxminddb.h;${maxminddb_BINARY_DIR}/generated/maxminddb_config.h")
# Upstream exports a fixed "include": not where we put its header, and missing when CMAKE_INSTALL_INCLUDEDIR differs.
get_target_property(include_dirs maxminddb INTERFACE_INCLUDE_DIRECTORIES)
list(TRANSFORM include_dirs REPLACE "INSTALL_INTERFACE:.*>" "INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/libmaxminddb_cpp>")
set_target_properties(maxminddb PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "${include_dirs}")
install(TARGETS libmaxminddb_cpp maxminddb EXPORT libmaxminddb_cpp-targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}/libmaxminddb_cpp
    PUBLIC_HEADER DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/libmaxminddb_cpp)
install(EXPORT libmaxminddb_cpp-targets NAMESPACE libmaxminddb_cpp:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/libmaxminddb_cpp)
install(FILES cmake/libmaxminddb_cpp-config.cmake DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/libmaxminddb_cpp)

if(PROJECT_IS_TOP_LEVEL)
    enable_testing()
    add_executable(maxminddb_test test/maxminddb_test.cpp)
    target_link_libraries(maxminddb_test PRIVATE libmaxminddb_cpp)
    target_compile_definitions(maxminddb_test PRIVATE TEST_DATA="${maxminddb_SOURCE_DIR}/t/maxmind-db")
    add_test(NAME maxminddb_test COMMAND maxminddb_test)
endif()
