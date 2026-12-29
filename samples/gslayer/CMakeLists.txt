add_executable(gslayer main.cpp)
target_link_libraries(gslayer PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(gslayer PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
