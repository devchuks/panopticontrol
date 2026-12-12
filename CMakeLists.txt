cmake_minimum_required(VERSION 3.20)

project(panopticontrol VERSION 0.0.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(PANOPTICONTROL_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
option(PANOPTICONTROL_BUILD_TESTS "Build the tests" ON)

include(cmake/SQLite.cmake)
include(cmake/Json.cmake)

# Warning flags, shared by every target we own (not by third-party code).
add_library(panopticontrol_warnings INTERFACE)
if(MSVC)
  target_compile_options(panopticontrol_warnings INTERFACE "$<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive-;/utf-8>")
  if(PANOPTICONTROL_WARNINGS_AS_ERRORS)
    target_compile_options(panopticontrol_warnings INTERFACE $<$<COMPILE_LANGUAGE:CXX>:/WX>)
  endif()
else()
  target_compile_options(panopticontrol_warnings INTERFACE "$<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wpedantic;-Wshadow>")
  if(PANOPTICONTROL_WARNINGS_AS_ERRORS)
    target_compile_options(panopticontrol_warnings INTERFACE $<$<COMPILE_LANGUAGE:CXX>:-Werror>)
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
  src/core/network.cpp
  src/core/srum_energy.cpp
  src/core/process_monitor.cpp
  src/core/history_store.cpp
  src/core/sqlite_file_limit.cpp
  src/core/mft_parser.cpp
  src/core/mft_scan.cpp
  src/core/file_index.cpp
  src/core/change_journal.cpp
  src/core/file_index_snapshot.cpp
  src/core/space_history.cpp
  src/core/file_types.cpp
  src/core/gpu_usage.cpp
  src/core/live_activity.cpp
  src/core/hardware.cpp
  src/core/health.cpp
  src/core/winget_list.cpp
  src/ipc/protocol.cpp
  src/ipc/hub.cpp
  src/ipc/payloads.cpp
  src/ipc/file_index_api.cpp
  src/ipc/hardware_payload.cpp
  src/ipc/network_api.cpp
  src/ipc/health_api.cpp
)
if(WIN32)
  target_sources(panopticore PRIVATE
    src/platform/platform_win.cpp src/platform/windows_source.cpp src/platform/windows_process_source.cpp src/platform/windows_volume.cpp src/platform/windows_change_journal.cpp
    src/platform/pipe_security_win.cpp src/platform/pipe_server_win.cpp src/platform/pipe_client_win.cpp
    src/platform/tray_win.cpp src/platform/windows_hardware.cpp src/platform/sensor_helper_win.cpp
    src/platform/windows_network.cpp src/platform/ndt7_win.cpp src/platform/srum_win.cpp src/platform/windows_live_trace.cpp
    src/platform/windows_events.cpp src/platform/windows_inventory.cpp src/platform/windows_update.cpp
    src/platform/windows_diagnostics.cpp src/platform/windows_health_probe.cpp)
  target_link_libraries(panopticore PRIVATE advapi32 bcrypt cfgmgr32 dxgi esent iphlpapi ole32 oleaut32 pdh tdh
    powrprof runtimeobject setupapi shell32 tbs user32 wbemuuid wer wevtapi winhttp winmm wintrust wlanapi
    wscapi ws2_32 wuguid)
  # Windows 10+ APIs, no min/max macros, no rarely used headers.
  target_compile_definitions(panopticore PUBLIC
    WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _WIN32_WINNT=0x0A00)
else()
  target_sources(panopticore PRIVATE src/platform/platform_linux.cpp)
endif()
target_include_directories(panopticore PUBLIC src)
find_package(Threads REQUIRED)
target_link_libraries(panopticore PUBLIC Threads::Threads nlohmann_json::nlohmann_json
  PRIVATE panopticontrol_warnings panopticontrol_sqlite)

add_executable(panopticontrol-service src/service/main.cpp)
target_link_libraries(panopticontrol-service PRIVATE panopticore panopticontrol_warnings)

# Small command-line client for the pipe: for checking the service by hand and in scripts.
if(WIN32)
  enable_language(RC)
  set(PANOPTICONTROL_ICON "${CMAKE_CURRENT_SOURCE_DIR}/ui/windows/runner/resources/app_icon.ico")
  configure_file(src/service/panopticontrol.rc.in panopticontrol.rc @ONLY)
  set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/panopticontrol.rc"
    PROPERTIES OBJECT_DEPENDS "${PANOPTICONTROL_ICON}")
  target_sources(panopticontrol-service PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/panopticontrol.rc")
  target_include_directories(panopticore PRIVATE ui/windows/runner)
  target_include_directories(panopticontrol-service PRIVATE ui/windows/runner)

  add_executable(panopticontrol-pipe-client tools/pipe_client.cpp)
  target_link_libraries(panopticontrol-pipe-client PRIVATE panopticore panopticontrol_warnings)
endif()

if(PANOPTICONTROL_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
