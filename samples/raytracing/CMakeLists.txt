add_executable(raytracing main.cpp)
target_link_libraries(raytracing PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(raytracing PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
