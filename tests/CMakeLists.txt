include(FetchContent)

# Extract downloaded archives with the current time (avoids a warning on newer CMake).
if(POLICY CMP0135)
  cmake_policy(SET CMP0135 NEW)
endif()

# GoogleTest, pinned to one release and checked against its SHA-256 hash.
FetchContent_Declare(googletest
  URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz
  URL_HASH SHA256=7b42b4d6ed48810c5362c265a17faebe90dc2373c885e5216439d37927f02926
)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)  # same C runtime as our code on MSVC
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

# Small helper program for the Job Object test: puts itself under a memory cap,
# then tries to allocate past it.
add_executable(memory_hog helpers/memory_hog.cpp)
target_link_libraries(memory_hog PRIVATE panopticore panopticontrol_warnings)

add_executable(panopticontrol_tests
  test_budget.cpp
  test_log_rotation.cpp
  test_paths.cpp
  test_single_instance.cpp
  test_job_limits.cpp
  test_self_check.cpp
  test_thread_pool.cpp
  test_reading_loop.cpp
  test_network.cpp
  test_network_api.cpp
  test_srum_energy.cpp
  test_process_monitor.cpp
  test_history_store.cpp
  test_mft_parser.cpp
  test_mft_scan.cpp
  test_file_index.cpp
  test_change_journal.cpp
  test_file_index_snapshot.cpp
  test_live_index.cpp
  test_space_history.cpp
  test_file_index_api.cpp
  test_gpu_usage.cpp
  test_live_activity.cpp
  test_hardware.cpp
  test_health.cpp
  test_health_api.cpp
  test_stop_signal.cpp
  test_store_app.cpp
  test_protocol.cpp
  test_hub.cpp
  test_payloads.cpp
)
if(WIN32)
  target_sources(panopticontrol_tests PRIVATE test_pipe_server.cpp test_network_win.cpp test_srum_win.cpp test_live_trace_win.cpp)
  target_link_libraries(panopticontrol_tests PRIVATE advapi32 esent psapi ws2_32)
endif()
target_link_libraries(panopticontrol_tests PRIVATE panopticore panopticontrol_warnings GTest::gtest_main)
target_compile_definitions(panopticontrol_tests PRIVATE
  # Tests write only inside the build folder, never to the real data folder.
  PANOPTICONTROL_TEST_DATA_DIR="${CMAKE_BINARY_DIR}/test-data"
  PANOPTICONTROL_MEMORY_HOG="$<TARGET_FILE:memory_hog>"
)
add_dependencies(panopticontrol_tests memory_hog)

include(GoogleTest)
gtest_discover_tests(panopticontrol_tests DISCOVERY_MODE PRE_TEST)
