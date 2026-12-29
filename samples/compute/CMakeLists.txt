add_executable(compute main.cpp)
target_link_libraries(compute PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(compute PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(compute)
