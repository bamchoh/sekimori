cmake_minimum_required(VERSION 3.20)
project(sekimori VERSION 0.30.1 LANGUAGES CXX)
if(WIN32)
  enable_language(RC)  # the icon (src/app/sekimori.rc)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(SEKIMORI_BUILD_TESTS "Build the unit tests" ON)
set(SEKIMORI_WEB_HTML "" CACHE FILEPATH
    "A built web UI (web/dist/index.html) to embed instead of building it with npm")

include(cmake/Dependencies.cmake)
include(cmake/EmbedFile.cmake)
include(cmake/WebUi.cmake)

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
