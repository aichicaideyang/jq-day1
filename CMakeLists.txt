cmake_minimum_required(VERSION 3.20)
project(OBR LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    add_compile_options(-Wall -Wextra -Wpedantic -Wconversion -Wshadow)
endif()

add_library(csv src/csv.cpp)
target_include_directories(csv PUBLIC include)

add_library(obr_core STATIC
    src/matching_engine.cpp
    src/snapshot.cpp
)
target_include_directories(obr_core PUBLIC include)
target_link_libraries(obr_core PUBLIC csv)

add_executable(inspect tools/inspect.cpp)
target_link_libraries(inspect PRIVATE csv)

add_executable(reconstruct tools/reconstruct.cpp)
target_link_libraries(reconstruct PRIVATE obr_core)

include(CTest)
if(BUILD_TESTING)
    add_test(
        NAME reconstruct_script
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_reconstruct.sh
                $<TARGET_FILE:reconstruct>
    )
    set_tests_properties(reconstruct_script PROPERTIES
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    )

    add_executable(market_order_test tests/market_order_test.cpp)
    target_link_libraries(market_order_test PRIVATE obr_core)
    add_test(NAME reconstruct_market_order COMMAND market_order_test)

    add_custom_target(test_reconstruct
        COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure -R "^reconstruct_"
        DEPENDS reconstruct market_order_test
        USES_TERMINAL
    )
endif()
