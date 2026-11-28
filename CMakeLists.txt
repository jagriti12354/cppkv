cmake_minimum_required(VERSION 3.16)
project(cppkv CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_compile_options(-Wall -Wextra -O2)

set(CPPKV_SANITIZER "" CACHE STRING "Sanitizer to build with: address, undefined, or thread")
if(CPPKV_SANITIZER)
  add_compile_options(-fsanitize=${CPPKV_SANITIZER} -fno-omit-frame-pointer -O1 -g)
  add_link_options(-fsanitize=${CPPKV_SANITIZER})
endif()

# Networking-free core: storage, protocol, and the hash ring. Fully
# unit-testable without sockets.
add_library(cppkv_core
  src/store/kv_store.cpp
  src/protocol/resp_parser.cpp
  src/protocol/resp_reply_parser.cpp
  src/protocol/resp_writer.cpp
  src/cluster/hash_ring.cpp
)
target_include_directories(cppkv_core PUBLIC src)

add_library(cppkv_net
  src/server/net_util.cpp
)
target_link_libraries(cppkv_net PUBLIC cppkv_core)

add_executable(cppkv_server
  src/server/event_loop.cpp
  src/server/connection.cpp
  src/main.cpp
)
target_link_libraries(cppkv_server PRIVATE cppkv_net)

add_executable(cppkv_proxy
  src/proxy/proxy.cpp
  src/proxy_main.cpp
)
target_link_libraries(cppkv_proxy PRIVATE cppkv_net)

option(CPPKV_BUILD_TESTS "Build unit tests" ON)

if(CPPKV_BUILD_TESTS)
  include(FetchContent)
  FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.15.2
  )
  set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
  set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)

  enable_testing()

  add_executable(cppkv_tests
    tests/test_skip_list.cpp
    tests/test_bloom_filter.cpp
    tests/test_resp_parser.cpp
    tests/test_kv_store.cpp
    tests/test_hash_ring.cpp
    tests/test_resp_reply_parser.cpp
  )
  target_link_libraries(cppkv_tests PRIVATE cppkv_core GTest::gtest_main)
  target_include_directories(cppkv_tests PRIVATE src)

  include(GoogleTest)
  gtest_discover_tests(cppkv_tests)
endif()
