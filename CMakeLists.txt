cmake_minimum_required(VERSION 3.20)
project(jq_day1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    add_compile_options(-Wall -Wextra -Wpedantic -Wconversion -Wshadow)
endif()

add_library(jq_csv src/csv.cpp)
target_include_directories(jq_csv PUBLIC include src)

add_executable(jq_inspect tools/inspect_inputs.cpp)
target_link_libraries(jq_inspect PRIVATE jq_csv)

include(CTest)
if(BUILD_TESTING)
    add_executable(parser_test tests/parser_test.cpp)
    target_link_libraries(parser_test PRIVATE jq_csv)
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/parser-test-data")
    add_test(NAME parser COMMAND parser_test "${CMAKE_CURRENT_BINARY_DIR}/parser-test-data")

    set(smoke "${CMAKE_CURRENT_SOURCE_DIR}/tests/smoke")
    add_test(NAME inspect_smoke COMMAND jq_inspect "${smoke}/order.csv" "${smoke}/trade.csv")
    set_tests_properties(inspect_smoke PROPERTIES
        PASS_REGULAR_EXPRESSION "orders=2 trades=1 cancels=1 volume_shares=100 turnover_fen=100000")
endif()
