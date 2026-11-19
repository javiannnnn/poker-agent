cmake_minimum_required(VERSION 3.24)
project(poker_agent LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
# Keep assertions on in every build type.
string(REPLACE "-DNDEBUG" "" CMAKE_CXX_FLAGS_RELWITHDEBINFO "${CMAKE_CXX_FLAGS_RELWITHDEBINFO}")
string(REPLACE "-DNDEBUG" "" CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE}")
add_compile_options(-Wall -Wextra)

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

enable_testing()
file(GLOB PK_TEST_SOURCES CONFIGURE_DEPENDS cpp/tests/*_test.cpp)
add_executable(pk_tests ${PK_TEST_SOURCES})
target_link_libraries(pk_tests PRIVATE pk_engine GTest::gtest_main)
include(GoogleTest)
gtest_discover_tests(pk_tests DISCOVERY_TIMEOUT 60)

pybind11_add_module(_pk cpp/bindings/pk_module.cpp)
target_link_libraries(_pk PRIVATE pk_engine)
set_target_properties(_pk PROPERTIES
  LIBRARY_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/python/poker_agent)
