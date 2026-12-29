add_executable(viewinstancing main.cpp)
target_link_libraries(viewinstancing PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(viewinstancing PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
