add_executable(reduction main.cpp)
target_link_libraries(reduction PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(reduction PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(reduction)
