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
  if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
    add_compile_options(-mpopcnt)
  endif()
endif()

add_library(fidx
  src/arena.c
  src/xxh3.c
  src/crc32c.c
  src/key.c
  src/codec.c
  src/build.c
  src/lookup.c)
target_link_libraries(fidx PRIVATE m)
target_include_directories(fidx PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
install(TARGETS fidx
  ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
  LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(FILES include/fidx.h DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")

option(FIDX_PARQUET_REPLAY "Build the real-data Parquet replay benchmark" OFF)
set(FIDX_ARROW_SDK "" CACHE PATH "Arrow/Parquet SDK with include and unversioned libraries")
if(FIDX_PARQUET_REPLAY)
  enable_language(CXX)
  find_package(OpenSSL REQUIRED COMPONENTS Crypto)
  add_executable(fidx-parquet-replay bench/parquet_replay.cc bench/workload.c)
  target_compile_features(fidx-parquet-replay PRIVATE cxx_std_17)
  target_include_directories(fidx-parquet-replay PRIVATE bench)
  target_link_libraries(fidx-parquet-replay PRIVATE fidx OpenSSL::Crypto)
  if(FIDX_ARROW_SDK)
    find_library(FIDX_ARROW_LIBRARY NAMES arrow
      PATHS "${FIDX_ARROW_SDK}" "${FIDX_ARROW_SDK}/lib" NO_DEFAULT_PATH REQUIRED)
    find_library(FIDX_PARQUET_LIBRARY NAMES parquet
      PATHS "${FIDX_ARROW_SDK}" "${FIDX_ARROW_SDK}/lib" NO_DEFAULT_PATH REQUIRED)
    target_include_directories(fidx-parquet-replay SYSTEM PRIVATE "${FIDX_ARROW_SDK}/include")
    target_link_libraries(fidx-parquet-replay PRIVATE "${FIDX_PARQUET_LIBRARY}" "${FIDX_ARROW_LIBRARY}")
  else()
    find_package(Arrow CONFIG REQUIRED)
    find_package(Parquet CONFIG REQUIRED)
    target_link_libraries(fidx-parquet-replay PRIVATE Arrow::arrow_shared Parquet::parquet_shared)
  endif()
  add_executable(fidx-c-probe bench/c_probe_bench.c)
  target_link_libraries(fidx-c-probe PRIVATE fidx)
endif()

if(BUILD_TESTING)
  add_executable(fidx-workload-test bench/test_workload.c bench/workload.c)
  target_include_directories(fidx-workload-test PRIVATE include bench)
  add_test(NAME "fidx.bench.workload" COMMAND fidx-workload-test)
  add_executable(fidx-dst tests/dst.c)
  target_link_libraries(fidx-dst PRIVATE fidx)
  target_include_directories(fidx-dst PRIVATE src)
  foreach(seed IN ITEMS 1 42 1592594996 18446744073709551615)
    add_test(NAME "fidx.dst.${seed}" COMMAND fidx-dst "${seed}")
    set_tests_properties("fidx.dst.${seed}" PROPERTIES LABELS "fidx;dst" TIMEOUT 60)
  endforeach()
endif()
