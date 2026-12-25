# ---------------------------------------------------------------------------
# tests/CMakeLists.txt
# ---------------------------------------------------------------------------

# GTest
find_package(GTest REQUIRED)

# ---------------------------------------------------------------------------
# test_result_serializer — unit tests for hal_bridge serialization
# ---------------------------------------------------------------------------

add_executable(test_result_serializer
    test_result_serializer.cc
)

target_include_directories(test_result_serializer PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/../Zion-HAL/src
)

target_link_libraries(test_result_serializer PRIVATE
    zion_hal_bridge
    zion_protos
    spdlog::spdlog
    GTest::gtest_main
)

add_test(NAME serializer_tests COMMAND test_result_serializer)

# ---------------------------------------------------------------------------
# test_run_orchestrator — integration tests for RunOrchestrator
# ---------------------------------------------------------------------------

add_executable(test_run_orchestrator
    test_run_orchestrator.cc
)

target_include_directories(test_run_orchestrator PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/../Zion-HAL/src
)

target_link_libraries(test_run_orchestrator PRIVATE
    zion_hal_bridge
    zion_registry
    zion_spool
    zion_stream
    zion_run
    zion_protos
    spdlog::spdlog
    SQLite::SQLite3
    yaml-cpp::yaml-cpp
    ${ZION_GRPC_LIBRARIES}
    protobuf::libprotobuf
    GTest::gtest_main
)

add_test(NAME runner_tests COMMAND test_run_orchestrator)

# ---------------------------------------------------------------------------
# test_shutdown — every thread ends at once when the daemon is stopped
# ---------------------------------------------------------------------------

add_executable(test_shutdown
    test_shutdown.cc
)

target_include_directories(test_shutdown PRIVATE
    ${CMAKE_SOURCE_DIR}/src
)

target_link_libraries(test_shutdown PRIVATE
    zion_janitor
    zion_stream
    zion_spool
    zion_protos
    spdlog::spdlog
    SQLite::SQLite3
    ${ZION_GRPC_LIBRARIES}
    protobuf::libprotobuf
    GTest::gtest_main
)

add_test(NAME shutdown_tests COMMAND test_shutdown)

# ---------------------------------------------------------------------------
# test_app — the whole daemon against a fake server
# ---------------------------------------------------------------------------

add_executable(test_app
    test_app.cc
)

target_link_libraries(test_app PRIVATE
    zion_app
    GTest::gtest_main
)

add_test(NAME app_tests COMMAND test_app)
