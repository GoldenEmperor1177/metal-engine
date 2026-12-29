add_executable(resourcearrays main.cpp)
target_link_libraries(resourcearrays PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(resourcearrays PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
