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

add_executable(inspect tools/inspect.cpp)
target_link_libraries(inspect PRIVATE csv)

add_executable(reconstruct tools/reconstruct.cpp src/matching_engine.cpp src/snapshot.cpp)
target_link_libraries(reconstruct PRIVATE csv)
