# Uses the installed package the way other projects will. CI: cmake --install, then build and run this.
cmake_minimum_required(VERSION 3.24)
project(libmaxminddb_cpp_consumer LANGUAGES CXX)

find_package(libmaxminddb_cpp CONFIG REQUIRED)
# Upstream exports a fixed "include", which breaks find_package when CMAKE_INSTALL_INCLUDEDIR is another folder.
get_target_property(c_include libmaxminddb_cpp::maxminddb INTERFACE_INCLUDE_DIRECTORIES)
if(NOT EXISTS "${c_include}/maxminddb.h")
    message(FATAL_ERROR "no maxminddb.h in the exported include folder: ${c_include}")
endif()
add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE libmaxminddb_cpp::libmaxminddb_cpp)

enable_testing()
add_test(NAME consumer COMMAND consumer)
