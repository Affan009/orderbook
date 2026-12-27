cmake_minimum_required(VERSION 3.22)

project(orderbook LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Checks inside the standard library, in every build: indexing past the end, front() of an empty
# container and so on stop the program instead of reading the wrong memory.
add_compile_options(-D_GLIBCXX_ASSERTIONS)

option(ORDERBOOK_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

if(ORDERBOOK_SANITIZE)
    add_compile_options(
        -fsanitize=address,undefined
        -fno-omit-frame-pointer
        -fno-sanitize-recover=all
        # Silent number conversions, names that hide other names, old-style casts.
        -Wconversion -Wsign-conversion -Wshadow -Wold-style-cast -Wnon-virtual-dtor
    )
    add_link_options(-fsanitize=address,undefined)
endif()

# ---- Libraries ----

# Header-only: core has no source files, so it is an INTERFACE library (it compiles nothing itself;
# targets that link it get its include directory). Its headers are compiled, with warnings on,
# by every source and test that includes them.
add_library(orderbook_core INTERFACE)
add_library(orderbook::core ALIAS orderbook_core)
target_include_directories(orderbook_core INTERFACE include)

add_library(orderbook_book
    src/book/order_book.cpp
    src/book/pro_rata.cpp
    src/book/snapshot.cpp
    src/book/event_hasher.cpp
)
add_library(orderbook::book ALIAS orderbook_book)
target_include_directories(orderbook_book PUBLIC include)
target_link_libraries(orderbook_book PUBLIC orderbook::core)
target_compile_options(orderbook_book PRIVATE -Wall -Wextra -Wpedantic)

# ---- Tests ----

find_package(GTest REQUIRED)
# GoogleMock (matchers such as ElementsAre). Ubuntu 22.04's GTest package defines only
# GTest::gtest and GTest::gtest_main; libgmock-dev installs libgmock.a with no CMake target, so
# one is made here under the name newer GoogleTest versions use. Skipped if it already exists.
if(NOT TARGET GTest::gmock)
    find_library(GMOCK_LIBRARY gmock REQUIRED)
    add_library(GTest::gmock UNKNOWN IMPORTED)
    set_target_properties(GTest::gmock PROPERTIES
        IMPORTED_LOCATION "${GMOCK_LIBRARY}"
        INTERFACE_LINK_LIBRARIES GTest::gtest
    )
endif()
enable_testing()

add_executable(orderbook_core_tests
    tests/core/types_test.cpp
    tests/core/instrument_test.cpp
    tests/core/fnv1a_test.cpp
)
target_link_libraries(orderbook_core_tests PRIVATE orderbook::core GTest::gtest_main)
target_compile_options(orderbook_core_tests PRIVATE -Wall -Wextra -Wpedantic)

add_executable(orderbook_book_tests
    tests/book/order_test.cpp
    tests/book/order_book_test.cpp
    tests/book/level_test.cpp
    tests/book/invariant_test.cpp
    tests/book/events_test.cpp
    tests/book/submit_test.cpp
    tests/book/sweep_test.cpp
    tests/book/ioc_test.cpp
    tests/book/fok_test.cpp
    tests/book/market_test.cpp
    tests/book/market_modify_test.cpp
    tests/book/protection_test.cpp
    tests/book/quantity_limit_test.cpp
    tests/book/validity_test.cpp
    tests/book/expiry_test.cpp
    tests/book/clear_test.cpp
    tests/book/levels_test.cpp
    tests/book/snapshot_test.cpp
    tests/book/state_hash_test.cpp
    tests/book/event_hasher_test.cpp
    tests/book/execute_test.cpp
    tests/book/modify_test.cpp
    tests/book/in_flight_test.cpp
    tests/book/owners_test.cpp
    tests/book/self_match_test.cpp
    tests/book/pro_rata_test.cpp
    tests/book/pro_rata_matching_test.cpp
)
target_link_libraries(orderbook_book_tests PRIVATE orderbook::book GTest::gmock GTest::gtest_main)
target_compile_options(orderbook_book_tests PRIVATE -Wall -Wextra -Wpedantic)

# Random tests (RapidCheck): they make up lists of actions and check the book's rules after each.
find_package(rapidcheck REQUIRED)
add_executable(orderbook_property_tests
    tests/book/property_test.cpp
    tests/book/feed_property_test.cpp
    tests/book/reach_test.cpp
)
target_link_libraries(orderbook_property_tests PRIVATE
    orderbook::book rapidcheck rapidcheck_gtest GTest::gmock GTest::gtest_main
)
target_compile_options(orderbook_property_tests PRIVATE -Wall -Wextra -Wpedantic)

include(GoogleTest)
gtest_discover_tests(orderbook_core_tests)
gtest_discover_tests(orderbook_book_tests)
# 1000 random lists for each test instead of RapidCheck's 100: with 100, rare mistakes were caught in
# only about half the runs.
gtest_discover_tests(orderbook_property_tests PROPERTIES
    ENVIRONMENT "RC_PARAMS=max_success=1000"
)
