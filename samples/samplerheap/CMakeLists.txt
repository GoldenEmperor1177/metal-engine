add_executable(samplerheap main.cpp)
target_link_libraries(samplerheap PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(samplerheap PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../texture)
