include(FetchContent)
FetchContent_Declare(googletest
    URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

include(GoogleTest)

add_executable(mercury_tests
    smoke.cpp
    test_parser.cpp
    test_sim.cpp
    test_sequencer.cpp
    test_recovery.cpp
    test_order_book.cpp
    test_udp.cpp
    test_recovery_link.cpp
    test_e2e.cpp
)
target_link_libraries(mercury_tests PRIVATE mercury::net mercury_warnings GTest::gtest_main)
gtest_discover_tests(mercury_tests DISCOVERY_TIMEOUT 60 PROPERTIES TIMEOUT 600)
