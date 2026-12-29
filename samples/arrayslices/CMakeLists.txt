add_executable(arrayslices main.cpp)
target_link_libraries(arrayslices PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(arrayslices PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(arrayslices)
