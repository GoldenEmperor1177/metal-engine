add_executable(conservative main.cpp)
target_link_libraries(conservative PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(conservative PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
