cmake_minimum_required(VERSION 3.20)
project(sekimori VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(SEKIMORI_BUILD_TESTS "Build the unit tests" ON)

include(cmake/Dependencies.cmake)
include(cmake/EmbedFile.cmake)

if(MSVC)
  add_compile_options(/W4 /utf-8 /permissive- /bigobj)
else()
  add_compile_options(-Wall -Wextra)
endif()

add_subdirectory(src)

if(SEKIMORI_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
