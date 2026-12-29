add_executable(precision main.cpp)
target_link_libraries(precision PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(precision PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
