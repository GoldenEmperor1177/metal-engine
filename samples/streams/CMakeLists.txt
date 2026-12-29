add_executable(streams main.cpp)
target_link_libraries(streams PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(streams PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
