add_executable(viewgeometry main.cpp)
target_link_libraries(viewgeometry PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(viewgeometry PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
