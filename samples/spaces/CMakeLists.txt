add_executable(spaces main.cpp)
target_link_libraries(spaces PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(spaces PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(spaces)
