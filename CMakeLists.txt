cmake_minimum_required(VERSION 3.20)
project(fidx VERSION 1.0.0 LANGUAGES C)

include(CTest)
include(GNUInstallDirs)
include(cmake/FidxCfCTest.cmake)
option(FIDX_MICRO "Build the design comparison microbenchmark" OFF)
option(FIDX_ROARING_REAL "Build the CRoaring comparison for existing FIDX sidecars" OFF)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
add_compile_definitions(_POSIX_C_SOURCE=200809L _FILE_OFFSET_BITS=64)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  add_compile_options(-Wall -Wextra -Wconversion -Wshadow -Wpedantic)
endif()

add_library(fidx src/block.c src/build.c src/key.c src/lookup.c src/occupancy.c
  src/profile.c src/v3.c src/wire.c src/xxh64.c)
target_link_libraries(fidx PRIVATE m)
target_include_directories(fidx PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
install(TARGETS fidx ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
  LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(FILES include/fidx.h DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

if(BUILD_TESTING)
  add_executable(fidx-dst tests/dst.c)
  target_link_libraries(fidx-dst PRIVATE fidx)
  target_include_directories(fidx-dst PRIVATE src)
  foreach(seed IN ITEMS 1 42 1592594996 18446744073709551615)
    add_test(NAME "fidx.dst.${seed}" COMMAND fidx-dst "${seed}")
    set_tests_properties("fidx.dst.${seed}" PROPERTIES LABELS "fidx;dst" TIMEOUT 60)
  endforeach()
endif()

if(FIDX_MICRO OR FIDX_ROARING_REAL)
  find_path(ROARING_INCLUDE_DIR roaring/roaring.h)
  find_library(ROARING_LIBRARY roaring)
endif()

if(FIDX_MICRO)
  add_executable(fidx-micro bench/micro.c)
  if(ROARING_INCLUDE_DIR AND ROARING_LIBRARY)
    target_include_directories(fidx-micro SYSTEM PRIVATE "${ROARING_INCLUDE_DIR}")
    target_link_libraries(fidx-micro PRIVATE "${ROARING_LIBRARY}")
    target_compile_definitions(fidx-micro PRIVATE FIDX_WITH_CROARING=1)
  endif()
endif()

if(FIDX_ROARING_REAL)
  if(NOT ROARING_INCLUDE_DIR OR NOT ROARING_LIBRARY)
    message(FATAL_ERROR "FIDX_ROARING_REAL requires CRoaring 4.3.12")
  endif()
  # roaring.c includes the production column reader to verify inputs.
  add_executable(fidx-roaring-real bench/real_layout/roaring.c
    src/block.c src/key.c src/occupancy.c src/v3.c src/wire.c src/xxh64.c)
  target_include_directories(fidx-roaring-real PRIVATE include src)
  target_include_directories(fidx-roaring-real SYSTEM PRIVATE "${ROARING_INCLUDE_DIR}")
  target_link_libraries(fidx-roaring-real PRIVATE "${ROARING_LIBRARY}")
endif()
