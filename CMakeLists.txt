cmake_minimum_required(VERSION 3.24)
project(poker_agent LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
# Keep assertions on in every build type.
string(REPLACE "-DNDEBUG" "" CMAKE_CXX_FLAGS_RELWITHDEBINFO "${CMAKE_CXX_FLAGS_RELWITHDEBINFO}")
string(REPLACE "-DNDEBUG" "" CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE}")
add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-Wall> $<$<COMPILE_LANGUAGE:CXX>:-Wextra>)
# For the training VM: tune for the build machine's CPU + LTO. Binaries then only run on CPUs
# like it, so this stays off for local/dev builds.
option(PK_NATIVE "Optimise with -O3 -march=native -flto" OFF)
option(PK_AVX2 "Optimise with -O3 -mavx2 -mfma -flto (portable across e2 platforms)" OFF)
set(PK_PGO_MODE "OFF" CACHE STRING "PGO mode: OFF, GENERATE, or USE")
set(PK_PGO_DIR "${CMAKE_BINARY_DIR}/pgo-data" CACHE PATH "Directory for PGO profile data")
if(PK_NATIVE OR PK_AVX2)
  if(PK_NATIVE)
    add_compile_options(-O3 -march=native -fno-math-errno)
  else()
    add_compile_options(-O3 -mavx2 -mfma -fno-math-errno)
  endif()
  include(CheckIPOSupported)
  check_ipo_supported(RESULT pk_ipo_ok OUTPUT pk_ipo_err)
  if(pk_ipo_ok)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
  endif()
endif()
if(PK_PGO_MODE STREQUAL "GENERATE")
  add_compile_options(-fprofile-generate=${PK_PGO_DIR})
  add_link_options(-fprofile-generate=${PK_PGO_DIR})
elseif(PK_PGO_MODE STREQUAL "USE")
  add_compile_options(-fprofile-use=${PK_PGO_DIR} -fprofile-correction -Wno-missing-profile)
  add_link_options(-fprofile-use=${PK_PGO_DIR} -fprofile-correction)
endif()
find_package(OpenMP REQUIRED)

include(FetchContent)
FetchContent_Declare(googletest
  URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_Declare(pybind11
  URL https://github.com/pybind/pybind11/archive/refs/tags/v2.13.6.tar.gz
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(googletest pybind11)

file(GLOB PK_ENGINE_SOURCES CONFIGURE_DEPENDS cpp/engine/*.cpp)
add_library(pk_engine STATIC ${PK_ENGINE_SOURCES})
target_include_directories(pk_engine PUBLIC cpp)

include(cmake/hand_isomorphism.cmake)
file(GLOB PK_ABSTRACTION_SOURCES CONFIGURE_DEPENDS cpp/abstraction/*.cpp)
add_library(pk_abstraction STATIC ${PK_ABSTRACTION_SOURCES})
target_link_libraries(pk_abstraction PUBLIC pk_engine OpenMP::OpenMP_CXX PRIVATE hand_isomorphism)

add_executable(pk_build_abstraction cpp/tools/build_abstraction.cpp)
target_link_libraries(pk_build_abstraction PRIVATE pk_abstraction)

file(GLOB PK_CFR_SOURCES CONFIGURE_DEPENDS cpp/cfr/*.cpp)
add_library(pk_cfr STATIC ${PK_CFR_SOURCES})
target_link_libraries(pk_cfr PUBLIC pk_abstraction)

enable_testing()
file(GLOB PK_TEST_SOURCES CONFIGURE_DEPENDS cpp/tests/*_test.cpp)
add_executable(pk_tests ${PK_TEST_SOURCES})
target_link_libraries(pk_tests PRIVATE pk_cfr GTest::gtest_main)
include(GoogleTest)
gtest_discover_tests(pk_tests DISCOVERY_TIMEOUT 60)

pybind11_add_module(_pk cpp/bindings/pk_module.cpp)
target_link_libraries(_pk PRIVATE pk_cfr)
set_target_properties(_pk PROPERTIES
  LIBRARY_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/python/poker_agent)

add_executable(pk_train cpp/tools/train.cpp)
target_link_libraries(pk_train PRIVATE pk_cfr)
