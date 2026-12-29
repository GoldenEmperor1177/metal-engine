add_executable(volume main.cpp)
target_link_libraries(volume PRIVATE me_d3d12 me_metal me_warnings)
target_include_directories(volume PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
me_dxbc_variant(volume)
