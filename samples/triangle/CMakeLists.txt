add_executable(triangle main.cpp)
target_link_libraries(triangle PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(triangle PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(triangle)
