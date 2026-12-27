cmake_minimum_required(VERSION 3.25)
project(vindex_python LANGUAGES CXX)

# The root's settings don't reach this directory, so they are repeated here.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)  # the static library goes into a shared module
set(VINDEX_BUILD_TESTS OFF)
set(VINDEX_BUILD_SERVER OFF)

# EXCLUDE_FROM_ALL: only what the module links is built, not vindex-bench and friends.
add_subdirectory(.. vindex-root EXCLUDE_FROM_ALL)

find_package(Python 3.12 REQUIRED COMPONENTS Interpreter Development.Module
                                             ${SKBUILD_SABI_COMPONENT})
find_package(nanobind CONFIG REQUIRED)

# _vindex, because `vindex` is the library.
nanobind_add_module(_vindex STABLE_ABI NB_STATIC src/bindings.cpp)
target_link_libraries(_vindex PRIVATE vindex vindex_options)
# System headers, so -Werror and clang-tidy apply to our code only (nanobind doesn't ask for that).
cmake_path(SET nanobind_include NORMALIZE ${nanobind_DIR}/../include)
target_include_directories(_vindex SYSTEM PRIVATE ${nanobind_include} ${Python_INCLUDE_DIRS})
install(TARGETS _vindex LIBRARY DESTINATION vindex)
# Installed by CMake: package metadata can't name files above this directory.
install(FILES ../LICENSE THIRD_PARTY_LICENSES DESTINATION vindex)

# The stub step imports the module, which fails in a sanitizer build without a preload.
if(NOT VINDEX_SANITIZE)
  nanobind_add_stub(_vindex_stub
    MODULE _vindex
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/_vindex.pyi
    PYTHON_PATH $<TARGET_FILE_DIR:_vindex>
    DEPENDS _vindex)
  install(FILES ${CMAKE_CURRENT_BINARY_DIR}/_vindex.pyi DESTINATION vindex)
endif()
