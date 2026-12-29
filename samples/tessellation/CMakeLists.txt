add_executable(tessellation main.cpp)
target_link_libraries(tessellation PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(tessellation PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(tessellation)
