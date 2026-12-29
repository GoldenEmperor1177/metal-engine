# A program outside the source tree that finds the installed package: the triangle sample.
cmake_minimum_required(VERSION 3.25)
project(uses_metal_engine LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
find_package(MetalEngine REQUIRED)
add_executable(triangle ${ME_SOURCE_DIR}/samples/triangle/main.cpp)
target_include_directories(triangle PRIVATE ${ME_SOURCE_DIR}/samples/triangle)
target_link_libraries(triangle PRIVATE MetalEngine::MetalEngine)
