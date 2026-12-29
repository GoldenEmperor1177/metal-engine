add_executable(rov main.cpp)
target_link_libraries(rov PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(rov PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
