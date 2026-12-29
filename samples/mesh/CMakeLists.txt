add_executable(mesh main.cpp)
target_link_libraries(mesh PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(mesh PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
