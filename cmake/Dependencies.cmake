# Dependencies: use an installed package when there is one, otherwise download it.
include(FetchContent)

# Older CMake files in yaml-cpp 0.8.0 ask for a policy level that CMake 4 removed.
if(NOT DEFINED CMAKE_POLICY_VERSION_MINIMUM)
  set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
endif()

# --- asio (standalone, header only) ---
find_path(SEKIMORI_ASIO_INCLUDE asio.hpp)
if(NOT SEKIMORI_ASIO_INCLUDE)
  FetchContent_Declare(asio
    GIT_REPOSITORY https://github.com/chriskohlhoff/asio.git
    GIT_TAG asio-1-30-2
    GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(asio)
  set(SEKIMORI_ASIO_INCLUDE ${asio_SOURCE_DIR}/asio/include)
endif()
add_library(sekimori_asio INTERFACE)
target_include_directories(sekimori_asio SYSTEM INTERFACE ${SEKIMORI_ASIO_INCLUDE})
target_compile_definitions(sekimori_asio INTERFACE ASIO_STANDALONE ASIO_NO_DEPRECATED)
if(WIN32)
  target_compile_definitions(sekimori_asio INTERFACE _WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN NOMINMAX)
  target_link_libraries(sekimori_asio INTERFACE ws2_32 mswsock)
else()
  find_package(Threads REQUIRED)
  target_link_libraries(sekimori_asio INTERFACE Threads::Threads)
endif()

# --- yaml-cpp ---
find_package(yaml-cpp 0.8 CONFIG QUIET)
if(NOT yaml-cpp_FOUND)
  set(YAML_CPP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(YAML_CPP_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
  set(YAML_CPP_BUILD_CONTRIB OFF CACHE BOOL "" FORCE)
  set(YAML_BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(yaml-cpp
    GIT_REPOSITORY https://github.com/jbeder/yaml-cpp.git
    GIT_TAG 0.8.0
    GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(yaml-cpp)
endif()
if(TARGET yaml-cpp::yaml-cpp)
  set(SEKIMORI_YAML yaml-cpp::yaml-cpp)
else()
  set(SEKIMORI_YAML yaml-cpp)
endif()

# --- nlohmann/json ---
find_package(nlohmann_json 3.11 CONFIG QUIET)
if(NOT nlohmann_json_FOUND)
  FetchContent_Declare(json
    URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz)
  FetchContent_MakeAvailable(json)
endif()

# --- doctest ---
if(SEKIMORI_BUILD_TESTS)
  find_package(doctest CONFIG QUIET)
  if(NOT doctest_FOUND)
    FetchContent_Declare(doctest
      GIT_REPOSITORY https://github.com/doctest/doctest.git
      GIT_TAG v2.4.11
      GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(doctest)
  endif()
endif()

# --- webview (Windows: the window that shows the UI with WebView2) ---
if(WIN32)
  set(WEBVIEW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
  set(WEBVIEW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(WEBVIEW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(WEBVIEW_BUILD_SHARED_LIBRARY OFF CACHE BOOL "" FORCE)
  set(WEBVIEW_BUILD_STATIC_LIBRARY OFF CACHE BOOL "" FORCE)
  set(WEBVIEW_INSTALL_TARGETS OFF CACHE BOOL "" FORCE)
  set(WEBVIEW_INSTALL_DOCS OFF CACHE BOOL "" FORCE)
  set(WEBVIEW_ENABLE_CHECKS OFF CACHE BOOL "" FORCE)
  set(WEBVIEW_ENABLE_PACKAGING OFF CACHE BOOL "" FORCE)
  set(WEBVIEW_USE_COMPAT_MINGW OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(webview
    URL https://github.com/webview/webview/archive/refs/tags/0.12.0.tar.gz)
  FetchContent_MakeAvailable(webview)
endif()
