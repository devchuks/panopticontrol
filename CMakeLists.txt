cmake_minimum_required(VERSION 3.20)

project(panopticontrol VERSION 0.0.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(PANOPTICONTROL_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(PANOPTICONTROL_BUILD_TESTS "Build the tests" ON)

include(cmake/SQLite.cmake)

# Warning flags, shared by every target we own (not by third-party code).
add_library(panopticontrol_warnings INTERFACE)
if(MSVC)
  target_compile_options(panopticontrol_warnings INTERFACE /W4 /permissive- /utf-8)
  if(PANOPTICONTROL_WARNINGS_AS_ERRORS)
    target_compile_options(panopticontrol_warnings INTERFACE /WX)
  endif()
else()
  target_compile_options(panopticontrol_warnings INTERFACE -Wall -Wextra -Wpedantic -Wshadow)
  if(PANOPTICONTROL_WARNINGS_AS_ERRORS)
    target_compile_options(panopticontrol_warnings INTERFACE -Werror)
  endif()
endif()

# Core library: everything except main(), so tests can link it.
add_library(panopticore STATIC
  src/core/paths.cpp
  src/core/log.cpp
  src/core/budget.cpp
  src/core/self_check.cpp
  src/core/thread_pool.cpp
  src/core/reading_loop.cpp
  src/core/process_monitor.cpp
  src/core/history_store.cpp
  src/core/sqlite_file_limit.cpp
)
if(WIN32)
  target_sources(panopticore PRIVATE
    src/platform/platform_win.cpp src/platform/windows_source.cpp src/platform/windows_process_source.cpp)
  target_link_libraries(panopticore PRIVATE advapi32 dxgi iphlpapi user32 winmm wintrust)
  # Windows 10+ APIs, no min/max macros, no rarely used headers.
  target_compile_definitions(panopticore PUBLIC
    WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _WIN32_WINNT=0x0A00)
else()
  target_sources(panopticore PRIVATE src/platform/platform_linux.cpp)
endif()
target_include_directories(panopticore PUBLIC src)
find_package(Threads REQUIRED)
target_link_libraries(panopticore PUBLIC Threads::Threads
  PRIVATE panopticontrol_warnings panopticontrol_sqlite)

add_executable(panopticontrol-service src/service/main.cpp)
target_link_libraries(panopticontrol-service PRIVATE panopticore panopticontrol_warnings)

if(PANOPTICONTROL_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
