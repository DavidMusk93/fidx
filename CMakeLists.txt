cmake_minimum_required(VERSION 3.20)
project(fidx VERSION 1.0.0 LANGUAGES C)

include(CTest)
include(GNUInstallDirs)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
add_compile_definitions(_POSIX_C_SOURCE=200809L _FILE_OFFSET_BITS=64)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  add_compile_options(-Wall -Wextra -Wconversion -Wshadow -Wpedantic)
endif()

add_library(fidx
  src/xxh3.c
  src/crc32c.c
  src/key.c
  src/codec.c
  src/build.c
  src/lookup.c)
target_include_directories(fidx PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
install(TARGETS fidx
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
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
