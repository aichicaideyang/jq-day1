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
