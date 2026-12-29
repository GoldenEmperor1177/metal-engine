add_executable(samplerstate main.cpp)
target_link_libraries(samplerstate PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(samplerstate PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(samplerstate)
